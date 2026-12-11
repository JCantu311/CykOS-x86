/* cykws windows: the stack, placement, geometry, and the window manager's
 * operations (maximise, minimise, activate, close). */
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "server.h"

gfx_rect_t window_rect(const window_t* w) { return gfx_rect(w->x, w->y, w->width, w->height); }

int window_visible(const window_t* w) { return w->mapped && !w->minimised; }

int window_decorated(const window_t* w) {
    return !(w->flags & (CYKWIN_WINDOW_UNDECORATED | CYKWIN_WINDOW_DOCK | CYKWIN_WINDOW_POPUP));
}

gfx_rect_t window_frame(const window_t* w) {
    if (!window_decorated(w)) return window_rect(w);
    return gfx_rect(w->x - DECOR_BORDER, w->y - DECOR_TITLE, w->width + 2 * DECOR_BORDER,
                    w->height + DECOR_TITLE + DECOR_BORDER);
}

gfx_rect_t window_bounds(const window_t* w) {
    gfx_rect_t f = window_frame(w);
    /* The shadow reaches DECOR_SHADOW around the frame, a third of that
     * lower (see gfx_draw_shadow). */
    if (window_decorated(w))
        f = gfx_rect(f.x - DECOR_SHADOW, f.y - DECOR_SHADOW + DECOR_SHADOW / 3, f.w + 2 * DECOR_SHADOW,
                     f.h + 2 * DECOR_SHADOW);
    return f;
}

window_t* window_find(server_t* s, client_t* c, uint32_t id) {
    for (int i = 0; i < s->window_count; i++)
        if (s->stack[i]->client == c && s->stack[i]->id == id) return s->stack[i];
    return 0;
}

window_t* window_by_serial(server_t* s, uint32_t serial) {
    for (int i = 0; i < s->window_count; i++)
        if (s->stack[i]->serial == serial) return s->stack[i];
    return 0;
}

window_t* window_at(server_t* s, int x, int y, int* part, int* edges) {
    int p = PART_NONE, e = 0;
    window_t* found = 0;
    for (int i = s->window_count - 1; i >= 0 && !found; i--) {
        window_t* w = s->stack[i];
        if (!window_visible(w)) continue;
        if (window_decorated(w)) {
            p = decor_hit(s, w, x, y, &e);
            if (p != PART_NONE) found = w;
        } else if (gfx_rect_contains(window_rect(w), x, y)) {
            p = PART_CONTENT;
            found = w;
        }
    }
    if (!found) p = PART_NONE, e = 0;
    if (part) *part = p;
    if (edges) *edges = e;
    return found;
}

void window_damage(server_t* s, window_t* w) {
    if (window_visible(w)) compositor_damage(s, window_bounds(w));
}

/* Where a window of `layer` goes when raised: above everything in its layer. */
static int top_of_layer(server_t* s, int layer) {
    int i = 0;
    while (i < s->window_count && s->stack[i]->layer <= layer) i++;
    return i;
}

static void stack_remove(server_t* s, window_t* w) {
    int i = 0;
    while (s->stack[i] != w) i++;
    memmove(&s->stack[i], &s->stack[i + 1], (size_t)(s->window_count - i - 1) * sizeof(window_t*));
    s->window_count--;
}

static void stack_insert(server_t* s, window_t* w) {
    int at = top_of_layer(s, w->layer);
    memmove(&s->stack[at + 1], &s->stack[at], (size_t)(s->window_count - at) * sizeof(window_t*));
    s->stack[at] = w;
    s->window_count++;
}

window_t* window_create(server_t* s, client_t* c, uint32_t id, const cykwin_req_create_t* req) {
    if (s->window_count == MAX_WINDOWS) return 0;
    window_t* w = (window_t*)calloc(1, sizeof(*w));
    if (!w) return 0;
    w->client = c;
    w->id = id;
    w->serial = ++s->next_serial;
    w->flags = req->flags;
    if (w->flags & CYKWIN_WINDOW_DOCK) {
        w->layer = LAYER_DOCK;
        w->flags |= CYKWIN_WINDOW_NO_FOCUS;
    } else if (w->flags & CYKWIN_WINDOW_POPUP) {
        w->layer = LAYER_POPUP;
    }
    w->current = -1;
    w->cursor = CYKWIN_CURSOR_ARROW;
    memcpy(w->title, req->title, sizeof(w->title));
    w->title[sizeof(w->title) - 1] = 0;
    if (req->x == CYKWIN_POS_AUTO || req->y == CYKWIN_POS_AUTO) {
        /* Cascade from the top left of the work area, centring a window
         * that would leave the screen. */
        gfx_rect_t wa = window_work_area(s);
        int top = window_decorated(w) ? DECOR_TITLE : 0;
        int step = s->placed++ % 10;
        w->x = wa.x + 48 + step * 32;
        w->y = wa.y + 24 + top + step * 28;
        if (w->x + (int)req->width > wa.x + wa.w) w->x = wa.x + (wa.w > (int)req->width ? (wa.w - (int)req->width) / 2 : 0);
        if (w->y + (int)req->height > wa.y + wa.h)
            w->y = wa.y + top + (wa.h - top > (int)req->height ? (wa.h - top - (int)req->height) / 2 : 0);
    } else {
        w->x = req->x;
        w->y = req->y;
    }
    stack_insert(s, w);
    if (req->x == CYKWIN_POS_AUTO || req->y == CYKWIN_POS_AUTO) window_fit_new(s, w, (int)req->width, (int)req->height);
    return w;
}

