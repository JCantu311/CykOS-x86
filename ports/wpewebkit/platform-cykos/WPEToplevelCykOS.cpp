/*
 * CykOS platform for WPE: a toplevel is one cykwin window.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 * PARTICULAR PURPOSE ARE DISCLAIMED.
 */

#include "config.h"
#include "WPEToplevelCykOS.h"

#include "WPECykOSPrivate.h"
#include <cstring>
#include <wtf/glib/GRefPtr.h>
#include <wtf/glib/WTFGType.h>

namespace {

constexpr int defaultWidth = 1024;
constexpr int defaultHeight = 768;

guint32 eventTime()
{
    return static_cast<guint32>(g_get_monotonic_time() / 1000);
}

WPEModifiers modifiersFromCykOS(unsigned cykosModifiers)
{
    unsigned modifiers = 0;
    if (cykosModifiers & CYK_MOD_SHIFT)
        modifiers |= WPE_MODIFIER_KEYBOARD_SHIFT;
    if (cykosModifiers & CYK_MOD_CTRL)
        modifiers |= WPE_MODIFIER_KEYBOARD_CONTROL;
    if (cykosModifiers & CYK_MOD_ALT)
        modifiers |= WPE_MODIFIER_KEYBOARD_ALT;
    if (cykosModifiers & CYK_MOD_META)
        modifiers |= WPE_MODIFIER_KEYBOARD_META;
    if (cykosModifiers & CYK_MOD_CAPSLOCK)
        modifiers |= WPE_MODIFIER_KEYBOARD_CAPS_LOCK;
    if (cykosModifiers & CYK_MOD_BUTTON_LEFT)
        modifiers |= WPE_MODIFIER_POINTER_BUTTON1;
    if (cykosModifiers & CYK_MOD_BUTTON_MIDDLE)
        modifiers |= WPE_MODIFIER_POINTER_BUTTON2;
    if (cykosModifiers & CYK_MOD_BUTTON_RIGHT)
        modifiers |= WPE_MODIFIER_POINTER_BUTTON3;
    return static_cast<WPEModifiers>(modifiers);
}

// WPE numbers buttons as X does: 1 primary, 2 middle, 3 secondary.
guint buttonFromCykOS(unsigned button)
{
    switch (button) {
    case CYK_BTN_LEFT:
        return 1;
    case CYK_BTN_MIDDLE:
        return 2;
    case CYK_BTN_RIGHT:
        return 3;
    default:
        return 0;
    }
}

} // namespace

struct _WPEToplevelCykOSPrivate {
    cykwin_window_t* window;
    double pointerX;
    double pointerY;
    guint pressCount;
    // The program's strip above the view (wpe_toplevel_cykos_set_chrome).
    int chromeHeight;
    WPEToplevelCykOSChrome chrome;
    gpointer chromeData;
    // The view whose frames are in the window (weak).
    WPEView* shownView;
    bool pointerInChrome;
};
WEBKIT_DEFINE_FINAL_TYPE(WPEToplevelCykOS, wpe_toplevel_cykos, WPE_TYPE_TOPLEVEL, WPEToplevel)

// The view that gets input and shows its frames: the last mapped one (a
// program with several views, such as tabs, hides the others), or the last
// view when none is mapped yet.
static WPEView* toplevelView(WPEToplevel* toplevel)
{
    struct Found {
        WPEView* last;
        WPEView* mapped;
    } found { nullptr, nullptr };
    wpe_toplevel_foreach_view(toplevel, [](WPEToplevel*, WPEView* view, gpointer userData) -> gboolean {
        auto* found = static_cast<Found*>(userData);
        found->last = view;
        if (wpe_view_get_mapped(view))
            found->mapped = view;
        return FALSE;
    }, &found);
    return found.mapped ? found.mapped : found.last;
}

// The last frame of a view that is not shown, kept so that showing the view
// again (switching tabs) does not wait for it to draw.
struct SavedFrame {
    int width { 0 };
    int height { 0 };
    guint8* pixels { nullptr };
    ~SavedFrame() { g_free(pixels); }
};

static GQuark savedFrameQuark()
{
    static GQuark quark = g_quark_from_static_string("wpe-cykos-saved-frame");
    return quark;
}

