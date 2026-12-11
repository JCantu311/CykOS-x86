/* libcykwin widgets (cykui.h). Windows are redrawn whole when anything in
 * them changes: they are small, and the server only copies what differs. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cykos/syscall.h>
#include <cykui.h>

#define ROW_H 18
#define BAR_W 16 /* scroll bar width, and the size of its arrow buttons */
#define DOUBLE_CLICK_MS 400

enum { W_LABEL, W_BUTTON, W_CHECK, W_FIELD, W_LIST, W_SCROLL, W_CANVAS, W_GROUP };

typedef struct {
    char* text;
    gfx_color_t icon;
    long value;
} item_t;

struct ui_widget {
    ui_window_t* win;
    int type;
    gfx_rect_t rect;
    int visible, enabled;
    char* text;
    gfx_color_t color;
    int align;
    ui_callback_t cb1, cb2;
    void* data;
    int checked;
    /* Text field: byte offsets. */
    size_t len, cap;
    int cursor, anchor, scroll_x;
    /* List. */
    item_t* items;
    int count, items_cap, selected, top;
    /* Scrollbar (also a list's own). arrow: the arrow button held down
     * (-1 up, 1 down, 0 none). */
    int total, page, value;
    int dragging, drag_offset, arrow;
    /* Canvas. */
    ui_draw_t draw;
    ui_event_t event;
    /* Double clicks. */
    unsigned int last_click;
    int last_click_at;
};

struct ui_window {
    cykwin_conn_t* conn;
    cykwin_window_t* cw;
    ui_window_t* next;
    ui_widget_t** widgets;
    int count, cap;
    ui_widget_t *focus, *hover, *pressed;
    int dirty;
    int width, height;
    void (*layout)(ui_window_t*, int, int, void*);
    void* layout_data;
    void (*on_close)(ui_window_t*, void*);
    void* close_data;
    int (*on_key)(ui_window_t*, const cykwin_event_t*, void*);
    void* key_data;
    void (*on_menu)(ui_window_t*, unsigned int, void*);
    void* menu_data;
    int focused;
};

static ui_window_t* windows;
static int quitting;
static int timer_ms;
static unsigned int timer_due;
static void (*timer_fn)(void*);
static void* timer_data;

static unsigned int now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

const gfx_font_t* ui_font(void) { return gfx_font_default(); }

static char* dup_text(const char* s) {
    s = s ? s : "";
    char* d = (char*)malloc(strlen(s) + 1);
    if (d) strcpy(d, s);
    return d;
}

void ui_draw_text_fit(gfx_surface_t* s, int x, int y, const char* text, int max_w, gfx_color_t color) {
    const gfx_font_t* f = ui_font();
    int cw = gfx_font_width(f);
    if (gfx_utf8_length(text, -1) * cw <= max_w) {
        gfx_draw_text(s, f, x, y, text, color);
        return;
    }
    int keep = max_w / cw - 2;
    const char* p = text;
    const char* end = text + strlen(text);
    for (int i = 0; i < keep && p < end; i++) gfx_utf8_next(&p, end);
    int nx = gfx_draw_text_ex(s, f, x, y, text, keep > 0 ? (int)(p - text) : 0, color, 0);
    gfx_draw_text(s, f, nx, y, "..", color);
}

/* ---- Windows ------------------------------------------------------------------- */

static ui_window_t* find_window(cykwin_window_t* cw) {
    for (ui_window_t* w = windows; w; w = w->next)
        if (w->cw == cw) return w;
    return 0;
}

ui_window_t* ui_window_create_at(cykwin_conn_t* c, const char* title, int x, int y, int width, int height,
                                 unsigned int flags) {
    ui_window_t* w = (ui_window_t*)calloc(1, sizeof(*w));
    if (!w) return 0;
    w->cw = cykwin_window_create(c, title, x, y, width, height, flags | CYKWIN_WINDOW_OPAQUE);
    if (!w->cw) {
        free(w);
        return 0;
    }
    w->conn = c;
    w->width = width;
    w->height = height;
    w->dirty = 1;
    w->focused = 1;
    w->next = windows;
    windows = w;
    return w;
}

ui_window_t* ui_window_create(cykwin_conn_t* c, const char* title, int width, int height, unsigned int flags) {
    return ui_window_create_at(c, title, CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, width, height, flags);
}

static void free_widget(ui_widget_t* g) {
    free(g->text);
    for (int i = 0; i < g->count; i++) free(g->items[i].text);
    free(g->items);
    free(g);
}

void ui_window_destroy(ui_window_t* w) {
    if (!w) return;
    for (ui_window_t** p = &windows; *p; p = &(*p)->next)
        if (*p == w) {
            *p = w->next;
            break;
        }
    for (int i = 0; i < w->count; i++) free_widget(w->widgets[i]);
    free(w->widgets);
    cykwin_window_destroy(w->cw);
    free(w);
}

cykwin_window_t* ui_window_cykwin(ui_window_t* w) { return w->cw; }
void ui_window_set_title(ui_window_t* w, const char* title) { cykwin_window_set_title(w->cw, title); }
int ui_window_width(const ui_window_t* w) { return w->width; }
int ui_window_height(const ui_window_t* w) { return w->height; }

void ui_window_set_layout(ui_window_t* w, void (*layout)(ui_window_t*, int, int, void*), void* data) {
    w->layout = layout;
    w->layout_data = data;
    if (layout) layout(w, w->width, w->height, data);
    w->dirty = 1;
}

void ui_window_set_close(ui_window_t* w, void (*on_close)(ui_window_t*, void*), void* data) {
    w->on_close = on_close;
    w->close_data = data;
}

