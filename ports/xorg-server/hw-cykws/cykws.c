/* Xcykws: an X server whose screen is a window on the CykOS window server
 * (cykws), in the manner of Xephyr and Xnest.
 *
 * The screen is an ordinary fb framebuffer in memory (depth 24, 32 bits a
 * pixel, the same x8r8g8b8 layout as libcykgfx surfaces). The damage
 * extension tracks what X drew; before the server sleeps, the changed
 * rectangles are copied into the cykws window and presented. Keys, the
 * pointer and the wheel come from the window's cykwin events: cykws key
 * codes are Linux evdev codes, so the X keycode is the code plus 8 and the
 * keymap is XKB's "evdev" rules (compiled at start-up by xkbcomp). The X
 * server draws its own cursor, and the cykws one is hidden over the window.
 *
 *   Xcykws [:DISPLAY] [-screen WIDTHxHEIGHT] [-title TEXT] [X server options]
 *
 * Without -screen the window takes the cykws screen less room for its frame
 * and a taskbar. Closing the window ends the server. */
#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/X.h>
#include <X11/Xproto.h>
#include <X11/Xos.h>
#include "scrnintstr.h"
#include "servermd.h"
#include "inputstr.h"
#include "mi.h"
#include "mipointer.h"
#include "micmap.h"
#include "fb.h"
#include "damage.h"
#include "dixstruct.h"
#include "xkbsrv.h"
#include "xserver-properties.h"
#include "exevents.h"
#include "extinit.h"
#include "inpututils.h"
#include "randrstr.h"

#include <cykwin.h>

/* Room left on the cykws screen when choosing a default size: the frame
 * (4 pixels a side, 22 above) and a taskbar. */
#define FRAME_W 8
#define FRAME_H 26
#define TASKBAR_H 28
#define NUM_BUTTONS 7

static cykwin_conn_t* conn;
static cykwin_window_t* window;
static int screen_w, screen_h;
static const char* title = "X";
static char* framebuffer;
static int stride;
static DamagePtr damage;
static CreateScreenResourcesProcPtr saved_create_resources;
static CloseScreenProcPtr saved_close_screen, saved_close_damage;
static DeviceIntPtr keyboard, pointer;
static unsigned char keys_down[256 / 8];
static Bool pixmap_depths[33];

/* ---- Arguments ------------------------------------------------------------ */

void ddxUseMsg(void) {
    ErrorF("-screen WIDTHxHEIGHT   size of the X screen (the window's content)\n");
    ErrorF("-title TEXT            title of the cykws window\n");
}

int ddxProcessArgument(int argc, char* argv[], int i) {
    if (!strcmp(argv[i], "-screen")) {
        int w, h;
        if (i + 1 >= argc || sscanf(argv[i + 1], "%dx%d", &w, &h) != 2 || w < 16 || h < 16) {
            ErrorF("Xcykws: -screen needs WIDTHxHEIGHT\n");
            UseMsg();
            exit(1);
        }
        screen_w = w;
        screen_h = h;
        return 2;
    }
    if (!strcmp(argv[i], "-title")) {
        if (i + 1 >= argc) {
            UseMsg();
            exit(1);
        }
        title = argv[i + 1];
        return 2;
    }
    return 0;
}

void ddxGiveUp(enum ExitCode error) {
    (void)error;
    if (conn) cykwin_disconnect(conn);
    conn = NULL;
}

void OsVendorInit(void) {}

void OsVendorFatalError(const char* f, va_list args) {
    (void)f;
    (void)args;
}

#if defined(DDXBEFORERESET)
void ddxBeforeReset(void) {}
#endif

#if INPUTTHREAD
void ddxInputThreadInit(void) {}
#endif

/* ---- Output ---------------------------------------------------------------- */

