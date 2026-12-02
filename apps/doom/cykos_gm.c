/* General MIDI music synthesis for DOOM: TinySoundFont (third_party/
 * tinysoundfont, MIT) playing a SoundFont. Compiled for speed, since it runs
 * for every audio sample; DOOM itself is compiled for size.
 *
 * TinySoundFont evaluates powf/expf for every voice on every 64-sample block.
 * CykOS libc only has slow, exact double-precision series, so fast float
 * approximations (about 1e-5 relative error, far below audibility) are used. */
#pragma GCC optimize("O2")
/* SSE2 floating point (the CykOS baseline): much faster than x87, especially
 * under QEMU without KVM, where x87 is emulated in software. */
#pragma GCC target("sse2,fpmath=sse")

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static float cyk_exp2f(float x) {
    if (x < -126.0f) return 0.0f;
    if (x > 127.0f) x = 127.0f;
    int i = (int)x;
    if ((float)i > x) i--;                   /* floor */
    float f = x - (float)i;                  /* [0, 1) */
    /* Taylor series of 2^f = e^(f ln 2) */
    float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f +
              f * (0.00961813f + f * (0.00133336f + f * 0.00015404f)))));
    union { float f; unsigned int u; } scale;
    scale.u = (unsigned int)(i + 127) << 23;
    return p * scale.f;
}

static float cyk_log2f(float x) {
    if (!(x > 0.0f)) return -1e30f;
    union { float f; unsigned int u; } v;
    v.f = x;
    int e = (int)((v.u >> 23) & 255u) - 127;
    v.u = (v.u & 0x7FFFFFu) | 0x3F800000u;  /* mantissa in [1, 2) */
    float t = (v.f - 1.0f) / (v.f + 1.0f);  /* [0, 1/3) */
    float t2 = t * t;
    float s = t * (1.0f + t2 * (1.0f / 3 + t2 * (1.0f / 5 + t2 * (1.0f / 7 + t2 * (1.0f / 9)))));
    return (float)e + s * 2.88539008f;       /* 2 / ln 2 */
}

static float cyk_powf(float base, float exponent) {
    if (base == 0.0f) return exponent > 0.0f ? 0.0f : 1e30f;
    return cyk_exp2f(exponent * cyk_log2f(base));
}

static float cyk_expf(float x) {
    return cyk_exp2f(x * 1.44269504f);
}

static double cyk_log10(double x) {
    return (double)(cyk_log2f((float)x) * 0.30102999f);
}

static float cyk_sqrtf(float x) {
    float r;
    __asm__("sqrtss %1, %0" : "=x"(r) : "x"(x));
    return r;
}

#include <sys/mman.h>

/* Samples stay 16-bit (TSF_SHORT_SAMPLES, a local tsf.h option) and live in
 * an anonymous mapping: GeneralUser GS has 32 MB of samples, more than the
 * 16 MB heap, and a float copy would need 64 MB. */
static void* sample_alloc(unsigned int size) {
    void* p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

#define TSF_SHORT_SAMPLES
#define TSF_SAMPLE_MALLOC(size)    sample_alloc(size)
#define TSF_SAMPLE_FREE(ptr, size) munmap((ptr), (size))
#define TSF_IMPLEMENTATION
#define TSF_NO_STDIO
#define TSF_POW     pow
#define TSF_POWF    cyk_powf
#define TSF_EXPF    cyk_expf
#define TSF_LOG     log
#define TSF_TAN     tan
#define TSF_LOG10   cyk_log10
#define TSF_SQRTF   cyk_sqrtf
#define TSF_SQRT    cyk_sqrtf   /* tsf.h tests this name before using its own defaults */
#include "tsf.h"

/* Streams the SoundFont from disk so the file never sits in memory next to
 * its samples. */
static int stream_read(void* data, void* ptr, unsigned int size) {
    return (int)fread(ptr, 1, size, (FILE*)data);
}

static int stream_skip(void* data, unsigned int count) {
    return fseek((FILE*)data, (long)count, SEEK_CUR) == 0;
}

tsf* CYKOS_LoadSoundFont(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    struct tsf_stream stream = { f, stream_read, stream_skip };
    tsf* result = tsf_load(&stream);
    fclose(f);
    return result;
}
