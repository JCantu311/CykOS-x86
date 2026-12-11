#!/usr/bin/env bash
# Build every ports/lib.sh port into toolchain/ports-root, in dependency
# order. Needs the cross toolchain (make cross-toolchain).
#
#   ports/build-all.sh             # all ports, JavaScriptCore and WebKit, X11, FFmpeg
#   ports/build-all.sh zlib glib   # only the ports named, in the order given
#
# Logs go to ~/.cache/cykos-ports/logs/PORT.log. The first failure stops
# the run.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOGS="${HOME}/.cache/cykos-ports/logs"
mkdir -p "${LOGS}"

ORDER=(
    libc zlib libffi pcre2 expat libpng libjpeg-turbo libwebp freetype
    libxml2 libxslt sqlite glib icu harfbuzz fontconfig fonts libpsl nghttp2
    openssl libsoup glib-networking mesa libepoxy libxkbcommon libwpe libcykwin
    libgpg-error libgcrypt libtasn1 shared-mime-info ffmpeg gstreamer wpewebkit:jsc wpewebkit:webkit
    x11-libs xorg-server x11-apps
)
if (( $# > 0 )); then
    ORDER=("$@")
fi

for entry in "${ORDER[@]}"; do
    port="${entry%%:*}"
    step=""
    [[ "${entry}" == *:* ]] && step="${entry#*:}"
    script="${ROOT}/ports/${port}/build.sh"
    if [[ ! -f "${script}" ]]; then
        echo "[build-all] no such port: ${port}" >&2
        exit 1
    fi
    log="${LOGS}/${port}${step:+-${step}}.log"
    start=$(date +%s)
    printf '[build-all] %-22s ' "${entry}"
    if bash "${script}" ${step:+"${step}"} > "${log}" 2>&1; then
        echo "ok ($(( $(date +%s) - start ))s)"
    else
        echo "FAILED, see ${log}"
        exit 1
    fi
done
