/* Host test for the cykchess rules and bot (desktop/chess). Built and run
 * by tests/test_chess.py. Perft counts are the published ones for these
 * positions (chessprogramming.org, "Perft Results"). */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../desktop/chess/chess.h"
#include "../desktop/chess/search.h"

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static const struct {
    const char* name;
    const char* fen;
    int depth;
    unsigned long long nodes;
} PERFT[] = {
    { "start", START_FEN, 4, 197281 },
    { "start", START_FEN, 5, 4865609 },
    { "kiwipete", "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 3, 97862 },
    { "kiwipete", "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 4, 4085603 },
    { "position 3", "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 5, 674624 },
    { "position 4", "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 4, 422333 },
    { "position 5", "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 4, 2103487 },
    { "position 6", "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 4, 3894594 },
};

static void test_perft(void) {
    for (size_t i = 0; i < sizeof PERFT / sizeof PERFT[0]; i++) {
        position_t p;
        CHECK(position_from_fen(&p, PERFT[i].fen) == 0);
        uint64_t before = p.hash;
        unsigned long long n = perft(&p, PERFT[i].depth);
        if (n != PERFT[i].nodes)
            printf("FAIL perft %s depth %d: %llu, expected %llu\n", PERFT[i].name, PERFT[i].depth, n, PERFT[i].nodes),
                failures++;
        CHECK(p.hash == before);
        char fen[100];
        position_to_fen(&p, fen, sizeof fen);
        CHECK(!strcmp(fen, PERFT[i].fen));
    }
}

static void play(game_t* g, const char* moves) {
    char word[8];
    const char* c = moves;
    while (*c) {
        int n = 0;
        while (*c && *c != ' ' && n < 7) word[n++] = *c++;
        word[n] = 0;
        while (*c == ' ') c++;
        move_t m = move_from_uci(&g->pos, word);
        if (!m || !game_play(g, m)) {
            printf("FAIL: cannot play %s\n", word);
            failures++;
            return;
        }
    }
}

static void san_of(game_t* g, const char* uci, const char* want) {
    move_t m = move_from_uci(&g->pos, uci);
    char san[16] = "";
    if (m) move_to_san(&g->pos, m, san, sizeof san);
    if (strcmp(san, want)) printf("FAIL san %s: %s, expected %s\n", uci, san, want), failures++;
}

static void test_san_and_status(void) {
    game_t g = { 0 };
    game_init(&g, NULL);
    san_of(&g, "e2e4", "e4");
    san_of(&g, "g1f3", "Nf3");
    /* Fool's mate. */
    play(&g, "f2f3 e7e5 g2g4");
    san_of(&g, "d8h4", "Qh4#");
    play(&g, "d8h4");
    CHECK(game_status(&g) == GAME_CHECKMATE);
    CHECK(game_undo(&g) && game_status(&g) == GAME_ONGOING);

    /* Disambiguation, castling, promotion. */
    game_init(&g, "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1");
    san_of(&g, "e1g1", "O-O");
    san_of(&g, "e1c1", "O-O-O");
    game_init(&g, "r3k2r/8/8/8/8/8/1p6/R3K2R w KQkq - 0 1");
    CHECK(move_from_uci(&g.pos, "e1c1") == NO_MOVE); /* c1 is attacked */
    game_init(&g, "3k4/8/8/8/8/8/K7/R6R w - - 0 1");
    san_of(&g, "a1d1", "Rad1+");
    game_init(&g, "4k3/8/8/8/8/8/1p6/4K3 b - - 0 1");
    san_of(&g, "b2b1q", "b1=Q+");
    game_init(&g, "4k3/8/8/8/8/1N3N2/8/4K3 w - - 0 1");
    san_of(&g, "b3d4", "Nbd4");

    /* Stalemate. */
    game_init(&g, "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1");
    CHECK(game_status(&g) == GAME_STALEMATE);
    /* Threefold repetition: the knights go out and back twice. */
    game_init(&g, NULL);
    play(&g, "g1f3 g8f6 f3g1 f6g8 g1f3 g8f6 f3g1 f6g8");
    CHECK(game_repetitions(&g) == 3);
    CHECK(game_status(&g) == GAME_DRAW_REPETITION);
    /* Fifty moves without a capture or pawn move. */
    game_init(&g, "4k3/8/8/8/8/8/8/R3K3 w - - 99 80");
    play(&g, "a1a2");
    CHECK(game_status(&g) == GAME_DRAW_FIFTY);
    /* Insufficient material. */
    game_init(&g, "4k3/8/8/8/8/8/8/2B1K3 w - - 0 1");
    CHECK(game_status(&g) == GAME_DRAW_MATERIAL);
    game_init(&g, "4k3/8/8/8/8/8/8/R3K3 w - - 0 1");
    CHECK(game_status(&g) == GAME_ONGOING);
    /* En passant. */
    game_init(&g, NULL);
    play(&g, "e2e4 a7a6 e4e5 d7d5");
    san_of(&g, "e5d6", "exd6");
    play(&g, "e5d6");
    CHECK(g.pos.sq[SQ(3, 4)] == EMPTY);
    game_free(&g);
}

static unsigned now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static move_t bot(game_t* g, int ms) {
    volatile int stop = 0;
    search_limits_t lim = { ms, 0, 0, 1, &stop, now_ms };
    search_result_t r = search_best(g, &lim);
    return r.move;
}

static void bot_finds(const char* fen, const char* want) {
    game_t g = { 0 };
    game_init(&g, fen);
    char name[8];
    move_to_uci(bot(&g, 1000), name, sizeof name);
    if (strcmp(name, want)) printf("FAIL bot %s: %s, expected %s\n", fen, name, want), failures++;
    game_free(&g);
}

static void test_bot(void) {
    bot_finds("6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1", "a1a8");            /* back-rank mate */
    bot_finds("r1bqkbnr/pppp1ppp/2n5/4p2Q/2B1P3/8/PPPP1PPP/RNB1K1NR w KQkq - 0 1", "h5f7"); /* scholar's mate */
    bot_finds("4k3/8/8/3q4/8/8/3R4/3K4 w - - 0 1", "d2d5");               /* take the queen */
    /* The bot plays legal moves until the game ends. */
    game_t g = { 0 };
    game_init(&g, NULL);
    int plies = 0;
    while (game_status(&g) == GAME_ONGOING && plies < 120) {
        move_t m = bot(&g, 20);
        CHECK(m && game_play(&g, m));
        plies++;
    }
    CHECK(plies > 0);
    game_free(&g);
}

int main(void) {
    chess_init();
    test_perft();
    test_san_and_status();
    test_bot();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("chess: all tests passed\n");
    return 0;
}
