# Status

Target executable: `FEAR2.exe` (Steam release), SHA-256 of the shipped file
`168bd3172ece5c83bfd7d2f4621add597db3556acd6d9abf9fad2ae8db509c0e`.

**The shipped `FEAR2.exe` is wrapped in Steam's DRM stub (SteamStub) and must be
unwrapped before analysis or lifting.** It carries a `.bind` section (352 KB)
and its declared `.text` (2,537,689 bytes) is encrypted/compressed in the file
(byte entropy ~7.83/8.0, one solid high-entropy run from just past the header).
Unwrapped with Steamless (github.com/atom0s/Steamless), SHA-256
`bf3f9efe3d193154b12035a9f9c318ae8f776f4717922d949a0ae92c1cebf86c`,
6 sections (the `.bind` section is gone). Always lift the unwrapped copy,
named `FEAR2.exe.unpacked.exe` here. This is a one-time manual step per game
copy; it is not part of the build and is not automated (see HANDOVER.md).

The engine (Lithtech Jupiter EX) splits across four statically linked native
x86 PE modules, plus two modules loaded dynamically at startup:

| Module | Functions | Jump tables | Coverage | Unimplemented sites |
|---|---|---|---|---|
| `FEAR2.exe` (unwrapped) | 17,837 | 133 | 100.00% | 137 |
| `GameDatabase.dll` | 738 | 2 | 99.97% | 0 |
| `LTMemory.dll` | 197 | 0 | 99.95% | 0 |
| `StringEditRuntime.dll` | 107 | 2 | 100.00% | 0 |

`FEAR2.exe` imports each satellite DLL's single factory export
(`GetIDatabaseMgr`, `GetILTMemory`, `GetIStringEditMgr`-style COM-ish
interfaces) directly; these are not Windows/middleware imports to shim, they
are more guest code that needs lifting and linking into the same runtime.
`Game/GameClient.dll`, `Game/GameServer.dll` and `Game/ClientFX.fxd` are also
lifted and resolved through the dynamic `LoadLibraryA` path. All seven modules
are wired into the runtime. See HANDOVER.md for their bases.

## Milestones (current as of 2026-12-20)

| # | Milestone | State |
|---|---|---|
| 1 | Unwrap DRM, PE loader, analysis report | Done |
| 2 | Full lift to C (all 7 modules) | Done |
| 3 | Multi-module runtime (one guest address space, cross-module calls, lazy `LoadLibraryA` modules) | Done, confirmed on hardware |
| 4 | CRT and engine startup, D3D9 device | Done |
| 5 | Frontend: menus render, audio, input, Bink video | Done |
| 6 | Playable level on Switch 2 | Done (2026-12-18): Interval 01 onward, combat, physics, saves and controller all work |
| 7 | Sustained 30 FPS | In progress: about 30–35 FPS at 2560x1440 internal, with dips in heavy combat and about 180 ms checkpoint hitches |
| 8 | Visual parity | In progress: lighting too dark/red, motion blur stopgap, depth-bias leak, bullet-hole texture (HANDOVER.md "Open issues") |

Everything below this point is the bring-up history up to the first playable
build. It is kept for the reasoning and root causes, so some "current status"
and "next steps" notes in it are superseded. The hardware-test log after that
point is in [DEVLOG.md](DEVLOG.md).

# Bring-up history

## D3DX effect bring-up (2026-12-17)

The first hardware test of the effect changes reaches the first
`D3DXCreateEffect` call at guest time 432.104 seconds. The run continues to
590.185 seconds without a FATAL, draw, or Present record; D3D9 device creation
succeeds. The first compiled effect is `ambientocclusion.fxo`. A desktop D3DX
9.40 probe confirmed that its compiled blob contains 11 parameters and two
techniques (`id0200`, `id0201`), each with one pass.

The old effect shim discarded this metadata, returned a single fake handle
for every parameter/technique, and zeroed parameter descriptions. It now reads
the compiled effect's parameter and technique records, exposes separate
handles and real descriptors, and retains default values for supported
parameter get/set calls. A pass-state/resource parser now also associates each
pass with its own vertex and pixel shader objects. This matters for this
effect: technique `id0200` uses a 208-byte vertex shader, while `id0201` uses a
different 1,728-byte vertex shader. The previous blob scan selected the latter
for both techniques, so `id0200` could not render correctly. The shim now
creates the shader pair for each pass and binds the pair belonging to the
active pass. It also applies this effect's alpha blend states, binds the depth
texture and sampler settings, and uploads effect parameters to shader constant
registers using each shader's CTAB data. The vertex shader reads
`k_mModelObjectNodes` and the pixel shader reads `k_vHalfViewPlane`. Matrix
setters now trim and pack each incoming 4x4 matrix to the 3x4 layout the AO
vertex shader declares, including arrays and transpose variants.

The hardware log for build SHA-256
`e6f35c8cc0acf2ba58a380b1403fc85e2ef282d8b02fc3bd7708503d65faeea9` reports
`parsed=0 params/0 techniques` for the first eight effects. That means the
new metadata, pass-specific shaders, sampler settings, and CTAB constant
uploads were not active; the shim fell back to its prior shader-blob scan.
The copied effect data is complete, so the next step is to identify the
parser's exact rejection point.

The diagnostic run reported `fail=22@+0x0` on all first eight effects. The
asset's header bytes are `01 09 FF FE`, so the little-endian word is
`0xFEFF0901`; the parser had checked the byte-swapped value. That check is now
corrected, with the byte order documented next to it.

