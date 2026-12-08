#ifndef _WCHAR_H
#define _WCHAR_H

/* Wide characters (C11 7.29). wchar_t is a Unicode code point; the
 * multibyte encoding is UTF-8, or one byte per character in the "C"
 * locale (see setlocale). */

#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int wint_t;

typedef struct {
    unsigned int count;
    unsigned int value;
} mbstate_t;

#ifndef WEOF
#define WEOF ((wint_t)-1)
#endif
#ifndef WCHAR_MIN
#define WCHAR_MIN __WCHAR_MIN__
#define WCHAR_MAX __WCHAR_MAX__
#endif

struct tm;

/* Conversion */
int    mbsinit(const mbstate_t* ps);
size_t mbrtowc(wchar_t* pwc, const char* s, size_t n, mbstate_t* ps);
size_t wcrtomb(char* s, wchar_t wc, mbstate_t* ps);
size_t mbrlen(const char* s, size_t n, mbstate_t* ps);
size_t mbsrtowcs(wchar_t* dst, const char** src, size_t len, mbstate_t* ps);
size_t wcsrtombs(char* dst, const wchar_t** src, size_t len, mbstate_t* ps);
size_t mbsnrtowcs(wchar_t* dst, const char** src, size_t nms, size_t len, mbstate_t* ps);
size_t wcsnrtombs(char* dst, const wchar_t** src, size_t nwc, size_t len, mbstate_t* ps);
wint_t btowc(int c);
int    wctob(wint_t wc);

/* Strings */
size_t   wcslen(const wchar_t* s);
size_t   wcsnlen(const wchar_t* s, size_t max);
int      wcscmp(const wchar_t* s1, const wchar_t* s2);
int      wcsncmp(const wchar_t* s1, const wchar_t* s2, size_t n);
int      wcscoll(const wchar_t* s1, const wchar_t* s2);
size_t   wcsxfrm(wchar_t* dst, const wchar_t* src, size_t n);
wchar_t* wcscpy(wchar_t* dst, const wchar_t* src);
wchar_t* wcsncpy(wchar_t* dst, const wchar_t* src, size_t n);
wchar_t* wcscat(wchar_t* dst, const wchar_t* src);
wchar_t* wcsncat(wchar_t* dst, const wchar_t* src, size_t n);
wchar_t* wcsdup(const wchar_t* s);
wchar_t* wcschr(const wchar_t* s, wchar_t c);
wchar_t* wcsrchr(const wchar_t* s, wchar_t c);
size_t   wcsspn(const wchar_t* s, const wchar_t* accept);
size_t   wcscspn(const wchar_t* s, const wchar_t* reject);
wchar_t* wcspbrk(const wchar_t* s, const wchar_t* accept);
wchar_t* wcsstr(const wchar_t* haystack, const wchar_t* needle);
wchar_t* wcstok(wchar_t* s, const wchar_t* delim, wchar_t** saveptr);
wchar_t* wmemcpy(wchar_t* dest, const wchar_t* src, size_t n);
wchar_t* wmemmove(wchar_t* dest, const wchar_t* src, size_t n);
wchar_t* wmemset(wchar_t* s, wchar_t c, size_t n);
wchar_t* wmemchr(const wchar_t* s, wchar_t c, size_t n);
int      wmemcmp(const wchar_t* s1, const wchar_t* s2, size_t n);
int      wcwidth(wchar_t c);
int      wcswidth(const wchar_t* s, size_t n);

/* Numbers */
long               wcstol(const wchar_t* s, wchar_t** end, int base);
unsigned long      wcstoul(const wchar_t* s, wchar_t** end, int base);
long long          wcstoll(const wchar_t* s, wchar_t** end, int base);
unsigned long long wcstoull(const wchar_t* s, wchar_t** end, int base);
float              wcstof(const wchar_t* s, wchar_t** end);
double             wcstod(const wchar_t* s, wchar_t** end);
long double        wcstold(const wchar_t* s, wchar_t** end);

/* Formatted text */
int swprintf(wchar_t* ws, size_t n, const wchar_t* format, ...);
int vswprintf(wchar_t* ws, size_t n, const wchar_t* format, va_list ap);
int fwprintf(FILE* stream, const wchar_t* format, ...);
int vfwprintf(FILE* stream, const wchar_t* format, va_list ap);
int wprintf(const wchar_t* format, ...);
int vwprintf(const wchar_t* format, va_list ap);
int swscanf(const wchar_t* ws, const wchar_t* format, ...);
int vswscanf(const wchar_t* ws, const wchar_t* format, va_list ap);
int fwscanf(FILE* stream, const wchar_t* format, ...);
int vfwscanf(FILE* stream, const wchar_t* format, va_list ap);
int wscanf(const wchar_t* format, ...);
int vwscanf(const wchar_t* format, va_list ap);
size_t wcsftime(wchar_t* ws, size_t n, const wchar_t* format, const struct tm* tm);

/* Streams */
wint_t   fgetwc(FILE* stream);
wint_t   getwc(FILE* stream);
wint_t   getwchar(void);
wint_t   fputwc(wchar_t wc, FILE* stream);
wint_t   putwc(wchar_t wc, FILE* stream);
wint_t   putwchar(wchar_t wc);
wint_t   ungetwc(wint_t wc, FILE* stream);
wchar_t* fgetws(wchar_t* ws, int n, FILE* stream);
int      fputws(const wchar_t* ws, FILE* stream);
int      fwide(FILE* stream, int mode);

#ifdef __cplusplus
}
#endif

#endif
