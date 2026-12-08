#ifndef _WCTYPE_H
#define _WCTYPE_H

#ifdef __cplusplus
extern "C" {
#endif

/* Wide-character classification and mapping (C99 7.25) for Unicode code
 * points. ASCII follows <ctype.h>; beyond it the classes come from the
 * Unicode block a character is in, and case mapping covers Latin, Greek,
 * Cyrillic and Armenian. */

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

#ifdef __cplusplus
}
#endif

#endif /* _WCTYPE_H */
