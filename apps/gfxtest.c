/* gfxtest - checks libcykgfx: surfaces, blending, shapes, fonts and images.
 *   gfxtest                    run the checks (images from /usr/share/tests/gfx)
 *   gfxtest demo [MODE] [SECS] draw a sample scene on the screen and hold it
 *   gfxtest shot FILE.png      draw the scene off screen (1024x768), save it */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cykgfx.h>
#include <cykos/syscall.h>

#define ASSETS "/usr/share/tests/gfx/"
#define FONTS "/usr/share/fonts/"

static int failures;

static void check(int ok, const char* what, int value) {
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", what, value);
    if (!ok) failures++;
}

static unsigned int now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

/* The pattern of the lossless test images (tests/gfx/make_assets.py). */
static gfx_color_t pattern(int x, int y) {
    return GFX_RGBA(x * 7, y * 11, x * y, x * 13 + y * 5);
}

static int channel_diff(uint32_t a, uint32_t b) {
    int worst = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        int d = (int)((a >> shift) & 255) - (int)((b >> shift) & 255);
        if (d < 0) d = -d;
        if (d > worst) worst = d;
    }
    return worst;
}

static gfx_surface_t* pattern_surface(int w, int h) {
    gfx_surface_t* s = gfx_surface_create(w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) gfx_set_pixel(s, x, y, pattern(x, y));
    return s;
}

static int count_alpha(const gfx_surface_t* s, gfx_rect_t r) {
    int n = 0;
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++)
            if (s->pixels[y * s->stride + x] >> 24) n++;
    return n;
}

static long sum_alpha(const gfx_surface_t* s) {
    long n = 0;
    for (int y = 0; y < s->height; y++)
        for (int x = 0; x < s->width; x++) n += s->pixels[y * s->stride + x] >> 24;
    return n;
}

static int same_pixels(const gfx_surface_t* a, const gfx_surface_t* b) {
    if (a->width != b->width || a->height != b->height) return 0;
    for (int y = 0; y < a->height; y++)
        if (memcmp(a->pixels + y * a->stride, b->pixels + y * b->stride, (size_t)a->width * 4)) return 0;
    return 1;
}

static void test_rects(void) {
    gfx_rect_t r = { 0, 0, 0, 0 };
    check(gfx_rect_intersect(gfx_rect(0, 0, 10, 10), gfx_rect(5, -5, 10, 10), &r) && r.x == 5 && r.y == 0 &&
              r.w == 5 && r.h == 5,
          "rectangle intersection", r.w);
    check(!gfx_rect_intersect(gfx_rect(0, 0, 10, 10), gfx_rect(10, 0, 5, 5), &r) && gfx_rect_empty(r),
          "touching rectangles do not intersect", r.w);
    r = gfx_rect_union(gfx_rect(0, 0, 0, 0), gfx_rect(3, 4, 5, 6));
    gfx_rect_t u = gfx_rect_union(r, gfx_rect(-2, 0, 1, 1));
    check(r.x == 3 && r.w == 5 && u.x == -2 && u.w == 10 && u.h == 10, "rectangle union ignores empty ones", u.w);
}

