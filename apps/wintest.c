/* wintest - checks the window server (cykws) and libcykwin.
 *   wintest               start a private server and run the protocol checks
 *   wintest input SECS    start a server with two windows and print the input
 *                         events they get (driven from outside, e.g. QEMU)
 *   wintest wm SECS       start a server with two decorated windows and print
 *                         their window-manager events
 *   wintest demo SECS     start a server with a few animated windows
 * The server runs on its own socket (/tmp/wintest.socket) and quits with the
 * test. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cykos/syscall.h>
#include <cykwin.h>

#define SOCKET "/tmp/wintest.socket"

static int failures;

static void check(int ok, const char* what, int value) {
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", what, value);
    if (!ok) failures++;
}

static unsigned int now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

/* Starts cykws on the test socket; it quits when the last client leaves. */
static pid_t start_server(int seconds) {
    setenv("CYKWS_SOCKET", SOCKET, 1);
    pid_t pid = fork();
    if (pid == 0) {
        char limit[16];
        snprintf(limit, sizeof(limit), "%d", seconds);
        char* argv[] = { "cykws", "-t", limit, "-q", "-v", 0 };
        execv("/usr/bin/cykws.bin", argv);
        _exit(127);
    }
    return pid;
}

static cykwin_conn_t* connect_retry(const char* name) {
    for (int i = 0; i < 100; i++) {
        cykwin_conn_t* c = cykwin_connect(name);
        if (c) return c;
        usleep(50000);
    }
    return 0;
}

static gfx_color_t capture_pixel(cykwin_conn_t* c, int x, int y) {
    gfx_surface_t* s = cykwin_capture(c, gfx_rect(x, y, 1, 1));
    gfx_color_t p = s ? s->pixels[0] : 0;
    gfx_surface_destroy(s);
    return p;
}

/* Every pixel of the area has colour `want` on screen. */
static int area_is(cykwin_conn_t* c, gfx_rect_t r, gfx_color_t want) {
    gfx_surface_t* s = cykwin_capture(c, r);
    if (!s) return 0;
    int ok = 1;
    for (int i = 0; i < r.w * r.h; i++)
        if (s->pixels[i] != want) ok = 0;
    gfx_surface_destroy(s);
    return ok;
}

static cykwin_window_t* solid_window(cykwin_conn_t* c, int x, int y, int w, int h, gfx_color_t color,
                                     unsigned int flags) {
    /* Undecorated: these checks look at the pixels right around windows. */
    cykwin_window_t* win = cykwin_window_create(c, "test", x, y, w, h, flags | CYKWIN_WINDOW_UNDECORATED);
    if (!win) return 0;
    gfx_surface_t* s = cykwin_window_surface(win);
    if (!s) return 0;
    gfx_clear(s, color);
    cykwin_window_present(win, 0, 0);
    return win;
}

static int diff(uint32_t a, uint32_t b) {
    int worst = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        int d = (int)((a >> sh) & 255) - (int)((b >> sh) & 255);
        if (d < 0) d = -d;
        if (d > worst) worst = d;
    }
    return worst;
}

/* The bare desktop, captured before any window exists. */
static gfx_surface_t* desk;

static gfx_color_t desk_px(int x, int y) { return desk ? desk->pixels[y * desk->stride + x] : 0; }

/* `color` drawn over the premultiplied pixel `below`. */
static uint32_t over(uint32_t below, gfx_color_t color) {
    uint32_t px = below;
    gfx_surface_t* one = gfx_surface_wrap(&px, 1, 1, 4, 0);
    gfx_fill_rect(one, gfx_rect(0, 0, 1, 1), color);
    gfx_surface_destroy(one);
    return px;
}

/* Waits for an error event; returns its code or 0. */
static int wait_error(cykwin_conn_t* c) {
    cykwin_event_t ev;
    while (cykwin_next_event(c, &ev, 1000) > 0)
        if (ev.type == CYKWIN_EVENT_ERROR) return ev.value;
    return 0;
}

