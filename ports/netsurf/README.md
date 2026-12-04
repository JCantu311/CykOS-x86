# NetSurf for CykOS

[NetSurf 3.11](https://www.netsurf-browser.org/), a web browser with its own
HTML/CSS layout engine and JavaScript (Duktape), GPL-2.0 (the libraries are
MIT). Source: `third_party/netsurf-all-3.11`, the unmodified
`netsurf-all-3.11.tar.gz` with every NetSurf library (sha256
`4dea880ff3c2f698bfd62c982b259340f9abcd7f67e6c8eb2b32c61f71644b7b`; NetSurf
publishes no checksums or signatures for it).

Built by the main Makefile as `bin/NETSURF.BIN` (installed as
`/USR/BIN/NETSURF.BIN`, the desktop's "Web Browser"). It runs in a window of
the CykOS desktop:

    netsurf [URL]                  open URL (default: the home page in Choices)
    netsurf -w 1000 -h 700 [URL]   another window size

Links stays the browser for the terminal (`links URL`).

## Build

`build.sh` runs NetSurf's own build system (the `netsurf-all` makefile with
`TARGET=framebuffer HOST=i686-cykos`), because NetSurf generates much of its
source at build time (perl and gperf tables in the libraries, JavaScript
bindings from WebIDL with nsgenbind, fonts and icons converted to C):

1. It copies the sources to `bin/netsurf/src` and applies `cykos.patch` there;
   the copy is made again when the patch changes, and otherwise the upstream
   makefiles rebuild only what changed. `surface_cykos.c` and
   `Makefile.config` are copied in when they differ.
2. `i686-cykos-gcc` and `-ar` (in `bin/netsurf/tools`) wrap
   `toolchain/i686-cykos-gcc`. Empty `libm.a` and `libiconv.a` answer `-lm`
   and `-liconv`, which are part of the CykOS libc.
3. pkg-config sees only the generated files in `bin/netsurf/pkgconfig`, for
   the libraries the main Makefile builds: curl (HTTP and HTTPS through
   wolfSSL), libpng, libjpeg, libwebp, zlib, Expat, and libcykwin.
4. gperf is built for the build machine from `third_party/gperf-3.3` when it
   is not installed (libhubbub needs it).

The output of a build from the main Makefile is in `bin/netsurf-build.log`.
The resources (`Messages`, stylesheets, `Choices`) are collected in
`bin/netsurf/res` and installed in `/usr/share/netsurf`.

## Files

- `surface_cykos.c` - the libnsfb surface `cykos`. NetSurf draws into a 32-bit
  back buffer; the changed area is copied into a libcykwin window and shown
  when NetSurf next waits for input. Keys are translated from Linux key codes
  to libnsfb's; the window server draws the pointer, in the shape the
  frontend names through the surface parameter `pointer=NAME`.
- `cykos.patch` - the changes to the NetSurf sources:
  - libnsfb: the `cykos` surface type, built when the `cykwin` pkg-config
    package exists.
  - framebuffer frontend: links libcykwin after libnsfb; `framebuffer_set_cursor`
    names the pointer shape for the surface.
  - `utils/config.h`: on CykOS there is no `<regex.h>` (NetSurf's stand-in is
    used), no `dirfd`/`fstatat`/`unlinkat`, and `strchrnul` exists.
- `Makefile.config` - build options: the `cykos` surface, the internal bitmap
  font, Duktape JavaScript, no OpenSSL-specific code (certificate details),
  resources in `/usr/share/netsurf`.
- `Choices` - default options: home page, window size, JavaScript on, the CA
  bundle `/ETC/SSL/CA-CERTIFICATES.CRT`.

## Limits

- Text is drawn with NetSurf's built-in bitmap font (no FreeType yet).
- Typing uses a US keyboard layout (the frontend maps keys to characters).
- JavaScript is Duktape's ES5 with NetSurf's partial DOM.
