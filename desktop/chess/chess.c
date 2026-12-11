/* Chess rules for cykchess (see chess.h). */
#include "chess.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int KNIGHT_STEPS[8] = { 33, 31, 18, 14, -33, -31, -18, -14 };
static const int KING_STEPS[8] = { 1, -1, 16, -16, 17, 15, -17, -15 };
static const int BISHOP_STEPS[4] = { 17, 15, -17, -15 };
static const int ROOK_STEPS[4] = { 1, -1, 16, -16 };

/* Castling rights lost when a piece moves from or to a square. */
static uint8_t castle_mask[128];

/* Zobrist keys. */
static uint64_t z_piece[16][128];
static uint64_t z_side, z_castle[16], z_ep[8];

static uint64_t splitmix(uint64_t* s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

void chess_init(void) {
    static int done;
    if (done) return;
    done = 1;
    uint64_t s = 0xC4E55u;
    for (int p = 0; p < 16; p++)
        for (int sq = 0; sq < 128; sq++) z_piece[p][sq] = splitmix(&s);
    z_side = splitmix(&s);
    for (int i = 0; i < 16; i++) z_castle[i] = splitmix(&s);
    for (int i = 0; i < 8; i++) z_ep[i] = splitmix(&s);
    memset(castle_mask, 0xF, sizeof castle_mask);
    castle_mask[SQ(4, 0)] &= (uint8_t)~(CASTLE_WK | CASTLE_WQ);
    castle_mask[SQ(7, 0)] &= (uint8_t)~CASTLE_WK;
    castle_mask[SQ(0, 0)] &= (uint8_t)~CASTLE_WQ;
    castle_mask[SQ(4, 7)] &= (uint8_t)~(CASTLE_BK | CASTLE_BQ);
    castle_mask[SQ(7, 7)] &= (uint8_t)~CASTLE_BK;
    castle_mask[SQ(0, 7)] &= (uint8_t)~CASTLE_BQ;
}

static uint64_t compute_hash(const position_t* p) {
    uint64_t h = 0;
    for (int sq = 0; sq < 128; sq++)
        if (ON_BOARD(sq) && p->sq[sq]) h ^= z_piece[p->sq[sq]][sq];
    if (p->side == BLACK) h ^= z_side;
    h ^= z_castle[p->castle];
    if (p->ep >= 0) h ^= z_ep[SQ_FILE(p->ep)];
    return h;
}

/* ---- FEN ------------------------------------------------------------------ */

static const char PIECE_CHARS[] = " PNBRQK";

int position_from_fen(position_t* p, const char* fen) {
    memset(p, 0, sizeof *p);
    p->ep = -1;
    p->king[0] = p->king[1] = -1;
    int file = 0, rank = 7;
    const char* c = fen;
    for (; *c && *c != ' '; c++) {
        if (*c == '/') {
            if (file != 8 || rank == 0) return -1;
            file = 0;
            rank--;
        } else if (*c >= '1' && *c <= '8') {
            file += *c - '0';
            if (file > 8) return -1;
        } else {
            const char* k = strchr(PIECE_CHARS, *c >= 'a' ? *c - 32 : *c);
            if (!k || k == PIECE_CHARS || file > 7) return -1;
            int piece = (int)(k - PIECE_CHARS) | (*c >= 'a' ? BLACK : WHITE);
            p->sq[SQ(file, rank)] = (uint8_t)piece;
            if (PIECE_TYPE(piece) == KING) p->king[PIECE_COLOR(piece) >> 3] = SQ(file, rank);
            file++;
        }
    }
    if (rank != 0 || file != 8 || p->king[0] < 0 || p->king[1] < 0) return -1;
    while (*c == ' ') c++;
    p->side = *c == 'b' ? BLACK : WHITE;
    if (*c) c++;
    while (*c == ' ') c++;
    for (; *c && *c != ' '; c++) {
        if (*c == 'K') p->castle |= CASTLE_WK;
        else if (*c == 'Q') p->castle |= CASTLE_WQ;
        else if (*c == 'k') p->castle |= CASTLE_BK;
        else if (*c == 'q') p->castle |= CASTLE_BQ;
    }
    while (*c == ' ') c++;
    if (c[0] >= 'a' && c[0] <= 'h' && c[1] >= '1' && c[1] <= '8') {
        p->ep = SQ(c[0] - 'a', c[1] - '1');
        c += 2;
    } else if (*c) {
        c++;
    }
    while (*c == ' ') c++;
    p->halfmove = *c ? atoi(c) : 0;
    while (*c && *c != ' ') c++;
    while (*c == ' ') c++;
    p->fullmove = *c ? atoi(c) : 1;
    if (p->fullmove < 1) p->fullmove = 1;
    p->hash = compute_hash(p);
    return 0;
}

void position_to_fen(const position_t* p, char* out, size_t size) {
    char buf[100];
    int n = 0;
    for (int rank = 7; rank >= 0; rank--) {
        int empty = 0;
        for (int file = 0; file < 8; file++) {
            int piece = p->sq[SQ(file, rank)];
            if (!piece) {
                empty++;
                continue;
            }
            if (empty) buf[n++] = (char)('0' + empty), empty = 0;
            char ch = PIECE_CHARS[PIECE_TYPE(piece)];
            buf[n++] = PIECE_COLOR(piece) == BLACK ? (char)(ch + 32) : ch;
        }
        if (empty) buf[n++] = (char)('0' + empty);
        if (rank) buf[n++] = '/';
    }
    buf[n] = 0;
    char castle[5];
    int k = 0;
    if (p->castle & CASTLE_WK) castle[k++] = 'K';
    if (p->castle & CASTLE_WQ) castle[k++] = 'Q';
    if (p->castle & CASTLE_BK) castle[k++] = 'k';
    if (p->castle & CASTLE_BQ) castle[k++] = 'q';
    if (!k) castle[k++] = '-';
    castle[k] = 0;
    char ep[3] = "-";
    if (p->ep >= 0) ep[0] = (char)('a' + SQ_FILE(p->ep)), ep[1] = (char)('1' + SQ_RANK(p->ep)), ep[2] = 0;
    snprintf(out, size, "%s %c %s %s %d %d", buf, p->side == WHITE ? 'w' : 'b', castle, ep, p->halfmove, p->fullmove);
}

/* ---- Attacks -------------------------------------------------------------- */

int square_attacked(const position_t* p, int sq, int by) {
    /* Pawns: a white pawn attacks up the board, so look down from sq. */
    int dir = by == WHITE ? -16 : 16;
    int pawn = PAWN | by;
    if (ON_BOARD(sq + dir - 1) && p->sq[sq + dir - 1] == pawn) return 1;
    if (ON_BOARD(sq + dir + 1) && p->sq[sq + dir + 1] == pawn) return 1;
    for (int i = 0; i < 8; i++) {
        int t = sq + KNIGHT_STEPS[i];
        if (ON_BOARD(t) && p->sq[t] == (KNIGHT | by)) return 1;
        t = sq + KING_STEPS[i];
        if (ON_BOARD(t) && p->sq[t] == (KING | by)) return 1;
    }
    for (int i = 0; i < 4; i++) {
        for (int t = sq + BISHOP_STEPS[i]; ON_BOARD(t); t += BISHOP_STEPS[i]) {
            int q = p->sq[t];
            if (!q) continue;
            if (PIECE_COLOR(q) == by && (PIECE_TYPE(q) == BISHOP || PIECE_TYPE(q) == QUEEN)) return 1;
            break;
        }
        for (int t = sq + ROOK_STEPS[i]; ON_BOARD(t); t += ROOK_STEPS[i]) {
            int q = p->sq[t];
            if (!q) continue;
            if (PIECE_COLOR(q) == by && (PIECE_TYPE(q) == ROOK || PIECE_TYPE(q) == QUEEN)) return 1;
            break;
        }
    }
    return 0;
}

int in_check(const position_t* p) {
    return square_attacked(p, p->king[p->side >> 3], p->side ^ BLACK);
}

/* ---- Move generation ------------------------------------------------------ */

static void add(move_list_t* l, int from, int to, int promo, int flags) {
    l->moves[l->count++] = MAKE_MOVE(from, to, promo, flags);
}

static void add_pawn(move_list_t* l, int from, int to, int flags, int promote) {
    if (promote) {
        add(l, from, to, QUEEN, flags);
        add(l, from, to, ROOK, flags);
        add(l, from, to, BISHOP, flags);
        add(l, from, to, KNIGHT, flags);
    } else {
        add(l, from, to, 0, flags);
    }
}

void generate_moves(const position_t* p, move_list_t* l, int captures_only) {
    int us = p->side, them = us ^ BLACK;
    l->count = 0;
    for (int from = 0; from < 128; from++) {
        if (!ON_BOARD(from)) {
            from += 7;
            continue;
        }
        int piece = p->sq[from];
        if (!piece || PIECE_COLOR(piece) != us) continue;
        int type = PIECE_TYPE(piece);
        if (type == PAWN) {
            int up = us == WHITE ? 16 : -16;
            int start = us == WHITE ? 1 : 6, last = us == WHITE ? 7 : 0;
            int to = from + up;
            int promote = ON_BOARD(to) && SQ_RANK(to) == last;
            if (ON_BOARD(to) && !p->sq[to]) {
                if (!captures_only || promote) add_pawn(l, from, to, 0, promote);
                if (!captures_only && SQ_RANK(from) == start && !p->sq[to + up]) add(l, from, to + up, 0, MF_DOUBLE);
            }
            for (int side = -1; side <= 1; side += 2) {
                int t = from + up + side;
                if (!ON_BOARD(t)) continue;
                if (p->sq[t] && PIECE_COLOR(p->sq[t]) == them) add_pawn(l, from, t, MF_CAPTURE, promote);
                else if (t == p->ep) add(l, from, t, 0, MF_CAPTURE | MF_EP);
            }
            continue;
        }
        if (type == KNIGHT || type == KING) {
            const int* steps = type == KNIGHT ? KNIGHT_STEPS : KING_STEPS;
            for (int i = 0; i < 8; i++) {
                int t = from + steps[i];
                if (!ON_BOARD(t)) continue;
                if (!p->sq[t]) {
                    if (!captures_only) add(l, from, t, 0, 0);
                } else if (PIECE_COLOR(p->sq[t]) == them) {
                    add(l, from, t, 0, MF_CAPTURE);
                }
            }
            if (type == KING && !captures_only) {
                /* Castling: rights, empty squares between, and the king
                 * neither in check nor passing an attacked square. */
                int rank = us == WHITE ? 0 : 7;
                int k_right = us == WHITE ? CASTLE_WK : CASTLE_BK, q_right = us == WHITE ? CASTLE_WQ : CASTLE_BQ;
                if (from == SQ(4, rank) && (p->castle & (k_right | q_right)) && !square_attacked(p, from, them)) {
                    if ((p->castle & k_right) && !p->sq[SQ(5, rank)] && !p->sq[SQ(6, rank)] &&
                        p->sq[SQ(7, rank)] == (ROOK | us) && !square_attacked(p, SQ(5, rank), them))
                        add(l, from, SQ(6, rank), 0, MF_CASTLE);
                    if ((p->castle & q_right) && !p->sq[SQ(3, rank)] && !p->sq[SQ(2, rank)] && !p->sq[SQ(1, rank)] &&
                        p->sq[SQ(0, rank)] == (ROOK | us) && !square_attacked(p, SQ(3, rank), them))
                        add(l, from, SQ(2, rank), 0, MF_CASTLE);
                }
            }
            continue;
        }
        /* Sliders. */
        const int* steps = type == BISHOP ? BISHOP_STEPS : ROOK_STEPS;
        int nsteps = 4;
        for (int pass = 0; pass < (type == QUEEN ? 2 : 1); pass++) {
            if (type == QUEEN) steps = pass ? ROOK_STEPS : BISHOP_STEPS;
            for (int i = 0; i < nsteps; i++)
                for (int t = from + steps[i]; ON_BOARD(t); t += steps[i]) {
                    if (!p->sq[t]) {
                        if (!captures_only) add(l, from, t, 0, 0);
                        continue;
                    }
                    if (PIECE_COLOR(p->sq[t]) == them) add(l, from, t, 0, MF_CAPTURE);
                    break;
                }
        }
    }
}

/* ---- Making moves --------------------------------------------------------- */

static void put(position_t* p, int sq, int piece) {
    p->sq[sq] = (uint8_t)piece;
    p->hash ^= z_piece[piece][sq];
}

static void lift(position_t* p, int sq) {
    p->hash ^= z_piece[p->sq[sq]][sq];
    p->sq[sq] = 0;
}

int make_move(position_t* p, move_t m, undo_t* u) {
    int from = MOVE_FROM(m), to = MOVE_TO(m), flags = MOVE_FLAGS(m);
    int us = p->side;
    int piece = p->sq[from];
    u->move = m;
    u->castle = p->castle;
    u->ep = p->ep;
    u->halfmove = p->halfmove;
    u->hash = p->hash;
    u->captured = 0;

    if (p->ep >= 0) p->hash ^= z_ep[SQ_FILE(p->ep)];
    p->ep = -1;
    p->halfmove++;
    if (flags & MF_EP) {
        int victim = to + (us == WHITE ? -16 : 16);
        u->captured = p->sq[victim];
        lift(p, victim);
        p->halfmove = 0;
    } else if (p->sq[to]) {
        u->captured = p->sq[to];
        lift(p, to);
        p->halfmove = 0;
    }
    lift(p, from);
    put(p, to, MOVE_PROMO(m) ? (MOVE_PROMO(m) | us) : piece);
    if (PIECE_TYPE(piece) == PAWN) {
        p->halfmove = 0;
        if (flags & MF_DOUBLE) {
            p->ep = (from + to) / 2;
            p->hash ^= z_ep[SQ_FILE(p->ep)];
        }
    }
    if (PIECE_TYPE(piece) == KING) {
        p->king[us >> 3] = to;
        if (flags & MF_CASTLE) {
            int rank = SQ_RANK(from);
            int rook_from = to > from ? SQ(7, rank) : SQ(0, rank), rook_to = to > from ? SQ(5, rank) : SQ(3, rank);
            int rook = p->sq[rook_from];
            lift(p, rook_from);
            put(p, rook_to, rook);
        }
    }
    p->hash ^= z_castle[p->castle];
    p->castle &= castle_mask[from] & castle_mask[to];
    p->hash ^= z_castle[p->castle];
    if (us == BLACK) p->fullmove++;
    p->side ^= BLACK;
    p->hash ^= z_side;

    if (square_attacked(p, p->king[us >> 3], p->side)) {
        unmake_move(p, u);
        return 0;
    }
    return 1;
}

void unmake_move(position_t* p, const undo_t* u) {
    move_t m = u->move;
    int from = MOVE_FROM(m), to = MOVE_TO(m), flags = MOVE_FLAGS(m);
    p->side ^= BLACK;
    int us = p->side;
    if (us == BLACK) p->fullmove--;
    int piece = MOVE_PROMO(m) ? (PAWN | us) : p->sq[to];
    p->sq[to] = 0;
    p->sq[from] = (uint8_t)piece;
    if (flags & MF_EP) p->sq[to + (us == WHITE ? -16 : 16)] = (uint8_t)u->captured;
    else p->sq[to] = (uint8_t)u->captured;
    if (PIECE_TYPE(piece) == KING) {
        p->king[us >> 3] = from;
        if (flags & MF_CASTLE) {
            int rank = SQ_RANK(from);
            int rook_from = to > from ? SQ(7, rank) : SQ(0, rank), rook_to = to > from ? SQ(5, rank) : SQ(3, rank);
            p->sq[rook_from] = p->sq[rook_to];
            p->sq[rook_to] = 0;
        }
    }
    p->castle = u->castle;
    p->ep = u->ep;
    p->halfmove = u->halfmove;
    p->hash = u->hash;
}

void make_null(position_t* p, undo_t* u) {
    u->move = NO_MOVE;
    u->ep = p->ep;
    u->hash = p->hash;
    u->halfmove = p->halfmove;
    u->castle = p->castle;
    if (p->ep >= 0) p->hash ^= z_ep[SQ_FILE(p->ep)];
    p->ep = -1;
    p->side ^= BLACK;
    p->hash ^= z_side;
}

void unmake_null(position_t* p, const undo_t* u) {
    p->side ^= BLACK;
    p->ep = u->ep;
    p->hash = u->hash;
}

void generate_legal(position_t* p, move_list_t* l) {
    move_list_t all;
    generate_moves(p, &all, 0);
    l->count = 0;
    for (int i = 0; i < all.count; i++) {
        undo_t u;
        if (make_move(p, all.moves[i], &u)) {
            unmake_move(p, &u);
            l->moves[l->count++] = all.moves[i];
        }
    }
}

uint64_t perft(position_t* p, int depth) {
    if (depth == 0) return 1;
    move_list_t l;
    generate_moves(p, &l, 0);
    uint64_t n = 0;
    for (int i = 0; i < l.count; i++) {
        undo_t u;
        if (!make_move(p, l.moves[i], &u)) continue;
        n += depth == 1 ? 1 : perft(p, depth - 1);
        unmake_move(p, &u);
    }
    return n;
}

/* ---- Move names ----------------------------------------------------------- */

void move_to_uci(move_t m, char* out, size_t size) {
    int from = MOVE_FROM(m), to = MOVE_TO(m);
    snprintf(out, size, "%c%c%c%c%s", 'a' + SQ_FILE(from), '1' + SQ_RANK(from), 'a' + SQ_FILE(to), '1' + SQ_RANK(to),
             MOVE_PROMO(m) ? (const char[]){ " nbrq"[MOVE_PROMO(m) - 1], 0 } : "");
}

move_t move_from_uci(position_t* p, const char* text) {
    move_list_t l;
    generate_legal(p, &l);
    for (int i = 0; i < l.count; i++) {
        char name[8];
        move_to_uci(l.moves[i], name, sizeof name);
        if (!strcmp(name, text)) return l.moves[i];
    }
    return NO_MOVE;
}

void move_to_san(position_t* p, move_t m, char* out, size_t size) {
    int from = MOVE_FROM(m), to = MOVE_TO(m), flags = MOVE_FLAGS(m);
    int type = PIECE_TYPE(p->sq[from]);
    char buf[16];
    int n = 0;
    if (flags & MF_CASTLE) {
        n = snprintf(buf, sizeof buf, "%s", to > from ? "O-O" : "O-O-O");
    } else {
        if (type != PAWN) {
            buf[n++] = PIECE_CHARS[type];
            /* Another piece of the same kind that can go to the same square? */
            move_list_t l;
            generate_legal(p, &l);
            int same_file = 0, same_rank = 0, others = 0;
            for (int i = 0; i < l.count; i++) {
                int f = MOVE_FROM(l.moves[i]);
                if (f == from || MOVE_TO(l.moves[i]) != to || PIECE_TYPE(p->sq[f]) != type) continue;
                others = 1;
                if (SQ_FILE(f) == SQ_FILE(from)) same_file = 1;
                if (SQ_RANK(f) == SQ_RANK(from)) same_rank = 1;
            }
            if (others) {
                if (!same_file) buf[n++] = (char)('a' + SQ_FILE(from));
                else if (!same_rank) buf[n++] = (char)('1' + SQ_RANK(from));
                else buf[n++] = (char)('a' + SQ_FILE(from)), buf[n++] = (char)('1' + SQ_RANK(from));
            }
        } else if (flags & MF_CAPTURE) {
            buf[n++] = (char)('a' + SQ_FILE(from));
        }
        if (flags & MF_CAPTURE) buf[n++] = 'x';
        buf[n++] = (char)('a' + SQ_FILE(to));
        buf[n++] = (char)('1' + SQ_RANK(to));
        if (MOVE_PROMO(m)) buf[n++] = '=', buf[n++] = PIECE_CHARS[MOVE_PROMO(m)];
        buf[n] = 0;
    }
    undo_t u;
    if (make_move(p, m, &u)) {
        if (in_check(p)) {
            move_list_t replies;
            generate_legal(p, &replies);
            buf[n++] = replies.count ? '+' : '#';
            buf[n] = 0;
        }
        unmake_move(p, &u);
    }
    snprintf(out, size, "%s", buf);
}

/* ---- Games ---------------------------------------------------------------- */

void game_init(game_t* g, const char* fen) {
    chess_init();
    free(g->history);
    free(g->hashes);
    memset(g, 0, sizeof *g);
    if (!fen || position_from_fen(&g->pos, fen) < 0) position_from_fen(&g->pos, START_FEN);
}

void game_free(game_t* g) {
    free(g->history);
    free(g->hashes);
    memset(g, 0, sizeof *g);
}

int game_play(game_t* g, move_t m) {
    move_list_t l;
    generate_legal(&g->pos, &l);
    int ok = 0;
    for (int i = 0; i < l.count && !ok; i++) ok = l.moves[i] == m;
    if (!ok) return 0;
    if (g->count == g->cap) {
        int cap = g->cap ? g->cap * 2 : 64;
        undo_t* h = realloc(g->history, (size_t)cap * sizeof *h);
        if (!h) return 0;
        g->history = h;
        uint64_t* k = realloc(g->hashes, (size_t)cap * sizeof *k);
        if (!k) return 0;
        g->hashes = k;
        g->cap = cap;
    }
    g->hashes[g->count] = g->pos.hash;
    make_move(&g->pos, m, &g->history[g->count]);
    g->count++;
    return 1;
}

int game_undo(game_t* g) {
    if (!g->count) return 0;
    unmake_move(&g->pos, &g->history[--g->count]);
    return 1;
}

int game_repetitions(const game_t* g) {
    int n = 1;
    /* Only positions since the last capture or pawn move can repeat. */
    for (int i = g->count - 2, k = 2; i >= 0 && k <= g->pos.halfmove; i -= 2, k += 2)
        if (g->hashes[i] == g->pos.hash) n++;
    return n;
}

int insufficient_material(const position_t* p) {
    int minors = 0, bishops[2] = { 0, 0 };
    for (int sq = 0; sq < 128; sq++) {
        if (!ON_BOARD(sq) || !p->sq[sq]) continue;
        int t = PIECE_TYPE(p->sq[sq]);
        if (t == KING) continue;
        if (t == PAWN || t == ROOK || t == QUEEN) return 0;
        minors++;
        if (t == BISHOP) bishops[(SQ_FILE(sq) + SQ_RANK(sq)) & 1]++;
    }
    /* Kings alone, one minor piece, or bishops all on one colour. */
    return minors <= 1 || (minors == bishops[0] || minors == bishops[1]);
}

int game_status(game_t* g) {
    move_list_t l;
    generate_legal(&g->pos, &l);
    if (!l.count) return in_check(&g->pos) ? GAME_CHECKMATE : GAME_STALEMATE;
    if (g->pos.halfmove >= 100) return GAME_DRAW_FIFTY;
    if (game_repetitions(g) >= 3) return GAME_DRAW_REPETITION;
    if (insufficient_material(&g->pos)) return GAME_DRAW_MATERIAL;
    return GAME_ONGOING;
}