/* Waits for an event of `type` (for window `w` if not NULL), dropping others. */
static int wait_event(cykwin_conn_t* c, int type, cykwin_window_t* w, cykwin_event_t* ev) {
    while (cykwin_next_event(c, ev, 2000) > 0)
        if (ev->type == type && (!w || ev->window == w)) return 1;
    return 0;
}

/* Waits for WINDOW_INFO about `title` with (state & mask) == want. */
static int wait_info(cykwin_conn_t* c, const char* title, unsigned int mask, unsigned int want, int removed,
                     uint32_t* serial) {
    cykwin_event_t ev;
    while (wait_event(c, CYKWIN_EVENT_WINDOW_INFO, 0, &ev))
        if (!strcmp(ev.message, title) && (ev.state & mask) == want && ev.removed == removed) {
            if (serial) *serial = ev.serial;
            return 1;
        }
    return 0;
}

static void fill_present(cykwin_window_t* w, gfx_color_t color) {
    gfx_surface_t* s = cykwin_window_surface(w);
    if (!s) return;
    gfx_clear(s, color);
    cykwin_window_present(w, 0, 0);
}

/* Takes the size a CONFIGURE asks for; returns 1 if it matched. */
static int take_configure(cykwin_conn_t* c, cykwin_window_t* w, gfx_color_t color, int x, int y, int width,
                          int height, int* got) {
    cykwin_event_t ev;
    if (!wait_event(c, CYKWIN_EVENT_CONFIGURE, w, &ev)) return 0;
    cykwin_window_resize(w, ev.width, ev.height);
    fill_present(w, color);
    cykwin_capture(c, gfx_rect(0, 0, 1, 1)); /* the commit has been handled */
    *got = ev.width * 10000 + ev.height;
    return ev.x == x && ev.y == y && ev.width == width && ev.height == height;
}

/* The title bar of the 300-wide window whose content is at (200, 200), at
 * a point right of the title and left of the buttons. */
static gfx_color_t title_px(cykwin_conn_t* c) { return capture_pixel(c, 360, 175); }

/* Whether that title bar shows the focused look. */
static int title_focused(cykwin_conn_t* c) { return title_px(c) == GFX_THEME_TITLE; }

/* Whether (x, y) is shadow: darker than the desktop there. */
static int shadowed(cykwin_conn_t* c, int x, int y) {
    gfx_color_t p = capture_pixel(c, x, y), d = desk_px(x, y);
    return (p & 0xFF) < (d & 0xFF) && ((p >> 8) & 0xFF) < ((d >> 8) & 0xFF);
}

