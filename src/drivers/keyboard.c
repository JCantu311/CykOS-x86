#include "module.h"
#include "cykastd.h"

/*
 * PS/2 keyboard driver (scan code set 1, US layout).
 *
 * Raw scancodes come from the kernel's IRQ1 queue (or controller polling).
 * They are decoded into key-down events that carry the modifier state at the
 * time of the press, and queued. Consumers either take full events
 * (try_get_key: modifiers + key) or plain characters (get_char/try_get_char).
 *
 * Modifiers: left/right Shift, Ctrl, Alt (right Alt = AltGr) and GUI keys are
 * tracked separately; Caps Lock, Num Lock and Scroll Lock toggle and drive the
 * keyboard LEDs.
 */

#define KBD_DATA_PORT       0x60
#define KBD_STATUS_PORT     0x64
#define KEY_SHIFT_EVENT     0x8A
#define KBD_REPEAT_DELAY_MS 500u
#define KBD_REPEAT_RATE_MS   40u
#define KBD_TYPEMATIC_500MS_15CPS 0x28u
#define KEY_QUEUE_SIZE      64u

static inline unsigned char kbd_inb(unsigned short port) {
    unsigned char result;
    asm volatile("inb %1, %0" : "=a"(result) : "Nd"(port));
    return result;
}

static inline void kbd_outb(unsigned short port, unsigned char data) {
    asm volatile("outb %0, %1" :: "a"(data), "Nd"(port));
}

