/* printf family: C99 conversions d i u o x X c s p n % f F e E g G a A, the
 * flags - + space # 0, width and precision (also via *), and the length
 * modifiers hh h l ll q L j z t.
 *
 * Floating-point output is exact and correctly rounded (round half to even)
 * for double and x87 long double: the value m * 2^e is expanded to all of its
 * decimal digits with a base-10000 big integer. Only 32-bit division is used,
 * because C programs link without libgcc. Positional arguments (%1$d, %*2$d)
 * are supported. */
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>
#include "bignum.h"

/* ---- output targets ---------------------------------------------------- */

typedef struct {
    char* buf;           /* string target, or NULL */
    size_t size;
    FILE* stream;        /* stream target, or NULL */
    int fd;              /* descriptor target when >= 0 */
    size_t pos;          /* characters produced so far */
    char pending[256];   /* stream/descriptor staging buffer */
    size_t pending_len;
    int error;
} out_t;

static void out_flush(out_t* o) {
    if (!o->pending_len) return;
    if (o->stream) {
        if (fwrite(o->pending, 1, o->pending_len, o->stream) != o->pending_len) o->error = 1;
    } else if (o->fd >= 0) {
        size_t done = 0;
        while (done < o->pending_len) {
            ssize_t n = write(o->fd, o->pending + done, o->pending_len - done);
            if (n <= 0) { o->error = 1; break; }
            done += (size_t)n;
        }
    }
    o->pending_len = 0;
}

static void out_bytes(out_t* o, const char* s, size_t n) {
    if (o->stream || o->fd >= 0) {
        while (n) {
            size_t room = sizeof(o->pending) - o->pending_len;
            size_t chunk = n < room ? n : room;
            memcpy(o->pending + o->pending_len, s, chunk);
            o->pending_len += chunk;
            o->pos += chunk;
            s += chunk;
            n -= chunk;
            if (o->pending_len == sizeof(o->pending)) out_flush(o);
        }
        return;
    }
    if (o->buf && o->pos + 1 < o->size) {
        size_t room = o->size - 1 - o->pos;
        memcpy(o->buf + o->pos, s, n < room ? n : room);
    }
    o->pos += n;
}

static void out_char(out_t* o, char c) { out_bytes(o, &c, 1); }

static void out_pad(out_t* o, char c, int n) {
    char chunk[32];
    if (n <= 0) return;
    memset(chunk, c, sizeof(chunk));
    while (n > 0) {
        int k = n < (int)sizeof(chunk) ? n : (int)sizeof(chunk);
        out_bytes(o, chunk, (size_t)k);
        n -= k;
    }
}

/* ---- conversion specification ------------------------------------------ */

enum { F_LEFT = 1, F_PLUS = 2, F_SPACE = 4, F_ALT = 8, F_ZERO = 16 };

typedef struct {
    int flags;
    int width;
    int prec;            /* -1 when absent */
} spec_t;

/* Writes prefix (sign, 0x) and body padded to the field width. Zero padding
 * goes between the prefix and the body. */
static int field_start(out_t* o, const spec_t* sp, const char* prefix, int prefix_len, int len) {
    len += prefix_len;
    int pad = sp->width > len ? sp->width - len : 0;
    if (!(sp->flags & (F_LEFT | F_ZERO))) out_pad(o, ' ', pad);
    out_bytes(o, prefix, (size_t)prefix_len);
    if (!(sp->flags & F_LEFT) && (sp->flags & F_ZERO)) out_pad(o, '0', pad);
    return pad;
}

static void field_end(out_t* o, const spec_t* sp, int pad) {
    if (sp->flags & F_LEFT) out_pad(o, ' ', pad);
}

static void out_field(out_t* o, const spec_t* sp, const char* prefix, int prefix_len,
                      int zeros, const char* body, int body_len) {
    int pad = field_start(o, sp, prefix, prefix_len, zeros + body_len);
    out_pad(o, '0', zeros);
    out_bytes(o, body, (size_t)body_len);
    field_end(o, sp, pad);
}

