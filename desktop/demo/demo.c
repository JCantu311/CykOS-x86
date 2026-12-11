/* cykdemo - a graphics demo for the CykOS desktop.
 *
 *   cykdemo
 *
 * Draws an animated plasma, a spinning wireframe cube and translucent
 * bouncing balls in a resizable window, with the frame rate in the corner.
 * Space pauses, B toggles the balls, C the cube, Q or Escape quits.
 * The animation uses integer arithmetic and a sine table. */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cykos/syscall.h>
#include <cykwin.h>

CYKWIN_APP("Graphics Demo", "Graphics", ""); /* for the Home menu (cykwin.h) */

#define BALLS 12
#define PLASMA_SCALE 4      /* the plasma is computed at 1/4 size, then scaled */

static int sintab[1024];    /* sin(i * 2pi / 1024) * 4096 */

static unsigned now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned)r;
}

static int isin(int a) { return sintab[a & 1023]; }
static int icos(int a) { return sintab[(a + 256) & 1023]; }

static void make_sintab(void) {
    for (int i = 0; i < 1024; i++) sintab[i] = (int)(sin(i * 6.283185307179586 / 1024.0) * 4096.0);
}

static struct {
    int x, y, dx, dy, r; /* position and speed in 1/16 pixels */
    gfx_color_t color;
} balls[BALLS];

static uint32_t palette[256];

static void make_palette(void) {
    for (int i = 0; i < 256; i++) {
        int a = i * 4;
        int r = 128 + isin(a) * 100 / 4096;
        int g = 110 + isin(a + 341) * 90 / 4096;
        int b = 150 + isin(a + 682) * 100 / 4096;
        palette[i] = 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
    }
}

static void place_balls(int w, int h) {
    static const gfx_color_t colors[] = {
        GFX_RGBA(255, 90, 90, 170), GFX_RGBA(90, 200, 255, 170), GFX_RGBA(255, 220, 80, 170),
        GFX_RGBA(120, 255, 140, 170), GFX_RGBA(220, 120, 255, 170), GFX_RGBA(255, 160, 60, 170),
    };
    unsigned seed = now_ms() | 1;
    for (int i = 0; i < BALLS; i++) {
        seed = seed * 1103515245u + 12345u;
        balls[i].r = 12 + (int)(seed >> 16) % 22;
        balls[i].x = (balls[i].r + (int)((seed >> 8) % (unsigned)(w > 100 ? w - 2 * balls[i].r : 1))) * 16;
        seed = seed * 1103515245u + 12345u;
        balls[i].y = (balls[i].r + (int)((seed >> 8) % (unsigned)(h > 100 ? h - 2 * balls[i].r : 1))) * 16;
        balls[i].dx = (int)(seed >> 20) % 60 - 30;
        balls[i].dy = (int)(seed >> 12) % 60 - 30;
        if (balls[i].dx > -8 && balls[i].dx < 8) balls[i].dx = 24;
        if (balls[i].dy > -8 && balls[i].dy < 8) balls[i].dy = -20;
        balls[i].color = colors[i % 6];
    }
}

static void move_balls(int w, int h, int steps) {
    for (int i = 0; i < BALLS; i++) {
        for (int s = 0; s < steps; s++) {
            balls[i].x += balls[i].dx;
            balls[i].y += balls[i].dy;
            int r = balls[i].r * 16;
            if (balls[i].x < r) balls[i].x = r, balls[i].dx = -balls[i].dx;
            if (balls[i].x > w * 16 - r) balls[i].x = w * 16 - r, balls[i].dx = -balls[i].dx;
            if (balls[i].y < r) balls[i].y = r, balls[i].dy = -balls[i].dy;
            if (balls[i].y > h * 16 - r) balls[i].y = h * 16 - r, balls[i].dy = -balls[i].dy;
        }
    }
}

static void draw_plasma(gfx_surface_t* small, int t) {
    for (int y = 0; y < small->height; y++) {
        uint32_t* row = small->pixels + y * small->stride;
        int a = isin(y * 7 + t * 3);
        for (int x = 0; x < small->width; x++) {
            int v = isin(x * 9 + t * 5) + a + isin((x + y) * 5 - t * 4) + isin(x * 3 - y * 4 + t);
            row[x] = palette[((v >> 7) + t) & 255];
        }
    }
}