void ui_window_set_keys(ui_window_t* w, int (*on_key)(ui_window_t*, const cykwin_event_t*, void*), void* data) {
    w->on_key = on_key;
    w->key_data = data;
}

int ui_window_set_menu(ui_window_t* w, const cykwin_menu_item_t* items, int count,
                       void (*on_menu)(ui_window_t*, unsigned int, void*), void* data) {
    w->on_menu = on_menu;
    w->menu_data = data;
    return cykwin_window_set_menu(w->cw, items, count);
}

void ui_window_redraw(ui_window_t* w) { w->dirty = 1; }

static void list_show(ui_widget_t* g, int index);
static void list_clamp_top(ui_widget_t* g);

/* ---- Widgets: common ------------------------------------------------------------ */

static ui_widget_t* add(ui_window_t* w, int type) {
    if (w->count == w->cap) {
        int cap = w->cap ? w->cap * 2 : 16;
        ui_widget_t** widgets = (ui_widget_t**)realloc(w->widgets, (size_t)cap * sizeof(*widgets));
        if (!widgets) return 0;
        w->widgets = widgets;
        w->cap = cap;
    }
    ui_widget_t* g = (ui_widget_t*)calloc(1, sizeof(*g));
    if (!g) return 0;
    g->win = w;
    g->type = type;
    g->visible = g->enabled = 1;
    g->color = UI_TEXT;
    g->selected = -1;
    g->last_click_at = -1;
    w->widgets[w->count++] = g;
    w->dirty = 1;
    return g;
}

static int focusable(const ui_widget_t* g) {
    return g->visible && g->enabled && g->type != W_LABEL && g->type != W_GROUP && g->type != W_SCROLL &&
           (g->type != W_CANVAS || g->event);
}

void ui_set_rect(ui_widget_t* g, gfx_rect_t r) {
    g->rect = r;
    if (g->type == W_LIST) {
        list_clamp_top(g);
        list_show(g, g->selected);
    }
    g->win->dirty = 1;
}
gfx_rect_t ui_rect(const ui_widget_t* g) { return g->rect; }
void ui_set_visible(ui_widget_t* g, int v) {
    g->visible = v;
    if (!v && g->win->focus == g) g->win->focus = 0;
    g->win->dirty = 1;
}
void ui_set_enabled(ui_widget_t* g, int e) {
    g->enabled = e;
    g->win->dirty = 1;
}
ui_window_t* ui_widget_window(const ui_widget_t* g) { return g->win; }
void ui_redraw(ui_widget_t* g) { g->win->dirty = 1; }

void ui_focus(ui_widget_t* g) {
    if (g && !focusable(g)) return;
    g->win->focus = g;
    g->win->dirty = 1;
}
ui_widget_t* ui_focused(ui_window_t* w) { return w->focus; }

void ui_set_text(ui_widget_t* g, const char* text) {
    char* t = dup_text(text);
    if (!t) return;
    free(g->text);
    g->text = t;
    g->len = strlen(t);
    g->cap = g->len + 1;
    g->cursor = g->anchor = (int)g->len;
    g->scroll_x = 0;
    g->win->dirty = 1;
}
const char* ui_text(const ui_widget_t* g) { return g->text ? g->text : ""; }

ui_widget_t* ui_label(ui_window_t* w, const char* text) {
    ui_widget_t* g = add(w, W_LABEL);
    if (g) ui_set_text(g, text);
    return g;
}

void ui_label_style(ui_widget_t* g, gfx_color_t color, int align) {
    g->color = color;
    g->align = align;
    g->win->dirty = 1;
}

ui_widget_t* ui_group(ui_window_t* w, const char* text) {
    ui_widget_t* g = add(w, W_GROUP);
    if (g) ui_set_text(g, text);
    return g;
}

ui_widget_t* ui_button(ui_window_t* w, const char* text, ui_callback_t on_click, void* data) {
    ui_widget_t* g = add(w, W_BUTTON);
    if (!g) return 0;
    ui_set_text(g, text);
    g->cb1 = on_click;
    g->data = data;
    return g;
}

ui_widget_t* ui_checkbox(ui_window_t* w, const char* text, int checked, ui_callback_t on_change, void* data) {
    ui_widget_t* g = add(w, W_CHECK);
    if (!g) return 0;
    ui_set_text(g, text);
    g->checked = checked != 0;
    g->cb1 = on_change;
    g->data = data;
    return g;
}
int ui_checked(const ui_widget_t* g) { return g->checked; }
void ui_set_checked(ui_widget_t* g, int c) {
    g->checked = c != 0;
    g->win->dirty = 1;
}

ui_widget_t* ui_text_field(ui_window_t* w, const char* text, ui_callback_t on_enter, ui_callback_t on_change,
                           void* data) {
    ui_widget_t* g = add(w, W_FIELD);
    if (!g) return 0;
    ui_set_text(g, text);
    g->cb1 = on_enter;
    g->cb2 = on_change;
    g->data = data;
    return g;
}

void ui_text_field_select_all(ui_widget_t* g) {
    g->anchor = 0;
    g->cursor = (int)g->len;
    g->win->dirty = 1;
}

ui_widget_t* ui_list(ui_window_t* w, ui_callback_t on_select, ui_callback_t on_activate, void* data) {
    ui_widget_t* g = add(w, W_LIST);
    if (!g) return 0;
    g->cb1 = on_select;
    g->cb2 = on_activate;
    g->data = data;
    return g;
}

ui_widget_t* ui_scrollbar(ui_window_t* w, ui_callback_t on_change, void* data) {
    ui_widget_t* g = add(w, W_SCROLL);
    if (!g) return 0;
    g->cb1 = on_change;
    g->data = data;
    return g;
}

