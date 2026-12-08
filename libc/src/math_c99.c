/* The rest of C99 <math.h>: erf, erfc, lgamma, tgamma, remquo, nexttoward,
 * and the float and long double forms math.c does not define.
 *
 * long double rounding, scaling, remainder and manipulation functions are
 * exact (x87 instructions or bit manipulation). long double transcendental
 * functions are computed at double precision. erf and erfc use a series
 * and a continued fraction, lgamma and tgamma the Stirling series (and
 * lgamma a Taylor series near its zeros at 1 and 2), all evaluated in long
 * double; results are within about 1 ulp of double. */
#include <math.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>

int signgam;

/* ---- x87 helpers ---- */

static long double x87_round_with(long double x, unsigned int mode) {
    unsigned short cw, rounding;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    rounding = (unsigned short)((cw & ~0x0C00u) | (mode << 10));
    __asm__ __volatile__("fldcw %0" : : "m"(rounding));
    __asm__ __volatile__("frndint" : "+t"(x));
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
    return x;
}

#define RC_NEAREST 0u
#define RC_TRUNC   3u

long double rintl(long double x) {
    __asm__ __volatile__("frndint" : "+t"(x));   /* current rounding mode */
    return x;
}

long double nearbyintl(long double x) { return rintl(x); }
long double truncl(long double x) { return x87_round_with(x, RC_TRUNC); }

long double roundl(long double x) {
    if (!isfinite(x)) return x;
    long double t = truncl(x);
    if (fabsl(x - t) >= 0.5L) t += x < 0 ? -1.0L : 1.0L;
    return t;
}

long lrintl(long double x) { return (long)rintl(x); }
long long llrintl(long double x) { return (long long)rintl(x); }
long lroundl(long double x) { return (long)roundl(x); }
long long llroundl(long double x) { return (long long)roundl(x); }
long long llrintf(float x) { return (long long)rintf(x); }
long long llroundf(float x) { return (long long)roundf(x); }

long double scalbnl(long double x, int n) {
    long double r;
    __asm__("fscale" : "=t"(r) : "0"(x), "u"((long double)n));
    return r;
}

long double scalblnl(long double x, long n) {
    long double r;
    __asm__("fscale" : "=t"(r) : "0"(x), "u"((long double)n));
    return r;
}

float scalblnf(float x, long n) {
    if (n > 1000) n = 1000;
    if (n < -1000) n = -1000;
    return scalbnf(x, (int)n);
}

long double logbl(long double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return fabsl(x);
    if (x == 0) { errno = ERANGE; return -HUGE_VALL; }
    long double mantissa, exponent;
    __asm__("fxtract" : "=t"(mantissa), "=u"(exponent) : "0"(x));
    (void)mantissa;
    return exponent;
}

int ilogbl(long double x) {
    if (isnan(x)) return FP_ILOGBNAN;
    if (isinf(x)) return 2147483647;
    if (x == 0) return FP_ILOGB0;
    return (int)logbl(x);
}

long double modfl(long double x, long double* integer_part) {
    long double i = truncl(x);
    *integer_part = i;
    if (isinf(x)) return copysignl(0.0L, x);
    return copysignl(x - i, x);
}

long double copysignl(long double x, long double y) {
    return __builtin_copysignl(x, y);
}

long double nanl(const char* tag) {
    (void)tag;
    return __builtin_nanl("");
}

/* fprem1 leaves the IEEE remainder and the low three quotient bits in the
 * status word (C0 = Q2, C3 = Q1, C1 = Q0). */
static long double x87_remainder(long double x, long double y, int* quotient_bits) {
    unsigned short sw;
    do {
        __asm__ __volatile__("fprem1\n\tfnstsw %%ax" : "+t"(x), "=a"(sw) : "u"(y));
    } while (sw & 0x0400);                      /* C2: reduction incomplete */
    if (quotient_bits)
        *quotient_bits = ((sw >> 8) & 1) << 2 | ((sw >> 14) & 1) << 1 | ((sw >> 9) & 1);
    return x;
}

long double remainderl(long double x, long double y) {
    if (isnan(x) || isnan(y)) return x + y;
    if (isinf(x) || y == 0) { errno = EDOM; return __builtin_nanl(""); }
    return x87_remainder(x, y, NULL);
}

long double remquol(long double x, long double y, int* quo) {
    *quo = 0;
    if (isnan(x) || isnan(y)) return x + y;
    if (isinf(x) || y == 0) { errno = EDOM; return __builtin_nanl(""); }
    int bits;
    long double r = x87_remainder(x, y, &bits);
    *quo = (signbit(x) != signbit(y)) ? -bits : bits;
    return r;
}