static void wm_checks(cykwin_conn_t* c) {
    const gfx_color_t GREEN = GFX_RGB(30, 160, 90), PURPLE = GFX_RGB(140, 60, 170);
    cykwin_window_t* d = cykwin_window_create(c, "Decorated", 200, 200, 300, 200, CYKWIN_WINDOW_OPAQUE);
    fill_present(d, GREEN);
    /* A one-pixel frame (x 199 and 500, y 168 and 400) with the title bar
     * in its top 32 rows above a dividing line, and a soft shadow around it
     * that is gone a little further out. */
    gfx_color_t edge = capture_pixel(c, 199, 300);
    check(capture_pixel(c, 300, 300) == GREEN && title_focused(c) && edge == GFX_THEME_BORDER_STRONG &&
              capture_pixel(c, 500, 300) == GFX_THEME_BORDER_STRONG &&
              capture_pixel(c, 350, 400) == GFX_THEME_BORDER_STRONG &&
              capture_pixel(c, 350, 168) == GFX_THEME_BORDER_STRONG &&
              capture_pixel(c, 350, 199) == GFX_THEME_BORDER && shadowed(c, 503, 300) &&
              shadowed(c, 350, 404) && capture_pixel(c, 530, 300) == desk_px(530, 300) &&
              capture_pixel(c, 350, 430) == desk_px(350, 430),
          "a decorated window has a title bar, a frame and a shadow", (int)edge);

    cykwin_conn_t* m = cykwin_connect("wintest-taskbar");
    uint32_t serial = 0;
    check(m && cykwin_subscribe(m) == 0 &&
              wait_info(m, "Decorated", CYKWIN_STATE_FOCUSED, CYKWIN_STATE_FOCUSED, 0, &serial),
          "a subscriber hears about existing windows", (int)serial);

    cykwin_window_t* e = cykwin_window_create(c, "Second", 600, 300, 200, 150, CYKWIN_WINDOW_OPAQUE);
    fill_present(e, PURPLE);
    cykwin_event_t ev;
    int unfocused = 0; /* the FOCUS 1 from when it appeared may come first */
    while (!unfocused && wait_event(c, CYKWIN_EVENT_FOCUS, d, &ev)) unfocused = !ev.focused;
    int listed = m && wait_info(m, "Second", CYKWIN_STATE_FOCUSED, CYKWIN_STATE_FOCUSED, 0, 0);
    gfx_color_t bar = title_px(c);
    check(unfocused && listed && bar == GFX_THEME_TITLE_INACTIVE,
          "a new window takes the focus; the old title bar is quieter", (int)bar);

    int got = 0;
    cykwin_window_set_state(d, CYKWIN_STATE_MAXIMISED);
    int ok = take_configure(c, d, GREEN, 1, 32, 1022, 735, &got);
    check(ok && capture_pixel(c, 1, 32) == GREEN && capture_pixel(c, 1022, 766) == GREEN,
          "maximising fills the screen below the title bar", got);
    cykwin_window_set_state(d, 0);
    ok = take_configure(c, d, GREEN, 200, 200, 300, 200, &got);
    check(ok && capture_pixel(c, 100, 100) == desk_px(100, 100) && capture_pixel(c, 300, 300) == GREEN,
          "restoring brings back the old geometry", got);

    cykwin_window_action(m, serial, CYKWIN_ACTION_MINIMISE);
    int hidden = wait_info(m, "Decorated", CYKWIN_STATE_MINIMISED, CYKWIN_STATE_MINIMISED, 0, 0);
    check(hidden && capture_pixel(c, 300, 300) == desk_px(300, 300) && capture_pixel(c, 300, 186) == desk_px(300, 186),
          "a taskbar can minimise a window", hidden);
    cykwin_window_action(m, serial, CYKWIN_ACTION_ACTIVATE);
    int back = wait_info(m, "Decorated", CYKWIN_STATE_MINIMISED | CYKWIN_STATE_FOCUSED, CYKWIN_STATE_FOCUSED, 0, 0);
    check(back && capture_pixel(c, 300, 300) == GREEN && title_focused(c),
          "activating restores, raises and focuses it", back);
    cykwin_window_action(m, serial, CYKWIN_ACTION_CLOSE);
    check(wait_event(c, CYKWIN_EVENT_CLOSE, d, &ev), "a taskbar can ask a window to close", 0);

    /* A dock along the bottom keeps maximised windows off it. */
    cykwin_window_t* dock = cykwin_window_create(c, "dock", 0, 768 - 32, 1024, 32,
                                                 CYKWIN_WINDOW_OPAQUE | CYKWIN_WINDOW_DOCK);
    fill_present(dock, GFX_RGB(20, 20, 30));
    cykwin_window_set_state(e, CYKWIN_STATE_MAXIMISED);
    ok = take_configure(c, e, PURPLE, 1, 32, 1022, 768 - 32 - 33, &got);
    check(ok && capture_pixel(c, 500, 750) == GFX_RGB(20, 20, 30), "maximised windows leave docks uncovered", got);
    cykwin_window_set_state(e, 0);
    take_configure(c, e, PURPLE, 600, 300, 200, 150, &got);
    cykwin_window_set_size_limits(e, 0, 0, 500, 400);
    cykwin_window_set_state(e, CYKWIN_STATE_MAXIMISED);
    ok = take_configure(c, e, PURPLE, 1, 32, 500, 400, &got);
    check(ok, "size limits hold when maximising", got);

    cykwin_window_destroy(d);
    check(wait_info(m, "Decorated", 0, 0, 1, 0), "subscribers hear when a window goes", 0);
    cykwin_window_destroy(e);
    cykwin_window_destroy(dock);
    cykwin_disconnect(m);
}

