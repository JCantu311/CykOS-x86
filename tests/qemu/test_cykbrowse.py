#!/usr/bin/env python3
"""Run cykbrowse (WPE WebKit) in a cykws session and check what it prints.

    python3 tests/qemu/test_cykbrowse.py               # the local pages
    python3 tests/qemu/test_cykbrowse.py --net         # also example.com, Wikipedia, GitHub
    python3 tests/qemu/test_cykbrowse.py input         # only this one
    python3 tests/qemu/test_cykbrowse.py --shots DIR   # keep screendumps
    python3 tests/qemu/test_cykbrowse.py --backtrace   # abort() prints return addresses

For each page the test boots a copy of the image, starts
``cykws -t SECONDS -e sh.bin SCRIPT``, where the script runs cykbrowse with
its output in /var/log/cykbrowse.log, then reads the log back from the disk
copy with debugfs. A page passes when cykbrowse printed its expected lines
in order (``loaded``, ``title``, ``certificate``, ``download``...) and its
web process did not end. The local page's title is set by JavaScript, so it
also checks that scripts run. The input page reports keystrokes, a click on
a link and scrolling in its title, which the test sends through the QEMU
monitor (``sendkey``, ``mouse_button``, ``mouse_move`` with a wheel step)
once the page has loaded; the clipboard and select pages copy and paste
through the desktop clipboard (checked with ``cykclip``), and the download
page saves a page with Ctrl+S and downloads a file WebKit cannot show; the
tabs, findzoom and bookmarks pages drive those features with their keys. The
exit status is the number of failed pages. Needs the image built with the WebKit ports
(``ports/build-all.sh``) and debugfs on the build machine.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cykvm import DEFAULT_IMAGE, VM, _root_partition  # noqa: E402

PAGE = b"""<!DOCTYPE html>
<html><head><title>CykOS WebKit test</title>
<style>
body { font-family: sans-serif; background: #e8eef7; margin: 20px; }
h1 { color: #1a4c9c; }
.box { width: 200px; height: 80px; background: linear-gradient(90deg, #c33, #33c); border-radius: 12px; }
</style></head>
<body><h1>Hello from WebKit on CykOS</h1>
<div class="box"></div>
<p id="js">JavaScript has not run.</p>
<script>document.getElementById('js').textContent = 'JavaScript ran: ' + (6 * 7);
document.title = 'CykOS WebKit test ' + (6 * 7);</script>
</body></html>
"""

# Typing goes to the focused field; the link fills the window below it, so
# a click where the pointer starts (the middle of the screen) follows it.
INPUT_PAGE = b"""<!DOCTYPE html>
<html><head><title>input test</title>
<style>
body { margin: 0; font-family: sans-serif; }
input { margin: 20px; font-size: 24px; }
#go { position: fixed; top: 100px; left: 0; right: 0; bottom: 0; display: block; background: #cde; }
</style></head>
<body><input id="field" autofocus>
<a id="go" href="cykbrowse-page2.html">Follow this link</a>
<script>document.getElementById('field').addEventListener('input', function (e) {
    document.title = 'typed ' + e.target.value;
});</script>
</body></html>
"""
PAGE2 = b"""<!DOCTYPE html>
<html><head><title>page two</title></head>
<body style="height: 5000px; background: linear-gradient(#fff, #36c);">
<h1>Page two</h1>
<script>window.addEventListener('scroll', function () {
    if (window.scrollY > 0) document.title = 'scrolled';
});</script>
</body></html>
"""
# Ctrl+V pastes what cykclip put on the desktop clipboard into the first
# field; Tab selects the second field's text and Ctrl+C copies it, which
# cykclip then prints into the log.
CLIP_PAGE = b"""<!DOCTYPE html>
<html><head><title>clipboard test</title></head>
<body><input id="a" autofocus> <input id="b" value="clip-from-page">
<script>var a = document.getElementById('a'), b = document.getElementById('b');
a.addEventListener('input', function () { document.title = 'pasted ' + a.value; });
b.addEventListener('focus', function () { b.select(); document.title = 'selected'; });</script>
</body></html>
"""
# A double click where the pointer starts (the middle of the screen) selects
# the word that fills the page; Ctrl+C copies it.
SELECT_PAGE = b"""<!DOCTYPE html>
<html><head><title>select test</title></head>
<body style="margin: 0; height: 100vh; display: flex; align-items: center; justify-content: center;">
<p style="font: 150px sans-serif; margin: 0;">Wordy</p>
<script>document.addEventListener('selectionchange', function () {
    var s = String(window.getSelection());
    if (s) document.title = 'selection ' + s;
});</script>
</body></html>
"""
# A click where the pointer starts (the middle of the screen) opens page two
# in a new window, which cykbrowse makes a tab.
TABS_PAGE = b"""<!DOCTYPE html>
<html><head><title>tabs test</title>
<style>body { margin: 0; } a { position: fixed; inset: 0; display: block; background: #edc; }</style></head>
<body><a href="cykbrowse-page2.html" target="_blank">Open page two in a new tab</a></body></html>
"""
DATA = bytes(range(256)) * 40   # not something WebKit can show
LOCAL = "file:///home/user/"

# name -> (URL, expected cykbrowse lines in order, needs the internet,
#          monitor commands sent after the page loaded: (seconds to wait first, command);
#          "type TEXT" types TEXT key by key[, (shell lines before, shell lines after
#          the browser, which then runs in the background)])
# An expected line starting with "=" is a whole log line instead, and one
# starting with "~" a regular expression for the rest of a cykbrowse line.
PAGES = {
    "local": (LOCAL + "cykbrowse-test.html",
              ["loaded " + LOCAL + "cykbrowse-test.html", "title CykOS WebKit test 42"], False, []),
    "https": ("https://example.com/", ["certificate CN=example.com", "title Example Domain", "loaded https://example.com/"],
              True, []),
    # A heavier page: Wikipedia's article (styles, scripts, many images).
    "wikipedia": ("https://en.wikipedia.org/wiki/WebKit",
                  ["~certificate .*wikipedia.*", "title WebKit - Wikipedia", "loaded https://en.wikipedia.org/wiki/WebKit"],
                  True, []),
    # A page that is mostly JavaScript.
    "github": ("https://github.com/WebKit/WebKit",
               ["~certificate .*github.*", "~title .*WebKit.*", "loaded https://github.com/WebKit/WebKit"], True, []),
    "input": (LOCAL + "cykbrowse-input.html",
              ["loaded " + LOCAL + "cykbrowse-input.html", "title typed h", "title typed hi",
               "loaded " + LOCAL + "cykbrowse-page2.html", "title page two", "title scrolled"], False,
              [(0, "sendkey h"), (3, "sendkey i"), (5, "mouse_button 1"), (0.2, "mouse_button 0"),
               # QEMU's wheel steps: a negative dz turns the wheel down.
               (25, "mouse_move 0 0 -1"), (2, "mouse_move 0 0 -1"), (2, "mouse_move 0 0 -1")]),
    # The toolbar: Ctrl+L and an address typed (without a scheme), then
    # Alt+Left and Alt+Right for back and forward, then a click on the back
    # button: the pointer goes to the screen's corner first, then to the
    # button (window content at y 32, the toolbar below the 26-pixel tab
    # strip, the button at 4..32 in the toolbar).
    "toolbar": (LOCAL + "cykbrowse-test.html",
                ["loaded " + LOCAL + "cykbrowse-test.html", "go " + LOCAL + "cykbrowse-page2.html",
                 "loaded " + LOCAL + "cykbrowse-page2.html", "loaded " + LOCAL + "cykbrowse-test.html",
                 "loaded " + LOCAL + "cykbrowse-page2.html", "loaded " + LOCAL + "cykbrowse-test.html"], False,
                [(0, "sendkey ctrl-l"), (2, "type /home/user/cykbrowse-page2.html\n"),
                 (25, "sendkey alt-left"), (20, "sendkey alt-right"),
                 # QEMU's PS/2 mouse keeps what it could not send of a long
                 # move and adds it to the next one, so go in small steps.
                 (20, "mouse_move -200 -200")] + [(0.5, "mouse_move -200 -200")] * 5 + [
                 (1, "mouse_move 18 72"), (1, "mouse_button 1"),
                 (0.2, "mouse_button 0")]),
    "clipboard": (LOCAL + "cykbrowse-clip.html",
                  ["loaded " + LOCAL + "cykbrowse-clip.html", "title pasted from-cykclip", "title selected",
                   "=clip-from-page"], False,
                  [(0, "sendkey ctrl-v"), (5, "sendkey tab"), (3, "sendkey ctrl-c")],
                  ("/usr/bin/cykclip -s from-cykclip\n", "sleep 110\n/usr/bin/cykclip >> {log}\necho >> {log}\n")),
    # Ctrl+S saves the page; an address WebKit cannot show is downloaded.
    "download": (LOCAL + "cykbrowse-test.html",
                 ["loaded " + LOCAL + "cykbrowse-test.html", "download " + LOCAL + "cykbrowse-test.html",
                  "~downloaded (/.*)?/Downloads/cykbrowse-test.html \\(%d bytes\\)" % len(PAGE),
                  "go " + LOCAL + "cykbrowse-data.bin", "download " + LOCAL + "cykbrowse-data.bin",
                  "~downloaded (/.*)?/Downloads/cykbrowse-data.bin \\(%d bytes\\)" % len(DATA)], False,
                 [(0, "sendkey ctrl-s"), (10, "sendkey ctrl-l"), (2, "type /home/user/cykbrowse-data.bin\n")]),
    # A link with target="_blank" opens a tab; Ctrl+T opens another, where
    # an address is typed; Ctrl+1 goes back to the first, Ctrl+W closes it.
    "tabs": (LOCAL + "cykbrowse-tabs.html",
             ["loaded " + LOCAL + "cykbrowse-tabs.html", "~tab 2 of 2 .*", "loaded " + LOCAL + "cykbrowse-page2.html",
              "~tab 3 of 3 .*", "go " + LOCAL + "cykbrowse-test.html",
              "loaded " + LOCAL + "cykbrowse-test.html", "title CykOS WebKit test 42",
              "tab 1 of 3 " + LOCAL + "cykbrowse-tabs.html", "tab 1 of 2 " + LOCAL + "cykbrowse-page2.html",
              "tab 2 of 2 " + LOCAL + "cykbrowse-test.html"], False,
             [(0, "mouse_button 1"), (0.2, "mouse_button 0"), (20, "sendkey ctrl-t"),
              (3, "type /home/user/cykbrowse-test.html\n"), (20, "sendkey ctrl-1"), (5, "sendkey ctrl-w"),
              (5, "sendkey ctrl-tab")]),
    # Ctrl+F finds as it is typed; then zoom in, in, out and back to 100%.
    "findzoom": (LOCAL + "cykbrowse-test.html",
                 ["loaded " + LOCAL + "cykbrowse-test.html", "found 1 webkit", "not found webkitz",
                  "zoom 110%", "zoom 125%", "zoom 110%", "zoom 100%"], False,
                 [(0, "sendkey ctrl-f"), (2, "type webkit"), (5, "type z"), (5, "sendkey esc"),
                  (3, "sendkey ctrl-equal"), (3, "sendkey ctrl-equal"), (3, "sendkey ctrl-minus"),
                  (3, "sendkey ctrl-0")]),
    # Ctrl+D bookmarks the page; Ctrl+B and Ctrl+H show the bookmarks and
    # the history; the bookmarks file is printed into the log afterwards.
    "bookmarks": (LOCAL + "cykbrowse-test.html",
                  ["loaded " + LOCAL + "cykbrowse-test.html", "bookmarked " + LOCAL + "cykbrowse-test.html",
                   "go cykbrowse:bookmarks", "loaded cykbrowse:bookmarks", "title Bookmarks",
                   "go cykbrowse:history", "loaded cykbrowse:history", "title History",
                   "=" + LOCAL + "cykbrowse-test.html\tCykOS WebKit test 42"], False,
                  [(0, "sendkey ctrl-d"), (3, "sendkey ctrl-b"), (10, "sendkey ctrl-h")],
                  ("", "sleep 120\ncat $HOME/.config/cykbrowse/bookmarks >> {log}\n")),
    "select": (LOCAL + "cykbrowse-select.html",
               ["loaded " + LOCAL + "cykbrowse-select.html", "title selection Wordy", "=Wordy"], False,
               [(0, "mouse_button 1"), (0.1, "mouse_button 0"), (0.1, "mouse_button 1"), (0.1, "mouse_button 0"),
                (3, "sendkey ctrl-c")],
               ("", "sleep 110\n/usr/bin/cykclip >> {log}\necho >> {log}\n")),
}
LOG = "/var/log/cykbrowse.log"


def read_log(vm):
    """The browser's log from the VM's disk copy (debugfs sees the guest's case)."""
    start, count = _root_partition(vm.disk_path)
    part = os.path.join(vm.dir, "root.img")
    subprocess.run(["dd", f"if={vm.disk_path}", f"of={part}", "bs=512", f"skip={start}",
                    f"count={count}", "status=none"], check=True)
    guest = "/VAR/LOG/" + os.path.basename(LOG)
    r = subprocess.run(["debugfs", "-R", f"cat {guest}", part], capture_output=True)
    os.remove(part)
    return r.stdout.decode(errors="replace")


def run_page(name, url, expected, actions, args, shell=None):
    browser = ("CYKOS_BACKTRACE=1 " if args.backtrace else "") + args.browser
    if shell:
        script = (shell[0] + f"{browser} {url} > {LOG} 2>&1 &\n" + shell[1].format(log=LOG)).encode()
    else:
        script = (f"{browser} {url} > {LOG} 2>&1\n").encode()
    files = {"/HOME/USER/CYKBROWSE-TEST.HTML": PAGE, "/HOME/USER/CYKBROWSE-INPUT.HTML": INPUT_PAGE,
             "/HOME/USER/CYKBROWSE-PAGE2.HTML": PAGE2, "/HOME/USER/CYKBROWSE-CLIP.HTML": CLIP_PAGE,
             "/HOME/USER/CYKBROWSE-SELECT.HTML": SELECT_PAGE, "/HOME/USER/CYKBROWSE-TABS.HTML": TABS_PAGE, "/HOME/USER/CYKBROWSE-DATA.BIN": DATA,
             "/HOME/USER/CYKBROWSE-TEST.SH": script}
    with VM(image=args.image, memory=args.memory, files=files) as vm:
        vm.login()
        vm.type(f"/usr/bin/cykws -t {args.seconds} -e /usr/bin/sh.bin /home/user/cykbrowse-test.sh\n")
        start = time.time()
        shot = 0
        next_shot = start + 15
        # The log is only readable afterwards, so input waits a fixed time
        # for the page to load (start-up takes well under a minute with KVM).
        pending = list(actions)
        next_action = start + args.load_wait
        while time.time() - start < args.seconds + 15 and vm.proc.poll() is None:
            now = time.time()
            if pending and now >= next_action:
                command = pending.pop(0)[1]
                if command.startswith("type "):
                    vm.type(command[5:])
                else:
                    vm.monitor(command)
                if pending:
                    next_action = now + pending[0][0]
                continue
            if args.shots and now >= next_shot:
                shot += 1
                vm.monitor(f"screendump {os.path.join(args.shots, f'{name}-{shot}.ppm')}")
                next_shot = now + 15
            time.sleep(0.1)
        # The session has ended; let periodic write-back reach the disk.
        vm.type("sync\n")
        time.sleep(3)
        # A process killed by a fault is reported on the console.
        console = [l.strip() for l in vm.text().splitlines() if re.search(r"stopped after|exception|EIP", l)]
        vm.shutdown()
        log = read_log(vm)
    lines = [l for l in log.splitlines() if l.startswith("cykbrowse: ")]
    # The expected lines must appear in this order (others may come between).
    found = 0
    for l in log.splitlines():
        if found < len(expected):
            e = expected[found]
            if e.startswith("~"):
                hit = re.fullmatch("cykbrowse: " + e[1:], l) is not None
            else:
                hit = l == (e[1:] if e.startswith("=") else "cykbrowse: " + e)
            if hit:
                found += 1
    ended = [l for l in lines if l.startswith("cykbrowse: web process ended")]
    ok = found == len(expected) and not ended
    if found < len(expected):
        print(f"    missing: {expected[found]}")
    elif ended:
        print(f"    {ended[0]}")
    print(f"{'PASS' if ok else 'FAIL'}     {name:8} {url}  ({time.time() - start:.0f}s)")
    if args.full_log:
        for l in log.splitlines():
            print(f"    | {l}")
    elif not ok or args.verbose:
        for l in lines or ["(no cykbrowse lines in the log)"]:
            print(f"    {l}")
        crashes = [l for l in log.splitlines() if re.search(r"CRITICAL|stopped after|crashed", l)]
        for l in crashes[:10] + console:
            print(f"    {l}")
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pages", nargs="*", help="pages to load (default: local, plus https with --net)")
    ap.add_argument("--image", default=DEFAULT_IMAGE)
    ap.add_argument("--memory", default="2G")
    ap.add_argument("--seconds", type=int, default=170, help="length of the cykws session")
    ap.add_argument("--load-wait", type=float, default=60, help="seconds before input is sent")
    ap.add_argument("--browser", default="/usr/bin/cykbrowse")
    ap.add_argument("--net", action="store_true", help="include pages from the internet")
    ap.add_argument("--shots", help="directory for QEMU screendumps")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--backtrace", action="store_true", help="CYKOS_BACKTRACE=1: abort() prints return addresses")
    ap.add_argument("--full-log", action="store_true", help="print the whole log (the web and network processes write there too)")
    args = ap.parse_args()
    if not shutil.which("debugfs"):
        ap.error("debugfs (e2fsprogs) is needed to read the log back")
    if args.shots:
        os.makedirs(args.shots, exist_ok=True)
    names = args.pages or [n for n, p in PAGES.items() if args.net or not p[2]]
    failed = 0
    for n in names:
        if n not in PAGES:
            ap.error(f"unknown page {n}; choose from {', '.join(PAGES)}")
        url, expected, _, actions, *shell = PAGES[n]
        failed += 0 if run_page(n, url, expected, actions, args, shell[0] if shell else None) else 1
    return failed


if __name__ == "__main__":
    sys.exit(main())
