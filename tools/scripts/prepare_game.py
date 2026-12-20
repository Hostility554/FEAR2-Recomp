#!/usr/bin/env python3
"""Prepare your own copy of F.E.A.R. 2 for the Switch 2 port.

Takes the PC game folder (Steam, v1.1) and writes the SD card layout the NRO
expects:

    <output>/switch/fear2/FEAR 2/                     game data
    <output>/switch/fear2/FEAR 2/FEAR2.exe            the DRM-free (Steamless) executable
    <output>/switch/fear2/FEAR 2/GameDatabase.dll
    <output>/switch/fear2/FEAR 2/ltmemory.rebased.dll
    <output>/switch/fear2/FEAR 2/stringeditruntime.rebased.dll
    <output>/switch/fear2/FEAR 2/Game/gameclient.rebased.dll
    <output>/switch/fear2/FEAR 2/Game/gameserver.rebased.dll
    <output>/switch/fear2/FEAR 2/Game/clientfx.rebased.dll
    <output>/switch/fear2/FEAR 2/Game/shaders/...     Loki shader library, extracted
    <output>/switch/fear2/FEAR2.nro                   only with --nro

<output> is normally the root of the SD card (e.g. E:\\), or any folder whose
"switch" subfolder you copy to the SD card later.

The recompiled game only runs against the exact files it was built from, so
every generated file is checked against its known SHA-256.

The Steam FEAR2.exe is DRM-wrapped. Unwrap it once with Steamless
(https://github.com/atom0s/Steamless); it writes FEAR2.exe.unpacked.exe next
to the original, which this script picks up automatically.

Usage:
    python prepare_game.py "<FEAR 2 game folder>" "<SD card root or output folder>"
    python prepare_game.py "<game>" "<out>" --no-copy     # data already copied; only write the prepared files
    python prepare_game.py "<game>" "<out>" --nro FEAR2.nro

Only the Python 3.8+ standard library is needed. The game folder is never modified.
"""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import io
import os
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pe_rebase import rebase  # noqa: E402
from extract_fear2_shaderlib import extract_shaderlib, read_shaderlib  # noqa: E402

WRAPPED_EXE = "168bd3172ece5c83bfd7d2f4621add597db3556acd6d9abf9fad2ae8db509c0e"
UNWRAPPED_EXE = "bf3f9efe3d193154b12035a9f9c318ae8f776f4717922d949a0ae92c1cebf86c"

# (source path in the game folder, output path, new image base or None, expected SHA-256 of output)
MODULES = [
    ("gamedatabase.dll", "GameDatabase.dll", None,
     "e70757af7c846f60b8fd8972653aaa3771b2deb9e393358a7e122f54bf251fc7"),
    ("ltmemory.dll", "ltmemory.rebased.dll", 0x10100000,
     "a6729c4af9875d0cbbce33f78dd13ac90ad02623966867b5703ab93d2595ba81"),
    ("stringeditruntime.dll", "stringeditruntime.rebased.dll", 0x10200000,
     "e9adbcfe4547547d1521eddf66258a8a865e9c80fa2bde486df4a0c5a37f72f8"),
    ("Game/gameclient.dll", "Game/gameclient.rebased.dll", 0x10300000,
     "aa802090cd5520a1e18f87a8367edd0133304d5dc8d2785d57bcb5d859034165"),
    ("Game/gameserver.dll", "Game/gameserver.rebased.dll", 0x10600000,
     "c0b88146c5fd25bc77005250db8643a826ee10a950e77d46828501a87dd8c93f"),
    ("Game/clientfx.fxd", "Game/clientfx.rebased.dll", 0x10A00000,
     "089777a294e611d3cae90be76cbd87f40bfa24bf12ac5d43b140a2cbadb14958"),
]

# Not needed on the console: installers, Steam/DRM leftovers, files replaced above.
SKIP_DIRS = {"support"}
SKIP_FILES = {
    "fear2.exe", "fear2.exe.unpacked.exe", "fear2.exe.original.exe",
    "gamedatabase.dll", "ltmemory.dll", "stringeditruntime.dll",
    "steam_api.dll", "binkw32.dll", "eula.rtf", "install.vdf", "readme.txt",
}


class SetupError(Exception):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_ci(root: Path, relative: str) -> Path | None:
    """Find a file by relative path, ignoring case (Steam installs vary)."""
    current = root
    for part in relative.split("/"):
        if not current.is_dir():
            return None
        match = next((p for p in current.iterdir() if p.name.lower() == part.lower()), None)
        if match is None:
            return None
        current = match
    return current if current.is_file() else None


def write_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def find_unwrapped_exe(game: Path, explicit: Path | None) -> Path:
    candidates = [explicit] if explicit else [
        find_ci(game, "FEAR2.exe.unpacked.exe"), find_ci(game, "FEAR2.exe")]
    saw_wrapped = False
    for candidate in candidates:
        if candidate is None or not candidate.is_file():
            continue
        digest = sha256_file(candidate)
        if digest == UNWRAPPED_EXE:
            return candidate
        if digest == WRAPPED_EXE:
            saw_wrapped = True
    if saw_wrapped:
        raise SetupError(
            "Only the DRM-wrapped Steam FEAR2.exe was found.\n"
            "  Unwrap it with Steamless (https://github.com/atom0s/Steamless): open FEAR2.exe,\n"
            "  click Unpack File, then run this script again. It picks up FEAR2.exe.unpacked.exe.")
    raise SetupError(
        "No supported FEAR2.exe found. This port needs the Steam release, version 1.1,\n"
        f"  unwrapped with Steamless (SHA-256 {UNWRAPPED_EXE}).\n"
        "  If your unwrapped exe has a different name, pass it with --exe.")


