#ifndef _CTYPE_H
#define _CTYPE_H

#ifdef __cplusplus
extern "C" {
#endif

/* Character classes of the "C" locale (ASCII). Each test is a function in
 * libc; C programs get inline versions through macros, which #undef or
 * (isdigit) bypasses. */

int isalnum(int c);
int isalpha(int c);
int isblank(int c);
int iscntrl(int c);
int isdigit(int c);
int isgraph(int c);
int islower(int c);
int isprint(int c);
int ispunct(int c);
int isspace(int c);
int isupper(int c);
int isxdigit(int c);
int tolower(int c);
int toupper(int c);
int isascii(int c);   /* XSI: c is a 7-bit ASCII value */
int toascii(int c);   /* XSI: c reduced to one */

static inline int __ctype_isspace(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
static inline int __ctype_isdigit(int c) { return c >= '0' && c <= '9'; }
static inline int __ctype_isupper(int c) { return c >= 'A' && c <= 'Z'; }
static inline int __ctype_islower(int c) { return c >= 'a' && c <= 'z'; }
static inline int __ctype_isalpha(int c) { return __ctype_isupper(c) || __ctype_islower(c); }
static inline int __ctype_isalnum(int c) { return __ctype_isalpha(c) || __ctype_isdigit(c); }
static inline int __ctype_isblank(int c) { return c == ' ' || c == '\t'; }
static inline int __ctype_iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
static inline int __ctype_isgraph(int c) { return c >= 33 && c <= 126; }
static inline int __ctype_isprint(int c) { return c >= 32 && c <= 126; }
static inline int __ctype_ispunct(int c) { return __ctype_isgraph(c) && !__ctype_isalnum(c); }
static inline int __ctype_isxdigit(int c) {
    return __ctype_isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
static inline int __ctype_toupper(int c) { return __ctype_islower(c) ? c - ('a' - 'A') : c; }
static inline int __ctype_tolower(int c) { return __ctype_isupper(c) ? c + ('a' - 'A') : c; }

#ifndef __cplusplus
#define isalnum(c)  __ctype_isalnum(c)
#define isalpha(c)  __ctype_isalpha(c)
#define isblank(c)  __ctype_isblank(c)
#define iscntrl(c)  __ctype_iscntrl(c)
#define isdigit(c)  __ctype_isdigit(c)
#define isgraph(c)  __ctype_isgraph(c)
#define islower(c)  __ctype_islower(c)
#define isprint(c)  __ctype_isprint(c)
#define ispunct(c)  __ctype_ispunct(c)
#define isspace(c)  __ctype_isspace(c)
#define isupper(c)  __ctype_isupper(c)
#define isxdigit(c) __ctype_isxdigit(c)
#define tolower(c)  __ctype_tolower(c)
#define toupper(c)  __ctype_toupper(c)
#define isascii(c)  (((c) & ~0x7f) == 0)
#define toascii(c)  ((c) & 0x7f)
#endif

#ifdef __cplusplus
}
#endif

#endif
