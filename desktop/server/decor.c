/* cykws window decorations: the shadow, the title bar with its buttons and
 * the one-pixel frame, and finding which of them a point is on. */
#include <string.h>

#include "server.h"

#define BUTTON_RADIUS 7
#define BUTTON_HIT 9      /* clicks this close to a button's centre hit it */
#define CORNER_GRAB 16    /* an edge this close to a corner resizes both ways */

/* Centre x of a title button, or 0 if the window does not have it. */
static int button_x(const window_t* w, int part) {
    gfx_rect_t f = window_frame(w);
    int fixed = (w->flags & CYKWIN_WINDOW_FIXED_SIZE) != 0;
    switch (part) {
    case PART_CLOSE: return f.x + f.w - 18;
    case PART_MAXIMISE: return fixed ? 0 : f.x + f.w - 40;
    case PART_MINIMISE: return f.x + f.w - (fixed ? 40 : 62);
    }
    return 0;
}

static int title_mid_y(const window_t* w) { return window_frame(w).y + DECOR_TITLE / 2; }

int decor_hit(const window_t* w, int x, int y, int* edges) {
    gfx_rect_t f = window_frame(w);
    *edges = 0;
    int resizable = !(w->flags & CYKWIN_WINDOW_FIXED_SIZE) && !w->maximised;
    if (resizable) {
        gfx_rect_t outer = gfx_rect(f.x - DECOR_GRIP, f.y - DECOR_GRIP, f.w + 2 * DECOR_GRIP, f.h + 2 * DECOR_GRIP);
        if (!gfx_rect_contains(outer, x, y)) return PART_NONE;
        int e = 0;
        if (x < f.x + 2) e |= EDGE_LEFT;
        else if (x >= f.x + f.w - 2) e |= EDGE_RIGHT;
        if (y < f.y + 2) e |= EDGE_TOP;
        else if (y >= f.y + f.h - 2) e |= EDGE_BOTTOM;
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
    if (y < w->y) {
        static const int parts[] = { PART_CLOSE, PART_MAXIMISE, PART_MINIMISE };
        int cy = title_mid_y(w);
        for (int i = 0; i < 3; i++) {
            int cx = button_x(w, parts[i]);
            int dx = x - cx, dy = y - cy;
            if (cx && dx * dx + dy * dy <= BUTTON_HIT * BUTTON_HIT) return parts[i];
        }
    }
    return PART_TITLE;
}

/* How far row `row` of a rounded corner of radius r is inset. */
static int corner_inset(int row, int r) {
    if (row >= r) return 0;
    int dy2 = (2 * (r - row) - 1) * (2 * (r - row) - 1); /* (2 * (r - row - 0.5))^2 */
    int i = 0;
    while (i < r) {
        int dx = 2 * (r - i) - 1;
        if (dx * dx + dy2 <= 4 * r * r) break;
        i++;
    }
    return i;
}

static void paint_button(server_t* s, const window_t* w, int part, gfx_color_t base, int focused) {
    int cx = button_x(w, part);
    if (!cx) return;
    int cy = title_mid_y(w);
    int hovered = s->hover == w && s->hover_part == part;
    int pressed = hovered && s->drag == w && s->drag_part == part;
    gfx_color_t c = focused || hovered ? base : GFX_RGB(178, 180, 186);
    if (pressed) c = gfx_color_mix(c, GFX_RGB(0, 0, 0), 60);
    gfx_fill_circle(s->back, cx, cy, BUTTON_RADIUS, c);
    gfx_draw_circle(s->back, cx, cy, BUTTON_RADIUS, 1, gfx_color_mix(c, GFX_RGB(0, 0, 0), 50));
    if (!hovered) return;
    gfx_color_t ink = GFX_RGBA(0, 0, 0, 170);
    switch (part) {
    case PART_CLOSE:
        gfx_draw_line_aa(s->back, cx - 3, cy - 3, cx + 3, cy + 3, ink);
        gfx_draw_line_aa(s->back, cx + 3, cy - 3, cx - 3, cy + 3, ink);
        break;
    case PART_MAXIMISE:
        if (w->maximised) {
            gfx_draw_rect(s->back, gfx_rect(cx - 3, cy - 1, 5, 5), 1, ink);
            gfx_fill_rect(s->back, gfx_rect(cx - 1, cy - 3, 5, 1), ink);
            gfx_fill_rect(s->back, gfx_rect(cx + 3, cy - 2, 1, 4), ink);
        } else {
            gfx_draw_rect(s->back, gfx_rect(cx - 3, cy - 3, 7, 7), 1, ink);
        }
        break;
    case PART_MINIMISE: gfx_fill_rect(s->back, gfx_rect(cx - 3, cy, 7, 2), ink); break;
    }
}

void decor_paint(server_t* s, const window_t* w, gfx_rect_t area) {
    gfx_surface_t* b = s->back;
    gfx_rect_t f = window_frame(w);
    int focused = s->focus == w;

    /* The shadow: stacked translucent rounded rectangles, darkest near the
     * frame. Nothing to do where the frame covers the area. */
    gfx_rect_t inside;
    if (!gfx_rect_intersect(area, f, &inside) || inside.w != area.w || inside.h != area.h) {
        int alpha = focused ? 9 : 6;
        for (int k = DECOR_SHADOW; k > 0; k -= 2)
            gfx_fill_rounded_rect(b, gfx_rect(f.x - k, f.y - k + 4, f.w + 2 * k, f.h + 2 * k), DECOR_RADIUS + k,
                                  GFX_RGBA(0, 0, 0, alpha));
    }

    gfx_rect_t title = gfx_rect(f.x, f.y, f.w, DECOR_TITLE);
    gfx_rect_t title_area;
    if (gfx_rect_intersect(area, title, &title_area)) {
        gfx_set_clip(b, title_area); /* the rounded fill reaches below the bar */
        gfx_color_t edge = focused ? GFX_RGB(38, 66, 120) : GFX_RGB(132, 134, 140);
        gfx_color_t top = focused ? GFX_RGB(86, 132, 214) : GFX_RGB(226, 227, 230);
        gfx_color_t bottom = focused ? GFX_RGB(52, 94, 172) : GFX_RGB(200, 201, 206);
        gfx_fill_rounded_rect(b, gfx_rect(f.x, f.y, f.w, DECOR_TITLE + DECOR_RADIUS), DECOR_RADIUS, edge);
        gfx_set_clip(b, area);
        for (int row = 1; row < DECOR_TITLE; row++) {
            int inset = corner_inset(row, DECOR_RADIUS - 1);
            if (row < DECOR_RADIUS) inset += 1;
            else inset = 1;
            gfx_color_t c = gfx_color_mix(top, bottom, (row - 1) * 255 / (DECOR_TITLE - 2));
            gfx_fill_rect(b, gfx_rect(f.x + inset, f.y + row, f.w - 2 * inset, 1), c);
        }
        /* A highlight along the top. */
        gfx_fill_rect(b, gfx_rect(f.x + DECOR_RADIUS, f.y + 1, f.w - 2 * DECOR_RADIUS, 1),
                      GFX_RGBA(255, 255, 255, focused ? 70 : 140));

        paint_button(s, w, PART_CLOSE, GFX_RGB(236, 86, 74), focused);
        paint_button(s, w, PART_MAXIMISE, GFX_RGB(84, 196, 92), focused);
        paint_button(s, w, PART_MINIMISE, GFX_RGB(240, 188, 58), focused);

        /* The title, left-aligned, cut off before the buttons. */
        int left = f.x + 12;
        int right = button_x(w, PART_MINIMISE) - BUTTON_RADIUS - 8;
        gfx_rect_t text_area;
        if (w->title[0] && right > left && gfx_rect_intersect(area, gfx_rect(left, f.y, right - left, DECOR_TITLE), &text_area)) {
            const gfx_font_t* font = s->title_font;
            int y = f.y + (DECOR_TITLE - gfx_font_height(font)) / 2;
            gfx_set_clip(b, text_area);
            if (focused) gfx_draw_text_ex(b, font, left + 1, y + 1, w->title, -1, GFX_RGBA(0, 0, 0, 90), 0);
            gfx_draw_text_ex(b, font, left, y, w->title, -1, focused ? GFX_RGB(255, 255, 255) : GFX_RGB(70, 72, 78),
                             focused ? GFX_TEXT_BOLD : 0);
            gfx_set_clip(b, area);
        }
    }

    /* The frame's sides and bottom; the content covers the rest. */
    gfx_color_t line = focused ? GFX_RGB(38, 66, 120) : GFX_RGB(132, 134, 140);
    int body = f.y + DECOR_TITLE;
    gfx_fill_rect(b, gfx_rect(f.x, body, DECOR_BORDER, f.y + f.h - body), line);
    gfx_fill_rect(b, gfx_rect(f.x + f.w - DECOR_BORDER, body, DECOR_BORDER, f.y + f.h - body), line);
    gfx_fill_rect(b, gfx_rect(f.x, f.y + f.h - DECOR_BORDER, f.w, DECOR_BORDER), line);
}