static void protocol_checks(void) {
    pid_t server = start_server(120);
    cykwin_conn_t* c = connect_retry("wintest");
    check(c != 0, "connect and HELLO / WELCOME", errno);
    if (!c) return;
    check(cykwin_screen_width(c) == 1024 && cykwin_screen_height(c) == 768, "the screen size is reported",
          cykwin_screen_width(c));
    desk = cykwin_capture(c, gfx_rect(0, 0, 1024, 768));
    gfx_color_t wallpaper = desk_px(100, 100);
    check(desk && (wallpaper >> 24) == 255 && capture_pixel(c, 100, 100) == wallpaper,
          "capture of the bare desktop", (int)wallpaper);

    /* The clipboard is shared between connections and holds long text. */
    {
        char* empty = cykwin_clipboard_get(c, 0);
        check(empty && !*empty, "the clipboard starts empty", empty ? (int)strlen(empty) : -1);
        free(empty);
        cykwin_conn_t* other = cykwin_connect("wintest-clipboard");
        size_t big = 200000;
        char* text = (char*)malloc(big);
        for (size_t i = 0; text && i < big; i++) text[i] = (char)('a' + i % 26);
        check(other && text && cykwin_clipboard_set(other, text, big) == 0, "SET_CLIPBOARD", errno);
        if (other) {
            /* Requests on different connections are not ordered: a round
             * trip makes sure the server has the text. */
            free(cykwin_clipboard_get(other, 0));
            cykwin_disconnect(other);   /* the text outlives the program that copied it */
        }
        size_t got_len = 0;
        char* got = cykwin_clipboard_get(c, &got_len);
        check(got && text && got_len == big && memcmp(got, text, big) == 0 && got[big] == 0,
              "another program reads the clipboard", (int)got_len);
        free(got);
        free(text);
        /* The others hear about a change; the setter does not. */
        cykwin_conn_t* watcher = cykwin_connect("wintest-watcher");
        cykwin_event_t ev;
        int earlier = 0;   /* the copy made by `other` */
        while (cykwin_next_event(c, &ev, 0) == 1) earlier += ev.type == CYKWIN_EVENT_CLIPBOARD_CHANGED;
        cykwin_clipboard_set(c, "x", 1);
        got = cykwin_clipboard_get(c, &got_len);
        check(got && got_len == 1 && !strcmp(got, "x"), "a shorter text replaces it", (int)got_len);
        free(got);
        int heard = watcher && cykwin_next_event(watcher, &ev, 2000) == 1 && ev.type == CYKWIN_EVENT_CLIPBOARD_CHANGED &&
                    !ev.window;
        int self = cykwin_next_event(c, &ev, 200);
        check(earlier == 1 && heard && self == 0, "other programs get CLIPBOARD_CHANGED", earlier * 10 + self);
        if (watcher) cykwin_disconnect(watcher);
    }

    /* A misbehaving client is cut off; the others carry on. */
    int raw = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, SOCKET);
    int connected = connect(raw, (struct sockaddr*)&addr, sizeof(addr)) == 0;
    send(raw, "garbage!", 8, 0);
    unsigned char reply[512];
    struct pollfd p = { raw, POLLIN, 0 };
    poll(&p, 1, 2000);
    ssize_t n = recv(raw, reply, sizeof(reply), 0);
    const cykwin_ev_error_t* err = (const cykwin_ev_error_t*)reply;
    ssize_t after = recv(raw, reply + 100, 64, 0);
    check(connected && n == (ssize_t)sizeof(cykwin_ev_error_t) && err->h.type == CYKWIN_EV_ERROR &&
              err->code == CYKWIN_ERROR_PROTOCOL && after == 0,
          "a malformed request gets ERROR and the connection is closed", (int)n);
    close(raw);

    cykwin_window_t* a = solid_window(c, 100, 100, 200, 150, GFX_RGB(255, 0, 0), CYKWIN_WINDOW_OPAQUE);
    check(a && area_is(c, gfx_rect(100, 100, 200, 150), GFX_RGB(255, 0, 0)) &&
              capture_pixel(c, 99, 99) == desk_px(99, 99) && capture_pixel(c, 300, 100) == desk_px(300, 100),
          "an opaque window appears where asked", 0);

    gfx_surface_t* s = cykwin_window_surface(a);
    int carried = s && s->pixels[0] == 0xFFFF0000 && s->pixels[149 * 200 + 199] == 0xFFFF0000;
    gfx_fill_rect(s, gfx_rect(20, 30, 10, 10), GFX_RGB(0, 0, 255));
    gfx_rect_t small = gfx_rect(20, 30, 10, 10);
    cykwin_window_present(a, &small, 1);
    check(carried && area_is(c, gfx_rect(120, 130, 10, 10), GFX_RGB(0, 0, 255)) &&
              capture_pixel(c, 119, 130) == 0xFFFF0000,
          "a partial update shows; the second buffer held the first frame", carried);
    s = cykwin_window_surface(a);
    check(s && s->pixels[30 * 200 + 20] == 0xFF0000FF && s->pixels[0] == 0xFFFF0000,
          "the next buffer is brought up to date with the last frame", s ? (int)s->pixels[30 * 200 + 20] : 0);
    cykwin_window_present(a, 0, 0);

    cykwin_window_t* b = solid_window(c, 250, 200, 100, 100, GFX_RGBA(0, 255, 0, 128), 0);
    const gfx_color_t GREEN = GFX_RGBA(0, 255, 0, 128);
    gfx_color_t mixed = capture_pixel(c, 260, 210);
    check(b && diff(mixed, 0xFF7F8000) <= 1 && capture_pixel(c, 340, 280) == over(desk_px(340, 280), GREEN),
          "a translucent window blends over what is below", (int)mixed);

    cykwin_window_t* top = solid_window(c, 280, 220, 50, 50, GFX_RGB(255, 255, 255), CYKWIN_WINDOW_OPAQUE);
    check(top && capture_pixel(c, 290, 230) == 0xFFFFFFFF && capture_pixel(c, 285, 210) == mixed &&
              capture_pixel(c, 335, 230) == over(desk_px(335, 230), GREEN),
          "newer windows stack on top", 0);

    cykwin_window_move(a, 600, 400);
    check(capture_pixel(c, 105, 105) == desk_px(105, 105) && capture_pixel(c, 605, 405) == 0xFFFF0000 &&
              capture_pixel(c, 620 + 1, 430 + 1) == 0xFF0000FF,
          "moving a window uncovers the desktop", (int)capture_pixel(c, 105, 105));

    cykwin_window_resize(b, 160, 60);
    s = cykwin_window_surface(b);
    int kept = s && s->width == 160 && s->pixels[0] == gfx_premultiply(GFX_RGBA(0, 255, 0, 128)) &&
               s->pixels[59 * 160 + 159] == 0;
    gfx_fill_rect(s, gfx_rect(100, 0, 60, 60), GFX_RGBA(0, 255, 0, 128));
    cykwin_window_present(b, 0, 0);
    check(kept && capture_pixel(c, 400, 210) == over(desk_px(400, 210), GREEN) &&
              capture_pixel(c, 260, 210) == over(desk_px(260, 210), GREEN) && capture_pixel(c, 260, 290) == desk_px(260, 290),
          "resizing keeps the contents and changes the window's area", kept);

    cykwin_window_destroy(top);
    check(capture_pixel(c, 290, 230) == over(desk_px(290, 230), GREEN) && capture_pixel(c, 290, 265) == desk_px(290, 265),
          "destroying a window shows what was below", (int)capture_pixel(c, 290, 230));

    /* A client that dies leaves no windows behind. */
    pid_t child = fork();
    if (child == 0) {
        cykwin_conn_t* c2 = cykwin_connect("wintest-child");
        if (!c2) _exit(1);
        solid_window(c2, 700, 100, 100, 100, GFX_RGB(255, 255, 0), CYKWIN_WINDOW_OPAQUE);
        cykwin_capture(c2, gfx_rect(0, 0, 1, 1)); /* the window is up once this returns */
        _exit(0); /* no goodbye */
    }
    int status = -1;
    waitpid(child, &status, 0);
    usleep(100000);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0 && capture_pixel(c, 750, 150) == desk_px(750, 150),
          "an exiting client's windows disappear", (int)capture_pixel(c, 750, 150));

    /* Errors that do not end the connection. */
    cykwin_req_commit_t bogus;
    memset(&bogus, 0, sizeof(bogus));
    bogus.h.type = CYKWIN_REQ_COMMIT;
    bogus.h.size = sizeof(bogus);
    bogus.h.window = 999;
    send(cykwin_fd(c), &bogus, sizeof(bogus), 0);
    int e1 = wait_error(c);
    check(e1 == CYKWIN_ERROR_BAD_ID && capture_pixel(c, 605, 405) == 0xFFFF0000,
          "a request for an unknown window gets BAD_ID", e1);

    /* Frame rate of a 400x300 window redrawn in full. */
    cykwin_window_t* anim = cykwin_window_create(c, "anim", 300, 300, 400, 300,
                                                 CYKWIN_WINDOW_OPAQUE | CYKWIN_WINDOW_UNDECORATED);
    unsigned int t0 = now_ms();
    int frames = 0;
    for (; frames < 200; frames++) {
        s = cykwin_window_surface(anim);
        if (!s) break;
        gfx_clear(s, GFX_RGB(frames, 255 - frames, 128));
        if (cykwin_window_present(anim, 0, 0) < 0) break;
    }
    unsigned int took = now_ms() - t0;
    check(frames == 200 && capture_pixel(c, 350, 350) == GFX_RGB(199, 56, 128),
          "200 full frames of a 400x300 window (ms)", (int)took);
    cykwin_window_destroy(anim);

    cykwin_window_t* many[40];
    int made = 0;
    for (int i = 0; i < 40; i++) {
        many[i] = solid_window(c, (i % 10) * 70, 450 + (i / 10) * 70, 64, 64, GFX_RGB(i * 6, 100, 200), CYKWIN_WINDOW_OPAQUE);
        if (many[i]) made++;
    }
    int shown = capture_pixel(c, 9 * 70 + 10, 450 + 3 * 70 + 10) == GFX_RGB(39 * 6, 100, 200);
    for (int i = 0; i < 40; i++) cykwin_window_destroy(many[i]);
    check(made == 40 && shown && capture_pixel(c, 10, 460) == desk_px(10, 460), "40 windows", made);

    cykwin_window_destroy(a);
    cykwin_window_destroy(b);
    wm_checks(c);
    gfx_surface_destroy(desk);
    cykwin_disconnect(c);
    status = -1;
    waitpid(server, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the server quits when the last client leaves",
          WIFEXITED(status) ? WEXITSTATUS(status) : -1);
}

