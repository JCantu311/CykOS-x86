#include <uchar.h>
#include <errno.h>

size_t mbrtoc32(char32_t* pc32, const char* s, size_t n, mbstate_t* ps) {
    (void)ps;
    if (!s) return 0;
    if (n == 0) return (size_t)-2;
    unsigned char c = (unsigned char)s[0];
    if (pc32) *pc32 = c;
    return c ? 1 : 0;
}

size_t c32rtomb(char* s, char32_t c32, mbstate_t* ps) {
    (void)ps;
    if (!s) return 1;
    if (c32 > 0xFF) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    *s = (char)c32;
    return 1;
}

size_t mbrtoc16(char16_t* pc16, const char* s, size_t n, mbstate_t* ps) {
    char32_t c;
    size_t r = mbrtoc32(&c, s, n, ps);
    if (pc16 && r <= 1) *pc16 = (char16_t)c;
    return r;
}

size_t c16rtomb(char* s, char16_t c16, mbstate_t* ps) {
    return c32rtomb(s, c16, ps);
}