static inline unsigned int kbd_irq_save(void) {
    unsigned int flags;
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void kbd_irq_restore(unsigned int flags) {
    if (flags & 0x200u) asm volatile("sti" ::: "memory");
}

static int kbd_wait_input_empty(void) {
    for (unsigned int i = 0; i < 100000; ++i)
        if ((kbd_inb(KBD_STATUS_PORT) & 0x02u) == 0) return 0;
    return -1;
}

static int kbd_wait_output_full(unsigned char* value) {
    for (unsigned int i = 0; i < 100000; ++i) {
        unsigned char status = kbd_inb(KBD_STATUS_PORT);
        if (status & 0x01u) {
            *value = kbd_inb(KBD_DATA_PORT);
            if (status & 0x20u) {               /* mouse (AUX) data, not a reply */
                mouse_irq_inject_byte(*value);
                continue;
            }
            return 0;
        }
    }
    return -1;
}

static int kbd_write_command(unsigned char value) {
    if (kbd_wait_input_empty() != 0) return -1;
    kbd_outb(KBD_STATUS_PORT, value);
    return 0;
}

static int kbd_write_data(unsigned char value) {
    if (kbd_wait_input_empty() != 0) return -1;
    kbd_outb(KBD_DATA_PORT, value);
    return 0;
}

/* Sends one byte to the keyboard and waits for its ACK. Key data that arrives
 * in between is handed back to the kernel queue instead of being lost. */
static int kbd_send_with_ack(unsigned char value) {
    for (unsigned int attempt = 0; attempt < 3; ++attempt) {
        if (kbd_write_data(value) != 0) return -1;
        for (unsigned int extra = 0; extra < 16u; ++extra) {
            unsigned char response;
            if (kbd_wait_output_full(&response) != 0) return -1;
            if (response == 0xFA) return 0;
            if (response == 0xFE) break; /* resend */
            keyboard_irq_inject_scancode(response);
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

static unsigned int g_mods;      /* held KBD_MOD_* bits (Shift/Ctrl/Alt/GUI) */
static unsigned int g_locks;     /* KBD_MOD_CAPS | KBD_MOD_NUM | KBD_MOD_SCROLL */
static int g_extended;           /* an E0 prefix is pending */
static int g_e1_skip;            /* bytes of a Pause/Break sequence left to skip */
static unsigned char g_pressed_keys[256];
static unsigned int g_key_repeat_at[256];
static unsigned int g_queue[KEY_QUEUE_SIZE];
static unsigned int g_queue_head;
static unsigned int g_queue_count;

static void kbd_update_leds(void) {
    unsigned char mask = 0;
    if (g_locks & KBD_MOD_SCROLL) mask |= 0x01u;
    if (g_locks & KBD_MOD_NUM) mask |= 0x02u;
    if (g_locks & KBD_MOD_CAPS) mask |= 0x04u;
    unsigned int flags = kbd_irq_save();
    if (kbd_send_with_ack(0xED) == 0) (void)kbd_send_with_ack(mask);
    kbd_irq_restore(flags);
}

static void keyboard_reset_state(void) {
    unsigned int flags = kbd_irq_save();
    g_mods = 0;
    g_extended = 0;
    g_e1_skip = 0;
    g_queue_head = 0;
    g_queue_count = 0;
    memset(g_pressed_keys, 0, sizeof(g_pressed_keys));
    memset(g_key_repeat_at, 0, sizeof(g_key_repeat_at));
    kbd_irq_restore(flags);
}

// Standard US QWERTY scan code set 1 tables (0 = not a character key).
static const char scancode_normal[128] = {
    0,   27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0,   'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0,   ' ', 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   '\\', 0,  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0
};

static const char scancode_shifted[128] = {
    0,   27,  '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0,   'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0,   '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0,   ' ', 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   '|', 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0
};

/* Keypad 0x47-0x53: character with Num Lock on, key code with it off. */
static const char keypad_digits[13] = {
    '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};
static const unsigned char keypad_nav[13] = {
    0x84 /*HOME*/, 0x80 /*UP*/, 0x86 /*PGUP*/, '-', 0x82 /*LEFT*/, 0x99 /*KP5*/,
    0x83 /*RIGHT*/, '+', 0x85 /*END*/, 0x81 /*DOWN*/, 0x87 /*PGDN*/,
    0x88 /*INS*/, 0x89 /*DEL*/
};

// ---------------------------------------------------------------------------
// Raw scancode input
// ---------------------------------------------------------------------------

/* Consume the IRQ queue first, then poll the i8042 as a fallback. Polling is
 * done with IRQ1 briefly disabled so the interrupt handler cannot race the
 * read from port 0x60 and lose a scancode. */
static int keyboard_try_read_scancode(void) {
    unsigned int flags = kbd_irq_save();
    int scancode = keyboard_irq_read_scancode();
    if (scancode < 0 && (kbd_inb(KBD_STATUS_PORT) & 0x21u) == 0x01u)
        scancode = kbd_inb(KBD_DATA_PORT);
    kbd_irq_restore(flags);
    return scancode;
}

// Blocking read of next raw scancode (legacy API; bypasses the key queue).
static char keyboard_get_scancode(void) {
    int scancode;
    while ((scancode = keyboard_try_read_scancode()) < 0) {
        asm volatile("pause");
    }
    return (char)scancode;
}

// ---------------------------------------------------------------------------
// Decoding
// ---------------------------------------------------------------------------

/* Gate repeated make codes for an already-held key so hardware bounce or
 * aggressive typematic timers cannot inject premature duplicate characters. */
static int keyboard_accept_press(unsigned int key_index) {
    unsigned int now = idt_get_millis();
    if (g_pressed_keys[key_index]) {
        if ((int)(now - g_key_repeat_at[key_index]) < 0) return 0;
        g_key_repeat_at[key_index] = now + KBD_REPEAT_RATE_MS;
    } else {
        g_pressed_keys[key_index] = 1;
        g_key_repeat_at[key_index] = now + KBD_REPEAT_DELAY_MS;
    }
    return 1;
}

/* Modifier key bit for a scancode, or 0. */
static unsigned int modifier_bit(unsigned char code, int extended) {
    switch (code) {
        case 0x2A: return extended ? 0 : KBD_MOD_LSHIFT;
        case 0x36: return extended ? 0 : KBD_MOD_RSHIFT;
        case 0x1D: return extended ? KBD_MOD_RCTRL : KBD_MOD_LCTRL;
        case 0x38: return extended ? KBD_MOD_RALT : KBD_MOD_LALT;
        case 0x5B: return extended ? KBD_MOD_LGUI : 0;
        case 0x5C: return extended ? KBD_MOD_RGUI : 0;
        default: return 0;
    }
}

/* Applies Ctrl to a character the way terminals do. */
static int control_character(int c) {
    if (c >= 'a' && c <= 'z') return c - 'a' + 1;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 1;
    switch (c) {
        case '@': case '2': case ' ': return 0x00;
        case '[': case '3': return 0x1B;
        case '\\': case '4': return 0x1C;
        case ']': case '5': return 0x1D;
        case '^': case '6': return 0x1E;
        case '_': case '-': case '7': case '/': return 0x1F;
        case '?': case '8': return 0x7F;
        default: return c;
    }
}

/* Decodes one scancode. Returns a key-down event ((mods << 8) | key) or -1. */
static int keyboard_decode(unsigned char scancode) {
    if (g_e1_skip > 0) { g_e1_skip--; return -1; }
    if (scancode == 0xE0) { g_extended = 1; return -1; }
    if (scancode == 0xE1) {
        /* Pause: E1 1D 45 E1 9D C5. Report the make, skip the rest. */
        g_extended = 0;
        g_e1_skip = 2;
        return (int)(((g_mods | g_locks) << 8) | 0x9Bu);
    }
    /* Controller/keyboard protocol bytes are never key events. */
    if (scancode == 0x00 || scancode == 0xFF || scancode == 0xFA ||
        scancode == 0xFE || scancode == 0xEE) { /* 0xAA is also Left Shift release */
        g_extended = 0;
        return -1;
    }

    int extended = g_extended;
    g_extended = 0;
    unsigned char code = scancode & 0x7Fu;
    unsigned int key_index = (extended ? 128u : 0u) + code;

    if (scancode & 0x80u) {
        g_mods &= ~modifier_bit(code, extended);
        g_pressed_keys[key_index] = 0;
        g_key_repeat_at[key_index] = 0;
        return -1;
    }

    /* Fake shifts wrapped around navigation keys and Print Screen. */
    if (extended && (code == 0x2A || code == 0x36)) return -1;

    unsigned int mod = modifier_bit(code, extended);
    if (mod) {
        g_mods |= mod;
        return -1;
    }

    /* Lock keys toggle once per physical press. */
    if (!extended && (code == 0x3A || code == 0x45 || code == 0x46)) {
        if (g_pressed_keys[key_index]) return -1;
        g_pressed_keys[key_index] = 1;
        g_locks ^= code == 0x3A ? KBD_MOD_CAPS : code == 0x45 ? KBD_MOD_NUM : KBD_MOD_SCROLL;
        kbd_update_leds();
        return -1;
    }

    int shift = (g_mods & KBD_MOD_SHIFT) != 0;
    int ctrl = (g_mods & KBD_MOD_CTRL) != 0;
    int key = -1;

    if (extended) {
        switch (code) {
            case 0x48: key = 0x80; break; /* Up */
            case 0x50: key = 0x81; break; /* Down */
            case 0x4B: key = 0x82; break; /* Left */
            case 0x4D: key = 0x83; break; /* Right */
            case 0x47: key = 0x84; break; /* Home */
            case 0x4F: key = 0x85; break; /* End */
            case 0x49: key = 0x86; break; /* Page Up */
            case 0x51: key = 0x87; break; /* Page Down */
            case 0x52: key = 0x88; break; /* Insert */
            case 0x53: key = 0x89; break; /* Delete */
            case 0x1C: key = '\n'; break; /* Keypad Enter */
            case 0x35: key = '/'; break;  /* Keypad / */
            case 0x5D: key = 0x98; break; /* Menu */
            case 0x37: key = 0x9A; break; /* Print Screen */
            case 0x46: key = 0x9B; break; /* Ctrl+Break */
            default: return -1;           /* multimedia / ACPI keys */
        }
    } else if (code >= 0x3B && code <= 0x44) {
        key = 0x8B + (code - 0x3B);       /* F1-F10 */
    } else if (code == 0x57 || code == 0x58) {
        key = 0x95 + (code - 0x57);       /* F11, F12 */
    } else if (code >= 0x47 && code <= 0x53) {
        /* Keypad: Shift temporarily inverts Num Lock, as on PCs. */
        int digits = ((g_locks & KBD_MOD_NUM) != 0) != shift;
        key = digits ? keypad_digits[code - 0x47] : keypad_nav[code - 0x47];
    } else if (code == 0x37) {
        key = '*';                        /* Keypad * */
    } else if (code == 0x0F && shift) {
        key = 0x97;                       /* Shift+Tab */
    } else {
        char normal = scancode_normal[code];
        if (!normal) return -1;
        char shifted = scancode_shifted[code];
        if (normal >= 'a' && normal <= 'z') {
            int upper = shift ^ ((g_locks & KBD_MOD_CAPS) != 0);
            key = upper ? shifted : normal;
        } else {
            key = shift ? shifted : normal;
        }
        if (ctrl) key = control_character(key);
    }

    if (!keyboard_accept_press(key_index)) return -1;
    return (int)(((g_mods | g_locks) << 8) | (unsigned int)(key & 0xFF));
}

/* Moves every pending scancode into the decoded key queue. */
static void keyboard_pump(void) {
    int scancode;
    while ((scancode = keyboard_try_read_scancode()) >= 0) {
        unsigned int flags = kbd_irq_save();
        int event = keyboard_decode((unsigned char)scancode);
        if (event >= 0) {
            if (g_queue_count == KEY_QUEUE_SIZE) { /* drop the oldest */
                g_queue_head = (g_queue_head + 1u) % KEY_QUEUE_SIZE;
                g_queue_count--;
            }
            g_queue[(g_queue_head + g_queue_count) % KEY_QUEUE_SIZE] = (unsigned int)event;
            g_queue_count++;
        }
        kbd_irq_restore(flags);
    }
}

static int kbd_try_get_key(void) {
    keyboard_pump();
    unsigned int flags = kbd_irq_save();
    int event = -1;
    if (g_queue_count) {
        event = (int)g_queue[g_queue_head];
        g_queue_head = (g_queue_head + 1u) % KEY_QUEUE_SIZE;
        g_queue_count--;
    }
    kbd_irq_restore(flags);
    return event;
}

static int kbd_get_modifiers(void) {
    keyboard_pump();
    return (int)(g_mods | g_locks);
}

/* Characters delivered by the plain character API: ASCII 0x01-0x7F
 * (including all control characters) and the KEY_* codes. */
static int event_to_char(int event) {
    int key = event & 0xFF;
    if (key == 0 || key == KEY_SHIFT_EVENT) return 0;
    return key;
}

// 1 when a key press (not just a release) is waiting.
static int keyboard_has_key(void) {
    keyboard_pump();
    return g_queue_count != 0;
}

/* Legacy: decode one raw scancode obtained with get_scancode(). */
static char keyboard_scancode_to_ascii(unsigned char scancode) {
    int event = keyboard_decode(scancode);
    return event >= 0 ? (char)event_to_char(event) : 0;
}

// Non-blocking character read for games and other frame-based applications.
static int keyboard_try_get_char(void) {
    int event;
    while ((event = kbd_try_get_key()) >= 0) {
        int c = event_to_char(event);
        if (c) return c;
    }
    return -1;
}

// Blocking get character (convenience function for Shell and applications)
static char keyboard_get_char(void) {
    for (;;) {
        int c = keyboard_try_get_char();
        if (c > 0) return (char)c;
        asm volatile("pause");
    }
}

// Hardware Driver Initialization
static int keyboard_init(void) {
    /* Clear stale controller output before negotiating the PS/2 scan set. */
    unsigned int flags = kbd_irq_save();
    /* Some emulators/controllers can leave OBF asserted after a read. Never
     * let stale-output cleanup trap the boot process in an unbounded loop. */
    for (unsigned int drain = 0; drain < 32u; ++drain) {
        if (!(kbd_inb(KBD_STATUS_PORT) & 0x01u)) break;
        (void)kbd_inb(KBD_DATA_PORT);
    }
    kbd_irq_restore(flags);
    {
        /* Configure set 1 scan codes and the typematic rate. IRQ1 stays off
         * during the exchange so ACKs are not mistaken for key events. */
        unsigned int saved = kbd_irq_save();
        unsigned char command_byte = 0;
        unsigned char response;
        if (kbd_write_command(0x20) == 0 && kbd_wait_output_full(&command_byte) == 0) {
            command_byte = (unsigned char)((command_byte | 0x40u) & ~0x11u);
            if (kbd_write_command(0x60) == 0 && kbd_write_data(command_byte) == 0) {
                if (kbd_send_with_ack(0xF0) == 0) (void)kbd_send_with_ack(0x02);
                if (kbd_send_with_ack(0xF3) == 0)
                    (void)kbd_send_with_ack(KBD_TYPEMATIC_500MS_15CPS);
                (void)kbd_send_with_ack(0xF4);
            }
            if (kbd_write_command(0x20) == 0 && kbd_wait_output_full(&response) == 0) {
                response = (unsigned char)((response | 0x41u) & ~0x10u);
                if (kbd_write_command(0x60) == 0) (void)kbd_write_data(response);
            }
        }
        kbd_irq_restore(saved);
    }
    keyboard_reset_state();
    g_locks = KBD_MOD_NUM; /* Num Lock on, as most PC firmware leaves it */
    kbd_update_leds();
    return 0; // Success
}

// Module Header: Emitted directly at the start of the binary (.header section)
__attribute__((section(".header"), used))
const cyk_keyboard_driver_t cyk_keyboard_driver = {
    .header = {
        .magic = CYKOS_MODULE_MAGIC,
        .name = "cykeyboard",
        .version = 0x00020000,
        .type = MODULE_TYPE_KEYBOARD,
        .load_address = MODULE_LOAD_ADDRESS,
        .init = keyboard_init,
    },
    .get_scancode = keyboard_get_scancode,
    .scancode_to_ascii = keyboard_scancode_to_ascii,
    .has_key = keyboard_has_key,
    .get_char = keyboard_get_char,
    .try_get_char = keyboard_try_get_char,
    .reset_state = keyboard_reset_state,
    .try_get_key = kbd_try_get_key,
    .get_modifiers = kbd_get_modifiers,
};
