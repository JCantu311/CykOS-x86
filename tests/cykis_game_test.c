/* Host test for the Cykis rules (desktop/cykis/game.c). Built and run by
 * tests/test_cykis_game.py. */
#include <stdio.h>
#include <string.h>

#include "../desktop/cykis/game.h"

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static int count_cells(const game_t* g) {
    int n = 0;
    for (int r = 0; r < GAME_ROWS; r++)
        for (int c = 0; c < GAME_W; c++) n += g->cells[r][c] != 0;
    return n;
}

/* Every piece has four cells in every rotation. */
static void test_shapes(void) {
    for (int p = 0; p < GAME_PIECES; p++)
        for (int r = 0; r < 4; r++) {
            int n = 0;
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++) n += game_piece_cell(p, r, x, y);
            CHECK(n == 4);
        }
}

/* The first seven pieces (and every later group of seven) are all different. */
static void test_bag(void) {
    game_t g;
    game_new(&g, 12345, 1);
    int seen[GAME_PIECES] = { 0 };
    seen[g.piece]++;
    for (int i = 0; i < GAME_QUEUE; i++) seen[g.queue[i]]++;
    /* six of the first bag are visible (the current piece and five queued) */
    for (int p = 0; p < GAME_PIECES; p++) CHECK(seen[p] <= 1);
}

/* Hard drop puts four cells on the floor and the next piece comes. */
static void test_hard_drop(void) {
    game_t g;
    game_new(&g, 7, 1);
    int next = g.queue[0];
    int ev = game_tick(&g, 0, GAME_HARD_DROP);
    CHECK(ev & GAME_EV_LOCK);
    CHECK(count_cells(&g) == 4);
    CHECK(g.piece == next);
    CHECK(g.score >= 2 * 17); /* dropped at least 17 rows */
    int bottom = 0;
    for (int c = 0; c < GAME_W; c++) bottom += g.cells[GAME_ROWS - 1][c] != 0;
    CHECK(bottom > 0);
}

/* Filling a row clears it after the flash and scores 100 x level. */
static void test_clear(void) {
    game_t g;
    game_new(&g, 99, 1);
    for (int c = 0; c < GAME_W; c++)
        if (c < 3 || c > 6) g.cells[GAME_ROWS - 1][c] = 1;
    /* An I piece lying flat fills columns 3-6. */
    g.piece = PIECE_I;
    g.rot = 0;
    g.x = 3;
    g.y = 2;
    int ev = game_tick(&g, 0, GAME_HARD_DROP);
    CHECK(ev & GAME_EV_CLEAR);
    CHECK(g.clear_count == 1);
    CHECK(g.lines == 1);
    CHECK(g.score > 100 && g.score < 200); /* 100 for the row, 2 a row dropped */
    game_tick(&g, GAME_CLEAR_MS, 0);
    CHECK(g.clear_count == 0);
    CHECK(count_cells(&g) == 0);
    CHECK(g.piece >= 0);
}

/* Four rows at once score 800 and are a tetris; ten lines raise the level. */
static void test_tetris_and_level(void) {
    game_t g;
    game_new(&g, 5, 1);
    g.lines = 8;
    for (int r = GAME_ROWS - 4; r < GAME_ROWS; r++)
        for (int c = 0; c < GAME_W; c++)
            if (c != 0) g.cells[r][c] = 2;
    g.piece = PIECE_I;
    g.rot = 1; /* upright, in column 2 of its box */
    g.x = -2;
    g.y = 2;
    unsigned before = g.score;
    int ev = game_tick(&g, 0, GAME_HARD_DROP);
    CHECK(ev & GAME_EV_TETRIS);
    CHECK(ev & GAME_EV_LEVEL);
    CHECK(g.level == 2);
    CHECK(g.score - before >= 800);
    game_tick(&g, GAME_CLEAR_MS, 0);
    CHECK(count_cells(&g) == 0);
}

/* Hold swaps once per piece. */
static void test_hold(void) {
    game_t g;
    game_new(&g, 3, 1);
    int first = g.piece, second = g.queue[0];
    int ev = game_tick(&g, 0, GAME_HOLD);
    CHECK(ev & GAME_EV_HOLD);
    CHECK(g.hold == first);
    CHECK(g.piece == second);
    ev = game_tick(&g, 0, GAME_HOLD);
    CHECK(!(ev & GAME_EV_HOLD));
    CHECK(g.piece == second);
    game_tick(&g, 0, GAME_HARD_DROP);
    ev = game_tick(&g, 0, GAME_HOLD);
    CHECK(ev & GAME_EV_HOLD);
    CHECK(g.piece == first);
}

/* A piece turned against the right wall is kicked back inside. */
static void test_wall_kick(void) {
    game_t g;
    game_new(&g, 11, 1);
    g.piece = PIECE_I;
    g.rot = 1;
    g.x = 7; /* upright in column 9 */
    g.y = 5;
    int ev = game_tick(&g, 0, GAME_ROTATE_CW);
    CHECK(ev & GAME_EV_ROTATE);
    CHECK(g.rot == 2);
    for (int c = 0; c < 4; c++) CHECK(g.x + c >= 0 && g.x + c < GAME_W);
}

/* Gravity moves one row a period; a grounded piece locks after the delay. */
static void test_gravity_and_lock(void) {
    game_t g;
    game_new(&g, 21, 1);
    int y = g.y;
    game_tick(&g, game_gravity_ms(1) - 1, 0);
    CHECK(g.y == y);
    game_tick(&g, 1, 0);
    CHECK(g.y == y + 1);
    while (g.y < game_ghost_y(&g)) game_tick(&g, game_gravity_ms(1), 0);
    int ev = game_tick(&g, GAME_LOCK_MS - 1, 0);
    CHECK(!(ev & GAME_EV_LOCK));
    ev = game_tick(&g, 1, 0);
    CHECK(ev & GAME_EV_LOCK);
}

/* Random play never puts a piece out of the board, and the game ends. */
static void test_random_play(void) {
    game_t g;
    game_new(&g, 2024, 1);
    unsigned seed = 77;
    int steps = 0;
    while (!g.over && steps < 200000) {
        seed = seed * 1103515245u + 12345u;
        unsigned a = (seed >> 16) & 0x7F;
        game_tick(&g, 16, a & ~(unsigned)GAME_HOLD);
        steps++;
        if (g.piece >= 0 && !g.over) /* the piece that ends the game may overlap */
            for (int r = 0; r < 4; r++)
                for (int c = 0; c < 4; c++)
                    if (game_piece_cell(g.piece, g.rot, c, r)) {
                        CHECK(g.x + c >= 0 && g.x + c < GAME_W && g.y + r >= 0 && g.y + r < GAME_ROWS);
                        CHECK(!g.cells[g.y + r][g.x + c]);
                    }
        if (failures) break;
    }
    CHECK(g.over);
}

int main(void) {
    test_shapes();
    test_bag();
    test_hard_drop();
    test_clear();
    test_tetris_and_level();
    test_hold();
    test_wall_kick();
    test_gravity_and_lock();
    test_random_play();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("cykis game: all tests passed\n");
    return 0;
}
