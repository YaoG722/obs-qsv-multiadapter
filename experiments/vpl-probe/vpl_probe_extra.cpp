#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <vpl/mfx.h>

#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

static uint64_t LuidToU64(const LUID &l) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(l.HighPart)) << 32) |
           static_cast<uint64_t>(l.LowPart);
}
static uint64_t MfxLuidToU64(const mfxU8 luid[8]) {
    uint64_t v = 0; std::memcpy(&v, luid, 8); return v;
}

struct ProcStats {
    DWORD handles = 0;
    DWORD threads = 0;
    size_t privateMB = 0;
    size_t wsMB = 0;
};

static ProcStats GetProcStats() {
    ProcStats s{};
    HANDLE hProc = GetCurrentProcess();
    GetProcessHandleCount(hProc, &s.handles);
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (K32GetProcessMemoryInfo(hProc, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc))) {
        s.privateMB = pmc.PrivateUsage / (1024 * 1024);
        s.wsMB = pmc.WorkingSetSize / (1024 * 1024);
    }
    DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{}; te.dwSize = sizeof(te);
        if (Thread32First(snap, &te)) {
            do {
                if (te.th32OwnerProcessID == pid) s.threads++;
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }
    return s;
}

static bool CreateD3D11ForLuid(uint64_t targetLuid, ComPtr<ID3D11Device> &dev, ComPtr<ID3D11DeviceContext> &ctx) {
    ComPtr<IDXGIFactory1> fac;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) return false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> ad;
        if (fac->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d{}; ad->GetDesc1(&d);
        if (LuidToU64(d.AdapterLuid) != targetLuid) continue;
        D3D_FEATURE_LEVEL lvls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        HRESULT hr = D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                       D3D11_CREATE_DEVICE_VIDEO_SUPPORT, lvls, 2, D3D11_SDK_VERSION,
                                       &dev, nullptr, &ctx);
        if (FAILED(hr)) return false;
        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
        return true;
    }
    return false;
}

static bool VerifyHevcDecodeVpl(const char *path, const mfxU8 rawLuid[8], uint64_t luid64) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.empty()) return false;

    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!CreateD3D11ForLuid(luid64, dev, ctx)) return false;

    mfxLoader loader = MFXLoad();
    auto setU32 = [&](const char *k, mfxU32 val) {
        mfxConfig c = MFXCreateConfig(loader);
        mfxVariant v{}; v.Type = MFX_VARIANT_TYPE_U32; v.Data.U32 = val;
        MFXSetConfigFilterProperty(c, (const mfxU8 *)k, v);
    };
    setU32("mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    setU32("mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    {
        mfxConfig c = MFXCreateConfig(loader);
        mfxVariant v{}; v.Type = MFX_VARIANT_TYPE_PTR; v.Data.Ptr = (mfxHDL)rawLuid;
        MFXSetConfigFilterProperty(c, (const mfxU8 *)"mfxExtendedDeviceId.DeviceLUID", v);
    }

    mfxSession session = nullptr;
    if (MFXCreateSession(loader, 0, &session) != MFX_ERR_NONE) { MFXUnload(loader); return false; }
    MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, dev.Get());

    mfxBitstream bs{};
    bs.Data = data.data();
    bs.DataLength = (mfxU32)data.size();
    bs.MaxLength = (mfxU32)data.size();

    mfxVideoParam decParams{};
    decParams.mfx.CodecId = MFX_CODEC_HEVC;
    decParams.IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
    mfxStatus sts = MFXVideoDECODE_DecodeHeader(session, &bs, &decParams);
    if (sts != MFX_ERR_NONE) {
        std::printf("  DecodeHeader(%s) failed: %d\n", path, sts);
        MFXClose(session); MFXUnload(loader); return false;
    }
    sts = MFXVideoDECODE_Init(session, &decParams);
    if (sts < MFX_ERR_NONE) {
        std::printf("  DecodeInit(%s) failed: %d\n", path, sts);
        MFXClose(session); MFXUnload(loader); return false;
    }

    int decoded = 0;
    bool draining = false;
    for (;;) {
        mfxFrameSurface1 *outSurf = nullptr;
        mfxSyncPoint sp = nullptr;
        sts = MFXVideoDECODE_DecodeFrameAsync(session, draining ? nullptr : &bs, nullptr, &outSurf, &sp);
        if (sts == MFX_WRN_DEVICE_BUSY) { Sleep(1); continue; }
        if (sts == MFX_ERR_MORE_SURFACE) continue;
        if (sts == MFX_ERR_MORE_DATA) {
            if (draining) break;
            draining = true;
            continue;
        }
        if (sts >= MFX_ERR_NONE && sp && outSurf) {
            MFXVideoCORE_SyncOperation(session, sp, 60000);
            decoded++;
            outSurf->FrameInterface->Release(outSurf);
        } else if (sts == MFX_WRN_VIDEO_PARAM_CHANGED) {
            continue;
        } else {
            std::printf("  Decode stop on %s at frame %d: sts=%d\n", path, decoded, sts);
            break;
        }
    }

    std::printf("  DecodeVerify(%s): header=%ux%u crop=%ux%u profile=%u decoded_frames=%d\n",
                path, decParams.mfx.FrameInfo.Width, decParams.mfx.FrameInfo.Height,
                decParams.mfx.FrameInfo.CropW, decParams.mfx.FrameInfo.CropH,
                decParams.mfx.CodecProfile, decoded);

    MFXVideoDECODE_Close(session);
    MFXClose(session);
    ctx.Reset(); dev.Reset();
    MFXUnload(loader);
    return decoded == 120;
}