/* Copies what X drew since the last time into the window. */
static void show_damage(void) {
    if (!damage) return;
    RegionPtr region = DamageRegion(damage);
    if (!RegionNotEmpty(region)) return;
    gfx_surface_t* s = cykwin_window_surface(window);
    if (!s) return;
    int n = RegionNumRects(region);
    BoxPtr box = RegionRects(region);
    gfx_rect_t* rects = malloc((size_t)n * sizeof(gfx_rect_t));
    int count = 0;
    for (int i = 0; i < n; i++) {
        int x1 = max(box[i].x1, 0), y1 = max(box[i].y1, 0);
        int x2 = min(box[i].x2, s->width), y2 = min(box[i].y2, s->height);
        if (x2 <= x1 || y2 <= y1) continue;
        for (int y = y1; y < y2; y++) {
            const uint32_t* src = (const uint32_t*)(framebuffer + (size_t)y * stride) + x1;
            uint32_t* dst = s->pixels + (size_t)y * s->stride + x1;
            for (int x = 0; x < x2 - x1; x++) dst[x] = src[x] | 0xFF000000u;
        }
        if (rects) rects[count++] = gfx_rect(x1, y1, x2 - x1, y2 - y1);
    }
    cykwin_window_present(window, rects, rects ? count : 0);
    free(rects);
    DamageEmpty(damage);
}

static void block_handler(void* data, void* timeout) {
    (void)data;
    (void)timeout;
    show_damage();
}

static void wakeup_handler(void* data, int result) {
    (void)data;
    (void)result;
}

static Bool close_damage(ScreenPtr screen);

static Bool create_screen_resources(ScreenPtr screen) {
    screen->CreateScreenResources = saved_create_resources;
    if (!(*screen->CreateScreenResources)(screen)) return FALSE;
    damage = DamageCreate(NULL, NULL, DamageReportNone, TRUE, screen, screen);
    if (!damage) return FALSE;
    DamageRegister(&(*screen->GetScreenPixmap)(screen)->drawable, damage);
    /* Wrapped here, outside the damage layer's own CloseScreen, so the
     * damage object goes while that layer still exists. */
    saved_close_damage = screen->CloseScreen;
    screen->CloseScreen = close_damage;
    return TRUE;
}

static Bool close_damage(ScreenPtr screen) {
    DamageDestroy(damage);
    damage = NULL;
    screen->CloseScreen = saved_close_damage;
    return (*screen->CloseScreen)(screen);
}

static Bool close_screen(ScreenPtr screen) {
    screen->CloseScreen = saved_close_screen;
    /* fb replaces miCloseScreen, which would free the screen pixmap. */
    if (screen->devPrivate) (*screen->DestroyPixmap)(screen->devPrivate);
    screen->devPrivate = NULL;
    Bool ok = (*screen->CloseScreen)(screen);
    /* The next server generation makes its own. */
    free(framebuffer);
    framebuffer = NULL;
    return ok;
}

static Bool cursor_off_screen(ScreenPtr* screen, int* x, int* y) {
    (void)screen;
    (void)x;
    (void)y;
    return FALSE;
}

static void cross_screen(ScreenPtr screen, Bool entering) {
    (void)screen;
    (void)entering;
}

static miPointerScreenFuncRec pointer_funcs = { cursor_off_screen, cross_screen, miPointerWarpCursor };

/* RandR reports the one fixed size. */
static Bool randr_get_info(ScreenPtr screen, Rotation* rotations) {
    (void)screen;
    *rotations = RR_Rotate_0;
    return TRUE;
}

static Bool screen_init(ScreenPtr screen, int argc, char** argv) {
    (void)argc;
    (void)argv;
    int dpi = monitorResolution ? monitorResolution : 96;
    stride = PixmapBytePad(screen_w, 24);
    framebuffer = calloc((size_t)stride, (size_t)screen_h);
    if (!framebuffer) return FALSE;

    miSetVisualTypesAndMasks(24, (1 << TrueColor) | (1 << DirectColor), 8, TrueColor, 0xff0000, 0x00ff00, 0x0000ff);
    miSetPixmapDepths();
    if (!fbScreenInit(screen, framebuffer, screen_w, screen_h, dpi, dpi, stride / 4, 32)) return FALSE;
    if (!noRenderExtension) fbPictureInit(screen, 0, 0);
    if (!RRScreenInit(screen)) return FALSE;
    rrScrPrivPtr rp = rrGetScrPriv(screen);
    rp->rrGetInfo = randr_get_info;

    miDCInitialize(screen, &pointer_funcs);
    screen->blackPixel = 0;
    screen->whitePixel = 0xffffff;
    if (!fbCreateDefColormap(screen)) return FALSE;

    saved_create_resources = screen->CreateScreenResources;
    screen->CreateScreenResources = create_screen_resources;
    saved_close_screen = screen->CloseScreen;
    screen->CloseScreen = close_screen;
    RegisterBlockAndWakeupHandlers(block_handler, wakeup_handler, NULL);
    return TRUE;
}

