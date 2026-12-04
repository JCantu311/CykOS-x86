# Expat for CykOS

[Expat 2.11.0](https://libexpat.github.io/), the XML parser library, MIT
licence. Source: `third_party/expat-2.11.0`, the unmodified
`expat-2.11.0.tar.xz` (sha256
`61e7614b602201c28a189dafee78f5bceaee192bbde46a930752ff09cf5542fa`, signed by
Sebastian Pipping).

Built by the main Makefile (`PORT_LIB_RULE`) as `bin/libexpat.a` from
`lib/xmlparse.c`, `xmltok.c`, `xmlrole.c`, `xcs.c` and the `getrandom()` /
`getentropy()` entropy sources. NetSurf's libdom parses XML documents and SVG
images with it.

`expat_config.h` is written by hand in place of the CMake/configure output; its
switches follow `expat_config.h.cmake` and were checked against `libc/include`
and `bin/libc.a`. There is no `/dev/urandom` fallback (CykOS has no such
device).
