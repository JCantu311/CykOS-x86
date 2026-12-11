/* cykchess - chess against a simple bot, for the CykOS desktop.
 *
 *   cykchess [-b] [-l easy|medium|hard]
 *
 * You play White (or Black with -b) against the bot. Move by dragging a
 * piece, or by clicking it and then its square; the squares it can go to
 * are marked. A pawn reaching the last rank asks which piece it becomes.
 * The move list is on the right, with New Game, Undo, Flip Board and the
 * bot's strength. The rules are in chess.c, the bot in search.c; the bot
 * thinks on its own thread, so the window keeps working meanwhile.
 *
 * Keys: N new game, U or Backspace undo, F flip the board, Escape drops
 * the selected piece. The desktop bar's File, Edit and Settings menus have
 * the same commands and the bot's strength. */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <cykos/syscall.h>
#include <cykui.h>

#include "chess.h"
#include "pieces_data.h"
#include "search.h"

CYKWIN_APP("Chess", "Games", ""); /* for the Home menu (cykwin.h) */

#define PANEL_W 210
#define MARGIN 10
#define COORD_W 20       /* the file letters and rank numbers beside the board */
#define START_SQUARE 56
#define MIN_SQUARE 24
#define POLL_MS 50

static const struct {
    const char* name;
    int time_ms, max_depth, noise;
} LEVELS[] = {
    { "Easy", 300, 2, 80 },
    { "Medium", 1000, 0, 15 },
    { "Hard", 3000, 0, 0 },
};
#define LEVEL_COUNT ((int)(sizeof LEVELS / sizeof LEVELS[0]))

static cykwin_conn_t* conn;
static ui_window_t* win;
static ui_widget_t *board_w, *status_w, *moves_w, *new_white_w, *new_black_w, *undo_w, *flip_w, *level_w;

static game_t game;
static int human = WHITE;        /* the side the player plays */
static int flipped;              /* Black at the bottom */
static int level = 1;
static int selected = -1;        /* square of the picked-up piece */
static int dragging, drag_x, drag_y;
static int promo_from = -1, promo_to = -1; /* waiting for a promotion choice */
static char** sans;              /* the moves played, in SAN */
static int san_count, san_cap;

/* ---- Time ------------------------------------------------------------------ */

static unsigned now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned)r;
}

/* ---- The bot, on its own thread ------------------------------------------- */

typedef struct {
    game_t snapshot;             /* its own copy of the game */
    search_limits_t limits;
    volatile int stop, done;
    search_result_t result;
    pthread_t thread;
} bot_t;
static bot_t* bot;

static void* bot_main(void* arg) {
    bot_t* b = arg;
    b->result = search_best(&b->snapshot, &b->limits);
    b->done = 1;
    return 0;
}

static void bot_free(bot_t* b) {
    free(b->snapshot.hashes);
    free(b);
}

/* Stops a bot that is still thinking and forgets its move. */
static void bot_cancel(void) {
    if (!bot) return;
    bot->stop = 1;
    pthread_join(bot->thread, 0);
    bot_free(bot);
    bot = 0;
}

static void update_status(void);

static void bot_start(void) {
    bot_t* b = calloc(1, sizeof *b);
    if (!b) return;
    b->snapshot.pos = game.pos;
    b->snapshot.count = game.count;
    b->snapshot.hashes = malloc(((size_t)game.count + 1) * sizeof(uint64_t));
    if (!b->snapshot.hashes) {
        free(b);
        return;
    }
    memcpy(b->snapshot.hashes, game.hashes, (size_t)game.count * sizeof(uint64_t));
    b->limits.time_ms = LEVELS[level].time_ms;
    b->limits.max_depth = LEVELS[level].max_depth;
    b->limits.noise = LEVELS[level].noise;
    b->limits.seed = now_ms() * 2654435761u;
    b->limits.stop = &b->stop;
    b->limits.now_ms = now_ms;
    if (pthread_create(&b->thread, 0, bot_main, b) != 0) {
        bot_free(b);
        return;
    }
    bot = b;
}

/* ---- The game ------------------------------------------------------------- */

static int game_over(void) { return game_status(&game) != GAME_ONGOING; }