double remquo(double x, double y, int* quo) {
    return (double)remquol(x, y, quo);
}

float remquof(float x, float y, int* quo) {
    return (float)remquol(x, y, quo);
}

long double fmaxl(long double x, long double y) {
    if (isnan(x)) return y;
    if (isnan(y)) return x;
    if (x == y) return signbit(x) ? y : x;      /* fmax(-0, +0) = +0 */
    return x > y ? x : y;
}

long double fminl(long double x, long double y) {
    if (isnan(x)) return y;
    if (isnan(y)) return x;
    if (x == y) return signbit(x) ? x : y;
    return x < y ? x : y;
}

long double fdiml(long double x, long double y) {
    if (isnan(x) || isnan(y)) return x + y;
    return x > y ? x - y : 0.0L;
}

/* The x87 80-bit format: an explicit integer bit (bit 63 of the mantissa),
 * a 15-bit exponent and the sign. */
typedef union {
    long double value;
    struct {
        uint64_t mantissa;
        uint16_t sign_exponent;
    } bits;
} ldbl_bits_t;

long double nextafterl(long double x, long double y) {
    if (isnan(x) || isnan(y)) return x + y;
    if (x == y) return y;
    ldbl_bits_t u;
    u.value = x;
    if (x == 0) {
        u.bits.mantissa = 1;                     /* smallest subnormal */
        u.bits.sign_exponent = signbit(y) ? 0x8000 : 0;
        return u.value;
    }
    unsigned int sign = u.bits.sign_exponent & 0x8000u;
    unsigned int exponent = u.bits.sign_exponent & 0x7FFFu;
    uint64_t mantissa = u.bits.mantissa;
    if ((x < y) == (x > 0)) {                    /* away from zero */
        if (mantissa == UINT64_MAX) {
            mantissa = 0x8000000000000000ull;
            exponent++;
        } else {
            mantissa++;
            if (exponent == 0 && mantissa == 0x8000000000000000ull) exponent = 1;
        }
    } else {                                     /* towards zero */
        if (exponent > 0 && mantissa == 0x8000000000000000ull) {
            exponent--;
            mantissa = exponent == 0 ? 0x7FFFFFFFFFFFFFFFull : UINT64_MAX;
        } else {
            mantissa--;
        }
    }
    u.bits.mantissa = mantissa;
    u.bits.sign_exponent = (uint16_t)(sign | exponent);
    if (exponent == 0x7FFF || (exponent == 0 && mantissa == 0)) errno = ERANGE;
    return u.value;
}

long double nexttowardl(long double x, long double y) { return nextafterl(x, y); }

double nexttoward(double x, long double y) {
    if (isnan(x) || isnan(y)) return x + y;
    if ((long double)x == y) return (double)y;
    return nextafter(x, (long double)x < y ? INFINITY : -INFINITY);
}

float nexttowardf(float x, long double y) {
    if (isnan(x) || isnan(y)) return x + y;
    if ((long double)x == y) return (float)y;
    return nextafterf(x, (long double)x < y ? INFINITY : -INFINITY);
}

/* ---- Error function ---- */

#define SQRT_PI_L 1.772453850905516027298167483341145183L

/* erf(x) = 2/sqrt(pi) * exp(-x^2) * sum (2x^2)^n x / (1*3*...*(2n+1));
 * every term is positive, so the sum does not cancel. For |x| < 1.5. */
static long double erf_series(long double x) {
    long double x2 = x * x, term = x, sum = x;
    for (int n = 1; n < 400; n++) {
        term *= 2.0L * x2 / (2 * n + 1);
        sum += term;
        if (fabsl(term) <= fabsl(sum) * 1e-21L) break;
    }
    return 2.0L / SQRT_PI_L * expl(-x2) * sum;
}

/* erfc(x) for x >= 1.5, from its continued fraction (modified Lentz). */
static long double erfc_fraction(long double x) {
    const long double tiny = 1e-4000L;
    long double f = x, c = x, d = 0;
    for (int n = 1; n < 5000; n++) {
        long double a = n * 0.5L;
        d = x + a * d;
        if (d == 0) d = tiny;
        c = x + a / c;
        if (c == 0) c = tiny;
        d = 1.0L / d;
        long double delta = c * d;
        f *= delta;
        if (fabsl(delta - 1.0L) < 1e-20L) break;
    }
    return expl(-x * x) / SQRT_PI_L / f;
}

double erf(double x) {
    if (isnan(x)) return x;
    long double ax = fabsl(x);
    if (ax > 6.0L) return x < 0 ? -1.0 : 1.0;
    if (ax < 1.5L) return (double)erf_series(x);
    long double r = 1.0L - erfc_fraction(ax);
    return (double)(x < 0 ? -r : r);
}

