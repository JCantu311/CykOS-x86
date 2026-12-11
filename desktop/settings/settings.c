/* cyksettings - desktop settings.
 *
 * Changes /etc/cykde/session.conf (see startde): the display resolution
 * (from the next session), the wallpaper (at once), whether the desktop
 * starts at login and whether a terminal opens with it. Lines it does not
 * know are kept. */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <cykui.h>

CYKWIN_APP("Settings", "System", ""); /* for the Home menu (cykwin.h) */

#define CONFIG "/etc/cykde/session.conf"
#define WALLPAPERS "/usr/share/wallpapers"
#define TERMINAL "/usr/bin/cykterm.bin"
#define MAX_LINES 128

static const struct {
    int mode;
    const char* name;
} MODES[] = {
    { 4, "640 x 480" }, { 5, "800 x 600" }, { 6, "1024 x 768" }, { 7, "1280 x 720" }, { 8, "1280 x 1024" },
    { 9, "The display's own size" },
};
#define MODE_COUNT ((int)(sizeof(MODES) / sizeof(MODES[0])))

static cykwin_conn_t* conn;
static ui_window_t* win;
static ui_widget_t *mode_label, *modes, *wall_label, *walls, *preview, *boot_check, *term_check, *note, *apply_b,
    *close_b;
static char lines[MAX_LINES][256];
static int line_count;
static int cur_mode = 6;
static char cur_wallpaper[256] = "cykde";
static gfx_surface_t* thumb;
static char thumb_path[256];

static char* trim(char* s) {
    while (*s == ' ' || *s == '\t') s++;
    char* e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
    return s;
}

/* The key of a "key = value" line (copied into key), or 0. */
static const char* line_value(const char* line, char* key, size_t key_size) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", line);
    char* s = trim(buf);
    char* eq = strchr(s, '=');
    if (*s == '#' || !eq) return 0;
    *eq = 0;
    snprintf(key, key_size, "%s", trim(s));
    return strchr(line, '=') + 1;
}

static void load_config(int* boot, int* terminal) {
    *boot = 0;
    *terminal = 0;
    FILE* f = fopen(CONFIG, "r");
    if (!f) return;
    while (line_count < MAX_LINES && fgets(lines[line_count], sizeof(lines[0]), f)) {
        char* nl = strchr(lines[line_count], '\n');
        if (nl) *nl = 0;
        char key[64], value[256];
        const char* v = line_value(lines[line_count], key, sizeof(key));
        if (v) {
            snprintf(value, sizeof(value), "%s", v);
            char* val = trim(value);
            if (!strcmp(key, "mode")) cur_mode = atoi(val);
            else if (!strcmp(key, "wallpaper")) snprintf(cur_wallpaper, sizeof(cur_wallpaper), "%s", val);
            else if (!strcmp(key, "start_at_boot")) *boot = !strcmp(val, "yes") || !strcmp(val, "true") || !strcmp(val, "1");
            else if (!strcmp(key, "autostart") && !strncmp(val, TERMINAL, strlen(TERMINAL))) *terminal = 1;
        }
        line_count++;
    }
    fclose(f);
}

/* Replaces the first "key = ..." line (or adds one); value NULL removes
 * every such line whose value starts with `match`. */
static void set_line(const char* key, const char* value, const char* match) {
    int done = 0;
    for (int i = 0; i < line_count; i++) {
        char k[64];
        const char* v = line_value(lines[i], k, sizeof(k));
        if (!v || strcmp(k, key)) continue;
        char val[256];
        snprintf(val, sizeof(val), "%s", v);
        if (match && strncmp(trim(val), match, strlen(match))) continue;
        if (!value || done) {
            memmove(&lines[i], &lines[i + 1], (size_t)(line_count - i - 1) * sizeof(lines[0]));
            line_count--;
            i--;
            continue;
        }
        snprintf(lines[i], sizeof(lines[0]), "%s = %s", key, value);
        done = 1;
    }
    if (value && !done && line_count < MAX_LINES) snprintf(lines[line_count++], sizeof(lines[0]), "%s = %s", key, value);
}

static int save_config(void) {
    FILE* f = fopen(CONFIG, "w");
    if (!f) return -1;
    for (int i = 0; i < line_count; i++) fprintf(f, "%s\n", lines[i]);
    return fclose(f);
}

