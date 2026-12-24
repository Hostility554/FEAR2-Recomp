// Native gamepad for FEAR 2's engine input.
//
// The PC FEAR2.exe still contains the console's gamepad support: its input
// manager (CLTInput, device manager at this+4) holds six device pointers -
// [0] keyboard, [1] mouse, [2..5] gamepads - and polls/resets every non-null
// one each frame. On PC the gamepad slots are simply left empty. We hook
// CLTInput's init (vtable slot 10, 0x0046B414) and put a device object of our
// own into slot [2], fed from the Switch controller.
//
// Device interface (thiscall, same as the engine's keyboard/mouse devices):
//   +0x00 destructor(flags)        +0x04 changed(id) -> bool
//   +0x08 poll()                   +0x0C value(id) -> float (x87)
//   +0x10 previous(id) -> float    +0x14/+0x18/+0x1C range helpers (1, 0, 1)
//   +0x20 connected() -> bool      +0x24 (unused, 1 arg)   +0x28 reset()
// Gamepad input ids are 2000..2021, in XInput order:
//   2000-2013 buttons (DPad U/D/L/R, Start, Back, LS, RS, LB, RB, A, B, X, Y)
//   2014 right trigger, 2015 left trigger, 2016/2017 left stick X/Y,
//   2018/2019 right stick X/Y (sticks -1..1, Y up).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include <algorithm>

#include "../shim.h"
#include "engine_gamepad.h"
#include "switch_settings.h"

