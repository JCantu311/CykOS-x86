#ifndef _UCHAR_H
#define _UCHAR_H

/* Unicode utilities (C11 7.28). With the library's single-byte character
 * set, each byte converts to the code point with the same value; code
 * points above 0xFF cannot be converted back (EILSEQ). */

#include <stddef.h>
#include <wchar.h>

typedef unsigned short char16_t;
typedef unsigned int char32_t;

size_t mbrtoc16(char16_t* pc16, const char* s, size_t n, mbstate_t* ps);
size_t c16rtomb(char* s, char16_t c16, mbstate_t* ps);
size_t mbrtoc32(char32_t* pc32, const char* s, size_t n, mbstate_t* ps);
size_t c32rtomb(char* s, char32_t c32, mbstate_t* ps);

#endif /* _UCHAR_H */
