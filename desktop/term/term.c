/* cykterm - the CykOS terminal window.
 *
 *   cykterm [-g COLSxROWS] [-d DIRECTORY] [-e PROGRAM [ARGUMENTS...]]
 *
 * Runs PROGRAM (default /usr/bin/sh.bin) in DIRECTORY (default $HOME) on a
 * pseudo-terminal
 * and shows it in a window, emulating the common subset of an xterm
 * (TERM=xterm-256color): cursor movement and scrolling regions, erasing and
 * inserting, 16, 256 and 24-bit colours with bold, underline and inverse,
 * the alternate screen, application cursor keys and window titles.
 *
 * Shift+PageUp/PageDown or the wheel scroll back through 1000 lines.
 * Dragging selects text and copies it; the middle button, Shift+Insert or
 * Ctrl+Shift+V pastes; Ctrl+Shift+C copies the selection again. The desktop
 * bar's File and Edit menus have New Terminal, Copy and Paste. Resizing the
 * window resizes the terminal. The window closes when the program exits.
 *
 * The console shell (CykShell) drives the text screen itself and cannot run
 * on a pseudo-terminal, so the default is sh; programs that write through
 * standard output work, those that draw on the text console do not. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <cykwin.h>

CYKWIN_APP("Terminal", "Accessories", ""); /* for the Home menu (cykwin.h) */

#define PAD 4
#define HISTORY_MAX 1000
#define MIN_COLS 20
#define MIN_ROWS 4

enum {
    A_BOLD = 1,
    A_UNDERLINE = 2,
    A_INVERSE = 4,
    A_DIM = 8,
    A_HIDDEN = 16,
};

typedef struct {
    uint32_t ch;
    gfx_color_t fg, bg;
    uint16_t attr;
} cell_t;

typedef struct {
    int x, y;
    gfx_color_t fg, bg;
    uint16_t attr;
    int graphics; /* DEC line drawing in G0 */
} saved_t;

static const gfx_color_t PALETTE[16] = {
    GFX_RGB(0x1d, 0x1f, 0x27), GFX_RGB(0xcd, 0x3f, 0x45), GFX_RGB(0x5e, 0xb0, 0x5b), GFX_RGB(0xd9, 0xa9, 0x3c),
    GFX_RGB(0x3f, 0x7f, 0xd6), GFX_RGB(0xa9, 0x5e, 0xc4), GFX_RGB(0x3a, 0xab, 0xb5), GFX_RGB(0xc5, 0xc8, 0xd0),
    GFX_RGB(0x5c, 0x61, 0x70), GFX_RGB(0xf0, 0x60, 0x66), GFX_RGB(0x8a, 0xd8, 0x7a), GFX_RGB(0xf2, 0xcc, 0x60),
    GFX_RGB(0x6f, 0xa6, 0xf5), GFX_RGB(0xcf, 0x8a, 0xe8), GFX_RGB(0x62, 0xd4, 0xdc), GFX_RGB(0xf6, 0xf7, 0xfa),
};
/* The theme's ink on white; the cursor and the selection in the accent
 * colour. Programs may still ask for the colours above. */
#define DEFAULT_FG GFX_THEME_INK
#define DEFAULT_BG GFX_WHITE
#define CURSOR_COLOR GFX_THEME_ACCENT
#define SELECT_FG GFX_WHITE
#define SELECT_BG GFX_THEME_ACCENT

static cykwin_conn_t* conn;
static cykwin_window_t* win;
static const gfx_font_t* font;
static int cw, ch;               /* cell size */
static int master = -1;
static pid_t child;

/* The screen. */
static int cols, rows;
static cell_t* screen_main;
static cell_t* screen_alt;
static cell_t* cells;            /* the one shown */
static int alt_screen;
static int cx, cy, wrap_pending;
static int top, bottom;          /* scrolling region, inclusive */
static gfx_color_t pen_fg = DEFAULT_FG, pen_bg = DEFAULT_BG;
static uint16_t pen_attr;
static int autowrap = 1, cursor_visible = 1, app_cursor, insert_mode, origin_mode, graphics_g0;
static saved_t saved, saved_main;
static unsigned char* dirty;
static int all_dirty = 1;
static int focused = 1;
static int last_cx = -1, last_cy = -1;

/* Scrollback. */
static cell_t* history[HISTORY_MAX];
static int history_w[HISTORY_MAX];
static int history_head, history_count;
static int view;                  /* lines scrolled back */

/* Selection, in "lines": 0..history_count-1 are history, then the screen. */
static int sel_active, sel_dragging;
static int sel_x0, sel_l0, sel_x1, sel_l1;

/* Parser. */
enum { S_GROUND, S_ESC, S_CSI, S_OSC, S_OSC_ESC, S_CHARSET };
static int state;
static int params[16], nparams, private_mode;
static char intermediate;
static char osc[256];
static int osc_len;
static uint32_t utf8_cp;
static int utf8_left;

static char title[CYKWIN_TITLE_MAX] = "Terminal";
static int title_changed;

/* ---- Small helpers ---------------------------------------------------------- */

static cell_t blank(void) {
    cell_t c = { ' ', pen_fg, pen_bg, 0 };
    if (pen_attr & A_INVERSE) { /* erased cells take the background colour */
        c.fg = pen_fg;
        c.bg = pen_bg;
    }
    return c;
}

static cell_t* row_at(int y) { return cells + (size_t)y * (size_t)cols; }

