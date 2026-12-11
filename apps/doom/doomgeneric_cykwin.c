/* CykOS desktop platform layer for DoomGeneric: Doom in a window
 * (CYKDOOM.BIN). The 320x200 picture is scaled to the window at Doom's
 * 4:3 shape; the window can be resized or maximised. Sound is shared with
 * the full-screen port (cykos_sound.c). */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "doomgeneric.h"
#include "doomkeys.h"
#include "i_video.h"

#include <cykos/syscall.h>
#include <cykwin.h>

CYKWIN_APP("Doom", "Games", ""); /* for the Home menu (cykwin.h) */

void CYKOS_SoundPump(void);

static cykwin_conn_t* conn;
static cykwin_window_t* win;
static gfx_surface_t* frame;     /* the game's picture in ARGB */
static uint32_t lut[256];
static int lut_ready;
static int smooth;

#define KEYQ 64
static struct {
    int pressed;
    unsigned char key;
} keyq[KEYQ];
static int keyq_head, keyq_count;
static unsigned char down_as[512]; /* the Doom key each pressed key code gave */

static inline uint32_t sys0(uint32_t n) {
    register uint32_t eax __asm__("eax") = n;
    __asm__ volatile("int $0x80" : "+a"(eax) : : "memory", "cc");
    return eax;
}

static inline uint32_t sys1(uint32_t n, uint32_t a) {
    register uint32_t eax __asm__("eax") = n;
    register uint32_t ebx __asm__("ebx") = a;
    __asm__ volatile("int $0x80" : "+a"(eax) : "b"(ebx) : "memory", "cc");
    return eax;
}

static unsigned char doom_key(unsigned int code, uint32_t cp) {
    switch (code) {
    case CYK_KEY_UP: return KEY_UPARROW;
    case CYK_KEY_DOWN: return KEY_DOWNARROW;
    case CYK_KEY_LEFT: return KEY_LEFTARROW;
    case CYK_KEY_RIGHT: return KEY_RIGHTARROW;
    case CYK_KEY_LEFTCTRL:
    case CYK_KEY_RIGHTCTRL: return KEY_FIRE;
    case CYK_KEY_LEFTALT:
    case CYK_KEY_RIGHTALT: return KEY_LALT;
    case CYK_KEY_LEFTSHIFT:
    case CYK_KEY_RIGHTSHIFT: return KEY_RSHIFT;
    case CYK_KEY_SPACE: return KEY_USE;
    case CYK_KEY_ESC: return KEY_ESCAPE;
    case CYK_KEY_ENTER:
    case CYK_KEY_KPENTER: return KEY_ENTER;
    case CYK_KEY_BACKSPACE: return KEY_BACKSPACE;
    case CYK_KEY_TAB: return KEY_TAB;
    case CYK_KEY_HOME: return KEY_HOME;
    case CYK_KEY_END: return KEY_END;
    case CYK_KEY_PAGEUP: return KEY_PGUP;
    case CYK_KEY_PAGEDOWN: return KEY_PGDN;
    case CYK_KEY_INSERT: return KEY_INS;
    case CYK_KEY_DELETE: return KEY_DEL;
    case CYK_KEY_F1: return KEY_F1;
    case CYK_KEY_F2: return KEY_F2;
    case CYK_KEY_F3: return KEY_F3;
    case CYK_KEY_F4: return KEY_F4;
    case CYK_KEY_F5: return KEY_F5;
    case CYK_KEY_F6: return KEY_F6;
    case CYK_KEY_F7: return KEY_F7;
    case CYK_KEY_F8: return KEY_F8;
    case CYK_KEY_F9: return KEY_F9;
    case CYK_KEY_F10: return KEY_F10;
    case CYK_KEY_F11: return KEY_F11;
    case CYK_KEY_F12: return KEY_F12;
    case CYK_KEY_MINUS: return KEY_MINUS;
    case CYK_KEY_EQUAL: return KEY_EQUALS;
    }
    /* Letters and digits as Doom expects them: unshifted, lower case. */
    if (cp >= 'A' && cp <= 'Z') cp += 'a' - 'A';
    return cp > 0 && cp < 128 ? (unsigned char)cp : 0;
}

static void push_key(int pressed, unsigned char key) {
    if (!key || keyq_count == KEYQ) return;
    keyq[(keyq_head + keyq_count) % KEYQ].pressed = pressed;
    keyq[(keyq_head + keyq_count) % KEYQ].key = key;
    keyq_count++;
}

static void release_all(void) {
    for (int code = 0; code < 512; code++)
        if (down_as[code]) {
            push_key(0, down_as[code]);
            down_as[code] = 0;
        }
}

/* Takes every waiting window event. */
static void pump(void) {
    cykwin_event_t ev;
    int r;
    while ((r = cykwin_next_event(conn, &ev, 0)) > 0) {
        switch (ev.type) {
        case CYKWIN_EVENT_KEY: {
            /* Repeats are ignored: Doom keeps keys held itself. */
            if (ev.value == 2 || ev.key >= 512) break;
            if (ev.value) {
                unsigned char k = doom_key(ev.key, ev.codepoint);
                if (!k || down_as[ev.key]) break;
                down_as[ev.key] = k;
                push_key(1, k);
            } else if (down_as[ev.key]) {
                push_key(0, down_as[ev.key]);
                down_as[ev.key] = 0;
            }
            break;
        }
        case CYKWIN_EVENT_FOCUS:
            if (!ev.focused) release_all();
            break;
        case CYKWIN_EVENT_CONFIGURE: cykwin_window_resize(win, ev.width, ev.height); break;
        case CYKWIN_EVENT_CLOSE: exit(0);
        }
    }
    if (r < 0) exit(0); /* the desktop has gone */
}

