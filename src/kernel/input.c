/* /dev/input: keyboard and mouse events for a display server.
 *
 * Opening the device grabs input. From then on the keyboard IRQ hands its
 * scancodes to this file instead of the console's queue, and mouse packets
 * are read from the mouse driver one at a time. Both are turned into
 * cyk_input_event_t records when the owner reads or polls. The grab ends
 * when the last descriptor is closed, when the console is restored (the
 * foreground program ended), or with Ctrl+Alt+Backspace. */
#include "input.h"
#include "cykastd.h"
#include "heap.h"
#include "idt.h"
#include "modload.h"
#include "sched.h"
#include "usb.h"
#include "usercmd.h"
#include "../../libc/include/cykos/input.h"
#include "../../libc/include/cykos/errno.h"

#define INPUT_EVENT_CAPACITY 256u
#define INPUT_POLLIN  0x001
#define INPUT_POLLERR 0x008

/* Raw scancodes queued by the keyboard IRQ while input is grabbed. */
static volatile unsigned char g_raw[256];
static volatile unsigned char g_raw_head;
static volatile unsigned char g_raw_tail;

static volatile int g_grabbed;
static volatile unsigned int g_generation;   /* identifies the current grab */
static volatile int g_restore_requested;      /* emergency key, handled outside the IRQ */
static int g_refs;                            /* descriptors open on this grab */

static cyk_input_event_t* g_events;
static unsigned int g_event_head, g_event_count;

/* Decoder state. */
static int g_e0;
static int g_e1_skip;
static unsigned char g_key_down[CYK_KEY_MAX + 1];
static unsigned int g_locks;                  /* CYK_MOD_CAPSLOCK / NUMLOCK */
static int g_buttons;
static int g_x, g_y, g_width, g_height;

int input_irq_grabbed(void) {
    return g_grabbed;
}

void input_irq_push_scancode(unsigned char scancode) {
    unsigned char head = g_raw_head;
    unsigned char next = (unsigned char)(head + 1u);
    if (next == g_raw_tail) return;   /* full: drop the newest, keep press/release pairs */
    g_raw[head] = scancode;
    g_raw_head = next;
}

static void input_end_grab(void) {
    g_grabbed = 0;
    g_generation++;   /* descriptors of the old grab now read -EIO */
    g_refs = 0;
    g_raw_tail = g_raw_head;
    g_event_count = 0;
}

void input_irq_emergency_release(void) {
    if (!g_grabbed) return;
    input_end_grab();
    g_restore_requested = 1;
    sched_kill_user_tasks();   /* the whole session goes, not just the foreground */
}

int input_take_restore_request(void) {
    if (!g_restore_requested) return 0;
    g_restore_requested = 0;
    return 1;
}

void input_release_grab(void) {
    if (g_grabbed) input_end_grab();
}

static unsigned int input_modifiers(void) {
    unsigned int m = g_locks;
    if (g_key_down[CYK_KEY_LEFTSHIFT] || g_key_down[CYK_KEY_RIGHTSHIFT]) m |= CYK_MOD_SHIFT;
    if (g_key_down[CYK_KEY_LEFTCTRL] || g_key_down[CYK_KEY_RIGHTCTRL]) m |= CYK_MOD_CTRL;
    if (g_key_down[CYK_KEY_LEFTALT]) m |= CYK_MOD_ALT;
    if (g_key_down[CYK_KEY_RIGHTALT]) m |= CYK_MOD_ALTGR;
    if (g_key_down[CYK_KEY_LEFTMETA] || g_key_down[CYK_KEY_RIGHTMETA]) m |= CYK_MOD_META;
    if (g_buttons & 1) m |= CYK_MOD_BUTTON_LEFT;
    if (g_buttons & 2) m |= CYK_MOD_BUTTON_RIGHT;
    if (g_buttons & 4) m |= CYK_MOD_BUTTON_MIDDLE;
    return m;
}

static void input_emit(unsigned short type, unsigned short code, int value, int dx, int dy) {
    if (!g_events) return;
    cyk_input_event_t* last = g_event_count
        ? &g_events[(g_event_head + g_event_count - 1u) % INPUT_EVENT_CAPACITY] : 0;
    if (type == CYK_EV_MOTION && last && last->type == CYK_EV_MOTION) {
        /* Merge consecutive motion: a reader wants where the pointer is. */
        last->dx = (short)(last->dx + dx);
        last->dy = (short)(last->dy + dy);
        last->x = (short)g_x;
        last->y = (short)g_y;
        last->time_ms = idt_get_millis();
        return;
    }
    if (g_event_count == INPUT_EVENT_CAPACITY) {   /* full: drop the oldest */
        g_event_head = (g_event_head + 1u) % INPUT_EVENT_CAPACITY;
        g_event_count--;
    }
    cyk_input_event_t* e = &g_events[(g_event_head + g_event_count) % INPUT_EVENT_CAPACITY];
    g_event_count++;
    e->time_ms = idt_get_millis();
    e->type = type;
    e->code = code;
    e->value = value;
    e->x = (short)g_x;
    e->y = (short)g_y;
    e->dx = (short)dx;
    e->dy = (short)dy;
    e->modifiers = input_modifiers();
}

