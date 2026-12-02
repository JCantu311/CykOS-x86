#!/usr/bin/env bash
# Cross-compile GNU Binutils & GCC natively for CykOS (i686 ELF32 high-VM).
# Builds in a space-free native Linux directory ($HOME/.cache/cykos-toolchain)
# because GNU autotools rejects paths with spaces, then copies the stripped
# result into toolchain/root/usr/ for makeext2.py.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
TC_DIR="${ROOT_DIR}/toolchain"
CACHE_SRC="${TC_DIR}/src"
OUT_ROOT="${TC_DIR}/root"

WORK_DIR="${CYKOS_TC_WORK:-${HOME}/.cache/cykos-toolchain}"
SRC_DIR="${WORK_DIR}/src"
BUILD_DIR="${WORK_DIR}/build"
STAGE_ROOT="${WORK_DIR}/root"
SYSROOT="${WORK_DIR}/sysroot"

BINUTILS_VER="${BINUTILS_VER:-2.42}"
GCC_VER="${GCC_VER:-4.6.4}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

# 1. Ensure libc.a + crt0.o exist and stage space-free CykOS sysroot & compiler wrapper
if [[ ! -f "${ROOT_DIR}/bin/libc.a" || ! -f "${ROOT_DIR}/bin/libc_objs/crt0.o" ]]; then
    make -C "${ROOT_DIR}" -j"${JOBS}" bin/libc.a bin/libc_objs/crt0.o
fi
bash "${TC_DIR}/build-gcc-sysroot.sh"
mkdir -p "${SRC_DIR}" "${BUILD_DIR}" "${STAGE_ROOT}/usr/bin" "${WORK_DIR}/bin"
rm -rf "${SYSROOT}"
cp -a "${TC_DIR}/sysroot" "${SYSROOT}"
cp "${TC_DIR}/i686-cykos-gcc" "${WORK_DIR}/bin/i686-cykos-gcc"
chmod +x "${WORK_DIR}/bin/i686-cykos-gcc"

# Rebuild installed programs whenever their C runtime, headers, or high-ELF
# layout changes. The compiler driver's implicit CRT/linker-script inputs are
# not tracked by the upstream makefiles as ordinary prerequisites.
SYSROOT_STAMP="$(find "${SYSROOT}" -type f -print0 | sort -z | xargs -0 sha256sum | sha256sum | awk '{print $1}')"
CYKOS_CC_STAMP="$(sha256sum "${TC_DIR}/i686-cykos-gcc" | awk '{print $1}')"
if [[ ! -f "${WORK_DIR}/.sysroot-stamp" ]] ||
   [[ "$(cat "${WORK_DIR}/.sysroot-stamp")" != "${SYSROOT_STAMP}" ]]; then
    RELINK_GCC_RUNTIME=0
    if [[ -x "${OUT_ROOT}/usr/bin/gcc" && -f "${WORK_DIR}/.sysroot-stamp" &&
          "${ROOT_DIR}/bin/libc.a" -nt "${OUT_ROOT}/usr/bin/gcc" &&
          -z "$(find "${ROOT_DIR}/libc/include" -type f -newer "${OUT_ROOT}/usr/bin/gcc" -print -quit)" &&
          ! "${TC_DIR}/cykos-high.ld" -nt "${OUT_ROOT}/usr/bin/gcc" &&
          ! "${TC_DIR}/i686-cykos-gcc" -nt "${OUT_ROOT}/usr/bin/gcc" ]]; then
        RELINK_GCC_RUNTIME=1
    fi

    if [[ "${RELINK_GCC_RUNTIME}" -eq 1 ]]; then
        echo "[toolchain] CykOS libc changed; relinking GCC runtime binaries..."
        rm -f "${BUILD_DIR}/gcc/gcc/cc1" "${BUILD_DIR}/gcc/gcc/xgcc"
    else
        echo "[toolchain] CykOS sysroot headers or layout changed; rebuilding GCC..."
        rm -rf "${BUILD_DIR}/gcc"
    fi
    printf '%s' "${SYSROOT_STAMP}" > "${WORK_DIR}/.sysroot-stamp"
