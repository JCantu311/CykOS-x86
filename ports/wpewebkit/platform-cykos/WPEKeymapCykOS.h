/*
 * CykOS platform for WPE: the keymap.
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

#ifndef WPEKeymapCykOS_h
#define WPEKeymapCykOS_h

#include <glib-object.h>
#include <wpe/wpe-platform.h>

G_BEGIN_DECLS

/* Keycodes are CykOS key codes (Linux evdev numbering) plus 8, as in XKB.
 * The symbols are those of the US layout; characters typed through other
 * layouts arrive with the key event's code point instead. */
#define WPE_TYPE_KEYMAP_CYKOS (wpe_keymap_cykos_get_type())
G_DECLARE_FINAL_TYPE (WPEKeymapCykOS, wpe_keymap_cykos, WPE, KEYMAP_CYKOS, WPEKeymap)

WPEKeymap *wpe_keymap_cykos_new           (void);
void       wpe_keymap_cykos_set_modifiers (WPEKeymapCykOS *keymap,
                                           WPEModifiers    modifiers);

G_END_DECLS

#endif /* WPEKeymapCykOS_h */
