/* cykws input: routes the pointer to the window content under it (or the
 * one holding it while a button is down) and the keyboard to the focused
 * window, and does the window manager's part: pressing a window focuses and
 * raises it, title bars move windows, edges resize them, the title buttons
 * close, maximise and minimise; Alt+Tab switches windows, Alt+F4 closes,
 * and the Super key on its own or Ctrl+Esc asks the taskbar for its menu. */
#include <string.h>

#include "server.h"

#define BUTTONS_HELD (CYK_MOD_BUTTON_LEFT | CYK_MOD_BUTTON_RIGHT | CYK_MOD_BUTTON_MIDDLE)
#define DOUBLE_CLICK_MS 400
#define DRAG_THRESHOLD 4

static void send_pointer(server_t* s, window_t* w, uint32_t kind, uint32_t button, int value) {
    if (!w) return;
    cykwin_ev_pointer_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    ev.x = s->pointer_x - w->x;
    ev.y = s->pointer_y - w->y;
    ev.button = button;
    ev.value = value;
    ev.modifiers = s->modifiers;
    client_send(w->client, &ev, CYKWIN_EV_POINTER, sizeof(ev), w->id);
}

void input_flush(server_t* s) {
    if (s->motion_pending && s->pointer_window) send_pointer(s, s->pointer_window, CYKWIN_POINTER_MOTION, 0, 0);
    s->motion_pending = 0;
}

static void damage_title(server_t* s, window_t* w) {
    if (!w || !window_visible(w) || !window_decorated(w)) return;
    gfx_rect_t f = window_frame(w);
    compositor_damage(s, gfx_rect(f.x, f.y, f.w, DECOR_TITLE));
}

static int resize_cursor(int edges) {
    int h = edges & (EDGE_LEFT | EDGE_RIGHT), v = edges & (EDGE_TOP | EDGE_BOTTOM);
    if (h && v) return (edges == (EDGE_LEFT | EDGE_TOP) || edges == (EDGE_RIGHT | EDGE_BOTTOM)) ? CYKWIN_CURSOR_RESIZE_NWSE
                                                                                                : CYKWIN_CURSOR_RESIZE_NESW;
    return h ? CYKWIN_CURSOR_RESIZE_H : CYKWIN_CURSOR_RESIZE_V;
}

void input_update_cursor(server_t* s) {
    int shape = CYKWIN_CURSOR_ARROW;
    if (s->drag && s->drag_part == PART_RESIZE) {
        shape = resize_cursor(s->drag_edges);
    } else if (s->grab) {
        shape = s->grab->cursor;
    } else if (!s->drag) {
        int part, edges;
        window_t* w = window_at(s, s->pointer_x, s->pointer_y, &part, &edges);
        if (part == PART_RESIZE) shape = resize_cursor(edges);
        else if (part == PART_CONTENT) shape = w->cursor;
    }
    compositor_set_cursor(s, cursor_get(shape));
}

void input_update_pointer(server_t* s) {
    int part = PART_NONE, edges;
    window_t* under = window_at(s, s->pointer_x, s->pointer_y, &part, &edges);
    /* The title button under the pointer lights up. */
    window_t* hover = (part == PART_CLOSE || part == PART_MAXIMISE || part == PART_MINIMISE) ? under : 0;
    int hover_part = hover ? part : PART_NONE;
    if (hover != s->hover || hover_part != s->hover_part) {
        damage_title(s, s->hover);
        s->hover = hover;
        s->hover_part = hover_part;
        damage_title(s, hover);
    }
    window_t* target = s->grab ? s->grab : (!s->drag && part == PART_CONTENT) ? under : 0;
    if (target != s->pointer_window) {
        input_flush(s);
        send_pointer(s, s->pointer_window, CYKWIN_POINTER_LEAVE, 0, 0);
        s->pointer_window = target;
        send_pointer(s, target, CYKWIN_POINTER_ENTER, 0, 0);
    }
    input_update_cursor(s);
}

void input_focus(server_t* s, window_t* w) {
    if (w && (w->flags & CYKWIN_WINDOW_NO_FOCUS)) return;
    if (w == s->focus) return;
    cykwin_ev_focus_t ev;
    window_t* old = s->focus;
    s->focus = w;
    if (old) {
        ev.focused = 0;
        client_send(old->client, &ev, CYKWIN_EV_FOCUS, sizeof(ev), old->id);
        window_damage(s, old);
        window_announce(s, old, 0);
    }
    if (w) {
        ev.focused = 1;
        client_send(w->client, &ev, CYKWIN_EV_FOCUS, sizeof(ev), w->id);
        window_damage(s, w);
        window_announce(s, w, 0);
    }
}