fi

export CYKOS_SYSROOT="${SYSROOT}"
export CYKOS_GCC_VERSION="${GCC_VER}"
export CC="${WORK_DIR}/bin/i686-cykos-gcc"
BUILD_CC_RAW="${CC_FOR_BUILD:-gcc}"
cat > "${WORK_DIR}/bin/build-cc" <<EOF
#!/usr/bin/env bash
BUILD_C_STD=gnu89
for arg in "\$@"; do
    case "\$arg" in
        */bfd/doc/chew.c|bfd/doc/chew.c|*/doc/chew.c|doc/chew.c|chew.c) BUILD_C_STD=gnu99 ;;
    esac
done
exec ${BUILD_CC_RAW} "\$@" -std="\$BUILD_C_STD" \\
    -Wno-implicit-function-declaration -Wno-implicit-int -Wno-return-mismatch
EOF
chmod +x "${WORK_DIR}/bin/build-cc"
cat > "${WORK_DIR}/bin/gcc-for-target" <<EOF
#!/usr/bin/env bash
if [[ "\$#" -eq 1 && ( "\$1" == "-dumpversion" || "\$1" == "-dumpfullversion" ) ]]; then
    printf '%s\\n' '${GCC_VER}'
    exit 0
fi
exec "${WORK_DIR}/bin/i686-cykos-gcc" "\$@"
EOF
chmod +x "${WORK_DIR}/bin/gcc-for-target"
export CC_FOR_BUILD="${WORK_DIR}/bin/build-cc"
export CXX_FOR_BUILD="${CXX_FOR_BUILD:-g++}"

# Provide host i686-elf-{as,ld,ar,ranlib} wrappers for building target libgcc
if ! command -v i686-elf-as &>/dev/null && command -v x86_64-linux-gnu-as &>/dev/null; then
    cat > "${WORK_DIR}/bin/i686-elf-as" <<'EOF'
#!/usr/bin/env bash
exec x86_64-linux-gnu-as --32 "$@"
EOF
    cat > "${WORK_DIR}/bin/i686-elf-ld" <<'EOF'
#!/usr/bin/env bash
exec x86_64-linux-gnu-ld -m elf_i386 "$@"
EOF
    chmod +x "${WORK_DIR}/bin/i686-elf-as" "${WORK_DIR}/bin/i686-elf-ld"
fi
if ! command -v i686-elf-as &>/dev/null && [[ ! -x "${WORK_DIR}/bin/i686-elf-as" ]] && command -v as &>/dev/null; then
    cat > "${WORK_DIR}/bin/i686-elf-as" <<'EOF'
#!/usr/bin/env bash
exec as --32 "$@"
EOF
    chmod +x "${WORK_DIR}/bin/i686-elf-as"
fi
if ! command -v i686-elf-ld &>/dev/null && [[ ! -x "${WORK_DIR}/bin/i686-elf-ld" ]] && command -v ld &>/dev/null; then
    cat > "${WORK_DIR}/bin/i686-elf-ld" <<'EOF'
#!/usr/bin/env bash
exec ld -m elf_i386 "$@"
EOF
    chmod +x "${WORK_DIR}/bin/i686-elf-ld"
fi
if ! command -v i686-elf-ar &>/dev/null && command -v x86_64-linux-gnu-ar &>/dev/null; then
    for tool in ar ranlib nm strip objdump; do
        ln -sf "$(command -v "x86_64-linux-gnu-${tool}")" "${WORK_DIR}/bin/i686-elf-${tool}"
    done