static void refresh_moves(void) {
    ui_list_clear(moves_w);
    char line[48];
    /* A game from a position with Black to move would start "1... e5". */
    for (int i = 0; i < san_count; i += 2) {
        snprintf(line, sizeof line, "%3d. %-8s %s", i / 2 + 1, sans[i], i + 1 < san_count ? sans[i + 1] : "");
        ui_list_add(moves_w, line, 0, i);
    }
    if (ui_list_count(moves_w)) ui_list_select(moves_w, ui_list_count(moves_w) - 1);
}

static void play_move(move_t m) {
    char san[16];
    move_to_san(&game.pos, m, san, sizeof san);
    if (!game_play(&game, m)) return;
    if (san_count == san_cap) {
        int cap = san_cap ? san_cap * 2 : 64;
        char** n = realloc(sans, (size_t)cap * sizeof *n);
        if (!n) return;
        sans = n;
        san_cap = cap;
    }
    sans[san_count++] = strdup(san);
    selected = -1;
    refresh_moves();
}

static void maybe_start_bot(void) {
    if (!bot && !game_over() && game.pos.side != human) bot_start();
    update_status();
}

static void undo_one(void) {
    if (game_undo(&game) && san_count) free(sans[--san_count]);
}

static void new_game(int side) {
    bot_cancel();
    game_init(&game, NULL);
    while (san_count) free(sans[--san_count]);
    human = side;
    flipped = side == BLACK;
    selected = promo_from = promo_to = -1;
    dragging = 0;
    refresh_moves();
    maybe_start_bot();
    ui_redraw(board_w);
}

/* Undo takes back the player's last move (and the bot's reply). */
static void undo(void) {
    if (bot) {
        bot_cancel();
        undo_one();
    } else {
        undo_one();
        if (game.count && game.pos.side != human) undo_one();
    }
    selected = promo_from = promo_to = -1;
    refresh_moves();
    maybe_start_bot();
    ui_redraw(board_w);
}

static void poll_bot(void* data) {
    (void)data;
    if (!bot || !bot->done) return;
    pthread_join(bot->thread, 0);
    move_t m = bot->result.move;
    bot_free(bot);
    bot = 0;
    if (m) play_move(m);
    update_status();
    ui_redraw(board_w);
}

static void update_status(void) {
    static const char* const COLOUR[2] = { "White", "Black" };
    int side = game.pos.side >> 3;
    char text[64];
    switch (game_status(&game)) {
    case GAME_CHECKMATE: snprintf(text, sizeof text, "Checkmate: %s wins", COLOUR[!side]); break;
    case GAME_STALEMATE: snprintf(text, sizeof text, "Stalemate: a draw"); break;
    case GAME_DRAW_REPETITION: snprintf(text, sizeof text, "Draw: threefold repetition"); break;
    case GAME_DRAW_FIFTY: snprintf(text, sizeof text, "Draw: fifty-move rule"); break;
    case GAME_DRAW_MATERIAL: snprintf(text, sizeof text, "Draw: not enough material"); break;
    default:
        if (game.pos.side != human) snprintf(text, sizeof text, "Thinking...%s", in_check(&game.pos) ? " (check)" : "");
        else snprintf(text, sizeof text, "Your move%s", in_check(&game.pos) ? ": check!" : "");
    }
    ui_set_text(status_w, text);
    ui_set_enabled(undo_w, game.count > 0);
}

/* ---- Board geometry ------------------------------------------------------- */

typedef struct {
    int size;                    /* pixels a square */
    int x, y;                    /* the top left of the a8 (or h1) corner */
} board_geom_t;

static board_geom_t geometry(void) {
    gfx_rect_t r = ui_rect(board_w);
    board_geom_t g;
    int avail_w = r.w - COORD_W, avail_h = r.h - COORD_W;
    g.size = (avail_w < avail_h ? avail_w : avail_h) / 8;
    if (g.size < 8) g.size = 8;
    g.x = COORD_W + (avail_w - 8 * g.size) / 2;
    g.y = (avail_h - 8 * g.size) / 2;
    return g;
}

static void square_origin(const board_geom_t* g, int sq, int* x, int* y) {
    int file = SQ_FILE(sq), rank = SQ_RANK(sq);
    int col = flipped ? 7 - file : file, row = flipped ? rank : 7 - rank;
    *x = g->x + col * g->size;
    *y = g->y + row * g->size;
}

static int square_at(const board_geom_t* g, int x, int y) {
    if (x < g->x || y < g->y) return -1;
    int col = (x - g->x) / g->size, row = (y - g->y) / g->size;
    if (col > 7 || row > 7) return -1;
    return flipped ? SQ(7 - col, row) : SQ(col, 7 - row);
}

