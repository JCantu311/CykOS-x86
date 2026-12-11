#!/usr/bin/env bash
# GStreamer 1.28.10 for CykOS, the media backend of WPE WebKit's <video>,
# <audio> and Media Source Extensions. Built from the monorepo as one static
# libgstreamer-full-1.0.a ("gst-full") holding the core, the libraries
# WebKit uses and the plugins below, registered at gst_init(): WebKit is a
# shared library that already contains GLib, so plugins cannot be loaded
# as modules of their own.
#
# Plugins: playback (playbin3, decodebin3, parsebin), app, typefind,
# audio/video conversion, gio sources, the MP4 and Matroska/WebM demuxers,
# audio and video parsers, scaletempo (audiofx), fakevideosink, gst-libav
# (decoders from ports/ffmpeg: VP9, H.264, AV1 is not there without dav1d,
# AAC, Opus, MP3) and cykossink, the CykOS audio output
# (ports/gstreamer/cykos, ranked primary so autoaudiosink picks it).
source "$(dirname "$0")/../lib.sh"

VER=1.28.10
ARCHIVE="$(fetch "https://gitlab.freedesktop.org/gstreamer/gstreamer/-/archive/${VER}/gstreamer-${VER}.tar.gz" \
    86303cf683ca70189b8dc5e10dbb22e4faa281e8ec14155a476228cd820f6d54)"
SRC="$(unpack "${ARCHIVE}" "gstreamer-${VER}" "$(dirname "$0")"/patches/*.patch)"
# The sink's sources live in the repository: copy them in on every build.
mkdir -p "${SRC}/subprojects/gst-plugins-good/sys/cykos"
cp "${ROOT}/ports/gstreamer/cykos/"* "${SRC}/subprojects/gst-plugins-good/sys/cykos/"

for lib in libglib-2.0.a libavcodec.a libavformat.a libavfilter.a libswresample.a libz.a; do
    [[ -f "${PREFIX}/lib/${lib}" ]] || { echo "[gstreamer] ${lib} is missing (ports/build-all.sh)" >&2; exit 1; }
done

PLUGINS="coreelements;app;playback;typefindfunctions;videoconvertscale;videorate;audioconvert"
PLUGINS+=";audioresample;volume;gio;autodetect;isomp4;matroska;audioparsers;audiofx"
PLUGINS+=";videoparsersbad;debugutilsbad;libav;cykos"
# gst-full matches the plugins' library file names (libgstNAME.a).
PLUGINS="libgst${PLUGINS//;/.a;libgst}.a"

BUILD="${BUILD_ROOT}/gstreamer-${VER}-cykos"
rm -rf "${BUILD:?}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    --wrap-mode=nodownload \
    -Ddefault_library=static \
    -Dauto_features=disabled \
    -Dbase=enabled -Dgood=enabled -Dbad=enabled -Dugly=disabled -Dlibav=enabled \
    -Ddevtools=disabled -Dges=disabled -Drtsp_server=disabled -Dgst-examples=disabled \
    -Dpython=disabled -Dtls=disabled -Dlibnice=disabled \
    -Dgst-full=enabled -Dgst-full-target-type=static_library \
    -Dgst-full-libraries=gstreamer-base-1.0,gstreamer-app-1.0,gstreamer-audio-1.0,gstreamer-video-1.0,gstreamer-pbutils-1.0,gstreamer-tag-1.0 \
    -Dgst-full-plugins="${PLUGINS}" \
    -Dtools=disabled -Dtests=disabled -Dexamples=disabled -Dbenchmarks=disabled \
    -Dintrospection=disabled -Dnls=disabled -Dorc=disabled -Ddoc=disabled \
    -Dgstreamer:ptp-helper=disabled -Dgstreamer:check=disabled \
    -Dgstreamer:libunwind=disabled -Dgstreamer:libdw=disabled \
    -Dgstreamer:coretracers=disabled -Dgstreamer:bash-completion=disabled \
    -Dgst-plugins-base:app=enabled -Dgst-plugins-base:playback=enabled \
    -Dgst-plugins-base:typefind=enabled -Dgst-plugins-base:videoconvertscale=enabled \
    -Dgst-plugins-base:videorate=enabled -Dgst-plugins-base:audioconvert=enabled \
    -Dgst-plugins-base:audioresample=enabled -Dgst-plugins-base:volume=enabled \
    -Dgst-plugins-base:gio=enabled -Dgst-plugins-base:gl=disabled \
    -Dgst-plugins-good:autodetect=enabled -Dgst-plugins-good:isomp4=enabled \
    -Dgst-plugins-good:matroska=enabled -Dgst-plugins-good:audioparsers=enabled \
    -Dgst-plugins-good:audiofx=enabled -Dgst-plugins-good:cykos=enabled \
    -Dgst-plugins-bad:videoparsers=enabled -Dgst-plugins-bad:debugutils=enabled
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" ninja -C "${BUILD}" install
echo "[gstreamer] ${VER} (gstreamer-full) installed in ${PREFIX}"
