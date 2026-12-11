/*
 * CykOS platform for WPE: what the display, toplevel and view share.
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

#pragma once

#include "WPEDisplayCykOS.h"
#include "WPEToplevelCykOS.h"
#include <cykwin.h>

cykwin_conn_t* wpeDisplayCykOSGetConnection(WPEDisplayCykOS*);
// The modifiers of the last input event, for WPEKeymap's get_modifiers.
void wpeDisplayCykOSSetModifiers(WPEDisplayCykOS*, WPEModifiers);

// Routes an event for the toplevel's window to it and its view.
void wpeToplevelCykOSHandleEvent(WPEToplevelCykOS*, const cykwin_event_t&);
// Copies a view's frame into the window and shows it, or keeps it for later
// when another view is shown.
gboolean wpeToplevelCykOSPresent(WPEToplevelCykOS*, WPEView*, WPEBuffer*, const WPERectangle* damageRects, guint damageCount, GError**);
void wpeToplevelCykOSSetCursor(WPEToplevelCykOS*, int cursor);
// The size of the toplevel's views: the window without the chrome strip.
void wpeToplevelCykOSGetViewSize(WPEToplevelCykOS*, int* width, int* height);
// A view of the toplevel was mapped or unmapped: the window shows the
// mapped view (a program with tabs hides the others).
void wpeToplevelCykOSViewMappedChanged(WPEToplevelCykOS*, WPEView*);
