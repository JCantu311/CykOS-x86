/* GNU error(), used by gnulib's xalloc-die module. Implemented for the wget
 * port in ports/wget/cykos_compat.c: messages are prefixed with wget's
 * program name. */
#ifndef CYKOS_WGET_ERROR_H
#define CYKOS_WGET_ERROR_H

void error(int status, int errnum, const char* format, ...)
    __attribute__((format(printf, 3, 4)));

#endif /* CYKOS_WGET_ERROR_H */
