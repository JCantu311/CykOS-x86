/* Shared helpers of libcykgfx: pixel arithmetic on premultiplied ARGB. */
#ifndef CYKGFX_INTERNAL_H
#define CYKGFX_INTERNAL_H

#include <cykgfx.h>

/* x * a / 255 for each of the four 8-bit channels of p, rounded. */
static inline uint32_t gfx__scale(uint32_t p, uint32_t a) {
    uint32_t rb = (p & 0x00FF00FFu) * a + 0x00800080u;
    uint32_t ag = ((p >> 8) & 0x00FF00FFu) * a + 0x00800080u;
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    ag = (ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u;
    return rb | ag;
}

/* Premultiplied source over destination. */
static inline uint32_t gfx__over(uint32_t d, uint32_t s) {
    uint32_t sa = s >> 24;
    if (sa == 255) return s;
    if (sa == 0) return d;
    return s + gfx__scale(d, 255 - sa);
}

/* Reads a source pixel, treating an opaque surface's alpha byte as 255. */
static inline uint32_t gfx__read(const gfx_surface_t* s, uint32_t p) {
    return (s->flags & GFX_SURFACE_OPAQUE) ? (p | 0xFF000000u) : p;
}

static inline uint32_t* gfx__row(const gfx_surface_t* s, int y) {
    return s->pixels + (size_t)y * (size_t)s->stride;
}

/* Clips r to the surface's clip; returns 0 if nothing is left. */
static inline int gfx__clip(const gfx_surface_t* s, gfx_rect_t r, gfx_rect_t* out) {
    return gfx_rect_intersect(r, s->clip, out);
}

void gfx__fill_span(uint32_t* row, int n, uint32_t premultiplied);
/* Reads a whole file of at most `max` bytes; -1 with errno on failure. */
int gfx__read_file(const char* path, size_t max, uint8_t** out, size_t* out_size);

#endif
