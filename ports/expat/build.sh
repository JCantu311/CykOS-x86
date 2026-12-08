#!/usr/bin/env bash
# Expat 2.7.1 for CykOS: static libexpat.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=2.7.1
ARCHIVE="$(fetch "https://github.com/libexpat/libexpat/releases/download/R_2_7_1/expat-${VER}.tar.xz" \
    354552544b8f99012e5062f7d570ec77f14b412a3ff5c7d8d0dae62c0d217c30)"
SRC="$(unpack "${ARCHIVE}" "expat-${VER}")"

BUILD="${BUILD_ROOT}/expat-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DEXPAT_SHARED_LIBS=OFF \
    -DEXPAT_BUILD_TOOLS=OFF \
    -DEXPAT_BUILD_EXAMPLES=OFF \
    -DEXPAT_BUILD_TESTS=OFF \
    -DEXPAT_BUILD_DOCS=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[expat] ${VER} installed in ${PREFIX}"
