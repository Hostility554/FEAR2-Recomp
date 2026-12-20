// user32 + gdi32, headless. Windows are records with a wndproc; messages go
// through a per-process queue that the platform layer will feed with input.
// Window creation delivers WM_NCCREATE/WM_CREATE synchronously like Windows.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>

#include "../../platform/platform.h"
#include "../guest_printf.h"
#include "../shim.h"

using namespace shim;

namespace {

constexpr uint32_t WM_CREATE = 0x01, WM_DESTROY = 0x02, WM_SIZE = 0x05, WM_ACTIVATE = 0x06, WM_SETFOCUS = 0x07,
                   WM_QUIT = 0x12, WM_SHOWWINDOW = 0x18, WM_ACTIVATEAPP = 0x1C, WM_NCCREATE = 0x81;

struct WndClass {
    uint32_t wndproc = 0, style = 0, instance = 0;
};
struct Window {
    uint32_t wndproc = 0, style = 0, exstyle = 0, userdata = 0;
    int32_t x = 0, y = 0, w = 1280, h = 720;
    bool visible = false;
    platform::Window host = nullptr;  // SDL window backing this HWND
    std::string class_name;
};
struct Msg {
    uint32_t hwnd, msg, wparam, lparam;
};

std::mutex g_mu;
std::map<std::string, WndClass> g_classes;  // lower-case class name or "#atom"
std::map<uint32_t, Window> g_windows;
std::deque<Msg> g_queue;
bool key_down[256]{}, key_pressed[256]{};
uint8_t controller_dik[256]{};
uint32_t g_next_hwnd = 0x00010010, g_next_atom = 0xC000;
// A fixed pseudo-handle for the one "desktop" the game ever sees, well
// outside g_next_hwnd's real allocation range so it can never collide with
// an actual window. Not in g_windows: there is nothing to look up for it
// (IsWindow(GetDesktopWindow()) being false matches real Windows too).
constexpr uint32_t kDesktopHwnd = 0xFFFF0000;
uint32_t g_focus = 0;
int g_cursor_count = 0;

// The display ("desktop") size. A fullscreen D3D9 game on Windows switches the
// display to its back-buffer mode, so once the device exists this is that mode
// (set by the D3D9 bridge); before that, the platform's output size.
int g_display_w = 0, g_display_h = 0;
void screen_size(int32_t* w, int32_t* h) {
    if (g_display_w > 0 && g_display_h > 0) { *w = g_display_w; *h = g_display_h; return; }
    static int sw = 0, sh = 0;
    if (!sw) platform::display_size(&sw, &sh);
    *w = sw;
    *h = sh;
}

std::string class_key(uint32_t name_or_atom, bool wide) {
    if (name_or_atom < 0x10000) return "#" + std::to_string(name_or_atom);
    std::string s = wide ? from_utf16(name_or_atom) : rt::host_str(name_or_atom);
    for (char& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

uint32_t register_class(uint32_t wc, bool wide) {
    WndClass k;
    k.style = rd32(wc + 4);
    k.wndproc = rd32(wc + 8);
    k.instance = rd32(wc + 20);
    const std::string name = class_key(rd32(wc + 40), wide);
    std::lock_guard lk(g_mu);
    const uint32_t atom = g_next_atom++;
    g_classes[name] = k;
    g_classes["#" + std::to_string(atom)] = k;
    return atom;
}

// RegisterClassA/W (the older, pre-"Ex" API): WNDCLASS has the exact same
// fields as WNDCLASSEX minus the leading cbSize, so every field register_class
// reads sits 4 bytes earlier. Presenting the pointer as if cbSize were there
// reuses its logic verbatim; wc-4 is never itself dereferenced, only used as
// a base for the +4/+8/+20/+40 offsets already in register_class.
uint32_t register_class_plain(uint32_t wc, bool wide) { return register_class(wc - 4, wide); }

uint32_t wndproc_of(uint32_t hwnd) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(hwnd);
    return it == g_windows.end() ? 0 : it->second.wndproc;
}

uint32_t send(X86* c, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    const uint32_t proc = wndproc_of(hwnd);
    if (!proc) return 0;
    return callback(c, proc, {hwnd, msg, wp, lp});
}

uint32_t create_window(X86* c, const Args& a, bool wide) {
    const std::string key = class_key(a[1], wide);
    WndClass k;
    {
        std::lock_guard lk(g_mu);
        auto it = g_classes.find(key);
        if (it == g_classes.end()) {
            rt::log("CreateWindowEx: unknown class %s", key.c_str());
            return 0;
        }
        k = it->second;
    }
    Window w;
    w.class_name = a[1] < 0x10000 ? key : (wide ? from_utf16(a[1]) : std::string(rt::host_str(a[1])));
    w.wndproc = k.wndproc;
    w.exstyle = a[0];
    w.style = a[3];
    w.x = int32_t(a[4]) == int32_t(0x80000000) ? 0 : int32_t(a[4]);
    w.y = int32_t(a[5]) == int32_t(0x80000000) ? 0 : int32_t(a[5]);
    if (int32_t(a[6]) > 0 && int32_t(a[6]) != int32_t(0x80000000)) w.w = int32_t(a[6]);
    if (int32_t(a[7]) > 0 && int32_t(a[7]) != int32_t(0x80000000)) w.h = int32_t(a[7]);
    // Top-level windows get a real host window; child windows are records only.
    if (!(w.style & 0x40000000))  // WS_CHILD
        w.host = platform::create_window(w.w, w.h, "FEAR 2");
    uint32_t hwnd;
    {
        std::lock_guard lk(g_mu);
        hwnd = g_next_hwnd;
        g_next_hwnd += 0x10;
        g_windows[hwnd] = w;
    }
    // CREATESTRUCTA on the heap for WM_NCCREATE/WM_CREATE.
    const uint32_t cs = rt::heap_alloc(48, true);
    wr32(cs + 0, a[11]);   // lpCreateParams
    wr32(cs + 4, a[10]);   // hInstance
    wr32(cs + 8, a[9]);    // hMenu
    wr32(cs + 12, a[8]);   // hwndParent
    wr32(cs + 16, uint32_t(w.h));
    wr32(cs + 20, uint32_t(w.w));
    wr32(cs + 24, uint32_t(w.y));
    wr32(cs + 28, uint32_t(w.x));
    wr32(cs + 32, w.style);
    wr32(cs + 36, a[2]);
    wr32(cs + 40, a[1]);
    wr32(cs + 44, w.exstyle);
    send(c, hwnd, WM_NCCREATE, 0, cs);
    send(c, hwnd, WM_CREATE, 0, cs);
    rt::heap_free(cs);
    // A new top-level window becomes the active one: Windows sends WM_NCACTIVATE,
    // which the engine's input handler needs before it tracks the mouse.
    if (!(w.style & 0x40000000)) {
        std::lock_guard lk(g_mu);
        g_queue.push_back(Msg{hwnd, 0x86, 1, 0});
    }
    rt::log("CreateWindowEx(%s) -> 0x%X (%dx%d)", key.c_str(), hwnd, w.w, w.h);
    return hwnd;
}

// Mouse diagnostics that keep sampling all game long (a fixed line budget per
// 3-second window), so gameplay is covered and not just the first menu moves.
bool mouse_log_budget() {
#if defined(__SWITCH2__)
    static const bool enabled = std::getenv("FEAR2_TRACE_MOUSE") != nullptr;
    if (!enabled) return false;
#endif
    static auto window = std::chrono::steady_clock::now();
    static int used = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now - window > std::chrono::seconds(3)) { window = now; used = 0; }
    return used++ < 12;
}

uint32_t peek(const Args& a) {
    std::lock_guard lk(g_mu);
    if (g_queue.empty()) return 0;
    const Msg m = g_queue.front();
    if (a[4] & 1) g_queue.pop_front();  // PM_REMOVE
    if ((a[4] & 1) && m.msg == 0x200 && mouse_log_budget())
        rt::log("mouse: game took WM_MOUSEMOVE %d,%d", int(m.lparam & 65535u), int(m.lparam >> 16));
    const uint32_t d = a[0];
    wr32(d + 0, m.hwnd);
    wr32(d + 4, m.msg);
    wr32(d + 8, m.wparam);
    wr32(d + 12, m.lparam);
    wr32(d + 16, 0);
    wr32(d + 20, 0);
    wr32(d + 24, 0);
    return 1;
}

uint32_t dispatch(X86* c, uint32_t msg) {
    if (rd32(msg + 4) == 0x100) {
        static unsigned logged = 0;
        if (logged++ < 16) rt::log("controller: dispatch vk=%02X hwnd=%08X", rd32(msg+8), rd32(msg));
    }
    return send(c, rd32(msg), rd32(msg + 4), rd32(msg + 8), rd32(msg + 12));
}

void write_rect(uint32_t r, int32_t l, int32_t t, int32_t rr, int32_t b) {
    wr32(r + 0, uint32_t(l));
    wr32(r + 4, uint32_t(t));
    wr32(r + 8, uint32_t(rr));
    wr32(r + 12, uint32_t(b));
}



}  // namespace

