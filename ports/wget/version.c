/* version.c: wget's Makefile generates this file; written out for CykOS. */
#include "version.h"
const char *version_string = "1.25.0";
const char *compilation_string = "gcc -m32 -O2 (CykOS build: WGET_CFLAGS in the Makefile)";
const char *link_string = "static: libwolfssl.a libz.a libc.a libgcc.a";
