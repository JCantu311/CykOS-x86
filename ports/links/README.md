# Links for CykOS

[Links 2.30](http://links.twibright.com/), a web browser by Mikulas Patocka
and others, GPL-2. Source: `third_party/links-2.30`, from
`links-2.30.tar.bz2` (sha256
`c4631c6b5a11527cdc3cb7872fc23b7f2b25c2b021d596be410dadb40315f166`), with
`cykos.patch` applied.

Built by `make` as `bin/LINKS.BIN` (installed as `/USR/BIN/LINKS.BIN`). It is
a high-address static program, like the native GCC, linked with wolfSSL and
the image and compression libraries listed below.

    links [URL]                  text mode, in the CykShell terminal
    links -g [URL]               graphics mode (1024x768 by default)
    links -g -mode 800x600 [URL] graphics mode at another size

## Files

- `config.h` - hand-written configuration. Each `HAVE_` entry was checked
  against `libc/include` and the symbols in `bin/libc.a`; configure is not
  used.
- `cykos_gr.c` - the `cykos` graphics driver (see below).
- `cykos.patch` - the only changes to the Links sources (apply with
  `patch -p1` inside `third_party/`):
  - `os_dep.h`, `os_dep.c`: DNS lookups and helper "threads" run
    synchronously (as in the DOS port), there is no fork-on-exit or SMB, and
    the shared configuration directory is `/ETC/`.
  - `https.c`: certificates are verified with a callback that accepts every
    result, so that wolfSSL completes the handshake and records the result
    and Links can ask the user about an invalid certificate (OpenSSL's
    behaviour).
  - `drivers.c`, `links.h`: register the `cykos` graphics driver; it uses
    Links' virtual devices. `links.h` also hides Links' `G` macro while the
    OpenSSL headers are included, because wolfSSL uses `G` as a parameter
    name.
- `links.cfg` - installed as `/ETC/links.cfg`: colours and Unicode frames
  for the CykShell terminal (`TERM=xterm`, `LANG=C.UTF-8`).

## HTTPS

TLS comes from wolfSSL (`ports/wolfssl`) through its OpenSSL compatibility
layer. Certificates are checked against `/ETC/SSL/CA-CERTIFICATES.CRT`
(`SSL_CERT_FILE`); an invalid certificate brings up Links' "Invalid
certificate" dialog.

## Compressed transfers

Links accepts and decodes the `gzip`, `deflate`, `br`, `zstd`, `bzip2`,
`lzma` and `lzma2` content encodings (and compressed files such as `.gz` and
`.xz`), using libraries built from unmodified upstream
sources by the `PORT_LIB_RULE` template in the Makefile:

| Library      | Directory                      | License            |
|--------------|--------------------------------|--------------------|
| zlib 1.4     | `third_party/zlib-1.4`         | zlib               |
| Brotli 1.2.1 | `third_party/brotli-1.2.1`     | MIT                |
| Zstandard 1.6.0 | `third_party/zstd-1.6.0`    | BSD-3-Clause (dual-licensed with GPL-2.0) |
| bzip2 1.0.8  | `third_party/bzip2-1.0.8`      | bzip2 (BSD-style)  |
| XZ Utils 5.8.4 (liblzma) | `third_party/xz-5.8.4` | 0BSD           |

Only the decoders are built. Each directory has a `README.CykOS` with the
download URL, checksum and license.

## Graphics mode

`links -g` uses `cykos_gr.c`, which draws into a 32-bit back buffer and
copies the changed area to the screen with `SYS_GFX_BITMAP`. It needs:

- a Bochs VBE ("DISPI") display: QEMU's default `-vga std`, `-device
  bochs-display`, or VirtualBox's VGA. The display driver offers 640x480,
  800x600, 1024x768, 1280x720 and 1280x1024 at 32 bits per pixel; Links
  picks the largest that fits the requested `-mode`;
- the `cykmouse` driver for the pointer (a PS/2 mouse, wheel supported).
  Without a mouse, Links is still usable from the keyboard.

Images are decoded by:

| Library             | Directory                      | License                 |
|---------------------|--------------------------------|-------------------------|
| libpng 1.6.59       | `third_party/libpng-1.6.59`    | libpng-2.0              |
| libjpeg-turbo 3.2.1 | `third_party/libjpeg-turbo-3.2.1` | IJG + BSD-3-Clause   |
| libwebp 1.6.0       | `third_party/libwebp-1.6.0`    | BSD-3-Clause            |

GIF and XBM are decoded by Links itself. SVG is not supported; pages show a
placeholder. The built-in fonts cover Latin, Greek and Cyrillic; other
scripts (CJK and so on) are drawn as placeholder glyphs.


## Mouse in text mode

The CykShell terminal implements xterm mouse reporting (modes 1000, 1002,
1003 and the SGR 1006 encoding), so in text mode Links can be clicked,
dragged and scrolled with the wheel. The pointer is shown as an inverted
character cell while a program has reporting enabled. `termtest mouse`
(`/USR/BIN/TESTS/TERMTEST.BIN`) prints the raw reports.

## Not supported

- JavaScript (Links has none).
- SVG images, and fonts beyond Links' built-in set.
