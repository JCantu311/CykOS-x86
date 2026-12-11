/* cykedit - the CykOS text editor.
 *
 *   cykedit [FILE]
 *
 * Edits a UTF-8 text file. The arrows, Home, End, Page Up and Page Down
 * move (Ctrl+Home and Ctrl+End to the ends, Ctrl+Left and Ctrl+Right by
 * words) and select with Shift; the mouse places the cursor and selects.
 * Ctrl+A selects everything, Ctrl+C, Ctrl+X and Ctrl+V copy, cut and paste,
 * Ctrl+Z undoes, Ctrl+S saves, Ctrl+O and Ctrl+N open and start a file (the
 * name is typed in the bar at the top). Tab inserts four spaces and Enter
 * keeps the line's indentation. The desktop bar's File and Edit menus have
 * the same commands. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cykui.h>

CYKWIN_APP("Text Editor", "Accessories", ""); /* for the Home menu (cykwin.h) */

#define GUTTER_CHARS 5
#define PAD 4
#define UNDO_MAX 200

typedef struct {
    char* text;
    int len, cap;
} line_t;

typedef struct {
    int l, c; /* line and byte offset */
} pos_t;

static cykwin_conn_t* conn;
static ui_window_t* win;
static ui_widget_t *path_field, *open_button, *save_button, *view, *bar, *status;
static line_t* lines;
static int line_count, line_cap;
static pos_t cur, anchor;
static int goal_x = -1;        /* column the cursor tries to keep going up and down */
static int top, scroll_x;      /* first line shown, pixels scrolled sideways */
static int modified, close_armed, selecting;
static char path[512];
static int cw, ch;

/* Undo: snapshots of the whole text, taken before each group of edits. */
typedef struct {
    char* text;
    pos_t cur;
} snapshot_t;
static snapshot_t undo[UNDO_MAX];
static int undo_count;
static int last_edit_kind; /* consecutive typing is one undo step */

/* ---- The text ------------------------------------------------------------------ */

static int ensure(line_t* l, int need) {
    if (need <= l->cap) return 1;
    int cap = need < 32 ? 32 : need * 2;
    char* t = (char*)realloc(l->text, (size_t)cap);
    if (!t) return 0;
    l->text = t;
    l->cap = cap;
    return 1;
}

static int insert_line(int at) {
    if (line_count == line_cap) {
        int cap = line_cap ? line_cap * 2 : 256;
        line_t* grown = (line_t*)realloc(lines, (size_t)cap * sizeof(line_t));
        if (!grown) return 0;
        lines = grown;
        line_cap = cap;
    }
    memmove(&lines[at + 1], &lines[at], (size_t)(line_count - at) * sizeof(line_t));
    memset(&lines[at], 0, sizeof(line_t));
    line_count++;
    return 1;
}

static void delete_line(int at) {
    free(lines[at].text);
    memmove(&lines[at], &lines[at + 1], (size_t)(line_count - at - 1) * sizeof(line_t));
    line_count--;
}

static void clear_text(void) {
    for (int i = 0; i < line_count; i++) free(lines[i].text);
    line_count = 0;
    insert_line(0);
    cur = anchor = (pos_t){ 0, 0 };
    top = scroll_x = 0;
}

static void set_text(const char* data, size_t n) {
    clear_text();
    int l = 0;
    for (size_t i = 0; i < n; i++) {
        if (data[i] == '\n') {
            insert_line(++l);
            continue;
        }
        if (data[i] == '\r') continue;
        if (!ensure(&lines[l], lines[l].len + 1)) break;
        lines[l].text[lines[l].len++] = data[i];
    }
}

/* The text between a and b (a before b), NUL-terminated. */
static char* text_between(pos_t a, pos_t b, size_t* out_len) {
    size_t n = 0;
    for (int l = a.l; l <= b.l; l++) n += (size_t)lines[l].len + 1;
    char* t = (char*)malloc(n + 1);
    if (!t) return 0;
    size_t len = 0;
    for (int l = a.l; l <= b.l; l++) {
        int from = l == a.l ? a.c : 0, to = l == b.l ? b.c : lines[l].len;
        memcpy(t + len, lines[l].text + from, (size_t)(to - from));
        len += (size_t)(to - from);
        if (l != b.l) t[len++] = '\n';
    }
    t[len] = 0;
    if (out_len) *out_len = len;
    return t;
}