static void test_surfaces(void) {
    gfx_surface_t* s = gfx_surface_create(31, 17);
    check(s && s->stride == 31 && count_alpha(s, gfx_rect(0, 0, 31, 17)) == 0 && s->pixels[30 + 16 * 31] == 0,
          "a new surface is transparent", s ? s->stride : -1);
    errno = 0;
    check(!gfx_surface_create(0, 5) && errno == EINVAL, "zero size is refused (EINVAL)", errno);
    errno = 0;
    check(!gfx_surface_create(20000, 10) && errno == EFBIG, "oversized surfaces are refused (EFBIG)", errno);

    check(gfx_premultiply(0x80FF0000) == 0x80800000 && gfx_unpremultiply(0x80800000) == 0x80FF0000 &&
              gfx_premultiply(0x00FFFFFF) == 0,
          "premultiplied alpha conversions", (int)gfx_premultiply(0x80FF0000));
    int bad = 0;
    for (int a = 1; a < 256; a++)
        for (int v = 0; v < 256; v++) {
            gfx_color_t c = GFX_RGBA(v, 255 - v, v / 2, a);
            int tolerance = (255 + a - 1) / a;
            if (channel_diff(gfx_unpremultiply(gfx_premultiply(c)), c) > tolerance) bad++;
        }
    check(!bad, "premultiply round trip within quantisation, all alphas", bad);
    check(gfx_color_mix(GFX_RGB(0, 0, 0), GFX_RGB(255, 100, 2), 128) == GFX_RGB(128, 50, 1),
          "colour mix", (int)gfx_color_mix(GFX_RGB(0, 0, 0), GFX_RGB(255, 100, 2), 128));

    gfx_clear(s, GFX_RGB(255, 0, 0));
    check(gfx_get_pixel(s, 0, 0) == GFX_RGB(255, 0, 0) && gfx_get_pixel(s, 30, 16) == GFX_RGB(255, 0, 0) &&
              gfx_get_pixel(s, 31, 0) == 0,
          "clear fills the surface; reads outside give 0", (int)gfx_get_pixel(s, 30, 16));
    gfx_fill_rect(s, gfx_rect(-5, -5, 10, 8), GFX_RGB(0, 0, 255));
    check(gfx_get_pixel(s, 4, 2) == GFX_RGB(0, 0, 255) && gfx_get_pixel(s, 5, 2) == GFX_RGB(255, 0, 0) &&
              gfx_get_pixel(s, 4, 3) == GFX_RGB(255, 0, 0),
          "fill rect clips at the surface edge", 0);
    gfx_clear(s, GFX_RGB(0, 0, 0));
    gfx_fill_rect(s, gfx_rect(0, 0, 4, 4), GFX_RGBA(255, 255, 255, 128));
    check(s->pixels[0] == 0xFF808080, "half white over black is grey 0x80", (int)s->pixels[0]);
    gfx_clear(s, GFX_TRANSPARENT);
    gfx_fill_rect(s, gfx_rect(0, 0, 4, 4), GFX_RGBA(255, 0, 0, 128));
    check(gfx_get_pixel(s, 1, 1) == GFX_RGBA(255, 0, 0, 128), "translucent over transparent keeps its alpha",
          (int)gfx_get_pixel(s, 1, 1));
    gfx_fill_rect(s, gfx_rect(0, 0, 4, 4), GFX_RGBA(0, 0, 255, 128));
    gfx_color_t two = gfx_get_pixel(s, 1, 1);
    check(GFX_ALPHA(two) == 192 && channel_diff(two, GFX_RGBA(85, 0, 170, 192)) <= 1,
          "two translucent layers combine", (int)two);

    gfx_clear(s, GFX_TRANSPARENT);
    gfx_set_clip(s, gfx_rect(2, 2, 3, 3));
    gfx_fill_rect(s, gfx_rect(0, 0, 31, 17), GFX_RGB(1, 2, 3));
    gfx_draw_line(s, 0, 0, 30, 16, GFX_RGB(1, 2, 3));
    check(count_alpha(s, gfx_rect(0, 0, 31, 17)) == 9, "drawing stays inside the clip", count_alpha(s, gfx_rect(0, 0, 31, 17)));
    gfx_reset_clip(s);

    gfx_clear(s, GFX_TRANSPARENT);
    gfx_set_clip(s, gfx_rect(0, 0, 12, 12));
    gfx_surface_t v = gfx_surface_view(s, gfx_rect(10, 5, 8, 8));
    gfx_fill_rect(&v, gfx_rect(0, 0, 100, 100), GFX_RGB(9, 9, 9));
    gfx_reset_clip(s);
    check(v.width == 8 && v.clip.w == 2 && v.clip.h == 7 && gfx_get_pixel(s, 10, 5) == GFX_RGB(9, 9, 9) &&
              gfx_get_pixel(s, 11, 11) == GFX_RGB(9, 9, 9) && gfx_get_pixel(s, 12, 5) == 0 &&
              count_alpha(s, gfx_rect(0, 0, 31, 17)) == 14,
          "a view draws into its parent, inside the parent's clip", count_alpha(s, gfx_rect(0, 0, 31, 17)));

    gfx_clear(s, GFX_TRANSPARENT);
    gfx_fill_gradient(s, gfx_rect(0, 0, 31, 17), GFX_RGB(0, 0, 0), GFX_RGB(255, 255, 255), GFX_GRADIENT_VERTICAL);
    check(gfx_get_pixel(s, 5, 0) == GFX_RGB(0, 0, 0) && gfx_get_pixel(s, 5, 16) == GFX_RGB(255, 255, 255) &&
              gfx_get_pixel(s, 5, 8) == GFX_RGB(128, 128, 128),
          "vertical gradient", (int)gfx_get_pixel(s, 5, 8));
    gfx_fill_gradient(s, gfx_rect(0, 0, 31, 17), GFX_RGB(255, 0, 0), GFX_RGB(0, 0, 255), GFX_GRADIENT_HORIZONTAL);
    check(gfx_get_pixel(s, 0, 3) == GFX_RGB(255, 0, 0) && gfx_get_pixel(s, 30, 3) == GFX_RGB(0, 0, 255),
          "horizontal gradient", (int)gfx_get_pixel(s, 30, 3));

    gfx_clear(s, GFX_RGB(0, 0, 0));
    uint8_t mask[3] = { 0, 128, 255 };
    gfx_fill_mask(s, 3, 3, mask, 3, 1, 3, GFX_RGB(255, 255, 255));
    check(gfx_get_pixel(s, 3, 3) == GFX_RGB(0, 0, 0) && gfx_get_pixel(s, 4, 3) == GFX_RGB(128, 128, 128) &&
              gfx_get_pixel(s, 5, 3) == GFX_RGB(255, 255, 255),
          "coverage mask", (int)gfx_get_pixel(s, 4, 3));
    gfx_surface_destroy(s);
}

