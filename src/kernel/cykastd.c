#include "cykastd.h"
#include "heap.h"
#include "modload.h"
#include "vfs.h"
#include "usb.h"
#include "paging.h"

/* Error codes for modular keyboard operations */
#define KEYBOARD_ERROR (-1)

#define CONSOLE_COLOR VGA_WHITE

#define BOOT_LOG_CAPACITY 2048
static char g_boot_log_buf[BOOT_LOG_CAPACITY];
static unsigned int g_boot_log_len = 0;
static int g_boot_log_enabled = 1;

void bootlog_append_char(char c) {
    if (!g_boot_log_enabled) return;
    if (g_boot_log_len + 1 < BOOT_LOG_CAPACITY) {
        g_boot_log_buf[g_boot_log_len++] = c;
    }
}

void bootlog_append_string(const char* str) {
    if (!str || !g_boot_log_enabled) return;
    while (*str) {
        bootlog_append_char(*str++);
    }
}

void bootlog_disable(void) {
    g_boot_log_enabled = 0;
}

int bootlog_flush(const char* filepath) {
    if (!filepath || g_boot_log_len == 0) return -1;
    g_boot_log_buf[g_boot_log_len] = '\0';
    return vfs_write_file(filepath, g_boot_log_buf, g_boot_log_len);
}

static int cursor_x = 0;
static int cursor_y = 0;

/* RAM copy of the VGA text screen. Reading text VRAM is slow (uncached video
 * memory; under virtualization every read is a trap), so scrolling and cell
 * queries read the copy and every write goes to both. Code that changes VRAM
 * behind the console's back (mode switches, ring-0 programs) calls
 * console_text_changed(), and the copy is reloaded on next use. */
static unsigned short g_text_shadow[VGA_WIDTH * VGA_HEIGHT] __attribute__((aligned(4)));
static int g_text_shadow_valid;
static int g_hw_cursor_pos = -1;

static unsigned short* text_shadow(void) {
    if (!g_text_shadow_valid) {
        const volatile unsigned short* vga = (const volatile unsigned short*)VGA_ADDRESS;
        for (int i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++) g_text_shadow[i] = vga[i];
        g_text_shadow_valid = 1;
    }
    return g_text_shadow;
}

static inline void text_write(int index, unsigned short value) {
    text_shadow()[index] = value;
    ((volatile unsigned short*)VGA_ADDRESS)[index] = value;
}

void console_text_changed(void) {
    g_text_shadow_valid = 0;
    g_hw_cursor_pos = -1;
}

/* While a graphics mode owns the screen the console must not touch video
 * memory: text VRAM aliases the start of a Bochs framebuffer, and the UEFI
 * console draws into it directly. Output is held (with its colour) and
 * written out by console_flush_held() once text is back. */
#define CONSOLE_HELD_CAPACITY 2048u
typedef struct { char character; unsigned char color; } console_held_t;
static int g_console_suspended;
static console_held_t* g_console_held;
static unsigned int g_console_held_length;

void console_set_suspended(int suspended) {
    if (suspended && !g_console_held)
        g_console_held = (console_held_t*)kmalloc(CONSOLE_HELD_CAPACITY * sizeof(console_held_t));
    g_console_suspended = suspended ? 1 : 0;
}

int console_is_suspended(void) {
    return g_console_suspended;
}
static volatile unsigned int* g_uefi_framebuffer;
static unsigned int g_uefi_framebuffer_pitch;
static unsigned int g_uefi_framebuffer_width;
static unsigned int g_uefi_framebuffer_height;
static int g_uefi_framebuffer_xrgb;   /* pixels are 0x00RRGGBB */
/* The BIOS image has no Multiboot2 handoff object. Keep a zero default there;
 * the UEFI entry object provides the strong definition used by its image. */
__attribute__((weak)) unsigned int multiboot_info_pointer = 0;

