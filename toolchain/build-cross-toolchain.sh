#!/usr/bin/env bash
# Build the i686-cykos cross toolchain: Binutils, GCC (C and C++) and
# libstdc++, running on the build machine and producing CykOS programs.
#
#   toolchain/build-cross-toolchain.sh            # everything
#   toolchain/build-cross-toolchain.sh sysroot    # only restage libc
#   toolchain/build-cross-toolchain.sh libstdc++  # rebuild libstdc++ only
#
# Result: toolchain/cross/bin/i686-cykos-{gcc,g++,as,ld,ar,...} with the
# CykOS sysroot in toolchain/cross/sysroot. Ports use it as an ordinary
# cross compiler (./configure --host=i686-cykos, CC=i686-cykos-gcc).
#
# The target support lives in toolchain/patches/*-cykos.patch; GCC's own
# target header is gcc/config/cykos.h inside the GCC patch.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
TC_DIR="${ROOT_DIR}/toolchain"
PREFIX="${CYKOS_CROSS_PREFIX:-${TC_DIR}/cross}"
SYSROOT="${PREFIX}/sysroot"
TARGET=i686-cykos

WORK_DIR="${CYKOS_CROSS_WORK:-${HOME}/.cache/cykos-cross}"
SRC_DIR="${WORK_DIR}/src"
BUILD_DIR="${WORK_DIR}/build"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

BINUTILS_VER=2.45
GCC_VER=16.2.0
AUTOCONF_VER=2.69   # GCC's configure scripts must be regenerated with exactly this

STEP="${1:-all}"
mkdir -p "${SRC_DIR}" "${BUILD_DIR}" "${TC_DIR}/src"

fetch() {  # fetch <url>: download into toolchain/src (cached, committed)
    local file="${TC_DIR}/src/$(basename "$1")"
    [[ -f "${file}" ]] || curl -fL "$1" -o "${file}"
    printf '%s' "${file}"
}

# Unpack a source tree and apply its CykOS patch once. A changed patch
# re-extracts the tree so stale edits never linger.
unpack() {  # unpack <dir-name> <tarball> [patch]
    local name="$1" tarball="$2" patch="${3:-}"
    local stamp="${SRC_DIR}/.${name}.patch-sum" sum="none"
    [[ -n "${patch}" ]] && sum="$(sha256sum "${patch}" | cut -d' ' -f1)"
    if [[ -d "${SRC_DIR}/${name}" && "$(cat "${stamp}" 2>/dev/null)" == "${sum}" ]]; then
        return
    fi
    echo "[cross] Unpacking ${name}..."
    rm -rf "${SRC_DIR:?}/${name}"
    tar -xf "${tarball}" -C "${SRC_DIR}"
    if [[ -n "${patch}" ]]; then
        patch --batch -d "${SRC_DIR}/${name}" -p1 --no-backup-if-mismatch < "${patch}"
    fi
    printf '%s' "${sum}" > "${stamp}"
    rm -f "${SRC_DIR}/.${name}.regen"
}

