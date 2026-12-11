/* cykgfx.h - CykOS 2D graphics library (libcykgfx).
 *
 * Surfaces of 32-bit pixels, clipping, filling, blitting with alpha, lines,
 * rounded rectangles, gradients, scaling, PSF bitmap fonts with Unicode text,
 * and PNG / JPEG / WebP / BMP images. Link with
 *     -lcykgfx -lpng -ljpeg -lwebp -lz
 *
 * Pixels. A surface holds premultiplied ARGB pixels: a uint32_t 0xAARRGGBB
 * whose colour channels are already multiplied by alpha, which is the same
 * memory layout as the CykOS framebuffer (B, G, R, A bytes). Colours passed
 * to drawing functions (gfx_color_t) are ordinary, non-premultiplied
 * 0xAARRGGBB values; the library converts them.
 *
 * Drawing. Unless a function says otherwise it draws "over": the colour is
 * blended onto what is there by its alpha, so GFX_RGBA(0, 0, 0, 128) darkens
 * by half and an opaque colour replaces. Every function draws only inside the
 * surface's clip rectangle, and coordinates may lie partly or entirely
 * outside the surface.
 *
 * Errors. Functions that create something return NULL and set errno
 * (ENOMEM, ENOENT, EINVAL for bad or unsupported data, ...). */
#ifndef CYKGFX_H
#define CYKGFX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t gfx_color_t; /* 0xAARRGGBB, straight (not premultiplied) alpha */

#define GFX_RGBA(r, g, b, a) \
    ((gfx_color_t)((((uint32_t)(a) & 0xFFu) << 24) | (((uint32_t)(r) & 0xFFu) << 16) | \
                   (((uint32_t)(g) & 0xFFu) << 8) | ((uint32_t)(b) & 0xFFu)))
#define GFX_RGB(r, g, b) GFX_RGBA(r, g, b, 255)
#define GFX_ALPHA(c) (((c) >> 24) & 0xFFu)
#define GFX_RED(c)   (((c) >> 16) & 0xFFu)
#define GFX_GREEN(c) (((c) >> 8) & 0xFFu)
#define GFX_BLUE(c)  ((c) & 0xFFu)
#define GFX_TRANSPARENT ((gfx_color_t)0)

/* ---- Rectangles ------------------------------------------------------- */

typedef struct {
    int x, y, w, h;
} gfx_rect_t;

static inline gfx_rect_t gfx_rect(int x, int y, int w, int h) {
    gfx_rect_t r = { x, y, w, h };
    return r;
}
static inline int gfx_rect_empty(gfx_rect_t r) { return r.w <= 0 || r.h <= 0; }
static inline int gfx_rect_contains(gfx_rect_t r, int x, int y) {
    return x >= r.x && y >= r.y && x - r.x < r.w && y - r.y < r.h;
}
/* The overlap of a and b; returns 0 (and an empty *out) if there is none. */
int gfx_rect_intersect(gfx_rect_t a, gfx_rect_t b, gfx_rect_t* out);
/* The smallest rectangle holding both; an empty rectangle counts as nothing. */
gfx_rect_t gfx_rect_union(gfx_rect_t a, gfx_rect_t b);

/* ---- Surfaces --------------------------------------------------------- */

#define GFX_SURFACE_OWNED  0x1u /* pixels are freed with the surface */
#define GFX_SURFACE_OPAQUE 0x2u /* the alpha byte is not used, every pixel is opaque
                                   (the screen); reads return alpha 255 */

typedef struct {
    uint32_t* pixels;   /* premultiplied ARGB; row y starts at pixels + y * stride */
    int width, height;
    int stride;         /* pixels per row, >= width */
    gfx_rect_t clip;    /* drawing is limited to this, always inside the surface */
    unsigned int flags;
} gfx_surface_t;

/* A new surface, cleared to transparent. */
gfx_surface_t* gfx_surface_create(int width, int height);
/* A surface over existing memory (a framebuffer, a shared buffer);
 * stride_bytes must be a multiple of 4. The memory is not freed. */
gfx_surface_t* gfx_surface_wrap(void* pixels, int width, int height, int stride_bytes,
                                unsigned int flags);
/* A copy of a surface: pixels, clip and the OPAQUE flag. */
gfx_surface_t* gfx_surface_copy(const gfx_surface_t* s);
void gfx_surface_destroy(gfx_surface_t* s);
/* A view of part of a surface that shares its pixels: drawing at (0, 0) of
 * the view draws at area.x, area.y of the parent. The view's clip is the
 * parent's clip moved into the view. Nothing needs to be freed. */
