#include "module.h"
#include "cykastd.h"
#include "pci.h"
#include "paging.h"

#define VGA_AC_INDEX        0x3C0
#define VGA_AC_READ         0x3C1
#define VGA_MISC_WRITE      0x3C2
#define VGA_SEQ_INDEX       0x3C4
#define VGA_SEQ_DATA        0x3C5
#define VGA_GC_INDEX        0x3CE
#define VGA_GC_DATA         0x3CF
#define VGA_CRTC_INDEX      0x3D4
#define VGA_CRTC_DATA       0x3D5
#define VGA_INSTAT_READ     0x3DA
#define VGA_GFX_ADDR        ((volatile unsigned char*)0xA0000)

#define MODE_640_WIDTH      640
#define MODE_640_HEIGHT     480
#define MODE_640_PITCH      80
#define MODE_640_BYTES      (MODE_640_PITCH * MODE_640_HEIGHT)
#define MODE_320_WIDTH      320
#define MODE_320_HEIGHT     200
#define MODE_320_BYTES      (MODE_320_WIDTH * MODE_320_HEIGHT)

static int g_current_mode;
static int g_cached_set_reset = -1;
static unsigned char g_text_mode_regs[61];
// Offsets into g_text_mode_regs: misc(1) + sequencer(5) + CRTC(25) + GC(9).
#define TEXT_REGS_AC_OFFSET 40
// The whole 256-entry DAC. Text mode does not use DAC entries 0-15 directly:
// the Attribute Controller maps text colors 6 and 8-15 to entries such as
// 0x14 and 0x38-0x3F, so all of them must survive a graphics application.
static unsigned char g_text_palette[256 * 3];
static unsigned char g_text_font[8192];
static unsigned char g_text_pel_mask;
static void set_vga16_palette(void);
static const unsigned char g_vga_palette[16][3] = {
    {0,0,0}, {0,0,170}, {0,170,0}, {0,170,170},
    {170,0,0}, {170,0,170}, {170,85,0}, {170,170,170},
    {85,85,85}, {85,85,255}, {85,255,85}, {85,255,255},
    {255,85,85}, {255,85,255}, {255,255,85}, {255,255,255}
};

// VGA BIOS compatible 640x480x16-color planar mode (Mode 12h).
static const unsigned char g_mode12_regs[] = {
    0xE3,
    0x03, 0x01, 0x0F, 0x00, 0x06,
    0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E,
    0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xEA, 0x0C, 0xDF, 0x28, 0x00, 0xE7, 0x04, 0xE3, 0xFF,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0F, 0xFF,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
    0x01, 0x00, 0x0F, 0x00, 0x00
};

// VGA Mode 13h (320x200x256), retained for applications using a linear buffer.
static const unsigned char g_mode13_regs[] = {
    0x63,
    0x03, 0x01, 0x0F, 0x00, 0x0E,
    0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F,
    0x00, 0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x9C, 0x0E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3, 0xFF,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x0F, 0xFF,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
    0x41, 0x00, 0x0F, 0x00, 0x00
};

static void write_vga_registers(const unsigned char* regs) {
    unsigned char misc = *regs++;
    unsigned char sequencer_run = *regs++;
    outb(VGA_MISC_WRITE, misc);
    // Hold the sequencer in reset while programming dependent VGA registers.
    outb(VGA_SEQ_INDEX, 0);
    outb(VGA_SEQ_DATA, 0x01);
    for (unsigned char i = 1; i < 5; i++) {
        outb(VGA_SEQ_INDEX, i);
        outb(VGA_SEQ_DATA, *regs++);
    }
    outb(VGA_CRTC_INDEX, 0x03);
    outb(VGA_CRTC_DATA, inb(VGA_CRTC_DATA) | 0x80);
    outb(VGA_CRTC_INDEX, 0x11);
    outb(VGA_CRTC_DATA, inb(VGA_CRTC_DATA) & ~0x80);
    for (unsigned char i = 0; i < 25; i++) {
        outb(VGA_CRTC_INDEX, i);
        outb(VGA_CRTC_DATA, *regs++);
    }
    for (unsigned char i = 0; i < 9; i++) {
        outb(VGA_GC_INDEX, i);
        outb(VGA_GC_DATA, *regs++);
    }
    for (unsigned char i = 0; i < 21; i++) {
        inb(VGA_INSTAT_READ);
        outb(VGA_AC_INDEX, i);
        outb(VGA_AC_INDEX, *regs++);
    }
    inb(VGA_INSTAT_READ);
    outb(VGA_AC_INDEX, 0x20);
    outb(VGA_SEQ_INDEX, 0);
    outb(VGA_SEQ_DATA, sequencer_run);
    g_cached_set_reset = -1;
}

static void capture_text_mode(void) {
    unsigned int offset = 0;
    g_text_mode_regs[offset++] = inb(0x3CC);
    for (unsigned char i = 0; i < 5; i++) {
        outb(VGA_SEQ_INDEX, i);
        g_text_mode_regs[offset++] = inb(VGA_SEQ_DATA);
    }
    for (unsigned char i = 0; i < 25; i++) {
        outb(VGA_CRTC_INDEX, i);
        g_text_mode_regs[offset++] = inb(VGA_CRTC_DATA);
    }
    for (unsigned char i = 0; i < 9; i++) {
        outb(VGA_GC_INDEX, i);
        g_text_mode_regs[offset++] = inb(VGA_GC_DATA);
    }
    for (unsigned char i = 0; i < 21; i++) {
        inb(VGA_INSTAT_READ);
        outb(VGA_AC_INDEX, i);
        g_text_mode_regs[offset++] = inb(VGA_AC_READ);
    }
    inb(VGA_INSTAT_READ);
    outb(VGA_AC_INDEX, 0x20);

    g_text_pel_mask = inb(0x3C6);
    outb(0x3C7, 0);
    for (unsigned int i = 0; i < sizeof(g_text_palette); i++)
        g_text_palette[i] = inb(0x3C9);
}

