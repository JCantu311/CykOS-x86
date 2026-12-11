#!/usr/bin/env python3
"""Run the X server (Xcykws) and a few X clients in a cykws session.

    python3 tests/qemu/test_x11.py               # run and check
    python3 tests/qemu/test_x11.py --shots DIR   # keep screendumps

The test boots a copy of the image and starts ``cykws -t SECONDS -e sh.bin
SCRIPT``. The script starts ``Xcykws :0``, runs xdpyinfo twice (the server
resets between the two, when its last client leaves), then starts twm, xeyes,
xclock and xev. Once the clients are up the test moves the pointer into the
xev window, clicks and types through the QEMU monitor. Afterwards it reads
the logs back from the disk copy with debugfs and checks:

- both xdpyinfo runs reached the server and saw X.Org 21.1.26;
- the window manager and clients connected (no "unable to open display");
- xev reported the button press and the keys typed (``a``, then Shift+b as
  ``B``).

The exit status is the number of failed checks. Needs the image built with
the X ports (``ports/x11-libs``, ``ports/xorg-server``, ``ports/x11-apps``)
and debugfs on the build machine.
"""

import argparse
import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cykvm import DEFAULT_IMAGE, VM, _root_partition  # noqa: E402

SECONDS = 140

SCRIPT = b"""echo start > /var/log/xt.log
/usr/bin/Xcykws :0 -title X > /var/log/xserver.log 2>&1 &
sleep 15
DISPLAY=:0 /usr/bin/xdpyinfo > /var/log/xdpyinfo.log 2>&1
echo xdpyinfo $? >> /var/log/xt.log
sleep 10
DISPLAY=:0 /usr/bin/xdpyinfo > /var/log/xdpyinfo2.log 2>&1
echo xdpyinfo2 $? >> /var/log/xt.log
DISPLAY=:0 /usr/bin/twm > /var/log/twm.log 2>&1 &
sleep 3
DISPLAY=:0 /usr/bin/xeyes -geometry 150x100+20+20 > /var/log/xeyes.log 2>&1 &
DISPLAY=:0 /usr/bin/xclock -geometry 150x150+200+20 > /var/log/xclock.log 2>&1 &
DISPLAY=:0 /usr/bin/xev -geometry 300x200+500+300 > /var/log/xev.log 2>&1 &
echo clients >> /var/log/xt.log
sleep 300
"""

LOGS = ["xt.log", "xserver.log", "xdpyinfo.log", "xdpyinfo2.log", "twm.log", "xeyes.log", "xclock.log", "xev.log"]


def read_logs(vm):
    start, count = _root_partition(vm.disk_path)
    part = os.path.join(vm.dir, "root.img")
    subprocess.run(["dd", f"if={vm.disk_path}", f"of={part}", "bs=512", f"skip={start}", f"count={count}",
                    "status=none"], check=True)
    out = {}
    for name in LOGS:
        r = subprocess.run(["debugfs", "-R", f"cat /VAR/LOG/{name}", part], capture_output=True)
        out[name] = r.stdout.decode(errors="replace")
    os.remove(part)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", default=DEFAULT_IMAGE)
    ap.add_argument("--shots", help="directory for screendumps")
    args = ap.parse_args()
    if not shutil.which("debugfs"):
        print("test_x11: debugfs is needed", file=sys.stderr)
        return 1
    if args.shots:
        os.makedirs(args.shots, exist_ok=True)

    with VM(image=args.image, files={"/HOME/USER/X11TEST.SH": SCRIPT}) as vm:
        vm.login()
        vm.type(f"/usr/bin/cykws -t {SECONDS} -e /usr/bin/sh.bin /home/user/x11test.sh\n")
        time.sleep(70)   # the server, both xdpyinfo runs and the clients
        if args.shots:
            vm.monitor(f"screendump {os.path.join(os.path.abspath(args.shots), 'clients.ppm')}")
        # The pointer starts in the middle of the screen: go to the top left
        # corner, then into the xev window.
        for _ in range(6):
            vm.monitor("mouse_move -300 -300")
            time.sleep(0.3)
        for _ in range(10):
            vm.monitor("mouse_move 60 40")
            time.sleep(0.3)
        vm.monitor("mouse_button 1")
        time.sleep(0.2)
        vm.monitor("mouse_button 0")
        time.sleep(1)
        for key in ["a", "shift-b"]:
            vm.monitor(f"sendkey {key}")
            time.sleep(0.5)
        time.sleep(2)
        if args.shots:
            vm.monitor(f"screendump {os.path.join(os.path.abspath(args.shots), 'input.ppm')}")
        time.sleep(max(0, SECONDS - 85))
        vm.type("sync\n")
        time.sleep(4)
        vm.shutdown()
        logs = read_logs(vm)

    failed = 0

    def check(ok, what):
        nonlocal failed
        print(f"{'ok  ' if ok else 'FAIL'} {what}")
        if not ok:
            failed += 1

    check("X.Org version: 21.1.26" in logs["xdpyinfo.log"], "xdpyinfo reaches the server")
    check("X.Org version: 21.1.26" in logs["xdpyinfo2.log"], "xdpyinfo reaches the server after a reset")
    clients = ["twm.log", "xeyes.log", "xclock.log", "xev.log"]
    check(all("open display" not in logs[c] for c in clients), "twm, xeyes, xclock and xev connect")
    xev = logs["xev.log"]
    check("ButtonPress event" in xev and "button 1," in xev, "xev sees the click")
    check('(keysym 0x61, a)' in xev, "xev sees the key a")
    check('(keysym 0x42, B)' in xev and "Shift_L" in xev, "xev sees Shift+b as B")
    if failed:
        for name, text in logs.items():
            print(f"===== {name}\n{text[:3000]}")
    print(f"test_x11: {failed} failed")
    return failed


if __name__ == "__main__":
    sys.exit(main())