/* ---- integers ----------------------------------------------------------- */

static void fmt_int(out_t* o, spec_t sp, uint64_t v, int negative, unsigned int base, int upper) {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char buf[24];
    int n = 0;
    uint64_t original = v;
    while (v) {
        unsigned int d;
        if (v >> 32) d = bn_u64_divmod(&v, base);
        else { uint32_t w = (uint32_t)v; d = w % base; v = w / base; }
        buf[sizeof(buf) - 1 - n++] = digits[d];
    }
    if (sp.prec < 0 && !n) buf[sizeof(buf) - 1 - n++] = '0';
    char* body = buf + sizeof(buf) - n;

    char prefix[2];
    int prefix_len = 0;
    if (negative) prefix[prefix_len++] = '-';
    else if (sp.flags & F_PLUS) prefix[prefix_len++] = '+';
    else if (sp.flags & F_SPACE) prefix[prefix_len++] = ' ';
    if ((sp.flags & F_ALT) && base == 16 && original) {
        prefix[0] = '0';
        prefix[1] = upper ? 'X' : 'x';
        prefix_len = 2;
    }
    int zeros = sp.prec > n ? sp.prec - n : 0;
    if ((sp.flags & F_ALT) && base == 8 && !zeros && (n == 0 || body[0] != '0')) zeros = 1;
    if (sp.prec >= 0) sp.flags &= ~F_ZERO;
    out_field(o, &sp, prefix, prefix_len, zeros, body, n);
}

/* ---- floating point ----------------------------------------------------- */

/* m * 5^16445 (the smallest long double subnormal) has about 11500 digits. */
#define FP_MAX_DIGITS 11600

/* A finite value as sign, m * 2^k; class: 0 finite, 1 infinity, 2 NaN. */
typedef struct {
    int negative;
    int cls;
    uint64_t m;
    int k;
} fp_parts_t;

static fp_parts_t split_double(double value) {
    union { double d; uint64_t u; } bits = { value };
    fp_parts_t f;
    int biased = (int)(bits.u >> 52) & 0x7FF;
    f.negative = (int)(bits.u >> 63);
    f.m = bits.u & 0xFFFFFFFFFFFFFull;
    f.cls = biased == 0x7FF ? (f.m ? 2 : 1) : 0;
    if (biased) { f.m |= 1ull << 52; f.k = biased - 1075; }
    else f.k = -1074;
    return f;
}

static fp_parts_t split_ldouble(long double value) {
    union { long double ld; struct { uint64_t m; uint16_t se; } p; } bits;
    bits.ld = value;
    fp_parts_t f;
    int biased = bits.p.se & 0x7FFF;
    f.negative = bits.p.se >> 15;
    f.m = bits.p.m;
    f.cls = biased == 0x7FFF ? ((f.m << 1) ? 2 : 1) : 0;
    f.k = biased ? biased - 16383 - 63 : -16445;
    return f;
}

/* Exact decimal digits of m * 2^k (m > 0): value = 0.D * 10^point, D without
 * leading or trailing zeros. Returns the digit count. */
static int fp_digits(uint64_t m, int k, char* out, int* point) {
    static bn_t num;
    bn_set_u64(&num, m);
    if (k > 0) bn_mul_pow2(&num, k);
    else bn_mul_pow5(&num, -k);   /* m * 2^k = m * 5^-k / 10^-k */
    int n = 0;
    for (int i = num.n - 1; i >= 0; i--) {
        uint32_t limb = num.limb[i];
        char d[4] = { (char)('0' + limb / 1000), (char)('0' + limb / 100 % 10),
                      (char)('0' + limb / 10 % 10), (char)('0' + limb % 10) };
        for (int j = 0; j < 4; j++) {
            if (n == 0 && d[j] == '0') continue;
            out[n++] = d[j];
        }
    }
    *point = n - (k < 0 ? -k : 0);
    while (n > 0 && out[n - 1] == '0') n--;   /* trailing zeros carry no value */
    return n;
}