static char* whole_text(size_t* n) {
    pos_t end = { line_count - 1, lines[line_count - 1].len };
    return text_between((pos_t){ 0, 0 }, end, n);
}

static int pos_before(pos_t a, pos_t b) { return a.l < b.l || (a.l == b.l && a.c < b.c); }
static int has_selection(void) { return cur.l != anchor.l || cur.c != anchor.c; }

static void selection(pos_t* a, pos_t* b) {
    if (pos_before(anchor, cur)) *a = anchor, *b = cur;
    else *a = cur, *b = anchor;
}

static void remove_range(pos_t a, pos_t b) {
    line_t* first = &lines[a.l];
    line_t* last = &lines[b.l];
    int tail = last->len - b.c;
    if (!ensure(first, a.c + tail)) return;
    memmove(first->text + a.c, last->text + b.c, (size_t)tail);
    first->len = a.c + tail;
    for (int l = b.l; l > a.l; l--) delete_line(l);
    cur = anchor = a;
}

static void insert_text(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\r') continue;
        line_t* l = &lines[cur.l];
        if (s[i] == '\n') {
            if (!insert_line(cur.l + 1)) return;
            l = &lines[cur.l];
            line_t* next = &lines[cur.l + 1];
            int tail = l->len - cur.c;
            if (!ensure(next, tail)) return;
            memcpy(next->text, l->text + cur.c, (size_t)tail);
            next->len = tail;
            l->len = cur.c;
            cur.l++;
            cur.c = 0;
            continue;
        }
        if (!ensure(l, l->len + 1)) return;
        memmove(l->text + cur.c + 1, l->text + cur.c, (size_t)(l->len - cur.c));
        l->text[cur.c++] = s[i];
        l->len++;
    }
    anchor = cur;
}

/* ---- Undo --------------------------------------------------------------------- */

enum { EDIT_OTHER, EDIT_TYPE, EDIT_DELETE };

static void remember(int kind) {
    if (kind != EDIT_OTHER && kind == last_edit_kind) return;
    last_edit_kind = kind;
    if (undo_count == UNDO_MAX) {
        free(undo[0].text);
        memmove(&undo[0], &undo[1], (UNDO_MAX - 1) * sizeof(snapshot_t));
        undo_count--;
    }
    size_t n;
    char* t = whole_text(&n);
    if (!t) return;
    undo[undo_count].text = t;
    undo[undo_count].cur = cur;
    undo_count++;
}

static void undo_last(void) {
    if (!undo_count) return;
    snapshot_t s = undo[--undo_count];
    set_text(s.text, strlen(s.text));
    free(s.text);
    cur.l = s.cur.l < line_count ? s.cur.l : line_count - 1;
    cur.c = s.cur.c <= lines[cur.l].len ? s.cur.c : lines[cur.l].len;
    anchor = cur;
    last_edit_kind = EDIT_OTHER;
    modified = 1;
}

/* ---- Files -------------------------------------------------------------------- */

static void update_title(void) {
    char title[CYKWIN_TITLE_MAX];
    const char* base = strrchr(path, '/');
    base = path[0] ? (base ? base + 1 : path) : "Untitled";
    snprintf(title, sizeof(title), "%s%s - Text Editor", modified ? "*" : "", base);
    ui_window_set_title(win, title);
}

static void say(const char* text) { ui_set_text(status, text); }

static void load_file(const char* name) {
    int fd = open(name, O_RDONLY);
    char msg[600];
    if (fd < 0) {
        if (errno == ENOENT) {
            /* A new file of that name. */
            clear_text();
            snprintf(path, sizeof(path), "%s", name);
            modified = 0;
            snprintf(msg, sizeof(msg), "New file %s", name);
            say(msg);
            update_title();
            return;
        }
        snprintf(msg, sizeof(msg), "Cannot open %s: %s", name, strerror(errno));
        say(msg);
        return;
    }
    size_t cap = 65536, n = 0;
    char* data = (char*)malloc(cap);
    for (;;) {
        if (!data) break;
        if (n == cap) {
            char* grown = (char*)realloc(data, cap * 2);
            if (!grown) break;
            data = grown;
            cap *= 2;
        }
        ssize_t got = read(fd, data + n, cap - n);
        if (got <= 0) break;
        n += (size_t)got;
    }
    close(fd);
    set_text(data ? data : "", data ? n : 0);
    free(data);
    snprintf(path, sizeof(path), "%s", name);
    modified = 0;
    for (int i = 0; i < undo_count; i++) free(undo[i].text);
    undo_count = 0;
    last_edit_kind = EDIT_OTHER;
    snprintf(msg, sizeof(msg), "Opened %s (%d lines)", name, line_count);
    say(msg);
    update_title();
}