namespace shim {
// Host window behind an HWND (used by the D3D9 bridge).
void* host_window(uint32_t hwnd) {
    std::lock_guard lk(g_mu);
    if (!hwnd && !g_windows.empty()) return g_windows.begin()->second.host;
    auto it = g_windows.find(hwnd);
    return it == g_windows.end() ? nullptr : it->second.host;
}

void controller_key(uint32_t vk, uint32_t scan, bool down) {
    std::lock_guard lk(g_mu);
    if (vk >= 256 || key_down[vk] == down) return;
    key_down[vk] = down;
    key_pressed[vk] |= down;
    const uint32_t dik = (scan & 0x7f) | ((scan & 0x100) >> 1);
    controller_dik[dik] = down ? 0x80 : 0;
    if (g_windows.empty()) return;
    const uint32_t lp = 1u | (scan << 16) | (down ? 0u : 0xC0000000u);
    g_queue.push_back(Msg{g_windows.begin()->first, down ? 0x100u : 0x101u, vk, lp});
    static unsigned logged = 0;
    if (logged++ < 400) rt::log("controller: vk=%02X %s", vk, down ? "down" : "up");
}
static unsigned mouseMask;
static int relX, relY, scroll;
// A real cursor in client coordinates: stick motion moves it, SetCursorPos puts
// it back (and, as on Windows, reports the move). The game recentres every frame
// and measures cursor - centre, so a stale position would turn the view forever.
static int g_cursor_x = -1, g_cursor_y = -1;
void controller_mouse(unsigned mask, int dx, int dy, int wheel) {
    std::lock_guard lk(g_mu);
    if (mask == mouseMask && !dx && !dy && !wheel) return;
    if (!g_windows.empty()) {
        auto& w = g_windows.begin()->second;
        if (g_cursor_x < 0) { g_cursor_x = w.w / 2; g_cursor_y = w.h / 2; }
        g_cursor_x = std::clamp(g_cursor_x + dx, 0, std::max(0, w.w - 1));
        g_cursor_y = std::clamp(g_cursor_y + dy, 0, std::max(0, w.h - 1));
    }
    auto send = [&](unsigned msg, unsigned wp) {
        if (g_windows.empty()) return;
        auto& w = *g_windows.begin();
        const unsigned pos = (unsigned(g_cursor_x) & 65535u) | (unsigned(g_cursor_y) << 16);
        if (msg == 0x200 && !g_queue.empty() && g_queue.back().msg == msg)
            g_queue.pop_back();
        static int logged = 0;
        if (logged++ < 30) rt::log("input: msg %03X pos %d,%d (client %dx%d, delta %d,%d)", msg, int(pos & 65535u),
                                   int(pos >> 16), w.second.w, w.second.h, dx, dy);
        g_queue.push_back(Msg{w.first,msg,wp,pos});
    };
    struct Button { unsigned bit, vk, msg; };
    for (auto b : {Button{1,1,0x201}, Button{2,2,0x204}, Button{16,4,0x207}}) {
        if (!((mask ^ mouseMask) & b.bit)) continue;
        mouseMask ^= b.bit;
        bool down = mask & b.bit;
        key_down[b.vk] = down;
        key_pressed[b.vk] |= down;
        send(b.msg + !down, mouseMask);
    }
    if (dx || dy) send(0x200,mask);
    if (wheel) send(0x20A,mask | (unsigned(wheel)<<16));
    auto add = [](int& a, int d){ a += d; if(a>4096)a=4096; if(a< -4096)a=-4096; };
    add(relX,dx); add(relY,dy); add(scroll,wheel);
}
// Fullscreen mode change (D3D9 CreateDevice/Reset): the display becomes the
// back-buffer size and top-level windows fill it, as on Windows. The game's
// mouse look measures the cursor against the render viewport's centre while
// recentring it on the window's client centre, so the two must agree.
void set_display_size(int w, int h) {
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return;
    std::lock_guard lk(g_mu);
    g_display_w = w;
    g_display_h = h;
    for (auto& [hwnd, win] : g_windows) {
        if (win.style & 0x40000000) continue;  // WS_CHILD
        win.x = 0;
        win.y = 0;
        win.w = w;
        win.h = h;
    }
    g_cursor_x = w / 2;
    g_cursor_y = h / 2;
    if (!g_windows.empty()) {
        // WM_NCACTIVATE first: the engine's input handler (0x0046CE93) only
        // stores WM_MOUSEMOVE positions after it, and its mouse-look axis is
        // "stored cursor - client centre". Never activated, the stored position
        // stayed at its initial value and the view turned forever.
        g_queue.push_back(Msg{g_windows.begin()->first, 0x86, 1, 0});
        g_queue.push_back(Msg{g_windows.begin()->first, 0x200, mouseMask,
                              (unsigned(g_cursor_x) & 65535u) | (unsigned(g_cursor_y) << 16)});
    }
    rt::log("display: %dx%d (game window resized to match)", w, h);
}
unsigned controller_relative(float& dx, float& dy, int& wheel) {
    std::lock_guard lk(g_mu);
    dx += relX; dy += relY; wheel = scroll;
    relX = relY = scroll = 0;
    return (mouseMask & 3) | ((mouseMask & 16)>>2);
}
void merge_controller_keys(uint32_t out, uint32_t size) {
    std::lock_guard lk(g_mu);
    for (unsigned i = 0; i < 256 && i < size; ++i)
        if (controller_dik[i]) wr8(out + i, 0x80);
}

// Used by the platform layer to deliver input and lifecycle messages.
void post_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    std::lock_guard lk(g_mu);
    if (!hwnd && !g_windows.empty() && msg != WM_QUIT) hwnd = g_windows.begin()->first;
    g_queue.push_back(Msg{hwnd, msg, wp, lp});
}
}  // namespace shim