/* Rounds digits (stored from d[1]; d[0] is a spare slot) to `keep` significant
 * digits, half to even. Returns the new start (d or d+1); updates n and point. */
static char* fp_round(char* d, int* n, int* point, int keep) {
    char* digits = d + 1;
    if (keep >= *n) return digits;
    if (keep < 0) { *n = 0; return digits; }
    int up;
    char cut = digits[keep];
    if (cut > '5') up = 1;
    else if (cut < '5') up = 0;
    else if (*n > keep + 1) up = 1;                     /* trailing digits are non-zero */
    else up = keep > 0 && ((digits[keep - 1] - '0') & 1);  /* exact tie */
    *n = keep;
    if (up) {
        int i = keep - 1;
        while (i >= 0 && digits[i] == '9') digits[i--] = '0';
        if (i >= 0) digits[i]++;
        else {
            d[0] = '1';
            digits = d;
            (*n)++;
            (*point)++;
        }
    }
    while (*n > 0 && digits[*n - 1] == '0') (*n)--;
    if (!*n) *point = 0;
    return digits;
}

/* Emits `count` digits starting at index `from`; positions outside 0..n-1
 * are zeros. */
static void out_digits(out_t* o, const char* digits, int n, int from, int count) {
    if (count <= 0) return;
    if (from < 0) {
        int z = -from < count ? -from : count;
        out_pad(o, '0', z);
        from += z;
        count -= z;
    }
    if (from < n && count > 0) {
        int k = n - from < count ? n - from : count;
        out_bytes(o, digits + from, (size_t)k);
        count -= k;
    }
    out_pad(o, '0', count);
}

static void fmt_special(out_t* o, spec_t sp, const char* prefix, int prefix_len, const char* word) {
    sp.flags &= ~F_ZERO;
    out_field(o, &sp, prefix, prefix_len, 0, word, 3);
}

/* %a. Like glibc: a double prints as 0x1.hhh (subnormals 0x0.hhh p-1022) and
 * a long double shows its top four significand bits as the leading digit
 * (1.0L is 0x8p-3). Rounding that carries into the leading digit gives 0x2
 * for a double and renormalises a long double. */
static void fmt_hexfloat(out_t* o, spec_t sp, const fp_parts_t* f, int is_long,
                         const char* prefix, int prefix_len, int upper) {
    unsigned int lead;
    uint64_t frac;          /* fraction digits, left-aligned in the low `nibbles` nibbles */
    int nibbles, exp2;
    if (is_long) {
        nibbles = 15;
        lead = (unsigned int)(f->m >> 60);
        frac = f->m & 0x0FFFFFFFFFFFFFFFull;
        exp2 = f->m ? f->k + 60 : 0;
    } else {
        nibbles = 13;
        lead = (f->m >> 52) ? 1u : 0u;
        frac = f->m & 0xFFFFFFFFFFFFFull;
        exp2 = f->m ? (lead ? f->k + 52 : -1022) : 0;
    }
    int prec = sp.prec;
    if (prec >= 0 && prec < nibbles) {
        int drop = 4 * (nibbles - prec);
        uint64_t rest = frac & ((1ull << drop) - 1u);
        uint64_t half = 1ull << (drop - 1);
        frac >>= drop;
        if (rest > half || (rest == half && (frac & 1u))) frac++;
        if (frac >> (4 * prec)) { frac = 0; lead++; }
        frac <<= drop;
        if (is_long && lead == 16) { lead = 1; exp2 += 4; }
    }
    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char body[40];
    int n = 0;
    char digits[16];
    int frac_len = 0;
    for (int i = 0; i < nibbles; i++) digits[frac_len++] = hex[(frac >> (4 * (nibbles - 1 - i))) & 0xFu];
    if (prec < 0) { while (frac_len > 0 && digits[frac_len - 1] == '0') frac_len--; }
    else frac_len = prec < nibbles ? prec : nibbles;
    body[n++] = hex[lead];
    if (frac_len || prec > 0 || (sp.flags & F_ALT)) body[n++] = '.';
    memcpy(body + n, digits, (size_t)frac_len);
    n += frac_len;
    int extra_zeros = prec > nibbles ? prec - nibbles : 0;

    char tail[12];
    int t = 0;
    tail[t++] = upper ? 'P' : 'p';
    int e = exp2;
    tail[t++] = e < 0 ? '-' : '+';
    if (e < 0) e = -e;
    char ebuf[8];
    int en = 0;
    do { ebuf[en++] = (char)('0' + e % 10); e /= 10; } while (e);
    while (en) tail[t++] = ebuf[--en];

    char full_prefix[4];
    memcpy(full_prefix, prefix, (size_t)prefix_len);
    full_prefix[prefix_len] = '0';
    full_prefix[prefix_len + 1] = upper ? 'X' : 'x';

    int pad = field_start(o, &sp, full_prefix, prefix_len + 2, n + extra_zeros + t);
    out_bytes(o, body, (size_t)n);
    out_pad(o, '0', extra_zeros);
    out_bytes(o, tail, (size_t)t);
    field_end(o, &sp, pad);
}