fi
if ! command -v i686-elf-ar &>/dev/null && [[ ! -e "${WORK_DIR}/bin/i686-elf-ar" ]]; then
    for tool in ar ranlib nm strip objdump objcopy readelf size strings; do
        if command -v "${tool}" &>/dev/null; then
            ln -sf "$(command -v "${tool}")" "${WORK_DIR}/bin/i686-elf-${tool}"
        fi
    done
fi
export PATH="${WORK_DIR}/bin:${PATH}"
ln -sf i686-cykos-gcc "${WORK_DIR}/bin/i686-elf-cc"
export CC_FOR_TARGET="${WORK_DIR}/bin/i686-cykos-gcc"
export GCC_FOR_TARGET="${WORK_DIR}/bin/gcc-for-target"
export AS_FOR_TARGET="${WORK_DIR}/bin/i686-elf-as"
export LD_FOR_TARGET="${WORK_DIR}/bin/i686-elf-ld"
if ! command -v i686-elf-as &>/dev/null; then
    export gcc_cv_as="${WORK_DIR}/bin/i686-elf-as"
    export gcc_cv_ld="${WORK_DIR}/bin/i686-elf-ld"
fi
export ac_cv_func_strncmp=yes

if command -v i686-elf-ar &>/dev/null; then
    export AR="i686-elf-ar" RANLIB="i686-elf-ranlib" STRIP="i686-elf-strip"
elif command -v x86_64-linux-gnu-ar &>/dev/null; then
    export AR="x86_64-linux-gnu-ar" RANLIB="x86_64-linux-gnu-ranlib" STRIP="x86_64-linux-gnu-strip"
else
    export AR="${AR:-ar}" RANLIB="${RANLIB:-ranlib}" STRIP="${STRIP:-strip}"
fi
export CFLAGS="-O2 -std=gnu99 -Wno-implicit-function-declaration"
export LDFLAGS=""
# This header is a glibc extension. The cross compiler can see the build
# machine's /usr/include/stdio_ext.h after exhausting the CykOS sysroot, so
# Autoconf must not enable libiberty's glibc-specific include for CykOS.
export ac_cv_header_stdio_ext_h=no
# These optional libraries are discoverable through the host pkg-config, but
# their headers are not part of the CykOS sysroot.
export with_debuginfod=no

mkdir -p "${CACHE_SRC}"

download_and_extract() {
    local name="$1" url="$2"
    local tarball="$(basename "$2")"
    local archive="${CACHE_SRC}/${tarball}"
    if [[ ! -d "${SRC_DIR}/${name}" ]]; then
        if [[ ! -f "$archive" ]]; then
            echo "[toolchain] Downloading ${url}..."
            curl -fL "$url" -o "$archive"
        fi
        echo "[toolchain] Extracting ${tarball} into ${SRC_DIR}..."
        tar -xf "$archive" -C "${SRC_DIR}"
    fi
}

# 2. Build Binutils (as, ld, ar, ranlib, nm, objdump, strip)
download_and_extract "binutils-${BINUTILS_VER}" \
    "https://ftp.gnu.org/gnu/binutils/binutils-${BINUTILS_VER}.tar.xz"

BINUTILS_FLAGS_STAMP="${CC}|${CFLAGS}|${LDFLAGS}|${SYSROOT_STAMP}|${CYKOS_CC_STAMP}|stdio_ext=no|target-headers-only|zstd=no|debuginfod=no"
if [[ ! -f "${WORK_DIR}/.binutils-flags-stamp" ]] ||
   [[ "$(cat "${WORK_DIR}/.binutils-flags-stamp")" != "${BINUTILS_FLAGS_STAMP}" ]]; then
    echo "[toolchain] Binutils build flags changed; refreshing build directory..."
    rm -rf "${BUILD_DIR}/binutils"
    printf '%s' "${BINUTILS_FLAGS_STAMP}" > "${WORK_DIR}/.binutils-flags-stamp"
