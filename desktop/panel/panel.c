/* cykpanel - the CykOS desktop taskbar.
 *
 *   cykpanel [-c CONFIG]
 *
 * A dock along the bottom of the screen with a Programs menu, a button
 * for every window (click to bring it up, click the active one to minimise
 * it) and a clock. The menu lists the programs in CONFIG (default
 * /etc/cykde/launcher.conf), one "Label = command arguments" per line, and
 * ends with "Log out", which makes cykpanel exit with status 0; startde ends
 * the session when the panel exits. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cykos/syscall.h>
#include <cykwin.h>

#define DEFAULT_CONFIG "/etc/cykde/launcher.conf"
#define PANEL_H 34
#define MAX_ENTRIES 32
#define MAX_WINDOWS 64
#define MENU_W 240
#define ITEM_H 30
#define MENU_PAD 6

typedef struct {
    char label[48];
    char command[192];
} entry_t;

typedef struct {
    uint32_t serial;
    unsigned int state;
    char title[CYKWIN_TITLE_MAX];
} task_t;

static cykwin_conn_t* conn;
static cykwin_window_t* panel;
static cykwin_window_t* menu;
static const gfx_font_t* font;
static int width;
static entry_t entries[MAX_ENTRIES];
static int entry_count;
static task_t tasks[MAX_WINDOWS];
static int task_count;
static int hover_task = -1, hover_menu_button, hover_item = -1;
static char clock_text[32];
static unsigned int menu_closed_at;
static int quit;

static unsigned int now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

/* ---- Configuration -------------------------------------------------------- */

static char* trim(char* s) {
    while (*s == ' ' || *s == '\t') s++;
    char* e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
    return s;
}

static void add_entry(const char* label, const char* command) {
    if (entry_count == MAX_ENTRIES) return;
    entry_t* e = &entries[entry_count++];
    snprintf(e->label, sizeof(e->label), "%s", label);
    snprintf(e->command, sizeof(e->command), "%s", command);
}

static void load_config(const char* path) {
    FILE* f = fopen(path, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char* s = trim(line);
            char* eq = strchr(s, '=');
            if (!*s || *s == '#' || !eq) continue;
            *eq = 0;
            char *label = trim(s), *command = trim(eq + 1);
            if (*label && *command) add_entry(label, command);
        }
        fclose(f);
    }
    if (!entry_count) add_entry("Terminal", "/usr/bin/cykterm.bin");
}

/* ---- Starting programs ---------------------------------------------------- */

static void launch(const char* command) {
    char buf[192];
    snprintf(buf, sizeof(buf), "%s", command);
    char* argv[16];
    int argc = 0;
    for (char* tok = strtok(buf, " \t"); tok && argc < 15; tok = strtok(0, " \t")) argv[argc++] = tok;
    argv[argc] = 0;
    if (!argc) return;
    pid_t pid = fork();
    if (pid == 0) {
        /* Not in the panel's session: Ctrl+C in a terminal must not reach it. */
        setsid();
        for (int fd = 3; fd < 64; fd++) close(fd);
        execv(argv[0], argv);
        _exit(127);
    }
}

static void reap(void) {
    int status;
    while (waitpid(-1, &status, WNOHANG) > 0) {}
}

/* ---- Drawing -------------------------------------------------------------- */

/* Draws `text` cut to `max_w` pixels, ending with ".." if it had to be cut. */
static void draw_fitted(gfx_surface_t* s, int x, int y, const char* text, int max_w, gfx_color_t color) {
    int cw = gfx_font_width(font);
    int chars = gfx_utf8_length(text, -1);
    if (chars * cw <= max_w) {
        gfx_draw_text(s, font, x, y, text, color);
        return;
    }
    int keep = max_w / cw - 2;
    if (keep < 0) keep = 0;
    const char* p = text;
    const char* end = text + strlen(text);
    for (int i = 0; i < keep && p < end; i++) gfx_utf8_next(&p, end);
    int nx = gfx_draw_text_ex(s, font, x, y, text, (int)(p - text), color, 0);
    gfx_draw_text(s, font, nx, y, "..", color);
}

static gfx_rect_t menu_button_rect(void) { return gfx_rect(4, 3, 112, PANEL_H - 6); }

static int clock_width(void) { return (int)strlen(clock_text) * gfx_font_width(font) + 24; }

static gfx_rect_t task_rect(int i) {
    int left = 124, right = width - clock_width() - 8;
    int each = task_count ? (right - left) / task_count : 0;
    if (each > 200) each = 200;
    return gfx_rect(left + i * each, 3, each - 4, PANEL_H - 6);
}