ui_widget_t* ui_canvas(ui_window_t* w, ui_draw_t draw, ui_event_t event, void* data) {
    ui_widget_t* g = add(w, W_CANVAS);
    if (!g) return 0;
    g->draw = draw;
    g->event = event;
    g->data = data;
    return g;
}

/* ---- Lists ------------------------------------------------------------------------ */

static int list_rows(const ui_widget_t* g) { return (g->rect.h - 4) / ROW_H > 0 ? (g->rect.h - 4) / ROW_H : 1; }

static int list_has_bar(const ui_widget_t* g) { return g->count > list_rows(g); }

static void list_clamp_top(ui_widget_t* g) { g->top = clampi(g->top, 0, g->count > list_rows(g) ? g->count - list_rows(g) : 0); }

static void list_show(ui_widget_t* g, int index) {
    if (index < 0 || g->rect.h <= 0) return; /* not placed yet: done in ui_set_rect */
    if (index < g->top) g->top = index;
    if (index >= g->top + list_rows(g)) g->top = index - list_rows(g) + 1;
    list_clamp_top(g);
}

void ui_list_clear(ui_widget_t* g) {
    for (int i = 0; i < g->count; i++) free(g->items[i].text);
    g->count = 0;
    g->selected = -1;
    g->top = 0;
    g->win->dirty = 1;
}

int ui_list_add(ui_widget_t* g, const char* text, gfx_color_t icon, long value) {
    if (g->count == g->items_cap) {
        int cap = g->items_cap ? g->items_cap * 2 : 32;
        item_t* items = (item_t*)realloc(g->items, (size_t)cap * sizeof(item_t));
        if (!items) return -1;
        g->items = items;
        g->items_cap = cap;
    }
    item_t* it = &g->items[g->count];
    it->text = dup_text(text);
    it->icon = icon;
    it->value = value;
    g->win->dirty = 1;
    return g->count++;
}

int ui_list_count(const ui_widget_t* g) { return g->count; }
const char* ui_list_text(const ui_widget_t* g, int i) { return i >= 0 && i < g->count ? g->items[i].text : 0; }
long ui_list_value(const ui_widget_t* g, int i) { return i >= 0 && i < g->count ? g->items[i].value : 0; }
int ui_list_selected(const ui_widget_t* g) { return g->selected; }

void ui_list_select(ui_widget_t* g, int index) {
    g->selected = index >= 0 && index < g->count ? index : -1;
    list_show(g, g->selected);
    g->win->dirty = 1;
}

static void list_move(ui_widget_t* g, int index) {
    if (!g->count) return;
    index = clampi(index, 0, g->count - 1);
    if (index == g->selected) return;
    ui_list_select(g, index);
    if (g->cb1) g->cb1(g, g->data);
}

/* ---- Scrollbars --------------------------------------------------------------------- */

void ui_scrollbar_set(ui_widget_t* g, int total, int page, int value) {
    g->total = total > 0 ? total : 0;
    g->page = page > 0 ? page : 1;
    g->value = clampi(value, 0, g->total > g->page ? g->total - g->page : 0);
    g->win->dirty = 1;
}

int ui_scrollbar_value(const ui_widget_t* g) { return g->value; }

/* A scroll bar has an arrow button at each end and a track between them. */
static int arrow_size(gfx_rect_t bar) { return bar.h >= 2 * BAR_W ? BAR_W : bar.h / 2; }

static gfx_rect_t bar_track(gfx_rect_t bar) {
    int a = arrow_size(bar);
    return gfx_rect(bar.x, bar.y + a, bar.w, bar.h - 2 * a);
}

/* -1 on the up arrow, 1 on the down arrow, 0 elsewhere. */
static int bar_arrow_at(gfx_rect_t bar, int y) {
    int a = arrow_size(bar);
    return y < bar.y + a ? -1 : y >= bar.y + bar.h - a ? 1 : 0;
}

/* The thumb of a bar's track, for total/page/value; empty when everything
 * fits. */
static gfx_rect_t thumb_rect(gfx_rect_t track, int total, int page, int value) {
    if (total <= page || total <= 0) return gfx_rect(track.x, track.y, track.w, 0);
    int h = track.h * page / total;
    if (h < 8) h = 8;
    if (h > track.h) h = track.h;
    int y = track.y + (int)((long)(track.h - h) * value / (total - page));
    return gfx_rect(track.x, y, track.w, h);
}

static int value_at(gfx_rect_t track, int total, int page, int y) {
    gfx_rect_t t = thumb_rect(track, total, page, 0);
    int span = track.h - t.h;
    if (span <= 0 || total <= page) return 0;
    return clampi((int)((long)(y - track.y) * (total - page) / span), 0, total - page);
}

/* Scroll bars: a light track with a rounded thumb, and small arrows at the
 * ends. A bar that cannot scroll shows only the track. */
static void draw_bar(gfx_surface_t* s, gfx_rect_t bar, int total, int page, int value, int arrow) {
    int a = arrow_size(bar);
    gfx_rect_t up = gfx_rect(bar.x, bar.y, bar.w, a), down = gfx_rect(bar.x, bar.y + bar.h - a, bar.w, a);
    gfx_rect_t track = bar_track(bar);
    int usable = total > page;
    gfx_fill_rect(s, bar, GFX_RGB(240, 242, 246));
    gfx_fill_rect(s, gfx_rect(bar.x, bar.y, 1, bar.h), UI_BORDER);
    for (int i = 0; i < 2 && usable; i++) {
        gfx_rect_t r = i ? down : up;
        if (arrow == (i ? 1 : -1)) gfx_fill_rect(s, gfx_rect(r.x + 1, r.y, r.w - 1, r.h), GFX_THEME_PRESSED);
        gfx_draw_arrow(s, gfx_rect(r.x + 1, r.y, r.w - 1, r.h), i ? GFX_ARROW_DOWN : GFX_ARROW_UP, GFX_THEME_TEXT_DIM);
    }
    gfx_rect_t t = thumb_rect(track, total, page, value);
    if (usable && t.h > 0)
        gfx_fill_rounded_rect(s, gfx_rect(t.x + 3, t.y + 1, t.w - 5, t.h - 2), (t.w - 5) / 2, GFX_THEME_BORDER_STRONG);
}

