# Switch 2 native NRO build

The `switch2` target uses libounce and OunceVK from ounce-sdk 20261113. It keeps
DX11/DXVK and the existing SDL3 Switch backend. Guest memory uses an owned
4 GiB heap window with ordinary page-permission changes.
Switch 1 NVK and deko3d are separate targets and are not linked into this build.

On game startup, the Switch 2 build requests a 1.7 GHz CPU clock
(1,700,000,000 Hz) through libounce's `clkrst` service. The previous and reported
rates, or any service failure, are recorded in `fear2.log`. The previous CPU rate
is restored on normal exit, including an early startup return. If the clock API
fails, the game continues. GPU and memory clocks are unchanged.

## Windows environment

The local setup uses MSYS2 at `%USERPROFILE%/.fear2-tools/msys64` and devkitPro at
`../devkitPro` beside this repository. The PowerShell wrapper accepts `-MsysRoot`
and `-DevkitProDirectory` for other installations. It sets environment variables
only for the build process; no system PATH changes are required.

Install the supplied ounce SDK into the devkitPro root. Required host tools are
MSYS2 CMake, Ninja, Meson, GCC, Git, Python, make, patch, pkgconf and the UCRT64
glslang package. The ARM compiler and NRO tools come from devkitPro's Switch kit.
Use MSYS2 CMake rather than native Windows CMake, as required by devkitPro.

From a PowerShell prompt in this repository:

```powershell
# Build third-party dependencies and native DXVK once.
./tools/scripts/switch2_windows.ps1 -Target libraries
# Build the standalone audio/DX11 graphics diagnostic (no game data needed).
./tools/scripts/switch2_windows.ps1 -Target probe
# Build the host lifter; later lift your own PC v1.1 executable.
./tools/scripts/switch2_windows.ps1 -Target host
./tools/scripts/switch2_windows.ps1 -Target lift -GameDirectory 'C:/Games/FEAR 2'
# (lifts FEAR2.exe.unpacked.exe if present; lift the six DLL modules as in README step 4)
# Build and package the actual game once generated/sources.txt exists.
./tools/scripts/switch2_windows.ps1 -Target game
```

Linux/MSYS2 users can export DEVKITPRO and invoke
`bash tools/scripts/build_switch2.sh libraries`, followed by `probe` or `game`.
The `switch2` CMake preset consumes `$DEVKITPRO/libounce/cmake/Switch2.cmake`.
Outputs stay under `build/deps/switch2`, `build/dxvk/switch2` and `build/switch2`.
Native Windows GNU ar requires Windows paths inside its MRI input, unlike shell
arguments; the archive merger converts those paths under MSYS2.

## Files on the console

- Game assets: `sdmc:/switch/fear2/FEAR 2`, including the unwrapped `FEAR2.exe`
  v1.1 and the `*.rebased.dll` modules (see the README's install section).
- Settings, `env.txt` and logs: **`sdmc:/switch/fear2`**.
- Saves and profiles: under `sdmc:/switch/fear2/C/Users/Player/Documents/`.
- Switch 2 NRO names: `FEAR2.nro` and `fear2-switch2-gpu-test.nro`.

Packages are ZIPs under `build/package/switch2`. They contain no game data,
`env.txt`, saves or user settings. Copy the NRO into `/switch/fear2` and launch
it from the homebrew loader (Kaihen).

The diagnostic logs to `sdmc:/switch/fear2/fear2.log`, retaining the previous log
as `fear2.prev.log`. It checks native C11/thread support, audio, DX11 RGBA8 and
RGBA16F clear/copy/readback, presentation and teardown. A passing graphics test
shows a blue frame briefly and returns to HBMenu. OunceVK owns GPU teardown;
Switch 1 NVK shutdown and transfer-memory wrappers are excluded.

## Validation boundaries

Compilation does not establish that OunceVK implements every Vulkan feature
needed by DXVK 3.1.1. Run the diagnostic before testing the game. The guest-memory heap allocation and page-permission path also need
validation on hardware; compilation alone does not qualify them.
Both have since been exercised on hardware: menus, gameplay, saves and clean
shutdown all run. Game assets are copied separately and are never included in
the NRO ZIP.

## Guest memory and startup tracing

The first game startup trace ended inside `svcMapProcessCodeMemory` (SVC 0x77).
The staged native title's `main.npdm` forbids that call, as well as the other
cross-process mapping calls used by the original Switch backend. The Switch 2
build instead allocates one 64 KiB-aligned, owned 4 GiB heap slice, sets it inaccessible,
and enables RW access for committed guest ranges with `svcSetMemoryPermission`
(SVC 0x02, allowed by the captured policy). The low 64 KiB remain inaccessible.
Switch 1 keeps its existing backend. No title policy or HEN binary is patched.

This bring-up implementation holds 4 GiB of the preallocated heap even when
the guest has committed less. `committed_bytes()` counts ranges made accessible,
not the complete physical allocation. Heap exhaustion or a permission failure
is logged and stops startup. Reducing that footprint is a later optimization.
Boundary/guard and failed-acquisition ownership checks run on the host; the new
backend still requires a device run. Menus and gameplay have not been qualified.

Startup checkpoints are flushed to `sdmc:/switch/fear2/startup-stage.log`;
the previous trace becomes `startup-stage.prev.log`. They include heap capacity,
allocation/protection results, image validation and the first four commits.

The supplied SDK uses a premanaged mimalloc arena. Requests aligned above 64 KiB
bypass that arena; a 2 MiB-aligned 4 GiB allocation failed on hardware even with
8.5 GiB reported free. The backend uses 64 KiB alignment to retain arena
eligibility. This threshold was verified against the shipped allocator object;
it is independent of the 2 MiB granularity used to group guest commits.