void input_forget_window(server_t* s, window_t* w) {
    if (s->grab == w) s->grab = 0;
    if (s->pointer_window == w) {
        s->pointer_window = 0;
        s->motion_pending = 0;
    }
    if (s->focus == w) {
        s->focus = 0;
        /* The keyboard goes to the topmost window that can take it. */
        for (int i = s->window_count - 1; i >= 0; i--) {
            window_t* o = s->stack[i];
            if (o != w && window_visible(o) && o->layer == LAYER_NORMAL && !(o->flags & CYKWIN_WINDOW_NO_FOCUS)) {
                input_focus(s, o);
                break;
            }
        }
    }
    input_update_pointer(s);
}

int input_is_quit(const cyk_input_event_t* ev) {
    return ev->type == CYK_EV_KEY && ev->value == 1 && ev->code == CYK_KEY_Q && (ev->modifiers & CYK_MOD_CTRL) &&
           (ev->modifiers & (CYK_MOD_ALT | CYK_MOD_ALTGR));
}

/* ---- Moving and resizing ------------------------------------------------ */

/* Moves a window, also where it goes when an outstanding CONFIGURE is
 * answered. */
static void place(server_t* s, window_t* w, int x, int y) {
    if (w->configuring) {
        w->want_x = x;
        w->want_y = y;
    }
    window_move(s, w, x, y);
}

static void drag_motion(server_t* s) {
    window_t* w = s->drag;
    int dx = s->pointer_x - s->drag_x0, dy = s->pointer_y - s->drag_y0;
    if (s->drag_part == PART_TITLE) {
        if (w->maximised) {
            if (dx * dx + dy * dy < DRAG_THRESHOLD * DRAG_THRESHOLD) return;
            /* Dragging a maximised window restores its size under the
             * pointer, keeping the pointer at the same place along the title. */
            int along = w->width > 0 ? s->drag_dx * 1000 / w->width : 0;
            gfx_rect_t r = w->restore;
            w->maximised = 0;
            s->drag_dx = r.w * along / 1000;
            window_configure(s, w, s->pointer_x - s->drag_dx, s->pointer_y - s->drag_dy, r.w, r.h);
            window_damage(s, w);
            window_announce(s, w, 0);
        }
        gfx_rect_t wa = window_work_area(s);
        int x = s->pointer_x - s->drag_dx, y = s->pointer_y - s->drag_dy;
        /* Keep the title bar where it can be grabbed again. */
        if (y < wa.y + DECOR_TITLE) y = wa.y + DECOR_TITLE;
        if (y > wa.y + wa.h - 4) y = wa.y + wa.h - 4;
        place(s, w, x, y);
    } else if (s->drag_part == PART_RESIZE) {
        gfx_rect_t g = s->drag_start;
        int e = s->drag_edges;
        int nw = g.w + ((e & EDGE_LEFT) ? -dx : (e & EDGE_RIGHT) ? dx : 0);
        int nh = g.h + ((e & EDGE_TOP) ? -dy : (e & EDGE_BOTTOM) ? dy : 0);
        window_clamp_size(w, &nw, &nh);
        int nx = (e & EDGE_LEFT) ? g.x + g.w - nw : g.x;
        int ny = (e & EDGE_TOP) ? g.y + g.h - nh : g.y;
        w->moving_edges = e;
        window_configure(s, w, nx, ny, nw, nh);
    }
}

static void drag_end(server_t* s) {
    window_t* w = s->drag;
    s->drag = 0;
    if (!w) return;
    int part = s->drag_part;
    if (part == PART_CLOSE || part == PART_MAXIMISE || part == PART_MINIMISE) {
        damage_title(s, w);
        if (s->hover == w && s->hover_part == part) {
            if (part == PART_CLOSE) window_request_close(w);
            else if (part == PART_MAXIMISE) window_set_maximised(s, w, !w->maximised);
            else window_set_minimised(s, w, 1);
        }
    }
}

static void press(server_t* s, unsigned int button) {
    int part, edges;
    window_t* w = window_at(s, s->pointer_x, s->pointer_y, &part, &edges);
    /* A click anywhere but on a popup closes the popups. */
    window_close_popups(s, w && w->layer == LAYER_POPUP ? w : 0);
    if (!w) return;
    if (w->layer == LAYER_NORMAL) window_raise(s, w);
    input_focus(s, w);
    if (part == PART_CONTENT) {
        s->grab = w;
        input_update_pointer(s);
        send_pointer(s, w, CYKWIN_POINTER_BUTTON, button, 1);
        return;
    }
    if (button != CYK_BTN_LEFT) return;
    s->drag = w;
    s->drag_part = part;
    s->drag_edges = edges;
    s->drag_x0 = s->pointer_x;
    s->drag_y0 = s->pointer_y;
    s->drag_dx = s->pointer_x - w->x;
    s->drag_dy = s->pointer_y - w->y;
    s->drag_start = window_configuring_rect(w);
    if (part == PART_TITLE) {
        unsigned int now = server_now_ms();
        if (s->last_title_window == w && now - s->last_title_click < DOUBLE_CLICK_MS) {
            s->drag = 0;
            s->last_title_window = 0;
            if (!(w->flags & CYKWIN_WINDOW_FIXED_SIZE)) window_set_maximised(s, w, !w->maximised);
            return;
        }
        s->last_title_window = w;
        s->last_title_click = now;
    } else if (part != PART_RESIZE) {
        damage_title(s, w); /* the button looks pressed */
    }
    input_update_pointer(s);
}

