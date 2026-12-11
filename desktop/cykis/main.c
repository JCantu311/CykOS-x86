/* cykis - a falling-blocks game for the CykOS desktop.
 *
 *   cykis [-l LEVEL]
 *
 * The rules are in game.c; this file draws the board in the CykDE theme
 * (each piece has its own colour), reads the keyboard, plays PC-speaker
 * sound effects and keeps the high scores.
 *
 * Installed as /usr/bin/cykiswin.bin (the text-console game is cykis).
 *
 * Keys: Left/Right move (held keys repeat at the keyboard's rate), Up or X
 * turns clockwise, Z or Ctrl counter-clockwise, Down drops faster while
 * held, Space drops at once, C or Shift holds the piece, P or Escape
 * pauses, M turns the sound off and on, F2 starts a new game, Q quits. After
 * a game, Enter starts the next one and Up/Down choose the starting level.
 * The desktop bar's File and Settings menus have New Game, Pause and Sound.
 *
 * High scores: $HOME/.cykis_scores, one "score lines level" line each, best
 * first. The window can be resized; the board keeps its shape. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cykos/syscall.h>
#include <cykwin.h>

#include "game.h"

CYKWIN_APP("Cykis", "Games", ""); /* for the Home menu (cykwin.h) */

/* Layout, in cells: margin, hold panel, gap, board, gap, queue panel, margin. */
#define PANEL_CELLS 5
#define LAYOUT_W (1 + PANEL_CELLS + 1 + GAME_W + 1 + PANEL_CELLS + 1)
#define LAYOUT_H (1 + GAME_H + 1)
#define START_CELL 24
#define MIN_CELL 10
#define FRAME_MS 16
#define SCORES_KEPT 10
#define SCORES_FILE ".cykis_scores"
#define MAX_LEVEL 15

static cykwin_conn_t* conn;
static cykwin_window_t* win;
static const gfx_font_t* font;
static int fh;
static int win_w, win_h;

static game_t game;
static int paused, focused = 1, sound_on = 1;
static int start_level = 1;
static unsigned held_down;     /* Down is held */
static int flash_on;

typedef struct {
    unsigned score, lines, level;
} score_t;
static score_t scores[SCORES_KEPT];
static int score_count, new_score_rank = -1;
static char scores_path[512];

/* ---- System -------------------------------------------------------------- */

static unsigned now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned)r;
}

static void sleep_ms(unsigned ms) {
    int r = SYS_MSLEEP;
    __asm__ volatile("int $0x80" : "+a"(r) : "b"(ms) : "memory");
}

/* Starts a continuous PC-speaker tone (0 stops it) without waiting. */
static void speaker(unsigned hz) {
    int r = SYS_SOUND_SPEAKER;
    __asm__ volatile("int $0x80" : "+a"(r) : "b"(hz) : "memory");
}

/* ---- Sound effects: a few notes played over the next frames -------------- */

typedef struct {
    unsigned short hz, ms;
} note_t;
#define MAX_NOTES 8
static note_t notes[MAX_NOTES];
static int note_count, note_index;
static unsigned note_end;

static void play(const note_t* list, int n) {
    if (!sound_on) return;
    if (n > MAX_NOTES) n = MAX_NOTES;
    memcpy(notes, list, (size_t)n * sizeof *list);
    note_count = n;
    note_index = 0;
    note_end = now_ms() + notes[0].ms;
    speaker(notes[0].hz);
}

static void sound_update(void) {
    if (note_index >= note_count) return;
    unsigned now = now_ms();
    if ((int)(now - note_end) < 0) return;
    if (++note_index >= note_count) {
        speaker(0);
        return;
    }
    note_end = now + notes[note_index].ms;
    speaker(notes[note_index].hz);
}

static void sound_stop(void) {
    note_count = note_index = 0;
    speaker(0);
}

#define PLAY(...)                                                     \
    do {                                                              \
        static const note_t list_[] = { __VA_ARGS__ };                \
        play(list_, (int)(sizeof list_ / sizeof list_[0]));          \
    } while (0)

