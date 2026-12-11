/* Wide characters (C11 7.29). wchar_t holds a Unicode code point. The
 * multibyte encoding follows LC_CTYPE (see locale.c): UTF-8, or in the "C"
 * locale one byte per character with the byte's value as its code. */
#include <wchar.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "locale_impl.h"

/* ---- Multibyte conversion ---- */

/* mbstate_t keeps a partial UTF-8 sequence: count = continuation bytes
 * still expected, value = the bits so far, and (in the top byte of count)
 * the smallest code point the sequence may encode, which rejects overlong
 * forms. */
#define ST_NEED(ps)      ((ps)->count & 0xFFu)
#define ST_MIN(ps)       ((ps)->count >> 8)

static mbstate_t g_mbrtowc_state, g_mbrlen_state, g_wcrtomb_state;
static mbstate_t g_mbsrtowcs_state, g_wcsrtombs_state;

int mbsinit(const mbstate_t* ps) {
    return (!ps || ps->count == 0) ? 1 : 0;
}

size_t mbrtowc(wchar_t* pwc, const char* s, size_t n, mbstate_t* ps) {
    if (!ps) ps = &g_mbrtowc_state;
    if (!s) {
        if (ps->count) { ps->count = 0; errno = EILSEQ; return (size_t)-1; }
        return 0;
    }
    if (n == 0) return (size_t)-2;

    if (!__cykos_ctype_is_utf8()) {
        unsigned char c = (unsigned char)s[0];
        if (pwc) *pwc = (wchar_t)c;
        return c ? 1 : 0;
    }

    const unsigned char* p = (const unsigned char*)s;
    unsigned int need = ST_NEED(ps), min = ST_MIN(ps), value = ps->value;
    size_t used = 0;
    if (need == 0) {
        unsigned char c = p[used++];
        if (c < 0x80) {
            if (pwc) *pwc = (wchar_t)c;
            return c ? 1 : 0;
        }
        if (c >= 0xC2 && c <= 0xDF)      { need = 1; value = c & 0x1F; min = 0x80; }
        else if (c >= 0xE0 && c <= 0xEF) { need = 2; value = c & 0x0F; min = 0x800; }
        else if (c >= 0xF0 && c <= 0xF4) { need = 3; value = c & 0x07; min = 0x10000; }
        else { errno = EILSEQ; return (size_t)-1; }
    }
    while (need > 0) {
        if (used == n) {               /* incomplete: remember the prefix */
            ps->count = need | (min << 8);
            ps->value = value;
            return (size_t)-2;
        }
        unsigned char c = p[used++];
        if ((c & 0xC0) != 0x80) { ps->count = 0; errno = EILSEQ; return (size_t)-1; }
        value = (value << 6) | (c & 0x3F);
        need--;
    }
    ps->count = 0;
    if (value < min || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    if (pwc) *pwc = (wchar_t)value;
    return value ? used : 0;
}

size_t wcrtomb(char* s, wchar_t wc, mbstate_t* ps) {
    if (!ps) ps = &g_wcrtomb_state;
    char buf[MB_LEN_MAX];
    if (!s) { s = buf; wc = 0; }
    ps->count = 0;
    unsigned long c = (unsigned long)wc;
    if (!__cykos_ctype_is_utf8()) {
        if (c > 0xFF) { errno = EILSEQ; return (size_t)-1; }
        s[0] = (char)c;
        return 1;
    }
    if (c < 0x80) { s[0] = (char)c; return 1; }
    if (c < 0x800) {
        s[0] = (char)(0xC0 | (c >> 6));
        s[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        if (c >= 0xD800 && c <= 0xDFFF) { errno = EILSEQ; return (size_t)-1; }
        s[0] = (char)(0xE0 | (c >> 12));
        s[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        s[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    if (c <= 0x10FFFF) {
        s[0] = (char)(0xF0 | (c >> 18));
        s[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        s[2] = (char)(0x80 | ((c >> 6) & 0x3F));
        s[3] = (char)(0x80 | (c & 0x3F));
        return 4;
    }
    errno = EILSEQ;
    return (size_t)-1;
}

size_t mbrlen(const char* s, size_t n, mbstate_t* ps) {
    return mbrtowc(NULL, s, n, ps ? ps : &g_mbrlen_state);
}

int mblen(const char* s, size_t n) {
    static mbstate_t state;
    if (!s) { state.count = 0; return 0; }     /* no shift states */
    size_t r = mbrtowc(NULL, s, n, &state);
    if (r == (size_t)-2) { state.count = 0; errno = EILSEQ; return -1; }
    return r == (size_t)-1 ? -1 : (int)r;
}

int mbtowc(wchar_t* pwc, const char* s, size_t n) {
    mbstate_t state = {0, 0};
    if (!s) return 0;                           /* no shift states */
    size_t r = mbrtowc(pwc, s, n, &state);
    if (r == (size_t)-2) { errno = EILSEQ; return -1; }
    return r == (size_t)-1 ? -1 : (int)r;
}

int wctomb(char* s, wchar_t wc) {
    mbstate_t state = {0, 0};
    if (!s) return 0;                           /* no shift states */
    size_t r = wcrtomb(s, wc, &state);
    return r == (size_t)-1 ? -1 : (int)r;
}

wint_t btowc(int c) {
    if (c == EOF) return WEOF;
    if (__cykos_ctype_is_utf8() && (unsigned char)c >= 0x80) return WEOF;
    return (wint_t)(unsigned char)c;
}

int wctob(wint_t wc) {
    if (wc < 0) return EOF;
    if (__cykos_ctype_is_utf8()) return wc < 0x80 ? wc : EOF;
    return wc <= 0xFF ? wc : EOF;
}

size_t mbsnrtowcs(wchar_t* dst, const char** src, size_t nms, size_t len, mbstate_t* ps) {
    if (!ps) ps = &g_mbsrtowcs_state;
    const char* s = *src;
    size_t count = 0;
    while (!dst || count < len) {
        wchar_t wc;
        size_t r = mbrtowc(&wc, s, nms, ps);
        if (r == (size_t)-1) { if (dst) *src = s; return (size_t)-1; }
        if (r == (size_t)-2) { s += nms; break; }   /* input ended mid-character */
        if (r == 0) {
            if (dst) { dst[count] = 0; *src = NULL; }
            return count;
        }
        if (dst) dst[count] = wc;
        s += r;
        nms -= r;
        count++;
    }
    if (dst) *src = s;
    return count;
}

size_t mbsrtowcs(wchar_t* dst, const char** src, size_t len, mbstate_t* ps) {
    return mbsnrtowcs(dst, src, (size_t)-1, len, ps);
}

size_t wcsnrtombs(char* dst, const wchar_t** src, size_t nwc, size_t len, mbstate_t* ps) {
    if (!ps) ps = &g_wcsrtombs_state;
    const wchar_t* s = *src;
    size_t count = 0;
    for (; nwc > 0; nwc--, s++) {
        char buf[MB_LEN_MAX];
        size_t r = wcrtomb(buf, *s, ps);
        if (r == (size_t)-1) { if (dst) *src = s; return (size_t)-1; }
        if (*s == 0) {
            if (dst) {
                if (count < len) dst[count] = '\0';
                *src = NULL;
            }
            return count;
        }
        if (dst) {
            if (count + r > len) break;     /* the character does not fit */
            memcpy(dst + count, buf, r);
        }
        count += r;
    }
    if (dst) *src = s;
    return count;
}

size_t wcsrtombs(char* dst, const wchar_t** src, size_t len, mbstate_t* ps) {
    return wcsnrtombs(dst, src, (size_t)-1, len, ps);
}

size_t mbstowcs(wchar_t* pwcs, const char* s, size_t n) {
    mbstate_t state = {0, 0};
    return mbsrtowcs(pwcs, &s, n, &state);
}

size_t wcstombs(char* s, const wchar_t* pwcs, size_t n) {
    mbstate_t state = {0, 0};
    return wcsrtombs(s, &pwcs, n, &state);
}

/* ---- Wide strings ---- */

size_t wcslen(const wchar_t* s) {
    size_t len = 0;
    while (s[len]) len++;
    return len;
}

size_t wcsnlen(const wchar_t* s, size_t max) {
    size_t len = 0;
    while (len < max && s[len]) len++;
    return len;
}

int wcscmp(const wchar_t* s1, const wchar_t* s2) {
    while (*s1 && *s1 == *s2) { s1++; s2++; }
    return *s1 < *s2 ? -1 : *s1 > *s2;
}

int wcsncmp(const wchar_t* s1, const wchar_t* s2, size_t n) {
    for (; n > 0; n--, s1++, s2++) {
        if (*s1 != *s2) return *s1 < *s2 ? -1 : 1;
        if (!*s1) return 0;
    }
    return 0;
}

int wcscoll(const wchar_t* s1, const wchar_t* s2) {
    return wcscmp(s1, s2);           /* "C" collation: code point order */
}

size_t wcsxfrm(wchar_t* dst, const wchar_t* src, size_t n) {
    size_t len = wcslen(src);
    if (len < n) wmemcpy(dst, src, len + 1);
    return len;
}

wchar_t* wcscpy(wchar_t* dst, const wchar_t* src) {
    wchar_t* d = dst;
    while ((*d++ = *src++)) {}
    return dst;
}

wchar_t* wcsncpy(wchar_t* dst, const wchar_t* src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}

wchar_t* wcscat(wchar_t* dst, const wchar_t* src) {
    wcscpy(dst + wcslen(dst), src);
    return dst;
}

wchar_t* wcsncat(wchar_t* dst, const wchar_t* src, size_t n) {
    wchar_t* d = dst + wcslen(dst);
    while (n-- && *src) *d++ = *src++;
    *d = 0;
    return dst;
}

wchar_t* wcsdup(const wchar_t* s) {
    size_t len = wcslen(s) + 1;
    wchar_t* copy = malloc(len * sizeof(wchar_t));
    if (copy) wmemcpy(copy, s, len);
    return copy;
}

wchar_t* wcschr(const wchar_t* s, wchar_t c) {
    for (;; s++) {
        if (*s == c) return (wchar_t*)s;
        if (!*s) return NULL;
    }
}

wchar_t* wcsrchr(const wchar_t* s, wchar_t c) {
    const wchar_t* last = NULL;
    for (;; s++) {
        if (*s == c) last = s;
        if (!*s) return (wchar_t*)last;
    }
}

size_t wcsspn(const wchar_t* s, const wchar_t* accept) {
    size_t n = 0;
    while (s[n] && wcschr(accept, s[n])) n++;
    return n;
}

size_t wcscspn(const wchar_t* s, const wchar_t* reject) {
    size_t n = 0;
    while (s[n] && !wcschr(reject, s[n])) n++;
    return n;
}

wchar_t* wcspbrk(const wchar_t* s, const wchar_t* accept) {
    s += wcscspn(s, accept);
    return *s ? (wchar_t*)s : NULL;
}

wchar_t* wcsstr(const wchar_t* haystack, const wchar_t* needle) {
    size_t n = wcslen(needle);
    if (n == 0) return (wchar_t*)haystack;
    for (; *haystack; haystack++)
        if (*haystack == *needle && wcsncmp(haystack, needle, n) == 0)
            return (wchar_t*)haystack;
    return NULL;
}

wchar_t* wcstok(wchar_t* s, const wchar_t* delim, wchar_t** saveptr) {
    if (!s) s = *saveptr;
    if (!s) return NULL;
    s += wcsspn(s, delim);
    if (!*s) { *saveptr = NULL; return NULL; }
    wchar_t* end = s + wcscspn(s, delim);
    if (*end) { *end = 0; *saveptr = end + 1; }
    else *saveptr = NULL;
    return s;
}

wchar_t* wmemcpy(wchar_t* dest, const wchar_t* src, size_t n) {
    return memcpy(dest, src, n * sizeof(wchar_t));
}

wchar_t* wmemmove(wchar_t* dest, const wchar_t* src, size_t n) {
    return memmove(dest, src, n * sizeof(wchar_t));
}

wchar_t* wmemset(wchar_t* s, wchar_t c, size_t n) {
    for (size_t i = 0; i < n; i++) s[i] = c;
    return s;
}

wchar_t* wmemchr(const wchar_t* s, wchar_t c, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (s[i] == c) return (wchar_t*)(s + i);
    return NULL;
}

int wmemcmp(const wchar_t* s1, const wchar_t* s2, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (s1[i] != s2[i]) return s1[i] < s2[i] ? -1 : 1;
    return 0;
}

/* ---- Display width ---- */

typedef struct { unsigned int first, last; } range_t;

static int in_ranges(unsigned int c, const range_t* r, size_t count) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (c < r[mid].first) hi = mid;
        else if (c > r[mid].last) lo = mid + 1;
        else return 1;
    }
    return 0;
}

/* Combining marks and zero-width format characters (main blocks). */
static const range_t g_zero_width[] = {
    {0x0300, 0x036F}, {0x0483, 0x0489}, {0x0591, 0x05BD}, {0x05BF, 0x05BF},
    {0x05C1, 0x05C2}, {0x05C4, 0x05C5}, {0x05C7, 0x05C7}, {0x0610, 0x061A},
    {0x064B, 0x065F}, {0x0670, 0x0670}, {0x06D6, 0x06DC}, {0x06DF, 0x06E4},
    {0x06E7, 0x06E8}, {0x06EA, 0x06ED}, {0x0900, 0x0902}, {0x093A, 0x093A},
    {0x093C, 0x093C}, {0x0941, 0x0948}, {0x094D, 0x094D}, {0x0951, 0x0957},
    {0x0E31, 0x0E31}, {0x0E34, 0x0E3A}, {0x0E47, 0x0E4E}, {0x1AB0, 0x1AFF},
    {0x1DC0, 0x1DFF}, {0x200B, 0x200F}, {0x202A, 0x202E}, {0x2060, 0x2064},
    {0x20D0, 0x20FF}, {0xFE00, 0xFE0F}, {0xFE20, 0xFE2F}, {0xFEFF, 0xFEFF},
    {0xE0100, 0xE01EF},
};

/* East Asian Wide and Fullwidth characters, and emoji presentation. */
static const range_t g_wide[] = {
    {0x1100, 0x115F}, {0x231A, 0x231B}, {0x2329, 0x232A}, {0x23E9, 0x23EC},
    {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
    {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1},
    {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE},
    {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5},
    {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B},
    {0x2728, 0x2728}, {0x274C, 0x274C}, {0x274E, 0x274E}, {0x2753, 0x2755},
    {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
    {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x2E80, 0x303E},
    {0x3041, 0x33FF}, {0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xA000, 0xA4CF},
    {0xA960, 0xA97F}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF}, {0xFE10, 0xFE19},
    {0xFE30, 0xFE6F}, {0xFF00, 0xFF60}, {0xFFE0, 0xFFE6}, {0x16FE0, 0x16FE4},
    {0x17000, 0x18CFF}, {0x1B000, 0x1B2FF}, {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF},
    {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A}, {0x1F200, 0x1F202}, {0x1F210, 0x1F23B},
    {0x1F240, 0x1F248}, {0x1F250, 0x1F251}, {0x1F260, 0x1F265}, {0x1F300, 0x1F64F},
    {0x1F680, 0x1F6FF}, {0x1F7E0, 0x1F7EB}, {0x1F90C, 0x1F9FF}, {0x1FA70, 0x1FAFF},
    {0x20000, 0x2FFFD}, {0x30000, 0x3FFFD},
};

int wcwidth(wchar_t wc) {
    unsigned long c = (unsigned long)wc;
    if (c == 0) return 0;
    if (c < 32 || (c >= 0x7F && c < 0xA0)) return -1;
    if (c < 0x300) return 1;
    if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return -1;
    if (in_ranges((unsigned int)c, g_zero_width, sizeof(g_zero_width) / sizeof(g_zero_width[0])))
        return 0;
    if (in_ranges((unsigned int)c, g_wide, sizeof(g_wide) / sizeof(g_wide[0])))
        return 2;
    return 1;
}

int wcswidth(const wchar_t* s, size_t n) {
    int total = 0;
    for (; n > 0 && *s; n--, s++) {
        int w = wcwidth(*s);
        if (w < 0) return -1;
        total += w;
    }
    return total;
}

/* ---- Numbers ---- */

/* Copy the ASCII prefix of a wide string, the only part a number can use,
 * so the narrow parsers can read it. Characters map 1:1, so the narrow end
 * pointer gives the wide one. */
static char* ascii_prefix(const wchar_t* s, char* small, size_t small_size) {
    size_t n = 0;
    while (s[n] > 0 && s[n] < 0x80) n++;
    char* buf = n < small_size ? small : malloc(n + 1);
    if (!buf) return NULL;
    for (size_t i = 0; i < n; i++) buf[i] = (char)s[i];
    buf[n] = '\0';
    return buf;
}

#define WIDE_NUMBER(name, type, call)                                     \
    type name {                                                           \
        char small[128];                                                  \
        char* buf = ascii_prefix(s, small, sizeof(small));                \
        if (!buf) { if (end) *end = (wchar_t*)s; return 0; }              \
        char* nend;                                                       \
        type v = call;                                                    \
        if (end) *end = (wchar_t*)s + (nend - buf);                       \
        if (buf != small) free(buf);                                      \
        return v;                                                         \
    }

WIDE_NUMBER(wcstol(const wchar_t* s, wchar_t** end, int base), long, strtol(buf, &nend, base))
WIDE_NUMBER(wcstoul(const wchar_t* s, wchar_t** end, int base), unsigned long, strtoul(buf, &nend, base))
WIDE_NUMBER(wcstoll(const wchar_t* s, wchar_t** end, int base), long long, strtoll(buf, &nend, base))
WIDE_NUMBER(wcstoull(const wchar_t* s, wchar_t** end, int base), unsigned long long, strtoull(buf, &nend, base))
WIDE_NUMBER(wcstof(const wchar_t* s, wchar_t** end), float, strtof(buf, &nend))
WIDE_NUMBER(wcstod(const wchar_t* s, wchar_t** end), double, strtod(buf, &nend))
WIDE_NUMBER(wcstold(const wchar_t* s, wchar_t** end), long double, strtold(buf, &nend))

/* ---- Wide formatted text: converted to and from the narrow functions ---- */

/* A malloc'd multibyte copy of a wide string, or NULL (errno EILSEQ). */
static char* to_narrow(const wchar_t* ws) {
    mbstate_t st = {0, 0};
    const wchar_t* p = ws;
    size_t len = wcsrtombs(NULL, &p, 0, &st);
    if (len == (size_t)-1) return NULL;
    char* s = malloc(len + 1);
    if (!s) return NULL;
    p = ws;
    st.count = 0;
    wcsrtombs(s, &p, len + 1, &st);
    return s;
}

int vswprintf(wchar_t* ws, size_t n, const wchar_t* format, va_list ap) {
    char* fmt = to_narrow(format);
    if (!fmt) return -1;
    char* out = NULL;
    int len = vasprintf(&out, fmt, ap);
    free(fmt);
    if (len < 0) return -1;
    mbstate_t st = {0, 0};
    const char* p = out;
    size_t wlen = mbsrtowcs(NULL, &p, 0, &st);
    int result = -1;
    if (wlen != (size_t)-1 && wlen < n) {
        p = out;
        st.count = 0;
        mbsrtowcs(ws, &p, n, &st);
        result = (int)wlen;
    } else if (wlen != (size_t)-1) {
        errno = EOVERFLOW;
    }
    if (result < 0 && n > 0) ws[0] = 0;
    free(out);
    return result;
}

int swprintf(wchar_t* ws, size_t n, const wchar_t* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vswprintf(ws, n, format, ap);
    va_end(ap);
    return r;
}

int vfwprintf(FILE* stream, const wchar_t* format, va_list ap) {
    char* fmt = to_narrow(format);
    if (!fmt) return -1;
    char* out = NULL;
    int len = vasprintf(&out, fmt, ap);
    free(fmt);
    if (len < 0) return -1;
    size_t wlen = mbstowcs(NULL, out, 0);
    int ok = fwrite(out, 1, (size_t)len, stream) == (size_t)len;
    free(out);
    if (!ok) return -1;
    return wlen == (size_t)-1 ? len : (int)wlen;
}

int fwprintf(FILE* stream, const wchar_t* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vfwprintf(stream, format, ap);
    va_end(ap);
    return r;
}

int vwprintf(const wchar_t* format, va_list ap) {
    return vfwprintf(stdout, format, ap);
}

int wprintf(const wchar_t* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vfwprintf(stdout, format, ap);
    va_end(ap);
    return r;
}

int vswscanf(const wchar_t* ws, const wchar_t* format, va_list ap) {
    char* fmt = to_narrow(format);
    char* in = fmt ? to_narrow(ws) : NULL;
    int r = EOF;
    if (in) r = vsscanf(in, fmt, ap);
    free(fmt);
    free(in);
    return r;
}

int swscanf(const wchar_t* ws, const wchar_t* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vswscanf(ws, format, ap);
    va_end(ap);
    return r;
}

int vfwscanf(FILE* stream, const wchar_t* format, va_list ap) {
    char* fmt = to_narrow(format);
    if (!fmt) return EOF;
    int r = vfscanf(stream, fmt, ap);
    free(fmt);
    return r;
}

int fwscanf(FILE* stream, const wchar_t* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vfwscanf(stream, format, ap);
    va_end(ap);
    return r;
}

int vwscanf(const wchar_t* format, va_list ap) {
    return vfwscanf(stdin, format, ap);
}

int wscanf(const wchar_t* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vfwscanf(stdin, format, ap);
    va_end(ap);
    return r;
}

size_t wcsftime(wchar_t* ws, size_t n, const wchar_t* format, const struct tm* tm) {
    char* fmt = to_narrow(format);
    if (!fmt) return 0;
    size_t cap = 256;
    char* out = NULL;
    size_t len = 0;
    for (;;) {                       /* strftime gives 0 for "too small" */
        char* bigger = realloc(out, cap);
        if (!bigger) break;
        out = bigger;
        len = strftime(out, cap, fmt, tm);
        if (len > 0 || cap >= 65536) break;
        cap *= 4;
    }
    size_t result = 0;
    if (out && len > 0) {
        size_t wlen = mbstowcs(NULL, out, 0);
        if (wlen != (size_t)-1 && wlen < n) result = mbstowcs(ws, out, n);
    }
    if (result == 0 && n > 0) ws[0] = 0;
    free(fmt);
    free(out);
    return result;
}

/* ---- Wide stream I/O: bytes on the stream are multibyte characters ---- */

wint_t fgetwc(FILE* stream) {
    mbstate_t st = {0, 0};
    for (;;) {
        int c = fgetc(stream);
        if (c == EOF) {
            if (!mbsinit(&st)) errno = EILSEQ;
            return WEOF;
        }
        char ch = (char)c;
        wchar_t wc;
        size_t r = mbrtowc(&wc, &ch, 1, &st);
        if (r == (size_t)-2) continue;
        if (r == (size_t)-1) return WEOF;
        return (wint_t)wc;
    }
}

wint_t getwc(FILE* stream) { return fgetwc(stream); }
wint_t getwchar(void) { return fgetwc(stdin); }

wint_t fputwc(wchar_t wc, FILE* stream) {
    char buf[MB_LEN_MAX];
    mbstate_t st = {0, 0};
    size_t n = wcrtomb(buf, wc, &st);
    if (n == (size_t)-1) return WEOF;
    return fwrite(buf, 1, n, stream) == n ? (wint_t)wc : WEOF;
}

wint_t putwc(wchar_t wc, FILE* stream) { return fputwc(wc, stream); }
wint_t putwchar(wchar_t wc) { return fputwc(wc, stdout); }

/* Push the character's bytes back: ungetc keeps one byte, so a character
 * that encodes to more than one byte cannot be pushed back. */
wint_t ungetwc(wint_t wc, FILE* stream) {
    if (wc == WEOF) return WEOF;
    char buf[MB_LEN_MAX];
    mbstate_t st = {0, 0};
    size_t n = wcrtomb(buf, (wchar_t)wc, &st);
    if (n != 1) return WEOF;
    return ungetc((unsigned char)buf[0], stream) == EOF ? WEOF : wc;
}

wchar_t* fgetws(wchar_t* ws, int n, FILE* stream) {
    if (n <= 0) return NULL;
    int i = 0;
    while (i < n - 1) {
        wint_t c = fgetwc(stream);
        if (c == WEOF) {
            if (i == 0 || ferror(stream)) return NULL;
            break;
        }
        ws[i++] = (wchar_t)c;
        if (c == L'\n') break;
    }
    ws[i] = 0;
    return ws;
}

int fputws(const wchar_t* ws, FILE* stream) {
    for (; *ws; ws++)
        if (fputwc(*ws, stream) == WEOF) return -1;
    return 0;
}

/* Streams carry bytes whichever orientation is asked for. */
int fwide(FILE* stream, int mode) {
    (void)stream;
    return mode > 0 ? 1 : mode < 0 ? -1 : 0;
}
