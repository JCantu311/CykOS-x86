/* libcykgfx surfaces: creation, clipping, pixels, fills, blits and scaling. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define GFX_MAX_SIDE   16384
#define GFX_MAX_PIXELS (64u * 1024u * 1024u)

int gfx_rect_intersect(gfx_rect_t a, gfx_rect_t b, gfx_rect_t* out) {
    int x0 = a.x > b.x ? a.x : b.x;
    int y0 = a.y > b.y ? a.y : b.y;
    /* Right and bottom edges in 64 bits: x + w may overflow int. */
    long long ax1 = (long long)a.x + a.w, bx1 = (long long)b.x + b.w;
    long long ay1 = (long long)a.y + a.h, by1 = (long long)b.y + b.h;
    long long x1 = ax1 < bx1 ? ax1 : bx1;
    long long y1 = ay1 < by1 ? ay1 : by1;
    if (gfx_rect_empty(a) || gfx_rect_empty(b) || x1 <= x0 || y1 <= y0) {
        if (out) *out = gfx_rect(0, 0, 0, 0);
        return 0;
    }
    if (out) *out = gfx_rect(x0, y0, (int)(x1 - x0), (int)(y1 - y0));
    return 1;
}

gfx_rect_t gfx_rect_union(gfx_rect_t a, gfx_rect_t b) {
    if (gfx_rect_empty(a)) return gfx_rect_empty(b) ? gfx_rect(0, 0, 0, 0) : b;
    if (gfx_rect_empty(b)) return a;
    int x0 = a.x < b.x ? a.x : b.x;
    int y0 = a.y < b.y ? a.y : b.y;
    int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return gfx_rect(x0, y0, x1 - x0, y1 - y0);
}

static int size_ok(int width, int height) {
    if (width <= 0 || height <= 0) {
        errno = EINVAL;
        return 0;
    }
    if (width > GFX_MAX_SIDE || height > GFX_MAX_SIDE ||
        (unsigned int)width * (unsigned int)height > GFX_MAX_PIXELS) {
        errno = EFBIG;
        return 0;
    }
    return 1;
}

gfx_surface_t* gfx_surface_create(int width, int height) {
    if (!size_ok(width, height)) return 0;
    gfx_surface_t* s = (gfx_surface_t*)malloc(sizeof(*s));
    uint32_t* pixels = (uint32_t*)calloc((size_t)width * (size_t)height, 4);
    if (!s || !pixels) {
        free(s);
        free(pixels);
        errno = ENOMEM;
        return 0;
    }
    s->pixels = pixels;
    s->width = width;
    s->height = height;
    s->stride = width;
    s->clip = gfx_rect(0, 0, width, height);
    s->flags = GFX_SURFACE_OWNED;
    return s;
}

gfx_surface_t* gfx_surface_wrap(void* pixels, int width, int height, int stride_bytes, unsigned int flags) {
    if (!pixels || (stride_bytes & 3) || stride_bytes / 4 < width) {
        errno = EINVAL;
        return 0;
    }
    if (!size_ok(width, height)) return 0;
    gfx_surface_t* s = (gfx_surface_t*)malloc(sizeof(*s));
    if (!s) {
        errno = ENOMEM;
        return 0;
    }
    s->pixels = (uint32_t*)pixels;
    s->width = width;
    s->height = height;
    s->stride = stride_bytes / 4;
    s->clip = gfx_rect(0, 0, width, height);
    s->flags = flags & ~GFX_SURFACE_OWNED;
    return s;
}

gfx_surface_t* gfx_surface_copy(const gfx_surface_t* src) {
    gfx_surface_t* s = gfx_surface_create(src->width, src->height);
    if (!s) return 0;
    for (int y = 0; y < src->height; y++)
        memcpy(gfx__row(s, y), gfx__row(src, y), (size_t)src->width * 4);
    s->clip = src->clip;
    s->flags |= src->flags & GFX_SURFACE_OPAQUE;
    return s;
}

void gfx_surface_destroy(gfx_surface_t* s) {
    if (!s) return;
    if (s->flags & GFX_SURFACE_OWNED) free(s->pixels);
    free(s);
}

