#!/usr/bin/env bash
# libgcrypt 1.11.0 for CykOS: static libgcrypt.a (WebKit's crypto backend).
# Assembly is disabled; the generic C implementations are used.
source "$(dirname "$0")/../lib.sh"

VER=1.11.0
ARCHIVE="$(fetch "https://gnupg.org/ftp/gcrypt/libgcrypt/libgcrypt-${VER}.tar.bz2" \
    09120c9867ce7f2081d6aaa1775386b98c2f2f246135761aae47d81f58685b9c)"
SRC="$(unpack "${ARCHIVE}" "libgcrypt-${VER}")"
update_config_sub "${SRC}"

BUILD="${BUILD_ROOT}/libgcrypt-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
CFLAGS="-O2" \
GPGRT_CONFIG="${PREFIX}/bin/gpgrt-config" \
"${SRC}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
    --enable-static --disable-shared --disable-asm --disable-doc \
    --disable-jent-support --disable-padlock-support --disable-aesni-support \
    --with-libgpg-error-prefix="${PREFIX}"
make -j"${JOBS}" -C compat
make -j"${JOBS}" -C mpi
make -j"${JOBS}" -C cipher
make -j"${JOBS}" -C random
make -j"${JOBS}" -C src
make -C src DESTDIR="${PORTS_ROOT}" install
echo "[libgcrypt] ${VER} installed in ${PREFIX}"