fi
mkdir -p "${BUILD_DIR}/binutils"
cd "${BUILD_DIR}/binutils"
if [[ ! -f Makefile ]]; then
    "${SRC_DIR}/binutils-${BINUTILS_VER}/configure" \
        --host=i686-elf \
        --target=i686-elf \
        --prefix=/usr \
        --disable-nls \
        --disable-werror \
        --disable-shared \
        --enable-static \
        --with-zstd=no \
        --disable-gprofng \
        --disable-gdb \
        --with-sysroot=/
fi
make -j"${JOBS}" MAKEINFO=true all-binutils all-gas all-ld
make DESTDIR="${STAGE_ROOT}" MAKEINFO=true install-binutils install-gas install-ld

# 3. Build GCC (C compiler: gcc, cc1, collect2, libgcc)
# Keep GCC 4.6's garbage-collector page groups small for the constrained CykOS
# runtime. This controls pool granularity; large standalone allocations are
# handled by the CykOS libc allocator.
export CFLAGS="-O2 -std=gnu89 -Wno-implicit-function-declaration -DGGC_QUIRE_SIZE=1"
GCC_EXT="tar.xz"
case "${GCC_VER}" in
    4.[0-7].*) GCC_EXT="tar.bz2" ;;
esac
download_and_extract "gcc-${GCC_VER}" \
    "https://ftp.gnu.org/gnu/gcc/gcc-${GCC_VER}/gcc-${GCC_VER}.${GCC_EXT}"

# GCC 4.6's GGC page allocator uses getpagesize() to compute its allocation
# orders. The observed 1 GiB and 2 GiB allocation requests grow in 4 MiB
# increments, while CykOS user mappings use 4 KiB pages. Pin the allocator to
# the actual CykOS user page size.
GGC_PAGE_SOURCE="${SRC_DIR}/gcc-${GCC_VER}/gcc/ggc-page.c"
if grep -q 'G.pagesize = getpagesize();' "${GGC_PAGE_SOURCE}"; then
    sed -i 's/G.pagesize = getpagesize();/G.pagesize = 4096;/' "${GGC_PAGE_SOURCE}"
fi
if ! grep -q 'G.pagesize = 4096;' "${GGC_PAGE_SOURCE}"; then
    echo "[toolchain] Could not set GCC GGC page size to 4096 bytes" >&2
    exit 1
fi
if ! grep -q 'CykOS GGC runtime page size=' "${GGC_PAGE_SOURCE}"; then
    sed -i '/G.pagesize = 4096;/a\  fprintf (stderr, "CykOS GGC runtime page size=%lu\\n", (unsigned long) G.pagesize);' \
        "${GGC_PAGE_SOURCE}"
fi
if ! grep -q 'CykOS GGC allocation=' "${GGC_PAGE_SOURCE}"; then
    sed -i '/allocation = XNEWVEC (char, alloc_size);/i\      if (alloc_size > 0x04000000) fprintf (stderr, "CykOS GGC allocation=%lu page=%lu entry=%lu\\n", (unsigned long) alloc_size, (unsigned long) G.pagesize, (unsigned long) entry_size);' \
        "${GGC_PAGE_SOURCE}"
fi
XMALLOC_SOURCE="${SRC_DIR}/gcc-${GCC_VER}/libiberty/xmalloc.c"
python3 - "${XMALLOC_SOURCE}" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
source = path.read_text()
marker = "CykOS xmalloc caller="
needle = "  if (!newmem)\n    xmalloc_failed (size);"
replacement = (
    "  if (!newmem)\n"
    "    {\n"
    "      fprintf (stderr, \"CykOS xmalloc caller=0x%08lx\\n\", "
    "(unsigned long) __builtin_return_address (0));\n"
    "      xmalloc_failed (size);\n"
    "    }"
)
if marker not in source:
    if needle not in source:
        raise SystemExit("[toolchain] Could not instrument GCC xmalloc failure")
    source = source.replace(needle, replacement, 1)
    path.write_text(source)
PY

