/* Cykis game rules (see game.h). Rotation follows the Super Rotation
 * System: four rotation states per piece and five wall-kick tests per turn,
 * so pieces turn near walls and the floor the way players expect. */
#include "game.h"

#include <string.h>

/* Each rotation is a 4 x 4 box, one bit a cell, the high bit the top left. */
static const uint16_t SHAPES[GAME_PIECES][4] = {
    { 0x0F00, 0x2222, 0x00F0, 0x4444 }, /* I */
    { 0x8E00, 0x6440, 0x0E20, 0x44C0 }, /* J */
    { 0x2E00, 0x4460, 0x0E80, 0xC440 }, /* L */
    { 0x6600, 0x6600, 0x6600, 0x6600 }, /* O */
    { 0x6C00, 0x4620, 0x06C0, 0x8C40 }, /* S */
    { 0x4E00, 0x4640, 0x0E40, 0x4C40 }, /* T */
    { 0xC600, 0x2640, 0x0C60, 0x4C80 }, /* Z */
};

/* Wall kicks, [from rotation][0 clockwise, 1 counter-clockwise][test], as
 * (x right, y down). */
static const int8_t KICKS[4][2][5][2] = {
    { { { 0, 0 }, { -1, 0 }, { -1, -1 }, { 0, 2 }, { -1, 2 } },     /* 0 -> R */
      { { 0, 0 }, { 1, 0 }, { 1, -1 }, { 0, 2 }, { 1, 2 } } },      /* 0 -> L */
    { { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, -2 }, { 1, -2 } },       /* R -> 2 */
      { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, -2 }, { 1, -2 } } },     /* R -> 0 */
    { { { 0, 0 }, { 1, 0 }, { 1, -1 }, { 0, 2 }, { 1, 2 } },        /* 2 -> L */
      { { 0, 0 }, { -1, 0 }, { -1, -1 }, { 0, 2 }, { -1, 2 } } },   /* 2 -> R */
    { { { 0, 0 }, { -1, 0 }, { -1, 1 }, { 0, -2 }, { -1, -2 } },    /* L -> 0 */
      { { 0, 0 }, { -1, 0 }, { -1, 1 }, { 0, -2 }, { -1, -2 } } },  /* L -> 2 */
};
static const int8_t KICKS_I[4][2][5][2] = {
    { { { 0, 0 }, { -2, 0 }, { 1, 0 }, { -2, 1 }, { 1, -2 } },      /* 0 -> R */
      { { 0, 0 }, { -1, 0 }, { 2, 0 }, { -1, -2 }, { 2, 1 } } },    /* 0 -> L */
    { { { 0, 0 }, { -1, 0 }, { 2, 0 }, { -1, -2 }, { 2, 1 } },      /* R -> 2 */
      { { 0, 0 }, { 2, 0 }, { -1, 0 }, { 2, -1 }, { -1, 2 } } },    /* R -> 0 */
    { { { 0, 0 }, { 2, 0 }, { -1, 0 }, { 2, -1 }, { -1, 2 } },      /* 2 -> L */
      { { 0, 0 }, { 1, 0 }, { -2, 0 }, { 1, 2 }, { -2, -1 } } },    /* 2 -> R */
    { { { 0, 0 }, { 1, 0 }, { -2, 0 }, { 1, 2 }, { -2, -1 } },      /* L -> 0 */
      { { 0, 0 }, { -2, 0 }, { 1, 0 }, { -2, 1 }, { 1, -2 } } },    /* L -> 2 */
};

/* Points for 1-4 rows at once, times the level. */
static const unsigned LINE_POINTS[5] = { 0, 100, 300, 500, 800 };

/* Milliseconds a row, levels 1-15 (the usual curve); faster levels stay at
 * the last one. */
static const int GRAVITY[] = { 1000, 793, 618, 473, 355, 262, 190, 135, 94, 64, 43, 28, 18, 11, 7 };

int game_gravity_ms(unsigned level) {
    unsigned n = sizeof GRAVITY / sizeof GRAVITY[0];
    if (level < 1) level = 1;
    return GRAVITY[(level > n ? n : level) - 1];
}

int game_piece_cell(int p, int rot, int col, int row) {
    return (SHAPES[p][rot & 3] >> (15 - (row * 4 + col))) & 1;
}

