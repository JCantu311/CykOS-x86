/* libcykwin: the client side of the CykOS window protocol. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cykos/syscall.h>
#include <cykwin.h>

#define QUEUE_MAX 256

typedef struct {
    uint32_t id;        /* 0: not allocated */
    int fd;
    void* map;
    size_t size;
    gfx_surface_t* surface;
    int busy;           /* the server may be showing it */
} buffer_t;

struct cykwin_window {
    cykwin_conn_t* conn;
    cykwin_window_t* next;
    uint32_t id;
    int width, height;
    buffer_t buf[2];
    int back;                               /* the buffer drawn into next */
    gfx_rect_t stale[CYKWIN_COMMIT_RECTS];  /* what the back buffer lacks */
    int stale_count;                        /* -1: everything */
    void* user;
};

typedef struct {
    uint8_t data[CYKWIN_MESSAGE_MAX];
} raw_message_t;

struct cykwin_conn {
    int fd;
    int dead;
    int screen_width, screen_height;
    uint32_t next_id;
    cykwin_window_t* windows;
    raw_message_t* queue; /* events waiting for cykwin_next_event */
    int queue_head, queue_count;
    int welcomed;
    uint32_t capture_serial;
    int capture_done, capture_status;
    uint32_t clipboard_serial;
    int clipboard_done, clipboard_status;
    uint32_t clipboard_length;
    uint32_t menu_serial;
    int menu_done, menu_status;
    uint32_t menu_length;
};

static unsigned int now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

/* ---- Sending ----------------------------------------------------------- */

static int send_message(cykwin_conn_t* c, void* msg, uint16_t type, size_t size, uint32_t window, int fd) {
    if (c->dead) {
        errno = EPIPE;
        return -1;
    }
    cykwin_header_t* h = (cykwin_header_t*)msg;
    h->type = type;
    h->size = (uint16_t)size;
    h->window = window;
    struct iovec iov = { msg, size };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    union {
        struct cmsghdr align;
        char bytes[CMSG_SPACE(sizeof(int))];
    } control;
    if (fd >= 0) {
        memset(&control, 0, sizeof(control));
        m.msg_control = control.bytes;
        m.msg_controllen = sizeof(control.bytes);
        struct cmsghdr* cm = CMSG_FIRSTHDR(&m);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &fd, sizeof(int));
    }
    for (;;) {
        ssize_t n = sendmsg(c->fd, &m, 0);
        if (n == (ssize_t)size) return 0;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EPIPE || errno == ECONNRESET || errno == ENOTCONN)) c->dead = 1;
        if (n >= 0) errno = EIO;
        return -1;
    }
}

/* ---- Receiving --------------------------------------------------------- */

static cykwin_window_t* find_window(cykwin_conn_t* c, uint32_t id) {
    for (cykwin_window_t* w = c->windows; w; w = w->next)
        if (w->id == id) return w;
    return 0;
}

/* Handles messages the library consumes itself; returns 1 if it did. */
static int handle_internal(cykwin_conn_t* c, const uint8_t* data) {
    const cykwin_header_t* h = (const cykwin_header_t*)data;
    switch (h->type) {
    case CYKWIN_EV_WELCOME: {
        const cykwin_ev_welcome_t* m = (const cykwin_ev_welcome_t*)data;
        c->screen_width = (int)m->screen_width;
        c->screen_height = (int)m->screen_height;
        c->welcomed = 1;
        return 1;
    }
    case CYKWIN_EV_RELEASE: {
        const cykwin_ev_release_t* m = (const cykwin_ev_release_t*)data;
        cykwin_window_t* w = find_window(c, h->window);
        if (w)
            for (int i = 0; i < 2; i++)
                if (w->buf[i].id == m->buffer) w->buf[i].busy = 0;
        return 1;
    }
    case CYKWIN_EV_CAPTURE_DONE: {
        const cykwin_ev_capture_done_t* m = (const cykwin_ev_capture_done_t*)data;
        if (m->serial == c->capture_serial) {
            c->capture_done = 1;
            c->capture_status = m->status;
        }
        return 1;
    }
    case CYKWIN_EV_CLIPBOARD: {
        const cykwin_ev_clipboard_t* m = (const cykwin_ev_clipboard_t*)data;
        if (m->serial == c->clipboard_serial) {
            c->clipboard_done = 1;
            c->clipboard_status = m->status;
            c->clipboard_length = m->length;
        }
        return 1;
    }
    case CYKWIN_EV_MENU: {
        const cykwin_ev_menu_t* m = (const cykwin_ev_menu_t*)data;
        if (m->serial == c->menu_serial) {
            c->menu_done = 1;
            c->menu_status = m->status;
            c->menu_length = m->length;
        }
        return 1;
    }
    }
    return 0;
}

