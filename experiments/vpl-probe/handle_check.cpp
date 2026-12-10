#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <psapi.h>
#include <wrl/client.h>
#include <vpl/mfx.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

static uint64_t LuidToU64(const LUID &l) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(l.HighPart)) << 32) | static_cast<uint64_t>(l.LowPart);
}
static uint64_t MfxLuidToU64(const mfxU8 luid[8]) {
    uint64_t v = 0; std::memcpy(&v, luid, 8); return v;
}
static DWORD Handles() {
    DWORD h = 0; GetProcessHandleCount(GetCurrentProcess(), &h); return h;
}
static size_t PrivMB() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc));
    return pmc.PrivateUsage / (1024 * 1024);
}
static bool MakeD3D(uint64_t luid, ComPtr<ID3D11Device> &dev, ComPtr<ID3D11DeviceContext> &ctx) {
    ComPtr<IDXGIFactory1> fac;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) return false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> ad;
        if (fac->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d{}; ad->GetDesc1(&d);
        if (LuidToU64(d.AdapterLuid) != luid) continue;
        D3D_FEATURE_LEVEL lvls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        return SUCCEEDED(D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                           D3D11_CREATE_DEVICE_VIDEO_SUPPORT, lvls, 2,
                                           D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    }
    return false;
}

static void RunCycles(const char *tag, const mfxU8 rawLuid[8], uint64_t luid64, bool withEncodeInit, int cycles) {
    DWORD hStart = Handles();
    size_t mStart = PrivMB();
    std::printf("\n[%s | encodeInit=%d | N=%d] start: handles=%lu priv=%zuMB\n", tag, withEncodeInit ? 1 : 0, cycles, hStart, mStart);

    for (int i = 1; i <= cycles; ++i) {
        ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
        MakeD3D(luid64, dev, ctx);
        mfxLoader l = MFXLoad();
        mfxConfig c1 = MFXCreateConfig(l); mfxVariant v1{}; v1.Type = MFX_VARIANT_TYPE_U32; v1.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
        MFXSetConfigFilterProperty(c1, (const mfxU8 *)"mfxImplDescription.Impl", v1);
        mfxConfig c2 = MFXCreateConfig(l); mfxVariant v2{}; v2.Type = MFX_VARIANT_TYPE_U32; v2.Data.U32 = MFX_ACCEL_MODE_VIA_D3D11;
        MFXSetConfigFilterProperty(c2, (const mfxU8 *)"mfxImplDescription.AccelerationMode", v2);
        mfxConfig c3 = MFXCreateConfig(l); mfxVariant v3{}; v3.Type = MFX_VARIANT_TYPE_PTR; v3.Data.Ptr = (mfxHDL)rawLuid;
        MFXSetConfigFilterProperty(c3, (const mfxU8 *)"mfxExtendedDeviceId.DeviceLUID", v3);
        mfxSession s = nullptr;
        MFXCreateSession(l, 0, &s);
        MFXVideoCORE_SetHandle(s, MFX_HANDLE_D3D11_DEVICE, dev.Get());
        if (withEncodeInit) {
            mfxVideoParam ep{};
            ep.mfx.CodecId = MFX_CODEC_HEVC; ep.mfx.CodecProfile = MFX_PROFILE_HEVC_MAIN;
            ep.mfx.TargetUsage = 4; ep.mfx.RateControlMethod = MFX_RATECONTROL_ICQ; ep.mfx.ICQQuality = 28;
            ep.mfx.GopPicSize = 120; ep.mfx.GopRefDist = 3; ep.mfx.LowPower = MFX_CODINGOPTION_ON;
            ep.AsyncDepth = 4; ep.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
            ep.mfx.FrameInfo.FourCC = MFX_FOURCC_NV12; ep.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
            ep.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
            ep.mfx.FrameInfo.FrameRateExtN = 60; ep.mfx.FrameInfo.FrameRateExtD = 1;
            ep.mfx.FrameInfo.Width = 2560; ep.mfx.FrameInfo.Height = 1440;
            ep.mfx.FrameInfo.CropW = 2560; ep.mfx.FrameInfo.CropH = 1440;
            MFXVideoENCODE_Init(s, &ep);
            MFXVideoENCODE_Close(s);
        }
        MFXClose(s);
        ctx.Reset(); dev.Reset();
        MFXUnload(l);
        if (i == 1 || i == 5 || i == 10 || i == 20 || i == 40 || i == 60) {
            std::printf("  cycle %2d: handles=%lu (%+ld) priv=%zuMB\n", i, Handles(), (long)Handles() - (long)hStart, PrivMB());
        }
    }
    Sleep(3000);
    std::printf("  after 3s idle: handles=%lu (%+ld) priv=%zuMB\n", Handles(), (long)Handles() - (long)hStart, PrivMB());
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    mfxLoader l = MFXLoad();
    mfxConfig c1 = MFXCreateConfig(l); mfxVariant v1{}; v1.Type = MFX_VARIANT_TYPE_U32; v1.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
    MFXSetConfigFilterProperty(c1, (const mfxU8 *)"mfxImplDescription.Impl", v1);
    mfxConfig c2 = MFXCreateConfig(l); mfxVariant v2{}; v2.Type = MFX_VARIANT_TYPE_U32; v2.Data.U32 = MFX_ACCEL_MODE_VIA_D3D11;
    MFXSetConfigFilterProperty(c2, (const mfxU8 *)"mfxImplDescription.AccelerationMode", v2);
    mfxU8 b580Raw[8]{}, uhdRaw[8]{};
    uint64_t b580Luid = 0, uhdLuid = 0;
    for (mfxU32 i = 0;; ++i) {
        mfxImplDescription *id = nullptr;
        if (MFXEnumImplementations(l, i, MFX_IMPLCAPS_IMPLDESCSTRUCTURE, (mfxHDL *)&id) != MFX_ERR_NONE) break;
        mfxExtendedDeviceId *ex = nullptr;
        if (MFXEnumImplementations(l, i, MFX_IMPLCAPS_DEVICE_ID_EXTENDED, (mfxHDL *)&ex) == MFX_ERR_NONE && ex) {
            if (id->Dev.MediaAdapterType == MFX_MEDIA_DISCRETE) {
                std::memcpy(b580Raw, ex->DeviceLUID, 8); b580Luid = MfxLuidToU64(ex->DeviceLUID);
            } else {
                std::memcpy(uhdRaw, ex->DeviceLUID, 8); uhdLuid = MfxLuidToU64(ex->DeviceLUID);
            }
            MFXDispReleaseImplDescription(l, ex);
        }
        MFXDispReleaseImplDescription(l, id);
    }
    MFXUnload(l);

    // Already ran full 60-cycle test; now isolate ReuseLoader + FreshD3D only!

    // Test: Keep ONE mfxLoader alive, recreate ID3D11Device + mfxSession per cycle!
    {
        mfxLoader sharedL = MFXLoad();
        mfxConfig c1 = MFXCreateConfig(sharedL); mfxVariant v1{}; v1.Type = MFX_VARIANT_TYPE_U32; v1.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
        MFXSetConfigFilterProperty(c1, (const mfxU8 *)"mfxImplDescription.Impl", v1);
        mfxConfig c2 = MFXCreateConfig(sharedL); mfxVariant v2{}; v2.Type = MFX_VARIANT_TYPE_U32; v2.Data.U32 = MFX_ACCEL_MODE_VIA_D3D11;
        MFXSetConfigFilterProperty(c2, (const mfxU8 *)"mfxImplDescription.AccelerationMode", v2);
        mfxConfig c3 = MFXCreateConfig(sharedL); mfxVariant v3{}; v3.Type = MFX_VARIANT_TYPE_PTR; v3.Data.Ptr = (mfxHDL)uhdRaw;
        MFXSetConfigFilterProperty(c3, (const mfxU8 *)"mfxExtendedDeviceId.DeviceLUID", v3);
        DWORD h0 = Handles(); size_t m0 = PrivMB();
        std::printf("\n[UHD770 ReuseLoader + FreshD3D | N=20] start: handles=%lu priv=%zuMB\n", h0, m0);
        for (int i = 1; i <= 20; ++i) {
            ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
            MakeD3D(uhdLuid, dev, ctx);
            mfxSession s = nullptr;
            MFXCreateSession(sharedL, 0, &s);
            MFXVideoCORE_SetHandle(s, MFX_HANDLE_D3D11_DEVICE, dev.Get());
            mfxVideoParam ep{};
            ep.mfx.CodecId = MFX_CODEC_HEVC; ep.mfx.CodecProfile = MFX_PROFILE_HEVC_MAIN;
            ep.mfx.TargetUsage = 4; ep.mfx.RateControlMethod = MFX_RATECONTROL_ICQ; ep.mfx.ICQQuality = 28;
            ep.mfx.GopPicSize = 120; ep.mfx.GopRefDist = 3; ep.mfx.LowPower = MFX_CODINGOPTION_ON;
            ep.AsyncDepth = 4; ep.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
            ep.mfx.FrameInfo.FourCC = MFX_FOURCC_NV12; ep.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
            ep.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
            ep.mfx.FrameInfo.FrameRateExtN = 60; ep.mfx.FrameInfo.FrameRateExtD = 1;
            ep.mfx.FrameInfo.Width = 2560; ep.mfx.FrameInfo.Height = 1440;
            ep.mfx.FrameInfo.CropW = 2560; ep.mfx.FrameInfo.CropH = 1440;
            MFXVideoENCODE_Init(s, &ep);
            MFXVideoENCODE_Close(s);
            MFXClose(s);
            ctx.Reset(); dev.Reset();
            if (i == 1 || i == 5 || i == 10 || i == 20) {
                std::printf("  cycle %2d: handles=%lu (%+ld) priv=%zuMB\n", i, Handles(), (long)Handles() - (long)h0, PrivMB());
            }
        }
        Sleep(2000);
        std::printf("  after 2s idle: handles=%lu (%+ld) priv=%zuMB\n", Handles(), (long)Handles() - (long)h0, PrivMB());
        MFXUnload(sharedL);
    }
    return 0;
}