/* ---- Drawing -------------------------------------------------------------- */

/* The board in the CykDE theme: blue-gray squares, pieces in ink and white. */
#define SQUARE_LIGHT GFX_RGB(233, 238, 246)
#define SQUARE_DARK GFX_RGB(124, 151, 196)
#define INK_WHITE_PIECE GFX_RGB(252, 251, 246)
#define INK_PIECE_LINE GFX_THEME_INK
#define INK_BLACK_PIECE GFX_RGB(34, 39, 52)
#define INK_PIECE_DETAIL GFX_RGB(196, 204, 218)

static int bit(const unsigned char* bits, int stride, int x, int y) {
    return (bits[y * stride + (x >> 3)] >> (7 - (x & 7))) & 1;
}

/* A piece with its top left at (x, y), in a box `box` pixels square. */
static void draw_piece(gfx_surface_t* s, int piece, int x, int y, int box) {
    int k = 0;
    for (int i = 0; i < PIECE_SIZE_COUNT; i++)
        if (PIECE_SIZES[i] <= box - 2) k = i;
    int n = PIECE_SIZES[k], stride = (n + 7) / 8;
    const unsigned char* body = PIECE_BODY[k] + (PIECE_TYPE(piece) - 1) * n * stride;
    const unsigned char* detail = PIECE_DETAIL[k] + (PIECE_TYPE(piece) - 1) * n * stride;
    int white = PIECE_COLOR(piece) == WHITE;
    x += (box - n) / 2;
    y += (box - n) / 2;
    for (int py = 0; py < n; py++) {
        int sy = y + py;
        if (sy < 0 || sy >= s->height) continue;
        uint32_t* row = s->pixels + sy * s->stride;
        for (int px = 0; px < n; px++) {
            int sx = x + px;
            if (sx < 0 || sx >= s->width || !bit(body, stride, px, py)) continue;
            int ink;
            if (white) {
                int edge = px == 0 || py == 0 || px == n - 1 || py == n - 1 || !bit(body, stride, px - 1, py) ||
                           !bit(body, stride, px + 1, py) || !bit(body, stride, px, py - 1) ||
                           !bit(body, stride, px, py + 1);
                ink = edge || bit(detail, stride, px, py);
            } else {
                ink = !bit(detail, stride, px, py);
            }
            row[sx] = white ? (ink ? INK_PIECE_LINE : INK_WHITE_PIECE) : (ink ? INK_BLACK_PIECE : INK_PIECE_DETAIL);
        }
    }
}

static int is_target(int sq) {
    if (selected < 0) return 0;
    move_list_t l;
    generate_legal(&game.pos, &l);
    for (int i = 0; i < l.count; i++)
        if (MOVE_FROM(l.moves[i]) == selected && MOVE_TO(l.moves[i]) == sq) return 1;
    return 0;
}

static void frame(gfx_surface_t* s, int x, int y, int size, int width, gfx_color_t c) {
    gfx_draw_rect(s, gfx_rect(x, y, size, size), width, c);
}

static const int PROMO_PIECES[4] = { QUEEN, ROOK, BISHOP, KNIGHT };

