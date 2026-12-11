/* The cykchess bot (see search.h). */
#include "search.h"

#include <stdlib.h>
#include <string.h>

#define INF 32000
#define MAX_PLY 64
#define TT_BITS 18 /* 2^18 entries of 16 bytes: 4 MiB */

static const int VALUE[7] = { 0, 100, 320, 330, 500, 900, 0 };

/* Piece-square tables from White's side, a8 first (as read on a diagram),
 * after Tomasz Michniewski's "Simplified evaluation function". */
static const int8_t PST[7][64] = {
    { 0 },
    { 0, 0, 0, 0, 0, 0, 0, 0, 50, 50, 50, 50, 50, 50, 50, 50, 10, 10, 20, 30, 30, 20, 10, 10, 5, 5, 10, 25, 25, 10, 5, 5,
      0, 0, 0, 20, 20, 0, 0, 0, 5, -5, -10, 0, 0, -10, -5, 5, 5, 10, 10, -20, -20, 10, 10, 5, 0, 0, 0, 0, 0, 0, 0, 0 },
    { -50, -40, -30, -30, -30, -30, -40, -50, -40, -20, 0, 0, 0, 0, -20, -40, -30, 0, 10, 15, 15, 10, 0, -30,
      -30, 5, 15, 20, 20, 15, 5, -30, -30, 0, 15, 20, 20, 15, 0, -30, -30, 5, 10, 15, 15, 10, 5, -30,
      -40, -20, 0, 5, 5, 0, -20, -40, -50, -40, -30, -30, -30, -30, -40, -50 },
    { -20, -10, -10, -10, -10, -10, -10, -20, -10, 0, 0, 0, 0, 0, 0, -10, -10, 0, 5, 10, 10, 5, 0, -10,
      -10, 5, 5, 10, 10, 5, 5, -10, -10, 0, 10, 10, 10, 10, 0, -10, -10, 10, 10, 10, 10, 10, 10, -10,
      -10, 5, 0, 0, 0, 0, 5, -10, -20, -10, -10, -10, -10, -10, -10, -20 },
    { 0, 0, 0, 0, 0, 0, 0, 0, 5, 10, 10, 10, 10, 10, 10, 5, -5, 0, 0, 0, 0, 0, 0, -5, -5, 0, 0, 0, 0, 0, 0, -5,
      -5, 0, 0, 0, 0, 0, 0, -5, -5, 0, 0, 0, 0, 0, 0, -5, -5, 0, 0, 0, 0, 0, 0, -5, 0, 0, 0, 5, 5, 0, 0, 0 },
    { -20, -10, -10, -5, -5, -10, -10, -20, -10, 0, 0, 0, 0, 0, 0, -10, -10, 0, 5, 5, 5, 5, 0, -10,
      -5, 0, 5, 5, 5, 5, 0, -5, 0, 0, 5, 5, 5, 5, 0, -5, -10, 5, 5, 5, 5, 5, 0, -10,
      -10, 0, 5, 0, 0, 0, 0, -10, -20, -10, -10, -5, -5, -10, -10, -20 },
    { -30, -40, -40, -50, -50, -40, -40, -30, -30, -40, -40, -50, -50, -40, -40, -30, -30, -40, -40, -50, -50, -40, -40, -30,
      -30, -40, -40, -50, -50, -40, -40, -30, -20, -30, -30, -40, -40, -30, -30, -20, -10, -20, -20, -20, -20, -20, -20, -10,
      20, 20, 0, 0, 0, 0, 20, 20, 20, 30, 10, 0, 0, 10, 30, 20 },
};
/* The king in the endgame: to the centre. */
static const int8_t KING_END[64] = {
    -50, -40, -30, -20, -20, -30, -40, -50, -30, -20, -10, 0, 0, -10, -20, -30, -30, -10, 20, 30, 30, 20, -10, -30,
    -30, -10, 30, 40, 40, 30, -10, -30, -30, -10, 30, 40, 40, 30, -10, -30, -30, -10, 20, 30, 30, 20, -10, -30,
    -30, -30, 0, 0, 0, 0, -30, -30, -50, -30, -30, -30, -30, -30, -30, -50,
};