namespace {

constexpr uint32_t kCltInputInit = 0x0046B414;  // CLTInput vtable slot 10
constexpr uint32_t kFirstId = 2000, kIds = 22;
constexpr uint16_t kButtonMasks[14] = {0x0001, 0x0002, 0x0004, 0x0008, 0x0010, 0x0020, 0x0040,
                                       0x0080, 0x0100, 0x0200, 0x1000, 0x2000, 0x4000, 0x8000};

std::mutex g_mu;
shim::EnginePadState g_input;      // latest controller state from the platform layer
float g_cur[kIds] = {}, g_prev[kIds] = {};
bool g_connected = false;
recomp_fn g_original_init = nullptr;
uint32_t g_device = 0;
std::atomic<int> g_reads{0};

// CLTInput::Update (46BCA4) checks every enabled binding through 46CC3A.
// Its PC implementation explicitly returns false for slots 2..5. Bind our
// pad alongside the live PC controls at their changed/value/previous methods
// so the engine still handles action callbacks, transforms and profile edits.
// No guest binding records are edited. Bits 0..15 follow the device indices,
// 16..19 split LX/LY into directions, 20/21 split Use and Reload.
constexpr uint32_t bit(unsigned n) { return 1u << n; }
constexpr uint32_t route(uint32_t id) {
    switch (id) {
        case 'F': return bit(0);
        case 'Z': return bit(1);
        case 'X': return bit(2);
        case 1005: return bit(3);  // wheel up
        case 9: return bit(5);     // Tab (PDA). Escape stays a window event.
        case 18: return bit(6);
        case 'C': return bit(7);
        case 1002: return bit(8);  // middle mouse
        case 'G': return bit(9);
        case 32: return bit(10);
        case 1001: return bit(11);
        case 17: return bit(13);
        case 1000: return bit(14);
        case 16: return bit(15);
        case 'A': return bit(16);
        case 'D': return bit(17);
        case 'W': return bit(18);
        case 'S': return bit(19);
        case 'E': return bit(20);
        case 'R': return bit(21);
        default: return 0;
    }
}
std::atomic<uint32_t> g_seen{0};
uint32_t g_routes = 0, g_sample_routes = 0, g_pending = 0, g_held = 0;
uint32_t g_down = 0, g_before = 0, g_reported = 0;
// Buttons held when the engine reset the input devices (e.g. on a render mode
// change). They stay invisible until released, so a held A cannot re-fire as
// a new press - this is what instantly answered (and reverted) the display
// options' confirmation dialog after Apply.
uint32_t g_latched = 0;

// GameClient 1042C8C0 reads three float CVars while building a shot.
// Scope the override to these return addresses, leaving the global values,
// separate grenade reads and all camera/input transforms alone.
constexpr uint32_t kReadFloat = 0x004489A6u;
constexpr uint32_t kShotAngle = 0x1042CD3Eu, kShotMax = 0x1042CD63u, kShotMin = 0x1042CD88u;
recomp_fn g_original_float = nullptr;
float shot_strength() { return switch_ui::aim.load()*.01f; }
using AimClock = std::chrono::steady_clock;
AimClock::time_point g_slow_until{};
float g_look_scale = 1.f;
bool aim_installed = false;

void shot_float_hook(X86* c) {
    const uint32_t caller = rd32(c->esp);
    g_original_float(c);
    if (caller != kShotAngle && caller != kShotMax && caller != kShotMin) return;
    {
        // Same poll as CLTInput, including taps buffered between game frames.
        std::lock_guard lk(g_mu);
        if (!g_connected || (!(g_down & bit(14)) && g_cur[14] <= .5f)) return;
    }
    const float strength=shot_strength();
    // A live 0% setting keeps the target list ready for re-enabling.
    // Suppress the native cone too, even if a profile supplies its own values.
    if (!strength) { ST(0)=0; return; }
    // The engine picks a random fraction between min and max. Use equal
    // endpoints and widen positive cones for high-assist profiles.
    if (caller != kShotAngle) ST(0) = strength;
    else if (ST(0) > 0) ST(0) = 3.5 + 6.0 * strength;
    static std::atomic<bool> reported{false};
    if (caller == kShotMin && !reported.exchange(true))
        rt::log("gamepad: ZR shot reached native aim assist settings");
}

void install_aim_assist() {
#if !defined(__SWITCH2__)
    switch_ui::load();
#endif
    if (!rt::lookup(kReadFloat)) return;
    // Install even at 0% so the live slider can enable assist mid-level.
    g_original_float = rt::override_function(kReadFloat, shot_float_hook);
    aim_installed = g_original_float != nullptr;
    rt::log("gamepad: ZR aim assist %d%%, cone %.1f degrees, snap tracking %s",
            switch_ui::aim.load(), 3.5 + 6.0 * shot_strength(), switch_ui::tracking ? "on" : "off");
}

enum Method { Changed, Value, Previous };
recomp_fn g_original[2][3]{};
template<int Device, Method M>
void bound_input(X86* c) {
    const uint32_t id = rd32(c->esp + 4);
    const uint32_t mask = route(id);
    // Count only real binding checks, not device enumeration or key capture.
    if (M == Changed && mask && rd32(c->esp) == 0x0046CC78u)
        g_seen.fetch_or(mask, std::memory_order_relaxed);
    g_original[Device][M](c);
    if (!mask) return;
    uint32_t down, before;
    bool report = false;
    double strength = 1;
    {
        std::lock_guard lk(g_mu);
        down = g_down & mask;
        before = g_before & mask;
        // Multiple binding sets can check the same key in a frame. Report
        // each transition once, but keep it readable by every consumer.
        if constexpr (M == Changed) {
            report = down != before && !(g_reported & mask);
            if (report) g_reported |= mask;
        }
        // Keep direction callbacks edge-triggered, but expose the rescaled
        // magnitude to actions which ask for a float instead of a boolean.
        if constexpr (M != Changed) {
            const float* axes = M == Value ? g_cur : g_prev;
            if (id == 'A' || id == 'D') strength = std::abs(axes[16]);
            if (id == 'W' || id == 'S') strength = std::abs(axes[17]);
        }
    }
    if constexpr (M == Changed) {
        if (down != before) c->eax |= 1u;
        if (report) {
            static std::atomic<unsigned> logged{0};
            if (logged++ < 32) rt::log("gamepad: binding %u %s", id, down ? "down" : "up");
        }
    } else if (M == Value ? down : before) {
        // Preserve the original thiscall stack cleanup and x87 return depth.
        fpush(c, std::max(strength, fpop(c)));
    }
}

bool install_bindings() {
    constexpr uint32_t addr[2][3] = {{0x46C754, 0x46C701, 0x46C71E}, {0x46C97C, 0x46C7BA, 0x46C8A9}};
    const recomp_fn hooks[2][3] = {
        {bound_input<0, Changed>, bound_input<0, Value>, bound_input<0, Previous>},
        {bound_input<1, Changed>, bound_input<1, Value>, bound_input<1, Previous>}};
    for (auto& device : addr)
        for (auto fn : device) if (!rt::lookup(fn)) return false;
    for (int d = 0; d < 2; ++d)
        for (int m = 0; m < 3; ++m)
            g_original[d][m] = rt::override_function(addr[d][m], hooks[d][m]);
    return true;
}

float clamp1(float v) { return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v); }

// Radial deadzone with rescale, so small stick drift reads as exactly zero.
void deadzone(float& x, float& y) {
    constexpr float dz = 0.18f;
    const float m = std::sqrt(x * x + y * y);
    if (m <= dz) { x = y = 0; return; }
    const float s = std::min(1.0f, (m - dz) / (1.0f - dz)) / m;
    x = clamp1(x * s);
    y = clamp1(y * s);
}

uint32_t id_index(uint32_t id) { return id - kFirstId; }