/* The CykDE wallpaper, the one-bit logo and patterns of CykOS-65, then plain colours, offered
 * besides the images. List values: a pattern is -(index + 1), a colour is
 * colour + 1, an image 0. */
static const struct {
    const char* name;
    const char* value;
} PATTERNS[] = {
    { "CykDE (default)", "cykde" },       { "CykOS logo, one-bit", "logo:gray" },
    { "Gray pattern", "pattern:gray" },
    { "Light gray pattern", "pattern:ltgray" },
    { "Dark gray pattern", "pattern:dkgray" }, { "Sparse dots", "pattern:light" },
    { "Bricks", "pattern:FF808080FF080808" }, { "Diagonal lines", "pattern:8040201008040201" },
    { "White", "pattern:white" },        { "Black", "pattern:black" },
};
#define PATTERN_COUNT ((int)(sizeof(PATTERNS) / sizeof(PATTERNS[0])))
static const struct {
    const char* name;
    unsigned int rgb;
} COLOURS[] = {
    { "Teal", 0x008080 }, { "Navy", 0x000080 }, { "Slate", 0x3A6EA5 }, { "Olive", 0x808000 },
};
#define COLOUR_COUNT ((int)(sizeof(COLOURS) / sizeof(COLOURS[0])))

static const char* selected_wallpaper(void) {
    int i = ui_list_selected(walls);
    return i >= 0 ? ui_list_text(walls, i) : 0;
}

static void wallpaper_path(char* out, size_t size) {
    const char* name = selected_wallpaper();
    long colour = ui_list_value(walls, ui_list_selected(walls));
    if (name && colour < 0) snprintf(out, size, "%s", PATTERNS[-colour - 1].value);
    else if (name && colour) snprintf(out, size, "#%06lX", (unsigned long)(colour - 1));
    else if (!name) snprintf(out, size, "%s", cur_wallpaper);
    else if (name[0] == '/' || name[0] == '#') snprintf(out, size, "%s", name);
    else snprintf(out, size, WALLPAPERS "/%s", name);
}

static void draw_preview(ui_widget_t* g, gfx_surface_t* s, void* data) {
    (void)g, (void)data;
    char p[256];
    wallpaper_path(p, sizeof(p));
    if (strcmp(p, thumb_path)) {
        gfx_surface_destroy(thumb);
        thumb = p[0] == '#' || !strncmp(p, "pattern:", 8) || !strncmp(p, "logo:", 5) || !strcmp(p, "cykde")
                    ? 0 : gfx_image_load(p);
        snprintf(thumb_path, sizeof(thumb_path), "%s", p);
    }
    gfx_fill_rect(s, gfx_rect(0, 0, s->width, s->height), GFX_WHITE);
    gfx_draw_rect(s, gfx_rect(0, 0, s->width, s->height), 1, GFX_THEME_BORDER_STRONG);
    gfx_pattern_t pattern;
    if (!strcmp(p, "cykde")) { /* a small version of the server's drawing */
        gfx_rect_t in = gfx_rect(4, 4, s->width - 8, s->height - 8);
        gfx_fill_gradient(s, in, GFX_RGB(20, 29, 52), GFX_RGB(41, 72, 124), GFX_GRADIENT_VERTICAL);
        int m = GFX_CYKOS_MARK_SIZE, x = in.x + in.w - m - 16, y = in.y + in.h - m - 16;
        gfx_fill_rounded_rect(s, gfx_rect(x - 5, y - 5, m + 10, m + 10), 5, GFX_WHITE);
        gfx_draw_cykos_mark_colour(s, x, y, 1, GFX_THEME_INK);
        return;
    }
    if (!strncmp(p, "pattern:", 8) && gfx_pattern_parse(p + 8, &pattern)) {
        gfx_fill_pattern(s, gfx_rect(4, 4, s->width - 8, s->height - 8), pattern, GFX_BLACK, GFX_WHITE);
        return;
    }
    if (!strncmp(p, "logo:", 5) && gfx_pattern_parse(p + 5, &pattern)) {
        gfx_fill_pattern(s, gfx_rect(4, 4, s->width - 8, s->height - 8), pattern, GFX_BLACK, GFX_WHITE);
        int m = GFX_CYKOS_MARK_SIZE, x = (s->width - m) / 2 - 3, y = (s->height - m) / 2 - 3;
        gfx_draw_round_box(s, gfx_rect(x, y, m + 6, m + 6), 3, 1, GFX_BLACK, GFX_WHITE);
        gfx_draw_cykos_mark(s, x + 3, y + 3, 1, GFX_BLACK);
        return;
    }
    if (p[0] == '#') {
        unsigned long v = strtoul(p + 1, 0, 16);
        gfx_fill_rect(s, gfx_rect(4, 4, s->width - 8, s->height - 8), GFX_RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF));
        return;
    }
    if (!thumb) {
        gfx_draw_text(s, ui_font(), 12, s->height / 2 - 8, "(cannot read the image)", UI_TEXT_DIM);
        return;
    }
    /* Crop to the preview's shape, as the server does for the screen. */
    gfx_rect_t src;
    int tw = thumb->width, th = thumb->height;
    if ((long)tw * (s->height - 8) > (long)th * (s->width - 8)) {
        int w = (int)((long)th * (s->width - 8) / (s->height - 8));
        src = gfx_rect((tw - w) / 2, 0, w, th);
    } else {
        int h = (int)((long)tw * (s->height - 8) / (s->width - 8));
        src = gfx_rect(0, (th - h) / 2, tw, h);
    }
    gfx_blit_scaled(s, gfx_rect(4, 4, s->width - 8, s->height - 8), thumb, &src, GFX_SCALE_SMOOTH);
}

