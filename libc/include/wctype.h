#ifndef _WCTYPE_H
#define _WCTYPE_H

/* Wide-character classification and mapping (C99 7.25).
 *
 * The C library uses a single-byte character set (MB_CUR_MAX is 1 and
 * mbrtowc() maps each byte to the wide character with the same value), and
 * <ctype.h> classifies ASCII. These functions follow <ctype.h>: a wide
 * character belongs to a class only if it is ASCII and the corresponding
 * is*() function accepts it. */

#include <wchar.h>

typedef unsigned int wctype_t;      /* 0 is "no such class" */
typedef unsigned int wctrans_t;     /* 0 is "no such mapping" */

int iswalnum(wint_t wc);
int iswalpha(wint_t wc);
int iswblank(wint_t wc);
int iswcntrl(wint_t wc);
int iswdigit(wint_t wc);
int iswgraph(wint_t wc);
int iswlower(wint_t wc);
int iswprint(wint_t wc);
int iswpunct(wint_t wc);
int iswspace(wint_t wc);
int iswupper(wint_t wc);
int iswxdigit(wint_t wc);

wctype_t wctype(const char* name);
int iswctype(wint_t wc, wctype_t desc);

wint_t towlower(wint_t wc);
wint_t towupper(wint_t wc);
wctrans_t wctrans(const char* name);
wint_t towctrans(wint_t wc, wctrans_t desc);

#endif /* _WCTYPE_H */
