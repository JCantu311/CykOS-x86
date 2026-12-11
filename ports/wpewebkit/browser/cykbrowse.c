/* cykbrowse: a small web browser for CykOS on WPE WebKit.
 *
 *   cykbrowse [URL...]
 *
 * Opens one cykws window through the CykOS WPE platform with a tab for each
 * URL (default about:blank). Above the pages, drawn here into the
 * platform's chrome strip (wpe_toplevel_cykos_set_chrome), are the tab strip
 * (a tab per page with its close box, and "+" for a new tab) and the
 * toolbar: back, forward, reload (stop while loading), the address field,
 * the bookmark star and a load progress line. Every tab's web view is in
 * the one window (toplevel); the tabs not shown are hidden views.
 *
 * Keys: Ctrl+L or F6 edit the address; Enter goes there, Escape gives up;
 * in the field Ctrl+A selects all and Ctrl+C, Ctrl+X and Ctrl+V use the
 * desktop clipboard. Alt+Left and Alt+Right go back and forward; F5 or
 * Ctrl+R reloads; Ctrl+S saves the page. An address without a scheme gets
 * https://, or file:// when it starts with "/".
 *
 * Tabs: Ctrl+T opens one, Ctrl+W closes the shown one (the last closes the
 * window), Ctrl+Tab and Ctrl+Shift+Tab (or Ctrl+Page Down and Up) go to the
 * next and previous, Ctrl+1 to Ctrl+8 to that tab and Ctrl+9 to the last.
 * A link opened in a new window (target="_blank", window.open) becomes a
 * tab; a middle click or Ctrl+click on a link opens it in a tab behind.
 * A middle click on a tab closes it.
 *
 * Find: Ctrl+F turns the address field into a find field, which searches
 * as it is typed; Enter or F3 goes to the next match, Shift+Enter or
 * Shift+F3 to the previous one, Escape ends the search.
 *
 * Zoom: Ctrl+= (or Ctrl++) and Ctrl+- zoom the page in and out, Ctrl+0
 * back to 100%; each tab has its own zoom, shown in the address field.
 *
 * Bookmarks and history: Ctrl+D or the star bookmarks the page (or removes
 * the bookmark). Ctrl+B shows the bookmarks and Ctrl+H the history, as the
 * pages cykbrowse:bookmarks and cykbrowse:history. They are kept in
 * ~/.config/cykbrowse/ (bookmarks: "URI<tab>TITLE" lines; history:
 * "TIME<tab>URI<tab>TITLE" lines, one for each page loaded).
 *
 * Downloads: what WebKit cannot show (or a server sends as an attachment)
 * is saved in ~/Downloads, under the name the server suggests (with " (2)"
 * and so on when the name is taken). The toolbar shows the progress.
 *
 * Progress goes to standard output, one line each, so tests can follow it:
 *   cykbrowse: loading URL / loaded URL / failed URL: message
 *   cykbrowse: title TITLE
 *   cykbrowse: go URL          (the address field sent the page there)
 *   cykbrowse: certificate SUBJECT (an https page loaded; ", errors N" when it failed checks)
 *   cykbrowse: download URL / downloaded PATH (BYTES bytes) / download failed URL: message
 *   cykbrowse: tab N of M URL  (tab N is shown now)
 *   cykbrowse: found N TEXT / not found TEXT
 *   cykbrowse: zoom N%
 *   cykbrowse: bookmarked URL / unbookmarked URL
 *   cykbrowse: web process ended: REASON
 * Lines about loading are for every tab; title, found and zoom only for the
 * tab shown. Closing the window ends the program. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wpe/webkit.h>
#include <wpe/cykos/wpe-cykos.h>
#include <cykgfx.h>
#include <cykwin.h>

CYKWIN_APP("WebKit Browser", "Internet", ""); /* for the Home menu (cykwin.h) */

#define TAB_HEIGHT 26
#define TOOLBAR_HEIGHT 36
#define CHROME_HEIGHT (TAB_HEIGHT + TOOLBAR_HEIGHT)
#define TAB_MAX_WIDTH 200
#define TAB_MIN_WIDTH 48
#define CLOSE_SIZE 14
#define BUTTON_SIZE 28
#define BUTTON_GAP 4
#define PADDING 4

/* The CykDE theme (see desktop/README.md, "Design"). */
#define COLOR_BAR      GFX_THEME_TITLE
#define COLOR_ICON     GFX_THEME_INK
#define COLOR_FIELD    GFX_THEME_SURFACE
#define COLOR_TEXT     GFX_THEME_INK
#define COLOR_DIM      GFX_THEME_TEXT_DIM
#define COLOR_SELECT   GFX_THEME_ACCENT
#define COLOR_PROGRESS GFX_THEME_ACCENT
#define BUTTON_RADIUS  5

enum { BUTTON_BACK, BUTTON_FORWARD, BUTTON_RELOAD, BUTTON_COUNT };
/* What is under the pointer in the chrome. */
enum { HOVER_NONE, HOVER_BUTTON, HOVER_STAR, HOVER_TAB, HOVER_CLOSE, HOVER_NEW_TAB };

typedef struct browser browser_t;

typedef struct {
    browser_t* b;
    WebKitWebView* view;
    guint matches;           /* of the last search in this tab */
    gboolean history_pending; /* loaded, but kept in the history once it has a title */
} tab_t;

typedef struct {
    char* uri;
    char* title;
} bookmark_t;

struct browser {
    GPtrArray* tabs;         /* tab_t, in strip order */
    guint current;           /* the shown tab */
    WebKitWebView* view;     /* its web view */
    WPEDisplay* display;
    WPEToplevelCykOS* toplevel;
    GMainLoop* loop;
    const gfx_font_t* font;
    /* The address field: its text, the caret (a byte offset), whether it
     * has the keyboard and whether its text is all selected (typing then
     * replaces it). While finding, the field holds the search text. */
    GString* text;
    size_t caret;
    gboolean editing;
    gboolean selected;
    gboolean finding;
    gboolean find_failed;
    int hover;               /* HOVER_... */
    int hover_index;         /* the button or tab under the pointer */
    int width;               /* of the strip, from the last draw */
    GPtrArray* downloads;    /* WebKitDownload, running ones */
    char* config_dir;        /* ~/.config/cykbrowse */
    GPtrArray* bookmarks;    /* bookmark_t */
};

#define DOWNLOAD_WIDTH 220   /* the download status at the toolbar's right end */

static const double zoom_levels[] = { 0.3, 0.5, 0.67, 0.8, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0 };

static tab_t* tab_at(const browser_t* b, guint index) { return g_ptr_array_index(b->tabs, index); }
static tab_t* current_tab(const browser_t* b) { return tab_at(b, b->current); }

static gboolean tab_index(const browser_t* b, const tab_t* t, guint* index) {
    return g_ptr_array_find(b->tabs, t, index);
}

static void say(const char* format, ...) G_GNUC_PRINTF(1, 2);
static void say(const char* format, ...) {
    va_list args;
    va_start(args, format);
    fputs("cykbrowse: ", stdout);
    vprintf(format, args);
    putchar('\n');
    fflush(stdout);
    va_end(args);
}

/* ---- Layout (toolbar rectangles are relative to the toolbar row) ------ */

static gfx_rect_t button_rect(int index) {
    return gfx_rect(PADDING + index * (BUTTON_SIZE + BUTTON_GAP), (TOOLBAR_HEIGHT - BUTTON_SIZE) / 2,
                    BUTTON_SIZE, BUTTON_SIZE);
}

static gboolean downloading(const browser_t* b) { return b->downloads && b->downloads->len > 0; }

static gfx_rect_t field_rect(const browser_t* b, int width) {
    int x = PADDING + BUTTON_COUNT * (BUTTON_SIZE + BUTTON_GAP) + BUTTON_GAP;
    int right = BUTTON_SIZE + BUTTON_GAP + (downloading(b) ? DOWNLOAD_WIDTH + PADDING : 0);
    return gfx_rect(x, (TOOLBAR_HEIGHT - BUTTON_SIZE) / 2, MAX(width - x - PADDING - right, 40), BUTTON_SIZE);
}