static void test_blits(void) {
    gfx_surface_t* src = pattern_surface(20, 12);
    gfx_surface_t* dst = gfx_surface_create(16, 16);
    gfx_blit(dst, -2, -3, src, 0);
    check(dst->pixels[0] == src->pixels[3 * 20 + 2] && dst->pixels[15 * 16 + 15] == 0 &&
              dst->pixels[8 * 16 + 15] == src->pixels[11 * 20 + 17],
          "blit at a negative position clips", 0);
    gfx_clear(dst, GFX_TRANSPARENT);
    gfx_rect_t area = gfx_rect(15, 8, 10, 10);
    gfx_blit(dst, 0, 0, src, &area);
    check(dst->pixels[0] == src->pixels[8 * 20 + 15] && dst->pixels[3 * 16 + 4] == src->pixels[11 * 20 + 19] &&
              dst->pixels[4 * 16] == 0 && dst->pixels[5] == 0,
          "blit of an area reaching outside the source", 0);

    /* Scrolling within one surface, both ways, against a fresh copy. */
    gfx_surface_t* a = pattern_surface(20, 12);
    gfx_surface_t* ref = gfx_surface_copy(a);
    check(ref && same_pixels(a, ref), "surface copy", 0);
    gfx_rect_t rows = gfx_rect(0, 1, 20, 11);
    gfx_blit(a, 0, 0, a, &rows); /* up one row */
    int ok = 1;
    for (int y = 0; y < 11; y++)
        if (memcmp(a->pixels + y * 20, ref->pixels + (y + 1) * 20, 80)) ok = 0;
    gfx_surface_t* b = gfx_surface_copy(ref);
    gfx_rect_t top = gfx_rect(1, 0, 19, 9);
    gfx_blit(b, 0, 3, b, &top); /* down three rows and left one column */
    for (int y = 3; y < 12; y++)
        if (memcmp(b->pixels + y * 20, ref->pixels + (y - 3) * 20 + 1, 19 * 4)) ok = 0;
    check(ok, "overlapping blits within a surface (scrolling)", 0);

    gfx_clear(dst, GFX_RGB(0, 0, 0));
    gfx_surface_t* white = gfx_surface_create(4, 4);
    gfx_clear(white, GFX_RGB(255, 255, 255));
    gfx_blend(dst, 0, 0, white, 0, 128);
    check(dst->pixels[0] == 0xFF808080 && dst->pixels[4] == 0xFF000000, "blend with opacity", (int)dst->pixels[0]);

    /* An opaque surface (the screen) has no alpha byte. */
    uint32_t raw[4] = { 0x00112233, 0x00445566, 0x00778899, 0x00AABBCC };
    gfx_surface_t* screen = gfx_surface_wrap(raw, 2, 2, 8, GFX_SURFACE_OPAQUE);
    gfx_clear(dst, GFX_TRANSPARENT);
    gfx_blend(dst, 0, 0, screen, 0, 255);
    gfx_blit(dst, 4, 0, screen, 0);
    check(dst->pixels[0] == 0xFF112233 && dst->pixels[16 + 1] == 0xFFAABBCC && dst->pixels[4] == 0xFF112233 &&
              gfx_get_pixel(screen, 1, 0) == 0xFF445566,
          "an opaque source counts as alpha 255", (int)dst->pixels[0]);

    gfx_surface_t* big = gfx_surface_create(40, 24);
    gfx_blit_scaled(big, gfx_rect(0, 0, 40, 24), src, 0, 0);
    ok = 1;
    for (int y = 0; y < 12; y++)
        for (int x = 0; x < 20; x++)
            if (big->pixels[(2 * y + 1) * 40 + 2 * x + 1] != src->pixels[y * 20 + x] ||
                big->pixels[(2 * y) * 40 + 2 * x] != src->pixels[y * 20 + x])
                ok = 0;
    check(ok, "nearest scaling by 2 repeats each pixel", 0);

    gfx_surface_t* two = gfx_surface_create(2, 1);
    gfx_set_pixel(two, 0, 0, GFX_RGB(0, 0, 0));
    gfx_set_pixel(two, 1, 0, GFX_RGB(255, 255, 255));
    gfx_surface_t* wide = gfx_surface_create(8, 1);
    gfx_blit_scaled(wide, gfx_rect(0, 0, 8, 1), two, 0, GFX_SCALE_SMOOTH);
    ok = wide->pixels[0] == 0xFF000000 && wide->pixels[7] == 0xFFFFFFFF;
    for (int x = 1; x < 8; x++)
        if ((wide->pixels[x] & 0xFF) < (wide->pixels[x - 1] & 0xFF)) ok = 0;
    check(ok && (wide->pixels[3] & 0xFF) > 40 && (wide->pixels[3] & 0xFF) < 128, "smooth scaling interpolates",
          (int)(wide->pixels[3] & 0xFF));

    gfx_surface_t* flat = gfx_surface_create(64, 64);
    gfx_clear(flat, GFX_RGBA(10, 200, 77, 180));
    gfx_surface_t* small = gfx_surface_create(13, 9);
    gfx_blit_scaled(small, gfx_rect(0, 0, 13, 9), flat, 0, GFX_SCALE_SMOOTH);
    ok = 1;
    for (int i = 0; i < 13 * 9; i++)
        if (small->pixels[i] != flat->pixels[0]) ok = 0;
    check(ok, "smooth scaling keeps a flat colour exact", (int)small->pixels[0]);

    gfx_surface_destroy(src);
    gfx_surface_destroy(dst);
    gfx_surface_destroy(a);
    gfx_surface_destroy(b);
    gfx_surface_destroy(ref);
    gfx_surface_destroy(white);
    gfx_surface_destroy(screen);
    gfx_surface_destroy(big);
    gfx_surface_destroy(two);
    gfx_surface_destroy(wide);
    gfx_surface_destroy(flat);
    gfx_surface_destroy(small);
}

/* The one-bit look: patterns, inverting, dimming and rounded boxes. Every
 * pixel these draw is exactly black or white. */
static void test_mono(void) {
    const gfx_color_t K = GFX_BLACK, W = GFX_WHITE;
    gfx_surface_t* s = gfx_surface_create(24, 20);
    if (!s) return;
    gfx_fill_pattern(s, gfx_rect(0, 0, 24, 20), GFX_PATTERN_GRAY, K, W);
    int ok = 1;
    for (int y = 0; y < 20; y++)
        for (int x = 0; x < 24; x++) ok &= gfx_get_pixel(s, x, y) == (((x + y) & 1) ? W : K);
    check(ok, "the gray pattern is a checkerboard anchored at (0, 0)", 0);

    gfx_pattern_t p, q;
    check(gfx_pattern_parse("gray", &p) && !memcmp(&p, &GFX_PATTERN_GRAY, sizeof(p)) &&
              gfx_pattern_parse("8040201008040201", &q) && q.rows[0] == 0x80 && q.rows[7] == 0x01 &&
              !gfx_pattern_parse("80402010080402", &q) && !gfx_pattern_parse("80402010080402zz", &q) &&
              !gfx_pattern_parse("grey", &q),
          "patterns are parsed by name or as 16 hex digits", 0);

    gfx_clear(s, W);
    gfx_fill_rect(s, gfx_rect(0, 0, 12, 20), K);
    gfx_set_pixel(s, 20, 5, GFX_RGB(255, 0, 0));
    gfx_invert_rect(s, gfx_rect(0, 0, 24, 20));
    check(gfx_get_pixel(s, 3, 3) == W && gfx_get_pixel(s, 15, 3) == K && gfx_get_pixel(s, 20, 5) == GFX_RGB(0, 255, 255),
          "inverting swaps black and white", (int)gfx_get_pixel(s, 20, 5));
    gfx_invert_rect(s, gfx_rect(0, 0, 24, 20));
    check(gfx_get_pixel(s, 3, 3) == K && gfx_get_pixel(s, 20, 5) == GFX_RGB(255, 0, 0), "inverting twice undoes it", 0);

    gfx_clear(s, K);
    gfx_dim_rect(s, gfx_rect(2, 3, 10, 6), W);
    int white = 0;
    ok = gfx_get_pixel(s, 1, 3) == K && gfx_get_pixel(s, 12, 3) == K;
    for (int y = 3; y < 9; y++)
        for (int x = 2; x < 12; x++) {
            int w = gfx_get_pixel(s, x, y) == W;
            white += w;
            if (x > 2) ok &= w != (gfx_get_pixel(s, x - 1, y) == W);
        }
    check(ok && white == 30, "dimming clears every other pixel, and only inside", white);

    /* A box of radius 4 and a two-pixel outline: the corners outside the
     * curve are untouched, the edges are black and the middle is filled. */
    gfx_clear(s, GFX_RGB(9, 9, 9));
    gfx_rect_t r = gfx_rect(2, 2, 20, 16);
    gfx_draw_round_box(s, r, 4, 2, K, W);
    ok = gfx_get_pixel(s, 2, 2) == GFX_RGB(9, 9, 9) && gfx_get_pixel(s, 21, 17) == GFX_RGB(9, 9, 9) &&
         gfx_get_pixel(s, 12, 2) == K && gfx_get_pixel(s, 12, 3) == K && gfx_get_pixel(s, 12, 4) == W &&
         gfx_get_pixel(s, 2, 10) == K && gfx_get_pixel(s, 21, 10) == K && gfx_get_pixel(s, 12, 10) == W;
    for (int y = 0; y < 20; y++)
        for (int x = 0; x < 24; x++) {
            gfx_color_t c = gfx_get_pixel(s, x, y);
            ok &= c == gfx_get_pixel(s, 23 - x, y) && c == gfx_get_pixel(s, x, 19 - y);
            ok &= c == K || c == W || c == GFX_RGB(9, 9, 9);
        }
    check(ok, "rounded box: one bit, symmetric, filled inside a thick outline", 0);
    /* A one-pixel outline has no gaps round a corner: the leftmost black
     * pixel of each row touches the row below. */
    gfx_clear(s, W);
    gfx_draw_round_box(s, r, 6, 1, K, GFX_TRANSPARENT);
    int left[20];
    for (int y = 0; y < 20; y++) {
        left[y] = -1;
        for (int x = 0; x < 24 && left[y] < 0; x++)
            if (gfx_get_pixel(s, x, y) == K) left[y] = x;
    }
    ok = left[2] > 4 && left[8] == 2 && gfx_get_pixel(s, 12, 10) == W;
    for (int y = 2; y < 8; y++)
        ok &= left[y + 1] >= left[y] - 1 || gfx_get_pixel(s, left[y] - 1, y + 1) == K;
    check(ok, "rounded box: an unbroken outline", left[2]);
    gfx_surface_destroy(s);
}

