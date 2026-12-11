/* cykpanel - the CykOS desktop bar.
 *
 *   cykpanel [-c CONFIG]
 *
 * A bar of tabs along the top of the screen (see desktop/README.md,
 * "Design"). At the right are the network's state (hover over it for the
 * address, gateway and name server) and the clock (hover for the date). The
 * tabs, from the left:
 *
 *   Home      the start menu: the pinned programs in CONFIG (default
 *             /etc/cykde/launcher.conf), one "Label = command arguments" per
 *             line, a line "-" putting a separator between items; then a
 *             folder for each category of the programs found in $PATH that
 *             describe themselves with CYKWIN_APP (cykwin.h), which opens
 *             in place; About CykOS; and along the bottom Log Out, Restart
 *             and Shut Down.
 *             Log Out makes cykpanel exit with status 0, and startde ends the
 *             session when the panel exits. Restart and Shut Down ask first,
 *             then ask every window to close and, once they have, restart or
 *             power off the computer (reboot(2)).
 *   Windows   Minimise and Close for the window last in use, then every
 *             window: choosing one brings it up, restoring it if it was
 *             minimised. The tab shows how many windows are open.
 *   Edit      the commands of the window last in use: those it put in its
 *   File      menu of that name (cykwin_window_set_menu). File ends with
 *   Settings  Close Window, Settings with Desktop Settings, which starts
 *             cyksettings. Choosing an item sends the window a
 *             CYKWIN_EVENT_MENU event.
 *
 * A menu opens on a press over its tab: drag to an item and let go to choose
 * it, or let go on the tab to leave the menu open and click an item. The
 * tabs hang from the top edge of the screen; menus open below the bar. Moving
 * across the bar while a menu is open opens the other. The Super (Windows)
 * key on its own, or Ctrl+Esc, opens Home (the window server passes those to
 * docks); then the arrow keys move between items and menus, Enter chooses
 * and Esc closes. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cykos/netinfo.h>
#include <cykos/syscall.h>
#include <cykwin.h>

#define DEFAULT_CONFIG "/etc/cykde/launcher.conf"
#define BAR_H 34
#define TAB_GAP_BELOW 5 /* between the tabs, which hang from the top edge, and the bar's bottom */
#define TAB_PAD 14    /* each side of a tab's contents */
#define TAB_GAP 4
#define TAB_RADIUS 7
#define ITEM_H 30
#define SEPARATOR_H 9
#define MENU_PAD 6    /* above and below the items, and each side of a highlight */
#define MENU_MIN_W 220
#define HOME_MIN_W 372
#define HEADER_H 58   /* Home's header */
#define FOOTER_H 48   /* Home's row of power buttons */
#define SHADOW 14
#define INDENT 18     /* programs inside an open folder */
#define CLOSE_GUARD_MS 300
#define TOOLTIP_DELAY_MS 600
#define CLOSE_WAIT_MS 8000 /* how long programs get to close before shutting down */
#define DIALOG_MIN_W 360
#define DIALOG_TEXT_X 60 /* right of the mark */
#define DIALOG_BUTTON_W 96
#define NET_POLL_MS 2000 /* how often the network's state is read */
#define SETTINGS_COMMAND "/usr/bin/cyksettings.bin"

typedef struct {
    char* label;
    char* command; /* NULL for a separator */
} entry_t;

typedef struct {
    uint32_t serial;
    unsigned int state;
    uint32_t menu_version; /* of the window's own menu; 0: none */
    char title[CYKWIN_TITLE_MAX];
} task_t;

/* The tabs, left to right. Edit, File and Settings show the menus of the
 * same names that the window last in use publishes. */
enum { MENU_HOME, MENU_WINDOWS, MENU_EDIT, MENU_FILE, MENU_SETTINGS, MENU_COUNT };
static const char* const MENU_TITLES[MENU_COUNT] = { "CykOS", "Windows", "Edit", "File", "Settings" };

/* What a menu item does. */
enum { DO_NOTHING, DO_LAUNCH, DO_FOLDER, DO_ABOUT, DO_ACTIVATE, DO_MINIMISE, DO_CLOSE, DO_LOGOUT, DO_RESTART, DO_SHUT_DOWN,
       DO_APP };

typedef struct {
    const char* label; /* NULL for a separator */
    int action, enabled, checked, dim;
    int icon;          /* a GFX_ICON_*, or -1 */
    int tile;          /* draw a tile with the label's first letter */
    int folder;        /* a category's folder: 1 closed, 2 open */
    int indent;        /* a program inside an open folder */
    int footer;        /* one of Home's power buttons */
    const char* command;
    uint32_t serial;
    unsigned int app_id;  /* DO_APP: the id of the window's menu item */
    const char* shortcut; /* drawn at the right, or NULL */
    gfx_rect_t r;      /* in the menu card */
} item_t;

static cykwin_conn_t* conn;
static cykwin_window_t* bar;
static cykwin_window_t* menu;
static cykwin_window_t* tooltip;
static cykwin_window_t* about;
static const gfx_font_t* font;
static int width, cw, fh;
static entry_t* entries;
static int entry_count, entry_cap;

/* Programs found in $PATH with CYKWIN_APP metadata, kept between scans and
 * read again only when a file changes. */
typedef struct {
    char* path;
    time_t mtime;
    off_t size;
    int seen;
    cykwin_app_t* app; /* NULL: no metadata */
    char* command;     /* the path and the app's arguments */
} found_t;
static found_t* found;
static int found_count, found_cap;
static char* open_folder; /* the category whose folder is open, or NULL */
static task_t* tasks;
static int task_count, task_cap;
static uint32_t last_active; /* the window the user was last in */

/* The menu of the window last in use, read from the server when the window
 * or its menu_version changes. */
static cykwin_menu_item_t* app_menu;
static int app_menu_count;
static uint32_t app_menu_serial, app_menu_version;

/* The network, read every NET_POLL_MS. */
static cyk_net_info_t net;
static int net_present; /* a network card exists */
static unsigned int net_read_at;
static char net_text[32];

/* The open menu. */
static int open_id = -1;
static item_t* items;
static int item_count, item_cap;
static gfx_rect_t menu_box; /* the card, on the screen, without the shadow */
static int menu_wx, menu_wy; /* the menu window's place on the screen */
static int hover_item = -1;
static int hover_tab = -1;
static int tracking; /* the button went down on the bar and is still held */
static int closed_id = -1;
static unsigned int closed_at;

/* Restart and Shut Down: the dialog asking first, then the wait for the
 * windows to close. */
enum { POWER_NONE, POWER_ASK, POWER_CLOSING, POWER_STUCK, POWER_FAILED };
static int power_phase;
static int power_how;              /* RB_POWER_OFF or RB_AUTOBOOT */
static cykwin_window_t* power_win;
static int power_pressed = -1;     /* the dialog button held down */
static unsigned int power_deadline;

/* The clock and the network show a tooltip when the pointer stays over them. */
enum { STATUS_NONE, STATUS_CLOCK, STATUS_NET };
static int hover_status, tooltip_done;
static unsigned int hover_status_since;
static char clock_text[32];
static int quit;

static unsigned int now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

static char* dup_text(const char* s) {
    char* d = (char*)malloc(strlen(s) + 1);
    if (d) strcpy(d, s);
    return d;
}

/* ---- Configuration -------------------------------------------------------- */

static char* trim(char* s) {
    while (*s == ' ' || *s == '\t') s++;
    char* e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
    return s;
}

static void add_entry(const char* label, const char* command) {
    if (entry_count == entry_cap) {
        int cap = entry_cap ? entry_cap * 2 : 16;
        entry_t* e = (entry_t*)realloc(entries, (size_t)cap * sizeof(entry_t));
        if (!e) return;
        entries = e;
        entry_cap = cap;
    }
    entry_t* e = &entries[entry_count];
    e->label = dup_text(label);
    e->command = command ? dup_text(command) : 0;
    if (!e->label || (command && !e->command)) {
        free(e->label);
        free(e->command);
        return;
    }
    entry_count++;
}