static const unsigned char g_font_upper[26][5] = {
    {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},
    {0x3E,0x41,0x41,0x41,0x22},{0x7F,0x41,0x41,0x22,0x1C},
    {0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A},{0x7F,0x08,0x08,0x08,0x7F},
    {0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},
    {0x7F,0x08,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},
    {0x3E,0x41,0x41,0x41,0x3E},{0x7F,0x09,0x09,0x09,0x06},
    {0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7F,0x01,0x01},
    {0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},
    {0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43}
};
static const unsigned char g_font_digits[10][5] = {
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E}
};

static unsigned int console_rgb(unsigned char color) {
    static const unsigned int palette[16] = {
        0x000000,0x0000AA,0x00AA00,0x00AAAA,0xAA0000,0xAA00AA,0xAA5500,0xAAAAAA,
        0x555555,0x5555FF,0x55FF55,0x55FFFF,0xFF5555,0xFF55FF,0xFFFF55,0xFFFFFF
    };
    return palette[color & 0x0Fu];
}

void uefi_console_init(void) {
    if (*(volatile unsigned int*)0x04ECu != 0x49464555u) return;
    unsigned int info_address = multiboot_info_pointer;
    if (!info_address) return;
    const unsigned int* info = (const unsigned int*)info_address;
    unsigned int total_size = info[0];
    if (total_size < 16u || info_address > 0xFFFFFFFFu - total_size) return;
    unsigned int cursor = info_address + 8u;
    unsigned int end = info_address + total_size;
    while (cursor <= end - 8u) {
        const unsigned int* tag = (const unsigned int*)cursor;
        unsigned int type = tag[0], size = tag[1];
        if (size < 8u || size > end - cursor) return;
        if (type == 0) break;
        if (type == 8 && size >= 32u) {
            const unsigned char* bytes = (const unsigned char*)tag;
            unsigned int address = *(const unsigned int*)(bytes + 8);
            unsigned int address_high = *(const unsigned int*)(bytes + 12);
            unsigned int pitch = *(const unsigned int*)(bytes + 16);
            unsigned int width = *(const unsigned int*)(bytes + 20);
            unsigned int height = *(const unsigned int*)(bytes + 24);
            unsigned int depth = bytes[28];
            if (address_high || !address || depth != 32 || width < VGA_WIDTH * 8u ||
                height < VGA_HEIGHT * 16u || pitch < width * 4u ||
                height > 0xFFFFFFFFu / pitch) return;
            unsigned int length = pitch * height;
            if (address > 0xFFFFFFFFu - length ||
                paging_map_mmio_range(address, length) != 0) return;
            /* A framebuffer in RAM (ramfb, some laptops) must never be
             * handed out by the page allocator. */
            paging_reserve_physical(address, length);
            /* Direct RGB with red at bit 16, green at 8 and blue at 0. */
            g_uefi_framebuffer_xrgb = size >= 38u && bytes[29] == 1 && bytes[32] == 16 && bytes[33] == 8 &&
                                      bytes[34] == 8 && bytes[35] == 8 && bytes[36] == 0 && bytes[37] == 8;
            g_uefi_framebuffer = (volatile unsigned int*)address;
            g_uefi_framebuffer_pitch = pitch;
            g_uefi_framebuffer_width = width;
            g_uefi_framebuffer_height = height;
            return;
        }
        cursor += (size + 7u) & ~7u;
    }
}

int console_firmware_framebuffer(unsigned int* address, unsigned int* pitch, unsigned int* width,
                                 unsigned int* height) {
    if (!g_uefi_framebuffer || !g_uefi_framebuffer_xrgb) return -1;
    if (address) *address = (unsigned int)g_uefi_framebuffer;
    if (pitch) *pitch = g_uefi_framebuffer_pitch;
    if (width) *width = g_uefi_framebuffer_width;
    if (height) *height = g_uefi_framebuffer_height;
    return 0;
}

static unsigned int framebuffer_text_x(void) {
    return (g_uefi_framebuffer_width - VGA_WIDTH * 8u) / 2u;
}

static unsigned int framebuffer_text_y(void) {
    return (g_uefi_framebuffer_height - VGA_HEIGHT * 16u) / 2u;
}

