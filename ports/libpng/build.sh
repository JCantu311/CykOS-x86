#!/usr/bin/env bash
# libpng 1.6.59 for CykOS: static libpng16.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=1.6.59
ARCHIVE="$(fetch "https://download.sourceforge.net/libpng/libpng-${VER}.tar.xz" \
    d80dd2a38a37f803cb9b6ac7b14bd6e74ddc3b654780a8380bdf93523fdb4389)"
SRC="$(unpack "${ARCHIVE}" "libpng-${VER}")"

[[ -f "${PREFIX}/lib/libz.a" ]] || { echo "[libpng] zlib is missing: run ports/zlib/build.sh" >&2; exit 1; }

BUILD="${BUILD_ROOT}/libpng-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DPNG_SHARED=OFF -DPNG_STATIC=ON \
    -DPNG_TESTS=OFF -DPNG_TOOLS=OFF \
    -DPNG_HARDWARE_OPTIMIZATIONS=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[libpng] ${VER} installed in ${PREFIX}"
