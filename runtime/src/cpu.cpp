// CPU services called from generated code, plus logging.
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include "recomp/stall_ticks.h"
#include "recomp/experiments.h"
#include "recomp/combat_mode.h"
#include "recomp/performance_mode.h"
extern "C" {
unsigned fear2_perf_generation=1;
unsigned fear2_light_tests=0, fear2_light_filtered=0;
}
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <ctime>
#include <mutex>
#include <unordered_map>
#include <unistd.h>
#if defined(__SWITCH__)
#include <switch.h>
#elif defined(_WIN32)
// MinGW has no execinfo.h (backtrace) and no real sigaction/sigaltstack; the
// headless debug harness (platform/headless) is meant to be run under a
// real debugger anyway, which intercepts the exception before any handler
// here would run.
#else
#if !defined(__ANDROID__)
#include <execinfo.h>
#endif
#include <signal.h>
#endif

#include "recomp/host.h"
#include "recomp/startup_trace.h"

extern "C" { unsigned fear2_experiment_bits = FEAR2_EXP_DEFAULT; unsigned fear2_geom_gen = 0; unsigned fear2_relaxed_loads = 0; }
namespace rt {

namespace {

// Host backtrace to stderr (none on Horizon: crashes go through libnx's exception hook).
void host_backtrace(int depth) {
#if defined(__SWITCH__) || defined(__ANDROID__) || defined(_WIN32)
    (void)depth;
#else
    void* frames[48];
    const int n = backtrace(frames, std::min(depth, 48));
    backtrace_symbols_fd(frames, n, 2);
#endif
}

}  // namespace

#if defined(__SWITCH__)
// Log lines are appended to a buffer and written to the SD card by a background libnx
// thread every ~200 ms: synchronous fsFileWrite cost the main thread ~1.7% (2026-12-23 profile).
// fatal/crash paths drain synchronously first. FEAR2_SYNC_LOG=1 writes every line directly.
namespace {
::Mutex log_mu;
char log_pending[1 << 17];
size_t log_len = 0;
char log_out[1 << 17];
::Mutex log_out_mu;
::Thread log_thread;
int log_mode = -1;  // -1 unknown, 0 sync, 1 async
}  // namespace
void log_drain() {
    mutexLock(&log_out_mu);
    mutexLock(&log_mu);
    const size_t n = log_len;
    if (n) std::memcpy(log_out, log_pending, n);
    log_len = 0;
    mutexUnlock(&log_mu);
    if (n) { std::fwrite(log_out, 1, n, stderr); std::fflush(stderr); }
    mutexUnlock(&log_out_mu);
}
namespace {
void log_thread_main(void*) {
    for (;;) { svcSleepThread(200000000ll); log_drain(); }
}
bool log_async() {
    if (log_mode >= 0) return log_mode == 1;
    mutexLock(&log_mu);
    if (log_mode < 0) {
        const char* v = std::getenv("FEAR2_SYNC_LOG");
        int mode = (v && v[0] == '1') ? 0 : 1;
        if (mode == 1 && (R_FAILED(threadCreate(&log_thread, log_thread_main, nullptr, nullptr, 0x8000, 0x2C, -2)) ||
                          R_FAILED(threadStart(&log_thread))))
            mode = 0;
        if (mode == 1) std::atexit(log_drain);
        log_mode = mode;
    }
    mutexUnlock(&log_mu);
    return log_mode == 1;
}
}  // namespace
#else
void log_drain() {}
#endif

void log(const char* fmt, ...) {
#if defined(__SWITCH2__)
    rt::StallTimer elapsed{rt::stall_ticks.log};
#endif
    // One fprintf per line, with a millisecond timestamp since start, so lines
    // from different threads do not interleave.
    static const auto t0 = std::chrono::steady_clock::now();
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    char buf[3072];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#if defined(__SWITCH__)
    if (fear2_experiment(FEAR2_EXP_ASYNC_LOG) && log_async()) {
        char line[3200];
        int n = std::snprintf(line, sizeof line, "[rt %6lld.%03lld] %s\n", ms / 1000, ms % 1000, buf);
        if (n < 0) return;
        if (size_t(n) >= sizeof line) n = int(sizeof line - 1);
        mutexLock(&log_mu);
        if (log_len + size_t(n) > sizeof log_pending) { mutexUnlock(&log_mu); log_drain(); mutexLock(&log_mu); }
        std::memcpy(log_pending + log_len, line, size_t(n));
        log_len += size_t(n);
        mutexUnlock(&log_mu);
        return;
    }
    if (log_len) log_drain();  // keep order when the async experiment is switched off
#endif
    std::fprintf(stderr, "[rt %6lld.%03lld] %s\n", ms / 1000, ms % 1000, buf);
}

void fatal(const char* fmt, ...) {
    log_drain();
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "[rt] FATAL (thread %u): ", current_thread_id());
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    va_end(ap);
    if (X86* c = current_cpu())
        std::fprintf(stderr, "  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X [esp]=%08X\n",
                     c->eax, c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi, guest_span_backed(c->esp,4) ? rd32(c->esp) : 0);
    if (X86* c = current_cpu()) {
        // Memory around the general registers that look like guest pointers.
        const uint32_t regs[] = {c->eax, c->ecx, c->edx, c->ebx, c->esi, c->edi, c->ebp};
        const char* names[] = {"eax", "ecx", "edx", "ebx", "esi", "edi", "ebp"};
        for (int i = 0; i < 7; ++i) {
            const uint32_t r = regs[i];
            if (r >= 0x80000000u || !guest_span_backed(r,32)) continue;
            std::fprintf(stderr, "  [%s=%08X]:", names[i], r);
            for (int k = 0; k < 8; ++k) std::fprintf(stderr, " %08X", rd32(r + 4 * k));
            std::fprintf(stderr, "\n");
        }
    }
    if (X86* c = current_cpu(); c && guest_span_backed(c->esp,96)) {
        std::fprintf(stderr, "  stack:");
        for (int k = 0; k < 24; ++k) std::fprintf(stderr, "%s%08X", k % 8 ? " " : "\n    ", rd32(c->esp + 4 * k));
        std::fprintf(stderr, "\n");
    }
    host_backtrace(32);
    dump_watch();
    std::fflush(stderr);
    // Let a stderr tee (the log file on iOS) write the lines above before the process dies.
    usleep(300 * 1000);
    std::abort();
}