/* The bar shares its outline with the list's right edge. */
static gfx_rect_t list_bar(const ui_widget_t* g) {
    return gfx_rect(g->rect.x + g->rect.w - BAR_W, g->rect.y, BAR_W, g->rect.h);
}

/* ---- Text fields -------------------------------------------------------------------- */

static int char_width(void) { return gfx_font_width(ui_font()); }

/* Byte offset -> character index. */
static int chars_before(const ui_widget_t* g, int offset) { return gfx_utf8_length(g->text, offset); }

static int next_offset(const ui_widget_t* g, int offset) {
    const char* p = g->text + offset;
    if (offset >= (int)g->len) return (int)g->len;
    gfx_utf8_next(&p, g->text + g->len);
    return (int)(p - g->text);
}

static int prev_offset(const ui_widget_t* g, int offset) {
    if (offset <= 0) return 0;
    offset--;
    while (offset > 0 && ((unsigned char)g->text[offset] & 0xC0) == 0x80) offset--;
    return offset;
}

static int offset_at_x(const ui_widget_t* g, int x) {
    int target = (x - g->rect.x - 6 + g->scroll_x + char_width() / 2) / char_width();
    int off = 0;
    for (int i = 0; i < target && off < (int)g->len; i++) off = next_offset(g, off);
    return off;
}

static void field_delete_selection(ui_widget_t* g) {
    int a = g->anchor < g->cursor ? g->anchor : g->cursor, b = g->anchor < g->cursor ? g->cursor : g->anchor;
    if (a == b) return;
    memmove(g->text + a, g->text + b, g->len - (size_t)b + 1);
    g->len -= (size_t)(b - a);
    g->cursor = g->anchor = a;
}

static void field_insert(ui_widget_t* g, const char* s, size_t n) {
    field_delete_selection(g);
    if (g->len + n + 1 > g->cap) {
        size_t cap = (g->len + n + 1) * 2;
        char* t = (char*)realloc(g->text, cap);
        if (!t) return;
        g->text = t;
        g->cap = cap;
    }
    memmove(g->text + g->cursor + n, g->text + g->cursor, g->len - (size_t)g->cursor + 1);
    memcpy(g->text + g->cursor, s, n);
    g->len += n;
    g->cursor += (int)n;
    g->anchor = g->cursor;
}

static void field_scroll(ui_widget_t* g) {
    int inner = g->rect.w - 12;
    int cx = chars_before(g, g->cursor) * char_width();
    if (cx - g->scroll_x > inner - 2) g->scroll_x = cx - inner + 2;
    if (cx < g->scroll_x) g->scroll_x = cx;
    if (g->scroll_x < 0) g->scroll_x = 0;
}

/* Puts the selection on the session's clipboard. */
static void field_copy_selection(const ui_widget_t* g) {
    int a = g->anchor < g->cursor ? g->anchor : g->cursor, b = g->anchor < g->cursor ? g->cursor : g->anchor;
    if (a == b) return;
    cykwin_clipboard_set(g->win->conn, g->text + a, (size_t)(b - a));
}

static int field_key(ui_widget_t* g, const cykwin_event_t* ev) {
    int shift = (ev->modifiers & CYK_MOD_SHIFT) != 0, ctrl = (ev->modifiers & CYK_MOD_CTRL) != 0;
    int changed = 0, handled = 1;
    switch (ev->key) {
    case CYK_KEY_LEFT: g->cursor = prev_offset(g, g->cursor); break;
    case CYK_KEY_RIGHT: g->cursor = next_offset(g, g->cursor); break;
    case CYK_KEY_HOME: g->cursor = 0; break;
    case CYK_KEY_END: g->cursor = (int)g->len; break;
    case CYK_KEY_BACKSPACE:
        if (g->anchor == g->cursor) g->anchor = prev_offset(g, g->cursor);
        field_delete_selection(g);
        changed = 1;
        break;
    case CYK_KEY_DELETE:
        if (g->anchor == g->cursor) g->anchor = next_offset(g, g->cursor);
        field_delete_selection(g);
        changed = 1;
        break;
    case CYK_KEY_ENTER:
    case CYK_KEY_KPENTER:
        if (g->cb1) g->cb1(g, g->data);
        return 1;
    default:
        handled = 0;
    }
    if (handled) {
        if (!shift && !changed) g->anchor = g->cursor;
    } else if (ctrl && ev->key == CYK_KEY_A) {
        ui_text_field_select_all(g);
    } else if (ctrl && (ev->key == CYK_KEY_C || ev->key == CYK_KEY_X)) {
        field_copy_selection(g);
        if (ev->key == CYK_KEY_X) {
            field_delete_selection(g);
            changed = 1;
        }
    } else if (ctrl && ev->key == CYK_KEY_V) {
        char* clip = cykwin_clipboard_get(g->win->conn, 0);
        if (clip && *clip) {
            /* One line only. */
            field_insert(g, clip, strcspn(clip, "\r\n"));
            changed = 1;
        }
        free(clip);
    } else if (ev->codepoint >= 32 && !ctrl && ev->codepoint != 127) {
        char buf[4];
        uint32_t cp = ev->codepoint;
        int n = cp < 0x80 ? (buf[0] = (char)cp, 1)
                : cp < 0x800 ? (buf[0] = (char)(0xC0 | (cp >> 6)), buf[1] = (char)(0x80 | (cp & 0x3F)), 2)
                             : (buf[0] = (char)(0xE0 | (cp >> 12)), buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F)),
                                buf[2] = (char)(0x80 | (cp & 0x3F)), 3);
        field_insert(g, buf, (size_t)n);
        changed = 1;
    } else {
        return 0;
    }
    field_scroll(g);
    g->win->dirty = 1;
    if (changed && g->cb2) g->cb2(g, g->data);
    return 1;
}

