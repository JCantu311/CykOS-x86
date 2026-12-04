/* libcykgfx shapes: lines, rectangle outlines, rounded rectangles, circles. */
#include <math.h>
#include <stdlib.h>

#include "internal.h"

static inline void plot(gfx_surface_t* s, int x, int y, uint32_t p) {
    if (!gfx_rect_contains(s->clip, x, y)) return;
    uint32_t* d = gfx__row(s, y) + x;
    *d = gfx__over(*d, p);
}

/* Liang-Barsky: trims the segment to the clip rectangle (pixel centres).
 * Returns 0 if it misses. Only used when an end point lies outside, so lines
 * inside the clip keep their exact pixels. */
static int clip_segment(const gfx_rect_t* c, int* x0, int* y0, int* x1, int* y1) {
    double dx = (double)*x1 - *x0, dy = (double)*y1 - *y0;
    double t0 = 0.0, t1 = 1.0;
    double p[4] = { -dx, dx, -dy, dy };
    double q[4] = { (double)*x0 - c->x, (double)(c->x + c->w - 1) - *x0, (double)*y0 - c->y,
                    (double)(c->y + c->h - 1) - *y0 };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0) return 0;
            continue;
        }
        double t = q[i] / p[i];
        if (p[i] < 0.0) {
            if (t > t1) return 0;
            if (t > t0) t0 = t;
        } else {
            if (t < t0) return 0;
            if (t < t1) t1 = t;
        }
    }
    double ax = *x0, ay = *y0;
    *x0 = (int)floor(ax + t0 * dx + 0.5);
    *y0 = (int)floor(ay + t0 * dy + 0.5);
    *x1 = (int)floor(ax + t1 * dx + 0.5);
    *y1 = (int)floor(ay + t1 * dy + 0.5);
    return 1;
}

static int prepare_line(const gfx_surface_t* s, int* x0, int* y0, int* x1, int* y1) {
    if (gfx_rect_empty(s->clip)) return 0;
    if (gfx_rect_contains(s->clip, *x0, *y0) && gfx_rect_contains(s->clip, *x1, *y1)) return 1;
    return clip_segment(&s->clip, x0, y0, x1, y1);
}