static int bits_per_pixel(int depth) { return depth == 1 ? 1 : depth <= 8 ? 8 : depth <= 16 ? 16 : 32; }

void InitOutput(ScreenInfo* info, int argc, char** argv) {
    if (!conn) {
        conn = cykwin_connect("Xcykws");
        if (!conn) FatalError("Xcykws: cannot connect to the window server (cykws): %s\n", strerror(errno));
        if (!screen_w) {
            screen_w = cykwin_screen_width(conn) - FRAME_W;
            screen_h = cykwin_screen_height(conn) - FRAME_H - TASKBAR_H;
        }
        window = cykwin_window_create(conn, title, CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, screen_w, screen_h,
                                      CYKWIN_WINDOW_OPAQUE | CYKWIN_WINDOW_FIXED_SIZE);
        if (!window) FatalError("Xcykws: cannot open a window: %s\n", strerror(errno));
        cykwin_window_set_cursor(window, CYKWIN_CURSOR_HIDDEN);
    }

    /* Pixmap formats: the screen's depth, and what RENDER wants. */
    static const int depths[] = { 1, 4, 8, 15, 16, 24, 32 };
    for (size_t i = 0; i < sizeof(depths) / sizeof(depths[0]); i++) pixmap_depths[depths[i]] = TRUE;
    int formats = 0;
    for (int d = 1; d <= 32; d++) {
        if (!pixmap_depths[d]) continue;
        if (formats >= MAXFORMATS) FatalError("MAXFORMATS is too small for this server\n");
        info->formats[formats].depth = d;
        info->formats[formats].bitsPerPixel = bits_per_pixel(d);
        info->formats[formats].scanlinePad = BITMAP_SCANLINE_PAD;
        formats++;
    }
    info->numPixmapFormats = formats;
    info->imageByteOrder = IMAGE_BYTE_ORDER;
    info->bitmapScanlineUnit = BITMAP_SCANLINE_UNIT;
    info->bitmapScanlinePad = BITMAP_SCANLINE_PAD;
    info->bitmapBitOrder = BITMAP_BIT_ORDER;

    if (AddScreen(screen_init, argc, argv) < 0) FatalError("Xcykws: cannot add the screen\n");
}

/* ---- Input ------------------------------------------------------------------- */

void ProcessInputEvents(void) { mieqProcessInputEvents(); }

void DDXRingBell(int volume, int pitch, int duration) {
    (void)volume;
    (void)pitch;
    (void)duration;
}

static int keyboard_proc(DeviceIntPtr dev, int what) {
    switch (what) {
    case DEVICE_INIT: InitKeyboardDeviceStruct(dev, NULL, NULL, NULL); break;
    case DEVICE_ON: dev->public.on = TRUE; break;
    case DEVICE_OFF: dev->public.on = FALSE; break;
    case DEVICE_CLOSE: break;
    }
    return Success;
}

static int pointer_proc(DeviceIntPtr dev, int what) {
    BYTE map[NUM_BUTTONS + 1];
    Atom buttons[NUM_BUTTONS] = { 0 };
    Atom axes[2] = { 0 };
    switch (what) {
    case DEVICE_INIT:
        for (int i = 0; i <= NUM_BUTTONS; i++) map[i] = (BYTE)i;
        buttons[0] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_LEFT);
        buttons[1] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_MIDDLE);
        buttons[2] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_RIGHT);
        buttons[3] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_WHEEL_UP);
        buttons[4] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_WHEEL_DOWN);
        buttons[5] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_HWHEEL_LEFT);
        buttons[6] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_HWHEEL_RIGHT);
        axes[0] = XIGetKnownProperty(AXIS_LABEL_PROP_ABS_X);
        axes[1] = XIGetKnownProperty(AXIS_LABEL_PROP_ABS_Y);
        InitPointerDeviceStruct(&dev->public, map, NUM_BUTTONS, buttons, (PtrCtrlProcPtr)NoopDDA,
                                GetMotionHistorySize(), 2, axes);
        /* Absolute axes over the screen. */
        InitValuatorAxisStruct(dev, 0, axes[0], 0, screen_w - 1, 1, 0, 1, Absolute);
        InitValuatorAxisStruct(dev, 1, axes[1], 0, screen_h - 1, 1, 0, 1, Absolute);
        break;
    case DEVICE_ON: dev->public.on = TRUE; break;
    case DEVICE_OFF: dev->public.on = FALSE; break;
    case DEVICE_CLOSE: break;
    }
    return Success;
}