static void restore_text_palette(void) {
    outb(0x3C6, g_text_pel_mask);
    outb(0x3C8, 0);
    for (unsigned int i = 0; i < sizeof(g_text_palette); i++)
        outb(0x3C9, g_text_palette[i]);
}

// DAC index that text attribute color `color` displays through, derived from
// the captured text-mode Attribute Controller palette, mode control (0x10)
// and color select (0x14) registers.
static unsigned char text_color_dac_index(unsigned int color) {
    const unsigned char* ac = &g_text_mode_regs[TEXT_REGS_AC_OFFSET];
    unsigned char mode_control = ac[0x10];
    unsigned char color_select = ac[0x14];
    unsigned char index = ac[color & 0x0F] & 0x3F;
    if (mode_control & 0x80) {
        // P54S: bits 4-5 come from color select bits 0-1.
        index = (unsigned char)((index & 0x0F) | ((color_select & 0x03) << 4));
    }
    return (unsigned char)(index | ((color_select & 0x0C) << 4));
}

// Programs the canonical 16 text colors into the DAC entries text mode uses.
static void set_text_mode_colors(void) {
    outb(0x3C6, 0xFF);
    for (unsigned int color = 0; color < 16; color++) {
        outb(0x3C8, text_color_dac_index(color));
        outb(0x3C9, (unsigned char)(((unsigned int)g_vga_palette[color][0] * 63u + 127u) / 255u));
        outb(0x3C9, (unsigned char)(((unsigned int)g_vga_palette[color][1] * 63u + 127u) / 255u));
        outb(0x3C9, (unsigned char)(((unsigned int)g_vga_palette[color][2] * 63u + 127u) / 255u));
    }
}

static void select_text_font_plane(void) {
    outb(VGA_SEQ_INDEX, 0);
    outb(VGA_SEQ_DATA, 0x01);
    outb(VGA_SEQ_INDEX, 2);
    outb(VGA_SEQ_DATA, 0x04); // Plane 2
    outb(VGA_SEQ_INDEX, 4);
    outb(VGA_SEQ_DATA, 0x07); // Planar access, disable odd/even and chain-4
    outb(VGA_SEQ_INDEX, 0);
    outb(VGA_SEQ_DATA, 0x03);
    outb(VGA_GC_INDEX, 4);
    outb(VGA_GC_DATA, 0x02);  // Read plane 2
    outb(VGA_GC_INDEX, 5);
    outb(VGA_GC_DATA, 0x00);  // Write mode 0
    outb(VGA_GC_INDEX, 6);
    outb(VGA_GC_DATA, 0x05);  // A0000 64 KB aperture
}

static void capture_text_font(void) {
    select_text_font_plane();
    memcpy(g_text_font, (const void*)VGA_GFX_ADDR, sizeof(g_text_font));
    write_vga_registers(g_text_mode_regs);
}

static void restore_text_font(void) {
    select_text_font_plane();
    memcpy((void*)VGA_GFX_ADDR, g_text_font, sizeof(g_text_font));
    write_vga_registers(g_text_mode_regs);
}

static void planar_set_reset(unsigned char color) {
    color &= 0x0F;
    if (g_cached_set_reset != color) {
        outb(VGA_GC_INDEX, 0x00);
        outb(VGA_GC_DATA, color);
        outb(VGA_GC_INDEX, 0x01);
        outb(VGA_GC_DATA, 0x0F);
        outb(VGA_GC_INDEX, 0x03);
        outb(VGA_GC_DATA, 0x00);
        outb(VGA_SEQ_INDEX, 0x02);
        outb(VGA_SEQ_DATA, 0x0F);
        g_cached_set_reset = color;
    }
}

static void planar_write_masked(unsigned int offset, unsigned char mask) {
    volatile unsigned char latch;
    outb(VGA_GC_INDEX, 0x08);
    outb(VGA_GC_DATA, mask);
    latch = VGA_GFX_ADDR[offset];
    (void)latch;
    VGA_GFX_ADDR[offset] = 0xFF;
}

static void planar_put_pixel(int x, int y, unsigned char color) {
    unsigned int offset = (unsigned int)y * MODE_640_PITCH + ((unsigned int)x >> 3);
    unsigned char mask = (unsigned char)(0x80u >> (x & 7));
    planar_set_reset(color);
    planar_write_masked(offset, mask);
}

static unsigned char planar_get_pixel(int x, int y) {
    unsigned int offset = (unsigned int)y * MODE_640_PITCH + ((unsigned int)x >> 3);
    unsigned char mask = (unsigned char)(0x80u >> (x & 7));
    unsigned char color = 0;
    for (unsigned char plane = 0; plane < 4; plane++) {
        outb(VGA_GC_INDEX, 0x04);
        outb(VGA_GC_DATA, plane);
        if (VGA_GFX_ADDR[offset] & mask) color |= (unsigned char)(1u << plane);
    }
    return color;
}