static void load_config(const char* path) {
    FILE* f = fopen(path, "r");
    if (f) {
        char* line = 0;
        size_t cap = 0;
        while (getline(&line, &cap, f) > 0) {
            char* s = trim(line);
            if (!*s || *s == '#') continue;
            if (!strcmp(s, "-")) {
                if (entry_count && entries[entry_count - 1].command) add_entry("-", 0);
                continue;
            }
            char* eq = strchr(s, '=');
            if (!eq) continue;
            *eq = 0;
            char *label = trim(s), *command = trim(eq + 1);
            if (*label && *command) add_entry(label, command);
        }
        free(line);
        fclose(f);
    }
    if (!entry_count) add_entry("Terminal", "/usr/bin/cykterm.bin");
    while (entry_count && !entries[entry_count - 1].command) entry_count--; /* no separator at the end */
}

/* ---- Programs in $PATH ------------------------------------------------------ */

static void found_drop(int i) {
    free(found[i].path);
    free(found[i].command);
    cykwin_app_free(found[i].app);
    found[i] = found[--found_count];
}

/* Looks at one file: new or changed ones have their metadata read. */
static void scan_file(const char* path) {
    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode)) return;
    for (int i = 0; i < found_count; i++) {
        if (strcmp(found[i].path, path)) continue;
        if (found[i].mtime == st.st_mtime && found[i].size == st.st_size) {
            found[i].seen = 1;
            return;
        }
        found_drop(i);
        break;
    }
    if (found_count == found_cap) {
        int cap = found_cap ? found_cap * 2 : 64;
        found_t* f = (found_t*)realloc(found, (size_t)cap * sizeof(found_t));
        if (!f) return;
        found = f;
        found_cap = cap;
    }
    found_t* f = &found[found_count];
    memset(f, 0, sizeof *f);
    if (!(f->path = dup_text(path))) return;
    f->mtime = st.st_mtime;
    f->size = st.st_size;
    f->seen = 1;
    f->app = cykwin_app_read(path);
    if (f->app) {
        size_t n = strlen(path) + strlen(f->app->args) + 2;
        if ((f->command = (char*)malloc(n))) snprintf(f->command, n, "%s%s%s", path, *f->app->args ? " " : "", f->app->args);
    }
    found_count++;
}

/* Brings the list up to date with every directory in $PATH. */
static void scan_programs(void) {
    for (int i = 0; i < found_count; i++) found[i].seen = 0;
    const char* env = getenv("PATH");
    char* dirs = dup_text(env && *env ? env : "/USR/BIN:/BIN");
    if (!dirs) return;
    for (char* dir = strtok(dirs, ":"); dir; dir = strtok(0, ":")) {
        DIR* d = opendir(*dir ? dir : ".");
        if (!d) continue;
        struct dirent* e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            size_t n = strlen(dir) + strlen(e->d_name) + 2;
            char* path = (char*)malloc(n);
            if (!path) continue;
            snprintf(path, n, "%s/%s", dir, e->d_name);
            scan_file(path);
            free(path);
        }
        closedir(d);
    }
    free(dirs);
    for (int i = found_count - 1; i >= 0; i--)
        if (!found[i].seen) found_drop(i);
}

/* Whether found[i] is a program for the menu, and the first of its name in
 * its category (the same program can be in two directories of $PATH). */
static int menu_program(int i) {
    const cykwin_app_t* a = found[i].app;
    if (!a || a->needs_file || !found[i].command) return 0;
    for (int k = 0; k < i; k++) {
        const cykwin_app_t* b = found[k].app;
        if (b && !b->needs_file && found[k].command && !strcmp(a->name, b->name) && !strcmp(a->category, b->category))
            return 0;
    }
    return 1;
}

/* Categories sorted by name, "Other" last; programs by name. */
static int category_order(const char* a, const char* b) {
    int oa = !strcmp(a, "Other"), ob = !strcmp(b, "Other");
    return oa != ob ? oa - ob : strcasecmp(a, b);
}

static int found_order(const void* x, const void* y) {
    const found_t *a = (const found_t*)x, *b = (const found_t*)y;
    if (!a->app || !b->app) return (a->app == 0) - (b->app == 0);
    int c = category_order(a->app->category, b->app->category);
    return c ? c : strcasecmp(a->app->name, b->app->name);
}

/* ---- Starting programs ---------------------------------------------------- */

static void launch(const char* command) {
    char* buf = dup_text(command);
    if (!buf) return;
    int argc = 0;
    char** argv = (char**)malloc((strlen(buf) / 2 + 2) * sizeof(char*));
    if (!argv) {
        free(buf);
        return;
    }
    for (char* tok = strtok(buf, " \t"); tok; tok = strtok(0, " \t")) argv[argc++] = tok;
    argv[argc] = 0;
    if (argc && fork() == 0) {
        /* Not in the panel's session: Ctrl+C in a terminal must not reach it. */
        setsid();
        long max = sysconf(_SC_OPEN_MAX);
        for (int fd = 3; fd < (max > 0 ? max : 64); fd++) close(fd);
        execv(argv[0], argv);
        _exit(127);
    }
    free(argv);
    free(buf);
}

static void reap(void) {
    int status;
    while (waitpid(-1, &status, WNOHANG) > 0) {}
}

/* ---- Drawing ---------------------------------------------------------------- */

static int text_width(const char* text, int bold) { return gfx_utf8_length(text, -1) * cw + (bold != 0); }

/* Draws `text` cut to `max_w` pixels, ending with ".." if it had to be cut. */
static void draw_fitted(gfx_surface_t* s, int x, int y, const char* text, int max_w, gfx_color_t color, int flags) {
    int w = cw + ((flags & GFX_TEXT_BOLD) != 0);
    if (gfx_utf8_length(text, -1) * w <= max_w) {
        gfx_draw_text_ex(s, font, x, y, text, -1, color, flags);
        return;
    }
    int keep = max_w / w - 2;
    if (keep < 0) keep = 0;
    const char* p = text;
    const char* end = text + strlen(text);
    for (int i = 0; i < keep && p < end; i++) gfx_utf8_next(&p, end);
    int nx = gfx_draw_text_ex(s, font, x, y, text, (int)(p - text), color, flags);
    gfx_draw_text_ex(s, font, nx, y, "..", -1, color, flags);
}

/* The window count shown on the Windows tab. */
static void count_text(char* buf, size_t size) { snprintf(buf, size, "%d", task_count); }

static int badge_w(void) {
    char n[16];
    count_text(n, sizeof n);
    return task_count ? text_width(n, 1) + 10 : 0;
}

static gfx_rect_t tab_rect(int id) {
    int x = 6;
    for (int i = 0; i <= id; i++) {
        int w = text_width(MENU_TITLES[i], 1) + 2 * TAB_PAD;
        if (i == MENU_HOME) w += GFX_CYKOS_MARK_SIZE + 8;
        else if (i == MENU_WINDOWS && badge_w()) w += badge_w() + 6;
        if (i == id) return gfx_rect(x, 0, w, BAR_H - TAB_GAP_BELOW);
        x += w + TAB_GAP;
    }
    return gfx_rect(0, 0, 0, 0);
}

static int tab_at(int x, int y) {
    if (y < 0 || y >= BAR_H) return -1;
    for (int i = 0; i < MENU_COUNT; i++) {
        gfx_rect_t r = tab_rect(i);
        if (x >= r.x && x < r.x + r.w) return i;
    }
    return -1;
}

static gfx_rect_t clock_rect(void) {
    int w = text_width(clock_text, 1) + 2 * 12;
    return gfx_rect(width - w - 8, 5, w, BAR_H - 11);
}

#define NET_ICON_W 13

/* The network's state, left of the clock. */
static gfx_rect_t net_rect(void) {
    gfx_rect_t c = clock_rect();
    int w = NET_ICON_W + 7 + text_width(net_text, 0) + 2 * 12;
    return gfx_rect(c.x - 6 - w, c.y, w, c.h);
}

