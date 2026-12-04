/* cykwin.h - the CykOS window client library (libcykwin).
 *
 * Connects to the window server (cykws), makes windows, and delivers their
 * input. A window has a surface (libcykgfx) to draw into; present() shows
 * what was drawn. Windows are double-buffered behind the scenes: after
 * present() the next cykwin_window_surface() is a buffer the server is not
 * showing, already holding everything presented so far.
 *
 *     cykwin_conn_t* c = cykwin_connect("hello");
 *     cykwin_window_t* w = cykwin_window_create(c, "Hello", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, 320, 200, 0);
 *     gfx_surface_t* s = cykwin_window_surface(w);
 *     gfx_clear(s, GFX_RGB(255, 255, 255));
 *     cykwin_window_present(w, 0, 0);
 *     cykwin_event_t ev;
 *     while (cykwin_next_event(c, &ev, -1) > 0 && ev.type != CYKWIN_EVENT_CLOSE) { ... }
 *
 * Link with -lcykwin -lcykgfx -lpng -ljpeg -lwebp -lz. Functions returning
 * a pointer give NULL, others -1, with errno on failure; once the server has
 * gone they fail with EPIPE. */
#ifndef CYKWIN_H
#define CYKWIN_H

#include <cykgfx.h>
#include <cykos/input.h>
#include <cykwin_protocol.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cykwin_conn cykwin_conn_t;
typedef struct cykwin_window cykwin_window_t;

/* Connects to the server ($CYKWS_SOCKET or CYKWIN_SOCKET_PATH). `name`
 * identifies the program to the server. */
cykwin_conn_t* cykwin_connect(const char* name);
/* Closes the connection and destroys its windows. */
void cykwin_disconnect(cykwin_conn_t* c);
/* The socket, for poll() alongside other descriptors: POLLIN means
 * cykwin_next_event has something to read. */
int cykwin_fd(const cykwin_conn_t* c);
int cykwin_screen_width(const cykwin_conn_t* c);
int cykwin_screen_height(const cykwin_conn_t* c);

/* x, y place the window's content (CYKWIN_POS_AUTO: the server chooses).
 * flags: CYKWIN_WINDOW_*. The window appears at the first present(). */
cykwin_window_t* cykwin_window_create(cykwin_conn_t* c, const char* title, int x, int y, int width, int height,
                                      unsigned int flags);
void cykwin_window_destroy(cykwin_window_t* w);
/* The surface to draw the next frame into; it stays valid until present()
 * or resize(). May wait for the server to release a buffer. */
gfx_surface_t* cykwin_window_surface(cykwin_window_t* w);
/* Shows the surface. `rects` (window coordinates) say what changed since
 * the last present; count 0 means everything. */
int cykwin_window_present(cykwin_window_t* w, const gfx_rect_t* rects, int count);
/* Changes the size; the contents are kept (top-left) and the rest cleared.
 * Takes effect at the next present(). */
int cykwin_window_resize(cykwin_window_t* w, int width, int height);
int cykwin_window_set_title(cykwin_window_t* w, const char* title);
int cykwin_window_move(cykwin_window_t* w, int x, int y);
int cykwin_window_width(const cykwin_window_t* w);
int cykwin_window_height(const cykwin_window_t* w);
/* Limits on the size the user can give the window (0: none). */
int cykwin_window_set_size_limits(cykwin_window_t* w, int min_width, int min_height, int max_width, int max_height);
/* The pointer shape over the window's content (CYKWIN_CURSOR_*). */
int cykwin_window_set_cursor(cykwin_window_t* w, int cursor);
/* CYKWIN_STATE_MAXIMISED or CYKWIN_STATE_MINIMISED; 0 restores. A change of
 * size arrives as a CONFIGURE event. */
int cykwin_window_set_state(cykwin_window_t* w, unsigned int state);
void cykwin_window_set_user_data(cykwin_window_t* w, void* data);
void* cykwin_window_user_data(const cykwin_window_t* w);

/* For taskbars: asks for WINDOW_INFO events about every normal window of
 * every program, starting with those that exist now. */
int cykwin_subscribe(cykwin_conn_t* c);
/* Acts on a window from WINDOW_INFO (CYKWIN_ACTION_*). */
int cykwin_window_action(cykwin_conn_t* c, uint32_t serial, unsigned int action);

/* Changes the desktop background to an image file. */
int cykwin_set_wallpaper(cykwin_conn_t* c, const char* path);

/* Copies an area of the screen as the server shows it (for screenshots and
 * tests) into a new surface. */
gfx_surface_t* cykwin_capture(cykwin_conn_t* c, gfx_rect_t area);

/* ---- Events ------------------------------------------------------------ */

enum {
    CYKWIN_EVENT_KEY = 1,      /* key, value, modifiers, codepoint */
    CYKWIN_EVENT_POINTER_ENTER,/* x, y */
    CYKWIN_EVENT_POINTER_LEAVE,
    CYKWIN_EVENT_POINTER_MOTION,
    CYKWIN_EVENT_BUTTON,       /* x, y, button, value (1 press, 0 release) */
    CYKWIN_EVENT_WHEEL,        /* x, y, value (steps, negative = up) */
    CYKWIN_EVENT_FOCUS,        /* focused */
    CYKWIN_EVENT_CONFIGURE,    /* x, y, width, height, state: the server asks for this
                                  size; resize() and present() to take it */
    CYKWIN_EVENT_CLOSE,        /* the user asked to close the window */
    CYKWIN_EVENT_ERROR,        /* value: CYKWIN_ERROR_*, message */
    CYKWIN_EVENT_WINDOW_INFO,  /* subscribers: serial, state, removed, title */
};

typedef struct {
    int type;
    cykwin_window_t* window;    /* NULL for connection-wide errors */
    int x, y;
    int width, height;
    unsigned int button;        /* CYK_BTN_* */
    int value;
    unsigned int modifiers;     /* CYK_MOD_* */
    unsigned int key;           /* CYK_KEY_* */
    uint32_t codepoint;         /* character typed, 0 if none */
    int focused;
    unsigned int state;         /* CYKWIN_STATE_* */
    uint32_t serial;            /* WINDOW_INFO: the window */
    int removed;                /* WINDOW_INFO: it went away */
    char message[64];           /* ERROR: the message; WINDOW_INFO: the title */
} cykwin_event_t;

/* Waits up to timeout_ms (-1: forever, 0: only what has arrived) for an
 * event. Returns 1 with *ev filled, 0 on timeout, -1 when the connection
 * has failed (errno EPIPE when the server has gone). */
int cykwin_next_event(cykwin_conn_t* c, cykwin_event_t* ev, int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