void DG_Init(void) {
    conn = cykwin_connect("cykdoom");
    if (!conn) {
        fprintf(stderr, "cykdoom: cannot connect to the window server: %s\n", strerror(errno));
        exit(1);
    }
    frame = gfx_surface_create(DOOMGENERIC_RESX, DOOMGENERIC_RESY);
    win = cykwin_window_create(conn, "Doom", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, 640, 480, CYKWIN_WINDOW_OPAQUE);
    if (!frame || !win) {
        fprintf(stderr, "cykdoom: cannot make the window\n");
        exit(1);
    }
    frame->flags |= GFX_SURFACE_OPAQUE;
    cykwin_window_set_size_limits(win, 320, 240, 0, 0);
    cykwin_window_set_cursor(win, CYKWIN_CURSOR_HIDDEN);
}

void DG_DrawFrame(void) {
    if (!lut_ready || palette_changed) {
        for (int i = 0; i < 256; i++) lut[i] = 0xFF000000u | ((uint32_t)colors[i].r << 16) | ((uint32_t)colors[i].g << 8) | colors[i].b;
        lut_ready = 1;
        palette_changed = 0;
    }
    const uint8_t* src = (const uint8_t*)DG_ScreenBuffer;
    for (int y = 0; y < DOOMGENERIC_RESY; y++) {
        uint32_t* d = frame->pixels + y * frame->stride;
        for (int x = 0; x < DOOMGENERIC_RESX; x++) d[x] = lut[src[y * DOOMGENERIC_RESX + x]];
    }
    gfx_surface_t* s = cykwin_window_surface(win);
    if (s) {
        /* 320x200 is shown as 4:3, letterboxed. */
        int w = s->width, h = s->height;
        int fw = w, fh = w * 3 / 4;
        if (fh > h) {
            fh = h;
            fw = h * 4 / 3;
        }
        gfx_rect_t r = gfx_rect((w - fw) / 2, (h - fh) / 2, fw, fh);
        if (r.x > 0) {
            gfx_fill_rect(s, gfx_rect(0, 0, r.x, h), GFX_RGB(0, 0, 0));
            gfx_fill_rect(s, gfx_rect(r.x + r.w, 0, w - r.x - r.w, h), GFX_RGB(0, 0, 0));
        }
        if (r.y > 0) {
            gfx_fill_rect(s, gfx_rect(0, 0, w, r.y), GFX_RGB(0, 0, 0));
            gfx_fill_rect(s, gfx_rect(0, r.y + r.h, w, h - r.y - r.h), GFX_RGB(0, 0, 0));
        }
        gfx_blit_scaled(s, r, frame, 0, smooth ? GFX_SCALE_SMOOTH : 0);
        cykwin_window_present(win, 0, 0);
    }
    CYKOS_SoundPump();
    pump();
}

void DG_SleepMs(uint32_t ms) {
    CYKOS_SoundPump();
    if (ms) sys1(SYS_MSLEEP, ms);
}

uint32_t DG_GetTicksMs(void) { return sys0(SYS_GET_TICKS_MS); }

int DG_GetKey(int* pressed, unsigned char* key) {
    if (!keyq_count) pump();
    if (!keyq_count) return 0;
    *pressed = keyq[keyq_head].pressed;
    *key = keyq[keyq_head].key;
    keyq_head = (keyq_head + 1) % KEYQ;
    keyq_count--;
    return 1;
}

void DG_SetWindowTitle(const char* title) {
    if (win && title) cykwin_window_set_title(win, title);
}

int main(int argc, char** argv) {
    char* game_argv[18];
    int has_iwad = 0, game_argc = 0;
    if (argc > 16) argc = 16;
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "-smooth")) {
            smooth = 1;
            continue;
        }
        game_argv[game_argc++] = argv[i];
        if (!strcmp(argv[i], "-iwad")) has_iwad = 1;
    }
    if (!has_iwad && game_argc <= 15) {
        game_argv[game_argc++] = "-iwad";
        game_argv[game_argc++] = "/USR/SHARE/GAMES/DOOM/DOOM1.WAD";
    }
    game_argv[game_argc] = NULL;
    doomgeneric_Create(game_argc, game_argv);
    uint32_t deadline = DG_GetTicksMs(), frame_remainder = 0;
    for (;;) {
        doomgeneric_Tick();
        deadline += 1000u / 35u;
        frame_remainder += 1000u % 35u;
        if (frame_remainder >= 35u) {
            deadline++;
            frame_remainder -= 35u;
        }
        uint32_t now = DG_GetTicksMs();
        int32_t remaining = (int32_t)(deadline - now);
        if (remaining > 0) DG_SleepMs((uint32_t)remaining);
        else {
            deadline = now;
            frame_remainder = 0;
        }
    }
    return 0;
}