static int pst_index(int sq, int color) {
    int file = SQ_FILE(sq), rank = SQ_RANK(sq);
    return color == WHITE ? (7 - rank) * 8 + file : rank * 8 + file;
}

int evaluate_white(const position_t* p) {
    int score = 0, material[2] = { 0, 0 };
    for (int sq = 0; sq < 128; sq++) {
        if (!ON_BOARD(sq) || !p->sq[sq]) continue;
        int t = PIECE_TYPE(p->sq[sq]);
        if (t != PAWN && t != KING) material[PIECE_COLOR(p->sq[sq]) >> 3] += VALUE[t];
    }
    /* Endgame: no queens, or little else besides them. */
    int endgame = material[0] <= 1300 && material[1] <= 1300;
    for (int sq = 0; sq < 128; sq++) {
        if (!ON_BOARD(sq) || !p->sq[sq]) continue;
        int piece = p->sq[sq], t = PIECE_TYPE(piece), c = PIECE_COLOR(piece);
        int i = pst_index(sq, c);
        int v = VALUE[t] + (t == KING && endgame ? KING_END[i] : PST[t][i]);
        score += c == WHITE ? v : -v;
    }
    return score;
}

/* ---- Transposition table -------------------------------------------------- */

enum { TT_EXACT, TT_LOWER, TT_UPPER };
typedef struct {
    uint64_t key;
    move_t move;
    int16_t score;
    uint8_t depth, flag;
} tt_entry_t;

/* ---- Search state --------------------------------------------------------- */

typedef struct {
    position_t pos;
    const search_limits_t* lim;
    tt_entry_t* tt;
    uint64_t* hashes;      /* positions so far (game, then search path) */
    int hash_count, game_hash_count;
    unsigned long nodes;
    unsigned start, deadline;
    int stopped;
    move_t killers[MAX_PLY][2];
    int history[16][128];
    uint32_t rng;
} search_t;

static int out_of_time(search_t* s) {
    if (s->stopped) return 1;
    if ((s->nodes & 1023) == 0) {
        if ((s->lim->stop && *s->lim->stop) || (int)(s->lim->now_ms() - s->deadline) >= 0) s->stopped = 1;
    }
    return s->stopped;
}

static int evaluate(search_t* s) {
    int v = evaluate_white(&s->pos);
    if (s->lim->noise) {
        /* The same position gets the same noise within a search. */
        uint32_t h = (uint32_t)(s->pos.hash ^ (s->pos.hash >> 32)) ^ s->rng;
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        v += (int)(h % (uint32_t)(2 * s->lim->noise + 1)) - s->lim->noise;
    }
    return s->pos.side == WHITE ? v : -v;
}

/* A repetition of a position since the last irreversible move: a draw. */
static int repeated(search_t* s) {
    for (int i = s->hash_count - 2, k = 2; i >= 0 && k <= s->pos.halfmove; i -= 2, k += 2)
        if (s->hashes[i] == s->pos.hash) return 1;
    return 0;
}

static int score_move(search_t* s, move_t m, move_t best, int ply) {
    if (m == best) return 1 << 30;
    int to = MOVE_TO(m), from = MOVE_FROM(m);
    if (MOVE_FLAGS(m) & MF_CAPTURE) {
        int victim = MOVE_FLAGS(m) & MF_EP ? PAWN : PIECE_TYPE(s->pos.sq[to]);
        return (1 << 24) + VALUE[victim] * 16 - VALUE[PIECE_TYPE(s->pos.sq[from])] / 16;
    }
    if (MOVE_PROMO(m)) return (1 << 23) + VALUE[MOVE_PROMO(m)];
    if (ply < MAX_PLY && (s->killers[ply][0] == m || s->killers[ply][1] == m)) return 1 << 22;
    return s->history[s->pos.sq[from]][to];
}