static SavedFrame* savedFrame(WPEView* view, int width, int height)
{
    auto* frame = static_cast<SavedFrame*>(g_object_get_qdata(G_OBJECT(view), savedFrameQuark()));
    if (!frame) {
        frame = new SavedFrame;
        g_object_set_qdata_full(G_OBJECT(view), savedFrameQuark(), frame, [](gpointer data) {
            delete static_cast<SavedFrame*>(data);
        });
    }
    if (frame->width != width || frame->height != height) {
        g_free(frame->pixels);
        frame->pixels = width > 0 && height > 0 ? static_cast<guint8*>(g_try_malloc(static_cast<gsize>(width) * height * 4)) : nullptr;
        frame->width = frame->pixels ? width : 0;
        frame->height = frame->pixels ? height : 0;
    }
    return frame->pixels ? frame : nullptr;
}

static void dropSavedFrame(WPEView* view)
{
    g_object_set_qdata(G_OBJECT(view), savedFrameQuark(), nullptr);
}

static void setShownView(WPEToplevelCykOS* toplevel, WPEView* view)
{
    auto* priv = toplevel->priv;
    if (priv->shownView == view)
        return;
    if (priv->shownView)
        g_object_remove_weak_pointer(G_OBJECT(priv->shownView), reinterpret_cast<gpointer*>(&priv->shownView));
    priv->shownView = view;
    if (view)
        g_object_add_weak_pointer(G_OBJECT(view), reinterpret_cast<gpointer*>(&priv->shownView));
}

void wpeToplevelCykOSGetViewSize(WPEToplevelCykOS* toplevel, int* width, int* height)
{
    wpe_toplevel_get_size(WPE_TOPLEVEL(toplevel), width, height);
    *height = MAX(*height - toplevel->priv->chromeHeight, 1);
}

static void resizeViews(WPEToplevel* toplevel)
{
    wpe_toplevel_foreach_view(toplevel, [](WPEToplevel* toplevel, WPEView* view, gpointer) -> gboolean {
        int width, height;
        wpeToplevelCykOSGetViewSize(WPE_TOPLEVEL_CYKOS(toplevel), &width, &height);
        wpe_view_resized(view, width, height);
        return FALSE;
    }, nullptr);
}

static void wpeToplevelCykOSConstructed(GObject* object)
{
    G_OBJECT_CLASS(wpe_toplevel_cykos_parent_class)->constructed(object);

    auto* toplevel = WPE_TOPLEVEL(object);
    auto* display = WPE_DISPLAY_CYKOS(wpe_toplevel_get_display(toplevel));
    auto* connection = wpeDisplayCykOSGetConnection(display);
    if (!connection)
        return;

    int width = MIN(defaultWidth, cykwin_screen_width(connection));
    int height = MIN(defaultHeight, cykwin_screen_height(connection));
    auto* priv = WPE_TOPLEVEL_CYKOS(object)->priv;
    // The window appears at the first frame.
    priv->window = cykwin_window_create(connection, "WPE", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, width, height, 0);
    if (!priv->window)
        return;
    cykwin_window_set_user_data(priv->window, toplevel);
    wpe_toplevel_resized(toplevel, width, height);
}

static void wpeToplevelCykOSDispose(GObject* object)
{
    auto* priv = WPE_TOPLEVEL_CYKOS(object)->priv;
    setShownView(WPE_TOPLEVEL_CYKOS(object), nullptr);
    if (priv->window) {
        cykwin_window_set_user_data(priv->window, nullptr);
        g_clear_pointer(&priv->window, cykwin_window_destroy);
    }
    G_OBJECT_CLASS(wpe_toplevel_cykos_parent_class)->dispose(object);
}

static void wpeToplevelCykOSSetTitle(WPEToplevel* toplevel, const char* title)
{
    if (auto* window = WPE_TOPLEVEL_CYKOS(toplevel)->priv->window)
        cykwin_window_set_title(window, title ? title : "");
}

static WPEScreen* wpeToplevelCykOSGetScreen(WPEToplevel* toplevel)
{
    auto* display = wpe_toplevel_get_display(toplevel);
    return display ? wpe_display_get_screen(display, 0) : nullptr;
}

static gboolean wpeToplevelCykOSResize(WPEToplevel* toplevel, int width, int height)
{
    auto* window = WPE_TOPLEVEL_CYKOS(toplevel)->priv->window;
    if (!window || width <= 0 || height <= 0)
        return FALSE;
    if (cykwin_window_resize(window, width, height) < 0)
        return FALSE;
    wpe_toplevel_resized(toplevel, width, height);
    resizeViews(toplevel);
    return TRUE;
}

