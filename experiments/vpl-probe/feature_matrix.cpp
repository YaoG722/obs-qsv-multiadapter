#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <psapi.h>
#include <wrl/client.h>
#include <vpl/mfx.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

static uint64_t LuidToU64(const LUID &l) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(l.HighPart)) << 32) | static_cast<uint64_t>(l.LowPart);
}
static uint64_t MfxLuidToU64(const mfxU8 luid[8]) {
    uint64_t v = 0; std::memcpy(&v, luid, 8); return v;
}
static DWORD Handles() { DWORD h = 0; GetProcessHandleCount(GetCurrentProcess(), &h); return h; }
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
        if (FAILED(D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, lvls, 2,
                                     D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
            return false;
        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
        return true;
    }
    return false;
}

struct AdapterRec {
    mfxU32 implIdx;
    const char *tag;
    uint64_t luid64;
    mfxU16 apiMajor, apiMinor;
};

struct CaseResult {
    bool ok = false;
    mfxStatus qSts = MFX_ERR_NONE, iSts = MFX_ERR_NONE, eSts = MFX_ERR_NONE;
    int pkts = 0;
    size_t hdrBytes = 0;
    mfxU16 actualLA = 0;
    mfxU16 actualLP = 0;
    bool resetOk = false;
    mfxStatus resetSts = MFX_ERR_NONE;
};

