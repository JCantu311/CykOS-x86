#include "random.h"
#include "cykastd.h"
#include "module.h"
#include "rtc.h"

/*
 * Kernel random number generator (getrandom).
 *
 * Output comes from ChaCha20 keyed with a 256-bit secret. After every request
 * the key is replaced with fresh generator output ("fast key erasure"), so
 * earlier output cannot be recomputed from a later state. Entropy is folded
 * into the key by running ChaCha20 over the key mixed with the new input.
 *
 * Entropy sources: RDSEED/RDRAND when the CPU has them; otherwise (and in
 * addition) timing jitter measured with the time-stamp counter at boot, the
 * RTC, and the cycle counter at every keyboard interrupt and getrandom call.
 */

static unsigned int g_key[8];
static unsigned int g_counter;
static int g_seeded;
static int g_hw_rng;             /* 1 = RDRAND, 2 = RDSEED + RDRAND */

static inline unsigned int rotl(unsigned int v, int c) {
    return (v << c) | (v >> (32 - c));
}

#define QR(a, b, c, d) \
    a += b; d ^= a; d = rotl(d, 16); \
    c += d; b ^= c; b = rotl(b, 12); \
    a += b; d ^= a; d = rotl(d, 8);  \
    c += d; b ^= c; b = rotl(b, 7)

static void chacha20_block(const unsigned int key[8], unsigned int counter,
                           const unsigned int nonce[3], unsigned int out[16]) {
    unsigned int s[16] = {
        0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u,
        key[0], key[1], key[2], key[3], key[4], key[5], key[6], key[7],
        counter, nonce[0], nonce[1], nonce[2]
    };
    unsigned int x[16];
    for (int i = 0; i < 16; i++) x[i] = s[i];
    for (int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]); QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]); QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++) out[i] = x[i] + s[i];
}

static inline unsigned long long rdtsc(void) {
    unsigned int lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long long)hi << 32) | lo;
}

static int rdrand32(unsigned int* v) {
    unsigned char ok;
    for (int i = 0; i < 10; i++) {
        __asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok) return 1;
    }
    return 0;
}

static int rdseed32(unsigned int* v) {
    unsigned char ok;
    for (int i = 0; i < 100; i++) {
        __asm__ volatile("rdseed %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

static void detect_hw_rng(void) {
    unsigned int a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (c & (1u << 30)) g_hw_rng = 1;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0), "c"(0));
    if (a >= 7) {
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
        if (b & (1u << 18)) g_hw_rng = 2;
    }
}

/* Folds up to 32 words of input into the key (one-way). */
static void mix_words(const unsigned int* words, unsigned int count) {
    static const unsigned int mix_nonce[3] = { 0x6d697821u, 0x43796b4fu, 0x53000000u };
    unsigned int block[16];
    for (unsigned int i = 0; i < count; i++) g_key[i & 7] ^= rotl(words[i], (int)(i * 7u) & 31);
    chacha20_block(g_key, 0xFFFFFFFFu - g_counter, mix_nonce, block);
    for (int i = 0; i < 8; i++) g_key[i] = block[i] ^ block[i + 8];
    memset(block, 0, sizeof(block));
}

void random_add_entropy(const void* data, unsigned int length) {
    unsigned int words[32];
    const unsigned char* p = (const unsigned char*)data;
    while (length) {
        unsigned int n = length > sizeof(words) ? (unsigned int)sizeof(words) : length;
        memset(words, 0, sizeof(words));
        memcpy(words, p, n);
        mix_words(words, (n + 3u) / 4u);
        p += n;
        length -= n;
    }
}

void random_add_timing(unsigned int event) {
    unsigned long long t = rdtsc();
    unsigned int words[3] = { (unsigned int)t, (unsigned int)(t >> 32), event };
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    /* Cheap path for interrupts: just perturb the key; it is remixed by the
     * next request. */
    g_key[g_counter & 7] ^= words[0] ^ rotl(words[2], 13);
    g_key[(g_counter + 3) & 7] += words[1];
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
}

void random_init(void) {
    unsigned int pool[32];
    unsigned int n = 0;
    detect_hw_rng();
    if (g_hw_rng) {
        for (unsigned int i = 0; i < 16; i++) {
            unsigned int v;
            if ((g_hw_rng == 2 && rdseed32(&v)) || rdrand32(&v)) pool[n++] = v;
        }
    }
    unsigned int seconds, micro;
    rtc_now(&seconds, &micro);
    pool[n++] = seconds;
    pool[n++] = idt_get_millis();
    mix_words(pool, n);

    /* Timing jitter: how many cycles each short I/O delay takes varies with
     * bus, cache and (in a VM) host scheduling. Fold 2048 samples. */
    for (unsigned int round = 0; round < 64; round++) {
        for (unsigned int i = 0; i < 32; i++) {
            unsigned long long t0 = rdtsc();
            for (unsigned int k = 0; k < (i & 7u) + 1u; k++) (void)inb(0x80);
            unsigned long long t1 = rdtsc();
            pool[i] = (unsigned int)(t1 - t0) ^ (unsigned int)(t1 >> 7);
        }
        mix_words(pool, 32);
    }
    memset(pool, 0, sizeof(pool));
    g_seeded = 1;

    print_string("[RANDOM] Generator seeded from ");
    print_string(g_hw_rng == 2 ? "RDSEED/RDRAND" : g_hw_rng ? "RDRAND" : "CPU timing jitter");
    print_string(" and the clock.\n");
}

void random_get_bytes(void* buffer, unsigned int length) {
    static const unsigned int out_nonce[3] = { 0x6f757470u, 0x43796b4fu, 0x53000000u };
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    if (!g_seeded) random_init();

    /* Fresh entropy for every request: the cycle counter and, if present, the
     * hardware generator. */
    unsigned int extra[4];
    unsigned long long t = rdtsc();
    extra[0] = (unsigned int)t;
    extra[1] = (unsigned int)(t >> 32);
    extra[2] = idt_get_millis();
    extra[3] = 0;
    if (g_hw_rng) (void)rdrand32(&extra[3]);
    mix_words(extra, 4);

    unsigned char* out = (unsigned char*)buffer;
    unsigned int block[16];
    while (length) {
        chacha20_block(g_key, g_counter++, out_nonce, block);
        unsigned int n = length > 64u ? 64u : length;
        memcpy(out, block, n);
        out += n;
        length -= n;
    }
    /* Fast key erasure. */
    chacha20_block(g_key, g_counter++, out_nonce, block);
    for (int i = 0; i < 8; i++) g_key[i] = block[i];
    memset(block, 0, sizeof(block));
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
}

int random_hardware_source(void) {
    return g_hw_rng;
}
