/* cykws - the CykOS window server: shared declarations.
 *
 * The server owns the screen and the keyboard and mouse. Clients connect
 * over an AF_UNIX socket (libcykwin_protocol.h) and draw their windows into
 * shared-memory buffers. The server composes the desktop into a back buffer
 * in ordinary memory and copies only the areas that changed ("damage") to
 * the framebuffer, which is slow to read and should only ever be written. */
#ifndef CYKWS_SERVER_H
#define CYKWS_SERVER_H

#include <stddef.h>
#include <sys/types.h>

#include <cykgfx.h>
#include <cykos/input.h>
#include <cykos/syscall.h>
#include <cykwin_protocol.h>

static inline unsigned int server_now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

/* ---- Damage regions (region.c) ---------------------------------------- */

#define REGION_MAX_RECTS 32

/* A set of rectangles that do not overlap. Rectangles that overlap or touch
 * are merged as they are added; past REGION_MAX_RECTS everything becomes one
 * bounding rectangle. */
typedef struct {
    gfx_rect_t rects[REGION_MAX_RECTS];
    int count;
} region_t;

void region_clear(region_t* region);
void region_add(region_t* region, gfx_rect_t rect);
int region_empty(const region_t* region);
/* Total pixels covered. */
long region_area(const region_t* region);

/* ---- Pointer images (cursor.c) ----------------------------------------- */

typedef struct {
    gfx_surface_t* image;
    int hot_x, hot_y; /* the pixel of the image that points */
} cursor_t;

/* CYKWIN_CURSOR_*; NULL for HIDDEN. */
const cursor_t* cursor_get(int shape);

/* ---- Wallpaper (wallpaper.c) -------------------------------------------- */

/* The image at `path` scaled to fill width x height (cropped to keep its
 * shape), or a plain gradient if it cannot be loaded. Never NULL unless out
 * of memory. */
/* path: an image file or a colour "#RRGGBB"; NULL or unreadable: teal. */
gfx_surface_t* wallpaper_create(const char* path, int width, int height);
int wallpaper_is_colour(const char* path);

/* ---- Keyboard layout (keymap.c) ------------------------------------------ */

/* The character a key types with these modifiers (US layout), 0 if none. */
uint32_t keymap_codepoint(unsigned int code, unsigned int modifiers);

/* ---- Clients and windows ------------------------------------------------ */

#define MAX_CLIENTS 32
#define MAX_WINDOWS 128
#define WINDOW_BUFFERS 4

/* Decorations around normal windows (decor.c). */
#define DECOR_TITLE 32   /* frame, title bar and dividing line above the content */
#define DECOR_BORDER 1   /* frame on the other sides */
#define DECOR_SHADOW 14  /* the soft shadow around the frame (gfx_draw_shadow) */
#define DECOR_GRIP 5     /* resize handles reach this far outside the frame */
#define MIN_WINDOW_SIZE 40

/* Where the pointer is on a window. */
enum {
    PART_NONE = 0,
    PART_CONTENT,
    PART_TITLE,
    PART_CLOSE,
    PART_MAXIMISE,
    PART_MINIMISE,
    PART_RESIZE,
};
#define EDGE_LEFT 1
#define EDGE_RIGHT 2
#define EDGE_TOP 4
#define EDGE_BOTTOM 8

/* Stacking layers, bottom to top. */
enum { LAYER_NORMAL = 0, LAYER_DOCK, LAYER_POPUP };

typedef struct client client_t;

typedef struct {
    uint32_t id;          /* 0: free slot */
    void* map;            /* the client's memfd, mapped read-only */
    size_t map_size;
    gfx_surface_t* surface;
    int destroyed;        /* the client let go of it while it was shown */
} wbuffer_t;

