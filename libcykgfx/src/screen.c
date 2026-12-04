/* libcykgfx: the framebuffer as a surface (SYS_GFX_MODE / SYS_GFX_MAP). */
#include <errno.h>

#include <cykos/syscall.h>

#include "internal.h"

typedef struct {
    unsigned int width, height, pitch, bits_per_pixel, pixel_format;
    unsigned char* framebuffer;
} display_info_t;

static int sys2(int n, int a, int b) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b) : "memory");
    return r;
}

gfx_surface_t* gfx_screen_open(int mode) {
    if (mode == 0) mode = 6;
    if (mode < 4 || mode > 9) {
        errno = EINVAL;
        return 0;
    }
    int r = sys2(SYS_GFX_MODE, mode, 0);
    if (r != 0) {
        errno = r < 0 ? -r : ENODEV;
        return 0;
    }
    unsigned int size = 0;
    int address = sys2(SYS_GFX_MAP, (int)&size, 0);
    if (address <= 0) {
        sys2(SYS_GFX_MODE, 0, 0);
        errno = address < 0 ? -address : ENODEV;
        return 0;
    }
    display_info_t info;
    /* The picture can start inside the mapping (a mode centred on a larger
     * firmware framebuffer). */
    unsigned int offset = 0;
    int info_ok = sys2(SYS_GFX_INFO, (int)&info, 0) >= 0;
    if (info_ok && info.framebuffer) offset = (unsigned int)info.framebuffer - (unsigned int)address;
    if (!info_ok || info.bits_per_pixel != 32 || offset >= size ||
        (size_t)info.pitch * (info.height - 1) + (size_t)info.width * 4 > size - offset) {
        sys2(SYS_GFX_UNMAP, 0, 0);
        sys2(SYS_GFX_MODE, 0, 0);
        errno = ENODEV;
        return 0;
    }
    gfx_surface_t* s = gfx_surface_wrap((void*)(address + (int)offset), (int)info.width, (int)info.height, (int)info.pitch,
                                        GFX_SURFACE_OPAQUE);
    if (!s) {
        int e = errno;
        sys2(SYS_GFX_UNMAP, 0, 0);
        sys2(SYS_GFX_MODE, 0, 0);
        errno = e;
    }
    return s;
}

void gfx_screen_close(gfx_surface_t* screen) {
    sys2(SYS_GFX_UNMAP, 0, 0);
    sys2(SYS_GFX_MODE, 0, 0);
    gfx_surface_destroy(screen);
}