static gboolean wpeToplevelCykOSSetMaximized(WPEToplevel* toplevel, gboolean maximized)
{
    auto* window = WPE_TOPLEVEL_CYKOS(toplevel)->priv->window;
    if (!window)
        return FALSE;
    // The new size and state arrive in a CONFIGURE event.
    return cykwin_window_set_state(window, maximized ? CYKWIN_STATE_MAXIMISED : 0) >= 0;
}

// cykws has no fullscreen state; a maximised window is the closest.
static gboolean wpeToplevelCykOSSetFullscreen(WPEToplevel* toplevel, gboolean fullscreen)
{
    return wpeToplevelCykOSSetMaximized(toplevel, fullscreen);
}

static gboolean wpeToplevelCykOSSetMinimized(WPEToplevel* toplevel)
{
    auto* window = WPE_TOPLEVEL_CYKOS(toplevel)->priv->window;
    return window && cykwin_window_set_state(window, CYKWIN_STATE_MINIMISED) >= 0;
}

static void wpe_toplevel_cykos_class_init(WPEToplevelCykOSClass* toplevelCykOSClass)
{
    GObjectClass* objectClass = G_OBJECT_CLASS(toplevelCykOSClass);
    objectClass->constructed = wpeToplevelCykOSConstructed;
    objectClass->dispose = wpeToplevelCykOSDispose;

    WPEToplevelClass* toplevelClass = WPE_TOPLEVEL_CLASS(toplevelCykOSClass);
    toplevelClass->set_title = wpeToplevelCykOSSetTitle;
    toplevelClass->get_screen = wpeToplevelCykOSGetScreen;
    toplevelClass->resize = wpeToplevelCykOSResize;
    toplevelClass->set_fullscreen = wpeToplevelCykOSSetFullscreen;
    toplevelClass->set_maximized = wpeToplevelCykOSSetMaximized;
    toplevelClass->set_minimized = wpeToplevelCykOSSetMinimized;
}

static void handleKey(WPEToplevelCykOS* toplevel, WPEView* view, const cykwin_event_t& event)
{
    auto modifiers = modifiersFromCykOS(event.modifiers);
    auto* display = WPE_DISPLAY_CYKOS(wpe_toplevel_get_display(WPE_TOPLEVEL(toplevel)));
    wpeDisplayCykOSSetModifiers(display, modifiers);

    guint keycode = event.key + 8;
    guint keyval = 0;
    // The code point follows the keyboard layout chosen in CykOS; keys that
    // type nothing (or control characters) go through the keymap.
    if (event.codepoint >= 0x20 && event.codepoint != 0x7f)
        keyval = wpe_unicode_to_keyval(event.codepoint);
    else
        wpe_keymap_translate_keyboard_state(wpe_display_get_keymap(WPE_DISPLAY(display)), keycode, modifiers, 0, &keyval, nullptr, nullptr, nullptr);
    if (!keyval)
        return;

    auto type = event.value ? WPE_EVENT_KEYBOARD_KEY_DOWN : WPE_EVENT_KEYBOARD_KEY_UP;
    auto* wpeEvent = wpe_event_keyboard_new(type, view, WPE_INPUT_SOURCE_KEYBOARD, eventTime(), modifiers, keycode, keyval);
    wpe_view_event(view, wpeEvent);
    wpe_event_unref(wpeEvent);
}

static void handlePointer(WPEToplevelCykOS* toplevel, WPEView* view, WPEEventType type, const cykwin_event_t& event)
{
    auto* priv = toplevel->priv;
    double x = event.x;
    double y = event.y;
    double deltaX = type == WPE_EVENT_POINTER_MOVE ? x - priv->pointerX : 0;
    double deltaY = type == WPE_EVENT_POINTER_MOVE ? y - priv->pointerY : 0;
    if (type != WPE_EVENT_POINTER_LEAVE) {
        priv->pointerX = x;
        priv->pointerY = y;
    } else {
        x = priv->pointerX;
        y = priv->pointerY;
    }
    auto* wpeEvent = wpe_event_pointer_move_new(type, view, WPE_INPUT_SOURCE_MOUSE, eventTime(), modifiersFromCykOS(event.modifiers), x, y, deltaX, deltaY);
    wpe_view_event(view, wpeEvent);
    wpe_event_unref(wpeEvent);
}