static void TestTUSweepUhd770(const mfxU8 rawLuid[8], uint64_t luid64) {
    std::printf("\n=== 2. UHD 770 VDENC (LP=ON) TU1 / TU4 / TU7 Speed & Size Sweep (1440p60 ICQ=28) ===\n");
    constexpr uint32_t W = 2560, H = 1440;
    std::vector<uint8_t> srcY(W * H), srcUV(W * H / 2);
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x)
            srcY[y * W + x] = (uint8_t)(16 + ((x >> 3) + (y >> 2)) % 200);
    std::fill(srcUV.begin(), srcUV.end(), 128);

    mfxU16 tus[] = {MFX_TARGETUSAGE_1, MFX_TARGETUSAGE_4, MFX_TARGETUSAGE_7};
    for (mfxU16 tu : tus) {
        ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
        CreateD3D11ForLuid(luid64, dev, ctx);
        mfxLoader loader = MFXLoad();
        auto setU32 = [&](const char *k, mfxU32 val) {
            mfxConfig c = MFXCreateConfig(loader);
            mfxVariant v{}; v.Type = MFX_VARIANT_TYPE_U32; v.Data.U32 = val;
            MFXSetConfigFilterProperty(c, (const mfxU8 *)k, v);
        };
        setU32("mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
        setU32("mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
        {
            mfxConfig c = MFXCreateConfig(loader);
            mfxVariant v{}; v.Type = MFX_VARIANT_TYPE_PTR; v.Data.Ptr = (mfxHDL)rawLuid;
            MFXSetConfigFilterProperty(c, (const mfxU8 *)"mfxExtendedDeviceId.DeviceLUID", v);
        }
        mfxSession session = nullptr;
        MFXCreateSession(loader, 0, &session);
        MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, dev.Get());

        mfxVideoParam ep{};
        ep.mfx.CodecId = MFX_CODEC_HEVC;
        ep.mfx.CodecProfile = MFX_PROFILE_HEVC_MAIN;
        ep.mfx.TargetUsage = tu;
        ep.mfx.RateControlMethod = MFX_RATECONTROL_ICQ;
        ep.mfx.ICQQuality = 28;
        ep.mfx.GopPicSize = 120;
        ep.mfx.GopRefDist = 3;
        ep.mfx.IdrInterval = 1;
        ep.mfx.LowPower = MFX_CODINGOPTION_ON;
        ep.AsyncDepth = 4;
        ep.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
        ep.mfx.FrameInfo.FourCC = MFX_FOURCC_NV12;
        ep.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
        ep.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        ep.mfx.FrameInfo.FrameRateExtN = 60;
        ep.mfx.FrameInfo.FrameRateExtD = 1;
        ep.mfx.FrameInfo.Width = W;
        ep.mfx.FrameInfo.Height = H;
        ep.mfx.FrameInfo.CropW = W;
        ep.mfx.FrameInfo.CropH = H;

        MFXVideoENCODE_Query(session, &ep, &ep);
        mfxStatus sts = MFXVideoENCODE_Init(session, &ep);
        if (sts < MFX_ERR_NONE) {
            std::printf("  TU%u Init failed: %d\n", tu, sts);
            MFXClose(session); MFXUnload(loader); continue;
        }
        mfxVideoParam act{};
        MFXVideoENCODE_GetVideoParam(session, &act);

        size_t bsCap = std::max<size_t>(8 * 1024 * 1024, static_cast<size_t>(act.mfx.BufferSizeInKB) * 1000);
        std::vector<std::vector<uint8_t>> bufs(4, std::vector<uint8_t>(bsCap));
        mfxBitstream bss[4]{}; mfxSyncPoint sps[4]{};
        for (int i = 0; i < 4; ++i) { bss[i].Data = bufs[i].data(); bss[i].MaxLength = (mfxU32)bufs[i].size(); }
        int head = 0, tail = 0, inflight = 0, pkts = 0;
        size_t totalBytes = 0;

        auto consume = [&]() {
            MFXVideoCORE_SyncOperation(session, sps[head], 60000);
            pkts++; totalBytes += bss[head].DataLength;
            bss[head].DataLength = 0; bss[head].DataOffset = 0; sps[head] = nullptr;
            head = (head + 1) % 4; inflight--;
        };

        auto t0 = std::chrono::steady_clock::now();
        bool err = false;
        for (int f = 0; f < 120; ++f) {
            if (inflight == 4) consume();
            mfxFrameSurface1 *surf = nullptr;
            sts = MFXMemory_GetSurfaceForEncode(session, &surf);
            if (sts != MFX_ERR_NONE || !surf) { std::printf("  TU%u GetSurface failed f=%d sts=%d\n", tu, f, sts); err = true; break; }
            surf->FrameInterface->Map(surf, MFX_MAP_WRITE);
            mfxU32 p = surf->Data.Pitch;
            for (uint32_t r = 0; r < H; ++r) std::memcpy(surf->Data.Y + r * p, srcY.data() + r * W, W);
            for (uint32_t r = 0; r < H / 2; ++r) std::memcpy(surf->Data.UV + r * p, srcUV.data() + r * W, W);
            surf->FrameInterface->Unmap(surf);
            for (;;) {
                sts = MFXVideoENCODE_EncodeFrameAsync(session, nullptr, surf, &bss[tail], &sps[tail]);
                if (sts == MFX_WRN_DEVICE_BUSY) { Sleep(1); continue; }
                break;
            }
            surf->FrameInterface->Release(surf);
            if (sts == MFX_ERR_MORE_DATA) continue;
            if (sts < MFX_ERR_NONE) { std::printf("  TU%u EncodeAsync failed f=%d sts=%d\n", tu, f, sts); err = true; break; }
            if (sps[tail]) { tail = (tail + 1) % 4; inflight++; }
        }
        while (!err) {
            if (inflight == 4) consume();
            sts = MFXVideoENCODE_EncodeFrameAsync(session, nullptr, nullptr, &bss[tail], &sps[tail]);
            if (sts == MFX_WRN_DEVICE_BUSY) { Sleep(1); continue; }
            if (sts == MFX_ERR_MORE_DATA) break;
            if (sts < MFX_ERR_NONE) { std::printf("  TU%u Drain failed sts=%d\n", tu, sts); err = true; break; }
            if (sps[tail]) { tail = (tail + 1) % 4; inflight++; }
        }
        while (inflight > 0) consume();
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("  UHD770 LP=ON TU%u (actual TU%u LP=%u): %.1f ms -> %.1f fps | pkts=%d bytes=%zu\n",
                    tu, act.mfx.TargetUsage, act.mfx.LowPower, ms, pkts * 1000.0 / ms, pkts, totalBytes);

        MFXVideoENCODE_Close(session);
        MFXClose(session);
        ctx.Reset(); dev.Reset();
        MFXUnload(loader);
    }
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    // Discover both LUIDs from VPL
    mfxLoader loader = MFXLoad();
    mfxConfig c1 = MFXCreateConfig(loader); mfxVariant v1{}; v1.Type = MFX_VARIANT_TYPE_U32; v1.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
    MFXSetConfigFilterProperty(c1, (const mfxU8 *)"mfxImplDescription.Impl", v1);
    mfxConfig c2 = MFXCreateConfig(loader); mfxVariant v2{}; v2.Type = MFX_VARIANT_TYPE_U32; v2.Data.U32 = MFX_ACCEL_MODE_VIA_D3D11;
    MFXSetConfigFilterProperty(c2, (const mfxU8 *)"mfxImplDescription.AccelerationMode", v2);

    mfxU8 b580Raw[8]{}, uhdRaw[8]{};
    uint64_t b580Luid = 0, uhdLuid = 0;
    for (mfxU32 i = 0;; ++i) {
        mfxImplDescription *id = nullptr;
        if (MFXEnumImplementations(loader, i, MFX_IMPLCAPS_IMPLDESCSTRUCTURE, (mfxHDL *)&id) != MFX_ERR_NONE) break;
        mfxExtendedDeviceId *ex = nullptr;
        if (MFXEnumImplementations(loader, i, MFX_IMPLCAPS_DEVICE_ID_EXTENDED, (mfxHDL *)&ex) == MFX_ERR_NONE && ex) {
            if (id->Dev.MediaAdapterType == MFX_MEDIA_DISCRETE) {
                std::memcpy(b580Raw, ex->DeviceLUID, 8); b580Luid = MfxLuidToU64(ex->DeviceLUID);
            } else {
                std::memcpy(uhdRaw, ex->DeviceLUID, 8); uhdLuid = MfxLuidToU64(ex->DeviceLUID);
            }
            MFXDispReleaseImplDescription(loader, ex);
        }
        MFXDispReleaseImplDescription(loader, id);
    }
    MFXUnload(loader);

    std::printf("=== 1. Cross-Adapter D3D11 OpenSharedResource Test (B580 -> UHD 770) ===\n");
    {
        ComPtr<ID3D11Device> dB580, dUhd; ComPtr<ID3D11DeviceContext> cB580, cUhd;
        CreateD3D11ForLuid(b580Luid, dB580, cB580);
        CreateD3D11ForLuid(uhdLuid, dUhd, cUhd);

        D3D11_TEXTURE2D_DESC td{};
        td.Width = 2560; td.Height = 1440; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

        ComPtr<ID3D11Texture2D> srcTex;
        HRESULT hr1 = dB580->CreateTexture2D(&td, nullptr, &srcTex);
        ComPtr<IDXGIResource> res;
        HANDLE sharedHandle = nullptr;
        if (SUCCEEDED(hr1) && SUCCEEDED(srcTex.As(&res))) {
            res->GetSharedHandle(&sharedHandle);
        }
        ComPtr<ID3D11Texture2D> sameOpen, crossOpen;
        ComPtr<ID3D11Device> dB580_2; ComPtr<ID3D11DeviceContext> cB580_2;
        CreateD3D11ForLuid(b580Luid, dB580_2, cB580_2);
        HRESULT hrSame = dB580_2->OpenSharedResource(sharedHandle, IID_PPV_ARGS(&sameOpen));
        HRESULT hrCross = dUhd->OpenSharedResource(sharedHandle, IID_PPV_ARGS(&crossOpen));
        std::printf("  CreateTexture2D(NV12, SHARED_KEYEDMUTEX) on B580: hr=0x%08lx handle=%p\n", hr1, sharedHandle);
        std::printf("  OpenSharedResource on B580 (same-adapter):  hr=0x%08lx (%s)\n", hrSame, SUCCEEDED(hrSame) ? "SUCCEEDED" : "FAILED");
        std::printf("  OpenSharedResource on UHD770 (cross-adapter): hr=0x%08lx (%s)\n", hrCross, SUCCEEDED(hrCross) ? "SUCCEEDED" : "FAILED");
    }

    TestTUSweepUhd770(uhdRaw, uhdLuid);

    std::printf("\n=== 3. Hardware Decode Verification of Encoded HEVC Bitstreams ===\n");
    VerifyHevcDecodeVpl("out_B580.h265", b580Raw, b580Luid);
    VerifyHevcDecodeVpl("out_UHD770.h265", uhdRaw, uhdLuid);

    std::printf("\n=== 4. Leak Isolation: 20 Cycles Each on UHD 770 ===\n");
    {
        auto s0 = GetProcStats();
        for (int i = 0; i < 20; ++i) {
            ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
            CreateD3D11ForLuid(uhdLuid, d, c);
        }
        auto s1 = GetProcStats();
        std::printf("  Loop A (D3D11 Create/Release x20): handles %lu -> %lu (delta=%+ld), threads %lu -> %lu, priv %zu -> %zuMB\n",
                    s0.handles, s1.handles, (long)s1.handles - (long)s0.handles, s0.threads, s1.threads, s0.privateMB, s1.privateMB);
    }
    {
        auto s0 = GetProcStats();
        for (int i = 0; i < 20; ++i) {
            mfxLoader l = MFXLoad();
            MFXUnload(l);
        }
        auto s1 = GetProcStats();
        std::printf("  Loop B (MFXLoad/MFXUnload x20):    handles %lu -> %lu (delta=%+ld), threads %lu -> %lu, priv %zu -> %zuMB\n",
                    s0.handles, s1.handles, (long)s1.handles - (long)s0.handles, s0.threads, s1.threads, s0.privateMB, s1.privateMB);
    }
    {
        ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
        CreateD3D11ForLuid(uhdLuid, dev, ctx);
        mfxLoader l = MFXLoad();
        mfxConfig ca = MFXCreateConfig(l); mfxVariant va{}; va.Type = MFX_VARIANT_TYPE_U32; va.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
        MFXSetConfigFilterProperty(ca, (const mfxU8 *)"mfxImplDescription.Impl", va);
        mfxConfig cb = MFXCreateConfig(l); mfxVariant vb{}; vb.Type = MFX_VARIANT_TYPE_U32; vb.Data.U32 = MFX_ACCEL_MODE_VIA_D3D11;
        MFXSetConfigFilterProperty(cb, (const mfxU8 *)"mfxImplDescription.AccelerationMode", vb);
        mfxConfig cc = MFXCreateConfig(l); mfxVariant vc{}; vc.Type = MFX_VARIANT_TYPE_PTR; vc.Data.Ptr = (mfxHDL)uhdRaw;
        MFXSetConfigFilterProperty(cc, (const mfxU8 *)"mfxExtendedDeviceId.DeviceLUID", vc);

        auto s0 = GetProcStats();
        for (int i = 0; i < 20; ++i) {
            mfxSession sess = nullptr;
            MFXCreateSession(l, 0, &sess);
            MFXVideoCORE_SetHandle(sess, MFX_HANDLE_D3D11_DEVICE, dev.Get());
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
            MFXVideoENCODE_Init(sess, &ep);
            MFXVideoENCODE_Close(sess);
            MFXClose(sess);
        }
        auto s1 = GetProcStats();
        std::printf("  Loop C (Reuse Loader+D3D, Session x20): handles %lu -> %lu (delta=%+ld), threads %lu -> %lu, priv %zu -> %zuMB\n",
                    s0.handles, s1.handles, (long)s1.handles - (long)s0.handles, s0.threads, s1.threads, s0.privateMB, s1.privateMB);
        ctx.Reset(); dev.Reset();
        MFXUnload(l);
    }
    return 0;
}