static void sound_for(int ev) {
    if (ev & GAME_EV_OVER) PLAY({ 392, 150 }, { 330, 150 }, { 262, 150 }, { 196, 300 });
    else if (ev & GAME_EV_LEVEL) PLAY({ 784, 70 }, { 988, 70 }, { 1175, 70 }, { 1568, 140 });
    else if (ev & GAME_EV_TETRIS) PLAY({ 523, 60 }, { 659, 60 }, { 784, 60 }, { 1047, 60 }, { 1319, 120 });
    else if (ev & GAME_EV_CLEAR) PLAY({ 523, 40 }, { 659, 40 }, { 784, 60 });
    else if (ev & GAME_EV_HOLD) PLAY({ 660, 20 }, { 880, 20 });
    else if (ev & GAME_EV_HARD_DROP) PLAY({ 147, 30 });
    else if (ev & GAME_EV_LOCK) PLAY({ 196, 25 });
    else if (ev & GAME_EV_ROTATE) PLAY({ 880, 12 });
}

/* ---- High scores --------------------------------------------------------- */

static void load_scores(void) {
    const char* home = getenv("HOME");
    if (!home || !*home) home = "/";
    size_t n = strlen(home);
    snprintf(scores_path, sizeof scores_path, "%s%s" SCORES_FILE, home, home[n - 1] == '/' ? "" : "/");
    FILE* f = fopen(scores_path, "r");
    score_count = 0;
    if (!f) return;
    while (score_count < SCORES_KEPT) {
        score_t s;
        if (fscanf(f, "%u %u %u", &s.score, &s.lines, &s.level) != 3) break;
        scores[score_count++] = s;
    }
    fclose(f);
}

static void save_scores(void) {
    FILE* f = fopen(scores_path, "w");
    if (!f) return;
    for (int i = 0; i < score_count; i++) fprintf(f, "%u %u %u\n", scores[i].score, scores[i].lines, scores[i].level);
    fclose(f);
}

/* Adds the finished game; returns its rank, or -1 if it did not make the list. */
static int record_score(void) {
    if (game.score == 0) return -1;
    int at = 0;
    while (at < score_count && scores[at].score >= game.score) at++;
    if (at >= SCORES_KEPT) return -1;
    if (score_count < SCORES_KEPT) score_count++;
    memmove(scores + at + 1, scores + at, (size_t)(score_count - 1 - at) * sizeof scores[0]);
    scores[at] = (score_t){ game.score, game.lines, game.level };
    save_scores();
    return at;
}

/* ---- Drawing ------------------------------------------------------------- */

/* One colour a piece. */
static const gfx_color_t PIECE_COLOURS[GAME_PIECES] = {
    GFX_RGB(24, 178, 206),  /* I */
    GFX_CYK_BLUE,           /* J */
    GFX_RGB(236, 132, 32),  /* L */
    GFX_CYK_YELLOW,         /* O */
    GFX_RGB(58, 176, 84),   /* S */
    GFX_RGB(144, 84, 206),  /* T */
    GFX_CYK_RED,            /* Z */
};
#define BOARD_BG GFX_RGB(19, 25, 41)
#define BOARD_GRID GFX_RGB(29, 37, 58)
#define PANEL_BG GFX_RGBA(245, 246, 249, 240)

typedef struct {
    int cell;               /* pixels a cell */
    int ox, oy;             /* the layout's top left */
    gfx_rect_t board;       /* the visible board */
    gfx_rect_t hold, queue; /* the side boxes */
    int stats_y;
} layout_t;

static layout_t layout(void) {
    layout_t l;
    int c = win_w / LAYOUT_W < win_h / LAYOUT_H ? win_w / LAYOUT_W : win_h / LAYOUT_H;
    if (c < 4) c = 4;
    l.cell = c;
    l.ox = (win_w - LAYOUT_W * c) / 2;
    l.oy = (win_h - LAYOUT_H * c) / 2;
    l.board = gfx_rect(l.ox + (1 + PANEL_CELLS + 1) * c, l.oy + c, GAME_W * c, GAME_H * c);
    l.hold = gfx_rect(l.ox + c, l.oy + c + fh + 4, PANEL_CELLS * c, 3 * c);
    l.queue = gfx_rect(l.board.x + l.board.w + c, l.oy + c + fh + 4, PANEL_CELLS * c, GAME_H * c - fh - 4);
    l.stats_y = l.hold.y + l.hold.h + c;
    return l;
}

/* A block: the piece's colour, lit along the top and left, shaded along
 * the bottom and right. */