static void draw_board(ui_widget_t* w, gfx_surface_t* s, void* data) {
    (void)w, (void)data;
    const gfx_font_t* font = ui_font();
    board_geom_t g = geometry();
    int sz = g.size;
    gfx_fill_rect(s, gfx_rect(0, 0, s->width, s->height), UI_BACKGROUND);
    gfx_rect_t edge = gfx_rect(g.x - 4, g.y - 4, 8 * sz + 8, 8 * sz + 8);
    gfx_draw_shadow(s, edge, 6, 12);
    gfx_fill_rounded_rect(s, edge, 6, GFX_THEME_NAVY);
    move_t last = game.count ? game.history[game.count - 1].move : NO_MOVE;
    int check_sq = in_check(&game.pos) ? game.pos.king[game.pos.side >> 3] : -1;

    for (int rank = 0; rank < 8; rank++)
        for (int file = 0; file < 8; file++) {
            int sq = SQ(file, rank), x, y;
            square_origin(&g, sq, &x, &y);
            gfx_rect_t r = gfx_rect(x, y, sz, sz);
            gfx_fill_rect(s, r, (file + rank) % 2 == 0 ? SQUARE_DARK : SQUARE_LIGHT); /* a1 is dark */
            if (last && (sq == MOVE_FROM(last) || sq == MOVE_TO(last))) /* the last move: tinted yellow */
                gfx_fill_rect(s, r, GFX_RGBA(249, 220, 60, 120));
            if (sq == check_sq) gfx_fill_rect(s, r, GFX_RGBA(224, 27, 36, 150));
            int piece = game.pos.sq[sq];
            if (piece && !(dragging && sq == selected)) draw_piece(s, piece, x, y, sz);
            if (sq == selected) frame(s, x, y, sz, 3, GFX_THEME_ACCENT);
            if (is_target(sq)) {
                if (piece) { /* a capture: a ring */
                    gfx_surface_t v = *s;
                    if (gfx_rect_intersect(r, s->clip, &v.clip))
                        gfx_draw_rounded_rect(&v, gfx_rect(x + 1, y + 1, sz - 2, sz - 2), sz / 2 - 1, 3,
                                              GFX_RGBA(27, 38, 64, 120));
                } else { /* a dot */
                    int d = sz / 3 | 1;
                    gfx_fill_rounded_rect(s, gfx_rect(x + (sz - d) / 2, y + (sz - d) / 2, d, d), d / 2,
                                          GFX_RGBA(27, 38, 64, 110));
                }
            }
        }

    /* Coordinates. */
    int fh = gfx_font_height(font);
    for (int i = 0; i < 8; i++) {
        char c[2] = { (char)('a' + (flipped ? 7 - i : i)), 0 };
        gfx_draw_text(s, font, g.x + i * sz + (sz - gfx_text_width(font, c)) / 2, g.y + 8 * sz + 6, c, UI_TEXT_DIM);
        c[0] = (char)('8' - (flipped ? 7 - i : i));
        gfx_draw_text(s, font, g.x - COORD_W, g.y + i * sz + (sz - fh) / 2, c, UI_TEXT_DIM);
    }

    if (dragging && selected >= 0) draw_piece(s, game.pos.sq[selected], drag_x - sz / 2, drag_y - sz / 2, sz);

    /* The promotion choice: four squares in a column from the target. */
    if (promo_to >= 0) {
        int x, y;
        square_origin(&g, promo_to, &x, &y);
        int down = y < g.y + 4 * sz ? 1 : -1;
        for (int i = 0; i < 4; i++) {
            int yy = y + down * i * sz;
            gfx_draw_shadow(s, gfx_rect(x, yy, sz, sz), 6, 10);
            gfx_fill_rounded_rect(s, gfx_rect(x, yy, sz, sz), 6, GFX_THEME_ACCENT_DARK);
            gfx_fill_rounded_rect(s, gfx_rect(x + 1, yy + 1, sz - 2, sz - 2), 5, GFX_WHITE);
            draw_piece(s, PROMO_PIECES[i] | human, x, yy, sz);
        }
    }
}

/* ---- Input ---------------------------------------------------------------- */

/* Plays from `selected` to `to` if legal; a promotion asks first. */
static int try_move_to(int to) {
    move_list_t l;
    generate_legal(&game.pos, &l);
    int promotions = 0;
    move_t found = NO_MOVE;
    for (int i = 0; i < l.count; i++)
        if (MOVE_FROM(l.moves[i]) == selected && MOVE_TO(l.moves[i]) == to) {
            found = l.moves[i];
            promotions += MOVE_PROMO(l.moves[i]) != 0;
        }
    if (!found) return 0;
    if (promotions) {
        promo_from = selected;
        promo_to = to;
        return 1;
    }
    play_move(found);
    maybe_start_bot();
    return 1;
}

static void choose_promotion(int index) {
    move_list_t l;
    generate_legal(&game.pos, &l);
    for (int i = 0; i < l.count; i++)
        if (MOVE_FROM(l.moves[i]) == promo_from && MOVE_TO(l.moves[i]) == promo_to &&
            MOVE_PROMO(l.moves[i]) == PROMO_PIECES[index]) {
            promo_from = promo_to = -1;
            play_move(l.moves[i]);
            maybe_start_bot();
            return;
        }
    promo_from = promo_to = -1;
}