/* Set 1 scancodes after an E0 prefix. */
static unsigned int input_extended_key(unsigned char make) {
    switch (make) {
        case 0x1C: return CYK_KEY_KPENTER;   case 0x1D: return CYK_KEY_RIGHTCTRL;
        case 0x35: return CYK_KEY_KPSLASH;   case 0x37: return CYK_KEY_SYSRQ;
        case 0x38: return CYK_KEY_RIGHTALT;  case 0x47: return CYK_KEY_HOME;
        case 0x48: return CYK_KEY_UP;        case 0x49: return CYK_KEY_PAGEUP;
        case 0x4B: return CYK_KEY_LEFT;      case 0x4D: return CYK_KEY_RIGHT;
        case 0x4F: return CYK_KEY_END;       case 0x50: return CYK_KEY_DOWN;
        case 0x51: return CYK_KEY_PAGEDOWN;  case 0x52: return CYK_KEY_INSERT;
        case 0x53: return CYK_KEY_DELETE;    case 0x5B: return CYK_KEY_LEFTMETA;
        case 0x5C: return CYK_KEY_RIGHTMETA; case 0x5D: return CYK_KEY_COMPOSE;
        case 0x5E: return CYK_KEY_POWER;     case 0x5F: return CYK_KEY_SLEEP;
        case 0x63: return CYK_KEY_WAKEUP;    case 0x20: return CYK_KEY_MUTE;
        case 0x2E: return CYK_KEY_VOLUMEDOWN; case 0x30: return CYK_KEY_VOLUMEUP;
        case 0x22: return CYK_KEY_PLAYPAUSE; case 0x24: return CYK_KEY_STOPCD;
        case 0x10: return CYK_KEY_PREVIOUSSONG; case 0x19: return CYK_KEY_NEXTSONG;
        default: return 0;
    }
}

static void input_key(unsigned int code, int pressed) {
    int value = pressed ? (g_key_down[code] ? 2 : 1) : 0;
    if (!pressed && !g_key_down[code]) return;   /* release of a key pressed before the grab */
    g_key_down[code] = (unsigned char)(pressed ? 1 : 0);
    if (value == 1 && code == CYK_KEY_CAPSLOCK) g_locks ^= CYK_MOD_CAPSLOCK;
    if (value == 1 && code == CYK_KEY_NUMLOCK) g_locks ^= CYK_MOD_NUMLOCK;
    input_emit(CYK_EV_KEY, (unsigned short)code, value, 0, 0);
    /* USB keyboards are polled, so their emergency key arrives here. */
    if (value == 1 && code == CYK_KEY_BACKSPACE &&
        (input_modifiers() & (CYK_MOD_CTRL | CYK_MOD_ALT)) == (CYK_MOD_CTRL | CYK_MOD_ALT)) {
        input_irq_emergency_release();
        usercmd_request_app_abort();
    }
}

static void input_scancode(unsigned char scancode) {
    if (g_e1_skip) {   /* Pause: E1 1D 45 E1 9D C5, no release code */
        if (--g_e1_skip == 0) {
            input_key(CYK_KEY_PAUSE, 1);
            input_key(CYK_KEY_PAUSE, 0);
        }
        return;
    }
    if (scancode == 0xE1) { g_e1_skip = 5; return; }
    if (scancode == 0xE0) { g_e0 = 1; return; }
    int extended = g_e0;
    g_e0 = 0;
    int pressed = !(scancode & 0x80u);
    unsigned char make = (unsigned char)(scancode & 0x7Fu);
    if (extended && (make == 0x2A || make == 0x36)) return;   /* fake shifts around PrtSc */
    unsigned int code;
    if (extended) code = input_extended_key(make);
    else if (make == 0x54) code = CYK_KEY_SYSRQ;              /* Alt+PrtSc */
    else code = make >= 1 && make <= 0x58 && make != 0x54 && make != 0x55 ? make : 0;
    if (code) input_key(code, pressed);
}

static void input_update_bounds(void) {
    int width = 640, height = 480;
    cyk_display_driver_t* dpy = modload_get_display_driver();
    cyk_display_info_t info;
    if (dpy && dpy->get_mode && dpy->get_mode() != 0 && dpy->get_info && dpy->get_info(&info) == 0 &&
        info.width && info.height) {
        width = (int)info.width;
        height = (int)info.height;
    }
    if (width != g_width || height != g_height) {   /* new screen size: start centred */
        g_width = width;
        g_height = height;
        g_x = width / 2;
        g_y = height / 2;
    }
}

