// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-runtime.hpp"
#include <d3d11.h>
#include <d3d10.h>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <vector>

using namespace qsv_ma;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
constexpr unsigned width=2560, height=1440;

void require(bool ok, const char *name)
{
    if (!ok) throw std::runtime_error(name);
}
double lap(Clock::time_point &start)
{
    auto now=Clock::now();
    double ms=std::chrono::duration<double,std::milli>(now-start).count();
    start=now;
    return ms;
}
void session(const AdapterInfo &adapter, ID3D11Device *device, ID3D11DeviceContext *ctx,
             bool native, const std::vector<unsigned char> &pixels)
{
    mfxSession s{};
    require(VplRuntime::Instance().CreateSession(adapter.implIdx,&s),"session");
    require(MFXVideoCORE_SetHandle(s,MFX_HANDLE_D3D11_DEVICE,device)==0,"bind");
    mfxVideoParam p{};
    p.mfx.CodecId=MFX_CODEC_HEVC;
    p.mfx.CodecProfile=MFX_PROFILE_HEVC_MAIN;
    p.mfx.TargetUsage=4;
    p.mfx.RateControlMethod=MFX_RATECONTROL_ICQ;
    p.mfx.ICQQuality=28;
    p.mfx.GopRefDist=3;
    p.AsyncDepth=4;
    p.IOPattern=MFX_IOPATTERN_IN_VIDEO_MEMORY;
    auto &f=p.mfx.FrameInfo;
    f.FourCC=MFX_FOURCC_NV12;
    f.Width=f.CropW=width;
    f.Height=f.CropH=height;
    f.ChromaFormat=MFX_CHROMAFORMAT_YUV420;
    f.PicStruct=MFX_PICSTRUCT_PROGRESSIVE;
    f.FrameRateExtN=60;
    f.FrameRateExtD=1;
    require(MFXVideoENCODE_Init(s,&p)>=0,"init");
    mfxFrameSurface1 *surfaces[2]{};
    ID3D11Texture2D *targets[2]{};
    for (int i=0;i<4;++i) {
        auto start=Clock::now();
        int slot=i%2;
        auto &surf=surfaces[slot];
        if (!surf) require(MFXMemory_GetSurfaceForEncode(s,&surf)==0,"acquire");
        double get=lap(start);
        mfxHDL handle{};
        mfxResourceType type{};
        require(surf->FrameInterface->GetNativeHandle(surf,&handle,&type)==0 &&
                type==MFX_RESOURCE_DX11_TEXTURE,"handle");
        auto tex=static_cast<ID3D11Texture2D *>(handle);
        targets[slot]=tex;
        require(!targets[1] || targets[0]!=targets[1],"distinct textures");
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        require(d.Format==DXGI_FORMAT_NV12 && d.Width==width && d.Height==height &&
                d.ArraySize==1 && d.MipLevels==1 && !surf->Data.Locked,"layout");
        lap(start);
        if (native) {
            require(d.Usage==D3D11_USAGE_DEFAULT,"update usage");
            ctx->UpdateSubresource(tex,0,nullptr,pixels.data(),width,0);
            double update=lap(start);
            D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT,0};
            ComPtr<ID3D11Query> event;
            require(SUCCEEDED(device->CreateQuery(&desc,&event)),"event");
            ctx->End(event.Get());
            ctx->Flush();
            HRESULT hr;
            while ((hr=ctx->GetData(event.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH))==S_FALSE)
                require(Clock::now()-start<std::chrono::seconds(2),"GPU timeout");
            require(hr==S_OK,"GPU completion");
            std::printf("slot=%d get=%.3f update=%.3f event=%.3f\n",slot,get,update,lap(start));
        } else {
            require(surf->FrameInterface->Map(surf,MFX_MAP_WRITE)==0,"map");
            double map=lap(start);
            auto pitch=(unsigned(surf->Data.PitchHigh)<<16)|surf->Data.PitchLow;
            require(pitch>=width && surf->Data.Y && surf->Data.UV,"pitch");
            for (unsigned y=0;y<height;++y)
                memcpy(surf->Data.Y+size_t(y)*pitch,pixels.data()+size_t(y)*width,width);
            for (unsigned y=0;y<height/2;++y)
                memcpy(surf->Data.UV+size_t(y)*pitch,pixels.data()+size_t(height+y)*width,width);
            double fill=lap(start);
            require(surf->FrameInterface->Unmap(surf)==0,"unmap");
            std::printf("slot=%d get=%.3f map=%.3f fill=%.3f unmap=%.3f\n",slot,get,map,fill,lap(start));
        }
    }
    for (auto surf:surfaces) require(surf->FrameInterface->Release(surf)==0,"release");
    require(MFXVideoENCODE_Close(s)==0 && MFXClose(s)==0,"close");
    VplRuntime::Instance().NotifySessionClosed();
}
int main()
{
    try {
        auto adapters=VplRuntime::Instance().GetAdaptersForCodec(CodecKind::HEVC);
        for (const auto &a:adapters) {
            if (a.name.find("770")==std::string::npos) continue;
            ComPtr<IDXGIAdapter1> dxgi;
            require(FindDxgiAdapterByLuid(a.luid,dxgi),"adapter");
            std::vector<unsigned char> pixels(width*height*3/2,128);
            for (int n=0;n<2;++n) {
                ComPtr<ID3D11Device> dev;
                ComPtr<ID3D11DeviceContext> ctx;
                require(SUCCEEDED(D3D11CreateDevice(dxgi.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
                    D3D11_CREATE_DEVICE_VIDEO_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx)),"device");
                ComPtr<ID3D10Multithread> mt;
                require(SUCCEEDED(ctx.As(&mt)),"multithread");
                mt->SetMultithreadProtected(TRUE);
                for (bool native:{n==1,false,n==0}) {
                    std::printf("device=%d new session native=%d\n",n,native);
                    session(a,dev.Get(),ctx.Get(),native,pixels);
                }
            }
            return 0;
        }
    } catch (const std::exception &e) { std::fprintf(stderr,"%s\n",e.what()); }
    return 1;
}