static void fmt_float(out_t* o, spec_t sp, const fp_parts_t* f, int is_long, char conv) {
    int upper = conv == 'F' || conv == 'E' || conv == 'G' || conv == 'A';
    char prefix[2];
    int prefix_len = 0;
    if (f->negative) prefix[prefix_len++] = '-';
    else if (sp.flags & F_PLUS) prefix[prefix_len++] = '+';
    else if (sp.flags & F_SPACE) prefix[prefix_len++] = ' ';

    if (f->cls) {
        fmt_special(o, sp, prefix, prefix_len,
                    f->cls == 2 ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf"));
        return;
    }
    char lower = (char)(conv | 0x20);
    if (lower == 'a') {
        fmt_hexfloat(o, sp, f, is_long, prefix, prefix_len, upper);
        return;
    }

    static char store[FP_MAX_DIGITS + 2];
    int point = 0;
    int n = f->m ? fp_digits(f->m, f->k, store + 1, &point) : 0;
    int prec = sp.prec < 0 ? 6 : sp.prec;
    int alt = sp.flags & F_ALT;
    char* digits;

    if (lower == 'g') {
        if (prec == 0) prec = 1;
        digits = fp_round(store, &n, &point, prec);
        int x = n ? point - 1 : 0;   /* decimal exponent after rounding */
        if (x < prec && x >= -4) { lower = 'f'; prec = prec - 1 - x; }
        else { lower = 'e'; prec = prec - 1; }
        if (!alt) {
            /* Drop trailing zeros: never print more fraction digits than exist. */
            int have = lower == 'f' ? n - point : n - 1;
            if (have < 0) have = 0;
            if (prec > have) prec = have;
        }
    } else if (lower == 'e') {
        digits = fp_round(store, &n, &point, prec + 1);
    } else {
        digits = fp_round(store, &n, &point, point + prec);
    }

    int dot = prec || alt;
    if (lower == 'f') {
        int int_len = point > 0 ? point : 1;
        int pad = field_start(o, &sp, prefix, prefix_len, int_len + dot + prec);
        if (point > 0) out_digits(o, digits, n, 0, point);
        else out_char(o, '0');
        if (dot) out_char(o, '.');
        out_digits(o, digits, n, point, prec);
        field_end(o, &sp, pad);
        return;
    }

    int x = n ? point - 1 : 0;
    char tail[10];
    int tail_len = 0;
    tail[tail_len++] = upper ? 'E' : 'e';
    tail[tail_len++] = x < 0 ? '-' : '+';
    if (x < 0) x = -x;
    if (x >= 1000) tail[tail_len++] = (char)('0' + x / 1000);
    if (x >= 100) tail[tail_len++] = (char)('0' + x / 100 % 10);
    tail[tail_len++] = (char)('0' + x / 10 % 10);
    tail[tail_len++] = (char)('0' + x % 10);
    int pad = field_start(o, &sp, prefix, prefix_len, 1 + dot + prec + tail_len);
    out_digits(o, digits, n, 0, 1);
    if (dot) out_char(o, '.');
    out_digits(o, digits, n, 1, prec);
    out_bytes(o, tail, (size_t)tail_len);
    field_end(o, &sp, pad);
}

/* ---- arguments ------------------------------------------------------------
 * Arguments are taken in order from the va_list, or, when the format uses
 * positional references (%2$d, %*3$d), all of them are first collected by
 * position after a pass that works out each one's type. */

enum { LEN_NONE, LEN_HH, LEN_H, LEN_L, LEN_LL, LEN_BIG_L, LEN_J, LEN_Z, LEN_T };
enum { A_NONE, A_INT, A_LLONG, A_DOUBLE, A_LDOUBLE, A_PTR };
#define MAX_POSITIONAL 64

typedef union {
    long long ll;
    double d;
    long double ld;
    void* p;
} argval_t;

typedef struct {
    va_list ap;
    argval_t* vals;     /* positional mode: vals[n - 1] is argument n */
} args_t;

/* One conversion specification, as written. */
typedef struct {
    spec_t sp;
    int width_star, prec_star;   /* 0 none, -1 next argument, n > 0 argument n */
    int argpos;                  /* n of %n$, else 0 */
    int length;
    char conv;
    const char* end;             /* the conversion character */
} conv_t;

static int read_number(const char** pp) {
    int v = 0;
    while (**pp >= '0' && **pp <= '9') {
        if (v < 100000000) v = v * 10 + (**pp - '0');
        (*pp)++;
    }
    return v;
}

/* Parses "n$" if present; returns n or 0 without moving. */
static int read_position(const char** pp) {
    const char* p = *pp;
    if (*p < '1' || *p > '9') return 0;
    int n = read_number(&p);
    if (*p != '$') return 0;
    *pp = p + 1;
    return n;
}

static void parse_conv(const char* p, conv_t* c) {
    c->sp.flags = 0;
    c->sp.width = 0;
    c->sp.prec = -1;
    c->width_star = c->prec_star = 0;
    c->argpos = read_position(&p);
    for (;; p++) {
        if (*p == '-') c->sp.flags |= F_LEFT;
        else if (*p == '+') c->sp.flags |= F_PLUS;
        else if (*p == ' ') c->sp.flags |= F_SPACE;
        else if (*p == '#') c->sp.flags |= F_ALT;
        else if (*p == '0') c->sp.flags |= F_ZERO;
        else if (*p == '\'') { /* thousands grouping: none in the C locale */ }
        else break;
    }
    if (*p == '*') {
        p++;
        int n = read_position(&p);
        c->width_star = n ? n : -1;
    } else {
        c->sp.width = read_number(&p);
    }
    if (*p == '.') {
        p++;
        c->sp.prec = 0;
        if (*p == '*') {
            p++;
            int n = read_position(&p);
            c->prec_star = n ? n : -1;
        } else {
            c->sp.prec = read_number(&p);
        }
    }
    c->length = LEN_NONE;
    switch (*p) {
        case 'h': c->length = p[1] == 'h' ? LEN_HH : LEN_H; p += p[1] == 'h' ? 2 : 1; break;
        case 'l': c->length = p[1] == 'l' ? LEN_LL : LEN_L; p += p[1] == 'l' ? 2 : 1; break;
        case 'q': c->length = LEN_LL; p++; break;
        case 'L': c->length = LEN_BIG_L; p++; break;
        case 'j': c->length = LEN_J; p++; break;
        case 'z': c->length = LEN_Z; p++; break;
        case 't': c->length = LEN_T; p++; break;
        default: break;
    }
    c->conv = *p;
    c->end = p;
}

/* The argument type a conversion consumes (A_NONE for %% and unknowns). */
static int conv_arg_type(const conv_t* c) {
    switch (c->conv) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X':
            return c->length == LEN_LL || c->length == LEN_J || c->length == LEN_BIG_L ? A_LLONG : A_INT;
        case 'c':
            return A_INT;
        case 's': case 'p': case 'n':
            return A_PTR;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            return c->length == LEN_BIG_L ? A_LDOUBLE : A_DOUBLE;
        default:
            return A_NONE;
    }
}

