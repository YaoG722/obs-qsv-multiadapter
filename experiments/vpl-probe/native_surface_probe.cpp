#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <vpl/mfx.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

namespace {
constexpr mfxU32 kWidth = 2560;
constexpr mfxU32 kHeight = 1440;
constexpr int kFrameCount = 48;
constexpr int kTaskCount = 8;

struct Adapter {
    ComPtr<IDXGIAdapter1> dxgi;
    DXGI_ADAPTER_DESC1 desc{};
    mfxU8 rawLuid[8]{};
    uint64_t luid = 0;
    mfxU32 implIndex = 0;
};

struct Texture {
    ComPtr<ID3D11Texture2D> texture;
};

struct Task {
    std::vector<mfxU8> bytes;
    mfxBitstream bitstream{};
    mfxSyncPoint sync = nullptr;
};

uint64_t LuidValue(const LUID &luid)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(luid.HighPart)) << 32) | luid.LowPart;
}

void AddU32Filter(mfxLoader loader, const char *name, mfxU32 value)
{
    mfxConfig config = MFXCreateConfig(loader);
    mfxVariant variant{};
    variant.Type = MFX_VARIANT_TYPE_U32;
    variant.Data.U32 = value;
    MFXSetConfigFilterProperty(config, reinterpret_cast<const mfxU8 *>(name), variant);
}

bool FindAdapter(const wchar_t *requested, mfxLoader &loader, Adapter &selected)
{
    loader = MFXLoad();
    if (!loader)
        return false;
    AddU32Filter(loader, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    AddU32Filter(loader, "mfxImplDescription.VendorID", 0x8086);
    AddU32Filter(loader, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return false;

    for (mfxU32 index = 0;; ++index) {
        mfxImplDescription *description = nullptr;
        const mfxStatus status = MFXEnumImplementations(loader, index,
            MFX_IMPLCAPS_IMPLDESCSTRUCTURE, reinterpret_cast<mfxHDL *>(&description));
        if (status == MFX_ERR_NOT_FOUND)
            break;
        if (status != MFX_ERR_NONE || !description)
            continue;

        mfxExtendedDeviceId *deviceId = nullptr;
        const mfxStatus idStatus = MFXEnumImplementations(loader, index,
            MFX_IMPLCAPS_DEVICE_ID_EXTENDED, reinterpret_cast<mfxHDL *>(&deviceId));
        if (idStatus == MFX_ERR_NONE && deviceId && deviceId->LUIDValid) {
            uint64_t luidValue = 0;
            std::memcpy(&luidValue, deviceId->DeviceLUID, sizeof(luidValue));
            for (UINT dxgiIndex = 0;; ++dxgiIndex) {
                ComPtr<IDXGIAdapter1> dxgi;
                if (factory->EnumAdapters1(dxgiIndex, &dxgi) == DXGI_ERROR_NOT_FOUND)
                    break;
                DXGI_ADAPTER_DESC1 dxgiDesc{};
                if (FAILED(dxgi->GetDesc1(&dxgiDesc)) || LuidValue(dxgiDesc.AdapterLuid) != luidValue)
                    continue;
                if (_wcsicmp(requested, L"B580") == 0 && description->Dev.MediaAdapterType != MFX_MEDIA_DISCRETE)
                    continue;
                if (_wcsicmp(requested, L"UHD770") == 0 && description->Dev.MediaAdapterType != MFX_MEDIA_INTEGRATED)
                    continue;
                selected.dxgi = dxgi;
                selected.desc = dxgiDesc;
                selected.luid = luidValue;
                selected.implIndex = index;
                std::memcpy(selected.rawLuid, deviceId->DeviceLUID, sizeof(selected.rawLuid));
                MFXDispReleaseImplDescription(loader, deviceId);
                MFXDispReleaseImplDescription(loader, description);
                return true;
            }
        }
        if (deviceId)
            MFXDispReleaseImplDescription(loader, deviceId);
        MFXDispReleaseImplDescription(loader, description);
    }
    return false;
}

bool CreateDevice(const Adapter &adapter, ComPtr<ID3D11Device> &device,
                  ComPtr<ID3D11DeviceContext> &context)
{
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL actual{};
    HRESULT hr = D3D11CreateDevice(adapter.dxgi.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels, _countof(levels), D3D11_SDK_VERSION,
        &device, &actual, &context);
    if (FAILED(hr)) {
        std::printf("D3D11CreateDevice failed: 0x%08lx\n", hr);
        return false;
    }
    ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(context.As(&multithread)))
        multithread->SetMultithreadProtected(TRUE);
    return true;
}

std::vector<Texture> CreateSources(ID3D11Device *device, ID3D11DeviceContext *context)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kWidth;
    desc.Height = kHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;

    std::vector<Texture> sources(4);
    std::vector<mfxU8> pixels(static_cast<size_t>(kWidth) * kHeight * 3 / 2);
    for (int frame = 0; frame < static_cast<int>(sources.size()); ++frame) {
        for (mfxU32 y = 0; y < kHeight; ++y) {
            for (mfxU32 x = 0; x < kWidth; ++x) {
                const mfxU32 band = ((x / 80 + y / 64 + frame * 3) & 1) ? 16 : 0;
                pixels[static_cast<size_t>(y) * kWidth + x] =
                    static_cast<mfxU8>(32 + frame * 45 + band + (x / 16 + y / 12) % 8);
            }
        }
        const size_t uvOffset = static_cast<size_t>(kWidth) * kHeight;
        for (mfxU32 y = 0; y < kHeight / 2; ++y) {
            for (mfxU32 x = 0; x < kWidth; x += 2) {
                pixels[uvOffset + static_cast<size_t>(y) * kWidth + x] = static_cast<mfxU8>(72 + frame * 23);
                pixels[uvOffset + static_cast<size_t>(y) * kWidth + x + 1] = static_cast<mfxU8>(184 - frame * 21);
            }
        }
        HRESULT hr = device->CreateTexture2D(&desc, nullptr, &sources[frame].texture);
        if (FAILED(hr)) {
            std::printf("CreateTexture2D(NV12 source) failed: 0x%08lx\n", hr);
            return {};
        }
        context->UpdateSubresource(sources[frame].texture.Get(), 0, nullptr, pixels.data(), kWidth, 0);
    }
    context->Flush();
    return sources;
}

