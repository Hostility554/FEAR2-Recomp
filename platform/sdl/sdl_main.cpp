#include "virtual_controller.h"
// Host entry point (SDL3). The main thread owns SDL: it pumps events and runs
// window operations; the guest runs on its own thread with a large host stack,
// since guest call depth nests host frames.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_metal.h>
#if defined(__SWITCH__)
#include <switch.h>
#endif
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <thread>

#include "../platform.h"
#include "recomp/host.h"
#include "recomp/startup_trace.h"
#include "../../shims/vfs.h"
#include "../../shims/input/engine_gamepad.h"
#if defined(__SWITCH2__)
#include "../../shims/input/switch_settings.h"
#endif

namespace shim {
void controller_mouse(unsigned, int, int, int);
void controller_key(uint32_t vk, uint32_t scan, bool down);
void post_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
void install_resolution_labels();
void install_menu_patches(bool metalfx_row);
int read_metalfx_setting(const std::string& path);
void install_global_stubs();
bool request_gpu_dump();
void trace_pause_text();
}

#if defined(SDL_PLATFORM_SWITCH)
namespace switch_platform {
bool check_launch_mode();
void install_resolution_restrictions();
void install_worker_topology();
void report_missing_game(const std::string& dir);
#if defined(__SWITCH2__)
void boost_cpu_clock();
void restore_cpu_clock();
#endif
}  // namespace switch_platform
#endif

namespace rt {
namespace {
std::string g_game_dir;
}
std::string game_dir() { return g_game_dir; }
void set_game_dir(const std::string& d) { g_game_dir = d; }
}  // namespace rt

#if defined(__SWITCH__)
extern "C" u32 __nx_applet_exit_mode;
#endif

namespace platform {

namespace {

template <typename F>
void on_main(F&& f) {
    if (SDL_IsMainThread()) {
        f();
        return;
    }
    auto call = [](void* p) { (*static_cast<F*>(p))(); };
    SDL_RunOnMainThread(call, &f, true);
}

}  // namespace

#if defined(__SWITCH__)
[[noreturn]] void exit_process(uint32_t code) {
    on_main([code] {
#if defined(__SWITCH2__)
        switch_platform::restore_cpu_clock();
#endif
        // NROs normally return to hbloader. Live native GPU/guest threads make
        // unloading our address space unsafe. libnx mode1 instead asks AM to
        // close the application and waits for Horizon to terminate the process.
        // Do not call _Exit/__appExit: that closes HID beneath the SDL pump.
        __nx_applet_exit_mode = 1;
        const auto loader_return = envGetExitFuncPtr();
        appletExit();
        const auto application_exit = envGetExitFuncPtr();
        const bool notified = application_exit && application_exit != loader_return;
        rt::log("platform: clean application exit, notification handler %s", notified ? "ready" : "unavailable");
        std::fflush(nullptr);
        if (notified) application_exit(int(code));
        // Missing AM support must not jump into hbloader over live GPU memory.
        svcExitProcess();
    });
    svcExitProcess();
}
#endif

#if defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_TVOS) || defined(SDL_PLATFORM_VISIONOS) || \
    defined(SDL_PLATFORM_SWITCH) || defined(SDL_PLATFORM_ANDROID)
// One window per screen: every top-level game window (the loading splash, then
// the main window) shares it; it goes away with the last one.
constexpr bool kSingleWindow = true;
#else
constexpr bool kSingleWindow = false;
#endif
static SDL_Window* g_shared_window = nullptr;
static int g_shared_refs = 0;

// The game sizes windows in pixels; SDL sizes them in points (HiDPI).
float display_density() {
    const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    return m && m->pixel_density > 0 ? m->pixel_density : 1.0f;
}

Window create_window(int width, int height, const char* title) {
    SDL_Window* w = nullptr;
    on_main([&] {
        if (kSingleWindow && g_shared_window) {
            ++g_shared_refs;
            w = g_shared_window;
            return;
        }
        const float d = display_density();
#if defined(SDL_PLATFORM_ANDROID)
        const SDL_WindowFlags api = SDL_WINDOW_VULKAN | SDL_WINDOW_FULLSCREEN;
#elif defined(SDL_PLATFORM_SWITCH)
#if defined(FEAR2_SWITCH_DXVK)
        const SDL_WindowFlags api = SDL_WINDOW_VULKAN;
#else
        // deko3d presents to the native window itself (SDL_SWITCH_NATIVE_WINDOW, set in main).
        const SDL_WindowFlags api = 0;
#endif
#else
        const SDL_WindowFlags api = renderer() == Renderer::DX11 ? SDL_WINDOW_METAL : SDL_WINDOW_VULKAN;
#endif
#if defined(FEAR2_SWITCH_DXVK)
        // The loading splash is only 256x256. Every guest HWND shares this
        // window, and Vulkan's surface extent follows its initial NWindow size.
        // Keep physical output at 720p; guest render scales use swapchain buffers.
        constexpr int output_width = 1280, output_height = 720;
        rt::log("Switch Vulkan output: %dx%d (guest window request %dx%d)", output_width, output_height, width, height);
        w = SDL_CreateWindow(title, int(output_width / d), int(output_height / d),
#else
        w = SDL_CreateWindow(title, int(width / d), int(height / d),
#endif
                             api | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
        if (!w) rt::log("SDL_CreateWindow failed: %s", SDL_GetError());
        if (w) touch::attach(w);
        if (kSingleWindow && w) {
            g_shared_window = w;
            g_shared_refs = 1;
        }
    });
    return w;
}

Renderer renderer() {
    static const Renderer r = [] {
        const char* e = std::getenv("FEAR2_RENDERER");
#ifdef FEAR2_DEFAULT_DX11
        return e && std::strcmp(e, "dx9") == 0 ? Renderer::DX9 : Renderer::DX11;
#else
        return e && std::strcmp(e, "dx11") == 0 ? Renderer::DX11 : Renderer::DX9;
#endif
    }();
    return r;
}

void* metal_layer(Window w) {
#if defined(SDL_PLATFORM_ANDROID)
    return nullptr;
#else
    static std::mutex mu;
    static std::unordered_map<Window, SDL_MetalView> views;
    std::lock_guard lk(mu);
    SDL_MetalView& v = views[w];
    void* layer = nullptr;
    on_main([&] {
        if (!v) v = SDL_Metal_CreateView(static_cast<SDL_Window*>(w));
        if (!v) rt::log("SDL_Metal_CreateView failed: %s", SDL_GetError());
        else layer = SDL_Metal_GetLayer(v);
    });
    return layer;
#endif
}

void destroy_window(Window w) {
    on_main([&] {
        if (kSingleWindow && w == g_shared_window) {
            if (--g_shared_refs > 0) return;
            g_shared_window = nullptr;
        }
        touch::detach(static_cast<SDL_Window*>(w));
        SDL_DestroyWindow(static_cast<SDL_Window*>(w));
    });
}

void set_window_size(Window w, int width, int height) {
    on_main([&] {
        const float d = display_density();
#if defined(FEAR2_SWITCH_DXVK)
        // Helper/splash HWND sizes must not resize the shared physical output.
        SDL_SetWindowSize(static_cast<SDL_Window*>(w), int(1280 / d), int(720 / d));
#else
        SDL_SetWindowSize(static_cast<SDL_Window*>(w), int(width / d), int(height / d));
#endif
    });
}

void show_window(Window w, bool show) {
    on_main([&] {
        if (show) SDL_ShowWindow(static_cast<SDL_Window*>(w));
        else SDL_HideWindow(static_cast<SDL_Window*>(w));
    });
}

void set_fullscreen(Window w, bool fullscreen) {
    on_main([&] {
        SDL_SetWindowFullscreenMode(static_cast<SDL_Window*>(w), nullptr);
        SDL_SetWindowFullscreen(static_cast<SDL_Window*>(w), fullscreen);
    });
}

void drawable_size(Window w, int* width, int* height) {
    on_main([&] { SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(w), width, height); });
}

namespace {
std::mutex g_bg_mu;
std::condition_variable g_bg_cv;
bool g_background = false, g_parked = false;
bool g_paused = false;  // set_game_paused: a dialog the game must wait for
}  // namespace

void gpu_checkpoint() {
    std::unique_lock lk(g_bg_mu);
    if (!g_background && !g_paused) return;
    rt::log("platform: render thread paused (%s)", g_background ? "background" : "dialog");
    g_parked = true;
    g_bg_cv.notify_all();
    g_bg_cv.wait(lk, [] { return !g_background && !g_paused; });
    g_parked = false;
    rt::log("platform: render thread resumed");
}

void set_game_paused(bool paused) {
    {
        std::lock_guard lk(g_bg_mu);
        g_paused = paused;
    }
    g_bg_cv.notify_all();
}

const std::vector<DisplayMode>& display_modes() {
    static const std::vector<DisplayMode> modes = [] {
        uint32_t w = 1920, h = 1080, hz = 60;
#if defined(SDL_PLATFORM_SWITCH)
        // Switch render scales use the handheld framebuffer as a stable base.
        // SDL's desktop mode can retain 1080p after docking; it must not turn
        // the same 720p render size into a different scale after undocking.
        w = 1280;
        h = 720;
#else
        on_main([&] {
            if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
                // SDL reports points; the GPU renders pixels.
                const float density = m->pixel_density > 0 ? m->pixel_density : 1.0f;
                w = uint32_t(m->w * density + 0.5f);
                h = uint32_t(m->h * density + 0.5f);
                if (m->refresh_rate > 0) hz = uint32_t(m->refresh_rate + 0.5f);
            }
        });
#endif
        if (h > w) std::swap(w, h);  // the game runs landscape
        std::vector<DisplayMode> out;
        for (const float s : {0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f})
            // Exact aspect (even sizes). Rounding the height up (e.g. 540 -> 544)
            // makes the game render a 540-line viewport inside a 544 back buffer,
            // and its mouse look then measures from y=270 while the cursor is
            // recentred at the window centre y=272: a constant 2 px pitch drift.
            out.push_back({(uint32_t(w * s + 0.5f) + 1) & ~1u, (uint32_t(h * s + 0.5f) + 1) & ~1u, hz, s});
        rt::log("platform: render modes %ux%u x0.5 .. x2 at %u Hz", w, h, hz);
        return out;
    }();
    return modes;
}

void display_size(int* width, int* height) {
#if defined(SDL_PLATFORM_SWITCH)
    *width = 1280;
    *height = 720;
#else
    on_main([&] {
        const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        *width = m ? m->w : 1920;
        *height = m ? m->h : 1080;
    });
#endif
}

}  // namespace platform