static void format_ip(char* buf, size_t size, uint32_t ip) {
    snprintf(buf, size, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

/* Reads the network's state; returns whether the bar's text changed. */
static int update_net(void) {
    unsigned int now = now_ms();
    if (net_read_at && now - net_read_at < NET_POLL_MS) return 0;
    net_read_at = now ? now : 1;
    net_present = cyk_net_get_info(&net) == 0;
    char text[sizeof net_text];
    if (!net_present) snprintf(text, sizeof text, "No network");
    else if (!net.link_up) snprintf(text, sizeof text, "Disconnected");
    else if (!net.ip) snprintf(text, sizeof text, "Connecting...");
    else format_ip(text, sizeof text, net.ip);
    if (!strcmp(text, net_text)) return 0;
    strcpy(net_text, text);
    return 1;
}

/* Three bars rising to the right: all lit once there is an address, one
 * while waiting for it, none without a link. */
static void draw_net_icon(gfx_surface_t* s, int x, int bottom) {
    int lit = !net_present || !net.link_up ? 0 : net.ip ? 3 : 1;
    for (int i = 0; i < 3; i++) {
        int h = 4 + 3 * i;
        gfx_fill_rect(s, gfx_rect(x + i * 5, bottom - h, 3, h), i < lit ? GFX_THEME_ACCENT : GFX_THEME_BORDER_STRONG);
    }
}

/* A tab: hanging from the top edge of the screen, square there and rounded
 * at the bottom. */
static void fill_tab(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c) {
    gfx_fill_rounded_rect(s, gfx_rect(r.x, r.y - TAB_RADIUS, r.w, r.h + TAB_RADIUS), TAB_RADIUS, c);
}

static void draw_bar(void) {
    gfx_surface_t* s = cykwin_window_surface(bar);
    if (!s) return;
    gfx_fill_gradient(s, gfx_rect(0, 0, width, BAR_H - 1), GFX_RGB(232, 236, 242), GFX_THEME_BAR, GFX_GRADIENT_VERTICAL);
    gfx_fill_rect(s, gfx_rect(0, BAR_H - 1, width, 1), GFX_THEME_BORDER);
    gfx_surface_t view = *s; /* tabs start at the screen's top edge */
    view.clip = gfx_rect(0, 0, width, BAR_H);
    int tab_h = BAR_H - TAB_GAP_BELOW, ty = (tab_h - fh) / 2;

    /* Home: navy, with the coloured mark, standing out as the main menu. */
    gfx_rect_t h = tab_rect(MENU_HOME);
    int open = open_id == MENU_HOME;
    fill_tab(&view, h, !open && hover_tab == MENU_HOME ? GFX_THEME_NAVY_LIGHT : GFX_THEME_NAVY);
    gfx_draw_cykos_mark_colour(&view, h.x + TAB_PAD, (tab_h - GFX_CYKOS_MARK_SIZE) / 2, 1, GFX_WHITE);
    gfx_draw_text_ex(&view, font, h.x + TAB_PAD + GFX_CYKOS_MARK_SIZE + 8, ty, MENU_TITLES[MENU_HOME], -1, GFX_WHITE,
                     GFX_TEXT_BOLD);
    /* The band along its rounded bottom; brighter while the menu is open. */
    gfx_draw_cykos_band(&view, gfx_rect(h.x + TAB_RADIUS, h.y + h.h - 3, h.w - 2 * TAB_RADIUS, 3), 1);
    if (!open) gfx_fill_rect(&view, gfx_rect(h.x + TAB_RADIUS, h.y + h.h - 3, h.w - 2 * TAB_RADIUS, 3),
                             GFX_RGBA(27, 38, 64, 60));

    /* Windows: plain until the pointer is over it; white with an edge while
     * its menu is open. */
    for (int id = MENU_WINDOWS; id < MENU_COUNT; id++) {
        gfx_rect_t w = tab_rect(id);
        if (open_id == id) {
            fill_tab(&view, w, GFX_THEME_BORDER_STRONG);
            fill_tab(&view, gfx_rect(w.x + 1, w.y, w.w - 2, w.h - 1), GFX_THEME_SURFACE);
        } else if (hover_tab == id) {
            fill_tab(&view, w, GFX_THEME_HOVER);
        }
        gfx_draw_text_ex(&view, font, w.x + TAB_PAD, ty, MENU_TITLES[id], -1, GFX_THEME_INK, GFX_TEXT_BOLD);
        if (id == MENU_WINDOWS && task_count) {
            char n[16];
            count_text(n, sizeof n);
            gfx_rect_t b = gfx_rect(w.x + w.w - TAB_PAD - badge_w(), ty - 1, badge_w(), fh + 2);
            gfx_fill_rounded_rect(&view, b, b.h / 2, GFX_THEME_ACCENT);
            gfx_draw_text_ex(&view, font, b.x + 5, ty, n, -1, GFX_WHITE, GFX_TEXT_BOLD);
        }
    }

    gfx_rect_t c = clock_rect();
    gfx_fill_rounded_rect(s, c, c.h / 2, hover_status == STATUS_CLOCK ? GFX_THEME_HOVER : GFX_THEME_TAB);
    gfx_draw_rounded_rect(s, c, c.h / 2, 1, GFX_THEME_BORDER);
    gfx_draw_text_ex(s, font, c.x + 12, c.y + (c.h - fh) / 2, clock_text, -1, GFX_THEME_INK, GFX_TEXT_BOLD);
    gfx_rect_t n = net_rect();
    gfx_fill_rounded_rect(s, n, n.h / 2, hover_status == STATUS_NET ? GFX_THEME_HOVER : GFX_THEME_TAB);
    gfx_draw_rounded_rect(s, n, n.h / 2, 1, GFX_THEME_BORDER);
    draw_net_icon(s, n.x + 12, n.y + n.h / 2 + 6);
    gfx_draw_text(s, font, n.x + 12 + NET_ICON_W + 7, n.y + (n.h - fh) / 2, net_text,
                  net_present && net.ip ? GFX_THEME_INK : GFX_THEME_TEXT_DIM);
    if (power_phase == POWER_CLOSING) {
        const char* text = power_how == RB_AUTOBOOT ? "Restarting..." : "Shutting down...";
        gfx_draw_text(s, font, n.x - text_width(text, 0) - 16, n.y + (n.h - fh) / 2, text, GFX_THEME_TEXT_DIM);
    }
    cykwin_window_present(bar, 0, 0);
}

static int update_clock(void) {
    char text[32];
    time_t now = time(0);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(text, sizeof(text), "%H:%M", &tm);
    if (!strcmp(text, clock_text)) return 0;
    strcpy(clock_text, text);
    return 1;
}

/* ---- Tooltips: the clock's date, the network's details --------------------- */

static void close_tooltip(void) {
    if (!tooltip) return;
    cykwin_window_destroy(tooltip);
    tooltip = 0;
}

#define TOOLTIP_LINES 6

static void open_tooltip(int what) {
    char lines[TOOLTIP_LINES][64];
    int count = 0;
    gfx_rect_t under;
    if (what == STATUS_CLOCK) {
        time_t now = time(0);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(lines[count++], sizeof lines[0], "%A, %d %B %Y", &tm);
        under = clock_rect();
    } else {
        net_read_at = 0;
        update_net();
        char a[16], b[16];
        if (!net_present) {
            snprintf(lines[count++], sizeof lines[0], "No network card");
        } else {
            snprintf(lines[count++], sizeof lines[0], "%s", net.hardware[0] ? net.hardware : "Network card");
            snprintf(lines[count++], sizeof lines[0], "Link: %s", net.link_up ? "connected" : "no cable");
            if (net.ip) {
                int prefix = 0;
                for (uint32_t m = net.netmask; m & 0x80000000u; m <<= 1) prefix++;
                format_ip(a, sizeof a, net.ip);
                snprintf(lines[count++], sizeof lines[0], "Address: %s/%d", a, prefix);
                format_ip(a, sizeof a, net.gateway);
                format_ip(b, sizeof b, net.dns);
                snprintf(lines[count++], sizeof lines[0], "Gateway: %s", net.gateway ? a : "none");
                snprintf(lines[count++], sizeof lines[0], "Name server: %s", net.dns ? b : "none");
            } else if (net.link_up) {
                snprintf(lines[count++], sizeof lines[0], "Waiting for an address (DHCP)");
            }
            const uint8_t* m = net.mac;
            snprintf(lines[count++], sizeof lines[0], "Hardware: %02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3],
                     m[4], m[5]);
        }
        under = net_rect();
    }
    int w = 0;
    for (int i = 0; i < count; i++)
        if (text_width(lines[i], 0) > w) w = text_width(lines[i], 0);
    w += 20;
    int h = count * (fh + 2) + 8;
    int x = under.x + under.w - w;
    if (x + w > width - 8) x = width - 8 - w;
    if (x < 4) x = 4;
    tooltip = cykwin_window_create(conn, what == STATUS_CLOCK ? "Date" : "Network", x, BAR_H + 4, w, h,
                                   CYKWIN_WINDOW_POPUP | CYKWIN_WINDOW_NO_FOCUS);
    if (!tooltip) return;
    gfx_surface_t* s = cykwin_window_surface(tooltip);
    if (!s) return;
    gfx_clear(s, GFX_TRANSPARENT);
    gfx_fill_rounded_rect(s, gfx_rect(0, 0, w, h), 6, GFX_THEME_NAVY);
    for (int i = 0; i < count; i++)
        gfx_draw_text(s, font, 10, 4 + i * (fh + 2), lines[i], i == 0 || what == STATUS_CLOCK ? GFX_WHITE : GFX_RGB(178, 190, 214));
    cykwin_window_present(tooltip, 0, 0);
}

/* ---- About CykOS ---------------------------------------------------------- */

#define ABOUT_MARGIN 24

static const char* const ABOUT_LINES[] = {
    "A 32-bit operating system for Intel PCs,",
    "sibling of CykOS-65 on the W65C02 Cykomputer.",
};
#define ABOUT_LINE_COUNT ((int)(sizeof ABOUT_LINES / sizeof ABOUT_LINES[0]))

static void about_size(int* w, int* h) {
    int text = text_width("CykOS-x86", 1);
    for (int i = 0; i < ABOUT_LINE_COUNT; i++)
        if (text_width(ABOUT_LINES[i], 0) > text) text = text_width(ABOUT_LINES[i], 0);
    *w = (text > GFX_CYKOS_LOGO_W ? text : GFX_CYKOS_LOGO_W) + 2 * ABOUT_MARGIN;
    *h = ABOUT_MARGIN + GFX_CYKOS_LOGO_H + fh + (ABOUT_LINE_COUNT + 1) * fh + 6 + ABOUT_MARGIN;
}

static void draw_about(void) {
    gfx_surface_t* s = cykwin_window_surface(about);
    if (!s) return;
    int w, h;
    about_size(&w, &h);
    gfx_clear(s, GFX_THEME_WINDOW);
    gfx_draw_cykos_logo_colour(s, (w - GFX_CYKOS_LOGO_W) / 2, ABOUT_MARGIN, 1, GFX_THEME_INK);
    int y = ABOUT_MARGIN + GFX_CYKOS_LOGO_H + fh;
    gfx_draw_text_ex(s, font, (w - text_width("CykOS-x86", 1)) / 2, y, "CykOS-x86", -1, GFX_THEME_INK, GFX_TEXT_BOLD);
    y += 6;
    for (int i = 0; i < ABOUT_LINE_COUNT; i++) {
        y += fh;
        gfx_draw_text(s, font, (w - text_width(ABOUT_LINES[i], 0)) / 2, y, ABOUT_LINES[i], GFX_THEME_TEXT_DIM);
    }
    cykwin_window_present(about, 0, 0);
}

static void open_about(void) {
    if (about) return;
    int w, h;
    about_size(&w, &h);
    about = cykwin_window_create(conn, "About CykOS", (width - w) / 2, cykwin_screen_height(conn) / 4, w, h,
                                 CYKWIN_WINDOW_FIXED_SIZE | CYKWIN_WINDOW_OPAQUE);
    if (about) draw_about();
}

/* ---- Restart and Shut Down ------------------------------------------------ */

static void close_menu(void);

static int dialog_h(void) { return 28 + 4 * fh + 34; }

/* The dialog's two lines of text for the current phase. */
static const char* power_title(void) {
    int restart = power_how == RB_AUTOBOOT;
    return power_phase == POWER_STUCK ? "Some programs did not close."
           : power_phase == POWER_FAILED ? (restart ? "The computer could not restart." : "The computer could not shut down.")
           : restart ? "Restart the computer?" : "Shut down the computer?";
}

static const char* power_line(void) {
    int restart = power_how == RB_AUTOBOOT;
    return power_phase == POWER_STUCK ? (restart ? "Restart anyway? Unsaved work is lost." : "Shut down anyway? Unsaved work is lost.")
           : power_phase == POWER_FAILED ? "Try the shutdown command in a terminal."
           : "Open programs will be asked to close first.";
}

/* Wide enough for the text and both buttons. */
static int dialog_w(void) {
    int tw = text_width(power_title(), 1), lw = text_width(power_line(), 0);
    int w = DIALOG_TEXT_X + (tw > lw ? tw : lw) + 20;
    return w > DIALOG_MIN_W ? w : DIALOG_MIN_W;
}

static gfx_rect_t power_button(int i) { /* 0 Cancel, 1 the action (the default) */
    int y = dialog_h() - 16 - (fh + 12);
    return gfx_rect(dialog_w() - 16 - (2 - i) * DIALOG_BUTTON_W - (1 - i) * 10, y, DIALOG_BUTTON_W, fh + 12);
}

static void draw_power(void) {
    gfx_surface_t* s = cykwin_window_surface(power_win);
    if (!s) return;
    int restart = power_how == RB_AUTOBOOT;
    gfx_clear(s, GFX_THEME_WINDOW);
    /* The icon: the action's own, in a round badge. */
    int failed = power_phase == POWER_FAILED || power_phase == POWER_STUCK;
    gfx_fill_rounded_rect(s, gfx_rect(16, 18, 32, 32), 16, failed ? GFX_THEME_CLOSE : GFX_THEME_NAVY);
    gfx_draw_icon(s, gfx_rect(24, 26, 16, 16), restart ? GFX_ICON_RESTART : GFX_ICON_POWER, GFX_WHITE);
    gfx_draw_text_ex(s, font, DIALOG_TEXT_X, 20, power_title(), -1, GFX_THEME_INK, GFX_TEXT_BOLD);
    gfx_draw_text(s, font, DIALOG_TEXT_X, 20 + fh + 6, power_line(), GFX_THEME_TEXT_DIM);
    static const char* const LABELS[2][2] = { { "Cancel", "Shut Down" }, { "Cancel", "Restart" } };
    for (int i = power_phase == POWER_FAILED ? 1 : 0; i < 2; i++) {
        gfx_rect_t r = power_button(i);
        const char* label = power_phase == POWER_FAILED ? "OK" : LABELS[restart][i];
        int held = i == power_pressed;
        gfx_color_t fill, line, ink = GFX_THEME_INK;
        if (i == 1) { /* the default button */
            int danger = power_phase == POWER_STUCK;
            fill = danger ? (held ? GFX_RGB(180, 30, 38) : GFX_THEME_CLOSE)
                          : (held ? GFX_THEME_ACCENT_DARK : GFX_THEME_ACCENT);
            line = danger ? GFX_RGB(180, 30, 38) : GFX_THEME_ACCENT_DARK;
            ink = GFX_WHITE;
        } else {
            fill = held ? GFX_THEME_PRESSED : GFX_THEME_SURFACE;
            line = GFX_THEME_BORDER_STRONG;
        }
        gfx_fill_rounded_rect(s, gfx_rect(r.x, r.y + 1, r.w, r.h), 6, GFX_RGBA(0, 0, 0, 24));
        gfx_fill_rounded_rect(s, r, 6, line);
        gfx_fill_rounded_rect(s, gfx_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 2), 5, fill);
        gfx_draw_text_ex(s, font, r.x + (r.w - text_width(label, 1)) / 2, r.y + (r.h - fh) / 2, label, -1, ink,
                         GFX_TEXT_BOLD);
    }
    cykwin_window_present(power_win, 0, 0);
}

static void close_power_dialog(void) {
    if (power_win) cykwin_window_destroy(power_win);
    power_win = 0;
    power_pressed = -1;
}

static void open_power(int how, int phase) {
    close_menu();
    close_power_dialog();
    power_how = how;
    power_phase = phase;
    int w = dialog_w(), h = dialog_h();
    power_win = cykwin_window_create(conn, how == RB_AUTOBOOT ? "Restart" : "Shut Down", (width - w) / 2,
                                     cykwin_screen_height(conn) / 3, w, h,
                                     CYKWIN_WINDOW_FIXED_SIZE | CYKWIN_WINDOW_OPAQUE);
    if (power_win) draw_power();
    else power_phase = POWER_NONE;
}

/* Restarts or powers off now; returns only if that failed. */
static void power_now(void) {
    sync();
    reboot(power_how);
    open_power(power_how, POWER_FAILED);
}

/* The user said yes: every window is asked to close, and the computer goes
 * when they all have (or, after CLOSE_WAIT_MS, the user is asked again). */
static void power_confirmed(void) {
    if (power_phase == POWER_STUCK) {
        close_power_dialog();
        power_now();
        return;
    }
    if (power_phase == POWER_FAILED) {
        close_power_dialog();
        power_phase = POWER_NONE;
        return;
    }
    close_power_dialog();
    if (about) {
        cykwin_window_destroy(about);
        about = 0;
    }
    power_phase = POWER_CLOSING;
    power_deadline = now_ms() + CLOSE_WAIT_MS;
    for (int i = 0; i < task_count; i++) cykwin_window_action(conn, tasks[i].serial, CYKWIN_ACTION_CLOSE);
    draw_bar();
}

static void power_cancel(void) {
    close_power_dialog();
    power_phase = POWER_NONE;
}

static void power_event(const cykwin_event_t* ev) {
    switch (ev->type) {
    case CYKWIN_EVENT_CLOSE: power_cancel(); break;
    case CYKWIN_EVENT_KEY:
        if (!ev->value) break;
        if (ev->key == CYK_KEY_ESC) power_phase == POWER_FAILED ? power_confirmed() : power_cancel();
        else if (ev->key == CYK_KEY_ENTER || ev->key == CYK_KEY_KPENTER) power_confirmed();
        break;
    case CYKWIN_EVENT_BUTTON:
        if (ev->button != CYK_BTN_LEFT) break;
        for (int i = power_phase == POWER_FAILED ? 1 : 0; i < 2; i++) {
            if (!gfx_rect_contains(power_button(i), ev->x, ev->y)) continue;
            if (ev->value) {
                power_pressed = i;
                draw_power();
            } else if (power_pressed == i) {
                if (i == 1) power_confirmed();
                else power_cancel();
                return;
            }
        }
        if (!ev->value && power_win && power_pressed >= 0) {
            power_pressed = -1;
            draw_power();
        }
        break;
    }
}

/* While closing: go when the windows are gone, ask again if they stay. */
static void power_poll(void) {
    if (power_phase != POWER_CLOSING) return;
    if (task_count == 0) power_now();
    else if ((int)(now_ms() - power_deadline) >= 0) open_power(power_how, POWER_STUCK);
}

/* ---- Menus ---------------------------------------------------------------- */

static item_t* add_item(const char* label, int action, int enabled) {
    if (item_count == item_cap) {
        int cap = item_cap ? item_cap * 2 : 16;
        item_t* n = (item_t*)realloc(items, (size_t)cap * sizeof(item_t));
        if (!n) return 0;
        items = n;
        item_cap = cap;
    }
    item_t* it = &items[item_count++];
    memset(it, 0, sizeof(*it));
    it->label = label;
    it->action = action;
    it->enabled = enabled;
    it->icon = -1;
    return it;
}

static int task_index(uint32_t serial) {
    for (int i = 0; i < task_count; i++)
        if (tasks[i].serial == serial) return i;
    return -1;
}

/* The window whose menus Edit, File and Settings show: the one last in use,
 * unless it is minimised. Gives its serial and menu version, 0 for none. */
static void app_wanted(uint32_t* serial, uint32_t* version) {
    int a = task_index(last_active);
    int usable = a >= 0 && !(tasks[a].state & CYKWIN_STATE_MINIMISED);
    *serial = usable ? tasks[a].serial : 0;
    *version = usable ? tasks[a].menu_version : 0;
}

/* Brings app_menu up to date; items of an open menu point into it, so this
 * is called only while building them. */
static void refresh_app_menu(void) {
    uint32_t serial, version;
    app_wanted(&serial, &version);
    if (serial == app_menu_serial && version == app_menu_version) return;
    free(app_menu);
    app_menu = 0;
    app_menu_count = 0;
    app_menu_serial = serial;
    app_menu_version = version;
    if (!serial || !version) return;
    int n = 0;
    app_menu = cykwin_menu_get(conn, serial, &n);
    if (app_menu) app_menu_count = n;
    else app_menu_serial = app_menu_version = 0; /* try again next time */
}

/* Edit, File or Settings: the window's items for that menu, then the
 * panel's own. */
static void build_app_items(int id) {
    item_t* it;
    refresh_app_menu();
    for (int k = 0; k < app_menu_count; k++) {
        const cykwin_menu_item_t* m = &app_menu[k];
        if (strcmp(m->menu, MENU_TITLES[id])) continue;
        if (m->flags & CYKWIN_MENU_SEPARATOR) {
            if (item_count && items[item_count - 1].label) add_item(0, DO_NOTHING, 0);
            continue;
        }
        if (!(it = add_item(m->label, DO_APP, !(m->flags & CYKWIN_MENU_DISABLED)))) continue;
        it->checked = (m->flags & CYKWIN_MENU_CHECKED) != 0;
        it->shortcut = m->shortcut;
        it->serial = app_menu_serial;
        it->app_id = m->id;
    }
    while (item_count && !items[item_count - 1].label) item_count--;
    int any = item_count > 0;
    if (id == MENU_EDIT && !any) {
        add_item(app_menu_serial ? "Nothing to edit here" : "No window in use", DO_NOTHING, 0);
    } else if (id == MENU_FILE) {
        if (any) add_item(0, DO_NOTHING, 0);
        if ((it = add_item("Close Window", DO_CLOSE, task_index(last_active) >= 0))) it->icon = GFX_ICON_CLOSE;
    } else if (id == MENU_SETTINGS) {
        if (any) add_item(0, DO_NOTHING, 0);
        if ((it = add_item("Desktop Settings...", DO_LAUNCH, 1))) it->command = SETTINGS_COMMAND;
    }
}

static void build_items(int id) {
    item_count = 0;
    if (id >= MENU_EDIT) {
        build_app_items(id);
        return;
    }
    item_t* it;
    if (id == MENU_HOME) {
        /* Pinned programs, then the folders. */
        for (int i = 0; i < entry_count; i++) {
            if (!entries[i].command) {
                add_item(0, DO_NOTHING, 0);
                continue;
            }
            if ((it = add_item(entries[i].label, DO_LAUNCH, 1))) {
                it->command = entries[i].command;
                it->tile = 1;
            }
        }
        scan_programs();
        if (found_count) qsort(found, (size_t)found_count, sizeof(found_t), found_order);
        int first = 1;
        const char* category = 0;
        for (int i = 0; i < found_count; i++) {
            if (!menu_program(i)) continue;
            const char* c = found[i].app->category;
            int open = open_folder && !strcmp(open_folder, c);
            if (!category || strcmp(category, c)) {
                if (first) add_item(0, DO_NOTHING, 0);
                first = 0;
                category = c;
                if ((it = add_item(c, DO_FOLDER, 1))) it->folder = open ? 2 : 1;
            }
            if (open && (it = add_item(found[i].app->name, DO_LAUNCH, 1))) {
                it->command = found[i].command;
                it->tile = 1;
                it->indent = 1;
            }
        }
        add_item(0, DO_NOTHING, 0);
        if ((it = add_item("About CykOS", DO_ABOUT, 1))) it->tile = 1;
        static const struct { const char* label; int action, icon; } POWER[] = {
            { "Log Out", DO_LOGOUT, GFX_ICON_LOGOUT },
            { "Restart", DO_RESTART, GFX_ICON_RESTART },
            { "Shut Down", DO_SHUT_DOWN, GFX_ICON_POWER },
        };
        for (int i = 0; i < 3; i++)
            if ((it = add_item(POWER[i].label, POWER[i].action, 1))) {
                it->icon = POWER[i].icon;
                it->footer = 1;
            }
    } else {
        int a = task_index(last_active);
        int can_act = a >= 0 && !(tasks[a].state & CYKWIN_STATE_MINIMISED);
        if ((it = add_item("Minimise Window", DO_MINIMISE, can_act))) it->icon = GFX_ICON_MINIMISE;
        if ((it = add_item("Close Window", DO_CLOSE, a >= 0))) it->icon = GFX_ICON_CLOSE;
        if (task_count) add_item(0, DO_NOTHING, 0);
        for (int i = 0; i < task_count; i++) {
            if (!(it = add_item(tasks[i].title[0] ? tasks[i].title : "(untitled)", DO_ACTIVATE, 1))) continue;
            it->serial = tasks[i].serial;
            it->checked = tasks[i].serial == last_active;
            it->dim = (tasks[i].state & CYKWIN_STATE_MINIMISED) != 0;
        }
    }
}

/* Where the items go in a card `w` wide; returns the card's height. */
static int layout_items(int id, int w) {
    int y = id == MENU_HOME ? HEADER_H + 3 + MENU_PAD : MENU_PAD;
    int footer = 0;
    for (int i = 0; i < item_count; i++) {
        if (items[i].footer) {
            footer++;
            continue;
        }
        int h = items[i].label ? ITEM_H : SEPARATOR_H;
        items[i].r = gfx_rect(MENU_PAD, y, w - 2 * MENU_PAD, h);
        y += h;
    }
    y += MENU_PAD;
    if (footer) {
        int bw = (w - 2 * 10 - (footer - 1) * 6) / footer, k = 0;
        for (int i = 0; i < item_count; i++)
            if (items[i].footer) {
                items[i].r = gfx_rect(10 + k * (bw + 6), y + (FOOTER_H - 32) / 2, bw, 32);
                k++;
            }
        y += FOOTER_H;
    }
    return y;
}

/* The item at a point in the menu window, if it can be chosen. */
static int item_at(int x, int y) {
    x -= menu_box.x - menu_wx;
    for (int i = 0; i < item_count; i++)
        if (items[i].label && items[i].enabled && gfx_rect_contains(items[i].r, x, y)) return i;
    return -1;
}

/* A colour of its own for a label. */
static gfx_color_t tile_colour(const char* label) {
    static const gfx_color_t COLOURS[] = {
        GFX_CYK_BLUE, GFX_CYK_RED, GFX_RGB(214, 154, 16), GFX_RGB(38, 156, 92),
        GFX_RGB(128, 82, 204), GFX_RGB(18, 146, 160), GFX_RGB(222, 98, 40),
    };
    unsigned int h = 0;
    for (const char* p = label; *p; p++) h = h * 31 + (unsigned char)*p;
    return COLOURS[h % (sizeof COLOURS / sizeof COLOURS[0])];
}

/* A launcher's tile: the label's first letter on a colour of its own. */
static void draw_tile(gfx_surface_t* s, int x, int y, const char* label, int about) {
    gfx_rect_t r = gfx_rect(x, y, 22, 22);
    if (about) {
        gfx_fill_rounded_rect(s, r, 6, GFX_THEME_NAVY);
        gfx_draw_cykos_mark_colour(s, x + 4, y + 4, 1, GFX_WHITE);
        return;
    }
    gfx_fill_rounded_rect(s, r, 6, tile_colour(label));
    char letter[2] = { label[0] >= 'a' && label[0] <= 'z' ? (char)(label[0] - 32) : label[0], 0 };
    gfx_draw_text_ex(s, font, x + (22 - cw) / 2, y + (22 - fh) / 2, letter, -1, GFX_WHITE, GFX_TEXT_BOLD);
}

/* A folder: a tab and a body in the category's colour, a lighter front
 * when it is open. */
static void draw_folder(gfx_surface_t* s, int x, int y, const char* label, int open) {
    gfx_color_t c = tile_colour(label);
    gfx_fill_rounded_rect(s, gfx_rect(x, y, 10, 6), 2, c);
    gfx_fill_rounded_rect(s, gfx_rect(x, y + 3, 22, 15), 3, c);
    gfx_fill_rounded_rect(s, gfx_rect(x + (open ? 3 : 0), y + 6, open ? 19 : 22, 12), 3,
                          open ? GFX_RGBA(255, 255, 255, 120) : GFX_RGBA(255, 255, 255, 60));
}

static void draw_menu(void) {
    gfx_surface_t* s = cykwin_window_surface(menu);
    if (!s) return;
    int ox = menu_box.x - menu_wx, w = menu_box.w, h = menu_box.h;
    int home = open_id == MENU_HOME;
    gfx_clear(s, GFX_TRANSPARENT);
    gfx_rect_t card = gfx_rect(ox, 0, w, h);
    gfx_draw_shadow(s, card, GFX_THEME_RADIUS, SHADOW);
    /* A card hanging from the bar: square at the top, rounded below. */
    gfx_fill_rounded_rect(s, card, GFX_THEME_RADIUS, GFX_THEME_BORDER);
    gfx_fill_rounded_rect(s, gfx_rect(ox + 1, 0, w - 2, h - 1), GFX_THEME_RADIUS - 1,
                          home ? GFX_THEME_WINDOW : GFX_THEME_SURFACE);
    int body_end = home ? h - FOOTER_H : h - GFX_THEME_RADIUS;
    gfx_fill_rect(s, gfx_rect(ox + 1, 0, w - 2, body_end), GFX_THEME_SURFACE);
    if (home) {
        /* The header continues the Home tab; the band sets it off. */
        gfx_fill_rect(s, gfx_rect(ox, 0, w, HEADER_H), GFX_THEME_NAVY);
        gfx_draw_cykos_mark_colour(s, ox + 16, (HEADER_H - 2 * GFX_CYKOS_MARK_SIZE) / 2, 2, GFX_WHITE);
        int tx = ox + 16 + 2 * GFX_CYKOS_MARK_SIZE + 14;
        gfx_draw_text_ex(s, font, tx, HEADER_H / 2 - fh, "CykOS-x86", -1, GFX_WHITE, GFX_TEXT_BOLD);
        char date[64];
        time_t now = time(0);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(date, sizeof date, "%A, %d %B", &tm);
        gfx_draw_text(s, font, tx, HEADER_H / 2 + 1, date, GFX_RGB(178, 190, 214));
        gfx_draw_cykos_band(s, gfx_rect(ox, HEADER_H, w, 3), 1);
        gfx_fill_rect(s, gfx_rect(ox + 1, h - FOOTER_H, w - 2, 1), GFX_THEME_BORDER);
    }
    for (int i = 0; i < item_count; i++) {
        item_t* it = &items[i];
        gfx_rect_t r = gfx_rect(ox + it->r.x, it->r.y, it->r.w, it->r.h);
        if (!it->label) {
            gfx_fill_rect(s, gfx_rect(r.x + 8, r.y + r.h / 2, r.w - 16, 1), GFX_THEME_BORDER);
            continue;
        }
        int hover = i == hover_item;
        gfx_color_t ink = !it->enabled || it->dim ? GFX_THEME_TEXT_DIM : GFX_THEME_INK;
        int ty = r.y + (r.h - fh) / 2;
        if (it->footer) {
            int danger = it->action == DO_SHUT_DOWN;
            gfx_color_t fill = hover ? (danger ? GFX_THEME_CLOSE : GFX_THEME_ACCENT) : GFX_THEME_SURFACE;
            if (hover) ink = GFX_WHITE;
            gfx_fill_rounded_rect(s, r, 7, hover ? fill : GFX_THEME_BORDER);
            gfx_fill_rounded_rect(s, gfx_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 2), 6, fill);
            int cw_ = 14 + 7 + text_width(it->label, 1), x = r.x + (r.w - cw_) / 2;
            gfx_draw_icon(s, gfx_rect(x, r.y + (r.h - 14) / 2, 14, 14), it->icon,
                          hover ? GFX_WHITE : danger ? GFX_THEME_CLOSE : GFX_THEME_INK);
            gfx_draw_text_ex(s, font, x + 21, ty, it->label, -1, ink, GFX_TEXT_BOLD);
            continue;
        }
        if (hover) gfx_fill_rounded_rect(s, r, 6, GFX_THEME_ACCENT_SOFT);
        int x = r.x + 10 + (it->indent ? INDENT : 0);
        if (it->indent) /* a guide line along the open folder */
            gfx_fill_rect(s, gfx_rect(r.x + 20, r.y, 1, r.h), GFX_THEME_BORDER);
        if (it->folder) {
            draw_folder(s, x, r.y + (r.h - 18) / 2, it->label, it->folder == 2);
            draw_fitted(s, x + 32, ty, it->label, r.x + r.w - 30 - x - 32, ink, GFX_TEXT_BOLD);
            /* A chevron: right while closed, down while open. */
            float cx = (float)(r.x + r.w - 16), cy = (float)(r.y + r.h / 2);
            if (it->folder == 2) {
                gfx_stroke_line(s, cx - 4, cy - 2, cx, cy + 2, 1.6f, GFX_THEME_TEXT_DIM);
                gfx_stroke_line(s, cx, cy + 2, cx + 4, cy - 2, 1.6f, GFX_THEME_TEXT_DIM);
            } else {
                gfx_stroke_line(s, cx - 2, cy - 4, cx + 2, cy, 1.6f, GFX_THEME_TEXT_DIM);
                gfx_stroke_line(s, cx + 2, cy, cx - 2, cy + 4, 1.6f, GFX_THEME_TEXT_DIM);
            }
            continue;
        }
        int right = r.x + r.w - 8;
        if (it->shortcut) {
            int sw = text_width(it->shortcut, 0);
            gfx_draw_text(s, font, r.x + r.w - 10 - sw, ty, it->shortcut, GFX_THEME_TEXT_DIM);
            right -= sw + 14;
        }
        if (it->tile) {
            draw_tile(s, x, r.y + (r.h - 22) / 2, it->label, it->action == DO_ABOUT);
            x += 32;
        } else {
            if (it->icon >= 0)
                gfx_draw_icon(s, gfx_rect(x + 2, r.y + (r.h - 12) / 2, 12, 12), it->icon, ink);
            else if (it->checked)
                gfx_draw_icon(s, gfx_rect(x + 1, r.y + (r.h - 14) / 2, 14, 14), GFX_ICON_CHECK, GFX_THEME_ACCENT);
            x += 26;
        }
        draw_fitted(s, x, ty, it->label, right - x, ink, it->checked && it->action != DO_APP ? GFX_TEXT_BOLD : 0);
    }
    cykwin_window_present(menu, 0, 0);
}