The same log contains 674,733 timestamped runtime records and is 71.2 MB.
`RECOMP_TRACE=1` logs every imported shim call; before the first effect it
logged about 199,000 `_stricmp` calls and 177,000 `memcpy` calls. This is a
large avoidable logging load during startup. Shim tracing now activates only
when the value is exactly `1`, and the staged `env.txt` sets it to `0`. The
rebuilt NRO combines this with the corrected effect header check and retains
the focused D3DX diagnostics. The staged NRO has SHA-256
`1da3efd983622b026b40e33a80d0411973c2498aed493374a5f26a006e2354f7`.

The trace-disabled hardware run confirms the startup reduction: all eight
effects parse by 1.35 seconds, and the first D3D `Present` occurs at 3.32
seconds. This is a Present call, not yet confirmation of a visible game
frame. The first run stopped on missing `kernel32!GetTempPathA`; after adding
`GetTempPathA` and `GetTempFileNameA`, the next run passed that path and
stopped on `msvcr80!_CIatan2` in GameClient. The `_CIatan2` x87 helper is now
implemented. The next NRO is staged with `RECOMP_TRACE=0` and has SHA-256
`cf524e47b8e4a18b763e7991336b563ad92d4cecdbf1c5437093842d9f6fe531`.

The next trace-disabled run cleared `_CIatan2`, parsed all eight effects, and
reached the first D3D Present at 3.31 seconds. It then stopped at
`ole32!CoInitializeEx` from `0x00608DC7`. That startup path immediately uses
XAudio2 2.3 and DirectSound8 COM instances, so the generic class-not-registered
fallback would have produced the next null-object failure. The ole32 shim now
returns COM initialization success and activates those exact audio classes.
XAudio2 reports a stereo 48 kHz device and creates no-op voice objects;
DirectSound initialization and window cooperation succeed, while sound-buffer
creation reports unsupported. Those COM audio paths still do not produce
sound; this removed their startup failure so rendering initialization can
continue.

The updated NRO has SHA-256
`1a1857092a83fef4859d2d6ad0d42d3e2e8f6ea7c43953cdfa4ea7595a623065`.
Hardware validation of the COM path and visible output is still pending.

The next hardware run passed COM startup and the XAudio2/DirectSound setup. It
again parsed all eight effects and reached first D3D Present at 3.31 seconds,
then stopped at missing `x3daudio1_5!X3DAudioInitialize` from `0x00608ED7`.
The call uses a 5.1 channel mask, a 300-unit speed of sound, and a 20-byte
guest handle. Both imported functions, `X3DAudioInitialize` and
`X3DAudioCalculate`, now have a fallback: initialization stores the channel
configuration, and calculation fills the requested channel matrix and neutral
DSP defaults. The new NRO has SHA-256
`6239d473a5f48027eceb64ecb304354b566b9145a19877215d114f36d456dcfd`.
The XAudio2 and DirectSound outputs remain silent stubs, so the immediate goal
for this run is to advance the renderer past the audio initialization path.

The latest test log came from that exact NRO. It now passes X3DAudio, creates
the XAudio worker, initializes the D3D9 swapchain, and reaches one `Present`
with no fatal or missing-import error. There are still no D3D draw calls, and
OpenAL has not opened a device, so neither a game frame nor audible output is
confirmed. DXVK's warning for state 26 was initially misidentified; the D3D9
enum defines it as `DITHERENABLE`. It is now an explicit no-op for FEAR2's
8-bit-per-channel color path, and is not evidence for the no-draw condition.
A consolidated build is being prepared with this warning cleanup and opt-in
Present/thread/infinite-wait logging for the next hardware run.

## First hardware boot attempt (2026-12-15)

Ran on real Switch 2 hardware. All four modules loaded correctly (CPU clock
boost, 4 GiB guest memory window, SHA-256/base checks all passed for
FEAR2.exe + the 3 satellite DLLs) -- the multi-module design works on real
hardware, not just at link time. It got as far as `link_cross_module_imports()`
and stopped there: `GameDatabase.dll!LTGetIDatabaseMgr` and
`LTMemory.dll!GetILTMemory` both resolved to a real export address but
`lookup()` found no lifted function there.

