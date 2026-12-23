// See test_engine_pad.py for the hardware and simulated target fixtures.
#include "engine_gamepad.h"
#include "recomp/host.h"
#include <cassert>
#include <algorithm>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

extern "C" {
void f_10336A00(X86*); void f_103E0D10(X86*);
void test_register(X86*); void f_103AC580(X86*); void f_103ABE40(X86*);
void fear2_pad_camera(X86*,uint32_t);
void f_004489A6(X86*); void test_fire(X86*);
void f_0046C754(X86*); void f_0046C701(X86*); void f_0046C71E(X86*);
void f_0046C97C(X86*); void f_0046C7BA(X86*); void f_0046C8A9(X86*);
void f_0046B9A4(X86*); void f_0046B654(X86*); void f_0046CBCA(X86*); void f_0046CB92(X86*);
}
static uint8_t memory[0x10505000];
uint8_t* recomp_mem = memory;
constexpr unsigned clt = 0x10000, set = 0x11000, record = 0x12000, stack = 0x20000;
static std::map<unsigned, recomp_fn> dispatch = {
    {0x46B414, [](X86* c){ c->esp += 4; }},
    {0x46C754, f_0046C754}, {0x46C701, f_0046C701}, {0x46C71E, f_0046C71E},
    {0x46C97C, f_0046C97C}, {0x46C7BA, f_0046C7BA}, {0x46C8A9, f_0046C8A9}
};
void recomp_call(X86* c, uint32_t addr) { dispatch.at(addr)(c); }
namespace rt {
unsigned invoke(X86* c, unsigned a, std::initializer_list<unsigned> args, bool pops) {
    assert(pops);
    const auto sp=c->esp;
    for(auto it=std::rbegin(args);it!=std::rend(args);++it)push32(c,*it);
    push32(c,kReturnSentinel);
    recomp_call(c,a);
    assert(c->esp==sp);
    return c->eax;
}
void log(const char*, ...) {}
bool guest_span_backed(uint32_t p, uint32_t n) {
    return p && p <= sizeof(memory) && n <= sizeof(memory)-p;
}
// Like the runtime: unknown addresses are not lifted functions (nullptr).
recomp_fn lookup(uint32_t addr) { auto it = dispatch.find(addr); return it == dispatch.end() ? nullptr : it->second; }
recomp_fn override_function(uint32_t addr, recomp_fn f) {
    auto orig = lookup(addr); dispatch[addr] = f; return orig;
}
uint32_t heap_alloc(uint32_t n, bool) { static unsigned next = 0x30000; next += n; return next-n; }
uint32_t alloc_thunk(recomp_fn f) { static unsigned next = 0x80000; dispatch[++next] = f; return next; }
}

struct PadState {};
struct Stick { int x, y; };
static Stick sticks[2]{};
static uint64_t now, buttons;
static bool connected = true, keys[256]{};
static int motion, wheel;
static unsigned mouse, captures, presses[256];
void padInitializeAny(PadState*) {}
void padUpdate(PadState*) {}
unsigned padGetStyleSet(PadState*) { return 1; }
bool padIsConnected(PadState*) { return connected; }
Stick padGetStickPos(PadState*, int n) { return sticks[n]; }
uint64_t padGetButtons(PadState*) { return buttons; }
uint64_t SDL_GetTicks() { return now; }
namespace shim {
bool request_gpu_dump() { ++captures; return true; }
void trace_pause_text() {}
void controller_key(unsigned key, unsigned, bool held) {
    if (held && !keys[key]) ++presses[key];
    keys[key] = held;
}
void controller_mouse(unsigned m, int x, int, int w) { mouse=m; motion=x; wheel=w; }
}
#include "switch_settings.h"
extern "C" { unsigned fear2_perf_generation=1; unsigned fear2_experiment_bits=FEAR2_EXP_DEFAULT; unsigned fear2_geom_gen=0; unsigned fear2_relaxed_loads=0; }
#define __SWITCH2__ 1
#include "pump.inc"
#undef __SWITCH2__

