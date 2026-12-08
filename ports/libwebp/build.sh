#!/usr/bin/env bash
# libwebp 1.5.0 for CykOS: static libwebp*.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=1.5.0
ARCHIVE="$(fetch "https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-${VER}.tar.gz" \
    7d6fab70cf844bf6769077bd5d7a74893f8ffd4dfb42861745750c63c2a5c92c)"
SRC="$(unpack "${ARCHIVE}" "libwebp-${VER}")"

BUILD="${BUILD_ROOT}/libwebp-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_SHARED_LIBS=OFF \
    -DWEBP_ENABLE_SIMD=OFF \
    -DWEBP_BUILD_ANIM_UTILS=OFF \
    -DWEBP_BUILD_CWEBP=OFF \
    -DWEBP_BUILD_DWEBP=OFF \
    -DWEBP_BUILD_GIF2WEBP=OFF \
    -DWEBP_BUILD_IMG2WEBP=OFF \
    -DWEBP_BUILD_VWEBP=OFF \
    -DWEBP_BUILD_WEBPINFO=OFF \
    -DWEBP_BUILD_WEBPMUX=OFF \
    -DWEBP_BUILD_LIBWEBPMUX=ON \
    -DWEBP_BUILD_EXTRAS=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[libwebp] ${VER} installed in ${PREFIX}"
