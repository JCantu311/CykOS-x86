#!/usr/bin/env python3
"""Boot the built image in QEMU and run the in-guest regression programs.

    python3 tests/qemu/run_regressions.py              # every test but the network ones
    python3 tests/qemu/run_regressions.py --net        # also HTTPS git clone
    python3 tests/qemu/run_regressions.py systest jsc  # only these
    python3 tests/qemu/run_regressions.py --list

Each test types a command at CykShell and waits for a summary line such as
``systest: 0 failed``. Tests run in one VM in the order listed; a test that
times out is reported and the VM is restarted for the next one. The exit
status is the number of failed tests. Set CYKVM_WORKDIR to choose where the
per-VM disk copies go (they are deleted afterwards).
"""

import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cykvm import REPO, DEFAULT_IMAGE, VM  # noqa: E402

HELLO_CPP = b"""#include <cstdio>
#include <string>
#include <thread>
#include <vector>
#include <numeric>
int main() {
    std::vector<int> v(7);
    std::iota(v.begin(), v.end(), 3);
    int sum = 0;
    std::thread t([&] { sum = std::accumulate(v.begin(), v.end(), 0); });
    t.join();
    std::printf("gxx-result=%s\\n", std::to_string(sum).c_str());
}
"""

# A shared library built and used with the native GCC on CykOS
# (-specs=cykos-dynamic.specs): an exception thrown in the library is caught
# in the program, through the program's one unwinder.
DYNLIB_CPP = b"""#include <stdexcept>
#include <string>
int lib_add(int a, int b) {
    if (a < 0) throw std::runtime_error("negative");
    return a + b;
}
std::string lib_name() { return "dynlib"; }
"""
DYNMAIN_CPP = b"""#include <cstdio>
#include <stdexcept>
#include <string>
int lib_add(int a, int b);
std::string lib_name();
int main() {
    int r = lib_add(40, 2);
    const char* e = "none";
    try { lib_add(-1, 0); } catch (const std::runtime_error&) { e = "caught"; }
    std::printf("gxxdyn-result=%d %s %s\\n", r, e, lib_name().c_str());
}
"""

# name -> (files to add, command, regex of the finished output, regex of a pass, timeout s, network)
TESTS = {
    "systest": ({}, "/USR/BIN/TESTS/SYSTEST.BIN", r"systest: \d+ failed", r"systest: 0 failed", 300, False),
    "threadtest": ({}, "/USR/BIN/TESTS/THREADTEST.BIN", r"threadtest: \d+ failed", r"threadtest: 0 failed", 300, False),
    "cxxtest": ({}, "/USR/BIN/TESTS/CXXTEST.BIN", r"cxxtest: \d+ failed", r"cxxtest: 0 failed", 120, False),
    "cxxthr": ({}, "/USR/BIN/TESTS/CXXTHR.BIN", r"cxxthreads: \d+ failed", r"cxxthreads: 0 failed", 120, False),
    "dyntest": ({}, "/USR/BIN/TESTS/DYNTEST.BIN", r"dyntest: \d+ failed", r"dyntest: 0 failed", 120, False),
    "ptytest": ({}, "/USR/BIN/TESTS/PTYTEST.BIN", r"ptytest: \d+ failed", r"ptytest: 0 failed", 120, False),
    "shmtest": ({}, "/USR/BIN/TESTS/SHMTEST.BIN", r"shmtest: \d+ failed", r"shmtest: 0 failed", 120, False),
    "unixtest": ({}, "/USR/BIN/TESTS/UNIXTEST.BIN", r"unixtest: \d+ failed", r"unixtest: 0 failed", 120, False),
    "egltest": ({}, "/USR/BIN/TESTS/EGLTEST.BIN", r"egltest: \d+ failed", r"egltest: 0 failed", 300, False),
    "wintest": ({}, "/USR/BIN/TESTS/WINTEST.BIN", r"wintest: \d+ failed", r"wintest: 0 failed", 300, False),
    "gfxtest": ({}, "/USR/BIN/TESTS/GFXTEST.BIN", r"gfxtest: \d+ failed", r"gfxtest: 0 failed", 120, False),
    "jsc": ({"/TMP/JSTEST.JS": os.path.join(REPO, "ports", "wpewebkit", "tests", "jstest.js")},
            "jsc /TMP/JSTEST.JS", r"jstest: \d+ failed", r"jstest: 0 failed", 300, False),
    "gxx": ({"/TMP/HELLO.CPP": HELLO_CPP},
            "g++ -O2 -pthread /TMP/HELLO.CPP -o /TMP/HX.BIN && /TMP/HX.BIN",
            r"gxx-result=\d+", r"gxx-result=42", 600, False),
    "gxx-dynamic": ({"/TMP/DYNLIB.CPP": DYNLIB_CPP, "/TMP/DYNMAIN.CPP": DYNMAIN_CPP},
                    "g++ -O2 -fPIC -shared -nostdlib++ -specs=cykos-dynamic.specs -Wl,-soname,/TMP/LIBDX.SO "
                    "/TMP/DYNLIB.CPP -o /TMP/LIBDX.SO && g++ -O2 -specs=cykos-dynamic.specs /TMP/DYNMAIN.CPP "
                    "-Wl,-Bdynamic /TMP/LIBDX.SO -Wl,-Bstatic -o /TMP/DX.BIN && /TMP/DX.BIN",
                    r"gxxdyn-result=.*|rror", r"gxxdyn-result=42 caught dynlib", 900, False),
    "git-https": ({}, 'git clone https://github.com/octocat/Hello-World /TMP/HW && echo clone-""ok',
                  r"clone-ok|fatal|rror", r"clone-ok", 300, True),
}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("tests", nargs="*", help="tests to run (default: all non-network)")
    ap.add_argument("--image", default=DEFAULT_IMAGE)
    ap.add_argument("--disk", default="ide", choices=["ide", "ahci", "nvme"])
    ap.add_argument("--memory", default="2G")
    ap.add_argument("--net", action="store_true", help="include tests that need the internet")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("-v", "--verbose", action="store_true", help="print the screen after each test")
    args = ap.parse_args()

    if args.list:
        for name, t in TESTS.items():
            print(f"{name:12} {t[1]}" + ("   (network)" if t[5] else ""))
        return 0
    names = args.tests or [n for n, t in TESTS.items() if args.net or not t[5]]
    for n in names:
        if n not in TESTS:
            ap.error(f"unknown test {n}; see --list")

    files = {}
    for n in names:
        files.update(TESTS[n][0])

    results = []
    vm = None
    try:
        for n in names:
            _, cmd, done, ok, timeout, _ = TESTS[n]
            if vm is None:
                vm = VM(args.image, memory=args.memory, disk=args.disk, files=files)
                vm.login()
            start = time.time()
            screen = vm.run(cmd, done, timeout)
            took = time.time() - start
            if screen is None:
                status = "TIMEOUT" if took >= timeout else "FAIL"
                screen = vm.text()
            elif re.search(ok, screen, re.M):
                status = "PASS"
            else:
                status = "FAIL"
            results.append((n, status, took))
            print(f"{status:8} {n:12} {took:6.1f}s", flush=True)
            if args.verbose or status != "PASS":
                print("    | " + "\n    | ".join(line for line in screen.splitlines() if line.strip()), flush=True)
            if status == "TIMEOUT" or vm.proc.poll() is not None:
                vm.close()
                vm = None
    finally:
        if vm:
            vm.close()
    failed = sum(1 for _, s, _ in results if s != "PASS")
    print(f"{len(results) - failed}/{len(results)} passed")
    return failed


if __name__ == "__main__":
    sys.exit(main())