static int fits(const game_t* g, int p, int rot, int x, int y) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            if (!game_piece_cell(p, rot, c, r)) continue;
            int bx = x + c, by = y + r;
            if (bx < 0 || bx >= GAME_W || by < 0 || by >= GAME_ROWS) return 0;
            if (g->cells[by][bx]) return 0;
        }
    return 1;
}

int game_ghost_y(const game_t* g) {
    int y = g->y;
    if (g->piece < 0) return y;
    while (fits(g, g->piece, g->rot, g->x, y + 1)) y++;
    return y;
}

static uint32_t next_random(game_t* g) {
    /* xorshift32 */
    uint32_t x = g->seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return g->seed = x;
}

/* The next piece from a shuffled bag of all seven, so no piece waits long. */
static int draw_from_bag(game_t* g) {
    if (g->bag_left == 0) {
        for (int i = 0; i < GAME_PIECES; i++) g->bag[i] = (uint8_t)i;
        for (int i = GAME_PIECES - 1; i > 0; i--) {
            int j = (int)(next_random(g) % (uint32_t)(i + 1));
            uint8_t t = g->bag[i];
            g->bag[i] = g->bag[j];
            g->bag[j] = t;
        }
        g->bag_left = GAME_PIECES;
    }
    return g->bag[GAME_PIECES - g->bag_left--];
}

/* Puts piece `p` at the top; ends the game if it does not fit. */
static int spawn(game_t* g, int p) {
    g->piece = p;
    g->rot = 0;
    g->x = 3;
    g->y = 0;
    g->gravity_ms = 0;
    g->lock_ms = 0;
    g->lock_resets = 0;
    if (!fits(g, p, 0, g->x, g->y)) {
        g->over = 1;
        return GAME_EV_OVER;
    }
    /* Drop into view at once, as the hidden rows are only for spawning. */
    if (fits(g, p, 0, g->x, g->y + 1)) g->y++;
    g->lowest_y = g->y;
    return 0;
}

static int spawn_next(game_t* g) {
    int p = g->queue[0];
    memmove(g->queue, g->queue + 1, (GAME_QUEUE - 1) * sizeof g->queue[0]);
    g->queue[GAME_QUEUE - 1] = draw_from_bag(g);
    g->hold_used = 0;
    return spawn(g, p);
}

void game_new(game_t* g, uint32_t seed, int start_level) {
    memset(g, 0, sizeof *g);
    g->seed = seed ? seed : 0x9E3779B9u;
    g->hold = -1;
    g->start_level = start_level < 1 ? 1 : start_level;
    g->level = (unsigned)g->start_level;
    for (int i = 0; i < GAME_QUEUE; i++) g->queue[i] = draw_from_bag(g);
    spawn_next(g);
}

static void remove_rows(game_t* g) {
    for (int i = 0; i < g->clear_count; i++) {
        int row = g->clear_rows[i]; /* in order from the top, so earlier removals do not move it */
        memmove(g->cells[1], g->cells[0], (size_t)row * GAME_W);
        memset(g->cells[0], 0, GAME_W);
    }
    g->clear_count = 0;
}

/* Fixes the piece in place, scores full rows and starts the next piece
 * (after the rows flash, if there are any). */
static int lock_piece(game_t* g) {
    int ev = GAME_EV_LOCK, visible = 0;
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            if (game_piece_cell(g->piece, g->rot, c, r)) {
                g->cells[g->y + r][g->x + c] = (uint8_t)(g->piece + 1);
                if (g->y + r >= GAME_HIDDEN) visible = 1;
            }
    g->piece = -1;
    if (!visible) { /* locked entirely above the board */
        g->over = 1;
        return ev | GAME_EV_OVER;
    }
    g->clear_count = 0;
    for (int row = 0; row < GAME_ROWS; row++) {
        int full = 1;
        for (int c = 0; c < GAME_W && full; c++) full = g->cells[row][c] != 0;
        if (full) g->clear_rows[g->clear_count++] = row;
    }
    if (g->clear_count) {
        unsigned old_level = g->level;
        g->score += LINE_POINTS[g->clear_count] * g->level;
        g->lines += (unsigned)g->clear_count;
        g->level = (unsigned)g->start_level + g->lines / GAME_LINES_PER_LEVEL;
        g->clear_ms = GAME_CLEAR_MS;
        ev |= GAME_EV_CLEAR | (g->clear_count == 4 ? GAME_EV_TETRIS : 0) | (g->level != old_level ? GAME_EV_LEVEL : 0);
        return ev;
    }
    return ev | spawn_next(g);
}

