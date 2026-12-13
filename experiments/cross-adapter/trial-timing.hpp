#pragma once
#include <chrono>
#include <array>
inline thread_local std::array<int,5> trialTimes;
struct TrialClock {
    using Clock=std::chrono::steady_clock;
    Clock::time_point start=Clock::now();
    TrialClock(){ trialTimes.fill(0); }
    void reset(){ start=Clock::now(); }
    void mark(size_t index){
        auto end=Clock::now();
        trialTimes[index]+=static_cast<int>(std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());
        start=end;
    }
};
