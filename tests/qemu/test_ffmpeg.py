#!/usr/bin/env python3
"""FFmpeg port: decoding in CykOS matches the build machine's FFmpeg.

Makes short test files with the build machine's ffmpeg (H.264 + AAC in MP4,
VP9 + Opus in WebM, MP3), copies them into a VM, and has CykOS's ffmpeg
print an MD5 of each decoded video stream to standard output (``-f md5 -``,
which also checks writing to a copy of the console's stdout). Video must
match the build machine's decoding bit for bit. AAC, Opus and MP3 decode in
floating point, where SIMD code may round differently, so the sound is
decoded to raw 16-bit files, read back from the disk, and must have the same
length and differ by at most 1 in any sample. ffprobe must report the
streams.

Needs ffmpeg on the build machine with libx264, libvpx-vp9, libopus and
libmp3lame. Run from the repository root:  python3 tests/qemu/test_ffmpeg.py
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import array

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cykvm import VM, get_file  # noqa: E402

MEDIA = {
    "t.mp4": ["-f", "lavfi", "-i", "testsrc2=size=320x240:rate=25:duration=4",
              "-f", "lavfi", "-i", "sine=frequency=440:duration=4:sample_rate=44100",
              "-c:v", "libx264", "-pix_fmt", "yuv420p", "-preset", "veryfast", "-c:a", "aac", "-shortest"],
    "t.webm": ["-f", "lavfi", "-i", "testsrc2=size=320x240:rate=25:duration=3",
               "-f", "lavfi", "-i", "sine=frequency=660:duration=3:sample_rate=48000",
               "-c:v", "libvpx-vp9", "-b:v", "300k", "-c:a", "libopus", "-shortest"],
    "t.mp3": ["-f", "lavfi", "-i", "sine=frequency=330:duration=3:sample_rate=44100", "-c:a", "libmp3lame"],
}
VIDEO = ["t.mp4", "t.webm"]
SOUND = ["t.mp4", "t.webm", "t.mp3"]


def md5_args(path):
    return ["-v", "error", "-i", path, "-map", "0:v", "-f", "md5", "-"]


def pcm_args(path):
    return ["-v", "error", "-i", path, "-map", "0:a", "-f", "s16le"]


def raw_name(name):
    return name.replace(".", "_") + ".raw"


def main():
    if not shutil.which("ffmpeg"):
        print("skip: no ffmpeg on the build machine")
        return 0
    tmp = tempfile.mkdtemp(prefix="cykffmpeg-")
    failures = 0

    def check(ok, what):
        nonlocal failures
        print(("ok:   " if ok else "FAIL: ") + what)
        if not ok:
            failures += 1

    try:
        files = {}
        for name, args in MEDIA.items():
            out = os.path.join(tmp, name)
            subprocess.run(["ffmpeg", "-v", "error", "-y"] + args + [out], check=True)
            files["/TMP/" + name.upper()] = out
        want = {}
        for name in VIDEO:
            r = subprocess.run(["ffmpeg"] + md5_args(os.path.join(tmp, name)),
                               capture_output=True, text=True, check=True)
            want[name] = r.stdout.strip()

        vm = VM(files=files)
        try:
            vm.login()
            out = vm.run("ffmpeg -version", r"^ffmpeg version", 120)
            check(out is not None, "ffmpeg runs: " + (out.splitlines()[0] if out else "no output"))
            for name in VIDEO:
                out = vm.run("ffmpeg " + " ".join(md5_args("/tmp/" + name)), r"^MD5=[0-9a-f]{32}", 300)
                m = re.search(r"^(MD5=[0-9a-f]{32})", out or "", re.M)
                got = m.group(1) if m else None
                check(got == want[name], f"{name} video: {got} (host {want[name]})")
            for name in SOUND:
                cmd = "ffmpeg " + " ".join(pcm_args("/tmp/" + name)) + f" /tmp/{raw_name(name)}; echo DONE"
                check(vm.run(cmd, r"^DONE", 300) is not None, f"{name} sound decoded")
            out = vm.run("ffprobe -v error -show_entries stream=codec_name -of csv=p=0 /tmp/t.webm",
                         r"^opus", 120)
            check(out is not None and "vp9" in out, "ffprobe lists vp9 and opus")
            vm.run("sync; echo SYNCED", r"^SYNCED")
            vm.shutdown()
            for name in SOUND:
                got = array.array("h", get_file(vm.disk_path, "TMP/" + raw_name(name), upper=False) or b"")
                ref = array.array("h", subprocess.run(["ffmpeg"] + pcm_args(os.path.join(tmp, name)) + ["-"],
                                                      capture_output=True, check=True).stdout)
                diff = max((abs(x - y) for x, y in zip(got, ref)), default=None)
                check(len(got) == len(ref) and diff is not None and diff <= 1,
                      f"{name} sound: {len(got)} samples (host {len(ref)}), largest difference {diff}")
        finally:
            vm.close()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print(f"== {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