static void draw_labelled(cykwin_window_t* w, gfx_color_t color, const char* label) {
    gfx_surface_t* s = cykwin_window_surface(w);
    gfx_clear(s, color);
    gfx_draw_text(s, gfx_font_default(), 8, 8, label, GFX_RGB(255, 255, 255));
    cykwin_window_present(w, 0, 0);
}

static void input_mode(int seconds) {
    pid_t server = start_server(seconds + 5);
    cykwin_conn_t* c = connect_retry("wintest-input");
    if (!c) {
        printf("wintest: no server\n");
        return;
    }
    /* "one" at 200,150-600,450; "two" on top at 450,300-750,550; the
     * pointer starts at the centre, 512,384, inside both. */
    cykwin_window_t* one = cykwin_window_create(c, "one", 200, 150, 400, 300, CYKWIN_WINDOW_OPAQUE);
    cykwin_window_t* two = cykwin_window_create(c, "two", 450, 300, 300, 250, CYKWIN_WINDOW_OPAQUE);
    cykwin_window_set_user_data(one, "one");
    cykwin_window_set_user_data(two, "two");
    draw_labelled(one, GFX_RGB(40, 80, 160), "one");
    draw_labelled(two, GFX_RGB(160, 60, 40), "two");
    printf("ready\n");
    unsigned int end = now_ms() + (unsigned int)seconds * 1000u;
    cykwin_event_t ev;
    static const char* names[] = { "?", "key", "enter", "leave", "motion", "button", "wheel", "focus", "configure", "close", "error" };
    int motions = 0;
    for (;;) {
        int left = (int)(end - now_ms());
        if (left <= 0) break;
        int r = cykwin_next_event(c, &ev, left);
        if (r <= 0) break;
        const char* who = ev.window ? (const char*)cykwin_window_user_data(ev.window) : "-";
        if (ev.type == CYKWIN_EVENT_POINTER_MOTION) {
            motions++;
            continue;
        }
        printf("%s %s x=%d y=%d btn=%x val=%d key=%u cp=%u focus=%d\n", who, names[ev.type], ev.x, ev.y, ev.button,
               ev.value, ev.key, (unsigned int)ev.codepoint, ev.focused);
    }
    gfx_color_t overlap = capture_pixel(c, 500, 350);
    printf("motions=%d overlap=%s\n", motions, overlap == GFX_RGB(40, 80, 160) ? "one" : overlap == GFX_RGB(160, 60, 40) ? "two" : "?");
    cykwin_disconnect(c);
    waitpid(server, 0, 0);
}