static void test_shapes(void) {
    gfx_surface_t* s = gfx_surface_create(40, 30);
    gfx_draw_line(s, 3, 5, 20, 5, GFX_RGB(255, 0, 0));
    check(count_alpha(s, gfx_rect(0, 0, 40, 30)) == 18 && gfx_get_pixel(s, 3, 5) && gfx_get_pixel(s, 20, 5),
          "a horizontal line includes both end points", count_alpha(s, gfx_rect(0, 0, 40, 30)));
    gfx_clear(s, GFX_TRANSPARENT);
    gfx_draw_line(s, 9, 9, 0, 0, GFX_RGB(255, 0, 0));
    int ok = count_alpha(s, gfx_rect(0, 0, 40, 30)) == 10 && !gfx_get_pixel(s, 1, 0);
    for (int i = 0; i < 10; i++)
        if (!gfx_get_pixel(s, i, i)) ok = 0;
    check(ok, "a diagonal line", count_alpha(s, gfx_rect(0, 0, 40, 30)));
    gfx_clear(s, GFX_TRANSPARENT);
    unsigned int t0 = now_ms();
    gfx_draw_line(s, -1000000, -1000000, 1000000, 1000000, GFX_RGB(0, 255, 0));
    unsigned int took = now_ms() - t0;
    ok = took < 50 && count_alpha(s, gfx_rect(0, 0, 40, 30)) == 30;
    for (int i = 0; i < 30; i++)
        if (!gfx_get_pixel(s, i, i)) ok = 0;
    check(ok, "a huge line is clipped before drawing", (int)took);

    gfx_clear(s, GFX_TRANSPARENT);
    gfx_draw_line_aa(s, 2, 4, 30, 4, GFX_RGB(255, 255, 255));
    check(count_alpha(s, gfx_rect(0, 0, 40, 30)) == 29 && s->pixels[4 * 40 + 10] == 0xFFFFFFFF,
          "an antialiased straight line is solid", count_alpha(s, gfx_rect(0, 0, 40, 30)));
    gfx_clear(s, GFX_TRANSPARENT);
    gfx_draw_line_aa(s, 0, 0, 39, 13, GFX_RGB(255, 255, 255));
    ok = 1;
    for (int x = 0; x < 40; x++) {
        int column = 0;
        for (int y = 0; y < 30; y++) column += (int)(s->pixels[y * 40 + x] >> 24);
        if (column < 253 || column > 257) ok = 0;
    }
    check(ok, "an antialiased slope covers one pixel per column", 0);

    gfx_clear(s, GFX_TRANSPARENT);
    gfx_draw_rect(s, gfx_rect(5, 5, 20, 10), 2, GFX_RGB(0, 0, 255));
    check(gfx_get_pixel(s, 5, 5) && gfx_get_pixel(s, 6, 10) && !gfx_get_pixel(s, 7, 7) &&
              gfx_get_pixel(s, 24, 14) && !gfx_get_pixel(s, 25, 14) &&
              count_alpha(s, gfx_rect(0, 0, 40, 30)) == 20 * 10 - 16 * 6,
          "rectangle outline", count_alpha(s, gfx_rect(0, 0, 40, 30)));

    gfx_clear(s, GFX_TRANSPARENT);
    gfx_fill_rounded_rect(s, gfx_rect(0, 0, 30, 20), 6, GFX_RGB(255, 255, 255));
    ok = !gfx_get_pixel(s, 0, 0) && s->pixels[10 * 40 + 15] == 0xFFFFFFFF && s->pixels[15] == 0xFFFFFFFF &&
         s->pixels[10 * 40] == 0xFFFFFFFF;
    int partial = 0;
    for (int y = 0; y < 20; y++)
        for (int x = 0; x < 30; x++) {
            uint32_t p = s->pixels[y * 40 + x];
            if (p != s->pixels[y * 40 + 29 - x] || p != s->pixels[(19 - y) * 40 + x]) ok = 0;
            if ((p >> 24) > 0 && (p >> 24) < 255) partial++;
        }
    check(ok && partial > 8, "rounded rectangle: symmetric, antialiased corners", partial);

    gfx_surface_t* c = gfx_surface_create(41, 41);
    gfx_fill_circle(c, 20, 20, 10, GFX_RGB(255, 255, 255));
    long area = sum_alpha(c);
    long expect = (long)(3.14159265 * 10.5 * 10.5 * 255);
    ok = area > expect * 98 / 100 && area < expect * 102 / 100 && c->pixels[20 * 41 + 20] == 0xFFFFFFFF &&
         (c->pixels[20 * 41 + 30] >> 24) > 128 && c->pixels[20 * 41 + 31] >> 24 < 40 && !c->pixels[9 * 41 + 9];
    for (int y = 0; y < 41; y++)
        for (int x = 0; x < 41; x++)
            if (c->pixels[y * 41 + x] != c->pixels[x * 41 + y] || c->pixels[y * 41 + x] != c->pixels[y * 41 + 40 - x])
                ok = 0;
    check(ok, "filled circle: area of radius 10.5, symmetric", (int)(area / 255));
    gfx_clear(c, GFX_TRANSPARENT);
    gfx_draw_circle(c, 20, 20, 10, 2, GFX_RGB(255, 255, 255));
    check(!c->pixels[20 * 41 + 20] && c->pixels[20 * 41 + 29] == 0xFFFFFFFF && !c->pixels[20 * 41 + 25],
          "circle outline", (int)(c->pixels[20 * 41 + 29] >> 24));
    gfx_clear(s, GFX_TRANSPARENT);
    gfx_draw_rounded_rect(s, gfx_rect(2, 2, 30, 20), 5, 1, GFX_RGB(255, 255, 255));
    check(!gfx_get_pixel(s, 15, 10) && s->pixels[2 * 40 + 15] == 0xFFFFFFFF && s->pixels[12 * 40 + 2] == 0xFFFFFFFF &&
              !gfx_get_pixel(s, 2, 2),
          "rounded rectangle outline", 0);
    gfx_surface_destroy(c);
    gfx_surface_destroy(s);
}

