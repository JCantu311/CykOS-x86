/* cykwin_protocol.h - the messages between the CykOS window server (cykws)
 * and its clients. Programs use libcykwin (cykwin.h) rather than this.
 *
 * Transport. A client connects an AF_UNIX SOCK_SEQPACKET socket to
 * CYKWIN_SOCKET_PATH (or $CYKWS_SOCKET); each message is one packet that
 * starts with a cykwin_header_t whose `size` is the whole packet. Messages
 * from the client are requests (CYKWIN_REQ_*), from the server events
 * (CYKWIN_EV_*). The first request must be HELLO; the server answers
 * WELCOME. A malformed request ends the connection with an ERROR event.
 *
 * Windows and buffers. The client names its windows and buffers with ids it
 * chooses (non-zero, unique within the connection). A buffer is a memfd
 * holding premultiplied ARGB pixels (libcykgfx format), passed with
 * SCM_RIGHTS in BUFFER_CREATE and mapped read-only by the server. COMMIT
 * shows a buffer in a window; the window takes the buffer's size, and the
 * server sends RELEASE for the buffer shown before, after which the client
 * may draw into that one again. A window appears with its first COMMIT.
 * Window positions are of the window's content, in screen pixels.
 *
 * All fields are host-order (little-endian) 32-bit values unless marked. */
#ifndef CYKWIN_PROTOCOL_H
#define CYKWIN_PROTOCOL_H

#include <stdint.h>

#define CYKWIN_SOCKET_PATH "/tmp/cykws.socket"
#define CYKWIN_PROTOCOL_VERSION 1
#define CYKWIN_MESSAGE_MAX 512
#define CYKWIN_TITLE_MAX 64     /* bytes of UTF-8, NUL included */
#define CYKWIN_COMMIT_RECTS 16  /* damage rectangles in one COMMIT */
#define CYKWIN_SIZE_MAX 4096    /* largest window side */
#define CYKWIN_POS_AUTO INT32_MIN /* CREATE x / y: let the server place it */

typedef struct {
    uint16_t type;
    uint16_t size;   /* bytes, header included */
    uint32_t window; /* the window concerned, 0 if none */
} cykwin_header_t;

typedef struct {
    int32_t x, y, w, h;
} cykwin_rect_t;

/* ---- Requests ---------------------------------------------------------- */

enum {
    CYKWIN_REQ_HELLO = 1,
    CYKWIN_REQ_CREATE,          /* window: the new window's id */
    CYKWIN_REQ_DESTROY,
    CYKWIN_REQ_BUFFER_CREATE,   /* with one memfd */
    CYKWIN_REQ_BUFFER_DESTROY,
    CYKWIN_REQ_COMMIT,
    CYKWIN_REQ_SET_TITLE,
    CYKWIN_REQ_MOVE,
    CYKWIN_REQ_CAPTURE,         /* with one memfd */
    CYKWIN_REQ_SET_SIZE_LIMITS,
    CYKWIN_REQ_SET_CURSOR,
    CYKWIN_REQ_SET_STATE,
    CYKWIN_REQ_SUBSCRIBE,       /* window list events (taskbars) */
    CYKWIN_REQ_WINDOW_ACTION,   /* act on any window by serial (taskbars) */
    CYKWIN_REQ_SET_WALLPAPER,   /* settings programs */
    CYKWIN_REQ_SET_CLIPBOARD,   /* with one memfd */
    CYKWIN_REQ_GET_CLIPBOARD,   /* with one memfd; answered by CLIPBOARD */
    CYKWIN_REQ_SET_MENU,        /* with one memfd: the window's commands for the bar */
    CYKWIN_REQ_GET_MENU,        /* with one memfd; answered by MENU (bars) */
    CYKWIN_REQ_MENU_ACTIVATE,   /* run a window's command by serial (bars) */
};

/* Window flags (CREATE). */
#define CYKWIN_WINDOW_OPAQUE      0x1u /* the alpha channel is not used */
#define CYKWIN_WINDOW_UNDECORATED 0x2u /* no title bar or frame */
#define CYKWIN_WINDOW_NO_FOCUS    0x4u /* never takes the keyboard */
#define CYKWIN_WINDOW_FIXED_SIZE  0x8u /* the user cannot resize or maximise it */
#define CYKWIN_WINDOW_DOCK       0x10u /* a panel: undecorated, above normal windows,
                                          its area kept free of maximised windows;
                                          gets a CYK_KEY_LEFTMETA press when the user
                                          asks for the main menu (Super alone,
                                          Ctrl+Esc) */
#define CYKWIN_WINDOW_POPUP      0x20u /* a menu: undecorated, on top; gets CLOSE when
                                          the user clicks outside it */

typedef struct {
    cykwin_header_t h;
    uint32_t version;
    char name[32]; /* the program, for diagnostics */
} cykwin_req_hello_t;