static void draw_panel(void) {
    gfx_surface_t* s = cykwin_window_surface(panel);
    if (!s) return;
    int fh = gfx_font_height(font);
    gfx_fill_gradient(s, gfx_rect(0, 0, width, PANEL_H), GFX_RGB(44, 48, 64), GFX_RGB(24, 26, 36),
                      GFX_GRADIENT_VERTICAL);
    gfx_fill_rect(s, gfx_rect(0, 0, width, 1), GFX_RGB(90, 98, 124));

    /* Applications. */
    gfx_rect_t mb = menu_button_rect();
    gfx_color_t mc = menu ? GFX_RGB(70, 116, 200) : hover_menu_button ? GFX_RGB(64, 72, 96) : GFX_RGB(52, 58, 78);
    gfx_fill_rounded_rect(s, mb, 6, mc);
    for (int i = 0; i < 3; i++) gfx_fill_rect(s, gfx_rect(mb.x + 10, mb.y + 8 + i * 5, 12, 2), GFX_RGB(230, 234, 245));
    gfx_draw_text(s, font, mb.x + 30, mb.y + (mb.h - fh) / 2, "Programs", GFX_RGB(240, 242, 250));

    /* Windows. */
    for (int i = 0; i < task_count; i++) {
        gfx_rect_t r = task_rect(i);
        if (r.w < 24) break;
        const task_t* t = &tasks[i];
        int focused = (t->state & CYKWIN_STATE_FOCUSED) != 0, minimised = (t->state & CYKWIN_STATE_MINIMISED) != 0;
        gfx_color_t bg = focused ? GFX_RGB(64, 96, 160) : hover_task == i ? GFX_RGB(60, 66, 88) : GFX_RGB(40, 44, 60);
        gfx_fill_rounded_rect(s, r, 5, bg);
        if (focused) gfx_fill_rect(s, gfx_rect(r.x + 6, r.y + r.h - 2, r.w - 12, 2), GFX_RGB(140, 180, 255));
        gfx_fill_rounded_rect(s, gfx_rect(r.x + 8, r.y + (r.h - 10) / 2, 10, 10), 2,
                              minimised ? GFX_RGB(110, 114, 130) : GFX_RGB(120, 170, 250));
        draw_fitted(s, r.x + 24, r.y + (r.h - fh) / 2, t->title[0] ? t->title : "(untitled)", r.w - 30,
                    minimised ? GFX_RGB(150, 154, 170) : GFX_RGB(236, 238, 246));
    }

    /* The clock. */
    int cw = clock_width();
    gfx_draw_text(s, font, width - cw + 12, (PANEL_H - fh) / 2, clock_text, GFX_RGB(236, 238, 246));
    cykwin_window_present(panel, 0, 0);
}

static int update_clock(void) {
    char text[32];
    time_t now = time(0);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(text, sizeof(text), "%a %d %b  %H:%M", &tm);
    if (!strcmp(text, clock_text)) return 0;
    strcpy(clock_text, text);
    return 1;
}

/* ---- The menu ------------------------------------------------------------- */

static int menu_items(void) { return entry_count + 1; } /* + Log out */
static int menu_height(void) { return MENU_PAD * 2 + menu_items() * ITEM_H + 9; }

static gfx_rect_t item_rect(int i) {
    int y = MENU_PAD + i * ITEM_H + (i == entry_count ? 9 : 0);
    return gfx_rect(MENU_PAD, y, MENU_W - 2 * MENU_PAD, ITEM_H);
}

static int item_at(int x, int y) {
    for (int i = 0; i < menu_items(); i++)
        if (gfx_rect_contains(item_rect(i), x, y)) return i;
    return -1;
}

static void draw_menu(void) {
    gfx_surface_t* s = cykwin_window_surface(menu);
    if (!s) return;
    int h = menu_height(), fh = gfx_font_height(font);
    gfx_clear(s, GFX_TRANSPARENT);
    gfx_fill_rounded_rect(s, gfx_rect(0, 0, MENU_W, h), 8, GFX_RGBA(32, 36, 50, 244));
    gfx_draw_rounded_rect(s, gfx_rect(0, 0, MENU_W, h), 8, 1, GFX_RGB(84, 92, 120));
    for (int i = 0; i < menu_items(); i++) {
        gfx_rect_t r = item_rect(i);
        if (i == hover_item) gfx_fill_rounded_rect(s, r, 5, GFX_RGB(64, 104, 184));
        const char* label = i < entry_count ? entries[i].label : "Log out";
        draw_fitted(s, r.x + 12, r.y + (r.h - fh) / 2, label, r.w - 20, GFX_RGB(236, 238, 246));
    }
    int sep = item_rect(entry_count).y - 5;
    gfx_fill_rect(s, gfx_rect(MENU_PAD + 4, sep, MENU_W - 2 * MENU_PAD - 8, 1), GFX_RGB(70, 76, 100));
    cykwin_window_present(menu, 0, 0);
}

static void open_menu(void) {
    int h = menu_height();
    menu = cykwin_window_create(conn, "Programs", 4, cykwin_screen_height(conn) - PANEL_H - h - 4, MENU_W, h,
                                CYKWIN_WINDOW_POPUP);
    if (!menu) return;
    hover_item = -1;
    draw_menu();
}

static void close_menu(void) {
    if (!menu) return;
    cykwin_window_destroy(menu);
    menu = 0;
    menu_closed_at = now_ms();
}

