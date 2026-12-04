/* libcykgfx images: PNG (libpng), JPEG (libjpeg-turbo), WebP (libwebp) and
 * BMP decoding into premultiplied surfaces, and PNG writing. */
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>
#include <png.h>
#include <webp/decode.h>

#include "internal.h"

#define IMAGE_FILE_MAX (256u * 1024u * 1024u)

/* Converts a surface of straight-alpha pixels to premultiplied. */
static void premultiply_all(gfx_surface_t* s) {
    for (int y = 0; y < s->height; y++) {
        uint32_t* row = gfx__row(s, y);
        for (int x = 0; x < s->width; x++) {
            uint32_t a = row[x] >> 24;
            if (a != 255) row[x] = a ? gfx_premultiply(row[x]) : 0;
        }
    }
}

static gfx_surface_t* fail(gfx_surface_t* s, int error) {
    gfx_surface_destroy(s);
    errno = error;
    return 0;
}

/* ---- PNG -------------------------------------------------------------- */

static gfx_surface_t* load_png(const uint8_t* data, size_t size) {
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, data, size)) return fail(0, EINVAL);
    gfx_surface_t* s = gfx_surface_create((int)img.width, (int)img.height);
    if (!s) {
        int e = errno;
        png_image_free(&img);
        return fail(0, e);
    }
    img.format = PNG_FORMAT_BGRA; /* memory order of 0xAARRGGBB */
    if (!png_image_finish_read(&img, 0, s->pixels, s->stride * 4, 0)) {
        png_image_free(&img);
        return fail(s, EINVAL);
    }
    premultiply_all(s);
    return s;
}

int gfx_image_save_png(const gfx_surface_t* s, const char* path) {
    uint32_t* straight = (uint32_t*)malloc((size_t)s->width * (size_t)s->height * 4);
    if (!straight) {
        errno = ENOMEM;
        return -1;
    }
    for (int y = 0; y < s->height; y++) {
        const uint32_t* row = gfx__row(s, y);
        for (int x = 0; x < s->width; x++)
            straight[(size_t)y * (size_t)s->width + (size_t)x] = gfx_unpremultiply(gfx__read(s, row[x]));
    }
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    img.width = (png_uint_32)s->width;
    img.height = (png_uint_32)s->height;
    img.format = PNG_FORMAT_BGRA;
    png_alloc_size_t bytes = 0;
    /* First pass sizes the file, the second writes it. */
    if (!png_image_write_to_memory(&img, 0, &bytes, 0, straight, s->width * 4, 0) || !bytes) {
        free(straight);
        errno = EINVAL;
        return -1;
    }
    void* out = malloc(bytes);
    int ok = out && png_image_write_to_memory(&img, out, &bytes, 0, straight, s->width * 4, 0);
    free(straight);
    if (!ok) {
        free(out);
        errno = out ? EINVAL : ENOMEM;
        return -1;
    }
    FILE* fp = fopen(path, "wb");
    if (!fp) {
        free(out);
        return -1;
    }
    size_t written = fwrite(out, 1, bytes, fp);
    free(out);
    if (fclose(fp) != 0 || written != bytes) {
        if (!errno) errno = EIO;
        return -1;
    }
    return 0;
}

/* ---- JPEG ------------------------------------------------------------- */

typedef struct {
    struct jpeg_error_mgr base;
    jmp_buf jump;
} jpeg_error_t;

static void jpeg_fail(j_common_ptr info) { longjmp(((jpeg_error_t*)info->err)->jump, 1); }
static void jpeg_quiet(j_common_ptr info) { (void)info; }