static size_t expected_size(uint16_t type) {
    switch (type) {
    case CYKWIN_EV_WELCOME: return sizeof(cykwin_ev_welcome_t);
    case CYKWIN_EV_ERROR: return sizeof(cykwin_ev_error_t);
    case CYKWIN_EV_RELEASE: return sizeof(cykwin_ev_release_t);
    case CYKWIN_EV_CONFIGURE: return sizeof(cykwin_ev_configure_t);
    case CYKWIN_EV_CLOSE: return sizeof(cykwin_header_t);
    case CYKWIN_EV_FOCUS: return sizeof(cykwin_ev_focus_t);
    case CYKWIN_EV_POINTER: return sizeof(cykwin_ev_pointer_t);
    case CYKWIN_EV_KEY: return sizeof(cykwin_ev_key_t);
    case CYKWIN_EV_CAPTURE_DONE: return sizeof(cykwin_ev_capture_done_t);
    case CYKWIN_EV_WINDOW_INFO: return sizeof(cykwin_ev_window_info_t);
    case CYKWIN_EV_CLIPBOARD: return sizeof(cykwin_ev_clipboard_t);
    case CYKWIN_EV_CLIPBOARD_CHANGED: return sizeof(cykwin_header_t);
    case CYKWIN_EV_MENU: return sizeof(cykwin_ev_menu_t);
    case CYKWIN_EV_MENU_COMMAND: return sizeof(cykwin_ev_menu_command_t);
    }
    return 0;
}

/* Reads one message, waiting up to timeout_ms. Internal ones are handled,
 * the others queued. Returns 1 when a message arrived, 0 on timeout, -1 on
 * failure. */
static int receive(cykwin_conn_t* c, int timeout_ms) {
    if (c->dead) {
        errno = EPIPE;
        return -1;
    }
    struct pollfd p = { c->fd, POLLIN, 0 };
    int r = poll(&p, 1, timeout_ms);
    if (r < 0) return -1;
    if (r == 0) return 0;
    raw_message_t msg;
    ssize_t n = recv(c->fd, msg.data, sizeof(msg.data), 0);
    if (n <= 0) {
        if (n < 0 && errno == EINTR) return 1;
        c->dead = 1;
        errno = EPIPE;
        return -1;
    }
    const cykwin_header_t* h = (const cykwin_header_t*)msg.data;
    if ((size_t)n < sizeof(*h) || h->size != (size_t)n || expected_size(h->type) != (size_t)n) return 1; /* ignore */
    if (handle_internal(c, msg.data)) return 1;
    if (c->queue_count == QUEUE_MAX) {
        /* The program is not reading events: drop the oldest. */
        c->queue_head = (c->queue_head + 1) % QUEUE_MAX;
        c->queue_count--;
    }
    memcpy(&c->queue[(c->queue_head + c->queue_count) % QUEUE_MAX], &msg, sizeof(msg));
    c->queue_count++;
    return 1;
}

