/* cykws - the CykOS window server.
 *
 *   cykws [-m MODE] [-w WALLPAPER] [-t SECONDS] [-q] [-v] [-e PROGRAM [ARGS...]]
 *
 *   -m MODE       display mode 4-9 (640x480, 800x600, 1024x768 (default),
 *                 1280x720, 1280x1024, 9: the display's own size; a mode the
 *                 display cannot show falls back to 9)
 *   -w WALLPAPER  the background: a pattern (pattern:NAME or pattern: and
 *                 16 hex digits), the same with the CykOS logo in the
 *                 bottom right corner (logo:NAME or logo: and hex), a colour (#RRGGBB)
 *                 or an image file (default cykde)
 *   -t SECONDS    quit by itself after SECONDS (for tests)
 *   -q            quit when the last client disconnects (for tests)
 *   -v            print drawing statistics on exit
 *   -e PROGRAM    start PROGRAM once the server is ready, and quit when it
 *                 exits (a desktop session; startde uses it)
 *
 * Programs connect with libcykwin (cykwin.h). Ctrl+Alt+Q quits and returns
 * to the text console. Ctrl+Alt+Backspace
 * stops the server from the kernel if it hangs. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cykos/input.h>
#include <cykos/syscall.h>

#include "server.h"

#define DEFAULT_WALLPAPER "cykde"

#define now_ms server_now_ms

static void usage(void) {
    fprintf(stderr, "usage: cykws [-m MODE] [-w WALLPAPER] [-t SECONDS] [-q] [-v] [-e PROGRAM [ARGS...]]\n");
}

static void cleanup(server_t* s) {
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (s->clients[i]) client_disconnect(s, s->clients[i]);
    if (s->listen_fd >= 0) close(s->listen_fd);
    if (s->screen) gfx_screen_close(s->screen);
    if (s->input_fd >= 0) close(s->input_fd);
    gfx_surface_destroy(s->back);
    gfx_surface_destroy(s->wallpaper);
}

int main(int argc, char** argv) {
    int mode = 6, seconds = 0, verbose = 0, quit_when_alone = 0, had_client = 0;
    const char* wallpaper = DEFAULT_WALLPAPER;
    char** session = 0;
    for (int i = 1; i < argc && !session; i++) {
        if (!strcmp(argv[i], "-m") && i + 1 < argc) mode = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) wallpaper = argv[++i];
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-q")) quit_when_alone = 1;
        else if (!strcmp(argv[i], "-e") && i + 1 < argc) session = &argv[i + 1];
        else {
            usage();
            return 2;
        }
    }

    server_t server;
    memset(&server, 0, sizeof(server));
    server_t* s = &server;
    s->listen_fd = -1;
    /* Input first: if another program holds it, leave the screen alone. */
    s->input_fd = open(CYK_INPUT_DEVICE, O_RDONLY | O_NONBLOCK);
    if (s->input_fd < 0) {
        fprintf(stderr, "cykws: cannot open %s: %s\n", CYK_INPUT_DEVICE, strerror(errno));
        return 1;
    }
    fcntl(s->input_fd, F_SETFD, FD_CLOEXEC);
    s->screen = gfx_screen_open(mode);
    if (!s->screen && mode != 9) {
        /* A size this display cannot show (a firmware framebuffer smaller
         * than the mode): use the display's own size instead. */
        fprintf(stderr, "cykws: mode %d is not available; using the display's own size\n", mode);
        mode = 9;
        s->screen = gfx_screen_open(mode);
    }
    if (!s->screen) {
        int e = errno;
        cleanup(s);
        fprintf(stderr, "cykws: cannot open the screen in mode %d: %s\n", mode, strerror(e));
        return 1;
    }
    if (client_listen(s) < 0) {
        int e = errno;
        cleanup(s);
        fprintf(stderr, "cykws: cannot listen on %s: %s\n", CYKWIN_SOCKET_PATH, strerror(e));
        return 1;
    }
    s->width = s->screen->width;
    s->height = s->screen->height;
    unsigned int t0 = now_ms();
    s->back = gfx_surface_create(s->width, s->height);
    s->wallpaper = wallpaper_create(wallpaper, s->width, s->height);
    s->cursor = cursor_get(CYKWIN_CURSOR_ARROW);
    s->title_font = gfx_font_default();
    if (!s->back || !s->wallpaper || !s->cursor || !s->title_font) {
        cleanup(s);
        fprintf(stderr, "cykws: out of memory\n");
        return 1;
    }
    s->back->flags |= GFX_SURFACE_OPAQUE;
    /* The kernel centres the pointer when the display mode changes. */
    s->pointer_x = s->width / 2;
    s->pointer_y = s->height / 2;
    s->cursor_rect = gfx_rect(s->pointer_x - s->cursor->hot_x, s->pointer_y - s->cursor->hot_y,
                              s->cursor->image->width, s->cursor->image->height);
    compositor_damage_all(s);
    compositor_repaint(s);
    unsigned int startup = now_ms() - t0;

    pid_t session_pid = 0;
    int session_status = 0;
    if (session) {
        session_pid = fork();
        if (session_pid == 0) {
            if (!getenv("CYKWS_SOCKET")) setenv("CYKWS_SOCKET", CYKWIN_SOCKET_PATH, 1);
            execv(session[0], session);
            _exit(127);
        }
        if (session_pid < 0) {
            cleanup(s);
            fprintf(stderr, "cykws: cannot start %s: %s\n", session[0], strerror(errno));
            return 1;
        }
    }

    unsigned int deadline = now_ms() + (unsigned int)seconds * 1000u;
    int running = 1, lost_input = 0;
    while (running) {
        int timeout = -1;
        if (seconds > 0) {
            int left = (int)(deadline - now_ms());
            if (left <= 0) break;
            timeout = left;
        }
        if (session_pid > 0) {
            /* The session ends when its program does. */
            if (waitpid(session_pid, &session_status, WNOHANG) == session_pid) {
                session_pid = 0;
                break;
            }
            if (timeout < 0 || timeout > 500) timeout = 500;
        }
        struct pollfd p[2 + MAX_CLIENTS];
        client_t* owner[2 + MAX_CLIENTS];
        int n = 0;
        p[n].fd = s->input_fd;
        p[n].events = POLLIN;
        owner[n++] = 0;
        p[n].fd = s->listen_fd;
        p[n].events = POLLIN;
        owner[n++] = 0;
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (s->clients[i]) {
                p[n].fd = s->clients[i]->fd;
                p[n].events = POLLIN;
                owner[n++] = s->clients[i];
            }
        for (int i = 0; i < n; i++) p[i].revents = 0;
        int ready = poll(p, (nfds_t)n, timeout);
        if (ready < 0 && errno != EINTR) break;
        if (ready <= 0) continue;
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            lost_input = 1;
            break;
        }
        /* Take every waiting input event, sending pointer motion once. */
        if (p[0].revents & POLLIN) {
            cyk_input_event_t events[64];
            for (;;) {
                ssize_t got = read(s->input_fd, events, sizeof(events));
                if (got <= 0) {
                    if (got < 0 && errno == EIO) {
                        lost_input = 1;
                        running = 0;
                    }
                    break;
                }
                for (int i = 0; running && i < (int)(got / (ssize_t)sizeof(events[0])); i++) {
                    if (input_is_quit(&events[i])) running = 0;
                    else input_handle(s, &events[i]);
                }
            }
            input_flush(s);
        }
        if (p[1].revents & POLLIN) client_accept(s);
        for (int i = 2; i < n; i++)
            if (p[i].revents & (POLLIN | POLLHUP | POLLERR)) client_read(s, owner[i]);
        int clients = 0;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (s->clients[i] && s->clients[i]->dead) client_disconnect(s, s->clients[i]);
            if (s->clients[i]) clients++;
        }
        if (clients) had_client = 1;
        else if (quit_when_alone && had_client) running = 0;
        compositor_repaint(s);
    }
    int w = s->width, h = s->height;
    server_stats_t stats = s->stats;
    cleanup(s);
    if (lost_input) fprintf(stderr, "cykws: input was taken away\n");
    if (session && !session_pid && !(WIFEXITED(session_status) && WEXITSTATUS(session_status) == 0))
        fprintf(stderr, "cykws: %s ended with status %d\n", session[0],
                WIFEXITED(session_status) ? WEXITSTATUS(session_status) : 128 + WTERMSIG(session_status));
    if (verbose)
        printf("cykws: %dx%d, started in %u ms; %ld frames, %ld rectangles, %ld pixels (%ld.%02ld screens)\n", w,
               h, startup, stats.frames, stats.rects, stats.pixels, stats.pixels / ((long)w * h),
               stats.pixels % ((long)w * h) * 100 / ((long)w * h));
    return lost_input ? 1 : 0;
}