static gfx_surface_t* load_jpeg(const uint8_t* data, size_t size) {
    struct jpeg_decompress_struct info;
    jpeg_error_t err;
    gfx_surface_t* volatile s = 0;
    uint8_t* volatile cmyk = 0;
    info.err = jpeg_std_error(&err.base);
    err.base.error_exit = jpeg_fail;
    err.base.output_message = jpeg_quiet;
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&info);
        free(cmyk);
        return fail(s, s ? EINVAL : (errno ? errno : EINVAL));
    }
    jpeg_create_decompress(&info);
    jpeg_mem_src(&info, data, (unsigned long)size);
    jpeg_read_header(&info, TRUE);
    int is_cmyk = info.jpeg_color_space == JCS_CMYK || info.jpeg_color_space == JCS_YCCK;
    info.out_color_space = is_cmyk ? JCS_CMYK : JCS_EXT_BGRA;
    jpeg_start_decompress(&info);
    errno = 0;
    s = gfx_surface_create((int)info.output_width, (int)info.output_height);
    if (!s) {
        int e = errno;
        jpeg_destroy_decompress(&info);
        return fail(0, e);
    }
    if (is_cmyk) {
        cmyk = (uint8_t*)malloc((size_t)info.output_width * 4);
        if (!cmyk) {
            jpeg_destroy_decompress(&info);
            return fail(s, ENOMEM);
        }
    }
    while (info.output_scanline < info.output_height) {
        int y = (int)info.output_scanline;
        JSAMPROW row = is_cmyk ? (JSAMPROW)cmyk : (JSAMPROW)gfx__row(s, y);
        jpeg_read_scanlines(&info, &row, 1);
        if (is_cmyk) {
            /* Adobe CMYK JPEGs store inverted values: the channel times K. */
            uint32_t* d = gfx__row(s, y);
            for (unsigned int x = 0; x < info.output_width; x++) {
                const uint8_t* p = cmyk + x * 4;
                uint32_t k = p[3];
                d[x] = 0xFF000000u | (((uint32_t)p[0] * k + 127) / 255) << 16 |
                       (((uint32_t)p[1] * k + 127) / 255) << 8 | (((uint32_t)p[2] * k + 127) / 255);
            }
        }
    }
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    free(cmyk);
    return s;
}

/* ---- WebP ------------------------------------------------------------- */

static gfx_surface_t* load_webp(const uint8_t* data, size_t size) {
    int w, h;
    if (!WebPGetInfo(data, size, &w, &h)) return fail(0, EINVAL);
    gfx_surface_t* s = gfx_surface_create(w, h);
    if (!s) return 0;
    if (!WebPDecodeBGRAInto(data, size, (uint8_t*)s->pixels, (size_t)s->stride * 4 * (size_t)h, s->stride * 4))
        return fail(s, EINVAL);
    premultiply_all(s);
    return s;
}

/* ---- BMP -------------------------------------------------------------- */

static uint32_t le16(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t* p) { return le16(p) | le16(p + 2) << 16; }

/* Extracts the channel selected by mask, scaled to 8 bits. */
static uint32_t mask_channel(uint32_t v, uint32_t mask) {
    if (!mask) return 0;
    int shift = 0, bits = 0;
    while (!((mask >> shift) & 1)) shift++;
    while (shift + bits < 32 && ((mask >> (shift + bits)) & 1)) bits++;
    uint32_t c = (v & mask) >> shift;
    uint32_t max = bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
    return (c * 255 + max / 2) / max;
}