double erfc(double x) {
    if (isnan(x)) return x;
    if (x <= -1.5) return (double)(2.0L - erfc_fraction(-(long double)x));
    if (x < 1.5) return (double)(1.0L - erf_series(x));
    if (x > 107.0) return 0.0;                   /* underflows */
    return (double)erfc_fraction(x);
}

float erff(float x) { return (float)erf(x); }
float erfcf(float x) { return (float)erfc(x); }
long double erfl(long double x) { return erf((double)x); }
long double erfcl(long double x) { return erfc((double)x); }

/* ---- Gamma function ----
 * For x >= 12 the Stirling series, whose coefficients B(2k)/(2k(2k-1)) are
 * exact; smaller positive x are shifted up with Gamma(x+1) = x Gamma(x),
 * and negative x use the reflection formula. */

#define LOG_SQRT_2PI_L 0.918938533204672741780329736405617640L
#define SQRT_2PI_L     2.506628274631000502415765284811045253L
#define INV_E_L        0.367879441171442321595523770161460867L
#define PI_L           3.141592653589793238462643383279502884L
#define STIRLING_MIN   12.0L

/* log(Gamma(x)) - ((x - 1/2) log x - x + log sqrt(2 pi)), for x >= 12. */
static long double stirling_series(long double x) {
    long double z = 1.0L / (x * x);
    return (1.0L / 12 + z * (-1.0L / 360 + z * (1.0L / 1260 + z * (-1.0L / 1680 +
            z * (1.0L / 1188 + z * (-691.0L / 360360 + z * (1.0L / 156 +
            z * (-3617.0L / 122400)))))))) / x;
}

/* b^n by squaring: relative error about log2(n) long double ulps. */
static long double ipowl(long double b, unsigned int n) {
    long double r = 1.0L;
    while (n) {
        if (n & 1) r *= b;
        b *= b;
        n >>= 1;
    }
    return r;
}

/* Shifts x up to at least STIRLING_MIN; *product receives x(x+1)... */
static long double shift_up(long double x, long double* product) {
    long double p = 1.0L;
    while (x < STIRLING_MIN) {
        p *= x;
        x += 1.0L;
    }
    *product = p;
    return x;
}

/* Gamma(x) for x > 0. The large powers are taken by squaring, so exp()
 * and pow() only see arguments below 1. */
static long double gamma_positive(long double x) {
    long double product;
    x = shift_up(x, &product);
    long double p = x - 0.5L;
    long double pn = floorl(p), xn = floorl(x);
    long double power = ipowl(x, (unsigned int)pn) * (long double)pow((double)x, (double)(p - pn));
    long double decay = ipowl(INV_E_L, (unsigned int)xn) * (long double)exp((double)(xn - x));
    return SQRT_2PI_L * power * decay * expl(stirling_series(x)) / product;
}

/* log(Gamma(x)) for x > 0. */
static long double lgamma_near_two(long double z);

static long double lgamma_positive(long double x) {
    if (x >= 1.5L && x <= 2.5L) return lgamma_near_two(x - 2.0L);
    if (x >= 0.5L && x < 1.5L) return lgamma_near_two(x - 1.0L) - log1pl(x - 1.0L);
    long double product;
    x = shift_up(x, &product);
    return (x - 0.5L) * logl(x) - x + LOG_SQRT_2PI_L + stirling_series(x) - logl(product);
}

/* Near its zeros at 1 and 2, log(Gamma(x)) comes from its Taylor series:
 *   log Gamma(2 + z) = (1 - g) z + sum_{k>=2} (-1)^k (zeta(k) - 1) / k z^k
 * (g is Euler's constant; log Gamma(1 + z) is that minus log1p(z)).
 * zeta(k) - 1 is summed once by Euler-Maclaurin, whose Bernoulli
 * coefficients are exact. */
#define EULER_GAMMA_L 0.577215664901532860606512090082402431L
#define ZETA_TERMS    40
#define ZETA_SPLIT    20                         /* sum 2..19, then the tail */

static long double g_zeta_m1[ZETA_TERMS + 1];   /* zeta(k) - 1, k >= 2 */
static int g_zeta_ready;