static void draw_cube(gfx_surface_t* s, int t) {
    static const int verts[8][3] = { { -1, -1, -1 }, { 1, -1, -1 }, { 1, 1, -1 }, { -1, 1, -1 },
                                     { -1, -1, 1 },  { 1, -1, 1 },  { 1, 1, 1 },  { -1, 1, 1 } };
    static const int edges[12][2] = { { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 },
                                      { 6, 7 }, { 7, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    int size = (s->width < s->height ? s->width : s->height) / 5;
    int px[8], py[8];
    int ax = t * 2, ay = t * 3, az = t;
    for (int i = 0; i < 8; i++) {
        int x = verts[i][0] * 4096, y = verts[i][1] * 4096, z = verts[i][2] * 4096;
        int y1 = (y * icos(ax) - z * isin(ax)) / 4096, z1 = (y * isin(ax) + z * icos(ax)) / 4096;
        int x2 = (x * icos(ay) + z1 * isin(ay)) / 4096, z2 = (-x * isin(ay) + z1 * icos(ay)) / 4096;
        int x3 = (x2 * icos(az) - y1 * isin(az)) / 4096, y3 = (x2 * isin(az) + y1 * icos(az)) / 4096;
        int depth = z2 + 4096 * 4; /* perspective: the camera is 4 units away */
        px[i] = s->width / 2 + x3 * size * 3 / depth;
        py[i] = s->height / 2 + y3 * size * 3 / depth;
    }
    for (int e = 0; e < 12; e++) {
        int a = edges[e][0], b = edges[e][1];
        gfx_draw_line_aa(s, px[a] + 1, py[a] + 1, px[b] + 1, py[b] + 1, GFX_RGBA(0, 0, 0, 120));
        gfx_draw_line_aa(s, px[a], py[a], px[b], py[b], GFX_RGB(255, 255, 255));
    }
    for (int i = 0; i < 8; i++) gfx_fill_circle(s, px[i], py[i], 3, GFX_RGB(255, 255, 255));
}

int main(void) {
    make_sintab();
    make_palette();
    cykwin_conn_t* conn = cykwin_connect("cykdemo");
    if (!conn) {
        fprintf(stderr, "cykdemo: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    int w = 640, h = 480;
    cykwin_window_t* win = cykwin_window_create(conn, "Graphics Demo", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, w, h,
                                                CYKWIN_WINDOW_OPAQUE);
    if (!win) {
        fprintf(stderr, "cykdemo: cannot create the window\n");
        return 1;
    }
    cykwin_window_set_size_limits(win, 240, 180, 0, 0);
    gfx_surface_t* small = 0;
    const gfx_font_t* font = gfx_font_default();
    int paused = 0, show_balls = 1, show_cube = 1;
    int t = 0;
    unsigned last = now_ms(), fps_start = last;
    int frames = 0, fps = 0;
    place_balls(w, h);
    for (;;) {
        cykwin_event_t ev;
        int r;
        /* About 60 frames a second; events in between. */
        unsigned frame_start = now_ms();
        while ((r = cykwin_next_event(conn, &ev, 0)) > 0) {
            switch (ev.type) {
            case CYKWIN_EVENT_KEY:
                if (ev.value != 1) break;
                if (ev.key == CYK_KEY_ESC || ev.codepoint == 'q') goto done;
                if (ev.key == CYK_KEY_SPACE) paused = !paused;
                if (ev.codepoint == 'b') show_balls = !show_balls;
                if (ev.codepoint == 'c') show_cube = !show_cube;
                break;
            case CYKWIN_EVENT_CONFIGURE:
                if (cykwin_window_resize(win, ev.width, ev.height) == 0) {
                    w = ev.width;
                    h = ev.height;
                }
                break;
            case CYKWIN_EVENT_CLOSE: goto done;
            }
        }
        if (r < 0) goto done;

        unsigned now = now_ms();
        int steps = (int)((now - last) / 16);
        if (steps > 10) steps = 10;
        if (steps > 0) last += (unsigned)steps * 16;
        if (paused) steps = 0;
        t += steps;
        move_balls(w, h, steps);

        int sw = (w + PLASMA_SCALE - 1) / PLASMA_SCALE, sh = (h + PLASMA_SCALE - 1) / PLASMA_SCALE;
        if (!small || small->width != sw || small->height != sh) {
            gfx_surface_destroy(small);
            small = gfx_surface_create(sw, sh);
            if (!small) goto done;
            small->flags |= GFX_SURFACE_OPAQUE;
        }
        gfx_surface_t* s = cykwin_window_surface(win);
        if (!s) goto done;
        draw_plasma(small, t);
        gfx_blit_scaled(s, gfx_rect(0, 0, s->width, s->height), small, 0, GFX_SCALE_SMOOTH);
        if (show_balls)
            for (int i = 0; i < BALLS; i++) {
                int bx = balls[i].x / 16, by = balls[i].y / 16;
                gfx_fill_circle(s, bx, by, balls[i].r, balls[i].color);
                gfx_fill_circle(s, bx - balls[i].r / 3, by - balls[i].r / 3, balls[i].r / 4, GFX_RGBA(255, 255, 255, 110));
            }
        if (show_cube) draw_cube(s, t);
        frames++;
        if (now - fps_start >= 1000) {
            fps = frames * 1000 / (int)(now - fps_start);
            frames = 0;
            fps_start = now;
        }
        char text[64];
        snprintf(text, sizeof(text), "%d fps%s", fps, paused ? "  (paused)" : "");
        gfx_fill_rounded_rect(s, gfx_rect(8, 8, gfx_text_width(font, text) + 16, gfx_font_height(font) + 8), 6,
                              GFX_RGBA(0, 0, 0, 140));
        gfx_draw_text(s, font, 16, 12, text, GFX_RGB(255, 255, 255));
        if (cykwin_window_present(win, 0, 0) < 0) goto done;

        unsigned spent = now_ms() - frame_start;
        /* Sleep out the frame: polling the connection would wake at once
         * for the server's buffer release after every present. Events wait
         * at most one frame. */
        if (spent < 16) {
            int r = SYS_MSLEEP;
            __asm__ volatile("int $0x80" : "+a"(r) : "b"(16 - spent) : "memory");
        }
    }
done:
    gfx_surface_destroy(small);
    cykwin_disconnect(conn);
    return 0;
}
