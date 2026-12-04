/* strtof, strtod, strtold, atof: correctly rounded (round half to even) for
 * float, double and x87 extended long double.
 *
 * A value is handled as m * 2^k with an integer significand m of at most p
 * bits. Decimal input: an extended-precision estimate is refined by comparing
 * the exact input with the midpoints between neighbouring representable
 * values, using the base-10000 big integers of bignum.h. Hexadecimal input
 * (0x1.8p3) is rounded directly. Also accepted: inf, infinity and
 * nan[(chars)], in any case. Overflow gives +-HUGE_VAL and underflow a zero or
 * subnormal result, both with ERANGE. */
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include "bignum.h"

typedef struct {
    int p;          /* significand bits, including the leading one */
    int kmin;       /* exponent of the smallest subnormal: m * 2^kmin */
    int kmax;       /* largest k of a finite value */
    int max_mag;    /* values >= 10^max_mag overflow */
    int min_mag;    /* values < 10^min_mag round to zero */
} fp_format_t;

static const fp_format_t FMT_FLOAT   = { 24, -149, 104, 39, -46 };
static const fp_format_t FMT_DOUBLE  = { 53, -1074, 971, 310, -324 };
static const fp_format_t FMT_LDOUBLE = { 64, -16445, 16320, 4934, -4951 };

/* Significant digits kept from the input; more never change the result
 * (no midpoint of a long double has more than about 11550 digits). */
#define MAX_DIGITS 11600

typedef struct {
    uint64_t m;
    int k;
    int inf;
} fp_value_t;

static uint64_t m_top(const fp_format_t* f) { return 1ull << (f->p - 1); }
static uint64_t m_max(const fp_format_t* f) { return f->p == 64 ? ~0ull : (1ull << f->p) - 1u; }

static void fp_up(const fp_format_t* f, fp_value_t* v) {
    if (v->m == m_max(f)) {
        v->m = m_top(f);
        if (++v->k > f->kmax) v->inf = 1;
    } else {
        v->m++;
    }
}

static void fp_down(const fp_format_t* f, fp_value_t* v) {
    if (v->m == m_top(f) && v->k > f->kmin) {
        v->m = m_max(f);
        v->k--;
    } else {
        v->m--;
    }
}

/* Compares digits * 10^e10 with (m * mul + delta) * 2^e2; delta is -1, 0 or 1. */
static int compare_exact(const char* digits, int nd, int e10, uint64_t m, uint32_t mul, int delta, int e2) {
    static bn_t lhs, rhs;
    lhs.n = 0;
    for (int end = nd; end > 0; end -= 4) {
        uint32_t limb = 0;
        for (int i = end - 4 < 0 ? 0 : end - 4; i < end; i++) limb = limb * 10u + (uint32_t)(digits[i] - '0');
        lhs.limb[lhs.n++] = limb;
    }
    while (lhs.n && !lhs.limb[lhs.n - 1]) lhs.n--;
    bn_set_u64(&rhs, m);
    bn_mul_small(&rhs, mul);
    if (delta > 0) bn_add_small(&rhs, 1);
    else if (delta < 0) bn_dec(&rhs);
    if (e10 >= 0) bn_mul_pow10(&lhs, e10);
    else bn_mul_pow10(&rhs, -e10);
    if (e2 >= 0) bn_mul_pow2(&rhs, e2);
    else bn_mul_pow2(&lhs, -e2);
    return bn_cmp(&lhs, &rhs);
}

static long double pow10_ld(int x) {
    static const long double powers[] = {
        1e1L, 1e2L, 1e4L, 1e8L, 1e16L, 1e32L, 1e64L, 1e128L, 1e256L, 1e512L, 1e1024L, 1e2048L, 1e4096L
    };
    long double r = 1.0L;
    int neg = x < 0;
    unsigned int n = (unsigned int)(neg ? -x : x);
    for (int i = 0; n && i < 13; i++, n >>= 1) {
        if (n & 1u) r *= powers[i];
    }
    if (n) return neg ? 0.0L : HUGE_VALL;
    return neg ? 1.0L / r : r;
}

/* An extended-precision estimate rounded into the format: the start of the
 * exact search. */
