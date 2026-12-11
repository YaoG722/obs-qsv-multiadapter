// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "vpl-encoder.hpp"
#include <obs-module.h>
#include <array>
#include <fstream>
#include <cstdlib>
#include "trial-timing.hpp"
#include <stdexcept>

namespace qsv_ma {
class StagingTrial {
    using Clock = std::chrono::steady_clock;
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    struct Slot {
        Ptr<ID3D11Texture2D> texture;
        int64_t pts{};
    };
    struct Row {
        int64_t input, consumed = -1, packet = -1;
        uintptr_t handle;
        std::array<int,5> stages{};
        int acquireUs{}, releaseUs{}, mapUs{}, backendUs{}, fullWaitUs{}, depth{}, u{}, v{}, marker = -1;
    };
    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext> context;
    std::array<Slot, 3> slots;
    std::vector<Row> rows;
    size_t head{}, pending{};
    size_t mapAttempts{}, forcedNotReady{}, fullWaitEvents{};
    UINT width, height;
    LONGLONG firstPacketTick{};
    static void check(HRESULT hr, const char *operation)
    {
        if (hr != S_OK)
            throw std::runtime_error(std::string(operation) + " HRESULT=" + std::to_string(hr));
    }
    static int us(Clock::time_point from)
    {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-from).count());
    }
    bool consume(VplEncoder &encoder, EncodedPacket **packet, bool *got, std::string &err, Row &r)
    {
        auto &old=slots[head];
        D3D11_MAPPED_SUBRESOURCE mapped{};
        auto start=Clock::now();
        HRESULT hr = DXGI_ERROR_WAS_STILL_DRAWING;
        ++mapAttempts;
        if (forcedNotReady < forcedNotReadyLimit()) {
            ++forcedNotReady;
        } else {
            hr=context->Map(old.texture.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);
        }
        r.mapUs+=us(start);
        *got=false;
        if (hr!=DXGI_ERROR_WAS_STILL_DRAWING) {
            check(hr,"map");
            auto y=static_cast<const uint8_t *>(mapped.pData);
            r.marker=0;
            for (unsigned bit=0;bit<10;++bit)
                if (y[(height/2)*mapped.RowPitch+(bit*2+1)*width/20]>128)
                    r.marker|=1<<bit;
            auto uv=y+size_t(height)*mapped.RowPitch;
            r.u=uv[(height/4)*mapped.RowPitch+width/2];
            r.v=uv[(height/4)*mapped.RowPitch+width/2+1];
            RawNv12Frame frame{y,mapped.RowPitch,y+size_t(height)*mapped.RowPitch,mapped.RowPitch,old.pts};
            start=Clock::now();
            bool ok=encoder.EncodeFrame(frame,packet,got,&err);
            r.stages=trialTimes;
            context->Unmap(old.texture.Get(),0);
            r.backendUs=us(start);
            if (!ok) return false;
            r.consumed=old.pts;
            if (*got) {
                r.packet=(*packet)->pts;
                if (!firstPacketTick) {
                    LARGE_INTEGER tick;
                    QueryPerformanceCounter(&tick);
                    firstPacketTick=tick.QuadPart;
                }
            }
            head=(head+1)%slots.size();
            --pending;
        }
        return true;
    }
    static size_t forcedNotReadyLimit()
    {
        static const size_t limit=[] {
            const char *value=std::getenv("STAGE_FORCE_NOT_READY");
            return value ? static_cast<size_t>(std::strtoul(value,nullptr,10)) : size_t{0};
        }();
        return limit;
    }
