#pragma once
#if defined(__SWITCH2__)
#include <switch/arm/counter.h>
#include <cstdint>
namespace rt {
// Aggregate only on this thread. No printing or extra SD I/O during a stall.
struct StallTicks {
    uint64_t log = 0, io = 0, waits = 0, audio = 0, dispatch = 0, contended = 0;
};
inline thread_local StallTicks stall_ticks;
struct StallTimer {
    uint64_t& ticks;
    uint64_t start = armGetSystemTick();
    ~StallTimer() { ticks += armGetSystemTick() - start; }
};
}
#endif