/* ---- Drawing -------------------------------------------------------------------- */

/* Text that is disabled is drawn in UI_TEXT_DIM. */
static void draw_text_state(gfx_surface_t* s, int x, int y, const char* text, int max_w, gfx_color_t color,
                            int enabled) {
    ui_draw_text_fit(s, x, y, text, max_w, enabled ? color : UI_TEXT_DIM);
}

/* A small list icon: a rounded swatch of the item's colour. */
static void draw_list_icon(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c) {
    gfx_fill_rounded_rect(s, r, 3, c | 0xFF000000u);
    gfx_draw_rounded_rect(s, r, 3, 1, GFX_RGBA(0, 0, 0, 60));
}

#define BUTTON_RADIUS 6
#define FIELD_RADIUS 5

static void draw_widget(ui_window_t* w, gfx_surface_t* s, ui_widget_t* g) {
    const gfx_font_t* f = ui_font();
    int fh = gfx_font_height(f), cw = gfx_font_width(f);
    gfx_rect_t r = g->rect;
    int focused = w->focus == g && w->focused;
    int hover = w->hover == g, pressed = w->pressed == g && hover;
    int text_y = r.y + (r.h - fh) / 2;
    switch (g->type) {
    case W_LABEL: {
        int tw = gfx_utf8_length(g->text, -1) * cw;
        int x = g->align == 1 ? r.x + (r.w - tw) / 2 : g->align == 2 ? r.x + r.w - tw : r.x;
        if (x < r.x) x = r.x;
        draw_text_state(s, x, text_y, g->text, r.w, g->color, g->enabled);
        break;
    }
    case W_GROUP: {
        /* A rounded frame with the title set into its top edge. */
        int top = r.y + fh / 2;
        gfx_draw_rounded_rect(s, gfx_rect(r.x, top, r.w, r.h - (top - r.y)), FIELD_RADIUS, 1, UI_BORDER);
        if (g->text[0]) {
            int tw = gfx_utf8_length(g->text, -1) * cw;
            if (tw > r.w - 20) tw = r.w - 20;
            gfx_fill_rect(s, gfx_rect(r.x + 8, r.y, tw + 4, fh), UI_BACKGROUND);
            draw_text_state(s, r.x + 10, r.y, g->text, tw, UI_TEXT, g->enabled);
        }
        break;
    }
    case W_BUTTON: {
        /* A rounded button; the focused (default) one is filled with the
         * accent colour. */
        gfx_fill_rect(s, r, UI_BACKGROUND);
        gfx_color_t fill, line, ink = UI_TEXT;
        if (!g->enabled) fill = UI_BACKGROUND, line = UI_BORDER;
        else if (focused) {
            fill = pressed ? GFX_THEME_ACCENT_DARK : hover ? GFX_RGB(74, 147, 236) : UI_ACCENT;
            line = GFX_THEME_ACCENT_DARK;
            ink = GFX_WHITE;
        } else {
            fill = pressed ? GFX_THEME_PRESSED : hover ? GFX_THEME_HOVER : UI_SURFACE;
            line = GFX_THEME_BORDER_STRONG;
        }
        gfx_fill_rounded_rect(s, gfx_rect(r.x, r.y + 1, r.w, r.h - 1), BUTTON_RADIUS, GFX_RGBA(0, 0, 0, 24));
        gfx_fill_rounded_rect(s, gfx_rect(r.x, r.y, r.w, r.h - 1), BUTTON_RADIUS, line);
        gfx_fill_rounded_rect(s, gfx_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 3), BUTTON_RADIUS - 1, fill);
        int tw = gfx_utf8_length(g->text, -1) * cw;
        int x = r.x + (r.w - tw) / 2;
        if (x < r.x + 4) x = r.x + 4;
        draw_text_state(s, x, text_y - 1, g->text, r.w - 8, ink, g->enabled);
        break;
    }
    case W_CHECK: {
        /* A rounded box, filled with the accent colour and ticked when
         * checked. */
        gfx_rect_t box = gfx_rect(r.x, r.y + (r.h - 14) / 2, 14, 14);
        gfx_color_t on = g->enabled ? (pressed ? GFX_THEME_ACCENT_DARK : UI_ACCENT) : UI_TEXT_DIM;
        if (g->checked) {
            gfx_fill_rounded_rect(s, box, 3, on);
            gfx_draw_icon(s, gfx_rect(box.x + 2, box.y + 2, 10, 10), GFX_ICON_CHECK, GFX_WHITE);
        } else {
            gfx_fill_rounded_rect(s, box, 3, pressed ? UI_ACCENT : GFX_THEME_BORDER_STRONG);
            gfx_fill_rounded_rect(s, gfx_rect(box.x + 1, box.y + 1, 12, 12), 2, hover ? GFX_THEME_ACCENT_SOFT : UI_SURFACE);
        }
        int tw = gfx_utf8_length(g->text, -1) * cw;
        if (tw > r.w - 20) tw = r.w - 20;
        draw_text_state(s, r.x + 19, text_y, g->text, r.w - 20, UI_TEXT, g->enabled);
        if (focused && g->text[0])
            gfx_draw_rounded_rect(s, gfx_rect(r.x + 17, text_y - 1, tw + 4, fh + 2), 3, 1, UI_ACCENT);
        break;
    }
    case W_FIELD: {
        gfx_fill_rect(s, r, UI_BACKGROUND);
        gfx_fill_rounded_rect(s, r, FIELD_RADIUS, focused ? UI_ACCENT : GFX_THEME_BORDER_STRONG);
        int ring = focused ? 2 : 1;
        gfx_fill_rounded_rect(s, gfx_rect(r.x + ring, r.y + ring, r.w - 2 * ring, r.h - 2 * ring),
                              FIELD_RADIUS - ring, g->enabled ? UI_SURFACE : UI_BACKGROUND);
        gfx_rect_t clip;
        gfx_rect_intersect(gfx_rect(r.x + 3, r.y + 2, r.w - 6, r.h - 4), s->clip, &clip);
        gfx_surface_t view = *s;
        view.clip = clip;
        int x0 = r.x + 6 - g->scroll_x;
        int a = g->anchor < g->cursor ? g->anchor : g->cursor, b = g->anchor < g->cursor ? g->cursor : g->anchor;
        gfx_draw_text(&view, f, x0, text_y, g->text, g->enabled ? UI_TEXT : UI_TEXT_DIM);
        if (focused && a != b) {
            /* The selection: white text on the accent colour. */
            int sx = x0 + chars_before(g, a) * cw;
            gfx_fill_rect(&view, gfx_rect(sx, text_y, chars_before(g, b) * cw + x0 - sx, fh), UI_SELECTION);
            gfx_draw_text_ex(&view, f, sx, text_y, g->text + a, b - a, UI_SELECTION_TEXT, 0);
        }
        if (focused) gfx_fill_rect(&view, gfx_rect(x0 + chars_before(g, g->cursor) * cw, text_y, 1, fh), UI_TEXT);
        break;
    }
    case W_LIST: {
        gfx_fill_rect(s, r, UI_BACKGROUND);
        gfx_fill_rounded_rect(s, r, FIELD_RADIUS, focused ? UI_ACCENT : GFX_THEME_BORDER_STRONG);
        gfx_fill_rounded_rect(s, gfx_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 2), FIELD_RADIUS - 1, UI_SURFACE);
        int bar = list_has_bar(g);
        int row_w = r.w - 4 - (bar ? BAR_W - 1 : 0);
        gfx_surface_t view = *s;
        gfx_rect_intersect(gfx_rect(r.x + 2, r.y + 2, row_w, r.h - 4), s->clip, &view.clip);
        for (int i = g->top; i < g->count && i < g->top + list_rows(g) + 1; i++) {
            int y = r.y + 2 + (i - g->top) * ROW_H;
            int tx = r.x + 6;
            gfx_color_t ink = g->enabled ? UI_TEXT : UI_TEXT_DIM;
            if (i == g->selected) {
                /* The row: the accent colour while the list has the focus,
                 * a soft tint otherwise. */
                gfx_fill_rounded_rect(&view, gfx_rect(r.x + 2, y, row_w, ROW_H), 4,
                                      focused ? UI_SELECTION : GFX_THEME_ACCENT_SOFT);
                if (focused) ink = UI_SELECTION_TEXT;
            }
            if (g->items[i].icon) {
                draw_list_icon(&view, gfx_rect(tx, y + (ROW_H - 12) / 2, 12, 12), g->items[i].icon);
                tx += 18;
            }
            ui_draw_text_fit(&view, tx, y + (ROW_H - fh) / 2, g->items[i].text, r.x + 2 + row_w - tx - 2, ink);
        }
        if (bar) draw_bar(s, list_bar(g), g->count, list_rows(g), g->top, g->arrow);
        break;
    }
    case W_SCROLL: draw_bar(s, r, g->total, g->page, g->value, g->arrow); break;
    case W_CANVAS: {
        gfx_rect_t clip;
        if (!g->draw || !gfx_rect_intersect(r, s->clip, &clip)) break;
        gfx_surface_t view = gfx_surface_view(s, r);
        g->draw(g, &view, g->data);
        break;
    }
    }
}