gfx_surface_t gfx_surface_view(const gfx_surface_t* parent, gfx_rect_t area) {
    gfx_surface_t v;
    gfx_rect_t a;
    gfx_rect_intersect(area, gfx_rect(0, 0, parent->width, parent->height), &a);
    v.pixels = gfx__row(parent, a.y) + a.x;
    v.width = a.w;
    v.height = a.h;
    v.stride = parent->stride;
    v.flags = parent->flags & ~GFX_SURFACE_OWNED;
    gfx_rect_t clip;
    gfx_rect_intersect(parent->clip, a, &clip);
    clip.x -= a.x;
    clip.y -= a.y;
    v.clip = clip;
    if (gfx_rect_empty(a)) v.pixels = parent->pixels;
    return v;
}

void gfx_set_clip(gfx_surface_t* s, gfx_rect_t clip) {
    gfx_rect_intersect(clip, gfx_rect(0, 0, s->width, s->height), &s->clip);
}

void gfx_reset_clip(gfx_surface_t* s) { s->clip = gfx_rect(0, 0, s->width, s->height); }

/* ---- Colours ---------------------------------------------------------- */

uint32_t gfx_premultiply(gfx_color_t c) {
    uint32_t a = c >> 24;
    if (a == 255) return c;
    return (gfx__scale(c, a) & 0x00FFFFFFu) | (a << 24);
}

gfx_color_t gfx_unpremultiply(uint32_t p) {
    uint32_t a = p >> 24;
    if (a == 255) return p;
    if (a == 0) return 0;
    uint32_t out = a << 24;
    for (int shift = 0; shift <= 16; shift += 8) {
        uint32_t v = ((p >> shift) & 0xFFu) * 255u;
        v = (v + a / 2) / a;
        out |= (v > 255 ? 255 : v) << shift;
    }
    return out;
}

gfx_color_t gfx_color_mix(gfx_color_t a, gfx_color_t b, int t) {
    if (t <= 0) return a;
    if (t >= 255) return b;
    uint32_t out = 0;
    for (int shift = 0; shift <= 24; shift += 8) {
        int ca = (int)((a >> shift) & 0xFFu), cb = (int)((b >> shift) & 0xFFu);
        int v = ca * 255 + (cb - ca) * t;
        out |= (uint32_t)((v + 127) / 255) << shift;
    }
    return out;
}

gfx_color_t gfx_get_pixel(const gfx_surface_t* s, int x, int y) {
    if (x < 0 || y < 0 || x >= s->width || y >= s->height) return 0;
    return gfx_unpremultiply(gfx__read(s, gfx__row(s, y)[x]));
}

void gfx_set_pixel(gfx_surface_t* s, int x, int y, gfx_color_t c) {
    if (!gfx_rect_contains(s->clip, x, y)) return;
    gfx__row(s, y)[x] = gfx_premultiply(c);
}

void gfx_blend_pixel(gfx_surface_t* s, int x, int y, gfx_color_t c) {
    if (!gfx_rect_contains(s->clip, x, y)) return;
    uint32_t* p = gfx__row(s, y) + x;
    *p = gfx__over(*p, gfx_premultiply(c));
}

/* ---- Fills ------------------------------------------------------------ */

void gfx__fill_span(uint32_t* row, int n, uint32_t value) {
    if (n <= 0) return;
    __asm__ volatile("rep stosl" : "+D"(row), "+c"(n) : "a"(value) : "memory");
}

static void blend_span(uint32_t* row, int n, uint32_t p) {
    uint32_t sa = p >> 24;
    if (sa == 255) {
        gfx__fill_span(row, n, p);
        return;
    }
    if (sa == 0) return;
    uint32_t ia = 255 - sa;
    for (int i = 0; i < n; i++) row[i] = p + gfx__scale(row[i], ia);
}

void gfx_clear_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c) {
    gfx_rect_t a;
    if (!gfx__clip(s, r, &a)) return;
    uint32_t p = gfx_premultiply(c);
    for (int y = a.y; y < a.y + a.h; y++) gfx__fill_span(gfx__row(s, y) + a.x, a.w, p);
}

void gfx_clear(gfx_surface_t* s, gfx_color_t c) { gfx_clear_rect(s, s->clip, c); }

void gfx_fill_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c) {
    gfx_rect_t a;
    if (!gfx__clip(s, r, &a)) return;
    uint32_t p = gfx_premultiply(c);
    for (int y = a.y; y < a.y + a.h; y++) blend_span(gfx__row(s, y) + a.x, a.w, p);
}