namespace {

std::atomic<bool> g_guest_done{false};

std::string g_saves_dir;
std::string g_hw_config;  // the game's hardware_settings_config.xml

// The game falls back to its largest mode (x2, supersampling) when the saved
// resolution is not one we offer, e.g. its first-run 1024x768. Start such a
// config at the native (x1) mode instead; after that the game's menu decides.
void normalise_resolution(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    std::string xml;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) xml.append(buf, n);
    std::fclose(f);
    const size_t tag = xml.find("<resolution ");
    if (tag == std::string::npos) return;
    auto attr = [&](const char* name, size_t& pos, size_t& len) {
        const std::string key = std::string(" ") + name + "=\"";
        pos = xml.find(key, tag);
        if (pos == std::string::npos || pos > xml.find('>', tag)) return false;
        pos += key.size();
        len = xml.find('"', pos) - pos;
        return true;
    };
    size_t wp, wl, hp, hl;
    if (!attr("width", wp, wl) || !attr("height", hp, hl)) return;
    const uint32_t w = uint32_t(std::stoul(xml.substr(wp, wl))), h = uint32_t(std::stoul(xml.substr(hp, hl)));
    const platform::DisplayMode* native = nullptr;
    const platform::DisplayMode* same_width = nullptr;
    for (const auto& m : platform::display_modes()) {
        if (m.width == w && m.height == h) return;  // already one of ours
        if (m.scale == 1.0f) native = &m;
        if (m.width == w) same_width = &m;  // e.g. an old rounded 960x544 -> 960x540
    }
    if (same_width) native = same_width;
    if (!native) return;
    // Height first: replacing width would move the height attribute's offset.
    xml.replace(hp, hl, std::to_string(native->height));
    xml.replace(wp, wl, std::to_string(native->width));
    if (std::FILE* o = std::fopen(path.c_str(), "wb")) {
        std::fwrite(xml.data(), 1, xml.size(), o);
        std::fclose(o);
        rt::log("platform: saved resolution %ux%u is not offered, starting at %ux%u", w, h, native->width,
                native->height);
    }
}

// MetalFX on/off is the graphics menu's METALFX row (the aspect ratio row),
// saved in the game's hardware settings (shims/frontend/menu_patch.cpp).
void read_metalfx_setting(const std::string& path) {
    if (const int on = shim::read_metalfx_setting(path); on >= 0) platform::set_metalfx_enabled(on != 0);
}

