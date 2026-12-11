/* cykview - the CykOS image viewer.
 *
 *   cykview [IMAGE]
 *
 * Shows PNG, JPEG, WebP and BMP images, fitted to the window or zoomed.
 * Left and Right (or the toolbar) go through the other images in the same
 * folder; + and - (or the wheel) zoom, 0 fits the window, 1 shows actual
 * size; dragging moves a zoomed image. The desktop bar's File and Settings
 * menus have the same commands. */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <cykui.h>

CYKWIN_APP("Image Viewer", "Graphics", ""); /* for the Home menu (cykwin.h) */

static cykwin_conn_t* conn;
static ui_window_t* win;
static ui_widget_t *prev_b, *next_b, *fit_b, *actual_b, *out_b, *in_b, *info, *canvas;
static gfx_surface_t* image;
static char path[512];
static int fit = 1;
static int zoom = 100;          /* percent, when not fitting */
static int pan_x, pan_y;        /* offset of the image centre from the canvas centre */
static int dragging, drag_x, drag_y;

static int is_image(const char* name) {
    const char* dot = strrchr(name, '.');
    if (!dot) return 0;
    dot++;
    return !strcasecmp(dot, "png") || !strcasecmp(dot, "jpg") || !strcasecmp(dot, "jpeg") || !strcasecmp(dot, "webp") ||
           !strcasecmp(dot, "bmp");
}

/* The zoom used now, in percent. */
static int effective_zoom(void) {
    if (!image) return 100;
    if (!fit) return zoom;
    gfx_rect_t r = ui_rect(canvas);
    int zx = (r.w - 16) * 100 / image->width, zy = (r.h - 16) * 100 / image->height;
    int z = zx < zy ? zx : zy;
    if (z > 100) z = 100; /* small images are not blown up to fit */
    return z < 1 ? 1 : z;
}

static void update_info(void) {
    char text[600];
    const char* base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!image) snprintf(text, sizeof(text), "%s", path[0] ? "Cannot show this file" : "No image");
    else snprintf(text, sizeof(text), "%s   %dx%d   %d%%", base, image->width, image->height, effective_zoom());
    ui_set_text(info, text);
}

static void load(const char* name) {
    gfx_surface_t* img = gfx_image_load(name);
    snprintf(path, sizeof(path), "%s", name);
    gfx_surface_destroy(image);
    image = img;
    fit = 1;
    pan_x = pan_y = 0;
    char title[CYKWIN_TITLE_MAX];
    const char* base = strrchr(name, '/');
    snprintf(title, sizeof(title), "%s - Image Viewer", base ? base + 1 : name);
    ui_window_set_title(win, title);
    update_info();
    ui_redraw(canvas);
}

/* The next or previous image in the folder, in name order. */
static void neighbour(int dir) {
    if (!path[0]) return;
    char folder[512];
    snprintf(folder, sizeof(folder), "%s", path);
    char* slash = strrchr(folder, '/');
    const char* current = slash ? slash + 1 : path;
    if (slash == folder) folder[1] = 0;
    else if (slash) *slash = 0;
    else strcpy(folder, ".");
    DIR* d = opendir(folder);
    if (!d) return;
    char best[256] = "", wrap[256] = "";
    struct dirent* de;
    while ((de = readdir(d))) {
        if (!is_image(de->d_name)) continue;
        int c = strcasecmp(de->d_name, current);
        if (dir > 0) {
            if (c > 0 && (!best[0] || strcasecmp(de->d_name, best) < 0)) snprintf(best, sizeof(best), "%s", de->d_name);
            if (!wrap[0] || strcasecmp(de->d_name, wrap) < 0) snprintf(wrap, sizeof(wrap), "%s", de->d_name);
        } else {
            if (c < 0 && (!best[0] || strcasecmp(de->d_name, best) > 0)) snprintf(best, sizeof(best), "%s", de->d_name);
            if (!wrap[0] || strcasecmp(de->d_name, wrap) > 0) snprintf(wrap, sizeof(wrap), "%s", de->d_name);
        }
    }
    closedir(d);
    const char* pick = best[0] ? best : wrap;
    if (!pick[0] || !strcasecmp(pick, current)) return;
    char next[800];
    if (!strcmp(folder, "/")) snprintf(next, sizeof(next), "/%s", pick);
    else snprintf(next, sizeof(next), "%s/%s", folder, pick);
    load(next);
}