static gfx_rect_t star_rect(const browser_t* b, int width) {
    gfx_rect_t f = field_rect(b, width);
    return gfx_rect(f.x + f.w + BUTTON_GAP, f.y, BUTTON_SIZE, BUTTON_SIZE);
}

/* Tabs share the strip's width, up to TAB_MAX_WIDTH each; "+" follows. */
static int tab_width(const browser_t* b, int width) {
    int room = width - 2 * PADDING - TAB_HEIGHT;
    int w = b->tabs->len ? room / (int)b->tabs->len : TAB_MAX_WIDTH;
    return CLAMP(w, TAB_MIN_WIDTH, TAB_MAX_WIDTH);
}

static gfx_rect_t tab_rect(const browser_t* b, int width, guint index) {
    int w = tab_width(b, width);
    return gfx_rect(PADDING + (int)index * w, 3, w, TAB_HEIGHT - 3);
}

static gfx_rect_t close_rect(gfx_rect_t tab) {
    return gfx_rect(tab.x + tab.w - CLOSE_SIZE - 5, tab.y + (tab.h - CLOSE_SIZE) / 2, CLOSE_SIZE, CLOSE_SIZE);
}

static gfx_rect_t new_tab_rect(const browser_t* b, int width) {
    gfx_rect_t after = tab_rect(b, width, b->tabs->len);
    return gfx_rect(after.x + 2, after.y + 1, TAB_HEIGHT - 6, TAB_HEIGHT - 6);
}

static gboolean button_enabled(browser_t* b, int index) {
    if (index == BUTTON_BACK) return webkit_web_view_can_go_back(b->view);
    if (index == BUTTON_FORWARD) return webkit_web_view_can_go_forward(b->view);
    return TRUE;
}

static void show_uri(browser_t* b) {
    const char* uri = webkit_web_view_get_uri(b->view);
    g_string_assign(b->text, uri ? uri : "");
    b->caret = b->text->len;
}

static void redraw(browser_t* b) {
    if (b->toplevel) wpe_toplevel_cykos_redraw_chrome(b->toplevel);
}

/* ---- Bookmarks and history -------------------------------------------- */

static char* config_path(browser_t* b, const char* name) {
    if (g_mkdir_with_parents(b->config_dir, 0755) < 0) return NULL;
    return g_build_filename(b->config_dir, name, NULL);
}

/* Tabs and line breaks would break the files' lines. */
static char* one_line(const char* text) {
    char* s = g_strdup(text ? text : "");
    for (char* p = s; *p; p++)
        if (*p == '\t' || *p == '\n' || *p == '\r') *p = ' ';
    return s;
}

static void bookmark_free(gpointer data) {
    bookmark_t* m = data;
    g_free(m->uri);
    g_free(m->title);
    g_free(m);
}

static void load_bookmarks(browser_t* b) {
    char* path = g_build_filename(b->config_dir, "bookmarks", NULL);
    char* contents = NULL;
    if (g_file_get_contents(path, &contents, NULL, NULL)) {
        char** lines = g_strsplit(contents, "\n", -1);
        for (char** l = lines; *l; l++) {
            if (!**l) continue;
            char* tab = strchr(*l, '\t');
            bookmark_t* m = g_new0(bookmark_t, 1);
            m->uri = tab ? g_strndup(*l, (gsize)(tab - *l)) : g_strdup(*l);
            m->title = g_strdup(tab ? tab + 1 : "");
            g_ptr_array_add(b->bookmarks, m);
        }
        g_strfreev(lines);
        g_free(contents);
    }
    g_free(path);
}

static void save_bookmarks(browser_t* b) {
    char* path = config_path(b, "bookmarks");
    if (!path) {
        say("cannot make %s: %s", b->config_dir, g_strerror(errno));
        return;
    }
    GString* out = g_string_new(NULL);
    for (guint i = 0; i < b->bookmarks->len; i++) {
        bookmark_t* m = g_ptr_array_index(b->bookmarks, i);
        g_string_append_printf(out, "%s\t%s\n", m->uri, m->title);
    }
    GError* error = NULL;
    if (!g_file_set_contents(path, out->str, (gssize)out->len, &error)) {
        say("cannot save %s: %s", path, error->message);
        g_error_free(error);
    }
    g_string_free(out, TRUE);
    g_free(path);
}

static int find_bookmark(const browser_t* b, const char* uri) {
    if (!uri) return -1;
    for (guint i = 0; i < b->bookmarks->len; i++)
        if (!strcmp(((bookmark_t*)g_ptr_array_index(b->bookmarks, i))->uri, uri)) return (int)i;
    return -1;
}

/* Pages of cykbrowse itself are not bookmarked or kept in the history. */
static gboolean ordinary_page(const char* uri) {
    return uri && *uri && !g_str_has_prefix(uri, "about:") && !g_str_has_prefix(uri, "cykbrowse:");
}

static void toggle_bookmark(browser_t* b) {
    const char* uri = webkit_web_view_get_uri(b->view);
    if (!ordinary_page(uri)) return;
    int at = find_bookmark(b, uri);
    if (at >= 0) {
        g_ptr_array_remove_index(b->bookmarks, (guint)at);
        say("unbookmarked %s", uri);
    } else {
        bookmark_t* m = g_new0(bookmark_t, 1);
        m->uri = one_line(uri);
        m->title = one_line(webkit_web_view_get_title(b->view));
        g_ptr_array_add(b->bookmarks, m);
        say("bookmarked %s", uri);
    }
    save_bookmarks(b);
    redraw(b);
}

static void add_history(browser_t* b, WebKitWebView* view) {
    const char* uri = webkit_web_view_get_uri(view);
    if (!ordinary_page(uri)) return;
    char* path = config_path(b, "history");
    FILE* f = path ? fopen(path, "a") : NULL;
    if (f) {
        char* u = one_line(uri);
        char* t = one_line(webkit_web_view_get_title(view));
        fprintf(f, "%lld\t%s\t%s\n", (long long)time(NULL), u, t);
        fclose(f);
        g_free(u);
        g_free(t);
    }
    g_free(path);
}

static void page_start(GString* html, const char* title) {
    char* t = g_markup_escape_text(title, -1);
    g_string_append_printf(html,
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>%s</title><style>"
        "body{font-family:sans-serif;margin:24px;background:#f4f4f4}"
        "h1{font-size:22px;color:#000080}ul{list-style:none;padding:0}"
        "li{background:#fff;margin:4px 0;padding:6px 10px;border:1px solid #ccc}"
        "a{color:#000080;text-decoration:none}a:hover{text-decoration:underline}"
        ".u,.t{color:#666;font-size:12px}.t{float:right}"
        "</style></head><body><h1>%s</h1>", t, t);
    g_free(t);
}

static void page_entry(GString* html, const char* uri, const char* title, const char* when) {
    char* u = g_markup_escape_text(uri, -1);
    char* t = g_markup_escape_text(title && *title ? title : uri, -1);
    g_string_append(html, "<li>");
    if (when) g_string_append_printf(html, "<span class=\"t\">%s</span>", when);
    g_string_append_printf(html, "<a href=\"%s\">%s</a><br><span class=\"u\">%s</span></li>", u, t, u);
    g_free(u);
    g_free(t);
}

static char* bookmarks_page(browser_t* b) {
    GString* html = g_string_new(NULL);
    page_start(html, "Bookmarks");
    if (!b->bookmarks->len) g_string_append(html, "<p>No bookmarks yet: Ctrl+D or the star adds the page shown.</p>");
    g_string_append(html, "<ul>");
    for (guint i = 0; i < b->bookmarks->len; i++) {
        bookmark_t* m = g_ptr_array_index(b->bookmarks, i);
        page_entry(html, m->uri, m->title, NULL);
    }
    g_string_append(html, "</ul></body></html>");
    return g_string_free(html, FALSE);
}

