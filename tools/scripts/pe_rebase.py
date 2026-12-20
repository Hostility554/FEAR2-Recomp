"""Rebase a 32-bit PE DLL to a new preferred ImageBase by applying its own
base-relocation table, so it can be lifted at a non-conflicting guest address.
Standard PE loader behavior (IMAGE_REL_BASED_HIGHLOW), done once, offline.

FEAR2.exe's Lithtech engine satellite DLLs (GameDatabase.dll, LTMemory.dll,
StringEditRuntime.dll) all share the same default ImageBase (0x10000000), so
at most one of the three can keep it. This project's fixed layout:

    GameDatabase.dll       0x10000000 (unchanged -- kept its own default)
    LTMemory.dll            0x10100000 (rebase here with this script)
    StringEditRuntime.dll   0x10200000 (rebase here with this script)

Run once per game copy, same as Steamless: see HANDOVER.md and
docs/STATUS.md. Write the output next to the original as "<name>.rebased.dll";
runtime/src/modules.cpp and platform/sdl/sdl_main.cpp expect that name.

    python pe_rebase.py ltmemory.dll ltmemory.rebased.dll 0x10100000
    python pe_rebase.py stringeditruntime.dll stringeditruntime.rebased.dll 0x10200000
"""
import struct
import sys


def rebase(data: bytes, new_base: int) -> bytes:
    data = bytearray(data)
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    coff = e_lfanew + 4
    machine, nsec, ts, ptrsym, nsym, optsize, chars = struct.unpack_from("<HHIIIHH", data, coff)
    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic != 0x10B:
        raise SystemExit(f"not a PE32 (magic 0x{magic:X}); PE32+ is not handled here")
    old_base = struct.unpack_from("<I", data, opt + 28)[0]
    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]
    num_dirs = struct.unpack_from("<I", data, opt + 92)[0]
    dir_off = opt + 96
    if num_dirs < 6:
        raise SystemExit("no base relocation directory")
    reloc_rva, reloc_size = struct.unpack_from("<II", data, dir_off + 5 * 8)

    sec_off = coff + 20 + optsize
    sections = []
    for i in range(nsec):
        name, vsize, vaddr, rawsize, rawptr = struct.unpack_from("<8sIIII", data, sec_off + i * 40)
        sections.append((name.rstrip(b"\x00"), vsize, vaddr, rawsize, rawptr))

    def rva_to_off(rva: int) -> int:
        for name, vsize, vaddr, rawsize, rawptr in sections:
            span = vsize if vsize else rawsize
            if vaddr <= rva < vaddr + span:
                return rawptr + (rva - vaddr)
        raise SystemExit(f"RVA 0x{rva:X} is not in any section")

    delta = (new_base - old_base) & 0xFFFFFFFF

    pos = rva_to_off(reloc_rva)
    end = pos + reloc_size
    n_entries = 0
    while pos < end:
        page_rva, block_size = struct.unpack_from("<II", data, pos)
        if block_size == 0:
            break
        count = (block_size - 8) // 2
        for k in range(count):
            entry = struct.unpack_from("<H", data, pos + 8 + k * 2)[0]
            typ, off = entry >> 12, entry & 0xFFF
            if typ == 0:
                continue  # IMAGE_REL_BASED_ABSOLUTE: padding, skip
            if typ != 3:
                raise SystemExit(f"unsupported relocation type {typ} at page 0x{page_rva:X}")
            foff = rva_to_off(page_rva + off)
            (val,) = struct.unpack_from("<I", data, foff)
            struct.pack_into("<I", data, foff, (val + delta) & 0xFFFFFFFF)
            n_entries += 1
        pos += block_size

    struct.pack_into("<I", data, opt + 28, new_base)
    print(f"rebased 0x{old_base:08X} -> 0x{new_base:08X}, {n_entries} relocation entries patched, "
          f"SizeOfImage 0x{size_of_image:X}")
    return bytes(data)


if __name__ == "__main__":
    in_path, out_path, new_base_s = sys.argv[1], sys.argv[2], sys.argv[3]
    new_base = int(new_base_s, 0)
    with open(in_path, "rb") as f:
        data = f.read()
    out = rebase(data, new_base)
    with open(out_path, "wb") as f:
        f.write(out)
    print(f"wrote {out_path}")