// The game writes its settings when they are applied; checked once a second.
void watch_metalfx_setting(std::string path) {
    std::thread([path] {
        std::filesystem::file_time_type seen{};
        for (;;) {
            std::error_code ec;
            const auto t = std::filesystem::last_write_time(path, ec);
            if (!ec && t != seen) {
                seen = t;
                read_metalfx_setting(path);
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }).detach();
}

// FEAR2_RESOLUTION=WxH (env.txt): write ScreenWidth/ScreenHeight into the
// game's settings.cfg before it is read. The in-game display menu reverts a
// resolution change on Switch without ever calling Reset (2026-12-23 log), so
// this is the reliable way to pick one. Only the offered modes are accepted.
void apply_resolution_override(const std::string& path) {
    const char* value = std::getenv("FEAR2_RESOLUTION");
    if (!value || !*value) return;
    unsigned w = 0, h = 0;
    if (std::sscanf(value, "%ux%u", &w, &h) != 2) {
        rt::log("platform: FEAR2_RESOLUTION=%s ignored (use WIDTHxHEIGHT)", value);
        return;
    }
    bool offered = false;
    for (const auto& m : platform::display_modes()) offered |= m.width == w && m.height == h;
    if (!offered) {
        rt::log("platform: FEAR2_RESOLUTION=%ux%u is not an offered mode; ignored", w, h);
        return;
    }
    std::string text;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
        std::fclose(f);
    }
    // Lines look like: "ScreenWidth" "960.000000"
    auto set = [&](const char* key, unsigned v) {
        const std::string tag = std::string("\"") + key + "\"";
        char line[96];
        std::snprintf(line, sizeof line, "\"%s\" \"%u.000000\"", key, v);
        const size_t at = text.find(tag);
        if (at == std::string::npos) {
            if (!text.empty() && text.back() != '\n') text += "\r\n";
            text += std::string(line) + "\r\n";
            return;
        }
        size_t end = text.find_first_of("\r\n", at);
        if (end == std::string::npos) end = text.size();
        text.replace(at, end - at, line);
    };
    set("ScreenWidth", w);
    set("ScreenHeight", h);
    if (std::FILE* o = std::fopen(path.c_str(), "wb")) {
        std::fwrite(text.data(), 1, text.size(), o);
        std::fclose(o);
        rt::log("platform: FEAR2_RESOLUTION set settings.cfg to %ux%u", w, h);
    } else {
        rt::log("platform: FEAR2_RESOLUTION could not write %s", path.c_str());
    }
}

void* game_main(void*) {
    rt::startup_trace("game_main.begin");
#if defined(__APPLE__)
    pthread_setname_np("game main");
#elif defined(__SWITCH__)
#else
    pthread_setname_np(pthread_self(), "game main");
#endif
    rt::install_crash_handler();
    rt::startup_trace("game_main.crash_handler.end");
    // Saves sync before the game reads them (C:\Users\Player\Documents maps into
    // the data folder). On this thread so the main thread can show a dialog.
    platform::cloud_saves_start(g_saves_dir);
    rt::startup_trace("game_main.cloud_saves.end");
    normalise_resolution(g_hw_config);
    rt::startup_trace("game_main.normalise_resolution.end");
    if (platform::metalfx_supported()) {
        read_metalfx_setting(g_hw_config);
        rt::log("metalfx: %s", platform::metalfx_enabled() ? "on" : "off");
        watch_metalfx_setting(g_hw_config);
    }
    rt::startup_trace("game_main.create_main_thread.begin");
    X86* c = rt::create_main_thread();
    rt::startup_trace("game_main.create_main_thread.end");
    rt::log("entering guest at 0x%08X", recomp_image_info.entry);
    const uint32_t r = rt::invoke(c, recomp_image_info.entry, {}, true);
    rt::log("guest entry returned %u", r);
#if defined(FEAR2_SWITCH_DXVK)
    // Other guest threads can still own graphics objects. End the process so
    // Horizon releases GPU pages, rather than chainloading over live GPU memory.
    platform::exit_process(r);
#else
    g_guest_done = true;
    std::exit(int(r));
#endif
}

// Copies everything written to stderr (our log, fatal errors with guest
// registers, DXVK) into <data>/fear2.log as well: on iOS the console is gone
// unless a debugger is attached.
void tee_stderr(const std::string& path) {
#if defined(SDL_PLATFORM_SWITCH)
    // No console and no pipes on Horizon: stderr goes straight to the file
    // (line buffered, so a crash keeps everything before it).
    std::rename(path.c_str(), (path.substr(0, path.size() - 4) + ".prev.log").c_str());
    // Allow capture snapshots through this same handle: HOS refuses a second
    // read handle while the log is open for writing.
    if (std::freopen(path.c_str(), "w+", stderr)) std::setvbuf(stderr, nullptr, _IOLBF, 0);
    return;
#endif
    int fds[2];
    const int console = dup(STDERR_FILENO);
    // Keep the previous run's log: a crash is often only looked at after a relaunch.
    std::rename(path.c_str(), (path.substr(0, path.size() - 4) + ".prev.log").c_str());
    FILE* file = std::fopen(path.c_str(), "w");
    if (!file || console < 0 || pipe(fds) != 0) return;
    dup2(fds[1], STDERR_FILENO);
    close(fds[1]);
    std::thread([in = fds[0], console, file] {
        char buf[4096];
        ssize_t n;
        while ((n = read(in, buf, sizeof buf)) > 0) {
            (void)!write(console, buf, size_t(n));
            std::fwrite(buf, 1, size_t(n), file);
            std::fflush(file);
        }
    }).detach();
}

constexpr uint32_t WM_CLOSE = 0x10, WM_ACTIVATEAPP = 0x1C, WM_ACTIVATE = 0x06;

// App lifecycle on iOS. SDL calls event watches synchronously, so the render
// thread is parked at its next Present before the app finishes going to the
// background (submitting GPU work there loses the Metal device for good).
bool SDLCALL lifecycle_watch(void*, SDL_Event* e) {
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        platform::cloud_saves_flush();
        shim::post_message(0, WM_ACTIVATE, 0, 0);
        shim::post_message(0, WM_ACTIVATEAPP, 0, 0);
        std::unique_lock lk(platform::g_bg_mu);
        platform::g_background = true;
        // A render thread busy elsewhere (loading) parks at its next Present.
        platform::g_bg_cv.wait_for(lk, std::chrono::seconds(2), [] { return platform::g_parked; });
    } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        {
            std::lock_guard lk(platform::g_bg_mu);
            platform::g_background = false;
        }
        platform::g_bg_cv.notify_all();
        shim::post_message(0, WM_ACTIVATEAPP, 1, 0);
        shim::post_message(0, WM_ACTIVATE, 1, 0);
        shim::post_message(0, 0x86, 1, 0);  // WM_NCACTIVATE
    }
    return true;
}