/* The history, the latest first, each page once (at its latest visit). */
static char* history_page(browser_t* b) {
    GString* html = g_string_new(NULL);
    page_start(html, "History");
    char* path = g_build_filename(b->config_dir, "history", NULL);
    char* contents = NULL;
    char** lines = NULL;
    if (g_file_get_contents(path, &contents, NULL, NULL)) lines = g_strsplit(contents, "\n", -1);
    guint count = lines ? g_strv_length(lines) : 0;
    GHashTable* seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_string_append(html, "<ul>");
    for (guint i = count; i-- > 0;) {
        char** fields = g_strsplit(lines[i], "\t", 3);
        if (g_strv_length(fields) >= 2 && !g_hash_table_contains(seen, fields[1])) {
            g_hash_table_add(seen, g_strdup(fields[1]));
            time_t when = (time_t)g_ascii_strtoll(fields[0], NULL, 10);
            struct tm tm;
            char stamp[32] = "";
            if (localtime_r(&when, &tm)) strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", &tm);
            page_entry(html, fields[1], fields[2], stamp);
        }
        g_strfreev(fields);
    }
    g_string_append(html, "</ul>");
    if (!g_hash_table_size(seen)) g_string_append(html, "<p>No pages visited yet.</p>");
    g_string_append(html, "</body></html>");
    g_hash_table_destroy(seen);
    g_strfreev(lines);
    g_free(contents);
    g_free(path);
    return g_string_free(html, FALSE);
}

static void cykbrowse_scheme(WebKitURISchemeRequest* request, gpointer data) {
    browser_t* b = data;
    const char* uri = webkit_uri_scheme_request_get_uri(request);
    const char* page = uri + strlen("cykbrowse:");
    while (*page == '/') page++;
    char* html = NULL;
    if (g_str_has_prefix(page, "bookmarks")) html = bookmarks_page(b);
    else if (g_str_has_prefix(page, "history")) html = history_page(b);
    if (!html) {
        GError* error = g_error_new(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No such page: %s", uri);
        webkit_uri_scheme_request_finish_error(request, error);
        g_error_free(error);
        return;
    }
    gsize length = strlen(html);
    GInputStream* stream = g_memory_input_stream_new_from_data(html, (gssize)length, g_free);
    webkit_uri_scheme_request_finish(request, stream, (gint64)length, "text/html");
    g_object_unref(stream);
}

/* ---- Drawing ---------------------------------------------------------- */

static void draw_icon(gfx_surface_t* s, int index, gfx_rect_t r, gfx_color_t c, gboolean loading) {
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (index == BUTTON_BACK || index == BUTTON_FORWARD) {
        int d = index == BUTTON_BACK ? -1 : 1;     /* the way the chevron points */
        for (int t = 0; t < 2; t++) {
            gfx_draw_line(s, cx - d * 3 + t, cy - 6, cx + d * 3 + t, cy, c);
            gfx_draw_line(s, cx + d * 3 + t, cy, cx - d * 3 + t, cy + 6, c);
        }
    } else if (loading) {                           /* stop: a cross */
        for (int t = 0; t < 2; t++) {
            gfx_draw_line(s, cx - 5 + t, cy - 5, cx + 5 + t, cy + 5, c);
            gfx_draw_line(s, cx + 5 + t, cy - 5, cx - 5 + t, cy + 5, c);
        }
    } else {                                        /* reload */
        gfx_draw_icon(s, gfx_rect(cx - 7, cy - 7, 15, 15), GFX_ICON_RESTART, c);
    }
}

/* A five-pointed star of radius 8 around (cx, cy), filled or outlined. */
static void draw_star(gfx_surface_t* s, int cx, int cy, gboolean filled, gfx_color_t c) {
    static const int px[10] = { 0, 2, 8, 3, 5, 0, -5, -3, -8, -2 };
    static const int py[10] = { -8, -3, -3, 1, 8, 4, 8, 1, -3, -3 };
    if (filled) {
        /* Scanlines, even-odd over the outline's edges. */
        for (int y = -8; y <= 8; y++) {
            int xs[10], n = 0;
            for (int i = 0; i < 10; i++) {
                int x0 = px[i], y0 = py[i], x1 = px[(i + 1) % 10], y1 = py[(i + 1) % 10];
                if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) xs[n++] = x0 + (y - y0) * (x1 - x0) / (y1 - y0);
            }
            for (int i = 1; i < n; i++)
                for (int j = i; j > 0 && xs[j - 1] > xs[j]; j--) {
                    int t = xs[j];
                    xs[j] = xs[j - 1];
                    xs[j - 1] = t;
                }
            for (int i = 0; i + 1 < n; i += 2) gfx_fill_rect(s, gfx_rect(cx + xs[i], cy + y, xs[i + 1] - xs[i] + 1, 1), c);
        }
    }
    for (int i = 0; i < 10; i++)
        gfx_draw_line(s, cx + px[i], cy + py[i], cx + px[(i + 1) % 10], cy + py[(i + 1) % 10], c);
}

static void draw_close(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c) {
    gfx_draw_icon(s, gfx_rect(r.x + (r.w - 8) / 2, r.y + (r.h - 8) / 2, 8, 8), GFX_ICON_CLOSE, c);
}

/* Text in the dimmed colour. */
static void draw_dim_text(browser_t* b, gfx_surface_t* s, int x, int y, const char* text, gfx_color_t bg) {
    (void)bg;
    gfx_draw_text(s, b->font, x, y, text, COLOR_DIM);
}

/* The tab strip: tabs with rounded tops along a line, as in the desktop's
 * bar; the shown tab is open to the toolbar below it and has a bold title. */
static void draw_tabs(browser_t* b, gfx_surface_t* s) {
    gfx_fill_rect(s, gfx_rect(0, 0, s->width, TAB_HEIGHT), GFX_THEME_BAR);
    gfx_fill_rect(s, gfx_rect(0, TAB_HEIGHT - 1, s->width, 1), GFX_THEME_BORDER);
    int fh = gfx_font_height(b->font);
    for (guint i = 0; i < b->tabs->len; i++) {
        gfx_rect_t r = tab_rect(b, s->width, i);
        gboolean shown = i == b->current;
        if (!shown) r = gfx_rect(r.x, r.y + 2, r.w, r.h - 2);
        gfx_set_clip(s, gfx_rect(r.x, r.y, r.w, TAB_HEIGHT - r.y - (shown ? 0 : 1)));
        if (shown) {
            gfx_fill_rounded_rect(s, gfx_rect(r.x, r.y, r.w - 2, r.h + 8), BUTTON_RADIUS + 1, GFX_THEME_BORDER);
            gfx_fill_rounded_rect(s, gfx_rect(r.x + 1, r.y + 1, r.w - 4, r.h + 8), BUTTON_RADIUS, COLOR_BAR);
        } else {
            gfx_fill_rounded_rect(s, gfx_rect(r.x, r.y, r.w - 2, r.h + 8), BUTTON_RADIUS + 1, GFX_THEME_TAB);
        }
        gfx_reset_clip(s);

        WebKitWebView* view = tab_at(b, i)->view;
        const char* title = webkit_web_view_get_title(view);
        if (!title || !*title) title = webkit_web_view_get_uri(view);
        if (!title || !*title || !strcmp(title, "about:blank")) title = "New tab";
        gfx_rect_t c = close_rect(r);
        gfx_set_clip(s, gfx_rect(r.x + 6, r.y, MAX(c.x - r.x - 8, 0), r.h));
        gfx_draw_text_ex(s, b->font, r.x + 8, r.y + (r.h - fh) / 2, title, -1, COLOR_TEXT, shown ? GFX_TEXT_BOLD : 0);
        gfx_reset_clip(s);
        if (webkit_web_view_is_loading(view))   /* a loading tab: a line under its title */
            gfx_fill_rect(s, gfx_rect(r.x + 6, r.y + r.h - 4,
                                      (int)((c.x - r.x - 8) * webkit_web_view_get_estimated_load_progress(view)), 2),
                          COLOR_PROGRESS);
        gboolean hot = b->hover == HOVER_CLOSE && b->hover_index == (int)i;
        if (hot) gfx_fill_rounded_rect(s, c, c.h / 2, GFX_THEME_CLOSE);
        draw_close(s, c, hot ? GFX_WHITE : COLOR_DIM);
    }
    gfx_rect_t n = new_tab_rect(b, s->width);
    if (n.x + n.w <= s->width) {
        /* A plus, on a round shape under the pointer. */
        int cx = n.x + n.w / 2, cy = n.y + n.h / 2;
        if (b->hover == HOVER_NEW_TAB) gfx_fill_rounded_rect(s, gfx_rect(cx - 9, cy - 9, 19, 19), 9, GFX_THEME_HOVER);
        gfx_fill_rect(s, gfx_rect(cx - 5, cy - 1, 11, 2), COLOR_ICON);
        gfx_fill_rect(s, gfx_rect(cx - 1, cy - 5, 2, 11), COLOR_ICON);
    }
}