static void close_menu(void) {
    if (!menu) return;
    cykwin_window_destroy(menu);
    menu = 0;
    closed_id = open_id;
    closed_at = now_ms();
    open_id = -1;
    hover_item = -1;
}

static void open_menu(int id) {
    close_menu();
    close_tooltip();
    build_items(id);
    int w = id == MENU_HOME ? HOME_MIN_W : MENU_MIN_W;
    for (int i = 0; i < item_count; i++)
        if (items[i].label && !items[i].footer) {
            int tw = text_width(items[i].label, 1) + 2 * MENU_PAD + 10 + 32 + 16 + (items[i].indent ? INDENT : 0) +
                     (items[i].folder ? 24 : 0) + (items[i].shortcut ? text_width(items[i].shortcut, 0) + 14 : 0);
            if (tw > w) w = tw;
        }
    if (w > width / 2) w = width / 2;
    int h = layout_items(id, w);
    gfx_rect_t t = tab_rect(id);
    int x = t.x;
    if (x + w + 4 > width) x = width - w - 4;
    menu_box = gfx_rect(x, BAR_H, w, h);
    /* Room around the card for its shadow, within the screen. */
    menu_wx = x - SHADOW > 0 ? x - SHADOW : 0;
    menu_wy = BAR_H;
    int ww = x + w + SHADOW < width ? x + w + SHADOW - menu_wx : width - menu_wx;
    menu = cykwin_window_create(conn, "Menu", menu_wx, menu_wy, ww, h + SHADOW, CYKWIN_WINDOW_POPUP);
    if (!menu) return;
    open_id = id;
    hover_item = -1;
    draw_menu();
}