static argval_t fetch(args_t* a, int position, int type) {
    argval_t v;
    v.ll = 0;
    if (a->vals) {
        if (position >= 1 && position <= MAX_POSITIONAL) v = a->vals[position - 1];
        return v;
    }
    switch (type) {
        case A_LLONG: v.ll = va_arg(a->ap, long long); break;
        case A_DOUBLE: v.d = va_arg(a->ap, double); break;
        case A_LDOUBLE: v.ld = va_arg(a->ap, long double); break;
        case A_PTR: v.p = va_arg(a->ap, void*); break;
        default: v.ll = va_arg(a->ap, int); break;
    }
    return v;
}

/* Positional formats: record each argument's type, then read them in order.
 * Returns 0, or -1 if the format mixes in a sequential conversion. */
static int collect_positional(const char* p, va_list ap, argval_t* vals) {
    unsigned char types[MAX_POSITIONAL];
    memset(types, A_NONE, sizeof(types));
    int max = 0;
    for (; *p; p++) {
        if (*p != '%') continue;
        if (p[1] == '%') { p++; continue; }
        conv_t c;
        parse_conv(p + 1, &c);
        int type = conv_arg_type(&c);
        if (c.width_star == -1 || c.prec_star == -1 || (type != A_NONE && !c.argpos)) return -1;
        if (c.width_star > 0 && c.width_star <= MAX_POSITIONAL) {
            types[c.width_star - 1] = A_INT;
            if (c.width_star > max) max = c.width_star;
        }
        if (c.prec_star > 0 && c.prec_star <= MAX_POSITIONAL) {
            types[c.prec_star - 1] = A_INT;
            if (c.prec_star > max) max = c.prec_star;
        }
        if (type != A_NONE && c.argpos <= MAX_POSITIONAL) {
            types[c.argpos - 1] = (unsigned char)type;
            if (c.argpos > max) max = c.argpos;
        }
        if (!*c.end) break;
        p = c.end;
    }
    args_t seq;
    va_copy(seq.ap, ap);
    seq.vals = NULL;
    for (int i = 0; i < max; i++) vals[i] = fetch(&seq, 0, types[i] ? types[i] : A_INT);
    va_end(seq.ap);
    return 0;
}

