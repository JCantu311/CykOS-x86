#!/usr/bin/env python3
"""Export kernel symbol addresses from a linker map as a linker script.

The standalone shell (SHELL.BIN) is linked against the BIOS kernel's symbols
so it can call kernel functions directly. Only addresses inside the kernel
image window (0x10000..0x90000) are exported.

Usage: export-kernel-syms.py MAP OUTPUT [--exclude NAME ...]
"""
import argparse
import re
import sys

KERNEL_START = 0x10000
KERNEL_END = 0x90000
NAME = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
GNU_LD = re.compile(r"\b0x([0-9a-fA-F]{4,16})\s+([A-Za-z_][A-Za-z0-9_]*)\b")
HEX = re.compile(r"^[0-9a-fA-F]{4,16}$")


def parse_map(path):
    symbols = {}
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            match = GNU_LD.search(line)  # GNU ld: "0x00012345  name"
            if match:
                address, name = int(match.group(1), 16), match.group(2)
            else:  # ld.lld: "00012345 ... name"
                parts = line.split()
                if len(parts) < 2 or not HEX.match(parts[0]) or not NAME.match(parts[-1]):
                    continue
                address, name = int(parts[0], 16), parts[-1]
            if KERNEL_START <= address < KERNEL_END and name not in symbols:
                symbols[name] = address
    return symbols


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("map")
    parser.add_argument("output")
    parser.add_argument("--exclude", action="append", default=[])
    args = parser.parse_args()

    symbols = parse_map(args.map)
    for name in args.exclude:
        symbols.pop(name, None)
    with open(args.output, "w") as out:
        for name, address in sorted(symbols.items()):
            out.write(f"{name} = 0x{address:08x};\n")
    if not args.exclude:
        print(f"  -> Exported {len(symbols)} kernel symbols.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
