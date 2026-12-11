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
#include <algorithm>
#include <cmath>
#include <climits>
#include <unordered_set>

namespace qsv_ma {
class StagingTrial {
    using Clock = std::chrono::steady_clock;
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    enum class Schedule { Synchronous, FixedDelay, Fifo };
    static constexpr size_t kTraceRowLimit = 2048;
    static constexpr size_t kLongEventLimit = 64;
    struct Distribution {
        std::array<uint64_t, 191> buckets{};
        uint64_t count{};
        int maximumUs{};
        std::array<uint64_t, 7> over{};
        void add(int value)
        {
            const auto us = static_cast<uint64_t>(std::max(value, 0));
            ++count;
            const size_t bucket = us < 10000 ? static_cast<size_t>(us / 100)
                : 100 + std::min<size_t>(static_cast<size_t>((us - 10000) / 1000), 89);
            ++buckets[bucket];
            maximumUs = std::max(maximumUs, static_cast<int>(std::min<uint64_t>(us, INT_MAX)));
            constexpr std::array<uint64_t, 7> limits{1000, 4000, 8000, 16000, 33000, 50000, 100000};
            for (size_t i = 0; i < limits.size(); ++i)
                if (us >= limits[i]) ++over[i];
        }
        uint64_t percentile(double fraction) const
        {
            if (!count) return 0;
            const auto target = static_cast<uint64_t>(std::ceil(count * fraction));
            uint64_t seen = 0;
            for (size_t i = 0; i < buckets.size(); ++i) {
                seen += buckets[i];
                if (seen >= target) return i < 100 ? (i + 1) * 100 : 10000 + (i - 99) * 1000;
            }
            return 100000;
        }
    };
    struct LongEvent { int64_t pts; int mapUs; int callbackUs; };
    struct Slot {
        Ptr<ID3D11Texture2D> texture;
        int64_t pts{};
    };
    struct Row {
        int64_t input, consumed = -1, packet = -1;
        int64_t mapPts = -1;
        uintptr_t handle;
        std::array<int,5> stages{};
        int openUs{}, acquireUs{}, releaseUs{}, copySubmitUs{}, keyReturnUs{};
        int mapUs{}, backendUs{}, fullWaitUs{}, callbackUs{};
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
    Distribution openStats, acquireStats, copyStats, keyStats, mapStats;
    Distribution backendStats, callbackStats;
    std::array<Distribution, 5> vplStageStats;
    std::vector<LongEvent> longEvents;
    uint64_t longEventCount{};
    std::unordered_set<uintptr_t> sourceHandles;
    uint64_t reusedHandleCallbacks{};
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
            r.mapPts=old.pts;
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
        auto start=Clock::now();
        check(device->OpenSharedResource(in.sharedHandle,IID_PPV_ARGS(&src)),"open");
        D3D11_TEXTURE2D_DESC desc{};
        src->GetDesc(&desc);
        if (desc.Format!=DXGI_FORMAT_NV12 || desc.Width!=width || desc.Height!=height ||
            desc.MipLevels!=1 || desc.ArraySize!=1 || desc.SampleDesc.Count!=1)
            throw std::runtime_error("source layout mismatch");
        Ptr<IDXGIKeyedMutex> mutex;
        check(src.As(&mutex),"mutex");
        r.openUs=us(start);
        start=Clock::now();
        check(mutex->AcquireSync(in.lockKey,100),"acquire");
        r.acquireUs=us(start);
        start=Clock::now();
        context->CopyResource(slot.texture.Get(),src.Get());
        r.copySubmitUs=us(start);
        start=Clock::now();
        check(mutex->ReleaseSync(in.nextKey),"release");
        *in.returnedKey=in.nextKey;
        r.keyReturnUs=us(start);
        r.releaseUs=r.copySubmitUs+r.keyReturnUs;
        slot.pts=in.obsPts;
    }
    void record(Row &row)
    {
        row.callbackUs=us(callbackStart);
        if (rows.size()<kTraceRowLimit && (callbacks-1)%traceEvery==0)
            rows.push_back(row);
    }
    Clock::time_point callbackStart;
    static void writeDistribution(std::ostream &out, const char *name, const Distribution &d)
    {
        out << name << " count=" << d.count << " p50_us=" << d.percentile(.50)
            << " p95_us=" << d.percentile(.95) << " p99_us=" << d.percentile(.99)
            << " max_us=" << d.maximumUs << " ge1ms=" << d.over[0]
            << " ge4ms=" << d.over[1] << " ge8ms=" << d.over[2]
            << " ge16ms=" << d.over[3] << " ge33ms=" << d.over[4]
            << " ge50ms=" << d.over[5] << " ge100ms=" << d.over[6] << '\n';
    }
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
        if (auto path=std::getenv("STAGE_STATS")) {
            std::ofstream out(path, std::ios::app);
            out << "session schedule=" << scheduleName(schedule) << " callbacks=" << callbacks
                << " consumed=" << consumedFrames << " packets=" << returnedPackets
                << " tail=" << pending << " full_wait_events=" << fullWaitEvents
                << " map_attempts=" << mapAttempts << " trace_rows=" << rows.size()
                << " distinct_source_handles=" << sourceHandles.size()
                << " repeated_handle_callbacks=" << reusedHandleCallbacks << '\n';
            writeDistribution(out, "source_acquire_wall", acquireStats);
            writeDistribution(out, "source_open_validate_wall", openStats);
            writeDistribution(out, "copy_submit_wall", copyStats);
            writeDistribution(out, "key_return_wall", keyStats);
            writeDistribution(out, "staging_map_wall", mapStats);
            writeDistribution(out, "target_backend_wall", backendStats);
            writeDistribution(out, "callback_wall", callbackStats);
            out << "histogram_bins=100us_below_10ms_then_1ms_below_100ms\n";
            out << "vpl_stage_order=surface_acquire,layout_check,UpdateSubresource,unused,encodeAsync_call\n";
            for (size_t i=0;i<vplStageStats.size();++i)
                writeDistribution(out, (std::string("vpl_stage_")+std::to_string(i)).c_str(), vplStageStats[i]);
            out << "long_event_count=" << longEventCount << " retained_top=" << longEvents.size()
                << " thresholds_map_ge_4ms_callback_ge_8ms=true\n";
            for (const auto &event : longEvents)
                out << "long_event pts=" << event.pts << " map_us=" << event.mapUs
                    << " callback_us=" << event.callbackUs << '\n';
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
        if (sourceHandles.find(r.handle) != sourceHandles.end()) ++reusedHandleCallbacks;
        else if (sourceHandles.size() < 1024) sourceHandles.insert(r.handle);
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
        r.callbackUs=us(callbackStart);
        acquireStats.add(r.acquireUs);
        openStats.add(r.openUs);
        copyStats.add(r.copySubmitUs);
        keyStats.add(r.keyReturnUs);
        mapStats.add(r.mapUs);
        backendStats.add(r.backendUs);
        callbackStats.add(r.callbackUs);
        if (r.consumed >= 0)
            for (size_t i=0;i<vplStageStats.size();++i) vplStageStats[i].add(r.stages[i]);
        if (r.mapUs >= 4000 || r.callbackUs >= 8000) {
            ++longEventCount;
            const LongEvent event{r.mapPts >= 0 ? r.mapPts : r.input, r.mapUs, r.callbackUs};
            auto severity=[](const LongEvent &value) { return std::max(value.mapUs, value.callbackUs); };
            if (longEvents.size() < kLongEventLimit) longEvents.push_back(event);
            else {
                auto least=std::min_element(longEvents.begin(),longEvents.end(),
                    [&](const LongEvent &a,const LongEvent &b) { return severity(a)<severity(b); });
                if (severity(event)>severity(*least)) *least=event;
            }
        }
        record(r);
        return true;
    }
};
}