static int board_event(ui_widget_t* w, const cykwin_event_t* ev, void* data) {
    (void)w, (void)data;
    board_geom_t g = geometry();
    if (ev->type == CYKWIN_EVENT_BUTTON && ev->button == CYK_BTN_LEFT && ev->value == 1) {
        if (promo_to >= 0) {
            int x, y;
            square_origin(&g, promo_to, &x, &y);
            int down = y < g.y + 4 * g.size ? 1 : -1, index = -1;
            for (int i = 0; i < 4; i++) {
                int yy = y + down * i * g.size;
                if (ev->x >= x && ev->x < x + g.size && ev->y >= yy && ev->y < yy + g.size) index = i;
            }
            if (index >= 0) choose_promotion(index);
            else promo_from = promo_to = -1, selected = -1;
            return 1;
        }
        if (game_over() || game.pos.side != human || bot) return 0;
        int sq = square_at(&g, ev->x, ev->y);
        if (sq < 0) {
            selected = -1;
            return 1;
        }
        if (selected >= 0 && sq != selected && try_move_to(sq)) return 1;
        int piece = game.pos.sq[sq];
        if (piece && PIECE_COLOR(piece) == human) {
            selected = sq;
            dragging = 1;
            drag_x = ev->x;
            drag_y = ev->y;
        } else {
            selected = -1;
        }
        return 1;
    }
    if (ev->type == CYKWIN_EVENT_POINTER_MOTION && dragging) {
        drag_x = ev->x;
        drag_y = ev->y;
        return 1;
    }
    if (ev->type == CYKWIN_EVENT_BUTTON && ev->button == CYK_BTN_LEFT && ev->value == 0 && dragging) {
        dragging = 0;
        int sq = square_at(&g, ev->x, ev->y);
        /* Dropped on another square: move there. Released where it was
         * picked up: it stays selected for a click on the target. */
        if (sq >= 0 && sq != selected && !try_move_to(sq)) selected = -1;
        return 1;
    }
    return 0;
}

static int on_key(ui_window_t* w, const cykwin_event_t* ev, void* data) {
    (void)w, (void)data;
    if (ev->value == 0) return 0;
    uint32_t c = ev->codepoint;
    if (c == 'n' || c == 'N') new_game(human);
    else if (c == 'u' || c == 'U' || ev->key == CYK_KEY_BACKSPACE) undo();
    else if (c == 'f' || c == 'F') flipped = !flipped;
    else if (ev->key == CYK_KEY_ESC) selected = promo_from = promo_to = -1, dragging = 0;
    else return 0;
    ui_redraw(board_w);
    return 1;
}

/* ---- Window --------------------------------------------------------------- */

static void on_new_white(ui_widget_t* b, void* d) { (void)b, (void)d; new_game(WHITE); }
static void on_new_black(ui_widget_t* b, void* d) { (void)b, (void)d; new_game(BLACK); }
static void on_undo(ui_widget_t* b, void* d) { (void)b, (void)d; undo(); }
static void on_flip(ui_widget_t* b, void* d) {
    (void)b, (void)d;
    flipped = !flipped;
    ui_redraw(board_w);
}

/* The bar's menus; the bot's strength in use has a check mark. */
enum { MENU_NEW_WHITE = 1, MENU_NEW_BLACK, MENU_UNDO, MENU_FLIP, MENU_LEVEL /* + the level */ };

static void on_menu(ui_window_t* w, unsigned int id, void* data);

static void publish_menu(void) {
    cykwin_menu_item_t items[5 + LEVEL_COUNT];
    int n = 0;
    items[n++] = (cykwin_menu_item_t){ "File", MENU_NEW_WHITE, "New Game as White", "N", 0 };
    items[n++] = (cykwin_menu_item_t){ "File", MENU_NEW_BLACK, "New Game as Black", 0, 0 };
    items[n++] = (cykwin_menu_item_t){ "Edit", MENU_UNDO, "Undo Move", "U", 0 };
    items[n++] = (cykwin_menu_item_t){ "Settings", MENU_FLIP, "Flip Board", "F", 0 };
    items[n++] = (cykwin_menu_item_t){ "Settings", 0, "", 0, CYKWIN_MENU_SEPARATOR };
    for (int k = 0; k < LEVEL_COUNT; k++)
        items[n++] = (cykwin_menu_item_t){ "Settings", (unsigned int)(MENU_LEVEL + k), LEVELS[k].name, 0,
                                           k == level ? CYKWIN_MENU_CHECKED : 0u };
    ui_window_set_menu(win, items, n, on_menu, 0);
}

static void show_level(void) {
    char text[32];
    snprintf(text, sizeof text, "Bot: %s", LEVELS[level].name);
    ui_set_text(level_w, text);
    publish_menu();
}