static void draw_field(browser_t* b, gfx_surface_t* s, gfx_rect_t f) {
    gboolean failed = b->finding && b->find_failed && b->text->len;
    /* A rounded field, ringed in the accent colour while typing and in red
     * when nothing matches. */
    int ring = failed || b->editing ? 2 : 1;
    gfx_fill_rounded_rect(s, f, f.h / 2, failed ? GFX_THEME_CLOSE : b->editing ? GFX_THEME_ACCENT : GFX_THEME_BORDER);
    gfx_fill_rounded_rect(s, gfx_rect(f.x + ring, f.y + ring, f.w - 2 * ring, f.h - 2 * ring), f.h / 2 - ring,
                          COLOR_FIELD);
    int fh = gfx_font_height(b->font);
    int tx = f.x + 12, ty = f.y + (f.h - fh) / 2;

    /* At the right end: the matches while finding, else the zoom when not 100%. */
    char note[48] = "";
    if (b->finding && b->text->len) {
        guint n = current_tab(b)->matches;
        if (b->find_failed) g_strlcpy(note, "no matches", sizeof(note));
        else if (n == 1) g_strlcpy(note, "1 match", sizeof(note));
        else g_snprintf(note, sizeof(note), "%u matches", n);
    } else if (!b->finding) {
        double level = webkit_web_view_get_zoom_level(b->view);
        if (level < 0.995 || level > 1.005) g_snprintf(note, sizeof(note), "%d%%", (int)(level * 100 + 0.5));
    }
    int note_width = *note ? gfx_text_width(b->font, note) + 12 : 0;
    if (*note) {
        if (failed) gfx_draw_text(s, b->font, f.x + f.w - note_width - 4, ty, note, GFX_THEME_CLOSE);
        else draw_dim_text(b, s, f.x + f.w - note_width - 4, ty, note, COLOR_FIELD);
    }

    if (b->finding) {
        static const char label[] = "Find:";
        draw_dim_text(b, s, tx, ty, label, COLOR_FIELD);
        tx += gfx_text_width(b->font, label) + 6;
    }
    int room = f.x + f.w - note_width - 12 - tx;
    gfx_set_clip(s, gfx_rect(tx - 4, f.y + 2, MAX(room + 4, 0), f.h - 4));
    /* Keep the caret in sight: scroll the text left when it is past the end. */
    char* before = g_strndup(b->text->str, b->caret);
    int caret_x = gfx_text_width(b->font, before);
    g_free(before);
    int scroll = b->editing && caret_x > room ? caret_x - room : 0;
    gboolean all_selected = b->editing && b->selected && b->text->len;
    if (all_selected)
        gfx_fill_rect(s, gfx_rect(tx - scroll, ty, gfx_text_width(b->font, b->text->str), fh), COLOR_SELECT);
    gfx_draw_text(s, b->font, tx - scroll, ty, b->text->str, all_selected ? GFX_WHITE : COLOR_TEXT);
    if (b->editing && !b->selected)
        gfx_fill_rect(s, gfx_rect(tx - scroll + caret_x, ty, 2, fh), GFX_THEME_ACCENT);
    gfx_reset_clip(s);
}

static void draw_toolbar(gfx_surface_t* strip, gpointer data) {
    browser_t* b = data;
    b->width = strip->width;
    if (!b->view) return;
    draw_tabs(b, strip);

    gfx_surface_t bar = gfx_surface_view(strip, gfx_rect(0, TAB_HEIGHT, strip->width, strip->height - TAB_HEIGHT));
    gfx_surface_t* s = &bar;
    gboolean loading = webkit_web_view_is_loading(b->view);
    gfx_fill_rect(s, gfx_rect(0, 0, s->width, s->height), COLOR_BAR);
    gfx_fill_rect(s, gfx_rect(0, s->height - 1, s->width, 1), GFX_THEME_BORDER);

    /* Flat buttons, lit under the pointer; disabled ones gray. */
    for (int i = 0; i < BUTTON_COUNT; i++) {
        gfx_rect_t r = button_rect(i);
        gboolean enabled = button_enabled(b, i);
        gboolean hot = enabled && b->hover == HOVER_BUTTON && b->hover_index == i;
        if (hot) gfx_fill_rounded_rect(s, r, r.h / 2, GFX_THEME_HOVER);
        draw_icon(s, i, r, enabled ? COLOR_ICON : GFX_THEME_BORDER_STRONG, loading);
    }

    gfx_rect_t f = field_rect(b, s->width);
    draw_field(b, s, f);

    gfx_rect_t star = star_rect(b, s->width);
    const char* uri = webkit_web_view_get_uri(b->view);
    if (ordinary_page(uri)) {
        if (b->hover == HOVER_STAR) gfx_fill_rounded_rect(s, star, star.h / 2, GFX_THEME_HOVER);
        gboolean marked = find_bookmark(b, uri) >= 0;
        draw_star(s, star.x + star.w / 2, star.y + star.h / 2, marked, marked ? GFX_RGB(222, 168, 0) : COLOR_ICON);
    }

    /* Downloads: the first one's name and how far it is, and how many more. */
    if (downloading(b)) {
        int fh = gfx_font_height(b->font);
        WebKitDownload* d = g_ptr_array_index(b->downloads, 0);
        gfx_rect_t r = gfx_rect(star.x + star.w + PADDING, f.y, DOWNLOAD_WIDTH, f.h);
        gfx_fill_rounded_rect(s, r, 6, GFX_THEME_BORDER);
        gfx_fill_rounded_rect(s, gfx_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 2), 5, COLOR_FIELD);
        double done = webkit_download_get_estimated_progress(d);
        gfx_fill_rect(s, gfx_rect(r.x + 2, r.y + r.h - 5, (int)((r.w - 4) * done), 3), COLOR_PROGRESS);
        const char* path = webkit_download_get_destination(d);
        char* name = path ? g_path_get_basename(path) : g_strdup("download");
        char* label = b->downloads->len > 1 ? g_strdup_printf("%d%% %s (+%u)", (int)(done * 100), name, b->downloads->len - 1)
                                            : g_strdup_printf("%d%% %s", (int)(done * 100), name);
        gfx_set_clip(s, gfx_rect(r.x + 2, r.y + 2, r.w - 4, r.h - 4));
        gfx_draw_text(s, b->font, r.x + 6, r.y + (r.h - 5 - fh) / 2 + 1, label, COLOR_TEXT);
        gfx_reset_clip(s);
        g_free(label);
        g_free(name);
    }

    /* Load progress along the bottom edge, in the accent colour. */
    double progress = webkit_web_view_get_estimated_load_progress(b->view);
    if (loading && progress > 0.0 && progress < 1.0)
        gfx_fill_rect(s, gfx_rect(0, s->height - 3, (int)(s->width * progress), 3), COLOR_PROGRESS);
}

/* ---- Actions ---------------------------------------------------------- */

/* Turns what was typed into a URI: a scheme is kept, "/path" is a file,
 * anything else is taken as a web address. */
static char* address_to_uri(const char* text) {
    while (*text == ' ') text++;
    if (!*text) return NULL;
    if (strstr(text, "://") || g_str_has_prefix(text, "about:") || g_str_has_prefix(text, "data:") ||
        g_str_has_prefix(text, "javascript:") || g_str_has_prefix(text, "cykbrowse:"))
        return g_strdup(text);
    if (*text == '/') return g_strconcat("file://", text, NULL);
    return g_strconcat("https://", text, NULL);
}

static void go(browser_t* b, const char* uri) {
    say("go %s", uri);
    webkit_web_view_load_uri(b->view, uri);
}