static void wallpaper_chosen(ui_widget_t* l, void* data) {
    (void)l, (void)data;
    ui_redraw(preview);
}

static void apply(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    char value[256];
    int m = ui_list_selected(modes);
    int mode = m >= 0 ? MODES[m].mode : cur_mode;
    snprintf(value, sizeof(value), "%d", mode);
    set_line("mode", value, 0);
    wallpaper_path(value, sizeof(value));
    set_line("wallpaper", value, 0);
    int wallpaper_changed = strcmp(value, cur_wallpaper) != 0;
    snprintf(cur_wallpaper, sizeof(cur_wallpaper), "%s", value);
    set_line("start_at_boot", ui_checked(boot_check) ? "yes" : "no", 0);
    if (ui_checked(term_check)) {
        int have = 0;
        for (int i = 0; i < line_count; i++)
            if (strstr(lines[i], "autostart") && strstr(lines[i], TERMINAL) && lines[i][0] != '#') have = 1;
        if (!have && line_count < MAX_LINES) snprintf(lines[line_count++], sizeof(lines[0]), "autostart = %s", TERMINAL);
    } else {
        set_line("autostart", 0, TERMINAL);
    }
    char msg[300];
    if (save_config() != 0) {
        snprintf(msg, sizeof(msg), "Cannot save %s: %s", CONFIG, strerror(errno));
        ui_set_text(note, msg);
        return;
    }
    if (wallpaper_changed) cykwin_set_wallpaper(conn, cur_wallpaper);
    int changed_mode = mode != cur_mode;
    ui_set_text(note, changed_mode ? "Saved. The new resolution takes effect the next time the desktop starts."
                                   : "Saved.");
}

static void close_window(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    ui_quit();
}

/* The bar's File menu. */
enum { MENU_APPLY = 1 };
static const cykwin_menu_item_t MENU[] = {
    { "File", MENU_APPLY, "Apply", 0, 0 },
};

static void on_menu(ui_window_t* w, unsigned int id, void* data) {
    (void)w, (void)data;
    if (id == MENU_APPLY) apply(apply_b, 0);
}