static void planar_fill_rect(int x, int y, int w, int h, unsigned char color) {
    int y_end, x_end;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > MODE_640_WIDTH) w = MODE_640_WIDTH - x;
    if (y + h > MODE_640_HEIGHT) h = MODE_640_HEIGHT - y;
    if (w <= 0 || h <= 0) return;
    planar_set_reset(color);
    x_end = x + w - 1;
    y_end = y + h;
    for (int row = y; row < y_end; row++) {
        unsigned int first = (unsigned int)row * MODE_640_PITCH + ((unsigned int)x >> 3);
        unsigned int last = (unsigned int)row * MODE_640_PITCH + ((unsigned int)x_end >> 3);
        for (unsigned int byte = first; byte <= last; byte++) {
            int byte_x = (int)((byte - (unsigned int)row * MODE_640_PITCH) << 3);
            int left = x > byte_x ? x - byte_x : 0;
            int right = x_end < byte_x + 7 ? x_end - byte_x : 7;
            unsigned char mask = (unsigned char)((0xFFu >> left) & (0xFFu << (7 - right)));
            planar_write_masked(byte, mask);
        }
    }
    outb(VGA_GC_INDEX, 0x08);
    outb(VGA_GC_DATA, 0xFF);
}

static unsigned char rgb_to_vga16(unsigned char r, unsigned char g, unsigned char b) {
    unsigned int best_distance = 0xFFFFFFFFu;
    unsigned char best = 0;
    for (unsigned char i = 0; i < 16; i++) {
        int dr = (int)r - g_vga_palette[i][0];
        int dg = (int)g - g_vga_palette[i][1];
        int db = (int)b - g_vga_palette[i][2];
        unsigned int distance = (unsigned int)(dr * dr + dg * dg + db * db);
        if (distance < best_distance) {
            best_distance = distance;
            best = i;
        }
    }
    return best;
}

static unsigned char rgb_to_332(unsigned char r, unsigned char g, unsigned char b) {
    return (unsigned char)((r & 0xE0) | ((g >> 3) & 0x1C) | (b >> 6));
}

static void set_vga16_palette(void) {
    outb(0x3C6, 0xFF); // Unmask all DAC color bits.
    outb(0x3C8, 0);
    for (unsigned int index = 0; index < 16; index++) {
        outb(0x3C9, (unsigned char)(((unsigned int)g_vga_palette[index][0] * 63u + 127u) / 255u));
        outb(0x3C9, (unsigned char)(((unsigned int)g_vga_palette[index][1] * 63u + 127u) / 255u));
        outb(0x3C9, (unsigned char)(((unsigned int)g_vga_palette[index][2] * 63u + 127u) / 255u));
    }
}

static int gfx_set_palette(unsigned int first, unsigned int count, const unsigned char* rgb8) {
    unsigned int palette_size = g_current_mode == 1 ? 16 :
                                g_current_mode == 2 ? 256 : 0;
    if (!palette_size || !rgb8 || count == 0 || first >= palette_size ||
        count > palette_size - first) return -1;
    outb(0x3C8, (unsigned char)first);
    for (unsigned int i = 0; i < count * 3; i++)
        outb(0x3C9, (unsigned char)(((unsigned int)rgb8[i] * 63u + 127u) / 255u));
    return 0;
}

static void set_rgb332_palette(void) {
    outb(0x3C8, 0);
    for (unsigned int index = 0; index < 256; index++) {
        outb(0x3C9, (unsigned char)(((index >> 5) & 7) * 63 / 7));
        outb(0x3C9, (unsigned char)(((index >> 2) & 7) * 63 / 7));
        outb(0x3C9, (unsigned char)((index & 3) * 63 / 3));
    }
}

static unsigned char blend_channel(unsigned char source, unsigned char destination,
                                   unsigned char alpha) {
    return (unsigned char)(((unsigned int)source * alpha +
                            (unsigned int)destination * (255u - alpha)) / 255u);
}


// ---------------------------------------------------------------------------
// High-resolution 32-bit modes through the Bochs VBE "DISPI" interface
// (QEMU -vga std / bochs-display, VirtualBox VBoxVGA and VBoxSVGA), or, on
// UEFI machines without one, in the framebuffer the firmware (GOP) set up:
// its resolution cannot change, so smaller modes are shown centred in it.
// Mode 9 is the display's own size: the firmware framebuffer's, or with
// DISPI the size the firmware chose (1024x768 when it chose none).
// The framebuffer is mapped write-combining where the CPU has a PAT.
// ---------------------------------------------------------------------------

#define DISPI_INDEX_PORT   0x01CE
#define DISPI_DATA_PORT    0x01CF
#define DISPI_ID           0
#define DISPI_XRES         1
#define DISPI_YRES         2
#define DISPI_BPP          3
#define DISPI_ENABLE       4
#define DISPI_VIRT_WIDTH   6
#define DISPI_VIRT_HEIGHT  7
#define DISPI_X_OFFSET     8
#define DISPI_Y_OFFSET     9
#define DISPI_VIDEO_MEMORY_64K 0x0A
#define DISPI_ENABLED      0x01
#define DISPI_LFB_ENABLED  0x40