static void draw(ui_widget_t* g, gfx_surface_t* s, void* data) {
    (void)g, (void)data;
    gfx_clear(s, UI_BACKGROUND);
    if (!image) {
        const char* msg = path[0] ? "This file is not an image CykOS can read." : "Open an image from the Files program.";
        int w = (int)strlen(msg) * gfx_font_width(ui_font());
        gfx_draw_text(s, ui_font(), (s->width - w) / 2, s->height / 2 - 8, msg, UI_TEXT_DIM);
        return;
    }
    int z = effective_zoom();
    int w = (int)((long)image->width * z / 100), h = (int)((long)image->height * z / 100);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    /* Keep a zoomed image from being dragged away. */
    int max_x = w > s->width ? (w - s->width) / 2 + 20 : 0, max_y = h > s->height ? (h - s->height) / 2 + 20 : 0;
    if (pan_x > max_x) pan_x = max_x;
    if (pan_x < -max_x) pan_x = -max_x;
    if (pan_y > max_y) pan_y = max_y;
    if (pan_y < -max_y) pan_y = -max_y;
    gfx_rect_t r = gfx_rect((s->width - w) / 2 + pan_x, (s->height - h) / 2 + pan_y, w, h);
    /* A checkerboard behind transparent images. */
    gfx_rect_t vis;
    if (!(image->flags & GFX_SURFACE_OPAQUE) && gfx_rect_intersect(r, s->clip, &vis)) {
        gfx_surface_t board = *s;
        board.clip = vis;
        for (int y = vis.y - (vis.y - r.y) % 8; y < vis.y + vis.h; y += 8)
            for (int x = vis.x - (vis.x - r.x) % 8; x < vis.x + vis.w; x += 8)
                gfx_fill_rect(&board, gfx_rect(x, y, 8, 8),
                              (((x - r.x) / 8 + (y - r.y) / 8) & 1) ? GFX_RGB(204, 204, 204) : GFX_RGB(255, 255, 255));
    }
    gfx_blit_scaled(s, r, image, 0, (z < 100 ? GFX_SCALE_SMOOTH : 0) | GFX_SCALE_BLEND);
}

static void set_zoom(int z) {
    if (z < 5) z = 5;
    if (z > 1600) z = 1600;
    zoom = z;
    fit = 0;
    update_info();
    ui_redraw(canvas);
}

static void zoom_step(int dir) {
    int z = effective_zoom();
    set_zoom(dir > 0 ? z * 5 / 4 + 1 : z * 4 / 5);
}

static int canvas_event(ui_widget_t* g, const cykwin_event_t* ev, void* data) {
    (void)g, (void)data;
    switch (ev->type) {
    case CYKWIN_EVENT_WHEEL:
        zoom_step(-ev->value);
        return 1;
    case CYKWIN_EVENT_BUTTON:
        if (ev->button == CYK_BTN_LEFT) {
            dragging = ev->value;
            drag_x = ev->x;
            drag_y = ev->y;
        }
        return 0;
    case CYKWIN_EVENT_POINTER_MOTION:
        if (!dragging) return 0;
        pan_x += ev->x - drag_x;
        pan_y += ev->y - drag_y;
        drag_x = ev->x;
        drag_y = ev->y;
        return 1;
    }
    return 0;
}

static void on_prev(ui_widget_t* b, void* d) { (void)b, (void)d; neighbour(-1); }
static void on_next(ui_widget_t* b, void* d) { (void)b, (void)d; neighbour(1); }
static void on_fit(ui_widget_t* b, void* d) {
    (void)b, (void)d;
    fit = 1;
    pan_x = pan_y = 0;
    update_info();
    ui_redraw(canvas);
}
static void on_actual(ui_widget_t* b, void* d) { (void)b, (void)d; set_zoom(100); }
static void on_out(ui_widget_t* b, void* d) { (void)b, (void)d; zoom_step(-1); }
static void on_in(ui_widget_t* b, void* d) { (void)b, (void)d; zoom_step(1); }