void gfx_fill_gradient(gfx_surface_t* s, gfx_rect_t r, gfx_color_t from, gfx_color_t to, int direction) {
    gfx_rect_t a;
    if (!gfx__clip(s, r, &a)) return;
    if (direction == GFX_GRADIENT_VERTICAL) {
        for (int y = a.y; y < a.y + a.h; y++) {
            int t = r.h > 1 ? (int)(((long long)(y - r.y) * 255 + (r.h - 1) / 2) / (r.h - 1)) : 0;
            blend_span(gfx__row(s, y) + a.x, a.w, gfx_premultiply(gfx_color_mix(from, to, t)));
        }
        return;
    }
    uint32_t* line = (uint32_t*)malloc((size_t)a.w * 4);
    if (!line) return;
    for (int x = 0; x < a.w; x++) {
        int t = r.w > 1 ? (int)(((long long)(a.x + x - r.x) * 255 + (r.w - 1) / 2) / (r.w - 1)) : 0;
        line[x] = gfx_premultiply(gfx_color_mix(from, to, t));
    }
    for (int y = a.y; y < a.y + a.h; y++) {
        uint32_t* row = gfx__row(s, y) + a.x;
        for (int x = 0; x < a.w; x++) row[x] = gfx__over(row[x], line[x]);
    }
    free(line);
}

void gfx_fill_mask(gfx_surface_t* s, int x, int y, const uint8_t* mask, int w, int h, int mask_stride,
                   gfx_color_t c) {
    gfx_rect_t a;
    if (!gfx__clip(s, gfx_rect(x, y, w, h), &a)) return;
    uint32_t p = gfx_premultiply(c);
    if (!(p >> 24)) return;
    for (int row = a.y; row < a.y + a.h; row++) {
        const uint8_t* m = mask + (size_t)(row - y) * (size_t)mask_stride + (a.x - x);
        uint32_t* d = gfx__row(s, row) + a.x;
        for (int i = 0; i < a.w; i++) {
            uint32_t cover = m[i];
            if (!cover) continue;
            d[i] = gfx__over(d[i], cover == 255 ? p : gfx__scale(p, cover));
        }
    }
}

/* ---- Copies ----------------------------------------------------------- */

/* Clips a copy of src_area (NULL: all of src) at dx, dy into dst: on return
 * *sa and *da are the same size, both inside their surfaces and da inside
 * dst's clip. Returns 0 if nothing is left. */
static int clip_copy(const gfx_surface_t* dst, int dx, int dy, const gfx_surface_t* src, const gfx_rect_t* src_area,
                     gfx_rect_t* sa, gfx_rect_t* da) {
    gfx_rect_t s0 = src_area ? *src_area : gfx_rect(0, 0, src->width, src->height);
    gfx_rect_t s1;
    if (!gfx_rect_intersect(s0, gfx_rect(0, 0, src->width, src->height), &s1)) return 0;
    dx += s1.x - s0.x;
    dy += s1.y - s0.y;
    gfx_rect_t d;
    if (!gfx__clip(dst, gfx_rect(dx, dy, s1.w, s1.h), &d)) return 0;
    *sa = gfx_rect(s1.x + (d.x - dx), s1.y + (d.y - dy), d.w, d.h);
    *da = d;
    return 1;
}

void gfx_blit(gfx_surface_t* dst, int dx, int dy, const gfx_surface_t* src, const gfx_rect_t* src_area) {
    gfx_rect_t sa, da;
    if (!clip_copy(dst, dx, dy, src, src_area, &sa, &da)) return;
    int set_alpha = (src->flags & GFX_SURFACE_OPAQUE) && !(dst->flags & GFX_SURFACE_OPAQUE);
    /* Rows go bottom-up when copying downwards within one buffer. */
    int down = da.y > sa.y;
    for (int i = 0; i < da.h; i++) {
        int k = down ? da.h - 1 - i : i;
        uint32_t* d = gfx__row(dst, da.y + k) + da.x;
        const uint32_t* s = gfx__row(src, sa.y + k) + sa.x;
        if (d != s) memmove(d, s, (size_t)da.w * 4);
        if (set_alpha)
            for (int x = 0; x < da.w; x++) d[x] |= 0xFF000000u;
    }
}

