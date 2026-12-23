// Nintendo Switch (libnx) parts of the platform layer: what the Apple builds
// get from platform/apple (dialogs, cloud saves, MetalFX), plus the Switch's
// own start-up checks. Windows, events and input are SDL3 (platform/sdl), the
// devkitPro SDL3 port (third_party/patches/sdl3).
#include <utility>
#include <switch.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <iterator>
#include "resolution_restrictions.h"
#include "worker_topology.h"
#include "stock_worker_map.h"
#include "../../shims/vfs.h"
#include <string>

#include "../platform.h"
#include "recomp/host.h"

namespace {

// The error applet: the one dialog every launch mode can show. Blocks until dismissed.
void show_error(const std::string& message, const std::string& details) {
    ErrorApplicationConfig c;
    if (R_SUCCEEDED(errorApplicationCreate(&c, message.c_str(), details.empty() ? nullptr : details.c_str())))
        errorApplicationShow(&c);
}

}  // namespace

namespace platform {

// Serialize the modal HOS applet with SDL event polling. XShowKeyboardUI queues
// its asynchronous request on this thread; other callers may use a worker.
bool prompt_text(const std::string& title, const std::string& message, const std::string& initial,
                 std::string& result) {
    struct Prompt {
        const std::string& title;
        const std::string& message;
        const std::string& initial;
        std::string& result;
        bool ok = false;
    } prompt{title, message, initial, result};
    auto show = [](void* data) {
        auto& p = *static_cast<Prompt*>(data);
        SwkbdConfig kbd;
        Result rc = swkbdCreate(&kbd, 0);
        if (R_FAILED(rc)) {
            rt::log("platform: HOS keyboard creation failed: %08X", unsigned(rc));
            return;
        }
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetHeaderText(&kbd, p.title.c_str());
        swkbdConfigSetSubText(&kbd, p.message.c_str());
        swkbdConfigSetInitialText(&kbd, p.initial.c_str());
        swkbdConfigSetStringLenMax(&kbd, 64);
        char out[256] = {};
        rc = swkbdShow(&kbd, out, sizeof out);
        swkbdClose(&kbd);
        p.ok = R_SUCCEEDED(rc);
        if (p.ok) p.result = out;
        else rt::log("platform: HOS keyboard closed without input: %08X", unsigned(rc));
    };
    // The pending XLive request lets the game keep presenting. Park it while
    // the system owns the screen, and resume on success, cancellation or error.
    set_game_paused(true);
    const bool dispatched = SDL_RunOnMainThread(show, &prompt, true);
    set_game_paused(false);
    if (!dispatched) rt::log("platform: HOS keyboard dispatch failed: %s", SDL_GetError());
    return dispatched && prompt.ok;
}

// No two-button dialog on Horizon outside a graphics stack: the first option.
int choose(const std::string& title, const std::string& message, const std::string&, const std::string&) {
    rt::log("platform: %s: %s (first option taken)", title.c_str(), message.c_str());
    return 0;
}

bool choose_folder(const std::string&, std::string&) { return false; }
void set_app_icon(const std::string&) {}  // the NRO carries its icon

void cloud_saves_start(const std::string&) {}
void cloud_saves_flush() {}

void metalfx_init() {}
bool metalfx_supported() { return false; }
bool metalfx_enabled() { return false; }
void set_metalfx_enabled(bool) {}

}  // namespace platform

