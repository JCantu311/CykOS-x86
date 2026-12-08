#!/usr/bin/env bash
# SQLite 3.49.1 for CykOS: static libsqlite3.a installed into toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=3490100
ARCHIVE="$(fetch "https://www.sqlite.org/2025/sqlite-autoconf-${VER}.tar.gz" \
    106642d8ccb36c5f7323b64e4152e9b719f7c0215acf5bfeac3d5e7f97b59254)"
SRC="$(unpack "${ARCHIVE}" "sqlite-${VER}")"
update_config_sub "${SRC}"

BUILD="${BUILD_ROOT}/sqlite-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
CFLAGS="-O2 -DSQLITE_THREADSAFE=1" \
"${SRC}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
    --disable-shared --enable-static --disable-readline
make -j"${JOBS}" libsqlite3.a
make DESTDIR="${PORTS_ROOT}" install-lib install-headers install-pc || \
    make DESTDIR="${PORTS_ROOT}" install
echo "[sqlite] ${VER} installed in ${PREFIX}"
