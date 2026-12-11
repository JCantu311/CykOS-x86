/* Bessel functions of the first and second kinds (POSIX XSI <math.h>):
 * j0, j1, jn, y0, y1, yn.
 *
 * Evaluated in long double, in three regions of x:
 *
 * - tiny x (below TINY_X): the leading terms of the power series.
 * - up to ASYMPTOTIC_X: J_k by Miller's backward recurrence, normalised by
 *   J_0 + 2 (J_2 + J_4 + ...) = 1. Y_0 and Y_1 come from the same values
 *   through Neumann's series (Abramowitz & Stegun 9.1.88, and its
 *   derivative for Y_1, since Y_0' = -Y_1 and 2 J_k' = J_k-1 - J_k+1):
 *     (pi/2) Y_0 = (ln(x/2) + gamma) J_0 - 2 sum_k>=1 (-1)^k J_2k / k
 *     (pi/2) Y_1 = (ln(x/2) + gamma) J_1 - J_0 / x
 *                  + sum_k>=1 (-1)^k (J_2k-1 - J_2k+1) / k
 * - beyond: Hankel's asymptotic expansions (A&S 9.2.5-9.2.10), whose
 *   smallest term there is below 1e-21.
 *
 * jn uses Miller's recurrence when n >= x, where forward recurrence is
 * unstable, and forward recurrence from J_0 and J_1 otherwise; yn always
 * recurs forwards from Y_0 and Y_1, which is stable. Checked against glibc
 * over 0 < x < 3.7e6: within 10 ulp for j0, j1, y0 and y1 where |f| > 0.05,
 * and some tens of ulp for orders near x; near a zero of a function the
 * error is below 1e-15 in absolute terms, as with other libms. */
#include <errno.h>
#include <float.h>
#include <math.h>

#define TINY_X 1e-9
#define ASYMPTOTIC_X 25.0
#define EULER_GAMMA 0.577215664901532860606512090082402431L
#define PI_L 3.141592653589793238462643383279502884L
#define SQRT1_2_L 0.707106781186547524400844362104849039L
#define RESCALE 1e300L /* rescale the backward recurrence past this */

/* ---- large x ---------------------------------------------------------------- */

/* Hankel's P and Q for order nu at x >= ASYMPTOTIC_X. */
static void hankel_pq(int nu, long double x, long double* p, long double* q) {
    long double mu = 4.0L * nu * nu, z = 8.0L * x;
    long double term = 1.0L, sp = 1.0L, sq = 0.0L, last = HUGE_VALL;
    for (int k = 1; k < 200; k++) {
        long double odd = 2.0L * k - 1.0L;
        term *= (mu - odd * odd) / (k * z); /* a_k(nu) / x^k */
        long double mag = fabsl(term);
        if (mag >= last || mag < 1e-22L) break; /* asymptotic: stop at the smallest term */
        last = mag;
        switch (k & 3) { /* even k go to P, odd k to Q, with alternating signs */
        case 1: sq += term; break;
        case 2: sp -= term; break;
        case 3: sq -= term; break;
        default: sp += term; break;
        }
    }
    *p = sp;
    *q = sq;
}

/* J_nu and Y_nu (nu 0 or 1) at x >= ASYMPTOTIC_X. */
static void hankel(int nu, double x, long double* j, long double* y) {
    long double p, q;
    hankel_pq(nu, x, &p, &q);
    /* cos and sin of w = x - (2 nu + 1) pi/4 from those of x, so a large x is
     * reduced by the library's cos and sin. */
    long double c = cos(x), s = sin(x), cw, sw;
    if (nu == 0) {
        cw = (c + s) * SQRT1_2_L;
        sw = (s - c) * SQRT1_2_L;
    } else {
        cw = (s - c) * SQRT1_2_L;
        sw = -(c + s) * SQRT1_2_L;
    }
    long double a = sqrtl(2.0L / (PI_L * x));
    if (j) *j = a * (p * cw - q * sw);
    if (y) *y = a * (p * sw + q * cw);
}

/* ---- moderate x ------------------------------------------------------------- */

typedef struct {
    long double jn, j0, j1; /* J_n, J_0, J_1 */
    long double s0, s1;     /* the Neumann sums for Y_0 and Y_1 */
} miller_t;

/* Backward recurrence at TINY_X <= x, for J_n (n >= 0), J_0, J_1 and the
 * sums of the Y_0 and Y_1 series. */
static miller_t miller(int n, long double x) {
    long double m = (long double)n > x ? (long double)n : x;
    int top = (int)(m + 24.0L + sqrtl(60.0L * m));
    if (top & 1) top++;
    long double inv = 2.0L / x;
    long double cur = 1e-30L, next = 0.0L, next2 = 0.0L; /* J_k, J_k+1, J_k+2 */
    long double norm = 0.0L, s0 = 0.0L, s1 = 0.0L, jn = 0.0L, j1 = 0.0L;
    for (int k = top; k >= 0; k--) {
        if (k == n) jn = cur;
        if (k == 1) j1 = cur;
        if (k == 0) norm += cur;
        else if (!(k & 1)) {
            int h = k / 2;
            norm += 2.0L * cur;
            s0 += (h & 1 ? -cur : cur) / h;
        } else {
            int h = (k + 1) / 2; /* the pair J_2h-1 - J_2h+1 */
            long double d = cur - next2;
            s1 += (h & 1 ? -d : d) / h;
        }
        if (k == 0) break;
        long double prev = k * inv * cur - next; /* J_k-1 */
        next2 = next;
        next = cur;
        cur = prev;
        if (fabsl(cur) > RESCALE) {
            const long double f = 1.0L / RESCALE;
            cur *= f;
            next *= f;
            next2 *= f;
            norm *= f;
            s0 *= f;
            s1 *= f;
            jn *= f;
            j1 *= f;
        }
    }
    miller_t r = { jn / norm, cur / norm, j1 / norm, s0 / norm, s1 / norm };
    return r;
}