static void handleButton(WPEToplevelCykOS* toplevel, WPEView* view, const cykwin_event_t& event)
{
    guint button = buttonFromCykOS(event.button);
    if (!button)
        return;
    auto* priv = toplevel->priv;
    priv->pointerX = event.x;
    priv->pointerY = event.y;
    auto time = eventTime();
    if (event.value)
        priv->pressCount = wpe_view_compute_press_count(view, event.x, event.y, button, time);

    // Only a press carries the click count; WPE rejects a release with one.
    auto type = event.value ? WPE_EVENT_POINTER_DOWN : WPE_EVENT_POINTER_UP;
    auto* wpeEvent = wpe_event_pointer_button_new(type, view, WPE_INPUT_SOURCE_MOUSE, time, modifiersFromCykOS(event.modifiers), button, event.x, event.y, event.value ? priv->pressCount : 0);
    wpe_view_event(view, wpeEvent);
    wpe_event_unref(wpeEvent);
}

static void handleWheel(WPEToplevelCykOS* toplevel, WPEView* view, const cykwin_event_t& event)
{
    auto* priv = toplevel->priv;
    priv->pointerX = event.x;
    priv->pointerY = event.y;
    // cykwin counts wheel steps with negative meaning up; WPE takes discrete
    // steps with positive meaning up.
    auto* wpeEvent = wpe_event_scroll_new(view, WPE_INPUT_SOURCE_MOUSE, eventTime(), modifiersFromCykOS(event.modifiers),
        0, -event.value, FALSE, FALSE, event.x, event.y);
    wpe_view_event(view, wpeEvent);
    wpe_event_unref(wpeEvent);
}

static void handleConfigure(WPEToplevelCykOS* toplevel, const cykwin_event_t& event)
{
    auto* wpeToplevel = WPE_TOPLEVEL(toplevel);
    auto state = wpe_toplevel_get_state(wpeToplevel);
    unsigned newState = state & WPE_TOPLEVEL_STATE_ACTIVE;
    if (event.state & CYKWIN_STATE_MAXIMISED)
        newState |= WPE_TOPLEVEL_STATE_MAXIMIZED;
    if (newState != state)
        wpe_toplevel_state_changed(wpeToplevel, static_cast<WPEToplevelState>(newState));

    if (event.width <= 0 || event.height <= 0)
        return;
    int width, height;
    wpe_toplevel_get_size(wpeToplevel, &width, &height);
    if (event.width == width && event.height == height)
        return;
    if (cykwin_window_resize(toplevel->priv->window, event.width, event.height) < 0)
        return;
    wpe_toplevel_resized(wpeToplevel, event.width, event.height);
    resizeViews(wpeToplevel);
}

static void handleFocus(WPEToplevelCykOS* toplevel, WPEView* view, bool focused)
{
    auto* wpeToplevel = WPE_TOPLEVEL(toplevel);
    unsigned state = wpe_toplevel_get_state(wpeToplevel);
    unsigned newState = focused ? (state | WPE_TOPLEVEL_STATE_ACTIVE) : (state & ~WPE_TOPLEVEL_STATE_ACTIVE);
    if (newState != state)
        wpe_toplevel_state_changed(wpeToplevel, static_cast<WPEToplevelState>(newState));
    if (!view)
        return;
    if (focused)
        wpe_view_focus_in(view);
    else
        wpe_view_focus_out(view);
}

static bool chromeEvent(WPEToplevelCykOS* toplevel, const cykwin_event_t& event)
{
    auto* priv = toplevel->priv;
    return priv->chrome.event && priv->chrome.event(&event, priv->chromeData);
}