Root cause: a DLL's own exports are only ever called from *outside* the
module (another lifted module's cross-module import, or the host) --
nothing inside that module's own code references them the way an ordinary
internal function gets found (a call site, a relocation, at worst the gap
scan). Without explicitly seeding the export addresses as discovery entry
points, the recompiler had no reason to treat them as separate functions,
so each landed inside a gap assigned to neither itself nor a neighbor.
Fixed in `tools/recomp/main.cpp`: every PE export address is now added to
`DiscoveryConfig::extra_entries` unconditionally (not just `--module` DLLs,
though that's the only case that matters so far). All three satellite DLLs
re-lifted at 100.00% coverage with their export addresses now present as
real function-table entries, and the game rebuilt. Not yet tested again on
hardware.

## CRT startup bring-up, one hardware test at a time (2026-12-15)

With module loading and cross-module linking both confirmed working on
hardware, the remaining distance to "guest entry returns" turned out to be a
long chain of small, independent bugs, each found by the same loop: run on
hardware, read whatever log survived, fix exactly that, rebuild, retry. Nine
rounds so far, in order:

1. **DiRT 2-specific resolution-label hook.** `shims/d3d9/bridge.cpp`'s
   `install_resolution_labels_impl()` read a *hardcoded DiRT 2 vtable address*
   (`kResLabelSlot = 0x0131B6C0`, reverse-engineered from DiRT 2's own
   binary) completely unconditionally, before any game code ran. FEAR2.exe's
   image is only ~0x374000 bytes; that address is unmapped guest memory, so
   the read faulted on the very first frame. Disabled (logs and returns) until
   FEAR2 has its own equivalent identified -- this is cosmetic only (a
   render-scale suffix on resolution menu entries).
2. **`msvcr80.dll!_initterm`/`_initterm_e` missing.** Standard MSVC CRT
   startup: walks a table of guest cdecl function pointers between two
   bounds, calling each (`_initterm_e` stops and propagates the first nonzero
   return). New `shims/msvcrt/crt_init.cpp`.
3. **`__set_app_type` missing.** Records console (1) vs GUI (2) for other CRT
   internals' own behavior; nothing here reads it back, so a no-op.
4. **`_encode_pointer`/`_decode_pointer` missing.** XORs a pointer with a
   process cookie so a stored function pointer (exception chains, atexit
   tables) isn't a bare writable target for a buffer overflow. We don't need
   the real protection; identity passthrough is correct as long as both
   agree (same simplification Wine's CRT shims use).
5. **`__p__fmode`/`__p__commode` missing.** Return a pointer to the CRT's
   internal default-file-mode/malloc-compatibility-mode globals. Our own
   kernel32/file.cpp shims handle file I/O directly and never consult these;
   a stable heap-allocated guest cell is enough.
6. **`RECOMP_TRACE` env var silently did nothing on Switch.** Found while
   trying to get a call trace for the *next* silent stop: `shim::g_trace` was
   a plain global initialized from `getenv("RECOMP_TRACE")` at C++
   static-init time, which runs *before* `main()` -- but on Switch there is no
   real OS environment to inherit a var from; every debug switch
   (`FEAR2_SWITCH_PARALLEL_JOBS` etc.) only exists because `main()` itself
   parses `sdmc:/switch/fear2/env.txt` and calls `setenv()`, well after
   static init has already run. Changed to a function with a function-local
   static (lazy, first-use-initialized) in `shims/core.cpp`/`shim.h`, so it's
   read after `env.txt` is parsed. Worth checking for the same bug in any
   other `getenv()`-backed global on this platform.
7. **`__setusermatherr`/`_configthreadlocale` missing.** Found by disassembling
   past the last known-good call site (`recomp disasm`) once `RECOMP_TRACE`
   started working but the trace still stopped at the same point --
   both turned out to be behind an already-initialized guard check in this
   exact build and are never actually called, so these two shims (safe
   no-ops; we don't raise math exceptions or implement per-thread locale
   behavior) turned out not to matter for this crash, but are real and worth
   keeping.
8. **The actual blocker: `__libnx_exception_handler` never fires on this
   homebrew environment.** Added a raw, signal-safe write (same mechanism as
   `startup_trace`, not `fprintf`) at the very top of the handler to rule out
   a buffered-output problem; still zero output, for two different confirmed
   hard faults in a row. Kaihen (the Switch 2 homebrew loader in use here,
   not Atmosphère) apparently does not route CPU exceptions through libnx's
   exception vector the way classic Switch 1 homebrew does -- any hard fault
   is just silent process termination, kernel-side, with no opportunity for
   *any* user-mode handler (ours or a hypothetical default one) to run.
   **Conclusion: crash dumps are not a usable diagnostic on this setup.**
   Static analysis (disassembling forward from the last known-good log line)
   is the only way to find these. `rt::startup_trace` checkpoints sprinkled
   through `sdl_main.cpp`'s startup path remain useful for narrowing down
   *which stretch of code* a silent stop falls in, before reaching for
   `recomp disasm`.
9. **`_adjust_fdiv` treated as a callable import when it's a data variable.**
   The actual cause of the long silent stop right after `__p__commode`.
   MSVC CRT startup has `mov eax, [iat_slot]; mov eax, [eax]` -- reading the
   IAT slot's *stored value* directly as a pointer, no call instruction
   anywhere. `_adjust_fdiv` is a plain `int` (legacy Pentium FDIV-bug
   compensation flag) exported from msvcr80.dll like any other symbol, not a
   function. Every other import's IAT slot holds a dispatch *thunk* -- a
   logical key our function lookup recognizes, backed by no real memory at
   all -- so treating this one the same way means the game dereferences an
   address in the unbacked thunk region and faults on an ordinary memory
   read, not through anything we could shim or log. New
   `data_import_value()` in `runtime/src/loader.cpp`: a small,
   name-matched list of known non-callable imports that get a real
   heap-allocated guest cell in their IAT slot instead of a thunk. So far
   only `_adjust_fdiv` (value 0: no compensation needed on any CPU built
   after 1994, which describes literally everything this runs on); add more
   entries here if another one turns up.

Each of these was found with the exact same loop, which is worth restating
since it'll keep being the way forward: `RECOMP_TRACE=1` in
`sdmc:/switch/fear2/env.txt` logs every shim call with its return address;
when the trace (or a `startup_trace` checkpoint) stops advancing with no
`FATAL` line, `recomp disasm <unwrapped exe> <addr> <count>` on the last
known-good return address shows what runs next in plain x86, cross-reference
any `call [iat]`/direct-call target against `generated/src/imports.c` or
`generated/analysis.md`, and reason about it from there -- same as how the
resolution-label and `_adjust_fdiv` bugs were actually found. No source for
FEAR2 exists; this is the only way in.

## Past CRT startup, into the game's own WinMain and window creation (2026-12-15)

Continuing the same hardware-test loop past the "CRT startup bring-up" section
above. The CRT startup chain (`_initterm_e`, `_decode_pointer`, `_onexit`,
`__getmainargs`, ...) now completes cleanly on hardware every run; the
interesting bugs have moved on to three different kinds of problem:

**The cross-module factory calls were never actually wired up.** Despite the
"First hardware boot attempt" fix (export-seeding in the lifter) and
`link_cross_module_imports()` existing, `GameDatabase.dll!LTGetIDatabaseMgr`
and `LTMemory.dll!GetILTMemory` still faulted as missing imports the moment
the game actually called them. Root cause: `link_cross_module_imports()`
only ever rewrites what an IAT slot's *thunk* dispatches to, but the lifter
generates a **direct call to the weak-stub symbol** for these two exports
(`imp_ltmemory__GetILTMemory__YAPAVILTMemory__XZ(c)` baked straight into
`generated/src/gen_0004.c`, the exact same shape as an ordinary Win32
import) -- the IAT slot's value is never read at the call site at all, so
patching it is a no-op. Fixed with two strong symbol overrides in
`runtime/src/modules.cpp` (`resolve_factory()` + the two `extern "C"`
functions), resolving the target module's lifted address once (lazily) and
invoking it with `rt::invoke`, exactly the way a host-side shim calls back
into guest code. `link_cross_module_imports()` and its IAT-thunk patching
are kept for whichever imports *do* go through an IAT slot dynamically, but
these two specific exports needed this instead.

**A second and third "data import" bug, same class as `_adjust_fdiv`.**
After the factory fix, execution reached FEAR2.exe's own `WinMain`-calling
trampoline and stopped silently again (no FATAL, exact same stopping point
every run despite an unrelated fix in between -- the giveaway that the real
cause was earlier than suspected). Disassembling forward found **two more
msvcr80.dll symbols read as data, not called as functions**: `__argc`/
`__argv` (`mov edx,[iat]; push [edx]`) and `_acmdln` (same shape, the raw
command-line string `char*`). Both fixed the same way as `_adjust_fdiv`:
`runtime/src/loader.cpp`'s `data_import_value()` now also covers these,
backed by `rt::guest_argv()`/`rt::guest_acmdln()` (a single shared
`{"FEAR2.exe", NULL}` argv and "FEAR2.exe" string -- `__getmainargs`'s
shim uses the same `rt::guest_argv()` now too, so every way the game asks
for its own command line agrees). **Any future silent stop that recurs
identically across an unrelated fix is worth re-checking for this exact
pattern first** -- a direct `mov reg,[iat]` with no `call` nearby, not a
`call [iat]` or a direct call to an `imp_*` symbol.

**Past that: a long, ordinary tail of missing CRT/Win32 imports**, each
found and fixed in one hardware-test round: `_lock`/`_unlock` (real
`std::recursive_mutex` per lock number, `shims/msvcrt/crt_init.cpp`),
`__dllonexit` (same no-op rationale as `_onexit`), `malloc`/`free`/`calloc`/
`realloc` (new `shims/msvcrt/heap.cpp`, backed by the real guest heap --
LTMemory.dll bootstraps its own pools through these), `strcpy_s`/
`strncpy_s` (the latter actually exercised with the `_TRUNCATE` sentinel,
not just the plain bounded case -- new `shims/msvcrt/string.cpp`), `memset`/
`memcpy`/`memmove`, `_ismbblead` (always false: single-byte codepage only),
`strncmp`/`_stricmp`/`_strnicmp`, `winmm.dll!timeBeginPeriod`/
`timeEndPeriod` (no-ops, `shims/misc/misc.cpp`), `user32.dll!RegisterClassA`/
`RegisterClassW` (the pre-"Ex" API -- WNDCLASS has the same fields as
WNDCLASSEX minus the leading `cbSize`, so reusing `register_class()`'s
existing WNDCLASSEX-offset logic via a `wc-4` pointer-shift trick avoided
duplicating it; see `register_class_plain()` in `shims/user32/user32.cpp`),
and `GetDesktopWindow` (a fixed pseudo-handle, `kDesktopHwnd = 0xFFFF0000`,
well outside the real window-handle allocation range).

**Current status**: just past `GetDesktopWindow`, inside FEAR2.exe's own
window-setup code following a successful `RegisterClassW`. Milestone 4
(headless boot to main loop) is close -- this is the game's actual engine
init now, not CRT boilerplate, so the next phase after window creation
settles is likely D3D9/device init, which will probably surface a
different kind of problem (real device/resource bugs, not just missing
shims) rather than this same mechanical loop.

## Native Windows headless debug harness (2026-12-15)

A new build target, `fear2_headless` (`-DFEAR2_HEADLESS=ON`), runs FEAR2's
lifted code natively on Windows under a real debugger instead of a Switch
hardware round-trip, for bugs that don't need the real renderer/audio/window
(exactly the CRT/Win32-import bring-up phase this whole session has been
doing). Added because a `wsock32.dll` ordinal (#115) showed up with genuinely
ambiguous calling-convention evidence from disassembly alone, where guessing
wrong risked a subtly broken networking behavior rather than an obvious
crash -- the kind of case where seeing it actually run is worth having.

**What it is**: `platform/headless/{headless_main.cpp,headless_platform.cpp}`
reproduce `platform/sdl/sdl_main.cpp`'s boot sequence (`mem_init` -> load the
exe + 3 satellite DLLs -> `link_cross_module_imports` -> `create_main_thread`
-> enter the guest) with no SDL/DXVK/OpenAL at all -- `platform::` is a
no-op stub, and the CMake target only compiles a safe subset of shims
(`core`, `vfs`, `kernel32/{sync,memory,process,locale}`, `user32`,
`misc/{misc,steam}`, `ws2_32`, `msvcrt/*`; **not** `kernel32/file.cpp`,
d3d9/d3d11/audio/input/video, since those need the real deps this harness
deliberately has none of). Built via the project's own MSYS2 install
(`.fear2-tools/msys64`, `ucrt64` compiler) with
`cmake -S . -B build/headless -G Ninja -DFEAR2_HEADLESS=ON -DCMAKE_BUILD_TYPE=Debug`.

**Porting notes** (every one found by just trying to compile/link and fixing
what broke, in order): `runtime/src/memory.cpp` needed a real `_WIN32`
branch (`VirtualAlloc`/`VirtualProtect` in place of `mmap`/`mprotect` --
MinGW has no `sys/mman.h`); `seh.h`'s `RECOMP_SETJMP`/`RECOMP_LONGJMP` needed
a `_WIN32` case (MinGW has no `_setjmp`/`_longjmp`); `cpu.cpp`/`watch.cpp`'s
POSIX backtrace (`execinfo.h`) and signal-based crash handler
(`sigaction`/`sigaltstack`) are `_WIN32`-excluded outright, since this
harness is meant to run under a real debugger, which intercepts the
exception before any handler here would; new `shims/win_compat.h` supplies
`localtime_r`/`gmtime_r`/`mkdir` (MinGW only has the `_s`/1-arg Windows
forms); `ws2_32.cpp` needed `<winsock2.h>`/`<ws2tcpip.h>` in place of
`<arpa/inet.h>`/`<sys/socket.h>`, plus `#undef`ing a long list of
`winerror.h` macros (`ERROR_SUCCESS` etc., and `SOCKET_ERROR`) that collide
with identically-named constants `shim.h` already declares for the *guest's*
Win32 emulation.

**The two hardest bugs, worth remembering if this is extended**: (1) GNU
ld's strict single left-to-right pass could not resolve the existing
mutual dependency between `recomp_runtime` and `fear2_gen`/the satellite
modules -- the project already has the fix for this exact problem on the
Switch target (`platform/switch/switch.cmake`'s `$<LINK_GROUP:RESCAN,...>`
wrapping all of them in one `--start-group`/`--end-group`), just needed as
a sibling fear2_headless does not take this. (2) `WIN32`/`MINGW` both read
**false** in CMake here, because launching cmake from inside MSYS2's own
bash sets `CMAKE_SYSTEM_NAME=MSYS`, not `Windows`, even with the real
`ucrt64` MinGW compiler doing the actual compiling -- any future
`if(WIN32)`/`if(MINGW)` guard in this project's CMake will silently never
fire when configured this way; the `_WIN32` *preprocessor* macro inside
actual C/C++ source is unaffected and was never the problem. Static-linked
the MinGW runtime (`-static -static-libgcc -static-libstdc++`) since the
exe otherwise depends on `libstdc++-6.dll` etc. being on `PATH`
(`STATUS_DLL_NOT_FOUND`, 0xC0000135) for a plain run outside this project's
own build shell.

**Current status**: builds and runs, reaching the exact same point as every
hardware test (`entering guest at 0x00652ED8`), then crashes with a real,
debuggable `SIGSEGV` -- but inside **host-side** C++ (`std::map<std::string,
(anonymous namespace)::Key>` construction in `shims/misc/misc.cpp`'s
registry code, `this=0x2d0`). That address is a 32-bit-sized, tiny value --
the signature of a *guest* memory address being used where a *host* C++
object pointer was expected, not a bug in the game's own lifted code. Likely
a thread-local-storage or static-initialization timing issue specific to
running the guest thread via a raw `pthread_create` in this new native
harness (not present in the Switch/sdl_main.cpp path), not yet root-caused.
**Next step**: get a backtrace with full locals (`gdb -ex run -ex 'bt full'`,
installed via `pacman -S mingw-w64-ucrt-x86_64-gdb` in the project's MSYS2)
to find what's actually being passed as that `this` pointer and trace it
back to whichever shim call provided it.

## Two more bugs found and fixed via the headless harness (2026-12-16)

**`dispatch.cpp`'s `thread_local LookupCache* g_cache`** read back
live-but-garbage (non-null, wrong contents) instead of null on the headless
harness's `_beginthreadex`-created guest thread specifically -- the same TLS
bug class the comment above already suspected, now confirmed: dispatching
through a *correctly resolved* import thunk address still landed inside an
unrelated host shim, because the stale cache slot was read before ever being
written on this thread. Fixed with a new `rt::reset_lookup_cache_for_current_thread()`
(`runtime/src/dispatch.cpp`/`host.h`), called from `headless_main.cpp`'s
`game_main()` right after `create_main_thread()`, forcing the pointer to a
known state explicitly rather than trusting TLS zero-init on this thread.
Switch is unaffected (different thread-creation path entirely). With this
fix the harness gets much further (through ltmemory.dll's own first-ever
lazy static init) before hitting a second, still-unresolved, narrower
headless-only dispatch oddity in that same area (a `_decode_pointer` call
that lands inside `_initterm`'s compiled code per the debugger, despite
`g_thunks` demonstrably holding the correct address-to-function mapping) --
not root-caused, and not worth more time: confirmed via diagnostic prints
not to be a registration or lookup-table bug, and confirmed on real hardware
to not matter (hardware gets much further than this point unaffected).

**`shims/frontend/menu_patch.cpp`'s `ensure_client_shell_created`** was
hooked onto *every* call to `imp_msvcr80__initterm`, but `_initterm` isn't
FEAR2.exe-exclusive -- `ltmemory.dll` (and any other satellite DLL with its
own C++ global initializers) calls it too, the first time anything reaches
it. Since `f_0040BDA0` (what this hook runs) allocates through FEAR2.exe's
custom allocator, which itself calls into `ltmemory.dll`'s exported
`ILTMemory` to do the actual allocation, an unconditional re-run here,
triggered from *inside* ltmemory.dll's own first-ever lazy static-init
(reached via that same allocation call), re-enters the same allocation path
before ltmemory finishes setting itself up. Fixed with a one-shot `static
bool done` guard. Real but didn't change the hardware crash point at all
(diffed two consecutive hardware logs byte-for-byte past timestamps) --
apparently harmless on Switch's own thread/stack timing, worth keeping
regardless.

## The actual silent-crash root cause (2026-12-16)

Found via a new, reusable diagnostic: `recomp_diag_u32(tag, a, b)`
(`runtime/include/recomp/ops.h` declares it, `runtime/src/dispatch.cpp`
defines it as a thin wrapper over `rt::log`) is callable from generated C,
unlike `rt::log` itself (C++-namespaced). Temporarily sprinkled into
`recomp_call` and by hand-editing specific generated functions for a few
hardware round-trips (reverted after use -- generated files get overwritten
on the next lift anyway), this narrowed the long-standing silent
stop-dead-after-`RegOpenKeyExA`-with-no-FATAL point (see "CRT startup
bring-up" above) to one exact call: `f_0060ABEC`'s `gethostname(buf, 257)`
via `wsock32.dll` ordinal 115 (`shims/ws2_32/ws2_32.cpp`).

The ordinal's calling convention was correctly identified as `gethostname`
by disassembly in an earlier session, but the shim read its two stdcall
args backwards. The call site (`0060ABF5: push eax(buf)` then
`0060ABF6: push 0x101`) pushes the buffer *before* the length, so the
length -- not the buffer -- ends up closest to the return address, i.e. in
`a[0]`; the buffer is in `a[1]`. The shim did `copy_out(a[0], a[1], ...)`,
i.e. `copy_out(dst=257, cap=buf, ...)`: a write to guest address `0x101`,
an unmapped low address, silently hard-faulting with nothing to catch it
(see "this environment never invokes the libnx exception handler" above) --
exactly the observed symptom. Fixed by swapping to `copy_out(a[1], a[0], ...)`.
Awaiting the next hardware test to confirm the game gets past this point.

## Clean boot and exit on real hardware (2026-12-16)

After the `wsock32` ordinal-115 fix above, the rest of this session's hardware
rounds were a fast, mechanical loop of one missing CRT/Win32 import at a
time, each confirmed fixed by the next hardware test before moving to the
next: `_aligned_malloc`/`_aligned_free` (shims/msvcrt/heap.cpp, a uniform
over-allocate-plus-header scheme so `_aligned_free` has one way to recover
the real block regardless of what alignment its matching `_aligned_malloc`
used), `_vsnprintf_s` (shims/msvcrt/string.cpp, via a new
`recomp_diag_u32` -- callable from generated C, unlike `rt::log` -- used only
transiently during the hunt for this and the gethostname bug, then reverted
everywhere except its own definition, which stays as a reusable hook for
next time), `_findfirst64`/`_findnext64`/`_findclose` (shims/kernel32/file.cpp,
reusing the existing `FindFirstFileA` directory-listing code with a new
`struct __finddata64_t` output layout), `GetPrivateProfileStringW`
(shims/kernel32/file.cpp, a small hand-rolled `[section]`/`key=value` INI
reader), `_vsnwprintf_s` (needed its own `guest_wformat` in
shims/guest_printf.h -- MSVC's wide formatters flip which of %s/%S means
wide vs. narrow relative to the narrow ones), `wcscpy_s`/`wcsncpy_s`/`wcsstr`
(shims/msvcrt/string.cpp, wide counterparts of the already-implemented
narrow ones), `WTSUnRegisterSessionNotification` (shims/misc/misc.cpp, the
paired cleanup for the already-stubbed `WTSRegisterSessionNotification`),
and finally `exit` (shims/kernel32/process.cpp, CDECL `msvcr80.dll!exit`
doing exactly what `ExitProcess` already does -- nothing here ever registers
an atexit handler that would make the difference matter).

**The run now goes end to end with zero crashes and zero missing imports**:
CRT startup, WinMain, window creation, engine init, `GameClient.dll` (never
statically imported -- see the "Known future gap" note up top) failing to
`LoadLibraryA` exactly as expected, a real on-screen `MessageBoxW` reporting
it, then a fully clean shutdown (`CoUninitialize`, handle close, `exit(0)`,
`platform: clean application exit`). The next real milestone is lifting
`Game/GameClient.dll` itself so the run reaches the main loop instead of
this error path.

## First successful build (2026-12-15)

`FEAR2.nro` and `build/package/switch2/FEAR2-switch2.zip` built and linked
successfully end to end: full Switch 2 toolchain setup (separate MSYS2 +
devkitA64 + libounce/OunceVK), all third-party libraries (SDL3, OpenAL,
ogg, vorbis, ffmpeg/Bink, DXVK), the lifted FEAR2.exe plus all three
satellite DLLs, every shim, and the multi-module runtime all compiled and
linked into one real NRO. **Never run on hardware or any emulator** --
compiling and linking is not booting; see HANDOVER.md for the untested
deployment steps and what to expect at first launch (very likely an early
crash or hang, same as DiRT 2's own bring-up needed many iterations past
this exact point).

Getting here needed a long chain of environment and build-system fixes,
none specific to FEAR2's own game logic: CRLF line-ending corruption from
an earlier bulk rename pass, several distinct POSIX-vs-Windows path bugs
(ninja, meson, pkgconf, GNU ar's MRI format all handle -- or mishandle --
paths differently; this project's folder happens to have spaces in it,
which surfaced all of them), a DiRT2-specific resolution-patch build step
removed as inapplicable, and a few files copied into the project after an
earlier rename pass that still carried old "dirt2"-prefixed names instead
of "fear2" (one in a DXVK patch, requiring a DXVK rebuild to fix properly
rather than just patching around it in the shim). Full detail in HANDOVER.md.

## Multi-module runtime (milestone 3)

Dirt-2-Recomp's runtime only ever loaded one PE image; FEAR2.exe needs four
loaded into the same guest address space, with the three satellite DLLs'
exported factory functions called directly instead of through a host shim.
Design and implementation:

- **Base collision.** `GameDatabase.dll`, `LTMemory.dll` and
  `StringEditRuntime.dll` all declare the same preferred ImageBase
  (`0x10000000`) on disk. `tools/scripts/pe_rebase.py` applies each DLL's own
  base-relocation table (standard `IMAGE_REL_BASED_HIGHLOW` loader behavior,
  done once, offline) to move it to a fixed, non-overlapping base before it is
  lifted: `GameDatabase.dll` keeps `0x10000000`, `LTMemory.dll` moves to
  `0x10100000`, `StringEditRuntime.dll` to `0x10200000`. Verified by
  re-running `recomp analyze` on each rebased copy: identical function/jump
  table/coverage numbers, confirming the relocation patch didn't corrupt
  anything, just moved it. The main exe's own dynamic heap allocator already
  only searches `[0x02000000, 0x7FFE0000)` (`runtime/src/memory.cpp`), comfortably
  clear of this range, and fixed-address `vm_alloc()` reservations (what
  loading an image does) are already recorded in `g_regions` before any
  dynamic allocation can run, so the heap correctly treats all four modules'
  address ranges as occupied once they're loaded at startup.
- **Per-module generated symbols.** `recomp lift` gained `--module <name>`
  (`tools/recomp/main.cpp`, `codegen/lifter.{h,cpp}`): without it, the
  generated globals keep their original unsuffixed names
  (`recomp_fn_table`, `recomp_import_table`, `recomp_image_info` — the main
  exe, zero behavior change from Dirt-2-Recomp); with it, every one gets a
  `_<name>` suffix so four lifted images can link into one binary without
  colliding. Function-level symbols (`f_<addr>`) never collide, since the
  four modules occupy disjoint address ranges by construction.
- **PE export parsing.** `tools/recomp/pe/pe_image.{h,cpp}` gained export
  directory parsing (it previously only needed imports, relocations and TLS —
  no project before this one ever lifted a DLL). `recomp lift --module <name>`
  now also emits `recomp_export_table_<name>` when the image has exports, each
  entry a `(name, ordinal, lifted address)` triple a caller's import can
  resolve against.
- **Module registry.** `runtime/include/recomp/host.h` adds a `RecompModule`
  descriptor (image info + fn table + import table + export table) and
  `register_module()`/`find_module()`/`load_module()`. `runtime/src/dispatch.cpp`'s
  address→function lookup now finds which registered module's (disjoint)
  address range contains a target before binary-searching that module's own
  function table, instead of assuming a single global table.
- **Cross-module import linking.** `runtime/src/modules.cpp` (deliberately
  **not** part of the `recomp_runtime` library — see its header comment: it
  externs all three satellite DLLs' suffixed globals unconditionally, so it
  only builds once all three are lifted, keeping the lifter tests and the
  Switch 2 probe buildable with zero game code) declares the three DLLs'
  `RecompModule`s and implements `link_cross_module_imports()`: for every
  import of a loaded module whose DLL name matches another loaded module,
  looks up the matching export by name/ordinal and re-points that import's
  already-assigned IAT thunk at the export's own lifted function — not at a
  host shim. Each loaded satellite DLL's import thunks still get unique
  addresses across modules (`alloc_import_thunks()` in dispatch.cpp hands out
  non-overlapping thunk-slot ranges per `load_module()` call; the previous
  single-module `thunk_for_import(index)` would have silently aliased two
  different modules' import #5 onto the same thunk address).
- **Startup wiring.** `platform/sdl/sdl_main.cpp` loads `FEAR2.exe`, then
  `GameDatabase.dll`, `ltmemory.rebased.dll`, `stringeditruntime.rebased.dll`
  (the rebased copies, not the stock files — their SHA-256 and base no longer
  match what was lifted), then calls `link_cross_module_imports()` once before
  entering the guest.
- **CMake.** The top-level `CMakeLists.txt` builds each satellite DLL's
  `generated-modules/<name>/sources.txt` into its own static library when
  present, plus `fear2_modules` (modules.cpp) once all three exist;
  `platform/switch/switch.cmake` adds them to the existing GNU ld `RESCAN`
  link group (the lifted code and the runtime already call each other
  circularly; now every satellite library does too).

**Verification so far:** `pacman -S msys/gcc` (devkitPro's MSYS2 only ships
`msys`/`dkp-libs`/`dkp-windows` by default — no `mingw-w64-ucrt-x86_64-*`
packages, so this is the native MSYS POSIX-layer compiler, unrelated to the
devkitA64 ARM64 cross-compiler the real build uses) then
`g++ -std=c++20 -Iruntime/include -fsyntax-only -Wall -Wextra runtime/src/{dispatch,loader,modules}.cpp`:
all three compile with zero warnings or errors. The other `runtime/src/*.cpp`
files (unmodified) fail under this same check with missing `execinfo.h`,
`_longjmp`, `getpagesize`, `pthread_setname_np` — expected, since they target
Horizon/macOS/Linux libc specifically and were never meant to compile against
MSYS's generic POSIX layer; not a regression.

**Still not done:** an actual link, let alone a boot. That needs the full
separate MSYS2 install `docs/SWITCH2.md` describes
(`%USERPROFILE%/.dirt2-tools/msys64`-equivalent, not devkitPro's bundled
one: `ucrt64` gcc/ninja/meson/glslang/pkgconf), then
`tools/scripts/build_deps.sh switch2` and `build_switch2.sh libraries` to
get SDL3/OpenAL/DXVK built, before `cmake --preset switch2` can produce a
real `fear2.elf` to check the new multi-module loading path end to end.

## Analysis results (milestone 1), `FEAR2.exe` only

**Functions:** 17,837 total. 9,517 seeded by calls, 6,661 by relocations, 1,700
by gap scan; 1,663 unreferenced (dead code, kept under `--include-dead`).

**Coverage:** 100.00% of `.text` (76 bytes unclaimed).

**Jump tables:** 133 resolved, 2,003 entries.

**Instruction mix:** 833,020 unique instructions. Base x86 711,878, x87 77,055,
SSE 44,019, MMX 59, SSE2 8, PAUSE 1. No GFWL; Steamworks (`steam_api.dll`,
4 imports) instead. No DirectInput/XInput imports — input is read through raw
Win32 messages/`GetAsyncKeyState`-style calls, to be confirmed once the input
call sites are read. `X3DAudio1_5.dll` for positional audio instead of
OpenAL/Rapture3D directly; the underlying device interface (DirectSound8 via
`ole32.dll` `CoCreateInstance`, or a static import we haven't matched yet) is
still to be identified. `WSOCK32.dll` (legacy Winsock 1.1 surface, 29 imports)
instead of `ws2_32.dll`.

## Lift results (milestone 2)

- `FEAR2.exe`: 17,837 functions, 1,011,204 instructions, 60 C files, lifted in
  ~11s on this host.
- 137 unimplemented sites. The large majority are BCD/privileged opcodes
  (`in`, `out`, `aam`, `aad`, `aas`, `aaa`, `das`, `daa`, `arpl`, `cli`, `sti`,
  `enter`, `les`, `insb`/`insd`/`outsb`/`outsd`, `salc`, `bound`) that a
  32-bit Windows D3D9 game would never execute for real — almost certainly
  gap-scan false positives over padding/data, the same pattern DiRT 2 saw.
  **The real gap is MMX**: `movq` (39 sites), `pcmpgtw` (8), `paddw` (6),
  `pand` (2), `psubw` (2) are not yet implemented by this lifter (inherited
  from Dirt-2-Recomp, which barely touched MMX). These need
  `tools/recomp/codegen/` support before any function that hits them can run.
  Until then, any MMX-using function will abort at runtime with an
  `unimplemented` trap — need to determine whether these sites are live code
  or also gap-scan noise before prioritizing the lifter work.
- The three satellite DLLs lift with **zero** unimplemented sites (22,003 /
  3,446 / 2,744 instructions respectively).

## Next steps

1. Decide whether the 137 unimplemented sites in `FEAR2.exe` are reachable
   (`RECOMP_PROBE`, or just try booting and see what the runtime's
   `unknown target`/unimplemented-trap log reports) before spending time
   implementing MMX lifting that might never execute.
2. Design multi-module guest loading in `runtime/`: each of the 4 images
   needs its own base address and relocation pass, and calls from
   `FEAR2.exe` into the satellite DLLs' exported factories need to resolve to
   the lifted function directly (same mechanism as an intra-image call, just
   crossing an image boundary) instead of a host-side IAT shim.
3. Identify the real audio path (X3DAudio + DirectSound8-via-COM, or
   something else) by reading the call sites around the `X3DAudio1_5.dll`
   imports and any `CoCreateInstance` calls near `ole32.dll`.
4. Write `shims/steam_api/` (stub out Steamworks the way DiRT 2 stubs GFWL)
   and `shims/wsock32/` (adapt the existing `ws2_32.cpp` pattern to the
   Winsock 1.1 surface FEAR2 actually imports).
5. Confirm the input path (no DirectInput/XInput imports) by reading
   `USER32.dll` import call sites (`GetAsyncKeyState`, raw window messages).
