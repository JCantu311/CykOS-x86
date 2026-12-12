"""Drive a CykOS image headlessly in QEMU.

Each VM boots a private copy of a disk image, types with the QEMU monitor's
``sendkey`` and reads the BIOS text screen with ``pmemsave 0xb8000``. It is
used by ``run_regressions.py`` and can be imported by other tests::

    from cykvm import VM
    with VM() as vm:
        vm.login()
        out = vm.run("/USR/BIN/TESTS/SYSTEST.BIN", r"systest: \\d+ failed", 300)

Notes (see also ROADMAP.md and README.md):
- Typed command lines echo, so wait for text that only the output contains.
- Keystrokes right after a program exits can be lost; ``run`` waits for a
  fresh prompt and pauses between commands.
- ``put_files`` writes into the image copy with debugfs before boot. The
  ext2 root is case-insensitive but debugfs is not: the image stores names in
  upper case, so guest paths are upper-cased.
"""

import os
import re
import shutil
import socket
import subprocess
import tempfile
import time

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_IMAGE = os.path.join(REPO, "bin", "images", "cykos.img")

# Character -> QEMU sendkey name.
_KEYS = {
    " ": "spc", "\n": "ret", "\t": "tab", ".": "dot", "/": "slash",
    "-": "minus", "=": "equal", ",": "comma", ";": "semicolon",
    "'": "apostrophe", "`": "grave_accent", "[": "bracket_left",
    "]": "bracket_right", "\\": "backslash",
}
_SHIFT_KEYS = {
    "_": "minus", "+": "equal", ":": "semicolon", '"': "apostrophe",
    "~": "grave_accent", "{": "bracket_left", "}": "bracket_right",
    "|": "backslash", "<": "comma", ">": "dot", "?": "slash",
    "!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7",
    "*": "8", "(": "9", ")": "0",
}

PROMPT_RE = re.compile(r"root@CykOS[^\n#$ ]*[#$]")


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _root_partition(image):
    """Return (start_sector, sector_count) of the first Linux (0x83) partition."""
    with open(image, "rb") as f:
        mbr = f.read(512)
    for i in range(4):
        e = mbr[446 + 16 * i: 446 + 16 * (i + 1)]
        if e[4] == 0x83:
            return int.from_bytes(e[8:12], "little"), int.from_bytes(e[12:16], "little")
    raise RuntimeError("no ext2 (0x83) partition in " + image)