#define HIRES_FIRST_MODE 4
#define HIRES_LAST_MODE  9
#define NATIVE_MODE      9
static const unsigned short g_hires_sizes[][2] = {
    { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 1024 }
};

static int g_dispi_available;
static unsigned int g_lfb_physical;
static unsigned int g_lfb_mapped;            /* bytes mapped so far */
static volatile unsigned char* g_lfb_base;   /* kernel address of the mapped video memory */
static unsigned int g_vram_bytes;
static volatile unsigned char* g_lfb;
static unsigned int g_hr_width, g_hr_height, g_hr_pitch;
/* The firmware framebuffer, when there is no DISPI adapter. */
static int g_fw_fb;
static unsigned int g_fw_width, g_fw_height, g_fw_pitch;
/* Linear mode the firmware left enabled (UEFI GOP on a Bochs adapter). Mode 0
 * returns to it, because the kernel console then draws into that framebuffer. */
static int g_boot_dispi_enabled;
static unsigned short g_boot_dispi[6];   /* xres, yres, bpp, virt width, x/y offset */

static inline void dispi_write(unsigned short index, unsigned short value) {
    __asm__ volatile("outw %0, %1" :: "a"(index), "Nd"((unsigned short)DISPI_INDEX_PORT));
    __asm__ volatile("outw %0, %1" :: "a"(value), "Nd"((unsigned short)DISPI_DATA_PORT));
}

static inline unsigned short dispi_read(unsigned short index) {
    unsigned short value;
    __asm__ volatile("outw %0, %1" :: "a"(index), "Nd"((unsigned short)DISPI_INDEX_PORT));
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"((unsigned short)DISPI_DATA_PORT));
    return value;
}

static int is_hires(int mode) {
    return mode >= HIRES_FIRST_MODE && mode <= HIRES_LAST_MODE;
}

/* The size of a high-resolution mode on this display. */
static int mode_size(int mode, unsigned int* width, unsigned int* height) {
    if (mode != NATIVE_MODE) {
        *width = g_hires_sizes[mode - HIRES_FIRST_MODE][0];
        *height = g_hires_sizes[mode - HIRES_FIRST_MODE][1];
    } else if (g_fw_fb) {
        *width = g_fw_width;
        *height = g_fw_height;
    } else if (g_boot_dispi_enabled && g_boot_dispi[0] >= 640 && g_boot_dispi[1] >= 480) {
        *width = g_boot_dispi[0];
        *height = g_boot_dispi[1];
    } else {
        *width = 1024;
        *height = 768;
    }
    return 0;
}

/* Finds the adapter's linear framebuffer (BAR0 of the PCI display device). */
static void dispi_detect(void) {
    unsigned short id = dispi_read(DISPI_ID);
    if (id < 0xB0C0 || id > 0xB0CF) return;
    for (unsigned int bus = 0; bus < 256u && !g_lfb_physical; bus++) {
        for (unsigned char slot = 0; slot < 32u && !g_lfb_physical; slot++) {
            unsigned char b = (unsigned char)bus;
            unsigned short vendor = pci_read_config_word(b, slot, 0, PCI_VENDOR_ID);
            if (vendor == 0xFFFFu || vendor == 0) continue;
            if (pci_read_config_byte(b, slot, 0, PCI_CLASS) != 0x03) continue;   /* display */
            if (vendor != 0x1234u && vendor != 0x80EEu) continue;  /* Bochs/QEMU, VirtualBox */
            unsigned int bar0 = pci_read_config_dword(b, slot, 0, PCI_BAR0);
            if (bar0 & 1u) continue;
            g_lfb_physical = bar0 & ~0xFu;
        }
    }
    if (!g_lfb_physical) return;
    g_vram_bytes = id >= 0xB0C5 ? (unsigned int)dispi_read(DISPI_VIDEO_MEMORY_64K) * 65536u : 0;
    if (g_vram_bytes == 0) g_vram_bytes = 8u * 1024u * 1024u;   /* older interface: assume 8 MiB */
    g_dispi_available = 1;
    (void)paging_set_write_combining(g_lfb_physical, g_vram_bytes);
    if (dispi_read(DISPI_ENABLE) & DISPI_ENABLED) {
        g_boot_dispi[0] = dispi_read(DISPI_XRES);
        g_boot_dispi[1] = dispi_read(DISPI_YRES);
        g_boot_dispi[2] = dispi_read(DISPI_BPP);
        g_boot_dispi[3] = dispi_read(DISPI_VIRT_WIDTH);
        g_boot_dispi[4] = dispi_read(DISPI_X_OFFSET);
        g_boot_dispi[5] = dispi_read(DISPI_Y_OFFSET);
        g_boot_dispi_enabled = 1;
    }
}

/* Re-enters the firmware's linear mode; the caller clears the screen. */
static void dispi_restore_boot_mode(void) {
    dispi_write(DISPI_ENABLE, 0);
    dispi_write(DISPI_XRES, g_boot_dispi[0]);
    dispi_write(DISPI_YRES, g_boot_dispi[1]);
    dispi_write(DISPI_BPP, g_boot_dispi[2]);
    dispi_write(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB_ENABLED);
    dispi_write(DISPI_VIRT_WIDTH, g_boot_dispi[3]);
    dispi_write(DISPI_X_OFFSET, g_boot_dispi[4]);
    dispi_write(DISPI_Y_OFFSET, g_boot_dispi[5]);
}