static void input_mouse_packet(const cyk_mouse_packet_t* p) {
    if (p->dx || p->dy) {
        int x = g_x + p->dx, y = g_y + p->dy;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x >= g_width) x = g_width - 1;
        if (y >= g_height) y = g_height - 1;
        int dx = x - g_x, dy = y - g_y;
        g_x = x;
        g_y = y;
        if (dx || dy) input_emit(CYK_EV_MOTION, 0, 0, dx, dy);
    }
    static const unsigned short codes[3] = { CYK_BTN_LEFT, CYK_BTN_RIGHT, CYK_BTN_MIDDLE };
    for (int b = 0; b < 3; b++) {
        int bit = 1 << b;
        if ((p->buttons ^ g_buttons) & bit) {
            g_buttons ^= bit;
            input_emit(CYK_EV_BUTTON, codes[b], (g_buttons & bit) ? 1 : 0, 0, 0);
        }
    }
    if (p->wheel) input_emit(CYK_EV_WHEEL, 0, p->wheel, 0, 0);
}

/* Turns queued hardware input into events. */
static void input_pump(void) {
    if (!g_grabbed) return;
    usb_poll();   /* USB keyboards inject scancodes, routed here while grabbed */
    input_update_bounds();
    for (;;) {
        unsigned int flags;
        __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
        unsigned char tail = g_raw_tail;
        int have = tail != g_raw_head;
        unsigned char scancode = g_raw[tail];
        if (have) g_raw_tail = (unsigned char)(tail + 1u);
        if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
        if (!have || !g_grabbed) break;
        input_scancode(scancode);
    }
    cyk_mouse_driver_t* mouse = modload_get_mouse_driver();
    if (mouse && mouse->read_packet) {
        cyk_mouse_packet_t packet;
        while (g_grabbed && mouse->read_packet(&packet) > 0) input_mouse_packet(&packet);
    }
}

int input_open(unsigned int* generation) {
    if (g_grabbed) return -EBUSY;
    if (!g_events) {
        g_events = (cyk_input_event_t*)kmalloc(INPUT_EVENT_CAPACITY * sizeof(cyk_input_event_t));
        if (!g_events) return -ENOMEM;
    }
    memset(g_key_down, 0, sizeof(g_key_down));
    int kbd = keyboard_get_modifiers();
    g_locks = ((kbd & KBD_MOD_CAPS) ? CYK_MOD_CAPSLOCK : 0u) | ((kbd & KBD_MOD_NUM) ? CYK_MOD_NUMLOCK : 0u);
    g_e0 = 0;
    g_e1_skip = 0;
    g_event_head = 0;
    g_event_count = 0;
    g_width = g_height = 0;
    input_update_bounds();
    /* Start from the mouse's current buttons; drop packets queued before. */
    cyk_mouse_driver_t* mouse = modload_get_mouse_driver();
    cyk_mouse_state_t state;
    g_buttons = mouse && mouse->poll && mouse->poll(&state) == 0 ? (state.buttons & 7) : 0;
    g_raw_tail = g_raw_head;
    g_generation++;
    g_refs = 1;
    g_grabbed = 1;
    *generation = g_generation;
    return 0;
}

static int input_current(unsigned int generation) {
    return g_grabbed && generation == g_generation;
}

void input_ref(unsigned int generation) {
    if (input_current(generation)) g_refs++;
}

void input_unref(unsigned int generation) {
    if (input_current(generation) && --g_refs <= 0) input_end_grab();
}

int input_read(unsigned int generation, void* buffer, unsigned int length, int nonblock) {
    if (length < sizeof(cyk_input_event_t)) return -EINVAL;
    for (;;) {
        if (!input_current(generation)) return -EIO;
        input_pump();
        if (g_event_count) {
            unsigned int n = length / sizeof(cyk_input_event_t);
            if (n > g_event_count) n = g_event_count;
            cyk_input_event_t* out = (cyk_input_event_t*)buffer;
            for (unsigned int i = 0; i < n; i++) {
                out[i] = g_events[g_event_head];
                g_event_head = (g_event_head + 1u) % INPUT_EVENT_CAPACITY;
            }
            g_event_count -= n;
            return (int)(n * sizeof(cyk_input_event_t));
        }
        if (nonblock) return -EAGAIN;
        if (usercmd_wait_interrupted()) return -EINTR;
        __asm__ volatile("sti" ::: "memory");
        sched_sleep_ms(1u);
        __asm__ volatile("cli" ::: "memory");
    }
}

int input_poll(unsigned int generation) {
    if (!input_current(generation)) return INPUT_POLLERR;
    input_pump();
    return g_event_count ? INPUT_POLLIN : 0;
}
