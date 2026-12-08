#!/usr/bin/env bash
# glib-networking 2.80.1 for CykOS: GIO OpenSSL TLS module.
source "$(dirname "$0")/../lib.sh"

VER=2.80.1
PORT_DIR="$(dirname "$0")"
ARCHIVE="$(fetch "https://download.gnome.org/sources/glib-networking/2.80/glib-networking-${VER}.tar.xz" \
    b80e2874157cd55071f1b6710fa0b911d5ac5de106a9ee2a4c9c7bee61782f8e)"
PATCHES=("${PORT_DIR}"/patches/*.patch)
SRC="$(unpack "${ARCHIVE}" "glib-networking-${VER}" "${PATCHES[@]}")"

[[ -f "${PREFIX}/lib/libglib-2.0.a" ]] || { echo "[glib-networking] GLib is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libssl.a" ]] || { echo "[glib-networking] OpenSSL is missing" >&2; exit 1; }

BUILD="${BUILD_ROOT}/glib-networking-${VER}-cykos"
rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=both \
    -Dopenssl=enabled \
    -Dgnutls=disabled \
    -Dlibproxy=disabled \
    -Dgnome_proxy=disabled \
    -Dinstalled_tests=false
mapfile -t LOCALE_TARGETS < <(
    ninja -C "${BUILD}" -t targets all |
        sed -n 's/^\(po\/[^:]*\/LC_MESSAGES\/glib-networking\.mo\):.*/\1/p'
)
ninja -C "${BUILD}" -j"${JOBS}" \
    tls/openssl/libgioopenssl.so \
    tls/openssl/libgioopenssl.a \
    "${LOCALE_TARGETS[@]}"
"${PORTS_CACHE}/meson-venv/bin/meson" install -C "${BUILD}" \
    --no-rebuild --destdir "${PORTS_ROOT}"
echo "[glib-networking] ${VER} installed in ${PREFIX}"