if [[ ! -d "${SRC_DIR}/gcc-${GCC_VER}/gmp" ]]; then
    echo "[toolchain] Downloading GCC prerequisites (GMP, MPFR, MPC) over HTTPS..."
    for pkg in gmp-4.3.2.tar.bz2 mpfr-2.4.2.tar.bz2 mpc-0.8.1.tar.gz; do
        if [[ ! -f "${CACHE_SRC}/${pkg}" ]]; then
            curl -fL "https://gcc.gnu.org/pub/gcc/infrastructure/${pkg}" -o "${CACHE_SRC}/${pkg}"
        fi
        tar -xf "${CACHE_SRC}/${pkg}" -C "${SRC_DIR}/gcc-${GCC_VER}"
    done
    (
        cd "${SRC_DIR}/gcc-${GCC_VER}"
        ln -sfn gmp-4.3.2 gmp
        ln -sfn mpfr-2.4.2 mpfr
        ln -sfn mpc-0.8.1 mpc
    )
fi

if [[ -f "${SRC_DIR}/binutils-${BINUTILS_VER}/config.sub" ]]; then
    for d in "${SRC_DIR}/gcc-${GCC_VER}" "${SRC_DIR}/gcc-${GCC_VER}/gmp-4.3.2" "${SRC_DIR}/gcc-${GCC_VER}/mpfr-2.4.2" "${SRC_DIR}/gcc-${GCC_VER}/mpc-0.8.1"; do
        [[ -d "$d" ]] || continue
        cp -f "${SRC_DIR}/binutils-${BINUTILS_VER}/config.sub" "$d/config.sub"
        cp -f "${SRC_DIR}/binutils-${BINUTILS_VER}/config.guess" "$d/config.guess"
    done
fi

mkdir -p "${BUILD_DIR}/gcc"
cd "${BUILD_DIR}/gcc"
BUILD_TRIPLET="$("${BUILD_CC_RAW}" -dumpmachine)"
FLAGS_STAMP="${CC_FOR_BUILD}|${CFLAGS}|${AS_FOR_TARGET}|build-sysroot=${SYSROOT}|cykos-cc=${CYKOS_CC_STAMP}"
if [[ ! -f .flags-stamp ]] || [[ "$(cat .flags-stamp 2>/dev/null || true)" != "${FLAGS_STAMP}" ]]; then
    echo "[toolchain] Resetting gcc build directory for updated flags..."
    rm -rf "${BUILD_DIR}/gcc"/*
    printf '%s' "${FLAGS_STAMP}" > .flags-stamp
fi
if [[ ! -f Makefile ]]; then
    "${SRC_DIR}/gcc-${GCC_VER}/configure" \
        --build="${BUILD_TRIPLET}" \
        --host=i686-elf \
        --target=i686-elf \
        --prefix=/usr \
        --enable-languages=c \
        --disable-nls \
        --disable-shared \
        --disable-threads \
        --disable-libssp \
        --disable-libgomp \
        --disable-libquadmath \
        --disable-libatomic \
        --disable-multilib \
        --without-headers \
        --with-sysroot=/ \
        --with-build-sysroot="${SYSROOT}" \
        --with-native-system-header-dir=/usr/include
fi
make -j"${JOBS}" MAKEINFO=true CC_FOR_TARGET="${WORK_DIR}/bin/i686-cykos-gcc" GCC_FOR_TARGET="${WORK_DIR}/bin/gcc-for-target" all-gcc
GCC_INTERNAL_INCLUDE="${BUILD_DIR}/gcc/gcc/include"
GCC_TARGET_CFLAGS="-g ${CFLAGS} -I${GCC_INTERNAL_INCLUDE}"
make -j"${JOBS}" MAKEINFO=true CC_FOR_TARGET="${WORK_DIR}/bin/i686-cykos-gcc" GCC_FOR_TARGET="${WORK_DIR}/bin/gcc-for-target" CFLAGS_FOR_TARGET="${GCC_TARGET_CFLAGS}" all-target-libgcc
for version_dir in "${STAGE_ROOT}/usr/lib/gcc/i686-elf/"*; do
    [[ -d "${version_dir}" ]] || continue
    [[ "${version_dir##*/}" == "${GCC_VER}" ]] || rm -rf "${version_dir}"
