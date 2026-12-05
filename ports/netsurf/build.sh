#!/usr/bin/env bash
# Builds the NetSurf web browser (framebuffer frontend) for CykOS with
# NetSurf's own build system.
#
#   ports/netsurf/build.sh OUTPUT_BINARY RESOURCE_DIR
#
# The sources (third_party/netsurf-all-3.11) are copied to bin/netsurf/src
# and patched there with ports/netsurf/cykos.patch, plus the CykOS libnsfb
# surface (ports/netsurf/surface_cykos.c). The copy is made again whenever
# the patch, the surface or the build configuration changes; otherwise the
# upstream makefiles rebuild incrementally. The libraries are cross-built for
# HOST=i686-cykos with toolchain/i686-cykos-gcc, and the browser links with
# the libraries that the main Makefile builds (curl, wolfSSL, libpng, libjpeg,
# libwebp, zlib, Brotli, zstd), which reach NetSurf through generated
# pkg-config files.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PORT="${ROOT}/ports/netsurf"
SRC="${ROOT}/third_party/netsurf-all-3.11"
WORK="${ROOT}/bin/netsurf"
OUT="${1:?output binary}"
RES_OUT="${2:?resource directory}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

# ---- the CykOS cross toolchain, under the names NetSurf looks for --------
bash "${ROOT}/toolchain/build-gcc-sysroot.sh" >/dev/null
TOOLS="${WORK}/tools"
mkdir -p "${TOOLS}"
# -lm and -liconv name parts of the CykOS libc: empty archives answer them,
# ahead of the build machine's own libraries in the linker's search path.
STUBLIB="${WORK}/stublib"
mkdir -p "${STUBLIB}"
for lib in m iconv; do
    [[ -f "${STUBLIB}/lib${lib}.a" ]] || ar rcs "${STUBLIB}/lib${lib}.a"
done
cat > "${TOOLS}/i686-cykos-gcc" <<EOF
#!/usr/bin/env bash
export CYKOS_SYSROOT="${ROOT}/toolchain/sysroot"
exec "${ROOT}/toolchain/i686-cykos-gcc" -L"${STUBLIB}" "\$@"
EOF
for tool in ar ranlib nm strip objcopy; do
    printf '#!/usr/bin/env bash\nexec %s "$@"\n' "$(command -v "${tool}")" > "${TOOLS}/i686-cykos-${tool}"
done
chmod +x "${TOOLS}"/i686-cykos-*
export PATH="${TOOLS}:${PATH}"

# ---- gperf (libhubbub generates a lookup table with it) -------------------
# Built for the build machine from third_party/gperf-3.3 when not installed.
if ! command -v gperf >/dev/null 2>&1; then
    if [[ ! -x "${TOOLS}/gperf" ]]; then
        echo "[netsurf] Building gperf for the build machine"
        rm -rf "${WORK}/gperf-build"
        mkdir -p "${WORK}/gperf-build"
        (cd "${WORK}/gperf-build" &&
            "${ROOT}/third_party/gperf-3.3/configure" --quiet >/dev/null &&
            make -j"${JOBS}" >/dev/null &&
            cp src/gperf "${TOOLS}/gperf")
    fi
fi

# ---- pkg-config files for the libraries built by the main Makefile -------
PC="${WORK}/pkgconfig"
mkdir -p "${PC}"
B="${ROOT}/bin"
T="${ROOT}/third_party"
write_pc() {   # name version cflags libs
    printf 'Name: %s\nDescription: %s (CykOS port)\nVersion: %s\nCflags: %s\nLibs: %s\n' \
        "$1" "$1" "$2" "$3" "$4" > "${PC}/$1.pc"
}
write_pc zlib 1.4 "-I${T}/zlib-1.4" "${B}/libz.a"
write_pc libpng 1.6.59 "-I${ROOT}/ports/libpng -I${T}/libpng-1.6.59" "${B}/libpng.a ${B}/libz.a"
write_pc libjpeg 3.2.1 "-I${ROOT}/ports/libjpeg-turbo -I${T}/libjpeg-turbo-3.2.1/src" "${B}/libjpeg.a"
write_pc libwebp 1.6.0 "-I${T}/libwebp-1.6.0/src" "${B}/libwebp.a"
write_pc freetype2 2.15.0 "-I${T}/freetype-2.15.0/include" "${B}/libfreetype.a"
write_pc expat 2.11.0 "-I${T}/expat-2.11.0/lib" "${B}/libexpat.a"
write_pc libcurl 8.23.0 "-DCURL_STATICLIB -I${T}/curl-8.23.0/include" \
    "${B}/libcurl.a ${B}/libwolfssl.a ${B}/libz.a ${B}/libbrotlidec.a ${B}/libzstd.a"