static void press_button(browser_t* b, int index) {
    if (!button_enabled(b, index)) return;
    if (index == BUTTON_BACK) webkit_web_view_go_back(b->view);
    else if (index == BUTTON_FORWARD) webkit_web_view_go_forward(b->view);
    else if (webkit_web_view_is_loading(b->view)) webkit_web_view_stop_loading(b->view);
    else webkit_web_view_reload(b->view);
}

static void end_finding(browser_t* b) {
    if (!b->finding) return;
    webkit_find_controller_search_finish(webkit_web_view_get_find_controller(b->view));
    b->finding = FALSE;
    b->find_failed = FALSE;
}

static void start_editing(browser_t* b) {
    if (b->finding) {
        end_finding(b);
        show_uri(b);
    }
    b->editing = TRUE;
    b->selected = TRUE;
    b->caret = b->text->len;
    redraw(b);
}

static void stop_editing(browser_t* b, gboolean restore) {
    if (!b->editing) return;
    if (b->finding) {
        end_finding(b);
        restore = TRUE;
    }
    b->editing = FALSE;
    b->selected = FALSE;
    if (restore) show_uri(b);
    redraw(b);
}

/* ---- Find ------------------------------------------------------------- */

static void find_text(browser_t* b) {
    WebKitFindController* finder = webkit_web_view_get_find_controller(b->view);
    b->find_failed = FALSE;
    if (!b->text->len) {
        webkit_find_controller_search_finish(finder);
        return;
    }
    webkit_find_controller_search(finder, b->text->str,
                                  WEBKIT_FIND_OPTIONS_CASE_INSENSITIVE | WEBKIT_FIND_OPTIONS_WRAP_AROUND, G_MAXUINT);
}

static void start_finding(browser_t* b) {
    if (!b->finding) {
        b->finding = TRUE;
        b->find_failed = FALSE;
        g_string_truncate(b->text, 0);
    }
    b->editing = TRUE;
    b->selected = TRUE;
    b->caret = b->text->len;
    redraw(b);
}

static void find_again(browser_t* b, gboolean backwards) {
    if (!b->finding || !b->text->len) return;
    WebKitFindController* finder = webkit_web_view_get_find_controller(b->view);
    if (backwards) webkit_find_controller_search_previous(finder);
    else webkit_find_controller_search_next(finder);
}

static void found_text(WebKitFindController* finder, guint matches, gpointer data) {
    tab_t* t = data;
    browser_t* b = t->b;
    t->matches = matches;
    if (t != current_tab(b) || !b->finding) return;
    b->find_failed = FALSE;
    const char* text = webkit_find_controller_get_search_text(finder);
    say("found %u %s", matches, text ? text : "");
    redraw(b);
}

static void failed_to_find(WebKitFindController* finder, gpointer data) {
    tab_t* t = data;
    browser_t* b = t->b;
    t->matches = 0;
    if (t != current_tab(b) || !b->finding) return;
    b->find_failed = TRUE;
    const char* text = webkit_find_controller_get_search_text(finder);
    say("not found %s", text ? text : "");
    redraw(b);
}

/* ---- Zoom ------------------------------------------------------------- */

/* The next zoom level in (step > 0) or out (step < 0), or 100% for 0. */
static void zoom(browser_t* b, int step) {
    double level = webkit_web_view_get_zoom_level(b->view);
    double next = 1.0;
    guint n = G_N_ELEMENTS(zoom_levels);
    if (step > 0) {
        next = zoom_levels[n - 1];
        for (guint i = 0; i < n; i++)
            if (zoom_levels[i] > level + 0.001) {
                next = zoom_levels[i];
                break;
            }
    } else if (step < 0) {
        next = zoom_levels[0];
        for (guint i = n; i-- > 0;)
            if (zoom_levels[i] < level - 0.001) {
                next = zoom_levels[i];
                break;
            }
    }
    webkit_web_view_set_zoom_level(b->view, next);
    say("zoom %d%%", (int)(next * 100 + 0.5));
    redraw(b);
}

/* ---- Tabs ------------------------------------------------------------- */

static tab_t* add_tab(browser_t* b, WebKitWebView* related, guint position, gboolean show);

static void update_title(browser_t* b) {
    const char* title = webkit_web_view_get_title(b->view);
    if (b->toplevel) wpe_toplevel_set_title(WPE_TOPLEVEL(b->toplevel), title && *title ? title : "cykbrowse");
}

static void select_tab(browser_t* b, guint index) {
    if (index >= b->tabs->len) return;
    if (b->view) stop_editing(b, TRUE);
    WebKitWebView* old = b->view;
    b->current = index;
    b->view = tab_at(b, index)->view;
    if (old != b->view) {
        /* Show the new view first, so that the window always has one. */
        wpe_view_set_visible(webkit_web_view_get_wpe_view(b->view), TRUE);
        if (old) wpe_view_set_visible(webkit_web_view_get_wpe_view(old), FALSE);
    }
    show_uri(b);
    update_title(b);
    const char* uri = webkit_web_view_get_uri(b->view);
    say("tab %u of %u %s", index + 1, b->tabs->len, uri ? uri : "");
    redraw(b);
}

static gboolean unref_later(gpointer data) {
    g_object_unref(data);
    return G_SOURCE_REMOVE;
}

static void close_tab(browser_t* b, guint index) {
    if (index >= b->tabs->len) return;
    if (b->tabs->len == 1) {   /* the last tab closes the window */
        g_main_loop_quit(b->loop);
        return;
    }
    tab_t* t = tab_at(b, index);
    if (index == b->current) stop_editing(b, TRUE);
    WPEView* wpe_view = webkit_web_view_get_wpe_view(t->view);
    g_signal_handlers_disconnect_by_data(t->view, t);
    g_signal_handlers_disconnect_by_data(webkit_web_view_get_find_controller(t->view), t);
    g_signal_handlers_disconnect_by_data(wpe_view, b);
    g_ptr_array_remove_index(b->tabs, index);
    if (index == b->current) {
        b->view = NULL;   /* select_tab must not hide the closed view again */
        wpe_view_set_visible(wpe_view, FALSE);
        select_tab(b, MIN(index, b->tabs->len - 1));
    } else {
        if (index < b->current) b->current--;
        redraw(b);
    }
    /* Later: the view may be closing from one of its own signals. */
    g_idle_add(unref_later, t->view);
    g_free(t);
}

static void new_tab(browser_t* b, const char* uri) {
    add_tab(b, NULL, b->tabs->len, TRUE);
    webkit_web_view_load_uri(b->view, uri ? uri : "about:blank");
    if (!uri) start_editing(b);
}

/* ---- Keyboard and pointer in the chrome ------------------------------- */

static size_t previous_char(const GString* s, size_t at) {
    if (!at) return 0;
    const char* p = g_utf8_find_prev_char(s->str, s->str + at);
    return p ? (size_t)(p - s->str) : 0;
}

static size_t next_char(const GString* s, size_t at) {
    if (at >= s->len) return s->len;
    return (size_t)(g_utf8_next_char(s->str + at) - s->str);
}

/* The address field uses the desktop clipboard through WPE's. */
static void copy_address(browser_t* b) {
    WPEClipboard* clipboard = wpe_display_get_clipboard(b->display);
    WPEClipboardContent* content = wpe_clipboard_content_new();
    wpe_clipboard_content_set_text(content, b->text->str);
    wpe_clipboard_set_content(clipboard, content);
    wpe_clipboard_content_unref(content);
}

static void paste_address(browser_t* b) {
    gsize size = 0;
    char* text = wpe_clipboard_read_text(wpe_display_get_clipboard(b->display), "text/plain", &size);
    if (!text) return;
    if (b->selected) {
        g_string_truncate(b->text, 0);
        b->caret = 0;
        b->selected = FALSE;
    }
    size_t line = strcspn(text, "\r\n");   /* one line only */
    if (line && g_utf8_validate(text, (gssize)line, NULL)) {
        g_string_insert_len(b->text, (gssize)b->caret, text, (gssize)line);
        b->caret += line;
    }
    g_free(text);
}