void gfx_blend(gfx_surface_t* dst, int dx, int dy, const gfx_surface_t* src, const gfx_rect_t* src_area,
               int opacity) {
    if (opacity <= 0) return;
    if (opacity > 255) opacity = 255;
    if (opacity == 255 && (src->flags & GFX_SURFACE_OPAQUE)) {
        gfx_blit(dst, dx, dy, src, src_area);
        return;
    }
    gfx_rect_t sa, da;
    if (!clip_copy(dst, dx, dy, src, src_area, &sa, &da)) return;
    int down = da.y > sa.y;
    for (int i = 0; i < da.h; i++) {
        int k = down ? da.h - 1 - i : i;
        uint32_t* d = gfx__row(dst, da.y + k) + da.x;
        const uint32_t* s = gfx__row(src, sa.y + k) + sa.x;
        for (int x = 0; x < da.w; x++) {
            uint32_t p = gfx__read(src, s[x]);
            if (opacity != 255) p = gfx__scale(p, (uint32_t)opacity);
            d[x] = gfx__over(d[x], p);
        }
    }
}

/* Two pixels mixed: w = 0 gives a, w = 256 gives b. */
static inline uint32_t lerp(uint32_t a, uint32_t b, uint32_t w) {
    uint32_t iw = 256 - w;
    uint32_t rb = (((a & 0x00FF00FFu) * iw + (b & 0x00FF00FFu) * w) >> 8) & 0x00FF00FFu;
    uint32_t ag = (((a >> 8) & 0x00FF00FFu) * iw + ((b >> 8) & 0x00FF00FFu) * w) & 0xFF00FF00u;
    return rb | ag;
}

/* For each destination pixel along one axis: the source index and the
 * 8-bit weight of the next source pixel (smooth), relative to the area. */
static void scale_axis(int dst_len, int src_len, int smooth, int* index, uint8_t* weight) {
    int step = (int)(((long long)src_len << 16) / dst_len);
    for (int i = 0; i < dst_len; i++) {
        if (!smooth) {
            int v = (int)(((long long)(2 * i + 1) * src_len) / (2 * dst_len));
            index[i] = v < src_len ? v : src_len - 1;
            weight[i] = 0;
            continue;
        }
        int u = i * step + step / 2 - 32768;
        if (u < 0) u = 0;
        if (u > (src_len - 1) << 16) u = (src_len - 1) << 16;
        index[i] = u >> 16;
        weight[i] = (uint8_t)((u >> 8) & 0xFF);
        if (index[i] >= src_len - 1) {
            index[i] = src_len - 1;
            weight[i] = 0;
        }
    }
}

void gfx_blit_scaled(gfx_surface_t* dst, gfx_rect_t dst_area, const gfx_surface_t* src, const gfx_rect_t* src_area,
                     int flags) {
    gfx_rect_t sa, da;
    if (gfx_rect_empty(dst_area)) return;
    if (!gfx_rect_intersect(src_area ? *src_area : gfx_rect(0, 0, src->width, src->height),
                            gfx_rect(0, 0, src->width, src->height), &sa))
        return;
    if (!gfx__clip(dst, dst_area, &da)) return;
    if (dst_area.w > GFX_MAX_SIDE || dst_area.h > GFX_MAX_SIDE) return;
    int smooth = flags & GFX_SCALE_SMOOTH;
    int* xi = (int*)malloc((size_t)dst_area.w * sizeof(int));
    int* yi = (int*)malloc((size_t)dst_area.h * sizeof(int));
    uint8_t* xw = (uint8_t*)malloc((size_t)dst_area.w);
    uint8_t* yw = (uint8_t*)malloc((size_t)dst_area.h);
    if (xi && yi && xw && yw) {
        scale_axis(dst_area.w, sa.w, smooth, xi, xw);
        scale_axis(dst_area.h, sa.h, smooth, yi, yw);
        for (int y = da.y; y < da.y + da.h; y++) {
            int ty = y - dst_area.y;
            const uint32_t* r0 = gfx__row(src, sa.y + yi[ty]) + sa.x;
            const uint32_t* r1 = yw[ty] ? r0 + src->stride : r0;
            uint32_t* d = gfx__row(dst, y);
            for (int x = da.x; x < da.x + da.w; x++) {
                int tx = x - dst_area.x;
                int i = xi[tx];
                uint32_t p;
                if (!smooth) {
                    p = gfx__read(src, r0[i]);
                } else {
                    int j = xw[tx] ? i + 1 : i;
                    uint32_t top = lerp(gfx__read(src, r0[i]), gfx__read(src, r0[j]), xw[tx]);
                    uint32_t bottom = lerp(gfx__read(src, r1[i]), gfx__read(src, r1[j]), xw[tx]);
                    p = lerp(top, bottom, yw[ty]);
                }
                d[x] = (flags & GFX_SCALE_BLEND) ? gfx__over(d[x], p) : p;
            }
        }
    }
    free(xi);
    free(yi);
    free(xw);
    free(yw);
}