static void dispi_disable(void) {
    if (g_dispi_available) dispi_write(DISPI_ENABLE, 0);
}

/* A mode in the firmware framebuffer: the screen is cleared and the mode's
 * picture placed in the middle of it. */
static int firmware_set_mode(int mode) {
    unsigned int width, height;
    if (mode_size(mode, &width, &height) != 0 || width > g_fw_width || height > g_fw_height) return -1;
    for (unsigned int y = 0; y < g_fw_height; y++)
        memset((void*)(g_lfb_base + y * g_fw_pitch), 0, g_fw_width * 4u);
    unsigned int left = (g_fw_width - width) / 2u, top = (g_fw_height - height) / 2u;
    g_lfb = g_lfb_base + top * g_fw_pitch + left * 4u;
    g_hr_width = width;
    g_hr_height = height;
    g_hr_pitch = g_fw_pitch;
    g_current_mode = mode;
    return 0;
}

static int hires_set_mode(int mode) {
    if (g_fw_fb) return firmware_set_mode(mode);
    if (!g_dispi_available) return -1;
    unsigned int width, height;
    if (mode_size(mode, &width, &height) != 0) return -1;
    unsigned int bytes = width * height * 4u;
    if (bytes > g_vram_bytes) return -1;
    if (bytes > g_lfb_mapped) {
        unsigned int map = (bytes + 0xFFFFFu) & ~0xFFFFFu;
        volatile unsigned char* mapped = (volatile unsigned char*)paging_ioremap(g_lfb_physical, map);
        if (!mapped) return -1;
        g_lfb_mapped = map;
        g_lfb_base = mapped;
        g_lfb = mapped;
    }
    dispi_write(DISPI_ENABLE, 0);
    dispi_write(DISPI_XRES, (unsigned short)width);
    dispi_write(DISPI_YRES, (unsigned short)height);
    dispi_write(DISPI_BPP, 32);
    dispi_write(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB_ENABLED);   /* also clears the screen */
    if (dispi_read(DISPI_XRES) != width || dispi_read(DISPI_YRES) != height) {
        dispi_disable();
        return -1;
    }
    unsigned int virt = dispi_read(DISPI_VIRT_WIDTH);
    g_hr_width = width;
    g_hr_height = height;
    g_hr_pitch = (virt >= width ? virt : width) * 4u;
    g_current_mode = mode;
    return 0;
}

static unsigned int vga16_to_xrgb(unsigned char color) {
    static const unsigned int palette[16] = {
        0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
        0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF
    };
    return palette[color & 15u];
}

static void hires_fill(int x, int y, int w, int h, unsigned int xrgb) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)g_hr_width) w = (int)g_hr_width - x;
    if (y + h > (int)g_hr_height) h = (int)g_hr_height - y;
    if (w <= 0 || h <= 0) return;
    for (int row = 0; row < h; row++) {
        volatile unsigned int* p = (volatile unsigned int*)(g_lfb + (unsigned int)(y + row) * g_hr_pitch) + x;
        for (int col = 0; col < w; col++) p[col] = xrgb;
    }
}

/* Copies a bitmap to the framebuffer, clipped. XRGB32 rows are copied as is;
 * other formats are converted (RGBA32 is alpha-blended). */
static int hires_draw_bitmap(int x, int y, const cyk_bitmap_t* bitmap, int bytes_per_pixel) {
    int src_x = 0, src_y = 0;
    int w = (int)bitmap->width, h = (int)bitmap->height;
    if (x < 0) { src_x = -x; w += x; x = 0; }
    if (y < 0) { src_y = -y; h += y; y = 0; }
    if (x + w > (int)g_hr_width) w = (int)g_hr_width - x;
    if (y + h > (int)g_hr_height) h = (int)g_hr_height - y;
    if (w <= 0 || h <= 0) return 0;
    for (int row = 0; row < h; row++) {
        const unsigned char* src = bitmap->pixels + (unsigned int)(src_y + row) * bitmap->stride +
                                   (unsigned int)src_x * (unsigned int)bytes_per_pixel;
        volatile unsigned int* dst = (volatile unsigned int*)(g_lfb + (unsigned int)(y + row) * g_hr_pitch) + x;
        if (bitmap->format == CYK_BITMAP_XRGB32) {
            memcpy((void*)dst, src, (unsigned int)w * 4u);
            continue;
        }
        for (int col = 0; col < w; col++) {
            const unsigned char* p = src + col * bytes_per_pixel;
            unsigned int r = p[0], g = p[1], b = p[2];
            if (bitmap->format == CYK_BITMAP_RGB332) {
                r = ((p[0] >> 5) & 7u) * 255u / 7u;
                g = ((p[0] >> 2) & 7u) * 255u / 7u;
                b = (p[0] & 3u) * 255u / 3u;
            } else if (bitmap->format == CYK_BITMAP_RGBA32 && p[3] != 255) {
                unsigned int a = p[3];
                if (a == 0) continue;
                unsigned int old = dst[col];
                r = (r * a + ((old >> 16) & 255u) * (255u - a)) / 255u;
                g = (g * a + ((old >> 8) & 255u) * (255u - a)) / 255u;
                b = (b * a + (old & 255u) * (255u - a)) / 255u;
            }
            dst[col] = (r << 16) | (g << 8) | b;
        }
    }
    return 0;
}

