#ifndef MODULE_H
#define MODULE_H

// CykOS Module Magic: "CYKM" (0x4D4B5943 in little-endian: 'C', 'Y', 'K', 'M')
#define CYKOS_MODULE_MAGIC 0x4D4B5943

// Module Types
#define MODULE_TYPE_UNKNOWN   0x00
#define MODULE_TYPE_KEYBOARD  0x01
#define MODULE_TYPE_DISPLAY   0x02
#define MODULE_TYPE_MOUSE     0x03
#define MODULE_TYPE_SOUND     0x04
#define MODULE_TYPE_USB       0x05
#define MODULE_TYPE_NET       0x06

#ifndef MODULE_LOAD_ADDRESS
#define MODULE_LOAD_ADDRESS   0
#endif

// Generic Level 2 Module Header (Must reside at byte offset 0 of every .drv module)
typedef struct {
    unsigned int magic;         // Must be CYKOS_MODULE_MAGIC
    char name[16];              // Module name (e.g., "cykeyboard")
    unsigned int version;       // Driver version (e.g., 0x00010000 = v1.0)
    unsigned int type;          // Module type (MODULE_TYPE_*)
    unsigned int load_address;  // Runtime address assigned by the module loader
    int (*init)(void);          // Initialization entry point (returns 0 on success)
} cyk_module_header_t;

// Level 2 Keyboard Driver Interface Table
typedef struct {
    cyk_module_header_t header; // Standard base header
    char (*get_scancode)(void); // Blocking: wait and read raw scancode
    char (*scancode_to_ascii)(unsigned char scancode); // Convert scancode to ASCII character
    int (*has_key)(void);       // Non-blocking: 1 if key available in hardware buffer, 0 otherwise
    char (*get_char)(void);     // Blocking: wait for a printable ASCII keypress
    int (*try_get_char)(void);  // Non-blocking: ASCII/ETX byte, or -1 when no character is ready
    void (*reset_state)(void);  // Clear held-key/modifier state after an app exits
    // Non-blocking key-down event: (modifiers << 8) | key, or -1 when none.
    // key is ASCII (0x00-0x7F, control characters included) or KEY_* (0x80+);
    // modifiers are the KBD_MOD_* bits held when the key was pressed.
    int (*try_get_key)(void);
    int (*get_modifiers)(void); // Current KBD_MOD_* state
} cyk_keyboard_driver_t;

#define KBD_MOD_LSHIFT  0x0001
#define KBD_MOD_RSHIFT  0x0002
#define KBD_MOD_LCTRL   0x0004
#define KBD_MOD_RCTRL   0x0008
#define KBD_MOD_LALT    0x0010
#define KBD_MOD_RALT    0x0020  // AltGr on international layouts
#define KBD_MOD_LGUI    0x0040
#define KBD_MOD_RGUI    0x0080
#define KBD_MOD_CAPS    0x0100  // Caps Lock on
#define KBD_MOD_NUM     0x0200  // Num Lock on
#define KBD_MOD_SCROLL  0x0400  // Scroll Lock on
#define KBD_MOD_SHIFT   (KBD_MOD_LSHIFT | KBD_MOD_RSHIFT)
#define KBD_MOD_CTRL    (KBD_MOD_LCTRL | KBD_MOD_RCTRL)
#define KBD_MOD_ALT     (KBD_MOD_LALT | KBD_MOD_RALT)
#define KBD_MOD_GUI     (KBD_MOD_LGUI | KBD_MOD_RGUI)

/* USB host module interface. Kernel subsystems call through this table so
 * controller code remains loadable and replaceable as a Level 2 module. */
typedef struct {
    cyk_module_header_t header;
    void (*poll)(void);
    int (*storage_present)(unsigned int device);
    int (*storage_read_sectors)(unsigned int device, unsigned int lba,
                                unsigned char count, void* buffer);
    int (*storage_write_sectors)(unsigned int device, unsigned int lba,
                                 unsigned char count, const void* buffer);
} cyk_usb_driver_t;

// Sound capability flags (bitmask returned by get_caps())
#define SOUND_CAP_NONE     0x00   // No audio capability
#define SOUND_CAP_TONE     0x01   // Can play tone(freq, ms) via PC speaker or similar
#define SOUND_CAP_CHIME    0x02   // Can play chime melody
#define SOUND_CAP_SAMPLE   0x04   // Can play digitized audio samples (HDA, etc.)
#define SOUND_CAP_MUSIC    0x08   // Can play background music / streaming audio
#define SOUND_CAP_VOLUME   0x10   // Volume control supported (0-100)
#define SOUND_CAP_STREAM   0x20   // PCM streaming (stream_* functions)
#define SOUND_CAP_SPEAKER  0x40   // Non-blocking tone_set()
#define SOUND_CAP_ALL      0xFF

// Kernel IRQ1 keyboard queue consumed by the modular keyboard driver.
int keyboard_irq_has_scancode(void);
int keyboard_irq_read_scancode(void);
void keyboard_irq_reset_state(void);
void keyboard_irq_inject_scancode(unsigned char scancode);
void keyboard_irq_set_interrupt_key(int enabled);
// Kernel IRQ12 queue of raw PS/2 mouse bytes, consumed by the mouse module.
int mouse_irq_read_byte(void);
void mouse_irq_inject_byte(unsigned char value);
unsigned int idt_get_millis(void);