static void mark(int y) {
    if (y >= 0 && y < rows) dirty[y] = 1;
}

static void mark_range(int y0, int y1) {
    for (int y = y0; y <= y1; y++) mark(y);
}

static void clear_cells(cell_t* c, int n) {
    cell_t b = blank();
    for (int i = 0; i < n; i++) c[i] = b;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void write_all(const void* data, size_t len) {
    const char* p = (const char*)data;
    while (len > 0 && master >= 0) {
        ssize_t n = write(master, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) {
                struct pollfd pf = { master, POLLOUT, 0 };
                poll(&pf, 1, 100);
                continue;
            }
            return;
        }
        p += n;
        len -= (size_t)n;
    }
}

static int utf8_encode(uint32_t cp, char* out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ---- Scrollback ---------------------------------------------------------- */

static void push_history(const cell_t* line) {
    int slot = (history_head + history_count) % HISTORY_MAX;
    if (history_count == HISTORY_MAX) {
        slot = history_head;
        history_head = (history_head + 1) % HISTORY_MAX;
        free(history[slot]);
        history[slot] = 0;
        if (sel_active) { /* the selection's lines move up */
            sel_l0--;
            sel_l1--;
        }
    } else {
        history_count++;
    }
    history[slot] = (cell_t*)malloc((size_t)cols * sizeof(cell_t));
    history_w[slot] = history[slot] ? cols : 0;
    if (history[slot]) memcpy(history[slot], line, (size_t)cols * sizeof(cell_t));
    if (view) view = clampi(view + 1, 0, history_count);
}

/* The cells of line `l` (history, then screen) and their count. */
static const cell_t* line_cells(int l, int* n) {
    if (l < history_count) {
        int slot = (history_head + l) % HISTORY_MAX;
        *n = history_w[slot];
        return history[slot];
    }
    l -= history_count;
    if (l < 0 || l >= rows) {
        *n = 0;
        return 0;
    }
    *n = cols;
    return row_at(l);
}

/* ---- Screen operations ---------------------------------------------------- */

static void scroll_up(int t, int b, int n) {
    if (n <= 0) return;
    if (n > b - t + 1) n = b - t + 1;
    if (t == 0 && !alt_screen)
        for (int i = 0; i < n; i++) push_history(row_at(i));
    memmove(row_at(t), row_at(t + n), (size_t)(b - t + 1 - n) * (size_t)cols * sizeof(cell_t));
    clear_cells(row_at(b - n + 1), n * cols);
    mark_range(t, b);
}

static void scroll_down(int t, int b, int n) {
    if (n <= 0) return;
    if (n > b - t + 1) n = b - t + 1;
    memmove(row_at(t + n), row_at(t), (size_t)(b - t + 1 - n) * (size_t)cols * sizeof(cell_t));
    clear_cells(row_at(t), n * cols);
    mark_range(t, b);
}

static void scroll_up_no_history(int t, int b, int n);

static void linefeed(void) {
    if (cy == bottom) scroll_up(top, bottom, 1);
    else if (cy < rows - 1) cy++;
}

static void reverse_index(void) {
    if (cy == top) scroll_down(top, bottom, 1);
    else if (cy > 0) cy--;
}

static void move_to(int x, int y) {
    int t = origin_mode ? top : 0, b = origin_mode ? bottom : rows - 1;
    cx = clampi(x, 0, cols - 1);
    cy = clampi(y + (origin_mode ? top : 0), t, b);
    wrap_pending = 0;
}

static void erase_display(int mode) {
    if (mode == 0) {
        clear_cells(row_at(cy) + cx, cols - cx);
        if (cy + 1 < rows) clear_cells(row_at(cy + 1), (rows - cy - 1) * cols);
        mark_range(cy, rows - 1);
    } else if (mode == 1) {
        if (cy > 0) clear_cells(row_at(0), cy * cols);
        clear_cells(row_at(cy), cx + 1);
        mark_range(0, cy);
    } else if (mode == 2) {
        clear_cells(cells, rows * cols);
        mark_range(0, rows - 1);
    } else if (mode == 3 && !alt_screen) {
        for (int i = 0; i < history_count; i++) {
            int slot = (history_head + i) % HISTORY_MAX;
            free(history[slot]);
            history[slot] = 0;
        }
        history_count = history_head = view = 0;
        sel_active = 0;
        all_dirty = 1;
    }
}

static void erase_line(int mode) {
    cell_t* r = row_at(cy);
    if (mode == 0) clear_cells(r + cx, cols - cx);
    else if (mode == 1) clear_cells(r, cx + 1);
    else clear_cells(r, cols);
    mark(cy);
}

static void insert_chars(int n) {
    cell_t* r = row_at(cy);
    n = clampi(n, 1, cols - cx);
    memmove(r + cx + n, r + cx, (size_t)(cols - cx - n) * sizeof(cell_t));
    clear_cells(r + cx, n);
    mark(cy);
}

static void delete_chars(int n) {
    cell_t* r = row_at(cy);
    n = clampi(n, 1, cols - cx);
    memmove(r + cx, r + cx + n, (size_t)(cols - cx - n) * sizeof(cell_t));
    clear_cells(r + cols - n, n);
    mark(cy);
}

static void save_cursor(saved_t* s) {
    s->x = cx;
    s->y = cy;
    s->fg = pen_fg;
    s->bg = pen_bg;
    s->attr = pen_attr;
    s->graphics = graphics_g0;
}

static void restore_cursor(const saved_t* s) {
    cx = clampi(s->x, 0, cols - 1);
    cy = clampi(s->y, 0, rows - 1);
    pen_fg = s->fg;
    pen_bg = s->bg;
    pen_attr = s->attr;
    graphics_g0 = s->graphics;
    wrap_pending = 0;
}

static void set_alt_screen(int on) {
    if (on == alt_screen) return;
    if (on) {
        save_cursor(&saved_main);
        cells = screen_alt;
        alt_screen = 1;
        clear_cells(cells, rows * cols);
    } else {
        cells = screen_main;
        alt_screen = 0;
        restore_cursor(&saved_main);
    }
    sel_active = 0;
    all_dirty = 1;
}

static void reset_terminal(void) {
    set_alt_screen(0);
    pen_fg = DEFAULT_FG;
    pen_bg = DEFAULT_BG;
    pen_attr = 0;
    autowrap = cursor_visible = 1;
    app_cursor = insert_mode = origin_mode = graphics_g0 = 0;
    top = 0;
    bottom = rows - 1;
    clear_cells(cells, rows * cols);
    cx = cy = wrap_pending = 0;
    all_dirty = 1;
}

/* DEC special graphics for the line-drawing characters. */
static uint32_t dec_graphics(uint32_t c) {
    static const uint16_t map[] = {
        0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C,
        0x2514, 0x253C, 0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C, 0x2502, 0x2264,
        0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
    };
    if (c >= 0x60 && c <= 0x7E) return map[c - 0x60];
    return c;
}

static void put_char(uint32_t c) {
    if (graphics_g0) c = dec_graphics(c);
    if (wrap_pending) {
        if (autowrap) {
            cx = 0;
            linefeed();
        }
        wrap_pending = 0;
    }
    if (insert_mode) insert_chars(1);
    cell_t* cell = row_at(cy) + cx;
    cell->ch = c;
    cell->fg = pen_fg;
    cell->bg = pen_bg;
    cell->attr = pen_attr;
    mark(cy);
    if (cx == cols - 1) wrap_pending = 1;
    else cx++;
}

/* ---- Escape sequences ------------------------------------------------------- */

static int param(int i, int def) { return i < nparams && params[i] > 0 ? params[i] : def; }

static gfx_color_t color256(int n) {
    if (n < 16) return PALETTE[n];
    if (n < 232) {
        n -= 16;
        static const int level[6] = { 0, 95, 135, 175, 215, 255 };
        return GFX_RGB(level[n / 36], level[(n / 6) % 6], level[n % 6]);
    }
    int g = 8 + (n - 232) * 10;
    return GFX_RGB(g, g, g);
}

static void sgr(void) {
    if (!nparams) nparams = 1, params[0] = 0;
    for (int i = 0; i < nparams; i++) {
        int p = params[i];
        if (p == 0) {
            pen_fg = DEFAULT_FG;
            pen_bg = DEFAULT_BG;
            pen_attr = 0;
        } else if (p == 1) pen_attr |= A_BOLD;
        else if (p == 2) pen_attr |= A_DIM;
        else if (p == 4) pen_attr |= A_UNDERLINE;
        else if (p == 7) pen_attr |= A_INVERSE;
        else if (p == 8) pen_attr |= A_HIDDEN;
        else if (p == 21 || p == 22) pen_attr &= (uint16_t)~(A_BOLD | A_DIM);
        else if (p == 24) pen_attr &= (uint16_t)~A_UNDERLINE;
        else if (p == 27) pen_attr &= (uint16_t)~A_INVERSE;
        else if (p == 28) pen_attr &= (uint16_t)~A_HIDDEN;
        else if (p >= 30 && p <= 37) pen_fg = PALETTE[p - 30];
        else if (p == 39) pen_fg = DEFAULT_FG;
        else if (p >= 40 && p <= 47) pen_bg = PALETTE[p - 40];
        else if (p == 49) pen_bg = DEFAULT_BG;
        else if (p >= 90 && p <= 97) pen_fg = PALETTE[p - 90 + 8];
        else if (p >= 100 && p <= 107) pen_bg = PALETTE[p - 100 + 8];
        else if (p == 38 || p == 48) {
            gfx_color_t c;
            if (i + 2 < nparams && params[i + 1] == 5) {
                c = color256(clampi(params[i + 2], 0, 255));
                i += 2;
            } else if (i + 4 < nparams && params[i + 1] == 2) {
                c = GFX_RGB(clampi(params[i + 2], 0, 255), clampi(params[i + 3], 0, 255), clampi(params[i + 4], 0, 255));
                i += 4;
            } else {
                break;
            }
            if (p == 38) pen_fg = c;
            else pen_bg = c;
        }
    }
}

static void set_mode(int on) {
    for (int i = 0; i < nparams; i++) {
        int p = params[i];
        if (!private_mode) {
            if (p == 4) insert_mode = on;
            continue;
        }
        switch (p) {
        case 1: app_cursor = on; break;
        case 6:
            origin_mode = on;
            move_to(0, 0);
            break;
        case 7: autowrap = on; break;
        case 25:
            cursor_visible = on;
            mark(cy);
            break;
        case 47:
        case 1047: set_alt_screen(on); break;
        case 1048:
            if (on) save_cursor(&saved);
            else restore_cursor(&saved);
            break;
        case 1049: set_alt_screen(on); break;
        }
    }
}

static void reply(const char* s) { write_all(s, strlen(s)); }

static void csi(char final) {
    char buf[32];
    switch (final) {
    case 'A': move_to(cx, cy - (origin_mode ? top : 0) - param(0, 1)); break;
    case 'B':
    case 'e': move_to(cx, cy - (origin_mode ? top : 0) + param(0, 1)); break;
    case 'C':
    case 'a': move_to(cx + param(0, 1), cy - (origin_mode ? top : 0)); break;
    case 'D': move_to(cx - param(0, 1), cy - (origin_mode ? top : 0)); break;
    case 'E': move_to(0, cy - (origin_mode ? top : 0) + param(0, 1)); break;
    case 'F': move_to(0, cy - (origin_mode ? top : 0) - param(0, 1)); break;
    case 'G':
    case '`': move_to(param(0, 1) - 1, cy - (origin_mode ? top : 0)); break;
    case 'd': move_to(cx, param(0, 1) - 1); break;
    case 'H':
    case 'f': move_to(param(1, 1) - 1, param(0, 1) - 1); break;
    case 'J': erase_display(param(0, 0)); break;
    case 'K': erase_line(param(0, 0)); break;
    case 'L':
        if (cy >= top && cy <= bottom) scroll_down(cy, bottom, param(0, 1));
        break;
    case 'M':
        if (cy >= top && cy <= bottom) scroll_up_no_history(cy, bottom, param(0, 1));
        break;
    case '@': insert_chars(param(0, 1)); break;
    case 'P': delete_chars(param(0, 1)); break;
    case 'X': {
        int n = clampi(param(0, 1), 1, cols - cx);
        clear_cells(row_at(cy) + cx, n);
        mark(cy);
        break;
    }
    case 'S': scroll_up_no_history(top, bottom, param(0, 1)); break;
    case 'T': scroll_down(top, bottom, param(0, 1)); break;
    case 'm': sgr(); break;
    case 'r': {
        int t = param(0, 1) - 1, b = param(1, rows) - 1;
        if (t < b && b < rows) {
            top = t;
            bottom = b;
            move_to(0, 0);
        }
        break;
    }
    case 's': save_cursor(&saved); break;
    case 'u': restore_cursor(&saved); break;
    case 'h': set_mode(1); break;
    case 'l': set_mode(0); break;
    case 'n':
        if (param(0, 0) == 6) {
            snprintf(buf, sizeof(buf), "\033[%d;%dR", cy + 1 - (origin_mode ? top : 0), cx + 1);
            reply(buf);
        } else if (param(0, 0) == 5) {
            reply("\033[0n");
        }
        break;
    case 'c':
        if (!intermediate && !private_mode) reply("\033[?62;22c");
        break;
    }
}

/* Scrolls a part of the screen that is not the top of the main screen: no
 * history. */
static void scroll_up_no_history(int t, int b, int n) {
    if (n <= 0) return;
    if (n > b - t + 1) n = b - t + 1;
    memmove(row_at(t), row_at(t + n), (size_t)(b - t + 1 - n) * (size_t)cols * sizeof(cell_t));
    clear_cells(row_at(b - n + 1), n * cols);
    mark_range(t, b);
}

static void osc_done(void) {
    osc[osc_len] = 0;
    int code = atoi(osc);
    char* text = strchr(osc, ';');
    if ((code == 0 || code == 2) && text) {
        snprintf(title, sizeof(title), "%s", text + 1);
        title_changed = 1;
    }
}

static void esc(char c) {
    switch (c) {
    case '[':
        state = S_CSI;
        nparams = 0;
        params[0] = 0;
        private_mode = 0;
        intermediate = 0;
        return;
    case ']':
        state = S_OSC;
        osc_len = 0;
        return;
    case '(':
    case ')':
    case '*':
    case '+':
        intermediate = c;
        state = S_CHARSET;
        return;
    case '7': save_cursor(&saved); break;
    case '8': restore_cursor(&saved); break;
    case 'D': linefeed(); break;
    case 'E':
        cx = 0;
        linefeed();
        break;
    case 'M': reverse_index(); break;
    case 'c': reset_terminal(); break;
    }
    state = S_GROUND;
}

static void control(uint32_t c) {
    switch (c) {
    case '\a': break;
    case '\b':
        if (cx > 0) cx--;
        wrap_pending = 0;
        break;
    case '\t': {
        int next = (cx / 8 + 1) * 8;
        cx = next >= cols ? cols - 1 : next;
        wrap_pending = 0;
        break;
    }
    case '\n':
    case '\v':
    case '\f':
        linefeed();
        wrap_pending = 0;
        break;
    case '\r':
        cx = 0;
        wrap_pending = 0;
        break;
    case 0x0E: graphics_g0 = 1; break; /* SO: treat G1 as line drawing */
    case 0x0F: graphics_g0 = 0; break;
    case 0x1B: state = S_ESC; break;
    }
}

static void feed_byte(unsigned char b) {
    switch (state) {
    case S_ESC:
        esc((char)b);
        return;
    case S_CHARSET:
        if (intermediate == '(') graphics_g0 = b == '0';
        state = S_GROUND;
        return;
    case S_CSI:
        if (b >= '0' && b <= '9') {
            if (!nparams) nparams = 1;
            params[nparams - 1] = params[nparams - 1] * 10 + (b - '0');
            if (params[nparams - 1] > 100000) params[nparams - 1] = 100000;
        } else if (b == ';' || b == ':') {
            if (!nparams) nparams = 1;
            if (nparams < 16) params[nparams++] = 0;
        } else if (b == '?' || b == '>' || b == '<' || b == '=') {
            private_mode = b;
        } else if (b >= 0x20 && b <= 0x2F) {
            intermediate = (char)b;
        } else if (b >= 0x40 && b <= 0x7E) {
            state = S_GROUND;
            csi((char)b);
        } else if (b == 0x1B) {
            state = S_ESC;
        } else if (b < 0x20) {
            control(b); /* controls inside CSI act at once */
        }
        return;
    case S_OSC:
        if (b == '\a') {
            osc_done();
            state = S_GROUND;
        } else if (b == 0x1B) {
            state = S_OSC_ESC;
        } else if (osc_len < (int)sizeof(osc) - 1) {
            osc[osc_len++] = (char)b;
        }
        return;
    case S_OSC_ESC:
        osc_done();
        state = S_GROUND;
        if (b != '\\') feed_byte(b);
        return;
    }
    /* Ground: UTF-8. */
    if (utf8_left) {
        if ((b & 0xC0) == 0x80) {
            utf8_cp = (utf8_cp << 6) | (b & 0x3F);
            if (--utf8_left == 0) put_char(utf8_cp);
            return;
        }
        utf8_left = 0;
        put_char(0xFFFD);
    }
    if (b < 0x20 || b == 0x7F) {
        if (b != 0x7F) control(b);
    } else if (b < 0x80) {
        put_char(b);
    } else if ((b & 0xE0) == 0xC0) {
        utf8_cp = b & 0x1F;
        utf8_left = 1;
    } else if ((b & 0xF0) == 0xE0) {
        utf8_cp = b & 0x0F;
        utf8_left = 2;
    } else if ((b & 0xF8) == 0xF0) {
        utf8_cp = b & 0x07;
        utf8_left = 3;
    } else {
        put_char(0xFFFD);
    }
}

/* ---- Resizing -------------------------------------------------------------- */

static int resize_screen(int new_cols, int new_rows) {
    cell_t* nm = (cell_t*)malloc((size_t)new_cols * new_rows * sizeof(cell_t));
    cell_t* na = (cell_t*)malloc((size_t)new_cols * new_rows * sizeof(cell_t));
    unsigned char* nd = (unsigned char*)malloc((size_t)new_rows);
    if (!nm || !na || !nd) {
        free(nm);
        free(na);
        free(nd);
        return -1;
    }
    cell_t b = { ' ', DEFAULT_FG, DEFAULT_BG, 0 };
    for (int i = 0; i < new_cols * new_rows; i++) nm[i] = na[i] = b;
    /* Keep the cursor's line on screen: lines that no longer fit at the top
     * go to the history. */
    int shift = 0;
    if (screen_main) {
        int cur = alt_screen ? saved_main.y : cy;
        if (cur >= new_rows) shift = cur - new_rows + 1;
        cell_t* old_cells = cells;
        cells = screen_main;
        for (int i = 0; i < shift; i++) push_history(row_at(i));
        cells = old_cells;
        int keep_cols = cols < new_cols ? cols : new_cols;
        for (int y = 0; y < new_rows; y++) {
            if (y + shift < rows) memcpy(nm + (size_t)y * new_cols, screen_main + (size_t)(y + shift) * cols,
                                         (size_t)keep_cols * sizeof(cell_t));
            if (y < rows) memcpy(na + (size_t)y * new_cols, screen_alt + (size_t)y * cols, (size_t)keep_cols * sizeof(cell_t));
        }
    }
    free(screen_main);
    free(screen_alt);
    free(dirty);
    screen_main = nm;
    screen_alt = na;
    dirty = nd;
    cells = alt_screen ? screen_alt : screen_main;
    cols = new_cols;
    rows = new_rows;
    if (alt_screen) {
        saved_main.y = clampi(saved_main.y - shift, 0, rows - 1);
        cy = clampi(cy, 0, rows - 1);
    } else {
        cy = clampi(cy - shift, 0, rows - 1);
    }
    cx = clampi(cx, 0, cols - 1);
    wrap_pending = 0;
    top = 0;
    bottom = rows - 1;
    view = 0;
    sel_active = 0;
    all_dirty = 1;
    if (master >= 0) {
        struct winsize ws = { (unsigned short)rows, (unsigned short)cols, 0, 0 };
        ioctl(master, TIOCSWINSZ, &ws);
    }
    return 0;
}

/* ---- Drawing ---------------------------------------------------------------- */

static int selected(int x, int l) {
    if (!sel_active) return 0;
    int ax = sel_x0, al = sel_l0, bx = sel_x1, bl = sel_l1;
    if (al > bl || (al == bl && ax > bx)) {
        int t = ax;
        ax = bx;
        bx = t;
        t = al;
        al = bl;
        bl = t;
    }
    if (l < al || l > bl) return 0;
    if (l == al && x < ax) return 0;
    if (l == bl && x > bx) return 0;
    return 1;
}

static void draw_row(gfx_surface_t* s, int r) {
    int l = history_count - view + r, n;
    const cell_t* line = line_cells(l, &n);
    int y = PAD + r * ch;
    gfx_fill_rect(s, gfx_rect(0, y, s->width, ch), DEFAULT_BG);
    for (int x = 0; x < cols; x++) {
        cell_t c = x < n && line ? line[x] : (cell_t){ ' ', DEFAULT_FG, DEFAULT_BG, 0 };
        gfx_color_t fg = c.fg, bg = c.bg;
        if (c.attr & A_INVERSE) {
            gfx_color_t t = fg;
            fg = bg;
            bg = t;
        }
        if (c.attr & A_DIM) fg = gfx_color_mix(fg, bg, 100);
        int is_cursor = view == 0 && r == cy && x == cx && cursor_visible;
        if (selected(x, l)) {
            fg = SELECT_FG;
            bg = SELECT_BG;
        }
        if (is_cursor && focused) {
            fg = DEFAULT_BG;
            bg = CURSOR_COLOR;
        }
        int px = PAD + x * cw;
        if (bg != DEFAULT_BG) gfx_fill_rect(s, gfx_rect(px, y, cw, ch), bg);
        if (c.ch != ' ' && c.ch && !(c.attr & A_HIDDEN))
            gfx_draw_glyph(s, font, px, y, c.ch, fg, (c.attr & A_BOLD) ? GFX_TEXT_BOLD : 0);
        if (c.attr & A_UNDERLINE) gfx_fill_rect(s, gfx_rect(px, y + ch - 2, cw, 1), fg);
        if (is_cursor && !focused) gfx_draw_rect(s, gfx_rect(px, y, cw, ch), 1, CURSOR_COLOR);
    }
}

static void redraw(void) {
    if (title_changed) {
        cykwin_window_set_title(win, title);
        title_changed = 0;
    }
    if (cx != last_cx || cy != last_cy) {
        if (last_cy >= 0 && last_cy < rows) dirty[last_cy] = 1;
        dirty[cy] = 1;
    }
    if (view) all_dirty = all_dirty || memchr(dirty, 1, (size_t)rows) != 0;
    int any = all_dirty;
    for (int r = 0; r < rows && !any; r++) any = dirty[r];
    if (!any) return;
    gfx_surface_t* s = cykwin_window_surface(win);
    if (!s) return;
    gfx_rect_t damage[CYKWIN_COMMIT_RECTS];
    int count = 0;
    if (all_dirty) {
        gfx_clear(s, DEFAULT_BG);
        for (int r = 0; r < rows; r++) draw_row(s, r);
    } else {
        for (int r = 0; r < rows; r++) {
            if (!dirty[r]) continue;
            draw_row(s, r);
            int y = PAD + r * ch;
            if (count && damage[count - 1].y + damage[count - 1].h == y) damage[count - 1].h += ch;
            else if (count < CYKWIN_COMMIT_RECTS) damage[count++] = gfx_rect(0, y, s->width, ch);
            else damage[count - 1] = gfx_rect_union(damage[count - 1], gfx_rect(0, y, s->width, ch));
        }
    }
    cykwin_window_present(win, all_dirty ? 0 : damage, all_dirty ? 0 : count);
    memset(dirty, 0, (size_t)rows);
    all_dirty = 0;
    last_cx = cx;
    last_cy = cy;
}

/* ---- Selection and clipboard ------------------------------------------------ */

static void cell_at(int px, int py, int* x, int* l) {
    *x = clampi((px - PAD) / cw, 0, cols - 1);
    int r = clampi((py - PAD) / ch, 0, rows - 1);
    *l = history_count - view + r;
}

static void copy_selection(void) {
    if (!sel_active) return;
    int ax = sel_x0, al = sel_l0, bx = sel_x1, bl = sel_l1;
    if (al > bl || (al == bl && ax > bx)) {
        int t = ax;
        ax = bx;
        bx = t;
        t = al;
        al = bl;
        bl = t;
    }
    size_t cap = (size_t)(bl - al + 1) * (size_t)(cols * 4 + 1) + 1, len = 0;
    char* text = (char*)malloc(cap);
    if (!text) return;
    for (int l = al; l <= bl; l++) {
        int n;
        const cell_t* line = line_cells(l, &n);
        int from = l == al ? ax : 0, to = l == bl ? bx : n - 1;
        size_t start = len;
        for (int x = from; x <= to && x < n && line; x++) len += (size_t)utf8_encode(line[x].ch ? line[x].ch : ' ', text + len);
        if (l != bl || to >= n - 1) { /* whole lines lose their trailing blanks */
            while (len > start && text[len - 1] == ' ') len--;
        }
        if (l != bl) text[len++] = '\n';
    }
    text[len] = 0;
    cykwin_clipboard_set(conn, text, len);
    free(text);
}

static void paste(void) {
    size_t n;
    char* clip = cykwin_clipboard_get(conn, &n);
    if (!clip) return;
    /* Lines end with CR, as typed. */
    for (size_t i = 0; i < n; i++)
        if (clip[i] == '\n') clip[i] = '\r';
    write_all(clip, n);
    free(clip);
}

/* ---- The bar's menus -------------------------------------------------------- */

enum { MENU_NEW = 1, MENU_COPY, MENU_PASTE };

static const cykwin_menu_item_t MENU[] = {
    { "File", MENU_NEW, "New Terminal", 0, 0 },
    { "Edit", MENU_COPY, "Copy", "Ctrl+Shift+C", 0 },
    { "Edit", MENU_PASTE, "Paste", "Ctrl+Shift+V", 0 },
};

/* Starts another terminal, in a process of its own so that this one's
 * waitpid for its program is not disturbed. */
static void new_terminal(void) {
    pid_t p = fork();
    if (p == 0) {
        if (fork() == 0) {
            setsid();
            close(master);
            char* argv[] = { "/usr/bin/cykterm.bin", 0 };
            execv(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0) waitpid(p, 0, 0);
}

static void menu_command(unsigned int id) {
    if (id == MENU_NEW) new_terminal();
    else if (id == MENU_COPY) copy_selection();
    else if (id == MENU_PASTE) paste();
}

/* ---- Input ------------------------------------------------------------------ */

static void scroll_view(int lines) {
    int v = clampi(view + lines, 0, history_count);
    if (v != view) {
        view = v;
        all_dirty = 1;
    }
}

static void key(const cykwin_event_t* ev) {
    if (!ev->value) return;
    unsigned int m = ev->modifiers;
    int shift = (m & CYK_MOD_SHIFT) != 0, ctrl = (m & CYK_MOD_CTRL) != 0, alt = (m & CYK_MOD_ALT) != 0;
    if (shift && (ev->key == CYK_KEY_PAGEUP || ev->key == CYK_KEY_PAGEDOWN)) {
        scroll_view(ev->key == CYK_KEY_PAGEUP ? rows - 1 : -(rows - 1));
        return;
    }
    if ((shift && ev->key == CYK_KEY_INSERT) || (ctrl && shift && ev->key == CYK_KEY_V)) {
        paste();
        return;
    }
    if (ctrl && shift && ev->key == CYK_KEY_C) {
        copy_selection();
        return;
    }
    const char* seq = 0;
    char buf[16];
    int mod = 1 + shift + alt * 2 + ctrl * 4; /* xterm modifier parameter */
    char arrow = 0;
    switch (ev->key) {
    case CYK_KEY_UP: arrow = 'A'; break;
    case CYK_KEY_DOWN: arrow = 'B'; break;
    case CYK_KEY_RIGHT: arrow = 'C'; break;
    case CYK_KEY_LEFT: arrow = 'D'; break;
    case CYK_KEY_HOME: arrow = 'H'; break;
    case CYK_KEY_END: arrow = 'F'; break;
    case CYK_KEY_INSERT: seq = "\033[2~"; break;
    case CYK_KEY_DELETE: seq = "\033[3~"; break;
    case CYK_KEY_PAGEUP: seq = "\033[5~"; break;
    case CYK_KEY_PAGEDOWN: seq = "\033[6~"; break;
    case CYK_KEY_F1: seq = "\033OP"; break;
    case CYK_KEY_F2: seq = "\033OQ"; break;
    case CYK_KEY_F3: seq = "\033OR"; break;
    case CYK_KEY_F4: seq = "\033OS"; break;
    case CYK_KEY_F5: seq = "\033[15~"; break;
    case CYK_KEY_F6: seq = "\033[17~"; break;
    case CYK_KEY_F7: seq = "\033[18~"; break;
    case CYK_KEY_F8: seq = "\033[19~"; break;
    case CYK_KEY_F9: seq = "\033[20~"; break;
    case CYK_KEY_F10: seq = "\033[21~"; break;
    case CYK_KEY_F11: seq = "\033[23~"; break;
    case CYK_KEY_F12: seq = "\033[24~"; break;
    case CYK_KEY_BACKSPACE: seq = ctrl ? "\b" : "\177"; break;
    case CYK_KEY_TAB: seq = shift ? "\033[Z" : "\t"; break;
    case CYK_KEY_ENTER:
    case CYK_KEY_KPENTER: seq = "\r"; break;
    case CYK_KEY_ESC: seq = "\033"; break;
    }
    if (arrow) {
        if (mod > 1) snprintf(buf, sizeof(buf), "\033[1;%d%c", mod, arrow);
        else snprintf(buf, sizeof(buf), "\033%c%c", app_cursor ? 'O' : '[', arrow);
        seq = buf;
    }
    if (!seq) {
        uint32_t cp = ev->codepoint;
        if (!cp) return;
        if (ctrl) {
            if (cp >= 'a' && cp <= 'z') cp -= 'a' - 1;
            else if (cp >= '@' && cp <= '_') cp -= '@';
            else if (cp == ' ' || cp == '2') cp = 0;
            else if (cp == '6') cp = 30;
            else if (cp == '-') cp = 31;
            else if (cp == '/' || cp == '?') cp = cp == '/' ? 31 : 127;
        }
        int n = 0;
        if (alt) buf[n++] = '\033';
        n += utf8_encode(cp, buf + n);
        write_all(buf, (size_t)n);
    } else {
        if (alt && seq[0] != '\033') write_all("\033", 1);
        write_all(seq, strlen(seq));
    }
    if (view) {
        view = 0;
        all_dirty = 1;
    }
}

static void pointer(const cykwin_event_t* ev) {
    if (ev->type == CYKWIN_EVENT_WHEEL) {
        scroll_view(-ev->value * 3);
        return;
    }
    if (ev->type == CYKWIN_EVENT_BUTTON && ev->button == CYK_BTN_MIDDLE && ev->value) {
        paste();
        return;
    }
    if (ev->type == CYKWIN_EVENT_BUTTON && ev->button == CYK_BTN_LEFT) {
        if (ev->value) {
            if (sel_active) all_dirty = 1;
            sel_active = 0;
            sel_dragging = 1;
            cell_at(ev->x, ev->y, &sel_x0, &sel_l0);
            sel_x1 = sel_x0;
            sel_l1 = sel_l0;
        } else if (sel_dragging) {
            sel_dragging = 0;
            if (sel_active) copy_selection();
        }
        return;
    }
    if (ev->type == CYKWIN_EVENT_POINTER_MOTION && sel_dragging) {
        int x, l;
        cell_at(ev->x, ev->y, &x, &l);
        if (x != sel_x1 || l != sel_l1 || !sel_active) {
            sel_x1 = x;
            sel_l1 = l;
            sel_active = 1;
            all_dirty = 1;
        }
    }
}

/* ---- Main ------------------------------------------------------------------- */

int main(int argc, char** argv) {
    int want_cols = 80, want_rows = 25;
    char** program = 0;
    const char* directory = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-g") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &want_cols, &want_rows) != 2) want_cols = 80, want_rows = 25;
        } else if (!strcmp(argv[i], "-d") && i + 1 < argc) {
            directory = argv[++i];
        } else if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            program = &argv[i + 1];
            break;
        } else {
            fprintf(stderr, "usage: cykterm [-g COLSxROWS] [-d DIRECTORY] [-e PROGRAM [ARGUMENTS...]]\n");
            return 2;
        }
    }
    want_cols = clampi(want_cols, MIN_COLS, 400);
    want_rows = clampi(want_rows, MIN_ROWS, 200);

    conn = cykwin_connect("cykterm");
    if (!conn) {
        fprintf(stderr, "cykterm: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    font = gfx_font_default();
    cw = gfx_font_width(font);
    ch = gfx_font_height(font);
    int max_cols = (cykwin_screen_width(conn) - 2 * PAD - 2) / cw, max_rows = (cykwin_screen_height(conn) - 2 * PAD - 80) / ch;
    if (want_cols > max_cols) want_cols = max_cols;
    if (want_rows > max_rows) want_rows = max_rows;
    if (resize_screen(want_cols, want_rows) < 0) return 1;
    reset_terminal();

    struct winsize ws = { (unsigned short)rows, (unsigned short)cols, 0, 0 };
    child = forkpty(&master, 0, 0, &ws);
    if (child < 0) {
        fprintf(stderr, "cykterm: cannot start a pseudo-terminal: %s\n", strerror(errno));
        return 1;
    }
    if (child == 0) {
        setenv("TERM", "xterm-256color", 1);
        const char* home = getenv("HOME");
        if (directory) {
            if (chdir(directory) < 0) fprintf(stderr, "cykterm: %s: %s\n", directory, strerror(errno));
        } else if (home && *home && chdir(home) < 0) {
            /* stay where we are */
        }
        setenv("SHELL", "/usr/bin/sh.bin", 1);
        if (program) {
            execvp(program[0], program);
        } else {
            char* sh_argv[] = { "sh", 0 };
            execv("/usr/bin/sh.bin", sh_argv);
        }
        fprintf(stderr, "cykterm: cannot run the program: %s\n", strerror(errno));
        _exit(127);
    }
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);

    win = cykwin_window_create(conn, title, CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, cols * cw + 2 * PAD, rows * ch + 2 * PAD,
                               CYKWIN_WINDOW_OPAQUE);
    if (!win) {
        fprintf(stderr, "cykterm: cannot make a window: %s\n", strerror(errno));
        return 1;
    }
    cykwin_window_set_size_limits(win, MIN_COLS * cw + 2 * PAD, MIN_ROWS * ch + 2 * PAD, 0, 0);
    cykwin_window_set_cursor(win, CYKWIN_CURSOR_TEXT);
    cykwin_window_set_menu(win, MENU, (int)(sizeof MENU / sizeof MENU[0]));
    redraw();

    int running = 1;
    while (running) {
        cykwin_event_t ev;
        int r;
        while ((r = cykwin_next_event(conn, &ev, 0)) > 0) {
            switch (ev.type) {
            case CYKWIN_EVENT_KEY: key(&ev); break;
            case CYKWIN_EVENT_POINTER_MOTION:
            case CYKWIN_EVENT_BUTTON:
            case CYKWIN_EVENT_WHEEL: pointer(&ev); break;
            case CYKWIN_EVENT_FOCUS:
                focused = ev.focused;
                mark(cy);
                break;
            case CYKWIN_EVENT_CONFIGURE: {
                int nc = clampi((ev.width - 2 * PAD) / cw, MIN_COLS, 400);
                int nr = clampi((ev.height - 2 * PAD) / ch, MIN_ROWS, 200);
                if (nc != cols || nr != rows) resize_screen(nc, nr);
                cykwin_window_resize(win, ev.width, ev.height);
                all_dirty = 1;
                break;
            }
            case CYKWIN_EVENT_MENU: menu_command((unsigned int)ev.value); break;
            case CYKWIN_EVENT_CLOSE: running = 0; break;
            }
        }
        if (r < 0) break; /* the server has gone */
        if (!running) break;
        redraw();

        struct pollfd p[2] = { { cykwin_fd(conn), POLLIN, 0 }, { master, POLLIN, 0 } };
        if (poll(p, 2, -1) < 0 && errno != EINTR) break;
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            /* Take what is there, a bounded amount at a time so that the
             * window keeps up with input. */
            unsigned char buf[4096];
            for (int turn = 0; turn < 16; turn++) {
                ssize_t n = read(master, buf, sizeof(buf));
                if (n > 0) {
                    if (sel_active && !sel_dragging) {
                        sel_active = 0;
                        all_dirty = 1;
                    }
                    for (ssize_t i = 0; i < n; i++) feed_byte(buf[i]);
                    continue;
                }
                if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
                running = 0; /* the program has exited: end of file or EIO */
                break;
            }
        }
    }
    close(master);
    waitpid(child, 0, 0);
    cykwin_disconnect(conn);
    return 0;
}
