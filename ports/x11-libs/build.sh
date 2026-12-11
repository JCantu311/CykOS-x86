#!/usr/bin/env bash
# The X Window System client libraries for CykOS, static: the protocol
# headers (xorgproto), libXau, XCB (libxcb, from xcb-proto's XML), xtrans,
# libX11, the extension libraries (Xext, Xfixes, Xrender, Xi, Xtst,
# Xcursor, Xrandr, Xinerama, Xft), the standard bitmaps (xbitmaps), the
# toolkit libraries (ICE, SM, Xt, Xmu, Xpm, Xaw), and what the X server
# needs besides (libfontenc, libXfont2, pixman, libxkbfile, libXdmcp).
#
#   ports/x11-libs/build.sh            build all of them, in order
#   ports/x11-libs/build.sh NAME...    build only these (names as below)
#
# X clients connect through the Unix socket /tmp/.X11-unix/X<display>; TCP
# works too, but IPv6 is left out.
source "$(dirname "$0")/../lib.sh"

XORG=https://www.x.org/archive/individual

# name version directory sha256
PACKAGES=(
    "xorgproto 2026.1 proto f9bfe4a9ed8c8ab9d2a3b0d49797f046052dadd06b7a8b45dbffaffb137e8290"
    "libXau 1.0.12 lib 74d0e4dfa3d39ad8939e99bda37f5967aba528211076828464d2777d477fc0fb"
    "libXdmcp 1.1.5 lib d8a5222828c3adab70adf69a5583f1d32eb5ece04304f7f8392b6a353aa2228c"
    "pthread-stubs - - -"
    "xcb-proto 1.17.0 xcb 2c1bacd2110f4799f74de6ebb714b94cf6f80fb112316b1219480fd22562148c"
    "libxcb 1.17.0 xcb 599ebf9996710fea71622e6e184f3a8ad5b43d0e5fa8c4e407123c88a59a6d55"
    "xtrans 1.6.0 lib faafea166bf2451a173d9d593352940ec6404145c5d1da5c213423ce4d359e92"
    "libX11 1.8.14 lib bbc78c46217174655c2b32b138ad119f3ac15f50808b4d0b3a2677a4b1afc950"
    "libXext 1.3.7 lib 6c643c7035cdacf67afd68f25d01b90ef889d546c9fcd7c0adf7c2cf91e3a32d"
    "libXfixes 6.0.2 lib 39f115d72d9c5f8111e4684164d3d68cc1fd21f9b27ff2401b08fddfc0f409ba"
    "libXrender 0.9.13 lib 3fe88c609df6782e1e7af2e4de36b2563d70cd70ff7dcb1cda561ad64912bb64"
    "libXi 1.8.4 lib ddd6057b89a91903bc2f884d55c8467440906945e482c36547260dff28661afc"
    "libXtst 1.2.6 lib f94f0b37c07d80d877f3eda2c2405cc7e62aa9842f6310354aa349e3d66a4fe5"
    "libXcursor 1.2.3 lib fde9402dd4cfe79da71e2d96bb980afc5e6ff4f8a7d74c159e1966afb2b2c2c0"
    "xbitmaps 1.1.4 data 895722f136e21e728c52f2d99fd2dae95018b9ddad1bac1f29d61bcd6593721d"
    "libXrandr 1.5.5 lib 72b922c2e765434e9e9f0960148070bd4504b288263e2868a4ccce1b7cf2767a"
    "libXinerama 1.1.6 lib d00fc1599c303dc5cbc122b8068bdc7405d6fcb19060f4597fc51bd3a8be51d7"
    "libXft 2.3.9 lib 60a25b78945ed6932635b3bb1899a517d31df7456e69867ffba27f89ff3976f5"
    "libfontenc 1.1.10 lib daa186a49e3cc2b6fc585ca09971351e6f010f618abc6a164eda82e42e4aa4d6"
    "libXfont2 2.0.10 lib cef1f4ad9cd69f439bb1ac484bdc8f9d7f8e70215b92d8ca86b96e31513e5f9c"
    "pixman 0.46.4 lib a098c33924754ad43f981b740f6d576c70f9ed1006e12221b1845431ebce1239"
    "libxkbfile 1.2.0 lib 7f71884e5faf56fb0e823f3848599cf9b5a9afce51c90982baeb64f635233ebf"
    "libICE 1.1.2 lib 974e4ed414225eb3c716985df9709f4da8d22a67a2890066bc6dfc89ad298625"
    "libSM 1.2.6 lib be7c0abdb15cbfd29ac62573c1c82e877f9d4047ad15321e7ea97d1e43d835be"
    "libXt 1.3.1 lib e0a774b33324f4d4c05b199ea45050f87206586d81655f8bef4dba434d931288"
    "libXmu 1.3.1 lib 81a99e94c4501e81c427cbaa4a11748b584933e94b7a156830c3621256857bc4"
    "libXpm 3.5.20 lib c064ead03e4dde78afdeb121fe0b644d25c550444cf903fbdc537f1a78f3ef74"
    "libXaw 1.0.16 lib 731d572b54c708f81e197a6afa8016918e2e06dfd3025e066ca642a5b8c39c8f"
)

