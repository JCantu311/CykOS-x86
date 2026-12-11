#!/usr/bin/env bash
# libxslt 1.1.42 for CykOS: static libxslt.a and libexslt.a (XSLT for
# WebKit), on top of ports/libxml2.
source "$(dirname "$0")/../lib.sh"

VER=1.1.42
ARCHIVE="$(fetch "https://download.gnome.org/sources/libxslt/1.1/libxslt-${VER}.tar.xz" \
    85ca62cac0d41fc77d3f6033da9df6fd73d20ea2fc18b0a3609ffb4110e1baeb)"
SRC="$(unpack "${ARCHIVE}" "libxslt-${VER}")"

[[ -f "${PREFIX}/lib/libxml2.a" ]] || { echo "[libxslt] libxml2 is missing (ports/libxml2)" >&2; exit 1; }

BUILD="${BUILD_ROOT}/libxslt-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_SHARED_LIBS=OFF \
    -DLIBXSLT_WITH_PYTHON=OFF \
    -DLIBXSLT_WITH_TESTS=OFF \
    -DLIBXSLT_WITH_PROGRAMS=OFF \
    -DLIBXSLT_WITH_CRYPTO=OFF \
    -DLIBXSLT_WITH_MODULES=OFF \
    -DLIBXSLT_WITH_PROFILER=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
echo "[libxslt] ${VER} installed in ${PREFIX}"