def copy_game_data(game: Path, dest: Path) -> None:
    files = []
    for dirpath, dirnames, filenames in os.walk(game):
        rel_dir = Path(dirpath).relative_to(game)
        if rel_dir == Path("."):
            dirnames[:] = [d for d in dirnames if d.lower() not in SKIP_DIRS]
            filenames = [f for f in filenames if f.lower() not in SKIP_FILES]
        filenames = [f for f in filenames if not f.lower().endswith(".rebased.dll")]
        files.extend(rel_dir / f for f in filenames)
    total = sum((game / f).stat().st_size for f in files)
    done = 0
    print(f"Copying game data: {len(files)} files, {total / 2**30:.1f} GiB")
    for i, rel in enumerate(sorted(files), 1):
        src, dst = game / rel, dest / rel
        size = src.stat().st_size
        if dst.is_file() and dst.stat().st_size == size:
            done += size
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        tmp = dst.with_name(dst.name + ".tmp")
        with src.open("rb") as fi, tmp.open("wb") as fo:
            while True:
                chunk = fi.read(8 << 20)
                if not chunk:
                    break
                fo.write(chunk)
                done += len(chunk)
                print(f"\r  {done / 2**30:6.1f} / {total / 2**30:.1f} GiB  ({i}/{len(files)}) {rel.as_posix()[:50]:<50}",
                      end="", flush=True)
        os.replace(tmp, dst)
    print(f"\r  {total / 2**30:6.1f} / {total / 2**30:.1f} GiB  done{' ' * 60}")


def write_modules(game: Path, dest: Path) -> None:
    print("Writing recompiled modules:")
    for src_rel, out_rel, base, expected in MODULES:
        src = find_ci(game, src_rel)
        if src is None:
            raise SetupError(f"{src_rel} is missing from the game folder")
        data = src.read_bytes()
        if base is not None:
            with contextlib.redirect_stdout(io.StringIO()):
                data = rebase(data, base)
        digest = sha256_bytes(data)
        if digest != expected:
            raise SetupError(
                f"{out_rel} does not match the recompiled build (got {digest[:16]}..., want {expected[:16]}...).\n"
                f"  {src_rel} is not from the Steam v1.1 release, or the file is damaged. Verify the game files in Steam.")
        write_atomic(dest / out_rel, data)
        print(f"  {out_rel:<34} ok")


def extract_shaders(game: Path, dest: Path) -> None:
    for archive in sorted(game.glob("*.Arch01")):
        try:
            shaderlib = read_shaderlib(archive)
        except (FileNotFoundError, ValueError):
            continue
        count, changed = extract_shaderlib(shaderlib, dest / "Game")
        print(f"Shaders: {count} extracted from {archive.name} ({changed} written)")
        return
    raise SetupError("Shader library (shaderlibraries\\loki.shaderlib) not found in any .Arch01 file")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Prepare your F.E.A.R. 2 (Steam v1.1) game folder for the Switch 2 port.")
    parser.add_argument("game", type=Path, help="FEAR 2 game folder (the one containing FEAR2.exe)")
    parser.add_argument("output", type=Path, help="SD card root, or a folder to copy to the SD card later")
    parser.add_argument("--exe", type=Path, help="Path to the Steamless-unwrapped FEAR2.exe, if not in the game folder")
    parser.add_argument("--nro", type=Path, help="Also copy this FEAR2.nro into switch/fear2/")
    parser.add_argument("--no-copy", action="store_true",
                        help="Do not copy the game data (it is already in place); only write the prepared files")
    args = parser.parse_args()

    game = args.game.resolve()
    root = args.output.resolve() / "switch" / "fear2"
    dest = root / "FEAR 2"
    try:
        if not game.is_dir() or find_ci(game, "FEAR2.exe") is None and args.exe is None:
            raise SetupError(f"{game} does not look like a FEAR 2 folder (no FEAR2.exe)")
        if dest == game or game in dest.parents:
            raise SetupError("The output folder must be outside the game folder")
        exe = find_unwrapped_exe(game, args.exe)
        print(f"Game folder: {game}")
        print(f"Executable:  {exe.name} (unwrapped v1.1, verified)")
        print(f"Output:      {dest}")

        if not args.no_copy:
            copy_game_data(game, dest)
        dest.mkdir(parents=True, exist_ok=True)
        write_atomic(dest / "FEAR2.exe", exe.read_bytes())
        print("  FEAR2.exe                          ok")
        write_modules(game, dest)
        extract_shaders(game, dest)
        if args.nro:
            shutil.copyfile(args.nro, root / "FEAR2.nro")
            print("Copied FEAR2.nro")
    except SetupError as e:
        print(f"\nERROR: {e}", file=sys.stderr)
        return 1

    print(f"\nDone. Put the 'switch' folder from {args.output.resolve()} on the root of your SD card"
          f" (skip this if that is the SD card),\nthen launch FEAR2.nro from the homebrew loader.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
