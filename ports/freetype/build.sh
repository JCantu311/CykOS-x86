#!/usr/bin/env bash
# FreeType 2.13.3 for CykOS: static libfreetype.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=2.13.3
ARCHIVE="$(fetch "https://download.savannah.gnu.org/releases/freetype/freetype-${VER}.tar.xz" \
    0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289)"
SRC="$(unpack "${ARCHIVE}" "freetype-${VER}")"

[[ -f "${PREFIX}/lib/libz.a" ]] || { echo "[freetype] zlib is missing: run ports/zlib/build.sh" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libpng.a" ]] || { echo "[freetype] libpng is missing: run ports/libpng/build.sh" >&2; exit 1; }

BUILD="${BUILD_ROOT}/freetype-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_SHARED_LIBS=OFF \
    -DFT_DISABLE_HARFBUZZ=ON \
    -DFT_DISABLE_BZIP2=ON \
    -DFT_DISABLE_BROTLI=ON \
    -DFT_REQUIRE_ZLIB=ON \
    -DFT_REQUIRE_PNG=ON
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[freetype] ${VER} installed in ${PREFIX}"
