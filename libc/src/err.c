/* <err.h> and the program name (getprogname, program_invocation_name). */
#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char* program_invocation_name = "";
char* program_invocation_short_name = "";

/* Called by crt0 with argv[0]. */
void __cykos_set_progname(char* name) {
    if (!name) return;
    program_invocation_name = name;
    char* slash = strrchr(name, '/');
    program_invocation_short_name = slash ? slash + 1 : name;
}

const char* getprogname(void) {
    return program_invocation_short_name;
}

void setprogname(const char* name) {
    __cykos_set_progname((char*)name);
}

static void report(int with_errno, int saved, const char* format, va_list args) {
    fprintf(stderr, "%s: ", getprogname());
    if (format) {
        vfprintf(stderr, format, args);
        if (with_errno) fputs(": ", stderr);
    }
    if (with_errno) fputs(strerror(saved), stderr);
    fputc('\n', stderr);
}

void vwarn(const char* format, va_list args) { report(1, errno, format, args); }
void vwarnx(const char* format, va_list args) { report(0, 0, format, args); }
void verr(int status, const char* format, va_list args) { report(1, errno, format, args); exit(status); }
void verrx(int status, const char* format, va_list args) { report(0, 0, format, args); exit(status); }

void warn(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vwarn(format, args);
    va_end(args);
}

void warnx(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vwarnx(format, args);
    va_end(args);
}

void err(int status, const char* format, ...) {
    va_list args;
    va_start(args, format);
    verr(status, format, args);
}

void errx(int status, const char* format, ...) {
    va_list args;
    va_start(args, format);
    verrx(status, format, args);
}