static fp_value_t estimate_in(const fp_format_t* f, long double est) {
    fp_value_t v = { 0, f->kmin, 0 };
    if (est != est || est <= 0.0L) return v;
    if (f->p == 24) est = (float)est;
    else if (f->p == 53) est = (double)est;
    if (est >= HUGE_VALL) { v.m = m_max(f); v.k = f->kmax; return v; }
    union { long double ld; struct { uint64_t m; uint16_t se; } p; } u;
    u.ld = est;
    int e = u.p.se & 0x7FFF;
    v.m = u.p.m;
    v.k = e ? e - 16383 - 63 : -16445;
    if (!v.m) { v.k = f->kmin; return v; }
    while (!(v.m >> 63)) { v.m <<= 1; v.k--; }
    int shift = 64 - f->p;
    if (v.k + shift < f->kmin) shift = f->kmin - v.k;
    if (shift >= 64) { v.m = 0; v.k = f->kmin; return v; }
    v.m >>= shift;
    v.k += shift;
    if (v.k > f->kmax) { v.m = m_max(f); v.k = f->kmax; }
    return v;
}

/* Correctly rounded digits * 10^e10 (nd > 0, no leading/trailing zeros). */
static fp_value_t decimal_round(const fp_format_t* f, const char* digits, int nd, int e10) {
    fp_value_t v = { 0, f->kmin, 0 };
    int magnitude = nd + e10;   /* value < 10^magnitude */
    if (magnitude > f->max_mag) { v.inf = 1; errno = ERANGE; return v; }
    if (magnitude < f->min_mag) { errno = ERANGE; return v; }

    uint64_t head = 0;
    int used = nd < 19 ? nd : 19;
    for (int i = 0; i < used; i++) head = head * 10u + (uint64_t)(digits[i] - '0');
    v = estimate_in(f, (long double)head * pow10_ld(e10 + nd - used));

    for (int iteration = 0; iteration < 400; iteration++) {
        int c = compare_exact(digits, nd, e10, v.m, 2, 1, v.k - 1);   /* upper midpoint */
        if (c > 0 || (c == 0 && (v.m & 1u))) {
            fp_up(f, &v);
            if (v.inf) { errno = ERANGE; return v; }
            continue;
        }
        if (v.m == 0) break;
        if (v.m == m_top(f) && v.k > f->kmin) c = compare_exact(digits, nd, e10, v.m, 4, -1, v.k - 2);
        else c = compare_exact(digits, nd, e10, v.m, 2, -1, v.k - 1);
        if (c < 0 || (c == 0 && (v.m & 1u))) {
            fp_down(f, &v);
            continue;
        }
        break;
    }
    /* Underflow: a zero or subnormal result that is not exact. */
    if (v.m < m_top(f) && (v.m == 0 || compare_exact(digits, nd, e10, v.m, 1, 0, v.k) != 0)) errno = ERANGE;
    return v;
}

/* Correctly rounded (hi * 2^64 + lo) * 2^(e - 64), with further non-zero
 * bits below when sticky. */
static fp_value_t binary_round(const fp_format_t* f, uint64_t hi, uint64_t lo, int e, int sticky) {
    fp_value_t v = { 0, f->kmin, 0 };
    if (!hi && !lo) return v;
    while (!(hi >> 63)) {
        hi = (hi << 1) | (lo >> 63);
        lo <<= 1;
        e--;
    }
    /* Keep the top p bits of hi (fewer when the result is subnormal). */
    int k = e + 64 - f->p;
    int drop = 64 - f->p;
    if (k < f->kmin) {
        if (f->kmin - k > 65) { errno = ERANGE; return v; }
        drop += f->kmin - k;
        k = f->kmin;
    }
    uint64_t kept;
    int round_bit, rest;
    if (drop > 64) {
        errno = ERANGE;
        return v;
    } else if (drop == 64) {
        kept = 0;
        round_bit = (int)(hi >> 63);
        rest = (hi << 1) != 0 || lo || sticky;
    } else if (drop == 0) {
        kept = hi;
        round_bit = (int)(lo >> 63);
        rest = (lo << 1) != 0 || sticky;
    } else {
        kept = hi >> drop;
        round_bit = (int)(hi >> (drop - 1)) & 1;
        rest = (hi & ((1ull << (drop - 1)) - 1u)) != 0 || lo || sticky;
    }
    v.m = kept;
    v.k = k;
    if (round_bit && (rest || (kept & 1u))) fp_up(f, &v);
    if (v.k > f->kmax || v.inf) {
        v.inf = 1;
        errno = ERANGE;
    } else if (v.m < m_top(f) && (round_bit || rest)) {
        errno = ERANGE;   /* inexact underflow */
    }
    return v;
}