stage_sysroot() {
    make -C "${ROOT_DIR}" -j"${JOBS}" bin/libc.a bin/libc_objs/crt0.o >/dev/null
    mkdir -p "${SYSROOT}/usr/include" "${SYSROOT}/usr/lib"
    # Parallel make recipes stage the sysroot too: one at a time, and only
    # when libc changed, so no compiler sees its headers half copied.
    exec 9>"${SYSROOT}/.stage-lock"
    flock 9
    local sum
    sum="$(cd "${ROOT_DIR}" && find libc/include -type f | LC_ALL=C sort | xargs sha256sum |
           cat - <(sha256sum bin/libc.a bin/libc_objs/crt0.o toolchain/cykos-high.ld toolchain/cykos-dynamic.specs toolchain/build-cross-toolchain.sh toolchain/elf-unhide.py) | sha256sum | cut -d' ' -f1)"
    if [[ "$(cat "${SYSROOT}/.stage-sum" 2>/dev/null)" == "${sum}" ]]; then
        flock -u 9
        return
    fi
    echo "[cross] Staging sysroot ${SYSROOT}"
    # Copy only the headers whose contents changed, keeping their time stamps
    # (cp -p): a header copied again with a new time would make ninja and make
    # rebuild every object of every port that includes it (all of WebKit).
    local header
    while IFS= read -r header; do
        cmp -s "${ROOT_DIR}/libc/include/${header}" "${SYSROOT:?}/usr/include/${header}" && continue
        mkdir -p "$(dirname "${SYSROOT}/usr/include/${header}")"
        cp -p "${ROOT_DIR}/libc/include/${header}" "${SYSROOT}/usr/include/${header}"
    done < <(cd "${ROOT_DIR}/libc/include" && find . -type f)
    # Remove headers that libc no longer has.
    while IFS= read -r header; do
        [[ -f "${ROOT_DIR}/libc/include/${header}" ]] || rm -f "${SYSROOT:?}/usr/include/${header}"
    done < <(cd "${SYSROOT}/usr/include" && find . -type f)
    cp "${ROOT_DIR}/bin/libc.a" "${SYSROOT}/usr/lib/libc.a"
    cp "${ROOT_DIR}/bin/libc_objs/crt0.o" "${SYSROOT}/usr/lib/crt0.o"
    cp "${TC_DIR}/cykos-high.ld" "${SYSROOT}/usr/lib/cykos-high.ld"
    cp "${TC_DIR}/cykos-dynamic.specs" "${SYSROOT}/usr/lib/cykos-dynamic.specs"
    # Shared libraries link libgcc without its unwinder (cykos-dynamic.specs):
    # they use the program's, so a frame table they register and an
    # exception they throw meet the same one.
    local libgcc
    libgcc="$("${PREFIX}/bin/i686-cykos-gcc" -print-libgcc-file-name 2>/dev/null || true)"
    if [[ -f "${libgcc}" ]]; then
        cp "${libgcc}" "${SYSROOT}/usr/lib/libgcc_shlib.a"
        ar d "${SYSROOT}/usr/lib/libgcc_shlib.a" unwind-dw2.o unwind-dw2-fde.o unwind-sjlj.o unwind-c.o
        # ...and dynamically linked programs take the unwinder from a copy
        # whose functions they can export (libgcc hides them).
        local unwind="${SYSROOT}/usr/lib/.unwind"
        rm -rf "${unwind:?}"
        mkdir -p "${unwind}"
        (cd "${unwind}" && ar x "${libgcc}" unwind-dw2.o unwind-dw2-fde.o unwind-c.o)
        python3 "${TC_DIR}/elf-unhide.py" _Unwind_,__register_frame,__deregister_frame,__gcc_personality \
            "${unwind}"/*.o > /dev/null
        rm -f "${SYSROOT}/usr/lib/libgcc_unwind.a"
        ar rcs "${SYSROOT}/usr/lib/libgcc_unwind.a" "${unwind}"/*.o
        rm -rf "${unwind:?}"
    fi
    # libc.a holds the maths, threads, clock and dlopen functions; -lm,
    # -lpthread, -lrt and -ldl must still resolve.
    for lib in m pthread rt dl; do
        [[ -f "${SYSROOT}/usr/lib/lib${lib}.a" ]] || ar rcs "${SYSROOT}/usr/lib/lib${lib}.a"
    done
    printf '%s' "${sum}" > "${SYSROOT}/.stage-sum"
    flock -u 9
}

build_autoconf() {
    local dest="${WORK_DIR}/autoconf-${AUTOCONF_VER}"
    [[ -x "${dest}/bin/autoconf" ]] && return
    local tarball; tarball="$(fetch "https://ftp.gnu.org/gnu/autoconf/autoconf-${AUTOCONF_VER}.tar.xz")"
    rm -rf "${BUILD_DIR}/autoconf-${AUTOCONF_VER}"
    tar -xf "${tarball}" -C "${BUILD_DIR}"
    (cd "${BUILD_DIR}/autoconf-${AUTOCONF_VER}" && ./configure --prefix="${dest}" >/dev/null &&
        make >/dev/null && make install >/dev/null)
}

build_binutils() {
    local tarball; tarball="$(fetch "https://ftp.gnu.org/gnu/binutils/binutils-${BINUTILS_VER}.tar.xz")"
    unpack "binutils-${BINUTILS_VER}" "${tarball}" "${TC_DIR}/patches/binutils-${BINUTILS_VER}-cykos.patch"
    mkdir -p "${BUILD_DIR}/binutils"
    cd "${BUILD_DIR}/binutils"
    if [[ ! -f Makefile ]]; then
        "${SRC_DIR}/binutils-${BINUTILS_VER}/configure" \
            --target="${TARGET}" --prefix="${PREFIX}" --with-sysroot="${SYSROOT}" \
            --disable-nls --disable-werror --disable-gdb --disable-gprofng \
            --disable-sim --without-zstd --without-debuginfod
    fi
    make -j"${JOBS}" MAKEINFO=true
    make MAKEINFO=true install
}

gcc_configure() {
    local tarball; tarball="$(fetch "https://ftp.gnu.org/gnu/gcc/gcc-${GCC_VER}/gcc-${GCC_VER}.tar.xz")"
    unpack "gcc-${GCC_VER}" "${tarball}" "${TC_DIR}/patches/gcc-${GCC_VER}-cykos.patch"
    # The patch edits libstdc++'s crossconfig.m4; regenerate its configure.
    if [[ ! -f "${SRC_DIR}/.gcc-${GCC_VER}.regen" ]]; then
        build_autoconf
        (cd "${SRC_DIR}/gcc-${GCC_VER}/libstdc++-v3" &&
            PATH="${WORK_DIR}/autoconf-${AUTOCONF_VER}/bin:${PATH}" autoconf)
        touch "${SRC_DIR}/.gcc-${GCC_VER}.regen"
        rm -rf "${BUILD_DIR}/gcc"
    fi
    mkdir -p "${BUILD_DIR}/gcc"
    cd "${BUILD_DIR}/gcc"
    # A changed configure line (it is hashed below) starts the build afresh.
    local flags_sum; flags_sum="$(sed -n '/^gcc_configure()/,/^}/p' "${TC_DIR}/build-cross-toolchain.sh" | sha256sum | cut -d' ' -f1)"
    if [[ -f Makefile && "$(cat .cykos-flags 2>/dev/null)" != "${flags_sum}" ]]; then
        cd "${BUILD_DIR}" && rm -rf gcc && mkdir gcc && cd gcc
    fi
    if [[ ! -f Makefile ]]; then
        # --with-arch=pentium4: CykOS requires SSE2 (boot.s checks for it).
        # POSIX threads are kernel threads with pthreads in libc; native TLS
        # works (the kernel loads PT_TLS, each thread gets its own %gs base).
        "${SRC_DIR}/gcc-${GCC_VER}/configure" \
            --target="${TARGET}" --prefix="${PREFIX}" --with-sysroot="${SYSROOT}" \
            --enable-languages=c,c++ --with-arch=pentium4 --with-tune=generic \
            --enable-threads=posix --enable-initfini-array --enable-tls \
            --enable-libstdcxx-time=yes \
            --disable-shared --disable-multilib --disable-nls --disable-werror \
            --disable-libssp --disable-libquadmath --disable-libgomp \
            --disable-libatomic --disable-libsanitizer --disable-libvtv \
            --disable-libitm --disable-bootstrap
        printf '%s' "${flags_sum}" > .cykos-flags
    fi
}

build_gcc() {
    gcc_configure
    make -j"${JOBS}" all-gcc
    make install-gcc
    make -j"${JOBS}" all-target-libgcc
    make install-target-libgcc
}

build_libstdcxx() {
    gcc_configure
    # Reconfigure after libc changes: configure caches what libc offers.
    rm -rf "${BUILD_DIR}/gcc/${TARGET}/libstdc++-v3"
    make -j"${JOBS}" all-target-libstdc++-v3
    make install-target-libstdc++-v3
}

export PATH="${PREFIX}/bin:${PATH}"
case "${STEP}" in
    sysroot)   stage_sysroot ;;
    binutils)  stage_sysroot; build_binutils ;;
    gcc)       stage_sysroot; build_gcc ;;
    libstdc++) stage_sysroot; build_libstdcxx ;;
    all)       stage_sysroot; build_binutils; build_gcc; build_libstdcxx ;;
    *) echo "usage: $0 [all|sysroot|binutils|gcc|libstdc++]" >&2; exit 2 ;;
esac
echo "[cross] ${STEP} done; tools in ${PREFIX}/bin"
