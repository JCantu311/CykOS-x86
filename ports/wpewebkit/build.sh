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

# The libraries WebKit's programs link. They are static archives, so every
# link needs their own dependencies too (pkg-config --static). glib-networking's
# OpenSSL TLS backend is among them: GIO cannot load modules into a static
# program, so the network process registers it itself (patch 0005).
webkit_static_libs() {
    [[ -f "${PREFIX}/lib/gio/modules/libgioopenssl.a" ]] || {
        echo "[wpewebkit] glib-networking is missing: run ports/glib-networking/build.sh" >&2
        exit 1
    }
    local libs
    libs="$(pkg-config --static --libs libsoup-3.0 fontconfig harfbuzz-icu libxml-2.0 \
        gio-unix-2.0 gmodule-2.0 libxslt sqlite3 libwebpdemux libwebpmux libpng libjpeg epoxy \
        xkbcommon libgcrypt libtasn1 icu-uc icu-i18n openssl gstreamer-full-1.0)"
    # libepoxy dlopens Mesa's EGL at run time; it exists only as a shared
    # object, which the build's static helper programs cannot link.
    printf '%s' "-L${PREFIX}/lib/gio/modules -lgioopenssl ${libs//-lEGL/}"
}

build_webkit() {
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

    [[ -f "${PREFIX}/lib/libcykwin.a" ]] || {
        echo "[webkit] libcykwin is missing: run ports/libcykwin/build.sh" >&2
        exit 1
    }

    # The CykOS WPE platform (platform-cykos) lives in the tree as
    # Source/WebKit/WPEPlatform/wpe/cykos; patch 0003 hooks it in. Files are
    # copied only when they changed, so ninja rebuilds only what it must.
    local platform_dir="${SRC}/Source/WebKit/WPEPlatform/wpe/cykos" f
    mkdir -p "${platform_dir}"
    for f in "${PORT_DIR}"/platform-cykos/*; do
        cmp -s "${f}" "${platform_dir}/$(basename "${f}")" || cp "${f}" "${platform_dir}/"
    done
    local cykwin_libraries="${PREFIX}/lib/libcykwin.a;${PREFIX}/lib/libcykgfx.a;${PREFIX}/lib/libpng16.a;${PREFIX}/lib/libjpeg.a;${PREFIX}/lib/libwebp.a;${PREFIX}/lib/libsharpyuv.a;${PREFIX}/lib/libz.a"

    # Linked in a group so order does not matter; programs that use none of
    # these libraries skip the archives.
    local static_libs
    static_libs="$(webkit_static_libs)"
    # Every library is a static archive, and WebKit's (WebKit, PAL, Skia)
    # refer to each other in both directions, so programs link all their
    # libraries, these included, in one group: ld then needs no order.
    local link_rule='<CMAKE_CXX_COMPILER> <FLAGS> <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> <OBJECTS> -o <TARGET> -Wl,--start-group <LINK_LIBRARIES> -Wl,--end-group'

    # unifdef runs on the build machine: build WebKit's bundled copy natively.
    local host_tools="${BUILD_ROOT}/webkit-host-tools"
    mkdir -p "${host_tools}"
    # Only when missing or out of date: ninja regenerates every header made
    # with it when the program is newer.
    [[ "${host_tools}/unifdef" -nt "${SRC}/Source/ThirdParty/unifdef/unifdef.c" ]] ||
        cc -O2 -std=gnu99 -o "${host_tools}/unifdef" "${SRC}/Source/ThirdParty/unifdef/unifdef.c"

    local build="${BUILD_ROOT}/webkit-build"
    cmake -S "${SRC}" -B "${build}" "${COMMON_FLAGS[@]}" \
        -DPORT=WPE \
        -DCMAKE_INSTALL_PREFIX=/usr \
        -DEXEC_INSTALL_DIR=/usr/bin \
        -DLIB_INSTALL_DIR=/usr/lib \
        -DLIBEXEC_INSTALL_DIR=/usr/libexec/wpe-webkit-2.0 \
        -DCMAKE_CXX_STANDARD_LIBRARIES="${static_libs}" \
        -DCMAKE_CXX_LINK_EXECUTABLE="${link_rule}" \
        -DUNIFDEF_EXECUTABLE="${host_tools}/unifdef" \
        -DEGL_LIBRARY="${egl_library}" \
        -DENABLE_STATIC_JSC=ON \
        -DENABLE_API_TESTS=OFF \
        -DENABLE_LAYOUT_TESTS=OFF \
        -DENABLE_MINIBROWSER=OFF \
        -DENABLE_JIT=OFF \
        -DENABLE_WEBASSEMBLY=OFF \
        -DENABLE_WEBGL=OFF \
        -DENABLE_WPE_PLATFORM_CYKOS=ON \
        -DENABLE_WPE_LEGACY_API=OFF \
        -DCYKWIN_INCLUDE_DIRS="${PREFIX}/include" \
        -DCYKWIN_LIBRARIES="${cykwin_libraries}" \
        -DENABLE_WPE_PLATFORM_DRM=OFF \
        -DENABLE_WPE_PLATFORM_HEADLESS=OFF \
        -DENABLE_WPE_PLATFORM_WAYLAND=OFF \
        -DENABLE_INTROSPECTION=OFF \
        -DENABLE_DOCUMENTATION=OFF \
        -DENABLE_JOURNALD_LOG=OFF \
        -DENABLE_VIDEO=ON \
        -DENABLE_MEDIA_SOURCE=ON \
        -DENABLE_MEDIA_SESSION=OFF \
        -DENABLE_WEB_CODECS=OFF \
        -DENABLE_WEB_AUDIO=OFF \
        -DENABLE_SPEECH_SYNTHESIS=OFF \
        -DUSE_ATK=OFF \
        -DUSE_FLITE=OFF \
        -DUSE_GBM=OFF \
        -DUSE_LIBDRM=OFF \
        -DUSE_LIBBACKTRACE=OFF \
        -DUSE_LIBHYPHEN=OFF \
        -DUSE_JPEGXL=OFF \
        -DUSE_WOFF2=OFF \
        -DUSE_AVIF=OFF \
        -DUSE_LCMS=OFF \
        -DENABLE_WEBDRIVER=OFF \
        -DENABLE_SPELLCHECK=OFF \
        -DENABLE_GAMEPAD=OFF \
        -DENABLE_WEBXR=OFF \
        -DUSE_GSTREAMER=ON \
        -DUSE_GSTREAMER_FULL=ON \
        -DUSE_GSTREAMER_GL=OFF \
        -DUSE_GSTREAMER_WEBRTC=OFF \
        -DENABLE_MEDIA_STREAM=OFF \
        -DENABLE_WEB_RTC=OFF \
        -DENABLE_MEDIA_RECORDER=OFF \
        -DENABLE_ENCRYPTED_MEDIA=OFF \
        -DUSE_SYSPROF_CAPTURE=OFF
    ninja -C "${build}" -j"${JOBS}"
    # Strip what is installed: the image gets the programs without symbols;
    # the copies in ${build}/bin keep them for addr2line.
    DESTDIR="${PORTS_ROOT}" cmake --install "${build}" --strip
    # Three of the archives WebKit needs are not installed by CMake: keep
    # them beside it for programs that embed WebKit statically.
    local private_lib="${PREFIX}/lib/wpe-webkit-2.0/static"
    mkdir -p "${private_lib}"
    cp "${build}/lib/libPAL.a" "${build}/lib/libSkia.a" "${build}/lib/libxdgmime.a" "${private_lib}/"
    echo "[webkit] WebCore and WebKit built in ${build}"
    build_shared
    build_browser
}

# WebKit as one shared library, libWPEWebKit-2.0.so.1: WebKit, WebCore,
# JavaScriptCore, Skia and the static libraries they use (GLib, ICU, ...),
# but not libc, libstdc++ or the unwinder, which come from the program that
# loads it (toolchain/cykos-dynamic.specs). Its programs are then small: the
# web and network processes, the injected bundle and cykbrowse. CMake builds
# them statically; they are linked again here against the library.
build_shared() {
    local build="${BUILD_ROOT}/webkit-build"
    local out="${build}/shared"
    mkdir -p "${out}"
    local libs
    libs="$(webkit_static_libs)"
    # GModule's --export-dynamic would export all of every program.
    libs="${libs//-Wl,--export-dynamic/}"
    # Everything of WebKit and the CykOS window libraries (cykbrowse draws
    # its toolbar with them); the rest only as far as they are used.
    # shellcheck disable=SC2086
    ${CXX} -specs=cykos-dynamic.specs -shared -nostdlib++ -Wl,-soname,libWPEWebKit-2.0.so.1 \
        -Wl,--gc-sections -o "${out}/libWPEWebKit-2.0.so.1" \
        -Wl,--whole-archive "${build}/lib/libWPEWebKit-2.0.a" \
        "${PREFIX}/lib/libcykwin.a" "${PREFIX}/lib/libcykgfx.a" -Wl,--no-whole-archive \
        -Wl,--start-group "${build}/lib/libSkia.a" "${build}/lib/libPAL.a" "${build}/lib/libxdgmime.a" \
        -Wl,-Bstatic -L"${PREFIX}/lib" ${libs} -Wl,--end-group
    local objects="${build}/Source/WebKit/CMakeFiles"
    shared_program "${out}/WPEWebProcess" "${objects}/WebProcess.dir/WebProcess/EntryPoint/unix/WebProcessMain.cpp.o"
    shared_program "${out}/WPENetworkProcess" "${objects}/NetworkProcess.dir/NetworkProcess/EntryPoint/unix/NetworkProcessMain.cpp.o"
    ${CXX} -specs=cykos-dynamic.specs -shared -nostdlib++ -o "${out}/libWPEInjectedBundle.so" \
        "${objects}/WPEInjectedBundle.dir/WebProcess/InjectedBundle/API/glib/WebKitInjectedBundleMain.cpp.o" \
        -Wl,-Bdynamic "${out}/libWPEWebKit-2.0.so.1"

    local strip=(install -m 755 -s --strip-program="${TARGET}-strip")
    "${strip[@]}" "${out}/libWPEWebKit-2.0.so.1" "${PREFIX}/lib/libWPEWebKit-2.0.so.1"
    "${strip[@]}" "${out}/WPEWebProcess" "${out}/WPENetworkProcess" "${PREFIX}/libexec/wpe-webkit-2.0/"
    "${strip[@]}" "${out}/libWPEInjectedBundle.so" "${PREFIX}/lib/wpe-webkit-2.0/injected-bundle/"
    echo "[webkit] shared WebKit and its programs installed (unstripped copies in ${out})"
}

# Links a program against the shared WebKit; its own libc and libstdc++ are
# static, and the library uses them.
shared_program() {
    local output="$1"
    shift
    ${CXX} -specs=cykos-dynamic.specs -O2 -o "${output}" "$@" \
        -Wl,-Bdynamic "${BUILD_ROOT}/webkit-build/shared/libWPEWebKit-2.0.so.1" -Wl,-Bstatic
}

# cykbrowse: a small browser window (browser/cykbrowse.c) on the CykOS WPE
# platform, linked against the shared WebKit like WebKit's own processes.
build_browser() {
    [[ -f "${BUILD_ROOT}/webkit-build/shared/libWPEWebKit-2.0.so.1" ]] || {
        echo "[browser] shared WebKit is missing: run $0 webkit" >&2
        exit 1
    }
    local out="${BUILD_ROOT}/cykbrowse"
    mkdir -p "${out}"
    # shellcheck disable=SC2046
    ${CC} -O2 -c -o "${out}/cykbrowse.o" "${PORT_DIR}/browser/cykbrowse.c" \
        $(pkg-config --cflags wpe-webkit-2.0 wpe-platform-2.0)
    shared_program "${out}/cykbrowse" "${out}/cykbrowse.o"
    install -m 755 -s --strip-program="${TARGET}-strip" "${out}/cykbrowse" "${PREFIX}/bin/cykbrowse"
    echo "[browser] cykbrowse installed in ${PREFIX}/bin"
}

case "${STEP}" in
    jsc) build_jsc ;;
    webkit|wpe) build_webkit ;;
    shared) build_shared; build_browser ;;
    browser) build_browser ;;
    *) echo "usage: $0 [jsc|webkit|shared|browser]" >&2; exit 2 ;;
esac
