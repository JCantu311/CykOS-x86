#!/usr/bin/env bash
# nghttp2 1.65.0 for CykOS: static libnghttp2.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=1.65.0
ARCHIVE="$(fetch "https://github.com/nghttp2/nghttp2/releases/download/v${VER}/nghttp2-${VER}.tar.xz" \
    f1b9df5f02e9942b31247e3d415483553bc4ac501c87aa39340b6d19c92a9331)"
SRC="$(unpack "${ARCHIVE}" "nghttp2-${VER}")"

BUILD="${BUILD_ROOT}/nghttp2-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DENABLE_LIB_ONLY=ON \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_STATIC_LIBS=ON \
    -DENABLE_DOC=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[nghttp2] ${VER} installed in ${PREFIX}"
