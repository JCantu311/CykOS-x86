/* Cykis game rules: the board, the pieces, rotation with wall kicks, hold,
 * the next-piece queue, gravity, lock delay, line clears, levels and
 * scoring. No drawing, input or timing source: the program calls
 * game_tick with the time that passed and the actions the player took, and
 * reads the state back. Kept free of the window system so it can be built
 * and tested on the host. */
#ifndef CYKIS_GAME_H
#define CYKIS_GAME_H

#include <stdint.h>

#define GAME_W 10
#define GAME_H 20            /* visible rows */
#define GAME_HIDDEN 2        /* rows above the visible board where pieces appear */
#define GAME_ROWS (GAME_H + GAME_HIDDEN)
#define GAME_QUEUE 5         /* pieces shown in the next-piece queue */
#define GAME_PIECES 7        /* I, J, L, O, S, T, Z */
#define GAME_LOCK_MS 500
#define GAME_LOCK_RESETS 15
#define GAME_CLEAR_MS 200    /* full rows flash this long before they go */
#define GAME_LINES_PER_LEVEL 10

enum { PIECE_I, PIECE_J, PIECE_L, PIECE_O, PIECE_S, PIECE_T, PIECE_Z };

/* What happened during a tick, for sounds and effects. */
enum {
    GAME_EV_MOVE = 1 << 0,
    GAME_EV_ROTATE = 1 << 1,
    GAME_EV_LOCK = 1 << 2,
    GAME_EV_CLEAR = 1 << 3,   /* rows started flashing: see clear_count */
    GAME_EV_TETRIS = 1 << 4,  /* four at once */
    GAME_EV_LEVEL = 1 << 5,
    GAME_EV_HOLD = 1 << 6,
    GAME_EV_OVER = 1 << 7,
    GAME_EV_HARD_DROP = 1 << 8,
};

typedef struct {
    /* 0 empty, else piece + 1. Row 0 is the top hidden row. */
    uint8_t cells[GAME_ROWS][GAME_W];
    int piece, rot, x, y;          /* the falling piece; y counts rows from the top */
    int hold;                      /* -1: nothing held */
    int hold_used;                 /* hold was used since the last piece locked */
    int queue[GAME_QUEUE];
    uint8_t bag[GAME_PIECES];
    int bag_left;
    uint32_t seed;
    unsigned score, lines, level;
    int start_level;
    int over;
    int gravity_ms, lock_ms, lock_resets;
    int lowest_y;                  /* lowest row reached, for lock resets */
    int clear_rows[4], clear_count, clear_ms; /* rows flashing before removal */
    int soft_dropping;
} game_t;

/* Player actions for one tick (any combination). */
enum {
    GAME_LEFT = 1 << 0,
    GAME_RIGHT = 1 << 1,
    GAME_ROTATE_CW = 1 << 2,
    GAME_ROTATE_CCW = 1 << 3,
    GAME_SOFT_DROP = 1 << 4,       /* held down: falls 20 times faster */
    GAME_HARD_DROP = 1 << 5,
    GAME_HOLD = 1 << 6,
};

void game_new(game_t* g, uint32_t seed, int start_level);
/* Advances `ms` milliseconds with `actions`; returns GAME_EV_* bits. */
int game_tick(game_t* g, int ms, unsigned actions);
/* Whether piece `p` in rotation `rot` covers cell (col, row) of its 4 x 4 box. */
int game_piece_cell(int p, int rot, int col, int row);
/* The row the falling piece would land on. */
int game_ghost_y(const game_t* g);
/* Milliseconds a row takes to fall at `level`. */
int game_gravity_ms(unsigned level);

#endif