void window_free_buffer(wbuffer_t* b) {
    gfx_surface_destroy(b->surface);
    if (b->map) munmap(b->map, b->map_size);
    memset(b, 0, sizeof(*b));
}

void window_destroy(server_t* s, window_t* w) {
    window_damage(s, w);
    if (w->announced) window_announce(s, w, 1);
    stack_remove(s, w);
    if (s->drag == w) s->drag = 0;
    if (s->hover == w) s->hover = 0;
    if (s->last_title_window == w) s->last_title_window = 0;
    free(w->menu);
    input_forget_window(s, w);
    for (int b = 0; b < WINDOW_BUFFERS; b++) window_free_buffer(&w->buffers[b]);
    free(w);
}

void window_raise(server_t* s, window_t* w) {
    int i = 0;
    while (s->stack[i] != w) i++;
    stack_remove(s, w);
    stack_insert(s, w);
    if (s->stack[i] != w) window_damage(s, w);
}

void window_move(server_t* s, window_t* w, int x, int y) {
    if (x == w->x && y == w->y) return;
    window_damage(s, w);
    w->x = x;
    w->y = y;
    window_damage(s, w);
    input_update_pointer(s);
}

gfx_rect_t window_work_area(server_t* s) {
    int top = 0, bottom = s->height, left = 0, right = s->width;
    for (int i = 0; i < s->window_count; i++) {
        const window_t* d = s->stack[i];
        if (d->layer != LAYER_DOCK || !window_visible(d)) continue;
        if (d->width >= d->height) {
            if (d->y + d->height >= s->height && d->y < bottom) bottom = d->y;
            else if (d->y <= 0 && d->y + d->height > top) top = d->y + d->height;
        } else {
            if (d->x + d->width >= s->width && d->x < right) right = d->x;
            else if (d->x <= 0 && d->x + d->width > left) left = d->x + d->width;
        }
    }
    return gfx_rect(left, top, right - left, bottom - top);
}

uint32_t window_state(const server_t* s, const window_t* w) {
    uint32_t state = 0;
    if (w->maximised) state |= CYKWIN_STATE_MAXIMISED;
    if (w->minimised) state |= CYKWIN_STATE_MINIMISED;
    if (s->focus == w) state |= CYKWIN_STATE_FOCUSED;
    return state;
}

