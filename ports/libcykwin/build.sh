#!/usr/bin/env bash
# libcykgfx and libcykwin (this repository's 2D graphics and window client
# libraries) built with the GCC 16 cross toolchain and staged in
# toolchain/ports-root, for ports that draw through the cykws window server
# (the WPE platform in ports/wpewebkit). The image's own programs keep using
# the copies the top-level Makefile builds.
source "$(dirname "$0")/../lib.sh"

for lib in libpng16.a libjpeg.a libwebp.a libz.a; do
    [[ -f "${PREFIX}/lib/${lib}" ]] || { echo "[libcykwin] ${lib} is missing (ports/build-all.sh)" >&2; exit 1; }
done

BUILD="${BUILD_ROOT}/libcykwin-cykos"
rm -rf "${BUILD}"
mkdir -p "${BUILD}/gfx" "${BUILD}/win"
CFLAGS=(-O2 -Wall -Wextra -I"${ROOT}/libcykgfx/include" -I"${ROOT}/libcykwin/include" -I"${PREFIX}/include")

for src in "${ROOT}"/libcykgfx/src/*.c; do
    "${TARGET}-gcc" "${CFLAGS[@]}" \
        -DCYKGFX_DEFAULT_FONT="\"${ROOT}/third_party/spleen-2.1.0/spleen-8x16.psfu\"" \
        -c "${src}" -o "${BUILD}/gfx/$(basename "${src%.c}").o"
done
for src in "${ROOT}"/libcykwin/src/*.c; do
    "${TARGET}-gcc" "${CFLAGS[@]}" -c "${src}" -o "${BUILD}/win/$(basename "${src%.c}").o"
done

mkdir -p "${PREFIX}/lib" "${PREFIX}/include"
rm -f "${PREFIX}/lib/libcykgfx.a" "${PREFIX}/lib/libcykwin.a"
"${TARGET}-ar" rcs "${PREFIX}/lib/libcykgfx.a" "${BUILD}"/gfx/*.o
"${TARGET}-ar" rcs "${PREFIX}/lib/libcykwin.a" "${BUILD}"/win/*.o
cp "${ROOT}"/libcykgfx/include/*.h "${ROOT}"/libcykwin/include/*.h "${PREFIX}/include/"
echo "[libcykwin] libcykgfx.a and libcykwin.a installed in ${PREFIX}"
