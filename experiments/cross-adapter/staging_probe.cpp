// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-encoder.hpp"
#include <d3d12.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <thread>

using namespace qsv_ma;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
constexpr UINT width = 2560, height = 1440;
constexpr int frames = 48;

void check(HRESULT hr, const char *op)
{
    if (hr != S_OK) {
        std::fprintf(stderr, "%s: 0x%08lx\n", op, hr);
        throw std::runtime_error(op);
    }
}

struct Device {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    explicit Device(const AdapterInfo &adapter)
    {
        ComPtr<IDXGIAdapter1> dxgi;
        if (!FindDxgiAdapterByLuid(adapter.luid, dxgi))
            throw std::runtime_error("DXGI adapter unavailable");
        check(D3D11CreateDevice(dxgi.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &dev, nullptr, &ctx), "create D3D11 device");
    }
};

void inspectD3D12(const AdapterInfo &adapter)
{
    ComPtr<IDXGIAdapter1> dxgi;
    ComPtr<ID3D12Device> dev;
    if (!FindDxgiAdapterByLuid(adapter.luid, dxgi) ||
        FAILED(D3D12CreateDevice(dxgi.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))))
        return;
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    check(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof options), "options");
    std::printf("%s cross-adapter row-major support=%d\n", adapter.name.c_str(),
        options.CrossAdapterRowMajorTextureSupported);
}

void run(const AdapterInfo &src, const AdapterInfo &dst, const char *output)
{
    std::printf("producer %s %llx -> encoder %s %llx\n", src.name.c_str(), src.luid, dst.name.c_str(), dst.luid);
    inspectD3D12(src);
    inspectD3D12(dst);
    Device producer(src), reader(src), target(dst);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ComPtr<ID3D11Texture2D> shared, opened, cross;
    check(producer.dev->CreateTexture2D(&desc, nullptr, &shared), "shared NV12");
    ComPtr<IDXGIResource> resource;
    check(shared.As(&resource), "DXGI resource");
    HANDLE handle{};
    check(resource->GetSharedHandle(&handle), "legacy handle");
    check(reader.dev->OpenSharedResource(handle, IID_PPV_ARGS(&opened)), "source open");
    std::printf("target legacy open HRESULT=0x%08lx\n",
        target.dev->OpenSharedResource(handle, IID_PPV_ARGS(&cross)));
    ComPtr<IDXGIKeyedMutex> producerKey, readerKey;
    check(shared.As(&producerKey), "producer mutex");
    check(opened.As(&readerKey), "reader mutex");
    desc.BindFlags = desc.MiscFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    std::array<ComPtr<ID3D11Texture2D>, 3> slots;
    for (auto &slot : slots)
        check(reader.dev->CreateTexture2D(&desc, nullptr, &slot), "staging");
    EncoderConfig cfg;
    cfg.width = width;
    cfg.height = height;
    cfg.rateControl = RateControlMode::ICQ;
    cfg.icqQuality = 28;
    cfg.bframes = 2;
    VplEncoder encoder;
    std::string error;
    if (!encoder.Init(dst, cfg, &error))
        throw std::runtime_error(error);
    std::vector<uint8_t> pixels(width * height * 3 / 2);
    std::vector<EncodedPacket> packets;
    int notReady = 0;
    double maxSubmit = 0, maxMap = 0;
    auto elapsed = [](auto start) { return std::chrono::duration<double, std::milli>(Clock::now()-start).count(); };
    for (int tick = 0; tick < frames + 2; ++tick) {
        if (tick < frames) {
            const int phase = tick % 4;
            std::fill_n(pixels.begin(), width * height, 40 + phase * 45);
            for (size_t i = width * height; i < pixels.size(); i += 2) {
                pixels[i] = 72 + phase * 23;
                pixels[i + 1] = 184 - phase * 21;
            }
            check(producerKey->AcquireSync(0, 1000), "producer acquire");
            producer.ctx->UpdateSubresource(shared.Get(), 0, nullptr, pixels.data(), width, 0);
            check(producerKey->ReleaseSync(1), "producer publish");
            auto start = Clock::now();
            check(readerKey->AcquireSync(1, 1000), "reader acquire");
            reader.ctx->CopyResource(slots[tick % 3].Get(), opened.Get());
            check(readerKey->ReleaseSync(0), "reader return");
            reader.ctx->Flush();
            maxSubmit = std::max(maxSubmit, elapsed(start));
        }
        if (tick < 2)
            continue;
        int frame = tick - 2;
        auto slot = slots[frame % 3].Get();
        D3D11_MAPPED_SUBRESOURCE mapped{};
        auto start = Clock::now();
        HRESULT hr;
        while ((hr = reader.ctx->Map(slot, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))
               == DXGI_ERROR_WAS_STILL_DRAWING) {
            ++notReady;
            if (elapsed(start) > 1000)
                throw std::runtime_error("readiness timeout");
            std::this_thread::yield();
        }
        check(hr, "map");
        maxMap = std::max(maxMap, elapsed(start));
        auto y = static_cast<const uint8_t *>(mapped.pData);
        RawNv12Frame input{y, mapped.RowPitch, y + size_t(mapped.RowPitch) * height, mapped.RowPitch, frame};
        EncodedPacket *packet = nullptr;
        bool received = false;
        bool ok = encoder.EncodeFrame(input, &packet, &received, &error);
        reader.ctx->Unmap(slot, 0);
        if (!ok)
            throw std::runtime_error(error);
        if (received)
            packets.push_back(*packet);
    }
    if (!encoder.Drain(packets, &error))
        throw std::runtime_error(error);
    if (packets.size() != frames)
        throw std::runtime_error("packet count");
    std::ofstream stream(output, std::ios::binary);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    for (const auto &packet : packets)
        stream.write(reinterpret_cast<const char *>(packet.data.data()), packet.data.size());
    stream.close();
    std::printf("packets=%zu reader acquire/copy/release/flush max=%.3f ms map readiness max=%.3f ms busy polls=%d\n",
        packets.size(), maxSubmit, maxMap, notReady);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    try {
        auto adapters = VplRuntime::Instance().GetAdaptersForCodec(CodecKind::HEVC);
        auto find = [&](const char *name) -> const AdapterInfo & {
            for (const auto &adapter : adapters)
                if (adapter.name.find(name) != std::string::npos)
                    return adapter;
            throw std::runtime_error(name);
        };
        run(find("B580"), find("770"), argv[1]);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