static void set_hover(int i);

/* Opens or closes a folder of the Home menu, which is laid out again; the
 * highlight stays on the folder. */
static void toggle_folder(const char* category) {
    int open = !(open_folder && !strcmp(open_folder, category));
    char* name = dup_text(category);
    if (!name) return;
    free(open_folder);
    open_folder = open ? dup_text(name) : 0;
    open_menu(MENU_HOME);
    for (int k = 0; k < item_count; k++)
        if (items[k].folder && !strcmp(items[k].label, name)) set_hover(k);
    free(name);
}

static void choose(int i) {
    if (i >= 0 && i < item_count && items[i].action == DO_FOLDER) {
        toggle_folder(items[i].label);
        return;
    }
    item_t it = i >= 0 && i < item_count ? items[i] : (item_t){ 0 };
    close_menu();
    if (!it.label || !it.enabled) return;
    switch (it.action) {
    case DO_LAUNCH: launch(it.command); break;
    case DO_ABOUT: open_about(); break;
    case DO_ACTIVATE: cykwin_window_action(conn, it.serial, CYKWIN_ACTION_ACTIVATE); break;
    case DO_MINIMISE: cykwin_window_action(conn, last_active, CYKWIN_ACTION_MINIMISE); break;
    case DO_CLOSE: cykwin_window_action(conn, last_active, CYKWIN_ACTION_CLOSE); break;
    case DO_APP: cykwin_menu_activate(conn, it.serial, it.app_id); break;
    case DO_LOGOUT: quit = 1; break;
    case DO_RESTART: open_power(RB_AUTOBOOT, POWER_ASK); break;
    case DO_SHUT_DOWN: open_power(RB_POWER_OFF, POWER_ASK); break;
    }
}