#if defined(__SWITCH__)
// SDL initializes HID. Read all Npad sources on the event thread so handheld,
// paired Joy-Cons and Pro controllers work without an XInput polling client.
bool controller_focus = true;
void pump_switch_keys() {
    static PadState pad{};
    static bool ready = false;
    static uint32_t last_style = ~0u;
    if (!ready) {
        padInitializeAny(&pad);
        rt::log("controller: Joy-Con controls active, automatic menu navigation");
        ready = true;
    }
    padUpdate(&pad);
    const uint32_t style = padGetStyleSet(&pad);
    if (style != last_style) {
        rt::log("controller: connected=%d styles=%08X", int(padIsConnected(&pad)), style);
        last_style = style;
    }
    bool active = controller_focus && padIsConnected(&pad);
    uint64_t buttons = active ? padGetButtons(&pad) : 0;
    auto stick = padGetStickPos(&pad, 0);
    auto aim = padGetStickPos(&pad, 1);
    const uint64_t now = SDL_GetTicks();
    static uint64_t last = now, useStart = 0;
    static bool minus = false, usingY = false;
    static bool wheel = false;
    static double fx = 0, fy = 0;
    const double dt = (now-last > 40 ? 40 : now-last) * .001;
    last = now;
    double sensitivity=1.0;
#if defined(__SWITCH2__)
    static switch_ui::Controls overlay;
    // Minus + R: quick GPU capture without opening Quick Settings. Both buttons
    // stay hidden from the game (and Minus's release action is cancelled)
    // until both are released.
    {
        static bool captureChord=false;
        constexpr uint64_t chord=HidNpadButton_Minus | HidNpadButton_R;
        if (active && (buttons & chord)==chord && !captureChord) {
            captureChord=true;
            if (shim::request_gpu_dump()) rt::log("controller: Minus+R GPU capture requested");
            else switch_ui::notice=switch_ui::Busy;
        }
        if (captureChord) {
            if (!(buttons & chord)) captureChord=false;
            buttons &= ~chord;
            minus=false;
        }
    }
    const bool plusHeld=buttons & HidNpadButton_Plus, minusHeld=buttons & HidNpadButton_Minus;
    int dir=0;
    if (buttons & HidNpadButton_Up) dir=-1;
    else if (buttons & HidNpadButton_Down) dir=1;
    else if (buttons & HidNpadButton_Left) dir=-2;
    else if (buttons & HidNpadButton_Right) dir=2;
    else if (std::max(std::abs(stick.x),std::abs(stick.y))>16000)
        dir=std::abs(stick.x)>std::abs(stick.y) ? (stick.x>0 ? 2 : -2) : (stick.y>0 ? -1 : 1);
    const bool consume=overlay.poll(now,active,plusHeld,minusHeld,!buttons && !dir,
                                    dir,buttons & HidNpadButton_A,buttons & HidNpadButton_B);
    // Defer solo Plus to release just like Minus. Either button can come first.
    static bool plusPending=false;
    buttons &= ~uint64_t(HidNpadButton_Plus);
    if (active && !consume && plusPending && !plusHeld) buttons |= HidNpadButton_Plus;
    plusPending=active && !consume && plusHeld;
    using switch_ui::tape;
    using switch_ui::InputTape;
    static int lastMode=InputTape::Idle;
    bool suppress=consume || !active;
    // Wait for release so the overlay chord always wins. Clear held
    // gameplay actions at the handoff without generating a reload or PDA.
    static bool takeControl=false;
    const bool inReplay=tape.mode==InputTape::Playing || tape.mode==InputTape::Manual;
    if (inReplay && !suppress) {
        buttons &= ~uint64_t(HidNpadButton_Minus);
        if (takeControl && !minusHeld && tape.toggleManual(now)) {
            suppress=true;
            rt::log("input-route: manual=%d route-ms=%llu",int(tape.mode==InputTape::Manual),
                    (unsigned long long)(now-tape.start));
        }
    }
    takeControl=inReplay && !suppress && minusHeld;
    if (!suppress && tape.mode!=InputTape::Idle) {
        InputTape::Sample sample{buttons,stick.x,stick.y,aim.x,aim.y,0,0};
        if (tape.tick(now,sample)) {
            buttons=sample.buttons;
            stick.x=sample.lx; stick.y=sample.ly;
            aim.x=sample.rx; aim.y=sample.ry;
        } else {
            suppress=true;
            overlay.draining=true;
        }
    } else if (!switch_ui::controllerEnabled) suppress=true;
    const int mode=tape.mode.load();
    if (lastMode!=mode) {
        rt::log("input-route: mode=%d samples=%u duration=%u result=%d",mode,
                unsigned(tape.samples.size()),tape.duration,tape.result.load());
        lastMode=mode;
    }
    switch_ui::consuming=suppress;
    if (suppress || mode==InputTape::Playing) plusPending=false;
    if (suppress) {
        active=false; buttons=0; stick={}; aim={}; minus=usingY=false;
    }
    sensitivity=switch_ui::lookScale();  // LOOK SPEED 100% = 0.75 (2026-12-24)
#else
    // Plus+Minus together: one GPU frame capture per press, hidden from the game.
    static bool capture_chord = false;
    constexpr uint64_t capture_buttons = HidNpadButton_Plus | HidNpadButton_Minus;
    if ((buttons & capture_buttons) == capture_buttons) {
        if (!capture_chord && shim::request_gpu_dump()) rt::log("controller: Plus+Minus GPU capture requested");
        capture_chord = true;
        minus = false;
    } else if (!(buttons & capture_buttons)) {
        capture_chord = false;
    }
    if (capture_chord) buttons &= ~capture_buttons;
#endif
    // One controller layout from boot. Do not let a held menu confirm turn
    // into a jump, or movement scroll through a newly opened menu.
    const bool play = active && shim::engine_pad_gameplay();
    const bool navigating = active && !play;
    static bool wasPlaying = false, stickHeld = false, centerStick = false;
    static uint64_t previous = 0, blocked = 0;
    if (play != wasPlaying) {
        static unsigned transitions = 0;
        if (active && transitions++ < 24)
            rt::log("controller: left stick now drives %s", play ? "movement" : "menu navigation");
        blocked |= previous;
        centerStick = stickHeld;
        minus = usingY = false;
        wasPlaying = play;
    }
    previous = buttons;
    blocked &= buttons;
    buttons &= ~blocked;
    stickHeld = active && (std::abs(stick.x) > 10000 || std::abs(stick.y) > 10000);
    if (!stickHeld) centerStick = false;
    if (centerStick) stick = {};
    // Minus acts once on release so the capture chord can consume the press.
    const bool held = buttons & HidNpadButton_Minus;
    buttons &= ~uint64_t(HidNpadButton_Minus);
    if (active && !held && minus) buttons |= HidNpadButton_Minus;
    minus = held;
    const bool y = play && (buttons & HidNpadButton_Y);  // Xbox X position
    if (y && !usingY) useStart = now;
    // Hold Y for Use, tap for Reload.
    const bool reload = play && usingY && !y && now-useStart < 300;
    usingY = y;
    // Xbox layout by button position: Switch B/A/Y/X sit where Xbox A/B/X/Y do;
    // L/R = LB/RB, ZL/ZR = LT/RT, Minus = View, Plus = Menu.
    struct Binding { uint64_t mask; uint32_t vk, scan; bool held = false; };
    static Binding menu[] = {
        {HidNpadButton_B | HidNpadButton_Plus, 13, 28},   // A: confirm (Enter)
        {HidNpadButton_A | HidNpadButton_Minus, 27, 1},   // B: back (Esc)
        {HidNpadButton_Y, 32, 57}, {HidNpadButton_X, 9, 15},  // X: Space, Y: Tab
    };
    // The console version's default layout (by Xbox button position), sent as
    // FEAR 2's default PC keys (Options > Controls > Key Bindings).
    static Binding gameplay[] = {
        {HidNpadButton_Plus,27,1}, {HidNpadButton_Minus,9,15},   // Menu: pause (Esc), View: PDA / player status (Tab)
        {HidNpadButton_B,32,57},                                 // A: jump (Space)
        {0,'E',18}, {0,'R',19},                                  // X: tap reload (R), hold use (E)
        {HidNpadButton_X,17,29},                                 // Y: slow-mo (Control)
        {HidNpadButton_StickL,18,56},                            // L3: sprint (Alt)
        {HidNpadButton_StickR,'C',46},                           // R3: crouch (C)
        {HidNpadButton_R,'G',34},                                // RB: grenade (G)
        {HidNpadButton_ZL,16,42},                                // LT: zoom (Shift)
        {HidNpadButton_Up,'F',33}, {HidNpadButton_Left,'X',45},  // d-pad: flashlight (F), next grenade (X)
        {HidNpadButton_Down,'Z',44},                             // d-pad down: medkit (Z); right: next weapon
        {0,'W',17}, {0,'S',31}, {0,'A',30}, {0,'D',32},          // left stick
    };
    auto update = [&](auto& keys, bool enabled, shim::EnginePadRoutes routes) {
        for (auto& k : keys) {
            const int t = k.held ? 10000 : 17000;
            bool down = buttons & k.mask;
            switch (k.vk) {
                case 'W': down |= stick.y > t; break;
                case 'S': down |= stick.y < -t; break;
                case 'A': down |= stick.x < -t; break;
                case 'D': down |= stick.x > t; break;
                case 'E': down = y && now-useStart >= 300; break;
                case 'R': down = reload; break;
            }
            down &= enabled && !routes.handles(k.vk);
            if (down != k.held) {
                if (play && k.vk == 27 && down) shim::trace_pause_text();
                shim::controller_key(k.vk, k.scan, k.held = down);
            }
        }
    };
    // Native engine gamepad (shims/input/engine_gamepad.cpp), Xbox layout by
    // position. Only retire platform events for bindings the game polls.
    shim::EnginePadRoutes routes;
    {
        static uint64_t back_until = 0;
        if (!play) back_until = 0;
        else if (buttons & HidNpadButton_Minus) back_until = now + 120;
        shim::EnginePadState pad_state;
        pad_state.connected = active;
        if (play) {
            struct Map { uint64_t sw; uint16_t xi; };
            static const Map map[] = {
                {HidNpadButton_Up, 0x0001}, {HidNpadButton_Down, 0x0002}, {HidNpadButton_Left, 0x0004},
                {HidNpadButton_Right, 0x0008}, {HidNpadButton_Plus, 0x0010}, {HidNpadButton_StickL, 0x0040},
                {HidNpadButton_StickR, 0x0080}, {HidNpadButton_L, 0x0100}, {HidNpadButton_R, 0x0200},
                {HidNpadButton_B, 0x1000}, {HidNpadButton_A, 0x2000}, {HidNpadButton_Y, 0x4000},
                {HidNpadButton_X, 0x8000},
            };
            for (const Map& m : map)
                if (buttons & m.sw) pad_state.buttons |= m.xi;
            if (now < back_until) pad_state.buttons |= 0x0020;  // Back
            pad_state.lt = (buttons & HidNpadButton_ZL) ? 1.0f : 0.0f;
            pad_state.rt = (buttons & HidNpadButton_ZR) ? 1.0f : 0.0f;
            pad_state.lx = stick.x / 32767.0f;
            pad_state.ly = stick.y / 32767.0f;
            pad_state.rx = aim.x / 32767.0f;
            pad_state.ry = aim.y / 32767.0f;
            pad_state.use = y && now-useStart >= 300;
            pad_state.reload = reload;
        } else if (navigating && (buttons & HidNpadButton_B)) {
            // The loading/continue prompt consumes the native Space binding.
            pad_state.buttons = 0x1000;
        }
        routes = shim::set_engine_pad_state(pad_state);
    }
    if (navigating && routes.handles(32)) buttons &= ~uint64_t(HidNpadButton_B);
    // Release the previous context's keys before pressing any shared keys.
    if (play) update(menu, false, {});
    update(gameplay, play, routes);
    if (!play) update(menu, navigating, {});
    // Right stick in game: FEAR 2's own Turn Left/Right and Look Up/Down actions
    // (arrow keys). They are digital, so each key is pulsed with a duty cycle
    // proportional to stick deflection (curved for fine aim); near full
    // deflection holds it. This mode is opt-in.
    {
        struct Look { uint32_t vk, scan; bool held = false; double phase = 0; };
        static Look look[4] = {{37, 0x14B}, {39, 0x14D}, {38, 0x148}, {40, 0x150}};  // left right up down
        auto duty = [](int v) {
            const int mag = v < 0 ? -v : v;
            if (mag <= 6000) return 0.0;
            const double u = std::min(1.0, (mag - 6000) / 24000.0);
            return u >= 0.98 ? 1.0 : 0.15 + 0.85 * u * u;
        };
        const double want[4] = {aim.x < 0 ? duty(aim.x) : 0.0, aim.x > 0 ? duty(aim.x) : 0.0,
                                aim.y > 0 ? duty(aim.y) : 0.0, aim.y < 0 ? duty(aim.y) : 0.0};
        for (int i = 0; i < 4; ++i) {
            Look& k = look[i];
            bool down = false;
            // Arrow-key look is the fallback; mouse look (below) is the default now
            // that the engine tracks the mouse (WM_NCACTIVATE). FEAR2_ARROW_LOOK=1 restores it.
            static const bool arrow_look = std::getenv("FEAR2_ARROW_LOOK") != nullptr;
            if (arrow_look && play && want[i] > 0) {
                // Pulse over a ~100 ms window so the game sees whole frames of each state.
                k.phase += dt * 10.0;
                if (k.phase >= 1.0) k.phase -= std::floor(k.phase);
                down = want[i] >= 1.0 || k.phase < want[i];
            } else {
                k.phase = 0;
            }
            if (down != k.held) shim::controller_key(k.vk, k.scan, k.held = down);
        }
    }
    // One direction at a time. Release before repeating so menus that
    // consume key-down edges also scroll on a held stick or D-pad.
    {
        static constexpr Binding arrows[] = {
            {HidNpadButton_Up,38,0x148}, {HidNpadButton_Down,40,0x150},
            {HidNpadButton_Left,37,0x14B}, {HidNpadButton_Right,39,0x14D}
        };
        static int direction = -1;
        static uint64_t repeat = 0;
        int nextDir = -1;
        if (navigating) {
            for (int i=0; i<4; ++i) {
                if (buttons & arrows[i].mask) { nextDir=i; break; }
            }
            const int ax=std::abs(stick.x), ay=std::abs(stick.y);
            if (nextDir < 0 && std::max(ax,ay) > (direction < 0 ? 16000 : 10000)) {
                const bool vertical = direction < 0 ? ay >= ax :
                    direction < 2 ? ay + 3500 >= ax : ay > ax + 3500;
                nextDir = vertical ? (stick.y > 0 ? 0 : 1) : (stick.x < 0 ? 2 : 3);
            }
        }
        if (nextDir != direction || (direction >= 0 && now >= repeat)) {
            if (direction >= 0) shim::controller_key(arrows[direction].vk, arrows[direction].scan, false);
            if (nextDir >= 0) {
                shim::controller_key(arrows[nextDir].vk, arrows[nextDir].scan, true);
                repeat = now + (nextDir == direction ? 145 : 380);
            }
            direction = nextDir;
        }
    }
    // Right stick drives the mouse: the menu cursor in menus, mouse
    // look in game (analog: speed grows with deflection, squared for fine aim).
    static const bool arrow_look_mode = std::getenv("FEAR2_ARROW_LOOK") != nullptr;
    const bool pointer = active && !(play && arrow_look_mode);
    const double look_scale = play ? shim::controller_look_scale() : 1.0;
    auto motion = [&](int v, double& fraction) {
        const int mag = v < 0 ? -v : v;
        if (!pointer || mag <= 5500) { fraction = 0; return 0; }
        const double u = std::min(1.0, (mag-5500)/24000.0);
        const double speed = play ? 1200.0*sensitivity : 850.0;  // pixels per second at full deflection
        // Preserve fast turns at full throw, with friction for small corrections.
        const double fine = std::clamp((1.0-u)*4.0, 0.0, 1.0);
        fraction += (v < 0 ? -1 : 1)*u*u*dt*speed*(1.0 - fine*(1.0-look_scale));
        const int delta = int(fraction);
        fraction -= delta;
        return delta;
    };
    // Diagnostic (FEAR2_TRACE_FIRE=1): each ZR press in game arms a trace of the
    // next indirect calls from game logic into the engine, to see what the
    // bullet trace returns.
    {
        static const bool trace_fire = std::getenv("FEAR2_TRACE_FIRE") != nullptr;
        static bool zr_held = false;
        const bool zr = play && (buttons & HidNpadButton_ZR);
        static int armed = 0;
        if (trace_fire && zr && !zr_held) {
            ++armed;
            if (armed <= 12) rt::log("fire: trigger press %d", armed);  // marks shots in the log
        }
        if (trace_fire) shim::install_intersect_counters();
        zr_held = zr;
    }
    const bool next = play && (buttons & HidNpadButton_Right);
    const unsigned mouse = ((buttons & HidNpadButton_ZR) && !routes.handles(1000) ? 1 : 0)
                         | ((buttons & HidNpadButton_A) && !routes.handles(1001) ? 2 : 0)
                         | ((buttons & HidNpadButton_L) && !routes.handles(1002) ? 16 : 0);
    // In menus, ZR is the left click for the menu cursor.
    const unsigned menu_mouse = (buttons & HidNpadButton_ZR) ? 1u : 0u;
    shim::controller_mouse(play ? mouse : pointer ? menu_mouse : 0, motion(aim.x,fx), motion(-aim.y,fy),
                           next && !wheel && !routes.handles(1005) ? 120 : 0);
    wheel = next;
}
#endif

