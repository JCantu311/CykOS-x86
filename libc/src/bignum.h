/* Minimal unsigned big integers for exact float <-> decimal conversion
 * (printf's %f/%e/%g and strtod). Limbs are base 10000, little-endian, so
 * every operation fits in 32-bit arithmetic: C programs link without libgcc
 * and cannot use 64-bit division. Internal to libc. */
#ifndef _LIBC_BIGNUM_H
#define _LIBC_BIGNUM_H

#include <stdint.h>

#define BN_BASE  10000u
/* 25600 decimal digits: enough for exact x87 long double arithmetic (the
 * smallest subnormal times 5^16445 has about 11500 digits, plus the input
 * digits). Operations only touch the limbs in use. */
#define BN_LIMBS 6400

typedef struct {
    uint32_t limb[BN_LIMBS];
    int n;                    /* limbs in use; 0 means zero */
} bn_t;

/* Divides *v by base (< 65536) and returns the remainder. */
static inline unsigned int bn_u64_divmod(uint64_t* v, unsigned int base) {
    uint32_t parts[4] = {
        (uint32_t)(*v >> 48) & 0xFFFFu, (uint32_t)(*v >> 32) & 0xFFFFu,
        (uint32_t)(*v >> 16) & 0xFFFFu, (uint32_t)*v & 0xFFFFu,
    };
    uint32_t rem = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t cur = (rem << 16) | parts[i];
        parts[i] = cur / base;
        rem = cur % base;
    }
    *v = ((uint64_t)parts[0] << 48) | ((uint64_t)parts[1] << 32) |
         ((uint64_t)parts[2] << 16) | parts[3];
    return rem;
}

static inline void bn_set_u64(bn_t* b, uint64_t v) {
    b->n = 0;
    while (v) b->limb[b->n++] = bn_u64_divmod(&v, BN_BASE);
}

/* b *= mul, for mul <= 390625 (keeps limb * mul + carry below 2^32).
 * Returns -1 if the result does not fit. */
static inline int bn_mul_small(bn_t* b, uint32_t mul) {
    uint32_t carry = 0;
    for (int i = 0; i < b->n; i++) {
        uint32_t cur = b->limb[i] * mul + carry;
        b->limb[i] = cur % BN_BASE;
        carry = cur / BN_BASE;
    }
    while (carry) {
        if (b->n >= BN_LIMBS) return -1;
        b->limb[b->n++] = carry % BN_BASE;
        carry /= BN_BASE;
    }
    return 0;
}

static inline int bn_mul_pow2(bn_t* b, int k) {
    while (k > 0) {
        int step = k < 18 ? k : 18;
        if (bn_mul_small(b, 1u << step) != 0) return -1;
        k -= step;
    }
    return 0;
}

static inline int bn_mul_pow5(bn_t* b, int k) {
    while (k > 0) {
        int step = k < 8 ? k : 8;
        uint32_t mul = 1;
        for (int i = 0; i < step; i++) mul *= 5u;
        if (bn_mul_small(b, mul) != 0) return -1;
        k -= step;
    }
    return 0;
}

static inline int bn_mul_pow10(bn_t* b, int k) {
    int limbs = k / 4;
    if (b->n && limbs) {
        if (b->n + limbs > BN_LIMBS) return -1;
        for (int i = b->n - 1; i >= 0; i--) b->limb[i + limbs] = b->limb[i];
        for (int i = 0; i < limbs; i++) b->limb[i] = 0;
        b->n += limbs;
    }
    static const uint32_t pow10[4] = { 1, 10, 100, 1000 };
    return bn_mul_small(b, pow10[k % 4]);
}

/* b += v (v < BN_BASE). */
static inline int bn_add_small(bn_t* b, uint32_t v) {
    for (int i = 0; v; i++) {
        if (i == b->n) {
            if (b->n >= BN_LIMBS) return -1;
            b->limb[b->n++] = 0;
        }
        uint32_t cur = b->limb[i] + v;
        b->limb[i] = cur % BN_BASE;
        v = cur / BN_BASE;
    }
    return 0;
}

/* b -= 1 (b > 0). */
static inline void bn_dec(bn_t* b) {
    for (int i = 0; i < b->n; i++) {
        if (b->limb[i]) { b->limb[i]--; break; }
        b->limb[i] = BN_BASE - 1u;
    }
    while (b->n && !b->limb[b->n - 1]) b->n--;
}

static inline int bn_cmp(const bn_t* a, const bn_t* b) {
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (int i = a->n - 1; i >= 0; i--) {
        if (a->limb[i] != b->limb[i]) return a->limb[i] < b->limb[i] ? -1 : 1;
    }
    return 0;
}

#endif /* _LIBC_BIGNUM_H */