# Everything is linked statically, so programs built here (and configure's
# test links) need the libraries' private dependencies too.
export PKG_CONFIG="pkg-config --static"

# Answers configure cannot find out by running programs when cross-compiling.
export xorg_cv_malloc0_returns_null=no
export ac_cv_func_malloc_0_nonnull=yes ac_cv_func_realloc_0_nonnull=yes

# autotools NAME SRC [configure options...]
autotools() {
    local name="$1" src="$2"
    shift 2
    update_config_sub "${src}"
    local build="${BUILD_ROOT}/${name}-cykos"
    rm -rf "${build:?}"
    mkdir -p "${build}"
    (
        cd "${build}"
        CFLAGS="${CFLAGS_X:--O2}" "${src}/configure" --build="${BUILD_TRIPLE}" --host="${TARGET}" --prefix=/usr \
            --sysconfdir=/etc --localstatedir=/var --enable-static --disable-shared --disable-docs \
            --disable-specs --without-xmlto --without-fop --without-xsltproc "$@"
        make -j"${JOBS}"
        make DESTDIR="${PORTS_ROOT}" install
    )
    # libtool archives name /usr/lib paths of the build machine's view; the
    # static libraries and pkg-config files are all later builds need.
    find "${PREFIX}/lib" -maxdepth 1 -name '*.la' -delete
    # libXaw links libXaw.so to the shared library, even when there is none.
    find "${PREFIX}/lib" -maxdepth 1 -name '*.so*' -xtype l -delete
}

# meson_build NAME SRC [options...]
meson_build() {
    local name="$1" src="$2"
    shift 2
    local build="${BUILD_ROOT}/${name}-cykos"
    rm -rf "${build:?}"
    meson setup "${build}" "${src}" --cross-file "${MESON_CROSS}" --prefix=/usr --sysconfdir=/etc \
        --localstatedir=/var --buildtype=release -Ddefault_library=static "$@"
    ninja -C "${build}" -j"${JOBS}"
    DESTDIR="${PORTS_ROOT}" meson install -C "${build}" --no-rebuild
}

build_one() {
    local name="$1" ver="$2" dir="$3" sum="$4"
    local archive src
    if [[ "${name}" == pthread-stubs ]]; then
        # libxcb asks for it; the pthread functions are in CykOS's libc.
        printf 'prefix=/usr\nName: pthread stubs\nDescription: pthreads are in libc\nVersion: 0.5\nCflags:\nLibs:\n' \
            > "${PREFIX}/lib/pkgconfig/pthread-stubs.pc"
        return
    fi
    archive="$(fetch "${XORG}/${dir}/${name}-${ver}.tar.xz" "${sum}")"
    src="$(unpack "${archive}" "${name}-${ver}")"
    echo "[x11-libs] ${name} ${ver}"
    case "${name}" in
    xorgproto) meson_build "${name}" "${src}" -Dlegacy=false ;;
    pixman)
        # SSE2 is part of CykOS's minimum CPU; the other SIMD paths are not.
        meson_build "${name}" "${src}" -Dmmx=disabled -Dsse2=enabled -Dssse3=disabled -Dvmx=disabled \
            -Darm-simd=disabled -Dneon=disabled -Da64-neon=disabled -Dmips-dspr2=disabled -Drvv=disabled \
            -Dgnu-inline-asm=enabled -Dtls=enabled -Dopenmp=disabled -Dloongson-mmi=disabled \
            -Dgtk=disabled -Dlibpng=disabled -Dtests=disabled -Ddemos=disabled ;;
    libxkbfile) meson_build "${name}" "${src}" ;;
    xcb-proto)
        autotools "${name}" "${src}" ;;
    libxcb)
        # xcbgen (the Python code generator) runs on the build machine,
        # from the copy xcb-proto installed into the prefix.
        local pydir
        pydir="$(find "${PREFIX}/lib" -maxdepth 3 -type d -name site-packages | head -1)"
        XCBPROTO_XCBINCLUDEDIR="${PREFIX}/share/xcb" XCBPROTO_XCBPYTHONDIR="${pydir}" \
            autotools "${name}" "${src}" --disable-devel-docs --without-doxygen \
            --enable-xinput --enable-xkb ;;
    libX11)
        autotools "${name}" "${src}" --disable-ipv6 --enable-xthreads --disable-xf86bigfont \
            --with-keysymdefdir="${PREFIX}/include/X11" ;;
    xtrans) autotools "${name}" "${src}" ;;
    libXfont2)
        # Only the server's built-in fonts and PCF/BDF files from disk.
        autotools "${name}" "${src}" --disable-ipv6 --disable-fc --enable-builtins --enable-pcfformat \
            --enable-bdfformat --disable-snfformat --disable-devel-docs ;;
    libXt) autotools "${name}" "${src}" --disable-ipv6 --with-appdefaultdir=/usr/share/X11/app-defaults ;;
    libXpm) autotools "${name}" "${src}" --disable-open-zfile --disable-stat-zfile ;;
    libICE | libSM) autotools "${name}" "${src}" --disable-ipv6 --without-libuuid ;;
    *) autotools "${name}" "${src}" --disable-ipv6 ;;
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
echo "[x11-libs] installed in ${PREFIX}"