static int keys(ui_window_t* w, const cykwin_event_t* ev, void* data) {
    (void)w, (void)data;
    switch (ev->key) {
    case CYK_KEY_LEFT:
    case CYK_KEY_PAGEUP: neighbour(-1); return 1;
    case CYK_KEY_RIGHT:
    case CYK_KEY_PAGEDOWN:
    case CYK_KEY_SPACE: neighbour(1); return 1;
    }
    switch (ev->codepoint) {
    case '+':
    case '=': zoom_step(1); return 1;
    case '-': zoom_step(-1); return 1;
    case '0': on_fit(0, 0); return 1;
    case '1': on_actual(0, 0); return 1;
    case 'q': ui_quit(); return 1;
    }
    return 0;
}

/* The bar's menus. */
enum { MENU_PREV = 1, MENU_NEXT, MENU_FIT, MENU_ACTUAL, MENU_IN, MENU_OUT };

static const cykwin_menu_item_t MENU[] = {
    { "File", MENU_PREV, "Previous Image", "Left", 0 },
    { "File", MENU_NEXT, "Next Image", "Right", 0 },
    { "Settings", MENU_FIT, "Fit to Window", "0", 0 },
    { "Settings", MENU_ACTUAL, "Actual Size", "1", 0 },
    { "Settings", 0, "", 0, CYKWIN_MENU_SEPARATOR },
    { "Settings", MENU_IN, "Zoom In", "+", 0 },
    { "Settings", MENU_OUT, "Zoom Out", "-", 0 },
};

static void on_menu(ui_window_t* w, unsigned int id, void* data) {
    (void)w, (void)data;
    switch (id) {
    case MENU_PREV: on_prev(0, 0); break;
    case MENU_NEXT: on_next(0, 0); break;
    case MENU_FIT: on_fit(0, 0); break;
    case MENU_ACTUAL: on_actual(0, 0); break;
    case MENU_IN: on_in(0, 0); break;
    case MENU_OUT: on_out(0, 0); break;
    }
}

static void layout(ui_window_t* w, int width, int height, void* data) {
    (void)w, (void)data;
    ui_set_rect(prev_b, gfx_rect(8, 8, 40, 28));
    ui_set_rect(next_b, gfx_rect(52, 8, 40, 28));
    ui_set_rect(fit_b, gfx_rect(102, 8, 48, 28));
    ui_set_rect(actual_b, gfx_rect(154, 8, 48, 28));
    ui_set_rect(out_b, gfx_rect(206, 8, 32, 28));
    ui_set_rect(in_b, gfx_rect(242, 8, 32, 28));
    ui_set_rect(info, gfx_rect(286, 8, width - 294, 28));
    ui_set_rect(canvas, gfx_rect(0, 44, width, height - 44));
    update_info();
}

int main(int argc, char** argv) {
    conn = cykwin_connect("cykview");
    if (!conn) {
        fprintf(stderr, "cykview: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    /* A window that suits the picture, within the screen. */
    gfx_surface_t* first = argc > 1 ? gfx_image_load(argv[1]) : 0;
    int sw = cykwin_screen_width(conn), sh = cykwin_screen_height(conn);
    int w = 640, h = 480;
    if (first) {
        w = first->width + 16;
        h = first->height + 60;
        if (w > sw - 80) w = sw - 80;
        if (h > sh - 120) h = sh - 120;
        if (w < 480) w = 480;
        if (h < 320) h = 320;
    }
    win = ui_window_create(conn, "Image Viewer", w, h, 0);
    if (!win) return 1;
    prev_b = ui_button(win, "<", on_prev, 0);
    next_b = ui_button(win, ">", on_next, 0);
    fit_b = ui_button(win, "Fit", on_fit, 0);
    actual_b = ui_button(win, "1:1", on_actual, 0);
    out_b = ui_button(win, "-", on_out, 0);
    in_b = ui_button(win, "+", on_in, 0);
    info = ui_label(win, "");
    canvas = ui_canvas(win, draw, canvas_event, 0);
    cykwin_window_set_size_limits(ui_window_cykwin(win), 420, 200, 0, 0);
    ui_window_set_layout(win, layout, 0);
    ui_window_set_keys(win, keys, 0);
    ui_window_set_menu(win, MENU, (int)(sizeof MENU / sizeof MENU[0]), on_menu, 0);
    if (argc > 1) {
        gfx_surface_destroy(first);
        load(argv[1]);
    }
    ui_focus(canvas);
    int r = ui_run(conn);
    cykwin_disconnect(conn);
    return r < 0 ? 1 : 0;
}