static void draw_block(gfx_surface_t* s, int x, int y, int size, int piece) {
    gfx_color_t c = PIECE_COLOURS[piece];
    int b = size >= 12 ? 3 : size >= 8 ? 2 : 1;
    int r = size >= 12 ? 3 : 1;
    gfx_rect_t in = gfx_rect(x + 1, y + 1, size - 2, size - 2);
    gfx_fill_rounded_rect(s, in, r, c);
    gfx_surface_t v = *s;
    if (!gfx_rect_intersect(in, s->clip, &v.clip)) return;
    gfx_fill_rect(&v, gfx_rect(in.x, in.y, in.w, b), GFX_RGBA(255, 255, 255, 110));
    gfx_fill_rect(&v, gfx_rect(in.x, in.y + b, b, in.h - b), GFX_RGBA(255, 255, 255, 60));
    gfx_fill_rect(&v, gfx_rect(in.x, in.y + in.h - b, in.w, b), GFX_RGBA(0, 0, 0, 80));
    gfx_fill_rect(&v, gfx_rect(in.x + in.w - b, in.y, b, in.h - b), GFX_RGBA(0, 0, 0, 45));
}

/* A rounded panel with a soft shadow. */
static void draw_panel(gfx_surface_t* s, gfx_rect_t r, gfx_color_t fill) {
    gfx_draw_shadow(s, r, 8, 12);
    gfx_fill_rounded_rect(s, r, 8, fill);
}

/* A piece by itself, centred in `box`, `size` pixels a cell. */
static void draw_piece_in(gfx_surface_t* s, gfx_rect_t box, int piece, int size, int dim) {
    int minc = 4, maxc = -1, minr = 4, maxr = -1;
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            if (game_piece_cell(piece, 0, c, r)) {
                if (c < minc) minc = c;
                if (c > maxc) maxc = c;
                if (r < minr) minr = r;
                if (r > maxr) maxr = r;
            }
    int w = (maxc - minc + 1) * size, h = (maxr - minr + 1) * size;
    int x0 = box.x + (box.w - w) / 2, y0 = box.y + (box.h - h) / 2;
    for (int r = minr; r <= maxr; r++)
        for (int c = minc; c <= maxc; c++)
            if (game_piece_cell(piece, 0, c, r)) draw_block(s, x0 + (c - minc) * size, y0 + (r - minr) * size, size, piece);
    if (dim) gfx_fill_rect(s, gfx_rect(x0, y0, w, h), GFX_RGBA(245, 246, 249, 170));
}

static void draw_label(gfx_surface_t* s, int x, int y, const char* text) {
    gfx_draw_text_ex(s, font, x, y, text, -1, GFX_THEME_INK, GFX_TEXT_BOLD);
}

static void draw_centered(gfx_surface_t* s, gfx_rect_t r, int y, const char* text, int bold) {
    int w = gfx_text_width(font, text) + (bold != 0);
    gfx_draw_text_ex(s, font, r.x + (r.w - w) / 2, y, text, -1, GFX_THEME_INK, bold ? GFX_TEXT_BOLD : 0);
}

/* A message box over the board. */
static void draw_message(gfx_surface_t* s, const layout_t* l, const char* const* lines, int n) {
    int w = 0;
    for (int i = 0; i < n; i++) {
        int tw = gfx_text_width(font, lines[i]) + 1;
        if (tw > w) w = tw;
    }
    w += 24;
    if (w > l->board.w + 2 * l->cell) w = l->board.w + 2 * l->cell;
    int h = n * fh + 20;
    gfx_rect_t box = gfx_rect(l->board.x + (l->board.w - w) / 2, l->board.y + (l->board.h - h) / 3, w, h);
    draw_panel(s, box, GFX_WHITE);
    gfx_draw_cykos_band(s, gfx_rect(box.x + 8, box.y, box.w - 16, 3), 1);
    for (int i = 0; i < n; i++) draw_centered(s, box, box.y + 10 + i * fh, lines[i], i == 0);
}

static void draw_scores(gfx_surface_t* s, const layout_t* l) {
    char text[16][48];
    const char* lines[16];
    int n = 0;
    snprintf(text[n], sizeof text[n], "Game over");
    lines[n] = text[n], n++;
    if (score_count) {
        snprintf(text[n], sizeof text[n], " ");
        lines[n] = text[n], n++;
        snprintf(text[n], sizeof text[n], "High scores");
        lines[n] = text[n], n++;
    }
    for (int i = 0; i < score_count && n < 14; i++) {
        snprintf(text[n], sizeof text[n], "%c%2d. %7u  L%u%c", i == new_score_rank ? '>' : ' ', i + 1, scores[i].score,
                 scores[i].level, i == new_score_rank ? '<' : ' ');
        lines[n] = text[n], n++;
    }
    snprintf(text[n], sizeof text[n], " ");
    lines[n] = text[n], n++;
    snprintf(text[n], sizeof text[n], "Enter: play at level %d", start_level);
    lines[n] = text[n], n++;
    draw_message(s, l, lines, n);
}