static int save_file(void) {
    char msg[600];
    if (!path[0]) {
        say("Type a file name in the bar above, then press Save");
        ui_focus(path_field);
        return -1;
    }
    size_t n;
    char* t = whole_text(&n);
    if (!t) return -1;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int ok = fd >= 0;
    /* Files end with a newline. */
    if (ok && n && t[n - 1] != '\n') t[n++] = '\n';
    for (size_t done = 0; ok && done < n;) {
        ssize_t w = write(fd, t + done, n - done);
        if (w <= 0) ok = 0;
        else done += (size_t)w;
    }
    if (fd >= 0 && close(fd) != 0) ok = 0;
    free(t);
    if (!ok) {
        snprintf(msg, sizeof(msg), "Cannot save %s: %s", path, strerror(errno));
        say(msg);
        return -1;
    }
    modified = 0;
    close_armed = 0;
    snprintf(msg, sizeof(msg), "Saved %s", path);
    say(msg);
    update_title();
    return 0;
}

/* ---- Geometry ------------------------------------------------------------------ */

static int gutter_w(void) { return GUTTER_CHARS * cw + 12; }
static int rows_shown(void) {
    int h = ui_rect(view).h - 2 * PAD;
    return h / ch > 0 ? h / ch : 1;
}
static int text_w(void) { return ui_rect(view).w - gutter_w() - 2 * PAD; }

static int column_of(int l, int c) { return lines[l].text && c > 0 ? gfx_utf8_length(lines[l].text, c) : 0; }

static int offset_of_column(int l, int col) {
    const char* p = lines[l].text;
    const char* end = p + lines[l].len;
    for (int i = 0; i < col && p < end; i++) gfx_utf8_next(&p, end);
    return (int)(p - lines[l].text);
}

static void sync_bar(void) {
    ui_scrollbar_set(bar, line_count, rows_shown(), top);
}

static void keep_cursor_visible(void) {
    if (cur.l < top) top = cur.l;
    if (cur.l >= top + rows_shown()) top = cur.l - rows_shown() + 1;
    int x = column_of(cur.l, cur.c) * cw;
    if (x < scroll_x) scroll_x = x - x % (cw * 8);
    if (x > scroll_x + text_w() - cw) scroll_x = x - text_w() + cw * 8;
    if (scroll_x < 0) scroll_x = 0;
    sync_bar();
}

static void show_position(void) {
    char text[96];
    snprintf(text, sizeof(text), "Line %d, column %d%s", cur.l + 1, column_of(cur.l, cur.c) + 1,
             modified ? "  (modified)" : "");
    if (!close_armed) say(text);
}

/* ---- Drawing --------------------------------------------------------------------- */