/* Enter in the field: go to the address, or to the next (Shift: previous) match. */
static void enter_key(browser_t* b, gboolean shift) {
    if (b->finding) {
        find_again(b, shift);
        return;
    }
    char* uri = address_to_uri(b->text->str);
    stop_editing(b, uri == NULL);
    if (uri) {
        g_string_assign(b->text, uri);
        b->caret = b->text->len;
        go(b, uri);
        g_free(uri);
    }
}

/* A key while the address (or find) field has the keyboard. */
static void edit_key(browser_t* b, const cykwin_event_t* ev) {
    if (ev->key == CYK_KEY_ENTER || ev->key == CYK_KEY_KPENTER) {
        enter_key(b, (ev->modifiers & CYK_MOD_SHIFT) != 0);
        return;
    }
    if (ev->key == CYK_KEY_ESC) {
        stop_editing(b, TRUE);
        return;
    }
    char* before = g_strdup(b->text->str);
    if (ev->modifiers & CYK_MOD_CTRL) {
        switch (ev->key) {
        case CYK_KEY_A: b->selected = TRUE; b->caret = b->text->len; break;
        case CYK_KEY_C: copy_address(b); break;
        case CYK_KEY_X:
            copy_address(b);
            g_string_truncate(b->text, 0);
            b->caret = 0;
            b->selected = FALSE;
            break;
        case CYK_KEY_V: paste_address(b); break;
        default: break;
        }
    } else {
        gboolean typing = ev->codepoint >= 0x20 && ev->codepoint != 0x7f && !(ev->modifiers & CYK_MOD_ALT);
        if (b->selected && (ev->key == CYK_KEY_BACKSPACE || ev->key == CYK_KEY_DELETE || typing)) {
            g_string_truncate(b->text, 0);   /* the selection is replaced */
            b->caret = 0;
        }
        gboolean was_selected = b->selected;
        b->selected = FALSE;
        switch (ev->key) {
        case CYK_KEY_BACKSPACE:
            if (!was_selected && b->caret) {
                size_t from = previous_char(b->text, b->caret);
                g_string_erase(b->text, (gssize)from, (gssize)(b->caret - from));
                b->caret = from;
            }
            break;
        case CYK_KEY_DELETE:
            if (!was_selected && b->caret < b->text->len)
                g_string_erase(b->text, (gssize)b->caret, (gssize)(next_char(b->text, b->caret) - b->caret));
            break;
        case CYK_KEY_LEFT: b->caret = was_selected ? 0 : previous_char(b->text, b->caret); break;
        case CYK_KEY_RIGHT: b->caret = next_char(b->text, b->caret); break;
        case CYK_KEY_HOME: b->caret = 0; break;
        case CYK_KEY_END: b->caret = b->text->len; break;
        default:
            if (typing) {
                char utf8[6];
                int n = g_unichar_to_utf8(ev->codepoint, utf8);
                g_string_insert_len(b->text, (gssize)b->caret, utf8, n);
                b->caret += (size_t)n;
            } else {
                b->selected = was_selected;   /* Shift and the like change nothing */
            }
            break;
        }
    }
    /* The find field searches as it is typed. */
    if (b->finding && strcmp(before, b->text->str)) find_text(b);
    g_free(before);
    redraw(b);
}

/* Keys that work wherever the keyboard is; TRUE when used. */
static gboolean shortcut(browser_t* b, const cykwin_event_t* ev) {
    gboolean ctrl = (ev->modifiers & CYK_MOD_CTRL) != 0, alt = (ev->modifiers & CYK_MOD_ALT) != 0;
    gboolean shift = (ev->modifiers & CYK_MOD_SHIFT) != 0;
    if ((ctrl && ev->key == CYK_KEY_L) || ev->key == CYK_KEY_F6) {
        start_editing(b);
        return TRUE;
    }
    if (alt && (ev->key == CYK_KEY_LEFT || ev->key == CYK_KEY_RIGHT)) {
        press_button(b, ev->key == CYK_KEY_LEFT ? BUTTON_BACK : BUTTON_FORWARD);
        return TRUE;
    }
    if (ev->key == CYK_KEY_F5 || (ctrl && ev->key == CYK_KEY_R)) {
        webkit_web_view_reload(b->view);
        return TRUE;
    }
    if (ev->key == CYK_KEY_F3 || (ctrl && ev->key == CYK_KEY_G)) {
        find_again(b, shift);
        return TRUE;
    }
    if (!ctrl || alt) return FALSE;
    switch (ev->key) {
    case CYK_KEY_S: {
        const char* uri = webkit_web_view_get_uri(b->view);
        if (uri && *uri && strcmp(uri, "about:blank")) webkit_web_view_download_uri(b->view, uri);
        return TRUE;
    }
    case CYK_KEY_T: new_tab(b, NULL); return TRUE;
    case CYK_KEY_W: close_tab(b, b->current); return TRUE;
    case CYK_KEY_TAB: select_tab(b, (b->current + (shift ? b->tabs->len - 1 : 1)) % b->tabs->len); return TRUE;
    case CYK_KEY_PAGEDOWN: select_tab(b, (b->current + 1) % b->tabs->len); return TRUE;
    case CYK_KEY_PAGEUP: select_tab(b, (b->current + b->tabs->len - 1) % b->tabs->len); return TRUE;
    case CYK_KEY_F: start_finding(b); return TRUE;
    case CYK_KEY_EQUAL:
    case CYK_KEY_KPPLUS: zoom(b, 1); return TRUE;
    case CYK_KEY_MINUS:
    case CYK_KEY_KPMINUS: zoom(b, -1); return TRUE;
    case CYK_KEY_0: zoom(b, 0); return TRUE;
    case CYK_KEY_D: toggle_bookmark(b); return TRUE;
    case CYK_KEY_B: stop_editing(b, TRUE); go(b, "cykbrowse:bookmarks"); return TRUE;
    case CYK_KEY_H: stop_editing(b, TRUE); go(b, "cykbrowse:history"); return TRUE;
    default:
        if (ev->key >= CYK_KEY_1 && ev->key <= CYK_KEY_9 && !shift) {
            guint n = (guint)(ev->key - CYK_KEY_1);
            select_tab(b, ev->key == CYK_KEY_9 ? b->tabs->len - 1 : MIN(n, b->tabs->len - 1));
            return TRUE;
        }
        return FALSE;
    }
}

static int button_at(int x, int y) {
    for (int i = 0; i < BUTTON_COUNT; i++)
        if (gfx_rect_contains(button_rect(i), x, y)) return i;
    return -1;
}

/* What is at (x, y) in the chrome: HOVER_..., and the button or tab in *index. */
static int chrome_at(browser_t* b, int x, int y, int* index) {
    *index = -1;
    if (y < TAB_HEIGHT) {
        for (guint i = 0; i < b->tabs->len; i++) {
            gfx_rect_t r = tab_rect(b, b->width, i);
            if (gfx_rect_contains(r, x, y)) {
                *index = (int)i;
                return gfx_rect_contains(close_rect(r), x, y) ? HOVER_CLOSE : HOVER_TAB;
            }
        }
        return gfx_rect_contains(new_tab_rect(b, b->width), x, y) ? HOVER_NEW_TAB : HOVER_NONE;
    }
    y -= TAB_HEIGHT;
    if ((*index = button_at(x, y)) >= 0) return HOVER_BUTTON;
    if (gfx_rect_contains(star_rect(b, b->width), x, y)) return HOVER_STAR;
    return HOVER_NONE;
}