/* The next item from `from` in direction `dir` that can be chosen. */
static int step_item(int from, int dir) {
    int i = from;
    for (int n = 0; n < item_count; n++) {
        i = i < 0 ? (dir > 0 ? 0 : item_count - 1) : (i + dir + item_count) % item_count;
        if (items[i].label && items[i].enabled) return i;
    }
    return -1;
}

static void set_hover(int i) {
    if (i == hover_item) return;
    hover_item = i;
    draw_menu();
}

/* ---- Windows -------------------------------------------------------------- */

static void window_info(const cykwin_event_t* ev) {
    int i = task_index(ev->serial);
    if (ev->removed) {
        if (i >= 0) {
            memmove(&tasks[i], &tasks[i + 1], (size_t)(task_count - i - 1) * sizeof(task_t));
            task_count--;
        }
        if (ev->serial == last_active) last_active = 0;
        return;
    }
    if (i < 0) {
        if (task_count == task_cap) {
            int cap = task_cap ? task_cap * 2 : 16;
            task_t* t = (task_t*)realloc(tasks, (size_t)cap * sizeof(task_t));
            if (!t) return;
            tasks = t;
            task_cap = cap;
        }
        i = task_count++;
        tasks[i].serial = ev->serial;
    }
    tasks[i].state = ev->state;
    tasks[i].menu_version = ev->menu_version;
    snprintf(tasks[i].title, sizeof(tasks[i].title), "%s", ev->message);
    if (ev->state & CYKWIN_STATE_FOCUSED) last_active = ev->serial;
}

