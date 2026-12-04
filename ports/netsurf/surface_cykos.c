/*
 * libnsfb surface for CykOS: NetSurf in a window of the CykOS window server
 * (cykws), through libcykwin.
 *
 * NetSurf draws into a 32-bit XRGB back buffer (the format libcykgfx uses,
 * so no conversion is needed). update() collects the changed area, and the
 * next input() call - the frontend redraws after each event and then asks
 * for the next one - copies it into the window and presents it. The window
 * server draws the pointer; the frontend names the shape it wants through
 * the surface parameter "pointer=NAME".
 *
 * Part of the CykOS port of NetSurf (ports/netsurf); MIT licence, like
 * libnsfb.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cykwin.h>

#include "libnsfb.h"
#include "libnsfb_plot.h"
#include "libnsfb_plot_util.h"
#include "libnsfb_event.h"

#include "nsfb.h"
#include "surface.h"
#include "plot.h"

#define QUEUE_SIZE 16

typedef struct {
    cykwin_conn_t *conn;
    cykwin_window_t *win;
    nsfb_bbox_t dirty;          /* empty when x0 >= x1 */
    int cursor;                 /* CYKWIN_CURSOR_* in use */
    nsfb_event_t queue[QUEUE_SIZE];
    int queue_head, queue_len;
} cykos_priv_t;

/* Linux input key codes (CYK_KEY_*) to libnsfb key codes; 0 = unknown.
 * Letters and symbols are the unshifted keys of a US keyboard: the frontend
 * applies Shift itself. */
