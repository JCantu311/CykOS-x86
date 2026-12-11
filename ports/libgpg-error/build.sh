#!/usr/bin/env bash
# libgpg-error 1.51 for CykOS: static libgpg-error.a (needed by libgcrypt).
# A cross build cannot run gen-lock-obj, so the lock object layout for
# CykOS's pthread_mutex_t comes from lock-obj-pub.cykos.h here.
source "$(dirname "$0")/../lib.sh"

VER=1.51
PORT_DIR="$(cd "$(dirname "$0")" && pwd)"
ARCHIVE="$(fetch "https://gnupg.org/ftp/gcrypt/libgpg-error/libgpg-error-${VER}.tar.bz2" \
    be0f1b2db6b93eed55369cdf79f19f72750c8c7c39fc20b577e724545427e6b2)"
SRC="$(unpack "${ARCHIVE}" "libgpg-error-${VER}")"
update_config_sub "${SRC}"
HOST_CANON="$(sh "${SRC}/build-aux/config.sub" "${TARGET}")"
cp "${PORT_DIR}/lock-obj-pub.cykos.h" "${SRC}/src/syscfg/lock-obj-pub.${HOST_CANON}.h"

BUILD="${BUILD_ROOT}/libgpg-error-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
CFLAGS="-O2" \
"${SRC}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
    --enable-static --disable-shared --disable-doc --disable-tests --disable-nls \
    --disable-languages --enable-install-gpg-error-config
make -j"${JOBS}"
make DESTDIR="${PORTS_ROOT}" install
echo "[libgpg-error] ${VER} installed in ${PREFIX}"
