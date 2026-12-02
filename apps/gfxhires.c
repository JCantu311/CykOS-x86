/* gfxhires - checks the high-resolution 32-bit display modes.
 *   gfxhires [MODE] [SECONDS]   MODE 4-8 (default 6 = 1024x768) */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SYS_GFX_MODE   187
#define SYS_GFX_INFO   196
#define SYS_GFX_BITMAP 197
#define BITMAP_RGBA32  4
#define BITMAP_XRGB32  6

typedef struct { unsigned int width, height, pitch, bpp, format; unsigned char* fb; } info_t;
typedef struct { unsigned int width, height, stride, format; const unsigned char* pixels; } bitmap_t;

static int sys(int n, int a, int b) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b) : "memory");
    return r;
}

int main(int argc, char** argv) {
    int mode = argc > 1 ? atoi(argv[1]) : 6;
    int seconds = argc > 2 ? atoi(argv[2]) : 4;
    if (sys(SYS_GFX_MODE, mode, 0) != 0) {
        printf("mode %d is not available\n", mode);
        return 1;
    }
    info_t info;
    sys(SYS_GFX_INFO, (int)&info, 0);
    unsigned int* frame = malloc(info.width * info.height * 4);
    if (!frame) { sys(SYS_GFX_MODE, 0, 0); printf("out of memory\n"); return 1; }
    for (unsigned int y = 0; y < info.height; y++)
        for (unsigned int x = 0; x < info.width; x++)
            frame[y * info.width + x] = ((x * 255 / info.width) << 16) | ((y * 255 / info.height) << 8) | 0x40;
    bitmap_t bmp = { info.width, info.height, info.width * 4, BITMAP_XRGB32, (const unsigned char*)frame };
    int r1 = sys(SYS_GFX_BITMAP, 0, (int)&bmp);
    static unsigned char box[64 * 64 * 4];
    for (int i = 0; i < 64 * 64; i++) { box[i*4] = 255; box[i*4+1] = 255; box[i*4+2] = 255; box[i*4+3] = 128; }
    bitmap_t overlay = { 64, 64, 256, BITMAP_RGBA32, box };
    int r2 = sys(SYS_GFX_BITMAP, (100 << 16) | 100, (int)&overlay);
    sleep((unsigned)seconds);
    sys(SYS_GFX_MODE, 0, 0);
    printf("mode %d: %ux%u, pitch %u, %u bpp, format %u; bitmap calls %d %d\n",
           mode, info.width, info.height, info.pitch, info.bpp, info.format, r1, r2);
    return 0;
}