static gboolean toolbar_event(const cykwin_event_t* ev, gpointer data) {
    browser_t* b = data;
    if (!b->view) return FALSE;
    switch (ev->type) {
    case CYKWIN_EVENT_KEY:
        if (!ev->value) return b->editing;            /* a release goes where the press went */
        if (shortcut(b, ev)) return TRUE;
        if (!b->editing) return FALSE;
        edit_key(b, ev);
        return TRUE;
    case CYKWIN_EVENT_BUTTON: {
        if (!ev->value) return TRUE;
        if (ev->y >= CHROME_HEIGHT) {                 /* a click in the page */
            stop_editing(b, TRUE);
            return FALSE;
        }
        int index;
        int what = chrome_at(b, ev->x, ev->y, &index);
        if (ev->button == CYK_BTN_MIDDLE && (what == HOVER_TAB || what == HOVER_CLOSE)) {
            close_tab(b, (guint)index);
            return TRUE;
        }
        if (ev->button != CYK_BTN_LEFT) return TRUE;
        switch (what) {
        case HOVER_TAB: select_tab(b, (guint)index); break;
        case HOVER_CLOSE: close_tab(b, (guint)index); break;
        case HOVER_NEW_TAB: new_tab(b, NULL); break;
        case HOVER_BUTTON: stop_editing(b, TRUE); press_button(b, index); break;
        case HOVER_STAR: toggle_bookmark(b); break;
        default:
            if (ev->y >= TAB_HEIGHT && !b->editing &&
                gfx_rect_contains(field_rect(b, b->width), ev->x, ev->y - TAB_HEIGHT))
                start_editing(b);
            break;
        }
        return TRUE;
    }
    case CYKWIN_EVENT_POINTER_ENTER:
    case CYKWIN_EVENT_POINTER_MOTION:
    case CYKWIN_EVENT_POINTER_LEAVE: {
        int index = -1;
        int what = ev->type == CYKWIN_EVENT_POINTER_LEAVE ? HOVER_NONE : chrome_at(b, ev->x, ev->y, &index);
        if (what != b->hover || index != b->hover_index) {
            b->hover = what;
            b->hover_index = index;
            redraw(b);
        }
        return TRUE;
    }
    default:
        return TRUE;
    }
}

/* ---- WebKit signals (data: the tab) ----------------------------------- */

static void load_changed(WebKitWebView* view, WebKitLoadEvent event, gpointer data) {
    tab_t* t = data;
    const char* uri = webkit_web_view_get_uri(view);
    if (event == WEBKIT_LOAD_STARTED) {
        say("loading %s", uri ? uri : "");
        if (t->history_pending) add_history(t->b, view);   /* never got a title */
        t->history_pending = FALSE;
    } else if (event == WEBKIT_LOAD_FINISHED) {
        say("loaded %s", uri ? uri : "");
        /* A title set by a script may come after the load ends. */
        const char* title = webkit_web_view_get_title(view);
        if (title && *title) add_history(t->b, view);
        else t->history_pending = TRUE;
    }
    GTlsCertificate* certificate = NULL;
    GTlsCertificateFlags errors = 0;
    if (event == WEBKIT_LOAD_COMMITTED && uri && g_str_has_prefix(uri, "https:") &&
        webkit_web_view_get_tls_info(view, &certificate, &errors) && certificate) {
        char* subject = g_tls_certificate_get_subject_name(certificate);
        if (errors) say("certificate %s, errors %u", subject ? subject : "?", (unsigned)errors);
        else say("certificate %s", subject ? subject : "?");
        g_free(subject);
    }
    redraw(t->b);
}

static gboolean load_failed(WebKitWebView* view, WebKitLoadEvent event, const char* uri, GError* error, gpointer data) {
    (void)view;
    (void)event;
    (void)data;
    say("failed %s: %s", uri, error ? error->message : "unknown error");
    return FALSE;
}

static void uri_changed(WebKitWebView* view, GParamSpec* pspec, gpointer data) {
    (void)pspec;
    browser_t* b = ((tab_t*)data)->b;
    if (view == b->view && !b->editing) show_uri(b);
    redraw(b);
}

static void progress_changed(WebKitWebView* view, GParamSpec* pspec, gpointer data) {
    (void)view;
    (void)pspec;
    redraw(((tab_t*)data)->b);
}

static void title_changed(WebKitWebView* view, GParamSpec* pspec, gpointer data) {
    (void)pspec;
    tab_t* t = data;
    browser_t* b = t->b;
    const char* page_title = webkit_web_view_get_title(view);
    if (t->history_pending && page_title && *page_title && !webkit_web_view_is_loading(view)) {
        add_history(b, view);
        t->history_pending = FALSE;
    }
    if (view == b->view) {
        const char* title = webkit_web_view_get_title(view);
        say("title %s", title ? title : "");
        update_title(b);
    }
    redraw(b);
}

static void web_process_terminated(WebKitWebView* view, WebKitWebProcessTerminationReason reason, gpointer data) {
    (void)view;
    (void)data;
    const char* what = reason == WEBKIT_WEB_PROCESS_CRASHED ? "crashed"
                     : reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT ? "exceeded its memory limit"
                     : "terminated by the API";
    say("web process ended: %s", what);
}

/* ---- Downloads (data: the browser) ------------------------------------ */

/* DIR/NAME, or DIR/NAME (2) and so on (before the extension) when taken. */
static char* unique_path(const char* dir, const char* name) {
    char* path = g_build_filename(dir, name, NULL);
    const char* dot = strrchr(name, '.');
    size_t stem = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    for (int n = 2; g_file_test(path, G_FILE_TEST_EXISTS); n++) {
        g_free(path);
        char* numbered = g_strdup_printf("%.*s (%d)%s", (int)stem, name, n, name + stem);
        path = g_build_filename(dir, numbered, NULL);
        g_free(numbered);
    }
    return path;
}

static gboolean decide_destination(WebKitDownload* download, const char* suggested, gpointer data) {
    (void)data;
    char* dir = g_build_filename(g_get_home_dir(), "Downloads", NULL);
    if (g_mkdir_with_parents(dir, 0755) < 0) say("cannot make %s: %s", dir, g_strerror(errno));
    /* Only the last part of the suggested name, and never "." or "..". */
    char* name = suggested && *suggested ? g_path_get_basename(suggested) : g_strdup("download");
    if (!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, G_DIR_SEPARATOR_S)) {
        g_free(name);
        name = g_strdup("download");
    }
    char* path = unique_path(dir, name);
    webkit_download_set_destination(download, path);
    g_free(path);
    g_free(name);
    g_free(dir);
    return TRUE;
}

static void download_progress(WebKitDownload* download, GParamSpec* pspec, gpointer data) {
    (void)download;
    (void)pspec;
    redraw(data);
}

static void download_ended(browser_t* b, WebKitDownload* download) {
    g_signal_handlers_disconnect_by_data(download, b);
    if (g_ptr_array_remove(b->downloads, download)) redraw(b);
}

static void download_failed(WebKitDownload* download, GError* error, gpointer data) {
    WebKitURIRequest* request = webkit_download_get_request(download);
    say("download failed %s: %s", request ? webkit_uri_request_get_uri(request) : "",
        error ? error->message : "unknown error");
    download_ended(data, download);
}

static void download_finished(WebKitDownload* download, gpointer data) {
    browser_t* b = data;
    if (!g_ptr_array_find(b->downloads, download, NULL)) return;   /* failed already */
    const char* path = webkit_download_get_destination(download);
    say("downloaded %s (%llu bytes)", path ? path : "",
        (unsigned long long)webkit_download_get_received_data_length(download));
    download_ended(b, download);
}

static void download_started(WebKitNetworkSession* session, WebKitDownload* download, gpointer data) {
    (void)session;
    browser_t* b = data;
    WebKitURIRequest* request = webkit_download_get_request(download);
    say("download %s", request ? webkit_uri_request_get_uri(request) : "");
    g_ptr_array_add(b->downloads, g_object_ref(download));
    g_signal_connect(download, "decide-destination", G_CALLBACK(decide_destination), b);
    g_signal_connect(download, "notify::estimated-progress", G_CALLBACK(download_progress), b);
    g_signal_connect(download, "failed", G_CALLBACK(download_failed), b);
    g_signal_connect(download, "finished", G_CALLBACK(download_finished), b);
    redraw(b);
}

/* Responses WebKit cannot show are downloaded instead of dropped (the
 * default handler, which runs for the rest, downloads attachments). A
 * middle click or Ctrl+click on a link opens it in a tab behind this one. */