static const unsigned short keymap[CYK_KEY_MAX + 1] = {
    [CYK_KEY_ESC] = NSFB_KEY_ESCAPE,
    [CYK_KEY_1] = NSFB_KEY_1, [CYK_KEY_2] = NSFB_KEY_2, [CYK_KEY_3] = NSFB_KEY_3,
    [CYK_KEY_4] = NSFB_KEY_4, [CYK_KEY_5] = NSFB_KEY_5, [CYK_KEY_6] = NSFB_KEY_6,
    [CYK_KEY_7] = NSFB_KEY_7, [CYK_KEY_8] = NSFB_KEY_8, [CYK_KEY_9] = NSFB_KEY_9,
    [CYK_KEY_0] = NSFB_KEY_0, [CYK_KEY_MINUS] = NSFB_KEY_MINUS, [CYK_KEY_EQUAL] = NSFB_KEY_EQUALS,
    [CYK_KEY_BACKSPACE] = NSFB_KEY_BACKSPACE, [CYK_KEY_TAB] = NSFB_KEY_TAB,
    [CYK_KEY_Q] = NSFB_KEY_q, [CYK_KEY_W] = NSFB_KEY_w, [CYK_KEY_E] = NSFB_KEY_e,
    [CYK_KEY_R] = NSFB_KEY_r, [CYK_KEY_T] = NSFB_KEY_t, [CYK_KEY_Y] = NSFB_KEY_y,
    [CYK_KEY_U] = NSFB_KEY_u, [CYK_KEY_I] = NSFB_KEY_i, [CYK_KEY_O] = NSFB_KEY_o,
    [CYK_KEY_P] = NSFB_KEY_p, [CYK_KEY_LEFTBRACE] = NSFB_KEY_LEFTBRACKET,
    [CYK_KEY_RIGHTBRACE] = NSFB_KEY_RIGHTBRACKET, [CYK_KEY_ENTER] = NSFB_KEY_RETURN,
    [CYK_KEY_LEFTCTRL] = NSFB_KEY_LCTRL,
    [CYK_KEY_A] = NSFB_KEY_a, [CYK_KEY_S] = NSFB_KEY_s, [CYK_KEY_D] = NSFB_KEY_d,
    [CYK_KEY_F] = NSFB_KEY_f, [CYK_KEY_G] = NSFB_KEY_g, [CYK_KEY_H] = NSFB_KEY_h,
    [CYK_KEY_J] = NSFB_KEY_j, [CYK_KEY_K] = NSFB_KEY_k, [CYK_KEY_L] = NSFB_KEY_l,
    [CYK_KEY_SEMICOLON] = NSFB_KEY_SEMICOLON, [CYK_KEY_APOSTROPHE] = NSFB_KEY_QUOTE,
    [CYK_KEY_GRAVE] = NSFB_KEY_BACKQUOTE, [CYK_KEY_LEFTSHIFT] = NSFB_KEY_LSHIFT,
    [CYK_KEY_BACKSLASH] = NSFB_KEY_BACKSLASH,
    [CYK_KEY_Z] = NSFB_KEY_z, [CYK_KEY_X] = NSFB_KEY_x, [CYK_KEY_C] = NSFB_KEY_c,
    [CYK_KEY_V] = NSFB_KEY_v, [CYK_KEY_B] = NSFB_KEY_b, [CYK_KEY_N] = NSFB_KEY_n,
    [CYK_KEY_M] = NSFB_KEY_m, [CYK_KEY_COMMA] = NSFB_KEY_COMMA, [CYK_KEY_DOT] = NSFB_KEY_PERIOD,
    [CYK_KEY_SLASH] = NSFB_KEY_SLASH, [CYK_KEY_RIGHTSHIFT] = NSFB_KEY_RSHIFT,
    [CYK_KEY_KPASTERISK] = NSFB_KEY_KP_MULTIPLY, [CYK_KEY_LEFTALT] = NSFB_KEY_LALT,
    [CYK_KEY_SPACE] = NSFB_KEY_SPACE, [CYK_KEY_CAPSLOCK] = NSFB_KEY_CAPSLOCK,
    [CYK_KEY_F1] = NSFB_KEY_F1, [CYK_KEY_F2] = NSFB_KEY_F2, [CYK_KEY_F3] = NSFB_KEY_F3,
    [CYK_KEY_F4] = NSFB_KEY_F4, [CYK_KEY_F5] = NSFB_KEY_F5, [CYK_KEY_F6] = NSFB_KEY_F6,
    [CYK_KEY_F7] = NSFB_KEY_F7, [CYK_KEY_F8] = NSFB_KEY_F8, [CYK_KEY_F9] = NSFB_KEY_F9,
    [CYK_KEY_F10] = NSFB_KEY_F10, [CYK_KEY_F11] = NSFB_KEY_F11, [CYK_KEY_F12] = NSFB_KEY_F12,
    [CYK_KEY_NUMLOCK] = NSFB_KEY_NUMLOCK, [CYK_KEY_SCROLLLOCK] = NSFB_KEY_SCROLLOCK,
    [CYK_KEY_KP7] = NSFB_KEY_KP7, [CYK_KEY_KP8] = NSFB_KEY_KP8, [CYK_KEY_KP9] = NSFB_KEY_KP9,
    [CYK_KEY_KPMINUS] = NSFB_KEY_KP_MINUS,
    [CYK_KEY_KP4] = NSFB_KEY_KP4, [CYK_KEY_KP5] = NSFB_KEY_KP5, [CYK_KEY_KP6] = NSFB_KEY_KP6,
    [CYK_KEY_KPPLUS] = NSFB_KEY_KP_PLUS,
    [CYK_KEY_KP1] = NSFB_KEY_KP1, [CYK_KEY_KP2] = NSFB_KEY_KP2, [CYK_KEY_KP3] = NSFB_KEY_KP3,
    [CYK_KEY_KP0] = NSFB_KEY_KP0, [CYK_KEY_KPDOT] = NSFB_KEY_KP_PERIOD,
    [CYK_KEY_KPENTER] = NSFB_KEY_KP_ENTER, [CYK_KEY_RIGHTCTRL] = NSFB_KEY_RCTRL,
    [CYK_KEY_KPSLASH] = NSFB_KEY_KP_DIVIDE, [CYK_KEY_SYSRQ] = NSFB_KEY_SYSREQ,
    [CYK_KEY_RIGHTALT] = NSFB_KEY_RALT,
    [CYK_KEY_HOME] = NSFB_KEY_HOME, [CYK_KEY_UP] = NSFB_KEY_UP, [CYK_KEY_PAGEUP] = NSFB_KEY_PAGEUP,
    [CYK_KEY_LEFT] = NSFB_KEY_LEFT, [CYK_KEY_RIGHT] = NSFB_KEY_RIGHT, [CYK_KEY_END] = NSFB_KEY_END,
    [CYK_KEY_DOWN] = NSFB_KEY_DOWN, [CYK_KEY_PAGEDOWN] = NSFB_KEY_PAGEDOWN,
    [CYK_KEY_INSERT] = NSFB_KEY_INSERT, [CYK_KEY_DELETE] = NSFB_KEY_DELETE,
    [CYK_KEY_PAUSE] = NSFB_KEY_PAUSE, [CYK_KEY_LEFTMETA] = NSFB_KEY_LSUPER,
    [CYK_KEY_RIGHTMETA] = NSFB_KEY_RSUPER, [CYK_KEY_COMPOSE] = NSFB_KEY_MENU,
};