typedef struct {
    cykwin_header_t h;
    int32_t x, y; /* CYKWIN_POS_AUTO to let the server choose */
    uint32_t width, height;
    uint32_t flags;
    char title[CYKWIN_TITLE_MAX];
} cykwin_req_create_t;

typedef struct {
    cykwin_header_t h; /* window: the buffer's window */
    uint32_t buffer;   /* the new buffer's id */
    uint32_t width, height, stride; /* stride in pixels */
} cykwin_req_buffer_create_t;

typedef struct {
    cykwin_header_t h;
    uint32_t buffer;
} cykwin_req_buffer_destroy_t;

typedef struct {
    cykwin_header_t h;
    uint32_t buffer;
    uint32_t count; /* damage rectangles in buffer coordinates; 0 = all */
    cykwin_rect_t rects[CYKWIN_COMMIT_RECTS];
} cykwin_req_commit_t;

typedef struct {
    cykwin_header_t h;
    char title[CYKWIN_TITLE_MAX];
} cykwin_req_set_title_t;

typedef struct {
    cykwin_header_t h;
    int32_t x, y;
} cykwin_req_move_t;

/* Copies an area of the composed screen (pointer included) into the memfd,
 * as premultiplied ARGB rows of area.w pixels; answered by CAPTURE_DONE. */
typedef struct {
    cykwin_header_t h;
    cykwin_rect_t area;
    uint32_t serial;
} cykwin_req_capture_t;

typedef struct {
    cykwin_header_t h;
    uint32_t min_width, min_height; /* 0: no limit */
    uint32_t max_width, max_height;
} cykwin_req_set_size_limits_t;

/* Pointer shapes shown over a window's content. */
enum {
    CYKWIN_CURSOR_ARROW = 0,
    CYKWIN_CURSOR_TEXT,
    CYKWIN_CURSOR_HAND,
    CYKWIN_CURSOR_RESIZE_H,
    CYKWIN_CURSOR_RESIZE_V,
    CYKWIN_CURSOR_RESIZE_NWSE,
    CYKWIN_CURSOR_RESIZE_NESW,
    CYKWIN_CURSOR_HIDDEN,
    CYKWIN_CURSOR_COUNT
};

typedef struct {
    cykwin_header_t h;
    uint32_t cursor;
} cykwin_req_set_cursor_t;

/* Window states (SET_STATE, CONFIGURE, WINDOW_INFO). */
#define CYKWIN_STATE_MAXIMISED 0x1u
#define CYKWIN_STATE_MINIMISED 0x2u
#define CYKWIN_STATE_FOCUSED   0x4u

typedef struct {
    cykwin_header_t h;
    uint32_t state; /* CYKWIN_STATE_MAXIMISED / MINIMISED; 0 restores */
} cykwin_req_set_state_t;

enum {
    CYKWIN_ACTION_ACTIVATE = 1, /* restore, raise and focus */
    CYKWIN_ACTION_MINIMISE,
    CYKWIN_ACTION_CLOSE,        /* ask the owner to close it */
};

typedef struct {
    cykwin_header_t h;
    uint32_t serial; /* from WINDOW_INFO */
    uint32_t action;
} cykwin_req_window_action_t;

/* Loads an image file as the desktop background (a gradient if it cannot
 * be read). */
typedef struct {
    cykwin_header_t h;
    char path[192];
} cykwin_req_set_wallpaper_t;

/* The clipboard: UTF-8 text the server keeps for every program. SET_CLIPBOARD
 * passes a memfd whose first `length` bytes are the text (length 0 empties
 * it). GET_CLIPBOARD passes a memfd the server resizes to the text's length
 * and fills; the CLIPBOARD event answers with the length. */
#define CYKWIN_CLIPBOARD_MAX (16u << 20)

typedef struct {
    cykwin_header_t h;
    uint32_t length;
} cykwin_req_set_clipboard_t;

typedef struct {
    cykwin_header_t h;
    uint32_t serial;
} cykwin_req_get_clipboard_t;

/* Application menus. A window may give the desktop's bar its commands,
 * which the bar shows in its File, Edit and Settings tabs while the window
 * has the focus; choosing one sends the owner MENU_COMMAND with the item.
 *
 * SET_MENU passes a memfd whose first `length` bytes are UTF-8 lines, one
 * per item, of five fields separated by tabs:
 *
 *     menu  id  flags  label  shortcut
 *
 * menu is "File", "Edit" or "Settings" (others are kept but not shown);
 * id is the decimal number MENU_COMMAND carries (non-zero); flags is a
 * string of 'd' (disabled), 'c' (checked) and 's' (a separator: the other
 * fields but menu are ignored), or "-" for none; shortcut is text shown on
 * the right, such as "Ctrl+S", or empty. Length 0 removes the menu.
 *
 * Bars learn of changes from WINDOW_INFO's menu_version and fetch a menu
 * with GET_MENU, which works like GET_CLIPBOARD. */
#define CYKWIN_MENU_MAX (64u << 10)

typedef struct {
    cykwin_header_t h; /* window: the window whose menu this is */
    uint32_t length;
} cykwin_req_set_menu_t;

