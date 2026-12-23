// Indirect control flow: guest address -> generated function or import shim.
// Unknown targets are appended to recomp_discovered.txt so the next lift can
// include them as extra entry points.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "recomp/host.h"
#include "recomp/stall_ticks.h"
#include "recomp/seh.h"

namespace rt {

namespace {

std::mutex g_mu;
std::unordered_map<uint32_t, recomp_fn> g_thunks;
std::unordered_map<uint32_t, recomp_fn> g_extra;  // functions registered at run time
std::unordered_map<uint32_t, recomp_fn> g_overrides;  // host replacements for lifted functions
std::vector<const RecompModule*> g_modules;        // every loaded module (main exe + satellite DLLs)

// COM thunks use a dense 16-byte stride. One atomic pointer per hot
// address avoids TLS, hashing and collision misses on every device call.
// Writers hold g_mu. Overrides and overlapping modules use normal lookup.
// Imports and COM calls occupy separate aligned ranges. Map only the
// first 2048 entries of each so gaps retain normal module resolution.
constexpr uint32_t dense_base = kThunkBase;
constexpr uint32_t com_base = kThunkBase + 0xC0000;
constexpr uint32_t dense_count = 2048;
std::atomic<recomp_fn> dense_targets[2*dense_count]{};
constexpr bool dense_slot(uint32_t addr) {
    return !(addr&15) && (addr-dense_base < dense_count*16 || addr-com_base < dense_count*16);
}
constexpr uint32_t dense_index(uint32_t addr) {
    return ((addr >> 4) & (dense_count-1)) + (addr >= com_base ? dense_count : 0);
}
const RecompModule* module_containing_locked(uint32_t addr);

std::string g_discovery_log = "recomp_discovered.txt";

void record_unknown(uint32_t addr) {
    if (FILE* f = std::fopen(g_discovery_log.c_str(), "a")) {
        std::fprintf(f, "%08X\n", addr);
        std::fclose(f);
    }
}

}  // namespace

namespace {
void invalidate_cached();
}  // namespace

void set_discovery_log(const std::string& path) { g_discovery_log = path; }

uint32_t alloc_thunk(recomp_fn fn) {
    static std::atomic<uint32_t> next{kThunkBase + 0xC0000};
    const uint32_t a = next.fetch_add(16);
    register_thunk(a, fn);
    return a;
}

void register_thunk(uint32_t addr, recomp_fn fn) {
    std::lock_guard lk(g_mu);
    const auto [it, inserted] = g_thunks.insert_or_assign(addr, fn);
    if (dense_slot(addr) && !g_overrides.count(addr) && !module_containing_locked(addr))
        dense_targets[dense_index(addr)].store(fn,std::memory_order_release);
    // Misses are never cached. A new thunk in the reserved range cannot
    // change a prior resolution. Replacing one must retire all hot copies.
    if (!inserted || addr < kThunkBase || g_extra.count(addr)) invalidate_cached();
}

namespace {

// A lookup cache must have one writer. Publishing address/function separately
// in shared slots allows colliding writers to publish A's address with B's
// function, even when readers recheck the address. Per-thread slots also avoid
// cache-line contention between the engine's workers.
constexpr uint32_t kCacheBits = 12;
struct CacheSlot { uint32_t addr = 0; recomp_fn fn = nullptr; };
struct LookupCache {
    uint64_t generation = 0;
    CacheSlot slots[1u << kCacheBits]{};
    // Preserve a recently displaced target. Otherwise alternating two
    // colliding calls takes the global lock and searches a PE on every call.
    CacheSlot displaced[1024]{};
};
std::atomic<uint64_t> g_cache_generation{1};
// Keep only the owner pointer in static TLS. libnx reserves TLS inside supplied
// thread stacks, including the64KiB native watchdog/profiler stacks.
// A raw pointer, not std::unique_ptr: a thread_local with a non-trivial
// destructor runs into MinGW/emutls TLS-initialization bugs on a thread not
// created through the exact runtime hooks it expects (observed with the
// headless Windows debug harness's _beginthreadex-created guest thread --
// g_cache's own slot read back as live-but-garbage, corrupting whatever it
// was dereferenced into next). Never explicitly freed, same as before: the
// unique_ptr version was only ever destroyed at thread exit anyway, and the
// leak is one LookupCache (a few KB) per guest-created OS thread for the
// life of the process.
thread_local LookupCache* g_cache;

CacheSlot& slot_for(LookupCache& cache, uint32_t addr) {
    return cache.slots[(addr * 0x9E3779B1u) >> (32 - kCacheBits)];
}

void invalidate_cached() { g_cache_generation.fetch_add(1, std::memory_order_release); }

// Every loaded module occupies a distinct, non-overlapping guest VA range
// (the satellite DLLs are rebased offline before lifting to guarantee this --
// see tools/pe_rebase.py), so at most one module can contain a given address.
const RecompModule* module_containing_locked(uint32_t addr) {
    for (const RecompModule* m : g_modules)
        if (m->info && addr >= m->info->image_base && uint64_t(addr) < uint64_t(m->info->image_base) + m->info->image_size)
            return m;
    return nullptr;
}

const RecompModule* module_containing(uint32_t addr) {
    std::lock_guard lk(g_mu);
    return module_containing_locked(addr);
}

recomp_fn lookup_in_module(const RecompModule& m, uint32_t addr) {
    const RecompFnEntry* b = m.fn_table;
    const RecompFnEntry* e = m.fn_table + m.fn_count;
    const RecompFnEntry* it = std::lower_bound(b, e, addr, [](const RecompFnEntry& x, uint32_t a) { return x.addr < a; });
    return it != e && it->addr == addr ? it->fn : nullptr;
}

recomp_fn lookup_slow(uint32_t addr) {
#if defined(__SWITCH2__)
    StallTimer elapsed{stall_ticks.dispatch};
#endif
    // Check the mutable tables in one critical section. Module descriptors
    // and sorted function tables are immutable after registration.
    const RecompModule* module;
    {
        std::lock_guard lk(g_mu);
        if (auto o = g_overrides.find(addr); o != g_overrides.end()) return o->second;
        module=module_containing_locked(addr);
        if (!module) {
            if (auto t = g_thunks.find(addr); t != g_thunks.end()) return t->second;
            if (auto t = g_extra.find(addr); t != g_extra.end()) return t->second;
            return nullptr;
        }
    }
    if (recomp_fn fn = lookup_in_module(*module, addr)) return fn;
    // A runtime thunk can also occupy a gap in a guest module.
    std::lock_guard lk(g_mu);
    if (auto t = g_thunks.find(addr); t != g_thunks.end()) return t->second;
    if (auto t = g_extra.find(addr); t != g_extra.end()) return t->second;
    return nullptr;
}

}  // namespace

uint32_t containing_function(uint32_t addr) {
    const RecompModule* m = module_containing(addr);
    if (!m || !m->fn_count) return 0;
    const RecompFnEntry* b = m->fn_table;
    const RecompFnEntry* e = m->fn_table + m->fn_count;
    const RecompFnEntry* it = std::upper_bound(b, e, addr, [](uint32_t a, const RecompFnEntry& x) { return a < x.addr; });
    return it == b ? 0 : (it - 1)->addr;
}

recomp_fn override_function(uint32_t addr, recomp_fn fn) {
    recomp_fn original = nullptr;
    if (const RecompModule* m = module_containing(addr)) original = lookup_in_module(*m, addr);
    {
        std::lock_guard lk(g_mu);
        g_overrides[addr] = fn;
        if (dense_slot(addr))
            dense_targets[dense_index(addr)].store(nullptr,std::memory_order_release);
    }
    invalidate_cached();
    return original;
}

void register_module(const RecompModule& module) {
    std::lock_guard lk(g_mu);
    for (const RecompModule* m : g_modules)
        if (m == &module) return;  // idempotent: re-registering the same descriptor is a no-op
    g_modules.push_back(&module);
    if (module.info && uint64_t(module.info->image_base)+module.info->image_size>dense_base) {
        for (uint32_t base : {dense_base,com_base})
            for (uint32_t i=0;i<dense_count;++i) {
                const auto address=base+i*16;
                if (address-module.info->image_base < module.info->image_size)
                    dense_targets[dense_index(address)].store(nullptr,std::memory_order_release);
            }
    }
    invalidate_cached();
}

const RecompModule* find_module(const std::string& name) {
    std::lock_guard lk(g_mu);
    for (const RecompModule* m : g_modules)
        if (name == m->name) return m;
    return nullptr;
}

uint32_t alloc_import_thunks(uint32_t count) {
    static std::atomic<uint32_t> next{kThunkBase};
    return next.fetch_add(count * 16);
}

void reset_lookup_cache_for_current_thread() { g_cache = nullptr; }

static recomp_fn fill_lookup(uint32_t addr, uint64_t generation) {
    if (!g_cache) {
        g_cache = new LookupCache();
        g_cache->generation = generation;
    }
    LookupCache& cache = *g_cache;
    if (cache.generation != generation) {
        for (auto& slot : cache.slots) slot = {};
        for (auto& slot : cache.displaced) slot = {};
        cache.generation = generation;
    }
    CacheSlot& c = slot_for(cache, addr);
    auto spare = [&](uint32_t a) -> CacheSlot& { return cache.displaced[((a>>4) ^ (a>>16)) & 1023u]; };
    const auto& other = spare(addr);
    if (other.addr == addr && other.fn) return other.fn;
    recomp_fn fn = lookup_slow(addr);
    if (fn && addr) {
        if (c.fn) spare(c.addr) = c;
        c = {addr, fn};
    }
    return fn;
}

// Keep the primary hit in the caller. Cache allocation, retirement and the
// displaced slot share the same miss path for host calls and guest jumps.
static inline recomp_fn cached_sparse_target(uint32_t addr) {
    const uint64_t generation = g_cache_generation.load(std::memory_order_acquire);
    if (g_cache && g_cache->generation == generation) {
        const auto& hit = slot_for(*g_cache, addr);
        if (hit.addr == addr && hit.fn) return hit.fn;
    }
    return fill_lookup(addr, generation);
}

static inline recomp_fn cached_target(uint32_t addr) {
    if (dense_slot(addr)) {
        if (auto fn=dense_targets[dense_index(addr)].load(std::memory_order_acquire)) return fn;
    }
    return cached_sparse_target(addr);
}

recomp_fn lookup(uint32_t addr) { return cached_target(addr); }

uint32_t invoke(X86* c, uint32_t addr, std::initializer_list<uint32_t> args, bool callee_pops) {
    recomp_fn fn = lookup(addr);
    if (!fn) {
        record_unknown(addr);
        fatal("invoke: no function at 0x%08X", addr);
    }
    const uint32_t esp0 = c->esp;
    for (auto it = std::rbegin(args); it != std::rend(args); ++it) push32(c, *it);
    push32(c, kReturnSentinel);
    fn(c);
    if (!callee_pops) c->esp += uint32_t(args.size()) * 4;
    if (c->esp != esp0) log("invoke 0x%08X: stack imbalance %d bytes", addr, int(c->esp - esp0));
    c->esp = esp0;
    return c->eax;
}

}  // namespace rt