static void queue_event(cykos_priv_t *p, enum nsfb_event_type_e type, int keycode)
{
    if (p->queue_len >= QUEUE_SIZE) return;
    nsfb_event_t *ev = &p->queue[(p->queue_head + p->queue_len) % QUEUE_SIZE];
    ev->type = type;
    ev->value.keycode = keycode;
    p->queue_len++;
}

/* Copies the changed area of the back buffer into the window and shows it. */
static void present(nsfb_t *nsfb)
{
    cykos_priv_t *p = nsfb->surface_priv;
    nsfb_bbox_t box = p->dirty;

    if (p->win == NULL || box.x0 >= box.x1) return;
    p->dirty.x0 = p->dirty.x1 = 0;

    gfx_surface_t *s = cykwin_window_surface(p->win);
    if (s == NULL) return;
    /* A resize takes effect at this present; copy what both sizes hold. */
    if (box.x1 > s->width) box.x1 = s->width;
    if (box.y1 > s->height) box.y1 = s->height;
    if (box.x0 >= box.x1 || box.y0 >= box.y1) {
        cykwin_window_present(p->win, NULL, 0);
        return;
    }
    size_t bytes = (size_t)(box.x1 - box.x0) * 4;
    for (int y = box.y0; y < box.y1; y++) {
        memcpy(s->pixels + (size_t)y * s->stride + box.x0,
               nsfb->ptr + (size_t)y * nsfb->linelen + (size_t)box.x0 * 4, bytes);
    }
    gfx_rect_t r = { box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0 };
    cykwin_window_present(p->win, &r, 1);
}

static void add_dirty(cykos_priv_t *p, const nsfb_bbox_t *box)
{
    if (box->x0 >= box->x1 || box->y0 >= box->y1) return;
    if (p->dirty.x0 >= p->dirty.x1) {
        p->dirty = *box;
    } else {
        nsfb_plot_add_rect(box, &p->dirty, &p->dirty);
    }
}

static int cykos_defaults(nsfb_t *nsfb)
{
    nsfb->width = 800;
    nsfb->height = 600;
    nsfb->format = NSFB_FMT_XRGB8888;
    select_plotters(nsfb);
    return 0;
}

/* (Re)allocates the back buffer for the current size. */
static int alloc_buffer(nsfb_t *nsfb)
{
    size_t size = (size_t)nsfb->width * nsfb->height * 4;
    uint8_t *buf = realloc(nsfb->ptr, size ? size : 4);
    if (buf == NULL) return -1;
    memset(buf, 0xff, size);
    nsfb->ptr = buf;
    nsfb->linelen = nsfb->width * 4;
    return 0;
}

