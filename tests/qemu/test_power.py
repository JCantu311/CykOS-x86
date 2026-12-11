#!/usr/bin/env python3
"""Restart and power off from the shell.

1. Boot, check the ACPI line, write a file and run ``reboot``: the guest must
   come back to a login prompt and the file must still be there.
2. Write a second file and run ``shutdown``: QEMU must exit on its own (ACPI
   power off) and both files must be on the disk copy.

Run from the repository root:  python3 tests/qemu/test_power.py
"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cykvm import VM, get_file  # noqa: E402


def main():
    failures = 0

    def check(ok, what):
        nonlocal failures
        print(("ok:   " if ok else "FAIL: ") + what)
        if not ok:
            failures += 1

    vm = VM()
    try:
        vm.login()
        out = vm.run("grep ACPI /var/log/log.txt", r"^\[ACPI\]")
        check(out is not None and "through ACPI" in out,
              "ACPI power control found in the boot log")
        out = vm.run("echo before-reboot > /pw1.txt; sync; echo WROTE", r"^WROTE")
        check(out is not None, "first file written")

        vm.clear()
        vm.type("reboot\n")
        again = vm.wait_for(r"Boot sequence complete|login:", 90)
        check(again is not None and vm.proc.poll() is None, "guest restarted")
        vm.login()
        out = vm.run("cat /pw1.txt", r"^before-reboot")
        check(out is not None, "file kept across the restart")

        out = vm.run("echo before-off > /pw2.txt; echo WROTE", r"^WROTE")
        check(out is not None, "second file written")
        vm.clear()
        vm.type("shutdown\n")
        try:
            vm.proc.wait(30)
            exited = True
        except Exception:
            exited = False
            print(vm.text())
        check(exited, "QEMU powered off by itself")
        vm.shutdown()
        a = get_file(vm.disk_path, "pw1.txt", upper=False)
        b = get_file(vm.disk_path, "pw2.txt", upper=False)
        check(a == b"before-reboot\n", f"pw1.txt on disk: {a!r}")
        check(b == b"before-off\n", f"pw2.txt synced at shutdown: {b!r}")
    finally:
        vm.close()

    print(f"== {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