static void send_configure(server_t* s, window_t* w) {
    cykwin_ev_configure_t ev;
    ev.x = w->want_x;
    ev.y = w->want_y;
    ev.width = (uint32_t)w->want_w;
    ev.height = (uint32_t)w->want_h;
    ev.state = window_state(s, w);
    w->sent_w = w->want_w;
    w->sent_h = w->want_h;
    w->awaiting_commit = 1;
    client_send(w->client, &ev, CYKWIN_EV_CONFIGURE, sizeof(ev), w->id);
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void window_clamp_size(const window_t* w, int* width, int* height) {
    int min_w = w->min_w ? w->min_w : MIN_WINDOW_SIZE, min_h = w->min_h ? w->min_h : MIN_WINDOW_SIZE;
    int max_w = w->max_w ? w->max_w : CYKWIN_SIZE_MAX, max_h = w->max_h ? w->max_h : CYKWIN_SIZE_MAX;
    *width = clamp(*width, min_w, max_w > min_w ? max_w : min_w);
    *height = clamp(*height, min_h, max_h > min_h ? max_h : min_h);
}

void window_configure(server_t* s, window_t* w, int x, int y, int width, int height) {
    window_clamp_size(w, &width, &height);
    if (width == w->width && height == w->height) {
        w->configuring = 0;
        window_move(s, w, x, y);
        return;
    }
    w->want_x = x;
    w->want_y = y;
    w->want_w = width;
    w->want_h = height;
    w->configuring = 1;
    /* One CONFIGURE at a time: a client that is slow to redraw gets only
     * the latest size, after it has answered the one before. */
    if (!w->awaiting_commit) send_configure(s, w);
}

void window_committed(server_t* s, window_t* w, gfx_rect_t old) {
    w->awaiting_commit = 0;
    if (w->configuring && w->width == w->want_w && w->height == w->want_h) {
        w->x = w->want_x;
        w->y = w->want_y;
        w->configuring = 0;
    } else if (old.w && (old.w != w->width || old.h != w->height)) {
        /* A size the server did not ask for (or not yet): keep the edges
         * opposite those being dragged where they were. */
        if (w->moving_edges & EDGE_LEFT) w->x = old.x + old.w - w->width;
        if (w->moving_edges & EDGE_TOP) w->y = old.y + old.h - w->height;
    }
    if (w->configuring && (w->want_w != w->sent_w || w->want_h != w->sent_h)) send_configure(s, w);
}

/* A new, automatically placed window larger than the work area (with its
 * frame) is asked to shrink to fit, as for maximising; until it commits a
 * buffer of that size it keeps the size it asked for. */
void window_fit_new(server_t* s, window_t* w, int width, int height) {
    if (w->layer != LAYER_NORMAL || (w->flags & CYKWIN_WINDOW_FIXED_SIZE)) return;
    gfx_rect_t wa = window_work_area(s);
    if (window_decorated(w))
        wa = gfx_rect(wa.x + DECOR_BORDER, wa.y + DECOR_TITLE, wa.w - 2 * DECOR_BORDER, wa.h - DECOR_TITLE - DECOR_BORDER);
    if (wa.w <= 0 || wa.h <= 0 || (width <= wa.w && height <= wa.h)) return;
    int fw = width < wa.w ? width : wa.w, fh = height < wa.h ? height : wa.h;
    int x = width <= wa.w ? w->x : wa.x, y = height <= wa.h ? w->y : wa.y;
    window_configure(s, w, x, y, fw, fh);
}

void window_set_maximised(server_t* s, window_t* w, int on) {
    on = on ? 1 : 0;
    if (on == w->maximised || (on && (w->flags & CYKWIN_WINDOW_FIXED_SIZE)) || w->layer != LAYER_NORMAL) return;
    window_damage(s, w);
    if (on) {
        w->restore = window_configuring_rect(w);
        w->maximised = 1;
        gfx_rect_t wa = window_work_area(s);
        if (window_decorated(w))
            wa = gfx_rect(wa.x + DECOR_BORDER, wa.y + DECOR_TITLE, wa.w - 2 * DECOR_BORDER,
                          wa.h - DECOR_TITLE - DECOR_BORDER);
        w->moving_edges = 0;
        window_configure(s, w, wa.x, wa.y, wa.w, wa.h);
    } else {
        w->maximised = 0;
        window_configure(s, w, w->restore.x, w->restore.y, w->restore.w, w->restore.h);
    }
    window_damage(s, w);
    window_announce(s, w, 0);
}

gfx_rect_t window_configuring_rect(const window_t* w) {
    if (w->configuring) return gfx_rect(w->want_x, w->want_y, w->want_w, w->want_h);
    return window_rect(w);
}

/* The topmost visible window that takes the keyboard, other than `not`. */
static window_t* next_focus(server_t* s, window_t* not) {
    for (int i = s->window_count - 1; i >= 0; i--) {
        window_t* o = s->stack[i];
        if (o != not && window_visible(o) && o->layer == LAYER_NORMAL && !(o->flags & CYKWIN_WINDOW_NO_FOCUS))
            return o;
    }
    return 0;
}

void window_set_minimised(server_t* s, window_t* w, int on) {
    on = on ? 1 : 0;
    if (on == w->minimised || w->layer != LAYER_NORMAL) return;
    if (on) {
        window_damage(s, w);
        w->minimised = 1;
        if (s->drag == w) s->drag = 0;
        if (s->grab == w) s->grab = 0;
        if (s->focus == w) input_focus(s, next_focus(s, w));
        input_update_pointer(s);
        input_update_cursor(s);
    } else {
        w->minimised = 0;
        window_damage(s, w);
        input_update_pointer(s);
    }
    window_announce(s, w, 0);
}

void window_activate(server_t* s, window_t* w) {
    window_set_minimised(s, w, 0);
    window_raise(s, w);
    input_focus(s, w);
    input_update_pointer(s);
    input_update_cursor(s);
}

void window_request_close(window_t* w) {
    cykwin_header_t ev;
    client_send(w->client, &ev, CYKWIN_EV_CLOSE, sizeof(ev), w->id);
}

void window_close_popups(server_t* s, window_t* keep) {
    for (int i = 0; i < s->window_count; i++) {
        window_t* p = s->stack[i];
        if (p != keep && p->layer == LAYER_POPUP && window_visible(p)) window_request_close(p);
    }
}

static void announce_to(server_t* s, client_t* c, window_t* w, int removed) {
    cykwin_ev_window_info_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.serial = w->serial;
    ev.state = window_state(s, w);
    ev.removed = removed ? 1 : 0;
    memcpy(ev.title, w->title, sizeof(ev.title));
    ev.menu_version = w->menu ? w->menu_version : 0;
    client_send(c, &ev, CYKWIN_EV_WINDOW_INFO, sizeof(ev), 0);
}

void window_announce(server_t* s, window_t* w, int removed) {
    /* Taskbars list the normal windows that have appeared. */
    if (!removed && (w->layer != LAYER_NORMAL || !w->mapped)) return;
    if (removed && !w->announced) return;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (s->clients[i] && s->clients[i]->subscribed) announce_to(s, s->clients[i], w, removed);
    w->announced = !removed;
}

void window_announce_all(server_t* s, client_t* c) {
    for (int i = 0; i < s->window_count; i++) {
        window_t* w = s->stack[i];
        if (w->layer == LAYER_NORMAL && w->mapped) {
            announce_to(s, c, w, 0);
            w->announced = 1;
        }
    }
}
