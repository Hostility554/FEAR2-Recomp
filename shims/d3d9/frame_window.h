#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#if defined(__SWITCH2__)
#include <switch/arm/counter.h>
#endif

namespace d3d9 {
#if defined(__SWITCH2__)
// Wall time on the presenting thread only. No queries, GPU flushes or fences.
struct RenderTicks {
    uint64_t bindings = 0, state = 0, draws = 0;
    unsigned compact = 0, full = 0, planned = 0, generic = 0;
};
// Buffer/texture Lock statistics, all threads. A plain global (not
// thread_local: libnx's per-thread TLS area is small, and growing RenderTicks
// crashed the game at boot). Counters are relaxed atomics; the slowest lock's
// details are best-effort.
struct LockStats {
    std::atomic<uint64_t> ticks{0}, worst{0};
    std::atomic<uint32_t> count{0}, slow{0}, slow_sync{0};
    std::atomic<uint32_t> worst_flags{0}, worst_size{0}, worst_caller{0}, worst_texture{0};
    void reset() {
        ticks = 0; worst = 0; count = 0; slow = 0; slow_sync = 0;
        worst_flags = 0; worst_size = 0; worst_caller = 0; worst_texture = 0;
    }
};
inline LockStats lock_stats;
inline void note_lock(uint64_t ticks, uint32_t flags, uint32_t size, uint32_t caller, bool texture) {
    lock_stats.ticks.fetch_add(ticks, std::memory_order_relaxed);
    lock_stats.count.fetch_add(1, std::memory_order_relaxed);
    if (ticks > armNsToTicks(1000000)) {
        lock_stats.slow.fetch_add(1, std::memory_order_relaxed);
        if (!(flags & (0x2000u | 0x1000u)))  // neither D3DLOCK_DISCARD nor D3DLOCK_NOOVERWRITE
            lock_stats.slow_sync.fetch_add(1, std::memory_order_relaxed);
    }
    if (ticks > lock_stats.worst.load(std::memory_order_relaxed)) {
        lock_stats.worst.store(ticks, std::memory_order_relaxed);
        lock_stats.worst_flags.store(flags, std::memory_order_relaxed);
        lock_stats.worst_size.store(size, std::memory_order_relaxed);
        lock_stats.worst_caller.store(caller, std::memory_order_relaxed);
        lock_stats.worst_texture.store(texture ? 1u : 0u, std::memory_order_relaxed);
    }
}
inline thread_local RenderTicks render_ticks;
struct RenderTimer {
    uint64_t& total;
    uint64_t start = armGetSystemTick();
    ~RenderTimer() { total += armGetSystemTick() - start; }
};
#endif
// Completion-to-completion intervals, including any delay in Present.
// A submitted frame is not necessarily a displayed frame.
struct FrameWindow {
    static constexpr unsigned size = 120;
    std::array<uint64_t, size> intervals{};
    uint64_t previous = 0, total = 0, present = 0;
    uint64_t pre_draw = 0, draw_to_present = 0;
    unsigned split_frames = 0;
    unsigned n = 0, missed = 0, last_draws = 0, draws = 0;

    bool record(uint64_t end_ns, uint64_t present_ns, unsigned draw_count, bool exclude,
                uint64_t first_draw_ns = 0) {
        if (exclude || !previous || end_ns <= previous || n == size) {
            n = missed = draws = 0;
            total = present = 0;
            pre_draw = draw_to_present = 0;
            split_frames = 0;
            if (exclude || !previous || end_ns <= previous) {
                previous = exclude ? 0 : end_ns;
                last_draws = draw_count;
                return false;
            }
        }
        const uint64_t dt = end_ns - previous;
        // Wall time only. Exclude Present itself and frames with no observed draw.
        if (first_draw_ns >= previous && first_draw_ns <= end_ns &&
            end_ns - first_draw_ns >= present_ns) {
            pre_draw += first_draw_ns - previous;
            draw_to_present += end_ns - first_draw_ns - present_ns;
            ++split_frames;
        }
        previous = end_ns;
        intervals[n++] = dt;
        total += dt;
        present += present_ns;
        missed += dt > 1000000000ull / 30;
        draws += draw_count - last_draws;
        last_draws = draw_count;
        if (n < size) return false;
        std::sort(intervals.begin(), intervals.end());
        return true;
    }
    double percentile_ms(unsigned p) const {
        return intervals[(size * p + 99) / 100 - 1] / 1e6;
    }
    unsigned over_25ms() const {
        // Called only on a completed, sorted window. Exactly 25 ms meets 40 FPS.
        return unsigned(intervals.end() - std::upper_bound(intervals.begin(), intervals.end(), 25000000ull));
    }
};
} // namespace d3d9
