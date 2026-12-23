# Handover

Static recompilation of F.E.A.R. 2: Project Origin (Steam, PC) to native
ARM64 for Nintendo Switch 2 homebrew, following the Dirt-2-Recomp pattern
(static x86->C lift, Win32/D3D9 shims, DXVK on OunceVK/NVK). See
`.claude/skills/game-recomp` for the general methodology this is based on,
and `docs/STATUS.md` for current milestone state.

## Critical: the shipped exe is DRM-wrapped

`FEAR2.exe` as installed carries Valve's SteamStub DRM wrapper (a `.bind`
section + encrypted `.text`). **Never point the lifter at the shipped file.**
Unwrap it once with Steamless (github.com/atom0s/Steamless) and use the
resulting `FEAR2.exe.unpacked.exe`. This is a manual, per-copy step the user
runs themselves (third-party binary execution against the user's own game
file is not something this assistant automates) — it is not part of any
build script here. If you are picking this project back up and `recomp
analyze` reports low coverage with a nonsensical instruction mix (lots of
`in`/`out`/`arpl`/`pushad`-style opcodes at near-uniform frequency), that is
this exact problem recurring, not a lifter regression.

## What's different from Dirt-2-Recomp

This project was forked from Dirt-2-Recomp (copied: `tools/recomp`,
`runtime/`, generic `shims/` and `platform/sdl`+`switch`+`switch2`,
`CMakeLists.txt`/presets). Dropped: Apple/Android/iOS platform code and
docs (out of scope — Switch 2 is the only target), the GFWL (`xlive`) shim,
the `menu_patch`/`envmap_list` DiRT2-specific hooks.

- **Four native modules, not one.** `FEAR2.exe` plus `GameDatabase.dll`,
  `LTMemory.dll`, `StringEditRuntime.dll` (Lithtech engine satellites,
  each a tiny factory-function module). All four lift cleanly (see
  STATUS.md) but the runtime has no concept yet of more than one guest
  image — this is new work.
- **Steamworks, not GFWL**: `steam_api.dll`, 4 imports. Likely just needs
  offline stubs like the DiRT 2 `xlive.cpp` shim, probably simpler (no
  xlive-style session/matchmaking surface).
- **`X3DAudio1_5.dll`, not OpenAL/Rapture3D directly.** Audio backend not
  yet identified — need to find whether it rides on DirectSound8 (likely via
  `CoCreateInstance` through `ole32.dll` rather than a static `dsound.dll`
  import) or something else.
- **`WSOCK32.dll` (Winsock 1.1), not `ws2_32.dll`.** The inherited
  `shims/ws2_32/ws2_32.cpp` targets the newer API; needs adapting.
- **No DirectInput/XInput imports at all.** Input is presumably raw Win32
  messages / `GetAsyncKeyState`; the inherited `shims/input/dinput8.cpp` and
  `xinput.cpp` may end up unused.
- Entries/hooks config (`tools/recomp/config/{entries,hooks}.txt`) was reset
  to empty — DiRT 2's hex addresses are meaningless for this binary. Expect
  to repopulate `entries.txt` from `recomp_discovered.txt` misses once the
  game actually boots under the runtime, same as DiRT 2 did.

## Build environment (this machine)

