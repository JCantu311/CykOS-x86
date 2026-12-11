#!/usr/bin/env bash
# libepoxy 1.5.10 for CykOS: static libepoxy.a with EGL and OpenGL ES
# dispatch. At run time it dlopens Mesa's libEGL.so.1 and libGLESv2.so.2
# (ports/mesa); there is no GLX or X11.
source "$(dirname "$0")/../lib.sh"

VER=1.5.10
ARCHIVE="$(fetch "https://github.com/anholt/libepoxy/archive/refs/tags/${VER}.tar.gz" \
    a7ced37f4102b745ac86d6a70a9da399cc139ff168ba6b8002b4d8d43c900c15 "libepoxy-${VER}.tar.gz")"
SRC="$(unpack "${ARCHIVE}" "libepoxy-${VER}")"

[[ -f "${PREFIX}/include/EGL/egl.h" ]] || { echo "[libepoxy] Mesa's EGL headers are missing (ports/mesa)" >&2; exit 1; }

BUILD="${BUILD_ROOT}/libepoxy-${VER}-cykos"
rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=static \
    -Degl=yes \
    -Dglx=no \
    -Dx11=false \
    -Ddocs=false \
    -Dtests=false
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" ninja -C "${BUILD}" install
echo "[libepoxy] ${VER} installed in ${PREFIX}"