gfx_surface_t gfx_surface_view(const gfx_surface_t* parent, gfx_rect_t area);

/* Limits drawing to `clip` (intersected with the surface). */
void gfx_set_clip(gfx_surface_t* s, gfx_rect_t clip);
void gfx_reset_clip(gfx_surface_t* s);

/* ---- Pixels and colours ----------------------------------------------- */

uint32_t gfx_premultiply(gfx_color_t c);
gfx_color_t gfx_unpremultiply(uint32_t pixel);
/* Linear mix: t = 0 gives a, t = 255 gives b (alpha included). */
gfx_color_t gfx_color_mix(gfx_color_t a, gfx_color_t b, int t);

/* The colour at x, y (0 outside the surface). Ignores the clip. */
gfx_color_t gfx_get_pixel(const gfx_surface_t* s, int x, int y);
/* Replaces the pixel with `c` (no blending). */
void gfx_set_pixel(gfx_surface_t* s, int x, int y, gfx_color_t c);
void gfx_blend_pixel(gfx_surface_t* s, int x, int y, gfx_color_t c);

/* ---- Filling ---------------------------------------------------------- */

/* Sets every pixel in the clip to `c`, replacing what is there. */
void gfx_clear(gfx_surface_t* s, gfx_color_t c);
/* Like gfx_clear, limited to `r`. */
void gfx_clear_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c);
void gfx_fill_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c);
/* Vertical (top to bottom) or horizontal (left to right) gradient. */
#define GFX_GRADIENT_VERTICAL   0
#define GFX_GRADIENT_HORIZONTAL 1
void gfx_fill_gradient(gfx_surface_t* s, gfx_rect_t r, gfx_color_t from, gfx_color_t to,
                       int direction);
/* Draws `c` through an 8-bit coverage mask (0 = nothing, 255 = full); the
 * mask's top-left pixel lands on x, y. Text and shapes are drawn this way. */
void gfx_fill_mask(gfx_surface_t* s, int x, int y, const uint8_t* mask, int w, int h,
                   int mask_stride, gfx_color_t c);

/* ---- Shapes ----------------------------------------------------------- */

/* A one-pixel line including both end points. */
void gfx_draw_line(gfx_surface_t* s, int x0, int y0, int x1, int y1, gfx_color_t c);
/* An antialiased one-pixel line. */
void gfx_draw_line_aa(gfx_surface_t* s, int x0, int y0, int x1, int y1, gfx_color_t c);
/* A rectangle outline `thickness` pixels wide, inside r. */
void gfx_draw_rect(gfx_surface_t* s, gfx_rect_t r, int thickness, gfx_color_t c);
/* Rounded rectangles with antialiased corners; the radius is limited to half
 * the shorter side, so radius = w / 2 on a square gives a circle. */
void gfx_fill_rounded_rect(gfx_surface_t* s, gfx_rect_t r, int radius, gfx_color_t c);
void gfx_draw_rounded_rect(gfx_surface_t* s, gfx_rect_t r, int radius, int thickness,
                           gfx_color_t c);
void gfx_fill_circle(gfx_surface_t* s, int cx, int cy, int radius, gfx_color_t c);
void gfx_draw_circle(gfx_surface_t* s, int cx, int cy, int radius, int thickness, gfx_color_t c);

/* ---- The classic 3D look ---------------------------------------------- */

/* Colours of the gray, beveled look shared by the window server's frames,
 * the cykui widgets and the taskbar. Light comes from the top left. */
#define GFX_FACE        GFX_RGB(192, 192, 192) /* surfaces of controls */
#define GFX_LIGHT       GFX_RGB(223, 223, 223)
#define GFX_HILIGHT     GFX_RGB(255, 255, 255)
#define GFX_SHADOW      GFX_RGB(128, 128, 128)
#define GFX_DARK_SHADOW GFX_RGB(0, 0, 0)
#define GFX_SELECTED    GFX_RGB(0, 0, 128)     /* selected items, with white text */

/* Bevel styles, drawn inside r. The two-pixel ones are 2 pixels wide on
 * each side, the thin ones 1. */
