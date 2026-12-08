#!/usr/bin/env bash
# HarfBuzz 10.4.0 for CykOS: static libharfbuzz.a and libharfbuzz-icu.a.
source "$(dirname "$0")/../lib.sh"

VER=10.4.0
ARCHIVE="$(fetch "https://github.com/harfbuzz/harfbuzz/releases/download/${VER}/harfbuzz-${VER}.tar.xz" \
    480b6d25014169300669aa1fc39fb356c142d5028324ea52b3a27648b9beaad8)"
SRC="$(unpack "${ARCHIVE}" "harfbuzz-${VER}")"

[[ -f "${PREFIX}/lib/libfreetype.a" ]] || { echo "[harfbuzz] FreeType is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libicuuc.a" ]] || { echo "[harfbuzz] ICU is missing" >&2; exit 1; }

BUILD="${BUILD_ROOT}/harfbuzz-${VER}-cykos"
rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=static \
    -Dfreetype=enabled \
    -Dicu=enabled \
    -Dglib=disabled \
    -Dgobject=disabled \
    -Dcairo=disabled \
    -Dtests=disabled \
    -Ddocs=disabled \
    -Dutilities=disabled
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" ninja -C "${BUILD}" install
echo "[harfbuzz] ${VER} installed in ${PREFIX}"
