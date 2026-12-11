#ifndef _CYKOS_LOCALE_IMPL_H
#define _CYKOS_LOCALE_IMPL_H

/* Nonzero when the global locale's LC_CTYPE uses UTF-8 (any locale but
 * "C"/"POSIX"). In the "C" locale each byte is one character whose code is
 * the byte's value. */
extern int __cykos_ctype_utf8;

/* The same for the calling thread's locale: the one uselocale() set, or
 * the global one. */
int __cykos_ctype_is_utf8(void);
/* The same for a locale object (LC_GLOBAL_LOCALE: the global locale). */
struct __cykos_locale;
int __cykos_locale_is_utf8(struct __cykos_locale* locale);

#endif