static void draw_view(ui_widget_t* g, gfx_surface_t* s, void* data) {
    (void)g, (void)data;
    const gfx_font_t* f = ui_font();
    int gw = gutter_w();
    gfx_clear(s, UI_SURFACE);
    gfx_fill_rect(s, gfx_rect(0, 0, gw, s->height), UI_BACKGROUND);
    gfx_fill_rect(s, gfx_rect(gw - 1, 0, 1, s->height), UI_BORDER);
    pos_t a, b;
    selection(&a, &b);
    int sel = has_selection();
    gfx_surface_t text = *s;
    gfx_rect_intersect(gfx_rect(gw + 1, 0, s->width - gw - 1, s->height), s->clip, &text.clip);
    int x0 = gw + PAD - scroll_x;
    for (int r = 0; r <= rows_shown() && top + r < line_count; r++) {
        int l = top + r, y = PAD + r * ch;
        char num[16];
        snprintf(num, sizeof(num), "%*d", GUTTER_CHARS, l + 1);
        gfx_draw_text(s, f, 4, y, num, l == cur.l ? UI_TEXT : UI_TEXT_DIM);
        gfx_rect_t sel_rect = gfx_rect(0, 0, 0, 0);
        if (sel && l >= a.l && l <= b.l) {
            int from = l == a.l ? column_of(l, a.c) : 0;
            int to = l == b.l ? column_of(l, b.c) : column_of(l, lines[l].len) + 1;
            sel_rect = gfx_rect(x0 + from * cw, y, (to - from) * cw, ch);
            gfx_fill_rect(&text, sel_rect, UI_SELECTION);
        }
        /* A tab shows as one blank cell; the file keeps it. */
        if (lines[l].len) {
            char* shown = (char*)malloc((size_t)lines[l].len);
            if (shown) {
                for (int i = 0; i < lines[l].len; i++) shown[i] = lines[l].text[i] == '\t' ? ' ' : lines[l].text[i];
                gfx_draw_text_ex(&text, f, x0, y, shown, lines[l].len, UI_TEXT, 0);
                /* Selected text again, in the selection's text colour. */
                gfx_surface_t selected = text;
                if (gfx_rect_intersect(sel_rect, text.clip, &selected.clip))
                    gfx_draw_text_ex(&selected, f, x0, y, shown, lines[l].len, UI_SELECTION_TEXT, 0);
                free(shown);
            }
        }
    }
    if (cur.l >= top && cur.l < top + rows_shown() + 1) {
        int x = x0 + column_of(cur.l, cur.c) * cw;
        gfx_fill_rect(&text, gfx_rect(x, PAD + (cur.l - top) * ch, 2, ch),
                      ui_focused(win) == view ? UI_ACCENT : UI_TEXT_DIM); /* gray while unfocused */
    }
}

/* ---- Editing ---------------------------------------------------------------------- */

static void after_edit(void) {
    modified = 1;
    close_armed = 0;
    goal_x = -1;
    keep_cursor_visible();
    update_title();
    show_position();
}

static void delete_selection(void) {
    if (!has_selection()) return;
    pos_t a, b;
    selection(&a, &b);
    remove_range(a, b);
}

static void copy(void) {
    if (!has_selection()) return;
    pos_t a, b;
    selection(&a, &b);
    char* text = text_between(a, b, 0);
    if (text) cykwin_clipboard_set(conn, text, strlen(text));
    free(text);
}

/* Inserts the session's clipboard at the cursor, replacing the selection. */
static void paste(void) {
    size_t n;
    char* clip = cykwin_clipboard_get(conn, &n);
    if (clip && n) {
        remember(EDIT_OTHER);
        delete_selection();
        insert_text(clip, n);
        after_edit();
    }
    free(clip);
}

static int is_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (unsigned char)c >= 0x80; }

static pos_t step(pos_t p, int dir, int word) {
    do {
        if (dir < 0) {
            if (p.c == 0) {
                if (p.l == 0) return p;
                p.l--;
                p.c = lines[p.l].len;
                if (word) return p;
                continue;
            }
            do p.c--;
            while (p.c > 0 && ((unsigned char)lines[p.l].text[p.c] & 0xC0) == 0x80);
        } else {
            if (p.c >= lines[p.l].len) {
                if (p.l == line_count - 1) return p;
                p.l++;
                p.c = 0;
                if (word) return p;
                continue;
            }
            do p.c++;
            while (p.c < lines[p.l].len && ((unsigned char)lines[p.l].text[p.c] & 0xC0) == 0x80);
        }
        if (!word) return p;
        /* Words: stop at the start of one going left, after one going right. */
        int c = dir < 0 ? p.c : p.c - 1;
        int in_word = c >= 0 && c < lines[p.l].len && is_word(lines[p.l].text[c]);
        int edge = dir < 0 ? (in_word && (p.c == 0 || !is_word(lines[p.l].text[p.c - 1])))
                           : (in_word && (p.c >= lines[p.l].len || !is_word(lines[p.l].text[p.c])));
        if (edge) return p;
    } while (1);
}

static void move_to(pos_t p, int extend) {
    cur = p;
    if (!extend) anchor = cur;
}

