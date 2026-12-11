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

/* The clipboard, shared by every program in the session: UTF-8 text.
 * cykwin_clipboard_get returns a malloc'd, NUL-terminated copy (empty when
 * the clipboard is), with its length in *length if that is not NULL. */
int cykwin_clipboard_set(cykwin_conn_t* c, const char* text, size_t length);
char* cykwin_clipboard_get(cykwin_conn_t* c, size_t* length);

/* ---- Application menus --------------------------------------------------
 *
 * A window's commands, shown by the desktop's bar in its File, Edit and
 * Settings tabs while the window has the focus. Choosing one gives the
 * window a CYKWIN_EVENT_MENU event whose value is the item's id. Programs
 * set the whole menu again when an item changes (a check mark, an item
 * that becomes available). */

#define CYKWIN_MENU_DISABLED  0x1u
#define CYKWIN_MENU_CHECKED   0x2u
#define CYKWIN_MENU_SEPARATOR 0x4u

typedef struct {
    const char* menu;     /* "File", "Edit" or "Settings" */
    unsigned int id;      /* non-zero; 0 for separators */
    const char* label;
    const char* shortcut; /* shown on the right ("Ctrl+S"), or NULL */
    unsigned int flags;   /* CYKWIN_MENU_* */
} cykwin_menu_item_t;

/* Replaces the window's menu (count 0 removes it). Tabs, newlines and
 * the menu's size limit (CYKWIN_MENU_MAX) are the only restrictions on the
 * strings: tabs and newlines become spaces. */
int cykwin_window_set_menu(cykwin_window_t* w, const cykwin_menu_item_t* items, int count);

/* For bars: the menu of a window from WINDOW_INFO (its menu_version is
 * non-zero), as `*count` items in one malloc'd block (free it with free()).
 * NULL with errno on failure; a window with no menu gives count 0. */
cykwin_menu_item_t* cykwin_menu_get(cykwin_conn_t* c, uint32_t serial, int* count);
/* Runs an item of a window's menu, as if the user chose it there. */
int cykwin_menu_activate(cykwin_conn_t* c, uint32_t serial, unsigned int id);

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
    CYKWIN_EVENT_CLIPBOARD_CHANGED, /* another program set the clipboard (window NULL) */
    CYKWIN_EVENT_MENU,         /* value: the id of the menu item the user chose */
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
    uint32_t menu_version;      /* WINDOW_INFO: changes with the window's menu; 0: none */
    char message[64];           /* ERROR: the message; WINDOW_INFO: the title */
} cykwin_event_t;

/* Waits up to timeout_ms (-1: forever, 0: only what has arrived) for an
 * event. Returns 1 with *ev filled, 0 on timeout, -1 when the connection
 * has failed (errno EPIPE when the server has gone). */
int cykwin_next_event(cykwin_conn_t* c, cykwin_event_t* ev, int timeout_ms);
/* Whether messages already read from the socket are waiting (calls that
 * wait for an answer, such as cykwin_clipboard_get, read ahead). An event
 * loop polling cykwin_fd() should also check this. */
int cykwin_pending(const cykwin_conn_t* c);

/* ---- Program metadata ----------------------------------------------------
 *
 * A desktop program says what it is with one line at file scope:
 *
 *     CYKWIN_APP("Chess", "Games", "");
 *     CYKWIN_APP("Links", "Internet", "args=-g");
 *
 * The name is what menus show; the category is the Home menu's folder
 * (Accessories, Games, Graphics, Internet, Multimedia, System, or any
 * other word); the third argument is "" or one more "key=value" field:
 * "args=..." for arguments the menu passes, or "needs=file" for a program
 * that only opens files (it is then left out of the menu). Plain text
 * only: no quotes, backslashes or newlines. The record goes into an ELF
 * section, .cykos.app, which is not loaded into memory: an ELF note of
 * type CYKWIN_APP_NOTE, owner "CykOS", whose text is "key=value" lines. A
 * program built elsewhere can be given one with objcopy --add-section. */
#define CYKWIN_APP_SECTION ".cykos.app"
#define CYKWIN_APP_NOTE 1
#define CYKWIN_APP(name, category, extra)                                             \
    __asm__(".pushsection .cykos.app,\"\",@note\n\t.balign 4\n"                     \
            "\t.long 6\n\t.long 2f - 1f\n\t.long 1\n\t.asciz \"CykOS\"\n\t.balign 4\n" \
            "1:\t.ascii \"name=" name "\\ncategory=" category "\\n" extra "\\n\"\n"      \
            "\t.byte 0\n2:\t.balign 4\n\t.popsection")

typedef struct {
    char* path;     /* the program file */
    char* name;
    char* category;
    char* args;     /* "" when none */
    int needs_file; /* only opens files: not for a menu */
} cykwin_app_t;

/* Reads the metadata of the program at `path`. Returns NULL (errno set) if
 * it is not an ELF file or has none (ENOENT then). Free it with
 * cykwin_app_free. */
cykwin_app_t* cykwin_app_read(const char* path);
void cykwin_app_free(cykwin_app_t* app);

#ifdef __cplusplus
}
#endif

#endif
