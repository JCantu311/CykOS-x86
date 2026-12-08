#!/usr/bin/env bash
# Builds Git for CykOS with the i686-cykos cross toolchain.
#
#   ports/git/build.sh STAGE_DIR
#
# The sources (third_party/git-2.56.1) are copied to bin/git/src, which git's
# in-tree build then updates incrementally; ports/git/config.mak configures
# it. The result is installed under STAGE_DIR (usr/bin/git,
# usr/libexec/git-core, usr/share/git-core) for makeext2.py.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="${ROOT}/third_party/git-2.56.1"
WORK="${ROOT}/bin/git"
STAGE="${1:?stage directory}"
mkdir -p "$(dirname "${STAGE}")"
STAGE="$(cd "$(dirname "${STAGE}")" && pwd)/$(basename "${STAGE}")"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
CROSS="${ROOT}/toolchain/cross/bin"

if [[ ! -x "${CROSS}/i686-cykos-gcc" ]]; then
    echo "[git] The i686-cykos cross toolchain is missing: run toolchain/build-cross-toolchain.sh" >&2
    exit 1
fi
export PATH="${CROSS}:${PATH}"

# zlib from the main build, laid out as git's ZLIB_PATH expects.
DEPS="${WORK}/deps"
mkdir -p "${DEPS}/include" "${DEPS}/lib"
cp "${ROOT}/third_party/zlib-1.4/zlib.h" "${ROOT}/third_party/zlib-1.4/zconf.h" "${DEPS}/include/"
cp "${ROOT}/bin/libz.a" "${DEPS}/lib/libz.a"
# libcurl (HTTPS through wolfSSL) and the libraries it uses, from the main build.
rm -rf "${DEPS}/include/curl"
cp -r "${ROOT}/third_party/curl-8.23.0/include/curl" "${DEPS}/include/curl"
CURL_LIBS=(libcurl.a libwolfssl.a libbrotlidec.a libbrotlicommon.a libzstd.a libz.a)
for lib in "${CURL_LIBS[@]}"; do
    [[ -f "${ROOT}/bin/${lib}" ]] && cp "${ROOT}/bin/${lib}" "${DEPS}/lib/${lib}"
done
CURL_LDFLAGS=""
for lib in "${CURL_LIBS[@]}"; do
    [[ -f "${DEPS}/lib/${lib}" ]] && CURL_LDFLAGS+=" ${DEPS}/lib/${lib}"
done

if [[ ! -d "${WORK}/src" ]]; then
    mkdir -p "${WORK}"
    cp -a "${SRC}" "${WORK}/src"
fi
cp "${ROOT}/ports/git/config.mak" "${WORK}/src/config.mak"

MAKE_ARGS=(
    CC=i686-cykos-gcc AR=i686-cykos-ar STRIP=i686-cykos-strip
    uname_S=CykOS uname_O=CykOS uname_M=i686 uname_P=i686 uname_R=1 uname_V=1
    ZLIB_PATH="${DEPS}"
    CURL_CFLAGS="-I${DEPS}/include -DCURL_STATICLIB"
    CURL_LDFLAGS="${CURL_LDFLAGS}"
)
make -C "${WORK}/src" -j"${JOBS}" "${MAKE_ARGS[@]}" all
rm -rf "${STAGE}"
make -C "${WORK}/src" "${MAKE_ARGS[@]}" DESTDIR="${STAGE}" install
echo "[git] Installed into ${STAGE}"