bool WaitForGpu(ID3D11Device *device, ID3D11DeviceContext *context, double &elapsedMs)
{
    D3D11_QUERY_DESC desc{};
    desc.Query = D3D11_QUERY_EVENT;
    ComPtr<ID3D11Query> query;
    HRESULT hr = device->CreateQuery(&desc, &query);
    if (FAILED(hr)) {
        std::printf("CreateQuery(EVENT) failed: 0x%08lx\n", hr);
        return false;
    }
    const auto start = Clock::now();
    context->End(query.Get());
    context->Flush();
    BOOL complete = FALSE;
    HRESULT result = S_FALSE;
    while ((result = context->GetData(query.Get(), &complete, sizeof(complete), 0)) == S_FALSE) {
        if (Clock::now() - start > std::chrono::seconds(5))
            return false;
        YieldProcessor();
    }
    elapsedMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    return SUCCEEDED(result) && complete == TRUE;
}

bool DrainOne(mfxSession session, std::vector<Task> &tasks, int &head, int &inflight,
              std::ofstream &output, double &syncMs)
{
    Task &task = tasks[head];
    const auto start = Clock::now();
    const mfxStatus status = MFXVideoCORE_SyncOperation(session, task.sync, 60000);
    syncMs += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (status != MFX_ERR_NONE) {
        std::printf("SyncOperation failed: %d\n", status);
        return false;
    }
    if (task.bitstream.DataLength != 0)
        output.write(reinterpret_cast<const char *>(task.bitstream.Data + task.bitstream.DataOffset), task.bitstream.DataLength);
    task.bitstream.DataLength = 0;
    task.bitstream.DataOffset = 0;
    task.sync = nullptr;
    head = (head + 1) % static_cast<int>(tasks.size());
    --inflight;
    return output.good();
}