// Pointer events above the view go to the chrome strip; the view gets the
// rest, moved up by the strip's height, and enter/leave as the pointer
// crosses between them. Returns false when the view does not get the event.
static bool routePointer(WPEToplevelCykOS* toplevel, WPEView* view, cykwin_event_t& event)
{
    auto* priv = toplevel->priv;
    if (!priv->chromeHeight || event.type == CYKWIN_EVENT_POINTER_LEAVE)
        return !(event.type == CYKWIN_EVENT_POINTER_LEAVE && priv->pointerInChrome);
    bool inChrome = event.y < priv->chromeHeight;
    if (inChrome) {
        if (!priv->pointerInChrome && view && event.type != CYKWIN_EVENT_POINTER_ENTER) {
            cykwin_event_t leave = event;
            leave.type = CYKWIN_EVENT_POINTER_LEAVE;
            handlePointer(toplevel, view, WPE_EVENT_POINTER_LEAVE, leave);
        }
        priv->pointerInChrome = true;
        chromeEvent(toplevel, event);
        return false;
    }
    if (event.type == CYKWIN_EVENT_BUTTON && event.value)
        chromeEvent(toplevel, event);   // lets the strip give up the keyboard
    bool entering = priv->pointerInChrome && event.type != CYKWIN_EVENT_POINTER_ENTER;
    priv->pointerInChrome = false;
    event.y -= priv->chromeHeight;
    if (entering && view) {
        cykwin_event_t enter = event;
        enter.type = CYKWIN_EVENT_POINTER_ENTER;
        handlePointer(toplevel, view, WPE_EVENT_POINTER_ENTER, enter);
    }
    return true;
}

void wpeToplevelCykOSHandleEvent(WPEToplevelCykOS* toplevel, const cykwin_event_t& originalEvent)
{
    GRefPtr<WPEToplevelCykOS> protectedToplevel = toplevel;
    WPEView* view = toplevelView(WPE_TOPLEVEL(toplevel));
    cykwin_event_t event = originalEvent;
    switch (event.type) {
    case CYKWIN_EVENT_KEY:
    case CYKWIN_EVENT_POINTER_ENTER:
    case CYKWIN_EVENT_POINTER_LEAVE:
    case CYKWIN_EVENT_POINTER_MOTION:
    case CYKWIN_EVENT_BUTTON:
    case CYKWIN_EVENT_WHEEL:
        if (event.type == CYKWIN_EVENT_KEY ? chromeEvent(toplevel, event) : !routePointer(toplevel, view, event))
            return;
        break;
    default:
        break;
    }
    switch (event.type) {
    case CYKWIN_EVENT_KEY:
        if (view)
            handleKey(toplevel, view, event);
        break;
    case CYKWIN_EVENT_POINTER_ENTER:
        if (view)
            handlePointer(toplevel, view, WPE_EVENT_POINTER_ENTER, event);
        break;
    case CYKWIN_EVENT_POINTER_LEAVE:
        if (view)
            handlePointer(toplevel, view, WPE_EVENT_POINTER_LEAVE, event);
        break;
    case CYKWIN_EVENT_POINTER_MOTION:
        if (view)
            handlePointer(toplevel, view, WPE_EVENT_POINTER_MOVE, event);
        break;
    case CYKWIN_EVENT_BUTTON:
        if (view)
            handleButton(toplevel, view, event);
        break;
    case CYKWIN_EVENT_WHEEL:
        if (view)
            handleWheel(toplevel, view, event);
        break;
    case CYKWIN_EVENT_FOCUS:
        handleFocus(toplevel, view, event.focused);
        break;
    case CYKWIN_EVENT_CONFIGURE:
        handleConfigure(toplevel, event);
        break;
    case CYKWIN_EVENT_CLOSE:
        wpe_toplevel_closed(WPE_TOPLEVEL(toplevel));
        break;
    case CYKWIN_EVENT_ERROR:
        g_warning("cykws: %s", event.message);
        break;
    default:
        break;
    }
}

// Copies a frame into the window below the chrome strip, as much as fits.
static void copyFrame(WPEToplevelCykOS* toplevel, gfx_surface_t* surface, const guint8* data, guint stride, int width, int height)
{
    int top = MIN(toplevel->priv->chromeHeight, surface->height);
    width = MIN(width, surface->width);
    height = MIN(height, surface->height - top);
    for (int y = 0; y < height; ++y)
        memcpy(surface->pixels + static_cast<size_t>(y + top) * surface->stride, data + static_cast<size_t>(y) * stride, static_cast<size_t>(width) * 4);
    // What the frame does not cover (a smaller saved frame) is left white.
    if (width < surface->width)
        gfx_fill_rect(surface, gfx_rect(width, top, surface->width - width, surface->height - top), GFX_RGB(255, 255, 255));
    if (top + height < surface->height)
        gfx_fill_rect(surface, gfx_rect(0, top + height, width, surface->height - top - height), GFX_RGB(255, 255, 255));
}