void translate(const SDL_Event& e) {
    platform::touch::event(e);
    switch (e.type) {
        case SDL_EVENT_QUIT:
            shim::post_message(0, WM_CLOSE, 0, 0);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
#if defined(__SWITCH__)
            controller_focus = true;
#endif
            shim::post_message(0, WM_ACTIVATEAPP, 1, 0);
            shim::post_message(0, WM_ACTIVATE, 1, 0);
            shim::post_message(0, 0x86, 1, 0);  // WM_NCACTIVATE: re-enables the engine's mouse tracking
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
#if defined(__SWITCH__)
            controller_focus = false;
#endif
            shim::post_message(0, WM_ACTIVATE, 0, 0);
            shim::post_message(0, WM_ACTIVATEAPP, 0, 0);
            break;
        default:
            break;
    }
}

// Pipeline warm-up (third_party/patches/dxvk/0003-pipeline-warmup.patch).
// Without pipeline libraries on MoltenVK, DXVK compiles each new pipeline at
// its first draw: a stutter. DXVK records every pipeline the game uses and
// compiles the recorded ones on its worker threads at the next start. The
// app ships a shader cache and pipeline list (next to the executable, or in
// the iOS bundle); the shader cache is copied into the data directory because
// DXVK opens it read-write. This device's own recording adds to the shipped one.
void setup_pipeline_warmup(const std::string& data) {
    namespace fs = std::filesystem;
    setenv("DXVK_SHADER_CACHE_NAME", "fear2", 0);
#if !defined(SDL_PLATFORM_IOS) && !defined(SDL_PLATFORM_TVOS) && !defined(SDL_PLATFORM_VISIONOS)
    setenv("MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION", "1", 0);
#endif
    const std::string recorded = data + "/fear2.pipelines";
    std::string warmup = recorded;
    if (const char* b = SDL_GetBasePath()) {
        const std::string base = b;
        std::error_code ec;
        if (fs::exists(base + "fear2.pipelines", ec)) warmup = base + "fear2.pipelines:" + warmup;
        // Copy the shipped shader cache once per app build: the stamp is the
        // shipped file's size and time, so an update brings its new cache.
        const std::string lut = base + "fear2.dxvk.lut", bin = base + "fear2.dxvk.bin";
        if (fs::exists(lut, ec) && fs::exists(bin, ec)) {
            const std::string stamp = std::to_string(fs::file_size(lut, ec)) + " " +
                std::to_string((long long)fs::last_write_time(lut, ec).time_since_epoch().count());
            const std::string stamp_path = data + "/fear2.dxvk.stamp";
            std::string old;
            if (FILE* f = std::fopen(stamp_path.c_str(), "r")) {
                char buf[64] = {};
                if (std::fgets(buf, sizeof buf, f)) old = buf;
                std::fclose(f);
            }
            if (old != stamp) {
                bool ok = true;
                for (const std::string* src : {&bin, &lut}) {
                    const std::string dst = data + "/" + fs::path(*src).filename().string();
                    ok = ok && fs::copy_file(*src, dst + ".tmp", fs::copy_options::overwrite_existing, ec);
                    if (ok) fs::rename(dst + ".tmp", dst, ec);
                    ok = ok && !ec;
                }
                if (FILE* f = ok ? std::fopen(stamp_path.c_str(), "w") : nullptr) {
                    std::fputs(stamp.c_str(), f);
                    std::fclose(f);
                }
                std::fprintf(stderr, "pipeline warm-up: %s the shipped shader cache\n",
                             ok ? "installed" : "failed to install");
            }
        }
    }
    setenv("DXVK_PIPELINE_WARMUP", warmup.c_str(), 0);
    // DXVK_PIPELINE_RECORD= (empty) stops recording.
    setenv("DXVK_PIPELINE_RECORD", recorded.c_str(), 0);

    // DX11 path (DXMT, dxmt/0004-pipeline-warmup.patch): the same scheme. Its
    // converted-shader cache lives in the data folder (iOS may purge
    // Library/Caches); pipelines are recorded there and warmed up from the
    // shipped list plus this device's own recordings.
    const std::string dxmt_cache = data + "/dxmt";
    std::error_code ec;
    fs::create_directories(dxmt_cache, ec);
    setenv("DXMT_SHADER_CACHE_PATH", dxmt_cache.c_str(), 0);
    const std::string dxmt_recorded = data + "/fear2.dxmt-pipelines";
    std::string dxmt_warmup = dxmt_recorded;
    if (const char* b = SDL_GetBasePath()) {
        const std::string base = b;
        if (fs::exists(base + "fear2.dxmt-pipelines", ec)) dxmt_warmup = base + "fear2.dxmt-pipelines:" + dxmt_warmup;
        // The shipped converted-shader cache, installed once per app build like DXVK's.
        const std::string shipped = base + "dxmt";
        if (fs::is_directory(shipped, ec))
            for (const auto& e : fs::directory_iterator(shipped, ec)) {
                const fs::path dst = fs::path(dxmt_cache) / e.path().filename();
                const auto size = fs::file_size(e.path(), ec);
                const std::string stamp_path = dst.string() + ".stamp";
                const std::string stamp = std::to_string(size) + " " +
                    std::to_string((long long)fs::last_write_time(e.path(), ec).time_since_epoch().count());
                std::string old;
                if (FILE* f = std::fopen(stamp_path.c_str(), "r")) {
                    char buf[64] = {};
                    if (std::fgets(buf, sizeof buf, f)) old = buf;
                    std::fclose(f);
                }
                if (old == stamp) continue;
                if (fs::copy_file(e.path(), dst.string() + ".tmp", fs::copy_options::overwrite_existing, ec) && !ec) {
                    fs::rename(dst.string() + ".tmp", dst, ec);
                    if (FILE* f = !ec ? std::fopen(stamp_path.c_str(), "w") : nullptr) {
                        std::fputs(stamp.c_str(), f);
                        std::fclose(f);
                    }
                    std::fprintf(stderr, "pipeline warm-up: installed the shipped DXMT cache %s\n",
                                 dst.filename().c_str());
                }
            }
    }
    setenv("DXMT_PIPELINE_WARMUP", dxmt_warmup.c_str(), 0);
    // MetalFX on the DX11 path: DXMT's own scaler, to the window's drawable
    // size (dxmt/0005; the bridge sets the target and the on/off setting).
    if (platform::metalfx_supported()) setenv("DXMT_METALFX_SPATIAL_NATIVE", "1", 0);
    setenv("DXMT_PIPELINE_RECORD", dxmt_recorded.c_str(), 0);
}

}  // namespace

