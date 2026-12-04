/* Small pieces of gnulib's environment that the C library does not provide
 * and that are specific to GNU programs. */
#include <config.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "error.h"

extern const char* exec_name;   /* wget's program name (main.c) */

/* GNU error(): "PROGRAM: MESSAGE[: strerror(ERRNUM)]", then exit(STATUS) if
 * STATUS is nonzero. */
void error(int status, int errnum, const char* format, ...) {
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s: ", exec_name ? exec_name : "wget");
    va_start(ap, format);
    vfprintf(stderr, format, ap);
    va_end(ap);
    if (errnum) fprintf(stderr, ": %s", strerror(errnum));
    fputc('\n', stderr);
    if (status) exit(status);
}