/* ---- Pointer and keys ----------------------------------------------------- */

/* Pointer events on the bar. While the button is held after a press on the
 * bar, the bar keeps getting them wherever the pointer goes, so it also
 * follows the pointer over the open menu. */
static void bar_pointer(const cykwin_event_t* ev) {
    int leave = ev->type == CYKWIN_EVENT_POINTER_LEAVE;
    int over = leave ? STATUS_NONE
               : gfx_rect_contains(clock_rect(), ev->x, ev->y) ? STATUS_CLOCK
               : gfx_rect_contains(net_rect(), ev->x, ev->y)   ? STATUS_NET
                                                               : STATUS_NONE;
    int redraw = 0;
    if (over != hover_status) {
        hover_status = over;
        hover_status_since = now_ms();
        tooltip_done = 0;
        close_tooltip();
        redraw = 1;
    }
    int t = leave ? -1 : tab_at(ev->x, ev->y);
    if (t != hover_tab) {
        hover_tab = t;
        redraw = 1;
    }
    if (ev->type == CYKWIN_EVENT_BUTTON && ev->button == CYK_BTN_LEFT) {
        if (ev->value == 1) {
            /* A press on the tab of the menu that was just closed by this
             * same press closes it for good. */
            if (t >= 0 && !(t == closed_id && now_ms() - closed_at < CLOSE_GUARD_MS)) {
                open_menu(t);
                tracking = 1;
            }
        } else if (tracking) {
            tracking = 0;
            if (hover_item >= 0) choose(hover_item);
            else if (t < 0 || t != open_id) close_menu();
            /* else let go on the tab: the menu stays open */
        }
        draw_bar();
        return;
    }
    if (open_id >= 0 && t >= 0 && t != open_id) {
        open_menu(t);
        redraw = 1;
    }
    if (tracking && menu) set_hover(leave ? -1 : item_at(ev->x - menu_wx, ev->y - menu_wy));
    if (redraw) draw_bar();
}