#if defined(SDL_PLATFORM_SWITCH)
// Everything lives on the SD card: the game in sdmc:/switch/fear2/FEAR 2, our
// data (log, saves, settings) in sdmc:/switch/fear2.
#if defined(__SWITCH2__)
constexpr const char* kSwitchDataDir = "sdmc:/switch/fear2";
#elif defined(FEAR2_SWITCH_DXVK)
constexpr const char* kSwitchDataDir = "sdmc:/switch/fear2-dx11";
#else
constexpr const char* kSwitchDataDir = "sdmc:/switch/fear2";
#endif
#endif

#if defined(FEAR2_SWITCH_DXVK)
namespace switch_platform { bool check_c11_abis(); int run_dx11_preflight(); void start_dx11_startup_watchdog(); }
#endif

int main(int argc, char** argv) {
    std::string dir;
    if (const char* e = std::getenv("FEAR2_GAME_DIR")) dir = e;
    for (int i = 1; i + 1 < argc; ++i)
        if (!std::strcmp(argv[i], "--game")) dir = argv[++i];
#if defined(SDL_PLATFORM_SWITCH)
    if (!switch_platform::check_launch_mode()) return 1;
    setenv("FEAR2_DATA_DIR", kSwitchDataDir, 0);
    // No environment on Horizon: <data>/env.txt holds KEY=VALUE lines (the debug
    // switches: FEAR2_COUNT_CALLS=1, FEAR2_LOG_LOCKS=1, ...).
    if (std::FILE* f = std::fopen((std::string(kSwitchDataDir) + "/env.txt").c_str(), "r")) {
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            std::string l = line;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
            const size_t eq = l.find('=');
            if (l.empty() || l[0] == '#' || eq == std::string::npos) continue;
            setenv(l.substr(0, eq).c_str(), l.substr(eq + 1).c_str(), 1);
        }
        std::fclose(f);
    }
