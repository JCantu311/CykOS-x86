#!/usr/bin/env bash
# WebKit for CykOS, from the WPE WebKit release tarball and the patches in
# ports/wpewebkit/patches. Run ports/icu/build.sh first.
#
#   ports/wpewebkit/build.sh jsc    # JavaScriptCore and its jsc shell
#   ports/wpewebkit/build.sh webkit # WebCore and WebKit libraries
#
# JavaScriptCore runs its portable interpreter (the C loop: no JIT, no
# WebAssembly) on the system allocator, which is WebKit's default for
# 32-bit x86. jsc is installed in toolchain/ports-root/usr/bin, which
# makeext2.py copies into the image's /usr/bin.
source "$(dirname "$0")/../lib.sh"

VER=2.54.4
PORT_DIR="${ROOT}/ports/wpewebkit"
ARCHIVE="$(fetch "https://wpewebkit.org/releases/wpewebkit-${VER}.tar.xz" \
    1c26f099933666c14a87424907a67b0cb08263e8ea7c7065af644817c05051f7)"
STEP="${1:-jsc}"

[[ -f "${PREFIX}/lib/libicuuc.a" ]] || { echo "[webkit] ICU is missing: run ports/icu/build.sh" >&2; exit 1; }

PATCHES=("${PORT_DIR}"/patches/*.patch)
SRC="$(unpack "${ARCHIVE}" "wpewebkit-${VER}" "${PATCHES[@]}")"

# Frame pointers let libc's abort() print a backtrace (CYKOS_BACKTRACE=1).
COMMON_FLAGS=(
    -G Ninja
    -DCMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN}"
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_C_FLAGS="-fno-omit-frame-pointer"
    -DCMAKE_CXX_FLAGS="-fno-omit-frame-pointer"
    # Static ICU: its data library must follow libicuuc on the link line.
    -DCMAKE_CXX_STANDARD_LIBRARIES="${PREFIX}/lib/libicudata.a"
    -DDEVELOPER_MODE=OFF
    -DUSE_THIN_ARCHIVES=OFF
)

build_jsc() {
    local build="${BUILD_ROOT}/jsc-build"
    cmake -S "${SRC}" -B "${build}" "${COMMON_FLAGS[@]}" \
        -DPORT=JSCOnly -DENABLE_STATIC_JSC=ON -DENABLE_API_TESTS=OFF
    ninja -C "${build}" -j"${JOBS}" jsc
    mkdir -p "${PREFIX}/bin"
    "${TARGET}-strip" -o "${PREFIX}/bin/jsc" "${build}/bin/jsc"
    echo "[webkit] jsc installed in ${PREFIX}/bin"
}

build_webkit() {
    [[ -f "${PREFIX}/lib/libwpe.a" ]] || {
        echo "[webkit] libwpe is missing: run ports/libwpe/build.sh" >&2
        exit 1
    }
    local egl_library="${PREFIX}/lib/libEGL.a"
    if [[ ! -f "${egl_library}" ]]; then
        egl_library="${PREFIX}/lib/libEGL.so"
    fi
    [[ -f "${egl_library}" ]] || {
        echo "[webkit] CykOS EGL is missing: build the software EGL backend first" >&2
        exit 1
    }
    [[ -f "${PREFIX}/lib/libsoup-3.0.a" ]] || {
        echo "[webkit] libsoup is missing: run ports/libsoup/build.sh" >&2
        exit 1
    }

    local build="${BUILD_ROOT}/webkit-build"
    cmake -S "${SRC}" -B "${build}" "${COMMON_FLAGS[@]}" \
        -DPORT=WPE \
        -DEGL_LIBRARY="${egl_library}" \
        -DENABLE_STATIC_JSC=ON \
        -DENABLE_API_TESTS=OFF \
        -DENABLE_LAYOUT_TESTS=OFF \
        -DENABLE_MINIBROWSER=OFF \
        -DENABLE_JIT=OFF \
        -DENABLE_WEBASSEMBLY=OFF \
        -DENABLE_WEBGL=OFF \
        -DENABLE_WPE_PLATFORM_DRM=OFF \
        -DENABLE_WPE_PLATFORM_HEADLESS=OFF \
        -DENABLE_WPE_PLATFORM_WAYLAND=OFF
    ninja -C "${build}" -j"${JOBS}" WebCore WebKit
    DESTDIR="${PORTS_ROOT}" cmake --install "${build}"
    echo "[webkit] WebCore and WebKit built in ${build}"
}

case "${STEP}" in
    jsc) build_jsc ;;
    webkit|wpe) build_webkit ;;
    *) echo "usage: $0 [jsc|webkit]" >&2; exit 2 ;;
esac