static int bitmap_bytes_per_pixel(unsigned int format) {
    switch (format) {
        case CYK_BITMAP_INDEX8:
        case CYK_BITMAP_INDEX8_OPAQUE:
        case CYK_BITMAP_RGB332: return 1;
        case CYK_BITMAP_RGB24: return 3;
        case CYK_BITMAP_RGBA32:
        case CYK_BITMAP_XRGB32: return 4;
        default: return 0;
    }
}

static void bitmap_pixel_rgb(const unsigned char* p, unsigned int format,
                             unsigned char* r, unsigned char* g, unsigned char* b,
                             int* transparent) {
    *transparent = 0;
    if (format == CYK_BITMAP_RGB332) {
        *r = (unsigned char)(((p[0] >> 5) & 7) * 255 / 7);
        *g = (unsigned char)(((p[0] >> 2) & 7) * 255 / 7);
        *b = (unsigned char)((p[0] & 3) * 255 / 3);
    } else if (format == CYK_BITMAP_RGB24 || format == CYK_BITMAP_RGBA32) {
        *r = p[0]; *g = p[1]; *b = p[2];
        if (format == CYK_BITMAP_RGBA32) {
            if (p[3] == 0) *transparent = 1;
        }
    } else {
        *r = *g = *b = 0;
    }
}

static int gfx_draw_bitmap_ex(int x, int y, const cyk_bitmap_t* bitmap) {
    int bytes_per_pixel;
    if (is_hires(g_current_mode)) {
        if (!bitmap || !bitmap->pixels || !bitmap->width || !bitmap->height ||
            bitmap->width > 4096 || bitmap->height > 4096) return -1;
        bytes_per_pixel = bitmap_bytes_per_pixel(bitmap->format);
        if (!bytes_per_pixel || bitmap->format == CYK_BITMAP_INDEX8 ||
            bitmap->format == CYK_BITMAP_INDEX8_OPAQUE ||
            bitmap->stride < bitmap->width * (unsigned int)bytes_per_pixel) return -1;
        return hires_draw_bitmap(x, y, bitmap, bytes_per_pixel);
    }
    if ((g_current_mode != 1 && g_current_mode != 2) ||
        !bitmap || !bitmap->pixels ||
        bitmap->width == 0 || bitmap->height == 0 ||
        bitmap->width > 4096 || bitmap->height > 4096) return -1;
    bytes_per_pixel = bitmap_bytes_per_pixel(bitmap->format);
    if (!bytes_per_pixel || bitmap->width > 0xFFFFFFFFu / (unsigned int)bytes_per_pixel ||
        bitmap->stride < bitmap->width * (unsigned int)bytes_per_pixel ||
        bitmap->height > 0xFFFFFFFFu / bitmap->stride) return -1;

    if (g_current_mode == 2 && bitmap->format == CYK_BITMAP_INDEX8_OPAQUE) {
        if (x == 0 && y == 0 && bitmap->width == MODE_320_WIDTH &&
            bitmap->height == MODE_320_HEIGHT && bitmap->stride == MODE_320_WIDTH) {
            memcpy((void*)VGA_GFX_ADDR, bitmap->pixels, MODE_320_BYTES);
            return 0;
        }
        int src_x = x < 0 ? -x : 0;
        int dst_x = x < 0 ? 0 : x;
        int copy_w = (int)bitmap->width - src_x;
        if (dst_x + copy_w > MODE_320_WIDTH) copy_w = MODE_320_WIDTH - dst_x;
        if (copy_w > 0) {
            for (unsigned int row = 0; row < bitmap->height; row++) {
                int dst_y = y + (int)row;
                if (dst_y < 0 || dst_y >= MODE_320_HEIGHT) continue;
                memcpy((void*)&VGA_GFX_ADDR[dst_y * MODE_320_WIDTH + dst_x],
                       bitmap->pixels + row * bitmap->stride + src_x,
                       (unsigned int)copy_w);
            }
        }
        return 0;
    }

    for (unsigned int row = 0; row < bitmap->height; row++) {
        int dst_y = y + (int)row;
        int target_width = g_current_mode == 1 ? MODE_640_WIDTH : MODE_320_WIDTH;
        int target_height = g_current_mode == 1 ? MODE_640_HEIGHT : MODE_320_HEIGHT;
        if (dst_y < 0 || dst_y >= target_height) continue;
        const unsigned char* src = bitmap->pixels + row * bitmap->stride;
        for (unsigned int col = 0; col < bitmap->width; col++) {
            int dst_x = x + (int)col;
            unsigned char color;
            if (dst_x < 0 || dst_x >= target_width) continue;
            if (bitmap->format == CYK_BITMAP_INDEX8 ||
                bitmap->format == CYK_BITMAP_INDEX8_OPAQUE) {
                if (bitmap->format == CYK_BITMAP_INDEX8 && src[col] == 0xFF) continue;
                color = src[col];
            } else {
                unsigned char r, g, b;
                int transparent;
                bitmap_pixel_rgb(src + col * bytes_per_pixel, bitmap->format,
                                 &r, &g, &b, &transparent);
                if (transparent) continue;
                if (bitmap->format == CYK_BITMAP_RGBA32 &&
                    src[col * bytes_per_pixel + 3] != 255) {
                    unsigned char alpha = src[col * bytes_per_pixel + 3];
                    unsigned char destination[3];
                    if (g_current_mode == 1) {
                        unsigned char old = planar_get_pixel(dst_x, dst_y);
                        destination[0] = g_vga_palette[old][0];
                        destination[1] = g_vga_palette[old][1];
                        destination[2] = g_vga_palette[old][2];
                    } else {
                        unsigned char old = VGA_GFX_ADDR[dst_y * MODE_320_WIDTH + dst_x];
                        destination[0] = (unsigned char)(((old >> 5) & 7) * 255 / 7);
                        destination[1] = (unsigned char)(((old >> 2) & 7) * 255 / 7);
                        destination[2] = (unsigned char)((old & 3) * 255 / 3);
                    }
                    r = blend_channel(src[col * bytes_per_pixel], destination[0], alpha);
                    g = blend_channel(src[col * bytes_per_pixel + 1], destination[1], alpha);
                    b = blend_channel(src[col * bytes_per_pixel + 2], destination[2], alpha);
                }
                color = g_current_mode == 1 ? rgb_to_vga16(r, g, b) : rgb_to_332(r, g, b);
            }
            if (g_current_mode == 1) planar_put_pixel(dst_x, dst_y, color);
            else VGA_GFX_ADDR[dst_y * MODE_320_WIDTH + dst_x] = color;
        }
    }
    if (g_current_mode == 1) {
        outb(VGA_GC_INDEX, 0x08);
        outb(VGA_GC_DATA, 0xFF);
    }
    return 0;
}

