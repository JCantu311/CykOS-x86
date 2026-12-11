/*
 * CykOS platform for WPE: the display, a connection to the cykws window
 * server through libcykwin.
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
#include "WPEDisplayCykOS.h"

#include "WPECykOSPrivate.h"
#include "WPEExtensions.h"
#include "WPEKeymapCykOS.h"
#include "WPEViewCykOS.h"
#include <wtf/glib/GRefPtr.h>
#include <wtf/glib/RunLoopSourcePriority.h>
#include <wtf/glib/WTFGType.h>

// cykws has one screen, the framebuffer. WPEScreen is abstract, so it gets
// a subclass that adds nothing.
#define WPE_TYPE_SCREEN_CYKOS (wpe_screen_cykos_get_type())
G_DECLARE_FINAL_TYPE(WPEScreenCykOS, wpe_screen_cykos, WPE, SCREEN_CYKOS, WPEScreen)
struct _WPEScreenCykOSPrivate { };
WEBKIT_DEFINE_FINAL_TYPE(WPEScreenCykOS, wpe_screen_cykos, WPE_TYPE_SCREEN, WPEScreen)
static void wpe_screen_cykos_class_init(WPEScreenCykOSClass*) { }

// The clipboard is cykws's, shared with every program in the session. It
// holds text; WebKit's own copies (local content) are sent to cykws, and
// another program's change arrives as CLIPBOARD_CHANGED.
#define WPE_TYPE_CLIPBOARD_CYKOS (wpe_clipboard_cykos_get_type())
G_DECLARE_FINAL_TYPE(WPEClipboardCykOS, wpe_clipboard_cykos, WPE, CLIPBOARD_CYKOS, WPEClipboard)
struct _WPEClipboardCykOSPrivate { };
WEBKIT_DEFINE_FINAL_TYPE(WPEClipboardCykOS, wpe_clipboard_cykos, WPE_TYPE_CLIPBOARD, WPEClipboard)

static cykwin_conn_t* clipboardConnection(WPEClipboard* clipboard)
{
    return wpeDisplayCykOSGetConnection(WPE_DISPLAY_CYKOS(wpe_clipboard_get_display(clipboard)));
}

// cykws's clipboard has text in it (or is empty, which reads as "").
static void clipboardOfferText(WPEClipboard* clipboard)
{
#if GLIB_CHECK_VERSION(2, 74, 0)
    GRefPtr<GPtrArray> formats = adoptGRef(g_ptr_array_new_null_terminated(2, nullptr, TRUE));
#else
    GRefPtr<GPtrArray> formats = adoptGRef(g_ptr_array_new());
#endif
    g_ptr_array_add(formats.get(), const_cast<char*>(g_intern_static_string("text/plain;charset=utf-8")));
    g_ptr_array_add(formats.get(), const_cast<char*>(g_intern_static_string("text/plain")));
#if !GLIB_CHECK_VERSION(2, 74, 0)
    g_ptr_array_add(formats.get(), nullptr);
    g_ptr_array_set_size(formats.get(), formats->len - 1);
#endif
    WPE_CLIPBOARD_GET_CLASS(clipboard)->changed(clipboard, formats.get(), FALSE, nullptr);
}

static GBytes* wpeClipboardCykOSRead(WPEClipboard* clipboard, const char* format)
{
    auto* connection = clipboardConnection(clipboard);
    if (!connection || !g_str_has_prefix(format, "text/plain"))
        return nullptr;
    size_t length = 0;
    char* text = cykwin_clipboard_get(connection, &length);
    if (!text)
        return nullptr;
    return g_bytes_new_with_free_func(text, length, free, text);
}

static void wpeClipboardCykOSChanged(WPEClipboard* clipboard, GPtrArray* formats, gboolean isLocal, WPEClipboardContent* content)
{
    WPE_CLIPBOARD_CLASS(wpe_clipboard_cykos_parent_class)->changed(clipboard, formats, isLocal, content);
    if (!isLocal)
        return;
    auto* connection = clipboardConnection(clipboard);
    const char* text = content ? wpe_clipboard_content_get_text(content) : nullptr;
    if (connection)
        cykwin_clipboard_set(connection, text ? text : "", text ? strlen(text) : 0);
}

static void wpe_clipboard_cykos_class_init(WPEClipboardCykOSClass* clipboardCykOSClass)
{
    WPEClipboardClass* clipboardClass = WPE_CLIPBOARD_CLASS(clipboardCykOSClass);
    clipboardClass->read = wpeClipboardCykOSRead;
    clipboardClass->changed = wpeClipboardCykOSChanged;
}

struct EventSource {
    GSource source;
    gpointer fdTag;
    WPEDisplayCykOS* display;
};

struct _WPEDisplayCykOSPrivate {
    cykwin_conn_t* connection;
    GRefPtr<GSource> eventSource;
    GRefPtr<WPEScreen> screen;
    GRefPtr<WPEClipboard> clipboard;
};
WEBKIT_DEFINE_FINAL_TYPE_WITH_CODE(WPEDisplayCykOS, wpe_display_cykos, WPE_TYPE_DISPLAY, WPEDisplay,
    wpeEnsureExtensionPointsRegistered();
    g_io_extension_point_implement(WPE_DISPLAY_EXTENSION_POINT_NAME, g_define_type_id, "cykos", 100))

static void connectionLost(WPEDisplayCykOS* display)
{
    auto* priv = display->priv;
    if (priv->eventSource) {
        g_source_destroy(priv->eventSource.get());
        priv->eventSource = nullptr;
    }
    GError* error = g_error_new_literal(WPE_DISPLAY_ERROR, WPE_DISPLAY_ERROR_CONNECTION_LOST, "The connection to the window server was lost");
    wpe_display_disconnected(WPE_DISPLAY(display), error);
    g_error_free(error);
}

static void dispatchEvent(WPEDisplayCykOS* display, const cykwin_event_t& event)
{
    if (event.type == CYKWIN_EVENT_CLIPBOARD_CHANGED) {
        if (display->priv->clipboard)
            clipboardOfferText(display->priv->clipboard.get());
        return;
    }
    if (!event.window)
        return;
    if (auto* toplevel = static_cast<WPEToplevelCykOS*>(cykwin_window_user_data(event.window)))
        wpeToplevelCykOSHandleEvent(toplevel, event);
}

// Events libcykwin has already read (while waiting for an answer, for
// example to a clipboard read) do not make the socket readable.
static gboolean eventsPending(GSource* base)
{
    auto* display = reinterpret_cast<EventSource*>(base)->display;
    return display->priv->connection && cykwin_pending(display->priv->connection);
}

static GSourceFuncs eventSourceFuncs = {
    // prepare
    [](GSource* base, gint* timeout) -> gboolean
    {
        *timeout = -1;
        return eventsPending(base);
    },
    // check
    [](GSource* base) -> gboolean
    {
        return eventsPending(base);
    },
    // dispatch
    [](GSource* base, GSourceFunc, gpointer) -> gboolean
    {
        auto* source = reinterpret_cast<EventSource*>(base);
        auto condition = g_source_query_unix_fd(base, source->fdTag);
        GRefPtr<WPEDisplayCykOS> display = source->display;
        if (condition & (G_IO_ERR | G_IO_HUP | G_IO_NVAL)) {
            connectionLost(display.get());
            return G_SOURCE_REMOVE;
        }

        // Drain everything that has arrived: libcykwin may have read more
        // than one event from the socket.
        cykwin_event_t event;
        while (true) {
            int result = cykwin_next_event(display->priv->connection, &event, 0);
            if (result < 0) {
                connectionLost(display.get());
                return G_SOURCE_REMOVE;
            }
            if (!result)
                break;
            dispatchEvent(display.get(), event);
            if (!display->priv->eventSource)
                return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
    },
    nullptr, // finalize
    nullptr, // closure_callback
    nullptr, // closure_marshall
};

static void wpeDisplayCykOSDispose(GObject* object)
{
    auto* priv = WPE_DISPLAY_CYKOS(object)->priv;
    if (priv->eventSource) {
        g_source_destroy(priv->eventSource.get());
        priv->eventSource = nullptr;
    }
    priv->screen = nullptr;
    priv->clipboard = nullptr;
    // Toplevels destroy their windows when they go; the connection must
    // outlive them, so it is closed in finalize.
    G_OBJECT_CLASS(wpe_display_cykos_parent_class)->dispose(object);
}

static void wpeDisplayCykOSFinalize(GObject* object)
{
    auto* priv = WPE_DISPLAY_CYKOS(object)->priv;
    g_clear_pointer(&priv->connection, cykwin_disconnect);
    G_OBJECT_CLASS(wpe_display_cykos_parent_class)->finalize(object);
}

static gboolean wpeDisplayCykOSConnect(WPEDisplay* display, GError** error)
{
    auto* priv = WPE_DISPLAY_CYKOS(display)->priv;
    if (priv->connection)
        return TRUE;

    const char* name = g_get_prgname();
    priv->connection = cykwin_connect(name ? name : "wpe");
    if (!priv->connection) {
        g_set_error_literal(error, WPE_DISPLAY_ERROR, WPE_DISPLAY_ERROR_CONNECTION_FAILED, "Can't connect to the cykws window server");
        return FALSE;
    }

    priv->eventSource = adoptGRef(g_source_new(&eventSourceFuncs, sizeof(EventSource)));
    auto* source = reinterpret_cast<EventSource*>(priv->eventSource.get());
    source->display = WPE_DISPLAY_CYKOS(display);
    source->fdTag = g_source_add_unix_fd(priv->eventSource.get(), cykwin_fd(priv->connection), static_cast<GIOCondition>(G_IO_IN | G_IO_ERR | G_IO_HUP));
    g_source_set_priority(priv->eventSource.get(), RunLoopSourcePriority::RunLoopDispatcher);
    g_source_set_name(priv->eventSource.get(), "WPE CykOS events");
    g_source_set_can_recurse(priv->eventSource.get(), TRUE);
    g_source_attach(priv->eventSource.get(), g_main_context_get_thread_default());

    priv->screen = adoptGRef(WPE_SCREEN(g_object_new(WPE_TYPE_SCREEN_CYKOS, "id", 1, nullptr)));
    wpe_screen_set_position(priv->screen.get(), 0, 0);
    wpe_screen_set_size(priv->screen.get(), cykwin_screen_width(priv->connection), cykwin_screen_height(priv->connection));
    wpe_screen_set_scale(priv->screen.get(), 1);
    wpe_screen_set_refresh_rate(priv->screen.get(), 60000);

    priv->clipboard = adoptGRef(WPE_CLIPBOARD(g_object_new(WPE_TYPE_CLIPBOARD_CYKOS, "display", display, nullptr)));
    clipboardOfferText(priv->clipboard.get());
    return TRUE;
}

static WPEClipboard* wpeDisplayCykOSGetClipboard(WPEDisplay* display)
{
    return WPE_DISPLAY_CYKOS(display)->priv->clipboard.get();
}

static WPEView* wpeDisplayCykOSCreateView(WPEDisplay* display)
{
    return WPE_VIEW(g_object_new(WPE_TYPE_VIEW_CYKOS, "display", display, nullptr));
}

static WPEToplevel* wpeDisplayCykOSCreateToplevel(WPEDisplay* display, guint maxViews)
{
    return wpe_toplevel_cykos_new(WPE_DISPLAY_CYKOS(display), maxViews);
}

// There is no GPU path to the window server, so WebKit renders with the CPU
// into shared-memory buffers.
static gpointer wpeDisplayCykOSGetEGLDisplay(WPEDisplay*, GError** error)
{
    g_set_error_literal(error, WPE_EGL_ERROR, WPE_EGL_ERROR_NOT_AVAILABLE, "Can't get EGL display: the CykOS platform presents shared-memory buffers");
    return nullptr;
}

static WPEKeymap* wpeDisplayCykOSGetKeymap(WPEDisplay*)
{
    return wpe_keymap_cykos_new();
}

static guint wpeDisplayCykOSGetNScreens(WPEDisplay* display)
{
    return WPE_DISPLAY_CYKOS(display)->priv->screen ? 1 : 0;
}

static WPEScreen* wpeDisplayCykOSGetScreen(WPEDisplay* display, guint index)
{
    auto* priv = WPE_DISPLAY_CYKOS(display)->priv;
    return index ? nullptr : priv->screen.get();
}

static void wpe_display_cykos_class_init(WPEDisplayCykOSClass* displayCykOSClass)
{
    GObjectClass* objectClass = G_OBJECT_CLASS(displayCykOSClass);
    objectClass->dispose = wpeDisplayCykOSDispose;
    objectClass->finalize = wpeDisplayCykOSFinalize;

    WPEDisplayClass* displayClass = WPE_DISPLAY_CLASS(displayCykOSClass);
    displayClass->connect = wpeDisplayCykOSConnect;
    displayClass->create_view = wpeDisplayCykOSCreateView;
    displayClass->create_toplevel = wpeDisplayCykOSCreateToplevel;
    displayClass->get_egl_display = wpeDisplayCykOSGetEGLDisplay;
    displayClass->get_keymap = wpeDisplayCykOSGetKeymap;
    displayClass->get_clipboard = wpeDisplayCykOSGetClipboard;
    displayClass->get_n_screens = wpeDisplayCykOSGetNScreens;
    displayClass->get_screen = wpeDisplayCykOSGetScreen;
}

cykwin_conn_t* wpeDisplayCykOSGetConnection(WPEDisplayCykOS* display)
{
    return display->priv->connection;
}

void wpeDisplayCykOSSetModifiers(WPEDisplayCykOS* display, WPEModifiers modifiers)
{
    auto* keymap = wpe_display_get_keymap(WPE_DISPLAY(display));
    if (WPE_IS_KEYMAP_CYKOS(keymap))
        wpe_keymap_cykos_set_modifiers(WPE_KEYMAP_CYKOS(keymap), modifiers);
}

/**
 * wpe_display_cykos_new:
 *
 * Create a new #WPEDisplayCykOS. Call wpe_display_connect() to connect it
 * to the cykws window server.
 *
 * Returns: (transfer full): a #WPEDisplay
 */
WPEDisplay* wpe_display_cykos_new(void)
{
    return WPE_DISPLAY(g_object_new(WPE_TYPE_DISPLAY_CYKOS, nullptr));
}