#if defined(__SWITCH2__)
    switch_ui::load();
#endif
    if (dir.empty()) {
#if defined(FEAR2_SWITCH_DXVK)
        dir = "sdmc:/switch/fear2/FEAR 2";
#else
        dir = std::string(kSwitchDataDir) + "/FEAR 2";
#endif
        if (!std::filesystem::exists(dir + "/FEAR2.exe")) {
            switch_platform::report_missing_game(dir);
            return 2;
        }
    }
#elif defined(SDL_PLATFORM_ANDROID)
    // Private app storage has stable POSIX ownership. Shell-created external
    // directories can remain inaccessible under Android scoped-storage rules.
    const char* internal = SDL_GetAndroidInternalStoragePath();
    if (!internal) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FEAR 2", "App storage is unavailable.", nullptr);
        return 2;
    }
    const std::string storage = internal;
    const std::string android_data = storage + "/FEAR2Data";
    std::error_code storage_error;
    std::filesystem::create_directories(android_data, storage_error);
    if (storage_error) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FEAR 2", storage_error.message().c_str(), nullptr);
        return 2;
    }
    setenv("FEAR2_DATA_DIR", android_data.c_str(), 1);
    if (dir.empty()) dir = storage + "/FEAR 2";
    if (!std::filesystem::exists(dir + "/FEAR2.exe", storage_error)) {
        const std::string message = "Use the installation helper to copy your PC game's FEAR 2 folder, including FEAR2.exe, to:\n\n" + dir + "\n\nThen reopen FEAR 2. Touch controls are available when no gamepad, keyboard or mouse is connected.";
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "FEAR 2: game data missing", message.c_str(), nullptr);
        return 2;
    }
    setenv("FEAR2_DX11_FRESH_EXPOSURE", "1", 0);
    setenv("FEAR2_DX11_ASYNC_EXPOSURE", "1", 0);
    setenv("DXVK_HUD", "fps,compiler", 0);
    // Qualcomm's Android compositor can retain a MAILBOX frame for tens of
    // seconds (SF-BufferCheck / QTI frame early check) even while Vulkan
    // presents keep succeeding. Use FIFO independently of the PC game's
    // default sync interval. External DXVK_CONFIG can override this default.
    setenv("DXVK_CONFIG", "dxgi.syncInterval = 1", 0);
#elif defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_TVOS) || defined(SDL_PLATFORM_VISIONOS)
    // The game data is copied into the app's Documents folder (Finder or the
    // Files app): either the "FEAR 2" folder itself or its contents.
    if (dir.empty())
        if (const char* docs = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS)) {
            for (std::string d : {std::string(docs) + "FEAR 2", std::string(docs)})
                if (std::filesystem::exists(d + "/FEAR2.exe")) {
                    dir = d;
                    break;
                }
            if (dir.empty()) {
                // The Files app lists an app's folder only once Documents holds
                // something: leave the instructions there.
                if (FILE* f = std::fopen((std::string(docs) + "put your game here.txt").c_str(), "w")) {
                    std::fputs("Copy the \"FEAR 2\" game folder (the one with FEAR2.exe) into this folder, "
                               "then start FEAR 2 again. Saves sync through iCloud.\n", f);
                    std::fclose(f);
                }
                const std::string msg = "Copy the \"FEAR 2\" game folder (the one with FEAR2.exe) into this app's "
                                        "Documents with Finder or the Files app, then start the app again.\n\n" +
                                        std::string(docs);
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "FEAR 2: game data missing", msg.c_str(), nullptr);
                return 2;
            }
        }
#else
    // macOS without --game (the .app): "FEAR 2" next to the app, the folder chosen
    // last time, or a folder picker; the choice is remembered.
    if (dir.empty()) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const std::string data_dir = std::getenv("FEAR2_DATA_DIR") ? std::getenv("FEAR2_DATA_DIR")
                                     : std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") +
                                           "/Library/Application Support/Fear2Recomp";
        const std::string saved = data_dir + "/game_dir.txt";
        auto valid = [&](const std::string& d) { return !d.empty() && fs::exists(d + "/FEAR2.exe", ec); };
        if (const char* b = SDL_GetBasePath()) {
            // Contents/Resources/ inside the .app; the folder that holds the .app.
            for (const fs::path& p : {fs::path(b) / "../../../FEAR 2", fs::path(b) / "FEAR 2"})
                if (valid(p.lexically_normal().string())) {
                    dir = p.lexically_normal().string();
                    break;
                }
        }
        if (dir.empty())
            if (FILE* f = std::fopen(saved.c_str(), "r")) {
                char buf[4096] = {};
                if (std::fgets(buf, sizeof buf, f)) {
                    std::string d = buf;
                    while (!d.empty() && (d.back() == '\n' || d.back() == '\r')) d.pop_back();
                    if (valid(d)) dir = d;
                }
                std::fclose(f);
            }
        while (dir.empty()) {
            std::string picked;
            if (!platform::choose_folder("Select the FEAR 2 game folder (the one with FEAR2.exe)", picked)) {
                std::fprintf(stderr, "usage: %s --game <folder with FEAR2.exe>\n", argv[0]);
                return 2;
            }
            if (valid(picked)) {
                dir = picked;
                fs::create_directories(data_dir, ec);
                if (FILE* f = std::fopen(saved.c_str(), "w")) {
                    std::fputs(dir.c_str(), f);
                    std::fclose(f);
                }
            }
        }
    }
