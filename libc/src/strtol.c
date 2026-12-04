/* String to integer conversions: strtol, strtoul, strtoll, strtoull and the
 * ato* shorthands. Out-of-range values saturate and set ERANGE; endptr is
 * left at nptr when no digits were converted. */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include "bignum.h"

static unsigned int digit_value(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10u;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10u;
    return 99u;
}

/* Parses an optionally signed integer; returns its magnitude, saturated at
 * ULLONG_MAX with *overflow set. */
static unsigned long long parse(const char* nptr, char** endptr, int base,
                                int* negative, int* overflow) {
    const char* s = nptr;
    *negative = 0;
    *overflow = 0;
    if (base < 0 || base == 1 || base > 36) {
        errno = EINVAL;
        if (endptr) *endptr = (char*)nptr;
        return 0;
    }
    while (isspace((unsigned char)*s)) s++;
    if (*s == '+' || *s == '-') *negative = *s++ == '-';
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
        digit_value((unsigned char)s[2]) < 16u) {
        s += 2;
        base = 16;
    } else if (base == 0) {
        base = s[0] == '0' ? 8 : 10;
    }

    uint64_t limit = ULLONG_MAX;
    unsigned int last = bn_u64_divmod(&limit, (unsigned int)base);   /* limit = max / base */
    unsigned long long acc = 0;
    int any = 0;
    for (;; s++) {
        unsigned int d = digit_value((unsigned char)*s);
        if (d >= (unsigned int)base) break;
        any = 1;
        if (acc > limit || (acc == limit && d > last)) *overflow = 1;
        else acc = acc * (unsigned int)base + d;
    }
    if (endptr) *endptr = (char*)(any ? s : nptr);
    return *overflow ? ULLONG_MAX : acc;
}

unsigned long long strtoull(const char* nptr, char** endptr, int base) {
    int negative, overflow;
    unsigned long long v = parse(nptr, endptr, base, &negative, &overflow);
    if (overflow) { errno = ERANGE; return ULLONG_MAX; }
    return negative ? 0ull - v : v;
}

long long strtoll(const char* nptr, char** endptr, int base) {
    int negative, overflow;
    unsigned long long v = parse(nptr, endptr, base, &negative, &overflow);
    if (negative) {
        if (overflow || v > (unsigned long long)LLONG_MAX + 1u) { errno = ERANGE; return LLONG_MIN; }
        return (long long)(0ull - v);
    }
    if (overflow || v > (unsigned long long)LLONG_MAX) { errno = ERANGE; return LLONG_MAX; }
    return (long long)v;
}

unsigned long strtoul(const char* nptr, char** endptr, int base) {
    int negative, overflow;
    unsigned long long v = parse(nptr, endptr, base, &negative, &overflow);
    if (overflow || v > ULONG_MAX) { errno = ERANGE; return ULONG_MAX; }
    return negative ? 0ul - (unsigned long)v : (unsigned long)v;
}

long strtol(const char* nptr, char** endptr, int base) {
    int negative, overflow;
    unsigned long long v = parse(nptr, endptr, base, &negative, &overflow);
    if (negative) {
        if (overflow || v > (unsigned long long)LONG_MAX + 1u) { errno = ERANGE; return LONG_MIN; }
        return (long)(0ul - (unsigned long)v);
    }
    if (overflow || v > (unsigned long long)LONG_MAX) { errno = ERANGE; return LONG_MAX; }
    return (long)v;
}

int atoi(const char* nptr) {
    return (int)strtol(nptr, NULL, 10);
}

long atol(const char* nptr) {
    return strtol(nptr, NULL, 10);
}

long long atoll(const char* nptr) {
    return strtoll(nptr, NULL, 10);
}