bool MeasureCopyCompletion(mfxSession session, ID3D11Device *device,
                           ID3D11DeviceContext *context,
                           const std::vector<Texture> &sources)
{
    constexpr int samples = 8;
    double acquireMs = 0;
    double maxAcquireMs = 0;
    double commandMs = 0;
    double completionMs = 0;
    for (int sample = 0; sample < samples; ++sample) {
        mfxFrameSurface1 *surface = nullptr;
        const auto acquireStart = Clock::now();
        mfxStatus status = MFXMemory_GetSurfaceForEncode(session, &surface);
        const double acquire = std::chrono::duration<double, std::milli>(Clock::now() - acquireStart).count();
        acquireMs += acquire;
        maxAcquireMs = std::max(maxAcquireMs, acquire);
        if (status != MFX_ERR_NONE || !surface || !surface->FrameInterface) {
            std::printf("Copy-only GetSurfaceForEncode failed: %d\n", status);
            return false;
        }
        mfxHDL native = nullptr;
        mfxResourceType resourceType{};
        status = surface->FrameInterface->GetNativeHandle(surface, &native, &resourceType);
        if (status != MFX_ERR_NONE || resourceType != MFX_RESOURCE_DX11_TEXTURE || !native) {
            std::printf("Copy-only GetNativeHandle failed: %d type=%u\n", status, resourceType);
            surface->FrameInterface->Release(surface);
            return false;
        }
        ComPtr<ID3D11Texture2D> destination = static_cast<ID3D11Texture2D *>(native);
        const auto commandStart = Clock::now();
        context->CopyResource(destination.Get(), sources[sample % sources.size()].texture.Get());
        context->Flush();
        commandMs += std::chrono::duration<double, std::milli>(Clock::now() - commandStart).count();
        double waitMs = 0;
        const bool completed = WaitForGpu(device, context, waitMs);
        completionMs += waitMs;
        destination.Reset();
        surface->FrameInterface->Release(surface);
        if (!completed)
            return false;
    }
    std::printf("Copy-only completion samples=%d get-surface-avg=%.4fms max=%.4fms avg-copy+flush-CPU=%.4fms avg-copy-start-to-event-complete=%.4fms\n",
        samples, acquireMs / samples, maxAcquireMs, commandMs / samples,
        (commandMs + completionMs) / samples);
    return true;
}

