/* cykui.h - widgets for CykOS desktop programs (part of libcykwin).
 *
 * A ui window holds widgets placed at rectangles in window coordinates. The
 * toolkit draws them, routes the mouse and keyboard to them, and calls the
 * program back. The program places its widgets in a layout callback, which
 * runs when the window is made and whenever the user resizes it.
 *
 *     static void quit(ui_widget_t* b, void* data) { ui_quit(); }
 *     static void layout(ui_window_t* w, int width, int height, void* data) {
 *         ui_set_rect(button, gfx_rect(width - 90, height - 36, 80, 28));
 *     }
 *     ...
 *     ui_window_t* w = ui_window_create(conn, "Hello", 320, 200, 0);
 *     ui_label(w, "Hello, world");
 *     button = ui_button(w, "Quit", quit, 0);
 *     ui_window_set_layout(w, layout, 0);
 *     ui_run(conn);
 *
 * Widgets: label, group box, button, checkbox, single-line text field, list
 * (with its own scrollbar), scrollbar, and canvas (drawn and driven by the
 * program). They have the CykDE theme's look (desktop/README.md, "Design").
 * Tab moves the keyboard between widgets that take it. Strings are UTF-8
 * and copied. One program can have several windows; ui_run serves them all. */
#ifndef CYKUI_H
#define CYKUI_H

#include <cykwin.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_window ui_window_t;
typedef struct ui_widget ui_widget_t;

/* Colours of the standard look, the CykDE theme (cykgfx.h, and
 * desktop/README.md, "Design"). */
#define UI_BACKGROUND     GFX_THEME_WINDOW
#define UI_SURFACE        GFX_THEME_SURFACE
#define UI_TEXT           GFX_THEME_INK
#define UI_TEXT_DIM       GFX_THEME_TEXT_DIM
#define UI_BORDER         GFX_THEME_BORDER
#define UI_ACCENT         GFX_THEME_ACCENT
#define UI_SELECTION      GFX_THEME_ACCENT /* behind selected text */
#define UI_SELECTION_TEXT GFX_WHITE        /* selected text */

typedef void (*ui_callback_t)(ui_widget_t* widget, void* data);

/* ---- Windows -------------------------------------------------------------- */

/* flags: CYKWIN_WINDOW_* (OPAQUE is implied). x and y default to the
 * server's choice; see ui_window_create_at. */
ui_window_t* ui_window_create(cykwin_conn_t* c, const char* title, int width, int height, unsigned int flags);
ui_window_t* ui_window_create_at(cykwin_conn_t* c, const char* title, int x, int y, int width, int height,
                                 unsigned int flags);
void ui_window_destroy(ui_window_t* w);
cykwin_window_t* ui_window_cykwin(ui_window_t* w);
void ui_window_set_title(ui_window_t* w, const char* title);
int ui_window_width(const ui_window_t* w);
int ui_window_height(const ui_window_t* w);
/* Called with the content size when the window is made and resized. */
void ui_window_set_layout(ui_window_t* w, void (*layout)(ui_window_t* w, int width, int height, void* data),
                          void* data);
/* Called when the user asks to close the window (the close button, Alt+F4).
 * Without one, closing destroys the window and, if it was the last one,
 * ends ui_run. */
void ui_window_set_close(ui_window_t* w, void (*on_close)(ui_window_t* w, void* data), void* data);
/* Called for keys no widget took (shortcuts); return 1 if handled. */
void ui_window_set_keys(ui_window_t* w, int (*on_key)(ui_window_t* w, const cykwin_event_t* ev, void* data),
                        void* data);
/* Publishes the window's Edit, File and Settings menus, which the desktop
 * bar shows (cykwin_window_set_menu); on_menu is called with the id of the
 * item the user chooses. Set it again to change an item. */
int ui_window_set_menu(ui_window_t* w, const cykwin_menu_item_t* items, int count,
                       void (*on_menu)(ui_window_t* w, unsigned int id, void* data), void* data);
/* Asks for the window to be drawn again (done before ui_run waits). */
void ui_window_redraw(ui_window_t* w);
/* The widget that has the keyboard. */
void ui_focus(ui_widget_t* widget);
ui_widget_t* ui_focused(ui_window_t* w);

/* ---- Widgets -------------------------------------------------------------- */

