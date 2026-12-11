/* cykws window decorations in the CykDE theme (see desktop/README.md,
 * "Design"): a frame with rounded top corners and a soft shadow, and a
 * title bar with the logo's band as a small badge, the title, and
 * minimise, maximise and close buttons on the right. The focused window's
 * frame is darker and its badge and title are in full colour; other windows
 * are drawn quieter. The button under the pointer lights up, the close
 * button in red. Also finds which part of a frame a point is on. */
#include <string.h>

#include "server.h"

#define TITLE_TOP (DECOR_BORDER)                     /* the title bar's first row */
#define TITLE_H (DECOR_TITLE - DECOR_BORDER - 1)     /* its rows, above the dividing line */
#define BUTTON_W 34                                  /* each button's slot */
#define BUTTON_MARGIN 4                              /* right of the last slot */
#define PILL_W 28                                    /* the lit shape inside a slot */
#define PILL_H 22
#define ICON 10
#define BADGE_X 12                                   /* the band badge, from the left */
#define BADGE_W 4
#define BADGE_H 14
#define TEXT_X (BADGE_X + BADGE_W + 9)
#define CORNER_GRAB 16    /* an edge this close to a corner resizes both ways */

static gfx_rect_t title_rect(const window_t* w) {
    gfx_rect_t f = window_frame(w);
    return gfx_rect(f.x + DECOR_BORDER, f.y + TITLE_TOP, f.w - 2 * DECOR_BORDER, TITLE_H);
}

/* A button's slot; empty if the window does not have that button. From the
 * right: close, maximise (not on fixed-size windows), minimise. */
static gfx_rect_t box_rect(const window_t* w, int part) {
    gfx_rect_t t = title_rect(w);
    int fixed = (w->flags & CYKWIN_WINDOW_FIXED_SIZE) != 0;
    int right = t.x + t.w - BUTTON_MARGIN;
    int slot;
    switch (part) {
    case PART_CLOSE: slot = 0; break;
    case PART_MAXIMISE:
        if (fixed) return gfx_rect(0, 0, 0, 0);
        slot = 1;
        break;
    case PART_MINIMISE: slot = fixed ? 1 : 2; break;
    default: return gfx_rect(0, 0, 0, 0);
    }
    return gfx_rect(right - (slot + 1) * BUTTON_W, t.y, BUTTON_W, t.h);
}

int decor_hit(const server_t* s, const window_t* w, int x, int y, int* edges) {
    (void)s;
    gfx_rect_t f = window_frame(w);
    *edges = 0;
    int resizable = !(w->flags & CYKWIN_WINDOW_FIXED_SIZE) && !w->maximised;
    if (resizable) {
        gfx_rect_t outer = gfx_rect(f.x - DECOR_GRIP, f.y - DECOR_GRIP, f.w + 2 * DECOR_GRIP, f.h + 2 * DECOR_GRIP);
        if (!gfx_rect_contains(outer, x, y)) return PART_NONE;
        int e = 0;
        if (x < f.x + DECOR_BORDER) e |= EDGE_LEFT;
        else if (x >= f.x + f.w - DECOR_BORDER) e |= EDGE_RIGHT;
        if (y < f.y + TITLE_TOP) e |= EDGE_TOP;
        else if (y >= f.y + f.h - DECOR_BORDER) e |= EDGE_BOTTOM;
        if (e & (EDGE_LEFT | EDGE_RIGHT)) {
            if (y < f.y + CORNER_GRAB) e |= EDGE_TOP;
            else if (y >= f.y + f.h - CORNER_GRAB) e |= EDGE_BOTTOM;
        } else if (e & (EDGE_TOP | EDGE_BOTTOM)) {
            if (x < f.x + CORNER_GRAB) e |= EDGE_LEFT;
            else if (x >= f.x + f.w - CORNER_GRAB) e |= EDGE_RIGHT;
        }
        if (e) {
            *edges = e;
            return PART_RESIZE;
        }
    }
    if (!gfx_rect_contains(f, x, y)) return PART_NONE;
    if (gfx_rect_contains(window_rect(w), x, y)) return PART_CONTENT;
    static const int parts[] = { PART_CLOSE, PART_MAXIMISE, PART_MINIMISE };
    for (int i = 0; i < 3; i++)
        if (gfx_rect_contains(box_rect(w, parts[i]), x, y)) return parts[i];
    return PART_TITLE;
}

