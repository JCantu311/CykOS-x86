#!/usr/bin/env bash
# fontconfig 2.16.0 for CykOS: static libfontconfig.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=2.16.0
ARCHIVE="$(fetch "https://www.freedesktop.org/software/fontconfig/release/fontconfig-${VER}.tar.xz" \
    6a33dc555cc9ba8b10caf7695878ef134eeb36d0af366041f639b1da9b6ed220)"
SRC="$(unpack "${ARCHIVE}" "fontconfig-${VER}")"
update_config_sub "${SRC}"

[[ -f "${PREFIX}/lib/libfreetype.a" ]] || { echo "[fontconfig] FreeType is missing" >&2; exit 1; }
[[ -f "${PREFIX}/lib/libexpat.a" ]] || { echo "[fontconfig] Expat is missing" >&2; exit 1; }

BUILD="${BUILD_ROOT}/fontconfig-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
CFLAGS="-O2" \
"${SRC}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
    --enable-static --disable-shared --disable-docs --disable-nls \
    --disable-cache-build
make -j"${JOBS}" -C src
make -j"${JOBS}" -C src DESTDIR="${PORTS_ROOT}" install
make DESTDIR="${PORTS_ROOT}" install-pkgconfigDATA install-data-local || true
# Also install headers in fontconfig/
make -C fontconfig DESTDIR="${PORTS_ROOT}" install
# The standard configuration (conf.d): the generic families (serif,
# sans-serif, monospace) and their fallbacks, the default family, rendering
# settings. make links conf.d to /usr/share/fontconfig/conf.avail; the links
# become copies so makeext2.py bundles the files themselves.
make -C conf.d DESTDIR="${PORTS_ROOT}" install
conf_d="${PREFIX}/etc/fonts/conf.d"
for link in "${conf_d}"/*.conf; do
    [[ -L "${link}" ]] || continue
    target="${PREFIX}/share/fontconfig/conf.avail/$(basename "$(readlink "${link}")")"
    rm -f "${link}"
    cp "${target}" "${link}"
done
echo "[fontconfig] ${VER} installed in ${PREFIX}"
