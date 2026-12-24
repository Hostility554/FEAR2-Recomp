# F.E.A.R. 2 Recompiled

Static recompilation of **F.E.A.R. 2: Project Origin** (PC, Steam v1.1) from 32-bit x86 to portable C, compiled natively for **Nintendo Switch 2 homebrew** (ARM64).

The game's own code is lifted mechanically. Windows and DirectX imports are replaced with host implementations:

| Original | Replacement |
|---|---|
| Direct3D 9 | DXVK (d3d9) → Vulkan → NVK / OunceVK |
| D3DX9 (effects, textures, preshaders) | Own implementation (`shims/d3dx9`) |
| XAudio2 / X3DAudio / ACM | SDL3 audio + own mixer (DirectSound is stubbed) |
| Win32 window, messages, cursor | SDL3 |
| Keyboard / mouse input | SDL3 gamepad mapped to the console control layout |
| Bink video | FFmpeg `bink` / `binkaudio` |
| Steamworks (`steam_api.dll`) | Offline stub |
| Winsock 1.1 (`WSOCK32.dll`) | BSD sockets |
| MSVC 8 runtime (`msvcr80` / `msvcp80`) | Own shims (VC8 ABI layouts) |

The engine is split over several modules, and each is lifted separately and linked at runtime: `FEAR2.exe`, `GameDatabase.dll`, `LTMemory.dll`, `StringEditRuntime.dll`, and the dynamically loaded `Game/GameClient.dll`, `Game/GameServer.dll` and `Game/ClientFX.fxd`.

**No game data or executable is included. You need your own copy of the game.**

