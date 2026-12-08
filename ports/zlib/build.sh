#!/usr/bin/env bash
# zlib 1.3.1 for CykOS: static libz.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=1.3.1
ARCHIVE="$(fetch "https://github.com/madler/zlib/releases/download/v${VER}/zlib-${VER}.tar.xz" \
    38ef96b8dfe510d42707d9c781877914792541133e1870841463bfa73f883e32)"
SRC="$(unpack "${ARCHIVE}" "zlib-${VER}")"

BUILD="${BUILD_ROOT}/zlib-${VER}-cykos"
rm -rf "${BUILD}"
cp -a "${SRC}" "${BUILD}"
cd "${BUILD}"
CFLAGS="-O2" CHOST="${TARGET}" ./configure --static --prefix=/usr
make -j"${JOBS}" libz.a
make DESTDIR="${PORTS_ROOT}" install
echo "[zlib] ${VER} installed in ${PREFIX}"
