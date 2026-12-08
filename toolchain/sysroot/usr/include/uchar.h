#ifndef _UCHAR_H
#define _UCHAR_H

#ifdef __cplusplus
extern "C" {
#endif

/* Unicode utilities (C11 7.28). char32_t is a code point, char16_t a UTF-16
 * code unit; the multibyte encoding follows LC_CTYPE (see setlocale). */

#include <stddef.h>
#include <wchar.h>

#ifndef __cplusplus
/* char16_t and char32_t are keywords in C++. */
typedef unsigned short char16_t;
typedef unsigned int char32_t;
#endif

size_t mbrtoc16(char16_t* pc16, const char* s, size_t n, mbstate_t* ps);
size_t c16rtomb(char* s, char16_t c16, mbstate_t* ps);
size_t mbrtoc32(char32_t* pc32, const char* s, size_t n, mbstate_t* ps);
size_t c32rtomb(char* s, char32_t c32, mbstate_t* ps);

#ifdef __cplusplus
}
#endif

#endif /* _UCHAR_H */
