#!/usr/bin/env bash
# GLib 2.84.0 for CykOS: static libglib-2.0.a, libgobject-2.0.a, libgio-2.0.a, etc.
source "$(dirname "$0")/../lib.sh"

VER=2.84.0
ARCHIVE="$(fetch "https://download.gnome.org/sources/glib/2.84/glib-${VER}.tar.xz" \
    f8823600cb85425e2815cfad82ea20fdaa538482ab74e7293d58b3f64a5aff6a)"
SRC="$(unpack "${ARCHIVE}" "glib-${VER}-src" "$(dirname "$0")"/patches/*.patch)"

[[ -f "${PREFIX}/lib/libz.a" ]] || { echo "[glib] zlib is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libffi.a" ]] || { echo "[glib] libffi is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libpcre2-8.a" ]] || { echo "[glib] pcre2 is missing" >&2; exit 1; }

BUILD="${BUILD_ROOT}/glib-${VER}-cykos"
rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=static \
    -Dtests=false \
    -Dglib_debug=disabled \
    -Dlibmount=disabled \
    -Dselinux=disabled \
    -Dxattr=false \
    -Dlibelf=disabled \
    -Dsysprof=disabled \
    -Dnls=disabled \
    -Dman-pages=disabled \
    -Ddtrace=false \
    -Dsystemtap=false \
    -Ddocumentation=false \
    -Dintrospection=disabled
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" ninja -C "${BUILD}" install
echo "[glib] ${VER} installed in ${PREFIX}"