static void order(search_t* s, move_list_t* l, int* scores, move_t best, int ply) {
    for (int i = 0; i < l->count; i++) scores[i] = score_move(s, l->moves[i], best, ply);
}

/* Takes the best-scored move from i on and swaps it to i. */
static move_t pick(move_list_t* l, int* scores, int i) {
    int best = i;
    for (int k = i + 1; k < l->count; k++)
        if (scores[k] > scores[best]) best = k;
    move_t m = l->moves[best];
    int sc = scores[best];
    l->moves[best] = l->moves[i], scores[best] = scores[i];
    l->moves[i] = m, scores[i] = sc;
    return m;
}

static void push_hash(search_t* s) { s->hashes[s->hash_count++] = s->pos.hash; }

static int quiesce(search_t* s, int alpha, int beta, int ply) {
    s->nodes++;
    if (out_of_time(s)) return 0;
    int stand = evaluate(s);
    if (ply >= MAX_PLY - 1) return stand;
    if (stand >= beta) return stand;
    if (stand > alpha) alpha = stand;
    move_list_t l;
    int scores[MAX_MOVES];
    generate_moves(&s->pos, &l, 1);
    order(s, &l, scores, NO_MOVE, MAX_PLY);
    for (int i = 0; i < l.count; i++) {
        move_t m = pick(&l, scores, i);
        undo_t u;
        if (!make_move(&s->pos, m, &u)) continue;
        int v = -quiesce(s, -beta, -alpha, ply + 1);
        unmake_move(&s->pos, &u);
        if (s->stopped) return 0;
        if (v > alpha) {
            alpha = v;
            if (alpha >= beta) break;
        }
    }
    return alpha;
}

static int negamax(search_t* s, int depth, int alpha, int beta, int ply, int allow_null) {
    if (ply > 0 && (s->pos.halfmove >= 100 || repeated(s))) return 0;
    int check = in_check(&s->pos);
    if (check) depth++; /* look further at checks */
    if (depth <= 0 || ply >= MAX_PLY - 1) return quiesce(s, alpha, beta, ply);
    s->nodes++;
    if (out_of_time(s)) return 0;

    tt_entry_t* e = &s->tt[s->pos.hash & ((1u << TT_BITS) - 1)];
    move_t tt_move = NO_MOVE;
    if (e->key == s->pos.hash) {
        tt_move = e->move;
        if (ply > 0 && e->depth >= depth) {
            int v = e->score;
            if (v > MATE_SCORE - MAX_PLY) v -= ply;
            else if (v < -MATE_SCORE + MAX_PLY) v += ply;
            if (e->flag == TT_EXACT) return v;
            if (e->flag == TT_LOWER && v >= beta) return v;
            if (e->flag == TT_UPPER && v <= alpha) return v;
        }
    }

    /* Null move: if passing still beats beta, this line is good enough.
     * Not in check or with only pawns left (zugzwang). */
    if (allow_null && !check && depth >= 3 && ply > 0) {
        int pieces = 0;
        for (int sq = 0; sq < 128 && !pieces; sq++)
            if (ON_BOARD(sq) && s->pos.sq[sq] && PIECE_COLOR(s->pos.sq[sq]) == s->pos.side) {
                int t = PIECE_TYPE(s->pos.sq[sq]);
                pieces = t != PAWN && t != KING;
            }
        if (pieces) {
            undo_t u;
            make_null(&s->pos, &u);
            push_hash(s);
            int v = -negamax(s, depth - 3, -beta, -beta + 1, ply + 1, 0);
            s->hash_count--;
            unmake_null(&s->pos, &u);
            if (s->stopped) return 0;
            if (v >= beta) return beta;
        }
    }

    move_list_t l;
    int scores[MAX_MOVES];
    generate_moves(&s->pos, &l, 0);
    order(s, &l, scores, tt_move, ply);
    int best = -INF, legal = 0, orig_alpha = alpha;
    move_t best_move = NO_MOVE;
    for (int i = 0; i < l.count; i++) {
        move_t m = pick(&l, scores, i);
        undo_t u;
        if (!make_move(&s->pos, m, &u)) continue;
        legal++;
        push_hash(s);
        int v;
        if (legal == 1) {
            v = -negamax(s, depth - 1, -beta, -alpha, ply + 1, 1);
        } else {
            /* Later moves: a null-window search first, the full one if it
             * may be better. */
            v = -negamax(s, depth - 1, -alpha - 1, -alpha, ply + 1, 1);
            if (v > alpha && v < beta) v = -negamax(s, depth - 1, -beta, -alpha, ply + 1, 1);
        }
        s->hash_count--;
        unmake_move(&s->pos, &u);
        if (s->stopped) return 0;
        if (v > best) {
            best = v;
            best_move = m;
        }
        if (v > alpha) {
            alpha = v;
            if (alpha >= beta) {
                if (!(MOVE_FLAGS(m) & MF_CAPTURE) && ply < MAX_PLY) {
                    if (s->killers[ply][0] != m) s->killers[ply][1] = s->killers[ply][0], s->killers[ply][0] = m;
                    s->history[s->pos.sq[MOVE_FROM(m)]][MOVE_TO(m)] += depth * depth;
                }
                break;
            }
        }
    }
    if (!legal) return check ? -MATE_SCORE + ply : 0;

    int stored = best;
    if (stored > MATE_SCORE - MAX_PLY) stored += ply;
    else if (stored < -MATE_SCORE + MAX_PLY) stored -= ply;
    e->key = s->pos.hash;
    e->move = best_move;
    e->score = (int16_t)stored;
    e->depth = (uint8_t)(depth > 255 ? 255 : depth);
    e->flag = best <= orig_alpha ? TT_UPPER : best >= beta ? TT_LOWER : TT_EXACT;
    return best;
}

