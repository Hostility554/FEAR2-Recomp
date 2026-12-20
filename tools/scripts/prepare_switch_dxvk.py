#!/usr/bin/env python3
"""Prepare/merge the separate native Switch DXVK build; never edit Apple sources."""
from pathlib import Path
import hashlib
import os
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
BASE = ROOT / 'build/src/dxvk'
SWITCH2 = '--switch2' in sys.argv
DEST = ROOT / ('build/src/dxvk-switch2' if SWITCH2 else 'build/src/dxvk-switch')
BUILD = ROOT / ('build/dxvk/switch2' if SWITCH2 else 'build/dxvk/switch-dx11')
SDK = Path(os.environ.get('DEVKITPRO', '/opt/devkitpro'))
DEPS = ROOT / ('build/deps/switch2' if SWITCH2 else 'build/deps/switch-nvk')
NX_ROOT = SDK / 'libounce' if SWITCH2 else ROOT / 'build/nvk-sdk/root/opt/devkitpro/libnx'
PATCHES = sorted((ROOT / 'third_party/patches/dxvk-switch').glob('*.patch'))


def winpath(path):
    """Under MSYS2's Python, DEVKITPRO (and everything derived from it here)
    is a POSIX-style path (/c/devkitPro/...): fine for this script's own file
    I/O, but meson.exe, devkitA64's gcc.exe/ar.exe etc. are native Windows
    programs that cannot resolve it at all -- not even with cygpath's -u form
    plus a literal .exe, which still 404s with WinError 2. Every path this
    script embeds in the generated cross-file or hands to a native tool's
    argv needs the Windows form (D:/devkitPro/...), which only cygpath -m
    (not Path/os.path, which don't know the MSYS mount table) can produce."""
    if sys.platform in ('msys', 'cygwin'):
        return subprocess.check_output(['cygpath', '-m', str(path)], text=True).strip()
    return str(path)


def tool(path):
    """devkitA64's Windows install ships <name>.exe; Linux/macOS installs don't.
    An explicit full path given to a Windows CreateProcess (meson's compiler
    probing included) isn't resolved through PATHEXT the way a bare command
    name is, so the extension has to be literal here or meson gets
    "[WinError 2] The system cannot find the file specified". Checking for the
    file rather than branching on sys.platform also covers MSYS2's Python,
    which reports sys.platform as 'msys', not 'win32'."""
    path = Path(path)
    with_exe = path.with_suffix('.exe')
    return winpath(with_exe) if with_exe.exists() else winpath(path)


AR = tool(SDK / 'devkitA64/bin/aarch64-none-elf-ar')


def pkg_config():
    """On Windows/MSYS2 only: usr/bin/pkg-config.exe (this MSYS2 build)
    ignores PKG_CONFIG_PATH and PKG_CONFIG_LIBDIR outright -- confirmed with
    --dump-personality showing the compiled-in
    /usr/lib/pkgconfig:/usr/share/pkgconfig default unchanged by either
    variable, even with --env-only. ucrt64/bin/pkgconf.exe does not have this
    problem. A bare 'pkg-config' resolved via meson's own PATH lookup would
    hit the broken one, since /usr/bin precedes /ucrt64/bin on PATH here
    (needed for cmake/ninja instead -- see switch2_windows.ps1).
    FEAR2_MSYS_ROOT (that same MSYS2 install) is required so this doesn't
    guess at some other devkitPro-bundled MSYS2 (which may not have ucrt64
    packages installed at all; see HANDOVER.md). Elsewhere (Linux/macOS),
    this problem doesn't exist: just use whatever 'pkg-config' PATH finds."""
    if sys.platform not in ('msys', 'cygwin'):
        return 'pkg-config'
    msys_root = os.environ.get('FEAR2_MSYS_ROOT')
    if not msys_root:
        raise SystemExit('Set FEAR2_MSYS_ROOT to the MSYS2 install with ucrt64/bin/pkgconf.exe (switch2_windows.ps1 does this automatically)')
    return tool(Path(msys_root) / 'ucrt64/bin/pkgconf')


