/* Unicode utilities (C11 7.28): char32_t is a code point and char16_t a
 * UTF-16 code unit; the multibyte side follows LC_CTYPE like mbrtowc. */
#include <uchar.h>
#include <errno.h>
#include <wchar.h>

static mbstate_t g_c32_state, g_c16_state, g_c16out_state;

size_t mbrtoc32(char32_t* pc32, const char* s, size_t n, mbstate_t* ps) {
    wchar_t wc;
    size_t r = mbrtowc(&wc, s, n, ps ? ps : &g_c32_state);
    if (pc32 && s && r <= n) *pc32 = (char32_t)wc;
    return r;
}

size_t c32rtomb(char* s, char32_t c32, mbstate_t* ps) {
    return wcrtomb(s, (wchar_t)c32, ps ? ps : &g_c32_state);
}

/* A character above U+FFFF yields a high surrogate first; the next call
 * returns (size_t)-3 with the low surrogate, consuming no input. The
 * pending low surrogate is kept in the state's value with count 0x80000000. */
size_t mbrtoc16(char16_t* pc16, const char* s, size_t n, mbstate_t* ps) {
    if (!ps) ps = &g_c16_state;
    if (ps->count == 0x80000000u) {
        if (pc16) *pc16 = (char16_t)ps->value;
        ps->count = 0;
        ps->value = 0;
        return (size_t)-3;
    }
    wchar_t wc;
    size_t r = mbrtowc(&wc, s, n, ps);
    if (!s || r > n) return r;
    unsigned long c = (unsigned long)wc;
    if (c >= 0x10000) {
        c -= 0x10000;
        if (pc16) *pc16 = (char16_t)(0xD800 + (c >> 10));
        ps->count = 0x80000000u;
        ps->value = 0xDC00 + (c & 0x3FF);
    } else if (pc16) {
        *pc16 = (char16_t)c;
    }
    return r;
}

/* A high surrogate is remembered (in value, with count 0x40000000) until
 * the low surrogate completes the character. */
size_t c16rtomb(char* s, char16_t c16, mbstate_t* ps) {
    if (!ps) ps = &g_c16out_state;
    if (!s) { ps->count = 0; ps->value = 0; return 1; }
    if (ps->count == 0x40000000u) {
        unsigned int high = ps->value;
        ps->count = 0;
        ps->value = 0;
        if (c16 < 0xDC00 || c16 > 0xDFFF) { errno = EILSEQ; return (size_t)-1; }
        mbstate_t st = {0, 0};
        return wcrtomb(s, (wchar_t)(0x10000 + ((high - 0xD800) << 10) + (c16 - 0xDC00)), &st);
    }
    if (c16 >= 0xD800 && c16 <= 0xDBFF) {
        ps->count = 0x40000000u;
        ps->value = c16;
        return 0;
    }
    if (c16 >= 0xDC00 && c16 <= 0xDFFF) { errno = EILSEQ; return (size_t)-1; }
    mbstate_t st = {0, 0};
    return wcrtomb(s, (wchar_t)c16, &st);
}
