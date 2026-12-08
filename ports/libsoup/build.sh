#!/usr/bin/env bash
# libsoup 3.6.5 for CykOS: static libsoup-3.0.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=3.6.5
ARCHIVE="$(fetch "https://download.gnome.org/sources/libsoup/3.6/libsoup-${VER}.tar.xz" \
    6891765aac3e949017945c3eaebd8cc8216df772456dc9f460976fbdb7ada234)"
SRC="$(unpack "${ARCHIVE}" "libsoup-${VER}")"

[[ -f "${PREFIX}/lib/libglib-2.0.a" ]] || { echo "[libsoup] GLib is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libpsl.a" ]] || { echo "[libsoup] libpsl is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libnghttp2.a" ]] || { echo "[libsoup] nghttp2 is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libsqlite3.a" ]] || { echo "[libsoup] SQLite is missing" >&2; exit 1; }

BUILD="${BUILD_ROOT}/libsoup-${VER}-cykos"
rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=static \
    -Dgssapi=disabled \
    -Dntlm=disabled \
    -Dbrotli=disabled \
    -Dsysprof=disabled \
    -Dtests=false \
    -Ddocs=disabled \
    -Dvapi=disabled \
    -Dintrospection=disabled \
    -Dtls_check=false
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" ninja -C "${BUILD}" install
echo "[libsoup] ${VER} installed in ${PREFIX}"
