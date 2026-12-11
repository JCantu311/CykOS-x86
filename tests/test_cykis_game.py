#!/usr/bin/env python3
"""Builds tests/cykis_game_test.c with the host compiler against the Cykis
rules (desktop/cykis/game.c) and runs it.  python3 tests/test_cykis_game.py"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "cykis_game_test")
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                        "-fsanitize=address,undefined",
                        os.path.join(ROOT, "tests", "cykis_game_test.c"),
                        os.path.join(ROOT, "desktop", "cykis", "game.c"), "-o", exe], check=True)
        return subprocess.run([exe]).returncode


if __name__ == "__main__":
    sys.exit(main())
