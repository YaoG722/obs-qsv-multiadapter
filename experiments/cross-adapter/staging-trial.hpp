// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "vpl-encoder.hpp"
#include <obs-module.h>
#include <array>
#include <fstream>
#include <cstdlib>
#include "trial-timing.hpp"
#include <stdexcept>
#include <string>

namespace qsv_ma {
class StagingTrial {
    using Clock = std::chrono::steady_clock;
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    enum class Schedule { Synchronous, FixedDelay, Fifo };
    static constexpr size_t kTraceRowLimit = 2048;
    struct Slot {
        Ptr<ID3D11Texture2D> texture;
        int64_t pts{};
    };
    struct Row {
        int64_t input, consumed = -1, packet = -1;
        uintptr_t handle;
        std::array<int,5> stages{};
        int acquireUs{}, releaseUs{}, mapUs{}, backendUs{}, fullWaitUs{}, callbackUs{};
        int depth{}, u{}, v{}, marker = -1;
    };
    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext> context;
    std::array<Slot, 3> slots;
    std::vector<Row> rows;
    size_t head{}, pending{};
    size_t slotCount = 3;
    uint64_t callbacks{}, consumedFrames{}, returnedPackets{};
    size_t mapAttempts{}, forcedNotReady{}, fullWaitEvents{};
    size_t fullWaitLimitMs = 100;
    size_t traceEvery = 1;
    Schedule schedule = Schedule::Fifo;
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
    bool consume(VplEncoder &encoder, EncodedPacket **packet, bool *got, std::string &err,
                 Row &r, bool waitForReady, const Clock::time_point *waitStart = nullptr)
    {
        auto &old=slots[head];
        D3D11_MAPPED_SUBRESOURCE mapped{};
        auto start=Clock::now();
        HRESULT hr = DXGI_ERROR_WAS_STILL_DRAWING;
        ++mapAttempts;
        if (!waitForReady && forcedNotReady < forcedNotReadyLimit()) {
            ++forcedNotReady;
        } else {
            const UINT flags=waitForReady ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT;
            hr=context->Map(old.texture.Get(),0,D3D11_MAP_READ,flags,&mapped);
        }
        r.mapUs+=us(start);
        *got=false;
        if (hr!=DXGI_ERROR_WAS_STILL_DRAWING) {
            check(hr,"map");
            if (waitStart)
                r.fullWaitUs=us(*waitStart);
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
            ++consumedFrames;
            if (*got) {
                r.packet=(*packet)->pts;
                ++returnedPackets;
                if (!firstPacketTick) {
                    LARGE_INTEGER tick;
                    QueryPerformanceCounter(&tick);
                    firstPacketTick=tick.QuadPart;
                }
            }
            head=(head+1)%slotCount;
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
    static size_t configuredFullWaitLimitMs()
    {
        static const size_t limit=[] {
            const char *value=std::getenv("STAGE_FULL_WAIT_MS");
            return value ? static_cast<size_t>(std::strtoul(value,nullptr,10)) : size_t{100};
        }();
        return limit;
    }
    static size_t configuredTraceEvery()
    {
        static const size_t interval=[] {
            const char *value=std::getenv("STAGE_TRACE_EVERY");
            return value ? std::max<size_t>(1,std::strtoul(value,nullptr,10)) : size_t{1};
        }();
        return interval;
    }
    static Schedule configuredSchedule()
    {
        const char *value=std::getenv("STAGE_SCHEDULE");
        if (!value || std::string(value)=="fifo") return Schedule::Fifo;
        if (std::string(value)=="sync") return Schedule::Synchronous;
        if (std::string(value)=="fixed") return Schedule::FixedDelay;
        throw std::runtime_error("STAGE_SCHEDULE must be sync, fixed or fifo");
    }
    static const char *scheduleName(Schedule value)
    {
        switch (value) {
        case Schedule::Synchronous: return "sync";
        case Schedule::FixedDelay: return "fixed";
        case Schedule::Fifo: return "fifo";
        }
        return "unknown";
    }
    void copySource(const SharedNv12Texture &in, Slot &slot, Row &r)
    {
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
        start=Clock::now();
        context->CopyResource(slot.texture.Get(),src.Get());
        check(mutex->ReleaseSync(in.nextKey),"release");
        *in.returnedKey=in.nextKey;
        r.releaseUs=us(start);
        slot.pts=in.obsPts;
    }
    void record(Row &row)
    {
        row.callbackUs=us(callbackStart);
        if (rows.size()<kTraceRowLimit && (callbacks-1)%traceEvery==0)
            rows.push_back(row);
    }
    Clock::time_point callbackStart;
public:
    StagingTrial(uint64_t luid, UINT w, UINT h)
        : fullWaitLimitMs(configuredFullWaitLimitMs()), traceEvery(configuredTraceEvery()),
          schedule(configuredSchedule()), width(w), height(h)
    {
        if (schedule!=Schedule::Fifo)
            slotCount=1;
        Ptr<IDXGIAdapter1> adapter;
        if (!FindDxgiAdapterByLuid(luid, adapter) || w != 2560 || h != 1440)
            throw std::runtime_error("trial requires 1440p and exact renderer LUID");
        check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
              D3D11_SDK_VERSION, &device, nullptr, &context), "reader device");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=w; desc.Height=h; desc.Format=DXGI_FORMAT_NV12;
        desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        for (size_t i=0;i<slotCount;++i)
            check(device->CreateTexture2D(&desc,nullptr,&slots[i].texture),"staging");
        rows.reserve(kTraceRowLimit);
    }
    ~StagingTrial()
    {
        blog(LOG_INFO,"[stage-trial] schedule=%s callbacks=%llu trace_rows=%zu trace_every=%zu tail=%zu consumed=%llu packets=%llu full_wait_events=%zu forced_not_ready=%zu map_attempts=%zu wait_limit_ms=%zu",
             scheduleName(schedule),static_cast<unsigned long long>(callbacks),rows.size(),traceEvery,pending,
             static_cast<unsigned long long>(consumedFrames),static_cast<unsigned long long>(returnedPackets),
             fullWaitEvents,forcedNotReady,mapAttempts,fullWaitLimitMs);
        if (auto path=std::getenv("STAGE_TRACE")) {
            std::ofstream out(path,std::ios::app);
            out<<"session "<<callbacks<<" "<<pending<<" "<<fullWaitEvents<<" "
               <<forcedNotReady<<" "<<mapAttempts<<" "<<rows.size()<<" "<<traceEvery<<" "
               <<consumedFrames<<" "<<returnedPackets<<" "<<scheduleName(schedule)<<"\n";
            for (const auto &r : rows) {
                out<<r.input<<' '<<r.handle<<' '<<r.acquireUs<<' '<<r.releaseUs<<' '<<r.mapUs<<' '
                   <<r.backendUs<<' '<<r.depth<<' '<<r.consumed<<' '<<r.packet<<' '<<r.marker;
                for (int value:r.stages) out<<' '<<value;
                out<<' '<<r.u<<' '<<r.v<<' '<<firstPacketTick<<' '<<r.fullWaitUs<<' '
                   <<r.callbackUs<<'\n';
            }
        }
    }
    bool encode(VplEncoder &encoder, const SharedNv12Texture &in, EncodedPacket **packet,
                bool *got, std::string &err)
    {
        callbackStart=Clock::now();
        ++callbacks;
        Row r{};
        r.input=in.obsPts;
        r.handle=reinterpret_cast<uintptr_t>(in.sharedHandle);
        if (schedule==Schedule::FixedDelay && pending) {
            if (!consume(encoder,packet,got,err,r,true)) return false;
        }
        const bool wasFull=pending==slotCount;
        if (schedule==Schedule::Fifo && wasFull) {
            const auto waitStart=Clock::now();
            bool waitRecorded=false;
            do {
                if (!consume(encoder,packet,got,err,r,false,&waitStart)) return false;
                if (pending<slotCount) {
                    break;
                }
                if (fullWaitLimitMs && Clock::now()-waitStart>=std::chrono::milliseconds(fullWaitLimitMs))
                    throw std::runtime_error("oldest staging frame remained unreadable for " +
                                             std::to_string(fullWaitLimitMs) + " ms");
                if (!waitRecorded) {
                    ++fullWaitEvents;
                    waitRecorded=true;
                }
                Sleep(1);
            } while (true);
        }
        auto &slot=slots[(head+pending)%slotCount];
        copySource(in,slot,r);
        r.depth=static_cast<int>(++pending);
        if (schedule==Schedule::Synchronous && !consume(encoder,packet,got,err,r,true))
            return false;
        if (schedule==Schedule::Fifo && !wasFull && !consume(encoder,packet,got,err,r,false))
            return false;
        record(r);
        return true;
    }
};
}