static std::vector<unsigned> changes;
static void pump(uint64_t mask, int ms=20) { buttons=mask; now+=ms; pump_switch_keys(); }
static void frame() {
    changes.clear();
    X86 cpu{};
    auto c = &cpu;
    c->esp = stack;
    c->ecx = rd32(clt+12);
    push32(c, 0);
    recomp_call(c, rd32(rd32(c->ecx)+8));
    c->ecx = clt;
    push32(c, set); push32(c, 0);
    f_0046B9A4(c);
    assert(c->esp == stack && !c->ftop);
}
static void expect(unsigned id, bool down) {
    assert(changes.size() == 1 && changes.front() == id);
    X86 cpu{};
    auto c = &cpu;
    c->esp = stack;
    c->ecx = clt;
    unsigned r=rd32(set);
    const unsigned end=r+32*rd32(set+24);
    while (r < end && rd32(r)!=id) r+=32;
    assert(r<end && rd32(r)==id);
    push32(c, r); push32(c, 0);
    f_0046B654(c);
    assert((c->eax & 255) == unsigned(down));
    c->ecx = clt+4;
    push32(c, id); push32(c, 0); push32(c, 0);
    f_0046CBCA(c);
    const bool move = id=='A' || id=='D' || id=='W' || id=='S';
    const double strength = move ? (28000.0 / 32767 - .18) / .82 : 1;
    assert(std::abs(fpop(c) - (down ? 0 : strength)) < .00001);
    c->ecx = clt+4;
    push32(c, id); push32(c, 0); push32(c, 0);
    f_0046CB92(c);
    assert(std::abs(fpop(c) - (down ? strength : 0)) < .00001);
    assert(!c->ftop && c->esp == stack);
}
constexpr double rad = 3.141592653589793 / 180;
// Enter the GameClient firing routine with a unit aim vector along +X.
static float shot(float degrees, bool target=true, bool grenade=false, float cone=5.f) {
    X86 cpu{};
    cpu.esp=stack; cpu.ebp=0x52000; cpu.ebx=0x52100; cpu.edi=0x53000;
    wrf32(cpu.ebp,1); wrf32(cpu.ebp+4,0); wrf32(cpu.ebp+8,0);
    wr32(cpu.edi+0x14,0x54000); wr32(0x54000+0x104,0x55000);
    wr32(0x55000+0x14c,grenade ? cpu.edi : 0);
    wr32(0x56500,target ? 123 : 0);
    wrf32(0x56504,100*std::tan(degrees*rad));
    wr32(0x56000,0x56100); wr32(0x56100+0x11C,0x4489A6);
    for (unsigned i=0;i<6;i++) {
        wr32(0x4ff338+8*i,0x56300+4*i); wr32(0x4ff33c+8*i,0x56000);
        wrf32(0x56300+4*i,i%3==0 ? cone : 0.f);
    }
    wrf64(0x4CD7E8,32767.); wrf64(0x4D9DA8,180.); wrf64(0x4C9680,3.141592741);
    wr32(0x5041E0,0x57000); wr32(0x57000,0x57100);
    wr32(0x57100+0x30,0x58000); wr32(0x57100+0x38,0x58004);
    dispatch[0x58000]=[](X86*c){c->eax=0; c->esp+=16;};
    dispatch[0x58004]=[](X86*c){
        const auto dest=rd32(c->esp+12);
        wrf32(dest,100); wrf32(dest+4,rdf32(0x56504)); wrf32(dest+8,0);
        c->eax=0; c->esp+=20;
    };
    test_fire(&cpu);
    assert(cpu.esp==stack+0x8c && !cpu.ftop);
    assert(rdf32(0x56300)==cone && rdf32(0x56304)==0 && rdf32(0x56308)==0);
    return rdf32(0x52004);
}
int main(int argc, char** argv) {
    const int percent = argc > 1 ? std::atoi(argv[1]) : 95;
    const double correction = percent * .01 * std::sin(2*rad);
    dispatch[0x4489A6] = f_004489A6;
    const uint32_t methods[] = {0x46C754,0x46C701,0x46C71E,0x46C97C,0x46C7BA,0x46C8A9};
    for (int i=0; i<2; ++i) {
        const unsigned dev = 0x40000+i*0x1000, vt=dev+0x500;
        wr32(clt+4+i*4, dev); wr32(dev, vt);
        wr32(vt+4, methods[3*i]); wr32(vt+12, methods[3*i+1]); wr32(vt+16, methods[3*i+2]);
    }
    dispatch[0x46B4B3] = [](X86* c){ c->eax = 0; c->esp += 16; };
    shim::install_engine_gamepad();
    {
        X86 prompt{};
        prompt.esp = stack;
        push32(&prompt, 8); push32(&prompt, 0x50000); push32(&prompt, 1000); push32(&prompt, 0);
        recomp_call(&prompt, 0x46B4B3);
        assert(prompt.esp == stack && prompt.eax == 1);
        assert(rd16(0x50000) == 'Z' && rd16(0x50002) == 'R' && !rd16(0x50004));
    }
    X86 cpu{}; cpu.ecx=clt; cpu.esp=stack-4;
    recomp_call(&cpu, 0x46B414);
    assert(rd32(clt+12) && cpu.esp==stack);
    dispatch[0x103F44B0] = [](X86* c) { changes.push_back(rd32(c->esp+4)); c->esp+=4; };
    const unsigned ids[] = {'W','S','A','D','E','R',32,17,18,16,'C','G','F','X','Z',9,1000,1001,1002,1005};
    wr32(set, record); wr32(set+24, sizeof(ids)/sizeof(ids[0]));
    unsigned pos=0;
    for (auto id : ids) {
        unsigned r=record+pos++*32;
        wr32(r,id); wr32(r+4,0x103F44B0); wr32(r+12,set); wr32(r+16,id);
        wr32(r+20,~0u); wr32(r+24,~0u); wr32(r+28,~0u);
    }
    // Startup uses Joy-Con input immediately. Before CLTInput reports any
    // actions B falls back to Enter. The left stick sends only UI directions.
    pump(HidNpadButton_B); assert(keys[13]); pump(0); assert(!keys[13]);
    sticks[0]={9000,7500}; pump(0); assert(!keys[38] && !keys[39]);
    sticks[0]={18000,24500}; pump(0); assert(keys[38] && !keys[39] && !keys['W']);
    sticks[0]={23000,22500}; pump(0,300); assert(presses[38]==1 && !keys[39]);
    pump(0,80); assert(presses[38]==2);
    pump(0,145); assert(presses[38]==3);
    sticks[0]={24500,0}; pump(0); assert(!keys[38] && keys[39] && !keys['D']);
    pump(HidNpadButton_Left); assert(keys[37] && !keys[39]);
    sticks[0]={0,-25000}; pump(0); assert(!keys[37] && keys[40]);
    controller_focus=false; pump(0); assert(!keys[40]);
    controller_focus=true; sticks[0]={}; pump(0);
    // RECORD/REPLAY INPUT rows were removed from the overlay (2026-12-23); the old block left the pad live.
    switch_ui::controllerEnabled=true;
    // Simulate the continue screen with Space bound and then the full game.
    const unsigned all=rd32(set+24);
    wr32(set,record+6*32); wr32(set+24,1);
    frame(); frame();
    sticks[0]={0,-23000}; pump(HidNpadButton_B); frame(); expect(32,true);
    assert(keys[40] && !keys[13] && !keys['S']);
    // Engine input reset while the button is still held (it resets devices on
    // a render mode change): the held button must not re-fire as a new press,
    // and it works normally after a release.
    {
        X86 r{}; r.esp=stack; r.ecx=rd32(clt+12);
        push32(&r,0); recomp_call(&r, rd32(rd32(r.ecx)+0x28));
        assert(r.esp==stack);
    }
    pump(HidNpadButton_B); frame(); assert(changes.empty());
    pump(HidNpadButton_B); frame(); assert(changes.empty());
    pump(0); frame(); assert(changes.empty());
    pump(HidNpadButton_B); frame(); expect(32,true);
    wr32(set,record); wr32(set+24,all);
    frame(); frame(); pump(HidNpadButton_B); frame();
    assert(!keys[40] && !keys[32] && !keys['S']);
    sticks[0]={}; pump(0); frame();
    assert(changes.empty());
    pump(HidNpadButton_Minus); pump(HidNpadButton_Minus,720); pump(0); frame(); expect(9,true);
    pump(0,160); frame(); expect(9,false);
    pump(HidNpadButton_Minus); pump(HidNpadButton_Minus|HidNpadButton_Plus);
    pump(HidNpadButton_Minus|HidNpadButton_Plus,800); pump(HidNpadButton_Plus); pump(0); frame();
    assert(!captures && switch_ui::open && !presses[27] && changes.empty());
    auto tap=[](uint64_t key) { pump(key); pump(0); };
    // AIM ASSIST preset row (2026-12-24): Left/Right step LOW/STANDARD/HIGH, A cycles; the preset sets the
    // shot-bend percentage and snap/tracking. Restore the scenario's exact percentage for the checks below.
    const int startLevel=switch_ui::assistLevel;
    assert(startLevel==switch_ui::nearestAssist(percent));
    tap(HidNpadButton_Left); tap(HidNpadButton_Left);
    assert(switch_ui::assistLevel==switch_ui::AssistLow && switch_ui::aim==15 && !switch_ui::tracking);
    tap(HidNpadButton_Right);
    assert(switch_ui::assistLevel==switch_ui::AssistStandard && switch_ui::aim==40 && switch_ui::tracking);
    tap(HidNpadButton_Right); tap(HidNpadButton_Right);
    assert(switch_ui::assistLevel==switch_ui::AssistHigh && switch_ui::aim==95 && switch_ui::tracking);
    tap(HidNpadButton_A); assert(switch_ui::assistLevel==switch_ui::AssistLow);
    switch_ui::applyAssist(startLevel);
    switch_ui::aim=percent; switch_ui::tracking=true;
    sticks[0].y=-23000; pump(0); sticks[0]={}; pump(0);
    assert(switch_ui::selected==switch_ui::Look);
    tap(HidNpadButton_Right); assert(switch_ui::look==105);
    tap(HidNpadButton_Left); tap(HidNpadButton_Down);
    tap(HidNpadButton_A); assert(switch_ui::counter);
    tap(HidNpadButton_Down);
    // FRAME GENERATION removed 2026-12-24; CONTROLLER follows FPS COUNTER.
    assert(switch_ui::selected==switch_ui::Controller);
    pump(HidNpadButton_Up|HidNpadButton_ZR); frame(); assert(changes.empty() && mouse==0);
    pump(0); tap(HidNpadButton_B); frame();
    assert(!switch_ui::open && !keys[27] && !keys[32] && changes.empty());
    pump(HidNpadButton_Plus); pump(HidNpadButton_Plus|HidNpadButton_Minus); pump(0);
    assert(switch_ui::open && !presses[27] && !captures);
    tap(HidNpadButton_Up); assert(switch_ui::selected==switch_ui::Dump);
    tap(HidNpadButton_Up); assert(switch_ui::selected==switch_ui::Mark);
    tap(HidNpadButton_Up); assert(switch_ui::selected==switch_ui::AutoTest && switch_ui::autoStage==0);
    // Pressing A on AUTO TEST starts it and closes the panel; reopen and come back.
    tap(HidNpadButton_A); assert(switch_ui::autoStage==1 && !switch_ui::open);
    switch_ui::stopAutoTest(); assert(switch_ui::autoStage==0);
    pump(HidNpadButton_Plus); pump(HidNpadButton_Plus|HidNpadButton_Minus); pump(0);
    assert(switch_ui::open && switch_ui::selected==switch_ui::Assist);
    tap(HidNpadButton_Up); tap(HidNpadButton_Up); tap(HidNpadButton_Up); assert(switch_ui::selected==switch_ui::AutoTest);
    tap(HidNpadButton_Up); assert(switch_ui::selected==switch_ui::MotionBlur && !visual::motion_blur);
    tap(HidNpadButton_A); assert(visual::motion_blur);
    tap(HidNpadButton_Left); assert(!visual::motion_blur);
    tap(HidNpadButton_Right); assert(visual::motion_blur);
    tap(HidNpadButton_A); assert(!visual::motion_blur);
    tap(HidNpadButton_Down); tap(HidNpadButton_Down); assert(switch_ui::selected==switch_ui::Mark);
    tap(HidNpadButton_A); frame();
    assert(!switch_ui::open && switch_ui::marks==1 && switch_ui::notice==switch_ui::Marked && changes.empty());
    pump(HidNpadButton_Plus); pump(HidNpadButton_Plus|HidNpadButton_Minus); pump(0);
    assert(switch_ui::open && !presses[27] && !captures);
    // CPU MODE, NATIVE PHYSICS and CPU PROFILING rows removed 2026-12-24: the settings stay on from env.txt and
    // the FAST/BASE compare logic (used by AUTO TEST) is exercised directly.
    assert(combat::native() && combat::profile() && fear2_perf_mode()==1);
    switch_ui::selectCpu(3); assert(switch_ui::cpuChoice()==3);
    unsigned state=switch_ui::nextCpuWindow(fear2_perf_state(),true);
    assert(switch_ui::compareStep(state)==1);
    for(unsigned expected:{0u,1u,1u,0u,1u,0u,0u,1u}) {
        state=switch_ui::nextCpuWindow(state,false);
        assert(switch_ui::cpuChoice()==3 && fear2_perf_mode()==expected);
    }
    switch_ui::nextCpuWindow(state,false);
    assert(switch_ui::cpuChoice()==1);
    switch_ui::selectCpu(3); assert(switch_ui::cpuChoice()==3);  // a new TEST
    switch_ui::nextCpuWindow(state,false);                       // stale state must not override it
    assert(switch_ui::cpuChoice()==3);
    switch_ui::selectCpu(1); assert(switch_ui::cpuChoice()==1);
    tap(HidNpadButton_Up); assert(switch_ui::selected==switch_ui::Dump);
    pump(HidNpadButton_A); pump(HidNpadButton_A,850); pump(0); frame();
    assert(!switch_ui::open && captures==1 && changes.empty() && !mouse);
    tap(HidNpadButton_Plus|HidNpadButton_Minus);
    tap(HidNpadButton_Plus|HidNpadButton_Minus);
    assert(!switch_ui::open && captures==1 && !presses[27]);
    // AUTO TEST: baseline windows -> frame-interleaved experiments -> done.
    {
        const bool nativeBefore=combat::native();
        switch_ui::startAutoTest();
        assert(switch_ui::autoStage==1 && switch_ui::cpuChoice()==1 && switch_ui::physicsRate==0);
        switch_ui::autoTestWindow(true); assert(switch_ui::autoBase==0);    // menus/loading repeat
        switch_ui::experimentFrame(20,500,false);                          // ignored outside stage 3
        for (int i=0;i<switch_ui::autoBaseline;++i) switch_ui::autoTestWindow(false);
        assert(switch_ui::autoStage==3 && switch_ui::expIndex==0);
        // Experiment 0 = FAST (on) vs BASE (off): pairs (on,off),(off,on),...
        const bool detailBefore=combat::profile();
        assert(fear2_perf_mode()==1);
        switch_ui::experimentFrame(20,500,false); assert(fear2_perf_mode()==0);   // 2nd frame of pair 0
        switch_ui::experimentFrame(30,500,false); assert(fear2_perf_mode()==0);   // pair 1 starts "off"
        assert(switch_ui::expAcc.pairs==1 && switch_ui::expAcc.sum_d==-10.0);
        switch_ui::experimentFrame(30,500,false); assert(fear2_perf_mode()==1);
        switch_ui::experimentFrame(20,500,false); assert(fear2_perf_mode()==1);   // pair 2 starts "on"
        assert(switch_ui::expAcc.pairs==2 && switch_ui::expAcc.sum_d==-20.0);
        switch_ui::experimentFrame(20,50,false); switch_ui::experimentFrame(30,500,false);  // menu frame: skipped
        assert(switch_ui::expAcc.pairs==2 && switch_ui::expAcc.skipped==1);
        // Simulate: ON frames 2 ms faster for fast-mode, no difference for the others.
        int guard=0, seen_cache_off=0;
        while (switch_ui::autoStage==3 && guard++<20000) {
            const int e=switch_ui::expIndex.load();
            const bool on=e==0 ? fear2_perf_mode()==1 : combat::profile();
            if (e==1 && !on) ++seen_cache_off;
            if (e!=0) assert(fear2_perf_mode()==1);
            switch_ui::experimentFrame(e==0 && on ? 28 : 30,600,false);
        }
        (void)seen_cache_off;
        assert(switch_ui::autoStage==0 && switch_ui::autoDone==switch_ui::autoTotal);
        assert(fear2_experiment_bits==FEAR2_EXP_DEFAULT && switch_ui::cpuChoice()==1);
        assert(combat::native()==nativeBefore && combat::profile()==detailBefore);   // user settings restored
        assert(switch_ui::notice==switch_ui::AutoDone && switch_ui::physicsRate==0);
        switch_ui::notice=switch_ui::None;
        // Stop mid-run restores FAST and the default switches.
        switch_ui::startAutoTest();
        for (int i=0;i<switch_ui::autoBaseline;++i) switch_ui::autoTestWindow(false);
        switch_ui::experimentFrame(20,500,false); assert(fear2_perf_mode()==0);
        switch_ui::stopAutoTest();
        assert(switch_ui::autoStage==0 && switch_ui::cpuChoice()==1 && fear2_experiment_bits==FEAR2_EXP_DEFAULT);
    }
    puts("PASS: startup, menu stick, repeat, continue, auto gameplay, Minus, settings, FPS and manual dump");
    for (auto [mask,id] : std::map<unsigned,unsigned>{
        {HidNpadButton_B,32},{HidNpadButton_A,1001},{HidNpadButton_X,17},
        {HidNpadButton_StickL,18},{HidNpadButton_StickR,'C'},{HidNpadButton_L,1002},
        {HidNpadButton_R,'G'},{HidNpadButton_ZR,1000},{HidNpadButton_ZL,16},
        {HidNpadButton_Up,'F'},{HidNpadButton_Down,'Z'},{HidNpadButton_Left,'X'},
        {HidNpadButton_Right,1005}}) {
        pump(mask); frame(); expect(id,true); assert(!mouse && !wheel && (id>255 || !keys[id]));
        if (mask==HidNpadButton_ZR) {
            assert(std::abs(shot(2)-correction)<.00001);
            assert(std::abs(shot(-2)+correction)<.00001);
            switch_ui::aim=0; assert(shot(2)==0);
            switch_ui::aim=95; assert(shot(8)>0.12f);
            switch_ui::aim=percent;
            if (percent>=95) assert(shot(8)>0.12f);
            assert(shot(0)==0 && shot(11)==0 && shot(2,false)==0);
            assert(shot(2,true,true)==0 && shot(2,true,false,0)==0);
        } else assert(shot(2)==0);
        frame(); assert(changes.empty()); pump(0); frame(); expect(id,false);
        assert(shot(2)==0);
    }
    pump(HidNpadButton_ZR); pump(0); frame();
    assert(std::abs(shot(2)-correction)<.00001);
    frame(); assert(shot(2)==0);
    std::printf("PASS: native shot assist at %d%%\n",percent);
    pump(HidNpadButton_Y); pump(0); pump(0); frame(); expect('R',true); frame(); expect('R',false);
    pump(HidNpadButton_Y); pump(HidNpadButton_Y,320); frame(); expect('E',true);
    pump(0); frame(); expect('E',false);
    pump(HidNpadButton_Minus); pump(0); frame(); expect(9,true);
    pump(0,160); frame(); expect(9,false);
    for (unsigned id : {'S','A','D'}) {
        sticks[0] = {id=='A' ? -28000 : id=='D' ? 28000 : 0, id=='S' ? -28000 : 0};
        pump(0); frame(); expect(id,true);
        sticks[0]={}; pump(0); frame(); expect(id,false);
    }
    sticks[0].y=28000; sticks[1].x=31000; pump(0); frame(); expect('W',true);
    assert(motion>0 && !keys['W']);
    // A simulated visible torso 2 degrees to the right of the +Z camera.
    constexpr unsigned mgr=0x59000;
    wr32(mgr+0x60,0x90005); wrf32(mgr+28,1);
    constexpr unsigned player=mgr-0x934, entry=0x5B000, camera=0x5C000;
    wr32(player+0xfc,camera);
    dispatch[0x103AC580]=f_103AC580;
    auto link=[&](unsigned ret) {
        X86 temp=cpu; temp.ecx=player;
        push32(&temp,123); push32(&temp,entry); push32(&temp,ret);
        test_register(&temp);
        assert(temp.esp==cpu.esp && temp.ecx==player);
    };
    link(0x111); assert(!rd32(mgr+0xbc));
    link(0x1033671A); link(0x1033671A);
    assert(rd32(mgr+0xbc)==1); // can enable from zero without reloading
    if (percent) assert(rd32(mgr+0xb4)==entry && rd32(entry+12)==123 && rd32(entry+16)==mgr);
    static unsigned turns=0, rays=0;
    static bool visible=true;
    dispatch[0x103AC6E0]=[](X86* c){
        assert(c->ecx==mgr && rd32(c->esp+4)==entry);
        ++rays; c->eax=visible; c->esp+=8;
    };
    wrf64(0x4c9e00,.99); wrf64(0x4c9df8,-.99);
    wrf64(0x4c1b30,-.999); wrf64(0x4c1b18,1.); wrf64(0x4c1b28,.5);
    wrf32(camera+0x150,1); wrf32(camera+0x234,1);
    dispatch[0x10336A00]=f_10336A00;
    dispatch[0x103E0D10]=[](X86* c){
        assert(c->ecx==camera && rd32(c->esp+8)==1 && rd32(c->esp+12)==1 && !rd32(c->esp+16));
        const float duration=rdf32(c->esp+20);
        assert(duration>0 && duration<.2f);
        ++turns;
        f_103E0D10(c);
        assert(rd8(camera+0x184)==1 && std::abs(rdf64(camera+0x190)-duration)<.00001);
        const float angle=std::atan2(3.49f-rdf32(mgr+4),100.f);
        assert(std::abs(2*rdf32(camera+0x178)*rdf32(camera+0x180)-std::sin(angle))<.0001f);
        wr8(camera+0x184,0); // simulate timer expiry
    };
    wr32(0x105041E0,0x57000);
    dispatch[0x103AD580]=[](X86* c){ assert(c->ecx==mgr); wr32(mgr+0xc0,visible ? entry : 0); c->eax=visible ? 123 : 0; c->esp+=8; };
    dispatch[0x58000]=[](X86* c){ wr32(rd32(c->esp+12),3); c->eax=0; c->esp+=16; };
    dispatch[0x58004]=[](X86* c){
        assert(rd32(c->esp+8)==3);
        auto pos=rd32(c->esp+12);
        wrf32(pos,3.49f); wrf32(pos+4,0); wrf32(pos+8,100); c->eax=0; c->esp+=20;
    };
    sticks[1].x=17500; pump(0); frame();
    const int normal=motion;
    fear2_pad_camera(&cpu,mgr);
    assert(std::abs(shim::controller_look_scale()-std::max(.24,1.-percent*.01))<.001);
    // LOOK SPEED 100% = 0.75: sub-unit motion carries between frames, so allow one unit of rounding.
    pump(0); assert(percent ? motion < normal : std::abs(motion-normal)<=1);
    sticks[1].x=31000; pump(0); assert(motion>=17);  // LOOK SPEED 100% = 0.75 of the former 100% (23 -> 17)
    assert(turns==unsigned(percent!=0));
    fear2_pad_camera(&cpu,mgr); // hard stick breaks the lock
    assert(shim::controller_look_scale()==1);
    if (percent==95) {
        sticks[1]={}; wrf32(mgr+4,-25); pump(HidNpadButton_ZL);
        fear2_pad_camera(&cpu,mgr); assert(turns==2);
        pump(0); wrf32(mgr+4,-4); fear2_pad_camera(&cpu,mgr);
        assert(turns==3 && rays==1);
        wr8(camera+0x184,1); fear2_pad_camera(&cpu,mgr); assert(turns==3);
        wr8(camera+0x184,0); visible=false; fear2_pad_camera(&cpu,mgr);
        assert(turns==3 && shim::controller_look_scale()==1);
        visible=true;
        wr32(camera+0x2b0,5); pump(HidNpadButton_ZL); fear2_pad_camera(&cpu,mgr);
        assert(turns==3 && shim::controller_look_scale()==1);
        wr32(camera+0x2b0,0); pump(0); fear2_pad_camera(&cpu,mgr);
        sticks[1]={22000,22000}; pump(HidNpadButton_ZL); fear2_pad_camera(&cpu,mgr);
        assert(turns==3 && shim::controller_look_scale()==1);
        sticks[1]={}; pump(0);
        puts("PASS: hostile registration, zoom snap, idle tracking, busy camera and visibility loss");
    }
    if (percent==60) {
        sticks[1].x=17500; pump(0);
        auto refresh=[&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(55));
            fear2_pad_camera(&cpu,mgr);
        };
        wrf32(mgr+4,25); // target now outside the hip cone
        refresh(); assert(shim::controller_look_scale()==1);
        wrf32(mgr+4,0);
        refresh(); assert(shim::controller_look_scale()<.5f);
        visible=false;
        refresh(); assert(shim::controller_look_scale()==1);
        puts("PASS: slowdown releases outside cone and on lost target");
    }
    X86 unlink=cpu;
    push32(&unlink,entry); push32(&unlink,0); f_103ABE40(&unlink);
    assert(!rd32(mgr+0xbc) && !rd32(mgr+0xb4) && !rd32(mgr+0xc0));
    connected=false; pump(0); frame(); expect('W',false);
    assert(shim::controller_look_scale()==1);
    connected=true; sticks[0]={}; pump(HidNpadButton_Plus); assert(!keys[27]); pump(0); assert(keys[27]);
    pump(0); wr32(set,record+6*32); wr32(set+24,1); frame(); frame();
    sticks[0]={-25000,0}; pump(0); assert(keys[37] && !keys['A']);
    pump(HidNpadButton_A); assert(keys[27] && !mouse);
    pump(0); sticks[0]={}; pump(0); assert(!keys[37] && !keys[27]);
    wr32(set,record);
    pump(0); wr32(set+24,1); frame(); frame(); pump(HidNpadButton_B|HidNpadButton_ZR);
    assert(keys[32] && mouse==1); frame(); assert(changes.empty());
    puts("PASS: lifted CLTInput callbacks, active/previous states, pad, aim and fallback");
}
