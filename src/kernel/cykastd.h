#ifndef CYKASTD_H
#define CYKASTD_H

#define VGA_WIDTH 80
#define VGA_HEIGHT 25
#define VGA_ADDRESS 0xB8000

#define VGA_WHITE 0x0F
#define VGA_GREEN 0x0A
#define VGA_RED   0x0C
#define VGA_BLUE  0x09
#define VGA_YELLOW 0x0E

typedef unsigned int size_t;

// Public Standard I/O Function Declarations
void clear_screen(void);
void uefi_console_init(void);
/* The framebuffer GRUB handed over on UEFI (the GOP framebuffer), when its
 * pixels are 32-bit 0x00RRGGBB: identity-mapped address, pitch and size.
 * Returns -1 when there is none. */
int console_firmware_framebuffer(unsigned int* address, unsigned int* pitch, unsigned int* width,
                                 unsigned int* height);
void print_char(char c);
void print_string(const char* str);
int strcmp(const char* a, const char* b);
int strncmp(const char* str1, const char* str2, size_t n);
size_t strlen(const char* str);
size_t strnlen(const char* str, size_t max_len);
void* memcpy(void* dest, const void* src, size_t n);
void* memset(void* dest, int val, size_t n);
void* memmove(void* dest, const void* src, size_t n);
int memcmp(const void* s1, const void* s2, size_t n);
int bcmp(const void* s1, const void* s2, size_t n);
void rust_eh_personality(void);
void print_color_string(const char* str, unsigned char color);
void print_colored_text(const char* str, const char* colours);
void update_hardware_cursor(void);
void enable_hardware_cursor(void);
void get_cursor_pos(int* x, int* y);
int keyboard_try_get_key(void);
int keyboard_get_modifiers(void);
void console_get_size(int* columns, int* rows);
void console_put_cell(int x, int y, unsigned char character, unsigned char attr);
unsigned int console_get_cell(int x, int y);
void console_fill_row(int y, int x0, int x1, unsigned char attr);
void console_scroll_rows(int top, int bottom, int lines, unsigned char attr);
void console_set_cursor_visible(int visible);
/* Text VRAM was changed outside the console functions (mode switch, direct
 * writes): drop the console's cached copy. */
void console_text_changed(void);
/* Suspended: console output is held instead of drawn (a graphics mode owns the
 * screen). console_flush_held() draws it once the console is resumed. */
void console_set_suspended(int suspended);
int console_is_suspended(void);
void console_flush_held(void);
void set_cursor_pos(int x, int y);

// NEW: Hardware Port Communication Wrappers
unsigned char inb(unsigned short port);
void outb(unsigned short port, unsigned char data);
unsigned short inw(unsigned short port);
void outw(unsigned short port, unsigned short data);
unsigned int inl(unsigned short port);
void outl(unsigned short port, unsigned int data);

void secwait(unsigned int seconds);
void msecwait(unsigned int milliseconds);

// Navigation & Special Key Codes (0x80 - 0x89)
#define KEY_UP       ((unsigned char)0x80)
#define KEY_DOWN     ((unsigned char)0x81)
#define KEY_LEFT     ((unsigned char)0x82)
#define KEY_RIGHT    ((unsigned char)0x83)
#define KEY_HOME     ((unsigned char)0x84)
#define KEY_END      ((unsigned char)0x85)
#define KEY_PAGEUP   ((unsigned char)0x86)
#define KEY_PAGEDOWN ((unsigned char)0x87)
#define KEY_INSERT   ((unsigned char)0x88)
#define KEY_DELETE   ((unsigned char)0x89)
// 0x8A is reserved (internal shift event).
#define KEY_F1       ((unsigned char)0x8B)
#define KEY_F2       ((unsigned char)0x8C)
#define KEY_F3       ((unsigned char)0x8D)
#define KEY_F4       ((unsigned char)0x8E)
#define KEY_F5       ((unsigned char)0x8F)
#define KEY_F6       ((unsigned char)0x90)
#define KEY_F7       ((unsigned char)0x91)
#define KEY_F8       ((unsigned char)0x92)
#define KEY_F9       ((unsigned char)0x93)
#define KEY_F10      ((unsigned char)0x94)
#define KEY_F11      ((unsigned char)0x95)
#define KEY_F12      ((unsigned char)0x96)
#define KEY_BACKTAB  ((unsigned char)0x97) // Shift+Tab
#define KEY_MENU     ((unsigned char)0x98) // Application/Menu key
#define KEY_KP5      ((unsigned char)0x99) // Keypad 5 with Num Lock off
#define KEY_PRINT    ((unsigned char)0x9A)
#define KEY_PAUSE    ((unsigned char)0x9B)
#define KEY_LAST_SPECIAL KEY_PAUSE

// NEW: Keyboard Engine
char get_scancode(void);
char scancode_to_ascii(unsigned char scancode);
char get_char(void);
int has_key(void);

// Dynamic Memory Heap Allocator
void* malloc(size_t size);
void  free(void* ptr);
void* realloc(void* ptr, size_t size);
void* calloc(size_t num, size_t size);

// Boot Logging System
void bootlog_append_char(char c);
void bootlog_append_string(const char* str);
int bootlog_flush(const char* filepath);
void bootlog_disable(void);

// POSIX-standard keyboard driver interface.
// These functions delegate to the Level 2 keyboard driver loaded via modload.
// If no keyboard driver is present (not loaded from MODULES.CFG alongside
// DRIVERS.LST), the behavior is undefined - direct hardware access may be
// required for bare-metal operation, but application code targeting this
// API must ensure a compliant driver is loaded first.

int has_key(void);
char get_scancode(void);
char scancode_to_ascii(unsigned char scancode);
char get_char(void);

/* POSIX-standard sound driver interface.
// Function signatures standardized for porting software (Doom, SDL, etc.)
// that expect these exact definitions.

void tone(unsigned int frequency, unsigned int milliseconds);
void chime(int play_sample(const unsigned char* data, unsigned int len, unsigned int freq_hz);
int set_volume(unsigned int volume);
int stop(void);
int get_caps(unsigned char hardware_name[32]);
*/

/* POSIX-standard display/graphics driver interface.
// Standardized function signatures for porting graphics software.

int set_mode(int mode);
int get_mode(void);
void put_pixel(int x, int y, unsigned char color);
void fill_rect(int x, int y, int w, int h, unsigned char color);
void clear(unsigned char color);
void draw_bitmap(int x, int y, int w, int h, const unsigned char* data);
unsigned char* get_framebuffer(void);
*/

#endif // CYKASTD_H
