# Shared helpers for ports built with the i686-cykos cross toolchain
# (toolchain/build-cross-toolchain.sh). A port script sources this file,
# fetches and unpacks its sources, and installs into PORTS_ROOT, a staging
# prefix laid out as the CykOS /usr that later ports build against:
#
#   toolchain/ports-root/usr/{include,lib,lib/pkgconfig,share}
#
# Sources are downloaded once into ~/.cache/cykos-ports/dl and checked
# against the sha256 the port script names; builds run in
# ~/.cache/cykos-ports/build.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TARGET=i686-cykos
CROSS="${CYKOS_CROSS_PREFIX:-${ROOT}/toolchain/cross}"
PORTS_ROOT="${ROOT}/toolchain/ports-root"
PREFIX="${PORTS_ROOT}/usr"
PORTS_CACHE="${CYKOS_PORTS_CACHE:-${HOME}/.cache/cykos-ports}"
DL_DIR="${PORTS_CACHE}/dl"
BUILD_ROOT="${PORTS_CACHE}/build"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
BUILD_TRIPLE="$(gcc -dumpmachine)"
CMAKE_TOOLCHAIN="${ROOT}/toolchain/cykos.cmake"
MESON_CROSS="${ROOT}/toolchain/cykos-meson.ini"

if [[ ! -x "${CROSS}/bin/${TARGET}-g++" ]]; then
    echo "The i686-cykos cross toolchain is missing: run make cross-toolchain" >&2
    exit 1
fi
export PATH="${CROSS}/bin:${PORTS_CACHE}/meson-venv/bin:${PORTS_CACHE}/host-tools/bin:${PATH}"
mkdir -p "${DL_DIR}" "${BUILD_ROOT}" "${PREFIX}/include" "${PREFIX}/lib/pkgconfig"

# pkg-config sees only the ports prefix, never the build machine's libraries.
# GStreamer installs its plugins' .pc files (static gst-full builds need them) apart.
export PKG_CONFIG_LIBDIR="${PREFIX}/lib/pkgconfig:${PREFIX}/share/pkgconfig:${PREFIX}/lib/gstreamer-1.0/pkgconfig"
export PKG_CONFIG_PATH=""
export PKG_CONFIG_SYSROOT_DIR="${PORTS_ROOT}"

# Cross tools for autoconf and plain makefiles. Executables are static by
# default; GCC honors -shared for ELF modules loaded by CykOS.
export CC="${TARGET}-gcc" CXX="${TARGET}-g++" AR="${TARGET}-ar" RANLIB="${TARGET}-ranlib"
export STRIP="${TARGET}-strip" NM="${TARGET}-nm" LD="${TARGET}-ld"
export CPPFLAGS="-I${PREFIX}/include"
export LDFLAGS="-L${PREFIX}/lib"

# fetch <url> <sha256> [file-name]: download once, verify every time.
fetch() {
    local url="$1" sum="$2" name="${3:-$(basename "$1")}"
    local file="${DL_DIR}/${name}"
    if [[ ! -f "${file}" ]]; then
        echo "[ports] Downloading ${name}" >&2
        curl -fL --retry 3 -o "${file}.part" "${url}"
        mv "${file}.part" "${file}"
    fi
    if [[ "$(sha256sum "${file}" | cut -d' ' -f1)" != "${sum}" ]]; then
        echo "[ports] ${name}: sha256 mismatch" >&2
        exit 1
    fi
    printf '%s' "${file}"
}

# unpack <archive> <dir-name> [patch...]: a fresh source tree in BUILD_ROOT
# whenever the archive or a patch changes.
unpack() {
    local archive="$1" name="$2"
    shift 2
    local dir="${BUILD_ROOT}/${name}" stamp="${BUILD_ROOT}/.${name}.src"
    local sum
    sum="$(cat "${archive}" "$@" 2>/dev/null | sha256sum | cut -d' ' -f1)"
    if [[ -d "${dir}" && "$(cat "${stamp}" 2>/dev/null)" == "${sum}" ]]; then
        printf '%s' "${dir}"
        return
    fi
    echo "[ports] Unpacking ${name}" >&2
    rm -rf "${dir:?}"
    mkdir -p "${dir}"
    if ! tar -xf "${archive}" -C "${dir}" --strip-components=1; then
        echo "[ports] Failed to extract ${archive}" >&2
        return 1
    fi
    local p
    for p in "$@"; do
        if ! patch --batch -d "${dir}" -p1 --no-backup-if-mismatch < "${p}" >&2; then
            echo "[ports] Failed to apply ${p}" >&2
            return 1
        fi
    done
    printf '%s' "${sum}" > "${stamp}"
    printf '%s' "${dir}"
}

# A config.sub that knows CykOS, for packages whose copy predates it.
update_config_sub() {
    local f
    find "$1" \( -name config.sub -o -name autosetup-config.sub \) -exec cp "${ROOT}/toolchain/config.sub" {} \;
}