static void on_level(ui_widget_t* b, void* d) {
    (void)b, (void)d;
    level = (level + 1) % LEVEL_COUNT;
    show_level();
}

static void on_menu(ui_window_t* w, unsigned int id, void* data) {
    (void)w, (void)data;
    if (id == MENU_NEW_WHITE) new_game(WHITE);
    else if (id == MENU_NEW_BLACK) new_game(BLACK);
    else if (id == MENU_UNDO) undo();
    else if (id == MENU_FLIP) on_flip(0, 0);
    else if (id >= MENU_LEVEL && id < MENU_LEVEL + (unsigned int)LEVEL_COUNT) {
        level = (int)(id - MENU_LEVEL);
        show_level();
    }
    ui_redraw(board_w);
}

static void layout(ui_window_t* w, int width, int height, void* data) {
    (void)w, (void)data;
    int fh = gfx_font_height(ui_font());
    int px = width - PANEL_W - MARGIN, bh = fh + 12;
    ui_set_rect(board_w, gfx_rect(MARGIN, MARGIN, px - 2 * MARGIN, height - 2 * MARGIN));
    ui_set_rect(status_w, gfx_rect(px, MARGIN, PANEL_W, fh + 4));
    int buttons_y = height - MARGIN - 3 * bh - 2 * 6;
    ui_set_rect(moves_w, gfx_rect(px, MARGIN + fh + 10, PANEL_W, buttons_y - (MARGIN + fh + 10) - 10));
    int half = (PANEL_W - 6) / 2;
    ui_set_rect(new_white_w, gfx_rect(px, buttons_y, half, bh));
    ui_set_rect(new_black_w, gfx_rect(px + half + 6, buttons_y, half, bh));
    ui_set_rect(undo_w, gfx_rect(px, buttons_y + bh + 6, half, bh));
    ui_set_rect(flip_w, gfx_rect(px + half + 6, buttons_y + bh + 6, half, bh));
    ui_set_rect(level_w, gfx_rect(px, buttons_y + 2 * (bh + 6), PANEL_W, bh));
}

static void on_close(ui_window_t* w, void* data) {
    (void)w, (void)data;
    ui_quit();
}

int main(int argc, char** argv) {
    int side = WHITE;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-b")) side = BLACK;
        else if (!strcmp(argv[i], "-l") && i + 1 < argc) {
            const char* name = argv[++i];
            for (int k = 0; k < LEVEL_COUNT; k++)
                if (!strcasecmp(name, LEVELS[k].name)) level = k;
        } else {
            fprintf(stderr, "usage: cykchess [-b] [-l easy|medium|hard]\n");
            return 2;
        }
    }
    chess_init();
    conn = cykwin_connect("cykchess");
    if (!conn) {
        fprintf(stderr, "cykchess: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    int w = MARGIN + COORD_W + 8 * START_SQUARE + 2 * MARGIN + PANEL_W + MARGIN;
    int h = MARGIN + 8 * START_SQUARE + COORD_W + 2 * MARGIN;
    win = ui_window_create(conn, "Chess", w, h, 0);
    if (!win) {
        fprintf(stderr, "cykchess: cannot create the window\n");
        return 1;
    }
    cykwin_window_set_size_limits(ui_window_cykwin(win), COORD_W + 8 * MIN_SQUARE + PANEL_W + 5 * MARGIN,
                                  8 * MIN_SQUARE + COORD_W + 3 * MARGIN + 0, 0, 0);
    board_w = ui_canvas(win, draw_board, board_event, 0);
    status_w = ui_label(win, "");
    moves_w = ui_list(win, 0, 0, 0);
    new_white_w = ui_button(win, "New: White", on_new_white, 0);
    new_black_w = ui_button(win, "New: Black", on_new_black, 0);
    undo_w = ui_button(win, "Undo", on_undo, 0);
    flip_w = ui_button(win, "Flip Board", on_flip, 0);
    level_w = ui_button(win, "", on_level, 0);
    show_level();
    ui_window_set_layout(win, layout, 0);
    ui_window_set_keys(win, on_key, 0);
    ui_window_set_close(win, on_close, 0);
    ui_set_timer(POLL_MS, poll_bot, 0);
    new_game(side);
    int r = ui_run(conn);
    bot_cancel();
    game_free(&game);
    cykwin_disconnect(conn);
    return r < 0;
}
