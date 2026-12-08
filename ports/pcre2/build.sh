#!/usr/bin/env bash
# PCRE2 10.45 for CykOS: static libpcre2-8.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=10.45
ARCHIVE="$(fetch "https://github.com/PCRE2Project/pcre2/releases/download/pcre2-${VER}/pcre2-${VER}.tar.bz2" \
    21547f3516120c75597e5b30a992e27a592a31950b5140e7b8bfde3f192033c4)"
SRC="$(unpack "${ARCHIVE}" "pcre2-${VER}")"

BUILD="${BUILD_ROOT}/pcre2-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_SHARED_LIBS=OFF \
    -DPCRE2_BUILD_PCRE2_8=ON \
    -DPCRE2_BUILD_PCRE2_16=OFF \
    -DPCRE2_BUILD_PCRE2_32=OFF \
    -DPCRE2_BUILD_TESTS=OFF \
    -DPCRE2_BUILD_PCRE2GREP=OFF \
    -DPCRE2_SUPPORT_JIT=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[pcre2] ${VER} installed in ${PREFIX}"