static CaseResult TestFeatureCase(mfxLoader loader, const AdapterRec &ad, mfxU32 codecId, bool p010, bool hdrMeta,
                                  mfxU16 rcMode, mfxU16 laDepth, bool testRoi, bool testReset, bool repeatHeaders) {
    CaseResult r{};
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!MakeD3D(ad.luid64, dev, ctx)) return r;

    mfxSession s = nullptr;
    mfxStatus sts = MFXCreateSession(loader, ad.implIdx, &s);
    if (sts != MFX_ERR_NONE) { r.iSts = sts; return r; }
    MFXVideoCORE_SetHandle(s, MFX_HANDLE_D3D11_DEVICE, dev.Get());

    constexpr uint32_t W = 1920, H = 1080;
    mfxVideoParam ep{};
    ep.mfx.CodecId = codecId;
    if (codecId == MFX_CODEC_AVC) ep.mfx.CodecProfile = MFX_PROFILE_AVC_HIGH;
    else if (codecId == MFX_CODEC_HEVC) ep.mfx.CodecProfile = p010 ? MFX_PROFILE_HEVC_MAIN10 : MFX_PROFILE_HEVC_MAIN;
    else if (codecId == MFX_CODEC_AV1) ep.mfx.CodecProfile = MFX_PROFILE_AV1_MAIN;

    ep.mfx.TargetUsage = MFX_TARGETUSAGE_BALANCED;
    ep.mfx.RateControlMethod = rcMode;
    if (rcMode == MFX_RATECONTROL_ICQ) ep.mfx.ICQQuality = 28;
    else if (rcMode == MFX_RATECONTROL_CBR) {
        ep.mfx.TargetKbps = 6000;
        ep.mfx.BufferSizeInKB = 1500;
        ep.mfx.InitialDelayInKB = 750;
    }
    ep.mfx.GopPicSize = 60;
    ep.mfx.GopRefDist = 3;
    ep.mfx.IdrInterval = (codecId == MFX_CODEC_HEVC) ? 1 : 0;
    ep.mfx.LowPower = MFX_CODINGOPTION_ON;
    ep.AsyncDepth = 4;
    ep.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;

    ep.mfx.FrameInfo.FourCC = p010 ? MFX_FOURCC_P010 : MFX_FOURCC_NV12;
    if (p010) {
        ep.mfx.FrameInfo.BitDepthLuma = 10;
        ep.mfx.FrameInfo.BitDepthChroma = 10;
        ep.mfx.FrameInfo.Shift = 1;
    }
    ep.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
    ep.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
    ep.mfx.FrameInfo.FrameRateExtN = 60;
    ep.mfx.FrameInfo.FrameRateExtD = 1;
    ep.mfx.FrameInfo.Width = (W + 15) & ~15u;
    ep.mfx.FrameInfo.Height = (H + 15) & ~15u;
    ep.mfx.FrameInfo.CropW = W;
    ep.mfx.FrameInfo.CropH = H;

    std::vector<mfxExtBuffer *> exts;
    mfxExtCodingOption2 co2{};
    co2.Header.BufferId = MFX_EXTBUFF_CODING_OPTION2;
    co2.Header.BufferSz = sizeof(co2);
    co2.BRefType = MFX_B_REF_PYRAMID;
    co2.RepeatPPS = repeatHeaders ? MFX_CODINGOPTION_ON : MFX_CODINGOPTION_OFF;
    if (laDepth > 0) co2.LookAheadDepth = laDepth;
    exts.push_back(&co2.Header);

    mfxExtVideoSignalInfo vsi{};
    vsi.Header.BufferId = MFX_EXTBUFF_VIDEO_SIGNAL_INFO;
    vsi.Header.BufferSz = sizeof(vsi);
    vsi.VideoFormat = 5;
    vsi.VideoFullRange = 0;
    vsi.ColourDescriptionPresent = 1;
    vsi.ColourPrimaries = hdrMeta ? 9 : 1;
    vsi.TransferCharacteristics = hdrMeta ? 16 : 1;
    vsi.MatrixCoefficients = hdrMeta ? 9 : 1;
    exts.push_back(&vsi.Header);

    mfxExtChromaLocInfo cli{};
    if (codecId == MFX_CODEC_HEVC) {
        cli.Header.BufferId = MFX_EXTBUFF_CHROMA_LOC_INFO;
        cli.Header.BufferSz = sizeof(cli);
        cli.ChromaLocInfoPresentFlag = 1;
        cli.ChromaSampleLocTypeTopField = hdrMeta ? 2 : 0;
        cli.ChromaSampleLocTypeBottomField = hdrMeta ? 2 : 0;
        exts.push_back(&cli.Header);
    }

    mfxExtMasteringDisplayColourVolume mdcv{};
    mfxExtContentLightLevelInfo clli{};
    if (hdrMeta) {
        mdcv.Header.BufferId = MFX_EXTBUFF_MASTERING_DISPLAY_COLOUR_VOLUME;
        mdcv.Header.BufferSz = sizeof(mdcv);
        mdcv.InsertPayloadToggle = MFX_PAYLOAD_IDR;
        mdcv.DisplayPrimariesX[0] = 13250; mdcv.DisplayPrimariesY[0] = 34500;
        mdcv.DisplayPrimariesX[1] = 7500;  mdcv.DisplayPrimariesY[1] = 3000;
        mdcv.DisplayPrimariesX[2] = 34000; mdcv.DisplayPrimariesY[2] = 16000;
        mdcv.WhitePointX = 15635; mdcv.WhitePointY = 16450;
        mdcv.MaxDisplayMasteringLuminance = 1000 * 10000;
        exts.push_back(&mdcv.Header);

        clli.Header.BufferId = MFX_EXTBUFF_CONTENT_LIGHT_LEVEL_INFO;
        clli.Header.BufferSz = sizeof(clli);
        clli.InsertPayloadToggle = MFX_PAYLOAD_IDR;
        clli.MaxContentLightLevel = 1000;
        clli.MaxPicAverageLightLevel = 400;
        exts.push_back(&clli.Header);
    }

    ep.ExtParam = exts.data();
    ep.NumExtParam = (mfxU16)exts.size();

    r.qSts = MFXVideoENCODE_Query(s, &ep, &ep);
    r.iSts = MFXVideoENCODE_Init(s, &ep);
    if (r.iSts < MFX_ERR_NONE) {
        MFXClose(s);
        return r;
    }

    // Query actual video param + headers
    mfxVideoParam act{};
    mfxU8 vps[256]{}, sps[256]{}, pps[256]{};
    mfxExtCodingOption2 actCo2{};
    actCo2.Header.BufferId = MFX_EXTBUFF_CODING_OPTION2;
    actCo2.Header.BufferSz = sizeof(actCo2);
    mfxExtCodingOptionSPSPPS optSps{};
    optSps.Header.BufferId = MFX_EXTBUFF_CODING_OPTION_SPSPPS;
    optSps.Header.BufferSz = sizeof(optSps);
    optSps.SPSBuffer = sps; optSps.SPSBufSize = sizeof(sps);
    optSps.PPSBuffer = pps; optSps.PPSBufSize = sizeof(pps);
    mfxExtCodingOptionVPS optVps{};
    optVps.Header.BufferId = MFX_EXTBUFF_CODING_OPTION_VPS;
    optVps.Header.BufferSz = sizeof(optVps);
    optVps.VPSBuffer = vps; optVps.VPSBufSize = sizeof(vps);

    std::vector<mfxExtBuffer *> qExts;
    qExts.push_back(&actCo2.Header);
    if (codecId == MFX_CODEC_HEVC) qExts.push_back(&optVps.Header);
    qExts.push_back(&optSps.Header);
    act.ExtParam = qExts.data();
    act.NumExtParam = (mfxU16)qExts.size();
    MFXVideoENCODE_GetVideoParam(s, &act);
    r.actualLA = actCo2.LookAheadDepth;
    r.actualLP = act.mfx.LowPower;
    r.hdrBytes = (codecId == MFX_CODEC_HEVC ? optVps.VPSBufSize : 0) + optSps.SPSBufSize +
                 (codecId == MFX_CODEC_AV1 ? 0 : optSps.PPSBufSize);

    // Encode 12 frames (+ optional ROI + optional drained Reset at frame 6)
    size_t bsCap = std::max<size_t>(6 * 1024 * 1024, (size_t)act.mfx.BufferSizeInKB * 1000);
    std::vector<uint8_t> bsBuf(bsCap);
    mfxBitstream bs{}; bs.Data = bsBuf.data(); bs.MaxLength = (mfxU32)bsCap;

    mfxEncodeCtrl ctrl{};
    mfxExtEncoderROI roi{};
    mfxExtBuffer *ctrlExts[] = {&roi.Header};
    if (testRoi) {
        roi.Header.BufferId = MFX_EXTBUFF_ENCODER_ROI;
        roi.Header.BufferSz = sizeof(roi);
        roi.ROIMode = MFX_ROI_MODE_QP_DELTA;
        roi.NumROI = 1;
        roi.ROI[0].Left = 128;
        roi.ROI[0].Top = 128;
        roi.ROI[0].Right = 640;
        roi.ROI[0].Bottom = 480;
        roi.ROI[0].DeltaQP = -4;
        ctrl.ExtParam = ctrlExts;
        ctrl.NumExtParam = 1;
    }

    auto drainAll = [&]() -> mfxStatus {
        for (;;) {
            mfxSyncPoint sp = nullptr;
            bs.DataLength = 0; bs.DataOffset = 0;
            mfxStatus ds = MFXVideoENCODE_EncodeFrameAsync(s, nullptr, nullptr, &bs, &sp);
            if (ds == MFX_WRN_DEVICE_BUSY) { Sleep(1); continue; }
            if (ds == MFX_ERR_MORE_DATA) return MFX_ERR_NONE;
            if (ds < MFX_ERR_NONE) return ds;
            if (sp) {
                MFXVideoCORE_SyncOperation(s, sp, 10000);
                r.pkts++;
            }
        }
    };

    bool fail = false;
    for (int f = 0; f < 12; ++f) {
        if (testReset && f == 6) {
            // Properly drain BEFORE Reset per VPL spec!
            drainAll();
            ep.mfx.TargetKbps = 9000;
            r.resetSts = MFXVideoENCODE_Reset(s, &ep);
            r.resetOk = (r.resetSts >= MFX_ERR_NONE);
            if (!r.resetOk) { fail = true; break; }
        }
        mfxFrameSurface1 *surf = nullptr;
        sts = MFXMemory_GetSurfaceForEncode(s, &surf);
        if (sts != MFX_ERR_NONE || !surf) { r.eSts = sts; fail = true; break; }
        surf->FrameInterface->Map(surf, MFX_MAP_WRITE);
        std::memset(surf->Data.Y, 64 + f * 4, (size_t)surf->Data.Pitch * H);
        std::memset(surf->Data.UV, 128, (size_t)surf->Data.Pitch * (H / 2));
        surf->FrameInterface->Unmap(surf);
        mfxSyncPoint sp = nullptr;
        bs.DataLength = 0; bs.DataOffset = 0;
        for (;;) {
            sts = MFXVideoENCODE_EncodeFrameAsync(s, testRoi ? &ctrl : nullptr, surf, &bs, &sp);
            if (sts == MFX_WRN_DEVICE_BUSY) { Sleep(1); continue; }
            break;
        }
        surf->FrameInterface->Release(surf);
        if (sts == MFX_ERR_MORE_DATA) continue;
        if (sts < MFX_ERR_NONE) { r.eSts = sts; fail = true; break; }
        if (sp) {
            MFXVideoCORE_SyncOperation(s, sp, 10000);
            r.pkts++;
        }
    }
    if (!fail) drainAll();

    r.ok = !fail && (r.pkts == 12);
    MFXVideoENCODE_Close(s);
    MFXClose(s);
    return r;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);

    // 1. Single fixed-filter module-level mfxLoader (NO mutable filters after init!)
    mfxLoader loader = MFXLoad();
    auto setU32 = [&](const char *k, mfxU32 v) {
        mfxConfig c = MFXCreateConfig(loader);
        mfxVariant var{}; var.Type = MFX_VARIANT_TYPE_U32; var.Data.U32 = v;
        MFXSetConfigFilterProperty(c, (const mfxU8 *)k, var);
    };
    setU32("mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    setU32("mfxImplDescription.VendorID", 0x8086);
    setU32("mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);

    std::vector<AdapterRec> ads;
    for (mfxU32 i = 0;; ++i) {
        mfxImplDescription *id = nullptr;
        if (MFXEnumImplementations(loader, i, MFX_IMPLCAPS_IMPLDESCSTRUCTURE, (mfxHDL *)&id) != MFX_ERR_NONE) break;
        mfxExtendedDeviceId *ex = nullptr;
        if (MFXEnumImplementations(loader, i, MFX_IMPLCAPS_DEVICE_ID_EXTENDED, (mfxHDL *)&ex) == MFX_ERR_NONE && ex) {
            ads.push_back({i, id->Dev.MediaAdapterType == MFX_MEDIA_DISCRETE ? "B580" : "UHD770",
                           MfxLuidToU64(ex->DeviceLUID), id->ApiVersion.Major, id->ApiVersion.Minor});
            MFXDispReleaseImplDescription(loader, ex);
        }
        MFXDispReleaseImplDescription(loader, id);
    }

    std::printf("=== 1. Single Fixed-Filter Shared mfxLoader: Alternating & Concurrent B580 + UHD770 (x10 each) ===\n");
    {
        // Warmup 1 each
        for (auto &a : ads) {
            ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c; MakeD3D(a.luid64, d, c);
            mfxSession s = nullptr; MFXCreateSession(loader, a.implIdx, &s);
            MFXVideoCORE_SetHandle(s, MFX_HANDLE_D3D11_DEVICE, d.Get());
            MFXClose(s);
        }
        DWORD h0 = Handles(); size_t m0 = PrivMB();
        bool concOk = true;
        for (int iter = 0; iter < 10; ++iter) {
            // Open BOTH concurrently from the SAME fixed-filter loader!
            ComPtr<ID3D11Device> d0, d1; ComPtr<ID3D11DeviceContext> c0, c1;
            mfxSession s0 = nullptr, s1 = nullptr;
            MakeD3D(ads[0].luid64, d0, c0);
            MakeD3D(ads[1].luid64, d1, c1);
            mfxStatus r0 = MFXCreateSession(loader, ads[0].implIdx, &s0);
            mfxStatus r1 = MFXCreateSession(loader, ads[1].implIdx, &s1);
            if (r0 != MFX_ERR_NONE || r1 != MFX_ERR_NONE) { concOk = false; break; }
            MFXVideoCORE_SetHandle(s0, MFX_HANDLE_D3D11_DEVICE, d0.Get());
            MFXVideoCORE_SetHandle(s1, MFX_HANDLE_D3D11_DEVICE, d1.Get());
            mfxPlatform p0{}, p1{};
            MFXVideoCORE_QueryPlatform(s0, &p0);
            MFXVideoCORE_QueryPlatform(s1, &p1);
            if (p0.MediaAdapterType != MFX_MEDIA_DISCRETE || p1.MediaAdapterType != MFX_MEDIA_INTEGRATED) concOk = false;
            MFXClose(s1); MFXClose(s0);
        }
        Sleep(1000);
        std::printf("  Result=%s | handles %lu -> %lu (delta=%+ld) | priv %zu -> %zuMB\n",
                    concOk ? "PASS" : "FAIL", h0, Handles(), (long)Handles() - (long)h0, m0, PrivMB());
    }

    std::printf("\n=== 2. Feature Incremental Feasibility Matrix (VPL 2.x GetSurfaceForEncode) ===\n");
    for (auto &a : ads) {
        auto show = [&](const char *name, const CaseResult &r) {
            std::printf("  [%-6s] %-28s | %s | q=%d i=%d e=%d pkts=%d/12 hdr=%zuB LA=%u LP=%u%s\n",
                        a.tag, name, r.ok ? "PASS" : "FAIL", r.qSts, r.iSts, r.eSts, r.pkts, r.hdrBytes,
                        r.actualLA, r.actualLP, r.resetOk ? " [Reset=PASS]" : "");
        };
        show("HEVC NV12 ICQ + RepeatHdr", TestFeatureCase(loader, a, MFX_CODEC_HEVC, false, false, MFX_RATECONTROL_ICQ, 0, false, false, true));
        show("HEVC P010 SDR (Main10)",    TestFeatureCase(loader, a, MFX_CODEC_HEVC, true,  false, MFX_RATECONTROL_ICQ, 0, false, false, false));
        show("HEVC P010 HDR10 (PQ+SEI)",  TestFeatureCase(loader, a, MFX_CODEC_HEVC, true,  true,  MFX_RATECONTROL_ICQ, 0, false, false, false));
        show("HEVC CBR + LA=30 (VDENC)",  TestFeatureCase(loader, a, MFX_CODEC_HEVC, false, false, MFX_RATECONTROL_CBR, 30, false, false, false));
        show("HEVC ICQ + ROI",            TestFeatureCase(loader, a, MFX_CODEC_HEVC, false, false, MFX_RATECONTROL_ICQ, 0, true, false, false));
        show("HEVC CBR + Drained Reset",  TestFeatureCase(loader, a, MFX_CODEC_HEVC, false, false, MFX_RATECONTROL_CBR, 0, false, true, false));
        show("AVC  NV12 ICQ",             TestFeatureCase(loader, a, MFX_CODEC_AVC,  false, false, MFX_RATECONTROL_ICQ, 0, false, false, false));
        show("AVC  CBR + LA=30 (VDENC)",  TestFeatureCase(loader, a, MFX_CODEC_AVC,  false, false, MFX_RATECONTROL_CBR, 30, false, false, false));
        show("AV1  NV12 ICQ",             TestFeatureCase(loader, a, MFX_CODEC_AV1,  false, false, MFX_RATECONTROL_ICQ, 0, false, false, false));
        show("AV1  P010 HDR10",           TestFeatureCase(loader, a, MFX_CODEC_AV1,  true,  true,  MFX_RATECONTROL_ICQ, 0, false, false, false));
    }

    MFXUnload(loader);
    return 0;
}