static void draw_window(ui_window_t* w) {
    gfx_surface_t* s = cykwin_window_surface(w->cw);
    if (!s) return;
    gfx_reset_clip(s);
    gfx_clear(s, UI_BACKGROUND);
    for (int i = 0; i < w->count; i++) {
        ui_widget_t* g = w->widgets[i];
        if (!g->visible || g->rect.w <= 0 || g->rect.h <= 0) continue;
        gfx_set_clip(s, g->rect);
        draw_widget(w, s, g);
        gfx_reset_clip(s);
    }
    cykwin_window_present(w->cw, 0, 0);
    w->dirty = 0;
}

/* ---- Input ------------------------------------------------------------------------ */

static ui_widget_t* widget_at(ui_window_t* w, int x, int y) {
    for (int i = w->count - 1; i >= 0; i--) {
        ui_widget_t* g = w->widgets[i];
        if (g->visible && g->enabled && g->type != W_LABEL && g->type != W_GROUP && gfx_rect_contains(g->rect, x, y))
            return g;
    }
    return 0;
}

static int is_double_click(ui_widget_t* g, int where) {
    unsigned int now = now_ms();
    int dbl = g->last_click_at == where && now - g->last_click < DOUBLE_CLICK_MS;
    g->last_click = now;
    g->last_click_at = dbl ? -1 : where;
    return dbl;
}