namespace {

void report_crash(const char* what, uintptr_t fault) {
    log_drain();
    const uintptr_t base = reinterpret_cast<uintptr_t>(recomp_mem);
    std::fprintf(stderr, "[rt] CRASH (thread %u): %s at host %p", current_thread_id(), what, reinterpret_cast<void*>(fault));
    if (fault >= base && fault - base < (1ull << 32)) std::fprintf(stderr, " (guest 0x%08X)", uint32_t(fault - base));
    std::fprintf(stderr, "\n");
    if (X86* c = current_cpu())
        std::fprintf(stderr, "  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n", c->eax,
                     c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi);
    // The guest stack: return addresses on it name the game functions involved.
    if (X86* c = current_cpu(); c && c->esp < 0x7FFF0000 && guest_span_backed(c->esp,128)) {
        std::fprintf(stderr, "  stack:");
        for (int k = 0; k < 32; ++k) std::fprintf(stderr, "%s%08X", k % 8 ? " " : "\n    ", rd32(c->esp + 4 * k));
        std::fprintf(stderr, "\n");
    }
    host_backtrace(48);
    dump_watch();
    std::fflush(stderr);
}

#if !defined(__SWITCH__) && !defined(_WIN32)
void crash_handler(int sig, siginfo_t* info, void*) {
    char what[32];
    std::snprintf(what, sizeof what, "signal %d", sig);
    report_crash(what, reinterpret_cast<uintptr_t>(info->si_addr));
    _exit(128 + sig);
}
#endif

}  // namespace

}  // namespace rt