Windows, with `C:\devkitPro` already holding `devkitA64` and `libounce`
(the Switch 2 "ounce-sdk") from the prior DiRT 2 build. **devkitPro's own
bundled MSYS2 (`C:\devkitPro\msys2`) only has the `msys`/`dkp-libs`/`dkp-windows`
repos configured** — there is no `mingw-w64-ucrt-x86_64-*` anything there, so
`pacman -S mingw-w64-ucrt-x86_64-gcc` (etc.) fails with "target not found".
The actual Switch 2 game/library build needs a **separate, full** MSYS2
install (what `docs/SWITCH2.md` calls `%USERPROFILE%/.dirt2-tools/msys64`),
not devkitPro's — that still needs setting up here. `pacman -S msys/gcc`
(devkitPro's own repo) does work and installs the native MSYS POSIX-layer
compiler, which is NOT the ARM64 cross-compiler but is enough to
`-fsyntax-only` check `runtime/*.cpp` in isolation (see docs/STATUS.md).

The host-only `recomp` tool builds fine with MSVC (VS 2022 Build
Tools, already installed) + the bundled VS Ninja/CMake:

```
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B build/host -G Ninja -DFEAR2_TOOLS_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/host --target recomp
```

(`tools/recomp/CMakeLists.txt` was patched to guard `-Wall -Wextra` behind
`if(NOT MSVC)` — the original Dirt-2-Recomp flags are Clang/GCC-only and
fail under `cl.exe` with D8021.)

Lift commands actually used (current, post multi-module support — see
docs/STATUS.md's "Multi-module runtime" section for why `--module` and the
two rebased DLLs exist):

```
build/host/tools/recomp/recomp.exe lift "<unpacked FEAR2.exe>" --out generated \
    --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt --include-dead

python tools/scripts/pe_rebase.py "<game dir>/ltmemory.dll" generated-modules/ltmemory.rebased.dll 0x10100000
python tools/scripts/pe_rebase.py "<game dir>/stringeditruntime.dll" generated-modules/stringeditruntime.rebased.dll 0x10200000

build/host/tools/recomp/recomp.exe lift "<game dir>/GameDatabase.dll" --out generated-modules/gamedatabase --module gamedatabase --include-dead
build/host/tools/recomp/recomp.exe lift generated-modules/ltmemory.rebased.dll --out generated-modules/ltmemory --module ltmemory --include-dead
build/host/tools/recomp/recomp.exe lift generated-modules/stringeditruntime.rebased.dll --out generated-modules/stringeditruntime --module stringeditruntime --include-dead
```

Before packaging a build, `ltmemory.rebased.dll` and
`stringeditruntime.rebased.dll` (the exact files lifted above, not the stock
DLLs) must also ship next to `FEAR2.exe`/`GameDatabase.dll` wherever the game
data ends up (`platform/sdl/sdl_main.cpp` loads them by that name from the
game directory) — `tools/scripts/package_switch2.py` does not yet do this;
it still only knows about the single-module Dirt-2-Recomp layout.

## Deploying the first build (untested on hardware)

`build/package/switch2/FEAR2-switch2.zip` contains only `FEAR2.nro` (game
data is never included). To actually try it:

1. Extract the zip to the SD card so `FEAR2.nro` ends up at
   `/switch/fear2/FEAR2.nro`.
2. Copy the game data to `/switch/fear2/FEAR 2/` on the SD card: `FEAR2.exe`
   (the **unwrapped** one, `FEAR2.exe.unpacked.exe`, renamed to `FEAR2.exe`),
   `GameDatabase.dll` (original, unmodified), and the **rebased** copies
   `ltmemory.rebased.dll` / `stringeditruntime.rebased.dll` (not the stock
   `ltmemory.dll`/`stringeditruntime.dll` -- see "Multi-module runtime" in
   docs/STATUS.md for why), plus the rest of the game folder (the .Arch01
   files etc.) that FEAR2.exe reads at runtime.
3. Launch through HBMenu via title takeover (hold R while opening an
   installed game), same as the DiRT 2 build.
4. Pull `sdmc:/switch/fear2/fear2.log` (and `fear2.prev.log`) off the SD
   card afterward regardless of what happened -- this is the first real
   signal about where it gets stuck.

**Status as of 2026-12-15, now updated from real hardware testing** (this
replaces the "never booted" expectation above): module loading,
cross-module import linking, and the DRM/multi-module design are all
confirmed working on real Switch 2 hardware. We are now deep into CRT
startup bring-up -- see docs/STATUS.md's "CRT startup bring-up, one
hardware test at a time" section for the full list of bugs found and fixed
so far (nine rounds), and the exact disassemble-the-next-stretch workflow
used to find them. The single most important thing learned: **this
homebrew environment (Kaihen, not Atmosphère) never invokes our exception
handler for a hard CPU fault -- every crash is completely silent, with zero
log output, by design of the loader, not a bug in our code.** Do not spend
time trying to make crash reporting work better; instead, when a test stops
advancing with no `FATAL` line, use `recomp disasm` on the last known-good
return address (`RECOMP_TRACE=1` in `env.txt` logs every shim call's return
address) to read forward in plain x86 and find what runs next, exactly as
docs/STATUS.md's section walks through twice.

## Open questions / next session

- **Keep following the same loop** docs/STATUS.md describes: rebuild, copy
  just `FEAR2.nro` to the SD card (the `FEAR 2/` game-data folder and
  `env.txt` don't change between these iterations), test, read
  `sdmc:/switch/fear2/fear2.log`, and when it stops silently, disassemble
  forward from the last logged return address. Expect more missing CRT
  imports and possibly more data-vs-function import bugs like
  `_adjust_fdiv` (see `data_import_value()` in `runtime/src/loader.cpp` --
  add more entries there if another turns up) before reaching the game's
  own `WinMain`-equivalent.
- **The 137 unimplemented sites in `FEAR2.exe`** (docs/STATUS.md) are still
  unexamined — mostly dead-code noise, but the MMX ones (`movq` etc.) might
  be real and need lifter support before anything that hits them can run.
  If CRT startup itself ever hits one of these, it'll show as a `FATAL
  unimplemented instruction` line, same as a missing import.
- **GameDatabase/LTMemory/StringEditRuntime's own behavior is completely
  unexamined** — only their PE structure (imports/exports/functions) has been
  looked at, never their actual logic. Once the game boots far enough to
  call into them, expect new `unknown target`/unimplemented-instruction
  misses from these three modules too, same as the main exe.
- **`Game/gameclient.dll` and `Game/gameserver.dll`** (2.2MB/3.4MB,
  Lithtech's actual client/server game-logic modules) are loaded
  *dynamically* via `LoadLibraryA`/`GetProcAddress`, not static imports --
  they never showed up in FEAR2.exe's import table at all, so they're
  completely unlifted and unexamined. `shims/kernel32/process.cpp`'s
  `LoadLibraryA` shim currently just logs "not available" and returns null
  for anything it doesn't recognize. Once CRT startup finishes and the game
  tries to load these, expect a new, bigger phase of work: lifting two more
  (much larger) modules and teaching `LoadLibraryA`/`GetProcAddress` to
  resolve them the way `link_cross_module_imports()` already does for
  static imports.
