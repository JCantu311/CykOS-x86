/* cykws client connections: accepting, reading requests, sending events. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "server.h"

/* The client's user, from the connection, and whether it is trusted: the
 * screen and the other programs' windows are the user's, so only programs of
 * the same user (or root) may capture the screen, watch and act on windows,
 * or set the wallpaper. (The kernel keeps one user identity for the whole
 * system today, so every client is trusted until it keeps one per process.) */
static void client_identify(client_t* c) {
    struct ucred cred;
    socklen_t len = sizeof(cred);
    c->trusted = 0;
    c->uid = (uid_t)-1;
    c->gid = (gid_t)-1;
    if (getsockopt(c->fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0 || len < sizeof(cred)) return;
    c->uid = cred.uid;
    c->gid = cred.gid;
    c->trusted = cred.uid == 0 || cred.uid == getuid();
}

/* Whether the client may read the file at path (the server may be able to
 * when it may not). */
static int client_may_read(const client_t* c, const char* path) {
    struct stat st;
    if (stat(path, &st) < 0) return 1; /* fails later anyway */
    if (c->uid == 0) return 1;
    if (c->uid == st.st_uid) return (st.st_mode & S_IRUSR) != 0;
    if (c->gid == st.st_gid) return (st.st_mode & S_IRGRP) != 0;
    return (st.st_mode & S_IROTH) != 0;
}

#define MAX_FDS_PER_MESSAGE 4

int client_listen(server_t* s) {
    const char* path = getenv("CYKWS_SOCKET");
    if (!path || !*path) path = CYKWIN_SOCKET_PATH;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(addr.sun_path, path);
    s->listen_fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (s->listen_fd < 0) return -1;
    if (bind(s->listen_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0 || listen(s->listen_fd, 16) < 0) {
        int e = errno;
        close(s->listen_fd);
        s->listen_fd = -1;
        errno = e;
        return -1;
    }
    fcntl(s->listen_fd, F_SETFL, fcntl(s->listen_fd, F_GETFL) | O_NONBLOCK);
    fcntl(s->listen_fd, F_SETFD, FD_CLOEXEC);
    return 0;
}

void client_accept(server_t* s) {
    for (;;) {
        int fd = accept(s->listen_fd, 0, 0);
        if (fd < 0) return;
        int slot = 0;
        while (slot < MAX_CLIENTS && s->clients[slot]) slot++;
        client_t* c = slot < MAX_CLIENTS ? (client_t*)calloc(1, sizeof(client_t)) : 0;
        if (!c) {
            close(fd); /* full: the client sees the connection end */
            continue;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        c->fd = fd;
        client_identify(c);
        s->clients[slot] = c;
    }
}

void client_send(client_t* c, void* event, uint16_t type, size_t size, uint32_t window) {
    if (c->dead) return;
    cykwin_header_t* h = (cykwin_header_t*)event;
    h->type = type;
    h->size = (uint16_t)size;
    h->window = window;
    ssize_t n;
    do {
        n = send(c->fd, event, size, 0);
    } while (n < 0 && errno == EINTR);
    /* A client that lets 64 KiB of events pile up is not listening. */
    if (n != (ssize_t)size) c->dead = 1;
}

static void send_error(client_t* c, uint32_t window, uint32_t code, const char* message) {
    cykwin_ev_error_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.code = code;
    strncpy(ev.message, message, sizeof(ev.message) - 1);
    client_send(c, &ev, CYKWIN_EV_ERROR, sizeof(ev), window);
}

static void protocol_error(client_t* c, const char* message) {
    send_error(c, 0, CYKWIN_ERROR_PROTOCOL, message);
    c->dead = 1;
}

void client_disconnect(server_t* s, client_t* c) {
    c->dead = 1; /* nothing more is sent to it */
    for (int i = s->window_count - 1; i >= 0; i--)
        if (s->stack[i]->client == c) window_destroy(s, s->stack[i]);
    close(c->fd);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (s->clients[i] == c) s->clients[i] = 0;
    free(c);
}

/* ---- Requests ----------------------------------------------------------- */

static size_t request_size(uint16_t type) {
    switch (type) {
    case CYKWIN_REQ_HELLO: return sizeof(cykwin_req_hello_t);
    case CYKWIN_REQ_CREATE: return sizeof(cykwin_req_create_t);
    case CYKWIN_REQ_DESTROY: return sizeof(cykwin_header_t);
    case CYKWIN_REQ_BUFFER_CREATE: return sizeof(cykwin_req_buffer_create_t);
    case CYKWIN_REQ_BUFFER_DESTROY: return sizeof(cykwin_req_buffer_destroy_t);
    case CYKWIN_REQ_COMMIT: return sizeof(cykwin_req_commit_t);
    case CYKWIN_REQ_SET_TITLE: return sizeof(cykwin_req_set_title_t);
    case CYKWIN_REQ_MOVE: return sizeof(cykwin_req_move_t);
    case CYKWIN_REQ_CAPTURE: return sizeof(cykwin_req_capture_t);
    case CYKWIN_REQ_SET_SIZE_LIMITS: return sizeof(cykwin_req_set_size_limits_t);
    case CYKWIN_REQ_SET_CURSOR: return sizeof(cykwin_req_set_cursor_t);
    case CYKWIN_REQ_SET_STATE: return sizeof(cykwin_req_set_state_t);
    case CYKWIN_REQ_SUBSCRIBE: return sizeof(cykwin_header_t);
    case CYKWIN_REQ_WINDOW_ACTION: return sizeof(cykwin_req_window_action_t);
    case CYKWIN_REQ_SET_WALLPAPER: return sizeof(cykwin_req_set_wallpaper_t);
    case CYKWIN_REQ_SET_CLIPBOARD: return sizeof(cykwin_req_set_clipboard_t);
    case CYKWIN_REQ_GET_CLIPBOARD: return sizeof(cykwin_req_get_clipboard_t);
    case CYKWIN_REQ_SET_MENU: return sizeof(cykwin_req_set_menu_t);
    case CYKWIN_REQ_GET_MENU: return sizeof(cykwin_req_get_menu_t);
    case CYKWIN_REQ_MENU_ACTIVATE: return sizeof(cykwin_req_menu_activate_t);
    }
    return 0;
}

static int takes_fd(uint16_t type) {
    return type == CYKWIN_REQ_BUFFER_CREATE || type == CYKWIN_REQ_CAPTURE || type == CYKWIN_REQ_SET_CLIPBOARD ||
           type == CYKWIN_REQ_GET_CLIPBOARD || type == CYKWIN_REQ_SET_MENU || type == CYKWIN_REQ_GET_MENU;
}

static wbuffer_t* find_buffer(window_t* w, uint32_t id) {
    for (int i = 0; i < WINDOW_BUFFERS; i++)
        if (w->buffers[i].id == id) return &w->buffers[i];
    return 0;
}

/* Maps `fd` read-only when it holds at least `bytes`; NULL otherwise. */
static void* map_fd(int fd, size_t bytes, int writable) {
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < 0 || (size_t)st.st_size < bytes) return 0;
    void* p = mmap(0, bytes, writable ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, 0);
    return p == MAP_FAILED ? 0 : p;
}

static void handle_create(server_t* s, client_t* c, const cykwin_req_create_t* m) {
    uint32_t id = m->h.window;
    if (!id || window_find(s, c, id)) {
        send_error(c, id, CYKWIN_ERROR_BAD_ID, "window id is 0 or in use");
        return;
    }
    if (!m->width || !m->height || m->width > CYKWIN_SIZE_MAX || m->height > CYKWIN_SIZE_MAX) {
        send_error(c, id, CYKWIN_ERROR_BAD_BUFFER, "bad window size");
        return;
    }
    if (!window_create(s, c, id, m)) send_error(c, id, CYKWIN_ERROR_NO_MEMORY, "too many windows");
}

static void handle_buffer_create(server_t* s, client_t* c, window_t* w, const cykwin_req_buffer_create_t* m, int fd) {
    (void)s;
    wbuffer_t* slot = 0;
    for (int i = 0; i < WINDOW_BUFFERS && !slot; i++)
        if (!w->buffers[i].id) slot = &w->buffers[i];
    if (!m->buffer || find_buffer(w, m->buffer) || !slot) {
        send_error(c, w->id, CYKWIN_ERROR_BAD_ID, "buffer id is 0 or in use, or too many buffers");
        return;
    }
    if (!m->width || !m->height || m->width > CYKWIN_SIZE_MAX || m->height > CYKWIN_SIZE_MAX ||
        m->stride < m->width || m->stride > CYKWIN_SIZE_MAX * 2) {
        send_error(c, w->id, CYKWIN_ERROR_BAD_BUFFER, "bad buffer size");
        return;
    }
    size_t bytes = (size_t)m->stride * m->height * 4;
    void* map = map_fd(fd, bytes, 0);
    if (!map) {
        send_error(c, w->id, CYKWIN_ERROR_BAD_BUFFER, "buffer memory is too small or not shareable");
        return;
    }
    gfx_surface_t* surface = gfx_surface_wrap(map, (int)m->width, (int)m->height, (int)m->stride * 4,
                                              (w->flags & CYKWIN_WINDOW_OPAQUE) ? GFX_SURFACE_OPAQUE : 0);
    if (!surface) {
        munmap(map, bytes);
        send_error(c, w->id, CYKWIN_ERROR_NO_MEMORY, "out of memory");
        return;
    }
    slot->id = m->buffer;
    slot->map = map;
    slot->map_size = bytes;
    slot->surface = surface;
    slot->destroyed = 0;
}

static void handle_buffer_destroy(window_t* w, const cykwin_req_buffer_destroy_t* m) {
    wbuffer_t* b = find_buffer(w, m->buffer);
    if (!b) return;
    if (w->current >= 0 && &w->buffers[w->current] == b) b->destroyed = 1; /* freed when replaced */
    else window_free_buffer(b);
}

static void handle_commit(server_t* s, client_t* c, window_t* w, const cykwin_req_commit_t* m) {
    wbuffer_t* b = find_buffer(w, m->buffer);
    if (!b || b->destroyed) {
        send_error(c, w->id, CYKWIN_ERROR_BAD_ID, "commit of an unknown buffer");
        return;
    }
    int index = (int)(b - w->buffers);
    gfx_rect_t old = window_rect(w);
    gfx_rect_t old_bounds = window_bounds(w);
    int was_mapped = w->mapped;
    if (w->current >= 0 && w->current != index) {
        wbuffer_t* prev = &w->buffers[w->current];
        cykwin_ev_release_t rel;
        rel.buffer = prev->id;
        if (prev->destroyed) window_free_buffer(prev);
        else client_send(c, &rel, CYKWIN_EV_RELEASE, sizeof(rel), w->id);
    }
    w->current = index;
    w->width = b->surface->width;
    w->height = b->surface->height;
    w->mapped = 1;
    window_committed(s, w, was_mapped ? old : gfx_rect(0, 0, 0, 0));
    if (!window_visible(w)) {
        /* minimised: nothing to draw */
    } else if (!was_mapped || old.x != w->x || old.y != w->y || old.w != w->width || old.h != w->height) {
        if (was_mapped) compositor_damage(s, old_bounds);
        window_damage(s, w);
    } else if (m->count == 0 || m->count > CYKWIN_COMMIT_RECTS) {
        compositor_damage(s, window_rect(w));
    } else {
        for (uint32_t i = 0; i < m->count; i++) {
            gfx_rect_t r = gfx_rect(m->rects[i].x, m->rects[i].y, m->rects[i].w, m->rects[i].h);
            if (gfx_rect_intersect(r, gfx_rect(0, 0, w->width, w->height), &r))
                compositor_damage(s, gfx_rect(r.x + w->x, r.y + w->y, r.w, r.h));
        }
    }
    if (!was_mapped) {
        if (w->layer != LAYER_DOCK) input_focus(s, w);
        window_announce(s, w, 0);
    }
    if (!was_mapped || old.w != w->width || old.h != w->height || old.x != w->x || old.y != w->y)
        input_update_pointer(s);
}

static void handle_set_state(server_t* s, window_t* w, uint32_t state) {
    if (state & CYKWIN_STATE_MINIMISED) {
        window_set_minimised(s, w, 1);
        return;
    }
    window_set_maximised(s, w, (state & CYKWIN_STATE_MAXIMISED) != 0);
    if (w->minimised) window_activate(s, w);
}

static void handle_window_action(server_t* s, const cykwin_req_window_action_t* m) {
    window_t* w = window_by_serial(s, m->serial);
    if (!w) return; /* gone already: not an error */
    switch (m->action) {
    case CYKWIN_ACTION_ACTIVATE: window_activate(s, w); break;
    case CYKWIN_ACTION_MINIMISE: window_set_minimised(s, w, 1); break;
    case CYKWIN_ACTION_CLOSE: window_request_close(w); break;
    }
}

static void handle_capture(server_t* s, client_t* c, const cykwin_req_capture_t* m, int fd) {
    cykwin_ev_capture_done_t done;
    done.serial = m->serial;
    done.status = 0;
    gfx_rect_t area = gfx_rect(m->area.x, m->area.y, m->area.w, m->area.h);
    if (area.w <= 0 || area.h <= 0 || area.w > CYKWIN_SIZE_MAX || area.h > CYKWIN_SIZE_MAX) {
        done.status = -EINVAL;
    } else {
        size_t bytes = (size_t)area.w * (size_t)area.h * 4;
        void* map = map_fd(fd, bytes, 1);
        if (!map) {
            done.status = -EINVAL;
        } else {
            compositor_repaint(s); /* the back buffer must be current */
            gfx_surface_t* out = gfx_surface_wrap(map, area.w, area.h, area.w * 4, 0);
            if (out) {
                gfx_clear(out, GFX_TRANSPARENT);
                gfx_blit(out, -area.x, -area.y, s->back, 0);
                gfx_surface_destroy(out);
            } else {
                done.status = -ENOMEM;
            }
            munmap(map, bytes);
        }
    }
    client_send(c, &done, CYKWIN_EV_CAPTURE_DONE, sizeof(done), 0);
}

/* Keeps a copy of the text in the client's memfd. */
static void handle_set_clipboard(server_t* s, client_t* c, const cykwin_req_set_clipboard_t* m, int fd) {
    if (m->length > CYKWIN_CLIPBOARD_MAX) {
        send_error(c, 0, CYKWIN_ERROR_BAD_BUFFER, "clipboard text too long");
        return;
    }
    char* text = (char*)malloc((size_t)m->length + 1);
    if (!text) {
        send_error(c, 0, CYKWIN_ERROR_NO_MEMORY, "out of memory for the clipboard");
        return;
    }
    if (m->length) {
        void* map = map_fd(fd, m->length, 0);
        if (!map) {
            free(text);
            send_error(c, 0, CYKWIN_ERROR_BAD_BUFFER, "clipboard memfd too small");
            return;
        }
        memcpy(text, map, m->length);
        munmap(map, m->length);
    }
    text[m->length] = 0;
    free(s->clipboard);
    s->clipboard = text;
    s->clipboard_length = m->length;
    cykwin_header_t changed;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_t* o = s->clients[i];
        if (o && o != c && o->greeted && !o->dead) client_send(o, &changed, CYKWIN_EV_CLIPBOARD_CHANGED, sizeof(changed), 0);
    }
}

/* Writes the clipboard text into the client's memfd. */
static void handle_get_clipboard(server_t* s, client_t* c, const cykwin_req_get_clipboard_t* m, int fd) {
    cykwin_ev_clipboard_t ev;
    ev.serial = m->serial;
    ev.status = 0;
    ev.length = (uint32_t)s->clipboard_length;
    if (s->clipboard_length) {
        void* map = 0;
        if (ftruncate(fd, (off_t)s->clipboard_length) == 0) map = map_fd(fd, s->clipboard_length, 1);
        if (map) {
            memcpy(map, s->clipboard, s->clipboard_length);
            munmap(map, s->clipboard_length);
        } else {
            ev.status = -EINVAL;
            ev.length = 0;
        }
    }
    client_send(c, &ev, CYKWIN_EV_CLIPBOARD, sizeof(ev), 0);
}

/* Keeps a copy of the window's menu text and tells the bars. */
static void handle_set_menu(server_t* s, client_t* c, window_t* w, const cykwin_req_set_menu_t* m, int fd) {
    if (m->length > CYKWIN_MENU_MAX) {
        send_error(c, w->id, CYKWIN_ERROR_BAD_BUFFER, "menu too long");
        return;
    }
    char* text = 0;
    if (m->length) {
        void* map = map_fd(fd, m->length, 0);
        if (!map) {
            send_error(c, w->id, CYKWIN_ERROR_BAD_BUFFER, "menu memfd too small");
            return;
        }
        text = (char*)malloc(m->length);
        if (text) memcpy(text, map, m->length);
        munmap(map, m->length);
        if (!text) {
            send_error(c, w->id, CYKWIN_ERROR_NO_MEMORY, "out of memory for the menu");
            return;
        }
    }
    free(w->menu);
    w->menu = text;
    w->menu_length = m->length;
    if (++w->menu_version == 0) w->menu_version = 1;
    window_announce(s, w, 0);
}

/* Writes a window's menu into the bar's memfd. */
static void handle_get_menu(server_t* s, client_t* c, const cykwin_req_get_menu_t* m, int fd) {
    cykwin_ev_menu_t ev;
    ev.serial = m->serial;
    ev.status = 0;
    ev.length = 0;
    window_t* w = window_by_serial(s, m->window_serial);
    if (!w) {
        ev.status = -ENOENT;
    } else if (w->menu && w->menu_length) {
        void* map = 0;
        if (ftruncate(fd, (off_t)w->menu_length) == 0) map = map_fd(fd, w->menu_length, 1);
        if (map) {
            memcpy(map, w->menu, w->menu_length);
            munmap(map, w->menu_length);
            ev.length = (uint32_t)w->menu_length;
        } else {
            ev.status = -EINVAL;
        }
    }
    client_send(c, &ev, CYKWIN_EV_MENU, sizeof(ev), 0);
}

static void handle_menu_activate(server_t* s, const cykwin_req_menu_activate_t* m) {
    window_t* w = window_by_serial(s, m->window_serial);
    if (!w || !w->client || w->client->dead) return; /* gone already: not an error */
    cykwin_ev_menu_command_t ev;
    ev.item = m->item;
    client_send(w->client, &ev, CYKWIN_EV_MENU_COMMAND, sizeof(ev), w->id);
}

static void handle_request(server_t* s, client_t* c, const uint8_t* data, int fd) {
    const cykwin_header_t* h = (const cykwin_header_t*)data;
    c->requests++;
    if (!c->greeted) {
        const cykwin_req_hello_t* m = (const cykwin_req_hello_t*)data;
        if (h->type != CYKWIN_REQ_HELLO || m->version != CYKWIN_PROTOCOL_VERSION) {
            protocol_error(c, "expected HELLO with protocol version 1");
            return;
        }
        memcpy(c->name, m->name, sizeof(c->name));
        c->name[sizeof(c->name) - 1] = 0;
        c->greeted = 1;
        cykwin_ev_welcome_t ev;
        ev.version = CYKWIN_PROTOCOL_VERSION;
        ev.screen_width = (uint32_t)s->width;
        ev.screen_height = (uint32_t)s->height;
        client_send(c, &ev, CYKWIN_EV_WELCOME, sizeof(ev), 0);
        return;
    }
    if (h->type == CYKWIN_REQ_HELLO) {
        protocol_error(c, "HELLO sent twice");
        return;
    }
    if (h->type == CYKWIN_REQ_CREATE) {
        handle_create(s, c, (const cykwin_req_create_t*)data);
        return;
    }
    if (!c->trusted && (h->type == CYKWIN_REQ_CAPTURE || h->type == CYKWIN_REQ_SUBSCRIBE ||
                        h->type == CYKWIN_REQ_WINDOW_ACTION || h->type == CYKWIN_REQ_SET_WALLPAPER ||
                        h->type == CYKWIN_REQ_GET_MENU || h->type == CYKWIN_REQ_MENU_ACTIVATE)) {
        if (h->type == CYKWIN_REQ_GET_MENU) {
            cykwin_ev_menu_t denied;
            denied.serial = ((const cykwin_req_get_menu_t*)data)->serial;
            denied.status = -EPERM;
            denied.length = 0;
            client_send(c, &denied, CYKWIN_EV_MENU, sizeof(denied), 0);
        } else if (h->type == CYKWIN_REQ_CAPTURE) {
            /* the client waits for the answer */
            cykwin_ev_capture_done_t done;
            done.serial = ((const cykwin_req_capture_t*)data)->serial;
            done.status = -EPERM;
            client_send(c, &done, CYKWIN_EV_CAPTURE_DONE, sizeof(done), 0);
        } else {
            send_error(c, 0, CYKWIN_ERROR_DENIED, "only the session's user may do this");
        }
        return;
    }
    if (h->type == CYKWIN_REQ_CAPTURE) {
        handle_capture(s, c, (const cykwin_req_capture_t*)data, fd);
        return;
    }
    if (h->type == CYKWIN_REQ_SET_CLIPBOARD) {
        handle_set_clipboard(s, c, (const cykwin_req_set_clipboard_t*)data, fd);
        return;
    }
    if (h->type == CYKWIN_REQ_GET_CLIPBOARD) {
        handle_get_clipboard(s, c, (const cykwin_req_get_clipboard_t*)data, fd);
        return;
    }
    if (h->type == CYKWIN_REQ_SUBSCRIBE) {
        if (!c->subscribed) {
            c->subscribed = 1;
            window_announce_all(s, c);
        }
        return;
    }
    if (h->type == CYKWIN_REQ_SET_WALLPAPER) {
        const cykwin_req_set_wallpaper_t* m = (const cykwin_req_set_wallpaper_t*)data;
        char path[sizeof(m->path)];
        memcpy(path, m->path, sizeof(path));
        path[sizeof(path) - 1] = 0;
        if (!wallpaper_is_colour(path) && !client_may_read(c, path)) {
            send_error(c, 0, CYKWIN_ERROR_DENIED, "the wallpaper file is not readable");
            return;
        }
        gfx_surface_t* image = wallpaper_create(path, s->width, s->height);
        if (image) {
            gfx_surface_destroy(s->wallpaper);
            s->wallpaper = image;
            compositor_damage_all(s);
        } else {
            send_error(c, 0, CYKWIN_ERROR_NO_MEMORY, "out of memory for the wallpaper");
        }
        return;
    }
    if (h->type == CYKWIN_REQ_WINDOW_ACTION) {
        handle_window_action(s, (const cykwin_req_window_action_t*)data);
        return;
    }
    if (h->type == CYKWIN_REQ_GET_MENU) {
        handle_get_menu(s, c, (const cykwin_req_get_menu_t*)data, fd);
        return;
    }
    if (h->type == CYKWIN_REQ_MENU_ACTIVATE) {
        handle_menu_activate(s, (const cykwin_req_menu_activate_t*)data);
        return;
    }
    window_t* w = window_find(s, c, h->window);
    if (!w) {
        send_error(c, h->window, CYKWIN_ERROR_BAD_ID, "no such window");
        return;
    }
    switch (h->type) {
    case CYKWIN_REQ_DESTROY: window_destroy(s, w); break;
    case CYKWIN_REQ_BUFFER_CREATE: handle_buffer_create(s, c, w, (const cykwin_req_buffer_create_t*)data, fd); break;
    case CYKWIN_REQ_BUFFER_DESTROY: handle_buffer_destroy(w, (const cykwin_req_buffer_destroy_t*)data); break;
    case CYKWIN_REQ_COMMIT: handle_commit(s, c, w, (const cykwin_req_commit_t*)data); break;
    case CYKWIN_REQ_SET_TITLE:
        memcpy(w->title, ((const cykwin_req_set_title_t*)data)->title, sizeof(w->title));
        w->title[sizeof(w->title) - 1] = 0;
        if (window_visible(w) && window_decorated(w)) {
            gfx_rect_t f = window_frame(w);
            compositor_damage(s, gfx_rect(f.x, f.y, f.w, DECOR_TITLE));
        }
        window_announce(s, w, 0);
        break;
    case CYKWIN_REQ_SET_SIZE_LIMITS: {
        const cykwin_req_set_size_limits_t* m = (const cykwin_req_set_size_limits_t*)data;
        w->min_w = (int)(m->min_width > CYKWIN_SIZE_MAX ? CYKWIN_SIZE_MAX : m->min_width);
        w->min_h = (int)(m->min_height > CYKWIN_SIZE_MAX ? CYKWIN_SIZE_MAX : m->min_height);
        w->max_w = (int)(m->max_width > CYKWIN_SIZE_MAX ? CYKWIN_SIZE_MAX : m->max_width);
        w->max_h = (int)(m->max_height > CYKWIN_SIZE_MAX ? CYKWIN_SIZE_MAX : m->max_height);
        break;
    }
    case CYKWIN_REQ_SET_CURSOR: {
        uint32_t shape = ((const cykwin_req_set_cursor_t*)data)->cursor;
        w->cursor = shape < CYKWIN_CURSOR_COUNT ? (int)shape : CYKWIN_CURSOR_ARROW;
        input_update_cursor(s);
        break;
    }
    case CYKWIN_REQ_SET_STATE: handle_set_state(s, w, ((const cykwin_req_set_state_t*)data)->state); break;
    case CYKWIN_REQ_SET_MENU: handle_set_menu(s, c, w, (const cykwin_req_set_menu_t*)data, fd); break;
    case CYKWIN_REQ_MOVE: {
        const cykwin_req_move_t* m = (const cykwin_req_move_t*)data;
        if (w->configuring) {
            w->want_x = m->x;
            w->want_y = m->y;
        }
        window_move(s, w, m->x, m->y);
        break;
    }
    }
}

void client_read(server_t* s, client_t* c) {
    /* A bounded number per turn, so one busy client cannot starve the rest. */
    for (int turn = 0; turn < 64 && !c->dead; turn++) {
        uint8_t data[CYKWIN_MESSAGE_MAX];
        union {
            struct cmsghdr align;
            char bytes[CMSG_SPACE(sizeof(int) * MAX_FDS_PER_MESSAGE)];
        } control;
        struct iovec iov = { data, sizeof(data) };
        struct msghdr m;
        memset(&m, 0, sizeof(m));
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        m.msg_control = control.bytes;
        m.msg_controllen = sizeof(control.bytes);
        ssize_t n = recvmsg(c->fd, &m, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            c->dead = 1; /* closed or failed */
            return;
        }
        int fds[MAX_FDS_PER_MESSAGE], nfds = 0;
        for (struct cmsghdr* cm = CMSG_FIRSTHDR(&m); cm; cm = CMSG_NXTHDR(&m, cm)) {
            if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS) continue;
            int count = (int)((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < count && nfds < MAX_FDS_PER_MESSAGE; i++)
                memcpy(&fds[nfds++], CMSG_DATA(cm) + i * sizeof(int), sizeof(int));
        }
        const cykwin_header_t* h = (const cykwin_header_t*)data;
        size_t want = (size_t)n >= sizeof(*h) ? request_size(h->type) : 0;
        if (!want || h->size != (size_t)n || want != (size_t)n || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) {
            protocol_error(c, "malformed request");
        } else if (takes_fd(h->type) != (nfds == 1)) {
            protocol_error(c, takes_fd(h->type) ? "request needs one descriptor" : "unexpected descriptor");
        } else {
            handle_request(s, c, data, nfds ? fds[0] : -1);
        }
        for (int i = 0; i < nfds; i++) close(fds[i]);
    }
}
