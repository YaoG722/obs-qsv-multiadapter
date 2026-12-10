#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <vpl/mfx.h>

#include <algorithm>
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
    uint64_t v = 0;
    std::memcpy(&v, luid, 8);
    return v;
}

static const char *StatusStr(mfxStatus sts) {
    switch (sts) {
    case MFX_ERR_NONE: return "MFX_ERR_NONE";
    case MFX_ERR_UNKNOWN: return "MFX_ERR_UNKNOWN";
    case MFX_ERR_NULL_PTR: return "MFX_ERR_NULL_PTR";
    case MFX_ERR_UNSUPPORTED: return "MFX_ERR_UNSUPPORTED";
    case MFX_ERR_MEMORY_ALLOC: return "MFX_ERR_MEMORY_ALLOC";
    case MFX_ERR_NOT_ENOUGH_BUFFER: return "MFX_ERR_NOT_ENOUGH_BUFFER";
    case MFX_ERR_INVALID_HANDLE: return "MFX_ERR_INVALID_HANDLE";
    case MFX_ERR_LOCK_MEMORY: return "MFX_ERR_LOCK_MEMORY";
    case MFX_ERR_NOT_INITIALIZED: return "MFX_ERR_NOT_INITIALIZED";
    case MFX_ERR_NOT_FOUND: return "MFX_ERR_NOT_FOUND";
    case MFX_ERR_MORE_DATA: return "MFX_ERR_MORE_DATA";
    case MFX_ERR_MORE_SURFACE: return "MFX_ERR_MORE_SURFACE";
    case MFX_ERR_ABORTED: return "MFX_ERR_ABORTED";
    case MFX_ERR_DEVICE_LOST: return "MFX_ERR_DEVICE_LOST";
    case MFX_ERR_INCOMPATIBLE_VIDEO_PARAM: return "MFX_ERR_INCOMPATIBLE_VIDEO_PARAM";
    case MFX_ERR_INVALID_VIDEO_PARAM: return "MFX_ERR_INVALID_VIDEO_PARAM";
    case MFX_ERR_UNDEFINED_BEHAVIOR: return "MFX_ERR_UNDEFINED_BEHAVIOR";
    case MFX_ERR_DEVICE_FAILED: return "MFX_ERR_DEVICE_FAILED";
    case MFX_ERR_MORE_BITSTREAM: return "MFX_ERR_MORE_BITSTREAM";
    case MFX_WRN_IN_EXECUTION: return "MFX_WRN_IN_EXECUTION";
    case MFX_WRN_DEVICE_BUSY: return "MFX_WRN_DEVICE_BUSY";
    case MFX_WRN_VIDEO_PARAM_CHANGED: return "MFX_WRN_VIDEO_PARAM_CHANGED";
    case MFX_WRN_PARTIAL_ACCELERATION: return "MFX_WRN_PARTIAL_ACCELERATION";
    case MFX_WRN_INCOMPATIBLE_VIDEO_PARAM: return "MFX_WRN_INCOMPATIBLE_VIDEO_PARAM";
    case MFX_WRN_VALUE_NOT_CHANGED: return "MFX_WRN_VALUE_NOT_CHANGED";
    case MFX_WRN_OUT_OF_RANGE: return "MFX_WRN_OUT_OF_RANGE";
    default: return "MFX_OTHER";
    }
}

struct DxgiAdapterEntry {
    UINT dxgiIndex = 0;
    DXGI_ADAPTER_DESC1 desc{};
    uint64_t luid64 = 0;
};

static std::vector<DxgiAdapterEntry> EnumerateDxgi() {
    std::vector<DxgiAdapterEntry> out;
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        std::printf("CreateDXGIFactory1 failed: 0x%08lx\n", hr);
        return out;
    }

    std::printf("=== 1. DXGI Adapters (EnumAdapters1) ===\n");
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) break;

        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        uint64_t luid64 = LuidToU64(desc.AdapterLuid);

        char nameUtf8[256]{};
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nameUtf8, sizeof(nameUtf8), nullptr, nullptr);

        std::printf("  [%u] %s\n", i, nameUtf8);
        std::printf("      Vendor=0x%04X Device=0x%04X SubSys=0x%08X Rev=0x%02X Flags=0x%X\n",
                    desc.VendorId, desc.DeviceId, desc.SubSysId, desc.Revision, desc.Flags);
        std::printf("      LUID=0x%016" PRIX64 " (High=%ld Low=0x%08lX) DedVRAM=%.1f MiB Shared=%.1f MiB\n",
                    luid64, desc.AdapterLuid.HighPart, desc.AdapterLuid.LowPart,
                    desc.DedicatedVideoMemory / (1024.0 * 1024.0),
                    desc.SharedSystemMemory / (1024.0 * 1024.0));

        // Enumerate outputs attached
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od{};
            output->GetDesc(&od);
            char oname[128]{};
            WideCharToMultiByte(CP_UTF8, 0, od.DeviceName, -1, oname, sizeof(oname), nullptr, nullptr);
            std::printf("      Output[%u]: %s Attached=%d Rect=(%ld,%ld,%ld,%ld)\n",
                        o, oname, od.AttachedToDesktop,
                        od.DesktopCoordinates.left, od.DesktopCoordinates.top,
                        od.DesktopCoordinates.right, od.DesktopCoordinates.bottom);
        }

        out.push_back({i, desc, luid64});
    }
    return out;
}

