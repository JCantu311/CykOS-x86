/* The cykchess bot: iterative-deepening alpha-beta search with a
 * quiescence search, a transposition table and simple move ordering, over
 * an evaluation of material and piece-square tables. It stops at a time
 * limit or when asked to, and keeps no state the caller has to manage
 * besides the table. Safe to run on its own thread while the caller keeps
 * its game (search_best copies what it needs). */
#ifndef CYKCHESS_SEARCH_H
#define CYKCHESS_SEARCH_H

#include "chess.h"

typedef struct {
    int time_ms;           /* stop after about this long */
    int max_depth;         /* 0: no limit besides the time */
    int noise;             /* centipawns of randomness in the evaluation (easier play) */
    uint32_t seed;
    volatile int* stop;    /* set to nonzero (from another thread) to stop early */
    unsigned (*now_ms)(void);
} search_limits_t;

typedef struct {
    move_t move;           /* NO_MOVE only if there is no legal move */
    int score;             /* centipawns for the side to move */
    int depth;             /* deepest finished iteration */
    unsigned long nodes;
} search_result_t;

#define MATE_SCORE 30000

/* Finds a move for the side to move in `g`. */
search_result_t search_best(const game_t* g, const search_limits_t* limits);
/* The evaluation, from White's side (for tests). */
int evaluate_white(const position_t* p);

#endif
