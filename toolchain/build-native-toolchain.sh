#!/usr/bin/env bash
# Build a native CykOS toolchain: Binutils and GCC (C, C++ and libstdc++)
# that run on CykOS and produce CykOS programs. This is a Canadian cross:
# built here, hosted on i686-cykos, targeting i686-cykos. It needs the
# i686-cykos cross toolchain first (toolchain/build-cross-toolchain.sh).
#
#   toolchain/build-native-toolchain.sh            # everything
#   toolchain/build-native-toolchain.sh binutils   # one part
#   toolchain/build-native-toolchain.sh gcc
#
# Result: toolchain/native-root/usr/{bin,lib,libexec,include,...}, staged
# into the disk image at /usr by makeext2.py. GMP, MPFR and MPC are built
# in-tree for the CykOS host and linked into cc1 and cc1plus statically.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
TC_DIR="${ROOT_DIR}/toolchain"
CROSS="${CYKOS_CROSS_PREFIX:-${TC_DIR}/cross}"
DEST="${TC_DIR}/native-root"
TARGET=i686-cykos

WORK_DIR="${CYKOS_NATIVE_WORK:-${HOME}/.cache/cykos-native}"
SRC_DIR="${WORK_DIR}/src"
BUILD_DIR="${WORK_DIR}/build"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

BINUTILS_VER=2.45
GCC_VER=16.2.0
GMP=gmp-6.3.0
MPFR=mpfr-4.2.2
MPC=mpc-1.3.1

STEP="${1:-all}"
BUILD_TRIPLE="$(gcc -dumpmachine)"
mkdir -p "${SRC_DIR}" "${BUILD_DIR}"

if [[ ! -x "${CROSS}/bin/${TARGET}-gcc" || ! -x "${CROSS}/bin/${TARGET}-g++" ]]; then
    echo "[native] The cross toolchain is missing: run toolchain/build-cross-toolchain.sh" >&2
    exit 1
fi
export PATH="${CROSS}/bin:${PATH}"

unpack() {  # unpack <dir-name> <tarball> [patch]: once per patch version
    local name="$1" tarball="$2" patch="${3:-}"
    local stamp="${SRC_DIR}/.${name}.patch-sum" sum="none"
    [[ -n "${patch}" ]] && sum="$(sha256sum "${patch}" | cut -d' ' -f1)"
    if [[ -d "${SRC_DIR}/${name}" && "$(cat "${stamp}" 2>/dev/null)" == "${sum}" ]]; then
        return
    fi
    echo "[native] Unpacking ${name}..."
    rm -rf "${SRC_DIR:?}/${name}"
    tar -xf "${tarball}" -C "${SRC_DIR}"
    if [[ -n "${patch}" ]]; then patch --batch -d "${SRC_DIR}/${name}" -p1 --no-backup-if-mismatch < "${patch}"; fi
    printf '%s' "${sum}" > "${stamp}"
}

build_binutils() {
    unpack "binutils-${BINUTILS_VER}" "${TC_DIR}/src/binutils-${BINUTILS_VER}.tar.xz" \
        "${TC_DIR}/patches/binutils-${BINUTILS_VER}-cykos.patch"
    rm -rf "${BUILD_DIR}/binutils"
    mkdir -p "${BUILD_DIR}/binutils"
    cd "${BUILD_DIR}/binutils"
    "${SRC_DIR}/binutils-${BINUTILS_VER}/configure" \
        --build="${BUILD_TRIPLE}" --host="${TARGET}" --target="${TARGET}" \
        --prefix=/usr --with-sysroot=/ --with-build-sysroot="${CROSS}/sysroot" \
        --disable-nls --disable-werror --disable-gdb --disable-gdbserver --disable-gprofng \
        --disable-sim --disable-plugins --disable-shared --enable-static --without-zstd \
        --without-debuginfod --without-msgpack --disable-libctf --disable-gold
    make -j"${JOBS}" MAKEINFO=true
    make MAKEINFO=true DESTDIR="${DEST}" install
}

