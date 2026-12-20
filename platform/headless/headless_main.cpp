// Headless debug harness: the same boot sequence as platform/sdl/sdl_main.cpp
// (mem_init -> load the exe + 3 satellite DLLs -> link cross-module imports
// -> create the main guest thread -> enter the guest entry point), but with
// no SDL, no window, no renderer and no audio device -- just enough to run
// FEAR2's lifted code natively under a real debugger (gdb/lldb) while
// bringing it up. Deliberately not a real platform: cosmetic steps the real
// target does (resolution labels, menu patches, cloud saves, MetalFX) are
// skipped outright rather than stubbed, since none of them affect whether
// the guest code runs correctly.
#include <process.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "recomp/host.h"

namespace rt {
namespace {
std::string g_game_dir;
}
std::string game_dir() { return g_game_dir; }
void set_game_dir(const std::string& d) { g_game_dir = d; }
}  // namespace rt

namespace {

// _beginthreadex, not pthread_create (winpthreads' emulation): a thread it
// creates skips the UCRT's own per-thread setup that libstdc++'s runtime
// support (exception unwinding, std::mutex/std::map internals) depends on --
// harmless-looking on the surface, but corrupts state the moment any shim
// here touches a global STL container from that thread, e.g. the registry
// map in shims/misc/misc.cpp (null `this` inside std::map::operator[]).
unsigned __stdcall game_main(void*) {
    rt::install_crash_handler();
    // This thread skipped the UCRT per-thread setup the comment above
    // describes; thread_local LookupCache* in dispatch.cpp can read back
    // live-but-garbage instead of null as a result (confirmed: dispatching
    // through a correctly-resolved import thunk address still landed inside
    // an unrelated host shim). Force it to a known state explicitly rather
    // than trusting TLS zero-init on this thread.
    rt::reset_lookup_cache_for_current_thread();
    X86* c = rt::create_main_thread();
    rt::log("entering guest at 0x%08X", recomp_image_info.entry);
    const uint32_t r = rt::invoke(c, recomp_image_info.entry, {}, true);
    rt::log("guest entry returned %u", r);
    std::exit(int(r));
}

}  // namespace

int main(int argc, char** argv) {
    std::string dir;
    if (const char* e = std::getenv("FEAR2_GAME_DIR")) dir = e;
    for (int i = 1; i + 1 < argc; ++i)
        if (!std::strcmp(argv[i], "--game")) dir = argv[++i];
    if (dir.empty()) {
        std::fprintf(stderr, "usage: %s --game <folder with FEAR2.exe>\n", argv[0]);
        return 2;
    }
    rt::set_game_dir(dir);
    rt::install_crash_handler();
    rt::set_discovery_log(dir + "/recomp_discovered.txt");

    if (!rt::mem_init()) return 1;
    std::string err;
    if (!rt::load_image(dir + "/FEAR2.exe", err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    if (!rt::load_module(dir + "/GameDatabase.dll", rt::gamedatabase_module(), err) ||
        !rt::load_module(dir + "/ltmemory.rebased.dll", rt::ltmemory_module(), err) ||
        !rt::load_module(dir + "/stringeditruntime.rebased.dll", rt::stringeditruntime_module(), err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    rt::link_cross_module_imports(rt::main_module());
    rt::reserve_lazy_module_ranges();

    std::error_code ec;
    std::filesystem::current_path(dir, ec);
    if (ec) rt::log("warning: cannot chdir to %s", dir.c_str());

    // Guest call depth nests host frames: a large stack, same as the real
    // target, run on its own thread rather than the small default main-thread
    // stack (so this works the same whether run directly or under a debugger).
    const uintptr_t th = _beginthreadex(nullptr, 256u << 20, game_main, nullptr, 0, nullptr);
    if (!th) {
        std::fprintf(stderr, "error: cannot create guest thread\n");
        return 1;
    }
    WaitForSingleObject(reinterpret_cast<HANDLE>(th), INFINITE);
    CloseHandle(reinterpret_cast<HANDLE>(th));
    return 0;
}
