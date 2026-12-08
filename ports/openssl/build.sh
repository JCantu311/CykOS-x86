#!/usr/bin/env bash
# OpenSSL 3.4.1 for CykOS: static libssl.a and libcrypto.a in toolchain/ports-root.
source "$(dirname "$0")/../lib.sh"

VER=3.4.1
ARCHIVE="$(fetch "https://github.com/openssl/openssl/releases/download/openssl-${VER}/openssl-${VER}.tar.gz" \
    002a2d6b30b58bf4bea46c43bdd96365aaf8daa6c428782aa4feee06da197df3)"
SRC="$(unpack "${ARCHIVE}" "openssl-${VER}")"

BUILD="${BUILD_ROOT}/openssl-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
"${SRC}/Configure" linux-generic32 \
    no-shared no-dso no-tests no-apps no-docs no-async no-afalgeng no-engine \
    --prefix=/usr --libdir=lib \
    -DOPENSSL_NO_SECURE_MEMORY
make -j"${JOBS}" build_libs
make DESTDIR="${PORTS_ROOT}" install_dev
echo "[openssl] ${VER} installed in ${PREFIX}"