static const unsigned char* framebuffer_glyph(unsigned char ch) {
    static const unsigned char blank[5] = {0,0,0,0,0};
    static const unsigned char question[5] = {0x02,0x01,0x51,0x09,0x06};
    static const unsigned char punctuation[16][5] = {
        {0,0,0x5F,0,0}, {0,0x07,0,0x07,0}, {0x14,0x7F,0x14,0x7F,0x14},
        {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62},
        {0x36,0x49,0x55,0x22,0x50}, {0,0x05,0x03,0,0},
        {0,0x1C,0x22,0x41,0}, {0,0x41,0x22,0x1C,0},
        {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
        {0,0x50,0x30,0,0}, {0x08,0x08,0x08,0x08,0x08},
        {0,0x60,0x60,0,0}, {0x20,0x10,0x08,0x04,0x02},
        {0x02,0x04,0x08,0x10,0x20}
    };
    if (ch >= 'a' && ch <= 'z') ch = (unsigned char)(ch - 'a' + 'A');
    if (ch >= 'A' && ch <= 'Z') return g_font_upper[ch - 'A'];
    if (ch >= '0' && ch <= '9') return g_font_digits[ch - '0'];
    if (ch == ' ') return blank;
    switch (ch) {
        case '!': return punctuation[0]; case '"': return punctuation[1];
        case '#': return punctuation[2]; case '$': return punctuation[3];
        case '%': return punctuation[4]; case '&': return punctuation[5];
        case '\'': return punctuation[6]; case '(': return punctuation[7];
        case ')': return punctuation[8]; case '*': return punctuation[9];
        case '+': return punctuation[10]; case ',': return punctuation[11];
        case '-': return punctuation[12]; case '.': return punctuation[13];
        case '/': return punctuation[14]; case '\\': return punctuation[15];
        case ':': return question; case ';': return question; case '<': return question;
        case '=': return question; case '>': return question; case '?': return question;
        case '[': return question; case ']': return question; case '_': return question;
        case '|': return question; default: return question;
    }
}

static void framebuffer_draw_char(char character, unsigned char color) {
    if (!g_uefi_framebuffer) return;
    unsigned int left = framebuffer_text_x() + (unsigned int)cursor_x * 8u;
    unsigned int top = framebuffer_text_y() + (unsigned int)cursor_y * 16u;
    const unsigned char* glyph = framebuffer_glyph((unsigned char)character);
    unsigned int rgb = console_rgb(color);
    for (unsigned int row = 0; row < 16u; ++row) {
        volatile unsigned int* pixels = (volatile unsigned int*)((unsigned char*)g_uefi_framebuffer +
            (top + row) * g_uefi_framebuffer_pitch) + left;
        unsigned int glyph_row = row / 2u;
        for (unsigned int column = 0; column < 8u; ++column) {
            unsigned int on = column > 0 && column < 6 &&
                (glyph[column - 1u] & (1u << glyph_row));
            pixels[column] = on ? rgb : 0;
        }
    }
}

static void framebuffer_clear(void) {
    if (!g_uefi_framebuffer) return;
    unsigned int pixels_per_row = g_uefi_framebuffer_pitch / 4u;
    for (unsigned int y = 0; y < g_uefi_framebuffer_height; ++y) {
        volatile unsigned int* row = g_uefi_framebuffer + y * pixels_per_row;
        for (unsigned int x = 0; x < pixels_per_row; ++x) row[x] = 0;
    }
}

void update_hardware_cursor(void) {
    if (g_uefi_framebuffer || g_console_suspended) return;
    unsigned short pos = (cursor_y * VGA_WIDTH) + cursor_x;
    if ((int)pos == g_hw_cursor_pos) return;   /* port writes are slow */
    g_hw_cursor_pos = pos;

    outb(0x3D4, 0x0F);
    outb(0x3D5, (unsigned char)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (unsigned char)((pos >> 8) & 0xFF));
}

void enable_hardware_cursor(void) {
    if (g_uefi_framebuffer || g_console_suspended) return;
    // Enable standard underline cursor (scanlines 14 to 15 in 16-line font)
    g_hw_cursor_pos = -1;
    outb(0x3D4, 0x0A);
    outb(0x3D5, (inb(0x3D5) & 0xC0) | 14);

    outb(0x3D4, 0x0B);
    outb(0x3D5, (inb(0x3D5) & 0xE0) | 15);

    update_hardware_cursor();
}

void get_cursor_pos(int* x, int* y) {
    if (x) *x = cursor_x;
    if (y) *y = cursor_y;
}

void set_cursor_pos(int x, int y) {
    if (x < 0) x = 0;
    if (x >= VGA_WIDTH) x = VGA_WIDTH - 1;
    if (y < 0) y = 0;
    if (y >= VGA_HEIGHT) y = VGA_HEIGHT - 1;
    cursor_x = x;
    cursor_y = y;
    update_hardware_cursor();
}

void clear_screen(void) {
    if (g_console_suspended) return;
    if (g_uefi_framebuffer) {
        framebuffer_clear();
        cursor_x = 0;
        cursor_y = 0;
        return;
    }
    unsigned short blank = (CONSOLE_COLOR << 8) | ' ';
    g_text_shadow_valid = 1;   /* fully rewritten below */
    for (int i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++) text_write(i, blank);
    
    cursor_x = 0;
    cursor_y = 0;
    update_hardware_cursor();
}

// Restore the VGA text mode and its saved DAC/font state before clearing.
// The shell uses this after graphics applications that may have changed the
// VGA palette while leaving the driver in an inconsistent mode state.
void console_clear(void) {
    if (g_console_suspended) return;   /* a graphics program owns the screen */
    if (g_uefi_framebuffer) {
        clear_screen();
        return;
    }
    cyk_display_driver_t* display = modload_get_display_driver();
    if (display && display->set_mode) {
        display->set_mode(0);
        console_text_changed();
        return; // set_mode(0) also clears the text screen
    }
    clear_screen();
}

static void scroll_screen(void) {
    if (g_uefi_framebuffer) {
        unsigned int top = framebuffer_text_y();
        unsigned int rows = VGA_HEIGHT * 16u;
        for (unsigned int y = 0; y < rows - 16u; ++y) {
            unsigned char* destination = (unsigned char*)g_uefi_framebuffer +
                (top + y) * g_uefi_framebuffer_pitch;
            unsigned char* source = destination + 16u * g_uefi_framebuffer_pitch;
            memmove(destination, source, g_uefi_framebuffer_pitch);
        }
        unsigned int bottom = top + rows - 16u;
        for (unsigned int y = 0; y < 16u; ++y) {
            volatile unsigned int* pixels = (volatile unsigned int*)((unsigned char*)g_uefi_framebuffer +
                (bottom + y) * g_uefi_framebuffer_pitch);
            for (unsigned int x = 0; x < g_uefi_framebuffer_pitch / 4u; ++x) pixels[x] = 0;
        }
        cursor_y = VGA_HEIGHT - 1;
        return;
    }
    console_scroll_rows(0, VGA_HEIGHT - 1, 1, CONSOLE_COLOR);

    cursor_y = VGA_HEIGHT - 1;
    update_hardware_cursor();
}

/* ---------------------------------------------------------------------------
 * Cell-level console primitives used by the shell's terminal emulator.
 * Coordinates are text cells; attr is a VGA attribute (bg << 4 | fg).
 * ------------------------------------------------------------------------- */
static void framebuffer_draw_cell(int x, int y, unsigned char character, unsigned char attr) {
    if (!g_uefi_framebuffer) return;
    unsigned int left = framebuffer_text_x() + (unsigned int)x * 8u;
    unsigned int top = framebuffer_text_y() + (unsigned int)y * 16u;
    const unsigned char* glyph = framebuffer_glyph(character);
    unsigned int fg = console_rgb(attr & 0x0Fu);
    unsigned int bg = console_rgb((attr >> 4) & 0x07u);
    for (unsigned int row = 0; row < 16u; ++row) {
        volatile unsigned int* pixels = (volatile unsigned int*)((unsigned char*)g_uefi_framebuffer +
            (top + row) * g_uefi_framebuffer_pitch) + left;
        unsigned int glyph_row = row / 2u;
        for (unsigned int column = 0; column < 8u; ++column) {
            unsigned int on = column > 0 && column < 6 &&
                (glyph[column - 1u] & (1u << glyph_row));
            pixels[column] = on ? fg : bg;
        }
    }
}

void console_get_size(int* columns, int* rows) {
    if (columns) *columns = VGA_WIDTH;
    if (rows) *rows = VGA_HEIGHT;
}

void console_put_cell(int x, int y, unsigned char character, unsigned char attr) {
    if (x < 0 || y < 0 || x >= VGA_WIDTH || y >= VGA_HEIGHT || g_console_suspended) return;
    if (g_uefi_framebuffer) {
        framebuffer_draw_cell(x, y, character, attr);
        return;
    }
    text_write(y * VGA_WIDTH + x, (unsigned short)(((unsigned short)attr << 8) | character));
}

/* Returns (attr << 8) | character for a cell. The UEFI framebuffer console
 * keeps no text copy, so it reports blank cells. */
unsigned int console_get_cell(int x, int y) {
    if (x < 0 || y < 0 || x >= VGA_WIDTH || y >= VGA_HEIGHT || g_uefi_framebuffer ||
        g_console_suspended)
        return ((unsigned int)CONSOLE_COLOR << 8) | ' ';
    return text_shadow()[y * VGA_WIDTH + x];
}

/* Fills cells [x0, x1) of row y. */
void console_fill_row(int y, int x0, int x1, unsigned char attr) {
    if (y < 0 || y >= VGA_HEIGHT) return;
    if (x0 < 0) x0 = 0;
    if (x1 > VGA_WIDTH) x1 = VGA_WIDTH;
    for (int x = x0; x < x1; x++) console_put_cell(x, y, ' ', attr);
}

/* Scrolls rows top..bottom (inclusive) by `lines`: positive moves the text up
 * (new blank rows at the bottom), negative moves it down. */
void console_scroll_rows(int top, int bottom, int lines, unsigned char attr) {
    if (top < 0) top = 0;
    if (bottom >= VGA_HEIGHT) bottom = VGA_HEIGHT - 1;
    if (top > bottom || lines == 0 || g_console_suspended) return;
    int height = bottom - top + 1;
    int count = lines < 0 ? -lines : lines;
    if (count > height) count = height;
    if (g_uefi_framebuffer) {
        unsigned int pitch = g_uefi_framebuffer_pitch;
        unsigned char* base = (unsigned char*)g_uefi_framebuffer +
            framebuffer_text_y() * pitch;
        unsigned int move_rows = (unsigned int)(height - count) * 16u;
        if (lines > 0) {
            for (unsigned int r = 0; r < move_rows; r++)
                memmove(base + ((unsigned int)top * 16u + r) * pitch,
                        base + ((unsigned int)(top + count) * 16u + r) * pitch, pitch);
        } else {
            for (unsigned int r = move_rows; r-- > 0;)
                memmove(base + ((unsigned int)(top + count) * 16u + r) * pitch,
                        base + ((unsigned int)top * 16u + r) * pitch, pitch);
        }
    } else {
        /* Read the RAM copy, write both: no reads from video memory. */
        unsigned short* shadow = text_shadow();
        volatile unsigned int* vga = (volatile unsigned int*)VGA_ADDRESS;
        if (lines > 0) {
            memmove(shadow + top * VGA_WIDTH, shadow + (top + count) * VGA_WIDTH,
                    (unsigned int)(height - count) * VGA_WIDTH * 2u);
        } else {
            memmove(shadow + (top + count) * VGA_WIDTH, shadow + top * VGA_WIDTH,
                    (unsigned int)(height - count) * VGA_WIDTH * 2u);
        }
        /* Rows that received moved text; the vacated rows are blanked below. */
        int first = lines > 0 ? top : top + count;
        int last = lines > 0 ? bottom - count : bottom;
        const unsigned int* cells = (const unsigned int*)shadow;
        for (int i = first * VGA_WIDTH / 2; i < (last + 1) * VGA_WIDTH / 2; i++) vga[i] = cells[i];
    }
    int first_blank = lines > 0 ? bottom - count + 1 : top;
    for (int y = first_blank; y < first_blank + count; y++)
        console_fill_row(y, 0, VGA_WIDTH, attr);
}

void console_set_cursor_visible(int visible) {
    if (g_uefi_framebuffer || g_console_suspended) return;
    outb(0x3D4, 0x0A);
    unsigned char start = inb(0x3D5);
    start = visible ? (unsigned char)(start & ~0x20u) : (unsigned char)(start | 0x20u);
    outb(0x3D5, start);
}

/* Writes one character in `color` without moving the hardware cursor. */
static void console_emit(char c, unsigned char color) {
    if (g_console_suspended) {
        if (g_console_held && g_console_held_length < CONSOLE_HELD_CAPACITY) {
            g_console_held[g_console_held_length].character = c;
            g_console_held[g_console_held_length].color = color;
            g_console_held_length++;
        }
        return;
    }

    if (c == '\n') {
        cursor_x = 0;
        cursor_y++;
    } else if (c == '\b') {
        if (cursor_x > 0) {
            cursor_x--;
            int index = (cursor_y * VGA_WIDTH) + cursor_x;
            if (g_uefi_framebuffer) framebuffer_draw_char(' ', color);
            else text_write(index, (unsigned short)((color << 8) | ' '));
        }
    } else {
        int index = (cursor_y * VGA_WIDTH) + cursor_x;
        if (g_uefi_framebuffer) framebuffer_draw_char(c, color);
        else text_write(index, (unsigned short)((color << 8) | (unsigned char)c));
        cursor_x++;
    }

    if (cursor_x >= VGA_WIDTH) {
        cursor_x = 0;
        cursor_y++;
    }

    if (cursor_y >= VGA_HEIGHT) {
        scroll_screen();
    }
}

static void put_char_raw(char c) {
    bootlog_append_char(c);
    console_emit(c, CONSOLE_COLOR);
}

/* Writes the output held while the console was suspended. */
void console_flush_held(void) {
    if (g_console_suspended || !g_console_held_length) return;
    unsigned int length = g_console_held_length;
    g_console_held_length = 0;
    for (unsigned int i = 0; i < length; i++)
        console_emit(g_console_held[i].character, g_console_held[i].color);
    update_hardware_cursor();
}

void print_char(char c) {
    put_char_raw(c);
    update_hardware_cursor();
}

void print_string(const char* str) {
    if (!str) return;
    for (int i = 0; str[i] != '\0'; i++) put_char_raw(str[i]);
    update_hardware_cursor();
}

void print_color_string(const char* str, unsigned char txt_color) {
    if (!str) return;
    bootlog_append_string(str);
    for (const char* p = str; *p != '\0'; p++) console_emit(*p, txt_color);
    update_hardware_cursor();
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char* str1, const char* str2, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (str1[i] != str2[i]) {
            return (unsigned char)str1[i] - (unsigned char)str2[i];
        }
        if (str1[i] == '\0') {
            return 0;
        }
    }
    return 0;
}