/* ---- the formatter ------------------------------------------------------ */

static void fmt_string(out_t* o, spec_t sp, const char* s, int len) {
    sp.flags &= ~F_ZERO;
    out_field(o, &sp, "", 0, 0, s, len);
}

static int format(out_t* o, const char* fmt, va_list ap) {
    argval_t positional[MAX_POSITIONAL];
    args_t args;
    va_copy(args.ap, ap);
    args.vals = NULL;
    for (const char* q = fmt; *q; q++) {
        if (*q != '%') continue;
        if (q[1] == '%') { q++; continue; }
        const char* r = q + 1;
        if (read_position(&r)) {
            if (collect_positional(fmt, ap, positional) == 0) args.vals = positional;
        }
        break;   /* the first conversion decides the style */
    }

    const char* p = fmt;
    while (*p) {
        if (*p != '%') {
            const char* start = p;
            while (*p && *p != '%') p++;
            out_bytes(o, start, (size_t)(p - start));
            continue;
        }
        const char* spec_start = p++;
        if (*p == '%') {
            out_char(o, '%');
            p++;
            continue;
        }
        conv_t c;
        parse_conv(p, &c);
        spec_t sp = c.sp;
        if (c.width_star) {
            sp.width = (int)fetch(&args, c.width_star, A_INT).ll;
            if (sp.width < 0) { sp.flags |= F_LEFT; sp.width = -sp.width; }
        }
        if (c.prec_star) {
            sp.prec = (int)fetch(&args, c.prec_star, A_INT).ll;
            if (sp.prec < 0) sp.prec = -1;
        }
        if (sp.flags & F_LEFT) sp.flags &= ~F_ZERO;
        if (sp.flags & F_PLUS) sp.flags &= ~F_SPACE;
        int length = c.length;
        int type = conv_arg_type(&c);
        argval_t v;
        v.ll = 0;
        if (type != A_NONE) v = fetch(&args, c.argpos, type);
        p = c.end;

        switch (c.conv) {
            case 'd':
            case 'i': {
                int64_t value = type == A_LLONG ? v.ll : (int)v.ll;
                if (length == LEN_HH) value = (signed char)value;
                else if (length == LEN_H) value = (short)value;
                uint64_t mag = value < 0 ? 0u - (uint64_t)value : (uint64_t)value;
                fmt_int(o, sp, mag, value < 0, 10, 0);
                break;
            }
            case 'u':
            case 'o':
            case 'x':
            case 'X': {
                uint64_t value = type == A_LLONG ? (uint64_t)v.ll : (unsigned int)v.ll;
                if (length == LEN_HH) value = (unsigned char)value;
                else if (length == LEN_H) value = (unsigned short)value;
                sp.flags &= ~(F_PLUS | F_SPACE);
                fmt_int(o, sp, value, 0, c.conv == 'u' ? 10 : c.conv == 'o' ? 8 : 16, c.conv == 'X');
                break;
            }
            case 'p': {
                if (!v.p) { fmt_string(o, sp, "(nil)", 5); break; }
                sp.flags |= F_ALT;
                sp.flags &= ~(F_PLUS | F_SPACE);
                fmt_int(o, sp, (uintptr_t)v.p, 0, 16, 0);
                break;
            }
            case 'f': case 'F': case 'e': case 'E':
            case 'g': case 'G': case 'a': case 'A': {
                fp_parts_t parts = type == A_LDOUBLE ? split_ldouble(v.ld) : split_double(v.d);
                fmt_float(o, sp, &parts, type == A_LDOUBLE, c.conv);
                break;
            }
            case 'c': {
                if (length == LEN_L) {           /* %lc: a wint_t, encoded */
                    char mb[MB_LEN_MAX];
                    mbstate_t st = {0, 0};
                    size_t n = wcrtomb(mb, (wchar_t)v.ll, &st);
                    if (n == (size_t)-1) { o->error = 1; break; }
                    sp.prec = -1;
                    fmt_string(o, sp, mb, (int)n);
                    break;
                }
                char ch = (char)v.ll;
                fmt_string(o, sp, &ch, 1);
                break;
            }
            case 's': {
                if (length == LEN_L) {           /* %ls: encoded, at most prec bytes */
                    const wchar_t* ws = (const wchar_t*)v.p;
                    if (!ws) { fmt_string(o, sp, "(null)", sp.prec >= 0 && sp.prec < 6 ? sp.prec : 6); break; }
                    mbstate_t st = {0, 0};
                    size_t total = 0;
                    for (const wchar_t* p = ws; *p; p++) {
                        char mb[MB_LEN_MAX];
                        size_t n = wcrtomb(mb, *p, &st);
                        if (n == (size_t)-1) { o->error = 1; break; }
                        if (sp.prec >= 0 && total + n > (size_t)sp.prec) break;
                        total += n;
                    }
                    if (o->error) break;
                    char small[256];
                    char* buf = total < sizeof(small) ? small : malloc(total + 1);
                    if (!buf) { o->error = 1; break; }
                    size_t at = 0;
                    st.count = 0;
                    for (const wchar_t* p = ws; *p && at < total; p++)
                        at += wcrtomb(buf + at, *p, &st);
                    sp.prec = -1;
                    fmt_string(o, sp, buf, (int)total);
                    if (buf != small) free(buf);
                    break;
                }
                const char* s = (const char*)v.p;
                if (!s) s = sp.prec < 0 || sp.prec >= 6 ? "(null)" : "";
                int n = 0;
                while (s[n] && (sp.prec < 0 || n < sp.prec)) n++;
                fmt_string(o, sp, s, n);
                break;
            }
            case 'n': {
                int count = (int)o->pos;
                if (!v.p) break;
                if (length == LEN_HH) *(signed char*)v.p = (signed char)count;
                else if (length == LEN_H) *(short*)v.p = (short)count;
                else if (length == LEN_LL || length == LEN_J) *(long long*)v.p = count;
                else *(int*)v.p = count;
                break;
            }
            default:
                /* Unknown conversion: print it literally. */
                out_bytes(o, spec_start, (size_t)(p - spec_start) + (*p ? 1u : 0u));
                break;
        }
        if (*p) p++;
    }
    va_end(args.ap);
    out_flush(o);
    return o->error ? -1 : (int)o->pos;
}

