#!/usr/bin/env bash
# FFmpeg 9.1 for CykOS: static libavcodec, libavformat, libavutil,
# libavfilter, libswscale and libswresample, the ffmpeg and ffprobe tools, and
# cykplay (ports/ffmpeg/cykplay.c), a video and audio player window on cykws.
#
# x86 assembly is built with nasm up to SSE4.2: CykOS does not enable AVX
# state, so every AVX, FMA and XOP level is disabled. Network input (HTTP,
# HTTPS through OpenSSL, TCP, UDP) is enabled; capture and display devices
# are not.
source "$(dirname "$0")/../lib.sh"

for lib in libz.a libssl.a libcrypto.a libcykwin.a libcykgfx.a; do
    [[ -f "${PREFIX}/lib/${lib}" ]] || { echo "[ffmpeg] ${lib} is missing (ports/build-all.sh)" >&2; exit 1; }
done
command -v nasm >/dev/null || { echo "[ffmpeg] nasm is needed for the x86 assembly" >&2; exit 1; }

VER=9.1
ARCHIVE="$(fetch "https://ffmpeg.org/releases/ffmpeg-${VER}.tar.xz" \
    1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433)"
SRC="$(unpack "${ARCHIVE}" "ffmpeg-${VER}")"

BUILD="${BUILD_ROOT}/ffmpeg-${VER}-cykos"
if [[ "${1:-}" != "player" ]]; then
    rm -rf "${BUILD:?}"
    mkdir -p "${BUILD}"
    cd "${BUILD}"
    "${SRC}/configure" \
        --prefix=/usr \
        --enable-cross-compile --cross-prefix="${TARGET}-" \
        --arch=x86 --cpu=i686 --target-os=linux \
        --pkg-config=pkg-config --pkg-config-flags=--static \
        --x86asmexe=nasm \
        --extra-cflags="-I${PREFIX}/include" \
        --extra-ldflags="-L${PREFIX}/lib" \
        --enable-static --disable-shared \
        --enable-version3 --enable-openssl --enable-zlib --enable-pthreads \
        --disable-avx --disable-avx2 --disable-avx512 --disable-avx512icl \
        --disable-fma3 --disable-fma4 --disable-xop \
        --disable-ffplay --disable-doc --disable-debug \
        --disable-indevs --disable-outdevs \
        --disable-autodetect --enable-zlib --enable-openssl
    make -j"${JOBS}"
    make DESTDIR="${PORTS_ROOT}" install
    "${STRIP}" "${PREFIX}/bin/ffmpeg" "${PREFIX}/bin/ffprobe"
fi

# cykplay: the player, linked against the libraries just installed.
cd "${BUILD}"
"${CC}" -O2 -Wall -Wextra -I"${PREFIX}/include" -o cykplay "${ROOT}/ports/ffmpeg/cykplay.c" \
    -L"${PREFIX}/lib" -lavformat -lavcodec -lswscale -lswresample -lavutil \
    -lcykwin -lcykgfx -lpng16 -ljpeg -lwebp -lsharpyuv -lssl -lcrypto -lz -lpthread -lm
"${STRIP}" -o "${PREFIX}/bin/cykplay" cykplay
echo "[ffmpeg] ${VER} installed in ${PREFIX}"
