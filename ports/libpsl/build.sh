#!/usr/bin/env bash
# libpsl 0.21.5 for CykOS: static libpsl.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=0.21.5
ARCHIVE="$(fetch "https://github.com/rockdaboot/libpsl/releases/download/${VER}/libpsl-${VER}.tar.gz" \
    1dcc9ceae8b128f3c0b3f654decd0e1e891afc6ff81098f227ef260449dae208)"
SRC="$(unpack "${ARCHIVE}" "libpsl-${VER}")"

BUILD="${BUILD_ROOT}/libpsl-${VER}-cykos"
rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=static \
    -Druntime=no \
    -Dbuiltin=true \
    -Dtests=false
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" ninja -C "${BUILD}" install
echo "[libpsl] ${VER} installed in ${PREFIX}"
