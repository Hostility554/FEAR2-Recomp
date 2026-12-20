// FEAR 2's own menu/options data patching (equivalent to Dirt-2-Recomp's
// menu_patch.cpp, which rewrote DiRT2's options/state binary formats) hasn't
// been written yet -- those formats are specific to each game's engine and
// FEAR2's (Lithtech Jupiter EX) haven't been reverse-engineered. Stubbed so
// platform/sdl/sdl_main.cpp's startup calls have something to link against.
// Not Switch-specific: platform::metalfx_supported() already returns false
// there (MetalFX is Apple-only), so neither is ever actually invoked on this
// platform -- the linker still needs the symbols to exist, unconditionally.
#include <string>

#include "../shim.h"

namespace shim {

void install_menu_patches(bool /*metalfx_row*/) {}

// -1: "no setting on disk" (the caller's `if (on >= 0)` then leaves
// platform::metalfx_enabled() at its default rather than changing it).
int read_metalfx_setting(const std::string& /*path*/) { return -1; }

namespace {

// FEAR2.exe's own global at 0x6F6E54 (read in WinMain's settings-path probing,
// generated/src/gen_0014.c, as `ecx = [0x6F6E54]; eax = [ecx]; call [eax+N]`
// -- a C++ object pointer dereferenced for its vtable) is never written by
// any code we lift: not the main exe, not GameDatabase/LTMemory/StringEdit-
// Runtime. On real Windows something else (a static global's constructor, or
// a lazy-init path through a DLL we don't yet emulate) must set it up before
// WinMain reaches this code; here it stays zeroed, so `eax = [ecx]` reads
// guest address 0, which faults -- a silent crash on Kaihen, confirmed on
// hardware (SD card's settings.cfg/display.cfg directory-vs-file mismatch
// ruled out first; the crash point was identical before and after that fix).
// Every call site matches a "look up something by name, NULL/false means not
// found" shape and already branches on that outcome, so a fake object whose
// vtable methods always report "not found" is a safe, low-risk substitute
// for whatever real manager this was meant to be -- confirmed by searching
// every occurrence of 0x6F6E54 (22 across the whole lifted codebase, all
// reads) for every vtable offset ever actually called: only +0x08 (thiscall,
// 2 stack args, bool return, `test al,al`) and +0x14 (thiscall, 1 stack arg,
// pointer/int return compared against 0) are used.
extern "C" void fail_1arg_thunk(X86* c) {
    rt::log("DIAG fail_1arg_thunk: ret=%08X arg0=%08X", rd32(c->esp), rd32(c->esp + 4));
    c->eax = 0;
    c->esp += 4 + 4;  // return address + the one pushed arg
}

extern "C" void fail_2arg_thunk(X86* c) {
    rt::log("DIAG fail_2arg_thunk: ret=%08X arg0=%08X arg1=%08X", rd32(c->esp), rd32(c->esp + 4), rd32(c->esp + 8));
    c->eax = 0;
    c->esp += 4 + 8;  // return address + the two pushed args
}

// Never observed called; a safe 0-arg fallback for any vtable slot besides
// +0x08/+0x14 that isn't actually reached.
extern "C" void fail_0arg_thunk(X86* c) {
    c->eax = 0;
    c->esp += 4;
}

}  // namespace

// FEAR2.exe's own f_0040BDA0 (0x40BDA0) allocates and constructs the real
// object WinMain's settings-path code (generated/src/gen_0014.c) expects at
// the global pointer 0x6ECCA0 -- but f_0040BDA0 is only ever called from
// deep inside that same settings-path code, well *after* the code's own
// first read of 0x6ECCA0 (as the `this` for a thiscall into f_0040AEC6,
// which dereferences members through it). On real Windows something must
// run f_0040BDA0 earlier; here nothing does, so that first read sees NULL
// and the dereference faults a few calls deep -- another instance of the
// 0x6F6E54 bug class, but this object has a real constructor we can just
// run early instead of faking. Invoking it needs a valid guest stack (for
// the push/call/restore in rt::invoke) and the game's own global C/C++
// initializers to have already run (its allocator/constructor chain likely
// depends on them), so it runs from msvcr80's _initterm shim below -- the
// last point mainCRTStartup reaches, on this build, after both the
// _initterm_e and _initterm tables finish and before WinMain -- rather
// than from install_global_stubs() (called before any guest thread exists).
void ensure_client_shell_created(X86* c) {
    // msvcr80's _initterm shim calls this unconditionally, but _initterm
    // itself isn't FEAR2.exe-exclusive: ltmemory.dll (and any other satellite
    // DLL with its own C++ global initializers) calls it too, for its own
    // init table, the first time anything reaches it. f_0040BDA0 allocates
    // through FEAR2.exe's custom allocator, which itself calls into
    // ltmemory.dll's exported ILTMemory to do the actual allocation -- so an
    // unconditional re-run here, triggered from *inside* ltmemory.dll's own
    // first-ever lazy static-init (reached via that same allocation call),
    // re-enters this same allocation path before ltmemory finishes setting
    // itself up, corrupting the guest stack (observed on the headless
    // harness: c->esp reads back near 0 a few frames later). Once is
    // correct and sufficient -- f_0040BDA0 only ever needs to run for
    // FEAR2.exe's own first _initterm call.
    static bool done = false;
    if (done) return;
    done = true;
    rt::invoke(c, 0x0040BDA0u, {}, false);
}

void install_global_stubs() {
    const uint32_t vtbl = rt::heap_alloc(6 * 4, true);
    const uint32_t f0 = rt::alloc_thunk(fail_0arg_thunk);
    const uint32_t f_2arg = rt::alloc_thunk(fail_2arg_thunk);
    const uint32_t f_1arg = rt::alloc_thunk(fail_1arg_thunk);
    wr32(vtbl + 0x00, f0);
    wr32(vtbl + 0x04, f0);
    wr32(vtbl + 0x08, f_2arg);
    wr32(vtbl + 0x0C, f0);
    wr32(vtbl + 0x10, f0);
    wr32(vtbl + 0x14, f_1arg);

    const uint32_t obj = rt::heap_alloc(4, true);
    wr32(obj, vtbl);
    wr32(0x6F6E54u, obj);
    rt::log("DIAG install_global_stubs: vtbl=%08X f0=%08X f_2arg=%08X f_1arg=%08X obj=%08X readback_obj=%08X readback_vtbl14=%08X",
            vtbl, f0, f_2arg, f_1arg, obj, rd32(0x6F6E54u), rd32(vtbl + 0x14));
}

}  // namespace shim