/* Two decorated windows for driving the window manager from outside:
 * "a" at 200,150 (400x300), "b" at 650,350 (300x200), b focused. Prints the
 * events and takes every size it is asked for. */
static void wm_mode(int seconds) {
    pid_t server = start_server(seconds + 5);
    cykwin_conn_t* c = connect_retry("wintest-wm");
    if (!c) return;
    cykwin_window_t* a = cykwin_window_create(c, "Window A", 200, 150, 400, 300, CYKWIN_WINDOW_OPAQUE);
    cykwin_window_t* b = cykwin_window_create(c, "Window B", 650, 350, 300, 200, CYKWIN_WINDOW_OPAQUE);
    cykwin_window_set_user_data(a, "a");
    cykwin_window_set_user_data(b, "b");
    cykwin_window_set_cursor(b, CYKWIN_CURSOR_TEXT);
    fill_present(a, GFX_RGB(200, 40, 160));
    fill_present(b, GFX_RGB(40, 200, 160));
    printf("ready\n");
    fflush(stdout);
    unsigned int end = now_ms() + (unsigned int)seconds * 1000u;
    cykwin_event_t ev;
    while ((int)(end - now_ms()) > 0 && cykwin_next_event(c, &ev, (int)(end - now_ms())) > 0) {
        const char* who = ev.window ? (const char*)cykwin_window_user_data(ev.window) : "-";
        if (ev.type == CYKWIN_EVENT_CONFIGURE) {
            printf("%s configure %d %d %d %d %u\n", who, ev.x, ev.y, ev.width, ev.height, ev.state);
            cykwin_window_resize(ev.window, ev.width, ev.height);
            fill_present(ev.window, ev.window == a ? GFX_RGB(200, 40, 160) : GFX_RGB(40, 200, 160));
        } else if (ev.type == CYKWIN_EVENT_CLOSE) {
            printf("%s close\n", who);
        } else if (ev.type == CYKWIN_EVENT_FOCUS) {
            printf("%s focus %d\n", who, ev.focused);
        } else if (ev.type == CYKWIN_EVENT_KEY && ev.value == 1) {
            printf("%s key %u\n", who, ev.key);
        } else if (ev.type == CYKWIN_EVENT_BUTTON && ev.value == 1) {
            printf("%s button %d %d\n", who, ev.x, ev.y);
        }
        fflush(stdout);
    }
    cykwin_disconnect(c);
    waitpid(server, 0, 0);
}

