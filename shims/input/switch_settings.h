#pragma once
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "../d3d9/capture.h"
#include "input_tape.h"
#include "recomp/experiments.h"
#include "../d3dx9/visual_toggles.h"
#include "../../runtime/include/recomp/combat_mode.h"

#include "../../runtime/include/recomp/performance_mode.h"

namespace switch_ui {
inline unsigned cpuChoiceForLog();
// One input-thread writer. The game and render threads only read the model.
// Trimmed 2026-12-23: GPU CLOCK, PHYSICS RATE, PHYSICS THREADS (measured dead ends) and RECORD/REPLAY INPUT (unused) removed.
// Trimmed 2026-12-24: CPU MODE, NATIVE PHYSICS and CPU PROFILING rows removed (env.txt settings still load; FAST,
// native physics and profiling stay on by default; AUTO TEST still switches FAST/BASE for its ruler experiment).
// FRAME GENERATION removed entirely (the game runs at a clean frame rate without it).
// 2026-12-24: AIM ASSIST % and SNAP AND TRACK merged into one AIM ASSIST preset row (LOW/STANDARD/HIGH);
// LOOK SPEED rescaled so 100% = the former 75% (range 10-200%, bar centred at 100%).
enum Row { Assist, Look, Counter, Controller, MotionBlur, AutoTest, Mark, Dump, RowCount };
// Rows shown at once; the panel scrolls when RowCount is larger.
constexpr int VisibleRows=12;
// CPU clock choices in MHz. 0 = launch default (1700 MHz request).
// The CPU already runs at its 1.7 GHz hardware ceiling (2026-12-22 logs:
// higher requests were granted as 1702.4 MHz), so this row drives the GPU.
// STD = the system's own rate (561 MHz handheld / 1007 docked per published
// specs); MAX asks for the 1.4 GHz maximum and shows what is granted.
constexpr int clockMax=1400;
// Hardware (2026-12-23 log): GPU MAX halved FPS (CPU-side pre-draw 19 -> 44 ms,
// CPU clock unchanged), so only STD is offered; the row is informational.
constexpr int clockChoices[]={0};
// TEST: after the panel closes, eight perf windows alternate GPU STD/MAX in a
// balanced order, then return to STD. A blocked window is repeated.
constexpr int clockTestPattern[8]={0,clockMax,clockMax,0,clockMax,0,0,clockMax};
inline std::atomic<int> clockTestStep{0};
inline std::atomic<int> clockMhz{0};
inline std::atomic<unsigned> marks{0};
// Engine physics step rate override (Hz); 0 = the game's own value (45 by
// default). The engine steps physics at a fixed 1/rate with up to two steps
// per frame, so at ~28 FPS a 45 Hz rate costs ~1.6 steps per frame.
inline std::atomic<int> physicsRate{0};
inline std::atomic<int> physicsGameRate{0};  // last game value seen, for display
// physicsRate -1 = TEST: eight perf windows alternate GAME/30 Hz (balanced
// order), then GAME. physicsTestRate is what the renderer applies meanwhile.
constexpr int physicsTestPattern[8]={0,30,30,0,30,0,0,30};
inline std::atomic<int> physicsTestStep{0}, physicsTestRate{0};
// Havok worker threads for the client/server physics worlds (engine console
// variables PhysicsClientThreads/PhysicsServerThreads, 0 = single-threaded
// discrete simulation; >0 selects the multithreaded simulation type). Read
// only when a physics world is created, i.e. at the next level/checkpoint load.
inline std::atomic<int> physicsThreads{0};
// AUTO TEST: one-button benchmark run. Stage 1 = 4 baseline gameplay windows,
// stage 3 = FRAME-INTERLEAVED EXPERIMENTS: each switch alternates every frame in
// pairs (on,off),(off,on),... for experimentPairs valid pairs, and the frame-time
// difference ON-OFF is accumulated per pair (adjacent frames share the same fight).
// Experiment 0 "fast-mode" (FAST vs BASE CPU mode) is the known-positive control.
// Window-level A/B (2026-12-23 5:45 PM) had ~2 ms noise per window: too coarse.
// A pair counts when both frames are gameplay (>=200 draws), under 100 ms and the
// panel is closed. (Stage 2, the window CPU MODE TEST, is no longer used here.)
// 2026-12-23 run (29e2794e): fast-mode -3.48 ms +/-0.10 (REAL), handle-cache -0.27 +/-0.08 (REAL, kept on),
// async-log -0.08 +/-0.10 (noise, kept on). Only the FAST/BASE ruler remains until new switches exist.
// native-physics: fear2_native_collision() shortcuts (host-verified identical results), never measured
// reliably before; the user's saved setting is restored after the test.
// 2026-12-23 7:30 PM: native-physics -0.63 ms +/-0.09 (REAL) -> on via settings. Now: draw-dedupe.
// 2026-12-23 9:40 PM: per-load runtime relaxed switch measured +4.06 ms (out-of-line path penalty, design
// error, reverted); draw-dedupe -0.05 +/-0.08 (noise twice, off). FAST now carries plain loads compiled in
// (tools/relax_loads.py), so fast-mode compares (spec + plain loads) vs (TSO original). cpu-detail measures
// the cost of CPU PROFILING (probes + COM timing).
// 2026-12-23 10:10 PM: FAST plain loads -> fast-mode -4.65 ms (-14.5%); cpu-detail +0.15 +/-0.08 (free, kept on).
// Now plain loads everywhere (RECOMP_PLAIN_LOADS); the fast-mode ruler shows what specialization alone adds.
constexpr int experimentCount=1;
inline constexpr const char* experimentNames[experimentCount]={"fast-mode"};
constexpr int experimentPairs=600, experimentSteps=10;
constexpr int autoBaseline=4, autoTotal=autoBaseline+experimentSteps*experimentCount;
inline std::atomic<int> autoStage{0}, autoBase{0}, autoDone{0}, expIndex{0};
struct ExperimentAcc {
    int pairs=0, skipped=0, position=0;
    unsigned pair_index=0;
    int first_on=1; bool first_ok=false; double first_ms=0, first_draws=0;
    double sum_on=0, sum_off=0, sum_d=0, sum_d2=0, draws_on=0, draws_off=0;
};
inline ExperimentAcc expAcc;
inline std::atomic<int> savedNative{-1}, savedDetail{-1};
inline int effectivePhysicsRate() {
    const int r=physicsRate.load(std::memory_order_relaxed);
    return r>=0 ? r : physicsTestRate.load(std::memory_order_relaxed);
}
// aim (shot bend %, also scales snap/tracking/slowdown in engine_gamepad.cpp) and tracking are set by the preset.
// LOW: slight shot bend, no snap/track/slowdown. STANDARD (console-style default): moderate bend (5.9 deg cone),
// ZL snap only near the crosshair (~14 deg), gentle tracking, ~60% turn speed on target. HIGH: strongest (former max).
enum AssistLevel { AssistLow, AssistStandard, AssistHigh };
constexpr int assistPercent[3]={15,40,95};
constexpr bool assistTrack[3]={false,true,true};
inline constexpr const char* assistNames[3]={"LOW","STANDARD","HIGH"};
inline std::atomic<int> aim{40}, look{100}, selected{Assist}, assistLevel{AssistStandard};
inline void applyAssist(int level);
inline int nearestAssist(int percent) { return percent<=27 ? AssistLow : percent<=67 ? AssistStandard : AssistHigh; }
// Right-stick multiplier: LOOK SPEED 100% = 0.75 (the former 75%).
inline double lookScale() { return look.load()*.0075; }
inline std::atomic<bool> tracking{true}, counter{false}, open{false}, consuming{false};
inline void applyAssist(int level) {
    level=std::clamp(level,0,2);
    assistLevel=level; aim=assistPercent[level]; tracking=assistTrack[level];
}
enum Notice { None, Saved, SaveFailed, Busy, Captured, CaptureFailed, Marked, ClockFailed, AutoDone };
inline std::atomic<int> notice{None};
#if defined(__SWITCH2__)
}  // namespace switch_ui
namespace switch_platform {
bool set_gpu_clock_mhz(unsigned mhz); unsigned gpu_clock_granted_mhz();
void read_overlay_stats(unsigned* cpu_mhz,unsigned* gpu_mhz,int* temp_tenths,int* battery,int* docked);
}
namespace rt { void log(const char* fmt, ...); }
namespace switch_ui {
inline bool applyClock(int mhz) { return switch_platform::set_gpu_clock_mhz(unsigned(mhz)); }
inline unsigned grantedMhz() { return switch_platform::gpu_clock_granted_mhz(); }
inline void readStats(unsigned& cpu,unsigned& gpu,int& temp,int& battery,int& docked) {
    switch_platform::read_overlay_stats(&cpu,&gpu,&temp,&battery,&docked);
}
inline void logPhysicsTest(int step,int hz) {
    if (step>0) rt::log("physics-test: next window %d/8 at %d Hz (%s)", step, hz ? hz : physicsGameRate.load(), hz ? "30HZ" : "GAME");
    else if (step<0) rt::log("physics-test: window %d interrupted, repeating", -step);
    else rt::log("physics-test: done, back to game rate");
}
inline void logExperiment(int e,const ExperimentAcc& a) {
    const int n=a.pairs;
    const double mean=n ? a.sum_d/n : 0.0;
    const double var=n>1 ? (a.sum_d2-a.sum_d*a.sum_d/n)/(n-1) : 0.0;
    const double se=n>1 && var>0 ? __builtin_sqrt(var/n) : 0.0;
    rt::log("experiment-result: %s pairs=%d skipped=%d on-ms=%.3f off-ms=%.3f diff-ms=%+.3f se-ms=%.3f draws-on=%.0f draws-off=%.0f",
            experimentNames[e], n, a.skipped, n ? a.sum_on/n : 0.0, n ? a.sum_off/n : 0.0, mean, se,
            n ? a.draws_on/n : 0.0, n ? a.draws_off/n : 0.0);
}
inline void logAuto(int stage,int done) {
    static const char* names[]={"stopped","baseline","cpu-mode","frame-experiments","done"};
    rt::log("auto-test: stage=%s progress=%d/%d", names[stage<0||stage>4 ? 0 : stage], done, autoTotal);
}
inline void logClockTest(int step,int mhz) {
    if (step>0) rt::log("clock-test: next window %d/8 at %u MHz (GPU %s)", step, grantedMhz(), mhz ? "MAX" : "STD");
    else if (step<0) rt::log("clock-test: window %d interrupted, repeating", -step);
    else rt::log("clock-test: done, GPU back to STD");
}
inline void logMark(unsigned n) {
    rt::log("marker: ISSUE #%u marked from Quick Settings (cpu-mode=%u clock-setting=%d MHz)",
            n, cpuChoiceForLog(), clockMhz.load());
}
#else
inline bool applyClock(int) { return true; }
inline void logExperiment(int,const ExperimentAcc&) {}
inline void logPhysicsTest(int,int) {}
inline void logAuto(int,int) {}
inline unsigned grantedMhz() { return 561; }
inline void readStats(unsigned& cpu,unsigned& gpu,int& temp,int& battery,int& docked) {
    cpu=1690; gpu=561; temp=405; battery=92; docked=0;  // host preview values
}
inline void logClockTest(int,int) {}
inline void logMark(unsigned) {}
#endif

// A comparison is transient. Each step is one complete 120-frame window.
// The renderer advances by CAS so a manual selection always takes priority.
inline unsigned compareStep(unsigned state) { return (state>>2)&15u; }
inline unsigned cpuChoice() {
    const unsigned state=fear2_perf_state();
    return compareStep(state) ? 3 : state&3u;
}
inline unsigned cpuChoiceForLog() { return cpuChoice(); }
inline void selectCpu(unsigned choice) {
    const unsigned generation=(fear2_perf_state()+64u)&~63u;
    __atomic_store_n(&fear2_perf_generation,generation|(choice==3 ? 5u : choice),__ATOMIC_RELAXED);
}
inline unsigned nextCpuWindow(unsigned state,bool blocked) {
    const unsigned step=compareStep(state);
    if (!step) return state;
    // First discard the partial interval, then balance ordering in two blocks.
    // BASE (0) vs FAST (1). TURBO was measured on hardware (2026-12-22):
    // no FPS gain in paired windows and visibly darker scenes, so it is
    // no longer offered. Always ends on FAST.
    constexpr unsigned modes[]={1,0,1,1,0,1,0,0,1};
    const unsigned next=blocked ? 1 : step>=9 ? 0 : step+1;
    const unsigned desired=(state&~63u)|(next<<2)|(next ? modes[next-1] : 1);
    return __atomic_compare_exchange_n(&fear2_perf_generation,&state,desired,false,
        __ATOMIC_RELAXED,__ATOMIC_RELAXED) ? desired : state;
}

inline int setting(const char* key, int fallback, int lo, int hi) {
    const char* value=std::getenv(key);
    if (!value) return fallback;
    char* end=nullptr;
    const long n=std::strtol(value,&end,10);
    return end==value || *end ? fallback : int(std::clamp(n,long(lo),long(hi)));
}
inline void load() {
    if (std::getenv("FEAR2_AIM_ASSIST_LEVEL")) {
        applyAssist(setting("FEAR2_AIM_ASSIST_LEVEL",AssistStandard,0,2));
    } else {
        // Older env.txt: keep the exact percentage/tracking for this session, show the nearest preset.
        aim=setting("FEAR2_AIM_ASSIST_PERCENT",assistPercent[AssistStandard],0,100);
        tracking=setting("FEAR2_AIM_TRACKING",!std::getenv("FEAR2_DISABLE_AIM_SLOWDOWN"),0,1);
        assistLevel=nearestAssist(aim.load());
    }
    if (std::getenv("FEAR2_LOOK_SPEED")) look=setting("FEAR2_LOOK_SPEED",100,10,200);
    else look=std::clamp((setting("FEAR2_LOOK_PERCENT",75,10,200)*100+37)/75/5*5,10,200);  // old 75% -> new 100%
    counter=setting("FEAR2_FPS_COUNTER",0,0,1);
    // A saved TURBO (2) is treated as FAST: TURBO is no longer offered.
    selectCpu(std::min(setting("FEAR2_CPU_MODE",1,0,2),1));
    combat::configure(setting("FEAR2_NATIVE_PHYSICS",!std::getenv("FEAR2_ORIGINAL_COLLISION"),0,1),
                      setting("FEAR2_CPU_DETAIL",1,0,1));
    // GPU CLOCK: any positive value (applied at start by the platform) is MAX.
    clockMhz=0;  // GPU MAX is no longer offered; a saved value is ignored.
    visual::motion_blur=setting("FEAR2_MOTION_BLUR",0,0,1)!=0;
    physicsRate=setting("FEAR2_PHYSICS_RATE",0,0,60)==30 ? 30 : 0;
    // Multithreaded physics crashed on hardware (2026-12-23, silent crash ~34 s
    // after a reload with 2 workers) and gave no FPS gain. Never restore it
    // from env.txt; it stays a session-only experiment in the panel.
    physicsThreads=0;
}

// Renderer thread, once per perf window, after the window's perf line.
inline void clockTestWindow(bool blocked) {
    if (clockMhz.load()>=0) { clockTestStep=0; return; }
    const int step=clockTestStep.load();
    if (blocked) {
        if (step>1) { clockTestStep=step-1; logClockTest(-(step-1),0); }
        return;
    }
    if (step>=1 && step<=8) {
        applyClock(clockTestPattern[step-1]);
        logClockTest(step,clockTestPattern[step-1]);
        clockTestStep=step+1;
    } else {
        applyClock(0);
        logClockTest(0,0);
        clockTestStep=0;
        clockMhz=0;
    }
}

// Renderer thread, once per perf window (same scheme as clockTestWindow).
inline void physicsTestWindow(bool blocked) {
    if (physicsRate.load()>=0) { physicsTestStep=0; physicsTestRate=0; return; }
    const int step=physicsTestStep.load();
    if (blocked) {
        if (step>1) { physicsTestStep=step-1; logPhysicsTest(-(step-1),0); }
        return;
    }
    if (step>=1 && step<=8) {
        physicsTestRate=physicsTestPattern[step-1];
        logPhysicsTest(step,physicsTestPattern[step-1]);
        physicsTestStep=step+1;
    } else {
        physicsTestRate=0;
        logPhysicsTest(0,0);
        physicsTestStep=0;
        physicsRate=0;
    }
}

inline void applyExperiment(int e,int on) {
    if (e==0) selectCpu(on ? 1 : 0);
    else combat::configure(combat::native(),on!=0);
}
inline void restoreExperiments() {
    __atomic_store_n(&fear2_experiment_bits,FEAR2_EXP_DEFAULT,__ATOMIC_RELAXED);
    const int native=savedNative.exchange(-1);
    if (native>=0) combat::configure(native!=0,combat::profile());
    const int detail=savedDetail.exchange(-1);
    if (detail>=0) combat::configure(combat::native(),detail!=0);
    expIndex=0; expAcc={};
}
inline void startAutoTest() {
    if (cpuChoice()==3) selectCpu(1);
    selectCpu(1);
    physicsRate=0; physicsTestStep=0; physicsTestRate=0;
    restoreExperiments();
    autoBase=0; autoDone=0; autoStage=1;
    logAuto(1,0);
}
inline void stopAutoTest() {
    if (physicsRate.load()<0) { physicsRate=0; physicsTestStep=0; physicsTestRate=0; }
    restoreExperiments();
    selectCpu(1);
    autoStage=0;
    logAuto(0,autoDone.load());
}
// Renderer thread, once per presented frame, with the time and draw count of the
// frame that just ended (it ran under the state applied at the previous call).
inline void experimentFrame(double ms,unsigned draws,bool blocked) {
    if (autoStage.load()!=3) return;
    const int e=expIndex.load();
    if (e>=experimentCount) return;
    ExperimentAcc& a=expAcc;
    const bool ok=!blocked && draws>=200 && ms>0 && ms<100;
    if (a.position==0) {
        a.first_ok=ok; a.first_ms=ms; a.first_draws=draws;
        a.position=1;
        applyExperiment(e,!a.first_on);
        return;
    }
    if (a.first_ok && ok) {
        const double on_ms=a.first_on ? a.first_ms : ms, off_ms=a.first_on ? ms : a.first_ms;
        const double d=on_ms-off_ms;
        a.sum_on+=on_ms; a.sum_off+=off_ms; a.sum_d+=d; a.sum_d2+=d*d;
        a.draws_on+=a.first_on ? a.first_draws : draws; a.draws_off+=a.first_on ? draws : a.first_draws;
        ++a.pairs;
    } else {
        ++a.skipped;
    }
    a.position=0;
    ++a.pair_index;
    a.first_on=(a.pair_index&1u) ? 0 : 1;
    autoDone=autoBaseline+e*experimentSteps+std::min(experimentSteps-1,a.pairs*experimentSteps/experimentPairs);
    if (a.pairs<experimentPairs) { applyExperiment(e,a.first_on); return; }
    logExperiment(e,a);
    if (e==0) applyExperiment(e,1);    // back to FAST; CPU PROFILING is restored at the end
    if (e+1<experimentCount) {
        expIndex=e+1; a={};
        applyExperiment(e+1,a.first_on);
        return;
    }
    restoreExperiments();
    selectCpu(1);
    autoDone=autoTotal;
    autoStage=0;
    logAuto(4,autoTotal);
    notice=AutoDone;
}
// Renderer thread, once per perf window. Stage 1 counts baseline windows; the
// experiments themselves run per frame (experimentFrame).
inline void autoTestWindow(bool blocked) {
    if (autoStage.load()!=1 || blocked) return;
    const int n=autoBase.fetch_add(1)+1;
    autoDone=n;
    logAuto(1,n);
    if (n>=autoBaseline) {
        expIndex=0; expAcc={};
        savedNative=combat::native() ? 1 : 0;
        savedDetail=combat::profile() ? 1 : 0;
        autoStage=3;
        logAuto(3,n);
        applyExperiment(0,expAcc.first_on);
    }
}

// Save only on close. Keep comments, unrelated options and the original file
// until the entire replacement is on disk. FAT rename may reject an existing file.
inline bool save() {
    const char* dir=std::getenv("FEAR2_DATA_DIR");
    if (!dir || !*dir) return false;
    const std::string path=std::string(dir)+"/env.txt", tmp=path+".quick-settings.tmp", bak=path+".quick-settings.bak";
    const char* keys[]={"FEAR2_AIM_ASSIST_LEVEL=",
                        "FEAR2_LOOK_SPEED=","FEAR2_FPS_COUNTER=","FEAR2_NATIVE_PHYSICS=","FEAR2_CPU_DETAIL=","FEAR2_CPU_MODE=","FEAR2_GPU_CLOCK_MHZ=","FEAR2_MOTION_BLUR=","FEAR2_PHYSICS_RATE=","FEAR2_PHYSICS_THREADS="};
    const int values[]={assistLevel.load(),look.load(),counter.load(),combat::native(),combat::profile(),int(cpuChoice()==3 ? 1 : cpuChoice()),std::max(0,clockMhz.load()),int(visual::motion_blur.load()),std::max(0,physicsRate.load()),0};
    std::string old, result;
    auto* f=std::fopen(path.c_str(),"rb");
    const bool existed=f!=nullptr;
    if (!f && errno!=ENOENT) return false;
    if (f) {
        char buf[512];
        while (auto n=std::fread(buf,1,sizeof(buf),f)) old.append(buf,n);
        const bool error=std::ferror(f);
        if (std::fclose(f) || error) return false;
    }
    for (size_t i=0;i<old.size();) {
        size_t j=old.find('\n',i);
        j=j==std::string::npos ? old.size() : j+1;
        bool owned=false;
        for (auto key:keys) if (old.compare(i,std::char_traits<char>::length(key),key)==0) owned=true;
        // Replaced by FEAR2_AIM_ASSIST_LEVEL / FEAR2_LOOK_SPEED (2026-12-24) and removed settings.
        for (auto key:{"FEAR2_AIM_ASSIST_PERCENT=","FEAR2_AIM_TRACKING=","FEAR2_LOOK_PERCENT=","FEAR2_FRAME_GENERATION="})
            if (old.compare(i,std::char_traits<char>::length(key),key)==0) owned=true;
        if (!owned) result.append(old,i,j-i);
        i=j;
    }
    if (!result.empty() && result.back()!='\n') result+='\n';
    static_assert(std::size(keys)==std::size(values));
    for (size_t i=0;i<std::size(keys);++i) result+=keys[i]+std::to_string(values[i])+"\n";
    if (old==result) return true;
    f=std::fopen(tmp.c_str(),"wb");
    if (!f) return false;
    const bool wrote=std::fwrite(result.data(),1,result.size(),f)==result.size();
    if (std::fclose(f) || !wrote) return false;
    if (!std::rename(tmp.c_str(),path.c_str())) return true;
    if (!existed || (std::remove(bak.c_str()) && errno!=ENOENT) ||
        std::rename(path.c_str(),bak.c_str())) return false;
    if (std::rename(tmp.c_str(),path.c_str())) {
        std::rename(bak.c_str(),path.c_str());
        return false;
    }
    std::remove(bak.c_str());
    return true;
}

struct Controls {
    bool chord=false, draining=false, dirty=false, wasA=false, wasB=false;
    int direction=0;
    uint64_t repeat=0;

