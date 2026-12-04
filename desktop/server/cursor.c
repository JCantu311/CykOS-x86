/* cykws pointer images, drawn from text pictures with a soft shadow.
 * In ARROW and HAND 'X' is the black outline and '.' the white fill; the
 * other shapes are drawn in black only and get a white outline around them. */
#include <string.h>

#include "server.h"

static const char* const ARROW[] = {
    "X",
    "XX",
    "X.X",
    "X..X",
    "X...X",
    "X....X",
    "X.....X",
    "X......X",
    "X.......X",
    "X........X",
    "X.........X",
    "X..........X",
    "X......XXXXX",
    "X...X..X",
    "X..XX..X",
    "X.X  X..X",
    "XX   X..X",
    "X     X..X",
    "      X..X",
    "       XX",
    0,
};

static const char* const HAND[] = {
    "     XX",
    "    X..X",
    "    X..X",
    "    X..X",
    "    X..XXX",
    "    X..X..XXX",
    " XX X..X..X..XX",
    "X..XX........X.X",
    "X...X..........X",
    " X.............X",
    "  X............X",
    "  X...........X",
    "   X..........X",
    "   X.........X",
    "    X........X",
    "    XXXXXXXXXX",
    0,
};

static const char* const TEXT[] = {
    "XXX XXX",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "   X",
    "XXX XXX",
    0,
};

static const char* const RESIZE_H[] = {
    "    X           X",
    "   XX           XX",
    "  XXXXXXXXXXXXXXXXX",
    " XXXXXXXXXXXXXXXXXXX",
    "  XXXXXXXXXXXXXXXXX",
    "   XX           XX",
    "    X           X",
    0,
};

static const char* const RESIZE_V[] = {
    "   X",
    "  XXX",
    " XXXXX",
    "XXXXXXX",
    "  XXX",
    "  XXX",
    "  XXX",
    "  XXX",
    "  XXX",
    "  XXX",
    "  XXX",
    "  XXX",
    "  XXX",
    "XXXXXXX",
    " XXXXX",
    "  XXX",
    "   X",
    0,
};

static const char* const RESIZE_NWSE[] = {
    "XXXXXX",
    "XXXXX",
    "XXXX",
    "XXXXX",
    "XX XXX",
    "X   XXX",
    "     XXX",
    "      XXX   X",
    "       XXX XX",
    "        XXXXX",
    "         XXXX",
    "        XXXXX",
    "       XXXXXX",
    0,
};

#define SHADOW 2

static void size_of(const char* const* rows, int* w, int* h) {
    *w = 0;
    for (*h = 0; rows[*h]; (*h)++) {
        int n = (int)strlen(rows[*h]);
        if (n > *w) *w = n;
    }
}

static char at(const char* const* rows, int h, int x, int y, int mirror, int w) {
    if (y < 0 || y >= h || x < 0 || x >= w) return ' ';
    if (mirror) x = w - 1 - x;
    int n = (int)strlen(rows[y]);
    return x < n ? rows[y][x] : ' ';
}

/* outline: generate a white border around 'X' pixels (margin 1). */
static gfx_surface_t* render(const char* const* rows, int outline, int mirror) {
    int w, h;
    size_of(rows, &w, &h);
    int m = outline ? 1 : 0;
    gfx_surface_t* s = gfx_surface_create(w + 2 * m + SHADOW, h + 2 * m + SHADOW);
    if (!s) return 0;
    /* Pixels the cursor covers: the shape, and its outline. */
    for (int pass = SHADOW; pass >= 0; pass--)
        for (int y = -m; y < h + m; y++)
            for (int x = -m; x < w + m; x++) {
                char c = at(rows, h, x, y, mirror, w);
                int black = c == 'X', white = c == '.';
                if (outline && !black) {
                    for (int dy = -1; dy <= 1 && !white; dy++)
                        for (int dx = -1; dx <= 1; dx++)
                            if (at(rows, h, x + dx, y + dy, mirror, w) == 'X') white = 1;
                }
                if (!black && !white) continue;
                int px = x + m, py = y + m;
                if (pass) gfx_blend_pixel(s, px + pass, py + pass, GFX_RGBA(0, 0, 0, pass == 1 ? 70 : 35));
                else gfx_set_pixel(s, px, py, black ? GFX_RGB(0, 0, 0) : GFX_RGB(255, 255, 255));
            }
    return s;
}

const cursor_t* cursor_get(int shape) {
    static cursor_t cursors[CYKWIN_CURSOR_COUNT];
    static int ready;
    if (!ready) {
        ready = 1;
        cursors[CYKWIN_CURSOR_ARROW] = (cursor_t){ render(ARROW, 0, 0), 0, 0 };
        cursors[CYKWIN_CURSOR_HAND] = (cursor_t){ render(HAND, 0, 0), 5, 0 };
        cursors[CYKWIN_CURSOR_TEXT] = (cursor_t){ render(TEXT, 1, 0), 4, 8 };
        cursors[CYKWIN_CURSOR_RESIZE_H] = (cursor_t){ render(RESIZE_H, 1, 0), 10, 4 };
        cursors[CYKWIN_CURSOR_RESIZE_V] = (cursor_t){ render(RESIZE_V, 1, 0), 4, 9 };
        cursors[CYKWIN_CURSOR_RESIZE_NWSE] = (cursor_t){ render(RESIZE_NWSE, 1, 0), 7, 7 };
        cursors[CYKWIN_CURSOR_RESIZE_NESW] = (cursor_t){ render(RESIZE_NWSE, 1, 1), 7, 7 };
    }
    if (shape < 0 || shape >= CYKWIN_CURSOR_COUNT || shape == CYKWIN_CURSOR_HIDDEN) return 0;
    if (!cursors[shape].image) shape = CYKWIN_CURSOR_ARROW;
    return cursors[shape].image ? &cursors[shape] : 0;
}