size_t strlen(const char* str) {
    size_t len = 0;
    while (str && str[len] != '\0') {
        len++;
    }
    return len;
}

size_t strnlen(const char* str, size_t max_len) {
    size_t len = 0;
    while (str && len < max_len && str[len] != '\0') len++;
    return len;
}

void* memcpy(void* dest, const void* src, size_t n) {
    void* result = dest;
    size_t words = n / sizeof(unsigned int);
    size_t tail = n % sizeof(unsigned int);
    asm volatile("cld; rep movsl"
                 : "+D"(dest), "+S"(src), "+c"(words)
                 :
                 : "memory");
    asm volatile("rep movsb"
                 : "+D"(dest), "+S"(src), "+c"(tail)
                 :
                 : "memory");
    return result;
}

void* memset(void* dest, int val, size_t n) {
    void* result = dest;
    unsigned int fill = (unsigned char)val;
    fill |= fill << 8;
    fill |= fill << 16;
    size_t words = n / sizeof(unsigned int);
    size_t tail = n % sizeof(unsigned int);
    asm volatile("cld; rep stosl"
                 : "+D"(dest), "+c"(words)
                 : "a"(fill)
                 : "memory");
    asm volatile("rep stosb"
                 : "+D"(dest), "+c"(tail)
                 : "a"((unsigned char)val)
                 : "memory");
    return result;
}

