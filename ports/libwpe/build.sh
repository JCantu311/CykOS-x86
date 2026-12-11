#!/usr/bin/env bash
# libwpe 1.16.2 for CykOS: static libwpe-1.0.a installed into
# toolchain/ports-root, with the xkbcommon input helpers (ports/libxkbcommon).
source "$(dirname "$0")/../lib.sh"

VER=1.16.2
ARCHIVE="$(fetch "https://wpewebkit.org/releases/libwpe-${VER}.tar.xz" \
    960bdd11c3f2cf5bd91569603ed6d2aa42fd4000ed7cac930a804eac367888d7)"
SRC="$(unpack "${ARCHIVE}" "libwpe-${VER}")"

EGL_LIBRARY="${PREFIX}/lib/libEGL.a"
if [[ ! -f "${EGL_LIBRARY}" ]]; then
    EGL_LIBRARY="${PREFIX}/lib/libEGL.so"
fi

if [[ ! -f "${PREFIX}/include/EGL/egl.h" || ! -f "${EGL_LIBRARY}" ]]; then
    echo "[libwpe] CykOS EGL headers and library are missing; build the software EGL backend first" >&2
    exit 1
fi
[[ -f "${PREFIX}/lib/libxkbcommon.a" ]] || { echo "[libwpe] xkbcommon is missing (ports/libxkbcommon)" >&2; exit 1; }

BUILD="${BUILD_ROOT}/libwpe-${VER}-cykos"
rm -rf "${BUILD}"
cmake -S "${SRC}" -B "${BUILD}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}" \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DEGL_LIBRARY="${EGL_LIBRARY}" \
    -DBUILD_SHARED_LIBS=OFF \
    -DWPE_ENABLE_XKB=ON \
    -DBUILD_DOCS=OFF
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" cmake --install "${BUILD}"
# A static build keeps the target's plain name, but wpe-1.0.pc and WebKit's
# FindWPE look for libwpe-1.0.
mv -f "${PREFIX}/lib/libwpe.a" "${PREFIX}/lib/libwpe-1.0.a"
echo "[libwpe] ${VER} installed in ${PREFIX}"