static void draw(void) {
    gfx_surface_t* s = cykwin_window_surface(win);
    if (!s) return;
    layout_t l = layout();
    int c = l.cell;
    gfx_fill_gradient(s, gfx_rect(0, 0, win_w, win_h), GFX_RGB(30, 42, 70), GFX_RGB(48, 78, 130),
                      GFX_GRADIENT_VERTICAL);

    /* Board: dark, with a faint grid, the cells and the falling piece. */
    gfx_rect_t frame = gfx_rect(l.board.x - 4, l.board.y - 4, l.board.w + 8, l.board.h + 8);
    draw_panel(s, frame, GFX_RGB(58, 70, 98));
    gfx_fill_rect(s, l.board, BOARD_BG);
    for (int col = 1; col < GAME_W; col++)
        gfx_fill_rect(s, gfx_rect(l.board.x + col * c, l.board.y, 1, l.board.h), BOARD_GRID);
    for (int r = 1; r < GAME_H; r++)
        gfx_fill_rect(s, gfx_rect(l.board.x, l.board.y + r * c, l.board.w, 1), BOARD_GRID);
    for (int r = 0; r < GAME_H; r++)
        for (int col = 0; col < GAME_W; col++) {
            int v = game.cells[r + GAME_HIDDEN][col];
            if (v) draw_block(s, l.board.x + col * c, l.board.y + r * c, c, v - 1);
        }
    for (int i = 0; i < game.clear_count; i++) /* the full rows flash */
        if (flash_on && game.clear_rows[i] >= GAME_HIDDEN)
            gfx_fill_rect(s, gfx_rect(l.board.x, l.board.y + (game.clear_rows[i] - GAME_HIDDEN) * c, l.board.w, c),
                          GFX_RGBA(255, 255, 255, 210));
    if (game.piece >= 0 && !paused) {
        int gy = game_ghost_y(&game);
        for (int r = 0; r < 4; r++)
            for (int col = 0; col < 4; col++) {
                if (!game_piece_cell(game.piece, game.rot, col, r)) continue;
                int bx = l.board.x + (game.x + col) * c;
                if (gy != game.y && gy + r >= GAME_HIDDEN) { /* the ghost: a faint outline */
                    gfx_rect_t g = gfx_rect(bx + 1, l.board.y + (gy + r - GAME_HIDDEN) * c + 1, c - 2, c - 2);
                    gfx_color_t pc = PIECE_COLOURS[game.piece];
                    gfx_fill_rect(s, g, (pc & 0x00FFFFFFu) | 0x30000000u);
                    gfx_draw_rect(s, g, 1, (pc & 0x00FFFFFFu) | 0xA0000000u);
                }
            }
        for (int r = 0; r < 4; r++)
            for (int col = 0; col < 4; col++)
                if (game_piece_cell(game.piece, game.rot, col, r) && game.y + r >= GAME_HIDDEN)
                    draw_block(s, l.board.x + (game.x + col) * c, l.board.y + (game.y + r - GAME_HIDDEN) * c, c, game.piece);
    }

    /* Hold box and statistics on the left. */
    gfx_rect_t hold_title = gfx_rect(l.hold.x, l.oy + c, l.hold.w, fh);
    draw_panel(s, gfx_rect(hold_title.x - 6, hold_title.y - 4, hold_title.w + 12, l.stats_y + 7 * fh + 12 - hold_title.y),
               PANEL_BG);
    draw_label(s, l.hold.x, l.oy + c, "Hold");
    gfx_fill_rounded_rect(s, l.hold, 6, BOARD_BG);
    if (game.hold >= 0) draw_piece_in(s, l.hold, game.hold, c * 3 / 4 > 4 ? c * 3 / 4 : 4, game.hold_used);
    char text[32];
    static const char* const labels[3] = { "Score", "Lines", "Level" };
    unsigned values[3] = { game.score, game.lines, game.level };
    for (int i = 0; i < 3; i++) {
        int y = l.stats_y + i * (2 * fh + fh / 3);
        draw_label(s, l.hold.x, y, labels[i]);
        snprintf(text, sizeof text, "%u", values[i]);
        gfx_draw_text_ex(s, font, l.hold.x + l.hold.w - gfx_text_width(font, text) - 1, y + fh, text, -1,
                         GFX_THEME_ACCENT_DARK, GFX_TEXT_BOLD);
    }

    /* The queue on the right: the next piece large, the rest smaller. */
    draw_panel(s, gfx_rect(l.queue.x - 6, l.oy + c - 4, l.queue.w + 12, l.queue.y + l.queue.h + 10 - (l.oy + c)),
               PANEL_BG);
    draw_label(s, l.queue.x, l.oy + c, "Next");
    int y = l.queue.y;
    for (int i = 0; i < GAME_QUEUE; i++) {
        int size = i == 0 ? c * 3 / 4 : c / 2;
        if (size < 4) size = 4;
        int box_h = i == 0 ? 3 * c : 2 * c;
        if (y + box_h > l.queue.y + l.queue.h) break;
        if (i == 0) gfx_fill_rounded_rect(s, gfx_rect(l.queue.x, y, l.queue.w, box_h), 6, BOARD_BG);
        draw_piece_in(s, gfx_rect(l.queue.x, y, l.queue.w, box_h), game.queue[i], size, 0);
        y += box_h + c / 3;
    }

    if (game.over) draw_scores(s, &l);
    else if (paused) {
        static const char* const lines[] = { "Paused", "", "P to play on" };
        draw_message(s, &l, lines, 3);
    }
    if (!sound_on) gfx_draw_text(s, font, 4, win_h - fh - 2, "Sound off (M)", GFX_RGB(200, 210, 230));
    cykwin_window_present(win, 0, 0);
}

