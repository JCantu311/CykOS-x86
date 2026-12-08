#!/usr/bin/env bash
# libffi 3.4.7 for CykOS: static libffi.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=3.4.7
ARCHIVE="$(fetch "https://github.com/libffi/libffi/releases/download/v${VER}/libffi-${VER}.tar.gz" \
    138607dee268bdecf374adf9144c00e839e38541f75f24a1fcf18b78fda48b2d)"
SRC="$(unpack "${ARCHIVE}" "libffi-${VER}")"
update_config_sub "${SRC}"

BUILD="${BUILD_ROOT}/libffi-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
CFLAGS="-O2" \
"${SRC}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
    --enable-static --disable-shared --disable-docs
make -j"${JOBS}"
make DESTDIR="${PORTS_ROOT}" install
echo "[libffi] ${VER} installed in ${PREFIX}"