STDCALL(user32, RegisterClassExA, 1) { return register_class(a[0], false); }
STDCALL(user32, RegisterClassExW, 1) { return register_class(a[0], true); }
STDCALL(user32, RegisterClassA, 1) { return register_class_plain(a[0], false); }
STDCALL(user32, RegisterClassW, 1) { return register_class_plain(a[0], true); }
STDCALL(user32, UnregisterClassA, 2) { return 1; }
STDCALL(user32, UnregisterClassW, 2) { return 1; }
STDCALL(user32, CreateWindowExA, 12) { return create_window(c, a, false); }
STDCALL(user32, CreateWindowExW, 12) { return create_window(c, a, true); }
STDCALL(user32, DestroyWindow, 1) {
    send(c, a[0], WM_DESTROY, 0, 0);
    platform::Window host = nullptr;
    {
        std::lock_guard lk(g_mu);
        auto it = g_windows.find(a[0]);
        if (it != g_windows.end()) host = it->second.host;
        g_windows.erase(a[0]);
    }
    if (host) platform::destroy_window(host);
    return 1;
}
STDCALL(user32, DefWindowProcA, 4) { return a[1] == WM_NCCREATE ? 1 : 0; }
STDCALL(user32, DefWindowProcW, 4) { return a[1] == WM_NCCREATE ? 1 : 0; }
STDCALL(user32, PeekMessageA, 5) { return peek(a); }
STDCALL(user32, PeekMessageW, 5) { return peek(a); }
STDCALL(user32, TranslateMessage, 1) { return 0; }
STDCALL(user32, DispatchMessageA, 1) { return dispatch(c, a[0]); }
STDCALL(user32, DispatchMessageW, 1) { return dispatch(c, a[0]); }
STDCALL(user32, SendMessageA, 4) { return send(c, a[0], a[1], a[2], a[3]); }
STDCALL(user32, PostQuitMessage, 1) {
    post_message(0, WM_QUIT, a[0], 0);
    return 0;
}
STDCALL(user32, ShowWindow, 2) {
    platform::Window host = nullptr;
    bool was_visible;
    {
        std::lock_guard lk(g_mu);
        auto it = g_windows.find(a[0]);
        if (it == g_windows.end()) return 0;
        was_visible = it->second.visible;
        it->second.visible = a[1] != 0;
        host = it->second.host;
    }
    if (host) platform::show_window(host, a[1] != 0);
    send(c, a[0], WM_SHOWWINDOW, a[1] != 0, 0);
    if (a[1] && !was_visible) {
        // Windows activates a newly shown top-level window.
        send(c, a[0], WM_ACTIVATEAPP, 1, 0);
        send(c, a[0], WM_ACTIVATE, 1, 0);
        send(c, a[0], WM_SETFOCUS, 0, 0);
    }
    return was_visible;
}
STDCALL(user32, UpdateWindow, 1) { return 1; }
STDCALL(user32, IsWindowVisible, 1) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    return it != g_windows.end() && it->second.visible;
}
STDCALL(user32, GetDesktopWindow, 0) { return kDesktopHwnd; }
STDCALL(user32, IsWindow, 1) {
    std::lock_guard lk(g_mu);
    return g_windows.count(a[0]) != 0;
}
// There is no minimized state on Switch (no other window to yield the
// foreground to), so a window is never iconic.
STDCALL(user32, IsIconic, 1) { return 0; }
// Already the foreground window by construction (the one fullscreen app on
// screen); report success without anything to actually change.
STDCALL(user32, SetForegroundWindow, 1) { return 1; }
STDCALL(user32, SetWindowPos, 7) {
    platform::Window host = nullptr;
    int32_t w = 0, h = 0;
    const uint32_t flags = a[6];
    {
        std::lock_guard lk(g_mu);
        auto it = g_windows.find(a[0]);
        if (it == g_windows.end()) return 0;
        static int logged = 0;
        if (logged++ < 16)
            rt::log("SetWindowPos(%X, after %X, %d,%d %dx%d, flags %X) caller %08X", a[0], a[1], int32_t(a[2]), int32_t(a[3]),
                    int32_t(a[4]), int32_t(a[5]), flags, rd32(c->esp));
        // Only plausible sizes: a bogus size breaks the mouse centre the game recentres on.
        const bool sane_pos = int32_t(a[2]) > -16384 && int32_t(a[2]) < 16384 && int32_t(a[3]) > -16384 && int32_t(a[3]) < 16384;
        const bool sane_size = int32_t(a[4]) > 0 && int32_t(a[4]) <= 16384 && int32_t(a[5]) > 0 && int32_t(a[5]) <= 16384;
        if (!(flags & 0x2) && sane_pos) { it->second.x = int32_t(a[2]); it->second.y = int32_t(a[3]); }  // SWP_NOMOVE
        if (!(flags & 0x1) && sane_size) { it->second.w = int32_t(a[4]); it->second.h = int32_t(a[5]); }  // SWP_NOSIZE
        host = it->second.host;
        w = it->second.w;
        h = it->second.h;
    }
    if (host && !(flags & 0x1) && w > 0 && h > 0) platform::set_window_size(host, w, h);
    return 1;
}
STDCALL(user32, AdjustWindowRect, 3) { return 1; }  // borderless: client == window
STDCALL(user32, AdjustWindowRectEx, 4) { return 1; }
// LRESULT CallWindowProcW(WNDPROC prev, HWND, UINT msg, WPARAM, LPARAM):
// a real passthrough to the guest window procedure, not a stub -- WNDPROC
// is stdcall with 4 params (callee cleans up), the same convention
// rt::invoke's callee_pops=true models.
STDCALL(user32, CallWindowProcW, 5) { return rt::invoke(c, a[0], {a[1], a[2], a[3], a[4]}, true); }
STDCALL(user32, GetAsyncKeyState, 1) {
    const unsigned vk = a[0];
    if (vk >= 256) return 0;
    std::lock_guard lk(g_mu);
    const uint32_t state = (key_down[vk] ? 0x8000u : 0u) | unsigned(key_pressed[vk]);
    key_pressed[vk] = false;
    return state;
}
STDCALL(user32, GetKeyState, 1) {
    std::lock_guard lk(g_mu);
    return a[0] < 256 && key_down[a[0]] ? 0x8000u : 0;
}
STDCALL(user32, GetKeyboardState, 1) {
    if (!a[0]) return 0;
    std::lock_guard lk(g_mu);
    for (unsigned i = 0; i < 256; ++i) wr8(a[0] + i, key_down[i] ? 0x80 : 0);
    return 1;
}
STDCALL(user32, GetKeyboardLayout, 1) { return 0x04090409u; }  // en-US
STDCALL(user32, ToAscii, 5) { return 0; }  // no translation available
STDCALL(user32, GetKeyNameTextW, 3) { return copy_out_w(a[1], a[2], ""); }
STDCALL(user32, SetCursor, 1) { return 0; }  // no previous cursor to report
STDCALL(user32, SetCursorPos, 2) {
    std::lock_guard lk(g_mu);
    if (g_windows.empty()) return 1;
    auto& w = *g_windows.begin();
    // Screen -> client (borderless: client origin == window origin).
    const int x = std::clamp(int32_t(a[0]) - w.second.x, 0, std::max(0, w.second.w - 1));
    const int y = std::clamp(int32_t(a[1]) - w.second.y, 0, std::max(0, w.second.h - 1));
    if ((x != g_cursor_x || y != g_cursor_y) && mouse_log_budget()) {
        rt::log("mouse: SetCursorPos(%d,%d) from cursor %d,%d caller %08X", int32_t(a[0]), int32_t(a[1]), g_cursor_x,
                g_cursor_y, rd32(c->esp));
        // Call chain: code addresses on the guest stack (exe .text and GameClient),
        // to locate the gameplay mouse-look handler that recentres after a move.
        static int walks = 0;
        if (walks++ < 24) {
            std::string chain;
            for (uint32_t off = 0; off < 0x600; off += 4) {
                const uint32_t v = rd32(c->esp + off);
                const bool exe = v >= 0x00401000u && v < 0x0066D000u;
                const bool client = v >= 0x10301000u && v < 0x104C0000u;
                if (!exe && !client) continue;
                char b[24];
                std::snprintf(b, sizeof b, " +%X:%08X", off, v);
                chain += b;
            }
            rt::log("mouse: stack%s", chain.c_str());
        }
    }
    if (x != g_cursor_x || y != g_cursor_y) {
        g_cursor_x = x;
        g_cursor_y = y;
        const unsigned pos = (unsigned(x) & 65535u) | (unsigned(y) << 16);
        if (!g_queue.empty() && g_queue.back().msg == 0x200) g_queue.pop_back();
        g_queue.push_back(Msg{w.first, 0x200, mouseMask, pos});  // WM_MOUSEMOVE, as Windows does
    }
    return 1;
}
STDCALL(user32, DestroyCursor, 1) { return 1; }
STDCALL(user32, FindWindowA, 2) { return 0; }  // no second instance to find
STDCALL(user32, GetForegroundWindow, 0) {
    std::lock_guard lk(g_mu);
    return g_windows.empty() ? 0 : g_windows.begin()->first;
}
// LRESULT SendMessageTimeoutA(...): we never block waiting on another
// thread's message loop (everything here runs synchronously), so this is
// just success with no result value, which is what every caller here
// checks for (whether the send succeeded, not what the target returned).
STDCALL(user32, SendMessageTimeoutA, 8) {
    if (a[7]) wr32(a[7], 0);
    return 1;
}
// Legacy GDI drawing calls (FillRect/FrameRect/InvertRect/DrawTextExA): the
// game renders through D3D9, not GDI, so these are only ever a fallback UI
// path's paint calls on a DC nothing actually displays. Report success
// without drawing anything.
STDCALL(user32, FillRect, 3) { return 1; }
STDCALL(user32, FrameRect, 3) { return 1; }
STDCALL(user32, InvertRect, 2) { return 1; }
STDCALL(user32, DrawTextExA, 6) { return 0; }
STDCALL(user32, GetClientRect, 2) {
    std::lock_guard lk(g_mu);
    if (a[0] == kDesktopHwnd) {
        int32_t sw, sh;
        screen_size(&sw, &sh);
        write_rect(a[1], 0, 0, sw, sh);
        return 1;
    }
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    write_rect(a[1], 0, 0, it->second.w, it->second.h);
    return 1;
}
STDCALL(user32, GetWindowRect, 2) {
    std::lock_guard lk(g_mu);
    // GameClient sizes its window from GetWindowRect(GetDesktopWindow()); an
    // unwritten rect there left it reading stack garbage as the window size.
    if (a[0] == kDesktopHwnd) {
        int32_t sw, sh;
        screen_size(&sw, &sh);
        write_rect(a[1], 0, 0, sw, sh);
        return 1;
    }
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    const Window& w = it->second;
    write_rect(a[1], w.x, w.y, w.x + w.w, w.y + w.h);
    return 1;
}
// BOOL ClientToScreen(HWND, POINT*) / ScreenToClient(HWND, POINT*): client
// and window origin are the same point (borderless: client == window, same
// assumption AdjustWindowRect above makes), so this is just an offset by
// the window's (x,y).
STDCALL(user32, ClientToScreen, 2) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    wr32(a[1] + 0, uint32_t(int32_t(rd32(a[1] + 0)) + it->second.x));
    wr32(a[1] + 4, uint32_t(int32_t(rd32(a[1] + 4)) + it->second.y));
    return 1;
}
STDCALL(user32, ScreenToClient, 2) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    wr32(a[1] + 0, uint32_t(int32_t(rd32(a[1] + 0)) - it->second.x));
    wr32(a[1] + 4, uint32_t(int32_t(rd32(a[1] + 4)) - it->second.y));
    return 1;
}
STDCALL(user32, GetWindowLongA, 2) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    switch (int32_t(a[1])) {
        case -4: return it->second.wndproc;
        case -16: return it->second.style;
        case -20: return it->second.exstyle;
        case -21: return it->second.userdata;
        default: return 0;
    }
}
STDCALL(user32, SetWindowLongA, 3) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    uint32_t* field = nullptr;
    switch (int32_t(a[1])) {
        case -4: field = &it->second.wndproc; break;
        case -16: field = &it->second.style; break;
        case -20: field = &it->second.exstyle; break;
        case -21: field = &it->second.userdata; break;
        default: return 0;
    }
    const uint32_t prev = *field;
    *field = a[2];
    return prev;
}
// GetWindowLongW/SetWindowLongW: same fields as the A versions -- these
// indices are all plain integer/handle values, never text, so there's no
// encoding difference between the wide and narrow entry points.
STDCALL(user32, GetWindowLongW, 2) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    switch (int32_t(a[1])) {
        case -4: return it->second.wndproc;
        case -16: return it->second.style;
        case -20: return it->second.exstyle;
        case -21: return it->second.userdata;
        default: return 0;
    }
}
STDCALL(user32, SetWindowLongW, 3) {
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    uint32_t* field = nullptr;
    switch (int32_t(a[1])) {
        case -4: field = &it->second.wndproc; break;
        case -16: field = &it->second.style; break;
        case -20: field = &it->second.exstyle; break;
        case -21: field = &it->second.userdata; break;
        default: return 0;
    }
    const uint32_t prev = *field;
    *field = a[2];
    return prev;
}
STDCALL(user32, GetWindowTextA, 3) { return copy_out(a[1], a[2], "FEAR 2"); }
STDCALL(user32, SetFocus, 1) {
    const uint32_t prev = g_focus;
    g_focus = a[0];
    return prev;
}
STDCALL(user32, ShowCursor, 1) { return uint32_t(a[0] ? ++g_cursor_count : --g_cursor_count); }
STDCALL(user32, ClipCursor, 1) { return 1; }
// HWND SetCapture(HWND hwnd): routes all mouse input to hwnd until
// ReleaseCapture. We don't model an actual capture target (input routing
// here is simpler than real Win32's), so just report no previous capture
// owner, which is what every caller here actually checks for.
STDCALL(user32, SetCapture, 1) { return 0; }
STDCALL(user32, ReleaseCapture, 0) { return 1; }
STDCALL(user32, LoadCursorA, 2) { return 0x00010003; }
STDCALL(user32, LoadIconA, 2) { return 0x00010005; }
STDCALL(user32, LoadBitmapA, 2) { return 0x00010007; }
// We don't parse the exe's resource section at all; reuse the same
// placeholder handles LoadCursorA/LoadIconA/LoadBitmapA already hand out
// by type (0=bitmap, 1=icon, 2=cursor), since some callers treat a NULL
// icon/cursor/bitmap handle as a real failure rather than "no icon, carry on".
STDCALL(user32, LoadImageA, 6) {
    switch (a[2]) {
        case 1: return 0x00010005;   // IMAGE_ICON
        case 2: return 0x00010003;   // IMAGE_CURSOR
        default: return 0x00010007;  // IMAGE_BITMAP
    }
}
STDCALL(user32, GetDC, 1) { return 0x00010101; }
STDCALL(user32, ReleaseDC, 2) { return 1; }
STDCALL(user32, BeginPaint, 2) {
    std::memset(rt::host_ptr(a[1]), 0, 64);
    wr32(a[1], 0x00010101);
    return 0x00010101;
}
STDCALL(user32, EndPaint, 2) { return 1; }
STDCALL(user32, GetSystemMetrics, 1) {
    int32_t sw, sh;
    screen_size(&sw, &sh);
    switch (a[0]) {
        case 0: return uint32_t(sw);   // SM_CXSCREEN
        case 1: return uint32_t(sh);   // SM_CYSCREEN
        case 78: return uint32_t(sw);  // SM_CXVIRTUALSCREEN
        case 79: return uint32_t(sh);
        case 80: return 1;                     // SM_CMONITORS
        default: return 0;
    }
}
STDCALL(user32, EnumDisplaySettingsA, 3) {
    const uint32_t mode = a[1], d = a[2];
    const auto& modes = platform::display_modes();
    const platform::DisplayMode* m;
    if (mode == 0xFFFFFFFF || mode == 0xFFFFFFFE) {  // current / registry: native (x1)
        m = &modes[0];
        for (const auto& x : modes)
            if (x.scale == 1.0f) m = &x;
    } else if (mode < modes.size()) {
        m = &modes[mode];
    } else {
        return 0;
    }
    std::memset(rt::host_ptr(d + 32), 0, 124);
    copy_out(d, 32, "\\\\.\\DISPLAY1");
    wr16(d + 36, 156);
    wr32(d + 40, 0x5C0000);  // DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY
    wr32(d + 104, 32);
    wr32(d + 108, m->width);
    wr32(d + 112, m->height);
    wr32(d + 120, m->refresh);
    return 1;
}
STDCALL(user32, SystemParametersInfoA, 4) { return 1; }
STDCALL(user32, SetRect, 5) {
    write_rect(a[0], int32_t(a[1]), int32_t(a[2]), int32_t(a[3]), int32_t(a[4]));
    return 1;
}
STDCALL(user32, MessageBoxA, 4) {
    rt::log("MessageBoxA: [%s] %s", a.str(2) ? a.str(2) : "", a.str(1) ? a.str(1) : "");
    return 1;  // IDOK
}
STDCALL(user32, MessageBoxW, 4) {
    rt::log("MessageBoxW: [%s] %s", from_utf16(a[2]).c_str(), from_utf16(a[1]).c_str());
    return 1;
}
STDCALL(user32, SetWindowsHookExA, 4) { return 0x00020001; }
STDCALL(user32, UnhookWindowsHookEx, 1) { return 1; }
STDCALL(user32, CallNextHookEx, 4) { return 0; }
STDCALL(user32, SendInput, 3) { return a[0]; }
STDCALL(user32, MapVirtualKeyA, 2) { return 0; }
STDCALL(user32, ToUnicode, 6) { return 0; }
STDCALL(user32, CharLowerA, 1) {
    if (a[0] < 0x10000) return uint32_t(std::tolower(int(a[0])));
    for (uint32_t p = a[0]; rd8(p); ++p) wr8(p, uint8_t(std::tolower(rd8(p))));
    return a[0];
}
STDCALL(user32, CharUpperA, 1) {
    if (a[0] < 0x10000) return uint32_t(std::toupper(int(a[0])));
    for (uint32_t p = a[0]; rd8(p); ++p) wr8(p, uint8_t(std::toupper(rd8(p))));
    return a[0];
}
STDCALL(user32, CharLowerW, 1) {
    if (a[0] < 0x10000) return uint32_t(std::towlower(wint_t(a[0])));
    for (uint32_t p = a[0]; rd16(p); p += 2) wr16(p, uint16_t(std::towlower(rd16(p))));
    return a[0];
}
STDCALL(user32, CharUpperW, 1) {
    if (a[0] < 0x10000) return uint32_t(std::towupper(wint_t(a[0])));
    for (uint32_t p = a[0]; rd16(p); p += 2) wr16(p, uint16_t(std::towupper(rd16(p))));
    return a[0];
}
CDECL(user32, wsprintfA) {
    const std::string s = guest_format(a.str(1), c->esp + 12);
    return copy_out(a[0], 1025, s);
}