static int edit_key(const cykwin_event_t* ev) {
    int shift = (ev->modifiers & CYK_MOD_SHIFT) != 0, ctrl = (ev->modifiers & CYK_MOD_CTRL) != 0;
    int vertical = 0;
    switch (ev->key) {
    case CYK_KEY_LEFT:
        if (has_selection() && !shift) move_to(pos_before(cur, anchor) ? cur : anchor, 0);
        else move_to(step(cur, -1, ctrl), shift);
        break;
    case CYK_KEY_RIGHT:
        if (has_selection() && !shift) move_to(pos_before(cur, anchor) ? anchor : cur, 0);
        else move_to(step(cur, 1, ctrl), shift);
        break;
    case CYK_KEY_UP:
    case CYK_KEY_DOWN:
    case CYK_KEY_PAGEUP:
    case CYK_KEY_PAGEDOWN: {
        int delta = ev->key == CYK_KEY_UP ? -1 : ev->key == CYK_KEY_DOWN ? 1 : ev->key == CYK_KEY_PAGEUP ? -rows_shown() : rows_shown();
        if (goal_x < 0) goal_x = column_of(cur.l, cur.c);
        int l = cur.l + delta;
        if (l < 0) l = 0;
        if (l >= line_count) l = line_count - 1;
        if (ev->key == CYK_KEY_PAGEUP || ev->key == CYK_KEY_PAGEDOWN) top += l - cur.l;
        move_to((pos_t){ l, offset_of_column(l, goal_x) }, shift);
        vertical = 1;
        break;
    }
    case CYK_KEY_HOME:
        if (ctrl) move_to((pos_t){ 0, 0 }, shift);
        else {
            /* First to the indentation, then to the start. */
            int ind = 0;
            while (ind < lines[cur.l].len && (lines[cur.l].text[ind] == ' ' || lines[cur.l].text[ind] == '\t')) ind++;
            move_to((pos_t){ cur.l, cur.c == ind ? 0 : ind }, shift);
        }
        break;
    case CYK_KEY_END:
        if (ctrl) move_to((pos_t){ line_count - 1, lines[line_count - 1].len }, shift);
        else move_to((pos_t){ cur.l, lines[cur.l].len }, shift);
        break;
    case CYK_KEY_BACKSPACE:
    case CYK_KEY_DELETE:
        remember(EDIT_DELETE);
        if (!has_selection()) anchor = step(cur, ev->key == CYK_KEY_DELETE ? 1 : -1, ctrl);
        delete_selection();
        after_edit();
        return 1;
    case CYK_KEY_ENTER:
    case CYK_KEY_KPENTER: {
        remember(EDIT_OTHER);
        delete_selection();
        int ind = 0;
        while (ind < lines[cur.l].len && ind < cur.c && (lines[cur.l].text[ind] == ' ' || lines[cur.l].text[ind] == '\t')) ind++;
        char* prefix = (char*)malloc((size_t)ind + 1);
        if (prefix) memcpy(prefix, lines[cur.l].text, (size_t)ind);
        insert_text("\n", 1);
        if (prefix) insert_text(prefix, (size_t)ind);
        free(prefix);
        after_edit();
        return 1;
    }
    case CYK_KEY_TAB:
        remember(EDIT_OTHER);
        delete_selection();
        insert_text("    ", 4 - column_of(cur.l, cur.c) % 4);
        after_edit();
        return 1;
    default:
        if (ctrl) {
            switch (ev->key) {
            case CYK_KEY_A:
                anchor = (pos_t){ 0, 0 };
                cur = (pos_t){ line_count - 1, lines[line_count - 1].len };
                break;
            case CYK_KEY_C: copy(); return 1;
            case CYK_KEY_X:
                if (!has_selection()) return 1;
                remember(EDIT_OTHER);
                copy();
                delete_selection();
                after_edit();
                return 1;
            case CYK_KEY_V: paste(); return 1;
            case CYK_KEY_Z:
                undo_last();
                after_edit();
                return 1;
            default: return 0;
            }
            break;
        }
        if (ev->codepoint >= 32 && ev->codepoint != 127) {
            remember(EDIT_TYPE);
            delete_selection();
            char buf[4];
            uint32_t cp = ev->codepoint;
            int n = cp < 0x80 ? (buf[0] = (char)cp, 1)
                    : cp < 0x800 ? (buf[0] = (char)(0xC0 | (cp >> 6)), buf[1] = (char)(0x80 | (cp & 0x3F)), 2)
                                 : (buf[0] = (char)(0xE0 | (cp >> 12)), buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F)),
                                    buf[2] = (char)(0x80 | (cp & 0x3F)), 3);
            insert_text(buf, (size_t)n);
            after_edit();
            return 1;
        }
        return 0;
    }
    if (!vertical) goal_x = -1;
    last_edit_kind = EDIT_OTHER;
    if (top > line_count - 1) top = line_count - 1;
    if (top < 0) top = 0;
    keep_cursor_visible();
    show_position();
    return 1;
}