static int canvas_event(ui_widget_t* g, const cykwin_event_t* ev) {
    if (!g->event) return 0;
    cykwin_event_t local = *ev;
    local.x -= g->rect.x;
    local.y -= g->rect.y;
    if (g->event(g, &local, g->data)) g->win->dirty = 1;
    return 1;
}

/* One step of a scroll bar's arrows (and of the wheel). */
static int scroll_line(const ui_widget_t* g) { return g->page / 8 > 1 ? g->page / 8 : 1; }

/* A press on a scroll bar: an arrow moves one `line`, the track one page,
 * and the thumb starts a drag. Returns the new value (not yet clamped). */
static int bar_press(ui_widget_t* g, gfx_rect_t bar, int total, int page, int value, int line, int y) {
    int arrow = bar_arrow_at(bar, y);
    if (arrow) {
        g->arrow = arrow;
        return value + arrow * line;
    }
    gfx_rect_t t = thumb_rect(bar_track(bar), total, page, value);
    if (t.h <= 0) return value;
    if (y >= t.y && y < t.y + t.h) {
        g->dragging = 1;
        g->drag_offset = y - t.y;
        return value;
    }
    return value + (y < t.y ? -page : page);
}

static void press(ui_window_t* w, ui_widget_t* g, const cykwin_event_t* ev) {
    if (focusable(g) && w->focus != g) {
        w->focus = g;
        if (g->type == W_FIELD) g->anchor = g->cursor;
    }
    w->pressed = g;
    w->dirty = 1;
    switch (g->type) {
    case W_FIELD:
        if (is_double_click(g, 0)) {
            ui_text_field_select_all(g);
        } else {
            g->cursor = offset_at_x(g, ev->x);
            if (!(ev->modifiers & CYK_MOD_SHIFT)) g->anchor = g->cursor;
        }
        break;
    case W_LIST: {
        if (list_has_bar(g) && ev->x >= list_bar(g).x) {
            g->top = bar_press(g, list_bar(g), g->count, list_rows(g), g->top, 1, ev->y);
            list_clamp_top(g);
            break;
        }
        int i = g->top + (ev->y - g->rect.y - 2) / ROW_H;
        if (i < 0 || i >= g->count) break;
        int dbl = is_double_click(g, i);
        list_move(g, i);
        if (dbl && g->cb2) {
            w->pressed = 0;
            g->cb2(g, g->data);
        }
        break;
    }
    case W_SCROLL: {
        int before = g->value;
        ui_scrollbar_set(g, g->total, g->page, bar_press(g, g->rect, g->total, g->page, g->value, scroll_line(g), ev->y));
        if (g->value != before && g->cb1) g->cb1(g, g->data);
        break;
    }
    case W_CANVAS: canvas_event(g, ev); break;
    }
}

static void drag(ui_window_t* w, ui_widget_t* g, const cykwin_event_t* ev) {
    switch (g->type) {
    case W_FIELD:
        g->cursor = offset_at_x(g, ev->x);
        field_scroll(g);
        w->dirty = 1;
        break;
    case W_LIST:
        if (g->dragging) {
            g->top = value_at(bar_track(list_bar(g)), g->count, list_rows(g), ev->y - g->drag_offset);
            w->dirty = 1;
        }
        break;
    case W_SCROLL:
        if (g->dragging) {
            int v = value_at(bar_track(g->rect), g->total, g->page, ev->y - g->drag_offset);
            if (v != g->value) {
                g->value = v;
                if (g->cb1) g->cb1(g, g->data);
            }
            w->dirty = 1;
        }
        break;
    case W_CANVAS: canvas_event(g, ev); break;
    }
}

static void release(ui_window_t* w, ui_widget_t* g, const cykwin_event_t* ev) {
    int inside = gfx_rect_contains(g->rect, ev->x, ev->y);
    g->dragging = 0;
    g->arrow = 0;
    w->pressed = 0;
    w->dirty = 1;
    if (g->type == W_BUTTON && inside && g->cb1) g->cb1(g, g->data);
    else if (g->type == W_CHECK && inside) {
        g->checked = !g->checked;
        if (g->cb1) g->cb1(g, g->data);
    } else if (g->type == W_CANVAS) {
        canvas_event(g, ev);
    }
}

static void wheel(ui_window_t* w, ui_widget_t* g, const cykwin_event_t* ev) {
    if (g->type == W_LIST) {
        g->top += ev->value * 3;
        list_clamp_top(g);
        w->dirty = 1;
    } else if (g->type == W_SCROLL) {
        int before = g->value;
        ui_scrollbar_set(g, g->total, g->page, g->value + ev->value * scroll_line(g));
        if (g->value != before && g->cb1) g->cb1(g, g->data);
    } else if (g->type == W_CANVAS) {
        canvas_event(g, ev);
    }
}

static void focus_next(ui_window_t* w, int dir) {
    int start = -1;
    for (int i = 0; i < w->count; i++)
        if (w->widgets[i] == w->focus) start = i;
    for (int step = 1; step <= w->count; step++) {
        int i = ((start < 0 && dir < 0 ? 0 : start) + dir * step + w->count * 2) % w->count;
        if (focusable(w->widgets[i])) {
            w->focus = w->widgets[i];
            if (w->focus->type == W_FIELD) ui_text_field_select_all(w->focus);
            w->dirty = 1;
            return;
        }
    }
}

