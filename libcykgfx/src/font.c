/* libcykgfx fonts: PSF1/PSF2 bitmap fonts with Unicode tables, UTF-8 text. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define PSF1_MAGIC0 0x36
#define PSF1_MAGIC1 0x04
#define PSF1_MODE512 0x01
#define PSF1_MODEHASTAB 0x02
#define PSF1_MODESEQ 0x04
#define PSF2_MAGIC 0x864AB572u
#define PSF2_HAS_UNICODE_TABLE 0x01u

#define FONT_FILE_MAX (4u * 1024u * 1024u)

typedef struct {
    uint32_t codepoint;
    uint32_t glyph;
} glyph_map_t;

struct gfx_font {
    int width, height;
    int row_bytes, glyph_bytes, count;
    const uint8_t* glyphs;
    uint8_t* data;          /* the file, owned unless built in */
    int16_t direct[256];    /* glyph of code points below 256, -1 if none */
    glyph_map_t* map;       /* the rest, sorted by code point */
    int map_count;
    int has_table;
    int fallback;           /* glyph drawn for missing characters */
    int underline_row;
};

/* ---- UTF-8 ------------------------------------------------------------ */

uint32_t gfx_utf8_next(const char** text, const char* end) {
    const unsigned char* p = (const unsigned char*)*text;
    size_t avail = end ? (size_t)(end - *text) : 4;
    if (!avail) return 0;
    unsigned char b = p[0];
    *text += 1;
    if (b < 0x80) return b;
    int extra;
    uint32_t cp, min;
    if (b >= 0xC2 && b <= 0xDF) { extra = 1; cp = b & 0x1Fu; min = 0x80; }
    else if (b >= 0xE0 && b <= 0xEF) { extra = 2; cp = b & 0x0Fu; min = 0x800; }
    else if (b >= 0xF0 && b <= 0xF4) { extra = 3; cp = b & 0x07u; min = 0x10000; }
    else return 0xFFFD;
    if ((size_t)extra >= avail && end) return 0xFFFD;
    for (int i = 1; i <= extra; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0xFFFD; /* also stops at a NUL */
        cp = (cp << 6) | (p[i] & 0x3Fu);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0xFFFD;
    *text += extra;
    return cp;
}

int gfx_utf8_length(const char* text, int len) {
    if (!text || len == 0) return 0;
    const char* end = len < 0 ? 0 : text + len;
    int n = 0;
    while (end ? text < end : *text) {
        gfx_utf8_next(&text, end);
        n++;
    }
    return n;
}

/* ---- Loading ---------------------------------------------------------- */

static int compare_map(const void* a, const void* b) {
    uint32_t x = ((const glyph_map_t*)a)->codepoint, y = ((const glyph_map_t*)b)->codepoint;
    return x < y ? -1 : x > y;
}

static int add_mapping(gfx_font_t* f, int* capacity, uint32_t cp, uint32_t glyph) {
    if (cp < 256) {
        if (f->direct[cp] < 0) f->direct[cp] = (int16_t)glyph;
        return 0;
    }
    if (f->map_count == *capacity) {
        int grown = *capacity ? *capacity * 2 : 256;
        glyph_map_t* m = (glyph_map_t*)realloc(f->map, (size_t)grown * sizeof(*m));
        if (!m) return -1;
        f->map = m;
        *capacity = grown;
    }
    f->map[f->map_count].codepoint = cp;
    f->map[f->map_count].glyph = glyph;
    f->map_count++;
    return 0;
}

static int glyph_index(const gfx_font_t* f, uint32_t cp) {
    if (!f->has_table) return cp < (uint32_t)f->count ? (int)cp : -1;
    if (cp < 256) return f->direct[cp];
    int lo = 0, hi = f->map_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (f->map[mid].codepoint == cp) return (int)f->map[mid].glyph;
        if (f->map[mid].codepoint < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

/* Reads the Unicode table: PSF1 has 16-bit code points per glyph ending in
 * 0xFFFF, PSF2 UTF-8 characters ending in 0xFF; 0xFFFE / 0xFE start
 * combining sequences, which are skipped. */
static int read_table(gfx_font_t* f, const uint8_t* p, const uint8_t* end, int psf2) {
    int capacity = 0;
    for (int glyph = 0; glyph < f->count && p < end; glyph++) {
        int in_sequence = 0;
        while (p < end) {
            if (!psf2) {
                if (end - p < 2) return -1;
                uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
                p += 2;
                if (v == 0xFFFF) break;
                if (v == 0xFFFE) in_sequence = 1;
                else if (!in_sequence && add_mapping(f, &capacity, v, (uint32_t)glyph) < 0) return -1;
            } else {
                if (*p == 0xFF) { p++; break; }
                if (*p == 0xFE) { p++; in_sequence = 1; continue; }
                const char* q = (const char*)p;
                uint32_t v = gfx_utf8_next(&q, (const char*)end);
                p = (const uint8_t*)q;
                if (!in_sequence && add_mapping(f, &capacity, v, (uint32_t)glyph) < 0) return -1;
            }
        }
    }
    qsort(f->map, (size_t)f->map_count, sizeof(*f->map), compare_map);
    return 0;
}

static int glyph_row_used(const gfx_font_t* f, int glyph, int row) {
    const uint8_t* g = f->glyphs + (size_t)glyph * (size_t)f->glyph_bytes + (size_t)row * (size_t)f->row_bytes;
    for (int i = 0; i < f->row_bytes; i++)
        if (g[i]) return 1;
    return 0;
}

static int parse_font(gfx_font_t* f, const uint8_t* d, size_t size) {
    memset(f, 0, sizeof(*f));
    for (int i = 0; i < 256; i++) f->direct[i] = -1;
    const uint8_t* table = 0;
    int psf2 = 0;
    if (size >= 4 && d[0] == PSF1_MAGIC0 && d[1] == PSF1_MAGIC1) {
        f->width = 8;
        f->height = d[3];
        f->row_bytes = 1;
        f->glyph_bytes = d[3];
        f->count = (d[2] & PSF1_MODE512) ? 512 : 256;
        f->has_table = (d[2] & (PSF1_MODEHASTAB | PSF1_MODESEQ)) != 0;
        f->glyphs = d + 4;
        if (f->height == 0 || 4 + (size_t)f->count * (size_t)f->glyph_bytes > size) return -1;
        table = f->glyphs + (size_t)f->count * (size_t)f->glyph_bytes;
    } else if (size >= 32 && ((uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 |
                              (uint32_t)d[3] << 24) == PSF2_MAGIC) {
        uint32_t h[8];
        for (int i = 0; i < 8; i++)
            h[i] = (uint32_t)d[i * 4] | (uint32_t)d[i * 4 + 1] << 8 | (uint32_t)d[i * 4 + 2] << 16 |
                   (uint32_t)d[i * 4 + 3] << 24;
        uint32_t header = h[2], flags = h[3], count = h[4], charsize = h[5], height = h[6], width = h[7];
        if (header < 32 || header > size || count == 0 || count > 65536 || width == 0 || width > 64 ||
            height == 0 || height > 128 || charsize < height * ((width + 7) / 8))
            return -1;
        if ((size - header) / charsize < count) return -1;
        f->width = (int)width;
        f->height = (int)height;
        f->row_bytes = (int)((width + 7) / 8);
        f->glyph_bytes = (int)charsize;
        f->count = (int)count;
        f->has_table = (flags & PSF2_HAS_UNICODE_TABLE) != 0;
        f->glyphs = d + header;
        table = f->glyphs + (size_t)count * charsize;
        psf2 = 1;
    } else {
        return -1;
    }
    if (f->has_table && read_table(f, table, d + size, psf2) < 0) {
        free(f->map);
        f->map = 0;
        return -1;
    }
    f->fallback = glyph_index(f, 0xFFFD);
    if (f->fallback < 0) f->fallback = glyph_index(f, '?');
    if (f->fallback < 0) f->fallback = 0;
    /* Underline on the lowest row of '_', or near the bottom of the cell. */
    f->underline_row = f->height - 2 > 0 ? f->height - 2 : 0;
    int under = glyph_index(f, '_');
    if (under >= 0)
        for (int row = f->height - 1; row >= 0; row--)
            if (glyph_row_used(f, under, row)) {
                f->underline_row = row;
                break;
            }
    return 0;
}

gfx_font_t* gfx_font_load_memory(const void* data, size_t size) {
    if (!data || size > FONT_FILE_MAX) {
        errno = data ? EFBIG : EINVAL;
        return 0;
    }
    gfx_font_t* f = (gfx_font_t*)malloc(sizeof(*f));
    uint8_t* copy = (uint8_t*)malloc(size ? size : 1);
    if (!f || !copy) {
        free(f);
        free(copy);
        errno = ENOMEM;
        return 0;
    }
    memcpy(copy, data, size);
    if (parse_font(f, copy, size) < 0) {
        free(f);
        free(copy);
        errno = EINVAL;
        return 0;
    }
    f->data = copy;
    return f;
}

gfx_font_t* gfx_font_load(const char* path) {
    uint8_t* buf;
    size_t size;
    if (gfx__read_file(path, FONT_FILE_MAX, &buf, &size) < 0) return 0;
    gfx_font_t* f = gfx_font_load_memory(buf, size);
    int saved = errno;
    free(buf);
    errno = saved;
    return f;
}

void gfx_font_destroy(gfx_font_t* f) {
    if (!f || f == gfx_font_default()) return;
    free(f->map);
    free(f->data);
    free(f);
}

/* The built-in font: the Spleen 8x16 file, included at build time. */
extern const uint8_t gfx__default_font_data[], gfx__default_font_end[];
__asm__(".section .rodata.gfx_default_font,\"a\"\n"
        ".global gfx__default_font_data\n"
        "gfx__default_font_data:\n"
        ".incbin \"" CYKGFX_DEFAULT_FONT "\"\n"
        ".global gfx__default_font_end\n"
        "gfx__default_font_end:\n"
        ".previous\n");

gfx_font_t* gfx_font_default(void) {
    static gfx_font_t font;
    static int ready;
    if (!ready) {
        if (parse_font(&font, gfx__default_font_data,
                       (size_t)(gfx__default_font_end - gfx__default_font_data)) < 0) {
            /* Cannot happen with the bundled file; keep a usable empty font. */
            memset(&font, 0, sizeof(font));
            font.width = 8;
            font.height = 16;
            font.row_bytes = 1;
            font.glyph_bytes = 16;
            font.glyphs = gfx__default_font_data;
        }
        ready = 1;
    }
    return &font;
}

/* ---- Metrics and drawing ---------------------------------------------- */

int gfx_font_width(const gfx_font_t* f) { return f->width; }
int gfx_font_height(const gfx_font_t* f) { return f->height; }

int gfx_font_has_glyph(const gfx_font_t* f, uint32_t cp) { return glyph_index(f, cp) >= 0; }

int gfx_text_width(const gfx_font_t* f, const char* text) { return gfx_utf8_length(text, -1) * f->width; }

static inline int glyph_bit(const uint8_t* row, int x) { return (row[x >> 3] >> (7 - (x & 7))) & 1; }

int gfx_draw_glyph(gfx_surface_t* s, const gfx_font_t* f, int x, int y, uint32_t cp, gfx_color_t c, int flags) {
    int w = f->width, h = f->height;
    gfx_rect_t a;
    if (!f->count || !gfx__clip(s, gfx_rect(x, y, w, h), &a)) return x + w;
    uint32_t p = gfx_premultiply(c);
    int opaque = (p >> 24) == 255;
    int glyph = glyph_index(f, cp);
    if (glyph < 0) glyph = f->fallback;
    const uint8_t* g = f->glyphs + (size_t)glyph * (size_t)f->glyph_bytes;
    int inverse = (flags & GFX_TEXT_INVERSE) != 0, bold = (flags & GFX_TEXT_BOLD) != 0;
    for (int py = a.y; py < a.y + a.h; py++) {
        int gy = py - y;
        const uint8_t* bits = g + (size_t)gy * (size_t)f->row_bytes;
        int underline = (flags & GFX_TEXT_UNDERLINE) && gy == f->underline_row;
        uint32_t* d = gfx__row(s, py);
        for (int px = a.x; px < a.x + a.w; px++) {
            int gx = px - x;
            int on = underline || glyph_bit(bits, gx) || (bold && gx > 0 && glyph_bit(bits, gx - 1));
            if (on == inverse) continue;
            d[px] = opaque ? p : gfx__over(d[px], p);
        }
    }
    return x + w;
}

int gfx_draw_text_ex(gfx_surface_t* s, const gfx_font_t* f, int x, int y, const char* text, int len,
                     gfx_color_t c, int flags) {
    const char* end = len < 0 ? 0 : text + len;
    /* Rows outside the clip draw nothing; still measure the text. */
    if (y >= s->clip.y + s->clip.h || y + f->height <= s->clip.y)
        return x + gfx_utf8_length(text, len) * f->width;
    while (end ? text < end : *text) {
        uint32_t cp = gfx_utf8_next(&text, end);
        if (x >= s->clip.x + s->clip.w) {
            x += f->width; /* past the right edge: only count */
            continue;
        }
        x = gfx_draw_glyph(s, f, x, y, cp, c, flags);
    }
    return x;
}

int gfx_draw_text(gfx_surface_t* s, const gfx_font_t* f, int x, int y, const char* text, gfx_color_t c) {
    return gfx_draw_text_ex(s, f, x, y, text, -1, c, 0);
}
