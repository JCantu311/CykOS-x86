/* Chess rules for cykchess: positions, legal moves, making and taking back
 * moves, check, checkmate, stalemate and the draw rules (threefold
 * repetition, the fifty-move rule, insufficient material), FEN and move
 * names in standard algebraic notation. No drawing or input: built and
 * tested on the host too (tests/test_chess.py runs perft counts).
 *
 * The board is 0x88: square = rank * 16 + file, rank 0 is White's first
 * rank, and (square & 0x88) != 0 is off the board. */
#ifndef CYKCHESS_CHESS_H
#define CYKCHESS_CHESS_H

#include <stddef.h>
#include <stdint.h>

enum { EMPTY = 0, PAWN, KNIGHT, BISHOP, ROOK, QUEEN, KING };
#define WHITE 0
#define BLACK 8
#define PIECE_TYPE(p) ((p) & 7)
#define PIECE_COLOR(p) ((p) & 8)
#define SQ(file, rank) ((rank) * 16 + (file))
#define SQ_FILE(sq) ((sq) & 7)
#define SQ_RANK(sq) ((sq) >> 4)
#define ON_BOARD(sq) (!((sq) & 0x88))

/* Castling rights. */
#define CASTLE_WK 1
#define CASTLE_WQ 2
#define CASTLE_BK 4
#define CASTLE_BQ 8

/* A move: from, to, promotion piece type and flags in one int. */
typedef uint32_t move_t;
#define MOVE_FROM(m) ((int)((m) & 0x7F))
#define MOVE_TO(m) ((int)(((m) >> 8) & 0x7F))
#define MOVE_PROMO(m) ((int)(((m) >> 16) & 7))
#define MOVE_FLAGS(m) ((int)((m) >> 20))
#define MF_CAPTURE 1
#define MF_EP 2
#define MF_CASTLE 4
#define MF_DOUBLE 8
#define MAKE_MOVE(from, to, promo, flags) \
    ((move_t)(from) | (move_t)(to) << 8 | (move_t)(promo) << 16 | (move_t)(flags) << 20)
#define NO_MOVE 0

/* No position has more legal moves than this (the known maximum is 218). */
#define MAX_MOVES 256

typedef struct {
    move_t moves[MAX_MOVES];
    int count;
} move_list_t;

typedef struct {
    uint8_t sq[128];
    int side;              /* WHITE or BLACK to move */
    int castle;            /* CASTLE_* */
    int ep;                /* en passant target square, or -1 */
    int halfmove;          /* plies since a capture or pawn move */
    int fullmove;
    int king[2];           /* king squares, [side >> 3] */
    uint64_t hash;
} position_t;

/* What make_move needs to take a move back. */
typedef struct {
    move_t move;
    int captured, castle, ep, halfmove;
    uint64_t hash;
} undo_t;

void chess_init(void); /* once, before anything else */
int position_from_fen(position_t* p, const char* fen); /* 0, or -1 if malformed */
void position_to_fen(const position_t* p, char* out, size_t size);
#define START_FEN "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"

int square_attacked(const position_t* p, int sq, int by_color);
int in_check(const position_t* p);
/* Pseudo-legal moves (may leave the king in check), or only captures and
 * promotions (for the search). */
void generate_moves(const position_t* p, move_list_t* list, int captures_only);
void generate_legal(position_t* p, move_list_t* list);
/* Makes a pseudo-legal move; returns 0 (and takes it back) if it leaves
 * the mover's king in check. */
int make_move(position_t* p, move_t m, undo_t* u);
void unmake_move(position_t* p, const undo_t* u);
/* Passes the turn (for the search's null move). */
void make_null(position_t* p, undo_t* u);
void unmake_null(position_t* p, const undo_t* u);

/* Move names: "e4", "Nbd7", "exd6", "O-O", "e8=Q+", "Qh7#". `p` is the
 * position before the move. */
void move_to_san(position_t* p, move_t m, char* out, size_t size);
/* Coordinates: "e2e4", "e7e8q". */
void move_to_uci(move_t m, char* out, size_t size);
move_t move_from_uci(position_t* p, const char* text); /* NO_MOVE if not legal */

uint64_t perft(position_t* p, int depth);

/* A game: the position and the moves played, for undo and the draw rules. */
typedef struct {
    position_t pos;
    undo_t* history;
    uint64_t* hashes;      /* the position's hash before each move */
    int count, cap;
} game_t;

enum {
    GAME_ONGOING,
    GAME_CHECKMATE,        /* the side to move is mated */
    GAME_STALEMATE,
    GAME_DRAW_REPETITION,
    GAME_DRAW_FIFTY,
    GAME_DRAW_MATERIAL,
};

void game_init(game_t* g, const char* fen); /* NULL: the start position */
void game_free(game_t* g);
int game_play(game_t* g, move_t m);         /* 0 if not legal */
int game_undo(game_t* g);                   /* 0 if nothing to undo */
int game_status(game_t* g);
/* How often the current position has occurred (1 the first time). */
int game_repetitions(const game_t* g);
int insufficient_material(const position_t* p);

#endif