static int cykos_initialise(nsfb_t *nsfb)
{
    cykos_priv_t *p;

    if (nsfb->surface_priv != NULL) return -1;
    if (nsfb->format != NSFB_FMT_XRGB8888) {
        nsfb->format = NSFB_FMT_XRGB8888;
        select_plotters(nsfb);
    }

    p = calloc(1, sizeof(*p));
    if (p == NULL) return -1;

    p->conn = cykwin_connect("netsurf");
    if (p->conn == NULL) {
        fprintf(stderr, "netsurf: cannot reach the window server; start the desktop with startde\n");
        free(p);
        return -1;
    }
    /* Keep the window on the screen. */
    int sw = cykwin_screen_width(p->conn), sh = cykwin_screen_height(p->conn);
    if (sw > 64 && nsfb->width > sw - 40) nsfb->width = sw - 40;
    if (sh > 96 && nsfb->height > sh - 80) nsfb->height = sh - 80;

    p->win = cykwin_window_create(p->conn, "NetSurf", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO,
                                  nsfb->width, nsfb->height, CYKWIN_WINDOW_OPAQUE);
    if (p->win == NULL || alloc_buffer(nsfb) != 0) {
        fprintf(stderr, "netsurf: cannot create a window\n");
        if (p->win) cykwin_window_destroy(p->win);
        cykwin_disconnect(p->conn);
        free(p);
        return -1;
    }
    cykwin_window_set_size_limits(p->win, 320, 200, 0, 0);
    p->cursor = CYKWIN_CURSOR_ARROW;
    nsfb->surface_priv = p;

    /* Show the (blank) window at once; NetSurf then draws into it. */
    p->dirty.x0 = 0;
    p->dirty.y0 = 0;
    p->dirty.x1 = nsfb->width;
    p->dirty.y1 = nsfb->height;
    present(nsfb);
    return 0;
}

static int cykos_set_geometry(nsfb_t *nsfb, int width, int height, enum nsfb_format_e format)
{
    cykos_priv_t *p = nsfb->surface_priv;
    int old_w = nsfb->width, old_h = nsfb->height;

    (void)format;   /* only XRGB8888 */
    if (width > 0) nsfb->width = width;
    if (height > 0) nsfb->height = height;
    nsfb->format = NSFB_FMT_XRGB8888;
    select_plotters(nsfb);

    if (p == NULL) return 0;   /* before initialise: only the size is recorded */
    if (nsfb->width == old_w && nsfb->height == old_h) return 0;
    if (alloc_buffer(nsfb) != 0 || cykwin_window_resize(p->win, nsfb->width, nsfb->height) != 0) {
        nsfb->width = old_w;
        nsfb->height = old_h;
        alloc_buffer(nsfb);
        return -1;
    }
    p->dirty.x0 = 0;
    p->dirty.y0 = 0;
    p->dirty.x1 = nsfb->width;
    p->dirty.y1 = nsfb->height;
    return 0;
}

static int cykos_finalise(nsfb_t *nsfb)
{
    cykos_priv_t *p = nsfb->surface_priv;
    if (p != NULL) {
        if (p->win) cykwin_window_destroy(p->win);
        if (p->conn) cykwin_disconnect(p->conn);
        free(p);
        nsfb->surface_priv = NULL;
    }
    free(nsfb->ptr);
    nsfb->ptr = NULL;
    return 0;
}

