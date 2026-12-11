/* The XSI pseudo-random generators: random/srandom/initstate/setstate (an
 * additive feedback generator, the same sequences as other C libraries for
 * the same seed and state size) and the drand48 family (a 48-bit linear
 * congruential generator). Neither is for cryptography: use getrandom or
 * getentropy for that. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---- random ------------------------------------------------------------ */

/* State sizes in bytes and their (degree, separation), as in 4.3BSD. Type 0
 * is a plain linear congruential generator. */
static const struct {
    int bytes, degree, sep;
} TYPES[] = { { 8, 0, 0 }, { 32, 7, 3 }, { 64, 15, 1 }, { 128, 31, 3 }, { 256, 63, 1 } };

typedef struct {
    int32_t* table; /* the state proper, after one word saying its type and position */
    int type, degree, sep;
    int32_t *front, *rear;
} prng_state_t;

/* The default state: type 3, seeded with 1 on first use, as if srandom(1)
 * had been called. */
static int32_t default_table[32];
static int g_seeded;

static prng_state_t g_random = { default_table + 1, 3, 31, 3, default_table + 1 + 3, default_table + 1 };

static void seed_state(prng_state_t* s, unsigned int seed);

static void ensure_seeded(void) {
    if (g_seeded) return;
    g_seeded = 1;
    seed_state(&g_random, 1);
}

/* Remembers the position in the word before the table, so setstate can
 * resume. */
static void save_position(prng_state_t* s) {
    s->table[-1] = s->type == 0 ? 0 : 5 * (int32_t)(s->rear - s->table) + s->type;
}

static int32_t next_lcg(int32_t x) {
    /* 16807 * x mod (2^31 - 1), by Schrage's method (no 64-bit division). */
    int32_t hi = x / 127773, lo = x % 127773;
    int32_t r = 16807 * lo - 2836 * hi;
    return r < 0 ? r + 2147483647 : r;
}

static void seed_state(prng_state_t* s, unsigned int seed) {
    s->table[0] = (int32_t)(seed ? seed : 1);
    if (s->type == 0) return;
    for (int i = 1; i < s->degree; i++) s->table[i] = next_lcg(s->table[i - 1]);
    s->front = s->table + s->sep;
    s->rear = s->table;
    for (int i = 0; i < 10 * s->degree; i++) (void)random();
}

long random(void) {
    ensure_seeded();
    prng_state_t* s = &g_random;
    if (s->type == 0) {
        s->table[0] = (int32_t)(((uint32_t)s->table[0] * 1103515245u + 12345u) & 0x7FFFFFFFu);
        return s->table[0];
    }
    *s->front += *s->rear;
    uint32_t result = ((uint32_t)*s->front >> 1) & 0x7FFFFFFFu;
    int32_t* end = s->table + s->degree;
    if (++s->front >= end) {
        s->front = s->table;
        ++s->rear;
    } else if (++s->rear >= end) {
        s->rear = s->table;
    }
    return (long)result;
}

void srandom(unsigned int seed) {
    g_seeded = 1;
    if (g_random.type == 0) {
        g_random.table[0] = (int32_t)seed;
        return;
    }
    seed_state(&g_random, seed);
}

char* initstate(unsigned int seed, char* state, size_t size) {
    if (size < 8) return 0;
    ensure_seeded();
    char* old = (char*)(g_random.table - 1);
    save_position(&g_random);
    int type = 0;
    for (int t = 4; t > 0; t--)
        if (size >= (size_t)TYPES[t].bytes) {
            type = t;
            break;
        }
    g_random.type = type;
    g_random.degree = TYPES[type].degree;
    g_random.sep = TYPES[type].sep;
    g_random.table = (int32_t*)state + 1;
    seed_state(&g_random, seed);
    save_position(&g_random);
    return old;
}

char* setstate(char* state) {
    ensure_seeded();
    char* old = (char*)(g_random.table - 1);
    save_position(&g_random);
    int32_t* words = (int32_t*)state;
    int type = words[0] % 5, pos = words[0] / 5;
    if (type < 0 || type > 4) return 0;
    g_random.type = type;
    g_random.degree = TYPES[type].degree;
    g_random.sep = TYPES[type].sep;
    g_random.table = words + 1;
    if (type) {
        g_random.rear = g_random.table + pos;
        g_random.front = g_random.table + (pos + g_random.sep) % g_random.degree;
    }
    return old;
}

/* ---- drand48 ----------------------------------------------------------- */

static unsigned short g_x48[3] = { 0x330E, 0xABCD, 0x1234 };
static unsigned short g_a48[3] = { 0xE66D, 0xDEEC, 0x0005 };
static unsigned short g_c48 = 0x000B;

static uint64_t load48(const unsigned short x[3]) {
    return (uint64_t)x[0] | (uint64_t)x[1] << 16 | (uint64_t)x[2] << 32;
}

static void store48(unsigned short x[3], uint64_t v) {
    x[0] = (unsigned short)v;
    x[1] = (unsigned short)(v >> 16);
    x[2] = (unsigned short)(v >> 32);
}

/* One step: X = (a * X + c) mod 2^48. Returns the new X. */
static uint64_t step48(unsigned short x[3]) {
    uint64_t v = (load48(g_a48) * load48(x) + g_c48) & 0xFFFFFFFFFFFFull;
    store48(x, v);
    return v;
}

double erand48(unsigned short x[3]) {
    uint64_t v = step48(x);
    /* v / 2^48, exactly: the high 32 and low 16 bits are scaled apart. */
    return (double)(uint32_t)(v >> 16) / 4294967296.0 + (double)(uint32_t)(v & 0xFFFF) / 281474976710656.0;
}
double drand48(void) { return erand48(g_x48); }

long nrand48(unsigned short x[3]) { return (long)(uint32_t)(step48(x) >> 17); }
long lrand48(void) { return nrand48(g_x48); }

long jrand48(unsigned short x[3]) { return (long)(int32_t)(uint32_t)(step48(x) >> 16); }
long mrand48(void) { return jrand48(g_x48); }

void srand48(long seed) {
    g_x48[0] = 0x330E;
    g_x48[1] = (unsigned short)seed;
    g_x48[2] = (unsigned short)((unsigned long)seed >> 16);
    g_a48[0] = 0xE66D, g_a48[1] = 0xDEEC, g_a48[2] = 0x0005;
    g_c48 = 0x000B;
}

unsigned short* seed48(unsigned short seed[3]) {
    static unsigned short old[3];
    memcpy(old, g_x48, sizeof(old));
    memcpy(g_x48, seed, sizeof(g_x48));
    g_a48[0] = 0xE66D, g_a48[1] = 0xDEEC, g_a48[2] = 0x0005;
    g_c48 = 0x000B;
    return old;
}

void lcong48(unsigned short p[7]) {
    memcpy(g_x48, p, 3 * sizeof(unsigned short));
    memcpy(g_a48, p + 3, 3 * sizeof(unsigned short));
    g_c48 = p[6];
}
