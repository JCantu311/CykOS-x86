/* cykws wallpaper: an image scaled to cover the screen, or a gradient. */
#include "server.h"

gfx_surface_t* wallpaper_create(const char* path, int width, int height) {
    gfx_surface_t* wp = gfx_surface_create(width, height);
    if (!wp) return 0;
    wp->flags |= GFX_SURFACE_OPAQUE;
    gfx_surface_t* image = path ? gfx_image_load(path) : 0;
    if (!image) {
        gfx_fill_gradient(wp, gfx_rect(0, 0, width, height), GFX_RGB(24, 34, 64), GFX_RGB(70, 46, 100),
                          GFX_GRADIENT_VERTICAL);
        return wp;
    }
    /* Crop the image to the screen's shape, centred, then scale it. */
    gfx_rect_t area = gfx_rect(0, 0, image->width, image->height);
    if ((long long)image->width * height > (long long)width * image->height) {
        area.w = (int)((long long)image->height * width / height);
        area.x = (image->width - area.w) / 2;
    } else {
        area.h = (int)((long long)image->width * height / width);
        area.y = (image->height - area.h) / 2;
    }
    gfx_clear(wp, GFX_RGB(0, 0, 0));
    gfx_blit_scaled(wp, gfx_rect(0, 0, width, height), image, &area, GFX_SCALE_SMOOTH | GFX_SCALE_BLEND);
    gfx_surface_destroy(image);
    return wp;
}