static void zeta_init(void) {
    static const long double bernoulli[] = {     /* B2, B4, ..., B14 */
        1.0L / 6, -1.0L / 30, 1.0L / 42, -1.0L / 30, 5.0L / 66, -691.0L / 2730, 7.0L / 6,
    };
    static const long double fact[] = { 2.0L,   /* (2j)! */ 24.0L, 720.0L, 40320.0L, 3628800.0L,
                                        479001600.0L, 87178291200.0L };
    const long double n = ZETA_SPLIT;
    for (unsigned int k = 2; k <= ZETA_TERMS; k++) {
        long double s = 0.0L;
        for (unsigned int m = ZETA_SPLIT - 1; m >= 2; m--) s += 1.0L / ipowl((long double)m, k);
        long double nk = ipowl(n, k);            /* N^k */
        long double tail = n / ((long double)(k - 1) * nk) + 0.5L / nk;
        /* + sum_j B(2j)/(2j)! k(k+1)...(k+2j-2) N^(-k-2j+1) */
        long double rising = (long double)k, npow = nk * n;
        for (unsigned int j = 0; j < sizeof(bernoulli) / sizeof(bernoulli[0]); j++) {
            tail += bernoulli[j] / fact[j] * rising / npow;
            rising *= (long double)(k + 2 * j + 1) * (long double)(k + 2 * j + 2);
            npow *= n * n;
        }
        g_zeta_m1[k] = s + tail;
    }
    g_zeta_ready = 1;
}

/* log Gamma(2 + z) for |z| <= 0.5. */
static long double lgamma_near_two(long double z) {
    if (!g_zeta_ready) zeta_init();
    long double sum = 0.0L, zk = z * z;
    for (unsigned int k = 2; k <= ZETA_TERMS; k++) {
        long double t = g_zeta_m1[k] / (long double)k * zk;
        sum += (k & 1) ? -t : t;
        zk *= z;
    }
    return (1.0L - EULER_GAMMA_L) * z + sum;
}

/* sin(pi x), reduced exactly first so large x keeps its precision. */
static long double sin_pi(long double x) {
    long double r = x - 2.0L * roundl(x * 0.5L);   /* r in [-1, 1] */
    return sin((double)(PI_L * r));
}

double lgamma(double x) {
    signgam = 1;
    if (isnan(x)) return x;
    if (isinf(x)) return INFINITY;
    if (x <= 0 && x == trunc(x)) { errno = ERANGE; return INFINITY; }
    if (x > 0) return (double)lgamma_positive(x);
    /* Reflection: Gamma(x) Gamma(1-x) = pi / sin(pi x). */
    long double s = sin_pi(x);
    if (s < 0) signgam = -1;
    return (double)(logl(PI_L / fabsl(s)) - lgamma_positive(1.0L - x));
}

double tgamma(double x) {
    if (isnan(x)) return x;
    if (x == INFINITY) return x;
    if (x == 0) { errno = ERANGE; return copysign(INFINITY, x); }
    if (x < 0 && (isinf(x) || x == trunc(x))) { errno = EDOM; return __builtin_nan(""); }
    if (x > 171.7) { errno = ERANGE; return INFINITY; }
    if (x == trunc(x) && x <= 23) {              /* exact factorials */
        double r = 1;
        for (int i = 2; i < (int)x; i++) r *= i;
        return r;
    }
    if (x > 0) return (double)gamma_positive(x);
    if (x < -184) return 0.0 * sin_pi(x);        /* underflows, with the right sign */
    return (double)(PI_L / (sin_pi(x) * gamma_positive(1.0L - x)));
}

float lgammaf(float x) { return (float)lgamma(x); }
float tgammaf(float x) { return (float)tgamma(x); }
long double lgammal(long double x) { return lgamma((double)x); }
long double tgammal(long double x) { return tgamma((double)x); }

/* ---- long double functions at double precision ---- */

#define VIA_DOUBLE_1(name) \
    long double name##l(long double x) { return name((double)x); }
#define VIA_DOUBLE_2(name) \
    long double name##l(long double x, long double y) { return name((double)x, (double)y); }

VIA_DOUBLE_1(acos) VIA_DOUBLE_1(asin) VIA_DOUBLE_1(atan) VIA_DOUBLE_2(atan2)
VIA_DOUBLE_1(cos) VIA_DOUBLE_1(sin) VIA_DOUBLE_1(tan)
VIA_DOUBLE_1(acosh) VIA_DOUBLE_1(asinh) VIA_DOUBLE_1(atanh)
VIA_DOUBLE_1(cosh) VIA_DOUBLE_1(sinh) VIA_DOUBLE_1(tanh)
VIA_DOUBLE_1(exp2) VIA_DOUBLE_1(expm1) VIA_DOUBLE_1(log10) VIA_DOUBLE_1(log1p)
VIA_DOUBLE_1(log2) VIA_DOUBLE_1(cbrt) VIA_DOUBLE_2(hypot)

/* Not fused: the product is rounded to long double before the sum. */
long double fmal(long double x, long double y, long double z) {
    return x * y + z;
}