void gfx_draw_line(gfx_surface_t* s, int x0, int y0, int x1, int y1, gfx_color_t c) {
    uint32_t p = gfx_premultiply(c);
    if (!(p >> 24) || !prepare_line(s, &x0, &y0, &x1, &y1)) return;
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        plot(s, x0, y0, p);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/* Xiaolin Wu's line: each step along the major axis covers two pixels of
 * the minor axis in proportion to the distance from the ideal line. */
void gfx_draw_line_aa(gfx_surface_t* s, int x0, int y0, int x1, int y1, gfx_color_t c) {
    uint32_t p = gfx_premultiply(c);
    if (!(p >> 24) || !prepare_line(s, &x0, &y0, &x1, &y1)) return;
    int steep = abs(y1 - y0) > abs(x1 - x0);
    if (steep) {
        int t = x0; x0 = y0; y0 = t;
        t = x1; x1 = y1; y1 = t;
    }
    if (x0 > x1) {
        int t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }
    int dx = x1 - x0;
    /* Minor coordinate in 16.16 fixed point. */
    int gradient = dx ? (int)(((long long)(y1 - y0) << 16) / dx) : 0;
    int y = y0 << 16;
    for (int x = x0; x <= x1; x++, y += gradient) {
        int iy = y >> 16;
        uint32_t frac = (uint32_t)(y >> 8) & 0xFFu;
        uint32_t a = 255 - frac, b = frac;
        if (steep) {
            if (a) plot(s, iy, x, a == 255 ? p : gfx__scale(p, a));
            if (b) plot(s, iy + 1, x, gfx__scale(p, b));
        } else {
            if (a) plot(s, x, iy, a == 255 ? p : gfx__scale(p, a));
            if (b) plot(s, x, iy + 1, gfx__scale(p, b));
        }
    }
}

void gfx_draw_rect(gfx_surface_t* s, gfx_rect_t r, int thickness, gfx_color_t c) {
    if (gfx_rect_empty(r) || thickness <= 0) return;
    if (thickness * 2 >= r.w || thickness * 2 >= r.h) {
        gfx_fill_rect(s, r, c);
        return;
    }
    gfx_fill_rect(s, gfx_rect(r.x, r.y, r.w, thickness), c);
    gfx_fill_rect(s, gfx_rect(r.x, r.y + r.h - thickness, r.w, thickness), c);
    gfx_fill_rect(s, gfx_rect(r.x, r.y + thickness, thickness, r.h - 2 * thickness), c);
    gfx_fill_rect(s, gfx_rect(r.x + r.w - thickness, r.y + thickness, thickness, r.h - 2 * thickness), c);
}

/* A rounded rectangle with integer edges and a corner radius in pixels
 * (fractional for circles of odd diameter). */
typedef struct {
    int x0, y0, x1, y1;  /* x1, y1 exclusive */
    float radius;
} rrect_t;

static rrect_t make_rrect(gfx_rect_t r, float radius) {
    rrect_t q = { r.x, r.y, r.x + r.w, r.y + r.h, radius };
    float limit = (r.w < r.h ? r.w : r.h) * 0.5f;
    if (q.radius > limit) q.radius = limit;
    if (q.radius < 0.0f) q.radius = 0.0f;
    return q;
}

/* Coverage 0-255 of pixel px, py: how much of it lies inside the shape,
 * from the distance of its centre to the corner arc. */
static uint32_t rrect_cover(const rrect_t* q, int px, int py) {
    if (px < q->x0 || py < q->y0 || px >= q->x1 || py >= q->y1) return 0;
    float fx = px + 0.5f, fy = py + 0.5f, r = q->radius;
    float cx, cy;
    if (fx < q->x0 + r) cx = q->x0 + r;
    else if (fx > q->x1 - r) cx = q->x1 - r;
    else return 255;
    if (fy < q->y0 + r) cy = q->y0 + r;
    else if (fy > q->y1 - r) cy = q->y1 - r;
    else return 255;
    float d = sqrtf((fx - cx) * (fx - cx) + (fy - cy) * (fy - cy));
    float cover = r - d + 0.5f;
    if (cover <= 0.0f) return 0;
    if (cover >= 1.0f) return 255;
    return (uint32_t)(cover * 255.0f + 0.5f);
}

/* Rows whose pixel centres are clear of the corner arcs. */
static int rrect_straight_row(const rrect_t* q, int y) {
    float fy = y + 0.5f;
    return fy >= q->y0 + q->radius && fy <= q->y1 - q->radius;
}

static void blend_cover(gfx_surface_t* s, int x, int y, uint32_t p, uint32_t cover) {
    if (!cover) return;
    uint32_t* d = gfx__row(s, y) + x;
    *d = gfx__over(*d, cover == 255 ? p : gfx__scale(p, cover));
}

static void fill_rrect(gfx_surface_t* s, const rrect_t* q, gfx_color_t c) {
    gfx_rect_t a;
    if (!gfx__clip(s, gfx_rect(q->x0, q->y0, q->x1 - q->x0, q->y1 - q->y0), &a)) return;
    uint32_t p = gfx_premultiply(c);
    if (!(p >> 24)) return;
    for (int y = a.y; y < a.y + a.h; y++) {
        if (rrect_straight_row(q, y)) {
            gfx_fill_rect(s, gfx_rect(a.x, y, a.w, 1), c);
            continue;
        }
        for (int x = a.x; x < a.x + a.w; x++) blend_cover(s, x, y, p, rrect_cover(q, x, y));
    }
}

/* The ring between an outer and an inner rounded rectangle. */
static void stroke_rrect(gfx_surface_t* s, const rrect_t* outer, int thickness, gfx_color_t c) {
    if (thickness <= 0) return;
    int w = outer->x1 - outer->x0, h = outer->y1 - outer->y0;
    if (thickness * 2 >= w || thickness * 2 >= h) {
        fill_rrect(s, outer, c);
        return;
    }
    rrect_t inner = { outer->x0 + thickness, outer->y0 + thickness, outer->x1 - thickness,
                      outer->y1 - thickness, outer->radius - thickness };
    if (inner.radius < 0.0f) inner.radius = 0.0f;
    gfx_rect_t a;
    if (!gfx__clip(s, gfx_rect(outer->x0, outer->y0, w, h), &a)) return;
    uint32_t p = gfx_premultiply(c);
    if (!(p >> 24)) return;
    for (int y = a.y; y < a.y + a.h; y++) {
        if (y >= inner.y0 && y < inner.y1 && rrect_straight_row(&inner, y) && rrect_straight_row(outer, y)) {
            /* Only the left and right bands are drawn on these rows. */
            gfx_fill_rect(s, gfx_rect(outer->x0, y, thickness, 1), c);
            gfx_fill_rect(s, gfx_rect(inner.x1, y, thickness, 1), c);
            continue;
        }
        for (int x = a.x; x < a.x + a.w; x++) {
            int o = (int)rrect_cover(outer, x, y), i = (int)rrect_cover(&inner, x, y);
            blend_cover(s, x, y, p, o > i ? (uint32_t)(o - i) : 0);
        }
    }
}

void gfx_fill_rounded_rect(gfx_surface_t* s, gfx_rect_t r, int radius, gfx_color_t c) {
    if (gfx_rect_empty(r)) return;
    rrect_t q = make_rrect(r, (float)radius);
    fill_rrect(s, &q, c);
}

void gfx_draw_rounded_rect(gfx_surface_t* s, gfx_rect_t r, int radius, int thickness, gfx_color_t c) {
    if (gfx_rect_empty(r)) return;
    rrect_t q = make_rrect(r, (float)radius);
    stroke_rrect(s, &q, thickness, c);
}

/* A circle of radius r covers pixels cx - r .. cx + r: its centre is the
 * middle of pixel cx, cy and its true radius r + 0.5. */
void gfx_fill_circle(gfx_surface_t* s, int cx, int cy, int radius, gfx_color_t c) {
    if (radius < 0) return;
    rrect_t q = make_rrect(gfx_rect(cx - radius, cy - radius, 2 * radius + 1, 2 * radius + 1), radius + 0.5f);
    fill_rrect(s, &q, c);
}

void gfx_draw_circle(gfx_surface_t* s, int cx, int cy, int radius, int thickness, gfx_color_t c) {
    if (radius < 0) return;
    rrect_t q = make_rrect(gfx_rect(cx - radius, cy - radius, 2 * radius + 1, 2 * radius + 1), radius + 0.5f);
    stroke_rrect(s, &q, thickness, c);
}