static void paint_box(server_t* s, const window_t* w, int part, int focused) {
    gfx_rect_t r = box_rect(w, part);
    if (gfx_rect_empty(r)) return;
    gfx_surface_t* b = s->back;
    int hover = s->hover == w && s->hover_part == part;
    int pressed = hover && s->drag == w && s->drag_part == part;
    gfx_rect_t pill = gfx_rect(r.x + (r.w - PILL_W) / 2, r.y + (r.h - PILL_H) / 2, PILL_W, PILL_H);
    gfx_color_t ink = focused ? GFX_THEME_INK : GFX_THEME_TEXT_DIM;
    if (hover && part == PART_CLOSE) {
        gfx_fill_rounded_rect(b, pill, 6, pressed ? GFX_RGB(176, 30, 38) : GFX_THEME_CLOSE);
        ink = GFX_WHITE;
    } else if (hover) {
        gfx_fill_rounded_rect(b, pill, 6, pressed ? GFX_THEME_PRESSED : GFX_THEME_HOVER);
        ink = GFX_THEME_INK;
    }
    int icon = part == PART_CLOSE ? GFX_ICON_CLOSE
             : part == PART_MINIMISE ? GFX_ICON_MINIMISE
             : w->maximised ? GFX_ICON_RESTORE : GFX_ICON_MAXIMISE;
    gfx_draw_icon(b, gfx_rect(pill.x + (PILL_W - ICON - 1) / 2, pill.y + (PILL_H - ICON - 1) / 2, ICON + 1, ICON + 1),
                  icon, ink);
}

void decor_paint(server_t* s, const window_t* w, gfx_rect_t area) {
    gfx_surface_t* b = s->back;
    gfx_rect_t f = window_frame(w);
    int focused = s->focus == w;
    int radius = w->maximised ? 0 : GFX_THEME_RADIUS;

    /* The shadow, then the frame: rounded at the top, square at the bottom
     * where the content meets it. */
    if (!w->maximised) gfx_draw_shadow(b, f, radius, focused ? DECOR_SHADOW : DECOR_SHADOW * 2 / 3);
    gfx_color_t edge = focused ? GFX_THEME_BORDER_STRONG : GFX_THEME_BORDER;
    gfx_fill_rounded_rect(b, gfx_rect(f.x, f.y, f.w, 2 * radius + 2), radius, edge);
    gfx_fill_rect(b, gfx_rect(f.x, f.y + radius + 1, f.w, f.h - radius - 1), edge);

    gfx_rect_t t = title_rect(w);
    gfx_color_t bg = focused ? GFX_THEME_TITLE : GFX_THEME_TITLE_INACTIVE;
    gfx_fill_rounded_rect(b, gfx_rect(t.x, t.y, t.w, 2 * radius), radius > 0 ? radius - 1 : 0, bg);
    gfx_fill_rect(b, gfx_rect(t.x, t.y + radius, t.w, t.h - radius), bg);
    gfx_rect_t body = window_rect(w);
    gfx_fill_rect(b, gfx_rect(t.x, body.y - 1, t.w, 1), GFX_THEME_BORDER);

    gfx_rect_t title_area;
    if (!gfx_rect_intersect(area, t, &title_area)) return;

    /* The badge: the logo's band, faded on windows without the focus. */
    gfx_rect_t badge = gfx_rect(t.x + BADGE_X, t.y + (t.h - BADGE_H) / 2, BADGE_W, BADGE_H);
    gfx_draw_cykos_band(b, badge, 0);
    if (!focused) gfx_fill_rect(b, badge, GFX_RGBA(233, 236, 241, 150));

    paint_box(s, w, PART_CLOSE, focused);
    paint_box(s, w, PART_MAXIMISE, focused);
    paint_box(s, w, PART_MINIMISE, focused);

    /* The title, bold, after the badge; cut off before the buttons. */
    if (!w->title[0]) return;
    const gfx_font_t* font = s->title_font;
    int left = t.x + TEXT_X;
    int right = box_rect(w, PART_MINIMISE).x - 6;
    gfx_rect_t clip;
    if (right <= left || !gfx_rect_intersect(area, gfx_rect(left, t.y, right - left, t.h), &clip)) return;
    gfx_set_clip(b, clip);
    int y = t.y + (t.h - gfx_font_height(font)) / 2;
    gfx_draw_text_ex(b, font, left, y, w->title, -1, focused ? GFX_THEME_INK : GFX_THEME_TEXT_DIM, GFX_TEXT_BOLD);
    /* A long title fades out before the buttons. */
    int text_w = gfx_utf8_length(w->title, -1) * gfx_font_width(font) + 1;
    if (left + text_w > right) {
        for (int i = 0; i < 16; i++) {
            gfx_color_t c = (bg & 0x00FFFFFFu) | ((uint32_t)(i * 16) << 24);
            gfx_fill_rect(b, gfx_rect(right - 16 + i, t.y, 1, t.h), c);
        }
    }
    gfx_set_clip(b, area);
}
