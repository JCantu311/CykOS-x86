"""The int 0x80 ABI is defined once, in libc/include/cykos/syscall.h.

C code includes that header. Rust code cannot, so its copies of the numbers
are checked here against the header.
"""
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = os.path.join(ROOT, "libc", "include", "cykos", "syscall.h")
RUST_SOURCES = [
    os.path.join(ROOT, "apps", "cykos.rs"),
    os.path.join(ROOT, "src", "user", "syscall.rs"),
]
C_DEFINE = re.compile(r"^#define\s+(SYS_[A-Z0-9_]+)\s+(\d+)\b", re.M)
RUST_CONST = re.compile(r"^\s*(?:pub\s+)?const\s+(SYS_[A-Z0-9_]+)\s*:\s*u32\s*=\s*(\d+)\s*;", re.M)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


class SyscallAbiTests(unittest.TestCase):
    def test_header_numbers_are_unique(self):
        numbers = {}
        for name, value in C_DEFINE.findall(read(HEADER)):
            self.assertNotIn(name, numbers, f"{name} defined twice")
            numbers[name] = int(value)
        by_value = {}
        for name, value in numbers.items():
            self.assertNotIn(value, by_value,
                             f"{name} and {by_value.get(value)} share number {value}")
            by_value[value] = name

    def test_rust_constants_match_header(self):
        canonical = {name: int(value) for name, value in C_DEFINE.findall(read(HEADER))}
        for path in RUST_SOURCES:
            for name, value in RUST_CONST.findall(read(path)):
                with self.subTest(file=os.path.relpath(path, ROOT), name=name):
                    self.assertIn(name, canonical, "not in libc/include/cykos/syscall.h")
                    self.assertEqual(int(value), canonical[name])

    def test_no_private_c_definitions(self):
        """C sources must include <cykos/syscall.h> instead of redefining numbers."""
        offenders = []
        for top in ("src", "libc", "apps", "ports"):
            for dirpath, _, files in os.walk(os.path.join(ROOT, top)):
                for file in files:
                    if not file.endswith((".c", ".h")):
                        continue
                    path = os.path.join(dirpath, file)
                    if os.path.samefile(path, HEADER):
                        continue
                    if C_DEFINE.search(read(path)):
                        offenders.append(os.path.relpath(path, ROOT))
        self.assertEqual(offenders, [])


if __name__ == "__main__":
    unittest.main()
