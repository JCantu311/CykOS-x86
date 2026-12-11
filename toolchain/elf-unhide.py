#!/usr/bin/env python3
"""Gives hidden global symbols of ELF32 relocatable objects default
visibility, in place: elf-unhide.py PREFIX[,PREFIX...] FILE.o...

libgcc.a builds its unwinder with hidden symbols (GCC expects a shared
libgcc_s to provide it to libraries). CykOS has no libgcc_s, so
toolchain/build-cross-toolchain.sh makes a copy of the unwinder objects whose
_Unwind_* and frame registration functions a dynamically linked program can
export to its shared libraries (toolchain/cykos-dynamic.specs)."""
import struct
import sys


def unhide(path, prefixes):
    with open(path, "rb") as f:
        data = bytearray(f.read())
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise SystemExit(f"{path}: not a little-endian ELF32 file")
    shoff, = struct.unpack_from("<I", data, 32)
    shentsize, shnum = struct.unpack_from("<HH", data, 46)
    sections = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    changed = 0
    for sh in sections:
        if sh[1] != 2:   # SHT_SYMTAB
            continue
        strtab = sections[sh[6]]
        for offset in range(sh[4], sh[4] + sh[5], 16):
            name_offset, _, _, info, other, shndx = struct.unpack_from("<IIIBBH", data, offset)
            if info >> 4 == 0 or shndx == 0 or other & 3 != 2:   # global, defined, STV_HIDDEN
                continue
            start = strtab[4] + name_offset
            name = bytes(data[start:data.index(0, start)]).decode()
            if name.startswith(prefixes):
                data[offset + 13] = other & ~3
                changed += 1
    with open(path, "wb") as f:
        f.write(data)
    return changed


if __name__ == "__main__":
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    wanted = tuple(sys.argv[1].split(","))
    for path in sys.argv[2:]:
        print(f"{path}: {unhide(path, wanted)} symbol(s) made visible")