static pos_t pos_at(int x, int y) {
    int l = top + (y - PAD) / ch;
    if (y < PAD) l = top - 1;
    if (l < 0) l = 0;
    if (l >= line_count) l = line_count - 1;
    int col = (x - gutter_w() - PAD + scroll_x + cw / 2) / cw;
    if (col < 0) col = 0;
    return (pos_t){ l, offset_of_column(l, col) };
}

static int view_event(ui_widget_t* g, const cykwin_event_t* ev, void* data) {
    (void)g, (void)data;
    switch (ev->type) {
    case CYKWIN_EVENT_KEY: return ev->value ? edit_key(ev) : 0;
    case CYKWIN_EVENT_BUTTON:
        if (ev->button != CYK_BTN_LEFT) {
            if (ev->button == CYK_BTN_MIDDLE && ev->value) {
                move_to(pos_at(ev->x, ev->y), 0);
                paste();
                return 1;
            }
            return 0;
        }
        selecting = ev->value;
        if (ev->value) {
            move_to(pos_at(ev->x, ev->y), (ev->modifiers & CYK_MOD_SHIFT) != 0);
            goal_x = -1;
            show_position();
        } else {
            copy(); /* a selection is copied, as in the terminal */
        }
        return 1;
    case CYKWIN_EVENT_POINTER_MOTION:
        if (!selecting) return 0;
        move_to(pos_at(ev->x, ev->y), 1);
        keep_cursor_visible();
        show_position();
        return 1;
    case CYKWIN_EVENT_WHEEL:
        top += ev->value * 3;
        if (top > line_count - rows_shown()) top = line_count - rows_shown();
        if (top < 0) top = 0;
        sync_bar();
        return 1;
    }
    return 0;
}

static void scrolled(ui_widget_t* b, void* data) {
    (void)data;
    top = ui_scrollbar_value(b);
    ui_redraw(view);
}

/* ---- Commands ------------------------------------------------------------------------ */

static void do_open(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    if (modified && !close_armed) {
        close_armed = 1;
        say("There are unsaved changes: press Open again to discard them");
        return;
    }
    close_armed = 0;
    char name[512];
    snprintf(name, sizeof(name), "%s", ui_text(path_field));
    if (!name[0]) {
        say("Type the name of the file to open in the bar above");
        ui_focus(path_field);
        return;
    }
    load_file(name);
    keep_cursor_visible();
    ui_focus(view);
}

static void do_save(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    char name[512];
    snprintf(name, sizeof(name), "%s", ui_text(path_field));
    if (name[0]) snprintf(path, sizeof(path), "%s", name);
    if (save_file() == 0) ui_focus(view);
}

static void field_enter(ui_widget_t* f, void* data) {
    (void)f;
    /* Enter in the name bar opens that file unless it is the one being edited. */
    if (!strcmp(ui_text(path_field), path)) do_save(0, data);
    else do_open(0, data);
}

static int window_keys(ui_window_t* w, const cykwin_event_t* ev, void* data) {
    (void)w, (void)data;
    if (!(ev->modifiers & CYK_MOD_CTRL)) return 0;
    if (ev->key == CYK_KEY_S) {
        do_save(0, 0);
        return 1;
    }
    if (ev->key == CYK_KEY_O) {
        ui_focus(path_field);
        ui_text_field_select_all(path_field);
        say("Type a file name and press Enter to open it");
        return 1;
    }
    if (ev->key == CYK_KEY_N) {
        if (modified && !close_armed) {
            close_armed = 1;
            say("There are unsaved changes: press Ctrl+N again to discard them");
            return 1;
        }
        close_armed = 0;
        clear_text();
        path[0] = 0;
        modified = 0;
        ui_set_text(path_field, "");
        update_title();
        ui_focus(view);
        return 1;
    }
    return 0;
}

/* The bar's menus: each item does what its shortcut does. */
enum { MENU_NEW = 1, MENU_OPEN, MENU_SAVE, MENU_UNDO, MENU_CUT, MENU_COPY, MENU_PASTE, MENU_SELECT_ALL };