/* Left and Right: into and out of folders, along Home's power buttons, or
 * else to the next menu. */
static void menu_sideways(int dir) {
    if (hover_item >= 0 && open_id == MENU_HOME) {
        item_t* h = &items[hover_item];
        if (h->folder == 1 && dir > 0) {
            toggle_folder(h->label);
            return;
        }
        if (h->folder == 2 && dir > 0) {
            set_hover(step_item(hover_item, 1));
            return;
        }
        if (h->folder == 2 && dir < 0) {
            toggle_folder(h->label);
            return;
        }
        if (h->indent && dir < 0) {
            int k = hover_item;
            while (k > 0 && !items[k].folder) k--;
            toggle_folder(items[k].label);
            return;
        }
    }
    if (hover_item >= 0 && items[hover_item].footer) {
        int next = hover_item + dir;
        if (next >= 0 && next < item_count && items[next].footer) {
            set_hover(next);
            return;
        }
    }
    open_menu((open_id + (dir < 0 ? MENU_COUNT - 1 : 1)) % MENU_COUNT);
    set_hover(step_item(-1, 1));
}

static void menu_event(const cykwin_event_t* ev) {
    switch (ev->type) {
    case CYKWIN_EVENT_POINTER_MOTION:
    case CYKWIN_EVENT_POINTER_ENTER:
    case CYKWIN_EVENT_POINTER_LEAVE:
        set_hover(ev->type == CYKWIN_EVENT_POINTER_LEAVE ? -1 : item_at(ev->x, ev->y));
        break;
    case CYKWIN_EVENT_BUTTON:
        if (!ev->value && ev->button == CYK_BTN_LEFT) {
            int i = item_at(ev->x, ev->y);
            /* A click on the shadow, outside the card, closes the menu. */
            int ox = menu_box.x - menu_wx;
            if (i >= 0 || !gfx_rect_contains(gfx_rect(ox, 0, menu_box.w, menu_box.h), ev->x, ev->y)) choose(i);
        }
        break;
    case CYKWIN_EVENT_KEY:
        if (!ev->value) break;
        if (ev->key == CYK_KEY_ESC || ev->key == CYK_KEY_LEFTMETA || ev->key == CYK_KEY_RIGHTMETA) {
            close_menu();
        } else if (ev->key == CYK_KEY_UP || ev->key == CYK_KEY_DOWN) {
            set_hover(step_item(hover_item, ev->key == CYK_KEY_UP ? -1 : 1));
        } else if (ev->key == CYK_KEY_LEFT || ev->key == CYK_KEY_RIGHT) {
            menu_sideways(ev->key == CYK_KEY_LEFT ? -1 : 1);
        } else if (ev->key == CYK_KEY_ENTER || ev->key == CYK_KEY_KPENTER) {
            choose(hover_item);
        }
        break;
    case CYKWIN_EVENT_CLOSE: close_menu(); break;
    }
}

int main(int argc, char** argv) {
    const char* config = DEFAULT_CONFIG;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) config = argv[++i];
        else {
            fprintf(stderr, "usage: cykpanel [-c CONFIG]\n");
            return 2;
        }
    }
    load_config(config);
    conn = cykwin_connect("cykpanel");
    if (!conn) {
        fprintf(stderr, "cykpanel: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    font = gfx_font_default();
    cw = gfx_font_width(font);
    fh = gfx_font_height(font);
    width = cykwin_screen_width(conn);
    bar = cykwin_window_create(conn, "Bar", 0, 0, width, BAR_H, CYKWIN_WINDOW_DOCK | CYKWIN_WINDOW_OPAQUE);
    if (!bar || cykwin_subscribe(conn) < 0) {
        fprintf(stderr, "cykpanel: %s\n", strerror(errno));
        return 1;
    }
    update_clock();
    update_net();
    draw_bar();
    while (!quit) {
        int timeout = power_phase == POWER_CLOSING ? 100 : 1000;
        if (hover_status && !tooltip_done) {
            int left = TOOLTIP_DELAY_MS - (int)(now_ms() - hover_status_since);
            timeout = left > 0 ? left : 0;
        }
        cykwin_event_t ev;
        int r = cykwin_next_event(conn, &ev, timeout);
        if (r < 0) break; /* the server has gone */
        reap();
        int redraw = update_clock();
        if (update_net()) redraw = 1;
        if (r > 0) {
            int was_open = open_id;
            if (ev.type == CYKWIN_EVENT_WINDOW_INFO) {
                int before = task_count;
                window_info(&ev);
                if (task_count != before) redraw = 1; /* the Windows tab's count */
                /* An open Edit, File or Settings follows the window in use
                 * and its menu. */
                uint32_t serial, version;
                app_wanted(&serial, &version);
                if (open_id >= MENU_EDIT && (serial != app_menu_serial || version != app_menu_version)) {
                    int t = tracking;
                    open_menu(open_id);
                    tracking = t;
                }
            } else if (ev.window == bar) {
                if (ev.type >= CYKWIN_EVENT_POINTER_ENTER && ev.type <= CYKWIN_EVENT_BUTTON) {
                    bar_pointer(&ev);
                } else if (ev.type == CYKWIN_EVENT_KEY && ev.value &&
                           (ev.key == CYK_KEY_LEFTMETA || ev.key == CYK_KEY_RIGHTMETA)) {
                    if (menu) close_menu();
                    else {
                        open_menu(MENU_HOME);
                        set_hover(step_item(-1, 1));
                    }
                }
            } else if (menu && ev.window == menu) {
                menu_event(&ev);
            } else if (power_win && ev.window == power_win) {
                power_event(&ev);
            } else if (about && ev.window == about) {
                if (ev.type == CYKWIN_EVENT_CLOSE ||
                    (ev.type == CYKWIN_EVENT_KEY && ev.value &&
                     (ev.key == CYK_KEY_ESC || ev.key == CYK_KEY_ENTER || ev.key == CYK_KEY_KPENTER))) {
                    cykwin_window_destroy(about);
                    about = 0;
                }
            } else if (tooltip && ev.window == tooltip && ev.type == CYKWIN_EVENT_CLOSE) {
                close_tooltip();
            }
            if (open_id != was_open) redraw = 1; /* a tab's look */
        }
        power_poll();
        if (hover_status && !tooltip_done && !menu && (int)(now_ms() - hover_status_since) >= TOOLTIP_DELAY_MS) {
            tooltip_done = 1;
            open_tooltip(hover_status);
        }
        if (redraw && !quit) draw_bar();
    }
    cykwin_disconnect(conn);
    return quit ? 0 : 1;
}