typedef struct window {
    client_t* client;
    uint32_t id;
    uint32_t serial;      /* server-wide, for taskbars */
    unsigned int flags;   /* CYKWIN_WINDOW_* */
    int layer;
    int x, y;             /* content position on the screen */
    int width, height;    /* of the buffer shown; 0 before the first commit */
    int mapped;           /* has committed a buffer */
    int minimised, maximised;
    gfx_rect_t restore;   /* content geometry before maximising */
    int moving_edges;     /* EDGE_LEFT/TOP: keep the opposite edge when the size changes */
    /* CONFIGURE: the geometry asked for, and whether the client has yet to
     * answer the last one sent (only one is outstanding at a time). */
    int want_x, want_y, want_w, want_h;
    int sent_w, sent_h;
    int configuring, awaiting_commit;
    int announced;        /* subscribers know about it */
    int min_w, min_h, max_w, max_h;
    int cursor;           /* CYKWIN_CURSOR_* over the content */
    wbuffer_t buffers[WINDOW_BUFFERS];
    int current;          /* index of the buffer shown, -1 if none */
    char title[CYKWIN_TITLE_MAX];
    char* menu;           /* SET_MENU text (malloc'd), or NULL */
    size_t menu_length;
    uint32_t menu_version;/* bumped by each SET_MENU; 0 while there is none */
} window_t;

struct client {
    int fd;
    int greeted;          /* sent HELLO */
    int dead;             /* to be disconnected */
    int subscribed;       /* wants WINDOW_INFO */
    char name[32];
    long requests;
    int trusted;          /* runs as the server's user (or root): may capture
                             the screen, act on others' windows, set the
                             wallpaper */
    uid_t uid;            /* the client's user (SO_PEERCRED) */
    gid_t gid;
};

typedef struct {
    long frames;  /* repaints that reached the screen */
    long rects;   /* rectangles copied to the screen */
    long pixels;  /* pixels copied to the screen */
} server_stats_t;

typedef struct {
    gfx_surface_t* screen;     /* the framebuffer */
    gfx_surface_t* back;       /* the composed desktop, same size */
    gfx_surface_t* wallpaper;
    gfx_font_t* title_font;
    int width, height;
    int input_fd;
    int listen_fd;

    int pointer_x, pointer_y;
    unsigned int modifiers;    /* CYK_MOD_* of the last input event */
    int meta_alone;            /* the Super key is down and no other key went down since */
    const cursor_t* cursor;    /* shown now (NULL: hidden) */
    gfx_rect_t cursor_rect;    /* where the pointer image is drawn */

    client_t* clients[MAX_CLIENTS];
    window_t* stack[MAX_WINDOWS]; /* bottom to top */
    int window_count;
    uint32_t next_serial;
    window_t* focus;           /* gets the keyboard */
    window_t* pointer_window;  /* content under the pointer (or grabbing it) */
    window_t* grab;            /* content holding the pointer while a button is down */
    int motion_pending;        /* a MOTION event to send to pointer_window */
    int placed;                /* windows placed automatically so far */

    /* Window management: a drag of a title bar or an edge, a press on a
     * title button, the button under the pointer. */
    window_t* drag;
    int drag_part, drag_edges;
    int drag_dx, drag_dy;      /* pointer offset from the content origin */
    gfx_rect_t drag_start;     /* content geometry when the drag began */
    int drag_x0, drag_y0;      /* pointer when the drag began */
    window_t* hover;
    int hover_part;
    unsigned int last_title_click;
    window_t* last_title_window;

    char* clipboard;           /* CLIPBOARD text, shared by all programs */
    size_t clipboard_length;

    region_t damage;           /* areas to repaint */
    server_stats_t stats;
} server_t;

/* compositor.c */
void compositor_damage(server_t* server, gfx_rect_t rect);
void compositor_damage_all(server_t* server);
/* Moves the pointer image, damaging its old and new place. */
void compositor_move_pointer(server_t* server, int x, int y);
/* Changes the pointer image (NULL hides it). */
void compositor_set_cursor(server_t* server, const cursor_t* cursor);
/* Repaints the damaged areas into the back buffer and copies them to the
 * screen; clears the damage. */