/* Alt+Tab: brings up the window lowest in the stack, so that repeating it
 * goes through all of them. */
static void switch_window(server_t* s) {
    for (int i = 0; i < s->window_count; i++) {
        window_t* w = s->stack[i];
        if (w != s->focus && w->mapped && w->layer == LAYER_NORMAL && !(w->flags & CYKWIN_WINDOW_NO_FOCUS)) {
            window_activate(s, w);
            return;
        }
    }
}

/* Tells the docks (the taskbar) that the user asked for the main menu: they
 * get a press of CYK_KEY_LEFTMETA. */
static void menu_key(server_t* s) {
    cykwin_ev_key_t k;
    memset(&k, 0, sizeof(k));
    k.code = CYK_KEY_LEFTMETA;
    k.value = 1;
    for (int i = 0; i < s->window_count; i++) {
        window_t* w = s->stack[i];
        if (w->layer == LAYER_DOCK && window_visible(w)) client_send(w->client, &k, CYKWIN_EV_KEY, sizeof(k), w->id);
    }
}

/* Keys the window manager takes for itself. */
static int window_key(server_t* s, const cyk_input_event_t* ev) {
    /* The Super key pressed and released on its own, or Ctrl+Esc: the menu. */
    int meta = ev->code == CYK_KEY_LEFTMETA || ev->code == CYK_KEY_RIGHTMETA;
    if (meta) {
        if (ev->value == 1) s->meta_alone = 1;
        else if (ev->value == 0 && s->meta_alone) menu_key(s);
        if (ev->value == 0) s->meta_alone = 0;
        return 1;
    }
    if (ev->value) s->meta_alone = 0;
    if (ev->code == CYK_KEY_ESC && (ev->modifiers & CYK_MOD_CTRL) && !(ev->modifiers & CYK_MOD_ALT)) {
        if (ev->value == 1) menu_key(s);
        return 1;
    }
    int alt = (ev->modifiers & CYK_MOD_ALT) && !(ev->modifiers & CYK_MOD_CTRL);
    if (!alt || (ev->code != CYK_KEY_TAB && ev->code != CYK_KEY_F4)) return 0;
    if (ev->value == 1) {
        if (ev->code == CYK_KEY_TAB) switch_window(s);
        else if (s->focus) window_request_close(s->focus);
    }
    return 1;
}

void input_handle(server_t* s, const cyk_input_event_t* ev) {
    s->modifiers = ev->modifiers;
    switch (ev->type) {
    case CYK_EV_MOTION:
        compositor_move_pointer(s, ev->x, ev->y);
        if (s->drag) drag_motion(s);
        input_update_pointer(s);
        s->motion_pending = s->pointer_window != 0;
        break;
    case CYK_EV_BUTTON:
        compositor_move_pointer(s, ev->x, ev->y);
        input_update_pointer(s);
        input_flush(s);
        if (ev->value) {
            if (s->grab) send_pointer(s, s->grab, CYKWIN_POINTER_BUTTON, ev->code, 1);
            else if (!s->drag) press(s, ev->code);
        } else {
            if (s->grab) send_pointer(s, s->grab, CYKWIN_POINTER_BUTTON, ev->code, 0);
            if (!(ev->modifiers & BUTTONS_HELD)) {
                s->grab = 0;
                drag_end(s);
                input_update_pointer(s);
            }
        }
        break;
    case CYK_EV_WHEEL:
        compositor_move_pointer(s, ev->x, ev->y);
        input_update_pointer(s);
        input_flush(s);
        send_pointer(s, s->pointer_window, CYKWIN_POINTER_WHEEL, 0, ev->value);
        break;
    case CYK_EV_KEY:
        if (window_key(s, ev)) break;
        if (s->focus) {
            cykwin_ev_key_t k;
            k.code = ev->code;
            k.value = ev->value;
            k.modifiers = ev->modifiers;
            k.codepoint = ev->value ? keymap_codepoint(ev->code, ev->modifiers) : 0;
            client_send(s->focus->client, &k, CYKWIN_EV_KEY, sizeof(k), s->focus->id);
        }
        break;
    }
}