typedef unsigned int __attribute__((may_alias)) word_alias_t;

void* memmove(void* dest, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;
    /* A forward copy is safe unless the destination starts inside the source. */
    if (d <= s || d >= s + n) return memcpy(dest, src, n);
    /* Copy backwards, a word at a time once the destination is aligned. Each
     * word is loaded before it is stored, so overlaps of any distance work. */
    d += n;
    s += n;
    while (n && ((unsigned int)d & 3u)) { *--d = *--s; n--; }
    while (n >= 4u) {
        d -= 4; s -= 4; n -= 4u;
        *(word_alias_t*)d = *(const word_alias_t*)s;
    }
    while (n--) *--d = *--s;
    return dest;
}

int memcmp(const void* s1, const void* s2, size_t n) {
    const unsigned char* p1 = (const unsigned char*)s1;
    const unsigned char* p2 = (const unsigned char*)s2;
    for (size_t i = 0; i < n; i++) {
        if (p1[i] != p2[i]) {
            return (int)p1[i] - (int)p2[i];
        }
    }
    return 0;
}

int bcmp(const void* s1, const void* s2, size_t n) {
    return memcmp(s1, s2, n);
}

void rust_eh_personality(void) {
}

void rust_begin_unwind(void) {
    while (1) {
        asm volatile("hlt");
    }
}