void compositor_repaint(server_t* server);

/* window.c */
window_t* window_find(server_t* s, client_t* c, uint32_t id);
window_t* window_by_serial(server_t* s, uint32_t serial);
/* Shown on screen: committed and not minimised. */
int window_visible(const window_t* w);
int window_decorated(const window_t* w);
gfx_rect_t window_rect(const window_t* w);   /* the content */
gfx_rect_t window_frame(const window_t* w);  /* content and decorations */
gfx_rect_t window_bounds(const window_t* w); /* everything drawn for it */
/* The topmost visible window at x, y and which part of it is there. */
window_t* window_at(server_t* s, int x, int y, int* part, int* edges);
window_t* window_create(server_t* s, client_t* c, uint32_t id, const cykwin_req_create_t* req);
void window_destroy(server_t* s, window_t* w);
void window_raise(server_t* s, window_t* w);
void window_move(server_t* s, window_t* w, int x, int y);
void window_damage(server_t* s, window_t* w);
void window_free_buffer(wbuffer_t* b);
/* The screen minus docks: where maximised windows go. */
gfx_rect_t window_work_area(server_t* s);
/* Asks the client for new content geometry (CONFIGURE); the window takes
 * the position when it commits a buffer of that size. */
void window_configure(server_t* s, window_t* w, int x, int y, int width, int height);
/* Keeps a size within the window's limits. */
void window_clamp_size(const window_t* w, int* width, int* height);
/* After a commit: places a window whose size changed, sends a configure
 * that was held back. */
void window_committed(server_t* s, window_t* w, gfx_rect_t old);
/* Asks popups other than `keep` to close. */
void window_close_popups(server_t* s, window_t* keep);
/* The geometry asked for if a CONFIGURE is pending, else the current one. */
gfx_rect_t window_configuring_rect(const window_t* w);
void window_fit_new(server_t* s, window_t* w, int width, int height);
void window_set_maximised(server_t* s, window_t* w, int on);
void window_set_minimised(server_t* s, window_t* w, int on);
void window_activate(server_t* s, window_t* w);
void window_request_close(window_t* w);
/* Tells subscribers about a window (or its removal). */
void window_announce(server_t* s, window_t* w, int removed);
/* Tells a new subscriber about every window there is. */
void window_announce_all(server_t* s, client_t* c);
uint32_t window_state(const server_t* s, const window_t* w);

/* decor.c */
/* Draws the shadow and frame of a decorated window, clipped to `area`. */
void decor_paint(server_t* s, const window_t* w, gfx_rect_t area);
/* Which part of the frame x, y is on (PART_NONE if outside it and its
 * grips); only the focused window has boxes. */
int decor_hit(const server_t* s, const window_t* w, int x, int y, int* edges);

/* client.c */
int client_listen(server_t* s);
void client_accept(server_t* s);
/* Reads and handles the client's waiting requests. */
void client_read(server_t* s, client_t* c);
void client_disconnect(server_t* s, client_t* c);
/* Sends an event (filling in its header); a client whose queue is full is
 * marked dead. */
void client_send(client_t* c, void* event, uint16_t type, size_t size, uint32_t window);

/* input.c */
void input_handle(server_t* s, const cyk_input_event_t* ev);
/* Sends the coalesced pointer motion, if any. */
void input_flush(server_t* s);
/* Re-checks which window is under the pointer (after windows changed). */
void input_update_pointer(server_t* s);
void input_focus(server_t* s, window_t* w);
/* Updates the pointer image for what is under it. */
void input_update_cursor(server_t* s);
/* Ctrl+Alt+Q: the server quits. */
int input_is_quit(const cyk_input_event_t* ev);
/* Forgets a window that is going away. */
void input_forget_window(server_t* s, window_t* w);

#endif