static const cykwin_menu_item_t MENU[] = {
    { "File", MENU_NEW, "New", "Ctrl+N", 0 },
    { "File", MENU_OPEN, "Open...", "Ctrl+O", 0 },
    { "File", MENU_SAVE, "Save", "Ctrl+S", 0 },
    { "Edit", MENU_UNDO, "Undo", "Ctrl+Z", 0 },
    { "Edit", 0, "", 0, CYKWIN_MENU_SEPARATOR },
    { "Edit", MENU_CUT, "Cut", "Ctrl+X", 0 },
    { "Edit", MENU_COPY, "Copy", "Ctrl+C", 0 },
    { "Edit", MENU_PASTE, "Paste", "Ctrl+V", 0 },
    { "Edit", 0, "", 0, CYKWIN_MENU_SEPARATOR },
    { "Edit", MENU_SELECT_ALL, "Select All", "Ctrl+A", 0 },
};

static void on_menu(ui_window_t* w, unsigned int id, void* data) {
    static const int KEYS[] = { 0, CYK_KEY_N, CYK_KEY_O, CYK_KEY_S, CYK_KEY_Z, CYK_KEY_X, CYK_KEY_C, CYK_KEY_V, CYK_KEY_A };
    if (id < 1 || id >= sizeof KEYS / sizeof KEYS[0]) return;
    cykwin_event_t key;
    memset(&key, 0, sizeof key);
    key.type = CYKWIN_EVENT_KEY;
    key.value = 1;
    key.key = KEYS[id];
    key.modifiers = CYK_MOD_CTRL;
    if (id <= MENU_SAVE) {
        window_keys(w, &key, data);
    } else {
        edit_key(&key);
        ui_focus(view);
    }
}

static void on_close(ui_window_t* w, void* data) {
    (void)w, (void)data;
    if (modified && !close_armed) {
        close_armed = 1;
        say("There are unsaved changes: close again to discard them, or press Ctrl+S");
        return;
    }
    ui_quit();
}

static void layout(ui_window_t* w, int width, int height, void* data) {
    (void)w, (void)data;
    ui_set_rect(path_field, gfx_rect(8, 8, width - 8 - 160, 28));
    ui_set_rect(open_button, gfx_rect(width - 146, 8, 66, 28));
    ui_set_rect(save_button, gfx_rect(width - 74, 8, 66, 28));
    ui_set_rect(view, gfx_rect(8, 44, width - 16 - 12, height - 44 - 30));
    ui_set_rect(bar, gfx_rect(width - 8 - 12, 44, 12, height - 44 - 30));
    ui_set_rect(status, gfx_rect(10, height - 26, width - 20, 22));
    if (line_count) keep_cursor_visible();
}

int main(int argc, char** argv) {
    conn = cykwin_connect("cykedit");
    if (!conn) {
        fprintf(stderr, "cykedit: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    cw = gfx_font_width(ui_font());
    ch = gfx_font_height(ui_font());
    win = ui_window_create(conn, "Text Editor", 720, 520, 0);
    if (!win) return 1;
    path_field = ui_text_field(win, "", field_enter, 0, 0);
    open_button = ui_button(win, "Open", do_open, 0);
    save_button = ui_button(win, "Save", do_save, 0);
    view = ui_canvas(win, draw_view, view_event, 0);
    bar = ui_scrollbar(win, scrolled, 0);
    status = ui_label(win, "");
    ui_label_style(status, UI_TEXT_DIM, 0);
    cykwin_window_set_size_limits(ui_window_cykwin(win), 360, 200, 0, 0);
    cykwin_window_set_cursor(ui_window_cykwin(win), CYKWIN_CURSOR_ARROW);
    clear_text();
    ui_window_set_layout(win, layout, 0);
    ui_window_set_keys(win, window_keys, 0);
    ui_window_set_close(win, on_close, 0);
    ui_window_set_menu(win, MENU, (int)(sizeof MENU / sizeof MENU[0]), on_menu, 0);
    if (argc > 1) {
        load_file(argv[1]);
        ui_set_text(path_field, argv[1]);
    } else {
        update_title();
        show_position();
    }
    keep_cursor_visible();
    ui_focus(view);
    int r = ui_run(conn);
    cykwin_disconnect(conn);
    return r < 0 ? 1 : 0;
}