/* ---- parsing ------------------------------------------------------------ */

typedef enum { P_NONE, P_NUMBER, P_INF, P_NAN } parse_kind;

typedef struct {
    parse_kind kind;
    int negative;
    const char* end;
    int hex;
    const char* digits;     /* decimal: significant digits, value digits * 10^e10 */
    int nd, e10;
    uint64_t hi, lo;        /* hexadecimal: value (hi:lo) * 2^(e2 - 64) */
    int e2, sticky;
} parsed_t;

static int match_word(const char* s, const char* word) {
    int i = 0;
    for (; word[i]; i++) {
        if (tolower((unsigned char)s[i]) != word[i]) return 0;
    }
    return i;
}

static int hex_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int parse_exponent(const char** pp, char mark_lower) {
    const char* p = *pp;
    if (tolower((unsigned char)*p) != mark_lower) return 0;
    p++;
    int negative = 0;
    if (*p == '+' || *p == '-') negative = *p++ == '-';
    if (!isdigit((unsigned char)*p)) return 0;   /* not an exponent: leave it */
    int value = 0;
    while (isdigit((unsigned char)*p)) {
        if (value < 100000) value = value * 10 + (*p - '0');
        p++;
    }
    *pp = p;
    return negative ? -value : value;
}

static parsed_t parse(const char* nptr) {
    static char digits[MAX_DIGITS + 1];
    parsed_t r;
    r.kind = P_NONE;
    r.end = nptr;
    r.hex = 0;
    r.digits = digits;
    r.nd = r.e10 = r.e2 = r.sticky = 0;
    r.hi = r.lo = 0;
    const char* p = nptr;
    while (isspace((unsigned char)*p)) p++;
    r.negative = 0;
    if (*p == '+' || *p == '-') r.negative = *p++ == '-';
    int n;

    if ((n = match_word(p, "infinity")) || (n = match_word(p, "inf"))) {
        r.kind = P_INF;
        r.end = p + n;
    } else if ((n = match_word(p, "nan"))) {
        r.kind = P_NAN;
        r.end = p + n;
        if (*r.end == '(') {
            const char* q = r.end + 1;
            while (isalnum((unsigned char)*q) || *q == '_') q++;
            if (*q == ')') r.end = q + 1;
        }
    } else if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X') &&
               (hex_value((unsigned char)p[2]) >= 0 ||
                (p[2] == '.' && hex_value((unsigned char)p[3]) >= 0))) {
        /* The first 16 significant nibbles form hi, the next 16 sit at the
         * top of lo, the rest only set sticky. Value = D * 2^exp2 where D is
         * the integer of the stored nibbles. */
        p += 2;
        int after_point = 0, used = 0, exp2 = 0;
        for (;; p++) {
            int d = hex_value((unsigned char)*p);
            if (d < 0) {
                if (*p == '.' && !after_point) { after_point = 1; continue; }
                break;
            }
            if (!used && !d) {   /* leading zero */
                if (after_point) exp2 -= 4;
                continue;
            }
            if (used < 32) {
                if (used < 16) r.hi = (r.hi << 4) | (uint64_t)d;
                else r.lo |= (uint64_t)d << (4 * (31 - used));
                used++;
                if (after_point) exp2 -= 4;
            } else {
                r.sticky |= d != 0;
                if (!after_point) exp2 += 4;
            }
        }
        exp2 += parse_exponent(&p, 'p');
        /* (hi:lo) = D * 2^(64 - 4 * nibbles in lo): adjust the exponent. */
        r.e2 = exp2 + (used > 16 ? 4 * (used - 16) : 0);
        r.hex = 1;
        r.kind = P_NUMBER;
        r.end = p;
    } else {
        int nd = 0, e10 = 0, any = 0, after_point = 0, sticky = 0;
        for (;; p++) {
            char c = *p;
            if (c == '.' && !after_point) { after_point = 1; continue; }
            if (!isdigit((unsigned char)c)) break;
            any = 1;
            if (after_point) e10--;
            if (nd == 0 && c == '0') continue;   /* leading zero */
            if (nd < MAX_DIGITS) digits[nd++] = c;
            else {
                e10++;   /* digit not stored */
                sticky |= c != '0';
            }
        }
        if (any) {
            int e = parse_exponent(&p, 'e');
            if (sticky) { digits[nd++] = '1'; e10--; }
            while (nd && digits[nd - 1] == '0') { nd--; e10++; }
            if (e > 0 && e10 > 1000000 - e) e10 = 1000000;
            else if (e < 0 && e10 < -1000000 - e) e10 = -1000000;
            else e10 += e;
            r.kind = P_NUMBER;
            r.nd = nd;
            r.e10 = e10;
            r.end = p;
        }
    }
    return r;
}