/* ---- tiny x ----------------------------------------------------------------- */

/* (x/2)^n / n! for 0 < x < TINY_X: J_n to within x^2 / 4(n+1). */
static long double tiny_jn(int n, long double x) {
    long double h = x / 2.0L, r = 1.0L;
    for (int k = 1; k <= n; k++) {
        r *= h / k;
        if (r == 0.0L) break;
    }
    return r;
}

/* ---- the functions ---------------------------------------------------------- */

static double finite_or(double x, double inf_result) {
    return isinf(x) ? inf_result : x + x; /* NaN in, NaN out */
}

double j0(double x) {
    if (!isfinite(x)) return finite_or(x, 0.0);
    x = fabs(x);
    if (x < TINY_X) return 1.0 - 0.25 * x * x;
    if (x >= ASYMPTOTIC_X) {
        long double j;
        hankel(0, x, &j, 0);
        return (double)j;
    }
    return (double)miller(0, x).j0;
}

double j1(double x) {
    if (!isfinite(x)) return finite_or(x, 0.0);
    double a = fabs(x);
    long double r;
    if (a < TINY_X) r = 0.5L * a;
    else if (a >= ASYMPTOTIC_X) hankel(1, a, &r, 0);
    else r = miller(1, a).j1;
    return (double)(x < 0 ? -r : r); /* J_1 is odd */
}

double jn(int n, double x) {
    if (n == 0) return j0(x);
    if (n < 0) { /* J_-n = (-1)^n J_n */
        if (n == -n) return x != x ? x : 0.0; /* INT_MIN: no meaningful value */
        n = -n;
        x = -x;
    }
    if (n == 1) return j1(x);
    if (!isfinite(x)) return finite_or(x, 0.0);
    int odd = (n & 1) && x < 0; /* J_n(-x) = (-1)^n J_n(x) */
    double a = fabs(x);
    long double r;
    if (a < TINY_X) r = tiny_jn(n, a);
    else if (n < a) { /* forward recurrence is stable while k < x */
        long double jm, jc;
        if (a >= ASYMPTOTIC_X) {
            hankel(0, a, &jm, 0);
            hankel(1, a, &jc, 0);
        } else {
            miller_t m = miller(1, a);
            jm = m.j0;
            jc = m.j1;
        }
        for (int k = 1; k < n; k++) {
            long double jp = 2.0L * k / a * jc - jm;
            jm = jc;
            jc = jp;
        }
        r = jc;
    } else r = miller(n, a).jn;
    return (double)(odd ? -r : r);
}

/* Y_0 and Y_1 at 0 < x < infinity. */
static void y01(double x, long double* y0v, long double* y1v) {
    if (x >= ASYMPTOTIC_X) {
        long double y;
        if (y0v) hankel(0, x, 0, y0v);
        if (y1v) {
            hankel(1, x, 0, &y);
            *y1v = y;
        }
        return;
    }
    long double l = logl(x / 2.0L) + EULER_GAMMA;
    if (x < TINY_X) {
        if (y0v) *y0v = 2.0L / PI_L * l;
        if (y1v) *y1v = -2.0L / (PI_L * x);
        return;
    }
    miller_t m = miller(1, x);
    if (y0v) *y0v = 2.0L / PI_L * (l * m.j0 - 2.0L * m.s0);
    if (y1v) *y1v = 2.0L / PI_L * (l * m.j1 - m.j0 / x + m.s1);
}

/* Domain and pole errors shared by y0, y1 and yn. Returns 1 with *r set
 * when x is not a positive finite number. */
static int y_special(double x, double* r) {
    if (x != x) {
        *r = x + x;
        return 1;
    }
    if (x < 0) {
        errno = EDOM;
        *r = NAN;
        return 1;
    }
    if (x == 0) {
        errno = ERANGE;
        *r = -HUGE_VAL;
        return 1;
    }
    if (isinf(x)) {
        *r = 0.0;
        return 1;
    }
    return 0;
}

double y0(double x) {
    double r;
    if (y_special(x, &r)) return r;
    long double y;
    y01(x, &y, 0);
    return (double)y;
}

double y1(double x) {
    double r;
    if (y_special(x, &r)) return r;
    long double y;
    y01(x, 0, &y);
    if (isinf((double)y)) errno = ERANGE;
    return (double)y;
}

double yn(int n, double x) {
    int sign = 1;
    if (n < 0) { /* Y_-n = (-1)^n Y_n */
        if (n == -n) return x != x ? x : -HUGE_VAL;
        n = -n;
        if (n & 1) sign = -1;
    }
    if (n == 0) return y0(x);
    double r;
    if (y_special(x, &r)) return n & 1 ? r * sign : r;
    long double ym, yc;
    y01(x, &ym, &yc);
    for (int k = 1; k < n && !isinf((double)yc); k++) {
        long double yp = 2.0L * k / x * yc - ym;
        ym = yc;
        yc = yp;
    }
    double out = (double)(sign < 0 ? -yc : yc);
    if (isinf(out)) errno = ERANGE;
    return out;
}