extern "C" void recomp_diag_u32(const char* tag, uint32_t a, uint32_t b) {
    // These high-frequency object notifications wrote over 100k lines per run.
    if (!std::strcmp(tag, "destructor-chunk-f_1037CB70") ||
        !std::strcmp(tag, "destructor-chunk-f_1037CBA0") ||
        !std::strcmp(tag, "destructor-chunk-f_1037CBD0")) return;
    rt::log("DIAG %s: a=0x%08X b=0x%08X", tag, a, b);
}

namespace rt {
std::atomic<int> g_call_trace{0};
void arm_call_trace(int count) {
    g_call_trace.store(count, std::memory_order_relaxed);
    log("calltrace: armed for %d calls", count);
}
}  // namespace rt

// Keep the diagnostic stack frame and trace-specific TLS off ordinary calls.
#if defined(__SWITCH2__)
namespace rt { extern std::atomic<bool> profile_frame_pulse; }
#endif
static void dispatch_with_diagnostics(X86* c, uint32_t target) {
#if defined(__SWITCH2__)
    if (rt::profile_frame_pulse.load(std::memory_order_acquire) &&
        rt::profile_indirect_enabled.load(std::memory_order_relaxed) &&
        rt::g_call_trace.load(std::memory_order_relaxed) <= 0) {
        if (auto fn = rt::cached_target(target)) {
            auto& ctx = rt::profile_indirect_context;
            struct Restore {
                std::atomic<uint64_t>& dest;
                uint64_t saved;
                ~Restore() { dest.store(saved, std::memory_order_relaxed); }
            } restore{ctx, ctx.load(std::memory_order_relaxed)};
            ctx.store((uint64_t(target) << 32) | rd32(c->esp), std::memory_order_relaxed);
            fn(c);
            return;
        }
    }
#endif
    // Diagnostic: every indirect call made from inside CProjectile::DoVector
    // (client copy 0x10498BF0, server copy 0x1074ED40), whole session, capped.
    static const bool trace_fire = std::getenv("FEAR2_TRACE_FIRE") != nullptr;
    if (trace_fire) {
        const uint32_t ret = rd32(c->esp);
        // f_1042DC80 (client fire) asks the database for VectorsPerRound right after
        // f_1042C8C0 filled its locals: dir at +0x10, pos at +0x1C, setup block at +0x34.
        if (ret == 0x1042DEA9u) {
            static std::atomic<int> sbudget{40};
            if (sbudget.fetch_sub(1, std::memory_order_relaxed) > 0) {
                const uint32_t base = c->esp + 4 + 16;  // caller esp before the 4 pushed args
                if (rt::guest_span_backed(base, 0x100)) {
                    float f[64];
                    for (int i = 0; i < 64; ++i) {
                        const uint32_t bits = rd32(base + 4 * i);
                        std::memcpy(&f[i], &bits, 4);
                    }
                    rt::log("fireframe: range=%.1f dir@10=(%.3f %.3f %.3f) pos@1C=(%.1f %.1f %.1f)", f[3], f[4], f[5],
                            f[6], f[7], f[8], f[9]);
                    for (int row = 0x30; row < 0x100; row += 0x20) {
                        const int i = row / 4;
                        rt::log("fireframe: +%02X %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f", row, f[i], f[i + 1],
                                f[i + 2], f[i + 3], f[i + 4], f[i + 5], f[i + 6], f[i + 7]);
                    }
                }
            }
        }
        // Client fire position/path (CClientWeapon f_1042C8C0, ends at 0x1042D120)
        // and its caller f_1042DC80 (fire, up to 0x1042E000; 0x1042E1E0 is a per-frame caller).
        if ((ret >= 0x1042C8C0u && ret < 0x1042D120u) || (ret >= 0x1042DC80u && ret < 0x1042E000u)) {
            static std::atomic<int> fbudget{-1};
            int b = fbudget.load(std::memory_order_relaxed);
            if (b < 0) {
                b = 600;
                fbudget.store(b, std::memory_order_relaxed);
            }
            if (b > 0 && fbudget.fetch_sub(1, std::memory_order_relaxed) > 0) {
                if (recomp_fn fn = rt::lookup(target)) {
                    const uint32_t ecx = c->ecx, a[3] = {rd32(c->esp + 4), rd32(c->esp + 8), rd32(c->esp + 12)};
                    fn(c);
                    float v[3][3] = {};
                    for (int k = 0; k < 3; ++k)
                        if (rt::guest_span_backed(a[k], 12))
                            for (int i = 0; i < 3; ++i) {
                                const uint32_t bits = rd32(a[k] + 4 * i);
                                std::memcpy(&v[k][i], &bits, 4);
                            }
                    rt::log("firepos: %08X -> %08X ecx=%08X args %08X %08X %08X = %08X  *a0(%.1f %.1f %.1f) *a1(%.1f %.1f %.1f) *a2(%.1f %.1f %.1f)",
                            ret, target, ecx, a[0], a[1], a[2], c->eax, v[0][0], v[0][1], v[0][2], v[1][0], v[1][1],
                            v[1][2], v[2][0], v[2][1], v[2][2]);
                    return;
                }
            }
        }
        if ((ret >= 0x10498BF0u && ret < 0x10499400u) || (ret >= 0x1074ED40u && ret < 0x1074F460u)) {
            static std::atomic<int> budget{-1};
            int b = budget.load(std::memory_order_relaxed);
            if (b < 0) {
                b = 1500;
                budget.store(b, std::memory_order_relaxed);
            }
            if (b > 0 && budget.fetch_sub(1, std::memory_order_relaxed) > 0) {
                if (recomp_fn fn = rt::lookup(target)) {
                    const uint32_t ecx = c->ecx, a0 = rd32(c->esp + 4), a1 = rd32(c->esp + 8), a2 = rd32(c->esp + 12);
                    float q[6] = {};
                    if (rt::guest_span_backed(a0, 24))
                        for (int i = 0; i < 6; ++i) {
                            const uint32_t bits = rd32(a0 + 4 * i);
                            std::memcpy(&q[i], &bits, 4);
                        }
                    fn(c);
                    rt::log("dovec %s: %08X -> %08X ecx=%08X args %08X %08X %08X = %08X  a0:(%.1f %.1f %.1f)(%.1f %.1f %.1f)",
                            ret < 0x10600000u ? "client" : "server", ret, target, ecx, a0, a1, a2, c->eax, q[0], q[1],
                            q[2], q[3], q[4], q[5]);
                    return;
                }
            }
        }
    }
    // Engine -> GameServer callbacks (OnMessage, object messages, updates).
    if (rt::g_call_trace.load(std::memory_order_relaxed) > 0 && target >= 0x10601000u && target < 0x10980000u) {
        const uint32_t ret = rd32(c->esp);
        if (ret >= 0x00401000u && ret < 0x0066D000u && rt::g_call_trace.fetch_sub(1, std::memory_order_relaxed) > 0) {
            if (recomp_fn fn = rt::lookup(target)) {
                const uint32_t ecx = c->ecx, a0 = rd32(c->esp + 4), a1 = rd32(c->esp + 8), a2 = rd32(c->esp + 12);
                rt::log("calltrace: cb> %08X -> %08X ecx=%08X args %08X %08X %08X", ret, target, ecx, a0, a1, a2);
                fn(c);
                rt::log("calltrace: cb< %08X = %08X", target, c->eax);
                return;
            }
        }
    }
    if (rt::g_call_trace.load(std::memory_order_relaxed) > 0 && target >= 0x00401000u && target < 0x0066D000u) {
        const uint32_t ret = rd32(c->esp);
        const bool from_game = ret >= 0x10601000u && ret < 0x10980000u;  // GameServer only
        if (from_game && rt::g_call_trace.fetch_sub(1, std::memory_order_relaxed) > 0) {
            if (recomp_fn fn = rt::lookup(target)) {
                const uint32_t ecx = c->ecx, a0 = rd32(c->esp + 4), a1 = rd32(c->esp + 8), a2 = rd32(c->esp + 12);
                fn(c);
                rt::log("calltrace: %08X -> %08X ecx=%08X args %08X %08X %08X = %08X", ret, target, ecx, a0, a1, a2,
                        c->eax);
                return;
            }
        }
    }
    if (recomp_fn fn = rt::lookup(target)) {
#if defined(__SWITCH__)
        static const bool load_trace = std::getenv("FEAR2_TRACE_LOAD") != nullptr;
        if (!load_trace && !rt::profile_indirect_enabled.load(std::memory_order_relaxed)) {
            fn(c);
            return;
        }
        // Both client event wrappers use the same list dispatcher.
        static thread_local unsigned event_budget = 0;
        static thread_local unsigned events = 0;
        const bool event = target == 0x1037CB70u || target == 0x1037CBA0u;
        // One trace owner per run. Repeated bit reads and allocations used
        // to exhaust the whole trace before the first object was registered.
        struct LoadTrace {
            uint64_t pairs[2048]{};
            unsigned unique = 0, calls = 0;
        };
        static LoadTrace load;
        static std::atomic_flag claimed = ATOMIC_FLAG_INIT;
        static thread_local bool after_load = false;
        static thread_local bool traced_load = false;
        static thread_local bool reached_scan = false;
        if (event && ++events <= 6) event_budget = 48;
        if (event_budget) {
            --event_budget;
            const uint32_t ret = rd32(c->esp);
            rt::log("client-event enter %08X from %08X this=%08X sp=%08X", target, ret, c->ecx, c->esp);
            fn(c);
            rt::log("client-event return %08X sp=%08X", target, c->esp);
            if (event) event_budget = 0;
            if (!traced_load && target == 0x1037CBA0u && ret == 0x0043C478u) {
                traced_load = true;
                after_load = !claimed.test_and_set(std::memory_order_relaxed);
                rt::log("level-load: callbacks complete, committed=%llu MiB", (unsigned long long)(rt::committed_bytes() >> 20));
            }
            return;
        }
        if (after_load) {
            const unsigned seq = ++load.calls;
            const uint32_t caller = rd32(c->esp);
            // Skip verbose tracing for the now-confirmed initialization path.
            // Start the unique-site budget at the first mission range parse.
            if (caller == 0x103FB9C2u && !reached_scan) {
                reached_scan = true;
                rt::log("world: range parser reached at call %u", seq);
            }
            const uint64_t pair = (uint64_t(target) << 32) | caller;
            bool trace = seq < 100 && (target == 0x10454AD0u || target == 0x10454970u);
            if (reached_scan && load.unique < 32) {
                unsigned slot = ((target * 2654435761u) ^ (caller * 40503u)) >> 21;
                while (load.pairs[slot] && load.pairs[slot] != pair)
                    slot = (slot + 1) & 2047;
                if (!load.pairs[slot]) {
                    load.pairs[slot] = pair;
                    ++load.unique;
                    trace = true;
                }
            }
            // Sampling keeps progress visible even for a tight repeat loop.
            if (!(seq & (seq - 1)) || !(seq & 0x3ffff)) trace = true;
            if (seq >= 4194304) after_load = false;
            if (trace) {
                rt::log("world #%u > %08X from %08X this=%08X sp=%08X", seq, target, caller, c->ecx, c->esp);
                const uint32_t before = c->esp;
                fn(c);
                if ((target == 0x10454AD0u && caller == 0x10454AC4u) ||
                    (target == 0x10454970u && caller == 0x1044991Au)) {
                    const uint32_t expected = before + (target == 0x10454AD0u ? 8 : 12);
                    rt::log("world object %08X stack=%08X expected=%08X %s", target, c->esp, expected,
                            c->esp == expected ? "balanced" : "MISMATCH");
                }
                rt::log("world #%u < %08X eax=%08X sp=%08X", seq, target, c->eax, c->esp);
                return;
            }
        }
        if (rt::profile_indirect_enabled.load(std::memory_order_relaxed)) {
            struct ContextScope {
                uint64_t previous;
                ~ContextScope() { rt::profile_indirect_context.store(previous, std::memory_order_relaxed); }
            } scope{rt::profile_indirect_context.load(std::memory_order_relaxed)};
            const uint32_t caller = rd32(c->esp);
            const uint64_t key = (uint64_t(target) << 32) | caller;
            rt::profile_indirect_context.store(key, std::memory_order_relaxed);
            // Start at network initialization, after profile and settings I/O.
            // Filter repeated lookup sites and database traffic before budgeting.
            static thread_local bool tracing = false;
            static thread_local uint64_t seen[128]{};
            static thread_local unsigned lines = 0;
            if (caller == 0x1037476Au) tracing = true;
            if (tracing && lines < 96 && (target < 0x10000000u || target >= 0x10300000u)) {
                unsigned slot = ((target >> 3) ^ caller) & 127;
                while (seen[slot] && seen[slot] != key) slot = (slot + 1) & 127;
                if (!seen[slot]) {
                    seen[slot] = key;
                    rt::log("client-call #%u %08X from %08X sp=%08X", ++lines, target, caller, c->esp);
                    if (lines == 96) rt::log("client-call limit reached; direct checkpoints still active");
                }
            }
            if (caller == 0x00476AE2u) {
                const uint32_t sp = c->esp, esi = c->esi, edi = c->edi;
                fn(c);
                rt::log("network init result=%02X sp=%08X expected=%08X saved-regs=%s",
                        c->eax & 255, c->esp, sp + 12, c->esi == esi && c->edi == edi ? "ok" : "changed");
            } else if (target == 0x00469A69u) {
                static std::atomic<unsigned> paths{0};
                const unsigned seq = ++paths;
                const uint32_t sp = c->esp;
                fn(c);
                if (seq <= 3 || !(seq & (seq - 1)))
                    rt::log("asset path returned #%u sp=%08X expected=%08X", seq, c->esp, sp + 12);
            } else fn(c);
            return;
        }
#endif
        fn(c);
        return;
    }
    // A jump into the middle of an active function (catch continuation, __except block).
    recomp_resume_at(target);
    rt::record_unknown(target);
    rt::fatal("call to unknown target 0x%08X (return address 0x%08X)", target, rd32(c->esp));
}