/* ---- Game control -------------------------------------------------------- */

static void new_game(void) {
    game_new(&game, now_ms() * 2654435761u + 1, start_level);
    paused = 0;
    held_down = 0;
    new_score_rank = -1;
    sound_stop();
}

static void set_paused(int p) {
    if (game.over) return;
    paused = p;
    held_down = 0;
    if (paused) sound_stop();
}

/* The bar's menus; Sound shows a check mark while it is on. */
enum { MENU_NEW = 1, MENU_PAUSE, MENU_SOUND };

static void publish_menu(void) {
    const cykwin_menu_item_t items[] = {
        { "File", MENU_NEW, "New Game", "F2", 0 },
        { "File", MENU_PAUSE, "Pause", "P", 0 },
        { "Settings", MENU_SOUND, "Sound", "M", sound_on ? CYKWIN_MENU_CHECKED : 0u },
    };
    cykwin_window_set_menu(win, items, (int)(sizeof items / sizeof items[0]));
}

static void menu_command(unsigned int id) {
    if (id == MENU_NEW) {
        new_game();
    } else if (id == MENU_PAUSE) {
        set_paused(1);
    } else if (id == MENU_SOUND) {
        sound_on = !sound_on;
        if (!sound_on) sound_stop();
        publish_menu();
    }
}

/* Turns a key event into game actions (or does what it asks at once).
 * Returns 0 to quit. */
static int key(const cykwin_event_t* ev, unsigned* actions) {
    if (ev->key == CYK_KEY_DOWN && ev->value == 0) held_down = 0;
    if (ev->value == 0) return 1;
    int repeat = ev->value == 2;
    uint32_t ch = ev->codepoint >= 'A' && ev->codepoint <= 'Z' ? ev->codepoint + 32 : ev->codepoint;
    if (ch == 'q') return 0;
    if (ev->key == CYK_KEY_F2) {
        new_game();
        return 1;
    }
    if (ch == 'm' && !repeat) {
        menu_command(MENU_SOUND);
        return 1;
    }
    if (game.over) {
        if (ev->key == CYK_KEY_ENTER) new_game(); /* not Space: it may still be held from dropping */
        else if (ev->key == CYK_KEY_UP && start_level < MAX_LEVEL) start_level++;
        else if (ev->key == CYK_KEY_DOWN && start_level > 1) start_level--;
        return 1;
    }
    if ((ch == 'p' || ev->key == CYK_KEY_ESC) && !repeat) {
        set_paused(!paused);
        return 1;
    }
    if (paused) return 1;
    switch (ev->key) {
    case CYK_KEY_LEFT: *actions |= GAME_LEFT; break;
    case CYK_KEY_RIGHT: *actions |= GAME_RIGHT; break;
    case CYK_KEY_UP: *actions |= GAME_ROTATE_CW; break;
    case CYK_KEY_DOWN: held_down = 1; break;
    case CYK_KEY_SPACE: if (!repeat) *actions |= GAME_HARD_DROP; break;
    case CYK_KEY_LEFTCTRL:
    case CYK_KEY_RIGHTCTRL: if (!repeat) *actions |= GAME_ROTATE_CCW; break;
    case CYK_KEY_LEFTSHIFT:
    case CYK_KEY_RIGHTSHIFT: if (!repeat) *actions |= GAME_HOLD; break;
    default:
        if (ch == 'x') *actions |= GAME_ROTATE_CW;
        else if (ch == 'z') *actions |= GAME_ROTATE_CCW;
        else if (ch == 'c' && !repeat) *actions |= GAME_HOLD;
        break;
    }
    return 1;
}