static int widget_key(ui_window_t* w, ui_widget_t* g, const cykwin_event_t* ev) {
    int activate = ev->key == CYK_KEY_SPACE || ev->key == CYK_KEY_ENTER || ev->key == CYK_KEY_KPENTER;
    switch (g->type) {
    case W_BUTTON:
        if (!activate) return 0;
        if (g->cb1) g->cb1(g, g->data);
        return 1;
    case W_CHECK:
        if (!activate) return 0;
        g->checked = !g->checked;
        w->dirty = 1;
        if (g->cb1) g->cb1(g, g->data);
        return 1;
    case W_FIELD: return field_key(g, ev);
    case W_LIST:
        switch (ev->key) {
        case CYK_KEY_UP: list_move(g, g->selected < 0 ? 0 : g->selected - 1); return 1;
        case CYK_KEY_DOWN: list_move(g, g->selected + 1); return 1;
        case CYK_KEY_PAGEUP: list_move(g, g->selected - list_rows(g)); return 1;
        case CYK_KEY_PAGEDOWN: list_move(g, g->selected + list_rows(g)); return 1;
        case CYK_KEY_HOME: list_move(g, 0); return 1;
        case CYK_KEY_END: list_move(g, g->count - 1); return 1;
        case CYK_KEY_ENTER:
        case CYK_KEY_KPENTER:
            if (g->selected >= 0 && g->cb2) g->cb2(g, g->data);
            return 1;
        }
        return 0;
    case W_CANVAS: {
        if (!g->event) return 0;
        int r = g->event(g, ev, g->data);
        if (r) w->dirty = 1;
        return r;
    }
    }
    return 0;
}

static void window_close(ui_window_t* w) {
    if (w->on_close) {
        w->on_close(w, w->close_data);
        return;
    }
    ui_window_destroy(w);
}

static void dispatch(ui_window_t* w, const cykwin_event_t* ev) {
    switch (ev->type) {
    case CYKWIN_EVENT_CONFIGURE:
        if (ev->width != w->width || ev->height != w->height) {
            cykwin_window_resize(w->cw, ev->width, ev->height);
            w->width = ev->width;
            w->height = ev->height;
            if (w->layout) w->layout(w, w->width, w->height, w->layout_data);
        }
        w->dirty = 1;
        break;
    case CYKWIN_EVENT_CLOSE: window_close(w); break;
    case CYKWIN_EVENT_MENU:
        if (w->on_menu) w->on_menu(w, ev->value, w->menu_data);
        w->dirty = 1;
        break;
    case CYKWIN_EVENT_FOCUS:
        w->focused = ev->focused;
        w->dirty = 1;
        break;
    case CYKWIN_EVENT_POINTER_LEAVE:
        if (w->hover) w->dirty = 1;
        w->hover = 0;
        break;
    case CYKWIN_EVENT_POINTER_ENTER:
    case CYKWIN_EVENT_POINTER_MOTION: {
        ui_widget_t* g = widget_at(w, ev->x, ev->y);
        if (g != w->hover) {
            w->hover = g;
            w->dirty = 1;
        }
        if (w->pressed) drag(w, w->pressed, ev);
        else if (g && g->type == W_CANVAS) canvas_event(g, ev);
        break;
    }
    case CYKWIN_EVENT_BUTTON:
        if (ev->value) {
            ui_widget_t* g = widget_at(w, ev->x, ev->y);
            if (g && !w->pressed) press(w, g, ev);
        } else if (w->pressed) {
            release(w, w->pressed, ev);
        }
        break;
    case CYKWIN_EVENT_WHEEL: {
        ui_widget_t* g = widget_at(w, ev->x, ev->y);
        if (g) wheel(w, g, ev);
        break;
    }
    case CYKWIN_EVENT_KEY:
        if (!ev->value) {
            if (w->focus && w->focus->type == W_CANVAS && w->focus->event) widget_key(w, w->focus, ev);
            break;
        }
        if (ev->key == CYK_KEY_TAB && !(ev->modifiers & CYK_MOD_CTRL)) {
            focus_next(w, (ev->modifiers & CYK_MOD_SHIFT) ? -1 : 1);
            break;
        }
        if (w->focus && w->focus->visible && widget_key(w, w->focus, ev)) break;
        if (w->on_key) w->on_key(w, ev, w->key_data);
        break;
    }
}

/* ---- Running ---------------------------------------------------------------------- */

void ui_quit(void) { quitting = 1; }

void ui_set_timer(int ms, void (*fn)(void*), void* data) {
    timer_ms = ms > 0 ? ms : 0;
    timer_fn = fn;
    timer_data = data;
    timer_due = now_ms() + (unsigned int)timer_ms;
}

int ui_spawn(char* const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execvp(argv[0], argv);
        _exit(127);
    }
    return pid;
}

int ui_run(cykwin_conn_t* c) {
    quitting = 0;
    while (!quitting && windows) {
        for (ui_window_t* w = windows; w; w = w->next)
            if (w->dirty && w->conn == c) draw_window(w);
        int timeout = -1;
        if (timer_ms && timer_fn) {
            int left = (int)(timer_due - now_ms());
            timeout = left > 0 ? left : 0;
        }
        cykwin_event_t ev;
        int r = cykwin_next_event(c, &ev, timeout);
        if (r < 0) return -1;
        int status;
        while (waitpid(-1, &status, WNOHANG) > 0) {}
        if (timer_ms && timer_fn && (int)(timer_due - now_ms()) <= 0) {
            timer_due = now_ms() + (unsigned int)timer_ms;
            timer_fn(timer_data);
        }
        if (r == 0) continue;
        ui_window_t* w = ev.window ? find_window(ev.window) : 0;
        if (w) dispatch(w, &ev);
    }
    return 0;
}