struct VplImplEntry {
    mfxU32 enumIdx = 0;
    mfxU16 apiMajor = 0;
    mfxU16 apiMinor = 0;
    mfxU32 vendorId = 0;
    mfxU16 deviceId = 0;
    mfxU16 mediaAdapterType = 0;
    bool luidValid = false;
    uint64_t luid64 = 0;
    mfxU8 rawLuid[8]{};
    mfxU32 pciDomain = 0, pciBus = 0, pciDevice = 0, pciFunction = 0;
    bool encAvc = false, encHevc = false, encAv1 = false, encVp9 = false;
    std::string implName;
    std::string implPath;
};

static std::vector<VplImplEntry> EnumerateVpl() {
    std::vector<VplImplEntry> out;
    std::printf("\n=== 2. Intel VPL Implementations (HARDWARE + Vendor 0x8086 + D3D11) ===\n");
    mfxLoader loader = MFXLoad();
    if (!loader) {
        std::printf("MFXLoad failed!\n");
        return out;
    }

    auto addFilterU32 = [&](const char *name, mfxU32 val) {
        mfxConfig cfg = MFXCreateConfig(loader);
        mfxVariant v{};
        v.Type = MFX_VARIANT_TYPE_U32;
        v.Data.U32 = val;
        mfxStatus s = MFXSetConfigFilterProperty(cfg, reinterpret_cast<const mfxU8 *>(name), v);
        if (s != MFX_ERR_NONE) {
            std::printf("  Filter %s failed: %d (%s)\n", name, s, StatusStr(s));
        }
    };

    addFilterU32("mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    addFilterU32("mfxImplDescription.VendorID", 0x8086);
    addFilterU32("mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);

    for (mfxU32 i = 0;; ++i) {
        mfxImplDescription *idesc = nullptr;
        mfxStatus sts = MFXEnumImplementations(loader, i, MFX_IMPLCAPS_IMPLDESCSTRUCTURE,
                                               reinterpret_cast<mfxHDL *>(&idesc));
        if (sts == MFX_ERR_NOT_FOUND) break;
        if (sts != MFX_ERR_NONE || !idesc) {
            std::printf("  Impl[%u]: MFXEnumImplementations(IMPLDESC) failed: %d (%s)\n", i, sts, StatusStr(sts));
            continue;
        }

        VplImplEntry e{};
        e.enumIdx = i;
        e.apiMajor = idesc->ApiVersion.Major;
        e.apiMinor = idesc->ApiVersion.Minor;
        e.vendorId = idesc->VendorID;
        e.mediaAdapterType = idesc->Dev.MediaAdapterType;
        e.implName = idesc->ImplName;

        for (mfxU32 c = 0; c < idesc->Enc.NumCodecs; ++c) {
            mfxU32 cid = idesc->Enc.Codecs[c].CodecID;
            if (cid == MFX_CODEC_AVC) e.encAvc = true;
            if (cid == MFX_CODEC_HEVC) e.encHevc = true;
            if (cid == MFX_CODEC_AV1) e.encAv1 = true;
            if (cid == MFX_CODEC_VP9) e.encVp9 = true;
        }

        mfxChar *pathStr = nullptr;
        if (MFXEnumImplementations(loader, i, MFX_IMPLCAPS_IMPLPATH, reinterpret_cast<mfxHDL *>(&pathStr)) == MFX_ERR_NONE && pathStr) {
            e.implPath = pathStr;
            MFXDispReleaseImplDescription(loader, pathStr);
        }

        mfxExtendedDeviceId *extId = nullptr;
        if (MFXEnumImplementations(loader, i, MFX_IMPLCAPS_DEVICE_ID_EXTENDED, reinterpret_cast<mfxHDL *>(&extId)) == MFX_ERR_NONE && extId) {
            e.deviceId = extId->DeviceID;
            e.luidValid = (extId->LUIDValid != 0);
            std::memcpy(e.rawLuid, extId->DeviceLUID, 8);
            e.luid64 = MfxLuidToU64(extId->DeviceLUID);
            e.pciDomain = extId->PCIDomain;
            e.pciBus = extId->PCIBus;
            e.pciDevice = extId->PCIDevice;
            e.pciFunction = extId->PCIFunction;
            MFXDispReleaseImplDescription(loader, extId);
        }

        std::printf("  VPL[%u] ImplName=%s Api=%u.%u Vendor=0x%04X Device=0x%04X AdapterType=%s\n",
                    i, e.implName.c_str(), e.apiMajor, e.apiMinor, e.vendorId, e.deviceId,
                    e.mediaAdapterType == MFX_MEDIA_DISCRETE ? "DISCRETE" :
                    (e.mediaAdapterType == MFX_MEDIA_INTEGRATED ? "INTEGRATED" : "UNKNOWN"));
        std::printf("      LUIDValid=%d DeviceLUID=0x%016" PRIX64 " PCI=%04x:%02x:%02x.%x\n",
                    e.luidValid ? 1 : 0, e.luid64, e.pciDomain, e.pciBus, e.pciDevice, e.pciFunction);
        std::printf("      Encoders: AVC=%d HEVC=%d AV1=%d VP9=%d\n",
                    e.encAvc, e.encHevc, e.encAv1, e.encVp9);
        std::printf("      Path: %s\n", e.implPath.c_str());

        MFXDispReleaseImplDescription(loader, idesc);
        out.push_back(e);
    }

    MFXUnload(loader);
    return out;
}

static bool CreateD3D11ForLuid(uint64_t targetLuid, ComPtr<ID3D11Device> &deviceOut, ComPtr<ID3D11DeviceContext> &ctxOut,
                               UINT &dxgiIdxOut, uint64_t &verifiedLuidOut) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) break;

        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (LuidToU64(desc.AdapterLuid) != targetLuid) continue;

        D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL outLevel{};
        UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                               levels, _countof(levels), D3D11_SDK_VERSION,
                               &deviceOut, &outLevel, &ctxOut);
        if (FAILED(hr)) {
            std::printf("    D3D11CreateDevice failed on dxgi[%u]: 0x%08lx\n", i, hr);
            return false;
        }

        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(ctxOut.As(&mt))) {
            mt->SetMultithreadProtected(TRUE);
        }

        // Verify back from created device
        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> backAdapter;
        DXGI_ADAPTER_DESC backDesc{};
        deviceOut.As(&dxgiDev);
        dxgiDev->GetAdapter(&backAdapter);
        backAdapter->GetDesc(&backDesc);

        dxgiIdxOut = i;
        verifiedLuidOut = LuidToU64(backDesc.AdapterLuid);
        return true;
    }
    return false;
}

