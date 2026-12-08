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

| Port | Script | Provides |
|---|---|---|
| ICU 79.1 | `ports/icu/build.sh` | libicuuc, libicui18n, libicuio, libicudata |
| WPE WebKit 2.54.4 | `ports/wpewebkit/build.sh [jsc|webkit]` | JavaScriptCore, `jsc`, WebCore/WebKit (when dependencies are ready) |
| libpsl 0.21.5 | `ports/libpsl/build.sh` | libpsl.a (staged) |
| nghttp2 1.65.0 | `ports/nghttp2/build.sh` | libnghttp2.a (staged) |
| OpenSSL 3.4.1 | `ports/openssl/build.sh` | libssl.a, libcrypto.a (staged) |
| libsoup 3.6.5 | `ports/libsoup/build.sh` | libsoup-3.0.a (staged) |
| glib-networking 2.80.1 | `ports/glib-networking/build.sh` | OpenSSL GIO module (`.so` and `.a`, staged) |
| libwpe 1.16.2 | `ports/libwpe/build.sh` | libwpe.a (pending CykOS EGL) |

A new port script starts with `source "$(dirname "$0")/../lib.sh"`, then
calls `fetch URL SHA256` and `unpack ARCHIVE NAME [PATCHES...]`. For
autoconf packages it uses `--host=i686-cykos --prefix=/usr` and
`make DESTDIR="${PORTS_ROOT}" install`. `update_config_sub DIR` replaces
an old config.sub with one that knows CykOS.