void msecwait(unsigned int milliseconds) {
    if (milliseconds == 0) return;
    /* With interrupts enabled the 1 kHz PIT tick gives an exact delay. */
    unsigned int flags;
    asm volatile("pushfl; popl %0" : "=r"(flags));
    if (flags & 0x200u) {
        unsigned int start = idt_get_millis();
        unsigned int spins = 0;
        while ((unsigned int)(idt_get_millis() - start) < milliseconds) {
            asm volatile("pause");
            /* The timer is not running yet: fall back to the calibrated loop. */
            if (++spins == 20000000u && idt_get_millis() == start) break;
        }
        if ((unsigned int)(idt_get_millis() - start) >= milliseconds) return;
    }
    // Calibrated delay used when interrupts are off:
    // 5,000 inb(0x80) reads approximate 1-2 milliseconds without touching
    // the PIT (channel 2 belongs to the PC speaker).
    for (unsigned int i = 0; i < milliseconds; i++) {
        for (unsigned int j = 0; j < 5000; j++) {
            asm volatile("inb $0x80, %%al" : : : "eax");
        }
    }
}

void secwait(unsigned int seconds) {
    msecwait(seconds * 1000);
}

unsigned char inb(unsigned short port) {
    unsigned char result;
    asm volatile("inb %1, %0" : "=a"(result) : "Nd"(port));
    return result;
}

