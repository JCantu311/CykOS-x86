#!/usr/bin/env bash
# libtasn1 4.20.0 for CykOS: static libtasn1.a (ASN.1 parsing for WebKit's
# Web Crypto support, with libgcrypt).
source "$(dirname "$0")/../lib.sh"

VER=4.20.0
ARCHIVE="$(fetch "https://ftp.gnu.org/gnu/libtasn1/libtasn1-${VER}.tar.gz" \
    92e0e3bd4c02d4aeee76036b2ddd83f0c732ba4cda5cb71d583272b23587a76c)"
SRC="$(unpack "${ARCHIVE}" "libtasn1-${VER}")"
update_config_sub "${SRC}"

BUILD="${BUILD_ROOT}/libtasn1-${VER}-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}"
cd "${BUILD}"
CFLAGS="-O2" \
"${SRC}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
    --enable-static --disable-shared --disable-doc --disable-valgrind-tests
make -j"${JOBS}" -C lib
make -C lib DESTDIR="${PORTS_ROOT}" install
echo "[libtasn1] ${VER} installed in ${PREFIX}"