bool Encode(Adapter &adapter, ID3D11Device *device, ID3D11DeviceContext *context,
            const std::vector<Texture> &sources, bool flushAfterCopy, bool waitEachCopy,
            const wchar_t *path)
{
    mfxLoader loader = nullptr;
    // Reuse the process loader selected above would require retaining its config. Create an exact-LUID session loader here.
    loader = MFXLoad();
    if (!loader)
        return false;
    AddU32Filter(loader, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    AddU32Filter(loader, "mfxImplDescription.VendorID", 0x8086);
    AddU32Filter(loader, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    mfxConfig luidConfig = MFXCreateConfig(loader);
    mfxVariant luidVariant{};
    luidVariant.Type = MFX_VARIANT_TYPE_PTR;
    luidVariant.Data.Ptr = adapter.rawLuid;
    if (MFXSetConfigFilterProperty(luidConfig,
            reinterpret_cast<const mfxU8 *>("mfxExtendedDeviceId.DeviceLUID"), luidVariant) != MFX_ERR_NONE) {
        MFXUnload(loader);
        return false;
    }
    mfxSession session = nullptr;
    mfxStatus status = MFXCreateSession(loader, 0, &session);
    if (status != MFX_ERR_NONE || !session) {
        std::printf("MFXCreateSession failed: %d\n", status);
        MFXUnload(loader);
        return false;
    }
    status = MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, device);
    if (status != MFX_ERR_NONE) {
        std::printf("SetHandle(D3D11 device) failed: %d\n", status);
        MFXClose(session);
        MFXUnload(loader);
        return false;
    }

    mfxVideoParam params{};
    params.mfx.CodecId = MFX_CODEC_HEVC;
    params.mfx.CodecProfile = MFX_PROFILE_HEVC_MAIN;
    params.mfx.TargetUsage = MFX_TARGETUSAGE_BALANCED;
    params.mfx.RateControlMethod = MFX_RATECONTROL_ICQ;
    params.mfx.ICQQuality = 28;
    params.mfx.GopPicSize = 48;
    params.mfx.GopRefDist = 3;
    params.mfx.IdrInterval = 1;
    params.mfx.LowPower = MFX_CODINGOPTION_ON;
    params.AsyncDepth = 4;
    params.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
    params.mfx.FrameInfo.FourCC = MFX_FOURCC_NV12;
    params.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
    params.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
    params.mfx.FrameInfo.FrameRateExtN = 60;
    params.mfx.FrameInfo.FrameRateExtD = 1;
    params.mfx.FrameInfo.Width = kWidth;
    params.mfx.FrameInfo.Height = kHeight;
    params.mfx.FrameInfo.CropW = kWidth;
    params.mfx.FrameInfo.CropH = kHeight;

    status = MFXVideoENCODE_Query(session, &params, &params);
    if (status < MFX_ERR_NONE || (status = MFXVideoENCODE_Init(session, &params)) < MFX_ERR_NONE) {
        std::printf("Encode Query/Init failed: %d\n", status);
        MFXClose(session);
        MFXUnload(loader);
        return false;
    }
    mfxVideoParam actual{};
    MFXVideoENCODE_GetVideoParam(session, &actual);
    std::printf("Encode target LUID=0x%016llX FlushAfterCopy=%d WaitEachCopy=%d actual TU=%u LowPower=%u AsyncDepth=%u\n",
        static_cast<unsigned long long>(adapter.luid), flushAfterCopy, waitEachCopy, actual.mfx.TargetUsage,
        actual.mfx.LowPower, actual.AsyncDepth);

    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    std::vector<Task> tasks(kTaskCount);
    const size_t capacity = std::max<size_t>(8 * 1024 * 1024,
        static_cast<size_t>(actual.mfx.BufferSizeInKB) * 1000);
    for (Task &task : tasks) {
        task.bytes.resize(capacity);
        task.bitstream.Data = task.bytes.data();
        task.bitstream.MaxLength = static_cast<mfxU32>(task.bytes.size());
    }

    if (!flushAfterCopy && !waitEachCopy &&
        !MeasureCopyCompletion(session, device, context, sources)) {
        MFXVideoENCODE_Close(session);
        MFXClose(session);
        MFXUnload(loader);
        return false;
    }

    int head = 0, tail = 0, inflight = 0, accepted = 0;
    double surfaceAcquireMs = 0, maxSurfaceAcquireMs = 0;
    double copyEnqueueMs = 0, maxCopyCommandMs = 0;
    double explicitGpuWaitMs = 0, encodeCallMs = 0, maxEncodeCallMs = 0, syncMs = 0;
    int surfaceAcquireOver1ms = 0;
    int encodeCallOver1ms = 0;
    int busyRetries = 0;
    double busySleepMs = 0;
    const int maxInFlight = std::min<int>(kTaskCount, std::max<int>(1, actual.AsyncDepth));
    const auto totalStart = Clock::now();
    bool ok = true;
    for (int frame = 0; frame < kFrameCount && ok; ++frame) {
        // Bound queued work before surface acquisition so BUSY retry sleeps do not
        // dominate the probe's timing or hide the internal-surface delay.
        if (inflight >= maxInFlight)
            ok = DrainOne(session, tasks, head, inflight, output, syncMs);
        if (!ok)
            break;

        mfxFrameSurface1 *surface = nullptr;
        const auto acquireStart = Clock::now();
        status = MFXMemory_GetSurfaceForEncode(session, &surface);
        const double acquireMs = std::chrono::duration<double, std::milli>(Clock::now() - acquireStart).count();
        surfaceAcquireMs += acquireMs;
        maxSurfaceAcquireMs = std::max(maxSurfaceAcquireMs, acquireMs);
        if (acquireMs > 1.0)
            ++surfaceAcquireOver1ms;
        if (status != MFX_ERR_NONE || !surface || !surface->FrameInterface || !surface->FrameInterface->GetNativeHandle) {
            std::printf("GetSurfaceForEncode failed: %d\n", status);
            ok = false;
            break;
        }
        mfxHDL native = nullptr;
        mfxResourceType nativeType{};
        status = surface->FrameInterface->GetNativeHandle(surface, &native, &nativeType);
        ComPtr<ID3D11Texture2D> destination;
        if (status == MFX_ERR_NONE && nativeType == MFX_RESOURCE_DX11_TEXTURE && native)
            destination = static_cast<ID3D11Texture2D *>(native); // Copy assignment takes a temporary COM reference.
        if (status != MFX_ERR_NONE || !destination) {
            std::printf("GetNativeHandle failed/unsupported: status=%d type=%u resource=%p\n", status, nativeType, native);
            surface->FrameInterface->Release(surface);
            ok = false;
            break;
        }
        if (frame == 0) {
            D3D11_TEXTURE2D_DESC nativeDesc{};
            destination->GetDesc(&nativeDesc);
            ComPtr<ID3D11Device> nativeDevice;
            destination->GetDevice(&nativeDevice);
            ComPtr<IUnknown> nativeDeviceIdentity;
            ComPtr<IUnknown> submittedDeviceIdentity;
            const bool sameDevice = SUCCEEDED(nativeDevice.As(&nativeDeviceIdentity)) &&
                SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&submittedDeviceIdentity))) &&
                nativeDeviceIdentity.Get() == submittedDeviceIdentity.Get();
            ComPtr<IDXGIDevice> dxgiDevice;
            ComPtr<IDXGIAdapter> nativeAdapter;
            DXGI_ADAPTER_DESC nativeAdapterDesc{};
            uint64_t nativeLuid = 0;
            if (SUCCEEDED(nativeDevice.As(&dxgiDevice)) && SUCCEEDED(dxgiDevice->GetAdapter(&nativeAdapter)) &&
                SUCCEEDED(nativeAdapter->GetDesc(&nativeAdapterDesc)))
                nativeLuid = LuidValue(nativeAdapterDesc.AdapterLuid);
            std::printf("Native handle type=%u desc=%ux%u format=%u sample=%u LUID=0x%016llX same-D3D11-device=%d locked=%u\n",
                nativeType, nativeDesc.Width, nativeDesc.Height, nativeDesc.Format,
                nativeDesc.SampleDesc.Count, static_cast<unsigned long long>(nativeLuid), sameDevice, surface->Data.Locked);
            if (nativeDesc.Format != DXGI_FORMAT_NV12 || nativeDesc.Width != kWidth || nativeDesc.Height != kHeight ||
                nativeLuid != adapter.luid || !sameDevice || surface->Data.Locked != 0)
                ok = false;
        }
        if (!ok) {
            surface->FrameInterface->Release(surface);
            break;
        }

        const auto copyStart = Clock::now();
        context->CopyResource(destination.Get(), sources[frame % sources.size()].texture.Get());
        if (flushAfterCopy || waitEachCopy)
            context->Flush();
        const double copyMs = std::chrono::duration<double, std::milli>(Clock::now() - copyStart).count();
        copyEnqueueMs += copyMs;
        maxCopyCommandMs = std::max(maxCopyCommandMs, copyMs);
        destination.Reset(); // The surface remains held until EncodeFrameAsync accepts it.
        if (waitEachCopy) {
            double waitMs = 0;
            if (!WaitForGpu(device, context, waitMs)) {
                std::printf("D3D11 event query failed\n");
                surface->FrameInterface->Release(surface);
                ok = false;
                break;
            }
            explicitGpuWaitMs += waitMs;
        }

        Task &task = tasks[tail];
        surface->Data.TimeStamp = static_cast<mfxU64>(frame) * 1500; // 90 kHz clock at 60 fps.
        for (int retry = 0;; ++retry) {
            task.sync = nullptr;
            const auto encodeStart = Clock::now();
            status = MFXVideoENCODE_EncodeFrameAsync(session, nullptr, surface,
                &task.bitstream, &task.sync);
            const double encodeMs = std::chrono::duration<double, std::milli>(Clock::now() - encodeStart).count();
            encodeCallMs += encodeMs;
            maxEncodeCallMs = std::max(maxEncodeCallMs, encodeMs);
            if (encodeMs > 1.0)
                ++encodeCallOver1ms;
            if (status != MFX_WRN_DEVICE_BUSY)
                break;
            ++busyRetries;
            if (retry >= 63) {
                std::printf("Encode remained DEVICE_BUSY at frame %d after %d retries\n", frame, retry + 1);
                break;
            }
            if (task.sync) {
                const auto syncStart = Clock::now();
                const mfxStatus waitStatus = MFXVideoCORE_SyncOperation(session, task.sync, 60000);
                syncMs += std::chrono::duration<double, std::milli>(Clock::now() - syncStart).count();
                if (waitStatus != MFX_ERR_NONE) {
                    status = waitStatus;
                    break;
                }
            } else if (inflight > 0) {
                if (!DrainOne(session, tasks, head, inflight, output, syncMs)) {
                    status = MFX_ERR_UNKNOWN;
                    break;
                }
            } else {
                const auto sleepStart = Clock::now();
                Sleep(2);
                busySleepMs += std::chrono::duration<double, std::milli>(Clock::now() - sleepStart).count();
            }
        }
        surface->FrameInterface->Release(surface);
        if (status == MFX_ERR_MORE_DATA) {
            if (task.sync) {
                std::printf("EncodeFrameAsync returned MORE_DATA with a sync point at frame %d\n", frame);
                ok = false;
                break;
            }
            ++accepted;
            continue;
        }
        if (status < MFX_ERR_NONE || status == MFX_WRN_DEVICE_BUSY) {
            std::printf("EncodeFrameAsync failed at frame %d: %d\n", frame, status);
            ok = false;
            break;
        }
        ++accepted;
        if (task.sync) {
            tail = (tail + 1) % static_cast<int>(tasks.size());
            ++inflight;
        }
    }

    while (ok && inflight > 0)
        ok = DrainOne(session, tasks, head, inflight, output, syncMs);

    // Drain encoder reorder/lookahead state. Any resulting bitstreams use the next free task slot.
    bool drained = false;
    int drainRetries = 0;
    while (ok && !drained) {
        if (inflight == static_cast<int>(tasks.size()))
            ok = DrainOne(session, tasks, head, inflight, output, syncMs);
        if (!ok)
            break;
        Task &task = tasks[tail];
        task.sync = nullptr;
        status = MFXVideoENCODE_EncodeFrameAsync(session, nullptr, nullptr, &task.bitstream, &task.sync);
        if (status == MFX_ERR_MORE_DATA) {
            drained = true;
        } else if (status == MFX_WRN_DEVICE_BUSY) {
            if (++drainRetries > 64) {
                std::printf("Encoder drain remained DEVICE_BUSY\n");
                ok = false;
            } else if (task.sync) {
                status = MFXVideoCORE_SyncOperation(session, task.sync, 60000);
                if (status != MFX_ERR_NONE)
                    ok = false;
            } else if (inflight > 0) {
                ok = DrainOne(session, tasks, head, inflight, output, syncMs);
            } else {
                Sleep(2);
            }
        } else if (status < MFX_ERR_NONE) {
            std::printf("Encoder drain failed: %d\n", status);
            ok = false;
        } else if (task.sync) {
            tail = (tail + 1) % static_cast<int>(tasks.size());
            ++inflight;
        } else if (++drainRetries > 32) {
            std::printf("Encoder drain made no progress\n");
            ok = false;
        }
    }
    while (ok && inflight > 0)
        ok = DrainOne(session, tasks, head, inflight, output, syncMs);
    const auto totalMs = std::chrono::duration<double, std::milli>(Clock::now() - totalStart).count();

    output.close();
    std::printf("Result frames=%d accepted=%d success=%d total=%.2fms get-surface=%.2fms max=%.2fms >1ms=%d copy-command-CPU=%.3fms max=%.2fms event-wait-in-encode-queue=%.3fms encode-call=%.3fms max=%.2fms >1ms=%d busy-retries=%d sleep=%.2fms sync=%.2fms output=%ls\n",
        kFrameCount, accepted, ok, totalMs, surfaceAcquireMs, maxSurfaceAcquireMs, surfaceAcquireOver1ms,
        copyEnqueueMs, maxCopyCommandMs, explicitGpuWaitMs, encodeCallMs, maxEncodeCallMs,
        encodeCallOver1ms, busyRetries, busySleepMs, syncMs, path);
    MFXVideoENCODE_Close(session);
    MFXClose(session);
    MFXUnload(loader);
    return ok && accepted == kFrameCount;
}