void outb(unsigned short port, unsigned char data) {
    asm volatile("outb %0, %1" :: "a"(data), "Nd"(port));
}

// Read a 16-bit word from an I/O port (vital for ATA PIO data transfers)
unsigned short inw(unsigned short port) {
    unsigned short result;
    asm volatile("inw %1, %0" : "=a"(result) : "Nd"(port));
    return result;
}

// Write a 16-bit word to an I/O port
void outw(unsigned short port, unsigned short data) {
    asm volatile("outw %0, %1" :: "a"(data), "Nd"(port));
}

unsigned int inl(unsigned short port) {
    unsigned int result;
    asm volatile("inl %1, %0" : "=a"(result) : "Nd"(port));
    return result;
}

void outl(unsigned short port, unsigned int data) {
    asm volatile("outl %0, %1" :: "a"(data), "Nd"(port));
}

// Keyboard Hardware Interface Functions (Delegates to loaded Level 2 Keyboard Driver)
int has_key(void) {
    cyk_keyboard_driver_t* kbd = modload_get_keyboard_driver();
    if (!kbd || !kbd->has_key) return KEYBOARD_ERROR;
    if (kbd->has_key()) return 1;
    usb_poll();
    return kbd->has_key() ? 1 : 0;
}

/* Raw scancode access (legacy). It reads the kernel IRQ queue directly and
 * must not be mixed with the decoded key/character API. */