enum class MemMode {
    SysMem,              // MFX_IOPATTERN_IN_SYSTEM_MEMORY + D3D11 SetHandle
    VplInternalVidMem,   // MFX_IOPATTERN_IN_VIDEO_MEMORY + MFXMemory_GetSurfaceForEncode + Map/Unmap
};

struct BenchConfig {
    const char *label;
    uint64_t luid64;
    mfxU8 rawLuid[8];
    UINT dxgiIndex;
    bool filterByLuid; // true = DeviceLUID, false = DXGIAdapterIndex
    MemMode memMode;
    mfxU16 lowPower;   // MFX_CODINGOPTION_UNKNOWN / ON / OFF
    int numFrames;
    const char *dumpHevcPath; // optional
    int copyTrial = 0; // 1 = row-first ABBA, 2 = plane-first BAAB
};

struct BenchResult {
    bool ok = false;
    mfxStatus lastSts = MFX_ERR_NONE;
    mfxU16 actualLowPower = 0;
    mfxU16 actualTargetUsage = 0;
    mfxU16 actualAsyncDepth = 0;
    mfxU16 platformCodeName = 0;
    mfxU16 mediaAdapterType = 0;
    mfxU16 apiMajor = 0, apiMinor = 0;
    uint64_t verifiedD3DLuid = 0;
    int encodedPackets = 0;
    int keyFrames = 0;
    int bFrames = 0;
    size_t totalBytes = 0;
    size_t headerBytes = 0;
    double initMs = 0.0;
    double encodeTotalMs = 0.0;
    double avgCopyMs = 0.0;
    double fps = 0.0;
};

static void FillSyntheticNV12(std::vector<uint8_t> &yBuf, std::vector<uint8_t> &uvBuf,
                              uint32_t w, uint32_t h, int frameIdx) {
    // Fast moving gradient + checkerboard pattern so encoder actually works (not trivial all-zero!)
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = yBuf.data() + y * w;
        uint8_t base = static_cast<uint8_t>(16 + ((y + frameIdx * 7) & 0x7F));
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t block = (((x >> 5) + (y >> 5) + frameIdx) & 1) ? 40 : 0;
            row[x] = static_cast<uint8_t>(base + ((x >> 3) & 0x3F) + block);
        }
    }
    uint32_t uvH = h / 2;
    for (uint32_t y = 0; y < uvH; ++y) {
        uint8_t *row = uvBuf.data() + y * w;
        uint8_t uVal = static_cast<uint8_t>(96 + ((y + frameIdx * 3) & 0x3F));
        uint8_t vVal = static_cast<uint8_t>(160 - ((y + frameIdx * 2) & 0x3F));
        for (uint32_t x = 0; x < w; x += 2) {
            row[x] = uVal;
            row[x + 1] = vVal;
        }
    }
}