done
rm -rf "${STAGE_ROOT}/usr/lib/gcc/i686-elf/${GCC_VER}" \
       "${STAGE_ROOT}/usr/libexec/gcc/i686-elf/${GCC_VER}"
make DESTDIR="${STAGE_ROOT}" MAKEINFO=true CC_FOR_TARGET="${WORK_DIR}/bin/i686-cykos-gcc" GCC_FOR_TARGET="${WORK_DIR}/bin/gcc-for-target" install-gcc
make DESTDIR="${STAGE_ROOT}" MAKEINFO=true CC_FOR_TARGET="${WORK_DIR}/bin/i686-cykos-gcc" GCC_FOR_TARGET="${WORK_DIR}/bin/gcc-for-target" CFLAGS_FOR_TARGET="${GCC_TARGET_CFLAGS}" install-target-libgcc

# The bare i686-elf link spec uses ld's built-in script, which does not define
# the __ctors_*/__dtors_* bounds crt0 needs. GCC reads this specs file from its
# library directory and appends the CykOS layout to every native link.
# cykos-high.ld%s resolves through GCC's startfile search path (/usr/lib).
# CykOS objects carry no .note.GNU-stack, so state the stack policy explicitly.
# crt0 runs constructors and destructors itself, so (like the host-side
# i686-cykos-gcc wrapper) link only crt0.o: crtbegin/crtend hook .init/.fini,
# which CykOS never calls, and reference .eh_frame, which cykos-high.ld discards.
cat > "${STAGE_ROOT}/usr/lib/gcc/i686-elf/${GCC_VER}/specs" <<'EOF'
*startfile:
%{!shared:crt0.o%s}

*endfile:


*link:
+ %{!r:-static -z noexecstack -T cykos-high.ld%s}

EOF

# 4. Ensure unprefixed tool binaries exist and strip debug symbols
for tool in gcc gcov cpp as ld ar ranlib nm objdump objcopy readelf size strings strip; do
    if [[ ! -e "${STAGE_ROOT}/usr/bin/${tool}" && -e "${STAGE_ROOT}/usr/bin/i686-elf-${tool}" ]]; then
        cp -a "${STAGE_ROOT}/usr/bin/i686-elf-${tool}" "${STAGE_ROOT}/usr/bin/${tool}"
    fi
done

# GCC launches cc1 via PATH in the CykOS libc. Keep the installed libexec
# copy for GCC's normal layout, and also provide PATH-visible helper copies.
for helper in cc1 collect2 lto-wrapper; do
    if [[ -x "${STAGE_ROOT}/usr/libexec/gcc/i686-elf/${GCC_VER}/${helper}" ]]; then
        cp -a "${STAGE_ROOT}/usr/libexec/gcc/i686-elf/${GCC_VER}/${helper}" \
            "${STAGE_ROOT}/usr/bin/${helper}"
    fi
done

find "${STAGE_ROOT}/usr/bin" "${STAGE_ROOT}/usr/libexec" -type f -executable 2>/dev/null | while read -r bin; do
    "$STRIP" --strip-unneeded "$bin" 2>/dev/null || true
done

rm -rf "${OUT_ROOT}"
mkdir -p "${OUT_ROOT}"
cp -a "${STAGE_ROOT}/usr" "${OUT_ROOT}/usr"

echo "[toolchain] Native Binutils & GCC staged in ${OUT_ROOT}/usr"
echo "[toolchain] Run 'make rebuild' (auto-sizes image to 256MB) to bundle into CykOS!"
