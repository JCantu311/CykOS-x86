# Ports

Older ports (zlib, libpng, curl, NetSurf and others) are built by rules in
the top-level Makefile. Newer ports, which need the GCC 16 cross toolchain
(`make cross-toolchain`), use `ports/lib.sh`:

- **Sources:** downloaded once into `~/.cache/cykos-ports/dl` and checked
  against the sha256 in each `build.sh`. Each port is built in
  `~/.cache/cykos-ports/build`.
- **Install prefix:** `toolchain/ports-root/usr`, laid out like the CykOS
  `/usr`. Later ports find earlier ones there through `pkg-config` (which
  sees only this prefix) or CMake with `toolchain/cykos.cmake`.
- **Into the image:** makeext2.py copies the CykOS executables in
  `toolchain/ports-root/usr/bin` to `/usr/bin`.

`ports/build-all.sh` builds all of them in dependency order; logs go to
`~/.cache/cykos-ports/logs`. `ports/build-all.sh PORT...` builds only the
ports named.

The ports, in build order:

| Port | Provides |
|---|---|
| libc | `libc.so` for ports whose shared objects import libc symbols |
| zlib 1.3.1 | libz.a |
| libffi 3.4.7 | libffi.a |
| PCRE2 10.45 | libpcre2-8.a |
| Expat 2.7.1 | libexpat.a |
| libpng 1.6.59 | libpng16.a |
| libjpeg-turbo 3.1.0 | libjpeg.a |
| libwebp 1.5.0 | libwebp, libwebpdemux, libwebpmux, libsharpyuv |
| FreeType 2.13.3 | libfreetype.a |
| libxml2 2.13.6 | libxml2.a |
| libxslt 1.1.42 | libxslt.a, libexslt.a |
| SQLite 3.49.1 | libsqlite3.a |
| GLib 2.84.0 | libglib, libgobject, libgio, libgmodule, libgthread |
| ICU 79.1 | libicuuc, libicui18n, libicuio, libicudata |
| HarfBuzz 10.4.0 | libharfbuzz.a, libharfbuzz-icu.a |
| fontconfig 2.16.0 | libfontconfig.a |
| libpsl 0.21.5 | libpsl.a |
| nghttp2 1.65.0 | libnghttp2.a |
| OpenSSL 3.4.1 | libssl.a, libcrypto.a |
| libsoup 3.6.5 | libsoup-3.0.a |
| glib-networking 2.80.1 | OpenSSL GIO module (`.so` and `.a`) |
| Mesa 24.3.4 | softpipe `libEGL.so.1`, `libGLESv2.so.2` (surfaceless EGL, GLES 2); checked by `EGLTEST.BIN` |
| libepoxy 1.5.10 | libepoxy.a (EGL and GLES dispatch over Mesa) |
| libxkbcommon 1.7.0 | libxkbcommon.a (no X11 or Wayland parts) |
| libwpe 1.16.2 | libwpe-1.0.a, with the xkbcommon input helpers |
| libcykwin | libcykgfx.a and libcykwin.a from this repository, cross-built for ports that open cykws windows |
| libgpg-error 1.51 | libgpg-error.a |
| libgcrypt 1.11.0 | libgcrypt.a (generic C, no assembly) |
| libtasn1 4.20.0 | libtasn1.a |
| shared-mime-info 2.4 | the MIME database in `/usr/share/mime`, compiled by the build machine's `update-mime-database` |
| WPE WebKit 2.54.4 | `ports/wpewebkit/build.sh jsc`: JavaScriptCore and `jsc`; `build.sh webkit`: WebKit with the CykOS WPE platform as one shared library (`libWPEWebKit-2.0.so.1`), its web and network processes, and `cykbrowse`; `build.sh shared` relinks only the library and programs |
| X11 libraries | `ports/x11-libs`: xorgproto, libXau, libXdmcp, libxcb, xtrans, libX11, libXext, libXfixes, libXrender, libXi, libXtst, libXcursor, libXrandr, libXinerama, libXft, libfontenc, libXfont2, pixman 0.46, libxkbfile, libICE, libSM, libXt, libXmu, libXpm, libXaw (all static) |
| X.Org server 21.1.26 | `ports/xorg-server`: `Xcykws`, an X server whose screen is a cykws window (`hw-cykws/cykws.c`), and `Xvfb` |
| X11 programs | `ports/x11-apps`: xkbcomp and the XKB data (xkeyboard-config 2.48, in `/usr/share/X11/xkb`), twm, xeyes, xclock, xlogo, xdpyinfo, xsetroot, xev; checked by `tests/qemu/test_x11.py` |
| FFmpeg 9.1 | `ports/ffmpeg`: static libavcodec, libavformat, libavutil, libavfilter, libswscale, libswresample; the `ffmpeg` and `ffprobe` tools; `cykplay`, a player window on cykws with sound through the kernel's PCM stream (`build.sh player` rebuilds only the player). x86 assembly up to SSE4.2 (no AVX); network input over HTTP and HTTPS through OpenSSL (as upstream, certificates are checked only when asked: `-tls_verify 1 -ca_file /etc/ssl/ca-certificates.crt`); checked by `tests/qemu/test_ffmpeg.py` |

Git (`ports/git/build.sh`) and NetSurf (`ports/netsurf/build.sh`) have
their own scripts.

A new port script starts with `source "$(dirname "$0")/../lib.sh"`, then
calls `fetch URL SHA256` and `unpack ARCHIVE NAME [PATCHES...]`. For
autoconf packages it uses `--host=i686-cykos --prefix=/usr` and
`make DESTDIR="${PORTS_ROOT}" install`. `update_config_sub DIR` replaces
an old config.sub with one that knows CykOS. A new port also goes into the
order in `ports/build-all.sh`.
