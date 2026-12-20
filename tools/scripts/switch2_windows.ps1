param(
    [ValidateSet('libraries','game','cpu-hot-inline','cpu-hot-clang','cpu-render-clang','probe','all','host','lift')][string]$Target = 'probe',
    [string]$GameDirectory,
    [string]$MsysRoot = "$env:USERPROFILE/.fear2-tools/msys64",
    [string]$DevkitProDirectory = "$PSScriptRoot/../../../devkitPro"
)
$ErrorActionPreference = 'Stop'
$bash = Join-Path $MsysRoot 'usr/bin/bash.exe'
if (!(Test-Path -LiteralPath $bash)) { throw "MSYS2 bash is missing at $bash" }
$env:MSYSTEM = 'MSYS'
$env:CHERE_INVOKING = '1'
$env:FEAR2_PROJECT_WIN = (Resolve-Path "$PSScriptRoot/../..").Path
$env:FEAR2_DEVKIT_WIN = (Resolve-Path $DevkitProDirectory).Path
# For prepare_switch_dxvk.py: usr/bin/pkg-config.exe (this MSYS2 build) silently
# ignores PKG_CONFIG_PATH/PKG_CONFIG_LIBDIR entirely -- confirmed with --dump-personality
# showing the compiled-in /usr/lib/pkgconfig:/usr/share/pkgconfig default
# unchanged by either variable, even with --env-only. ucrt64/bin/pkgconf.exe
# does not have this problem, so the DXVK meson cross-file is pointed at it
# explicitly rather than a bare 'pkg-config' resolved through PATH order (which
# would pick the broken one, since usr/bin precedes ucrt64/bin there for
# cmake/ninja's sake -- see the PATH comment below).
$env:FEAR2_MSYS_ROOT_WIN = (Resolve-Path $MsysRoot).Path
$env:FEAR2_BUILD_TARGET = $Target
if ($GameDirectory) { $env:FEAR2_GAME_WIN = (Resolve-Path -LiteralPath $GameDirectory).Path }
else { Remove-Item Env:FEAR2_GAME_WIN -ErrorAction SilentlyContinue }

# Written to a real file and run with `bash file.sh`, not `bash -c "<string>"`:
# passing a multi-line string containing nested double quotes as a native-process
# argument through PowerShell's argv marshaling corrupts it (reproducible even
# with trivial content: `X="$(cmd "$VAR")"` alone is enough), while the exact
# same text runs fine from a file. This sidesteps that entirely.
$script = @'
set -euo pipefail
cd "$(cygpath -u "$FEAR2_PROJECT_WIN")"
export DEVKITPRO=$(cygpath -u "$FEAR2_DEVKIT_WIN")
export FEAR2_MSYS_ROOT=$(cygpath -u "$FEAR2_MSYS_ROOT_WIN")

# MSYS-native cmake (required by devkitPro's toolchain files) generates Ninja
# build files with POSIX-style paths (/d/...). Only MSYS-native ninja (built
# against msys-2.0.dll's POSIX path translation) can read those; a plain
# native ucrt64 ninja.exe cannot and fails with "missing and no known rule to
# make it" for every source file. /usr/bin must come first so cmake/ninja
# resolve to the MSYS-native build, while /ucrt64/bin (meson, glslang: no
# MSYS-native equivalent installed) stays reachable right after it. This also
# makes `pkg-config` resolve to usr/bin's broken build (see FEAR2_MSYS_ROOT
# above); prepare_switch_dxvk.py points the DXVK cross-file at ucrt64's
# instead of relying on PATH order for that one.
export PATH="$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:/usr/bin:/ucrt64/bin:$PATH"
case "$FEAR2_BUILD_TARGET" in
    host|lift)
        cmake -S . -B build/host-msys -G Ninja -DFEAR2_TOOLS_ONLY=ON -DCMAKE_BUILD_TYPE=Release
        cmake --build build/host-msys --target recomp -j4
        if [ "$FEAR2_BUILD_TARGET" = lift ]; then
            [ -n "${FEAR2_GAME_WIN:-}" ] || { echo "Use -GameDirectory with your PC v1.1 game folder" >&2; exit 1; }
            game=$(cygpath -u "$FEAR2_GAME_WIN")
            # The Steam FEAR2.exe is DRM-wrapped; prefer the Steamless output when present.
            exe="$game/FEAR2.exe"
            [ -f "$game/FEAR2.exe.unpacked.exe" ] && exe="$game/FEAR2.exe.unpacked.exe"
            echo "Lifting $exe (the six DLL modules are lifted separately; see README step 4)"
            build/host-msys/tools/recomp/recomp lift "$exe" --out generated --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt --include-dead
        fi ;;
    *) bash tools/scripts/build_switch2.sh "$FEAR2_BUILD_TARGET" ;;
esac
'@
$scriptPath = Join-Path $env:TEMP "fear2-switch2-build-$PID.sh"
[System.IO.File]::WriteAllText($scriptPath, ($script -replace "`r`n", "`n"))
try {
    $cygpath = Join-Path $MsysRoot 'usr/bin/cygpath.exe'
    $unixScriptPath = (& $cygpath -u $scriptPath).Trim()
    & $bash -l $unixScriptPath
}
finally {
    Remove-Item -LiteralPath $scriptPath -ErrorAction SilentlyContinue
}
if ($LASTEXITCODE -ne 0) { throw "Switch 2 $Target failed with exit $LASTEXITCODE" }
