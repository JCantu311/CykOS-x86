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

#include "config.h"
#include "WPEKeymapCykOS.h"

#include <wtf/glib/WTFGType.h>

namespace {

struct KeyEntry {
    guint code; // CykOS (evdev) key code
    guint normal; // level 0
    guint shifted; // level 1
};

// The US layout. Keys without a shifted symbol repeat the normal one.
constexpr KeyEntry keyTable[] = {
    { 1, WPE_KEY_Escape, WPE_KEY_Escape },
    { 2, WPE_KEY_1, WPE_KEY_exclam }, { 3, WPE_KEY_2, WPE_KEY_at }, { 4, WPE_KEY_3, WPE_KEY_numbersign },
    { 5, WPE_KEY_4, WPE_KEY_dollar }, { 6, WPE_KEY_5, WPE_KEY_percent }, { 7, WPE_KEY_6, WPE_KEY_asciicircum },
    { 8, WPE_KEY_7, WPE_KEY_ampersand }, { 9, WPE_KEY_8, WPE_KEY_asterisk }, { 10, WPE_KEY_9, WPE_KEY_parenleft },
    { 11, WPE_KEY_0, WPE_KEY_parenright }, { 12, WPE_KEY_minus, WPE_KEY_underscore }, { 13, WPE_KEY_equal, WPE_KEY_plus },
    { 14, WPE_KEY_BackSpace, WPE_KEY_BackSpace }, { 15, WPE_KEY_Tab, WPE_KEY_ISO_Left_Tab },
    { 16, WPE_KEY_q, WPE_KEY_Q }, { 17, WPE_KEY_w, WPE_KEY_W }, { 18, WPE_KEY_e, WPE_KEY_E }, { 19, WPE_KEY_r, WPE_KEY_R },
    { 20, WPE_KEY_t, WPE_KEY_T }, { 21, WPE_KEY_y, WPE_KEY_Y }, { 22, WPE_KEY_u, WPE_KEY_U }, { 23, WPE_KEY_i, WPE_KEY_I },
    { 24, WPE_KEY_o, WPE_KEY_O }, { 25, WPE_KEY_p, WPE_KEY_P }, { 26, WPE_KEY_bracketleft, WPE_KEY_braceleft },
    { 27, WPE_KEY_bracketright, WPE_KEY_braceright }, { 28, WPE_KEY_Return, WPE_KEY_Return },
    { 29, WPE_KEY_Control_L, WPE_KEY_Control_L },
    { 30, WPE_KEY_a, WPE_KEY_A }, { 31, WPE_KEY_s, WPE_KEY_S }, { 32, WPE_KEY_d, WPE_KEY_D }, { 33, WPE_KEY_f, WPE_KEY_F },
    { 34, WPE_KEY_g, WPE_KEY_G }, { 35, WPE_KEY_h, WPE_KEY_H }, { 36, WPE_KEY_j, WPE_KEY_J }, { 37, WPE_KEY_k, WPE_KEY_K },
    { 38, WPE_KEY_l, WPE_KEY_L }, { 39, WPE_KEY_semicolon, WPE_KEY_colon }, { 40, WPE_KEY_apostrophe, WPE_KEY_quotedbl },
    { 41, WPE_KEY_grave, WPE_KEY_asciitilde }, { 42, WPE_KEY_Shift_L, WPE_KEY_Shift_L },
    { 43, WPE_KEY_backslash, WPE_KEY_bar },
    { 44, WPE_KEY_z, WPE_KEY_Z }, { 45, WPE_KEY_x, WPE_KEY_X }, { 46, WPE_KEY_c, WPE_KEY_C }, { 47, WPE_KEY_v, WPE_KEY_V },
    { 48, WPE_KEY_b, WPE_KEY_B }, { 49, WPE_KEY_n, WPE_KEY_N }, { 50, WPE_KEY_m, WPE_KEY_M },
    { 51, WPE_KEY_comma, WPE_KEY_less }, { 52, WPE_KEY_period, WPE_KEY_greater }, { 53, WPE_KEY_slash, WPE_KEY_question },
    { 54, WPE_KEY_Shift_R, WPE_KEY_Shift_R }, { 55, WPE_KEY_KP_Multiply, WPE_KEY_KP_Multiply },
    { 56, WPE_KEY_Alt_L, WPE_KEY_Alt_L }, { 57, WPE_KEY_space, WPE_KEY_space }, { 58, WPE_KEY_Caps_Lock, WPE_KEY_Caps_Lock },
    { 59, WPE_KEY_F1, WPE_KEY_F1 }, { 60, WPE_KEY_F2, WPE_KEY_F2 }, { 61, WPE_KEY_F3, WPE_KEY_F3 }, { 62, WPE_KEY_F4, WPE_KEY_F4 },
    { 63, WPE_KEY_F5, WPE_KEY_F5 }, { 64, WPE_KEY_F6, WPE_KEY_F6 }, { 65, WPE_KEY_F7, WPE_KEY_F7 }, { 66, WPE_KEY_F8, WPE_KEY_F8 },
    { 67, WPE_KEY_F9, WPE_KEY_F9 }, { 68, WPE_KEY_F10, WPE_KEY_F10 }, { 69, WPE_KEY_Num_Lock, WPE_KEY_Num_Lock },
    { 70, WPE_KEY_Scroll_Lock, WPE_KEY_Scroll_Lock },
    { 71, WPE_KEY_KP_Home, WPE_KEY_KP_7 }, { 72, WPE_KEY_KP_Up, WPE_KEY_KP_8 }, { 73, WPE_KEY_KP_Page_Up, WPE_KEY_KP_9 },
    { 74, WPE_KEY_KP_Subtract, WPE_KEY_KP_Subtract }, { 75, WPE_KEY_KP_Left, WPE_KEY_KP_4 }, { 76, WPE_KEY_KP_Begin, WPE_KEY_KP_5 },
    { 77, WPE_KEY_KP_Right, WPE_KEY_KP_6 }, { 78, WPE_KEY_KP_Add, WPE_KEY_KP_Add }, { 79, WPE_KEY_KP_End, WPE_KEY_KP_1 },
    { 80, WPE_KEY_KP_Down, WPE_KEY_KP_2 }, { 81, WPE_KEY_KP_Page_Down, WPE_KEY_KP_3 }, { 82, WPE_KEY_KP_Insert, WPE_KEY_KP_0 },
    { 83, WPE_KEY_KP_Delete, WPE_KEY_KP_Decimal }, { 86, WPE_KEY_less, WPE_KEY_greater },
    { 87, WPE_KEY_F11, WPE_KEY_F11 }, { 88, WPE_KEY_F12, WPE_KEY_F12 },
    { 96, WPE_KEY_KP_Enter, WPE_KEY_KP_Enter }, { 97, WPE_KEY_Control_R, WPE_KEY_Control_R },
    { 98, WPE_KEY_KP_Divide, WPE_KEY_KP_Divide }, { 99, WPE_KEY_Print, WPE_KEY_Print },
    { 100, WPE_KEY_ISO_Level3_Shift, WPE_KEY_ISO_Level3_Shift },
    { 102, WPE_KEY_Home, WPE_KEY_Home }, { 103, WPE_KEY_Up, WPE_KEY_Up }, { 104, WPE_KEY_Page_Up, WPE_KEY_Page_Up },
    { 105, WPE_KEY_Left, WPE_KEY_Left }, { 106, WPE_KEY_Right, WPE_KEY_Right }, { 107, WPE_KEY_End, WPE_KEY_End },
    { 108, WPE_KEY_Down, WPE_KEY_Down }, { 109, WPE_KEY_Page_Down, WPE_KEY_Page_Down },
    { 110, WPE_KEY_Insert, WPE_KEY_Insert }, { 111, WPE_KEY_Delete, WPE_KEY_Delete },
    { 113, WPE_KEY_AudioMute, WPE_KEY_AudioMute }, { 114, WPE_KEY_AudioLowerVolume, WPE_KEY_AudioLowerVolume },
    { 115, WPE_KEY_AudioRaiseVolume, WPE_KEY_AudioRaiseVolume }, { 119, WPE_KEY_Pause, WPE_KEY_Pause },
    { 125, WPE_KEY_Super_L, WPE_KEY_Super_L }, { 126, WPE_KEY_Super_R, WPE_KEY_Super_R }, { 127, WPE_KEY_Menu, WPE_KEY_Menu },
};

constexpr guint keycodeOffset = 8;

const KeyEntry* entryForKeycode(guint keycode)
{
    if (keycode < keycodeOffset)
        return nullptr;
    guint code = keycode - keycodeOffset;
    for (const auto& entry : keyTable) {
        if (entry.code == code)
            return &entry;
    }
    return nullptr;
}

bool isLetter(guint keyval)
{
    return keyval >= WPE_KEY_a && keyval <= WPE_KEY_z;
}

} // namespace