bool DecodeAndCheck(Adapter &adapter, const wchar_t *path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    std::vector<mfxU8> bytes((std::istreambuf_iterator<char>(input)), {});
    if (bytes.empty())
        return false;
    mfxLoader loader = nullptr;
    mfxSession session = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateDevice(adapter, device, context))
        return false;
    loader = MFXLoad();
    if (!loader)
        return false;
    AddU32Filter(loader, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    AddU32Filter(loader, "mfxImplDescription.VendorID", 0x8086);
    AddU32Filter(loader, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    mfxConfig config = MFXCreateConfig(loader);
    mfxVariant variant{};
    variant.Type = MFX_VARIANT_TYPE_PTR;
    variant.Data.Ptr = adapter.rawLuid;
    MFXSetConfigFilterProperty(config, reinterpret_cast<const mfxU8 *>("mfxExtendedDeviceId.DeviceLUID"), variant);
    mfxStatus status = MFXCreateSession(loader, 0, &session);
    if (status != MFX_ERR_NONE || !session)
        return false;
    MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, device.Get());

    mfxBitstream bitstream{};
    bitstream.Data = bytes.data();
    bitstream.DataLength = static_cast<mfxU32>(bytes.size());
    bitstream.MaxLength = static_cast<mfxU32>(bytes.size());
    mfxVideoParam params{};
    params.mfx.CodecId = MFX_CODEC_HEVC;
    params.IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
    status = MFXVideoDECODE_DecodeHeader(session, &bitstream, &params);
    if (status == MFX_ERR_NONE)
        status = MFXVideoDECODE_Init(session, &params);
    if (status < MFX_ERR_NONE) {
        std::printf("DecodeHeader/Init failed: %d\n", status);
        MFXClose(session);
        MFXUnload(loader);
        return false;
    }

    int decoded = 0;
    std::vector<double> sampledMeans;
    bool draining = false, ok = true;
    while (ok) {
        mfxFrameSurface1 *surface = nullptr;
        mfxSyncPoint sync = nullptr;
        status = MFXVideoDECODE_DecodeFrameAsync(session, draining ? nullptr : &bitstream,
            nullptr, &surface, &sync);
        if (status == MFX_WRN_DEVICE_BUSY) {
            Sleep(1);
            continue;
        }
        if (status == MFX_ERR_MORE_SURFACE)
            continue;
        if (status == MFX_ERR_MORE_DATA) {
            if (draining)
                break;
            draining = true;
            continue;
        }
        if (status < MFX_ERR_NONE || !surface || !sync) {
            std::printf("DecodeFrameAsync failed at frame %d: %d\n", decoded, status);
            ok = false;
            break;
        }
        status = MFXVideoCORE_SyncOperation(session, sync, 60000);
        if (status != MFX_ERR_NONE) {
            surface->FrameInterface->Release(surface);
            ok = false;
            break;
        }
        status = surface->FrameInterface->Map(surface, MFX_MAP_READ);
        if (status != MFX_ERR_NONE) {
            std::printf("Decode surface Map(READ) failed: %d\n", status);
            surface->FrameInterface->Release(surface);
            ok = false;
            break;
        }
        uint64_t sum = 0;
        uint64_t samples = 0;
        const mfxU32 pitch = surface->Data.Pitch;
        for (mfxU32 y = 0; y < params.mfx.FrameInfo.CropH; y += 37) {
            for (mfxU32 x = 0; x < params.mfx.FrameInfo.CropW; x += 31) {
                sum += surface->Data.Y[static_cast<size_t>(y) * pitch + x];
                ++samples;
            }
        }
        sampledMeans.push_back(samples ? static_cast<double>(sum) / samples : 0.0);
        ++decoded;
        surface->FrameInterface->Unmap(surface);
        surface->FrameInterface->Release(surface);
    }
    MFXVideoDECODE_Close(session);
    MFXClose(session);
    MFXUnload(loader);
    bool patternOrder = decoded == kFrameCount && sampledMeans.size() == kFrameCount;
    if (patternOrder) {
        for (int frame = 4; frame < kFrameCount; ++frame) {
            if (std::abs(sampledMeans[frame] - sampledMeans[frame % 4]) > 18.0) {
                patternOrder = false;
                break;
            }
        }
        for (int frame = 1; frame < 4; ++frame) {
            if (std::abs(sampledMeans[frame] - sampledMeans[frame - 1]) < 10.0)
                patternOrder = false;
        }
    }
    std::printf("Decode frames=%d expected=%d repeating-pattern-order=%d first-cycle-meanY=%.1f,%.1f,%.1f,%.1f dimensions=%ux%u success=%d\n",
        decoded, kFrameCount, patternOrder,
        sampledMeans.size() > 0 ? sampledMeans[0] : 0.0,
        sampledMeans.size() > 1 ? sampledMeans[1] : 0.0,
        sampledMeans.size() > 2 ? sampledMeans[2] : 0.0,
        sampledMeans.size() > 3 ? sampledMeans[3] : 0.0,
        params.mfx.FrameInfo.CropW, params.mfx.FrameInfo.CropH, ok);
    return ok && patternOrder;
}
} // namespace