/* Draws one character on a white cell; returns the number of inked pixels
 * and leaves the cell in `cell`. */
static int ink(const gfx_font_t* f, uint32_t cp, int flags, gfx_surface_t** cell) {
    gfx_surface_t* s = gfx_surface_create(gfx_font_width(f), gfx_font_height(f));
    gfx_clear(s, GFX_RGB(255, 255, 255));
    gfx_draw_glyph(s, f, 0, 0, cp, GFX_RGB(0, 0, 0), flags);
    int n = 0;
    for (int i = 0; i < s->width * s->height; i++)
        if (s->pixels[i] == 0xFF000000) n++;
    if (cell) *cell = s;
    else gfx_surface_destroy(s);
    return n;
}

static void test_fonts(void) {
    gfx_font_t* f = gfx_font_default();
    check(gfx_font_width(f) == 8 && gfx_font_height(f) == 16 && gfx_font_has_glyph(f, 'A') &&
              gfx_font_has_glyph(f, 0xE9) && gfx_font_has_glyph(f, 0x2500) && !gfx_font_has_glyph(f, 0x4E00),
          "built-in 8x16 font with Latin-1 and box drawing", gfx_font_width(f));
    const char* p = "\xC3(";
    uint32_t a = gfx_utf8_next(&p, 0), b = gfx_utf8_next(&p, 0);
    check(gfx_utf8_length("h\xC3\xA9llo \xE2\x82\xAC", -1) == 7 && a == 0xFFFD && b == '(' &&
              gfx_utf8_length("\xC0\xAF", -1) == 2 && gfx_utf8_length("\xED\xA0\x80", -1) == 3 &&
              gfx_utf8_length("\xE2\x82\xAC", 2) == 2,
          "UTF-8 decoding, malformed input counts per byte", gfx_utf8_length("h\xC3\xA9llo \xE2\x82\xAC", -1));
    check(gfx_text_width(f, "h\xC3\xA9llo") == 40, "text width", gfx_text_width(f, "h\xC3\xA9llo"));

    gfx_surface_t* s = gfx_surface_create(40, 20);
    gfx_clear(s, GFX_RGB(255, 255, 255));
    int end = gfx_draw_text(s, f, 8, 2, "A", GFX_RGB(0, 0, 0));
    int inside = 0, outside = 0;
    for (int y = 0; y < 20; y++)
        for (int x = 0; x < 40; x++)
            if (s->pixels[y * 40 + x] == 0xFF000000) {
                if (x >= 8 && x < 16 && y >= 2 && y < 18) inside++;
                else outside++;
            }
    check(end == 16 && inside > 10 && outside == 0, "a character draws inside its cell", inside);

    gfx_surface_t *missing, *replacement;
    ink(f, 0x4E00, 0, &missing);
    ink(f, 0xFFFD, 0, &replacement);
    check(same_pixels(missing, replacement), "a missing character draws U+FFFD", 0);
    int plain = ink(f, 'H', 0, 0), bold = ink(f, 'H', GFX_TEXT_BOLD, 0);
    int under = ink(f, ' ', GFX_TEXT_UNDERLINE, 0), inverse = ink(f, 'H', GFX_TEXT_INVERSE, 0);
    check(bold > plain && under == 8 && inverse == 8 * 16 - plain, "bold, underline and inverse text", bold);

    gfx_font_t* file = gfx_font_load(FONTS "spleen-8x16.psfu");
    int same = 0;
    if (file) {
        gfx_surface_t *x1, *x2;
        ink(f, 'g', 0, &x1);
        ink(file, 'g', 0, &x2);
        same = same_pixels(x1, x2);
        gfx_surface_destroy(x1);
        gfx_surface_destroy(x2);
    }
    check(file && same, "PSF1 font file matches the built-in font", errno);
    gfx_font_destroy(file);

    static const struct { const char* name; int w, h; } psf2[] = {
        { "spleen-5x8.psfu", 5, 8 },    { "spleen-6x12.psfu", 6, 12 },  { "spleen-12x24.psfu", 12, 24 },
        { "spleen-16x32.psfu", 16, 32 }, { "spleen-32x64.psfu", 32, 64 },
    };
    for (unsigned int i = 0; i < sizeof(psf2) / sizeof(psf2[0]); i++) {
        char path[128], what[96];
        snprintf(path, sizeof(path), FONTS "%s", psf2[i].name);
        gfx_font_t* g = gfx_font_load(path);
        int inked = g ? ink(g, 'W', 0, 0) : -1;
        snprintf(what, sizeof(what), "PSF2 font %s", psf2[i].name);
        check(g && gfx_font_width(g) == psf2[i].w && gfx_font_height(g) == psf2[i].h && inked > psf2[i].h / 2 &&
                  gfx_font_has_glyph(g, 0xE9),
              what, inked);
        gfx_font_destroy(g);
    }

    static unsigned char head[100];
    FILE* fp = fopen(FONTS "spleen-12x24.psfu", "rb");
    size_t got = fp ? fread(head, 1, sizeof(head), fp) : 0;
    if (fp) fclose(fp);
    errno = 0;
    gfx_font_t* cut = gfx_font_load_memory(head, got);
    int e1 = errno;
    errno = 0;
    gfx_font_t* none = gfx_font_load("/usr/share/fonts/no-such-font.psf");
    check(got == 100 && !cut && e1 == EINVAL && !none && errno == ENOENT,
          "truncated fonts (EINVAL) and missing files (ENOENT)", e1);

    /* Text starting above and left of the surface shows the right part of
     * its first character, the same pixels as drawn whole elsewhere. */
    gfx_surface_t* whole;
    ink(f, 'W', 0, &whole);
    gfx_clear(s, GFX_RGB(255, 255, 255));
    gfx_draw_text(s, f, -4, -8, "Wide text past every edge of the surface", GFX_RGB(0, 0, 0));
    int ok = 1;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 4; x++)
            if (s->pixels[y * 40 + x] != whole->pixels[(y + 8) * 8 + x + 4]) ok = 0;
    check(ok, "text clipped at the edges", 0);
    gfx_surface_destroy(whole);
    gfx_surface_destroy(missing);
    gfx_surface_destroy(replacement);
    gfx_surface_destroy(s);
}

