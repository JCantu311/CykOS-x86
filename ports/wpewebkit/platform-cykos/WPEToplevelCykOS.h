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

#ifndef WPEToplevelCykOS_h
#define WPEToplevelCykOS_h

#if !defined(__WPE_CYKOS_H_INSIDE__) && !defined(BUILDING_WEBKIT)
#error "Only <wpe/cykos/wpe-cykos.h> can be included directly."
#endif

#include <glib-object.h>
#include <wpe/wpe-platform.h>
#include <wpe/cykos/WPEDisplayCykOS.h>
#include <cykwin.h>

G_BEGIN_DECLS

#define WPE_TYPE_TOPLEVEL_CYKOS (wpe_toplevel_cykos_get_type())
WPE_API G_DECLARE_FINAL_TYPE (WPEToplevelCykOS, wpe_toplevel_cykos, WPE, TOPLEVEL_CYKOS, WPEToplevel)

WPE_API WPEToplevel *wpe_toplevel_cykos_new (WPEDisplayCykOS *display,
                                            guint            max_views);

/**
 * WPEToplevelCykOSChrome:
 * @draw: draws the strip into @surface, a view of the window's surface as
 *   wide as the window and as tall as the strip
 * @event: an input event for the strip. It gets every key event first,
 *   pointer events inside the strip (coordinates relative to it) and button
 *   presses in the web view below (with y at or past the strip's height),
 *   so the program can move its keyboard focus. Returns %TRUE when the
 *   strip used a key or pointer event; other events go to the web view.
 *
 * The program's own strip at the top of a toplevel's window (a toolbar);
 * the web view fills the rest of the window.
 */
typedef struct {
    void     (*draw)  (gfx_surface_t *surface, gpointer user_data);
    gboolean (*event) (const cykwin_event_t *event, gpointer user_data);
} WPEToplevelCykOSChrome;

WPE_API void wpe_toplevel_cykos_set_chrome    (WPEToplevelCykOS             *toplevel,
                                               int                           height,
                                               const WPEToplevelCykOSChrome *chrome,
                                               gpointer                      user_data);
WPE_API void wpe_toplevel_cykos_redraw_chrome (WPEToplevelCykOS             *toplevel);

G_END_DECLS

#endif /* WPEToplevelCykOS_h */