static void drawChrome(WPEToplevelCykOS* toplevel, gfx_surface_t* surface)
{
    auto* priv = toplevel->priv;
    int top = MIN(priv->chromeHeight, surface->height);
    if (!top || !priv->chrome.draw)
        return;
    gfx_surface_t strip = gfx_surface_view(surface, gfx_rect(0, 0, surface->width, top));
    priv->chrome.draw(&strip, priv->chromeData);
}

// Keeps what the window shows of the shown view, before another view's
// frames take its place.
static void saveShownFrame(WPEToplevelCykOS* toplevel, gfx_surface_t* surface)
{
    auto* view = toplevel->priv->shownView;
    if (!view)
        return;
    int top = MIN(toplevel->priv->chromeHeight, surface->height);
    int width = surface->width;
    int height = surface->height - top;
    auto* frame = savedFrame(view, width, height);
    if (!frame)
        return;
    for (int y = 0; y < height; ++y)
        memcpy(frame->pixels + static_cast<size_t>(y) * width * 4, surface->pixels + static_cast<size_t>(y + top) * surface->stride, static_cast<size_t>(width) * 4);
}

// Makes @view the one whose frames the window shows, at once with its saved
// frame when it has one.
static void showView(WPEToplevelCykOS* toplevel, WPEView* view)
{
    auto* priv = toplevel->priv;
    if (priv->shownView == view)
        return;
    gfx_surface_t* surface = priv->window ? cykwin_window_surface(priv->window) : nullptr;
    if (surface) {
        saveShownFrame(toplevel, surface);
        auto* frame = static_cast<SavedFrame*>(g_object_get_qdata(G_OBJECT(view), savedFrameQuark()));
        if (frame && frame->pixels)
            copyFrame(toplevel, surface, frame->pixels, frame->width * 4, frame->width, frame->height);
        else
            copyFrame(toplevel, surface, nullptr, 0, 0, 0);
        dropSavedFrame(view);
        drawChrome(toplevel, surface);
        cykwin_window_present(priv->window, nullptr, 0);
    }
    setShownView(toplevel, view);
}

void wpeToplevelCykOSViewMappedChanged(WPEToplevelCykOS* toplevel, WPEView* view)
{
    bool active = wpe_toplevel_get_state(WPE_TOPLEVEL(toplevel)) & WPE_TOPLEVEL_STATE_ACTIVE;
    if (wpe_view_get_mapped(view)) {
        // Only one view has the keyboard: the one now shown.
        auto* previous = toplevel->priv->shownView;
        if (previous && previous != view)
            wpe_view_focus_out(previous);
        showView(toplevel, view);
        if (active)
            wpe_view_focus_in(view);
        return;
    }
    wpe_view_focus_out(view);
    if (toplevel->priv->shownView != view)
        return;
    auto* next = toplevelView(WPE_TOPLEVEL(toplevel));
    if (next && next != view && wpe_view_get_mapped(next)) {
        showView(toplevel, next);
        if (active)
            wpe_view_focus_in(next);
    }
}

