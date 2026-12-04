#include "module.h"
#include "cykastd.h"

/*
 * PS/2 mouse driver.
 *
 * Enables the i8042 auxiliary port, detects an IntelliMouse (scroll wheel)
 * and decodes movement packets. The kernel's IRQ12 handler queues the raw
 * bytes (mouse_irq_read_byte); poll() turns them into an absolute pointer
 * position clamped to the screen, the button state and wheel steps.
 */

#define KBC_DATA   0x60
#define KBC_STATUS 0x64

static int g_x, g_y;
static int g_width = 640, g_height = 480;
static int g_buttons;
static int g_wheel;
static int g_wheel_mouse;           /* 4-byte packets */
static unsigned char g_packet[4];
static int g_packet_len;
static int g_present;

static inline unsigned char kbc_in(unsigned short port) {
    unsigned char v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void kbc_out(unsigned short port, unsigned char v) {
    __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(port));
}

static int kbc_wait_write(void) {
    for (unsigned int i = 0; i < 100000u; i++)
        if (!(kbc_in(KBC_STATUS) & 0x02u)) return 0;
    return -1;
}

/* Waits for a byte from the mouse; keyboard bytes go back to the keyboard. */
static int kbc_read_aux(unsigned char* value) {
    for (unsigned int i = 0; i < 200000u; i++) {
        unsigned char status = kbc_in(KBC_STATUS);
        if (!(status & 0x01u)) continue;
        unsigned char v = kbc_in(KBC_DATA);
        if (status & 0x20u) {
            *value = v;
            return 0;
        }
        keyboard_irq_inject_scancode(v);
    }
    return -1;
}

static int kbc_command(unsigned char cmd) {
    if (kbc_wait_write()) return -1;
    kbc_out(KBC_STATUS, cmd);
    return 0;
}

/* Sends a byte to the mouse and waits for its acknowledgement. */
static int mouse_send(unsigned char value) {
    for (int attempt = 0; attempt < 3; attempt++) {
        unsigned char reply;
        if (kbc_command(0xD4) || kbc_wait_write()) return -1;
        kbc_out(KBC_DATA, value);
        if (kbc_read_aux(&reply)) return -1;
        if (reply == 0xFA) return 0;
        if (reply != 0xFE) return -1;     /* 0xFE: resend */
    }
    return -1;
}

static int mouse_enable_wheel(void) {
    /* IntelliMouse "magic knock": sample rates 200, 100, 80, then ask for
     * the device ID; 3 means the wheel is enabled. */
    static const unsigned char rates[3] = { 200, 100, 80 };
    for (int i = 0; i < 3; i++)
        if (mouse_send(0xF3) || mouse_send(rates[i])) return 0;
    unsigned char id = 0;
    if (mouse_send(0xF2) || kbc_read_aux(&id)) return 0;
    return id == 3 || id == 4;
}

/* Decodes the packet in g_packet; 0 when it is to be discarded. */
static int handle_packet(cyk_mouse_packet_t* out) {
    unsigned char flags = g_packet[0];
    if (flags & 0xC0u) return 0;                     /* overflow: discard */
    int dx = (int)g_packet[1] - ((flags << 4) & 0x100);
    int dy = (int)g_packet[2] - ((flags << 3) & 0x100);
    g_x += dx;
    g_y -= dy;                                       /* mouse y grows upwards */
    if (g_x < 0) g_x = 0;
    if (g_y < 0) g_y = 0;
    if (g_x >= g_width) g_x = g_width - 1;
    if (g_y >= g_height) g_y = g_height - 1;
    g_buttons = flags & 7;
    int z = 0;
    if (g_wheel_mouse) {
        z = g_packet[3] & 0x0F;
        if (z & 0x08) z -= 16;
        g_wheel += z;
    }
    out->dx = dx;
    out->dy = -dy;
    out->buttons = g_buttons;
    out->wheel = z;
    return 1;
}

static int mouse_read_packet(cyk_mouse_packet_t* out) {
    if (!g_present) return -19;
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    int v, got = 0;
    int size = g_wheel_mouse ? 4 : 3;
    while (!got && (v = mouse_irq_read_byte()) >= 0) {
        unsigned char b = (unsigned char)v;
        if (g_packet_len == 0 && !(b & 0x08u)) continue;   /* resynchronise */
        g_packet[g_packet_len++] = b;
        if (g_packet_len == size) {
            g_packet_len = 0;
            got = handle_packet(out);
        }
    }
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
    return got;
}

static int mouse_poll(cyk_mouse_state_t* out) {
    if (!g_present) return -19;
    cyk_mouse_packet_t packet;
    while (mouse_read_packet(&packet) > 0) {}
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    if (out) {
        out->x = g_x;
        out->y = g_y;
        out->buttons = g_buttons;
        out->wheel = g_wheel;
    }
    g_wheel = 0;
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
    return 0;
}

static void mouse_set_bounds(int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (width != g_width || height != g_height) {
        /* New screen size: start from the centre. */
        g_width = width;
        g_height = height;
        g_x = width / 2;
        g_y = height / 2;
    }
}

static int mouse_init(void) {
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    int ok = 0;
    unsigned char config = 0;
    if (kbc_command(0xA8) == 0 &&                    /* enable the auxiliary port */
        kbc_command(0x20) == 0) {
        for (unsigned int i = 0; i < 100000u; i++) {
            if (kbc_in(KBC_STATUS) & 0x01u) { config = kbc_in(KBC_DATA); ok = 1; break; }
        }
    }
    if (ok) {
        config = (unsigned char)((config | 0x02u) & ~0x20u);   /* IRQ12 on, mouse clock on */
        ok = kbc_command(0x60) == 0 && kbc_wait_write() == 0;
        if (ok) kbc_out(KBC_DATA, config);
    }
    if (ok) ok = mouse_send(0xF6) == 0;              /* defaults */
    if (ok) {
        g_wheel_mouse = mouse_enable_wheel();
        ok = mouse_send(0xF4) == 0;                  /* start streaming */
    }
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
    if (!ok) {
        print_color_string("[MOUSE] No PS/2 mouse found.\n", VGA_YELLOW);
        return 0;                                    /* not an error: no mouse */
    }
    g_present = 1;
    g_x = g_width / 2;
    g_y = g_height / 2;
    print_color_string(g_wheel_mouse ? "[MOUSE] PS/2 wheel mouse ready.\n"
                                     : "[MOUSE] PS/2 mouse ready.\n", VGA_GREEN);
    return 0;
}

__attribute__((section(".header"), used))
const cyk_mouse_driver_t cyk_mouse_driver = {
    .header = {
        .magic = CYKOS_MODULE_MAGIC,
        .name = "cykmouse",
        .version = 0x00010000,
        .type = MODULE_TYPE_MOUSE,
        .load_address = MODULE_LOAD_ADDRESS,
        .init = mouse_init,
    },
    .poll = mouse_poll,
    .set_bounds = mouse_set_bounds,
    .hardware_name = "PS/2 mouse",
    .read_packet = mouse_read_packet,
};
