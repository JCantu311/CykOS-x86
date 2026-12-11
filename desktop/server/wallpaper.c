/* cykws wallpaper: "cykde", the CykDE default (a navy-to-blue gradient
 * with the logo's band colours sweeping across it and the logo in colour
 * in a corner); an 8 x 8 desktop pattern in CykOS-65's one-bit style
 * ("pattern:gray", or "pattern:" and sixteen hex digits, black on white);
 * the same with the one-bit logo in a corner ("logo:gray", "logo:" and
 * hex); a solid colour ("#RRGGBB"); or an image scaled to cover the screen.
 * Anything else, or an image that cannot be read, gives "cykde". */
#include <stdlib.h>
#include <string.h>

#include "server.h"

#define PATTERN_PREFIX "pattern:"
#define LOGO_PREFIX "logo:"
#define LOGO_MARGIN 16
#define CYKDE_NAME "cykde"

/* Parses "#RRGGBB"; returns 0 if `path` is not one. */
static int parse_colour(const char* path, gfx_color_t* out) {
    if (!path || path[0] != '#' || strlen(path) != 7) return 0;
    char* end;
    unsigned long v = strtoul(path + 1, &end, 16);
    if (*end) return 0;
    *out = GFX_RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return 1;
}

/* Parses "pattern:..."; returns 0 if `path` is not one. */
static int parse_pattern(const char* path, gfx_pattern_t* out) {
    size_t n = strlen(PATTERN_PREFIX);
    return path && !strncmp(path, PATTERN_PREFIX, n) && gfx_pattern_parse(path + n, out);
}

/* Parses "logo:..."; returns 0 if `path` is not one. */
static int parse_logo(const char* path, gfx_pattern_t* out) {
    size_t n = strlen(LOGO_PREFIX);
    return path && !strncmp(path, LOGO_PREFIX, n) && gfx_pattern_parse(path + n, out);
}

int wallpaper_is_colour(const char* path) {
    gfx_color_t c;
    gfx_pattern_t p;
    return parse_colour(path, &c) || parse_pattern(path, &p) || parse_logo(path, &p) ||
           (path && !strcmp(path, CYKDE_NAME));
}

/* The CykDE wallpaper. */
static void draw_cykde(gfx_surface_t* wp, int width, int height) {
    gfx_fill_gradient(wp, gfx_rect(0, 0, width, height), GFX_RGB(20, 29, 52), GFX_RGB(41, 72, 124),
                      GFX_GRADIENT_VERTICAL);
    /* The band: three soft diagonal strokes from the bottom left. */
    static const gfx_color_t band[3] = { GFX_CYK_YELLOW, GFX_CYK_RED, GFX_CYK_BLUE };
    float w = (float)(height / 7);
    for (int i = 0; i < 3; i++) {
        float off = (i - 1) * w * 1.05f;
        gfx_color_t c = (band[i] & 0x00FFFFFFu) | (38u << 24);
        gfx_stroke_line(wp, -w + off, height * 0.95f + off * 0.2f, width * 0.62f + off, -w + off * 0.2f, w, c);
    }
    /* The logo, in colour on a white card in the bottom right corner. */
    int scale = width / 5 / GFX_CYKOS_LOGO_W;
    if (scale < 1) scale = 1;
    int cw = GFX_CYKOS_LOGO_W * scale + 2 * LOGO_MARGIN * scale, ch = GFX_CYKOS_LOGO_H * scale + 2 * LOGO_MARGIN * scale;
    int x = width - cw - 3 * LOGO_MARGIN, y = height - ch - 3 * LOGO_MARGIN;
    gfx_rect_t card = gfx_rect(x, y, cw, ch);
    gfx_draw_shadow(wp, card, 14, 24);
    gfx_fill_rounded_rect(wp, card, 14, GFX_RGBA(255, 255, 255, 240));
    gfx_draw_cykos_logo_colour(wp, x + LOGO_MARGIN * scale, y + LOGO_MARGIN * scale, scale, GFX_THEME_INK);
}

/* The logo on a white box with a shadow, in the bottom right corner (where
 * windows seldom cover it), as large as fits in a third of the width. */
static void draw_logo(gfx_surface_t* wp, int width, int height) {
    int scale = width / 3 / GFX_CYKOS_LOGO_W;
    if (scale < 1) scale = 1;
    int w = GFX_CYKOS_LOGO_W * scale + 2 * LOGO_MARGIN, h = GFX_CYKOS_LOGO_H * scale + 2 * LOGO_MARGIN;
    int x = width - w - LOGO_MARGIN * 2, y = height - h - LOGO_MARGIN * 2;
    gfx_draw_round_box(wp, gfx_rect(x + 2, y + 2, w, h), 8, 1, GFX_BLACK, GFX_BLACK);
    gfx_draw_round_box(wp, gfx_rect(x, y, w, h), 8, 1, GFX_BLACK, GFX_WHITE);
    gfx_draw_cykos_logo(wp, x + LOGO_MARGIN, y + LOGO_MARGIN, scale, GFX_BLACK);
}

gfx_surface_t* wallpaper_create(const char* path, int width, int height) {
    gfx_surface_t* wp = gfx_surface_create(width, height);
    if (!wp) return 0;
    wp->flags |= GFX_SURFACE_OPAQUE;
    gfx_color_t colour;
    gfx_pattern_t pattern = GFX_PATTERN_GRAY;
    if (!path || !*path || !strcmp(path, CYKDE_NAME)) {
        draw_cykde(wp, width, height);
        return wp;
    }
    if (parse_colour(path, &colour)) {
        gfx_clear(wp, colour);
        return wp;
    }
    if (parse_logo(path, &pattern)) {
        gfx_fill_pattern(wp, gfx_rect(0, 0, width, height), pattern, GFX_BLACK, GFX_WHITE);
        draw_logo(wp, width, height);
        return wp;
    }
    if (parse_pattern(path, &pattern)) {
        gfx_fill_pattern(wp, gfx_rect(0, 0, width, height), pattern, GFX_BLACK, GFX_WHITE);
        return wp;
    }
    gfx_surface_t* image = gfx_image_load(path);
    if (!image) {
        draw_cykde(wp, width, height);
        return wp;
    }
    /* Crop the image to the screen's shape, centred, then scale it. */
    gfx_rect_t area = gfx_rect(0, 0, image->width, image->height);
    if ((long long)image->width * height > (long long)width * image->height) {
        area.w = (int)((long long)image->height * width / height);
        area.x = (image->width - area.w) / 2;
    } else {
        area.h = (int)((long long)image->width * height / width);
        area.y = (image->height - area.h) / 2;
    }
    gfx_clear(wp, GFX_BLACK);
    gfx_blit_scaled(wp, gfx_rect(0, 0, width, height), image, &area, GFX_SCALE_SMOOTH | GFX_SCALE_BLEND);
    gfx_surface_destroy(image);
    return wp;
}
