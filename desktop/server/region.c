/* cykws damage regions: small sets of non-overlapping rectangles. */
#include "server.h"

static int overlaps_or_touches(gfx_rect_t a, gfx_rect_t b) {
    return a.x <= b.x + b.w && b.x <= a.x + a.w && a.y <= b.y + b.h && b.y <= a.y + a.h;
}

void region_clear(region_t* region) { region->count = 0; }

int region_empty(const region_t* region) { return region->count == 0; }

void region_add(region_t* region, gfx_rect_t rect) {
    if (gfx_rect_empty(rect)) return;
    /* Merge with every rectangle the growing one meets, until none is left. */
    for (int i = 0; i < region->count;) {
        if (overlaps_or_touches(region->rects[i], rect)) {
            rect = gfx_rect_union(rect, region->rects[i]);
            region->rects[i] = region->rects[--region->count];
            i = 0;
        } else {
            i++;
        }
    }
    if (region->count == REGION_MAX_RECTS) {
        for (int i = 0; i < region->count; i++) rect = gfx_rect_union(rect, region->rects[i]);
        region->count = 0;
    }
    region->rects[region->count++] = rect;
}

long region_area(const region_t* region) {
    long area = 0;
    for (int i = 0; i < region->count; i++) area += (long)region->rects[i].w * region->rects[i].h;
    return area;
}