static void demo_mode(int seconds) {
    pid_t server = start_server(seconds + 5);
    cykwin_conn_t* c = connect_retry("wintest-demo");
    if (!c) return;
    struct {
        cykwin_window_t* w;
        int bx, by, dx, dy;
        gfx_color_t bg, ball;
    } win[3] = {
        { 0, 40, 30, 3, 2, GFX_RGB(245, 245, 240), GFX_RGB(220, 60, 60) },
        { 0, 100, 60, -4, 3, GFX_RGB(30, 40, 60), GFX_RGB(80, 200, 255) },
        { 0, 20, 90, 2, -3, GFX_RGBA(250, 250, 255, 200), GFX_RGB(90, 180, 90) },
    };
    win[0].w = cykwin_window_create(c, "Bouncing 1", 80, 80, 360, 240, CYKWIN_WINDOW_OPAQUE);
    win[1].w = cykwin_window_create(c, "Bouncing 2", 380, 220, 320, 260, CYKWIN_WINDOW_OPAQUE);
    win[2].w = cykwin_window_create(c, "Translucent", 600, 120, 300, 220, 0);
    for (int i = 0; i < 3; i++) {
        gfx_surface_t* s = cykwin_window_surface(win[i].w);
        gfx_clear(s, win[i].bg);
        cykwin_window_present(win[i].w, 0, 0);
    }
    unsigned int end = now_ms() + (unsigned int)seconds * 1000u;
    int frames = 0;
    while ((int)(end - now_ms()) > 0) {
        for (int i = 0; i < 3; i++) {
            gfx_surface_t* s = cykwin_window_surface(win[i].w);
            gfx_rect_t old = gfx_rect(win[i].bx - 1, win[i].by - 1, 34, 34);
            gfx_clear_rect(s, old, win[i].bg);
            win[i].bx += win[i].dx;
            win[i].by += win[i].dy;
            if (win[i].bx < 0 || win[i].bx > s->width - 32) win[i].dx = -win[i].dx;
            if (win[i].by < 0 || win[i].by > s->height - 32) win[i].dy = -win[i].dy;
            gfx_fill_circle(s, win[i].bx + 16, win[i].by + 16, 15, win[i].ball);
            char text[48];
            snprintf(text, sizeof(text), "frame %d", frames);
            gfx_clear_rect(s, gfx_rect(8, 8, 120, 16), win[i].bg);
            gfx_draw_text(s, gfx_font_default(), 8, 8, text, i == 1 ? GFX_RGB(255, 255, 255) : GFX_RGB(0, 0, 0));
            gfx_rect_t damage[2] = { gfx_rect_union(old, gfx_rect(win[i].bx - 1, win[i].by - 1, 34, 34)),
                                     gfx_rect(8, 8, 120, 16) };
            cykwin_window_present(win[i].w, damage, 2);
        }
        frames++;
        usleep(16000);
        cykwin_event_t ev;
        while (cykwin_next_event(c, &ev, 0) > 0) {}
    }
    cykwin_disconnect(c);
    int status;
    waitpid(server, &status, 0);
    printf("wintest: demo drew %d frames\n", frames);
}

int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "input")) {
        input_mode(argc > 2 ? atoi(argv[2]) : 15);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "wm")) {
        wm_mode(argc > 2 ? atoi(argv[2]) : 20);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "demo")) {
        demo_mode(argc > 2 ? atoi(argv[2]) : 10);
        return 0;
    }
    protocol_checks();
    printf("wintest: %d failed\n", failures);
    return failures ? 1 : 0;
}
