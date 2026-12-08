#!/usr/bin/env bash
# libxml2 2.13.6 for CykOS: static libxml2.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=2.13.6
ARCHIVE="$(fetch "https://download.gnome.org/sources/libxml2/2.13/libxml2-${VER}.tar.xz" \
    f453480307524968f7a04ec65e64f2a83a825973bcd260a2e7691be82ae70c96)"
SRC="$(unpack "${ARCHIVE}" "libxml2-${VER}")"

[[ -f "${PREFIX}/lib/libz.a" ]] || { echo "[libxml2] zlib is missing" >&2; exit 1; }

BUILD="${BUILD_ROOT}/libxml2-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_SHARED_LIBS=OFF \
    -DLIBXML2_WITH_PYTHON=OFF \
    -DLIBXML2_WITH_TESTS=OFF \
    -DLIBXML2_WITH_PROGRAMS=OFF \
    -DLIBXML2_WITH_ZLIB=ON \
    -DLIBXML2_WITH_ICU=OFF \
    -DLIBXML2_WITH_LZMA=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[libxml2] ${VER} installed in ${PREFIX}"
