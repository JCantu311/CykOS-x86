#!/bin/bash
# Compatibility wrapper. The Makefile is the single build definition; this
# script keeps the historical behaviour of always doing a clean build.
# Extra arguments are passed to make (e.g. ./make.sh bin/KERNEL.BIN).
set -e
cd "$(dirname "$0")"
make clean
exec make -j"$(nproc 2>/dev/null || echo 1)" "$@"