int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-l") && i + 1 < argc) start_level = atoi(argv[++i]);
        else {
            fprintf(stderr, "usage: cykis [-l LEVEL]\n");
            return 2;
        }
    }
    if (start_level < 1) start_level = 1;
    if (start_level > MAX_LEVEL) start_level = MAX_LEVEL;

    conn = cykwin_connect("cykis");
    if (!conn) {
        fprintf(stderr, "cykis: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    font = gfx_font_default();
    fh = gfx_font_height(font);
    win_w = LAYOUT_W * START_CELL;
    win_h = LAYOUT_H * START_CELL;
    win = cykwin_window_create(conn, "Cykis", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, win_w, win_h, CYKWIN_WINDOW_OPAQUE);
    if (!win) {
        fprintf(stderr, "cykis: cannot create the window\n");
        return 1;
    }
    cykwin_window_set_size_limits(win, LAYOUT_W * MIN_CELL, LAYOUT_H * MIN_CELL, 0, 0);
    load_scores();
    new_game();
    publish_menu();

    unsigned last = now_ms();
    int running = 1;
    while (running) {
        unsigned actions = 0;
        cykwin_event_t ev;
        int r;
        while ((r = cykwin_next_event(conn, &ev, 0)) > 0) {
            switch (ev.type) {
            case CYKWIN_EVENT_KEY:
                if (!key(&ev, &actions)) running = 0;
                break;
            case CYKWIN_EVENT_CONFIGURE:
                if (cykwin_window_resize(win, ev.width, ev.height) == 0) {
                    win_w = ev.width;
                    win_h = ev.height;
                }
                break;
            case CYKWIN_EVENT_FOCUS:
                focused = ev.focused;
                if (!focused) set_paused(1); /* stop while another window has the keyboard */
                break;
            case CYKWIN_EVENT_MENU: menu_command((unsigned int)ev.value); break;
            case CYKWIN_EVENT_CLOSE: running = 0; break;
            }
        }
        if (r < 0) break;

        unsigned now = now_ms();
        int elapsed = (int)(now - last);
        last = now;
        if (elapsed > 100) elapsed = 100; /* after a stall, do not jump ahead */
        if (held_down) actions |= GAME_SOFT_DROP;
        if (!paused && !game.over) {
            int was_over = game.over;
            int ev_bits = game_tick(&game, elapsed, actions);
            sound_for(ev_bits);
            if (game.over && !was_over) {
                new_score_rank = record_score();
                held_down = 0;
            }
        }
        flash_on = (now / 50) & 1;
        sound_update();
        /* Redraw only when something visible changed. */
        unsigned look[] = { (unsigned)game.piece, (unsigned)game.rot, (unsigned)game.x, (unsigned)game.y,
                            game.score, game.lines, (unsigned)game.hold, (unsigned)game.hold_used,
                            (unsigned)game.clear_count, (unsigned)flash_on, (unsigned)game.over, (unsigned)paused,
                            (unsigned)sound_on, (unsigned)win_w, (unsigned)win_h, (unsigned)start_level,
                            (unsigned)new_score_rank, (unsigned)game.queue[0] };
        static unsigned shown[sizeof look / sizeof look[0]];
        static int drawn;
        if (!drawn || memcmp(look, shown, sizeof look)) {
            draw();
            memcpy(shown, look, sizeof look);
            drawn = 1;
        }

        unsigned spent = now_ms() - now;
        if (spent < FRAME_MS) sleep_ms(FRAME_MS - spent);
    }
    sound_stop();
    cykwin_disconnect(conn);
    return 0;
}