build_gcc() {
    unpack "gcc-${GCC_VER}" "${TC_DIR}/src/gcc-${GCC_VER}.tar.xz" "${TC_DIR}/patches/gcc-${GCC_VER}-cykos.patch"
    local src="${SRC_DIR}/gcc-${GCC_VER}"
    # libstdc++'s configure is generated from the patched crossconfig.m4.
    if [[ ! -f "${SRC_DIR}/.gcc-regen" || "${SRC_DIR}/.gcc-regen" -ot "${SRC_DIR}/.gcc-${GCC_VER}.patch-sum" ]]; then
        local autoconf="${HOME}/.cache/cykos-cross/autoconf-2.69/bin"
        [[ -x "${autoconf}/autoconf" ]] || { echo "[native] build the cross toolchain first (autoconf 2.69)" >&2; exit 1; }
        (cd "${src}/libstdc++-v3" && PATH="${autoconf}:${PATH}" autoconf)
        touch "${SRC_DIR}/.gcc-regen"
    fi
    # GMP, MPFR and MPC in-tree: configured for the CykOS host by GCC.
    for lib in "${GMP}:tar.bz2:gmp" "${MPFR}:tar.bz2:mpfr" "${MPC}:tar.gz:mpc"; do
        IFS=: read -r name ext link <<< "${lib}"
        [[ -d "${SRC_DIR}/${name}" ]] || tar -xf "${TC_DIR}/src/${name}.${ext}" -C "${SRC_DIR}"
        ln -sfn "${SRC_DIR}/${name}" "${src}/${link}"
        # Their config.sub predates CykOS: use GCC's patched one. GMP's
        # config.sub is a wrapper around configfsf.sub.
        find "${SRC_DIR}/${name}" \( -name configfsf.sub -o \( -name config.sub ! -path "${SRC_DIR}/${GMP}/config.sub" \) \) \
            -exec cp "${src}/config.sub" {} \;
    done

    rm -rf "${BUILD_DIR}/gcc"
    mkdir -p "${BUILD_DIR}/gcc"
    cd "${BUILD_DIR}/gcc"
    # The target libraries are built by the cross compiler; the sysroot it
    # was configured with supplies the CykOS headers and libc.
    "${src}/configure" \
        --build="${BUILD_TRIPLE}" --host="${TARGET}" --target="${TARGET}" \
        --prefix=/usr --with-native-system-header-dir=/usr/include \
        --with-build-sysroot="${CROSS}/sysroot" \
        --enable-languages=c,c++ --with-arch=pentium4 --with-tune=generic \
        --enable-threads=posix --enable-initfini-array --enable-tls --enable-libstdcxx-time=yes \
        --disable-shared --disable-multilib --disable-nls --disable-werror --disable-lto \
        --disable-plugin --disable-libssp --disable-libquadmath --disable-libgomp \
        --disable-libatomic --disable-libsanitizer --disable-libvtv --disable-libitm \
        --disable-bootstrap --without-isl --without-zstd --disable-libstdcxx-pch \
        CC_FOR_TARGET="${TARGET}-gcc" CXX_FOR_TARGET="${TARGET}-g++" \
        AR_FOR_TARGET="${TARGET}-ar" AS_FOR_TARGET="${TARGET}-as" LD_FOR_TARGET="${TARGET}-ld" \
        NM_FOR_TARGET="${TARGET}-nm" RANLIB_FOR_TARGET="${TARGET}-ranlib" STRIP_FOR_TARGET="${TARGET}-strip"
    make -j"${JOBS}" all-gcc all-target-libgcc all-target-libstdc++-v3
    make DESTDIR="${DEST}" install-gcc install-target-libgcc install-target-libstdc++-v3
}

finish() {
    # Static executables: drop symbols, and the copies under the target
    # directory that duplicate /usr/bin.
    find "${DEST}/usr/bin" "${DEST}/usr/libexec" -type f -perm -u+x -exec "${TARGET}-strip" {} + 2>/dev/null || true
    # Libraries keep their symbols but not their debug information.
    find "${DEST}/usr/lib" \( -name '*.a' -o -name '*.o' \) -type f \
        -exec "${TARGET}-strip" --strip-debug {} + 2>/dev/null || true
    # Binutils' development files (libbfd and friends) are not needed to
    # build programs.
    rm -f "${DEST}"/usr/lib/lib{bfd,opcodes,ctf,ctf-nobfd,sframe}.{a,la}
    rm -rf "${DEST}/usr/share/man" "${DEST}/usr/share/info" "${DEST}/usr/share/locale"
    du -sh "${DEST}"
}

case "${STEP}" in
    binutils) build_binutils ;;
    gcc)      build_gcc ;;
    all)      rm -rf "${DEST}"; build_binutils; build_gcc ;;
    *) echo "usage: $0 [all|binutils|gcc]" >&2; exit 2 ;;
esac
finish
echo "[native] ${STEP} done; staged in ${DEST}"