search_result_t search_best(const game_t* g, const search_limits_t* limits) {
    search_result_t r = { NO_MOVE, 0, 0, 0 };
    search_t* s = calloc(1, sizeof *s);
    if (!s) return r;
    s->tt = calloc((size_t)1 << TT_BITS, sizeof(tt_entry_t));
    s->hashes = malloc(((size_t)g->count + MAX_PLY * 2 + 2) * sizeof(uint64_t));
    if (!s->tt || !s->hashes) {
        free(s->tt);
        free(s->hashes);
        free(s);
        return r;
    }
    s->pos = g->pos;
    s->lim = limits;
    memcpy(s->hashes, g->hashes, (size_t)g->count * sizeof(uint64_t));
    s->hash_count = s->game_hash_count = g->count;
    push_hash(s);
    s->rng = limits->seed;
    s->start = limits->now_ms();
    s->deadline = s->start + (unsigned)(limits->time_ms > 0 ? limits->time_ms : 1000);

    move_list_t legal;
    generate_legal(&s->pos, &legal);
    if (legal.count) r.move = legal.moves[0];
    if (legal.count > 1) {
        int max_depth = limits->max_depth > 0 && limits->max_depth < MAX_PLY ? limits->max_depth : MAX_PLY - 1;
        for (int depth = 1; depth <= max_depth; depth++) {
            int v = negamax(s, depth, -INF, INF, 0, 0);
            if (s->stopped) break;
            tt_entry_t* e = &s->tt[s->pos.hash & ((1u << TT_BITS) - 1)];
            if (e->key == s->pos.hash && e->move) r.move = e->move;
            r.score = v;
            r.depth = depth;
            /* A forced mate found: no need to look further. */
            if (v > MATE_SCORE - MAX_PLY || v < -MATE_SCORE + MAX_PLY) break;
            /* Another iteration would likely not finish in time. */
            if ((int)(limits->now_ms() - s->start) * 3 > limits->time_ms) break;
        }
    }
    r.nodes = s->nodes;
    free(s->tt);
    free(s->hashes);
    free(s);
    return r;
}