// ---- gdi32: only used for the splash bitmap and capability queries ----
STDCALL(gdi32, CreateDCA, 4) { return 0x00010201; }
namespace {
#include "glyphs.inc"
struct GlyphBitmap { uint32_t bits, width, height, stride, depth; bool top; };
struct GlyphDC { uint32_t font=0, bitmap=0; };
std::mutex glyph_mu;
std::map<uint32_t,GlyphDC> glyph_dc;
std::map<uint32_t,GlyphBitmap> glyph_bits;
std::map<uint32_t,unsigned> glyph_fonts;
uint32_t glyph_id=0x21000;
unsigned font_height(uint32_t dc) {
    auto it=glyph_fonts.find(glyph_dc[dc].font);
    return it==glyph_fonts.end()?16:it->second;
}
const GlyphMask& mask_for(unsigned ch) {
    return masks[(ch>=32 && ch<=255 ? ch : '?')-32];
}
unsigned advance(unsigned ch,unsigned h) {
    return (mask_for(ch).advance*h+22)/44+1;
}
}
STDCALL(gdi32, CreateCompatibleDC, 1) {
    std::lock_guard lk(glyph_mu);
    return ++glyph_id;
}
STDCALL(gdi32, DeleteDC, 1) {
    std::lock_guard lk(glyph_mu);
    glyph_dc.erase(a[0]); return 1;
}
STDCALL(gdi32, DeleteObject, 1) {
    std::lock_guard lk(glyph_mu);
    auto it=glyph_bits.find(a[0]);
    if(it!=glyph_bits.end()){rt::heap_free(it->second.bits);glyph_bits.erase(it);}
    glyph_fonts.erase(a[0]); return 1;
}
STDCALL(gdi32, SelectObject, 2) {
    std::lock_guard lk(glyph_mu);
    auto& dc=glyph_dc[a[0]];
    const bool bitmap=glyph_bits.count(a[1]) || a[1]==0x10302;
    auto& slot=bitmap?dc.bitmap:dc.font;
    const auto old=slot;
    slot=a[1];
    return old?old:(bitmap?0x10302:0x10301);
}
STDCALL(gdi32, GetStockObject, 1) { return 0x00010400 + a[0]; }
STDCALL(gdi32, CreateBrushIndirect, 1) { return 0x00010501; }
STDCALL(gdi32, BitBlt, 9) { return 1; }
STDCALL(gdi32, GetObjectA, 3) {
    if (a[2] && a[1] >= 24) std::memset(rt::host_ptr(a[2]), 0, 24);
    return a[1] >= 24 ? 24 : 0;
}
STDCALL(gdi32, GetDIBits, 7) { return 0; }
STDCALL(gdi32, ExtEscape, 6) { return 0; }
// Game code packs the first channel of this 24-bit DIB into glyph alpha.
STDCALL(gdi32, CreateFontIndirectA, 1) {
    if (!a[0]) return 0;
    std::lock_guard lk(glyph_mu);
    const int64_t raw=int32_t(rd32(a[0]));
    unsigned h=unsigned(raw<0?-raw:raw);
    if(h<4 || h>256) h=16;
    glyph_fonts[++glyph_id]=h;
    rt::log("font: height=%u face=%.31s",h,rt::host_str(a[0]+28));
    return glyph_id;
}
STDCALL(gdi32, AddFontResourceA, 1) { return 1; }
STDCALL(gdi32, RemoveFontResourceA, 1) { return 1; }
STDCALL(gdi32, GetTextMetricsA, 2) {
    std::lock_guard lk(glyph_mu);
    const unsigned h=font_height(a[0]), ascent=h*36/44;
    std::memset(rt::host_ptr(a[1]),0,56);
    wr32(a[1],h); wr32(a[1]+4,ascent); wr32(a[1]+8,h-ascent);
    wr32(a[1]+20,advance('n',h)); wr32(a[1]+24,advance('W',h));
    wr8(a[1]+44,32); wr8(a[1]+45,255); wr8(a[1]+46,'?'); wr8(a[1]+47,32);
    return 1;
}
STDCALL(gdi32, GetCharWidth32W, 4) {
    std::lock_guard lk(glyph_mu);
    if(a[2]>65535 || a[1]>a[2]) return 0;
    const unsigned h=font_height(a[0]);
    for(unsigned ch=a[1];ch<=a[2];++ch) wr32(a[3]+4*(ch-a[1]),advance(ch,h));
    return 1;
}
STDCALL(gdi32, GetGlyphOutlineW, 7) {
    if(a[2] || !a[3]) return UINT32_MAX;
    std::lock_guard lk(glyph_mu);
    const unsigned h=font_height(a[0]), w=advance(a[1],h), m=a[3];
    wr32(m,w); wr32(m+4,h); wr32(m+8,0); wr32(m+12,h*36/44); wr32(m+16,w);
    return 0;
}
STDCALL(gdi32, TextOutW, 5) {
    std::lock_guard lk(glyph_mu);
    auto it=glyph_bits.find(glyph_dc[a[0]].bitmap);
    if(it==glyph_bits.end() || !a[3]) return 0;
    const auto& d=it->second;
    if(d.depth!=24 && d.depth!=32) return 0;
    const unsigned h=font_height(a[0]);
    int64_t left=int32_t(a[1]), top=int32_t(a[2]);
    static unsigned logged=0;
    if(logged++<4) rt::log("font: TextOutW U+%04X h=%u DIB=%ux%u",rd16(a[3]),h,d.width,d.height);
    for(unsigned i=0;i<a[4] && left<d.width;++i){
        const unsigned ch=rd16(a[3]+2*i), w=advance(ch,h);
        const auto& g=mask_for(ch);
        for(unsigned y=0;y<h;++y){
            if(top+y<0 || top+y>=d.height) continue;
            const unsigned row=d.top?top+y:d.height-1-(top+y);
            for(unsigned x=0;x<w;++x){
                if(left+x<0 || left+x>=d.width) continue;
                unsigned samples=0;
                for(unsigned sy=0;sy<4;++sy) for(unsigned sx=0;sx<4;++sx){
                    const unsigned xx=((8*x+2*sx+1)*g.advance)/(8*w);
                    const unsigned yy=((8*y+2*sy+1)*44)/(8*h);
                    samples+=(g.rows[yy]>>xx)&1;
                }
                const unsigned pos=d.bits+row*d.stride+(left+x)*(d.depth/8);
                // 0046A0CC maps coverage 128..255 to four-bit alpha.
                const unsigned v=samples?128+(samples*127+8)/16:0;
                wr8(pos,v); wr8(pos+1,v); wr8(pos+2,v);
            }
        }
        left+=w;
    }
    return 1;
}
STDCALL(gdi32, CreatePen, 3) { return 0x00010701; }
STDCALL(gdi32, CreateRectRgn, 4) { return 0x00010801; }
STDCALL(gdi32, SelectClipRgn, 2) { return 1; }  // SIMPLEREGION
STDCALL(gdi32, SetBkColor, 2) { return a[1]; }
STDCALL(gdi32, SetBkMode, 2) { return 1; }  // previously OPAQUE
STDCALL(gdi32, SetTextColor, 2) { return a[1]; }
STDCALL(gdi32, SetMapMode, 2) { return 1; }  // previously MM_TEXT
STDCALL(gdi32, SetViewportOrgEx, 4) {
    if (a[3]) {
        wr32(a[3], 0);
        wr32(a[3] + 4, 0);
    }
    return 1;
}
STDCALL(gdi32, OffsetViewportOrgEx, 4) {
    if (a[3]) {
        wr32(a[3], 0);
        wr32(a[3] + 4, 0);
    }
    return 1;
}
STDCALL(gdi32, MoveToEx, 4) {
    if (a[3]) {
        wr32(a[3], 0);
        wr32(a[3] + 4, 0);
    }
    return 1;
}
STDCALL(gdi32, LineTo, 3) { return 1; }
STDCALL(gdi32, GdiFlush, 0) { return 1; }
// HBITMAP CreateDIBSection(HDC, const BITMAPINFO*, UINT usage, VOID**
// ppvBits, HANDLE, DWORD): unlike every other GDI call here, real callers
// dereference *ppvBits directly to read/write pixels (that's the whole
// point of a DIB section -- e.g. to copy a GDI-rendered font glyph into a
// D3D9 texture without going through GetDIBits). Writing 0 there, like a
// plain opaque-handle stub would, is a real guest-memory null dereference
// waiting to happen; allocate an actual (zeroed, so "blank") pixel buffer
// sized from the BITMAPINFOHEADER instead.
STDCALL(gdi32, CreateDIBSection, 6) {
    const uint32_t pbmi = a[1];
    const uint32_t width = rd32(pbmi + 4);
    const uint32_t height_raw = rd32(pbmi + 8);
    const uint32_t height = int32_t(height_raw) < 0 ? uint32_t(-int32_t(height_raw)) : height_raw;
    const uint32_t bit_count = rd16(pbmi + 14);
    const uint32_t stride = ((width * bit_count + 31) / 32) * 4;
    const uint32_t size = stride * height;
    const uint32_t bits = size ? rt::heap_alloc(size, true) : 0;
    if (a[3]) wr32(a[3], bits);
    if (!bits) return 0;
    std::lock_guard lk(glyph_mu);
    glyph_bits[++glyph_id]={bits,width,height,stride,bit_count,int32_t(height_raw)<0};
    return glyph_id;
}

