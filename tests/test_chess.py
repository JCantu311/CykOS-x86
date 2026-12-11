#!/usr/bin/env python3
"""Builds tests/chess_test.c with the host compiler against the cykchess
rules and bot (desktop/chess) and runs it: perft counts from the standard
positions, move names, the draw rules and a few bot positions.
python3 tests/test_chess.py"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "chess_test")
        subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-O2",
                        os.path.join(ROOT, "tests", "chess_test.c"),
                        os.path.join(ROOT, "desktop", "chess", "chess.c"),
                        os.path.join(ROOT, "desktop", "chess", "search.c"), "-o", exe], check=True)
        return subprocess.run([exe]).returncode


if __name__ == "__main__":
    sys.exit(main())