namespace switch_platform {

#if defined(__SWITCH2__)
namespace {
ClkrstSession g_cpu_clock_session{};
u32 g_original_cpu_clock_hz = 0;
constexpr u32 kDefaultCpuClockHz = 1'700'000'000;
// Optional env.txt override FEAR2_CPU_CLOCK_MHZ (1000-1998). The default
// request is unchanged; a rejected override falls back to the default.
u32 kCpuClockHz = kDefaultCpuClockHz;
u32 requested_cpu_clock() {
    const char* v = std::getenv("FEAR2_CPU_CLOCK_MHZ");
    if (!v || !*v) return kDefaultCpuClockHz;
    char* end = nullptr;
    const long mhz = std::strtol(v, &end, 10);
    if (end != v && !*end && mhz == 0) return kDefaultCpuClockHz;
    if (end == v || *end || mhz < 1000 || mhz > 1998) {
        rt::log("Switch 2: ignoring FEAR2_CPU_CLOCK_MHZ=%s (allowed 1000-1998)", v);
        return kDefaultCpuClockHz;
    }
    return u32(mhz) * 1'000'000u;
}
u32 g_launch_rate=0;
std::atomic<u32> g_granted_hz{0};  // last rate read back after a request
// GPU clock (Quick Settings GPU CLOCK row). Untouched unless the user opts in;
// the original rate is restored on exit and when STD is chosen.
ClkrstSession g_gpu_session{};
u32 g_gpu_original_hz=0;
std::atomic<u32> g_gpu_granted_hz{0};
// Latest readings for the FPS counter overlay (written once per perf window).
std::atomic<u32> g_stat_cpu_hz{0};
std::atomic<int> g_stat_temp_tenths{-1}, g_stat_battery{-1}, g_stat_docked{-1};
bool open_gpu_session() {
    if (serviceIsActive(&g_gpu_session.s)) return true;
    Result rc=clkrstOpenSession(&g_gpu_session,PcvModuleId_GPU,3);
    if (R_SUCCEEDED(rc)) rc=clkrstGetClockRate(&g_gpu_session,&g_gpu_original_hz);
    if (R_FAILED(rc)) {
        rt::log("Switch 2: GPU clock session unavailable: %08X",unsigned(rc));
        if (serviceIsActive(&g_gpu_session.s)) clkrstCloseSession(&g_gpu_session);
        return false;
    }
    g_gpu_granted_hz=g_gpu_original_hz;
    rt::log("Switch 2: GPU clock at start %u Hz",g_gpu_original_hz);
    return true;
}
void restore_gpu_clock() {
    if (!serviceIsActive(&g_gpu_session.s)) return;
    if (g_gpu_original_hz) clkrstSetClockRate(&g_gpu_session,g_gpu_original_hz);
    clkrstCloseSession(&g_gpu_session);
}
std::atomic<bool> g_resumed{false};
AppletHookCookie clock_hook{};
// Read-only telemetry for clock experiments: internal temperature sensor and
// battery charge. Opened lazily on the first sample; failures only log once.
TsSession g_ts{};
bool g_ts_ok=false, g_psm_ok=false, g_telemetry_tried=false;
void open_telemetry() {
    g_telemetry_tried=true;
    Result rc=tsInitialize();
    if (R_SUCCEEDED(rc)) {
        rc=tsOpenSession(&g_ts,TsDeviceCode_LocationInternal);
        g_ts_ok=R_SUCCEEDED(rc);
        if (!g_ts_ok) tsExit();
    }
    const Result prc=psmInitialize();
    g_psm_ok=R_SUCCEEDED(prc);
    rt::log("telemetry: temperature %s (%08X), battery %s (%08X), operation mode %s",
            g_ts_ok ? "on" : "off",unsigned(rc),g_psm_ok ? "on" : "off",unsigned(prc),
            appletGetOperationMode()==AppletOperationMode_Console ? "docked" : "handheld");
}
void close_telemetry() {
    if (g_ts_ok) { tsSessionClose(&g_ts); tsExit(); g_ts_ok=false; }
    if (g_psm_ok) { psmExit(); g_psm_ok=false; }
}
bool clock_hook_active=false;
void clock_event(AppletHookType event,void*) {
    if (event==AppletHookType_OnResume ||
        (event==AppletHookType_OnFocusState && appletGetFocusState()==AppletFocusState_InFocus))
        g_resumed.store(true,std::memory_order_release);
}
}  // namespace

bool set_gpu_clock_mhz(unsigned mhz);

void restore_cpu_clock() {
    if (!serviceIsActive(&g_cpu_clock_session.s)) return;
    if (clock_hook_active) { appletUnhook(&clock_hook); clock_hook_active=false; }
    close_telemetry();
    restore_gpu_clock();
    const Result rc = clkrstSetClockRate(&g_cpu_clock_session, g_original_cpu_clock_hz);
    if (R_FAILED(rc))
        rt::log("Switch 2: CPU clock restore to %u Hz failed: %08X", g_original_cpu_clock_hz, unsigned(rc));
    clkrstCloseSession(&g_cpu_clock_session);
    clkrstExit();
}
namespace { void run_membench(); }

void boost_cpu_clock() {
    if (serviceIsActive(&g_cpu_clock_session.s)) return;
    // Request 1.7 GHz for the game; leave GPU and memory clocks alone.
    Result rc = clkrstInitialize();
    if (R_FAILED(rc)) {
        rt::log("Switch 2: CPU clock service unavailable: %08X", unsigned(rc));
        return;
    }
    rc = clkrstOpenSession(&g_cpu_clock_session, PcvModuleId_CpuBus, 3);
    if (R_FAILED(rc)) {
        rt::log("Switch 2: CPU clock session failed: %08X", unsigned(rc));
        clkrstExit();
        return;
    }
    rc = clkrstGetClockRate(&g_cpu_clock_session, &g_original_cpu_clock_hz);
    if (R_FAILED(rc) || std::atexit(restore_cpu_clock) != 0) {
        rt::log("Switch 2: cannot preserve CPU clock for exit (query result %08X); skipping boost", unsigned(rc));
        clkrstCloseSession(&g_cpu_clock_session);
        clkrstExit();
        return;
    }
    kCpuClockHz = requested_cpu_clock();
    rc = clkrstSetClockRate(&g_cpu_clock_session, kCpuClockHz);
    if (R_FAILED(rc) && kCpuClockHz != kDefaultCpuClockHz) {
        rt::log("Switch 2: CPU clock override %u Hz rejected: %08X; using default", kCpuClockHz, unsigned(rc));
        kCpuClockHz = kDefaultCpuClockHz;
        rc = clkrstSetClockRate(&g_cpu_clock_session, kCpuClockHz);
    }
    if (R_FAILED(rc)) {
        rt::log("Switch 2: CPU clock request for %u Hz failed: %08X", kCpuClockHz, unsigned(rc));
        restore_cpu_clock();
        return;
    }
#if __has_include("fear2_build_stamp.h")
#include "fear2_build_stamp.h"
#endif
#ifndef FEAR2_BUILD_STAMP
#define FEAR2_BUILD_STAMP __DATE__ " " __TIME__
#endif
    rt::log("build: %s", FEAR2_BUILD_STAMP);
    u32 actual_hz = 0;
    rc = clkrstGetClockRate(&g_cpu_clock_session, &actual_hz);
    if (R_SUCCEEDED(rc)) {
        g_launch_rate=actual_hz;
        g_granted_hz=actual_hz;
        g_stat_cpu_hz=actual_hz;
        appletHook(&clock_hook,clock_event,nullptr);
        clock_hook_active=true;
    }
    if (R_SUCCEEDED(rc))
        rt::log("Switch 2: CPU clock %u -> %u Hz (requested %u Hz)",
                g_original_cpu_clock_hz, actual_hz, kCpuClockHz);
    else
        rt::log("Switch 2: CPU clock requested %u Hz; readback failed: %08X", kCpuClockHz, unsigned(rc));
    // GPU: read the starting rate for the log only. Raising it halved FPS on
    // hardware (2026-12-23), so FEAR2_GPU_CLOCK_MHZ is no longer applied.
    open_gpu_session();
    run_membench();
}

// Quick Settings CPU CLOCK row. 0 selects the launch default. On success
// the new rate becomes the target for interruption recovery as well.
// Memory-ordering micro-benchmark (2026-12-23): host PC samples put ~31% of lifted-code time right
// after LDAPR (acquire loads used for x86 TSO). Time plain vs ordered loads/stores on this CPU, in
// L1-resident buffers, in the patterns lifted code uses. Logged once at boot ("membench:").
namespace {
alignas(64) uint32_t mb_a[4096], mb_b[4096], mb_chase[4096];
template <int MO> uint64_t mb_indep(unsigned n) {
    uint32_t acc=0;
    for (unsigned i=0;i<n/8;++i) {
        const unsigned b=(i*8)&4095u;
        acc+=__atomic_load_n(&mb_a[b],MO)+__atomic_load_n(&mb_a[b+1],MO)+__atomic_load_n(&mb_a[b+2],MO)+__atomic_load_n(&mb_a[b+3],MO)
            +__atomic_load_n(&mb_a[b+4],MO)+__atomic_load_n(&mb_a[b+5],MO)+__atomic_load_n(&mb_a[b+6],MO)+__atomic_load_n(&mb_a[b+7],MO);
    }
    return acc;
}
template <int LMO,int SMO> uint64_t mb_load_store(unsigned n) {
    uint32_t acc=0;
    for (unsigned i=0;i<n;++i) {
        const uint32_t x=__atomic_load_n(&mb_a[i&4095u],LMO);
        __atomic_store_n(&mb_b[(i*7)&4095u],x+i,SMO);
        acc+=x;
    }
    return acc;
}
template <int MO> uint64_t mb_chase_run(unsigned n) {
    uint32_t at=0;
    for (unsigned i=0;i<n;++i) at=__atomic_load_n(&mb_chase[at],MO);
    return at;
}
template <int LMO,int SMO> uint64_t mb_spill(unsigned n) {
    uint32_t acc=0;
    for (unsigned i=0;i<n;++i) {
        __atomic_store_n(&mb_b[i&63u],i,SMO);
        acc+=__atomic_load_n(&mb_b[i&63u],LMO);
    }
    return acc;
}
template <class F> double mb_time(F f,unsigned n,uint64_t& sink) {
    double best=1e30;
    for (int r=0;r<3;++r) {
        const u64 t0=armGetSystemTick();
        sink+=f(n);
        const double ns=double(armTicksToNs(armGetSystemTick()-t0))/n;
        if (ns<best) best=ns;
    }
    return best;
}
void run_membench() {
    for (unsigned i=0;i<4096;++i) { mb_a[i]=i*2654435761u; mb_b[i]=0; }
    unsigned x=1;   // single 4096-cycle permutation for the dependent chain
    for (unsigned i=0;i<4096;++i) mb_chase[i]=i;
    for (unsigned i=4095;i>0;--i) { x=x*1664525u+1013904223u; const unsigned j=x%i; std::swap(mb_chase[i],mb_chase[j]); }
    constexpr unsigned n=2000000;
    uint64_t sink=0;
    const double ldr=mb_time(mb_indep<__ATOMIC_RELAXED>,n,sink), ldapr=mb_time(mb_indep<__ATOMIC_ACQUIRE>,n,sink),
                 ldar=mb_time(mb_indep<__ATOMIC_SEQ_CST>,n,sink);
    const double ls_plain=mb_time(mb_load_store<__ATOMIC_RELAXED,__ATOMIC_RELAXED>,n,sink),
                 ls_tso=mb_time(mb_load_store<__ATOMIC_ACQUIRE,__ATOMIC_RELEASE>,n,sink),
                 ls_mixed=mb_time(mb_load_store<__ATOMIC_RELAXED,__ATOMIC_RELEASE>,n,sink);
    const double ch_ldr=mb_time(mb_chase_run<__ATOMIC_RELAXED>,n,sink), ch_ldapr=mb_time(mb_chase_run<__ATOMIC_ACQUIRE>,n,sink);
    const double sp_plain=mb_time(mb_spill<__ATOMIC_RELAXED,__ATOMIC_RELAXED>,n,sink),
                 sp_tso=mb_time(mb_spill<__ATOMIC_ACQUIRE,__ATOMIC_RELEASE>,n,sink);
    rt::log("membench: ns/op indep ldr=%.3f ldapr=%.3f ldar=%.3f | load+store plain=%.3f ldapr+stlr=%.3f ldr+stlr=%.3f | "
            "chase ldr=%.3f ldapr=%.3f | spill str+ldr=%.3f stlr+ldapr=%.3f (sink %llu)",
            ldr,ldapr,ldar,ls_plain,ls_tso,ls_mixed,ch_ldr,ch_ldapr,sp_plain,sp_tso,(unsigned long long)(sink&0xffff));
}
}  // namespace

bool set_cpu_clock_mhz(unsigned mhz) {
    if (!serviceIsActive(&g_cpu_clock_session.s)) return false;
    const u32 want = mhz ? mhz * 1'000'000u : kDefaultCpuClockHz;
    if (mhz && (mhz < 1000 || mhz > 1998)) return false;
    const Result rc = clkrstSetClockRate(&g_cpu_clock_session, want);
    u32 actual = 0;
    if (R_SUCCEEDED(rc) && R_SUCCEEDED(clkrstGetClockRate(&g_cpu_clock_session, &actual))) {
        kCpuClockHz = want;
        g_launch_rate = actual;
        g_granted_hz = actual;
    }
    rt::log("Switch 2: Quick Settings CPU clock request %u Hz -> result %08X, now %u Hz",
            want, unsigned(rc), actual);
    if (R_FAILED(rc)) clkrstSetClockRate(&g_cpu_clock_session, kCpuClockHz);
    return R_SUCCEEDED(rc);
}

// GPU CLOCK row: 0 restores the rate found at start, otherwise request mhz
// (capped at the 1.4 GHz hardware maximum) and keep what the system grants.
bool set_gpu_clock_mhz(unsigned mhz) {
    if (!serviceIsActive(&g_cpu_clock_session.s) || !open_gpu_session()) return false;
    const u32 want = mhz ? std::min(mhz, 1400u) * 1'000'000u : g_gpu_original_hz;
    const Result rc = clkrstSetClockRate(&g_gpu_session, want);
    u32 actual = 0;
    if (R_SUCCEEDED(clkrstGetClockRate(&g_gpu_session, &actual))) g_gpu_granted_hz = actual;
    rt::log("Switch 2: Quick Settings GPU clock request %u Hz -> result %08X, now %u Hz",
            want, unsigned(rc), actual);
    return R_SUCCEEDED(rc);
}
unsigned gpu_clock_granted_mhz() {
    const u32 hz = g_gpu_granted_hz.load();
    return hz ? unsigned((hz + 500'000u) / 1'000'000u) : 0u;
}

void read_overlay_stats(unsigned* cpu_mhz,unsigned* gpu_mhz,int* temp_tenths,int* battery,int* docked) {
    *cpu_mhz=unsigned((g_stat_cpu_hz.load()+500'000u)/1'000'000u);
    *gpu_mhz=gpu_clock_granted_mhz();
    *temp_tenths=g_stat_temp_tenths.load();
    *battery=g_stat_battery.load();
    *docked=g_stat_docked.load();
}

unsigned cpu_clock_granted_mhz() {
    const u32 hz = g_granted_hz.load();
    return hz ? unsigned((hz + 500'000u) / 1'000'000u) : 1700u;
}

// Called on the presenting thread once per performance window. A confirmed
// foreground transition can reset the launch request. Never poll-set the
// rate, chase throttling, or request a rate above the launch setting.
// Return true only while a confirmed interruption is settling between rates.
bool sample_cpu_clock(unsigned frame,unsigned render_gap=0,unsigned audio_gap=0,bool following=false) {
    static u32 previous_rate=0;
    if (!serviceIsActive(&g_cpu_clock_session.s)) return false;
    const bool resumed=g_resumed.exchange(false,std::memory_order_acq_rel);
    u32 hz=0;
    const Result rc=clkrstGetClockRate(&g_cpu_clock_session,&hz);
    if (R_FAILED(rc)) {
        rt::log("cpu-rate: frame=%u read-error=%08X",frame,unsigned(rc));
        return false;
    }
    // Some suspensions stop both threads without delivering an applet hook.
    // Require a measured launch -> stock transition, plus matching long gaps
    // in the same non-capture window. A failed request is never retried here.
    const bool interrupted=previous_rate==g_launch_rate && render_gap>=1000000 &&
        audio_gap>=1000000 && (render_gap>audio_gap ? render_gap-audio_gap : audio_gap-render_gap)<150000;
    const bool settling=following && previous_rate>g_original_cpu_clock_hz && previous_rate<g_launch_rate;
    const bool eligible=(resumed || interrupted || settling) && hz<g_launch_rate &&
        hz>=g_original_cpu_clock_hz && appletGetFocusState()==AppletFocusState_InFocus;
    // Only observe intermediate rates. Never write on a reduced rate, a
    // background sample, a failed read or an uncorrelated clock change.
    const bool defer=eligible && hz>g_original_cpu_clock_hz;
    if (eligible && hz==g_original_cpu_clock_hz) {
        const Result set=clkrstSetClockRate(&g_cpu_clock_session,kCpuClockHz);
        rt::log("cpu-rate: frame=%u reset to %u Hz, restore result=%08X render-gap-us=%u audio-gap-us=%u",
                frame,hz,unsigned(set),render_gap,audio_gap);
        if (R_SUCCEEDED(set) && R_FAILED(clkrstGetClockRate(&g_cpu_clock_session,&hz))) hz=0;
    }
    previous_rate=hz;
    if (!g_telemetry_tried) open_telemetry();
    float celsius=0.f;
    u32 battery=0;
    const bool have_temp=g_ts_ok && R_SUCCEEDED(tsSessionGetTemperature(&g_ts,&celsius));
    const bool have_battery=g_psm_ok && R_SUCCEEDED(psmGetBatteryChargePercentage(&battery));
    u32 gpu_hz=0;
    if (serviceIsActive(&g_gpu_session.s) && R_SUCCEEDED(clkrstGetClockRate(&g_gpu_session,&gpu_hz)))
        g_gpu_granted_hz=gpu_hz;
    const bool docked=appletGetOperationMode()==AppletOperationMode_Console;
    if (hz) g_stat_cpu_hz=hz;
    g_stat_temp_tenths=have_temp ? int(celsius*10.f+0.5f) : -1;
    g_stat_battery=have_battery ? int(battery) : -1;
    g_stat_docked=int(docked);
    char extra[96]="";
    std::snprintf(extra,sizeof extra," temp-c=%.1f battery=%d%% docked=%d gpu-mhz=%u",
                  have_temp ? double(celsius) : -1.0,have_battery ? int(battery) : -1,
                  int(appletGetOperationMode()==AppletOperationMode_Console),unsigned((gpu_hz+500000u)/1000000u));
    rt::log("cpu-rate: frame=%u hz=%u foreground-event=%d guest-mapped-mib=%llu%s",
        frame,hz,int(resumed),(unsigned long long)(rt::committed_bytes()>>20),extra);
    return defer;
}
#endif

void install_resolution_restrictions() {
    constexpr const char* relative = "system/hardware_settings_restrictions.xml";
    std::ifstream input(vfs::host_path(std::string(vfs::kInstallDir) + "/" + relative), std::ios::binary);
    if (!input) { rt::log("Switch: minimum-resolution rules unavailable"); return; }
    std::string xml((std::istreambuf_iterator<char>(input)), {});
    if (!allow_half_resolution(xml)) { rt::log("Switch: unknown minimum-resolution rules; leaving unchanged"); return; }
    const std::string directory = vfs::data_dir() + "/switch-overrides";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const std::string path = directory + "/hardware_settings_restrictions.xml";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(xml.data(), std::streamsize(xml.size()));
    output.close();
    if (!output) { rt::log("Switch: cannot write minimum-resolution override"); return; }
    vfs::set_override(relative, path);
    rt::log("Switch: minimum resolution 640x360; private settings override installed");
}


void install_worker_topology() {
#if defined(__SWITCH2__)
    const char* stock = std::getenv("FEAR2_SWITCH_STOCK_8CORE_JOBS");
    if (stock && std::string_view(stock) == "1") {
        u64 mask = 0;
        const Result rc = svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
        if (!stock_parallel_process_allowed(rc, mask)) {
            rt::log("Switch 2: stock parallel map requires six process-allowed cores (process mask %llX, result %08X)",
                    (unsigned long long)mask, unsigned(rc));
            return;
        }
        const std::string path = vfs::host_path(std::string(vfs::kInstallDir) + "/system/workerMap8Core.xml");
        std::ifstream input(path, std::ios::binary);
        const std::string xml((std::istreambuf_iterator<char>(input)), {});
        if (!input || !known_stock_parallel_map(xml)) {
            rt::log("Switch 2: original parallel map missing or unrecognized; retaining normal worker map");
            return;
        }
        // The full shipped graph preserves solver/softbody separation and all
        // independent workers. Horizon schedules them; no host affinity change.
        vfs::set_override("system/workerMap4Core.xml", path);
        s32 preferred = -1;
        u64 startup_mask = 0;
        const Result startup_rc = svcGetThreadCoreMask(&preferred, &startup_mask, threadGetSelf()->handle);
        rt::log("Switch 2: original 8-core worker graph enabled;16 workers, process core mask %llX; startup thread mask %llX result %08X; no worker merging",
                (unsigned long long)mask, (unsigned long long)startup_mask, unsigned(startup_rc));
        return;
    }
#endif
    const char* setting = std::getenv("FEAR2_SWITCH_PARALLEL_JOBS");
    if (!setting || std::string_view(setting) != "1") return;
    const std::string directory = vfs::data_dir() + "/switch-overrides";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const std::string path = directory + "/workerMapSwitch.xml";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    const std::string xml = parallel_worker_map();
    output.write(xml.data(), std::streamsize(xml.size()));
    output.close();
    if (!output) { rt::log("Switch: cannot write parallel worker override"); return; }
    // Override either normal selector without modifying the user's settings or
    // installed assets. The serial2-core map is deliberately left alone.
    vfs::set_override("system/workerMap4Core.xml", path);
    vfs::set_override("system/workerMap8Core.xml", path);
    rt::log("Switch: parallel job map enabled:3 simulation workers,2 grass workers; solver/softbody disjoint");
}


// The game needs title-takeover mode (an application's ~3.2 GB); the album
// applet gives homebrew about 400 MB. Returns false after telling the user.
bool check_launch_mode() {
    const AppletType t = appletGetAppletType();
    if (t == AppletType_Application || t == AppletType_SystemApplication) return true;
    show_error("FEAR 2 needs the full memory of a game.",
               "Start it from a game instead of the Album: hold R while launching any installed game, "
               "then pick FEAR 2 in the Homebrew Menu.");
    return false;
}

void report_missing_game(const std::string& dir) {
    show_error("FEAR 2 game files not found.",
               "Copy the \"FEAR 2\" game folder (the one with FEAR2.exe) to " + dir + " on the SD card.");
}

}  // namespace switch_platform
