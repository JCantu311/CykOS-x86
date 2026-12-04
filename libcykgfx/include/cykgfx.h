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