// ---- device methods (thiscall: ecx = this; callee pops arguments) ----
void dev_destroy(X86* c) {  // (flags): the device lives for the whole run
    c->eax = c->ecx;
    c->esp += 8;
}
void dev_changed(X86* c) {  // (id) -> current != previous
    const uint32_t i = id_index(rd32(c->esp + 4));
    std::lock_guard lk(g_mu);
    c->eax = i < kIds && g_cur[i] != g_prev[i] ? 1u : 0u;
    c->esp += 8;
}
void dev_poll(X86* c) {
    {
        std::lock_guard lk(g_mu);
        std::memcpy(g_prev, g_cur, sizeof g_cur);
        std::memset(g_cur, 0, sizeof g_cur);
        g_before = g_down;
        g_reported = 0;
        g_down = 0;
        g_connected = g_input.connected;
        if (g_connected) {
            for (uint32_t b = 0; b < 14; ++b) g_cur[b] = (g_input.buttons & kButtonMasks[b]) ? 1.0f : 0.0f;
            g_cur[14] = g_input.rt;
            g_cur[15] = g_input.lt;
            float lx = g_input.lx, ly = g_input.ly, rx = g_input.rx, ry = g_input.ry;
            deadzone(lx, ly);
            deadzone(rx, ry);
            g_cur[16] = lx; g_cur[17] = ly;
            g_cur[18] = rx; g_cur[19] = ry;
            g_down = g_pending | g_held;
            g_latched &= g_held;
            g_down &= ~g_latched;
            const float directions[] = {-lx, lx, ly, -ly};
            for (unsigned i = 0; i < 4; ++i) {
                const uint32_t mask = bit(16 + i);
                if ((g_sample_routes & mask) && directions[i] > ((g_before & mask) ? .15f : .35f))
                    g_down |= mask;
            }
        }
        g_pending = 0;
        const uint32_t seen = g_seen.exchange(0, std::memory_order_relaxed);
        if (seen != g_routes) {
            static unsigned logged = 0;
            if (logged++ < 16) rt::log("gamepad: active PC bindings mask=%08X", seen);
            g_routes = seen;
        }
    }
    c->esp += 4;
}
void dev_value(X86* c) {  // (id) -> float
    const uint32_t id = rd32(c->esp + 4), i = id_index(id);
    float v;
    {
        std::lock_guard lk(g_mu);
        v = i < kIds ? g_cur[i] : 0.0f;
    }
    if (v != 0.0f) {
        static std::atomic<int> logged{0};
        if (logged++ < 24) rt::log("gamepad: game read input %u = %.3f", id, v);
    }
    if (g_reads++ == 0) rt::log("gamepad: the game is reading the engine gamepad (first id %u)", id);
    fpush(c, v);
    c->esp += 8;
}
void dev_previous(X86* c) {  // (id) -> float
    const uint32_t i = id_index(rd32(c->esp + 4));
    float v;
    {
        std::lock_guard lk(g_mu);
        v = i < kIds ? g_prev[i] : 0.0f;
    }
    fpush(c, v);
    c->esp += 8;
}
void dev_one(X86* c) { fpush(c, 1.0); c->esp += 8; }
void dev_zero(X86* c) { fpush(c, 0.0); c->esp += 8; }
void dev_connected(X86* c) {
    std::lock_guard lk(g_mu);
    c->eax = g_connected ? 1u : 0u;
    c->esp += 4;
}
void dev_unused(X86* c) { c->esp += 8; }
void dev_reset(X86* c) {
    {
        std::lock_guard lk(g_mu);
        std::memset(g_cur, 0, sizeof g_cur);
        std::memset(g_prev, 0, sizeof g_prev);
        // Keep the physical held state (so the next sample does not see a new
        // press) and latch what is held until it is released.
        g_latched = g_held | g_down;
        g_down = g_before = g_pending = 0;
    }
    c->esp += 4;
}

uint32_t make_device() {
    static const recomp_fn methods[11] = {dev_destroy, dev_changed, dev_poll,  dev_value,     dev_previous, dev_one,
                                          dev_zero,    dev_one,     dev_connected, dev_unused, dev_reset};
    const uint32_t vtable = rt::heap_alloc(sizeof(methods) / sizeof(methods[0]) * 4, true);
    for (uint32_t i = 0; i < 11; ++i) wr32(vtable + 4 * i, rt::alloc_thunk(methods[i]));
    const uint32_t device = rt::heap_alloc(16, true);
    wr32(device + 0, vtable);
    wr32(device + 4, 0);  // pad index
    return device;
}