#define GFX_BEVEL_RAISED      0 /* buttons */
#define GFX_BEVEL_PRESSED     1 /* a button held down */
#define GFX_BEVEL_SUNKEN      2 /* text fields, lists, check boxes */
#define GFX_BEVEL_WINDOW      3 /* window frames and menus */
#define GFX_BEVEL_THIN_RAISED 4
#define GFX_BEVEL_THIN_SUNKEN 5 /* status areas */
/* Draws the edges only; the inside is left as it is. */
void gfx_draw_bevel(gfx_surface_t* s, gfx_rect_t r, int style);
/* A horizontal groove `w` pixels long (two rows), as between menu items. */
void gfx_draw_etched_hline(gfx_surface_t* s, int x, int y, int w);
/* A vertical groove `h` pixels tall (two columns). */
void gfx_draw_etched_vline(gfx_surface_t* s, int x, int y, int h);
/* A checkerboard of two colours, as in scroll bar tracks; the pattern is
 * fixed to the surface, so neighbouring fills line up. */
void gfx_fill_dither(gfx_surface_t* s, gfx_rect_t r, gfx_color_t a, gfx_color_t b);
/* A dotted one-pixel outline inside r (keyboard focus). */
void gfx_draw_focus_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t c);
/* Small arrows centred in r, pointing up, down, left or right. */
#define GFX_ARROW_UP    0
#define GFX_ARROW_DOWN  1
#define GFX_ARROW_LEFT  2
#define GFX_ARROW_RIGHT 3
void gfx_draw_arrow(gfx_surface_t* s, gfx_rect_t r, int direction, gfx_color_t c);

/* ---- The one-bit look of CykOS-65 ------------------------------------- */

/* Black and white with 8 x 8 patterns for the grays: the look of CykOS-65,
 * the 6502 Cykomputer's system, kept here for programs that want it (and
 * for drawing in its style). Nothing here blends or antialiases. CykDE
 * itself uses the colour theme below. */
#define GFX_BLACK GFX_RGB(0, 0, 0)
#define GFX_WHITE GFX_RGB(255, 255, 255)

/* An 8 x 8 pattern: one byte a row, the high bit the leftmost pixel; a set
 * bit takes the foreground colour. Patterns are fixed to the surface (bit
 * x % 8 of row y % 8), so neighbouring fills line up. */
typedef struct {
    uint8_t rows[8];
} gfx_pattern_t;
#define GFX_PATTERN_WHITE ((gfx_pattern_t){ { 0, 0, 0, 0, 0, 0, 0, 0 } })
#define GFX_PATTERN_LIGHT ((gfx_pattern_t){ { 0x88, 0x00, 0x22, 0x00, 0x88, 0x00, 0x22, 0x00 } }) /* 12.5% */
#define GFX_PATTERN_LTGRAY ((gfx_pattern_t){ { 0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22 } }) /* 25% */
#define GFX_PATTERN_GRAY ((gfx_pattern_t){ { 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55 } })  /* 50% */
#define GFX_PATTERN_DKGRAY ((gfx_pattern_t){ { 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD } }) /* 75% */
#define GFX_PATTERN_BLACK ((gfx_pattern_t){ { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF } })
/* Fills r with `pattern`: set bits in `fg`, clear ones in `bg`. */
void gfx_fill_pattern(gfx_surface_t* s, gfx_rect_t r, gfx_pattern_t pattern, gfx_color_t fg, gfx_color_t bg);
/* Parses a pattern name (white, light, ltgray, gray, dkgray, black) or 16
 * hex digits (the eight rows); 0 if `text` is neither. */
int gfx_pattern_parse(const char* text, gfx_pattern_t* out);
/* Inverts the colour of every pixel in r (black <-> white), as a
 * highlighted menu item or a pressed box. */
void gfx_invert_rect(gfx_surface_t* s, gfx_rect_t r);
/* Dims what is drawn in r: every other pixel (a checkerboard) is set to
 * `bg`, as for disabled text and inactive titles. */
void gfx_dim_rect(gfx_surface_t* s, gfx_rect_t r, gfx_color_t bg);
/* A box with corners of `radius` pixels cut on a pixel grid (no
 * antialiasing): filled with `fill` (unless transparent), then outlined
 * `thickness` pixels deep in `line`. */
void gfx_draw_round_box(gfx_surface_t* s, gfx_rect_t r, int radius, int thickness, gfx_color_t line,
                        gfx_color_t fill);

/* The CykOS logo (data/branding), one-bit: GFX_CYKOS_LOGO_W x _H pixels
 * at scale 1, each pixel drawn as a `scale` x `scale` square. Set pixels
 * are drawn in `c`; clear ones are left alone, so fill the box first. */
#define GFX_CYKOS_LOGO_W 197
#define GFX_CYKOS_LOGO_H 96
void gfx_draw_cykos_logo(gfx_surface_t* s, int x, int y, int scale, gfx_color_t c);
/* The CykOS mark, the logo's C and arrow in GFX_CYKOS_MARK_SIZE pixels
 * square (for menus and icons), drawn the same way. */