static bool cykos_input(nsfb_t *nsfb, nsfb_event_t *event, int timeout)
{
    cykos_priv_t *p = nsfb->surface_priv;
    cykwin_event_t ev;

    if (p == NULL) return false;
    present(nsfb);

    for (;;) {
        if (p->queue_len > 0) {
            *event = p->queue[p->queue_head];
            p->queue_head = (p->queue_head + 1) % QUEUE_SIZE;
            p->queue_len--;
            return true;
        }

        int r = cykwin_next_event(p->conn, &ev, timeout);
        if (r == 0) return false;
        if (r < 0) {   /* the server has gone */
            event->type = NSFB_EVENT_CONTROL;
            event->value.controlcode = NSFB_CONTROL_QUIT;
            return true;
        }

        switch (ev.type) {
        case CYKWIN_EVENT_KEY:
            if (ev.key <= CYK_KEY_MAX && keymap[ev.key] != 0) {
                if (ev.value == 0) {
                    queue_event(p, NSFB_EVENT_KEY_UP, keymap[ev.key]);
                } else {
                    queue_event(p, NSFB_EVENT_KEY_DOWN, keymap[ev.key]);
                }
            }
            break;

        case CYKWIN_EVENT_POINTER_ENTER:
        case CYKWIN_EVENT_POINTER_MOTION:
        case CYKWIN_EVENT_BUTTON:
        case CYKWIN_EVENT_WHEEL:
            event->type = NSFB_EVENT_MOVE_ABSOLUTE;
            event->value.vector.x = ev.x;
            event->value.vector.y = ev.y;
            event->value.vector.z = 0;
            if (ev.type == CYKWIN_EVENT_BUTTON) {
                int key = ev.button == CYK_BTN_LEFT ? NSFB_KEY_MOUSE_1
                        : ev.button == CYK_BTN_MIDDLE ? NSFB_KEY_MOUSE_2
                        : ev.button == CYK_BTN_RIGHT ? NSFB_KEY_MOUSE_3 : 0;
                if (key) queue_event(p, ev.value ? NSFB_EVENT_KEY_DOWN : NSFB_EVENT_KEY_UP, key);
            } else if (ev.type == CYKWIN_EVENT_WHEEL) {
                /* One press per step; MOUSE_4 scrolls up, MOUSE_5 down. */
                int key = ev.value < 0 ? NSFB_KEY_MOUSE_4 : NSFB_KEY_MOUSE_5;
                int steps = ev.value < 0 ? -ev.value : ev.value;
                for (int i = 0; i < steps && i < QUEUE_SIZE / 2 - 1; i++) {
                    queue_event(p, NSFB_EVENT_KEY_DOWN, key);
                    queue_event(p, NSFB_EVENT_KEY_UP, key);
                }
            }
            /* The pointer position first, then any button events. */
            return true;

        case CYKWIN_EVENT_CONFIGURE:
            if (ev.width > 0 && ev.height > 0 &&
                (ev.width != nsfb->width || ev.height != nsfb->height)) {
                event->type = NSFB_EVENT_RESIZE;
                event->value.resize.w = ev.width;
                event->value.resize.h = ev.height;
                return true;
            }
            break;

        case CYKWIN_EVENT_CLOSE:
            event->type = NSFB_EVENT_CONTROL;
            event->value.controlcode = NSFB_CONTROL_QUIT;
            return true;

        default:
            break;
        }
        /* An event with nothing for NetSurf: look again without waiting
         * longer than asked. */
        if (p->queue_len == 0 && timeout != 0) timeout = 0;
    }
}

static int cykos_claim(nsfb_t *nsfb, nsfb_bbox_t *box)
{
    (void)nsfb;
    (void)box;
    return 0;
}

static int cykos_update(nsfb_t *nsfb, nsfb_bbox_t *box)
{
    cykos_priv_t *p = nsfb->surface_priv;
    nsfb_bbox_t clipped = *box;
    nsfb_bbox_t all = { 0, 0, nsfb->width, nsfb->height };

    if (p == NULL) return 0;
    if (nsfb_plot_clip(&all, &clipped)) add_dirty(p, &clipped);
    return 0;
}

/* The pointer is drawn by the window server. */
static int cykos_cursor(nsfb_t *nsfb, struct nsfb_cursor_s *cursor)
{
    (void)nsfb;
    (void)cursor;
    return true;
}

/* "pointer=NAME": the pointer shape over the window. */
static int cykos_parameters(nsfb_t *nsfb, const char *parameters)
{
    cykos_priv_t *p = nsfb->surface_priv;
    int cursor = CYKWIN_CURSOR_ARROW;

    if (p == NULL || strncmp(parameters, "pointer=", 8) != 0) return 0;
    if (strcmp(parameters + 8, "hand") == 0) cursor = CYKWIN_CURSOR_HAND;
    else if (strcmp(parameters + 8, "text") == 0) cursor = CYKWIN_CURSOR_TEXT;
    if (cursor != p->cursor) {
        p->cursor = cursor;
        cykwin_window_set_cursor(p->win, cursor);
    }
    return 0;
}

const nsfb_surface_rtns_t cykos_rtns = {
    .defaults = cykos_defaults,
    .initialise = cykos_initialise,
    .finalise = cykos_finalise,
    .input = cykos_input,
    .claim = cykos_claim,
    .update = cykos_update,
    .cursor = cykos_cursor,
    .parameters = cykos_parameters,
    .geometry = cykos_set_geometry,
};

NSFB_SURFACE_DEF(cykos, NSFB_SURFACE_CYKOS, &cykos_rtns)
