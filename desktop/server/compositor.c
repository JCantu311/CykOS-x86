/* cykws compositor: repaints damaged areas into the back buffer and copies
 * them to the screen. Layers, bottom to top: wallpaper, windows, pointer. */
#include "server.h"

static gfx_rect_t screen_rect(const server_t* s) { return gfx_rect(0, 0, s->width, s->height); }

void compositor_damage(server_t* s, gfx_rect_t rect) {
    gfx_rect_t clipped;
    if (gfx_rect_intersect(rect, screen_rect(s), &clipped)) region_add(&s->damage, clipped);
}

void compositor_damage_all(server_t* s) { compositor_damage(s, screen_rect(s)); }

static gfx_rect_t pointer_rect(const server_t* s, int x, int y) {
    if (!s->cursor) return gfx_rect(0, 0, 0, 0);
    return gfx_rect(x - s->cursor->hot_x, y - s->cursor->hot_y, s->cursor->image->width, s->cursor->image->height);
}

void compositor_move_pointer(server_t* s, int x, int y) {
    if (x == s->pointer_x && y == s->pointer_y) return;
    s->pointer_x = x;
    s->pointer_y = y;
    compositor_damage(s, s->cursor_rect);
    s->cursor_rect = pointer_rect(s, x, y);
    compositor_damage(s, s->cursor_rect);
}

static void paint(server_t* s, gfx_rect_t area) {
    /* Start from the topmost opaque window whose content covers the whole
     * area: nothing below it shows. */
    int first = 0, covered_whole = 0;
    for (int i = s->window_count - 1; i >= 0 && !covered_whole; i--) {
        const window_t* w = s->stack[i];
        gfx_rect_t covered;
        if (window_visible(w) && (w->flags & CYKWIN_WINDOW_OPAQUE) &&
            gfx_rect_intersect(area, window_rect(w), &covered) && covered.w == area.w && covered.h == area.h) {
            first = i;
            covered_whole = 1;
        }
    }
    gfx_set_clip(s->back, area);
    if (!covered_whole) gfx_blit(s->back, area.x, area.y, s->wallpaper, &area);
    for (int i = first; i < s->window_count; i++) {
        const window_t* w = s->stack[i];
        if (!window_visible(w) || !gfx_rect_intersect(area, window_bounds(w), 0)) continue;
        if (window_decorated(w) && !(covered_whole && i == first)) decor_paint(s, w, area);
        if (!gfx_rect_intersect(area, window_rect(w), 0)) continue;
        gfx_surface_t* content = w->buffers[w->current].surface;
        if (w->flags & CYKWIN_WINDOW_OPAQUE) gfx_blit(s->back, w->x, w->y, content, 0);
        else gfx_blend(s->back, w->x, w->y, content, 0, 255);
    }
    if (s->cursor && gfx_rect_intersect(area, s->cursor_rect, 0))
        gfx_blend(s->back, s->cursor_rect.x, s->cursor_rect.y, s->cursor->image, 0, 255);
    gfx_reset_clip(s->back);
}

void compositor_set_cursor(server_t* s, const cursor_t* cursor) {
    if (cursor == s->cursor) return;
    compositor_damage(s, s->cursor_rect);
    s->cursor = cursor;
    s->cursor_rect = pointer_rect(s, s->pointer_x, s->pointer_y);
    compositor_damage(s, s->cursor_rect);
}

void compositor_repaint(server_t* s) {
    if (region_empty(&s->damage)) return;
    s->cursor_rect = pointer_rect(s, s->pointer_x, s->pointer_y);
    for (int i = 0; i < s->damage.count; i++) paint(s, s->damage.rects[i]);
    /* Only now touch the framebuffer, one copy per rectangle. */
    for (int i = 0; i < s->damage.count; i++) {
        gfx_rect_t r = s->damage.rects[i];
        gfx_blit(s->screen, r.x, r.y, s->back, &r);
    }
    s->stats.frames++;
    s->stats.rects += s->damage.count;
    s->stats.pixels += region_area(&s->damage);
    region_clear(&s->damage);
}
