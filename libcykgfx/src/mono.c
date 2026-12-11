/* libcykgfx: the one-bit look (patterns, inverting, dimming and rounded
 * boxes on a pixel grid). Every operation here is one a 6502 does with
 * AND, ORA and EOR on a bitmap. */
#include <string.h>

#include "internal.h"

void gfx_fill_pattern(gfx_surface_t* s, gfx_rect_t r, gfx_pattern_t pattern, gfx_color_t fg, gfx_color_t bg) {
    gfx_rect_t c;
    if (!gfx__clip(s, r, &c)) return;
    uint32_t pf = gfx_premultiply(fg), pb = gfx_premultiply(bg);
    for (int y = c.y; y < c.y + c.h; y++) {
        uint32_t* row = gfx__row(s, y);
        uint8_t bits = pattern.rows[y & 7];
        for (int x = c.x; x < c.x + c.w; x++) row[x] = (bits & (0x80u >> (x & 7))) ? pf : pb;
    }
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int gfx_pattern_parse(const char* text, gfx_pattern_t* out) {
    static const struct {
        const char* name;
        gfx_pattern_t pattern;
    } named[] = {
        { "white", GFX_PATTERN_WHITE }, { "light", GFX_PATTERN_LIGHT },   { "ltgray", GFX_PATTERN_LTGRAY },
        { "gray", GFX_PATTERN_GRAY },   { "dkgray", GFX_PATTERN_DKGRAY }, { "black", GFX_PATTERN_BLACK },
    };
    if (!text) return 0;
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++)
        if (!strcmp(text, named[i].name)) {
            *out = named[i].pattern;
            return 1;
        }
    if (strlen(text) != 16) return 0;
    gfx_pattern_t p;
    for (int i = 0; i < 8; i++) {
        int hi = hex_digit(text[2 * i]), lo = hex_digit(text[2 * i + 1]);
        if (hi < 0 || lo < 0) return 0;
        p.rows[i] = (uint8_t)(hi << 4 | lo);
    }
    *out = p;
    return 1;
}

void gfx_invert_rect(gfx_surface_t* s, gfx_rect_t r) {
    gfx_rect_t c;
    if (!gfx__clip(s, r, &c)) return;
    for (int y = c.y; y < c.y + c.h; y++) {
        uint32_t* row = gfx__row(s, y);
        for (int x = c.x; x < c.x + c.w; x++) {
            uint32_t p = gfx__read(s, row[x]);
            uint32_t a = p >> 24;
            /* Premultiplied: each colour channel becomes a - channel. */
            uint32_t rgb = ((a * 0x010101u) - (p & 0x00FFFFFFu)) & 0x00FFFFFFu;
            row[x] = (p & 0xFF000000u) | rgb;
        }
    }
}

void gfx_dim_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t bg) {
    gfx_rect_t c;
    if (!gfx__clip(s, r, &c)) return;
    uint32_t pb = gfx_premultiply(bg);
    for (int y = c.y; y < c.y + c.h; y++) {
        uint32_t* row = gfx__row(s, y);
        for (int x = c.x + ((c.x + y + 1) & 1); x < c.x + c.w; x += 2) row[x] = pb;
    }
}

/* How far row `y` (0 = the top) of a corner of radius `radius` starts in
 * from the side: the pixels whose centres lie outside the circle. */
static int corner_inset(int radius, int y) {
    int dy = 2 * (radius - y) - 1; /* twice the distance from the centre row */
    int r2 = 4 * radius * radius;
    int inset = 0;
    while (inset < radius) {
        int dx = 2 * (radius - inset) - 1;
        if (dx * dx + dy * dy <= r2) break;
        inset++;
    }
    return inset;
}

/* Fills r with corners cut to `radius`. */
static void fill_rounded(gfx_surface_t* s, gfx_rect_t r, int radius, gfx_color_t c) {
    if (r.w <= 0 || r.h <= 0) return;
    if (radius > r.w / 2) radius = r.w / 2;
    if (radius > r.h / 2) radius = r.h / 2;
    for (int y = 0; y < radius; y++) {
        int in = corner_inset(radius, y);
        gfx_fill_rect(s, gfx_rect(r.x + in, r.y + y, r.w - 2 * in, 1), c);
        gfx_fill_rect(s, gfx_rect(r.x + in, r.y + r.h - 1 - y, r.w - 2 * in, 1), c);
    }
    gfx_fill_rect(s, gfx_rect(r.x, r.y + radius, r.w, r.h - 2 * radius), c);
}

/* A one-pixel outline of r with corners cut to `radius`. */
static void outline_rounded(gfx_surface_t* s, gfx_rect_t r, int radius, gfx_color_t c) {
    if (r.w <= 0 || r.h <= 0) return;
    if (radius > r.w / 2) radius = r.w / 2;
    if (radius > r.h / 2) radius = r.h / 2;
    gfx_fill_rect(s, gfx_rect(r.x + radius, r.y, r.w - 2 * radius, 1), c);
    gfx_fill_rect(s, gfx_rect(r.x + radius, r.y + r.h - 1, r.w - 2 * radius, 1), c);
    gfx_fill_rect(s, gfx_rect(r.x, r.y + radius, 1, r.h - 2 * radius), c);
    gfx_fill_rect(s, gfx_rect(r.x + r.w - 1, r.y + radius, 1, r.h - 2 * radius), c);
    /* Corner row y runs from its own inset to where the row above starts
     * (the top row to where the straight edge starts), so the curve has no
     * gaps. */
    for (int y = 0; y < radius; y++) {
        int start = corner_inset(radius, y);
        int end = (y == 0 ? radius : corner_inset(radius, y - 1)) - 1;
        if (end < start) end = start;
        int len = end - start + 1;
        gfx_fill_rect(s, gfx_rect(r.x + start, r.y + y, len, 1), c);
        gfx_fill_rect(s, gfx_rect(r.x + r.w - 1 - end, r.y + y, len, 1), c);
        gfx_fill_rect(s, gfx_rect(r.x + start, r.y + r.h - 1 - y, len, 1), c);
        gfx_fill_rect(s, gfx_rect(r.x + r.w - 1 - end, r.y + r.h - 1 - y, len, 1), c);
    }
}

void gfx_draw_round_box(gfx_surface_t* s, gfx_rect_t r, int radius, int thickness, gfx_color_t line,
                        gfx_color_t fill) {
    if (radius < 0) radius = 0;
    if (fill >> 24) fill_rounded(s, r, radius, fill);
    for (int i = 0; i < thickness && r.w > 0 && r.h > 0; i++) {
        outline_rounded(s, r, radius, line);
        r = gfx_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
        if (radius > 0) radius--;
    }
}