static gfx_surface_t* load(const char* name) {
    char path[128];
    snprintf(path, sizeof(path), ASSETS "%s", name);
    return gfx_image_load(path);
}

/* Compares a decoded image with pattern() (premultiplied, exact). */
static int matches_pattern(const gfx_surface_t* s, int w, int h, int opaque) {
    if (!s || s->width != w || s->height != h) return 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            gfx_color_t c = pattern(x, y);
            if (opaque) c |= 0xFF000000u;
            if (s->pixels[y * s->stride + x] != gfx_premultiply(c)) return 0;
        }
    return 1;
}

/* Largest channel difference from the Pillow-decoded reference pixels. */
static int jpeg_error(const char* name, const char* reference) {
    gfx_surface_t* s = load(name);
    char path[128];
    snprintf(path, sizeof(path), ASSETS "%s", reference);
    FILE* fp = fopen(path, "rb");
    static unsigned char rgb[64 * 48 * 3];
    size_t n = fp ? fread(rgb, 1, sizeof(rgb), fp) : 0;
    if (fp) fclose(fp);
    if (!s || s->width != 64 || s->height != 48 || n != sizeof(rgb)) {
        gfx_surface_destroy(s);
        return 999;
    }
    int worst = 0;
    for (int i = 0; i < 64 * 48; i++) {
        int d = channel_diff(s->pixels[i], GFX_RGB(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]));
        if (d > worst) worst = d;
    }
    gfx_surface_destroy(s);
    return worst;
}

static void test_images(void) {
    gfx_surface_t* s = load("rgba.png");
    check(matches_pattern(s, 37, 23, 0), "PNG with alpha", s ? s->width : errno);
    gfx_surface_destroy(s);

    s = load("palette.png");
    int ok = s && s->width == 16;
    for (int y = 0; ok && y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int i = (x + y) % 16;
            uint32_t want = i ? GFX_RGB(i * 16, 255 - i * 16, (i * 37) & 255) : 0;
            if (s->pixels[y * 16 + x] != want) ok = 0;
        }
    check(ok, "PNG with a palette and a transparent entry", s ? (int)s->pixels[1] : errno);
    gfx_surface_destroy(s);

    s = load("interlaced.png");
    check(matches_pattern(s, 33, 17, 1), "interlaced PNG", s ? s->width : errno);
    gfx_surface_destroy(s);

    s = load("grey_alpha.png");
    ok = s && s->width == 20;
    for (int y = 0; ok && y < 10; y++)
        for (int x = 0; x < 20; x++) {
            int g = (x * 12) & 255;
            if (s->pixels[y * 20 + x] != gfx_premultiply(GFX_RGBA(g, g, g, (y * 25) & 255))) ok = 0;
        }
    check(ok, "grey and alpha PNG", s ? (int)s->pixels[21] : errno);
    gfx_surface_destroy(s);

    s = load("lossless.webp");
    check(matches_pattern(s, 29, 19, 0), "lossless WebP", s ? s->width : errno);
    gfx_surface_destroy(s);

    int e = jpeg_error("baseline.jpg", "baseline.rgb");
    check(e <= 2, "baseline JPEG matches the reference decoder", e);
    e = jpeg_error("progressive.jpg", "progressive.rgb");
    check(e <= 2, "progressive JPEG", e);
    e = jpeg_error("grey.jpg", "grey.rgb");
    check(e <= 2, "greyscale JPEG", e);

    s = load("cmyk.jpg");
    ok = s && s->width == 32;
    static const gfx_color_t blocks[4] = { GFX_RGB(255, 255, 255), GFX_RGB(0, 255, 255), GFX_RGB(255, 255, 0),
                                          GFX_RGB(127, 127, 127) };
    for (int i = 0; ok && i < 4; i++)
        if (channel_diff(s->pixels[4 * 32 + i * 8 + 4], blocks[i]) > 6) ok = 0;
    check(ok, "CMYK JPEG", s ? (int)s->pixels[4 * 32 + 12] : errno);
    gfx_surface_destroy(s);

    s = load("rgb24.bmp");
    check(matches_pattern(s, 13, 7, 1), "24-bit BMP (bottom-up)", s ? s->width : errno);
    gfx_surface_destroy(s);
    s = load("argb32.bmp");
    check(matches_pattern(s, 13, 7, 0), "32-bit BMP with alpha bitfields (top-down)", s ? s->width : errno);
    gfx_surface_destroy(s);
    s = load("rgb565.bmp");
    ok = s && s->width == 13;
    for (int y = 0; ok && y < 7; y++)
        for (int x = 0; x < 13; x++) {
            int r = x & 31, g = (y * 9) & 63, b = (x + y) & 31;
            gfx_color_t want = GFX_RGB((r * 255 + 15) / 31, (g * 255 + 31) / 63, (b * 255 + 15) / 31);
            if (s->pixels[y * 13 + x] != want) ok = 0;
        }
    check(ok, "16-bit 565 BMP", s ? (int)s->pixels[1] : errno);
    gfx_surface_destroy(s);
    s = load("pal8.bmp");
    ok = s && s->width == 13;
    for (int y = 0; ok && y < 7; y++)
        for (int x = 0; x < 13; x++) {
            int i = (x * 19 + y * 7) & 255;
            if (s->pixels[y * 13 + x] != GFX_RGB(i, 255 - i, (i * 3) & 255)) ok = 0;
        }
    check(ok, "8-bit palette BMP", s ? (int)s->pixels[1] : errno);
    gfx_surface_destroy(s);
    s = load("mono1.bmp");
    ok = s && s->width == 13;
    for (int y = 0; ok && y < 7; y++)
        for (int x = 0; x < 13; x++)
            if (s->pixels[y * 13 + x] != (((x + y) & 1) ? GFX_RGB(200, 210, 220) : GFX_RGB(10, 20, 30))) ok = 0;
    check(ok, "1-bit BMP", s ? (int)s->pixels[1] : errno);
    gfx_surface_destroy(s);

    errno = 0;
    s = load("truncated.png");
    int e1 = errno;
    errno = 0;
    gfx_surface_t* g = load("garbage.bin");
    int e2 = errno;
    errno = 0;
    gfx_surface_t* m = load("missing.png");
    check(!s && !g && !m && e1 == EINVAL && e2 == EINVAL && errno == ENOENT,
          "broken data gives EINVAL, a missing file ENOENT", e1);

    gfx_surface_t* p = pattern_surface(37, 23);
    int saved = gfx_image_save_png(p, "/tmp/gfxtest.png");
    gfx_surface_t* back = gfx_image_load("/tmp/gfxtest.png");
    check(saved == 0 && back && same_pixels(p, back), "PNG save and reload is exact", saved);
    gfx_surface_destroy(back);
    gfx_surface_destroy(p);
    uint32_t raw[2] = { 0x00102030, 0x00405060 };
    gfx_surface_t* screen = gfx_surface_wrap(raw, 2, 1, 8, GFX_SURFACE_OPAQUE);
    gfx_image_save_png(screen, "/tmp/gfxtest.png");
    back = gfx_image_load("/tmp/gfxtest.png");
    check(back && back->pixels[0] == 0xFF102030 && back->pixels[1] == 0xFF405060, "an opaque surface saves opaque",
          back ? (int)back->pixels[0] : errno);
    gfx_surface_destroy(back);
    gfx_surface_destroy(screen);
    unlink("/tmp/gfxtest.png");
}