#define GFX_CYKOS_MARK_SIZE 14
void gfx_draw_cykos_mark(gfx_surface_t* s, int x, int y, int scale, gfx_color_t c);
/* The same in colour: black, with the band across the C in the logo's
 * yellow, red and blue (CykOS-65 shows it as a gray pattern). */
void gfx_draw_cykos_logo_colour(gfx_surface_t* s, int x, int y, int scale, gfx_color_t ink);
void gfx_draw_cykos_mark_colour(gfx_surface_t* s, int x, int y, int scale, gfx_color_t ink);

/* ---- The CykDE theme ---------------------------------------------------- */

/* CykOS-x86's desktop colours (see desktop/README.md, "Design"). The logo's
 * three band colours tie it to CykOS-65; the rest is a calm blue-gray. */
#define GFX_CYK_YELLOW GFX_RGB(249, 220, 60)
#define GFX_CYK_RED GFX_RGB(224, 27, 36)
#define GFX_CYK_BLUE GFX_RGB(53, 132, 228)
#define GFX_THEME_INK GFX_RGB(28, 34, 48)            /* text and icons */
#define GFX_THEME_TEXT_DIM GFX_RGB(128, 136, 152)    /* disabled and secondary text */
#define GFX_THEME_NAVY GFX_RGB(27, 38, 64)           /* the Home tab and menu header */
#define GFX_THEME_NAVY_LIGHT GFX_RGB(46, 63, 101)
#define GFX_THEME_ACCENT GFX_CYK_BLUE                /* selection, focus, default buttons */
#define GFX_THEME_ACCENT_DARK GFX_RGB(33, 103, 196)
#define GFX_THEME_ACCENT_SOFT GFX_RGB(222, 234, 251) /* hover, unfocused selection */
#define GFX_THEME_WINDOW GFX_RGB(245, 246, 249)      /* window and dialog background */
#define GFX_THEME_SURFACE GFX_WHITE                  /* fields, lists, menus */
#define GFX_THEME_BORDER GFX_RGB(196, 202, 212)
#define GFX_THEME_BORDER_STRONG GFX_RGB(142, 151, 166)
#define GFX_THEME_BAR GFX_RGB(222, 227, 235)         /* the desktop's bar */
#define GFX_THEME_TAB GFX_RGB(238, 241, 245)
#define GFX_THEME_HOVER GFX_RGB(226, 231, 239)
#define GFX_THEME_PRESSED GFX_RGB(206, 213, 224)
#define GFX_THEME_TITLE GFX_RGB(250, 251, 252)       /* a focused title bar */
#define GFX_THEME_TITLE_INACTIVE GFX_RGB(233, 236, 241)
#define GFX_THEME_CLOSE GFX_RGB(220, 45, 52)         /* a close button under the pointer */
#define GFX_THEME_RADIUS 8                           /* windows, menus and dialogs */

/* A soft shadow under r (a rounded rectangle of `radius`), `size` pixels
 * deep and a little lower than r; draw it before r. */
void gfx_draw_shadow(gfx_surface_t* s, gfx_rect_t r, int radius, int size);
/* The band: yellow, red and blue thirds of r, stacked from the top as on
 * the logo (`across` 0) or side by side from the left (`across` 1). */
void gfx_draw_cykos_band(gfx_surface_t* s, gfx_rect_t r, int across);

/* Line icons, antialiased and centred in r (they suit 10 to 24 pixels). */
enum {
    GFX_ICON_CLOSE,    /* a cross */
    GFX_ICON_MINIMISE, /* a bar at the bottom */
    GFX_ICON_MAXIMISE, /* a square */
    GFX_ICON_RESTORE,  /* two overlapping squares */
    GFX_ICON_POWER,    /* a ring open at the top, with a stroke */
    GFX_ICON_RESTART,  /* a ring with an arrowhead */
    GFX_ICON_LOGOUT,   /* a door and an arrow leaving it */
    GFX_ICON_CHECK,    /* a tick */
    GFX_ICON_CHEVRON,  /* pointing down */
};
void gfx_draw_icon(gfx_surface_t* s, gfx_rect_t r, int icon, gfx_color_t c);
/* An antialiased line `width` pixels wide with round ends (x, y at pixel
 * centres). */
void gfx_stroke_line(gfx_surface_t* s, float x0, float y0, float x1, float y1, float width, gfx_color_t c);