// CLTInput init: run the engine's own (creates keyboard + mouse), then fill
// the first gamepad slot.
void cltinput_init_hook(X86* c) {
    const uint32_t manager = c->ecx + 4;
    g_original_init(c);
    if (!g_device) g_device = make_device();
    if (rd32(manager + 8) == 0) {
        wr32(manager + 8, g_device);
        rt::log("gamepad: engine gamepad device %08X attached to device slot 2 (manager %08X)", g_device, manager);
    } else {
        rt::log("gamepad: device slot 2 already in use (%08X); not attached", rd32(manager + 8));
    }
}

}  // namespace

namespace shim {
// Called by the platform layer each input update (controller in Xbox layout).
float controller_look_scale() {
    std::lock_guard lk(g_mu);
    return g_input.connected && AimClock::now() < g_slow_until ? g_look_scale : 1.f;
}
bool EnginePadRoutes::handles(uint32_t id) const { return (mask & route(id)) != 0; }
bool engine_pad_gameplay() {
    std::lock_guard lk(g_mu);
    // Start/continue also poll Space and sometimes Fire. Movement or
    // use/reload distinguishes a playable scene from those UI bindings.
    // 2026-12-24: melee (right mouse, 1001) too - grab/struggle prompts lock movement and poll only melee; treating
    // them as a menu made A send Esc (pause) instead of the right click. Menus never poll the right mouse button.
    // Any gameplay-only action counts (locked-control scenes may poll just one of them). Space (32) and Fire (1000)
    // are excluded because the start/continue screens poll them; Tab (9) and wheel (1005) can be UI too.
    constexpr auto actions = route('W') | route('A') | route('S') | route('D') |
                             route('E') | route('R') | route(1001) | route(1002) | route(16) | route(17) |
                             route(18) | route('C') | route('F') | route('Z') | route('X') | route('G');
    return (g_routes & actions) != 0;
}
EnginePadRoutes set_engine_pad_state(const EnginePadState& s) {
    std::lock_guard lk(g_mu);
    g_input = s;
    g_sample_routes = g_routes;
    if (!s.connected) {
        g_pending = g_held = g_latched = 0;
        g_slow_until = {};
        return {};
    }
    uint32_t held = 0;
    for (unsigned b = 0; b < 14; ++b)
        if (s.buttons & kButtonMasks[b]) held |= bit(b);
    if (s.rt > .5f) held |= bit(14);
    if (s.lt > .5f) held |= bit(15);
    if (s.use) held |= bit(20);
    if (s.reload) held |= bit(21);
    held &= g_routes;
    // The platform can observe an entire tap between two slow game frames.
    g_pending |= held & ~g_held;
    g_held = held;
    return {g_routes};
}
namespace {
// IntersectSegment(IntersectQuery& q, IntersectInfo* info) -> bool, thiscall, 2 args.
// The query starts with From (vec3) and To (vec3).
struct IsectSite { uint32_t ret = 0, calls = 0, hits = 0; };
struct IsectStats {
    std::mutex mu;
    IsectSite sites[24];
    uint32_t calls = 0, hits = 0, logged = 0, vec_logged = 0;
    uint64_t last_ms = 0;
};
IsectStats g_isect[2];  // 0 = server, 1 = client
recomp_fn g_isect_orig[2] = {};
const char* const kIsectName[2] = {"server", "client"};

uint64_t now_ms() {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void isect_count(int which, X86* c) {
    const uint32_t ret = rd32(c->esp), q = rd32(c->esp + 4);
    float v[6] = {};
    for (int i = 0; i < 6 && rt::guest_span_backed(q, 24); ++i) {
        const uint32_t bits = rd32(q + 4 * i);
        std::memcpy(&v[i], &bits, 4);
    }
    g_isect_orig[which](c);
    const bool hit = (c->eax & 0xFF) != 0;
    IsectStats& s = g_isect[which];
    std::lock_guard lk(s.mu);
    ++s.calls;
    s.hits += hit;
    for (IsectSite& site : s.sites) {
        if (site.ret == ret || site.ret == 0) {
            site.ret = ret;
            ++site.calls;
            site.hits += hit;
            break;
        }
    }
    // Server bullet traces come from CProjectile::DoVector (0x1074ED40..0x1074F460).
    const bool vector = (ret >= 0x1074ED40u && ret < 0x1074F460u) || (ret >= 0x10498BF0u && ret < 0x10499400u);
    if ((vector && s.vec_logged < 400) || (!vector && s.logged < 8)) {
        ++(vector ? s.vec_logged : s.logged);
        rt::log("isect %s%s: ret=%08X from (%.1f %.1f %.1f) to (%.1f %.1f %.1f) = %d", kIsectName[which],
                vector ? " VECTOR" : "", ret, v[0], v[1], v[2], v[3], v[4], v[5], hit ? 1 : 0);
    }
    const uint64_t t = now_ms();
    if (t - s.last_ms >= 10000) {
        s.last_ms = t;
        char buf[600];
        int n = 0;
        for (const IsectSite& site : s.sites)
            if (site.ret && n < int(sizeof(buf)) - 40)
                n += std::snprintf(buf + n, sizeof(buf) - n, " %08X:%u/%u", site.ret, site.hits, site.calls);
        rt::log("isect %s: %u calls %u hits; sites(hits/calls)%s", kIsectName[which], s.calls, s.hits, n ? buf : "");
    }
}
void isect_server(X86* c) { isect_count(0, c); }
void isect_client(X86* c) { isect_count(1, c); }
}  // namespace

void install_intersect_counters() {
    static bool done = false;
    if (done) return;
    done = true;
    // ILTServer vtable 0x675670 +0x94 and ILTClient vtable 0x66F258 +0x94.
    if (rt::lookup(0x00448FB4u)) g_isect_orig[0] = rt::override_function(0x00448FB4u, isect_server);
    if (rt::lookup(0x00406FBEu)) g_isect_orig[1] = rt::override_function(0x00406FBEu, isect_client);
    rt::log("isect: counters %s/%s", g_isect_orig[0] ? "server" : "-", g_isect_orig[1] ? "client" : "-");
}

namespace {
// CLTInput vtable 0x677FA0 slot at 0x678004: GetControlName(id, wchar_t* buf, uint32 len) -> bool,
// thiscall, ret 0x0C. The PC version only names keyboard ids (GetKeyNameTextW).
// Name the controls the Switch controller drives with their Switch buttons, so
// prompts read "Press Y" instead of "Press E". Other ids keep the PC name.
constexpr uint32_t kGetControlName = 0x0046B4B3;
recomp_fn g_original_name = nullptr;

const char* switch_label(uint32_t id) {
    switch (id) {
        case 1000: return "ZR";
        case 16: return "ZL";
        case 32: return "B";
        case 1001: return "A";
        case 17: return "X";
        case 'E': return "Y (hold)";
        case 'R': return "Y";
        case 'G': return "R";
        case 1002: return "L";
        case 18: return "L Stick";
        case 'C': return "R Stick";
        case 'F': return "D-Pad Up";
        case 'Z': return "D-Pad Down";
        case 'X': return "D-Pad Left";
        case 1005: return "D-Pad Right";
        case 9: return "-";
        case 27: return "+";
        case 'W': return "L Stick Up";
        case 'S': return "L Stick Down";
        case 'A': return "L Stick Left";
        case 'D': return "L Stick Right";
        default: return nullptr;
    }
}

void control_name_hook(X86* c) {
    const uint32_t id = rd32(c->esp + 4), buf = rd32(c->esp + 8), len = rd32(c->esp + 12);
    static std::atomic<int> logged{0};
    if (const char* label = switch_label(id); label && len && rt::guest_span_backed(buf, len * 2)) {
        uint32_t i = 0;
        for (; label[i] && i + 1 < len; ++i) wr16(buf + 2 * i, uint16_t(uint8_t(label[i])));
        wr16(buf + 2 * i, 0);
        c->eax = (c->eax & ~0xFFu) | 1u;
        c->esp += 4 + 12;  // return address + 3 args (thiscall, callee pops)
        if (logged.fetch_add(1) < 24) rt::log("gamepad: control name %u -> %s", id, label);
        return;
    }
    g_original_name(c);
    if (logged.fetch_add(1) < 24) rt::log("gamepad: control name %u kept PC name (al=%u)", id, c->eax & 0xFF);
}
}  // namespace

namespace {
// Diagnostic: ILTRenderer +0x8C SetDepthBiasTableEntry(index, slope, bias), thiscall ret 0x0C.
// Every biased draw in GPU captures used bias -0.5 (decals/blood drawn over
// nearer geometry); log who sets the table and with what raw values.
recomp_fn g_original_bias = nullptr;
void depth_bias_hook(X86* c) {
    const uint32_t ret = rd32(c->esp), index = rd32(c->esp + 4), slope = rd32(c->esp + 8), bias = rd32(c->esp + 12);
    float fs, fb;
    std::memcpy(&fs, &slope, 4);
    std::memcpy(&fb, &bias, 4);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 32)
        rt::log("depthbias: table[%u] slope=%g (%08X) bias=%g (%08X) caller=%08X", index, fs, slope, fb, bias, ret);
    g_original_bias(c);
}
}  // namespace

namespace {
// ILTRenderer +0x90 SetObjectDepthBiasIndex(HOBJECT, index) -> bool, thiscall ret 0x08.
// Effects drawn after a -0.5 (index 1) object keep -0.5: find which objects get index 1.
recomp_fn g_original_bias_index = nullptr;
void depth_bias_index_hook(X86* c) {
    const uint32_t ret = rd32(c->esp), obj = rd32(c->esp + 4), index = rd32(c->esp + 8);
    static std::atomic<int> logged{0};
    static std::atomic<int> nonzero{0};
    const bool interesting = index != 0 ? nonzero.fetch_add(1) < 400 : logged.fetch_add(1) < 16;
    if (interesting) {
        // ClientFX (10A05331): esi is still the effect instance; [esi+0x14] its property block.
        // Log the property flags and any string the first fields point at (effect/key name).
        char extra[200] = "";
        if (ret == 0x10A05331u && rt::guest_span_backed(c->esi + 0x14, 4)) {
            const uint32_t props = rd32(c->esi + 0x14);
            if (rt::guest_span_backed(props, 0x60)) {
                int n = std::snprintf(extra, sizeof extra, " props %08X flags54..5D", props);
                for (uint32_t o = 0x54; o <= 0x5D && n < 150; ++o)
                    n += std::snprintf(extra + n, sizeof extra - n, " %02X", rd8(props + o));
                for (uint32_t o = 0; o < 0x20 && n < 150; o += 4) {
                    const uint32_t p = rd32(props + o);
                    if (!rt::guest_span_backed(p, 24)) continue;
                    char s[24];
                    unsigned k = 0;
                    for (; k < 23; ++k) {
                        const uint8_t ch = rd8(p + k);
                        if (ch < 0x20 || ch > 0x7E) break;
                        s[k] = char(ch);
                    }
                    s[k] = 0;
                    if (k >= 4 && rd8(p + k) == 0) n += std::snprintf(extra + n, sizeof extra - n, " +%X'%s'", o, s);
                }
            }
        }
        rt::log("depthbias: object %08X index %u caller %08X%s", obj, index, ret, extra);
    }
    g_original_bias_index(c);
}
}  // namespace

namespace {
// Display mode diagnostics: the options menu's resolution change reverts on
// Switch without reaching IDirect3DDevice9::Reset. SetRenderMode (00407824,
// reached through ILTClient) saves the current RMode, asks the renderer to
// switch through the pointer at 0x6F75E8 and restores the old mode when that
// returns false. Log the request, the renderer function and both results.
recomp_fn g_set_render_mode = nullptr, g_renderer_switch = nullptr;
uint32_t g_renderer_switch_addr = 0;
void renderer_switch_hook(X86* c) {
    const uint32_t mode = rd32(c->esp + 4);
    rt::log("display: renderer switch %08X request %ux%u bpp %u windowed-byte %u", g_renderer_switch_addr,
            rd32(mode + 0x84), rd32(mode + 0x88), rd32(mode + 0x8C), unsigned(rd8(mode)));
    g_renderer_switch(c);
    rt::log("display: renderer switch result al=%u", unsigned(c->eax & 0xFF));
}
void set_render_mode_hook(X86* c) {
    const uint32_t mode = rd32(c->esp + 4);
    const uint32_t target = rd32(0x6F75E8u);
    rt::log("display: SetRenderMode %ux%u bpp %u caller %08X renderer-switch %08X", rd32(mode + 0x84), rd32(mode + 0x88),
            rd32(mode + 0x8C), rd32(c->esp), target);
    if (target && !g_renderer_switch && rt::lookup(target)) {
        g_renderer_switch_addr = target;
        g_renderer_switch = rt::override_function(target, renderer_switch_hook);
    }
    g_set_render_mode(c);
    rt::log("display: SetRenderMode result %u (0 ok, 0x30 restored old mode, 0x48 kept same mode)", c->eax);
}
}  // namespace

void install_display_trace() {
    static bool done = false;
    if (done || !rt::lookup(0x00407824u)) return;
    done = true;
    g_set_render_mode = rt::override_function(0x00407824u, set_render_mode_hook);
    rt::log("display: SetRenderMode trace %s", g_set_render_mode ? "installed" : "unavailable");
}

void install_depth_bias_trace() {
    static bool done = false;
    if (done) return;
    done = true;
    if (rt::lookup(0x0060B6ADu)) g_original_bias = rt::override_function(0x0060B6ADu, depth_bias_hook);
    if (rt::lookup(0x0060B048u)) g_original_bias_index = rt::override_function(0x0060B048u, depth_bias_index_hook);
    rt::log("depthbias: trace %s / index %s", g_original_bias ? "installed" : "unavailable",
            g_original_bias_index ? "installed" : "unavailable");
}

// Called once after the modules are loaded and linked.
void install_engine_gamepad() {
    if (std::getenv("FEAR2_TRACE_BIAS")) install_depth_bias_trace();
    install_display_trace();
    if (g_original_init) return;
    const char* enabled = std::getenv("FEAR2_NATIVE_PAD");
    if (enabled && !std::strcmp(enabled, "0")) return;
    if (!rt::lookup(kCltInputInit) || !install_bindings()) {
        rt::log("gamepad: binding hooks unavailable, keeping platform controls");
        return;
    }
    rt::log("gamepad: native binding bridge v1 installed");
    g_original_init = rt::override_function(kCltInputInit, cltinput_init_hook);
    if (g_original_init) install_aim_assist();
    // FEAR2_PC_PROMPTS=1 keeps the PC key names in prompts and menus.
    if (!std::getenv("FEAR2_PC_PROMPTS") && rt::lookup(kGetControlName)) {
        g_original_name = rt::override_function(kGetControlName, control_name_hook);
        rt::log("gamepad: Switch button names in prompts %s", g_original_name ? "on" : "unavailable");
    }
    rt::log(g_original_init ? "gamepad: CLTInput init hooked" : "gamepad: CLTInput init not found; no native gamepad");
}
}  // namespace shim