static gfx_surface_t* load_bmp(const uint8_t* d, size_t size) {
    if (size < 26) return fail(0, EINVAL);
    uint32_t offset = le32(d + 10), header = le32(d + 14);
    if (header < 40 || 14 + (size_t)header > size || offset >= size) return fail(0, EINVAL);
    int32_t width = (int32_t)le32(d + 18), height = (int32_t)le32(d + 22);
    uint32_t bpp = le16(d + 28), compression = le32(d + 30), colors = le32(d + 46);
    int top_down = height < 0;
    if (top_down) height = -height;
    if (width <= 0 || height <= 0) return fail(0, EINVAL);
    uint32_t rmask = 0, gmask = 0, bmask = 0, amask = 0;
    if (compression == 3 || compression == 6) { /* BI_BITFIELDS, BI_ALPHABITFIELDS */
        const uint8_t* m = d + 54; /* after a 40-byte header, or inside a V2+ one */
        if ((size_t)(m - d) + (compression == 6 || header >= 56 ? 16 : 12) > size) return fail(0, EINVAL);
        rmask = le32(m);
        gmask = le32(m + 4);
        bmask = le32(m + 8);
        if (compression == 6 || header >= 56) amask = le32(m + 12);
        if (bpp != 16 && bpp != 32) return fail(0, EINVAL);
    } else if (compression != 0) {
        return fail(0, EINVAL); /* RLE and embedded JPEG/PNG are not supported */
    } else if (bpp == 16) {
        rmask = 0x7C00;
        gmask = 0x03E0;
        bmask = 0x001F;
    }
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return fail(0, EINVAL);
    const uint8_t* palette = d + 14 + header;
    uint32_t palette_size = bpp <= 8 ? (colors ? colors : 1u << bpp) : 0;
    if (palette_size > 256 || (size_t)(palette - d) + (size_t)palette_size * 4 > size) return fail(0, EINVAL);
    size_t row_bytes = (((size_t)width * bpp + 31) / 32) * 4;
    if ((size_t)height > (size - offset) / row_bytes) return fail(0, EINVAL);
    gfx_surface_t* s = gfx_surface_create(width, height);
    if (!s) return 0;
    int any_alpha = 0;
    for (int y = 0; y < height; y++) {
        const uint8_t* src = d + offset + (size_t)(top_down ? y : height - 1 - y) * row_bytes;
        uint32_t* dst = gfx__row(s, y);
        for (int x = 0; x < width; x++) {
            uint32_t px;
            if (bpp <= 8) {
                uint32_t bit = (uint32_t)x * bpp;
                uint32_t index = (src[bit / 8] >> (8 - bpp - bit % 8)) & ((1u << bpp) - 1);
                if (index >= palette_size) index = 0;
                const uint8_t* c = palette + index * 4;
                px = 0xFF000000u | (uint32_t)c[2] << 16 | (uint32_t)c[1] << 8 | c[0];
            } else if (bpp == 24) {
                const uint8_t* c = src + x * 3;
                px = 0xFF000000u | (uint32_t)c[2] << 16 | (uint32_t)c[1] << 8 | c[0];
            } else {
                uint32_t v = bpp == 16 ? le16(src + x * 2) : le32(src + x * 4);
                if (bpp == 32 && !rmask) {
                    px = v | 0xFF000000u; /* BI_RGB: the fourth byte is unused */
                } else {
                    uint32_t a = amask ? mask_channel(v, amask) : 255;
                    if (a != 255) any_alpha = 1;
                    px = a << 24 | mask_channel(v, rmask) << 16 | mask_channel(v, gmask) << 8 |
                         mask_channel(v, bmask);
                }
            }
            dst[x] = px;
        }
    }
    if (any_alpha) premultiply_all(s);
    return s;
}

/* ---- Entry points ------------------------------------------------------ */

gfx_surface_t* gfx_image_load_memory(const void* data, size_t size) {
    const uint8_t* d = (const uint8_t*)data;
    if (!d || size < 12) return fail(0, EINVAL);
    if (d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return load_png(d, size);
    if (d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return load_jpeg(d, size);
    if (!memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) return load_webp(d, size);
    if (d[0] == 'B' && d[1] == 'M') return load_bmp(d, size);
    return fail(0, EINVAL);
}

gfx_surface_t* gfx_image_load(const char* path) {
    uint8_t* buf;
    size_t size;
    if (gfx__read_file(path, IMAGE_FILE_MAX, &buf, &size) < 0) return 0;
    gfx_surface_t* s = gfx_image_load_memory(buf, size);
    int saved = errno;
    free(buf);
    errno = saved;
    return s;
}