/* ---- Copying between surfaces ------------------------------------------ */

/* Copies src_area of src (NULL: all of it) to dx, dy of dst, replacing the
 * pixels there. src and dst may be the same surface, with overlapping
 * areas (scrolling). */
void gfx_blit(gfx_surface_t* dst, int dx, int dy, const gfx_surface_t* src, const gfx_rect_t* src_area);
/* Draws src_area of src over dst, with an extra opacity (255 = as is). */
void gfx_blend(gfx_surface_t* dst, int dx, int dy, const gfx_surface_t* src,
               const gfx_rect_t* src_area, int opacity);
/* Scales src_area of src (NULL: all) into dst_area of dst. */
#define GFX_SCALE_SMOOTH 0x1 /* bilinear filtering; otherwise nearest pixel */
#define GFX_SCALE_BLEND  0x2 /* draw over dst instead of replacing */
void gfx_blit_scaled(gfx_surface_t* dst, gfx_rect_t dst_area, const gfx_surface_t* src,
                     const gfx_rect_t* src_area, int flags);

/* ---- Fonts and text --------------------------------------------------- */

/* A fixed-width bitmap font. Text is UTF-8; a character the font lacks is
 * drawn as U+FFFD (or '?'), and malformed UTF-8 counts one per byte. */
typedef struct gfx_font gfx_font_t;

/* Loads a PSF1 or PSF2 console font (.psf, .psfu), with its Unicode table. */
gfx_font_t* gfx_font_load(const char* path);
gfx_font_t* gfx_font_load_memory(const void* data, size_t size);
/* The built-in 8x16 font (Spleen); never NULL, never destroyed. */
gfx_font_t* gfx_font_default(void);
void gfx_font_destroy(gfx_font_t* f);

int gfx_font_width(const gfx_font_t* f);   /* cell width in pixels */
int gfx_font_height(const gfx_font_t* f);  /* cell height (line height) */
int gfx_font_has_glyph(const gfx_font_t* f, uint32_t codepoint);
/* Number of characters in `len` bytes of UTF-8 (len < 0: up to the NUL). */
int gfx_utf8_length(const char* text, int len);
/* Decodes one character at *text, moving past it; returns U+FFFD for a bad
 * byte. `end` may be NULL for NUL-terminated text. */
uint32_t gfx_utf8_next(const char** text, const char* end);
/* Width in pixels of a NUL-terminated string. */
int gfx_text_width(const gfx_font_t* f, const char* text);

#define GFX_TEXT_BOLD      0x1 /* drawn twice, one pixel apart */
#define GFX_TEXT_UNDERLINE 0x2
#define GFX_TEXT_INVERSE   0x4 /* cell background in c, glyph left clear */
/* Draws text with the top of its cells at y; returns the x after the last
 * character. gfx_draw_text_ex takes a byte length (< 0: up to the NUL). */
int gfx_draw_text(gfx_surface_t* s, const gfx_font_t* f, int x, int y, const char* text, gfx_color_t c);
int gfx_draw_text_ex(gfx_surface_t* s, const gfx_font_t* f, int x, int y, const char* text, int len,
                     gfx_color_t c, int flags);
int gfx_draw_glyph(gfx_surface_t* s, const gfx_font_t* f, int x, int y, uint32_t codepoint,
                   gfx_color_t c, int flags);

/* ---- Images ----------------------------------------------------------- */

/* Loads a PNG, JPEG, WebP or BMP file (recognised by content, not name)
 * into a new surface. Errors: ENOENT etc. from opening, EINVAL for bad or
 * unsupported data, EFBIG past 16384 pixels a side or 64 Mpixels, ENOMEM. */
gfx_surface_t* gfx_image_load(const char* path);
gfx_surface_t* gfx_image_load_memory(const void* data, size_t size);
/* Writes the surface as a PNG with alpha; 0, or -1 with errno. */
int gfx_image_save_png(const gfx_surface_t* s, const char* path);

/* ---- The screen -------------------------------------------------------- */

/* Switches the display to a 32-bit mode (4-8: 640x480, 800x600, 1024x768,
 * 1280x720, 1280x1024; 0 means 1024x768) and returns a
 * surface drawing straight to the framebuffer. Only one program at a time
 * owns the screen (EBUSY). Text written to the console while the screen is
 * owned is held and shown afterwards. */
gfx_surface_t* gfx_screen_open(int mode);
/* Releases the screen and returns to the text console. */
void gfx_screen_close(gfx_surface_t* screen);

#ifdef __cplusplus
}
#endif

#endif