static void gfx_draw_bitmap(int x, int y, int w, int h, const unsigned char* data) {
    cyk_bitmap_t bitmap;
    if (w <= 0 || h <= 0 || !data) return;
    bitmap.width = (unsigned int)w;
    bitmap.height = (unsigned int)h;
    bitmap.stride = (unsigned int)w;
    bitmap.format = CYK_BITMAP_INDEX8;
    bitmap.pixels = data;
    (void)gfx_draw_bitmap_ex(x, y, &bitmap);
}

static void gfx_clear(unsigned char color) {
    if (is_hires(g_current_mode)) {
        hires_fill(0, 0, (int)g_hr_width, (int)g_hr_height, vga16_to_xrgb(color));
        return;
    }
    if (g_current_mode == 1) {
        planar_set_reset(color);
        outb(VGA_GC_INDEX, 0x08);
        outb(VGA_GC_DATA, 0xFF);
        for (unsigned int i = 0; i < MODE_640_BYTES; i++) {
            volatile unsigned char latch = VGA_GFX_ADDR[i];
            (void)latch;
            VGA_GFX_ADDR[i] = 0xFF;
        }
    } else if (g_current_mode == 2) {
        memset((void*)VGA_GFX_ADDR, color, MODE_320_BYTES);
    } else {
        clear_screen();
    }
}

static int gfx_set_mode(int mode) {
    if (is_hires(mode)) return hires_set_mode(mode);
    if (g_fw_fb) {
        /* Only the firmware's mode exists: VGA register programming could
         * switch a legacy-capable adapter away from it. */
        if (mode != 0) return -1;
        g_current_mode = 0;
        clear_screen();
        return 0;
    }
    if (is_hires(g_current_mode) && !(mode == 0 && g_boot_dispi_enabled)) dispi_disable();   /* back to VGA register control */
    if (mode == 1 || mode == 3) {
        // Standard VGA mode 12h: 640x480, 16 colors, four planar bitplanes.
        write_vga_registers(g_mode12_regs);
        set_vga16_palette();
        g_current_mode = 1;
        gfx_clear(0);
        return 0;
    }
    if (mode == 2) {
        // Standard VGA mode 13h: 320x200, 256 indexed colors.
        write_vga_registers(g_mode13_regs);
        g_current_mode = 2;
        set_rgb332_palette();
        gfx_clear(0);
        return 0;
    }
    if (mode == 0 && g_boot_dispi_enabled) {
        if (is_hires(g_current_mode)) dispi_restore_boot_mode();
        g_current_mode = 0;
        clear_screen();
        return 0;
    }
    if (mode == 0) {
        // Restore the exact VGA text state captured at driver initialization.
        // This path is also used while aborting an application, so it never
        // enters firmware code during unwind.
        write_vga_registers(g_text_mode_regs);
        restore_text_palette();
        // Applications may replace the complete DAC palette. Reassert the
        // canonical 16 VGA text colors at the DAC entries the text-mode
        // attribute palette selects, so console attributes remain correct
        // even if firmware's captured palette was already altered.
        set_text_mode_colors();
        restore_text_font();
        g_current_mode = 0;
        clear_screen();
        enable_hardware_cursor();
        return 0;
    }
    return -1;
}

static int gfx_get_mode(void) { return g_current_mode; }

static void gfx_put_pixel(int x, int y, unsigned char color) {
    if (is_hires(g_current_mode)) {
        hires_fill(x, y, 1, 1, vga16_to_xrgb(color));
        return;
    }
    if (g_current_mode == 1) {
        if (x >= 0 && x < MODE_640_WIDTH && y >= 0 && y < MODE_640_HEIGHT)
            planar_put_pixel(x, y, color);
    } else if (g_current_mode == 2 && x >= 0 && x < MODE_320_WIDTH && y >= 0 && y < MODE_320_HEIGHT) {
        VGA_GFX_ADDR[y * MODE_320_WIDTH + x] = color;
    }
}