// Keep the common COM path a leaf tail call on AArch64. TLS access and
// static initialization both require saving LR if inlined into recomp_call.
static std::atomic<unsigned char> trace_mode{0}; // unknown, normal, tracing
#if defined(__GNUC__)
__attribute__((noinline,cold))
#endif
static void initialize_dispatch(X86* c, uint32_t target) {
    static const bool trace = std::getenv("FEAR2_TRACE_FIRE") != nullptr
#if defined(__SWITCH__)
        || std::getenv("FEAR2_TRACE_LOAD") != nullptr
#endif
        ;
    trace_mode.store(trace ? 2 : 1,std::memory_order_relaxed);
    recomp_call(c,target);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void dispatch_sparse(X86* c, uint32_t target) {
    if (auto fn=rt::cached_sparse_target(target)) return fn(c);
    dispatch_with_diagnostics(c,target);
}

extern "C" void recomp_call(X86* c, uint32_t target) {
    const auto mode=trace_mode.load(std::memory_order_relaxed);
    if (!mode) return initialize_dispatch(c,target);
    if (mode==1 && rt::g_call_trace.load(std::memory_order_relaxed) <= 0
#if defined(__SWITCH__)
        && !rt::profile_indirect_enabled.load(std::memory_order_relaxed)
#endif
    ) {
        if (rt::dense_slot(target)) {
            if (auto fn=rt::dense_targets[rt::dense_index(target)].load(std::memory_order_acquire))
                return fn(c);
        }
        return dispatch_sparse(c,target);
    }
    dispatch_with_diagnostics(c,target);
}
