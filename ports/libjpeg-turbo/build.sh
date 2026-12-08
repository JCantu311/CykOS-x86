#!/usr/bin/env bash
# libjpeg-turbo 3.1.0 for CykOS: static libjpeg.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=3.1.0
ARCHIVE="$(fetch "https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/${VER}/libjpeg-turbo-${VER}.tar.gz" \
    9564c72b1dfd1d6fe6274c5f95a8d989b59854575d4bbee44ade7bc17aa9bc93)"
SRC="$(unpack "${ARCHIVE}" "libjpeg-turbo-${VER}")"

BUILD="${BUILD_ROOT}/libjpeg-turbo-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DENABLE_SHARED=OFF -DENABLE_STATIC=ON \
    -DWITH_SIMD=OFF -DWITH_TURBOJPEG=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[libjpeg-turbo] ${VER} installed in ${PREFIX}"