def grow_root(image, extra_mb):
    """Enlarge an image file and its ext2 root by ``extra_mb`` MiB.

    The root must be the last partition. Updates the MBR entry, then runs
    resize2fs on the partition.
    """
    with open(image, "rb") as f:
        mbr = bytearray(f.read(512))
    index = None
    for i in range(4):
        if mbr[446 + 16 * i + 4] == 0x83:
            index = i
    if index is None:
        raise RuntimeError("no ext2 (0x83) partition in " + image)
    entry = 446 + 16 * index
    start = int.from_bytes(mbr[entry + 8:entry + 12], "little")
    count = int.from_bytes(mbr[entry + 12:entry + 16], "little")
    if (start + count) * 512 < os.path.getsize(image) - 1024 * 1024:
        raise RuntimeError("the ext2 root is not at the end of " + image)
    count += extra_mb * 2048
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(image))) as tmp:
        part = os.path.join(tmp, "root.img")
        subprocess.run(["dd", f"if={image}", f"of={part}", "bs=512", f"skip={start}",
                        f"count={count - extra_mb * 2048}", "status=none"], check=True)
        os.truncate(part, count * 512)
        subprocess.run(["e2fsck", "-fy", part], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(["resize2fs", part], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        os.truncate(image, max(os.path.getsize(image), (start + count) * 512))
        subprocess.run(["dd", f"if={part}", f"of={image}", "bs=512", f"seek={start}",
                        "conv=notrunc", "status=none"], check=True)
    mbr[entry + 12:entry + 16] = count.to_bytes(4, "little")
    with open(image, "r+b") as f:
        f.write(mbr)


def put_files(image, files):
    """Write host files into an image's ext2 root.

    ``files`` maps guest paths (e.g. ``/TMP/T.C``) to host paths or bytes.
    Parent directories are created.
    """
    start, count = _root_partition(image)
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(image))) as tmp:
        part = os.path.join(tmp, "root.img")
        subprocess.run(["dd", f"if={image}", f"of={part}", "bs=512", f"skip={start}",
                        f"count={count}", "status=none"], check=True)
        cmds = []
        made = set()
        for guest, src in files.items():
            guest = guest.upper().lstrip("/")
            if isinstance(src, (bytes, bytearray)):
                host = os.path.join(tmp, "f%d" % len(cmds))
                with open(host, "wb") as f:
                    f.write(src)
            else:
                host = os.path.abspath(src)
            parts = guest.split("/")[:-1]
            for i in range(1, len(parts) + 1):
                d = "/".join(parts[:i])
                if d not in made:
                    made.add(d)
                    cmds.append(f"mkdir /{d}")
            cmds.append(f"rm /{guest}")
            cmds.append(f"write {host} /{guest}")
        script = os.path.join(tmp, "cmds")
        with open(script, "w") as f:
            f.write("\n".join(cmds) + "\n")
        subprocess.run(["debugfs", "-w", "-f", script, part],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        subprocess.run(["dd", f"if={part}", f"of={image}", "bs=512", f"seek={start}",
                        "conv=notrunc", "status=none"], check=True)


def get_file(image, guest, upper=True):
    """Read a file from an image's ext2 root (None if it does not exist).

    Image files are stored in upper case; pass ``upper=False`` for a file the
    guest created, which keeps the case it was given."""
    start, count = _root_partition(image)
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(image))) as tmp:
        part = os.path.join(tmp, "root.img")
        out = os.path.join(tmp, "out")
        subprocess.run(["dd", f"if={image}", f"of={part}", "bs=512", f"skip={start}",
                        f"count={count}", "status=none"], check=True)
        subprocess.run(["debugfs", "-R", f"dump /{(guest.upper() if upper else guest).lstrip('/')} {out}", part],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not os.path.exists(out):
            return None
        with open(out, "rb") as f:
            return f.read()


class VM:
    """One QEMU guest booted from a private copy of a CykOS image."""

    def __init__(self, image=DEFAULT_IMAGE, memory="2G", disk="ide", files=None,
                 workdir=None, kvm=None, extra_args=(), log=None, grow_mb=0):
        self.port = _free_port()
        base = workdir or os.environ.get("CYKVM_WORKDIR") or tempfile.gettempdir()
        self.dir = tempfile.mkdtemp(prefix=f"cykvm{self.port}-", dir=base)
        self.disk_path = os.path.join(self.dir, "disk.img")
        self.log = log
        shutil.copyfile(image, self.disk_path)
        if grow_mb:
            grow_root(self.disk_path, grow_mb)
        if files:
            put_files(self.disk_path, files)
        if kvm is None:
            kvm = os.access("/dev/kvm", os.R_OK | os.W_OK)
        args = ["qemu-system-i386", "-m", memory, "-vga", "std", "-display", "none",
                "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
                "-monitor", f"tcp:127.0.0.1:{self.port},server,nowait"]
        if kvm:
            args += ["-accel", "kvm", "-cpu", "host"]
        if disk == "ide":
            args += ["-drive", f"file={self.disk_path},format=raw,if=ide"]
        elif disk == "ahci":
            args += ["-device", "ahci,id=ahci", "-drive", f"id=d0,file={self.disk_path},format=raw,if=none",
                     "-device", "ide-hd,drive=d0,bus=ahci.0"]
        elif disk == "nvme":
            args += ["-drive", f"id=d0,file={self.disk_path},format=raw,if=none",
                     "-device", "nvme,drive=d0,serial=cykos"]
        else:
            raise ValueError("disk must be ide, ahci or nvme")
        args += list(extra_args)
        self.proc = subprocess.Popen(args, cwd=self.dir, stdin=subprocess.DEVNULL,
                                     stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        self.mon = None
        for _ in range(100):
            try:
                self.mon = socket.create_connection(("127.0.0.1", self.port), timeout=5)
                break
            except OSError:
                if self.proc.poll() is not None:
                    raise RuntimeError("qemu exited: " + self.proc.stderr.read().decode(errors="replace"))
                time.sleep(0.1)
        if self.mon is None:
            raise RuntimeError("cannot reach the QEMU monitor")
        self._read_monitor()

    # -- monitor ---------------------------------------------------------

    def _read_monitor(self, timeout=10):
        buf = b""
        self.mon.settimeout(timeout)
        while not buf.endswith(b"(qemu) "):
            try:
                chunk = self.mon.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                break
            buf += chunk
        return buf.decode(errors="replace")

    def monitor(self, cmd, timeout=10):
        self.mon.sendall(cmd.encode() + b"\n")
        return self._read_monitor(timeout)

    # -- keyboard and screen ---------------------------------------------

    def key(self, name):
        self.monitor("sendkey " + name)
        time.sleep(0.03)

    def type(self, text):
        for ch in text:
            if ch in _KEYS:
                self.key(_KEYS[ch])
            elif ch in _SHIFT_KEYS:
                self.key("shift-" + _SHIFT_KEYS[ch])
            elif ch.isupper():
                self.key("shift-" + ch.lower())
            elif ch.isalnum():
                self.key(ch)
            else:
                raise ValueError(f"cannot type {ch!r}")

    def screen(self):
        """The 80x25 text screen as a list of lines."""
        path = os.path.join(self.dir, "vga.bin")
        if os.path.exists(path):
            os.remove(path)
        self.monitor("pmemsave 0xb8000 4000 vga.bin")
        for _ in range(50):
            if os.path.exists(path) and os.path.getsize(path) == 4000:
                break
            time.sleep(0.02)
        with open(path, "rb") as f:
            data = f.read()
        chars = bytes(data[0::2]).decode("cp437")
        return [chars[i:i + 80].rstrip() for i in range(0, 2000, 80)]

    def text(self):
        return "\n".join(self.screen())

    def wait_for(self, pattern, timeout=60, interval=0.5):
        """Wait until the screen matches ``pattern``; return the match or None."""
        rx = re.compile(pattern, re.M)
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.proc.poll() is not None:
                return None
            m = rx.search(self.text())
            if m:
                return m
            time.sleep(interval)
        return None

    def clear(self):
        """Clear the console (Ctrl+L) so old output cannot match."""
        self.key("ctrl-l")
        time.sleep(0.5)

    # -- shell -----------------------------------------------------------

    def login(self, user="root", timeout=120):
        if not self.wait_for(r"login:", timeout):
            raise RuntimeError("no login prompt:\n" + self.text())
        self.type(user + "\n")
        # A first login offers to set a password; Enter skips it.
        if self.wait_for(r"Set password \(Enter to skip\):|^Password:", 15):
            self.type("\n")
        if not self.wait_for(r"^root@CykOS", 30):
            raise RuntimeError("no shell prompt after login:\n" + self.text())
        time.sleep(1.5)

    def run(self, command, done, timeout=120):
        """Type ``command`` on a cleared screen and wait for regex ``done``.

        Returns the screen text when ``done`` matched, or None on timeout.
        """
        self.clear()
        self.type(command + "\n")
        rx = re.compile(done, re.M)
        deadline = time.time() + timeout
        text = ""
        while time.time() < deadline and self.proc.poll() is None:
            text = self.text()
            if rx.search(text):
                time.sleep(1.5)
                return text
            # The shell is back at an empty prompt without the expected output
            # (command not found, crash): give the output a moment, then stop.
            lines = text.rstrip().splitlines()
            if len(lines) > 1 and PROMPT_RE.fullmatch(lines[-1].rstrip()):
                time.sleep(2)
                text = self.text()
                return text if rx.search(text) else None
            time.sleep(0.5)
        return None

    # -- teardown --------------------------------------------------------

    def shutdown(self):
        if self.proc.poll() is None:
            try:
                self.mon.sendall(b"quit\n")
            except OSError:
                pass
            try:
                self.proc.wait(10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        if self.mon:
            self.mon.close()

    def close(self, keep_disk=False):
        self.shutdown()
        if keep_disk:
            return
        shutil.rmtree(self.dir, ignore_errors=True)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
