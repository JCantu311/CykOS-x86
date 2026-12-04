/* cykws keyboard layout: key codes to characters (US). */
#include "server.h"

/* Plain and shifted characters for codes 0-58. */
static const char PLAIN[] = "\0\033" "1234567890-=" "\b\t" "qwertyuiop[]" "\r\0" "asdfghjkl;'`" "\0\\" "zxcvbnm,./"
                            "\0*\0 ";
static const char SHIFTED[] = "\0\033" "!@#$%^&*()_+" "\b\t" "QWERTYUIOP{}" "\r\0" "ASDFGHJKL:\"~" "\0|" "ZXCVBNM<>?"
                              "\0*\0 ";

static int is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

uint32_t keymap_codepoint(unsigned int code, unsigned int mods) {
    int shift = (mods & CYK_MOD_SHIFT) != 0;
    if (code < sizeof(PLAIN) - 1) {
        char plain = PLAIN[code];
        if (!plain) return 0;
        /* Caps Lock shifts letters only. */
        int upper = shift ^ ((mods & CYK_MOD_CAPSLOCK) && is_letter(plain));
        return (unsigned char)(upper ? SHIFTED[code] : plain);
    }
    if (mods & CYK_MOD_NUMLOCK) {
        switch (code) {
        case CYK_KEY_KP7: return '7';
        case CYK_KEY_KP8: return '8';
        case CYK_KEY_KP9: return '9';
        case CYK_KEY_KP4: return '4';
        case CYK_KEY_KP5: return '5';
        case CYK_KEY_KP6: return '6';
        case CYK_KEY_KP1: return '1';
        case CYK_KEY_KP2: return '2';
        case CYK_KEY_KP3: return '3';
        case CYK_KEY_KP0: return '0';
        case CYK_KEY_KPDOT: return '.';
        }
    }
    switch (code) {
    case CYK_KEY_KPMINUS: return '-';
    case CYK_KEY_KPPLUS: return '+';
    case CYK_KEY_KPSLASH: return '/';
    case CYK_KEY_KPENTER: return '\r';
    case CYK_KEY_102ND: return shift ? '|' : '\\';
    }
    return 0;
}
