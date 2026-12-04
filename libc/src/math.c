/* CykOS libm.
 *
 * Transcendental functions use the x87 instructions (fsin, fcos, fptan,
 * fpatan, fyl2x, fyl2xp1, f2xm1, fscale, fprem), evaluated in 80-bit extended
 * precision and rounded once to double, which gives results within about one
 * unit in the last place. sqrt uses SSE2 sqrtsd and is correctly rounded (user
 * programs require SSE2). Rounding, classification and bit-manipulation
 * functions are exact. errno is not set; results follow C99 Annex F for
 * special values (NaN, infinities, signed zeros). */
#include <math.h>
#include <stdint.h>

typedef long double ld;
typedef union { double d; uint64_t u; } bits_t;

static inline uint64_t to_bits(double x) { bits_t b = { x }; return b.u; }
static inline double from_bits(uint64_t u) { bits_t b; b.u = u; return b.d; }

/* ---- x87 primitives ---------------------------------------------------- */

static inline ld x87_ln2(void) { ld r; __asm__("fldln2" : "=t"(r)); return r; }
static inline ld x87_lg2(void) { ld r; __asm__("fldlg2" : "=t"(r)); return r; }
static inline ld x87_l2e(void) { ld r; __asm__("fldl2e" : "=t"(r)); return r; }
static inline ld x87_pi(void) { ld r; __asm__("fldpi" : "=t"(r)); return r; }

