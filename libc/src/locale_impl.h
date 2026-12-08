#ifndef _CYKOS_LOCALE_IMPL_H
#define _CYKOS_LOCALE_IMPL_H

/* Nonzero when LC_CTYPE uses UTF-8 (any locale but "C"/"POSIX"). In the
 * "C" locale each byte is one character whose code is the byte's value. */
extern int __cykos_ctype_utf8;

#endif
