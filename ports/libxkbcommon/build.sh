#!/usr/bin/env bash
# libxkbcommon 1.7.0 for CykOS: static libxkbcommon.a (keymaps and keysyms
# for WPE). No X11 or Wayland parts. Keymap data would live in
# /usr/share/X11/xkb, which CykOS does not ship yet.
source "$(dirname "$0")/../lib.sh"

VER=1.7.0
ARCHIVE="$(fetch "https://xkbcommon.org/download/libxkbcommon-${VER}.tar.xz" \
    65782f0a10a4b455af9c6baab7040e2f537520caa2ec2092805cdfd36863b247)"
SRC="$(unpack "${ARCHIVE}" "libxkbcommon-${VER}")"

BUILD="${BUILD_ROOT}/libxkbcommon-${VER}-cykos"
rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" \
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=static \
    -Denable-x11=false \
    -Denable-wayland=false \
    -Denable-docs=false \
    -Denable-tools=false \
    -Denable-xkbregistry=false \
    -Denable-bash-completion=false
# Only the library: the test programs link static ICU without libstdc++.
ninja -C "${BUILD}" -j"${JOBS}" libxkbcommon.a
DESTDIR="${PORTS_ROOT}" meson install -C "${BUILD}" --no-rebuild
echo "[libxkbcommon] ${VER} installed in ${PREFIX}"
