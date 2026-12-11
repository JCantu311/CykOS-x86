/* libcykgfx: the classic 3D look (bevels, grooves, dithered fills, focus
 * outlines and arrows). */
#include "internal.h"

/* One ring of a bevel: `tl` along the top and left, `br` along the bottom
 * and right (the corners where they meet belong to `br`). */
static void ring(gfx_surface_t* s, gfx_rect_t r, gfx_color_t tl, gfx_color_t br) {
    if (r.w <= 0 || r.h <= 0) return;
    gfx_fill_rect(s, gfx_rect(r.x, r.y, r.w - 1, 1), tl);
    gfx_fill_rect(s, gfx_rect(r.x, r.y + 1, 1, r.h - 2), tl);
    gfx_fill_rect(s, gfx_rect(r.x, r.y + r.h - 1, r.w, 1), br);
    gfx_fill_rect(s, gfx_rect(r.x + r.w - 1, r.y, 1, r.h - 1), br);
}

void gfx_draw_bevel(gfx_surface_t* s, gfx_rect_t r, int style) {
    gfx_rect_t in = gfx_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    switch (style) {
    case GFX_BEVEL_RAISED:
        ring(s, r, GFX_HILIGHT, GFX_DARK_SHADOW);
        ring(s, in, GFX_LIGHT, GFX_SHADOW);
        break;
    case GFX_BEVEL_PRESSED:
        ring(s, r, GFX_DARK_SHADOW, GFX_HILIGHT);
        ring(s, in, GFX_SHADOW, GFX_LIGHT);
        break;
    case GFX_BEVEL_SUNKEN:
        ring(s, r, GFX_SHADOW, GFX_HILIGHT);
        ring(s, in, GFX_DARK_SHADOW, GFX_LIGHT);
        break;
    case GFX_BEVEL_WINDOW:
        ring(s, r, GFX_LIGHT, GFX_DARK_SHADOW);
        ring(s, in, GFX_HILIGHT, GFX_SHADOW);
        break;
    case GFX_BEVEL_THIN_RAISED: ring(s, r, GFX_HILIGHT, GFX_SHADOW); break;
    case GFX_BEVEL_THIN_SUNKEN: ring(s, r, GFX_SHADOW, GFX_HILIGHT); break;
    }
}

void gfx_draw_etched_hline(gfx_surface_t* s, int x, int y, int w) {
    gfx_fill_rect(s, gfx_rect(x, y, w, 1), GFX_SHADOW);
    gfx_fill_rect(s, gfx_rect(x, y + 1, w, 1), GFX_HILIGHT);
}

void gfx_draw_etched_vline(gfx_surface_t* s, int x, int y, int h) {
    gfx_fill_rect(s, gfx_rect(x, y, 1, h), GFX_SHADOW);
    gfx_fill_rect(s, gfx_rect(x + 1, y, 1, h), GFX_HILIGHT);
}

void gfx_fill_dither(gfx_surface_t* s, gfx_rect_t r, gfx_color_t a, gfx_color_t b) {
    gfx_rect_t c;
    if (!gfx_rect_intersect(r, s->clip, &c)) return;
    uint32_t pa = gfx_premultiply(a), pb = gfx_premultiply(b);
    int opaque = (a >> 24) == 0xFF && (b >> 24) == 0xFF;
    for (int y = c.y; y < c.y + c.h; y++) {
        uint32_t* row = gfx__row(s, y);
        for (int x = c.x; x < c.x + c.w; x++) {
            uint32_t p = ((x ^ y) & 1) ? pb : pa;
            row[x] = opaque ? p : gfx__over(row[x], p);
        }
    }
}

void gfx_draw_focus_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c) {
    /* Every other pixel of the outline, in a pattern fixed to the surface. */
    for (int x = r.x; x < r.x + r.w; x++) {
        if (!((x + r.y) & 1)) gfx_blend_pixel(s, x, r.y, c);
        if (r.h > 1 && !((x + r.y + r.h - 1) & 1)) gfx_blend_pixel(s, x, r.y + r.h - 1, c);
    }
    for (int y = r.y + 1; y < r.y + r.h - 1; y++) {
        if (!((r.x + y) & 1)) gfx_blend_pixel(s, r.x, y, c);
        if (r.w > 1 && !((r.x + r.w - 1 + y) & 1)) gfx_blend_pixel(s, r.x + r.w - 1, y, c);
    }
}

void gfx_draw_arrow(gfx_surface_t* s, gfx_rect_t r, int direction, gfx_color_t c) {
    /* A 7 x 4 triangle (4 x 7 sideways). */
    int vertical = direction == GFX_ARROW_UP || direction == GFX_ARROW_DOWN;
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    for (int i = 0; i < 4; i++) {
        int len = 7 - 2 * i;
        int pos = direction == GFX_ARROW_UP || direction == GFX_ARROW_LEFT ? 1 - i : i - 2;
        if (vertical) gfx_fill_rect(s, gfx_rect(cx - 3 + i, cy + pos, len, 1), c);
        else gfx_fill_rect(s, gfx_rect(cx + pos, cy - 3 + i, 1, len), c);
    }
}