static void gfx_fill_rect(int x, int y, int w, int h, unsigned char color) {
    if (is_hires(g_current_mode)) {
        hires_fill(x, y, w, h, vga16_to_xrgb(color));
        return;
    }
    if (g_current_mode == 1) {
        planar_fill_rect(x, y, w, h, color);
        return;
    }
    if (g_current_mode != 2) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > MODE_320_WIDTH) w = MODE_320_WIDTH - x;
    if (y + h > MODE_320_HEIGHT) h = MODE_320_HEIGHT - y;
    if (w <= 0 || h <= 0) return;
    for (int row = 0; row < h; row++)
        memset((void*)&VGA_GFX_ADDR[(y + row) * MODE_320_WIDTH + x], color, (unsigned int)w);
}

static unsigned char* gfx_get_framebuffer(void) {
    if (is_hires(g_current_mode)) return (unsigned char*)g_lfb;
    return g_current_mode == 2 ? (unsigned char*)VGA_GFX_ADDR : (unsigned char*)0;
}

/* Physical address and size of the video memory behind a 32-bit linear mode,
 * for mapping into a display server. Fails in text and VGA modes. */
static int gfx_get_linear_framebuffer(unsigned int* physical, unsigned int* size) {
    if (!is_hires(g_current_mode) || !g_lfb_physical) return -1;
    unsigned int base = g_lfb_physical & ~0xFFFu;
    if (physical) *physical = base;
    if (size) *size = (g_vram_bytes + (g_lfb_physical - base) + 0xFFFu) & ~0xFFFu;
    return 0;
}

static int gfx_get_info(cyk_display_info_t* info) {
    if (!info) return -1;
    if (is_hires(g_current_mode)) {
        info->width = g_hr_width;
        info->height = g_hr_height;
        info->pitch = g_hr_pitch;
        info->bits_per_pixel = 32;
        info->pixel_format = CYK_PIXEL_XRGB32;
        info->framebuffer = (unsigned char*)g_lfb;
    } else if (g_current_mode == 2) {
        info->width = MODE_320_WIDTH;
        info->height = MODE_320_HEIGHT;
        info->pitch = MODE_320_WIDTH;
        info->bits_per_pixel = 8;
        info->pixel_format = CYK_PIXEL_INDEX8;
        info->framebuffer = (unsigned char*)VGA_GFX_ADDR;
    } else if (g_current_mode == 1) {
        info->width = MODE_640_WIDTH;
        info->height = MODE_640_HEIGHT;
        info->pitch = MODE_640_PITCH;
        info->bits_per_pixel = 4;
        info->pixel_format = CYK_PIXEL_VGA_PLANAR4;
        info->framebuffer = (unsigned char*)0;
    } else {
        info->width = 80;
        info->height = 25;
        info->pitch = 160;
        info->bits_per_pixel = 16;
        info->pixel_format = CYK_PIXEL_TEXT16;
        info->framebuffer = (unsigned char*)0xB8000;
    }
    return 0;
}

static int gfx_init(void) {
    unsigned int fw_address, fw_pitch, fw_width, fw_height;
    dispi_detect();
    if (!g_dispi_available &&
        console_firmware_framebuffer(&fw_address, &fw_pitch, &fw_width, &fw_height) == 0 &&
        fw_width >= 640 && fw_height >= 480) {
        /* UEFI without a Bochs adapter: keep the firmware's mode. */
        g_fw_fb = 1;
        g_fw_width = fw_width;
        g_fw_height = fw_height;
        g_fw_pitch = fw_pitch;
        g_lfb_physical = fw_address;
        g_vram_bytes = fw_pitch * fw_height;
        (void)paging_set_write_combining(fw_address, g_vram_bytes);
        g_lfb_base = (volatile unsigned char*)paging_ioremap(fw_address, g_vram_bytes);
        if (!g_lfb_base) g_fw_fb = 0, g_lfb_physical = 0;
    }
    if (!g_fw_fb) {
        capture_text_mode();
        capture_text_font();
    }
    if (g_fw_fb) {
        print_string("[DISPLAY] High-resolution modes available (firmware framebuffer).\n");
    } else if (g_dispi_available) {
        print_string("[DISPLAY] High-resolution modes available (Bochs VBE, ");
        print_char((char)('0' + g_vram_bytes / (1024u * 1024u) / 10u % 10u));
        print_char((char)('0' + g_vram_bytes / (1024u * 1024u) % 10u));
        print_string(" MiB video memory).\n");
    }
    g_current_mode = 0;
    g_cached_set_reset = -1;
    return 0;
}

__attribute__((section(".header"), used))
const cyk_display_driver_t cyk_display_driver = {
    .header = {
        .magic = CYKOS_MODULE_MAGIC,
        .name = "cydisplay",
        .version = 0x00010000,
        .type = MODULE_TYPE_DISPLAY,
        .load_address = MODULE_LOAD_ADDRESS,
        .init = gfx_init,
    },
    .set_mode = gfx_set_mode,
    .get_mode = gfx_get_mode,
    .put_pixel = gfx_put_pixel,
    .fill_rect = gfx_fill_rect,
    .clear = gfx_clear,
    .draw_bitmap = gfx_draw_bitmap,
    .get_framebuffer = gfx_get_framebuffer,
    .get_info = gfx_get_info,
    .draw_bitmap_ex = gfx_draw_bitmap_ex,
    .set_palette = gfx_set_palette,
    .get_linear_framebuffer = gfx_get_linear_framebuffer,
};