// Level 2 Sound Driver Interface Table (standardized for game porting)
// Matches the audio abstraction expected by doomgeneric and similar software:
//   tone() / chime()    -> simple beep/melody (PC speaker)
//   play_sample()       -> digitized sound effects (HDA, AC'97, etc.)
//   set_volume() / stop() -> basic audio control
typedef struct {
    cyk_module_header_t header;

    // Core tone API (PC speaker style)
    void (*tone)(unsigned int frequency, unsigned int milliseconds);
    void (*chime)(void);

    // Standardized game audio API
    int  (*set_volume)(unsigned int volume);          // 0-100, returns 0 on success
    int  (*play_sample)(const unsigned char* data, unsigned int len, unsigned int freq_hz);
    int  (*stop)(void);                                // Stop all audio output
    int  (*get_caps)(void);                            // Returns SOUND_CAP_* bitmask

    // Hardware identification string (e.g., "PC Speaker", "Intel HDA Audio")
    char hardware_name[32];

    // PCM streaming (SOUND_CAP_STREAM). Format: signed 16-bit little-endian
    // stereo frames. All calls are non-blocking.
    int  (*stream_open)(unsigned int rate_hz);              // actual rate, or -1
    int  (*stream_write)(const void* frames, unsigned int bytes); // bytes accepted
    int  (*stream_queued)(void);                            // bytes not yet played
    void (*stream_close)(void);

    // Continuous PC-speaker style tone (SOUND_CAP_SPEAKER): start a square
    // wave at frequency_hz and return immediately; 0 silences it.
    void (*tone_set)(unsigned int frequency_hz);
} cyk_sound_driver_t;

// Display pixel formats used by the generic bitmap API.
#define CYK_PIXEL_TEXT16       0
#define CYK_PIXEL_INDEX8       1
#define CYK_PIXEL_VGA_PLANAR4  2
#define CYK_PIXEL_XRGB32       3  // 32-bit 0x00RRGGBB (bytes B, G, R, unused)

#define CYK_BITMAP_INDEX8      1
#define CYK_BITMAP_RGB332      2
#define CYK_BITMAP_RGB24       3
#define CYK_BITMAP_RGBA32      4
#define CYK_BITMAP_INDEX8_OPAQUE 5
#define CYK_BITMAP_XRGB32      6  // 32-bit 0x00RRGGBB, the high-resolution framebuffer format

typedef struct {
    unsigned int width;
    unsigned int height;
    unsigned int stride;
    unsigned int format;
    const unsigned char* pixels;
} cyk_bitmap_t;

typedef struct {
    unsigned int width;
    unsigned int height;
    unsigned int pitch;
    unsigned int bits_per_pixel;
    unsigned int pixel_format;
    unsigned char* framebuffer; // NULL when the hardware framebuffer is planar.
} cyk_display_info_t;

// Level 2 Display / Graphics Driver Interface Table
typedef struct {
    cyk_module_header_t header;
    // 0=text, 1=VGA 640x480x16, 2=VGA 320x200x256, 3 aliases 1;
    // 4-8 = 640x480, 800x600, 1024x768, 1280x720, 1280x1024 with 32-bit colour
    // (needs a Bochs VBE compatible adapter: QEMU -vga std, VirtualBox).
    int (*set_mode)(int mode);
    int (*get_mode)(void);     // Returns active mode (0, 1, or 2)
    void (*put_pixel)(int x, int y, unsigned char color);
    void (*fill_rect)(int x, int y, int w, int h, unsigned char color);
    void (*clear)(unsigned char color);
    void (*draw_bitmap)(int x, int y, int w, int h, const unsigned char* data);
    unsigned char* (*get_framebuffer)(void);
    int (*get_info)(cyk_display_info_t* info);
    int (*draw_bitmap_ex)(int x, int y, const cyk_bitmap_t* bitmap);
    int (*set_palette)(unsigned int first, unsigned int count, const unsigned char* rgb8);
    // Physical address and byte size of the video memory behind the active
    // 32-bit linear mode; -1 in text and VGA modes.
    int (*get_linear_framebuffer)(unsigned int* physical, unsigned int* size);
} cyk_display_driver_t;

/* Pointer state reported by the mouse driver. */
typedef struct {
    int x, y;          // position, clamped to the bounds
    int buttons;       // bit 0 left, bit 1 right, bit 2 middle
    int wheel;         // wheel steps since the last poll (negative = up)
} cyk_mouse_state_t;

/* One decoded mouse packet. */
typedef struct {
    int dx, dy;        // movement; y grows downwards
    int buttons;       // bit 0 left, bit 1 right, bit 2 middle
    int wheel;         // wheel steps (negative = up)
} cyk_mouse_packet_t;

/* Level 2 Mouse Driver Interface Table */
typedef struct {
    cyk_module_header_t header;
    int (*poll)(cyk_mouse_state_t* out);           // process input; 0 on success
    void (*set_bounds)(int width, int height);     // position range (screen size)
    char hardware_name[32];
    // Decodes the next queued packet: 1 when *out was filled, 0 when no
    // complete packet is waiting, -19 (ENODEV) without a mouse. Packets read
    // here still move the position poll() reports.
    int (*read_packet)(cyk_mouse_packet_t* out);
} cyk_mouse_driver_t;

/* Level 2 Network Interface Controller (NIC) Driver Interface Table */
typedef struct {
    cyk_module_header_t header;
    int (*send_frame)(const unsigned char* data, unsigned int len);
    int (*receive_frame)(unsigned char* out_buf, unsigned int max_len);
    void (*get_mac)(unsigned char out_mac[6]);
    int (*link_up)(void);
    char hardware_name[32];
} cyk_net_driver_t;

#endif // MODULE_H
