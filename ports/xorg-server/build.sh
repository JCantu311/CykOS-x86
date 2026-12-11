#!/usr/bin/env bash
# The X.Org X server 21.1 for CykOS, as Xcykws: an X server whose screen is
# a cykws window (hw-cykws/cykws.c, copied into the source tree as
# hw/cykws). Needs ports/x11-libs and ports/libcykwin; at run time it
# compiles its keymap with xkbcomp and the XKB data from
# ports/x11-apps (/usr/bin/xkbcomp, /usr/share/X11/xkb).
source "$(dirname "$0")/../lib.sh"
export PKG_CONFIG="pkg-config --static"

VER=21.1.26
PORT_DIR="$(cd "$(dirname "$0")" && pwd)"
ARCHIVE="$(fetch "https://www.x.org/archive/individual/xserver/xorg-server-${VER}.tar.xz" \
    c8609f9cdafde14de7ec7cb406dac9507add1d536df8d3c3e3d3d9c1cd864066)"
shopt -s nullglob
PATCHES=("${PORT_DIR}"/patches/*.patch)
shopt -u nullglob
SRC="$(unpack "${ARCHIVE}" "xorg-server-${VER}" "${PATCHES[@]}")"

# The cykws DDX: copied in on every build, so edits here are picked up.
mkdir -p "${SRC}/hw/cykws"
cp "${PORT_DIR}"/hw-cykws/* "${SRC}/hw/cykws/"
grep -q "subdir('cykws')" "${SRC}/hw/meson.build" || printf "\nsubdir('cykws')\n" >> "${SRC}/hw/meson.build"

BUILD="${BUILD_ROOT}/xorg-server-${VER}-cykos"
if [[ ! -f "${BUILD}/build.ninja" ]]; then
    meson setup "${BUILD}" "${SRC}" --cross-file "${MESON_CROSS}" --prefix=/usr --sysconfdir=/etc \
        --localstatedir=/var --buildtype=release -Ddefault_library=static \
        -Dxorg=false -Dxephyr=false -Dxnest=false -Dxvfb=true -Dxwin=false -Dxquartz=false \
        -Dglamor=false -Dglx=false -Ddri1=false -Ddri2=false -Ddri3=false -Ddrm=false \
        -Dudev=false -Dudev_kms=false -Dhal=false -Dsystemd_logind=false -Dpciaccess=false \
        -Dint10=false -Dvgahw=false -Dagp=false -Ddga=false -Dlinux_apm=false -Dlinux_acpi=false \
        -Dxdmcp=false -Dxdm-auth-1=false -Dsecure-rpc=false -Dipv6=false -Dlisten_tcp=false \
        -Dlisten_unix=true -Dlisten_local=true -Dinput_thread=false -Dxselinux=false \
        -Dxv=false -Dxvmc=false -Dmitshm=false -Dxf86-input-inputtest=false -Dsha1=libgcrypt \
        -Dxkb_dir=/usr/share/X11/xkb -Dxkb_bin_dir=/usr/bin -Dxkb_output_dir=/tmp \
        -Ddefault_font_path=built-ins -Dlog_dir=/var/log -Ddocs=false -Ddevel-docs=false \
        -Ddocs-pdf=false -Dlibunwind=false -Ddtrace=false
fi
ninja -C "${BUILD}" -j"${JOBS}" hw/cykws/Xcykws hw/vfb/Xvfb
install -m 755 "${BUILD}/hw/cykws/Xcykws" "${PREFIX}/bin/Xcykws"
install -m 755 "${BUILD}/hw/vfb/Xvfb" "${PREFIX}/bin/Xvfb"
"${STRIP}" "${PREFIX}/bin/Xcykws" "${PREFIX}/bin/Xvfb"
echo "[xorg-server] Xcykws and Xvfb ${VER} installed in ${PREFIX}/bin"