static fp_value_t convert(const fp_format_t* f, const parsed_t* r) {
    fp_value_t zero = { 0, f->kmin, 0 };
    if (r->hex) return binary_round(f, r->hi, r->lo, r->e2, r->sticky);
    if (!r->nd) return zero;
    return decimal_round(f, r->digits, r->nd, r->e10);
}

double strtod(const char* nptr, char** endptr) {
    parsed_t r = parse(nptr);
    if (endptr) *endptr = (char*)r.end;
    double result = 0.0;
    if (r.kind == P_INF) result = HUGE_VAL;
    else if (r.kind == P_NAN) result = NAN;
    else if (r.kind == P_NUMBER) {
        fp_value_t v = convert(&FMT_DOUBLE, &r);
        union { uint64_t u; double d; } b;
        if (v.inf) b.d = HUGE_VAL;
        else if (v.m < m_top(&FMT_DOUBLE)) b.u = v.m;
        else b.u = ((uint64_t)(v.k + 1075) << 52) | (v.m & 0xFFFFFFFFFFFFFull);
        result = b.d;
    }
    return r.negative ? -result : result;
}

float strtof(const char* nptr, char** endptr) {
    parsed_t r = parse(nptr);
    if (endptr) *endptr = (char*)r.end;
    float result = 0.0f;
    if (r.kind == P_INF) result = HUGE_VALF;
    else if (r.kind == P_NAN) result = __builtin_nanf("");
    else if (r.kind == P_NUMBER) {
        fp_value_t v = convert(&FMT_FLOAT, &r);
        union { uint32_t u; float f; } b;
        if (v.inf) b.f = HUGE_VALF;
        else if (v.m < m_top(&FMT_FLOAT)) b.u = (uint32_t)v.m;
        else b.u = ((uint32_t)(v.k + 150) << 23) | ((uint32_t)v.m & 0x7FFFFFu);
        result = b.f;
    }
    return r.negative ? -result : result;
}

long double strtold(const char* nptr, char** endptr) {
    parsed_t r = parse(nptr);
    if (endptr) *endptr = (char*)r.end;
    long double result = 0.0L;
    if (r.kind == P_INF) result = HUGE_VALL;
    else if (r.kind == P_NAN) result = __builtin_nanl("");
    else if (r.kind == P_NUMBER) {
        fp_value_t v = convert(&FMT_LDOUBLE, &r);
        union { long double ld; struct { uint64_t m; uint16_t se; } p; } b;
        b.ld = 0.0L;
        if (v.inf) b.ld = HUGE_VALL;
        else {
            b.p.m = v.m;
            b.p.se = v.m < m_top(&FMT_LDOUBLE) ? 0 : (uint16_t)(v.k + 16383 + 63);
        }
        result = b.ld;
    }
    return r.negative ? -result : result;
}

double atof(const char* nptr) {
    return strtod(nptr, NULL);
}