/* y * log2(x) */
static inline ld x87_yl2x(ld x, ld y) {
    ld r;
    __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

/* y * log2(x + 1), for |x| < 1 - sqrt(2)/2 */
static inline ld x87_yl2xp1(ld x, ld y) {
    ld r;
    __asm__("fyl2xp1" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

/* atan2(y, x) */
static inline ld x87_atan2(ld y, ld x) {
    ld r;
    __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

static inline ld x87_rint(ld x) { ld r; __asm__("frndint" : "=t"(r) : "0"(x)); return r; }
static inline ld x87_scale(ld x, ld e) { ld r; __asm__("fscale" : "=t"(r) : "0"(x), "u"(e)); return r; }
static inline ld x87_2xm1(ld x) { ld r; __asm__("f2xm1" : "=t"(r) : "0"(x)); return r; }

/* x - n*y with n = trunc(x/y) (fprem) or the nearest integer (fprem1). */
static inline ld x87_fprem(ld x, ld y) {
    ld r;
    __asm__("1: fprem\n\tfnstsw %%ax\n\ttestw $0x400, %%ax\n\tjnz 1b" : "=t"(r) : "0"(x), "u"(y) : "ax", "cc");
    return r;
}
static inline ld x87_fprem1(ld x, ld y) {
    ld r;
    __asm__("1: fprem1\n\tfnstsw %%ax\n\ttestw $0x400, %%ax\n\tjnz 1b" : "=t"(r) : "0"(x), "u"(y) : "ax", "cc");
    return r;
}

/* 2^x for finite x, in extended precision. */
static ld x87_exp2(ld x) {
    if (x > 20000.0L) x = 20000.0L;
    if (x < -20000.0L) x = -20000.0L;
    ld whole = x87_rint(x);
    ld r = x87_2xm1(x - whole) + 1.0L;
    return x87_scale(r, whole);
}

/* ---- classification and bit manipulation ------------------------------- */

int __fpclassify(double x) {
    uint64_t u = to_bits(x);
    int e = (int)(u >> 52) & 0x7FF;
    uint64_t m = u & 0xFFFFFFFFFFFFFull;
    if (e == 0x7FF) return m ? FP_NAN : FP_INFINITE;
    if (e == 0) return m ? FP_SUBNORMAL : FP_ZERO;
    return FP_NORMAL;
}

double fabs(double x) { return from_bits(to_bits(x) & ~(1ull << 63)); }
double copysign(double x, double y) {
    return from_bits((to_bits(x) & ~(1ull << 63)) | (to_bits(y) & (1ull << 63)));
}
double nan(const char* tag) { (void)tag; return NAN; }

double trunc(double x) {
    uint64_t u = to_bits(x);
    int e = (int)((u >> 52) & 0x7FF) - 1023;
    if (e >= 52) return x;                               /* integral, inf or NaN */
    if (e < 0) return from_bits(u & (1ull << 63));       /* |x| < 1: signed zero */
    return from_bits(u & ~(0xFFFFFFFFFFFFFull >> e));
}

double floor(double x) {
    double t = trunc(x);
    return (x < 0.0 && t != x) ? t - 1.0 : t;
}

double ceil(double x) {
    double t = trunc(x);
    if (x > 0.0 && t != x) return t + 1.0;
    return t == 0.0 ? copysign(0.0, x) : t;
}

double round(double x) {
    double t = trunc(x);
    if (fabs(x - t) >= 0.5) t += copysign(1.0, x);   /* x - t is exact */
    return t;
}

double rint(double x) {
    if (!isfinite(x) || fabs(x) >= 4503599627370496.0) return x;
    return copysign((double)x87_rint(x), x);
}
double nearbyint(double x) { return rint(x); }

long lrint(double x) { return (long)rint(x); }
long long llrint(double x) { return (long long)rint(x); }
long lround(double x) { return (long)round(x); }
long long llround(double x) { return (long long)round(x); }

double modf(double x, double* integer_part) {
    double whole = trunc(x);
    if (integer_part) *integer_part = whole;
    if (isinf(x)) return copysign(0.0, x);
    return x - whole == 0.0 ? copysign(0.0, x) : x - whole;
}

double frexp(double x, int* exponent) {
    uint64_t u = to_bits(x);
    int e = (int)((u >> 52) & 0x7FF);
    if (e == 0) {
        if (!(u << 1)) { if (exponent) *exponent = 0; return x; }   /* zero */
        u = to_bits(x * 18014398509481984.0);                       /* subnormal: * 2^54 */
        e = (int)((u >> 52) & 0x7FF) - 54;
    } else if (e == 0x7FF) {
        if (exponent) *exponent = 0;
        return x;
    }
    if (exponent) *exponent = e - 1022;
    return from_bits((u & ~(0x7FFull << 52)) | (1022ull << 52));      /* [0.5, 1) */
}

/* x * 2^n, rounded once (exact in extended precision, then to double). */
double ldexp(double x, int n) {
    if (!isfinite(x) || x == 0.0) return x;
    if (n > 40000) n = 40000;
    if (n < -40000) n = -40000;
    return (double)x87_scale(x, n);
}
double scalbn(double x, int n) { return ldexp(x, n); }
double scalbln(double x, long n) { return ldexp(x, (int)n); }

int ilogb(double x) {
    if (x == 0.0) return FP_ILOGB0;
    if (isnan(x)) return FP_ILOGBNAN;
    if (isinf(x)) return 0x7FFFFFFF;
    int e;
    frexp(x, &e);
    return e - 1;
}

double logb(double x) {
    if (x == 0.0) return -HUGE_VAL;
    if (!isfinite(x)) return x * x;
    return ilogb(x);
}

double nextafter(double x, double y) {
    if (isnan(x) || isnan(y)) return x + y;
    if (x == y) return y;
    if (x == 0.0) return copysign(from_bits(1), y);
    uint64_t u = to_bits(x);
    if ((x < y) == (x > 0.0)) u++;
    else u--;
    return from_bits(u);
}

double fmin(double x, double y) { return isnan(x) ? y : isnan(y) ? x : (x < y || (x == y && signbit(x))) ? x : y; }
double fmax(double x, double y) { return isnan(x) ? y : isnan(y) ? x : (x > y || (x == y && !signbit(x))) ? x : y; }
double fdim(double x, double y) { return isnan(x) || isnan(y) ? x + y : x > y ? x - y : 0.0; }
double fma(double x, double y, double z) { return (double)((ld)x * y + z); }

/* ---- remainders ---------------------------------------------------------- */

double fmod(double x, double y) {
    if (isnan(x) || isnan(y) || isinf(x) || y == 0.0) return NAN;
    if (isinf(y)) return x;
    return (double)x87_fprem(x, y);   /* exact */
}

double remainder(double x, double y) {
    if (isnan(x) || isnan(y) || isinf(x) || y == 0.0) return NAN;
    if (isinf(y)) return x;
    return (double)x87_fprem1(x, y);
}

/* ---- roots and powers ---------------------------------------------------- */

double sqrt(double x) {
    double r;
    __asm__("sqrtsd %1, %%xmm0\n\tmovsd %%xmm0, %0" : "=m"(r) : "m"(x) : "xmm0");
    return r;
}

double cbrt(double x) {
    if (!isfinite(x) || x == 0.0) return x;
    ld a = fabs(x);
    ld r = x87_exp2(x87_yl2x(a, 1.0L / 3.0L));
    r = r - (r * r * r - a) / (3.0L * r * r);         /* Newton step */
    return copysign((double)r, x);
}

double hypot(double x, double y) {
    if (isinf(x) || isinf(y)) return HUGE_VAL;
    if (isnan(x) || isnan(y)) return NAN;
    ld s = (ld)x * x + (ld)y * y;                    /* no overflow in extended range */
    ld r;
    __asm__("fsqrt" : "=t"(r) : "0"(s));
    return (double)r;
}

static int is_integer(double y) { return isfinite(y) && trunc(y) == y; }
static int is_odd_integer(double y) {
    return is_integer(y) && fabs(y) < 9007199254740992.0 && fmod(y, 2.0) != 0.0;
}

double pow(double x, double y) {
    if (y == 0.0 || x == 1.0) return 1.0;
    if (isnan(x) || isnan(y)) return NAN;
    if (isinf(y)) {
        if (x == -1.0) return 1.0;
        int big = fabs(x) > 1.0;
        return (big == (y > 0.0)) ? HUGE_VAL : 0.0;
    }
    int odd = is_odd_integer(y);
    if (x == 0.0) {
        if (y < 0.0) return odd ? copysign(HUGE_VAL, x) : HUGE_VAL;
        return odd ? x : 0.0;
    }
    if (isinf(x)) {
        if (x > 0.0) return y > 0.0 ? HUGE_VAL : 0.0;
        if (y > 0.0) return odd ? -HUGE_VAL : HUGE_VAL;
        return odd ? -0.0 : 0.0;
    }
    if (x < 0.0 && !is_integer(y)) return NAN;

    ld a = fabs(x);
    ld r;
    if (is_integer(y) && fabs(y) <= 1024.0) {
        /* Square-and-multiply in extended precision. */
        unsigned int n = (unsigned int)fabs(y);
        ld factor = a;
        r = 1.0L;
        while (n) {
            if (n & 1u) r *= factor;
            n >>= 1;
            if (n) factor *= factor;
        }
        if (y < 0.0) r = 1.0L / r;
    } else {
        ld e = x87_yl2x(a, y);                       /* y * log2|x| */
        if (e > 16400.0L) return x < 0.0 && odd ? -HUGE_VAL : HUGE_VAL;
        if (e < -16500.0L) return x < 0.0 && odd ? -0.0 : 0.0;
        r = x87_exp2(e);
    }
    double d = (double)r;
    return x < 0.0 && odd ? -d : d;
}

/* ---- exponentials and logarithms ----------------------------------------- */

double exp2(double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return x > 0.0 ? x : 0.0;
    return (double)x87_exp2(x);
}

double exp(double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return x > 0.0 ? x : 0.0;
    if (x > 710.0) return HUGE_VAL;
    if (x < -746.0) return 0.0;
    return (double)x87_exp2(x * x87_l2e());
}

double expm1(double x) {
    if (isnan(x) || x == 0.0) return x;
    if (isinf(x)) return x > 0.0 ? x : -1.0;
    if (x > 710.0) return HUGE_VAL;
    if (x < -50.0) return -1.0;
    ld e = x * x87_l2e();
    if (fabsl(e) <= 1.0L) return (double)x87_2xm1(e);   /* accurate near zero */
    return (double)(x87_exp2(e) - 1.0L);
}

static double log_base(double x, ld scale) {
    if (isnan(x)) return x;
    if (x < 0.0) return NAN;
    if (x == 0.0) return -HUGE_VAL;
    if (isinf(x)) return x;
    return (double)x87_yl2x(x, scale);
}

double log(double x) { return log_base(x, x87_ln2()); }
double log2(double x) { return log_base(x, 1.0L); }
double log10(double x) { return log_base(x, x87_lg2()); }

double log1p(double x) {
    if (isnan(x) || x == 0.0) return x;
    if (x < -1.0) return NAN;
    if (x == -1.0) return -HUGE_VAL;
    if (isinf(x)) return x;
    if (fabs(x) < 0.29) return (double)x87_yl2xp1(x, x87_ln2());
    return (double)x87_yl2x(1.0L + x, x87_ln2());
}

/* ---- trigonometry ------------------------------------------------------- */

/* Bits of 2/pi after the binary point, most significant first (1280 bits). */
static const uint32_t g_two_over_pi[40] = {
    0xA2F9836Eu, 0x4E441529u, 0xFC2757D1u, 0xF534DDC0u, 0xDB629599u, 0x3C439041u,
    0xFE5163ABu, 0xDEBBC561u, 0xB7246E3Au, 0x424DD2E0u, 0x06492EEAu, 0x09D1921Cu,
    0xFE1DEB1Cu, 0xB129A73Eu, 0xE88235F5u, 0x2EBB4484u, 0xE99C7026u, 0xB45F7E41u,
    0x3991D639u, 0x835339F4u, 0x9C845F8Bu, 0xBDF9283Bu, 0x1FF897FFu, 0xDE05980Fu,
    0xEF2F118Bu, 0x5A0A6D1Fu, 0x6D367ECFu, 0x27CB09B7u, 0x4F463F66u, 0x9E5FEA2Du,
    0x7527BAC7u, 0xEBE5F17Bu, 0x3D0739F7u, 0x8A5292EAu, 0x6BFB5FB1u, 0x1F8D5D08u,
    0x56033046u, 0xFC7B6BABu, 0xF0CFBC20u, 0x9AF4361Du
};

/* 32 bits of 2/pi starting at bit `start` (1 = first bit after the point). */
static uint32_t two_over_pi_bits(int start) {
    int w = (start - 1) / 32, o = (start - 1) % 32;
    uint32_t hi = w < 40 ? g_two_over_pi[w] : 0;
    uint32_t lo = w + 1 < 40 ? g_two_over_pi[w + 1] : 0;
    return o ? (hi << o) | (lo >> (32 - o)) : hi;
}

static int big_bit(const uint32_t* v, int i) { return i >= 0 && (v[i / 32] >> (i % 32)) & 1u; }

/* Reduces |x| (finite, >= pi/4) exactly (Payne-Hanek): |x| = (4n + q) * pi/2 + r
 * with |r| <= pi/4. Returns r in extended precision; *quadrant = q. */
static ld reduce_pio2(double x, int* quadrant) {
    uint64_t u = to_bits(x);
    int biased = (int)((u >> 52) & 0x7FF);
    uint64_t m = (u & 0xFFFFFFFFFFFFFull) | (1ull << 52);
    int k = biased - 1075;                      /* |x| = m * 2^k */

    /* Bits b_i of 2/pi with i <= k - 2 only add multiples of 4: skip them. */
    int i0 = k - 1 > 1 ? k - 1 : 1;
    uint32_t window[8];                         /* little-endian 256-bit window */
    for (int j = 0; j < 8; j++) window[7 - j] = two_over_pi_bits(i0 + 32 * j);

    /* P = m * window; |x| * 2/pi = P * 2^-s (mod 4). */
    uint32_t p[11] = { 0 };
    uint32_t mpart[2] = { (uint32_t)m, (uint32_t)(m >> 32) };
    for (int a = 0; a < 2; a++) {
        uint64_t carry = 0;
        for (int b = 0; b < 8; b++) {
            uint64_t t = (uint64_t)mpart[a] * window[b] + p[a + b] + carry;
            p[a + b] = (uint32_t)t;
            carry = t >> 32;
        }
        for (int c = a + 8; carry && c < 11; c++) {
            uint64_t t = (uint64_t)p[c] + carry;
            p[c] = (uint32_t)t;
            carry = t >> 32;
        }
    }
    int s = i0 + 255 - k;                       /* fraction bits in P */
    int q = big_bit(p, s) | (big_bit(p, s + 1) << 1);

    /* Fraction f = P mod 2^s; use f - 1 (and the next quadrant) when f >= 1/2. */
    uint32_t f[11];
    for (int c = 0; c < 11; c++) {
        int lo = c * 32;
        uint32_t mask = lo + 32 <= s ? 0xFFFFFFFFu : lo >= s ? 0u : (1u << (s - lo)) - 1u;
        f[c] = p[c] & mask;
    }
    int negative = big_bit(p, s - 1);
    if (negative) {
        uint64_t carry = 1;
        for (int c = 0; c < 11; c++) {
            int lo = c * 32;
            uint32_t mask = lo + 32 <= s ? 0xFFFFFFFFu : lo >= s ? 0u : (1u << (s - lo)) - 1u;
            uint64_t t = (uint64_t)(~f[c] & mask) + carry;
            f[c] = (uint32_t)t & mask;
            carry = t >> 32;
        }
        q++;
    }
    *quadrant = q & 3;

    int top = s - 1;
    while (top >= 0 && !big_bit(f, top)) top--;
    if (top < 0) return 0.0L;
    uint64_t mant = 0;
    for (int b = 0; b < 64; b++) mant = (mant << 1) | (uint64_t)big_bit(f, top - b);
    ld r = x87_scale((ld)mant, (ld)(top - 63 - s)) * (x87_pi() / 2.0L);
    return negative ? -r : r;
}

static inline ld x87_sin(ld r) { __asm__("fsin" : "=t"(r) : "0"(r)); return r; }
static inline ld x87_cos(ld r) { __asm__("fcos" : "=t"(r) : "0"(r)); return r; }
static inline ld x87_tan(ld r) { __asm__("fptan\n\tfstp %%st(0)" : "=t"(r) : "0"(r)); return r; }

/* sin (want_cos = 0) or cos (1) of finite x. */
static double sin_cos(double x, int want_cos) {
    double a = fabs(x);
    if (a <= 0.78539816339744828) {
        if (want_cos) return (double)x87_cos(x);
        return x == 0.0 ? x : (double)x87_sin(x);
    }
    int q;
    ld r = reduce_pio2(a, &q);
    q = (q + want_cos) & 3;                     /* cos(x) = sin(x + pi/2) */
    ld v = (q & 1) ? x87_cos(r) : x87_sin(r);
    if (q & 2) v = -v;
    if (!want_cos && x < 0.0) v = -v;
    return (double)v;
}

double sin(double x) { return isfinite(x) ? sin_cos(x, 0) : NAN; }
double cos(double x) { return isfinite(x) ? sin_cos(x, 1) : NAN; }

double tan(double x) {
    if (!isfinite(x)) return NAN;
    double a = fabs(x);
    if (a <= 0.78539816339744828) return x == 0.0 ? x : (double)x87_tan(x);
    int q;
    ld r = reduce_pio2(a, &q);
    ld v = (q & 1) ? -1.0L / x87_tan(r) : x87_tan(r);
    return (double)(x < 0.0 ? -v : v);
}

double atan2(double y, double x) {
    if (isnan(x) || isnan(y)) return x + y;
    return (double)x87_atan2(y, x);
}

double atan(double x) {
    if (isnan(x) || x == 0.0) return x;
    return (double)x87_atan2(x, 1.0L);
}

double asin(double x) {
    if (isnan(x) || x == 0.0) return x;
    if (fabs(x) > 1.0) return NAN;
    ld c = (1.0L - x) * (1.0L + x);
    __asm__("fsqrt" : "=t"(c) : "0"(c));
    return (double)x87_atan2(x, c);
}

double acos(double x) {
    if (isnan(x)) return x;
    if (fabs(x) > 1.0) return NAN;
    ld s = (1.0L - x) * (1.0L + x);
    __asm__("fsqrt" : "=t"(s) : "0"(s));
    return (double)x87_atan2(s, x);
}

/* ---- hyperbolic -------------------------------------------------------- */

double sinh(double x) {
    if (!isfinite(x) || x == 0.0) return x;
    double a = fabs(x);
    if (a > 711.0) return copysign(HUGE_VAL, x);
    ld e = a * x87_l2e();
    ld em1 = fabsl(e) <= 1.0L ? x87_2xm1(e) : x87_exp2(e) - 1.0L;   /* extended: no overflow */
    return copysign((double)((em1 + em1 / (em1 + 1.0L)) / 2.0L), x);
}

double cosh(double x) {
    if (isnan(x)) return x;
    double a = fabs(x);
    if (a > 710.5) return HUGE_VAL;
    ld e = x87_exp2(a * x87_l2e());
    return (double)((e + 1.0L / e) / 2.0L);
}

double tanh(double x) {
    if (isnan(x) || x == 0.0) return x;
    double a = fabs(x);
    if (a > 22.0) return copysign(1.0, x);
    ld e = expm1(2.0 * a);
    return copysign((double)(e / (e + 2.0L)), x);
}

double asinh(double x) {
    if (!isfinite(x) || x == 0.0) return x;
    ld a = fabs(x);
    ld r;
    if (a > 1e10L) r = x87_yl2x(a, x87_ln2()) + x87_ln2();
    else {
        ld s = a * a + 1.0L;
        __asm__("fsqrt" : "=t"(s) : "0"(s));
        r = log1p((double)(a + a * a / (1.0L + s)));
    }
    return copysign((double)r, x);
}

double acosh(double x) {
    if (isnan(x)) return x;
    if (x < 1.0) return NAN;
    if (isinf(x)) return x;
    ld a = x;
    if (a > 1e10L) return (double)(x87_yl2x(a, x87_ln2()) + x87_ln2());
    ld s = (a - 1.0L) * (a + 1.0L);
    __asm__("fsqrt" : "=t"(s) : "0"(s));
    return (double)x87_yl2x(a + s, x87_ln2());
}

double atanh(double x) {
    if (isnan(x) || x == 0.0) return x;
    double a = fabs(x);
    if (a > 1.0) return NAN;
    if (a == 1.0) return copysign(HUGE_VAL, x);
    return copysign(0.5 * log1p(2.0 * a / (1.0 - a)), x);
}

/* ---- float versions ----------------------------------------------------- */

#define FLOAT1(name) float name##f(float x) { return (float)name(x); }
#define FLOAT2(name) float name##f(float x, float y) { return (float)name(x, y); }
FLOAT1(sin) FLOAT1(cos) FLOAT1(tan) FLOAT1(asin) FLOAT1(acos) FLOAT1(atan)
FLOAT1(sinh) FLOAT1(cosh) FLOAT1(tanh) FLOAT1(asinh) FLOAT1(acosh) FLOAT1(atanh)
FLOAT1(exp) FLOAT1(exp2) FLOAT1(expm1) FLOAT1(log) FLOAT1(log2) FLOAT1(log10) FLOAT1(log1p)
FLOAT1(sqrt) FLOAT1(cbrt) FLOAT1(fabs) FLOAT1(floor) FLOAT1(ceil) FLOAT1(trunc)
FLOAT1(round) FLOAT1(rint) FLOAT1(nearbyint) FLOAT1(logb)
FLOAT2(atan2) FLOAT2(pow) FLOAT2(fmod) FLOAT2(remainder) FLOAT2(hypot) FLOAT2(copysign)
FLOAT2(fmin) FLOAT2(fmax) FLOAT2(fdim) FLOAT2(nextafter)
float ldexpf(float x, int n) { return (float)ldexp(x, n); }
float scalbnf(float x, int n) { return (float)ldexp(x, n); }
float frexpf(float x, int* e) { return (float)frexp(x, e); }
float modff(float x, float* ip) { double w; float r = (float)modf(x, &w); if (ip) *ip = (float)w; return r; }
float fmaf(float x, float y, float z) { return (float)((double)x * y + z); }
long lroundf(float x) { return lround(x); }
long lrintf(float x) { return lrint(x); }
int ilogbf(float x) { return ilogb(x); }
float nanf(const char* tag) { (void)tag; return __builtin_nanf(""); }

/* long double: the common functions, at extended precision where cheap. */
long double fabsl(long double x) { return x < 0.0L || (x == 0.0L && signbit(x)) ? -x : x; }
long double sqrtl(long double x) { ld r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }
long double floorl(long double x) { return floor((double)x); }
long double ceill(long double x) { return ceil((double)x); }
long double fmodl(long double x, long double y) { return fmod((double)x, (double)y); }
long double powl(long double x, long double y) { return pow((double)x, (double)y); }
long double expl(long double x) { return exp((double)x); }
long double logl(long double x) { return log((double)x); }
long double frexpl(long double x, int* e) { return frexp((double)x, e); }
long double ldexpl(long double x, int n) { return ldexp((double)x, n); }