struct _WPEKeymapCykOSPrivate {
    WPEModifiers modifiers;
};
WEBKIT_DEFINE_FINAL_TYPE(WPEKeymapCykOS, wpe_keymap_cykos, WPE_TYPE_KEYMAP, WPEKeymap)

static gboolean wpeKeymapCykOSGetEntriesForKeyval(WPEKeymap*, guint keyval, WPEKeymapEntry** entries, guint* entriesCount)
{
    GArray* array = g_array_new(FALSE, FALSE, sizeof(WPEKeymapEntry));
    for (const auto& entry : keyTable) {
        if (entry.normal == keyval) {
            WPEKeymapEntry match = { entry.code + keycodeOffset, 0, 0 };
            g_array_append_val(array, match);
        }
        if (entry.shifted == keyval && entry.shifted != entry.normal) {
            WPEKeymapEntry match = { entry.code + keycodeOffset, 0, 1 };
            g_array_append_val(array, match);
        }
    }

    if (!array->len) {
        g_array_free(array, TRUE);
        return FALSE;
    }
    *entriesCount = array->len;
    *entries = reinterpret_cast<WPEKeymapEntry*>(g_array_free(array, FALSE));
    return TRUE;
}

static gboolean wpeKeymapCykOSTranslateKeyboardState(WPEKeymap*, guint keycode, WPEModifiers modifiers, int, guint* keyval, int* effectiveGroup, int* level, WPEModifiers* consumedModifiers)
{
    const auto* entry = entryForKeycode(keycode);
    if (!entry)
        return FALSE;

    // Shift selects level 1, and Caps Lock inverts it for letters. Num Lock
    // is not modelled: the keypad gives digits at level 1 (with Shift).
    bool shift = modifiers & WPE_MODIFIER_KEYBOARD_SHIFT;
    if (isLetter(entry->normal) && (modifiers & WPE_MODIFIER_KEYBOARD_CAPS_LOCK))
        shift = !shift;
    bool hasLevel1 = entry->shifted != entry->normal;
    int chosenLevel = shift && hasLevel1 ? 1 : 0;

    if (keyval)
        *keyval = chosenLevel ? entry->shifted : entry->normal;
    if (effectiveGroup)
        *effectiveGroup = 0;
    if (level)
        *level = chosenLevel;
    if (consumedModifiers) {
        unsigned consumed = 0;
        if (hasLevel1)
            consumed |= WPE_MODIFIER_KEYBOARD_SHIFT;
        if (isLetter(entry->normal))
            consumed |= WPE_MODIFIER_KEYBOARD_CAPS_LOCK;
        *consumedModifiers = static_cast<WPEModifiers>(consumed & modifiers);
    }
    return TRUE;
}

static WPEModifiers wpeKeymapCykOSGetModifiers(WPEKeymap* keymap)
{
    return WPE_KEYMAP_CYKOS(keymap)->priv->modifiers;
}

static void wpe_keymap_cykos_class_init(WPEKeymapCykOSClass* keymapCykOSClass)
{
    WPEKeymapClass* keymapClass = WPE_KEYMAP_CLASS(keymapCykOSClass);
    keymapClass->get_entries_for_keyval = wpeKeymapCykOSGetEntriesForKeyval;
    keymapClass->translate_keyboard_state = wpeKeymapCykOSTranslateKeyboardState;
    keymapClass->get_modifiers = wpeKeymapCykOSGetModifiers;
}

WPEKeymap* wpe_keymap_cykos_new()
{
    return WPE_KEYMAP(g_object_new(WPE_TYPE_KEYMAP_CYKOS, nullptr));
}

void wpe_keymap_cykos_set_modifiers(WPEKeymapCykOS* keymap, WPEModifiers modifiers)
{
    keymap->priv->modifiers = modifiers;
}