// Resolved dynamically by the game's window scan.
STDCALL(user32, EnumWindows, 2) {  // (callback, lParam)
    std::vector<uint32_t> hwnds;
    {
        std::lock_guard lk(g_mu);
        for (auto& [h, w] : g_windows) hwnds.push_back(h);
    }
    for (uint32_t h : hwnds)
        if (!callback(c, a[0], {h, a[1]})) break;
    return 1;
}
STDCALL(user32, GetClassNameA, 3) {  // (hwnd, buf, max)
    std::lock_guard lk(g_mu);
    auto it = g_windows.find(a[0]);
    if (it == g_windows.end()) return 0;
    return copy_out(a[1], a[2], it->second.class_name);
}
// EnumDisplayDevicesA(device, index, DISPLAY_DEVICEA*, flags): one adapter with one monitor.
STDCALL(user32, EnumDisplayDevicesA, 4) {
    if (a[1] != 0 || !a[2]) return 0;
    const uint32_t d = a[2];
    std::memset(rt::host_ptr(d + 4), 0, 420);
    const bool monitor = a[0] != 0;  // asking for the monitors of an adapter
    copy_out(d + 4, 32, monitor ? "\\\\.\\DISPLAY1\\Monitor0" : "\\\\.\\DISPLAY1");
    copy_out(d + 36, 128, monitor ? "Generic PnP Monitor" : "Apple GPU");
    wr32(d + 164, monitor ? 0x3 : 0x5);  // ACTIVE|ATTACHED or ATTACHED_TO_DESKTOP|PRIMARY_DEVICE
    copy_out(d + 168, 128, monitor ? "MONITOR\\DEFAULT_MONITOR" : "PCI\\VEN_106B&DEV_0001");
    return 1;
}