public:
    StagingTrial(uint64_t luid, UINT w, UINT h) : width(w), height(h)
    {
        Ptr<IDXGIAdapter1> adapter;
        if (!FindDxgiAdapterByLuid(luid, adapter) || w != 2560 || h != 1440)
            throw std::runtime_error("trial requires 1440p and exact renderer LUID");
        check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
              D3D11_SDK_VERSION, &device, nullptr, &context), "reader device");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=w; desc.Height=h; desc.Format=DXGI_FORMAT_NV12;
        desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        for (auto &slot : slots)
            check(device->CreateTexture2D(&desc,nullptr,&slot.texture),"staging");
        rows.reserve(2048);
    }
    ~StagingTrial()
    {
        blog(LOG_INFO,"[stage-trial] callbacks=%zu tail=%zu full_wait_events=%zu forced_not_ready=%zu map_attempts=%zu",
             rows.size(),pending,fullWaitEvents,forcedNotReady,mapAttempts);
        if (auto path=std::getenv("STAGE_TRACE")) {
            std::ofstream out(path,std::ios::app);
            out<<"session "<<rows.size()<<" "<<pending<<" "<<fullWaitEvents<<" "
               <<forcedNotReady<<" "<<mapAttempts<<"\n";
            for (const auto &r : rows) {
                out<<r.input<<' '<<r.handle<<' '<<r.acquireUs<<' '<<r.releaseUs<<' '<<r.mapUs<<' '
                   <<r.backendUs<<' '<<r.depth<<' '<<r.consumed<<' '<<r.packet<<' '<<r.marker;
                for (int value:r.stages) out<<' '<<value;
                out<<' '<<r.u<<' '<<r.v<<' '<<firstPacketTick<<' '<<r.fullWaitUs<<'\n';
            }
        }
    }
    bool encode(VplEncoder &encoder, const SharedNv12Texture &in, EncodedPacket **packet,
                bool *got, std::string &err)
    {
        if (rows.size() == 2048)
            throw std::runtime_error("bounded trial capacity reached");
        Row r{};
        r.input=in.obsPts;
        r.handle=reinterpret_cast<uintptr_t>(in.sharedHandle);
        const bool wasFull=pending==slots.size();
        if (wasFull) {
            const auto waitStart=Clock::now();
            bool waitRecorded=false;
            do {
                if (!consume(encoder,packet,got,err,r)) return false;
                if (pending<slots.size()) {
                    if (Clock::now()-waitStart>std::chrono::milliseconds(16))
                        throw std::runtime_error("oldest staging frame became readable after the 16 ms deadline");
                    break;
                }
                if (Clock::now()-waitStart>=std::chrono::milliseconds(16))
                    throw std::runtime_error("oldest staging frame did not become readable within 16 ms");
                if (!waitRecorded) {
                    ++fullWaitEvents;
                    waitRecorded=true;
                }
                Sleep(1);
            } while (true);
            r.fullWaitUs=us(waitStart);
        }
        Ptr<ID3D11Texture2D> src;
        check(device->OpenSharedResource(in.sharedHandle,IID_PPV_ARGS(&src)),"open");
        D3D11_TEXTURE2D_DESC desc{};
        src->GetDesc(&desc);
        if (desc.Format!=DXGI_FORMAT_NV12 || desc.Width!=width || desc.Height!=height ||
            desc.MipLevels!=1 || desc.ArraySize!=1 || desc.SampleDesc.Count!=1)
            throw std::runtime_error("source layout mismatch");
        Ptr<IDXGIKeyedMutex> mutex;
        check(src.As(&mutex),"mutex");
        auto start=Clock::now();
        check(mutex->AcquireSync(in.lockKey,100),"acquire");
        r.acquireUs=us(start);
        auto &slot=slots[(head+pending)%slots.size()];
        start=Clock::now();
        context->CopyResource(slot.texture.Get(),src.Get());
        check(mutex->ReleaseSync(in.nextKey),"release");
        *in.returnedKey=in.nextKey;
        r.releaseUs=us(start);
        slot.pts=in.obsPts;
        r.depth=static_cast<int>(++pending);
        if (!wasFull && !consume(encoder,packet,got,err,r))
            return false;
        rows.push_back(r);
        return true;
    }
};
}