/* A sample desktop scene: wallpaper, windows, text, shapes, a photo. */
static void draw_scene(gfx_surface_t* s) {
    int w = s->width, h = s->height;
    gfx_fill_gradient(s, gfx_rect(0, 0, w, h), GFX_RGB(24, 40, 72), GFX_RGB(90, 60, 110), GFX_GRADIENT_VERTICAL);
    for (int i = 0; i < 24; i++)
        gfx_draw_line_aa(s, w - 1, h - 1, w - 1 - i * w / 24, 0, GFX_RGBA(255, 255, 255, 40));
    gfx_font_t* font = gfx_font_default();
    gfx_font_t* big = gfx_font_load(FONTS "spleen-16x32.psfu");
    gfx_font_t* mid = gfx_font_load(FONTS "spleen-12x24.psfu");
    gfx_font_t* small = gfx_font_load(FONTS "spleen-6x12.psfu");

    /* A window with a shadow, a title bar and text. */
    gfx_rect_t win = gfx_rect(60, 60, 520, 330);
    gfx_fill_rounded_rect(s, gfx_rect(win.x + 6, win.y + 8, win.w, win.h), 10, GFX_RGBA(0, 0, 0, 90));
    gfx_fill_rounded_rect(s, win, 10, GFX_RGB(240, 240, 236));
    gfx_surface_t title = gfx_surface_view(s, gfx_rect(win.x, win.y, win.w, 32));
    gfx_fill_gradient(&title, gfx_rect(0, 0, win.w, 32), GFX_RGB(70, 110, 190), GFX_RGB(40, 70, 140),
                      GFX_GRADIENT_VERTICAL);
    gfx_draw_text(&title, font, 14, 8, "libcykgfx - Phase 1", GFX_RGB(255, 255, 255));
    static const gfx_color_t buttons[3] = { GFX_RGB(240, 90, 80), GFX_RGB(240, 190, 60), GFX_RGB(90, 200, 90) };
    for (int i = 0; i < 3; i++) gfx_fill_circle(&title, win.w - 20 - i * 22, 16, 7, buttons[i]);
    gfx_draw_rounded_rect(s, win, 10, 1, GFX_RGBA(0, 0, 0, 120));
    gfx_surface_t body = gfx_surface_view(s, gfx_rect(win.x + 16, win.y + 44, win.w - 32, win.h - 56));
    int y = 0;
    if (big) {
        gfx_draw_text(&body, big, 0, y, "Hello, CykOS!", GFX_RGB(30, 30, 40));
        y += gfx_font_height(big) + 4;
    }
    if (mid) {
        gfx_draw_text(&body, mid, 0, y, "Spleen 12x24: \xC3\x80\xC3\x89\xC3\x8E\xC3\x95\xC3\x9C \xC3\xB1 \xC3\x9F \xC2\xBD", GFX_RGB(60, 60, 80));
        y += gfx_font_height(mid) + 4;
    }
    gfx_draw_text(&body, font, 0, y, "8x16: The quick brown fox jumps over the lazy dog.", GFX_RGB(0, 0, 0));
    y += 18;
    gfx_draw_text_ex(&body, font, 0, y, "Bold", -1, GFX_RGB(0, 0, 0), GFX_TEXT_BOLD);
    gfx_draw_text_ex(&body, font, 48, y, "Underline", -1, GFX_RGB(0, 0, 0), GFX_TEXT_UNDERLINE);
    gfx_draw_text_ex(&body, font, 136, y, " Inverse ", -1, GFX_RGB(40, 70, 140), GFX_TEXT_INVERSE);
    gfx_draw_text(&body, font, 224, y, "\xE2\x94\x8C\xE2\x94\x80\xE2\x94\x90 \xE2\x96\x88\xE2\x96\x93\xE2\x96\x92\xE2\x96\x91", GFX_RGB(0, 0, 0));
    y += 18;
    if (small) gfx_draw_text(&body, small, 0, y, "6x12: small print for status bars and tooltips", GFX_RGB(90, 90, 90));
    y += 20;
    for (int i = 0; i < 6; i++) {
        gfx_color_t c = GFX_RGBA(40 * i, 120, 255 - 40 * i, 255);
        gfx_fill_rounded_rect(&body, gfx_rect(i * 76, y, 66, 40), 8, c);
        gfx_draw_circle(&body, i * 76 + 33, y + 66, 16, 3, c);
    }
    for (int i = 0; i < 12; i++) gfx_draw_line_aa(&body, 0, y + 100, 470, y + 40 + i * 6, GFX_RGB(40, 40, 60));

    /* A photo, scaled smoothly, in a second, translucent window. */
    gfx_surface_t* photo = gfx_image_load(ASSETS "big.jpg");
    gfx_rect_t pw = gfx_rect(w - 420, h - 330, 380, 260);
    gfx_fill_rounded_rect(s, gfx_rect(pw.x + 6, pw.y + 8, pw.w, pw.h), 10, GFX_RGBA(0, 0, 0, 90));
    gfx_fill_rounded_rect(s, pw, 10, GFX_RGBA(250, 250, 250, 220));
    gfx_draw_text(s, font, pw.x + 12, pw.y + 8, "big.jpg 1920x1080, smooth scaled", GFX_RGB(20, 20, 20));
    if (photo) gfx_blit_scaled(s, gfx_rect(pw.x + 10, pw.y + 30, pw.w - 20, pw.h - 40), photo, 0, GFX_SCALE_SMOOTH);
    gfx_surface_destroy(photo);
    gfx_surface_t* icon = gfx_image_load(ASSETS "rgba.png");
    if (icon) gfx_blit_scaled(s, gfx_rect(pw.x + 20, pw.y + 40, 111, 69), icon, 0, GFX_SCALE_BLEND);
    gfx_surface_destroy(icon);

    /* A translucent taskbar. */
    gfx_fill_rect(s, gfx_rect(0, h - 36, w, 36), GFX_RGBA(10, 10, 20, 190));
    gfx_draw_text(s, font, 12, h - 26, "CykOS", GFX_RGB(255, 255, 255));
    gfx_draw_text(s, font, w - 60, h - 26, "12:34", GFX_RGB(220, 220, 220));
    gfx_font_destroy(big);
    gfx_font_destroy(mid);
    gfx_font_destroy(small);
}