static void choose(int item) {
    close_menu();
    if (item < 0) return;
    if (item == entry_count) quit = 1;
    else launch(entries[item].command);
}

/* ---- Windows -------------------------------------------------------------- */

static void window_info(const cykwin_event_t* ev) {
    int i = 0;
    while (i < task_count && tasks[i].serial != ev->serial) i++;
    if (ev->removed) {
        if (i < task_count) {
            memmove(&tasks[i], &tasks[i + 1], (size_t)(task_count - i - 1) * sizeof(task_t));
            task_count--;
        }
        return;
    }
    if (i == task_count) {
        if (task_count == MAX_WINDOWS) return;
        task_count++;
        tasks[i].serial = ev->serial;
    }
    tasks[i].state = ev->state;
    snprintf(tasks[i].title, sizeof(tasks[i].title), "%s", ev->message);
}

static int task_at(int x, int y) {
    for (int i = 0; i < task_count; i++)
        if (gfx_rect_contains(task_rect(i), x, y)) return i;
    return -1;
}

static void panel_pointer(const cykwin_event_t* ev) {
    int over_button = gfx_rect_contains(menu_button_rect(), ev->x, ev->y);
    int t = task_at(ev->x, ev->y);
    if (ev->type == CYKWIN_EVENT_POINTER_LEAVE) over_button = 0, t = -1;
    int changed = over_button != hover_menu_button || t != hover_task;
    hover_menu_button = over_button;
    hover_task = t;
    if (ev->type == CYKWIN_EVENT_BUTTON && ev->value == 1 && ev->button == CYK_BTN_LEFT) {
        if (over_button) {
            /* A click on the button while the menu is open closes it; the
             * server has already asked the menu to close by then. */
            if (menu) close_menu();
            else if (now_ms() - menu_closed_at > 300) open_menu();
            changed = 1;
        } else if (t >= 0) {
            const task_t* k = &tasks[t];
            int active = (k->state & CYKWIN_STATE_FOCUSED) && !(k->state & CYKWIN_STATE_MINIMISED);
            cykwin_window_action(conn, k->serial, active ? CYKWIN_ACTION_MINIMISE : CYKWIN_ACTION_ACTIVATE);
        }
    } else if (ev->type == CYKWIN_EVENT_BUTTON && ev->value == 1 && ev->button == CYK_BTN_MIDDLE && t >= 0) {
        cykwin_window_action(conn, tasks[t].serial, CYKWIN_ACTION_CLOSE);
    }
    if (changed) draw_panel();
}

static void menu_event(const cykwin_event_t* ev) {
    switch (ev->type) {
    case CYKWIN_EVENT_POINTER_MOTION:
    case CYKWIN_EVENT_POINTER_ENTER:
    case CYKWIN_EVENT_POINTER_LEAVE: {
        int i = ev->type == CYKWIN_EVENT_POINTER_LEAVE ? -1 : item_at(ev->x, ev->y);
        if (i != hover_item) {
            hover_item = i;
            draw_menu();
        }
        break;
    }
    case CYKWIN_EVENT_BUTTON:
        if (!ev->value) choose(item_at(ev->x, ev->y));
        break;
    case CYKWIN_EVENT_KEY:
        if (!ev->value) break;
        if (ev->key == CYK_KEY_ESC) {
            close_menu();
        } else if (ev->key == CYK_KEY_UP || ev->key == CYK_KEY_DOWN) {
            int n = menu_items();
            hover_item = ev->key == CYK_KEY_UP ? (hover_item <= 0 ? n - 1 : hover_item - 1) : (hover_item + 1) % n;
            draw_menu();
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
    width = cykwin_screen_width(conn);
    panel = cykwin_window_create(conn, "Panel", 0, cykwin_screen_height(conn) - PANEL_H, width, PANEL_H,
                                 CYKWIN_WINDOW_DOCK | CYKWIN_WINDOW_OPAQUE);
    if (!panel || cykwin_subscribe(conn) < 0) {
        fprintf(stderr, "cykpanel: %s\n", strerror(errno));
        return 1;
    }
    update_clock();
    draw_panel();
    while (!quit) {
        cykwin_event_t ev;
        int r = cykwin_next_event(conn, &ev, 1000);
        if (r < 0) break; /* the server has gone */
        reap();
        int redraw = update_clock();
        if (r > 0) {
            if (ev.type == CYKWIN_EVENT_WINDOW_INFO) {
                window_info(&ev);
                redraw = 1;
            } else if (ev.window == panel) {
                if (ev.type >= CYKWIN_EVENT_POINTER_ENTER && ev.type <= CYKWIN_EVENT_BUTTON) panel_pointer(&ev);
            } else if (menu && ev.window == menu) {
                menu_event(&ev);
                redraw = 1; /* the menu button's colour */
            }
        }
        if (redraw && !quit) draw_panel();
    }
    cykwin_disconnect(conn);
    return quit ? 0 : 1;
}