static gboolean decide_policy(WebKitWebView* view, WebKitPolicyDecision* decision, WebKitPolicyDecisionType type,
                              gpointer data) {
    (void)view;
    tab_t* t = data;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
        WebKitNavigationAction* action =
            webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        gboolean elsewhere = webkit_navigation_action_get_mouse_button(action) == 2 ||
                             (webkit_navigation_action_get_modifiers(action) & WPE_MODIFIER_KEYBOARD_CONTROL);
        if (webkit_navigation_action_get_navigation_type(action) != WEBKIT_NAVIGATION_TYPE_LINK_CLICKED || !elsewhere)
            return FALSE;
        const char* uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
        guint at;
        if (uri && tab_index(t->b, t, &at)) {
            tab_t* behind = add_tab(t->b, NULL, at + 1, FALSE);
            webkit_web_view_load_uri(behind->view, uri);
        }
        webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    if (type != WEBKIT_POLICY_DECISION_TYPE_RESPONSE) return FALSE;
    WebKitResponsePolicyDecision* response = WEBKIT_RESPONSE_POLICY_DECISION(decision);
    if (!webkit_response_policy_decision_is_main_frame_main_resource(response) ||
        webkit_response_policy_decision_is_mime_type_supported(response) ||
        webkit_uri_response_get_status_code(webkit_response_policy_decision_get_response(response)) == 204)
        return FALSE;
    webkit_policy_decision_download(decision);
    return TRUE;
}

static void ready_to_show(WebKitWebView* view, gpointer data) {
    (void)view;
    tab_t* t = data;
    guint at;
    if (tab_index(t->b, t, &at)) select_tab(t->b, at);
}

/* A new window (target="_blank", window.open) is a new tab next to this
 * one, shown when WebKit says it is ready. */
static WebKitWebView* create_view(WebKitWebView* view, WebKitNavigationAction* action, gpointer data) {
    (void)action;
    tab_t* t = data;
    guint at;
    if (!tab_index(t->b, t, &at)) at = t->b->tabs->len - 1;
    tab_t* opened = add_tab(t->b, view, at + 1, FALSE);
    g_signal_connect(opened->view, "ready-to-show", G_CALLBACK(ready_to_show), opened);
    return opened->view;
}

static void close_requested(WebKitWebView* view, gpointer data) {
    (void)view;
    tab_t* t = data;
    guint at;
    if (tab_index(t->b, t, &at)) close_tab(t->b, at);
}

static void window_closed(WPEView* view, gpointer data) {
    (void)view;
    g_main_loop_quit(((browser_t*)data)->loop);
}

/* A tab at POSITION in the strip, its view in the window's toplevel: shown
 * when SHOW (or when it is the first), else a hidden view. */
static tab_t* add_tab(browser_t* b, WebKitWebView* related, guint position, gboolean show) {
    tab_t* t = g_new0(tab_t, 1);
    t->b = b;
    t->view = related ? WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "related-view", related, NULL))
                      : WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "display", b->display, NULL));
    /* CYKBROWSE_CONSOLE=1: the pages' console messages and script errors
     * go to the web process's standard output, for debugging sites. */
    const char* console = getenv("CYKBROWSE_CONSOLE");
    if (console && *console && strcmp(console, "0") != 0)
        webkit_settings_set_enable_write_console_messages_to_stdout(webkit_web_view_get_settings(t->view), TRUE);
    WPEView* wpe_view = webkit_web_view_get_wpe_view(t->view);
    wpe_view_set_visible(wpe_view, FALSE);
    wpe_view_set_toplevel(wpe_view, WPE_TOPLEVEL(b->toplevel));
    g_signal_connect(wpe_view, "closed", G_CALLBACK(window_closed), b);

    g_signal_connect(t->view, "load-changed", G_CALLBACK(load_changed), t);
    g_signal_connect(t->view, "load-failed", G_CALLBACK(load_failed), t);
    g_signal_connect(t->view, "notify::uri", G_CALLBACK(uri_changed), t);
    g_signal_connect(t->view, "notify::estimated-load-progress", G_CALLBACK(progress_changed), t);
    g_signal_connect(t->view, "notify::is-loading", G_CALLBACK(progress_changed), t);
    g_signal_connect(t->view, "notify::title", G_CALLBACK(title_changed), t);
    g_signal_connect(t->view, "web-process-terminated", G_CALLBACK(web_process_terminated), t);
    g_signal_connect(t->view, "close", G_CALLBACK(close_requested), t);
    g_signal_connect(t->view, "decide-policy", G_CALLBACK(decide_policy), t);
    g_signal_connect(t->view, "create", G_CALLBACK(create_view), t);
    WebKitFindController* finder = webkit_web_view_get_find_controller(t->view);
    g_signal_connect(finder, "found-text", G_CALLBACK(found_text), t);
    g_signal_connect(finder, "failed-to-find-text", G_CALLBACK(failed_to_find), t);

    position = MIN(position, b->tabs->len);
    g_ptr_array_insert(b->tabs, (gint)position, t);
    if (b->view && position <= b->current) b->current++;
    if (show || !b->view) select_tab(b, position);
    else redraw(b);
    return t;
}

int main(int argc, char** argv) {
    g_set_prgname("cykbrowse");

    WPEDisplay* display = wpe_display_cykos_new();
    GError* error = NULL;
    if (!wpe_display_connect(display, &error)) {
        fprintf(stderr, "cykbrowse: %s\n", error ? error->message : "can't connect to the window server");
        return 1;
    }
    /* All the tabs' views share one toplevel (the window), made here. */
    wpe_settings_set_boolean(wpe_display_get_settings(display), WPE_SETTING_CREATE_VIEWS_WITH_A_TOPLEVEL, FALSE,
                             WPE_SETTINGS_SOURCE_APPLICATION, NULL);

    browser_t browser;
    memset(&browser, 0, sizeof(browser));
    browser_t* b = &browser;
    b->loop = g_main_loop_new(NULL, FALSE);
    b->font = gfx_font_default();
    b->hover = HOVER_NONE;
    b->hover_index = -1;
    b->display = display;
    b->tabs = g_ptr_array_new();
    b->downloads = g_ptr_array_new_with_free_func(g_object_unref);
    b->bookmarks = g_ptr_array_new_with_free_func(bookmark_free);
    b->config_dir = g_build_filename(g_get_user_config_dir(), "cykbrowse", NULL);
    b->text = g_string_new(NULL);
    load_bookmarks(b);

    static const WPEToplevelCykOSChrome toolbar = { draw_toolbar, toolbar_event };
    b->toplevel = WPE_TOPLEVEL_CYKOS(wpe_toplevel_cykos_new(WPE_DISPLAY_CYKOS(display), 0));
    wpe_toplevel_set_title(WPE_TOPLEVEL(b->toplevel), "cykbrowse");
    wpe_toplevel_cykos_set_chrome(b->toplevel, CHROME_HEIGHT, &toolbar, b);

    WebKitWebContext* context = webkit_web_context_get_default();
    webkit_web_context_register_uri_scheme(context, "cykbrowse", cykbrowse_scheme, b, NULL);
    /* Local, so that its pages may link to files. */
    webkit_security_manager_register_uri_scheme_as_local(webkit_web_context_get_security_manager(context), "cykbrowse");

    int pages = MAX(argc - 1, 1);
    for (int i = 0; i < pages; i++) {
        char* uri = address_to_uri(argc > 1 ? argv[i + 1] : "about:blank");
        tab_t* t = add_tab(b, NULL, b->tabs->len, i == 0);
        webkit_web_view_load_uri(t->view, uri ? uri : "about:blank");
        if (i == 0) {
            g_string_assign(b->text, uri ? uri : "about:blank");
            b->caret = b->text->len;
        }
        g_free(uri);
    }
    WebKitNetworkSession* session = webkit_web_view_get_network_session(b->view);
    if (session) g_signal_connect(session, "download-started", G_CALLBACK(download_started), b);

    g_main_loop_run(b->loop);

    for (guint i = 0; i < b->tabs->len; i++) {
        tab_t* t = tab_at(b, i);
        g_signal_handlers_disconnect_by_data(t->view, t);
        g_signal_handlers_disconnect_by_data(webkit_web_view_get_find_controller(t->view), t);
        g_object_unref(t->view);
        g_free(t);
    }
    g_ptr_array_unref(b->tabs);
    g_object_unref(b->toplevel);
    g_object_unref(display);
    g_main_loop_unref(b->loop);
    g_string_free(b->text, TRUE);
    g_ptr_array_unref(b->downloads);
    g_ptr_array_unref(b->bookmarks);
    g_free(b->config_dir);
    return 0;
}