/* Waits until *flag is set by incoming messages. */
static int wait_for(cykwin_conn_t* c, int* flag, int timeout_ms) {
    unsigned int end = now_ms() + (unsigned int)timeout_ms;
    while (!*flag) {
        int left = timeout_ms < 0 ? -1 : (int)(end - now_ms());
        if (timeout_ms >= 0 && left <= 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (receive(c, left) < 0) return -1;
    }
    return 0;
}

/* ---- Connection --------------------------------------------------------- */

cykwin_conn_t* cykwin_connect(const char* name) {
    const char* path = getenv("CYKWS_SOCKET");
    if (!path || !*path) path = CYKWIN_SOCKET_PATH;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return 0;
    }
    strcpy(addr.sun_path, path);
    cykwin_conn_t* c = (cykwin_conn_t*)calloc(1, sizeof(*c));
    if (c) c->queue = (raw_message_t*)malloc(sizeof(raw_message_t) * QUEUE_MAX);
    if (!c || !c->queue) {
        if (c) free(c);
        errno = ENOMEM;
        return 0;
    }
    c->fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (c->fd < 0 || connect(c->fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        int e = errno;
        if (c->fd >= 0) close(c->fd);
        free(c->queue);
        free(c);
        errno = e;
        return 0;
    }
    fcntl(c->fd, F_SETFD, FD_CLOEXEC);
    c->next_id = 1;
    cykwin_req_hello_t hello;
    memset(&hello, 0, sizeof(hello));
    hello.version = CYKWIN_PROTOCOL_VERSION;
    strncpy(hello.name, name ? name : "", sizeof(hello.name) - 1);
    if (send_message(c, &hello, CYKWIN_REQ_HELLO, sizeof(hello), 0, -1) < 0 ||
        wait_for(c, &c->welcomed, 5000) < 0) {
        int e = errno;
        close(c->fd);
        free(c->queue);
        free(c);
        errno = e;
        return 0;
    }
    return c;
}

static void free_buffer(buffer_t* b) {
    gfx_surface_destroy(b->surface);
    if (b->map) munmap(b->map, b->size);
    if (b->fd >= 0) close(b->fd);
    memset(b, 0, sizeof(*b));
    b->fd = -1;
}

static void free_window(cykwin_window_t* w) {
    for (int i = 0; i < 2; i++) free_buffer(&w->buf[i]);
    free(w);
}

void cykwin_disconnect(cykwin_conn_t* c) {
    if (!c) return;
    close(c->fd);
    while (c->windows) {
        cykwin_window_t* w = c->windows;
        c->windows = w->next;
        free_window(w);
    }
    free(c->queue);
    free(c);
}

int cykwin_fd(const cykwin_conn_t* c) { return c->fd; }
int cykwin_screen_width(const cykwin_conn_t* c) { return c->screen_width; }
int cykwin_screen_height(const cykwin_conn_t* c) { return c->screen_height; }

/* ---- Windows ------------------------------------------------------------ */

static void copy_title(char* dst, const char* title) {
    memset(dst, 0, CYKWIN_TITLE_MAX);
    if (!title) return;
    size_t n = strlen(title);
    if (n > CYKWIN_TITLE_MAX - 1) {
        n = CYKWIN_TITLE_MAX - 1;
        while (n > 0 && ((unsigned char)title[n] & 0xC0) == 0x80) n--; /* whole characters only */
    }
    memcpy(dst, title, n);
}

static int valid_size(int width, int height) {
    return width > 0 && height > 0 && width <= CYKWIN_SIZE_MAX && height <= CYKWIN_SIZE_MAX;
}

cykwin_window_t* cykwin_window_create(cykwin_conn_t* c, const char* title, int x, int y, int width, int height,
                                      unsigned int flags) {
    if (!valid_size(width, height)) {
        errno = EINVAL;
        return 0;
    }
    cykwin_window_t* w = (cykwin_window_t*)calloc(1, sizeof(*w));
    if (!w) {
        errno = ENOMEM;
        return 0;
    }
    w->conn = c;
    w->id = c->next_id++;
    w->width = width;
    w->height = height;
    w->buf[0].fd = w->buf[1].fd = -1;
    w->stale_count = -1;
    cykwin_req_create_t m;
    memset(&m, 0, sizeof(m));
    m.x = x;
    m.y = y;
    m.width = (uint32_t)width;
    m.height = (uint32_t)height;
    m.flags = flags;
    copy_title(m.title, title);
    if (send_message(c, &m, CYKWIN_REQ_CREATE, sizeof(m), w->id, -1) < 0) {
        free(w);
        return 0;
    }
    w->next = c->windows;
    c->windows = w;
    return w;
}

void cykwin_window_destroy(cykwin_window_t* w) {
    if (!w) return;
    cykwin_conn_t* c = w->conn;
    cykwin_header_t m;
    send_message(c, &m, CYKWIN_REQ_DESTROY, sizeof(m), w->id, -1);
    for (cykwin_window_t** p = &c->windows; *p; p = &(*p)->next)
        if (*p == w) {
            *p = w->next;
            break;
        }
    /* Forget queued events for it. */
    int kept = 0;
    for (int i = 0; i < c->queue_count; i++) {
        raw_message_t* q = &c->queue[(c->queue_head + i) % QUEUE_MAX];
        if (((cykwin_header_t*)q->data)->window != w->id) {
            if (kept != i) memcpy(&c->queue[(c->queue_head + kept) % QUEUE_MAX], q, sizeof(*q));
            kept++;
        }
    }
    c->queue_count = kept;
    free_window(w);
}

/* Makes buffer b the window's size, telling the server about it. */
static int allocate_buffer(cykwin_window_t* w, buffer_t* b) {
    cykwin_conn_t* c = w->conn;
    if (b->id) {
        cykwin_req_buffer_destroy_t d;
        d.buffer = b->id;
        send_message(c, &d, CYKWIN_REQ_BUFFER_DESTROY, sizeof(d), w->id, -1);
        free_buffer(b);
    }
    size_t size = (size_t)w->width * (size_t)w->height * 4;
    b->fd = memfd_create("cykwin-buffer", MFD_CLOEXEC);
    if (b->fd < 0) return -1;
    if (ftruncate(b->fd, (off_t)size) < 0) goto fail;
    b->map = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
    if (b->map == MAP_FAILED) {
        b->map = 0;
        goto fail;
    }
    b->size = size;
    b->surface = gfx_surface_wrap(b->map, w->width, w->height, w->width * 4, 0);
    if (!b->surface) goto fail;
    b->id = c->next_id++;
    cykwin_req_buffer_create_t m;
    memset(&m, 0, sizeof(m));
    m.buffer = b->id;
    m.width = (uint32_t)w->width;
    m.height = (uint32_t)w->height;
    m.stride = (uint32_t)w->width;
    if (send_message(c, &m, CYKWIN_REQ_BUFFER_CREATE, sizeof(m), w->id, b->fd) < 0) goto fail;
    return 0;
fail: {
    int e = errno;
    free_buffer(b);
    errno = e ? e : ENOMEM;
    return -1;
}
}

gfx_surface_t* cykwin_window_surface(cykwin_window_t* w) {
    buffer_t* b = &w->buf[w->back];
    buffer_t* front = &w->buf[1 - w->back];
    /* The server may still be showing it: wait for the release. */
    while (b->busy) {
        if (receive(w->conn, -1) < 0) return 0;
    }
    if (!b->surface || b->surface->width != w->width || b->surface->height != w->height) {
        if (allocate_buffer(w, b) < 0) return 0;
        w->stale_count = -1;
    }
    /* Bring it up to date with what was presented last. */
    if (front->surface && w->stale_count) {
        if (w->stale_count < 0) {
            gfx_blit(b->surface, 0, 0, front->surface, 0);
        } else {
            for (int i = 0; i < w->stale_count; i++)
                gfx_blit(b->surface, w->stale[i].x, w->stale[i].y, front->surface, &w->stale[i]);
        }
    }
    w->stale_count = 0;
    return b->surface;
}

int cykwin_window_present(cykwin_window_t* w, const gfx_rect_t* rects, int count) {
    buffer_t* b = &w->buf[w->back];
    if (!b->surface || b->busy || b->surface->width != w->width || b->surface->height != w->height ||
        w->stale_count) {
        if (!cykwin_window_surface(w)) return -1;
    }
    cykwin_req_commit_t m;
    memset(&m, 0, sizeof(m));
    m.buffer = b->id;
    gfx_rect_t bounds = gfx_rect(0, 0, w->width, w->height);
    int n = 0;
    if (count > 0 && count <= CYKWIN_COMMIT_RECTS) {
        for (int i = 0; i < count; i++) {
            gfx_rect_t r;
            if (!gfx_rect_intersect(rects[i], bounds, &r)) continue;
            m.rects[n].x = r.x;
            m.rects[n].y = r.y;
            m.rects[n].w = r.w;
            m.rects[n].h = r.h;
            w->stale[n] = r;
            n++;
        }
        if (!n) return 0; /* nothing changed */
    }
    m.count = (uint32_t)n;
    if (send_message(w->conn, &m, CYKWIN_REQ_COMMIT, sizeof(m), w->id, -1) < 0) return -1;
    b->busy = 1;
    w->back = 1 - w->back;
    /* The other buffer lacks exactly what this frame changed. */
    w->stale_count = n ? n : -1;
    return 0;
}

int cykwin_window_resize(cykwin_window_t* w, int width, int height) {
    if (!valid_size(width, height)) {
        errno = EINVAL;
        return -1;
    }
    w->width = width;
    w->height = height;
    return 0;
}

int cykwin_window_set_title(cykwin_window_t* w, const char* title) {
    cykwin_req_set_title_t m;
    copy_title(m.title, title);
    return send_message(w->conn, &m, CYKWIN_REQ_SET_TITLE, sizeof(m), w->id, -1);
}

int cykwin_window_move(cykwin_window_t* w, int x, int y) {
    cykwin_req_move_t m;
    m.x = x;
    m.y = y;
    return send_message(w->conn, &m, CYKWIN_REQ_MOVE, sizeof(m), w->id, -1);
}

int cykwin_window_set_size_limits(cykwin_window_t* w, int min_width, int min_height, int max_width, int max_height) {
    cykwin_req_set_size_limits_t m;
    m.min_width = min_width > 0 ? (uint32_t)min_width : 0;
    m.min_height = min_height > 0 ? (uint32_t)min_height : 0;
    m.max_width = max_width > 0 ? (uint32_t)max_width : 0;
    m.max_height = max_height > 0 ? (uint32_t)max_height : 0;
    return send_message(w->conn, &m, CYKWIN_REQ_SET_SIZE_LIMITS, sizeof(m), w->id, -1);
}

int cykwin_window_set_cursor(cykwin_window_t* w, int cursor) {
    cykwin_req_set_cursor_t m;
    m.cursor = (uint32_t)cursor;
    return send_message(w->conn, &m, CYKWIN_REQ_SET_CURSOR, sizeof(m), w->id, -1);
}

int cykwin_window_set_state(cykwin_window_t* w, unsigned int state) {
    cykwin_req_set_state_t m;
    m.state = state;
    return send_message(w->conn, &m, CYKWIN_REQ_SET_STATE, sizeof(m), w->id, -1);
}

int cykwin_subscribe(cykwin_conn_t* c) {
    cykwin_header_t m;
    return send_message(c, &m, CYKWIN_REQ_SUBSCRIBE, sizeof(m), 0, -1);
}

int cykwin_window_action(cykwin_conn_t* c, uint32_t serial, unsigned int action) {
    cykwin_req_window_action_t m;
    m.serial = serial;
    m.action = action;
    return send_message(c, &m, CYKWIN_REQ_WINDOW_ACTION, sizeof(m), 0, -1);
}

int cykwin_set_wallpaper(cykwin_conn_t* c, const char* path) {
    cykwin_req_set_wallpaper_t m;
    memset(m.path, 0, sizeof(m.path));
    if (!path || strlen(path) >= sizeof(m.path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(m.path, path);
    return send_message(c, &m, CYKWIN_REQ_SET_WALLPAPER, sizeof(m), 0, -1);
}

int cykwin_window_width(const cykwin_window_t* w) { return w->width; }
int cykwin_window_height(const cykwin_window_t* w) { return w->height; }
void cykwin_window_set_user_data(cykwin_window_t* w, void* data) { w->user = data; }
void* cykwin_window_user_data(const cykwin_window_t* w) { return w->user; }

int cykwin_clipboard_set(cykwin_conn_t* c, const char* text, size_t length) {
    if (!text) length = 0;
    if (length > CYKWIN_CLIPBOARD_MAX) {
        errno = E2BIG;
        return -1;
    }
    int fd = memfd_create("cykwin-clipboard", MFD_CLOEXEC);
    if (fd < 0) return -1;
    int r = -1;
    if (ftruncate(fd, (off_t)length) == 0) {
        void* map = length ? mmap(0, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : 0;
        if (map != MAP_FAILED) {
            if (length) {
                memcpy(map, text, length);
                munmap(map, length);
            }
            cykwin_req_set_clipboard_t m;
            m.length = (uint32_t)length;
            r = send_message(c, &m, CYKWIN_REQ_SET_CLIPBOARD, sizeof(m), 0, fd);
        }
    }
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

char* cykwin_clipboard_get(cykwin_conn_t* c, size_t* length) {
    int fd = memfd_create("cykwin-clipboard", MFD_CLOEXEC);
    if (fd < 0) return 0;
    char* out = 0;
    cykwin_req_get_clipboard_t m;
    m.serial = ++c->clipboard_serial;
    c->clipboard_done = 0;
    if (send_message(c, &m, CYKWIN_REQ_GET_CLIPBOARD, sizeof(m), 0, fd) == 0 &&
        wait_for(c, &c->clipboard_done, 5000) == 0) {
        size_t n = c->clipboard_length;
        if (c->clipboard_status < 0) {
            errno = -c->clipboard_status;
        } else if ((out = (char*)malloc(n + 1))) {
            if (n) {
                void* map = mmap(0, n, PROT_READ, MAP_SHARED, fd, 0);
                if (map == MAP_FAILED) {
                    free(out);
                    out = 0;
                } else {
                    memcpy(out, map, n);
                    munmap(map, n);
                }
            }
            if (out) {
                out[n] = 0;
                if (length) *length = n;
            }
        } else {
            errno = ENOMEM;
        }
    }
    int e = errno;
    close(fd);
    errno = e;
    return out;
}

/* ---- Application menus -------------------------------------------------- */

/* Appends `text` with tabs and newlines turned into spaces. */
static size_t menu_put(char* out, size_t at, const char* text) {
    for (; text && *text; text++) {
        if (out) out[at] = (*text == '\t' || *text == '\n' || *text == '\r') ? ' ' : *text;
        at++;
    }
    return at;
}

/* The wire text of a menu (cykwin_protocol.h); `out` NULL measures it. */
static size_t menu_format(char* out, const cykwin_menu_item_t* items, int count) {
    size_t at = 0;
    for (int i = 0; i < count; i++) {
        const cykwin_menu_item_t* it = &items[i];
        char number[16], flags[4];
        int f = 0;
        if (it->flags & CYKWIN_MENU_DISABLED) flags[f++] = 'd';
        if (it->flags & CYKWIN_MENU_CHECKED) flags[f++] = 'c';
        if (it->flags & CYKWIN_MENU_SEPARATOR) flags[f++] = 's';
        if (!f) flags[f++] = '-';
        flags[f] = 0;
        snprintf(number, sizeof(number), "%u", it->id);
        at = menu_put(out, at, it->menu ? it->menu : "");
        if (out) out[at] = '\t';
        at = menu_put(out, at + 1, number);
        if (out) out[at] = '\t';
        at = menu_put(out, at + 1, flags);
        if (out) out[at] = '\t';
        at = menu_put(out, at + 1, it->label);
        if (out) out[at] = '\t';
        at = menu_put(out, at + 1, it->shortcut);
        if (out) out[at] = '\n';
        at++;
    }
    return at;
}

int cykwin_window_set_menu(cykwin_window_t* w, const cykwin_menu_item_t* items, int count) {
    if (count < 0 || (count && !items)) {
        errno = EINVAL;
        return -1;
    }
    size_t length = menu_format(0, items, count);
    if (length > CYKWIN_MENU_MAX) {
        errno = E2BIG;
        return -1;
    }
    int fd = memfd_create("cykwin-menu", MFD_CLOEXEC);
    if (fd < 0) return -1;
    int r = -1;
    if (ftruncate(fd, (off_t)length) == 0) {
        void* map = length ? mmap(0, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : 0;
        if (map != MAP_FAILED) {
            if (length) {
                menu_format((char*)map, items, count);
                munmap(map, length);
            }
            cykwin_req_set_menu_t m;
            m.length = (uint32_t)length;
            r = send_message(w->conn, &m, CYKWIN_REQ_SET_MENU, sizeof(m), w->id, fd);
        }
    }
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

/* Splits the wire text in place into items pointing into it. */
static int menu_parse(char* text, size_t length, cykwin_menu_item_t* items) {
    int count = 0;
    size_t at = 0;
    while (at < length) {
        char* line = text + at;
        char* end = memchr(line, '\n', length - at);
        if (!end) end = text + length;   /* the block has a spare byte for the NUL */
        *end = 0;
        at = (size_t)(end - text) + 1;
        char* field[5] = { line, 0, 0, 0, 0 };
        for (int f = 1; f < 5; f++) {
            char* tab = field[f - 1] ? strchr(field[f - 1], '\t') : 0;
            if (!tab) break;
            *tab = 0;
            field[f] = tab + 1;
        }
        if (!field[2]) continue;   /* malformed: skipped */
        cykwin_menu_item_t* it = &items[count++];
        it->menu = field[0];
        it->id = (unsigned int)strtoul(field[1], 0, 10);
        it->flags = 0;
        if (strchr(field[2], 'd')) it->flags |= CYKWIN_MENU_DISABLED;
        if (strchr(field[2], 'c')) it->flags |= CYKWIN_MENU_CHECKED;
        if (strchr(field[2], 's')) it->flags |= CYKWIN_MENU_SEPARATOR;
        it->label = field[3] ? field[3] : "";
        it->shortcut = field[4] && field[4][0] ? field[4] : 0;
    }
    return count;
}

cykwin_menu_item_t* cykwin_menu_get(cykwin_conn_t* c, uint32_t serial, int* count) {
    int fd = memfd_create("cykwin-menu", MFD_CLOEXEC);
    if (fd < 0) return 0;
    cykwin_menu_item_t* out = 0;
    cykwin_req_get_menu_t m;
    m.window_serial = serial;
    m.serial = ++c->menu_serial;
    c->menu_done = 0;
    if (send_message(c, &m, CYKWIN_REQ_GET_MENU, sizeof(m), 0, fd) == 0 &&
        wait_for(c, &c->menu_done, 5000) == 0) {
        size_t n = c->menu_length;
        size_t lines = 0;
        if (c->menu_status < 0) {
            errno = -c->menu_status;
        } else {
            void* map = n ? mmap(0, n, PROT_READ, MAP_SHARED, fd, 0) : 0;
            if (map == MAP_FAILED) {
                map = 0;
                n = 0;
            }
            for (size_t i = 0; i < n; i++)
                if (((const char*)map)[i] == '\n') lines++;
            lines++;   /* a last line without a newline */
            /* items first, then the text they point into */
            out = (cykwin_menu_item_t*)malloc(lines * sizeof(cykwin_menu_item_t) + n + 1);
            if (out) {
                char* text = (char*)(out + lines);
                if (n) memcpy(text, map, n);
                text[n] = 0;
                *count = menu_parse(text, n, out);
            } else {
                errno = ENOMEM;
            }
            if (map) munmap(map, c->menu_length);
        }
    }
    int e = errno;
    close(fd);
    errno = e;
    return out;
}

int cykwin_menu_activate(cykwin_conn_t* c, uint32_t serial, unsigned int id) {
    cykwin_req_menu_activate_t m;
    m.window_serial = serial;
    m.item = id;
    return send_message(c, &m, CYKWIN_REQ_MENU_ACTIVATE, sizeof(m), 0, -1);
}

gfx_surface_t* cykwin_capture(cykwin_conn_t* c, gfx_rect_t area) {
    if (!valid_size(area.w, area.h)) {
        errno = EINVAL;
        return 0;
    }
    size_t size = (size_t)area.w * (size_t)area.h * 4;
    int fd = memfd_create("cykwin-capture", MFD_CLOEXEC);
    if (fd < 0) return 0;
    gfx_surface_t* out = 0;
    void* map = MAP_FAILED;
    if (ftruncate(fd, (off_t)size) == 0) {
        cykwin_req_capture_t m;
        memset(&m, 0, sizeof(m));
        m.area.x = area.x;
        m.area.y = area.y;
        m.area.w = area.w;
        m.area.h = area.h;
        m.serial = ++c->capture_serial;
        c->capture_done = 0;
        if (send_message(c, &m, CYKWIN_REQ_CAPTURE, sizeof(m), 0, fd) == 0 &&
            wait_for(c, &c->capture_done, 5000) == 0) {
            if (c->capture_status < 0) errno = -c->capture_status;
            else map = mmap(0, size, PROT_READ, MAP_SHARED, fd, 0);
        }
    }
    if (map != MAP_FAILED) {
        out = gfx_surface_create(area.w, area.h);
        if (out) memcpy(out->pixels, map, size);
        munmap(map, size);
    }
    int e = errno;
    close(fd);
    errno = e;
    return out;
}

/* ---- Events ------------------------------------------------------------- */

/* Fills *ev from a queued message; 0 if it is not for the program. */
static int translate(cykwin_conn_t* c, const uint8_t* data, cykwin_event_t* ev) {
    const cykwin_header_t* h = (const cykwin_header_t*)data;
    memset(ev, 0, sizeof(*ev));
    ev->window = find_window(c, h->window);
    /* Events for a window destroyed meanwhile are dropped; errors are not
     * (they may be about an id the server never knew). */
    if (h->window && !ev->window && h->type != CYKWIN_EV_ERROR) return 0;
    switch (h->type) {
    case CYKWIN_EV_CLIPBOARD_CHANGED: ev->type = CYKWIN_EVENT_CLIPBOARD_CHANGED; return 1;
    case CYKWIN_EV_ERROR: {
        const cykwin_ev_error_t* m = (const cykwin_ev_error_t*)data;
        ev->type = CYKWIN_EVENT_ERROR;
        ev->value = (int)m->code;
        memcpy(ev->message, m->message, sizeof(ev->message));
        ev->message[sizeof(ev->message) - 1] = 0;
        return 1;
    }
    case CYKWIN_EV_CONFIGURE: {
        const cykwin_ev_configure_t* m = (const cykwin_ev_configure_t*)data;
        ev->type = CYKWIN_EVENT_CONFIGURE;
        ev->x = m->x;
        ev->y = m->y;
        ev->width = (int)m->width;
        ev->height = (int)m->height;
        ev->state = m->state;
        return ev->window != 0;
    }
    case CYKWIN_EV_WINDOW_INFO: {
        const cykwin_ev_window_info_t* m = (const cykwin_ev_window_info_t*)data;
        ev->type = CYKWIN_EVENT_WINDOW_INFO;
        ev->serial = m->serial;
        ev->state = m->state;
        ev->removed = (int)m->removed;
        ev->menu_version = m->menu_version;
        memcpy(ev->message, m->title, sizeof(m->title) < sizeof(ev->message) ? sizeof(m->title) : sizeof(ev->message));
        ev->message[sizeof(ev->message) - 1] = 0;
        return 1;
    }
    case CYKWIN_EV_CLOSE:
        ev->type = CYKWIN_EVENT_CLOSE;
        return ev->window != 0;
    case CYKWIN_EV_MENU_COMMAND:
        ev->type = CYKWIN_EVENT_MENU;
        ev->value = (int)((const cykwin_ev_menu_command_t*)data)->item;
        return ev->window != 0;
    case CYKWIN_EV_FOCUS:
        ev->type = CYKWIN_EVENT_FOCUS;
        ev->focused = (int)((const cykwin_ev_focus_t*)data)->focused;
        return ev->window != 0;
    case CYKWIN_EV_POINTER: {
        const cykwin_ev_pointer_t* m = (const cykwin_ev_pointer_t*)data;
        static const int types[] = { 0, CYKWIN_EVENT_POINTER_ENTER, CYKWIN_EVENT_POINTER_LEAVE,
                                     CYKWIN_EVENT_POINTER_MOTION, CYKWIN_EVENT_BUTTON, CYKWIN_EVENT_WHEEL };
        if (m->kind < 1 || m->kind > 5 || !ev->window) return 0;
        ev->type = types[m->kind];
        ev->x = m->x;
        ev->y = m->y;
        ev->button = m->button;
        ev->value = m->value;
        ev->modifiers = m->modifiers;
        return 1;
    }
    case CYKWIN_EV_KEY: {
        const cykwin_ev_key_t* m = (const cykwin_ev_key_t*)data;
        ev->type = CYKWIN_EVENT_KEY;
        ev->key = m->code;
        ev->value = m->value;
        ev->modifiers = m->modifiers;
        ev->codepoint = m->codepoint;
        return ev->window != 0;
    }
    }
    return 0;
}

int cykwin_pending(const cykwin_conn_t* c) { return c->queue_count > 0; }

int cykwin_next_event(cykwin_conn_t* c, cykwin_event_t* ev, int timeout_ms) {
    unsigned int end = now_ms() + (unsigned int)(timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        while (c->queue_count) {
            raw_message_t* q = &c->queue[c->queue_head];
            c->queue_head = (c->queue_head + 1) % QUEUE_MAX;
            c->queue_count--;
            if (translate(c, q->data, ev)) return 1;
        }
        int left = timeout_ms < 0 ? -1 : timeout_ms == 0 ? 0 : (int)(end - now_ms());
        if (timeout_ms > 0 && left <= 0) return 0;
        int r = receive(c, left);
        if (r < 0) return -1;
        if (r == 0) return 0;
    }
}
