/* The CykDE theme's drawing helpers: soft shadows, the logo band and
 * antialiased line icons (see cykgfx.h, "The CykDE theme").
 *
 * Shapes are worked out per pixel from distances: a pixel's coverage is how
 * far its centre lies inside the shape's edge, which gives antialiasing
 * without supersampling. */
#include <math.h>

#include "internal.h"

static void blend(gfx_surface_t* s, int x, int y, uint32_t p, float cover) {
    if (cover <= 0.0f) return;
    uint32_t a = cover >= 1.0f ? 255u : (uint32_t)(cover * 255.0f + 0.5f);
    uint32_t* d = gfx__row(s, y) + x;
    *d = gfx__over(*d, a == 255u ? p : gfx__scale(p, a));
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- Shadows ------------------------------------------------------------------ */

/* Distance from (px, py) to a rounded rectangle (negative inside). */
static float rrect_distance(float px, float py, float cx, float cy, float hw, float hh, float radius) {
    float qx = fabsf(px - cx) - (hw - radius), qy = fabsf(py - cy) - (hh - radius);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float inside = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (inside < 0 ? inside : 0) - radius;
}

void gfx_draw_shadow(gfx_surface_t* s, gfx_rect_t r, int radius, int size) {
    if (gfx_rect_empty(r) || size <= 0) return;
    int drop = size / 3; /* the light comes from above */
    gfx_rect_t area = gfx_rect(r.x - size, r.y - size + drop, r.w + 2 * size, r.h + 2 * size);
    gfx_rect_t a;
    if (!gfx__clip(s, area, &a)) return;
    float cx = r.x + r.w * 0.5f, cy = r.y + drop + r.h * 0.5f;
    float hw = r.w * 0.5f, hh = r.h * 0.5f, rad = (float)radius;
    if (rad > hw) rad = hw;
    if (rad > hh) rad = hh;
    const float strength = 0.28f;
    for (int y = a.y; y < a.y + a.h; y++) {
        for (int x = a.x; x < a.x + a.w; x++) {
            /* Pixels the shape itself will cover are left alone. */
            if (x >= r.x + radius && x < r.x + r.w - radius && y >= r.y + radius && y < r.y + r.h - radius) {
                x = r.x + r.w - radius - 1;
                continue;
            }
            float d = rrect_distance(x + 0.5f, y + 0.5f, cx, cy, hw, hh, rad);
            if (d >= size) continue;
            float t = d <= 0 ? 1.0f : 1.0f - d / size;
            blend(s, x, y, gfx_premultiply(GFX_RGBA(10, 16, 30, 255)), strength * t * t);
        }
    }
}

/* ---- The band -------------------------------------------------------------- */

void gfx_draw_cykos_band(gfx_surface_t* s, gfx_rect_t r, int across) {
    static const gfx_color_t colours[3] = { GFX_CYK_YELLOW, GFX_CYK_RED, GFX_CYK_BLUE };
    int n = across ? r.w : r.h;
    for (int i = 0; i < 3; i++) {
        int a = n * i / 3, b = n * (i + 1) / 3;
        gfx_rect_t part = across ? gfx_rect(r.x + a, r.y, b - a, r.h) : gfx_rect(r.x, r.y + a, r.w, b - a);
        gfx_fill_rect(s, part, colours[i]);
    }
}

/* ---- Strokes ---------------------------------------------------------------- */

void gfx_stroke_line(gfx_surface_t* s, float x0, float y0, float x1, float y1, float width, gfx_color_t c) {
    float h = width * 0.5f;
    int bx0 = (int)floorf((x0 < x1 ? x0 : x1) - h - 1), bx1 = (int)ceilf((x0 > x1 ? x0 : x1) + h + 1);
    int by0 = (int)floorf((y0 < y1 ? y0 : y1) - h - 1), by1 = (int)ceilf((y0 > y1 ? y0 : y1) + h + 1);
    gfx_rect_t a;
    if (!gfx__clip(s, gfx_rect(bx0, by0, bx1 - bx0, by1 - by0), &a)) return;
    uint32_t p = gfx_premultiply(c);
    float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    for (int y = a.y; y < a.y + a.h; y++) {
        for (int x = a.x; x < a.x + a.w; x++) {
            float px = x + 0.5f - x0, py = y + 0.5f - y0;
            float t = len2 > 0 ? clampf((px * dx + py * dy) / len2, 0.0f, 1.0f) : 0.0f;
            float ex = px - t * dx, ey = py - t * dy;
            blend(s, x, y, p, clampf(h - sqrtf(ex * ex + ey * ey) + 0.5f, 0.0f, 1.0f));
        }
    }
}

#define PI_F 3.14159265f

/* A ring of radius `radius` around (cx, cy) from angle a0 to a1 (radians,
 * 0 at the top, growing clockwise, a0 < a1 <= a0 + 2 pi), with round ends. */
static void stroke_arc(gfx_surface_t* s, float cx, float cy, float radius, float width, float a0, float a1,
                       gfx_color_t c) {
    float h = width * 0.5f, reach = radius + h + 1;
    gfx_rect_t a;
    if (!gfx__clip(s, gfx_rect((int)floorf(cx - reach), (int)floorf(cy - reach), (int)(2 * reach) + 2,
                               (int)(2 * reach) + 2), &a))
        return;
    uint32_t p = gfx_premultiply(c);
    float ex0 = cx + radius * sinf(a0), ey0 = cy - radius * cosf(a0);
    float ex1 = cx + radius * sinf(a1), ey1 = cy - radius * cosf(a1);
    for (int y = a.y; y < a.y + a.h; y++) {
        for (int x = a.x; x < a.x + a.w; x++) {
            float px = x + 0.5f - cx, py = y + 0.5f - cy;
            float th = atan2f(px, -py);
            if (th < a0) th += 2 * PI_F;
            float d;
            if (th <= a1) d = fabsf(sqrtf(px * px + py * py) - radius);
            else {
                float d0 = hypotf(x + 0.5f - ex0, y + 0.5f - ey0), d1 = hypotf(x + 0.5f - ex1, y + 0.5f - ey1);
                d = d0 < d1 ? d0 : d1;
            }
            blend(s, x, y, p, clampf(h - d + 0.5f, 0.0f, 1.0f));
        }
    }
}

/* ---- Icons ------------------------------------------------------------------ */

void gfx_draw_icon(gfx_surface_t* s, gfx_rect_t r, int icon, gfx_color_t c) {
    float u = (float)(r.w < r.h ? r.w : r.h);
    float k = u * 0.5f;
    /* The centre, on a pixel centre for odd sizes so straight lines stay
     * crisp. */
    float cx = r.x + (float)(r.w / 2) + ((r.w & 1) ? 0.5f : 0.0f);
    float cy = r.y + (float)(r.h / 2) + ((r.h & 1) ? 0.5f : 0.0f);
    float lw = u >= 18 ? 1.8f : 1.3f;
    float sx = floorf(cx) + 0.5f, sy = floorf(cy) + 0.5f; /* pixel centres near the middle */
    switch (icon) {
    case GFX_ICON_CLOSE: {
        float e = k * 0.55f;
        gfx_stroke_line(s, cx - e, cy - e, cx + e, cy + e, lw, c);
        gfx_stroke_line(s, cx - e, cy + e, cx + e, cy - e, lw, c);
        break;
    }
    case GFX_ICON_MINIMISE: {
        float e = floorf(k * 0.6f);
        gfx_stroke_line(s, sx - e, sy, sx + e, sy, 1.0f, c);
        break;
    }
    case GFX_ICON_MAXIMISE: {
        float e = floorf(k * 0.55f);
        gfx_stroke_line(s, sx - e, sy - e, sx + e, sy - e, 1.0f, c);
        gfx_stroke_line(s, sx + e, sy - e, sx + e, sy + e, 1.0f, c);
        gfx_stroke_line(s, sx + e, sy + e, sx - e, sy + e, 1.0f, c);
        gfx_stroke_line(s, sx - e, sy + e, sx - e, sy - e, 1.0f, c);
        break;
    }
    case GFX_ICON_RESTORE: {
        float e = floorf(k * 0.45f), o = floorf(k * 0.22f) + 1;
        float x = sx - o, y = sy + o; /* the front square, down and left */
        gfx_stroke_line(s, x - e, y - e, x + e, y - e, 1.0f, c);
        gfx_stroke_line(s, x + e, y - e, x + e, y + e, 1.0f, c);
        gfx_stroke_line(s, x + e, y + e, x - e, y + e, 1.0f, c);
        gfx_stroke_line(s, x - e, y + e, x - e, y - e, 1.0f, c);
        x = sx + o, y = sy - o; /* the back one shows above and right */
        gfx_stroke_line(s, x - e, y - e, x + e, y - e, 1.0f, c);
        gfx_stroke_line(s, x + e, y - e, x + e, y + e, 1.0f, c);
        gfx_stroke_line(s, x - e, y - e, x - e, y - e + (o > 1 ? o - 1 : 0), 1.0f, c);
        gfx_stroke_line(s, x + e - o + 1, y + e, x + e, y + e, 1.0f, c);
        break;
    }
    case GFX_ICON_POWER: {
        float radius = k * 0.62f, gap = 0.62f;
        stroke_arc(s, cx, cy + k * 0.06f, radius, lw, gap, 2 * PI_F - gap, c);
        gfx_stroke_line(s, cx, cy - k * 0.78f, cx, cy - k * 0.08f, lw, c);
        break;
    }
    case GFX_ICON_RESTART: {
        float radius = k * 0.6f, a = k * 0.28f;
        stroke_arc(s, cx, cy, radius, lw, 0.9f, 2 * PI_F, c);
        float tx = cx + a * 0.4f, ty = cy - radius; /* the end at the top, heading right */
        gfx_stroke_line(s, tx, ty, tx - a, ty - a, lw, c);
        gfx_stroke_line(s, tx, ty, tx - a, ty + a, lw, c);
        break;
    }
    case GFX_ICON_LOGOUT: {
        float e = k * 0.7f, dx = cx - k * 0.25f;
        /* The door: an open bracket on the left. */
        gfx_stroke_line(s, dx, cy - e, dx - e * 0.75f, cy - e, lw, c);
        gfx_stroke_line(s, dx - e * 0.75f, cy - e, dx - e * 0.75f, cy + e, lw, c);
        gfx_stroke_line(s, dx - e * 0.75f, cy + e, dx, cy + e, lw, c);
        /* The arrow out of it. */
        float ax = cx + k * 0.75f, a = k * 0.32f;
        gfx_stroke_line(s, dx - e * 0.2f, cy, ax, cy, lw, c);
        gfx_stroke_line(s, ax, cy, ax - a, cy - a, lw, c);
        gfx_stroke_line(s, ax, cy, ax - a, cy + a, lw, c);
        break;
    }
    case GFX_ICON_CHECK:
        gfx_stroke_line(s, cx - k * 0.55f, cy + k * 0.02f, cx - k * 0.15f, cy + k * 0.42f, lw, c);
        gfx_stroke_line(s, cx - k * 0.15f, cy + k * 0.42f, cx + k * 0.6f, cy - k * 0.42f, lw, c);
        break;
    case GFX_ICON_CHEVRON:
        gfx_stroke_line(s, cx - k * 0.45f, cy - k * 0.2f, cx, cy + k * 0.25f, lw, c);
        gfx_stroke_line(s, cx, cy + k * 0.25f, cx + k * 0.45f, cy - k * 0.2f, lw, c);
        break;
    }
}