int wmain(int argc, wchar_t **argv)
{
    if (argc < 2 || (_wcsicmp(argv[1], L"B580") != 0 && _wcsicmp(argv[1], L"UHD770") != 0)) {
        std::wprintf(L"Usage: native_surface_probe.exe B580|UHD770 [output-directory]\n");
        return 2;
    }
    const std::wstring outputDir = argc >= 3 ? argv[2] : L".";
    mfxLoader enumLoader = nullptr;
    Adapter adapter{};
    if (!FindAdapter(argv[1], enumLoader, adapter)) {
        std::printf("No matching Intel VPL D3D11 implementation found\n");
        if (enumLoader) MFXUnload(enumLoader);
        return 1;
    }
    std::printf("Selected device=%ls LUID=0x%016llX impl=%u\n",
        adapter.desc.Description, static_cast<unsigned long long>(adapter.luid), adapter.implIndex);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateDevice(adapter, device, context)) {
        MFXUnload(enumLoader);
        return 1;
    }
    auto sources = CreateSources(device.Get(), context.Get());
    if (sources.size() != 4) {
        MFXUnload(enumLoader);
        return 1;
    }
    const std::wstring asyncPath = outputDir + L"\\native-copy-no-flush.h265";
    const std::wstring flushPath = outputDir + L"\\native-copy-flush.h265";
    const std::wstring waitPath = outputDir + L"\\native-copy-wait.h265";
    const bool asyncOk = Encode(adapter, device.Get(), context.Get(), sources, false, false, asyncPath.c_str());
    const bool flushOk = Encode(adapter, device.Get(), context.Get(), sources, true, false, flushPath.c_str());
    const bool waitOk = Encode(adapter, device.Get(), context.Get(), sources, true, true, waitPath.c_str());
    const bool asyncDecodeOk = asyncOk && DecodeAndCheck(adapter, asyncPath.c_str());
    const bool flushDecodeOk = flushOk && DecodeAndCheck(adapter, flushPath.c_str());
    const bool waitDecodeOk = waitOk && DecodeAndCheck(adapter, waitPath.c_str());
    MFXUnload(enumLoader);
    const bool allOk = asyncOk && flushOk && waitOk && asyncDecodeOk && flushDecodeOk && waitDecodeOk;
    std::printf("SUMMARY no-flush=%d no-flush-decode=%d flush=%d flush-decode=%d wait=%d wait-decode=%d\n",
        asyncOk, asyncDecodeOk, flushOk, flushDecodeOk, waitOk, waitDecodeOk);
    return allOk ? 0 : 1;
}
