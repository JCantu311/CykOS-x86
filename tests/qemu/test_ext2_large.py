#!/usr/bin/env python3
"""Large files on the ext2 root: triple-indirect blocks.

With 1 KiB blocks, files past 12 + 256 + 65536 blocks (about 64.3 MiB) need
the triple-indirect tree. This puts a 70 MiB file into a copy of the image
(debugfs builds the tree), boots it, has /bin/sh copy the file (the kernel
reads and writes through the tree), truncates a third copy back below the
boundary and deletes the original. It then checks the copies byte for byte
and runs e2fsck on the result.

    python3 tests/qemu/test_ext2_large.py [--image IMG]
"""

import argparse
import hashlib
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cykvm import DEFAULT_IMAGE, VM, _root_partition, get_file  # noqa: E402

SIZE = 70 * 1024 * 1024
SMALL = 1000 * 1000
SCRIPT = b"""cat /TMP/BIG.DAT > /TMP/BIG2.DAT &&
cat /TMP/BIG2.DAT > /TMP/BIG3.DAT &&
truncate -s 1000000 /TMP/BIG3.DAT &&
rm /TMP/BIG.DAT
echo copy-$?
"""


def pattern(size):
    block = hashlib.sha256(b"cykos").digest() * 32           # 1 KiB
    out = bytearray()
    i = 0
    while len(out) < size:
        out += i.to_bytes(4, "little") + block[4:]
        i += 1
    return bytes(out[:size])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--image", default=DEFAULT_IMAGE)
    args = ap.parse_args()
    data = pattern(SIZE)
    failures = 0

    vm = VM(args.image, files={"/TMP/BIG.DAT": data, "/TMP/BIG.SH": SCRIPT}, grow_mb=192)
    try:
        vm.login()
        cmd = "sh /TMP/BIG.SH"
        screen = vm.run(cmd, r"copy-\d+", 600)
        ok = screen is not None and "copy-0" in screen
        print(("PASS" if ok else "FAIL") + " guest copies the 70 MiB file, truncates a copy and deletes the original")
        if not ok:
            failures += 1
            print(vm.text())
        vm.shutdown()
        disk = vm.disk_path
        for name, want in (("/TMP/BIG2.DAT", data), ("/TMP/BIG3.DAT", data[:SMALL]), ("/TMP/BIG.DAT", None)):
            got = get_file(disk, name)
            ok = got == want
            what = "is gone" if want is None else "matches"
            print(("PASS" if ok else "FAIL") + f" {name} {what} ({0 if got is None else len(got)} bytes)")
            failures += not ok
        start, count = _root_partition(disk)
        with tempfile.TemporaryDirectory(dir=vm.dir) as tmp:
            part = os.path.join(tmp, "root.img")
            subprocess.run(["dd", f"if={disk}", f"of={part}", "bs=512", f"skip={start}",
                            f"count={count}", "status=none"], check=True)
            r = subprocess.run(["e2fsck", "-fn", part], capture_output=True, text=True)
            ok = r.returncode == 0
            print(("PASS" if ok else "FAIL") + " e2fsck -fn finds no errors")
            if not ok:
                print(r.stdout[-2000:])
            failures += not ok
    finally:
        vm.close()
    print(f"ext2-large: {failures} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