# The window server client library, for libnsfb's cykos surface.
write_pc cykwin 1.0 "-I${ROOT}/libcykwin/include -I${ROOT}/libcykgfx/include" \
    "${B}/libcykwin.a ${B}/libcykgfx.a ${B}/libpng.a ${B}/libjpeg.a ${B}/libwebp.a ${B}/libz.a"
export PKG_CONFIG_LIBDIR="${PC}"
unset PKG_CONFIG_PATH
export CYKOS_ROOT="${ROOT}"
# libdom's expat binding finds expat.h without pkg-config.
export CFLAGS="-I${T}/expat-2.11.0/lib"

# ---- (re)create the patched source copy when the patch changes ------------
STAMP="$(sha256sum "${PORT}/cykos.patch" | cut -d' ' -f1)"
if [[ ! -f "${WORK}/src.stamp" || "$(cat "${WORK}/src.stamp")" != "${STAMP}" ]]; then
    echo "[netsurf] Preparing patched sources in ${WORK}/src"
    rm -rf "${WORK}/src"
    cp -a "${SRC}" "${WORK}/src"
    (cd "${WORK}/src" && patch -p1 --quiet < "${PORT}/cykos.patch")
    printf '%s' "${STAMP}" > "${WORK}/src.stamp"
fi
# Files of the port that are not part of the patch: copied when they differ,
# so that make rebuilds only what depends on them.
update_file() {
    cmp -s "$1" "$2" || cp "$1" "$2"
}
update_file "${PORT}/surface_cykos.c" "${WORK}/src/libnsfb/src/surface/cykos.c"
# The Duktape API on QuickJS-ng, in place of Duktape itself.
JSDIR="${WORK}/src/netsurf/content/handlers/javascript/duktape"
update_file "${PORT}/js/duktape.c" "${JSDIR}/duktape.c"
update_file "${PORT}/js/duktape.h" "${JSDIR}/duktape.h"
# The fuller DOM (js/dom.js) runs in every page after NetSurf's polyfills.
cat "${SRC}/netsurf/content/handlers/javascript/duktape/polyfill.js" "${PORT}/js/dom.js" \
    > "${WORK}/polyfill.js.new"
update_file "${WORK}/polyfill.js.new" "${JSDIR}/polyfill.js"
rm -f "${WORK}/polyfill.js.new"
# NetSurf's makefiles do not track changed compiler flags: a changed
# configuration rebuilds the browser (not the libraries) from scratch.
if ! cmp -s "${PORT}/Makefile.config" "${WORK}/src/netsurf/Makefile.config"; then
    rm -rf "${WORK}/src/netsurf/build"
    cp "${PORT}/Makefile.config" "${WORK}/src/netsurf/Makefile.config"
fi

# ---- build ----------------------------------------------------------------
# The top-level makefile installs each library into inst-framebuffer and then
# builds the browser; its stamp would skip the libraries once they exist, so
# it is removed to let each library's own makefile decide what is stale.
rm -f "${WORK}/src/inst-framebuffer/build-stamp"
# The browser's link rule does not depend on the libraries outside the tree
# (libc, curl, ...); linking again each time is quick.
rm -f "${WORK}/src/netsurf/nsfb"
# The libraries find i686-cykos-gcc/-ar from HOST (on PATH above); nsgenbind
# is a tool for the build machine and uses its compiler. The browser's own
# makefile uses CC, which NETSURF_CONFIG passes to that make only.
make -C "${WORK}/src" -j"${JOBS}" ${NETSURF_MAKE_FLAGS:-} TARGET=framebuffer HOST=i686-cykos \
    NETSURF_CONFIG="CC=i686-cykos-gcc AR=i686-cykos-ar"

cp "${WORK}/src/netsurf/nsfb" "${OUT}"
strip --strip-all "${OUT}" 2>/dev/null || true

# ---- runtime resources (installed as /usr/share/netsurf) ------------------
FB_RES="${WORK}/src/netsurf/frontends/framebuffer/res"
rm -rf "${RES_OUT}"
mkdir -p "${RES_OUT}"
for f in adblock.css credits.html default.css internal.css licence.html netsurf.png quirks.css welcome.html; do
    cp -L "${FB_RES}/${f}" "${RES_OUT}/${f}"
done
cp -L "${FB_RES}/en/Messages" "${RES_OUT}/Messages"
cp "${PORT}/Choices" "${RES_OUT}/Choices"
echo "  -> Created ${OUT} ($(wc -c < "${OUT}") bytes)"
