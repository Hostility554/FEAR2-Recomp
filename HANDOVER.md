# Handover

Static recompilation of F.E.A.R. 2: Project Origin (Steam, PC v1.1) to native
ARM64 for Nintendo Switch 2 homebrew. It follows the
[Dirt-2-Recomp](https://github.com/XITRIX/Dirt-2-Recomp) pattern: a static
x86→C lift, Win32/D3D9 shims, and DXVK on OunceVK/NVK. `.claude/skills/game-recomp`
describes the general method. This file covers what is specific to FEAR 2.

**State:** playable on hardware. Levels load and render lit. Combat, physics,
audio, saves and controller input work. Typical frame rate is about 30–35 FPS
at 2560x1440 internal resolution (1280x720 output); the slowest moments are
checkpoint saves and heavy combat. Open problems are listed under
[Open issues](#open-issues).

## Critical: the shipped exe is DRM-wrapped

The Steam `FEAR2.exe` carries SteamStub (a `.bind` section plus an encrypted
`.text`). **Never lift the shipped file.** Unwrap it once with
[Steamless](https://github.com/atom0s/Steamless) and lift the resulting
`FEAR2.exe.unpacked.exe`. This is a manual step for each copy of the game and
is not part of any build script. If `recomp analyze` reports low coverage and
an instruction mix full of `in`/`out`/`arpl`/`pushad` at near-uniform
frequency, you are lifting the wrapped file.

SHA-256 values: shipped `168bd317…509c0e`, unwrapped `bf3f9efe…cebf86c` (full
hashes are in `docs/STATUS.md`).

## What's different from Dirt-2-Recomp

- **Seven guest modules, not one.** All live in one 4 GiB guest address space
  at fixed, non-overlapping bases:

  | Module | Base | How it loads |
  |---|---|---|
  | `FEAR2.exe` | 0x00400000 | main image |
  | `GameDatabase.dll` | 0x10000000 | static import (stock file) |
  | `LTMemory.dll` | 0x10100000 | static import (`ltmemory.rebased.dll`) |
  | `StringEditRuntime.dll` | 0x10200000 | static import (`stringeditruntime.rebased.dll`) |
  | `Game/GameClient.dll` | 0x10300000 | `LoadLibraryA` (`Game/gameclient.rebased.dll`) |
  | `Game/GameServer.dll` | 0x10600000 | `LoadLibraryA` (`Game/gameserver.rebased.dll`) |
  | `Game/ClientFX.fxd` | 0x10A00000 | `LoadLibraryA` (`Game/clientfx.rebased.dll`) |

  The satellite DLLs share a preferred base on disk, so
  `tools/scripts/pe_rebase.py` relocates them offline before lifting. Each is
  lifted with `--module <name>` into `generated-modules/<name>/`.
  `runtime/src/modules.cpp` registers the modules, links cross-module
  imports and resolves the LithTech factory exports. Its
  `reserve_lazy_module_ranges()` reserves the ranges for the three
  dynamically loaded modules early, so the guest heap can't grow into them.
- **Steamworks** (`steam_api.dll`) is stubbed offline. There is no GFWL.
- **Audio:** XAudio2 2.3 and X3DAudio are implemented over one SDL output
  stream (`shims/audio/xaudio2.cpp`). DirectSound is stubbed.
- **Winsock 1.1** (`WSOCK32.dll`, including ordinal imports) is used instead of `ws2_32`.
- **Input:** the game reads raw Win32 keyboard/mouse messages; there is no
  DirectInput/XInput. `shims/input/engine_gamepad.cpp` attaches a native pad
  device to the engine's CLTInput and merges pad samples into the PC bindings.
  It also overrides prompt names (`GetControlName`) to show Switch buttons and
  adds optional aim assist.
- **D3DX9** is a real implementation in `shims/d3dx9/d3dx9.cpp`: the effect
  parser, pass state, shared effect-pool parameters, annotations, a preshader
  evaluator (PRES/CLIT/FXLC) and DXT surface/volume loading.
- **MSVC 8 runtime** (`msvcr80`/`msvcp80`) shims must match VC8 ABI layouts
  exactly. `std::string` is 28 bytes (allocator +0, buffer +4, size +0x14,
  capacity +0x18). A 24-byte layout made every player shot fire from (0,0,0).

## Building

See the [README](README.md) for the full sequence. In short:

```powershell
./tools/scripts/switch2_windows.ps1 -Target libraries   # once: SDL3, OpenAL, FFmpeg, DXVK
./tools/scripts/switch2_windows.ps1 -Target host        # host recompiler
# lift FEAR2.exe + the six DLLs (README step 4)
./tools/scripts/switch2_windows.ps1 -Target game -GameDirectory "<game>"
```

Pass `-MsysRoot` and `-DevkitProDirectory` if MSYS2 isn't at
`%USERPROFILE%\.fear2-tools\msys64` or devkitPro isn't beside the repository.
The output is `build/package/switch2/FEAR2.nro`.

To change DXVK, add a patch to `third_party/patches/dxvk-switch/`, never to
the submodule. `build/src/dxvk-switch2` is the patched export the build uses.

## Hardware test loop

1. Build, then copy `FEAR2.nro` to `sdmc:/switch/fear2/`. The game data and
   `env.txt` don't change between iterations.
2. Run the game, then pull `sdmc:/switch/fear2/fear2.log` (and
   `fear2.prev.log`, `startup-stage.log`) off the SD card.
3. Look at the log signals below. For rendering bugs, take a GPU capture.

**GPU captures:** open Quick Settings with Plus+Minus and choose GPU Dump.
Captures land in `sdmc:/switch/fear2/gpu-dumps/<stamp>/`. Each holds render
target BMP/RAW files, `capture.txt`, `draws.txt` with per-draw state, and
shader bytecode (`shaders/<sha12>.vs|ps`). The code lives in
`shims/d3d9/bridge.cpp`.

**Useful log signals:**
- `read #N ... .Arch01`: asset streaming works.
- `CreateFileA(Game\...) failed: 3`: normal loose-file probes; ignore these.
- `LoadLibraryA: failed to load`: a real problem, usually a missing `*.rebased.dll`.
- `tex: ... -> hr <reason>`: a texture load failure.
- `perf: frame=`: 120-frame timing windows (p95/p99, over25/over33, fx-ms, state-ms, dip-ms, present-ms).

## Pitfalls (read these before debugging)

- **Silent crashes.** The Kaihen homebrew loader never invokes libnx's
  exception handler. A hard fault ends the process with no output. If the log
  stops with no `FATAL` line, set `RECOMP_TRACE=1` in `env.txt` to log every
  shim call's return address. Then run `recomp disasm <unwrapped exe> <addr> 40`
  from the last good address and read forward.
- **Data imports.** Some msvcr80 imports are variables, not functions
  (`_adjust_fdiv`, `__argc`, `__argv`, `_acmdln`). The game reads them with
  `mov reg,[iat]` and no call. They need an entry in `data_import_value()`
  (`runtime/src/loader.cpp`). A silent stop that recurs identically across
  unrelated fixes is usually this.
- **Never use `std::thread` on Switch.** It crashed at creation. Use
  `SDL_CreateThread` or libnx `threadCreate`. `pthread_detach` is an ENOSYS stub.
- **Don't grow `thread_local` state.** libnx TLS is small, and growing it
  crashed at boot.
- **Environment variables.** Horizon has no environment. `main()` loads
  `sdmc:/switch/fear2/env.txt` into it with `setenv`, so read any
  `getenv`-backed setting lazily, not during static initialization.
- **Check ABI layouts against the game's inlined code**, not against the
  documented headers.
- **Don't modify SDL.** SDL's source tree has its own contributor rules. SDL
  changes go in `third_party/patches/sdl3/`.

## Runtime switches (`env.txt`)

Most settings can be changed live in the Quick Settings panel (Plus+Minus):
aim assist, look speed, FPS counter, frame generation, input record/replay
and GPU dump. Diagnostic and opt-out switches:

| Variable | Effect |
|---|---|
| `RECOMP_TRACE=1` | Log every shim call (very slow, startup only) |
| `FEAR2_AIM_ASSIST_PERCENT=0..100` | Aim assist strength (0 = off) |
| `FEAR2_FRAME_GENERATION=0/1` | Optional 2x frame interpolation |
| `FEAR2_NATIVE_PAD=0` | Disable the engine gamepad bridge |
| `FEAR2_PC_PROMPTS=1` | Show PC key names in prompts |
| `FEAR2_MOTION_BLUR=1` | Restore the original motion-blur matrix (see open issues) |
| `FEAR2_COM_CACHE=0` | Disable the D3D9 COM proxy cache |
| `FEAR2_DIRECT_SAVE=1` | Disable save/profile write batching |
| `FEAR2_LEGACY_AUDIO=1` | Previous per-voice SDL audio backend |
| `FEAR2_KEEP_FRAME_QUERY=1` | Keep the engine's GPU flush polling after Present |
| `FEAR2_PROFILE_INDIRECT=1`, `FEAR2_PROFILE_PC=1` | Sampling profilers (`runtime/src/profiler_switch.cpp`) |
| `FEAR2_LOG_PRESENT/THREADS/WAITS=1` | Extra logging |

Several narrowly scoped rendering workarounds each have a `FEAR2_KEEP_*` or
`FEAR2_*=0` opt-out for comparison: decal/light depth bias, water depth,
skinned ambient and UI state. Each is described where it was introduced in
`docs/DEVLOG.md`.

## Open issues

- **Lighting:** the scene is too dark and red (about 20/255 before post-processing).
- **Motion blur:** the engine's `k_mObjectToClip_Previous` matrix is wrong.
  The stopgap uses the current matrix. The real cause is unknown.
- **Depth bias leak:** late FX and decals inherit the first-person "PlayerView"
  depth bias (-0.5, depth-bias table entry 1). Scoped guards hide the visible
  cases (blood, water, lights), but the source of the leak isn't found. One
  hypothesis is uninitialised render-object memory.
- **Bullet holes** sample a white 4x4 fallback texture instead of the real one,
  probably a name or path-resolution issue in the texture loader.
- **Checkpoint hitch:** about 180 ms in save preparation (`00406E89` → `00439436`).
  The actual file writes take only 3–4 ms.
- **Missing D3DX effect state ops:** ZWRITEENABLE, alpha test,
  stencil ref/masks, BLENDOP, SLOPESCALEDEPTHBIAS and DEPTHBIAS.
- **DXVK patch** `dxvk-switch/0007-equal-depth-overlay-tolerance.patch` is
  inactive by default (`FEAR2_RELAX_EQUAL_DEPTH=1`) and can probably be removed.

## Documentation map

- `docs/STATUS.md`: milestones and the bring-up history, including the analysis and lift numbers.
- `docs/DEVLOG.md`: chronological hardware-test log since the first playable build.
- `docs/SWITCH2.md`: the Switch 2 toolchain, guest memory backend and SD card layout.
- `docs/SWITCH.md`: the Switch 1 and deko3d backends inherited from Dirt-2-Recomp. The Switch 2 build doesn't use them.
