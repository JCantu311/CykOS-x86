/*
 * CykOS platform for WPE: a view shows its frames in its toplevel's window.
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
#include "WPEViewCykOS.h"

#include "WPECykOSPrivate.h"
#include <cstring>
#include <wtf/glib/GRefPtr.h>
#include <wtf/glib/RunLoopSourcePriority.h>
#include <wtf/glib/WTFGType.h>

// A frame is copied into the window when it arrives, so its buffer is free
// again at once. WebKit is told the frame was shown, and the buffer released,
// from the main loop at most 60 times a second.
struct _WPEViewCykOSPrivate {
    GRefPtr<WPEBuffer> shownBuffer;
    GRefPtr<GSource> frameSource;
    gint64 lastFrameTime;
};
WEBKIT_DEFINE_FINAL_TYPE(WPEViewCykOS, wpe_view_cykos, WPE_TYPE_VIEW, WPEView)

static GSourceFuncs frameSourceFuncs = {
    nullptr, // prepare
    nullptr, // check
    // dispatch
    [](GSource* source, GSourceFunc callback, gpointer userData) -> gboolean
    {
        if (g_source_get_ready_time(source) == -1)
            return G_SOURCE_CONTINUE;
        g_source_set_ready_time(source, -1);
        return callback(userData);
    },
    nullptr, // finalize
    nullptr, // closure_callback
    nullptr, // closure_marshall
};

static void toplevelChanged(WPEView* view, GParamSpec*, gpointer)
{
    auto* toplevel = wpe_view_get_toplevel(view);
    if (!toplevel) {
        wpe_view_focus_out(view);
        wpe_view_unmap(view);
        return;
    }

    int width;
    int height;
    wpeToplevelCykOSGetViewSize(WPE_TOPLEVEL_CYKOS(toplevel), &width, &height);
    if (width > 0 && height > 0)
        wpe_view_resized(view, width, height);
    // Mapping (when the view is visible) shows it: see mappedChanged.
    wpe_view_map(view);
}

static void mappedChanged(WPEView* view, GParamSpec*, gpointer)
{
    auto* toplevel = wpe_view_get_toplevel(view);
    if (toplevel && WPE_IS_TOPLEVEL_CYKOS(toplevel))
        wpeToplevelCykOSViewMappedChanged(WPE_TOPLEVEL_CYKOS(toplevel), view);
}

static void wpeViewCykOSConstructed(GObject* object)
{
    G_OBJECT_CLASS(wpe_view_cykos_parent_class)->constructed(object);

    auto* view = WPE_VIEW(object);
    g_signal_connect(view, "notify::toplevel", G_CALLBACK(toplevelChanged), nullptr);
    g_signal_connect(view, "notify::mapped", G_CALLBACK(mappedChanged), nullptr);

    auto* priv = WPE_VIEW_CYKOS(view)->priv;
    priv->frameSource = adoptGRef(g_source_new(&frameSourceFuncs, sizeof(GSource)));
    g_source_set_priority(priv->frameSource.get(), RunLoopSourcePriority::RunLoopTimer);
    g_source_set_name(priv->frameSource.get(), "WPE CykOS frame timer");
    g_source_set_callback(priv->frameSource.get(), [](gpointer userData) -> gboolean {
        auto* view = WPE_VIEW(userData);
        auto* priv = WPE_VIEW_CYKOS(view)->priv;
        if (auto buffer = WTF::move(priv->shownBuffer)) {
            wpe_view_buffer_rendered(view, buffer.get());
            wpe_view_buffer_released(view, buffer.get());
        }
        if (g_source_is_destroyed(priv->frameSource.get()))
            return G_SOURCE_REMOVE;
        return G_SOURCE_CONTINUE;
    }, object, nullptr);
    g_source_attach(priv->frameSource.get(), g_main_context_get_thread_default());
    g_source_set_ready_time(priv->frameSource.get(), -1);
}

static void wpeViewCykOSDispose(GObject* object)
{
    auto* priv = WPE_VIEW_CYKOS(object)->priv;
    if (priv->frameSource) {
        g_source_destroy(priv->frameSource.get());
        priv->frameSource = nullptr;
    }
    priv->shownBuffer = nullptr;
    G_OBJECT_CLASS(wpe_view_cykos_parent_class)->dispose(object);
}

static gboolean wpeViewCykOSRenderBuffer(WPEView* view, WPEBuffer* buffer, const WPERectangle* damageRects, guint damageCount, GError** error)
{
    auto* toplevel = wpe_view_get_toplevel(view);
    if (!toplevel) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "The view is not in a toplevel");
        return FALSE;
    }
    if (!wpeToplevelCykOSPresent(WPE_TOPLEVEL_CYKOS(toplevel), view, buffer, damageRects, damageCount, error))
        return FALSE;

    auto* priv = WPE_VIEW_CYKOS(view)->priv;
    // A frame not yet reported is overtaken by this one: report it now.
    if (auto previous = WTF::move(priv->shownBuffer)) {
        wpe_view_buffer_rendered(view, previous.get());
        wpe_view_buffer_released(view, previous.get());
    }
    priv->shownBuffer = buffer;

    auto now = g_get_monotonic_time();
    auto next = priv->lastFrameTime + (G_USEC_PER_SEC / 60);
    priv->lastFrameTime = now;
    g_source_set_ready_time(priv->frameSource.get(), next <= now ? 0 : next);
    return TRUE;
}

static void wpeViewCykOSSetCursorFromName(WPEView* view, const char* name)
{
    struct CursorName {
        const char* name;
        int cursor;
    };
    static const CursorName cursors[] = {
        { "default", CYKWIN_CURSOR_ARROW },
        { "text", CYKWIN_CURSOR_TEXT },
        { "vertical-text", CYKWIN_CURSOR_TEXT },
        { "pointer", CYKWIN_CURSOR_HAND },
        { "ew-resize", CYKWIN_CURSOR_RESIZE_H },
        { "col-resize", CYKWIN_CURSOR_RESIZE_H },
        { "e-resize", CYKWIN_CURSOR_RESIZE_H },
        { "w-resize", CYKWIN_CURSOR_RESIZE_H },
        { "ns-resize", CYKWIN_CURSOR_RESIZE_V },
        { "row-resize", CYKWIN_CURSOR_RESIZE_V },
        { "n-resize", CYKWIN_CURSOR_RESIZE_V },
        { "s-resize", CYKWIN_CURSOR_RESIZE_V },
        { "nwse-resize", CYKWIN_CURSOR_RESIZE_NWSE },
        { "nw-resize", CYKWIN_CURSOR_RESIZE_NWSE },
        { "se-resize", CYKWIN_CURSOR_RESIZE_NWSE },
        { "nesw-resize", CYKWIN_CURSOR_RESIZE_NESW },
        { "ne-resize", CYKWIN_CURSOR_RESIZE_NESW },
        { "sw-resize", CYKWIN_CURSOR_RESIZE_NESW },
        { "none", CYKWIN_CURSOR_HIDDEN },
    };

    auto* toplevel = wpe_view_get_toplevel(view);
    if (!toplevel)
        return;
    int cursor = CYKWIN_CURSOR_ARROW;
    for (const auto& entry : cursors) {
        if (name && !strcmp(name, entry.name)) {
            cursor = entry.cursor;
            break;
        }
    }
    wpeToplevelCykOSSetCursor(WPE_TOPLEVEL_CYKOS(toplevel), cursor);
}

static void wpe_view_cykos_class_init(WPEViewCykOSClass* viewCykOSClass)
{
    GObjectClass* objectClass = G_OBJECT_CLASS(viewCykOSClass);
    objectClass->constructed = wpeViewCykOSConstructed;
    objectClass->dispose = wpeViewCykOSDispose;

    WPEViewClass* viewClass = WPE_VIEW_CLASS(viewCykOSClass);
    viewClass->render_buffer = wpeViewCykOSRenderBuffer;
    viewClass->set_cursor_from_name = wpeViewCykOSSetCursorFromName;
}