typedef struct {
    cykwin_header_t h;
    uint32_t window_serial; /* from WINDOW_INFO */
    uint32_t serial;        /* echoed in MENU */
} cykwin_req_get_menu_t;

typedef struct {
    cykwin_header_t h;
    uint32_t window_serial;
    uint32_t item;          /* an id from the menu */
} cykwin_req_menu_activate_t;

/* ---- Events ------------------------------------------------------------ */

enum {
    CYKWIN_EV_WELCOME = 101,
    CYKWIN_EV_ERROR,
    CYKWIN_EV_RELEASE,
    CYKWIN_EV_CONFIGURE,
    CYKWIN_EV_CLOSE,
    CYKWIN_EV_FOCUS,
    CYKWIN_EV_POINTER,
    CYKWIN_EV_KEY,
    CYKWIN_EV_CAPTURE_DONE,
    CYKWIN_EV_WINDOW_INFO,
    CYKWIN_EV_CLIPBOARD,
    CYKWIN_EV_CLIPBOARD_CHANGED, /* another program set the clipboard (header only) */
    CYKWIN_EV_MENU,              /* answers GET_MENU */
    CYKWIN_EV_MENU_COMMAND,      /* the user chose an item of the window's menu */
};

typedef struct {
    cykwin_header_t h;
    uint32_t version;
    uint32_t screen_width, screen_height;
} cykwin_ev_welcome_t;

enum {
    CYKWIN_ERROR_PROTOCOL = 1, /* malformed or unexpected request: disconnected */
    CYKWIN_ERROR_BAD_ID,       /* unknown or duplicate window or buffer id */
    CYKWIN_ERROR_BAD_BUFFER,   /* buffer too small, too large or not mappable */
    CYKWIN_ERROR_NO_MEMORY,
    CYKWIN_ERROR_DENIED,       /* a request for the session's own programs */
};

typedef struct {
    cykwin_header_t h;
    uint32_t code;
    char message[64];
} cykwin_ev_error_t;

typedef struct {
    cykwin_header_t h;
    uint32_t buffer;
} cykwin_ev_release_t;

/* The server asks the window to take this size (resizing, maximising);
 * the client commits a buffer of that size when it is ready. */
typedef struct {
    cykwin_header_t h;
    int32_t x, y;
    uint32_t width, height;
    uint32_t state; /* CYKWIN_STATE_* */
} cykwin_ev_configure_t;

/* To subscribers: a window appeared or changed (removed = 0), or went away
 * (removed = 1). Covers every client's normal windows. */
typedef struct {
    cykwin_header_t h;
    uint32_t serial;   /* unique for the server's lifetime */
    uint32_t state;    /* CYKWIN_STATE_* */
    uint32_t removed;
    char title[CYKWIN_TITLE_MAX];
    uint32_t menu_version; /* changes when the window's menu does; 0: none */
} cykwin_ev_window_info_t;

typedef struct {
    cykwin_header_t h;
    uint32_t focused;
} cykwin_ev_focus_t;

enum {
    CYKWIN_POINTER_ENTER = 1,
    CYKWIN_POINTER_LEAVE,
    CYKWIN_POINTER_MOTION,
    CYKWIN_POINTER_BUTTON,
    CYKWIN_POINTER_WHEEL,
};

typedef struct {
    cykwin_header_t h;
    uint32_t kind;
    int32_t x, y;        /* in window coordinates */
    uint32_t button;     /* BUTTON: CYK_BTN_LEFT/RIGHT/MIDDLE */
    int32_t value;       /* BUTTON: 1 press, 0 release; WHEEL: steps, negative = up */
    uint32_t modifiers;  /* CYK_MOD_* (buttons held included) */
} cykwin_ev_pointer_t;

typedef struct {
    cykwin_header_t h;
    uint32_t code;       /* CYK_KEY_* */
    int32_t value;       /* 1 press, 0 release, 2 repeat */
    uint32_t modifiers;
    uint32_t codepoint;  /* the character the key types (US layout), 0 if none */
} cykwin_ev_key_t;

typedef struct {
    cykwin_header_t h;
    uint32_t serial;
    int32_t status;      /* 0 or a negative errno */
} cykwin_ev_capture_done_t;

typedef struct {
    cykwin_header_t h;
    uint32_t serial;     /* from GET_CLIPBOARD */
    int32_t status;      /* 0 or a negative errno */
    uint32_t length;     /* bytes of text written into the memfd */
} cykwin_ev_clipboard_t;

typedef struct {
    cykwin_header_t h;
    uint32_t serial;     /* from GET_MENU */
    int32_t status;      /* 0 or a negative errno (-ENOENT: no such window) */
    uint32_t length;     /* bytes written into the memfd */
} cykwin_ev_menu_t;

typedef struct {
    cykwin_header_t h;   /* window: the window whose menu it was */
    uint32_t item;
} cykwin_ev_menu_command_t;

#endif
