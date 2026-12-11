#ifndef _STRINGS_H
#define _STRINGS_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

int strcasecmp(const char *left, const char *right);
int strncasecmp(const char *left, const char *right, size_t count);
int bcmp(const void *left, const void *right, size_t count);
void bcopy(const void *src, void *dest, size_t count);
void bzero(void *s, size_t count);
char *index(const char *s, int c);
char *rindex(const char *s, int c);
/* The position (from 1) of the lowest set bit, or 0 if none is. */
int ffs(int i);
int ffsl(long i);
int ffsll(long long i);
/* POSIX: with a locale_t (<locale.h>); every locale compares as C does. */
struct __cykos_locale;
int strcasecmp_l(const char *left, const char *right, struct __cykos_locale *locale);
int strncasecmp_l(const char *left, const char *right, size_t count, struct __cykos_locale *locale);

#ifdef __cplusplus
}
#endif

#endif