Based on [Dirt-2-Recomp](https://github.com/XITRIX/Dirt-2-Recomp) by XITRIX: the recompiler, runtime and much of the shim layer come from that project.

## Screenshots

Captured from the port running on a real Switch 2.

![F.E.A.R. 2 title screen with Switch button prompt](docs/images/title.jpg)

| Courtyard | Lobby |
|---|---|
| ![Fountain courtyard gameplay](docs/images/courtyard.jpg) | ![Lobby gameplay](docs/images/lobby.jpg) |

## Status

**Playable on real Switch 2 hardware.** Levels load and render lit. Combat, physics, audio (including complete dialogue lines), saves and controller input (with Switch button prompts and aim assist presets) all work. On Maximum settings at 1280x720 it averages about 50 FPS in normal play and about 40-45 FPS in the heaviest fights, with a short hitch at checkpoints.

Known issues: lighting is too dark and red, motion blur uses a stopgap, bullet holes show a placeholder texture, some FX inherit the wrong depth bias, light cones (e.g. torches) can show through closed doors, and the grab-struggle prompt shows a PC mouse icon (press **A**). See [HANDOVER.md](HANDOVER.md) for the full list and [docs/STATUS.md](docs/STATUS.md) for milestones.

### What's new in v0.2.0

- **Dialogue plays to the end.** Spoken lines were losing their last words: the MP3 dialogue streams dropped their final 0.7-1.1 s in the ACM decoder, and some lines were stopped early by the game. Both are fixed (`FEAR2_DIALOGUE_GUARD=0` turns the early-stop guard off).
- **Faster.** About 50 FPS in normal play and 40-45 FPS in the heaviest fights on Maximum at 1280x720 (was ~30). Plain guest memory access, wider FAST code specialization, native physics shortcuts and an effect-handle cache.
- **Aim assist presets.** One AIM ASSIST setting (LOW / STANDARD / HIGH) replaces the old percentage and SNAP AND TRACK options.
- **Look speed rescaled.** 100% now equals the old 75%, with a 10-200% range.
- **Controls match the Xbox 360 layout at all times.** Locked-control moments (e.g. grab struggles) no longer switch the buttons to the menu layout, so **A** (melee) breaks free instead of pausing.
- **Simpler Quick Settings.** Development options (CPU MODE, NATIVE PHYSICS, CPU PROFILING) are now always on, and frame generation was removed.

## Layout

```
tools/recomp/   host-side recompiler (PE loader, analysis, C code generator)
tools/          code-specialization passes (fast_stack, relax_loads, x87_local) and log/profile analysis scripts
cmake/          build-time patches applied to the generated code (FAST variants, probes, fixes)
runtime/        guest CPU context, memory, dispatch, SEH, threads, multi-module loader
shims/          per-DLL import implementations (d3d9, d3dx9, kernel32, user32, msvcr80, ...)
platform/       SDL3 host and Switch / Switch 2 glue
third_party/    DXVK (submodule) and patches for DXVK, SDL3, etc.
generated/      recompiler output for FEAR2.exe (not committed)
generated-modules/  recompiler output for the DLLs (not committed)
```

## Building (Windows → Switch 2)

You need:

- **devkitPro** with `devkitA64` and the Switch 2 **ounce SDK** (`libounce`) installed into it.
- A full **MSYS2** install (not devkitPro's bundled one) with CMake, Ninja, Meson, GCC, Git, Python, make, patch, pkgconf and the UCRT64 `glslang` package. Default location: `%USERPROFILE%\.fear2-tools\msys64`.
- **Your own copy of the game**: F.E.A.R. 2: Project Origin, PC v1.1 (Steam).

### 1. Get the sources

```bash
git clone --recurse-submodules https://github.com/Hostility554/FEAR2-Recomp.git
cd FEAR2-Recomp
```

### 2. Remove the Steam DRM from your executable

The Steam `FEAR2.exe` is wrapped with SteamStub. Unwrap **your own copy** with [Steamless](https://github.com/atom0s/Steamless). This gives you `FEAR2.exe.unpacked.exe`. Use that file wherever `FEAR2.exe` is lifted below. If you lift the wrapped file, coverage will be very low and the instruction mix will look like garbage.

### 3. Build the libraries (once)

```powershell
./tools/scripts/switch2_windows.ps1 -Target libraries -MsysRoot <msys64> -DevkitProDirectory <devkitPro>
```

### 4. Recompile the game

```powershell
./tools/scripts/switch2_windows.ps1 -Target host
```

Then lift each module. Run these from an MSYS2 shell in the repository; `<game>` is your game folder:

```bash
R=build/host-msys/tools/recomp/recomp
$R lift "<game>/FEAR2.exe.unpacked.exe" --out generated \
    --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt --include-dead

# The satellite DLLs share a preferred base, so they're rebased to fixed, non-overlapping addresses first
python tools/scripts/pe_rebase.py "<game>/ltmemory.dll"              generated-modules/ltmemory.rebased.dll          0x10100000
python tools/scripts/pe_rebase.py "<game>/stringeditruntime.dll"     generated-modules/stringeditruntime.rebased.dll 0x10200000
python tools/scripts/pe_rebase.py "<game>/Game/GameClient.dll"       generated-modules/gameclient.rebased.dll        0x10300000
python tools/scripts/pe_rebase.py "<game>/Game/GameServer.dll"       generated-modules/gameserver.rebased.dll        0x10600000
python tools/scripts/pe_rebase.py "<game>/Game/ClientFX.fxd"         generated-modules/clientfx.rebased.dll          0x10A00000

$R lift "<game>/GameDatabase.dll"                       --out generated-modules/gamedatabase      --module gamedatabase      --include-dead
$R lift generated-modules/ltmemory.rebased.dll          --out generated-modules/ltmemory          --module ltmemory          --include-dead
$R lift generated-modules/stringeditruntime.rebased.dll --out generated-modules/stringeditruntime --module stringeditruntime --include-dead
$R lift generated-modules/gameclient.rebased.dll        --out generated-modules/gameclient        --module gameclient        --include-dead
$R lift generated-modules/gameserver.rebased.dll        --out generated-modules/gameserver        --module gameserver        --include-dead
$R lift generated-modules/clientfx.rebased.dll          --out generated-modules/clientfx          --module clientfx          --include-dead
```

### 5. Build the NRO

```powershell
./tools/scripts/switch2_windows.ps1 -Target game
```

The output is `build/package/switch2/FEAR2.nro`. A full rebuild of the generated code can take 10+ minutes. The box-art icon isn't in the repository. To add one, put a 256x256 JPEG at `assets/fear2-icon.jpg` (`tools/scripts/make_switch_icon.ps1` makes one from a cover image); otherwise the NRO uses the default homebrew icon.

If you change or re-lift any module, update the SHA-256 values in `tools/scripts/prepare_game.py` to match. The runtime rejects files that don't match the build.

To check your toolchain and the GPU/audio path without game data, run `-Target probe`. It builds `fear2-switch2-gpu-test.nro`.

## Installing on the Switch 2

You need the NRO (from [Releases](https://github.com/Hostility554/FEAR2-Recomp/releases), or your own build) and **your own Steam copy of F.E.A.R. 2 (PC v1.1)**. The SD card needs about 13.5 GB free; FAT32 and exFAT both work.

**Updating an existing install:** download `FEAR2-switch2-<version>.zip`, extract it to the SD card root and replace `switch/fear2/FEAR2.nro`. Your game data, saves and settings stay.

1. **Remove the Steam DRM.** Open `FEAR2.exe` from your game folder in [Steamless](https://github.com/atom0s/Steamless) and click **Unpack File**. This writes `FEAR2.exe.unpacked.exe` next to it and leaves the original alone.
2. **Run the setup script.** It needs [Python 3.8+](https://www.python.org/downloads/) and nothing else.

   **Easiest (Windows):** download `FEAR2-installer-<version>.zip` from [Releases](https://github.com/Hostility554/FEAR2-Recomp/releases) and extract it. Put the SD card in your PC and double-click `prepare_game.bat`. Then drag your game folder into the window and type the SD card drive. The installer includes the NRO and copies it too.

   **Command line:** use the scripts in [`tools/scripts/`](tools/scripts/) (`prepare_game.py`, `pe_rebase.py`, `extract_fear2_shaderlib.py`):

   ```
   python prepare_game.py "C:\Program Files (x86)\Steam\steamapps\common\FEAR 2" E:\ --nro FEAR2.nro
   ```

   Replace `E:\` with your SD card, or with any folder whose `switch` subfolder you'll copy to the card later. The script:
   - copies the game data;
   - adds the unwrapped `FEAR2.exe`;
   - generates the six module files the port loads (`GameDatabase.dll` and the `*.rebased.dll` files);
   - extracts the shader library;
   - checks every generated file against the exact build the NRO was compiled from.

   It never modifies your game folder. If the game data is already on the card, add `--no-copy` to write only the generated files.
3. **Launch** `FEAR2.nro` from the homebrew loader (Kaihen).

The result on the card:

```
sdmc:/switch/fear2/FEAR2.nro
sdmc:/switch/fear2/FEAR 2/                      <- game data (.Arch01 files, Game/, ...)
sdmc:/switch/fear2/FEAR 2/FEAR2.exe             <- unwrapped exe
sdmc:/switch/fear2/FEAR 2/GameDatabase.dll
sdmc:/switch/fear2/FEAR 2/ltmemory.rebased.dll
sdmc:/switch/fear2/FEAR 2/stringeditruntime.rebased.dll
sdmc:/switch/fear2/FEAR 2/Game/gameclient.rebased.dll
sdmc:/switch/fear2/FEAR 2/Game/gameserver.rebased.dll
sdmc:/switch/fear2/FEAR 2/Game/clientfx.rebased.dll
sdmc:/switch/fear2/FEAR 2/Game/shaders/...      <- extracted Loki shader library
```

The game creates these files and folders in `sdmc:/switch/fear2/`:

- `fear2.log` / `fear2.prev.log`: logs. Read these first if something goes wrong.
- `C/Users/Player/Documents/...`: settings and saves.
- `env.txt` (optional): `KEY=VALUE` runtime switches, e.g. `FEAR2_AIM_ASSIST_LEVEL=1` (0 LOW, 1 STANDARD, 2 HIGH), `FEAR2_LOOK_SPEED=100` (10-200), `FEAR2_FPS_COUNTER=1`, `RECOMP_TRACE=1`. Quick Settings writes the first three for you. Older `FEAR2_AIM_ASSIST_PERCENT`, `FEAR2_AIM_TRACKING` and `FEAR2_LOOK_PERCENT` values are read once and replaced on the next save.

### Controls

Joy-Con / Pro Controller work out of the box. The layout matches the Xbox 360 version button-for-button by position (Switch B/A/Y/X sit where Xbox A/B/X/Y are). In-game prompts name the Switch buttons.

| Switch | Action | Switch | Action |
|---|---|---|---|
| Left stick | Move | Right stick | Look |
| L stick click | Sprint | R stick click | Crouch |
| ZL | Aim (iron sights) | ZR | Fire |
| L | Weapon wheel (tap: previous weapon) | R | Grenade (hold to cook) |
| B | Jump | A | Melee |
| Y | Tap: reload, hold: use | X | Reflex (slow motion) |
| D-pad up | Flashlight | D-pad down | Medkit |
| D-pad left | Next grenade | D-pad right | Next weapon |
| Minus | PDA | Plus | Pause |

Melee combos work as on console (jump or slide, then melee). In menus the left stick and D-pad navigate, **B** confirms, **A** goes back and **ZR** clicks the cursor.

**Plus + Minus** opens the Quick Settings panel (the only Switch-specific control). Settings save when the panel closes.

| Setting | What it does |
|---|---|
| AIM ASSIST | **LOW**: slight bullet assist only. **STANDARD** (default): console-style - moderate bullet assist, ZL snaps to enemies near the crosshair, gentle tracking and slowdown on target. **HIGH**: strongest snap, tracking and assist. |
| LOOK SPEED | Right-stick speed, 10-200%. 100% (the middle of the bar) is the default. |
| FPS COUNTER | Frame rate, CPU/GPU clocks, temperature and battery. |
| CONTROLLER | Turns controller input to the game off (overlay stays active). |
| MOTION BLUR | Raw engine motion blur (off uses a stopgap). |
| AUTO TEST | One-button benchmark; play until it says DONE, then send the log. |
| MARK ISSUE | Adds a numbered marker to the log at that moment. |
| GPU DUMP | Captures one frame for graphics debugging (about 20 s). |

## Debugging

- The homebrew loader does not report hard CPU faults. If the log stops with no `FATAL` line, the game crashed silently. Disassemble from the last logged return address with `recomp disasm <exe> <hex addr> [count]`. `RECOMP_TRACE=1` logs every shim call's return address.
- `recomp analyze <exe> --out generated` writes `generated/analysis.md`, with function coverage, jump tables and import call sites.
- For bug reports, press **MARK ISSUE** in Quick Settings right after the problem and attach `sdmc:/switch/fear2/fear2.log`. **GPU DUMP** (or Minus + R) saves a frame to `sdmc:/switch/fear2/gpu-dumps/` for graphics problems.
- Performance: `tools/scripts/analyze_fear2_log.py fear2.log` summarizes FPS by scene load; `FEAR2_PROFILE_PC=1` with `FEAR2_PROFILE_PC_TID=260` and `FEAR2_PROFILE_STACK=1` in `env.txt` samples the main thread (`tools/scripts/symbolize_prof_pc.py` ranks the samples).
- More detail: [HANDOVER.md](HANDOVER.md) (pitfalls, runtime switches, open issues), [docs/DEVLOG.md](docs/DEVLOG.md) (hardware-test log), [docs/SWITCH2.md](docs/SWITCH2.md) (toolchain and memory backend).

## Legal

The source code in this repository contains no game code or assets. Release builds contain machine code translated from the game's executables, and they need the original game data from your own copy to run. F.E.A.R. 2: Project Origin is © Warner Bros. Entertainment / Monolith Productions. This is an unofficial fan project and is not affiliated with or endorsed by them or by Nintendo.
