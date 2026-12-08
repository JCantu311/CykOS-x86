#!/usr/bin/env bash
# Mesa softpipe with surfaceless EGL and OpenGL ES 2 for CykOS.
source "$(dirname "$0")/../lib.sh"

VER=24.3.4
PORT_DIR="$(dirname "$0")"
ARCHIVE="$(fetch "https://archive.mesa3d.org/mesa-${VER}.tar.xz" \
    e641ae27191d387599219694560d221b7feaa91c900bcec46bf444218ed66025)"
PATCHES=("${PORT_DIR}"/patches/*.patch)
SRC="$(unpack "$ARCHIVE" "mesa-${VER}" "${PATCHES[@]}")"
BUILD="${BUILD_ROOT}/mesa-${VER}-cykos"

bash "${PORT_DIR}/../libc/build.sh"

MESON_ARGS=(
    --cross-file "${MESON_CROSS}" \
    --prefix=/usr \
    --buildtype=release \
    -Ddefault_library=static \
    -Dplatforms= \
    -Degl=enabled \
    -Degl-native-platform=surfaceless \
    -Dgbm=disabled \
    -Dglx=disabled \
    -Dglvnd=disabled \
    -Dvulkan-drivers= \
    -Dgles1=disabled \
    -Dgles2=enabled \
    -Dopengl=false \
    -Dshared-glapi=enabled \
    -Dgallium-drivers=softpipe \
    -Dc_args= \
    -Dcpp_args= \
    -Dc_link_args=-Wl,--no-relax,-lc \
    -Dcpp_link_args=-Wl,--no-relax,-lc \
    -Dllvm=disabled \
    -Dexpat=enabled \
    -Dxmlconfig=disabled \
    -Dshader-cache=disabled \
    -Dlibunwind=disabled \
    -Dlmsensors=disabled \
    -Dvalgrind=disabled \
    -Dbuild-tests=false
)
if [[ -f "${BUILD}/meson-private/coredata.dat" ]]; then
    meson setup --reconfigure "${BUILD}" "${SRC}" "${MESON_ARGS[@]}"
else
    meson setup "${BUILD}" "${SRC}" "${MESON_ARGS[@]}"
fi
ninja -C "${BUILD}" -j"${JOBS}"
DESTDIR="${PORTS_ROOT}" ninja -C "${BUILD}" install
echo "[mesa] ${VER} softpipe EGL installed in ${PREFIX}"