static void layout(ui_window_t* w, int width, int height, void* data) {
    (void)w, (void)data;
    int col = (width - 36) / 2;
    int list_h = MODE_COUNT * 18 + 6;
    ui_set_rect(mode_label, gfx_rect(12, 8, col, 24 + list_h + 12));
    ui_set_rect(modes, gfx_rect(22, 30, col - 20, list_h));
    int y = 8 + 24 + list_h + 12 + 12;
    ui_set_rect(boot_check, gfx_rect(16, y, col, 22));
    ui_set_rect(term_check, gfx_rect(16, y + 26, col, 22));
    int gx = 24 + col, gh = height - 8 - 52;
    ui_set_rect(wall_label, gfx_rect(gx, 8, col, gh));
    ui_set_rect(walls, gfx_rect(gx + 10, 30, col - 20, 5 * 18 + 6));
    int py = 30 + 5 * 18 + 6 + 8;
    ui_set_rect(preview, gfx_rect(gx + 10, py, col - 20, 8 + gh - py - 10));
    ui_set_rect(note, gfx_rect(12, height - 38, width - 200, 24));
    ui_set_rect(apply_b, gfx_rect(width - 176, height - 38, 75, 23));
    ui_set_rect(close_b, gfx_rect(width - 91, height - 38, 75, 23));
}

int main(void) {
    conn = cykwin_connect("cyksettings");
    if (!conn) {
        fprintf(stderr, "cyksettings: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    int boot, terminal;
    load_config(&boot, &terminal);
    win = ui_window_create(conn, "Settings", 600, 420, CYKWIN_WINDOW_FIXED_SIZE);
    if (!win) return 1;
    mode_label = ui_group(win, "Screen resolution");
    modes = ui_list(win, 0, 0, 0);
    for (int i = 0; i < MODE_COUNT; i++) {
        ui_list_add(modes, MODES[i].name, 0, MODES[i].mode);
        if (MODES[i].mode == cur_mode) ui_list_select(modes, i);
    }
    boot_check = ui_checkbox(win, "Start the desktop when I log in", boot, 0, 0);
    term_check = ui_checkbox(win, "Open a terminal with the desktop", terminal, 0, 0);
    wall_label = ui_group(win, "Wallpaper");
    walls = ui_list(win, wallpaper_chosen, apply, 0);
    DIR* d = opendir(WALLPAPERS);
    const char* current = strrchr(cur_wallpaper, '/');
    current = current ? current + 1 : cur_wallpaper;
    int found = 0;
    for (int i = 0; i < PATTERN_COUNT; i++) {
        int k = ui_list_add(walls, PATTERNS[i].name, 0, -(long)(i + 1));
        if (!strcasecmp(PATTERNS[i].value, cur_wallpaper)) {
            ui_list_select(walls, k);
            found = 1;
        }
    }
    for (int i = 0; i < COLOUR_COUNT; i++) {
        char name[32];
        snprintf(name, sizeof(name), "#%06X", COLOURS[i].rgb);
        unsigned int c = COLOURS[i].rgb;
        int k = ui_list_add(walls, COLOURS[i].name, GFX_RGB(c >> 16, (c >> 8) & 0xFF, c & 0xFF), (long)c + 1);
        if (!strcasecmp(name, cur_wallpaper)) {
            ui_list_select(walls, k);
            found = 1;
        }
    }
    if (d) {
        struct dirent* de;
        while ((de = readdir(d))) {
            const char* dot = strrchr(de->d_name, '.');
            if (!dot || (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".png") && strcasecmp(dot, ".webp") &&
                         strcasecmp(dot, ".jpeg") && strcasecmp(dot, ".bmp")))
                continue;
            int i = ui_list_add(walls, de->d_name, 0, 0);
            if (!strcasecmp(de->d_name, current) && !strncmp(cur_wallpaper, WALLPAPERS, strlen(WALLPAPERS))) {
                ui_list_select(walls, i);
                found = 1;
            }
        }
        closedir(d);
    }
    if (!found) ui_list_select(walls, ui_list_add(walls, cur_wallpaper, 0, 0));
    preview = ui_canvas(win, draw_preview, 0, 0);
    note = ui_label(win, "");
    ui_label_style(note, UI_TEXT_DIM, 0);
    apply_b = ui_button(win, "Apply", apply, 0);
    close_b = ui_button(win, "Close", close_window, 0);
    ui_window_set_layout(win, layout, 0);
    ui_window_set_menu(win, MENU, (int)(sizeof MENU / sizeof MENU[0]), on_menu, 0);
    ui_focus(modes);
    int r = ui_run(conn);
    cykwin_disconnect(conn);
    return r < 0 ? 1 : 0;
}