static void queue_key(int type, unsigned int code) {
    if (code + 8 > 255) return;
    unsigned int k = code + 8;
    if (type == KeyPress) keys_down[k / 8] |= (unsigned char)(1u << (k % 8));
    else keys_down[k / 8] &= (unsigned char)~(1u << (k % 8));
    QueueKeyboardEvents(keyboard, type, (int)k);
}

static void queue_motion(int x, int y) {
    ValuatorMask mask;
    int v[2] = { x, y };
    valuator_mask_set_range(&mask, 0, 2, v);
    QueuePointerEvents(pointer, MotionNotify, 0, POINTER_ABSOLUTE | POINTER_SCREEN, &mask);
}

static void queue_button(int type, int button) {
    ValuatorMask mask;
    valuator_mask_set_range(&mask, 0, 0, NULL);
    QueuePointerEvents(pointer, type, button, POINTER_RELATIVE, &mask);
}

static void handle_event(const cykwin_event_t* ev) {
    switch (ev->type) {
    case CYKWIN_EVENT_KEY:
        /* XKB repeats held keys itself; cykws's repeats (value 2) are not needed. */
        if (ev->value == 0 || ev->value == 1) queue_key(ev->value ? KeyPress : KeyRelease, ev->key);
        break;
    case CYKWIN_EVENT_POINTER_ENTER:
    case CYKWIN_EVENT_POINTER_MOTION: queue_motion(ev->x, ev->y); break;
    case CYKWIN_EVENT_BUTTON: {
        int button = ev->button == CYK_BTN_LEFT ? 1 : ev->button == CYK_BTN_MIDDLE ? 2 : ev->button == CYK_BTN_RIGHT ? 3 : 0;
        if (button) {
            queue_motion(ev->x, ev->y);
            queue_button(ev->value ? ButtonPress : ButtonRelease, button);
        }
        break;
    }
    case CYKWIN_EVENT_WHEEL: {
        /* Negative steps turn the wheel up: X buttons 4 (up) and 5 (down). */
        int button = ev->value < 0 ? 4 : 5;
        int steps = ev->value < 0 ? -ev->value : ev->value;
        for (int i = 0; i < steps; i++) {
            queue_button(ButtonPress, button);
            queue_button(ButtonRelease, button);
        }
        break;
    }
    case CYKWIN_EVENT_FOCUS:
        /* Keys held when the window loses the keyboard would stay down. */
        if (!ev->focused)
            for (int k = 8; k < 256; k++)
                if (keys_down[k / 8] & (1u << (k % 8))) queue_key(KeyRelease, (unsigned int)(k - 8));
        break;
    case CYKWIN_EVENT_CLOSE:
        dispatchException |= DE_TERMINATE;
        isItTimeToYield = TRUE;
        break;
    }
}

static void connection_ready(int fd, int ready, void* data) {
    (void)fd;
    (void)ready;
    (void)data;
    cykwin_event_t ev;
    int r;
    while ((r = cykwin_next_event(conn, &ev, 0)) > 0) handle_event(&ev);
    if (r < 0) {
        /* The window server has gone. */
        RemoveNotifyFd(cykwin_fd(conn));
        dispatchException |= DE_TERMINATE;
        isItTimeToYield = TRUE;
    }
}

void InitInput(int argc, char* argv[]) {
    (void)argc;
    (void)argv;
    if (AllocDevicePair(serverClient, "Xcykws", &pointer, &keyboard, pointer_proc, keyboard_proc, FALSE) != Success)
        FatalError("Xcykws: cannot create the input devices\n");
    mieqInit();
    SetNotifyFd(cykwin_fd(conn), connection_ready, X_NOTIFY_READ, NULL);
}

void CloseInput(void) {
    if (conn) RemoveNotifyFd(cykwin_fd(conn));
    mieqFini();
}