// Character update 10336680 supplies a dedicated, engine-owned node per
// local player after checking faction. Use the same list/ref operations as
// 103B93D0 but the aim manager, not the general character list at +A30.
// The character already unlinks these nodes on death, reclassification and unload.
extern "C" void fear2_pad_register(X86* c) {
    if (!aim_installed || !rt::guest_span_backed(c->ecx,0xA30)) return;
    const uint32_t m = c->ecx + 0x934, node = rd32(c->esp+4), obj = rd32(c->esp+8);
    if (!obj || !rt::guest_span_backed(node,32) || rd32(m+0x60)!=0x90005u) return;
    X86 local = *c;
    local.ecx = m;
    rt::invoke(&local,0x103AC580u,{node,obj,0},true);
    static bool reported = false;
    if (!reported && rd32(node+0x10)==m) {
        reported = true;
        rt::log("gamepad: hostile registered in native aim list, count=%u",rd32(m+0xbc));
    }
}

namespace {
// Run only on the guest thread. Retain a handle, never a guest pointer.
// For follow-up frames check the live node and re-run the native visibility
// ray before tracking. A fresh selection already includes that test.
uint32_t track_enemy(X86* c, uint32_t m, uint32_t previous, bool zoom, bool pressed, bool fire) {
    if (m < 0x934 || !rt::guest_span_backed(m-0x934,0xA30)) return 0;
    const uint32_t camera = rd32(m-0x934+0xfc);
    if (!rt::guest_span_backed(camera,0x2b4)) return 0;
    static unsigned zooms = 0;
    if (pressed && (++zooms<=3 || zooms%16==0))
        rt::log("gamepad: ZL snap check flags=%08X candidates=%u camera mode=%u",
                rd32(m+0x60),rd32(m+0xbc),rd32(camera+0x2b0));
    // Match the first-person camera gate at 103BF4F9.
    if (rd32(camera+0x2b0) || rd32(m+0x60)!=0x90005u || !rd32(m+0xbc)) return 0;
    X86 local = *c;
    local.ecx = m;
    const uint32_t current = rd32(m+0xc0);
    uint32_t target = 0;
    if (previous && current && rt::guest_span_backed(current,32) &&
        rd32(current+0x10)==m && rd32(current+12)==previous && !pressed) {
        if (!(rt::invoke(&local,0x103AC6E0u,{current},true)&255)) return 0;
        target = previous;
    } else {
        target = rt::invoke(&local,0x103AD580u,{0},true);
        if (!target || (previous && target!=previous && !zoom && !fire)) return 0;
    }
    const auto model = rd32(0x105041E0u);
    if (!rt::guest_span_backed(model,4)) return 0;
    const auto vt = rd32(model);
    if (!rt::guest_span_backed(vt,0x3c)) return 0;
    const auto node = rd32(vt+0x30), transform = rd32(vt+0x38);
    if (!rt::lookup(node) || !rt::lookup(transform)) return 0;
    if (local.esp<128 || !rt::guest_span_backed(local.esp-128,128)) return 0;
    const auto out = local.esp -= 128;
    wr32(out,0xff);
    local.ecx = model;
    if (rt::invoke(&local,node,{target,0x104D3BC4u,out},true) || rd32(out)==0xff) return 0;
    local.ecx = model;
    if (rt::invoke(&local,transform,{target,rd32(out),out+4,1},true)) return 0;
    const float dx=rdf32(out+4)-rdf32(m+4), dy=rdf32(out+8)-rdf32(m+8), dz=rdf32(out+12)-rdf32(m+12);
    const float x=rdf32(m+16), y=rdf32(m+20), z=rdf32(m+24), w=rdf32(m+28);
    const float dist2=dx*dx+dy*dy+dz*dz;
    if (!(dist2 > 0 && std::abs(x*x+y*y+z*z+w*w-1.f)<.01f)) return 0;
    // Camera quaternion rotates +Z into the world. Acquire wide on ZL,
    // narrower at the hip, with hysteresis for an already acquired enemy.
    const float inv = 1.f/std::sqrt(dist2);
    const float dot=(2*(x*z+w*y)*dx + 2*(y*z-w*x)*dy + (1-2*(x*x+y*y))*dz)*inv;
    const float degrees = pressed ? 20.f : target==previous ? (zoom ? 22.f : 11.f)
                                 : zoom ? 14.f : fire ? 10.f : 7.f;
    if (!(dot >= std::cos(degrees * (.5f+.5f*shot_strength()) * .017453293f))) return 0;
    // Don't overwrite scripted moves or restart a running interpolation.
    // Skip sub-quarter-degree errors and degenerate vertical directions.
    if (rd8(camera+0x184) || dot>.9999905f || std::abs(dy*inv)>.9999f) return target;

    // Same world-space look quaternion and timed camera turn as 103BF490.
    const uint32_t dir=out+64, up=out+76, rot=out+88;
    wrf32(dir,dx*inv); wrf32(dir+4,dy*inv); wrf32(dir+8,dz*inv);
    wrf32(up,0); wrf32(up+4,1); wrf32(up+8,0);
    local.ecx = rot;
    rt::invoke(&local,0x10336A00u,{dir,up},true);
    float norm=0;
    for (unsigned i=0;i<16;i+=4) norm+=rdf32(rot+i)*rdf32(rot+i);
    if (!(std::abs(norm-1.f)<.02f)) return 0;
    const bool following = target==previous && !pressed;
    wrf32(out+104,(following ? .032f : .055f) + (1.f-shot_strength())*.15f);
    local.ecx = camera;
    rt::invoke(&local,0x103E0D10u,{rot,1,1,0,rd32(out+104)},true);
    static bool logged[2]{};
    if (!logged[following]) {
        logged[following] = true;
        rt::log("gamepad: camera %s target=%08X zoom=%u",following ? "tracking" : "snap",target,unsigned(zoom));
    }
    return target;
}
} // namespace