#if defined(__SWITCH__)
// libnx calls this for a CPU exception in any thread (abort, data/instruction
// abort, alignment). pc and lr are logged relative to main(), which relocates
// with the image (libnx's __start__ is an absolute 0): the ELF address is
// main's (`aarch64-none-elf-nm fear2.elf | grep " main$"`) plus the offset,
// which `aarch64-none-elf-addr2line -f -C -e fear2.elf` names.
int main(int, char**);
extern "C" {
alignas(16) u8 __nx_exception_stack[0x10000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void __libnx_exception_handler(ThreadExceptionDump* ctx) {
    // Raw write first, before anything that could itself fail from exception
    // context (fprintf/stdio locking, current_cpu()'s thread-local lookup):
    // pc and far as given, unadjusted, so this line survives even if main's
    // own address somehow can't be taken here. &main itself is already used
    // for the same purpose a few lines below and has not been observed to
    // fail, but this call costs nothing extra and does not depend on it.
    rt::startup_trace("exception.main-relative", ctx->pc.x - uintptr_t(&main), ctx->lr.x - uintptr_t(&main), ctx->error_desc);
    rt::startup_trace("exception.raw.pc", uint64_t(ctx->error_desc), uint64_t(ctx->pc.x));
    rt::startup_trace("exception.raw.far", uint64_t(ctx->far.x));
    char what[128];
    const long long base = (long long)(uintptr_t)&main;
    std::snprintf(what, sizeof what, "exception %u, pc main%+lld lr main%+lld", ctx->error_desc,
                  (long long)ctx->pc.x - base, (long long)ctx->lr.x - base);
    rt::startup_trace("exception.offsets", uint64_t((long long)ctx->pc.x - base), uint64_t((long long)ctx->lr.x - base));
    rt::report_crash(what, uintptr_t(ctx->far.x));
    svcSleepThread(300'000'000);  // let the log reach the SD card
    svcExitProcess();
}
}
#endif

namespace rt {

void install_crash_handler() {
#if !defined(__SWITCH__) && !defined(__ANDROID__) && !defined(_WIN32)  // Android keeps its native tombstone handler; run the headless harness under a real debugger instead.
    static char altstack[1 << 16];
    stack_t ss{};
    ss.ss_sp = altstack;
    ss.ss_size = sizeof altstack;
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(s, &sa, nullptr);
#endif
}

}  // namespace rt

extern "C" {

void recomp_unimpl(X86* c, uint32_t addr, const char* what) {
    rt::fatal("unimplemented instruction '%s' at 0x%08X", what, addr);
}

void recomp_trap(X86* c, uint32_t addr, const char* what) {
    rt::fatal("trap '%s' at 0x%08X", what, addr);
}

// --check-esp builds: a function reached ret with a different esp than on entry.
// The first few reports per function are logged; the innermost one points at
// the unbalanced callee (usually a shim with the wrong argument count).
void recomp_esp_mismatch(X86* c, uint32_t fn, uint32_t esp0, uint32_t ret_addr) {
    static std::mutex mu;
    static std::unordered_map<uint32_t, int> seen;
    std::lock_guard lk(mu);
    if (seen[fn]++ >= 2) return;
    std::fprintf(stderr, "[rt] esp imbalance in f_%08X at ret 0x%08X: entry %08X, now %08X (%+d) [thread %u]\n", fn, ret_addr,
                 esp0, c->esp, int(c->esp - esp0), rt::current_thread_id());
}

void recomp_div_error(X86* c, uint32_t addr) {
    rt::fatal("integer divide by zero at 0x%08X", addr);
}

void recomp_missing_import(X86* c, const char* dll, const char* name, uint16_t ordinal) {
    rt::fatal("missing import %s!%s (#%u), called from 0x%08X", dll, *name ? name : "?", ordinal, rd32(c->esp));
}

// Reports a Pentium 4-class CPU with SSE/SSE2 (what the game was built for).
void recomp_cpuid(X86* c) {
    switch (c->eax) {
        case 0:
            c->eax = 1;
            std::memcpy(&c->ebx, "Genu", 4);
            std::memcpy(&c->edx, "ineI", 4);
            std::memcpy(&c->ecx, "ntel", 4);
            break;
        case 1:
            c->eax = 0x00000F29;  // family 15
            c->ebx = 0x00040800;  // 4 logical processors
            c->ecx = 0;
            c->edx = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
            break;
        case 0x80000000:
            c->eax = 0x80000000;
            c->ebx = c->ecx = c->edx = 0;
            break;
        default:
            c->eax = c->ebx = c->ecx = c->edx = 0;
            break;
    }
}

int fear2_native_collision(void) {
#if defined(__SWITCH2__)
    return combat::native();
#else
    static const bool enabled=std::getenv("FEAR2_ORIGINAL_COLLISION")==nullptr;
    return enabled;
#endif
}

uint64_t recomp_rdtsc(void) {
#if defined(__SWITCH2__)
    // The physics monitor requests nanoseconds at both ends of many
    // short scopes. Avoid the timespec conversion on a 19.2 MHz timer.
    // Split the quotient to keep tick*625 from overflowing after long uptime.
    if (armGetSystemTickFreq()==19200000ull) {
        const uint64_t ticks=armGetSystemTick();
        return (ticks/12)*625 + ((ticks%12)*625)/12;
    }
#endif
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

// 80-bit extended <-> double.
double recomp_rdf80(uint32_t a) {
    uint64_t mant;
    uint16_t se;
    std::memcpy(&mant, RECOMP_MEM(a), 8);
    std::memcpy(&se, RECOMP_MEM(a + 8), 2);
    const int sign = se >> 15, exp = se & 0x7FFF;
    double v;
    if (exp == 0 && mant == 0) v = 0.0;
    else if (exp == 0x7FFF) v = (mant << 1) ? NAN : INFINITY;
    else v = std::ldexp(double(mant), exp - 16383 - 63);
    return sign ? -v : v;
}

void recomp_wrf80(uint32_t a, double v) {
    uint64_t mant = 0;
    uint16_t se = std::signbit(v) ? 0x8000 : 0;
    if (std::isnan(v)) {
        se |= 0x7FFF;
        mant = 0xC000000000000000ull;
    } else if (std::isinf(v)) {
        se |= 0x7FFF;
        mant = 0x8000000000000000ull;
    } else if (v != 0) {
        int e;
        const double f = std::frexp(std::fabs(v), &e);  // f in [0.5, 1)
        mant = uint64_t(std::ldexp(f, 64));
        se |= uint16_t(e - 1 + 16383);
    }
    std::memcpy(RECOMP_MEM(a), &mant, 8);
    std::memcpy(RECOMP_MEM(a + 8), &se, 2);
}

}  // extern "C"

#if defined(__SWITCH2__)
#include "recomp/combat_probes.h"
namespace {
// One coherent exchange per counter. 40 tick bits cover over 15 hours at
// 19.2 MHz, with room for 16 million calls in each 120-frame window.
constexpr uint64_t callUnit=1ull<<40;
std::atomic<uint64_t> probes[probe_count]{};
#define PROBE_NAME(a) #a,
constexpr const char* probeNames[]={FRAME_PROBES(PROBE_NAME)};
}
// Native trail vertex loop (gameclient 1044A720). FEAR2_NATIVE_TRAIL=0 restores the lifted loop.
extern "C" int fear2_native_trail() {
    static int state=-1;
    if (state<0) {
        const char* v=std::getenv("FEAR2_NATIVE_TRAIL");
        state=!(v && v[0]=='0');
        rt::log("native: trail loop %s",state ? "on" : "off (FEAR2_NATIVE_TRAIL=0)");
    }
    return state;
}
extern "C" uint64_t fear2_probe_start() {
    return combat::profile() ? armGetSystemTick() : 0;
}
namespace {
std::atomic<uint64_t> com_ticks{0}, com_calls{0};
}
extern "C" void fear2_com_finish(uint64_t start) {
    com_ticks.fetch_add(armGetSystemTick()-start,std::memory_order_relaxed);
    com_calls.fetch_add(1,std::memory_order_relaxed);
}
// Totals since the previous call: COM method calls and their wall time in ms.
extern "C" double fear2_com_take(uint64_t* calls) {
    *calls=com_calls.exchange(0,std::memory_order_relaxed);
    return armTicksToNs(com_ticks.exchange(0,std::memory_order_relaxed))/1e6;
}
extern "C" void fear2_probe_finish(unsigned id,uint64_t start) {
    const auto elapsed=armGetSystemTick()-start;
    probes[id].fetch_add(callUnit+elapsed,std::memory_order_relaxed);
}
namespace {
struct ViewSlot {
    std::atomic<uint64_t> cost{0},site{0};
};
ViewSlot view_calls[160];
}
extern "C" void fear2_view_finish(unsigned slot,unsigned pc,unsigned target,uint64_t start) {
    const uint64_t elapsed=armGetSystemTick()-start;
    auto& entry=view_calls[slot];
    entry.site.store((uint64_t(pc)<<32)|target,std::memory_order_relaxed);
    entry.cost.fetch_add(callUnit+elapsed,std::memory_order_relaxed);
}
namespace {
// Targets are stable code addresses. Assign each its own counter once,
// so two overlapping worker calls never exchange labels.
struct ContactSlot {
    std::atomic<unsigned> target{0};
    std::atomic<uint64_t> cost{0};
};
ContactSlot contact_calls[64];
}
extern "C" void fear2_contact_finish(unsigned target,uint64_t start) {
    const auto ticks=armGetSystemTick()-start;
    for (auto& slot:contact_calls) {
        unsigned key=slot.target.load(std::memory_order_relaxed);
        if (!key && slot.target.compare_exchange_strong(key,target,std::memory_order_relaxed)) key=target;
        if (key!=target) continue;
        slot.cost.fetch_add(callUnit+ticks,std::memory_order_relaxed);
        return;
    }
}
static void report_contacts(unsigned frame,unsigned frames,bool enabled) {
    struct Sample {uint64_t ticks,calls;unsigned target;};
    Sample top[8]{};  // physics contacts plus the object-callback call sites
    unsigned total=0;
    for (auto& slot:contact_calls) {
        const auto v=slot.cost.exchange(0,std::memory_order_relaxed);
        if (!v || !enabled || !frames) continue;
        Sample h{v%callUnit,v/callUnit,slot.target.load(std::memory_order_relaxed)};
        total+=unsigned(h.calls);
        for(auto& item:top) if(h.ticks>item.ticks) {
            const auto old=item; item=h; h=old;
        }
    }
    if(total<16) return;
    char summary[512]={};
    size_t used=0;
    for(const auto& h:top) if(h.calls && used+52<sizeof summary)
        used+=std::snprintf(summary+used,sizeof(summary)-used," %08X=%.3f/%u",
            h.target,armTicksToNs(h.ticks)/(1000.0*h.calls),unsigned(h.calls));
    rt::log("contact-sample: frame=%u samples=%u rate=1/64 target=mean-us/count%s",frame,total,summary);
}
static void report_views(unsigned frame,unsigned frames,bool enabled) {
    struct Hit {uint64_t ticks,site,calls;};
    Hit top[6]{};
    for (auto& slot:view_calls) {
        const uint64_t v=slot.cost.exchange(0,std::memory_order_relaxed);
        if(!v || !enabled || !frames) continue;
        Hit h{v%callUnit,slot.site.load(std::memory_order_relaxed),v/callUnit};
        for(auto& item:top) if(h.ticks>item.ticks) {
            const Hit old=item; item=h; h=old;
        }
    }
    if(!top[0].ticks) return;
    char summary[384]={};
    size_t used=0;
    for(const auto& h:top) if(h.ticks && used+60<sizeof summary)
        used+=std::snprintf(summary+used,sizeof(summary)-used," %08X>%08X=%.3f/%u",
            unsigned(h.site>>32),unsigned(h.site),armTicksToNs(h.ticks)/(1e6*frames),unsigned(h.calls));
    rt::log("client-view: frame=%u returnPC>lastTarget=inclusive-ms-per-frame/calls%s",frame,summary);
}
// HUD root finder (2026-12-23): sampled at entry of 0058D890, the outermost function
// seen above the HUD script interpreter 005A4B70 (reached through an indirect call).
// Records the first six code-looking dwords on the guest stack (return addresses of the
// call chain, heuristically) and logs the most common chains once per perf window.
namespace {
struct HudChain { uint32_t key[6]; unsigned count; };
HudChain hud_chains[48];
unsigned hud_calls=0;
std::atomic_flag hud_lock=ATOMIC_FLAG_INIT;
bool hud_code(uint32_t v) {
    return (v>=0x00401000u && v<0x006C0000u) || (v>=0x10300000u && v<0x10C00000u);
}
void report_hud(unsigned frame,unsigned frames) {
    HudChain copy[48];
    while (hud_lock.test_and_set(std::memory_order_acquire)) {}
    std::memcpy(copy,hud_chains,sizeof copy);
    const unsigned calls=hud_calls;
    hud_calls=0;
    for (auto& h : hud_chains) h={};
    hud_lock.clear(std::memory_order_release);
    if (!frames || !calls) return;
    std::sort(std::begin(copy),std::end(copy),[](const HudChain& x,const HudChain& y){ return x.count>y.count; });
    char text[700]={};
    size_t used=0;
    for (int i=0;i<4 && copy[i].count;++i) {
        const auto& t=copy[i];
        used+=std::snprintf(text+used,sizeof(text)-used," [%u] %08X<%08X<%08X<%08X<%08X<%08X",t.count,
                            t.key[0],t.key[1],t.key[2],t.key[3],t.key[4],t.key[5]);
    }
    rt::log("hud-root: frame=%u calls-per-frame=%.2f chains%s",frame,double(calls)/frames,text);
}
}  // namespace
extern "C" void fear2_hud_sample(uint32_t esp) {
    uint32_t key[6]={};
    int k=0;
    if (rt::guest_span_backed(esp,1024))
        for (uint32_t a=esp;a<esp+1024 && k<6;a+=4) { const uint32_t v=rd32(a); if (hud_code(v)) key[k++]=v; }
    while (hud_lock.test_and_set(std::memory_order_acquire)) {}
    ++hud_calls;
    HudChain* free_slot=nullptr;
    bool found=false;
    for (auto& h : hud_chains) {
        if (h.count && std::memcmp(h.key,key,sizeof key)==0) { ++h.count; found=true; break; }
        if (!h.count && !free_slot) free_slot=&h;
    }
    if (!found && free_slot) { std::memcpy(free_slot->key,key,sizeof key); free_slot->count=1; }
    hud_lock.clear(std::memory_order_release);
}
// HUD/Flash script VM (005A4B70) top-level timing, main game thread only (2026-12-23).
// The inclusive probe double-counts recursion; this times only depth 0->1->0 entries and
// attributes each to the first three code-looking stack dwords outside the Flash/AS range
// 0x560000-0x5B0000 (the call site that entered the VM).
namespace {
struct VmRoot { uint32_t key[3]; unsigned calls; uint64_t ticks; };
VmRoot vm_roots[32];
unsigned vm_depth=0, vm_top_calls=0;
uint64_t vm_start=0, vm_ticks=0;
uint32_t vm_key[3]={};
bool vm_outside(uint32_t v) {
    return ((v>=0x00401000u && v<0x00560000u) || (v>=0x005B0000u && v<0x006C0000u) ||
            (v>=0x10300000u && v<0x10C00000u));
}
void report_vm(unsigned frame,unsigned frames) {
    VmRoot copy[32];
    std::memcpy(copy,vm_roots,sizeof copy);
    for (auto& r : vm_roots) r={};
    const unsigned calls=vm_top_calls; const uint64_t ticks=vm_ticks;
    vm_top_calls=0; vm_ticks=0; vm_depth=0;   // Present runs outside the VM; also heals unwinds
    if (!frames || !calls) return;
    std::sort(std::begin(copy),std::end(copy),[](const VmRoot& x,const VmRoot& y){ return x.ticks>y.ticks; });
    char text[700]={};
    size_t used=0;
    for (int i=0;i<5 && copy[i].calls;++i)
        used+=std::snprintf(text+used,sizeof(text)-used," [%.3f/%.2f] %08X<%08X<%08X",
                            armTicksToNs(copy[i].ticks)/(1e6*frames),double(copy[i].calls)/frames,
                            copy[i].key[0],copy[i].key[1],copy[i].key[2]);
    rt::log("hud-vm: frame=%u vm-ms-per-frame=%.3f top-calls-per-frame=%.2f roots[ms/frame/calls]%s",
            frame,armTicksToNs(ticks)/(1e6*frames),double(calls)/frames,text);
}
}  // namespace
// Draw-submit dedupe for 00626D73 (experiment FEAR2_EXP_DRAW_DEDUPE). which: 0 = SetVertexDeclaration
// (decl at [ebx+4]), 1 = SetStreamSource (vb at [edi+0x10], stride at [ebx]), 2 = SetIndices ([edi+0x14]).
// A call is skipped only when its value equals what this path last sent and nobody changed geometry
// state since (fear2_geom_gen unchanged since the previous 00626D73 finished). Shadows always track.
namespace {
uint32_t dd_dev=0, dd_decl=0, dd_vb=0, dd_stride=0, dd_ib=0;
unsigned dd_gen=~0u;
bool dd_valid=false;
}
// Sound keep-alive for 00450F08 (see cmake/combat_probes.cmake chunk 0011). FEAR2_SOUND_KEEPALIVE=0 restores the original.
extern "C" int fear2_sound_keepalive(void) {
    static int state = -1;
    if (state < 0) {
        // 2026-12-24: on made whole lines vanish (user); the cut comes from a server kill message (00450069 sets
        // [inst+0x144]), not the countdown. Off by default; FEAR2_SOUND_KEEPALIVE=1 enables.
        const char* v = std::getenv("FEAR2_SOUND_KEEPALIVE");
        state = v && v[0] == '1';
        rt::log("sound: keep-alive for still-playing sounds %s", state ? "on (FEAR2_SOUND_KEEPALIVE=1)" : "off");
    }
    return state;
}
// Trace of the client sound kill (00450069 sets [inst+0x144] from a server message). Logs the instance, its driver
// handle and XAudio2 voice ([handle+0x70+0xDC]) and the guest call chain, so audio-cut lines can be matched by voice.
static void sound_chain(X86* c, char* chain, size_t cap) {
    size_t used = 0;
    int k = 0;
    chain[0] = 0;
    if (!rt::guest_span_backed(c->esp, 1024)) return;
    for (uint32_t a = c->esp; a < c->esp + 1024 && k < 6; a += 4) {
        const uint32_t w = rd32(a);
        if ((w >= 0x00401000u && w < 0x006C0000u) || (w >= 0x10300000u && w < 0x10C00000u)) {
            used += std::snprintf(chain + used, cap - used, "%s%08X", k ? "<" : "", w);
            ++k;
        }
    }
}
// Server: 0044B890(client, sound) - a client says it finished the sound; the play count [+0x20] drops, at 0 -> kill.
extern "C" void fear2_sound_done_trace(X86* c) {
    static unsigned logged = 0;
    if (logged >= 600) return;
    const uint32_t snd = rd32(c->esp + 8);
    if (!snd || !rt::guest_span_backed(snd, 0x1E0)) return;
    ++logged;
    char chain[96];
    sound_chain(c, chain, sizeof chain);
    rt::log("sound-done: server id %04X sound %08X count %u flags %08X/%08X caller %s", rd16(snd + 0x0C), snd,
            rd32(snd + 0x20), rd32(snd + 0x1D4), rd32(snd + 0x2C), chain);
}
// Client: 00455008(inst) removes a sound instance. Logs server-owned ones ([inst+0x50] != 0xFFFF).
extern "C" void fear2_sound_remove_trace(X86* c) {
    static unsigned logged = 0;
    if (logged >= 1500) return;
    const uint32_t inst = rd32(c->esp + 4);
    if (!inst || !rt::guest_span_backed(inst, 0x148)) return;
    const uint32_t id = rd32(inst + 0x50) & 0xFFFFu;
    if (id == 0xFFFFu) return;
    ++logged;
    const uint32_t handle = rd32(inst + 0xC0);
    const uint32_t voice = handle && rt::guest_span_backed(handle + 0x14C, 4) ? rd32(handle + 0x14C) : 0;
    char chain[96];
    sound_chain(c, chain, sizeof chain);
    rt::log("sound-remove: inst %08X id %04X handle %08X voice %08X flags %08X/%08X countdown-ms %d saved-ms %d "
            "kill %u caller %s", inst, id, handle, voice, rd32(inst + 0xB8), rd32(inst + 0x4C), int32_t(rd32(inst + 0x68)),
            int32_t(rd32(inst + 0xB4)), rd8(inst + 0x144), chain);
}
// ---------------------------------------------------------------------------------------------------------------
// Dialogue guard (2026-12-24). Dialogue lines were stopped by the game server exactly 1.0 s after they started, cutting
// the last word (server KillSound -> kill update -> client stops the voice). While a dialogue-type sound is still
// audibly playing on the client, hold the server KillSound and issue it when the line has finished (released from the
// server's per-sound update 00457DF8, see cmake/combat_probes.cmake chunk 0012). FEAR2_DIALOGUE_GUARD=0 disables.
// Dialogue-type = server PLAYSOUND flags [snd+0x1D4] with USEOCCLUSION|GETHANDLE (0x2010) and without LOOP|TIME
// (0x24), e.g. 0x211A. The game drops its handle after KillSound, so the held sound only lives until we release it.
extern "C" int fear2_voice_remaining_ms(uint32_t voice, int* total_ms, int* started);
namespace {
struct HeldKill {
    uint32_t snd = 0, id = 0, flags = 0, voice = 0;
    long long since_ms = 0, deadline_ms = 0;
};
HeldKill g_held[48];
int g_held_count = 0;
uint32_t g_releasing = 0;
long long guard_now_ms() {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}
bool dialogue_guard_enabled() {
    static int state = -1;
    if (state < 0) {
        const char* v = std::getenv("FEAR2_DIALOGUE_GUARD");
        state = !(v && v[0] == '0');
        rt::log("dialogue-guard: %s", state ? "on (hold server KillSound while a dialogue line is still playing)"
                                            : "off (FEAR2_DIALOGUE_GUARD=0)");
    }
    return state != 0;
}
// Client sound instance for a server sound: the client's object table [[0x006ECCA0]+0x145C] is a vector of
// 12-byte entries {type, object, ...} indexed by the server OBJECT id [snd+0x68] (the id 0044B866 notifies with;
// 004581CD/004581A9); type 1 = sound. The instance carries the sound id [snd+0x0C] at [inst+0x50].
// Voice = [[inst+0xC0]+0x14C]. why = reason when 0 is returned.
uint32_t client_voice_for_sound(uint32_t objid, uint32_t id, const char** why) {
    *why = "no client table";
    const uint32_t shell = rd32(0x006ECCA0u);
    if (!shell || !rt::guest_span_backed(shell + 0x145C, 4)) return 0;
    const uint32_t table = rd32(shell + 0x145C);
    if (!table || !rt::guest_span_backed(table, 12)) return 0;
    const uint32_t begin = rd32(table + 4), end = rd32(table + 8);
    *why = "object id out of range";
    if (!begin || end <= begin || objid >= (end - begin) / 12) return 0;
    const uint32_t entry = begin + objid * 12;
    *why = "client entry is not a sound";
    if (!rt::guest_span_backed(entry, 12) || rd32(entry) != 1) return 0;
    const uint32_t inst = rd32(entry + 4);
    *why = "client instance id mismatch";
    if (!inst || !rt::guest_span_backed(inst, 0x148) || (rd32(inst + 0x50) & 0xFFFFu) != id) return 0;
    const uint32_t handle = rd32(inst + 0xC0);
    *why = "client instance has no voice";
    if (!handle || !rt::guest_span_backed(handle + 0x14C, 4)) return 0;
    *why = nullptr;
    return rd32(handle + 0x14C);
}
void guard_chain(X86* c, char* chain, size_t cap) {
    size_t used = 0;
    int k = 0;
    chain[0] = 0;
    if (!rt::guest_span_backed(c->esp, 3072)) return;
    for (uint32_t a = c->esp; a < c->esp + 3072 && k < 16; a += 4) {
        const uint32_t w = rd32(a);
        if ((w >= 0x00401000u && w < 0x006C0000u) || (w >= 0x10300000u && w < 0x10C00000u)) {
            used += std::snprintf(chain + used, cap - used, "%s%08X", k ? "<" : "", w);
            ++k;
        }
    }
}
int held_index(uint32_t snd) {
    for (int i = 0; i < g_held_count; ++i)
        if (g_held[i].snd == snd) return i;
    return -1;
}
void drop_held(int i) { g_held[i] = g_held[--g_held_count]; }
}  // namespace

// KillSound(hSound) entry (004475D3, chunk 0010 via cmake/collision_paths.cmake). Returns 1 to skip the kill now.
extern "C" int fear2_dialogue_guard(X86* c) {
    if (g_releasing || !dialogue_guard_enabled()) return 0;
    const uint32_t snd = rd32(c->esp + 4);
    if (!snd || !rt::guest_span_backed(snd, 0x1E0)) return 0;
    const uint32_t flags = rd32(snd + 0x1D4);
    if ((flags & 0x2034u) != 0x2010u || rd8(snd + 0x0E)) return 0;
    if (held_index(snd) >= 0) return 1;  // already held; the release will kill it
    const uint32_t id = rd16(snd + 0x0C), objid = rd32(snd + 0x68);
    static unsigned declined = 0;
    const char* why = nullptr;
    const uint32_t voice = objid == 0xFFFFFFFFu ? 0 : client_voice_for_sound(objid, id, &why);
    int total = 0, started = 0;
    const int remaining = voice ? fear2_voice_remaining_ms(voice, &total, &started) : -1;
    if (voice && !why) {
        if (remaining < 0) why = "voice unknown to the audio shim";
        else if (!started) why = "voice not started";
        else if (remaining < 60) why = "line already finished";
        else if (remaining > 3000) why = "more than 3 s left";
        else if (g_held_count >= int(sizeof g_held / sizeof g_held[0])) why = "hold table full";
    } else if (!why) why = "no object id";
    if (why) {
        if (declined++ < 300)
            rt::log("dialogue-guard: not held: id %04X obj %u snd %08X voice %08X remaining-ms %d total-ms %d (%s)",
                    id, objid, snd, voice, remaining, total, why);
        return 0;
    }
    const long long now = guard_now_ms();
    HeldKill& h = g_held[g_held_count++];
    h.snd = snd; h.id = id; h.flags = flags; h.voice = voice; h.since_ms = now; h.deadline_ms = now + remaining + 250;
    static unsigned logged = 0;
    if (logged++ < 400) {
        char chain[200];
        guard_chain(c, chain, sizeof chain);
        rt::log("dialogue-guard: hold kill of id %04X snd %08X flags %08X voice %08X remaining-ms %d total-ms %d "
                "chain %s", id, snd, flags, voice, remaining, total, chain);
    }
    return 1;
}

// Server per-sound update 00457DF8 entry (ecx = sound). Returns the sound to kill now (caller runs KillSound with
// g_releasing set), or 0.
extern "C" uint32_t fear2_dialogue_release(X86* c) {
    if (!g_held_count) return 0;
    const uint32_t snd = c->ecx;
    // Entries whose sound was removed some other way (level change, load) are never visited again: forget them
    // well after their deadline so a reused record is never killed by mistake.
    {
        const long long t = guard_now_ms();
        for (int k = g_held_count - 1; k >= 0; --k)
            if (t > g_held[k].deadline_ms + 1500 && g_held[k].snd != snd) drop_held(k);
    }
    const int i = held_index(snd);
    if (i < 0) return 0;
    const HeldKill h = g_held[i];
    // The sound record must still be the one we held (not freed/reused) and alive.
    if (!rt::guest_span_backed(snd, 0x1E0) || rd16(snd + 0x0C) != h.id || rd32(snd + 0x1D4) != h.flags ||
        rd8(snd + 0x0E)) {
        drop_held(i);
        return 0;
    }
    const long long now = guard_now_ms();
    int total = 0, started = 0;
    const int remaining = fear2_voice_remaining_ms(h.voice, &total, &started);
    const char* why = remaining < 0 ? "voice gone" : remaining <= 15 ? "line finished" : now >= h.deadline_ms ? "deadline" : nullptr;
    if (!why) return 0;
    drop_held(i);
    static unsigned logged = 0;
    if (logged++ < 400)
        rt::log("dialogue-guard: release kill of id %04X after %lld ms (%s)", h.id, now - h.since_ms, why);
    g_releasing = snd;
    return snd;
}
extern "C" void fear2_dialogue_released(void) { g_releasing = 0; }

// Server ILTSoundMgr traces: which=0 KillSound(hSound) 004475D3 (all callers); 7/8 = stub vtable entries, logged only
// when called from game-server code. Deep guest call chain (12) so GameServer.dll dialogue code shows up.
extern "C" void fear2_server_sound_trace(X86* c, int which) {
    static unsigned logged[9] = {};
    const uint32_t ret = rd32(c->esp);
    if (which && !(ret >= 0x10600000u && ret < 0x108A0000u)) return;
    if (logged[which] >= (which ? 200u : 3000u)) return;
    const uint32_t a1 = rd32(c->esp + 4), a2 = rd32(c->esp + 8);
    uint32_t id = 0, flags = 0;
    if (which == 0 && a1 && rt::guest_span_backed(a1, 0x1E0)) { id = rd16(a1 + 0x0C); flags = rd32(a1 + 0x1D4); }
    if (which == 0) {
        // The server re-kills dead sounds every frame (00457E7B); log each (sound, id, path) once.
        static uint64_t seen[1024] = {};
        const uint32_t caller = rd32(c->esp);
        const uint64_t key = (uint64_t(a1) << 32) ^ (uint64_t(id) << 16) ^ caller ^ 1u;
        uint64_t& slot = seen[(a1 >> 3 ^ id ^ caller) & 1023u];
        if (slot == key) return;
        slot = key;
    }
    ++logged[which];
    char chain[160] = {};
    size_t used = 0;
    int k = 0;
    if (rt::guest_span_backed(c->esp, 2048))
        for (uint32_t a = c->esp; a < c->esp + 2048 && k < 12; a += 4) {
            const uint32_t w = rd32(a);
            if ((w >= 0x00401000u && w < 0x006C0000u) || (w >= 0x10300000u && w < 0x10C00000u)) {
                used += std::snprintf(chain + used, sizeof(chain) - used, "%s%08X", k ? "<" : "", w);
                ++k;
            }
        }
    rt::log("server-sound: %s arg1 %08X arg2 %08X id %04X flags %08X ret %08X chain %s",
            which == 0 ? "kill(00457C99)" : which == 7 ? "vt7" : "vt8", a1, a2, id, flags, ret, chain);
}
extern "C" void fear2_sound_kill_trace(X86* c) {
    static unsigned logged = 0;
    if (logged >= 400) return;
    ++logged;
    const uint32_t inst = c->esi;
    uint32_t handle = 0, voice = 0, flags = 0, flags4c = 0, countdown = 0;
    if (rt::guest_span_backed(inst, 0x148)) {
        handle = rd32(inst + 0xC0); flags = rd32(inst + 0xB8); flags4c = rd32(inst + 0x4C); countdown = rd32(inst + 0x68);
        if (handle && rt::guest_span_backed(handle + 0x14C, 4)) voice = rd32(handle + 0x14C);
    }
    char chain[96] = {};
    size_t used = 0;
    int k = 0;
    if (rt::guest_span_backed(c->esp, 1024))
        for (uint32_t a = c->esp; a < c->esp + 1024 && k < 6; a += 4) {
            const uint32_t w = rd32(a);
            if ((w >= 0x00401000u && w < 0x006C0000u) || (w >= 0x10300000u && w < 0x10C00000u)) {
                used += std::snprintf(chain + used, sizeof(chain) - used, "%s%08X", k ? "<" : "", w);
                ++k;
            }
        }
    rt::log("sound-kill: inst %08X id %04X handle %08X voice %08X flags %08X/%08X countdown-ms %u caller %s",
            inst, rt::guest_span_backed(inst, 0x148) ? (rd32(inst + 0x50) & 0xFFFFu) : 0u, handle, voice, flags, flags4c,
            countdown, chain);
}
extern "C" int fear2_draw_skip(X86* c, int which) {
    bool same=false;
    if (which==0) {
        dd_valid=dd_gen==fear2_geom_gen && dd_dev==rd32(0x0072E118u);
        const uint32_t decl=rd32(c->ebx+4);
        same=dd_valid && decl==dd_decl; dd_decl=decl;
    } else if (which==1) {
        const uint32_t vb=rd32(c->edi+0x10), stride=rd32(c->ebx);
        same=dd_valid && vb==dd_vb && stride==dd_stride; dd_vb=vb; dd_stride=stride;
    } else {
        const uint32_t ib=rd32(c->edi+0x14);
        same=dd_valid && ib==dd_ib; dd_ib=ib;
    }
    return same && fear2_experiment(FEAR2_EXP_DRAW_DEDUPE);
}
extern "C" void fear2_draw_done(void) {
    dd_gen=fear2_geom_gen;
    dd_dev=rd32(0x0072E118u);
}
extern "C" int fear2_vm_enter(uint32_t esp) {
    if (rt::current_thread_id()!=0x104u) return 0;
    if (vm_depth++) return 1;
    int k=0;
    vm_key[0]=vm_key[1]=vm_key[2]=0;
    if (rt::guest_span_backed(esp,16384))
        for (uint32_t a=esp;a<esp+16384 && k<3;a+=4) { const uint32_t v=rd32(a); if (vm_outside(v)) vm_key[k++]=v; }
    vm_start=armGetSystemTick();
    return 1;
}
extern "C" void fear2_vm_leave(int entered) {
    if (!entered || !vm_depth || --vm_depth) return;
    const uint64_t t=armGetSystemTick()-vm_start;
    vm_ticks+=t; ++vm_top_calls;
    VmRoot* free_slot=nullptr;
    for (auto& r : vm_roots) {
        if (r.calls && std::memcmp(r.key,vm_key,sizeof vm_key)==0) { ++r.calls; r.ticks+=t; return; }
        if (!r.calls && !free_slot) free_slot=&r;
    }
    if (free_slot) { std::memcpy(free_slot->key,vm_key,sizeof vm_key); free_slot->calls=1; free_slot->ticks=t; }
}
extern "C" void fear2_probe_window(unsigned frame,unsigned frames,int generated) {
    static unsigned previous=combat::mode();
    const unsigned mode=combat::mode();
    const bool mixed=previous!=mode;
    previous=mode;
    report_views(frame,frames,!mixed && (mode&2));
    report_contacts(frame,frames,!mixed && (mode&2));
    report_hud(frame,frames);
    report_vm(frame,frames);
    char text[2600]={};
    size_t used=0;
    for(unsigned i=0;i<probe_count;++i) {
        const auto v=probes[i].exchange(0,std::memory_order_relaxed);
        if (!frames || mixed || !(v/callUnit) || used+42>=sizeof text) continue;
        used+=std::snprintf(text+used,sizeof(text)-used," %s=%.3f/%u",probeNames[i],
            armTicksToNs(v%callUnit)/(1e6*frames),unsigned(v/callUnit));
    }
    if (frames)
        rt::log("cpu-window: frame=%u native-physics=%u detail=%u mixed=%u fg=%d inclusive-ms-per-frame/calls%s",
                frame,mode&1,(mode>>1)&1,unsigned(mixed),generated,text);
}
#endif