def main():
    if '--archive' in sys.argv:
        output = BUILD / ('libdxvk_switch2.a' if SWITCH2 else 'libdxvk_switch.a')
        libraries = sorted(p for p in BUILD.rglob('*.a') if p != output)
        if not libraries:
            raise SystemExit('Build the DXVK static libraries first')
        # GNU ar's MRI script format has no quoting at all -- a path with
        # spaces (this project's, depending on where it's checked out) always
        # breaks its line-based parser ("Syntax error in archive script"),
        # confirmed directly against this exact ar.exe. Every path within
        # BUILD has none past that point, so running with cwd=BUILD and using
        # paths relative to it sidesteps the format's limitation entirely.
        # GNU ar MRI also preserves objects with equal basenames from input archives.
        def archive_path(path):
            return str(Path(path).relative_to(BUILD)).replace('\\', '/')
        script = f'CREATE {archive_path(output)}\n' + ''.join(f'ADDLIB {archive_path(p)}\n' for p in libraries) + 'SAVE\nEND\n'
        subprocess.run([AR, '-M'], input=script, text=True, check=True, cwd=winpath(BUILD))
        print('Merged native D3D9/D3D11/DXGI and internal libraries:', output)
        return
    if not (BASE / '.fear2-stamp').exists():
        raise SystemExit('Run tools/scripts/prepare_sources.sh first')
    stamp = hashlib.sha256(b''.join(p.name.encode() + p.read_bytes() for p in PATCHES) + (BASE / '.fear2-stamp').read_bytes()).hexdigest()
    marker = DEST / '.switch-native-stamp'
    if not marker.exists() or marker.read_text() != stamp:
        if DEST.exists():
            # Accept an already applied, matching prototype patch. Never erase
            # potentially useful local changes to a third-party source copy.
            for patch in PATCHES:
                result = subprocess.run([sys.executable, str(ROOT / 'tools/scripts/apply_source_patch.py'), str(DEST), str(patch), '--reverse-check'], capture_output=True)
                if result.returncode:
                    raise SystemExit('Switch DXVK copy differs: preserve edits and remove build/src/dxvk-switch before refreshing')
        else:
            shutil.copytree(BASE, DEST, ignore=shutil.ignore_patterns('.git'))
            subprocess.run(['git', 'init', '-q', str(DEST)], check=True)
            for patch in PATCHES:
                subprocess.run([sys.executable, str(ROOT / 'tools/scripts/apply_source_patch.py'), str(DEST), str(patch)], check=True)
        marker.write_text(stamp)
    flags = ['-march=armv8-a+crc+crypto', '-mtune=cortex-a57', '-mtp=soft', '-ftls-model=local-exec',
             '-ffunction-sections', '-fdata-sections', '-D__SWITCH__',
             '-I' + winpath(DEPS / 'include'), '-I' + winpath(NX_ROOT / 'include')]
    if SWITCH2:
        flags = ['-mcpu=cortex-a78c+crypto'] + flags[2:] + ['-D__SWITCH2__', '-I' + winpath(SDK / 'portlibs/switch2/include')]
    cross = """[binaries]
c = '""" + tool(SDK / 'devkitA64/bin/aarch64-none-elf-gcc') + """'
cpp = '""" + tool(SDK / 'devkitA64/bin/aarch64-none-elf-g++') + """'
ar = '""" + tool(SDK / 'devkitA64/bin/aarch64-none-elf-ar') + """'
strip = '""" + tool(SDK / 'devkitA64/bin/aarch64-none-elf-strip') + """'
pkg-config = '""" + pkg_config() + """'
[properties]
needs_exe_wrapper = true
pkg_config_libdir = '""" + winpath(DEPS / 'lib/pkgconfig') + """'
[built-in options]
c_args = """ + repr(flags) + '\ncpp_args = ' + repr(flags) + """
[host_machine]
system = 'horizon'
cpu_family = 'aarch64'
cpu = '""" + ('cortex-a78c' if SWITCH2 else 'cortex-a57') + """'
endian = 'little'
"""
    target = ROOT / ('build/dxvk/switch2.cross' if SWITCH2 else 'build/dxvk/switch-dx11.cross')
    target.parent.mkdir(parents=True, exist_ok=True)
    if not target.exists() or target.read_text() != cross:
        target.write_text(cross)


if __name__ == '__main__':
    main()