/* A successful move or turn on the ground gives the piece more time. */
static void moved(game_t* g) {
    if (!fits(g, g->piece, g->rot, g->x, g->y + 1) && g->lock_resets < GAME_LOCK_RESETS) {
        g->lock_ms = 0;
        g->lock_resets++;
    }
}

static int rotate(game_t* g, int ccw) {
    if (g->piece == PIECE_O) return 0;
    int to = (g->rot + (ccw ? 3 : 1)) & 3;
    const int8_t(*kicks)[2] = g->piece == PIECE_I ? KICKS_I[g->rot][ccw] : KICKS[g->rot][ccw];
    for (int i = 0; i < 5; i++) {
        int x = g->x + kicks[i][0], y = g->y + kicks[i][1];
        if (fits(g, g->piece, to, x, y)) {
            g->x = x;
            g->y = y;
            g->rot = to;
            moved(g);
            return 1;
        }
    }
    return 0;
}

static int shift(game_t* g, int dx) {
    if (!fits(g, g->piece, g->rot, g->x + dx, g->y)) return 0;
    g->x += dx;
    moved(g);
    return 1;
}

static int hold(game_t* g) {
    if (g->hold_used) return 0;
    int p = g->piece;
    int ev = GAME_EV_HOLD;
    if (g->hold < 0) {
        g->hold = p;
        ev |= spawn_next(g);
    } else {
        int held = g->hold;
        g->hold = p;
        ev |= spawn(g, held);
    }
    g->hold_used = 1;
    return ev;
}

/* One row down; on a new lowest row the lock resets start again. */
static int fall(game_t* g) {
    if (!fits(g, g->piece, g->rot, g->x, g->y + 1)) return 0;
    g->y++;
    if (g->y > g->lowest_y) {
        g->lowest_y = g->y;
        g->lock_resets = 0;
        g->lock_ms = 0;
    }
    return 1;
}

int game_tick(game_t* g, int ms, unsigned actions) {
    int ev = 0;
    if (g->over) return 0;
    if (g->clear_count) { /* rows flashing: the game waits */
        g->clear_ms -= ms;
        if (g->clear_ms > 0) return 0;
        remove_rows(g);
        return spawn_next(g);
    }
    if (g->piece < 0) return 0;

    if (actions & GAME_HOLD) {
        int h = hold(g);
        ev |= h;
        if (g->over) return ev;
    }
    if ((actions & GAME_LEFT) && shift(g, -1)) ev |= GAME_EV_MOVE;
    if ((actions & GAME_RIGHT) && shift(g, 1)) ev |= GAME_EV_MOVE;
    if ((actions & GAME_ROTATE_CW) && rotate(g, 0)) ev |= GAME_EV_ROTATE;
    if ((actions & GAME_ROTATE_CCW) && rotate(g, 1)) ev |= GAME_EV_ROTATE;
    if (actions & GAME_HARD_DROP) {
        int rows = 0;
        while (fall(g)) rows++;
        g->score += 2u * (unsigned)rows;
        return ev | GAME_EV_HARD_DROP | lock_piece(g);
    }

    /* Gravity; held soft drop is twenty times faster and scores a point a row. */
    g->soft_dropping = (actions & GAME_SOFT_DROP) != 0;
    int period = game_gravity_ms(g->level);
    if (g->soft_dropping) period = period / 20 > 0 ? period / 20 : 1;
    g->gravity_ms += ms;
    while (g->gravity_ms >= period) {
        g->gravity_ms -= period;
        if (!fall(g)) {
            g->gravity_ms = 0;
            break;
        }
        if (g->soft_dropping) g->score++;
    }

    /* On the ground: lock after the delay, or at once when out of resets. */
    if (!fits(g, g->piece, g->rot, g->x, g->y + 1)) {
        g->lock_ms += ms;
        if (g->lock_ms >= GAME_LOCK_MS) ev |= lock_piece(g);
    } else {
        g->lock_ms = 0;
    }
    return ev;
}
