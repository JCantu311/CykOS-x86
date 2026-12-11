#!/usr/bin/env bash
# X programs and data for CykOS: xkbcomp and the XKB keyboard descriptions
# (xkeyboard-config), which the X server needs to start, and a few classic
# clients: the twm window manager, xeyes, xclock, xlogo, xdpyinfo, xsetroot
# and xev. Needs ports/x11-libs.
#
#   ports/x11-apps/build.sh            build all of them
#   ports/x11-apps/build.sh NAME...    build only these
source "$(dirname "$0")/../lib.sh"
export PKG_CONFIG="pkg-config --static"
export xorg_cv_malloc0_returns_null=no

XORG=https://www.x.org/archive/individual

# name version directory sha256
PACKAGES=(
    "xkbcomp 1.5.0 app 2ac31f26600776db6d9cd79b3fcd272263faebac7eb85fb2f33c7141b8486060"
    "xkeyboard-config 2.48 data/xkeyboard-config b77041324f0109f77161ee43743fe04baa485866af8460d31e476ad3f7648fd5"
    "twm 1.0.13.1 app a52534755aa8b492c884e52fa988bac84ab4d54641954679b9aaf08e323df2c5"
    "xeyes 1.3.1 app 5608d76b7b1aac5ed7f22f1b6b5ad74ef98c8693220f32b4b87dccee4a956eaa"
    "xclock 1.2.1 app e326cac20f7ad2af5412b9c4b70b1c3d392e08cd3cc6246e0a77b7c3935a4851"
    "xlogo 1.0.7 app 8a3f67b20407a53286a7de1a04dbda12d272234d59ef35e68ecfaf7633d83624"
    "xdpyinfo 1.4.0 app dc1de6e6e091ed46c4837b0ae9811e8182f7be0d2af638cab3e530ff081a48b6"
    "xsetroot 1.1.4 app 1315a3f7e9abe06357363b93461e272601f67225ce0bc075c430cce35073362b"
    "xev 1.2.7 app 95167895924de58e34b1013b2b0c8476e90d0888c6c39e7ae9bc35e3a19dba04"
)

autotools() {
    local name="$1" src="$2"
    shift 2
    update_config_sub "${src}"
    local build="${BUILD_ROOT}/${name}-cykos"
    rm -rf "${build:?}"
    mkdir -p "${build}"
    (
        cd "${build}"
        CFLAGS="-O2" "${src}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
            --sysconfdir=/etc --localstatedir=/var --datadir=/usr/share \
            --with-appdefaultdir=/usr/share/X11/app-defaults "$@"
        make -j"${JOBS}"
        make DESTDIR="${PORTS_ROOT}" install
    )
}

build_one() {
    local name="$1" ver="$2" dir="$3" sum="$4"
    local archive src
    archive="$(fetch "${XORG}/${dir}/${name}-${ver}.tar.xz" "${sum}")"
    src="$(unpack "${archive}" "${name}-${ver}")"
    echo "[x11-apps] ${name} ${ver}"
    case "${name}" in
    xkeyboard-config)
        # Data only; xkbcomp reads it at /usr/share/X11/xkb.
        local build="${BUILD_ROOT}/${name}-cykos"
        rm -rf "${build:?}"
        meson setup "${build}" "${src}" --prefix=/usr --datadir=share -Dxorg-rules-symlinks=true \
            -Dcompat-rules=true -Dnls=false
        ninja -C "${build}"
        DESTDIR="${PORTS_ROOT}" meson install -C "${build}" --no-rebuild
        # It installs share/xkeyboard-config-2 with symbolic links into it;
        # the image holds plain files, so copy the data to where the X
        # server and xkbcomp look.
        rm -rf "${PREFIX:?}/share/X11/xkb"
        cp -rL "${PREFIX}/share/xkeyboard-config-2" "${PREFIX}/share/X11/xkb" ;;
    xclock) autotools "${name}" "${src}" --without-xft --without-xkb ;;
    *) autotools "${name}" "${src}" ;;
    esac
}

want=("$@")
for entry in "${PACKAGES[@]}"; do
    read -r name ver dir sum <<<"${entry}"
    if [[ ${#want[@]} -gt 0 ]]; then
        match=0
        for w in "${want[@]}"; do [[ "${w}" == "${name}" ]] && match=1; done
        [[ ${match} -eq 1 ]] || continue
    fi
    build_one "${name}" "${ver}" "${dir}" "${sum}"
done
echo "[x11-apps] installed in ${PREFIX}"