static BenchResult RunEncodeTest(const BenchConfig &cfg) {
    BenchResult res{};
    constexpr uint32_t W = 2560;
    constexpr uint32_t H = 1440;
    constexpr uint32_t ALIGN_W = (W + 15) & ~15u;
    constexpr uint32_t ALIGN_H = (H + 15) & ~15u;

    auto tInitStart = std::chrono::steady_clock::now();

    ComPtr<ID3D11Device> d3dDev;
    ComPtr<ID3D11DeviceContext> d3dCtx;
    UINT actualDxgiIdx = 0;
    if (!CreateD3D11ForLuid(cfg.luid64, d3dDev, d3dCtx, actualDxgiIdx, res.verifiedD3DLuid)) {
        res.lastSts = MFX_ERR_DEVICE_FAILED;
        return res;
    }

    mfxLoader loader = MFXLoad();
    if (!loader) {
        res.lastSts = MFX_ERR_UNKNOWN;
        return res;
    }

    auto setU32 = [&](const char *k, mfxU32 val) {
        mfxConfig c = MFXCreateConfig(loader);
        mfxVariant v{};
        v.Type = MFX_VARIANT_TYPE_U32;
        v.Data.U32 = val;
        return MFXSetConfigFilterProperty(c, reinterpret_cast<const mfxU8 *>(k), v);
    };

    setU32("mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    setU32("mfxImplDescription.VendorID", 0x8086);
    setU32("mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    setU32("mfxImplDescription.mfxEncoderDescription.encoder.CodecID", MFX_CODEC_HEVC);

    if (cfg.filterByLuid) {
        mfxConfig c = MFXCreateConfig(loader);
        mfxVariant v{};
        v.Type = MFX_VARIANT_TYPE_PTR;
        v.Data.Ptr = const_cast<mfxU8 *>(cfg.rawLuid);
        mfxStatus fs = MFXSetConfigFilterProperty(c, reinterpret_cast<const mfxU8 *>("mfxExtendedDeviceId.DeviceLUID"), v);
        if (fs != MFX_ERR_NONE) {
            std::printf("    [%s] DeviceLUID filter set failed: %d (%s)\n", cfg.label, fs, StatusStr(fs));
            MFXUnload(loader);
            res.lastSts = fs;
            return res;
        }
    } else {
        setU32("DXGIAdapterIndex", cfg.dxgiIndex);
    }

    mfxSession session = nullptr;
    mfxStatus sts = MFXCreateSession(loader, 0, &session);
    if (sts != MFX_ERR_NONE) {
        std::printf("    [%s] MFXCreateSession failed: %d (%s)\n", cfg.label, sts, StatusStr(sts));
        MFXUnload(loader);
        res.lastSts = sts;
        return res;
    }

    mfxVersion ver{};
    MFXQueryVersion(session, &ver);
    res.apiMajor = ver.Major;
    res.apiMinor = ver.Minor;

    sts = MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, d3dDev.Get());
    if (sts != MFX_ERR_NONE) {
        std::printf("    [%s] SetHandle(D3D11) failed: %d (%s)\n", cfg.label, sts, StatusStr(sts));
        MFXClose(session);
        MFXUnload(loader);
        res.lastSts = sts;
        return res;
    }

    mfxPlatform plat{};
    MFXVideoCORE_QueryPlatform(session, &plat);
    res.platformCodeName = plat.CodeName;
    res.mediaAdapterType = plat.MediaAdapterType;

    // Configure HEVC 2560x1440@60 ICQ=28 TU4 B=2 GOP=120 NV12 Rec709 Partial
    mfxVideoParam encParams{};
    encParams.mfx.CodecId = MFX_CODEC_HEVC;
    encParams.mfx.CodecProfile = MFX_PROFILE_HEVC_MAIN;
    encParams.mfx.TargetUsage = MFX_TARGETUSAGE_BALANCED; // TU4
    encParams.mfx.RateControlMethod = MFX_RATECONTROL_ICQ;
    encParams.mfx.ICQQuality = 28;
    encParams.mfx.GopPicSize = 120;
    encParams.mfx.GopRefDist = 3; // 2 B-frames
    encParams.mfx.IdrInterval = 1;
    encParams.mfx.NumSlice = 0;
    encParams.mfx.LowPower = cfg.lowPower;
    encParams.AsyncDepth = 4;
    encParams.IOPattern = (cfg.memMode == MemMode::SysMem)
                              ? MFX_IOPATTERN_IN_SYSTEM_MEMORY
                              : MFX_IOPATTERN_IN_VIDEO_MEMORY;

    encParams.mfx.FrameInfo.FourCC = MFX_FOURCC_NV12;
    encParams.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
    encParams.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
    encParams.mfx.FrameInfo.FrameRateExtN = 60;
    encParams.mfx.FrameInfo.FrameRateExtD = 1;
    encParams.mfx.FrameInfo.Width = ALIGN_W;
    encParams.mfx.FrameInfo.Height = ALIGN_H;
    encParams.mfx.FrameInfo.CropX = 0;
    encParams.mfx.FrameInfo.CropY = 0;
    encParams.mfx.FrameInfo.CropW = W;
    encParams.mfx.FrameInfo.CropH = H;

    mfxExtCodingOption2 co2{};
    co2.Header.BufferId = MFX_EXTBUFF_CODING_OPTION2;
    co2.Header.BufferSz = sizeof(co2);
    co2.BRefType = MFX_B_REF_PYRAMID;

    mfxExtVideoSignalInfo vsi{};
    vsi.Header.BufferId = MFX_EXTBUFF_VIDEO_SIGNAL_INFO;
    vsi.Header.BufferSz = sizeof(vsi);
    vsi.VideoFormat = 5;
    vsi.VideoFullRange = 0;
    vsi.ColourDescriptionPresent = 1;
    vsi.ColourPrimaries = 1;
    vsi.TransferCharacteristics = 1;
    vsi.MatrixCoefficients = 1;

    mfxExtBuffer *extBufs[] = {&co2.Header, &vsi.Header};
    encParams.ExtParam = extBufs;
    encParams.NumExtParam = 2;

    mfxStatus qSts = MFXVideoENCODE_Query(session, &encParams, &encParams);
    if (qSts < MFX_ERR_NONE) {
        std::printf("    [%s] Query failed: %d (%s)\n", cfg.label, qSts, StatusStr(qSts));
        MFXClose(session);
        MFXUnload(loader);
        res.lastSts = qSts;
        return res;
    }

    sts = MFXVideoENCODE_Init(session, &encParams);
    if (sts < MFX_ERR_NONE) {
        std::printf("    [%s] Init failed: %d (%s)\n", cfg.label, sts, StatusStr(sts));
        MFXClose(session);
        MFXUnload(loader);
        res.lastSts = sts;
        return res;
    }

    // Query actual params + VPS/SPS/PPS
    mfxVideoParam actual{};
    mfxU8 vps[256]{}, sps[256]{}, pps[256]{};
    mfxExtCodingOptionVPS optVps{};
    optVps.Header.BufferId = MFX_EXTBUFF_CODING_OPTION_VPS;
    optVps.Header.BufferSz = sizeof(optVps);
    optVps.VPSBuffer = vps;
    optVps.VPSBufSize = sizeof(vps);

    mfxExtCodingOptionSPSPPS optSpsPps{};
    optSpsPps.Header.BufferId = MFX_EXTBUFF_CODING_OPTION_SPSPPS;
    optSpsPps.Header.BufferSz = sizeof(optSpsPps);
    optSpsPps.SPSBuffer = sps;
    optSpsPps.SPSBufSize = sizeof(sps);
    optSpsPps.PPSBuffer = pps;
    optSpsPps.PPSBufSize = sizeof(pps);

    mfxExtBuffer *hdrBufs[] = {&optVps.Header, &optSpsPps.Header};
    actual.ExtParam = hdrBufs;
    actual.NumExtParam = 2;

    sts = MFXVideoENCODE_GetVideoParam(session, &actual);
    if (sts < MFX_ERR_NONE) {
        std::printf("    [%s] GetVideoParam failed: %d (%s)\n", cfg.label, sts, StatusStr(sts));
        MFXVideoENCODE_Close(session);
        MFXClose(session);
        MFXUnload(loader);
        res.lastSts = sts;
        return res;
    }

    res.actualLowPower = actual.mfx.LowPower;
    res.actualTargetUsage = actual.mfx.TargetUsage;
    res.actualAsyncDepth = actual.AsyncDepth;
    res.headerBytes = optVps.VPSBufSize + optSpsPps.SPSBufSize + optSpsPps.PPSBufSize;

    // Prepare SysMem pool if MemMode::SysMem
    std::vector<std::vector<uint8_t>> sysStorage;
    std::vector<mfxFrameSurface1> sysSurfaces;
    if (cfg.memMode == MemMode::SysMem) {
        mfxFrameAllocRequest req{};
        MFXVideoENCODE_QueryIOSurf(session, &encParams, &req);
        int poolN = req.NumFrameSuggested + actual.AsyncDepth;
        uint32_t pitch = (ALIGN_W + 31) & ~31u;
        uint32_t surfBytes = pitch * ALIGN_H * 3 / 2;
        sysStorage.resize(poolN);
        sysSurfaces.resize(poolN);
        for (int i = 0; i < poolN; ++i) {
            sysStorage[i].resize(surfBytes, 0);
            std::memset(&sysSurfaces[i], 0, sizeof(mfxFrameSurface1));
            sysSurfaces[i].Info = encParams.mfx.FrameInfo;
            sysSurfaces[i].Data.Y = sysStorage[i].data();
            sysSurfaces[i].Data.U = sysStorage[i].data() + pitch * ALIGN_H;
            sysSurfaces[i].Data.V = sysSurfaces[i].Data.U + 1;
            sysSurfaces[i].Data.Pitch = static_cast<mfxU16>(pitch);
        }
    }

    // Prepare async task ring
    struct TaskSlot {
        std::vector<uint8_t> bsBuf;
        mfxBitstream bs{};
        mfxSyncPoint syncp = nullptr;
    };
    const int poolSize = std::max<int>(4, actual.AsyncDepth);
    const size_t bsCap = std::max<size_t>(4 * 1024 * 1024, static_cast<size_t>(actual.mfx.BufferSizeInKB) * 1000);
    std::vector<TaskSlot> tasks(poolSize);
    for (auto &t : tasks) {
        t.bsBuf.resize(bsCap);
        t.bs.Data = t.bsBuf.data();
        t.bs.MaxLength = static_cast<mfxU32>(bsCap);
    }

    auto tInitEnd = std::chrono::steady_clock::now();
    res.initMs = std::chrono::duration<double, std::milli>(tInitEnd - tInitStart).count();

    // Prepare 4 pre-generated synthetic NV12 source frames so generation doesn't distort encode timing
    std::vector<std::vector<uint8_t>> srcY(4, std::vector<uint8_t>(W * H));
    std::vector<std::vector<uint8_t>> srcUV(4, std::vector<uint8_t>(W * (H / 2)));
    for (int i = 0; i < 4; ++i) FillSyntheticNV12(srcY[i], srcUV[i], W, H, i);

    std::ofstream dumpFile;
    if (cfg.dumpHevcPath) {
        dumpFile.open(cfg.dumpHevcPath, std::ios::binary);
    }

    int head = 0;
    int tail = 0;
    int inFlight = 0;
    double copyTotalMs = 0.0;

    using Clock = std::chrono::steady_clock;
    struct Sample {
        int count = 0;
        Clock::duration map{}, copy{}, unmap{};
    };
    Sample samples[2]{};

    auto consumeHead = [&]() -> mfxStatus {
        auto &slot = tasks[head];
        mfxStatus s = MFXVideoCORE_SyncOperation(session, slot.syncp, 60000);
        if (s == MFX_ERR_NONE) {
            res.encodedPackets++;
            res.totalBytes += slot.bs.DataLength;
            if (slot.bs.FrameType & MFX_FRAMETYPE_IDR) res.keyFrames++;
            if (slot.bs.FrameType & MFX_FRAMETYPE_B) res.bFrames++;
            if (dumpFile.is_open() && slot.bs.DataLength > 0) {
                dumpFile.write(reinterpret_cast<const char *>(slot.bs.Data + slot.bs.DataOffset), slot.bs.DataLength);
            }
        }
        slot.bs.DataLength = 0;
        slot.bs.DataOffset = 0;
        slot.syncp = nullptr;
        head = (head + 1) % poolSize;
        inFlight--;
        return s;
    };

    auto tEncStart = std::chrono::steady_clock::now();

    bool failed = false;
    for (int f = 0; f < cfg.numFrames; ++f) {
        if (inFlight == poolSize) {
            sts = consumeHead();
            if (sts != MFX_ERR_NONE) { failed = true; break; }
        }

        mfxFrameSurface1 *surf = nullptr;
        bool needVplRelease = false;

        if (cfg.memMode == MemMode::SysMem) {
            int freeIdx = -1;
            while (freeIdx < 0) {
                for (int i = 0; i < static_cast<int>(sysSurfaces.size()); ++i) {
                    if (!sysSurfaces[i].Data.Locked) { freeIdx = i; break; }
                }
                if (freeIdx < 0 && inFlight > 0) {
                    sts = consumeHead();
                    if (sts != MFX_ERR_NONE) { failed = true; break; }
                } else if (freeIdx < 0) {
                    Sleep(1);
                }
            }
            if (failed) break;
            surf = &sysSurfaces[freeIdx];
        } else {
            sts = MFXMemory_GetSurfaceForEncode(session, &surf);
            if (sts != MFX_ERR_NONE || !surf) {
                std::printf("    [%s] GetSurfaceForEncode failed: %d (%s)\n", cfg.label, sts, StatusStr(sts));
                failed = true;
                break;
            }
            needVplRelease = true;
        }

        auto tCopy0 = std::chrono::steady_clock::now();
        if (needVplRelease) {
            sts = surf->FrameInterface->Map(surf, MFX_MAP_WRITE);
            if (sts != MFX_ERR_NONE) {
                std::printf("    [%s] FrameInterface->Map(WRITE) failed: %d (%s)\n", cfg.label, sts, StatusStr(sts));
                surf->FrameInterface->Release(surf);
                failed = true;
                break;
            }
        }

        const auto &sy = srcY[f & 3];
        const auto &suv = srcUV[f & 3];
        mfxU32 pitch = surf->Data.Pitch;
        const auto mapped = cfg.copyTrial ? Clock::now() : Clock::time_point{};
        const int block = (f / 16) % 4;
        const bool plane = cfg.copyTrial && ((block == 1 || block == 2) != (cfg.copyTrial == 2));
        if (cfg.copyTrial && pitch != W) {
            std::printf("Copy comparison requires packed pitch, got %u\n", pitch);
            surf->FrameInterface->Unmap(surf);
            surf->FrameInterface->Release(surf);
            failed = true;
            break;
        }
        if (plane) {
            std::memcpy(surf->Data.Y, sy.data(), sy.size());
            std::memcpy(surf->Data.UV, suv.data(), suv.size());
        } else {
            for (uint32_t row = 0; row < H; ++row) {
                std::memcpy(surf->Data.Y + row * pitch, sy.data() + row * W, W);
            }
            for (uint32_t row = 0; row < H / 2; ++row) {
                std::memcpy(surf->Data.UV + row * pitch, suv.data() + row * W, W);
            }
        }
        const auto copied = cfg.copyTrial ? Clock::now() : Clock::time_point{};
        surf->Data.TimeStamp = static_cast<mfxU64>(f) * 1500; // 90kHz / 60fps = 1500 ticks

        if (needVplRelease) {
            sts = surf->FrameInterface->Unmap(surf);
            if (sts != MFX_ERR_NONE) {
                surf->FrameInterface->Release(surf);
                failed = true;
                break;
            }
        }
        auto tCopy1 = std::chrono::steady_clock::now();
        if (cfg.copyTrial && f >= 64) {
            auto &sample = samples[plane];
            ++sample.count;
            sample.map += mapped - tCopy0;
            sample.copy += copied - mapped;
            sample.unmap += tCopy1 - copied;
        }
        copyTotalMs += std::chrono::duration<double, std::milli>(tCopy1 - tCopy0).count();

        auto &slot = tasks[tail];
        for (;;) {
            sts = MFXVideoENCODE_EncodeFrameAsync(session, nullptr, surf, &slot.bs, &slot.syncp);
            if (sts == MFX_WRN_DEVICE_BUSY) {
                Sleep(1);
                continue;
            }
            break;
        }

        if (needVplRelease) {
            surf->FrameInterface->Release(surf);
        }

        if (sts == MFX_ERR_MORE_DATA) {
            continue;
        }
        if (sts < MFX_ERR_NONE) {
            std::printf("    [%s] EncodeFrameAsync(frame=%d) failed: %d (%s)\n", cfg.label, f, sts, StatusStr(sts));
            failed = true;
            break;
        }

        if (slot.syncp) {
            tail = (tail + 1) % poolSize;
            inFlight++;
        }
    }

    // Drain delayed frames (EOS)
    if (!failed) {
        for (;;) {
            if (inFlight == poolSize) {
                sts = consumeHead();
                if (sts != MFX_ERR_NONE) { failed = true; break; }
            }
            auto &slot = tasks[tail];
            sts = MFXVideoENCODE_EncodeFrameAsync(session, nullptr, nullptr, &slot.bs, &slot.syncp);
            if (sts == MFX_WRN_DEVICE_BUSY) { Sleep(1); continue; }
            if (sts == MFX_ERR_MORE_DATA) break;
            if (sts < MFX_ERR_NONE) { failed = true; break; }
            if (slot.syncp) {
                tail = (tail + 1) % poolSize;
                inFlight++;
            }
        }
        while (!failed && inFlight > 0) {
            sts = consumeHead();
            if (sts != MFX_ERR_NONE) { failed = true; break; }
        }
    }

    auto tEncEnd = std::chrono::steady_clock::now();
    res.encodeTotalMs = std::chrono::duration<double, std::milli>(tEncEnd - tEncStart).count();
    res.avgCopyMs = cfg.numFrames > 0 ? (copyTotalMs / cfg.numFrames) : 0.0;
    res.fps = (res.encodeTotalMs > 0.0) ? (res.encodedPackets * 1000.0 / res.encodeTotalMs) : 0.0;

    // Clean teardown in strict order: ENCODE_Close -> MFXClose -> Release D3D -> MFXUnload
    MFXVideoENCODE_Close(session);
    MFXClose(session);
    d3dCtx.Reset();
    d3dDev.Reset();
    MFXUnload(loader);

    res.ok = !failed && (res.encodedPackets == cfg.numFrames) && (res.totalBytes > 0);
    if (cfg.copyTrial && res.ok) {
        for (int i = 0; i < 2; ++i) {
            const auto &s = samples[i];
            auto us = [&](Clock::duration d) {
                return std::chrono::duration<double, std::micro>(d).count() / s.count;
            };
            std::printf("trial=%d %s n=%d mean us map=%.1f copy=%.1f unmap=%.1f\n",
                        cfg.copyTrial, i ? "plane" : "row", s.count, us(s.map), us(s.copy), us(s.unmap));
        }
    }
    res.lastSts = sts;
    return res;
}

static void PrintBenchResult(const BenchConfig &cfg, const BenchResult &r) {
    const char *lpStr = (r.actualLowPower == MFX_CODINGOPTION_ON) ? "ON" :
                        (r.actualLowPower == MFX_CODINGOPTION_OFF) ? "OFF" : "UNKNOWN";
    std::printf("  [%s] %s | API=%u.%u Plat=%u Type=%s D3DLUID=0x%016" PRIX64 "\n",
                cfg.label, r.ok ? "PASS" : "FAIL",
                r.apiMajor, r.apiMinor, r.platformCodeName,
                r.mediaAdapterType == MFX_MEDIA_DISCRETE ? "dGPU" : "iGPU",
                r.verifiedD3DLuid);
    std::printf("      Actual: LowPower=%s TU=%u Async=%u | Init=%.1fms | Encode=%.1fms (%.1f fps) | AvgCopy=%.2fms/f\n",
                lpStr, r.actualTargetUsage, r.actualAsyncDepth,
                r.initMs, r.encodeTotalMs, r.fps, r.avgCopyMs);
    std::printf("      Output: pkts=%d/%d IDR=%d B=%d bytes=%zu hdr=%zu lastSts=%d(%s)\n",
                r.encodedPackets, cfg.numFrames, r.keyFrames, r.bFrames, r.totalBytes, r.headerBytes,
                r.lastSts, StatusStr(r.lastSts));
}

int main(int argc, char **argv) {
    auto dxgi = EnumerateDxgi();
    auto vpls = EnumerateVpl();

    if (vpls.empty()) {
        std::printf("\nNo VPL hardware implementations found!\n");
        return 1;
    }

    // Map each VPL impl to first matching DXGI adapter index by LUID
    auto findDxgiForLuid = [&](uint64_t luid) -> UINT {
        for (const auto &d : dxgi) {
            if (d.luid64 == luid) return d.dxgiIndex;
        }
        return 0xFFFFFFFF;
    };

    if (argc == 2 && std::strcmp(argv[1], "--copy-trial") == 0) {
        int runs = 0;
        for (const auto &v : vpls) {
            if (!v.encHevc) continue;
            for (int trial : {1, 2}) {
                BenchConfig c{"mapped NV12 copy", v.luid64, {}, findDxgiForLuid(v.luid64),
                              true, MemMode::VplInternalVidMem, MFX_CODINGOPTION_ON, 320, nullptr, trial};
                std::memcpy(c.rawLuid, v.rawLuid, 8);
                const auto r = RunEncodeTest(c);
                PrintBenchResult(c, r);
                if (!r.ok || r.verifiedD3DLuid != v.luid64) return 1;
                ++runs;
            }
        }
        return runs ? 0 : 1;
    }

    std::printf("\n=== 3. Multi-Adapter HEVC 2560x1440@60 ICQ=28 TU4 B=2 NV12 Matrix ===\n");
    for (const auto &v : vpls) {
        if (!v.encHevc) {
            std::printf("  Skipping VPL[%u] (no HEVC)\n", v.enumIdx);
            continue;
        }
        UINT dxgiIdx = findDxgiForLuid(v.luid64);
        const char *tag = (v.mediaAdapterType == MFX_MEDIA_DISCRETE) ? "B580" : "UHD770";

        std::string dumpPath = std::string("out_") + tag + ".h265";

        // Test 1: DeviceLUID + VPL Internal VidMem (GetSurfaceForEncode + Map) + LowPower=UNKNOWN
        {
            std::string lbl = std::string(tag) + " LUID + VplIntVidMem + LP=AUTO";
            BenchConfig c{lbl.c_str(), v.luid64, {}, dxgiIdx, true, MemMode::VplInternalVidMem, MFX_CODINGOPTION_UNKNOWN, 120, dumpPath.c_str()};
            std::memcpy(c.rawLuid, v.rawLuid, 8);
            auto r = RunEncodeTest(c);
            PrintBenchResult(c, r);
        }
        // Test 2: DeviceLUID + VPL Internal VidMem + LowPower=ON (VDENC)
        {
            std::string lbl = std::string(tag) + " LUID + VplIntVidMem + LP=ON";
            BenchConfig c{lbl.c_str(), v.luid64, {}, dxgiIdx, true, MemMode::VplInternalVidMem, MFX_CODINGOPTION_ON, 120, nullptr};
            std::memcpy(c.rawLuid, v.rawLuid, 8);
            auto r = RunEncodeTest(c);
            PrintBenchResult(c, r);
        }
        // Test 3: DeviceLUID + VPL Internal VidMem + LowPower=OFF (VME)
        {
            std::string lbl = std::string(tag) + " LUID + VplIntVidMem + LP=OFF";
            BenchConfig c{lbl.c_str(), v.luid64, {}, dxgiIdx, true, MemMode::VplInternalVidMem, MFX_CODINGOPTION_OFF, 120, nullptr};
            std::memcpy(c.rawLuid, v.rawLuid, 8);
            auto r = RunEncodeTest(c);
            PrintBenchResult(c, r);
        }
        // Test 4: DeviceLUID + SysMem (MFX_IOPATTERN_IN_SYSTEM_MEMORY) + LP=ON
        {
            std::string lbl = std::string(tag) + " LUID + SysMem + LP=ON";
            BenchConfig c{lbl.c_str(), v.luid64, {}, dxgiIdx, true, MemMode::SysMem, MFX_CODINGOPTION_ON, 120, nullptr};
            std::memcpy(c.rawLuid, v.rawLuid, 8);
            auto r = RunEncodeTest(c);
            PrintBenchResult(c, r);
        }
        // Test 5: DXGIAdapterIndex filter cross-check
        if (dxgiIdx != 0xFFFFFFFF) {
            std::string lbl = std::string(tag) + " DXGIIdx(" + std::to_string(dxgiIdx) + ") + VplIntVidMem + LP=ON";
            BenchConfig c{lbl.c_str(), v.luid64, {}, dxgiIdx, false, MemMode::VplInternalVidMem, MFX_CODINGOPTION_ON, 60, nullptr};
            std::memcpy(c.rawLuid, v.rawLuid, 8);
            auto r = RunEncodeTest(c);
            PrintBenchResult(c, r);
        }
    }

    // Test 6: Repeated open/close soak on UHD 770 (20 cycles)
    std::printf("\n=== 4. Repeated Open/Close Soak Test (20 cycles on iGPU) ===\n");
    for (const auto &v : vpls) {
        if (v.mediaAdapterType == MFX_MEDIA_INTEGRATED && v.encHevc) {
            UINT dxgiIdx = findDxgiForLuid(v.luid64);
            int passCount = 0;
            auto t0 = std::chrono::steady_clock::now();
            for (int iter = 0; iter < 20; ++iter) {
                BenchConfig c{"soak", v.luid64, {}, dxgiIdx, true, MemMode::VplInternalVidMem, MFX_CODINGOPTION_ON, 10, nullptr};
                std::memcpy(c.rawLuid, v.rawLuid, 8);
                auto r = RunEncodeTest(c);
                if (r.ok) passCount++;
            }
            auto t1 = std::chrono::steady_clock::now();
            double totalMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::printf("  iGPU Soak: %d/20 passed, total=%.1fms (avg=%.1fms/cycle)\n",
                        passCount, totalMs, totalMs / 20.0);
        }
    }

    // Test 7: Simultaneous Dual-Session (B580 + UHD 770 open at the same time in same process!)
    std::printf("\n=== 5. Simultaneous Dual-GPU Sessions (B580 + UHD 770) ===\n");
    if (vpls.size() >= 2) {
        mfxLoader loaders[2]{};
        mfxSession sessions[2]{};
        ComPtr<ID3D11Device> devs[2];
        ComPtr<ID3D11DeviceContext> ctxs[2];
        bool bothOk = true;
        for (int k = 0; k < 2; ++k) {
            UINT idx = 0;
            uint64_t backLuid = 0;
            if (!CreateD3D11ForLuid(vpls[k].luid64, devs[k], ctxs[k], idx, backLuid)) { bothOk = false; break; }
            loaders[k] = MFXLoad();
            mfxConfig c1 = MFXCreateConfig(loaders[k]);
            mfxVariant v1{}; v1.Type = MFX_VARIANT_TYPE_U32; v1.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
            MFXSetConfigFilterProperty(c1, (const mfxU8 *)"mfxImplDescription.Impl", v1);
            mfxConfig c2 = MFXCreateConfig(loaders[k]);
            mfxVariant v2{}; v2.Type = MFX_VARIANT_TYPE_U32; v2.Data.U32 = MFX_ACCEL_MODE_VIA_D3D11;
            MFXSetConfigFilterProperty(c2, (const mfxU8 *)"mfxImplDescription.AccelerationMode", v2);
            mfxConfig c3 = MFXCreateConfig(loaders[k]);
            mfxVariant v3{}; v3.Type = MFX_VARIANT_TYPE_PTR; v3.Data.Ptr = (mfxHDL)vpls[k].rawLuid;
            MFXSetConfigFilterProperty(c3, (const mfxU8 *)"mfxExtendedDeviceId.DeviceLUID", v3);
            mfxStatus s = MFXCreateSession(loaders[k], 0, &sessions[k]);
            if (s != MFX_ERR_NONE) { std::printf("  Dual[%d] CreateSession failed: %d\n", k, s); bothOk = false; break; }
            s = MFXVideoCORE_SetHandle(sessions[k], MFX_HANDLE_D3D11_DEVICE, devs[k].Get());
            if (s != MFX_ERR_NONE) { std::printf("  Dual[%d] SetHandle failed: %d\n", k, s); bothOk = false; break; }
            mfxPlatform p{};
            MFXVideoCORE_QueryPlatform(sessions[k], &p);
            std::printf("  Dual[%d] OPENED: Plat=%u Type=%s D3DLUID=0x%016" PRIX64 "\n",
                        k, p.CodeName, p.MediaAdapterType == MFX_MEDIA_DISCRETE ? "dGPU" : "iGPU", backLuid);
        }
        std::printf("  Simultaneous Dual-Session Result: %s\n", bothOk ? "PASS" : "FAIL");
        for (int k = 1; k >= 0; --k) {
            if (sessions[k]) MFXClose(sessions[k]);
            ctxs[k].Reset();
            devs[k].Reset();
            if (loaders[k]) MFXUnload(loaders[k]);
        }
    }

    return 0;
}