char get_scancode(void) {
    cyk_keyboard_driver_t* kbd = modload_get_keyboard_driver();
    if (!kbd || !kbd->get_scancode) return KEYBOARD_ERROR;
    while (1) {
        if (keyboard_irq_has_scancode()) return kbd->get_scancode();
        usb_poll();
        if (keyboard_irq_has_scancode()) return kbd->get_scancode();
        asm volatile("pause");
    }
}

/* Next decoded key-down event ((modifiers << 8) | key), or -1. */
int keyboard_try_get_key(void) {
    cyk_keyboard_driver_t* kbd = modload_get_keyboard_driver();
    if (!kbd) return -1;
    if (!kbd->try_get_key) {
        int c = kbd->try_get_char ? kbd->try_get_char() : -1;
        if (c < 0) { usb_poll(); c = kbd->try_get_char ? kbd->try_get_char() : -1; }
        return c;
    }
    int event = kbd->try_get_key();
    if (event < 0) {
        usb_poll();
        event = kbd->try_get_key();
    }
    return event;
}

int keyboard_get_modifiers(void) {
    cyk_keyboard_driver_t* kbd = modload_get_keyboard_driver();
    return kbd && kbd->get_modifiers ? kbd->get_modifiers() : 0;
}

/* Legacy... */

// US QWERTY Set 1 fallback scancode table (legacy - modular driver API required)
__attribute__((unused))
static const char fallback_scancode_normal[128] = {
    0,   27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0,   'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0,   ' ', 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0
};/* Suppressed: legacy scancode table - modular driver API required */

static int g_fallback_extended = 0;
static int g_fallback_ctrl = 0;

char scancode_to_ascii(unsigned char scancode) {
    cyk_keyboard_driver_t* kbd = modload_get_keyboard_driver();
    if (kbd && kbd->scancode_to_ascii) {
        return kbd->scancode_to_ascii(scancode);
    }
    if (scancode == 0xE0) {
        g_fallback_extended = 1;
        return 0;

/* Legacy... */
        return 0;
    }
    if (scancode & 0x80) {
        unsigned char released = scancode & 0x7F;
        if (released == 0x1D) {
            g_fallback_ctrl = 0;
        }
        g_fallback_extended = 0;
        return KEYBOARD_ERROR;
    }
/* Legacy Ctrl press check - no modular driver loaded */
    if (scancode == 0x1D) {
        return KEYBOARD_ERROR;
    }

/* Standard key code lookup - only valid when modular driver is loaded */
    switch (scancode) {
        case 0x48: return KEY_UP;
        case 0x50: return KEY_DOWN;
        case 0x4B: return KEY_LEFT;
        case 0x4D: return KEY_RIGHT;
        case 0x47: return KEY_HOME;
        case 0x4F: return KEY_END;
        case 0x49: return KEY_PAGEUP;
        case 0x51: return KEY_PAGEDOWN;
        case 0x52: return KEY_INSERT;
        case 0x53: return KEY_DELETE;
        default: break;
    }

    /* No modular driver loaded - return error */
    return KEYBOARD_ERROR;
}

char get_char(void) {
    cyk_keyboard_driver_t* kbd = modload_get_keyboard_driver();
    if (!kbd || !kbd->try_get_char) return KEYBOARD_ERROR;
    while (1) {
        int c = kbd->try_get_char();
        if (c > 0) return (char)c;
        usb_poll();
        c = kbd->try_get_char();
        if (c > 0) return (char)c;
        asm volatile("pause");
    }
}