    void close() {
        open=false;
        draining=true;
        if (dirty) {
            dirty=!save();
            notice=dirty ? SaveFailed : Saved;
        }
    }
    // Consume both halves of the chord, even if they are released in
    // different polls. Require neutral controls before returning input.
    bool poll(uint64_t now, bool connected, bool plus, bool minus, bool neutral,
              int dir, bool a, bool b) {
        if (!connected) {
            tape.stop(now);
            if (open) close();
            chord=false;
            draining=false;
            return false;
        }
        const bool accept=a && !wasA, cancel=b && !wasB;
        wasA=a; wasB=b;
        if (chord) {
            chord=plus || minus;
            if (!chord && neutral) draining=false;
            return true;
        }
        if (draining) {
            if (neutral) draining=false;
            return true;
        }
        if (plus && minus) {
            chord=true;
            direction=0;
            if (open) close();
            else {
                tape.result=InputTape::None;
                tape.stop(now);
                selected=Assist; notice=None; open=true;
            }
            return true;
        }
        if (!open) return false;
        if (cancel) { close(); return true; }
        if (accept && selected==AutoTest) {
            if (autoStage.load()) stopAutoTest(); else startAutoTest();
            close();
            return true;
        }
        if (accept && selected==Mark) {
            const unsigned n=marks.fetch_add(1)+1;
            logMark(n);
            close();
            notice=Marked;
            return true;
        }
        if (accept && selected==Dump) {
            close();
            if (!shim::request_gpu_dump()) notice=Busy;
            return true;
        }
        const bool step=dir && (dir!=direction || now>=repeat);
        if (step) repeat=now+(dir!=direction ? 360 : 110);
        const bool edge=dir!=direction;
        direction=dir;
        if (step && (dir==1 || dir==-1)) {
            selected=(selected.load()+dir+RowCount)%RowCount;
        } else if ((step || accept) && selected==MotionBlur) {
            if (edge || accept) {
                visual::motion_blur=accept ? !visual::motion_blur.load() : dir==2;
                dirty=true;
            }
        } else if ((step || accept) && selected==Controller) {
            if (edge || accept) controllerEnabled=accept ? !controllerEnabled.load() : dir==2;
        } else if ((step || accept) && selected==Assist) {
            if (edge || accept) {
                const int level=assistLevel.load();
                applyAssist(accept ? (level+1)%3 : std::clamp(level+(dir==2 ? 1 : -1),0,2));
                dirty=true;
            }
        } else if ((step || accept) && selected<Controller) {
            const int sign=dir==-2 ? -1 : 1;
            auto change=[&](std::atomic<int>& value,int lo,int hi) {
                const int before=value.load();
                value=accept && before==hi ? lo : std::clamp(before+5*sign,lo,hi);
            };
            if (selected==Look) change(look,10,200);
            if (selected==Counter && (edge || accept)) counter=!counter;
            dirty=true;
        }
        return true;
    }
};
} // namespace switch_ui