ui_widget_t* ui_label(ui_window_t* w, const char* text);
/* A titled, etched frame around other widgets. Make it before them: widgets
 * are drawn in the order they were made. */
ui_widget_t* ui_group(ui_window_t* w, const char* text);
ui_widget_t* ui_button(ui_window_t* w, const char* text, ui_callback_t on_click, void* data);
ui_widget_t* ui_checkbox(ui_window_t* w, const char* text, int checked, ui_callback_t on_change, void* data);
/* on_enter: Enter pressed; on_change: the text changed. */
ui_widget_t* ui_text_field(ui_window_t* w, const char* text, ui_callback_t on_enter, ui_callback_t on_change,
                           void* data);
/* on_select: the selection moved; on_activate: double-click or Enter. */
ui_widget_t* ui_list(ui_window_t* w, ui_callback_t on_select, ui_callback_t on_activate, void* data);
/* A vertical scrollbar over 0..total, showing `page` at a time. */
ui_widget_t* ui_scrollbar(ui_window_t* w, ui_callback_t on_change, void* data);

/* A canvas: the program draws it and gets its input. `draw` gets a surface
 * whose origin is the canvas's top-left corner. `event` gets pointer events
 * in canvas coordinates and keys while it has the keyboard; return 1 to ask
 * for a redraw. */
typedef void (*ui_draw_t)(ui_widget_t* widget, gfx_surface_t* surface, void* data);
typedef int (*ui_event_t)(ui_widget_t* widget, const cykwin_event_t* ev, void* data);
ui_widget_t* ui_canvas(ui_window_t* w, ui_draw_t draw, ui_event_t event, void* data);

void ui_set_rect(ui_widget_t* widget, gfx_rect_t rect);
gfx_rect_t ui_rect(const ui_widget_t* widget);
void ui_set_visible(ui_widget_t* widget, int visible);
void ui_set_enabled(ui_widget_t* widget, int enabled);
ui_window_t* ui_widget_window(const ui_widget_t* widget);
void ui_redraw(ui_widget_t* widget);

/* Label, group, button, checkbox and text field text. */
void ui_set_text(ui_widget_t* widget, const char* text);
const char* ui_text(const ui_widget_t* widget);
/* Labels: GFX_RGB colour and alignment (0 left, 1 centre, 2 right). */
void ui_label_style(ui_widget_t* label, gfx_color_t color, int align);
int ui_checked(const ui_widget_t* checkbox);
void ui_set_checked(ui_widget_t* checkbox, int checked);
/* Text fields: select everything (as when tabbing into one). */
void ui_text_field_select_all(ui_widget_t* field);

/* Lists. Items have text and an optional icon colour (0: none) and value. */
void ui_list_clear(ui_widget_t* list);
int ui_list_add(ui_widget_t* list, const char* text, gfx_color_t icon, long value);
int ui_list_count(const ui_widget_t* list);
const char* ui_list_text(const ui_widget_t* list, int index);
long ui_list_value(const ui_widget_t* list, int index);
int ui_list_selected(const ui_widget_t* list); /* -1: none */
void ui_list_select(ui_widget_t* list, int index);

/* Scrollbars. */
void ui_scrollbar_set(ui_widget_t* bar, int total, int page, int value);
int ui_scrollbar_value(const ui_widget_t* bar);

/* ---- Running ---------------------------------------------------------------- */

/* Serves the connection's ui windows until ui_quit, the last window goes
 * or the server goes. Returns 0, or -1 if the server went away. */
int ui_run(cykwin_conn_t* c);
void ui_quit(void);
/* Calls `fn` every `ms` milliseconds while ui_run runs (one timer per
 * program; ms 0 stops it). */
void ui_set_timer(int ms, void (*fn)(void* data), void* data);
/* Starts a program (path and arguments, NULL-terminated) without waiting
 * for it; children are reaped by ui_run. Returns its pid or -1. */
int ui_spawn(char* const argv[]);

/* The standard font. */
const gfx_font_t* ui_font(void);
/* Draws text cut to max_w pixels (ending in ".." if cut). */
void ui_draw_text_fit(gfx_surface_t* s, int x, int y, const char* text, int max_w, gfx_color_t color);

#ifdef __cplusplus
}
#endif

#endif