gboolean wpeToplevelCykOSPresent(WPEToplevelCykOS* toplevel, WPEView* view, WPEBuffer* buffer, const WPERectangle* damageRects, guint damageCount, GError** error)
{
    auto* window = toplevel->priv->window;
    if (!window) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "The toplevel has no window");
        return FALSE;
    }
    if (!WPE_IS_BUFFER_SHM(buffer)) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "The CykOS platform only presents shared-memory buffers");
        return FALSE;
    }

    auto* shmBuffer = WPE_BUFFER_SHM(buffer);
    // WPE_PIXEL_FORMAT_ARGB8888 is premultiplied ARGB in native (little
    // endian) words, which is the layout of a libcykgfx surface.
    if (wpe_buffer_shm_get_format(shmBuffer) != WPE_PIXEL_FORMAT_ARGB8888) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "Unsupported pixel format");
        return FALSE;
    }

    gsize size;
    const auto* data = static_cast<const guint8*>(g_bytes_get_data(wpe_buffer_shm_get_data(shmBuffer), &size));
    guint stride = wpe_buffer_shm_get_stride(shmBuffer);
    int width = wpe_buffer_get_width(buffer);
    int height = wpe_buffer_get_height(buffer);
    if (static_cast<gsize>(height) * stride > size)
        height = stride ? static_cast<int>(size / stride) : 0;
    // The surface may be a buffer the server has not seen since several
    // frames ago, so copy the whole frame rather than only the damage.
    UNUSED_PARAM(damageRects);
    UNUSED_PARAM(damageCount);

    // A view that is not shown (a background tab) keeps its frame for later.
    if (view != toplevelView(WPE_TOPLEVEL(toplevel))) {
        if (auto* frame = savedFrame(view, width, height)) {
            for (int y = 0; y < height; ++y)
                memcpy(frame->pixels + static_cast<size_t>(y) * width * 4, data + static_cast<size_t>(y) * stride, static_cast<size_t>(width) * 4);
        }
        return TRUE;
    }

    gfx_surface_t* surface = cykwin_window_surface(window);
    if (!surface) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "The window has no surface");
        return FALSE;
    }
    if (toplevel->priv->shownView != view) {
        saveShownFrame(toplevel, surface);
        setShownView(toplevel, view);
    }
    dropSavedFrame(view);
    copyFrame(toplevel, surface, data, stride, width, height);
    drawChrome(toplevel, surface);

    if (cykwin_window_present(window, nullptr, 0) < 0) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "Failed to present the frame");
        return FALSE;
    }
    return TRUE;
}

void wpeToplevelCykOSSetCursor(WPEToplevelCykOS* toplevel, int cursor)
{
    if (auto* window = toplevel->priv->window)
        cykwin_window_set_cursor(window, cursor);
}

/**
 * wpe_toplevel_cykos_set_chrome:
 * @toplevel: a #WPEToplevelCykOS
 * @height: the strip's height in pixels, or 0 for none
 * @chrome: (nullable): the strip's functions, copied
 * @user_data: passed to them
 *
 * Reserves a strip at the top of the window for the program (a toolbar);
 * the toplevel's views get the rest of the window. See
 * #WPEToplevelCykOSChrome.
 */
void wpe_toplevel_cykos_set_chrome(WPEToplevelCykOS* toplevel, int height, const WPEToplevelCykOSChrome* chrome, gpointer userData)
{
    g_return_if_fail(WPE_IS_TOPLEVEL_CYKOS(toplevel));
    auto* priv = toplevel->priv;
    priv->chromeHeight = chrome ? MAX(height, 0) : 0;
    priv->chrome = chrome ? *chrome : WPEToplevelCykOSChrome { nullptr, nullptr };
    priv->chromeData = userData;
    priv->pointerInChrome = false;
    resizeViews(WPE_TOPLEVEL(toplevel));
    wpe_toplevel_cykos_redraw_chrome(toplevel);
}

/**
 * wpe_toplevel_cykos_redraw_chrome:
 * @toplevel: a #WPEToplevelCykOS
 *
 * Draws the chrome strip again and shows it, for example after its state
 * changed. The strip is also drawn with every web view frame.
 */
void wpe_toplevel_cykos_redraw_chrome(WPEToplevelCykOS* toplevel)
{
    g_return_if_fail(WPE_IS_TOPLEVEL_CYKOS(toplevel));
    auto* priv = toplevel->priv;
    if (!priv->window || !priv->chromeHeight || !priv->chrome.draw)
        return;
    gfx_surface_t* surface = cykwin_window_surface(priv->window);
    if (!surface)
        return;
    int top = MIN(priv->chromeHeight, surface->height);
    drawChrome(toplevel, surface);
    gfx_rect_t damage = gfx_rect(0, 0, surface->width, top);
    cykwin_window_present(priv->window, &damage, 1);
}

/**
 * wpe_toplevel_cykos_new:
 * @display: a #WPEDisplayCykOS
 * @max_views: the maximum number of views, or 0 for no limit
 *
 * Create a new #WPEToplevel on @display, backed by a cykws window.
 *
 * Returns: (transfer full): a #WPEToplevel
 */
WPEToplevel* wpe_toplevel_cykos_new(WPEDisplayCykOS* display, guint maxViews)
{
    return WPE_TOPLEVEL(g_object_new(WPE_TYPE_TOPLEVEL_CYKOS, "display", display, "max-views", maxViews, nullptr));
}