extern "C" void fear2_pad_camera(X86* c, uint32_t manager) {
    if (!aim_installed) return;
    const auto now = AimClock::now();
    static thread_local AimClock::time_point next{};
    static thread_local uint32_t previous=0, owner=0;
    static thread_local bool was_zoom=false;
    if (owner!=manager) { owner=manager; previous=0; was_zoom=false; next={}; }
    bool zoom, fire, pressed;
    {
        std::lock_guard lk(g_mu);
        const float stick2 = g_input.rx*g_input.rx + g_input.ry*g_input.ry;
        zoom = g_input.lt>.5f;
        fire = g_input.rt>.5f;
        pressed = zoom && !was_zoom;
        was_zoom = zoom;
        if (!switch_ui::tracking || !switch_ui::aim || switch_ui::consuming ||
            !g_connected || !g_input.connected || !(g_routes & 0x3f0000u) || stick2>.90f*.90f ||
            (!previous && !zoom && !fire && stick2<.16f*.16f)) {
            g_slow_until = {};
            previous=0;
            next={};
            return;
        }
    }
    if (!pressed && !previous && now<next) return;
    next = now + std::chrono::milliseconds(30);
    previous = track_enemy(c,manager,previous,zoom,pressed,fire);
    std::lock_guard lk(g_mu);
    g_look_scale = previous ? std::max(.24f,1.f-shot_strength()) : 1.f;
    g_slow_until = now + std::chrono::milliseconds(85);
}

extern "C" void fear2_pad_shot_event(unsigned blend, uint32_t value) {
    if (!shot_strength()) return;
    static unsigned shots = 0, targets = 0, blends = 0;
    if (blend) {
        ++blends;
        if (blends == 1) rt::log("gamepad: native shot correction applied %u%%", value);
    } else {
        ++shots;
        if (value && ++targets == 1) rt::log("gamepad: native shot target found");
        if (shots == 1 || shots % 32 == 0)
            rt::log("gamepad: native aim checks=%u targets=%u prior corrections=%u", shots,targets,blends);
    }
}