/* ---- public entry points ------------------------------------------------ */

int vsnprintf(char* str, size_t size, const char* fmt, va_list ap) {
    out_t local;   /* strings bypass the staging buffer */
    local.buf = str;
    local.size = size;
    local.stream = NULL;
    local.fd = -1;
    local.pos = 0;
    local.pending_len = 0;
    local.error = 0;
    int ret = format(&local, fmt, ap);
    if (str && size > 0) str[local.pos < size ? local.pos : size - 1] = '\0';
    return ret;
}

int vsprintf(char* str, const char* fmt, va_list ap) {
    return vsnprintf(str, 0x7FFFFFFF, fmt, ap);
}

int vfprintf(FILE* stream, const char* fmt, va_list ap) {
    out_t o;
    o.buf = NULL;
    o.size = 0;
    o.stream = stream;
    o.fd = -1;
    o.pos = 0;
    o.pending_len = 0;
    o.error = 0;
    return format(&o, fmt, ap);
}

int vdprintf(int fd, const char* fmt, va_list ap) {
    out_t o;
    o.buf = NULL;
    o.size = 0;
    o.stream = NULL;
    o.fd = fd;
    o.pos = 0;
    o.pending_len = 0;
    o.error = 0;
    return format(&o, fmt, ap);
}

int vprintf(const char* fmt, va_list ap) {
    return vfprintf(stdout, fmt, ap);
}

int vasprintf(char** strp, const char* fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    int len = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    *strp = NULL;
    if (len < 0) return -1;
    char* s = malloc((size_t)len + 1);
    if (!s) return -1;
    vsnprintf(s, (size_t)len + 1, fmt, ap);
    *strp = s;
    return len;
}

int snprintf(char* str, size_t size, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(str, size, fmt, ap);
    va_end(ap);
    return ret;
}

int sprintf(char* str, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(str, 0x7FFFFFFF, fmt, ap);
    va_end(ap);
    return ret;
}

int fprintf(FILE* stream, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vfprintf(stream, fmt, ap);
    va_end(ap);
    return ret;
}

int printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return ret;
}

int dprintf(int fd, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vdprintf(fd, fmt, ap);
    va_end(ap);
    return ret;
}

int asprintf(char** strp, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vasprintf(strp, fmt, ap);
    va_end(ap);
    return ret;
}
