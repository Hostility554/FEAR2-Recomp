#!/usr/bin/env python3
"""Extract the FEAR 2 Loki shader library from a game .Arch01 into loose FXO files."""
from __future__ import annotations
import argparse
import re
import struct
import zlib
from pathlib import Path, PurePosixPath

ARCH_HEADER = struct.Struct("<12I")
FILE_ENTRY = struct.Struct("<8I")
FOLDER_ENTRY = struct.Struct("<4I")
FXO_PATH = re.compile(rb"[A-Za-z0-9_./\\-]+\.fxo\x00", re.IGNORECASE)

def string_at(table: bytes, offset: int) -> str:
    if offset >= len(table):
        raise ValueError(f"name-table offset {offset} is out of range")
    end = table.find(b"\0", offset)
    if end < 0:
        end = len(table)
    return table[offset:end].decode("utf-8", "strict")

def decompress_arch_blocks(data: bytes) -> bytes:
    out = bytearray()
    pos = 0
    while pos < len(data):
        if len(data) - pos < 8:
            raise ValueError("truncated ARCH block header")
        compressed_size, raw_size = struct.unpack_from("<II", data, pos)
        pos += 8
        end = pos + compressed_size
        if end > len(data):
            raise ValueError("truncated ARCH compressed block")
        block = data[pos:end]
        pos = end + ((-compressed_size) & 3)
        try:
            raw = zlib.decompress(block)
        except zlib.error:
            raw = zlib.decompress(block, -15)
        if len(raw) != raw_size:
            raise ValueError(f"ARCH block size mismatch: expected {raw_size}, got {len(raw)}")
        out.extend(raw)
    return bytes(out)

def read_shaderlib(archive: Path) -> bytes:
    with archive.open("rb") as f:
        header = ARCH_HEADER.unpack(f.read(ARCH_HEADER.size))
        name_table_size, folder_count, file_count = header[2:5]
        names = f.read(name_table_size)
        if len(names) != name_table_size:
            raise ValueError("truncated ARCH name table")
        entries = [FILE_ENTRY.unpack(f.read(FILE_ENTRY.size)) for _ in range(file_count)]
        if any(len_entry != FILE_ENTRY.size for len_entry in (FILE_ENTRY.size,)):
            raise AssertionError("unexpected entry size")
        folders = [FOLDER_ENTRY.unpack(f.read(FOLDER_ENTRY.size)) for _ in range(folder_count)]
        index = 0
        target = None
        for folder_offset, _, _, count in folders:
            folder = string_at(names, folder_offset).replace("/", "\\").strip("\\")
            for _ in range(count):
                if index >= len(entries):
                    raise ValueError("ARCH folder table exceeds file table")
                entry = entries[index]
                index += 1
                name = string_at(names, entry[0]).replace("/", "\\").strip("\\")
                if (folder + "\\" + name).lower() == "shaderlibraries\\loki.shaderlib":
                    target = entry
        if target is None:
            raise FileNotFoundError("shaderlibraries\\loki.shaderlib not found in ARCH")
        _, offset, _, compressed_size, _, raw_size, _, method = target
        f.seek(offset)
        payload = f.read(compressed_size)
        if len(payload) != compressed_size:
            raise ValueError("truncated shader library payload")
    if method == 0:
        raw = payload
    elif method == 9:
        raw = decompress_arch_blocks(payload)
    else:
        raise ValueError(f"unsupported ARCH compression method {method}")
    if len(raw) != raw_size:
        raise ValueError(f"shaderlib size mismatch: expected {raw_size}, got {len(raw)}")
    return raw

def extract_shaderlib(shaderlib: bytes, game_root: Path) -> tuple[int, int]:
    if len(shaderlib) < 20 or shaderlib[:4] != b"SHLB":
        raise ValueError("invalid SHLB header")
    magic, version, count, _, _ = struct.unpack_from("<5I", shaderlib)
    if magic != 0x424C4853 or version != 1:
        raise ValueError(f"unsupported SHLB header/version: {magic:08X}/{version}")
    matches = [m for m in FXO_PATH.finditer(shaderlib) if m.group()[:-1].lower().startswith(b"shaders\\")]
    if len(matches) != count:
        raise ValueError(f"SHLB entry count mismatch: header={count}, paths={len(matches)}")
    game_root = game_root.resolve()
    changed = 0
    input_bytes = 0
    for i, match in enumerate(matches):
        relative = match.group()[:-1].decode("utf-8", "strict").replace("\\", "/")
        rel = PurePosixPath(relative)
        if rel.is_absolute() or ".." in rel.parts:
            raise ValueError(f"unsafe shader path {relative!r}")
        start = (match.end() + 3) & ~3
        end = matches[i + 1].start() if i + 1 < len(matches) else len(shaderlib)
        payload = shaderlib[start:end]
        if len(payload) < 32 or payload[:4] != b"SRHR":
            raise ValueError(f"invalid SRHR payload for {relative}")
        input_bytes += len(payload) - 32
        output = (game_root / Path(*rel.parts)).resolve()
        if game_root not in output.parents:
            raise ValueError(f"shader path escaped output root: {relative!r}")
        output.parent.mkdir(parents=True, exist_ok=True)
        if not output.exists() or output.read_bytes() != payload:
            output.write_bytes(payload)
            changed += 1
    return len(matches), changed

def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("game_root", type=Path, help="Game directory that contains the shaders/ folder")
    args = parser.parse_args()
    count, changed = extract_shaderlib(read_shaderlib(args.archive), args.game_root)
    print(f"FXO entries: {count}; files written/updated: {changed}")

if __name__ == "__main__":
    main()