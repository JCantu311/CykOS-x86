/* CykOS input events: the records read from /dev/input.
 *
 * Opening /dev/input grabs the keyboard and mouse for the calling process (a
 * display server): only one descriptor may be open at a time (others get
 * EBUSY), key presses stop reaching the console, and Ctrl+C becomes an
 * ordinary key. Ctrl+Alt+Backspace always ends the grab and stops the
 * foreground program.
 *
 * read() returns whole events; it blocks until at least one is available
 * unless the descriptor has O_NONBLOCK (then -EAGAIN). poll() reports POLLIN
 * while events are waiting. After the grab was ended from outside the
 * descriptor reads -EIO and polls POLLERR.
 *
 * Key and button codes follow the Linux input numbering. */
#ifndef CYKOS_INPUT_H
#define CYKOS_INPUT_H

#ifdef __cplusplus
extern "C" {
#endif

#define CYK_INPUT_DEVICE "/dev/input"

typedef struct {
    unsigned int time_ms;     /* milliseconds since boot */
    unsigned short type;      /* CYK_EV_* */
    unsigned short code;      /* CYK_KEY_* / CYK_BTN_* */
    int value;                /* KEY, BUTTON: 0 release, 1 press, 2 auto-repeat;
                                 WHEEL: steps, negative = up/away from the user */
    short x, y;               /* pointer position after this event */
    short dx, dy;             /* MOTION: movement, y grows downwards */
    unsigned int modifiers;   /* CYK_MOD_* after this event */
} cyk_input_event_t;

#define CYK_EV_KEY     1
#define CYK_EV_MOTION  2
#define CYK_EV_BUTTON  3
#define CYK_EV_WHEEL   4

#define CYK_MOD_SHIFT     0x0001u
#define CYK_MOD_CTRL      0x0002u
#define CYK_MOD_ALT       0x0004u   /* left Alt */
#define CYK_MOD_ALTGR     0x0008u   /* right Alt */
#define CYK_MOD_META      0x0010u   /* Windows/Super key */
#define CYK_MOD_CAPSLOCK  0x0100u   /* lock states */
#define CYK_MOD_NUMLOCK   0x0200u
#define CYK_MOD_BUTTON_LEFT   0x1000u   /* mouse buttons held */
#define CYK_MOD_BUTTON_RIGHT  0x2000u
#define CYK_MOD_BUTTON_MIDDLE 0x4000u

#define CYK_BTN_LEFT   0x110
#define CYK_BTN_RIGHT  0x111
#define CYK_BTN_MIDDLE 0x112

#define CYK_KEY_ESC 1
#define CYK_KEY_1 2
#define CYK_KEY_2 3
#define CYK_KEY_3 4
#define CYK_KEY_4 5
#define CYK_KEY_5 6
#define CYK_KEY_6 7
#define CYK_KEY_7 8
#define CYK_KEY_8 9
#define CYK_KEY_9 10
#define CYK_KEY_0 11
#define CYK_KEY_MINUS 12
#define CYK_KEY_EQUAL 13
#define CYK_KEY_BACKSPACE 14
#define CYK_KEY_TAB 15
#define CYK_KEY_Q 16
#define CYK_KEY_W 17
#define CYK_KEY_E 18
#define CYK_KEY_R 19
#define CYK_KEY_T 20
#define CYK_KEY_Y 21
#define CYK_KEY_U 22
#define CYK_KEY_I 23
#define CYK_KEY_O 24
#define CYK_KEY_P 25
#define CYK_KEY_LEFTBRACE 26
#define CYK_KEY_RIGHTBRACE 27
#define CYK_KEY_ENTER 28
#define CYK_KEY_LEFTCTRL 29
#define CYK_KEY_A 30
#define CYK_KEY_S 31
#define CYK_KEY_D 32
#define CYK_KEY_F 33
#define CYK_KEY_G 34
#define CYK_KEY_H 35
#define CYK_KEY_J 36
#define CYK_KEY_K 37
#define CYK_KEY_L 38
#define CYK_KEY_SEMICOLON 39
#define CYK_KEY_APOSTROPHE 40
#define CYK_KEY_GRAVE 41
#define CYK_KEY_LEFTSHIFT 42
#define CYK_KEY_BACKSLASH 43
#define CYK_KEY_Z 44
#define CYK_KEY_X 45
#define CYK_KEY_C 46
#define CYK_KEY_V 47
#define CYK_KEY_B 48
#define CYK_KEY_N 49
#define CYK_KEY_M 50
#define CYK_KEY_COMMA 51
#define CYK_KEY_DOT 52
#define CYK_KEY_SLASH 53
#define CYK_KEY_RIGHTSHIFT 54
#define CYK_KEY_KPASTERISK 55
#define CYK_KEY_LEFTALT 56
#define CYK_KEY_SPACE 57
#define CYK_KEY_CAPSLOCK 58
#define CYK_KEY_F1 59
#define CYK_KEY_F2 60
#define CYK_KEY_F3 61
#define CYK_KEY_F4 62
#define CYK_KEY_F5 63
#define CYK_KEY_F6 64
#define CYK_KEY_F7 65
#define CYK_KEY_F8 66
#define CYK_KEY_F9 67
#define CYK_KEY_F10 68
#define CYK_KEY_NUMLOCK 69
#define CYK_KEY_SCROLLLOCK 70
#define CYK_KEY_KP7 71
#define CYK_KEY_KP8 72
#define CYK_KEY_KP9 73
#define CYK_KEY_KPMINUS 74
#define CYK_KEY_KP4 75
#define CYK_KEY_KP5 76
#define CYK_KEY_KP6 77
#define CYK_KEY_KPPLUS 78
#define CYK_KEY_KP1 79
#define CYK_KEY_KP2 80
#define CYK_KEY_KP3 81
#define CYK_KEY_KP0 82
#define CYK_KEY_KPDOT 83
#define CYK_KEY_102ND 86
#define CYK_KEY_F11 87
#define CYK_KEY_F12 88
#define CYK_KEY_KPENTER 96
#define CYK_KEY_RIGHTCTRL 97
#define CYK_KEY_KPSLASH 98
#define CYK_KEY_SYSRQ 99
#define CYK_KEY_RIGHTALT 100
#define CYK_KEY_HOME 102
#define CYK_KEY_UP 103
#define CYK_KEY_PAGEUP 104
#define CYK_KEY_LEFT 105
#define CYK_KEY_RIGHT 106
#define CYK_KEY_END 107
#define CYK_KEY_DOWN 108
#define CYK_KEY_PAGEDOWN 109
#define CYK_KEY_INSERT 110
#define CYK_KEY_DELETE 111
#define CYK_KEY_MUTE 113
#define CYK_KEY_VOLUMEDOWN 114
#define CYK_KEY_VOLUMEUP 115
#define CYK_KEY_POWER 116
#define CYK_KEY_PAUSE 119
#define CYK_KEY_LEFTMETA 125
#define CYK_KEY_RIGHTMETA 126
#define CYK_KEY_COMPOSE 127
#define CYK_KEY_SLEEP 142
#define CYK_KEY_WAKEUP 143
#define CYK_KEY_NEXTSONG 163
#define CYK_KEY_PLAYPAUSE 164
#define CYK_KEY_PREVIOUSSONG 165
#define CYK_KEY_STOPCD 166
#define CYK_KEY_MAX 255

#ifdef __cplusplus
}
#endif

#endif