#endif
    if (dir.empty()) {
        std::fprintf(stderr, "usage: %s --game <folder with FEAR2.exe>\n", argv[0]);
        return 2;
    }
    rt::set_game_dir(dir);
    rt::install_crash_handler();

    // DXVK native needs to know its window system. Its log and caches, and our
    // discovery log, go to the data directory: the process chdirs into the game
    // folder, which must stay untouched.
    setenv("DXVK_WSI_DRIVER", "SDL3", 0);
    std::string data;
    {
        if (const char* e = std::getenv("FEAR2_DATA_DIR")) data = e;
        else if (const char* h = std::getenv("HOME")) data = std::string(h) + "/Library/Application Support/Fear2Recomp";
        else data = ".";
        std::error_code ec;
        std::filesystem::create_directories(data, ec);
        setenv("DXVK_LOG_PATH", data.c_str(), 0);
        // Defaults to $HOME/.cache, which is not writable on iOS (HOME is the container root).
        setenv("DXVK_SHADER_CACHE_PATH", data.c_str(), 0);
#if defined(FEAR2_SWITCH_DXVK)
        const std::string mesa_cache = data + "/mesa-cache";
        std::filesystem::create_directories(mesa_cache, ec);
        setenv("MESA_SHADER_CACHE_DIR", mesa_cache.c_str(), 0);
#if defined(__SWITCH2__)
        rt::log("Switch 2: Direct3D 11 -> DXVK -> OunceVK");
#else
        rt::log("Switch prototype: Direct3D 11 -> DXVK -> NVK (separate data directory)");
#endif
#endif
        rt::set_discovery_log(data + "/recomp_discovered.txt");
        tee_stderr(data + "/fear2.log");
#if defined(__SWITCH2__)
        switch_platform::boost_cpu_clock();
#endif
#if defined(FEAR2_SWITCH_DXVK)
        if (!switch_platform::check_c11_abis()) {
            rt::log("Stopping before GPU initialization: C11 ABI self-check failed");
            return 1;
        }
#endif
        platform::metalfx_init();
        // FEAR2_PROFILE=1, or a file named "profile" in the data folder (iOS has no environment).
        if (std::getenv("FEAR2_PROFILE") || std::filesystem::exists(data + "/profile")) rt::start_profiler();
        setup_pipeline_warmup(data);
#if defined(__SWITCH2__)
        // DXVK's native core query reports one CPU here, so new pipelines
        // compiled on a single worker. Default to three (DXVK runs them at the
        // lowest priority). FEAR2_DXVK_COMPILER_THREADS=1..6 overrides, 0 leaves
        // DXVK's own choice; an explicit DXVK_CONFIG in env.txt wins.
        if (!std::getenv("DXVK_CONFIG")) {
            int threads = 3;
            if (const char* e = std::getenv("FEAR2_DXVK_COMPILER_THREADS"))
                threads = std::clamp(std::atoi(e), 0, 6);
            if (threads > 0) {
                const std::string conf = "dxvk.numCompilerThreads = " + std::to_string(threads);
                setenv("DXVK_CONFIG", conf.c_str(), 1);
                rt::log("Switch 2: DXVK compiler threads requested: %d", threads);
            }
        }
#endif
    }
    // SDL's GameController (MFi) driver reports some pads (Backbone One) as
    // connected but never delivers their input. Without it, Xbox/PlayStation/
    // Switch pads still use SDL's HIDAPI drivers and others use IOKit HID with
    // the gamecontrollerdb.txt mappings below. FEAR2_JOYSTICK_MFI=1 restores it.
#if defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_TVOS) || defined(SDL_PLATFORM_VISIONOS)
    // On iOS GameController (MFi) is the only way controllers reach an app.
    SDL_SetHint(SDL_HINT_JOYSTICK_MFI, "1");
#else
    SDL_SetHint(SDL_HINT_JOYSTICK_MFI, std::getenv("FEAR2_JOYSTICK_MFI") ? "1" : "0");
#endif
#if defined(SDL_PLATFORM_SWITCH)
    // The D3D9-on-deko3d device owns the NWindow's buffers: SDL must not put an EGL surface on it.
    SDL_SetHint("SDL_SWITCH_NATIVE_WINDOW", "1");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
#if defined(FEAR2_SWITCH_DXVK)
    if (const char* test = std::getenv("FEAR2_DX11_PREFLIGHT_ONLY"); test && std::strcmp(test, "0")) {
        // Keep game pipeline replay and HUD draws out of the isolated GPU test.
        setenv("DXVK_PIPELINE_WARMUP", "", 1);
        setenv("DXVK_PIPELINE_RECORD", "", 1);
        setenv("DXVK_SHADER_CACHE_NAME", "preflight", 1);
        setenv("DXVK_HUD", "", 1);
        return switch_platform::run_dx11_preflight();
    }
#endif
    SDL_AddEventWatch(lifecycle_watch, nullptr);
    platform::set_app_icon(dir + "/fear2.ico");
    // Community mappings shipped next to the executable, then optional user
    // additions in the data directory (later entries override earlier ones).
    // The Switch's own controllers need none (SDL's Switch joystick driver).
#if !defined(SDL_PLATFORM_SWITCH)
    if (const char* base = SDL_GetBasePath()) {
        const std::string db = std::string(base) + "gamecontrollerdb.txt";
        const int n = SDL_AddGamepadMappingsFromFile(db.c_str());
        if (n < 0) rt::log("gamepad mappings: cannot load %s: %s", db.c_str(), SDL_GetError());
        else rt::log("gamepad mappings: %d from %s", n, db.c_str());
    }
#endif
    if (std::filesystem::exists(data + "/gamecontrollerdb.txt"))
        SDL_AddGamepadMappingsFromFile((data + "/gamecontrollerdb.txt").c_str());

    g_saves_dir = data + "/C/Users/Player/Documents/My Games/FEAR2/savegame";
#if defined(FEAR2_SWITCH_DXVK)
    vfs::set_save_dir("sdmc:/switch/fear2/C/Users/Player/Documents/My Games/FEAR2/savegame");
    g_saves_dir = vfs::save_dir();
    rt::log("Switch DX11: shared saves at %s", vfs::save_dir().c_str());
#endif
    g_hw_config = data + "/C/Users/Player/Documents/My Games/FEAR2/hardwaresettings/hardware_settings_config.xml";
    apply_resolution_override(data + "/C/Users/Player/Documents/WBGames/FEAR2/settings.cfg");

    rt::startup_trace("startup.guest-memory.begin");
    if (!rt::mem_init()) return 1;
    rt::startup_trace("startup.guest-memory.end");
    std::string err;
    if (!rt::load_image(dir + "/FEAR2.exe", err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    // Lithtech engine satellite DLLs FEAR2.exe calls into directly. LTMemory.dll
    // and StringEditRuntime.dll must be the offline-rebased copies (see
    // tools/scripts/pe_rebase.py and HANDOVER.md) -- their stock files share
    // GameDatabase.dll's 0x10000000 base and cannot load at the address the
    // lifted code was generated for. Loading before link_cross_module_imports()
    // makes every module's exports resolvable regardless of load order.
    if (!rt::load_module(dir + "/GameDatabase.dll", rt::gamedatabase_module(), err) ||
        !rt::load_module(dir + "/ltmemory.rebased.dll", rt::ltmemory_module(), err) ||
        !rt::load_module(dir + "/stringeditruntime.rebased.dll", rt::stringeditruntime_module(), err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    rt::link_cross_module_imports(rt::main_module());
    rt::reserve_lazy_module_ranges();
    shim::install_engine_gamepad();
    if (chdir(dir.c_str()) != 0) rt::log("warning: cannot chdir to %s", dir.c_str());
#if defined(SDL_PLATFORM_SWITCH)
    switch_platform::install_resolution_restrictions();
    rt::startup_trace("main.resolution_restrictions.end");
    switch_platform::install_worker_topology();
    rt::startup_trace("main.worker_topology.end");
#endif
    shim::install_resolution_labels();
    rt::startup_trace("main.resolution_labels.end");
    shim::install_menu_patches(platform::metalfx_supported());
    rt::startup_trace("main.menu_patches.end");
    shim::install_global_stubs();
    rt::startup_trace("main.global_stubs.end");

#if defined(FEAR2_SWITCH_DXVK)
    switch_platform::start_dx11_startup_watchdog();
    rt::startup_trace("main.startup_watchdog.end");
#endif
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    // Guest call depth nests host frames. Horizon commits the whole stack up front.
#if defined(SDL_PLATFORM_SWITCH)
    pthread_attr_setstacksize(&attr, 64u << 20);
#else
    pthread_attr_setstacksize(&attr, 256u << 20);
#endif
    pthread_t th;
    rt::startup_trace("main.pthread_create.begin");
    pthread_create(&th, &attr, game_main, nullptr);
    rt::startup_trace("main.pthread_create.end");

    // Main thread: pump events (this also runs SDL_RunOnMainThread callbacks).
    while (!g_guest_done) {
        platform::touch::update();
#if defined(__SWITCH__)
        pump_switch_keys();
#endif
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 10)) {
            translate(e);
            while (SDL_PollEvent(&e)) translate(e);
        }
    }
    return 0;
}