static void benchmarks(void) {
    gfx_surface_t* s = gfx_surface_create(1024, 768);
    gfx_surface_t* o = gfx_surface_create(1024, 768);
    if (!s || !o) {
        printf("benchmarks: no memory\n");
        return;
    }
    gfx_clear(o, GFX_RGBA(100, 150, 200, 128));
    unsigned int t = now_ms();
    for (int i = 0; i < 20; i++) gfx_clear(s, GFX_RGB(i, 0, 0));
    unsigned int clear = now_ms() - t;
    t = now_ms();
    for (int i = 0; i < 10; i++) gfx_fill_rect(s, gfx_rect(0, 0, 1024, 768), GFX_RGBA(255, 255, 255, 100));
    unsigned int fill = now_ms() - t;
    t = now_ms();
    for (int i = 0; i < 10; i++) gfx_blend(s, 0, 0, o, 0, 255);
    unsigned int blend = now_ms() - t;
    t = now_ms();
    for (int i = 0; i < 10; i++) gfx_blit(s, 0, 0, o, 0);
    unsigned int blit = now_ms() - t;
    t = now_ms();
    for (int row = 0; row < 48; row++)
        for (int k = 0; k < 4; k++)
            gfx_draw_text(s, gfx_font_default(), 0, row * 16, "The quick brown fox jumps over the lazy dog 0123456789 ",
                          GFX_RGB(255, 255, 255));
    unsigned int text = now_ms() - t; /* 48 x 4 x 55 = 10560 characters */
    t = now_ms();
    gfx_surface_t* photo = gfx_image_load(ASSETS "big.jpg");
    unsigned int jpeg = now_ms() - t;
    t = now_ms();
    if (photo) gfx_blit_scaled(s, gfx_rect(0, 0, 1024, 768), photo, 0, GFX_SCALE_SMOOTH);
    unsigned int scale = now_ms() - t;
    check(photo && photo->width == 1920 && photo->height == 1080, "1920x1080 JPEG loads", (int)jpeg);
    printf("timing (ms, 1024x768): clear %u.%u, translucent fill %u.%u, blend %u.%u, copy %u.%u per frame; "
           "10560 chars %u; JPEG 1920x1080 %u; smooth scale %u\n",
           clear / 20, (clear % 20) * 10 / 20, fill / 10, fill % 10, blend / 10, blend % 10, blit / 10, blit % 10,
           text, jpeg, scale);
    gfx_surface_destroy(photo);
    gfx_surface_destroy(s);
    gfx_surface_destroy(o);
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "demo") == 0) {
        int mode = argc > 2 ? atoi(argv[2]) : 6;
        int seconds = argc > 3 ? atoi(argv[3]) : 5;
        gfx_surface_t* screen = gfx_screen_open(mode);
        if (!screen) {
            printf("gfxtest: cannot open the screen: %s\n", strerror(errno));
            return 1;
        }
        unsigned int t = now_ms();
        draw_scene(screen);
        t = now_ms() - t;
        sleep((unsigned int)seconds);
        int w = screen->width, h = screen->height;
        gfx_screen_close(screen);
        printf("gfxtest: drew a %dx%d scene in %u ms\n", w, h, t);
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "shot") == 0) {
        gfx_surface_t* s = gfx_surface_create(1024, 768);
        if (!s) return 1;
        draw_scene(s);
        int r = gfx_image_save_png(s, argv[2]);
        printf("gfxtest: %s %s\n", r == 0 ? "saved" : "cannot save", argv[2]);
        gfx_surface_destroy(s);
        return r == 0 ? 0 : 1;
    }
    test_rects();
    test_surfaces();
    test_blits();
    test_shapes();
    test_mono();
    test_fonts();
    test_images();
    benchmarks();
    printf("gfxtest: %d failed\n", failures);
    return failures ? 1 : 0;
}
