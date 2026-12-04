/* gnulib's <uchar.h> adds the c32*() classification functions and
 * mbszero() to the standard header; gnulib's mbiter/mbchar modules (used by
 * wget's progress bar) need them. The C library's character set is single
 * byte, so they map directly onto <wctype.h> and <wchar.h>. */
#ifndef CYKOS_WGET_UCHAR_H
#define CYKOS_WGET_UCHAR_H

#include_next <uchar.h>
#include <string.h>
#include <wctype.h>

/* mbrtoc32() never returns (size_t)-3 and keeps no state between calls. */
#define GNULIB_MBRTOC32_REGULAR 1

static inline int c32isalnum(char32_t c) { return iswalnum((wint_t)c); }
static inline int c32isalpha(char32_t c) { return iswalpha((wint_t)c); }
static inline int c32isblank(char32_t c) { return iswblank((wint_t)c); }
static inline int c32iscntrl(char32_t c) { return iswcntrl((wint_t)c); }
static inline int c32isdigit(char32_t c) { return iswdigit((wint_t)c); }
static inline int c32isgraph(char32_t c) { return iswgraph((wint_t)c); }
static inline int c32islower(char32_t c) { return iswlower((wint_t)c); }
static inline int c32isprint(char32_t c) { return iswprint((wint_t)c); }
static inline int c32ispunct(char32_t c) { return iswpunct((wint_t)c); }
static inline int c32isspace(char32_t c) { return iswspace((wint_t)c); }
static inline int c32isupper(char32_t c) { return iswupper((wint_t)c); }
static inline int c32isxdigit(char32_t c) { return iswxdigit((wint_t)c); }
static inline char32_t c32tolower(char32_t c) { return (char32_t)towlower((wint_t)c); }
static inline char32_t c32toupper(char32_t c) { return (char32_t)towupper((wint_t)c); }
static inline int c32width(char32_t c) { return c > 0xFFFF ? -1 : wcwidth((wchar_t)c); }

static inline void mbszero(mbstate_t* ps) { memset(ps, 0, sizeof(*ps)); }

#endif /* CYKOS_WGET_UCHAR_H */
