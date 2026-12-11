/* cykwin_gr.c - Links graphics driver for the CykOS desktop.
 *
 * Shows Links in a window of the CykOS window server (cykws) through
 * libcykwin. It comes before the full-screen "cykos" driver, so `links -g`
 * opens a window when a desktop is running and takes the whole screen
 * otherwise; "-driver cykwin" or "-driver cykos" chooses one.
 *
 * Drawing goes to a 32-bit back buffer the size of the window; the changed
 * rectangle is copied to the window surface and presented from a bottom
 * half. Resizing the window resizes Links' virtual devices.
 *
 * Part of the CykOS port of Links; GPL-2.0-or-later like Links. */

#include "cfg.h"

#ifdef GRDRV_CYKWIN

#include "links.h"

#include <cykwin.h>

CYKWIN_APP("Links", "Internet", "args=-g"); /* for the Home menu (cykwin.h) */

#define NUMBER_OF_DEVICES 10

extern struct graphics_driver cykwin_driver;

static cykwin_conn_t *conn;
static cykwin_window_t *win;
static unsigned char *cykwin_param;
static unsigned *screen;          /* back buffer, screen_w * screen_h */
static int screen_w, screen_h;
static struct rect dirty;         /* empty when x1 >= x2 */
static int present_pending;
static int mouse_x, mouse_y, mouse_buttons;

#define TEST_INACTIVITY		if (dev != current_virtual_device || !dev->clip.x2) return;
#define TEST_INACTIVITY_0	if (dev != current_virtual_device || !dev->clip.x2) return 0;

static void cykwin_present(void *ignore);
static void cykwin_process_events(void *ignore);

static void mark_dirty(int x1, int y1, int x2, int y2)
{
	if (x1 < 0) x1 = 0;
	if (y1 < 0) y1 = 0;
	if (x2 > screen_w) x2 = screen_w;
	if (y2 > screen_h) y2 = screen_h;
	if (x1 >= x2 || y1 >= y2) return;
	if (dirty.x1 >= dirty.x2) {
		dirty.x1 = x1; dirty.y1 = y1; dirty.x2 = x2; dirty.y2 = y2;
	} else {
		if (x1 < dirty.x1) dirty.x1 = x1;
		if (y1 < dirty.y1) dirty.y1 = y1;
		if (x2 > dirty.x2) dirty.x2 = x2;
		if (y2 > dirty.y2) dirty.y2 = y2;
	}
	if (!present_pending) {
		present_pending = 1;
		register_bottom_half(cykwin_present, NULL);
	}
}

static void cykwin_present(void *ignore)
{
	gfx_surface_t *s;
	gfx_rect_t r;
	present_pending = 0;
	if (!win || dirty.x1 >= dirty.x2) return;
	s = cykwin_window_surface(win);
	if (!s) {
		terminate_loop = 1;
		return;
	}
	r = gfx_rect(dirty.x1, dirty.y1, dirty.x2 - dirty.x1, dirty.y2 - dirty.y1);
	dirty.x1 = dirty.x2 = 0;
	if (r.x + r.w > s->width) r.w = s->width - r.x;
	if (r.y + r.h > s->height) r.h = s->height - r.y;
	if (r.w <= 0 || r.h <= 0) return;
	for (int row = 0; row < r.h; row++) {
		const unsigned *src = screen + (r.y + row) * screen_w + r.x;
		uint32_t *dst = s->pixels + (r.y + row) * s->stride + r.x;
		for (int col = 0; col < r.w; col++) dst[col] = src[col] | 0xFF000000u;
	}
	cykwin_window_present(win, &r, 1);
	/* Waiting for a free buffer may have queued events where select()
	 * cannot see them. */
	cykwin_process_events(NULL);
}

/* ---------------------------------------------------------------------- */
/* Events                                                                  */
/* ---------------------------------------------------------------------- */

static int links_key(const cykwin_event_t *ev, int *flags)
{
	unsigned m = ev->modifiers;
	int f = 0;
	if (m & CYK_MOD_CTRL) f |= KBD_CTRL;
	if (m & CYK_MOD_ALT) f |= KBD_ALT;
	if (m & CYK_MOD_SHIFT) f |= KBD_SHIFT;
	*flags = f;
	switch (ev->key) {
	case CYK_KEY_ENTER:
	case CYK_KEY_KPENTER: return KBD_ENTER;
	case CYK_KEY_BACKSPACE: return KBD_BS;
	case CYK_KEY_TAB: return KBD_TAB;
	case CYK_KEY_ESC: return KBD_ESC;
	case CYK_KEY_LEFT: return KBD_LEFT;
	case CYK_KEY_RIGHT: return KBD_RIGHT;
	case CYK_KEY_UP: return KBD_UP;
	case CYK_KEY_DOWN: return KBD_DOWN;
	case CYK_KEY_INSERT: return KBD_INS;
	case CYK_KEY_DELETE: return KBD_DEL;
	case CYK_KEY_HOME: return KBD_HOME;
	case CYK_KEY_END: return KBD_END;
	case CYK_KEY_PAGEUP: return KBD_PAGE_UP;
	case CYK_KEY_PAGEDOWN: return KBD_PAGE_DOWN;
	case CYK_KEY_F1: return KBD_F1;
	case CYK_KEY_F2: return KBD_F2;
	case CYK_KEY_F3: return KBD_F3;
	case CYK_KEY_F4: return KBD_F4;
	case CYK_KEY_F5: return KBD_F5;
	case CYK_KEY_F6: return KBD_F6;
	case CYK_KEY_F7: return KBD_F7;
	case CYK_KEY_F8: return KBD_F8;
	case CYK_KEY_F9: return KBD_F9;
	case CYK_KEY_F10: return KBD_F10;
	case CYK_KEY_F11: return KBD_F11;
	case CYK_KEY_F12: return KBD_F12;
	}
	if (!ev->codepoint || ev->codepoint < 32 || ev->codepoint == 127) return 0;
	/* Shift is already in the character. */
	*flags &= ~KBD_SHIFT;
	return (int)ev->codepoint;
}

static void mouse_event(int x, int y, int flags)
{
	mouse_x = x;
	mouse_y = y;
	if (current_virtual_device && current_virtual_device->mouse_handler)
		current_virtual_device->mouse_handler(current_virtual_device, x, y, flags);
}

static int button_flag(unsigned b)
{
	switch (b) {
	case CYK_BTN_LEFT: return B_LEFT;
	case CYK_BTN_RIGHT: return B_RIGHT;
	case CYK_BTN_MIDDLE: return B_MIDDLE;
	}
	return 0;
}

static void resize_screen(int w, int h)
{
	unsigned *n;
	if (w == screen_w && h == screen_h) return;
	n = mem_alloc_mayfail((size_t)w * (size_t)h * 4);
	if (!n) return;
	memset(n, 0, (size_t)w * (size_t)h * 4);
	if (cykwin_window_resize(win, w, h) != 0) {
		mem_free(n);
		return;
	}
	mem_free(screen);
	screen = n;
	screen_w = w;
	screen_h = h;
	dirty.x1 = dirty.x2 = 0;
	resize_virtual_devices(w, h);
	mark_dirty(0, 0, w, h);
}

static void cykwin_process_events(void *ignore)
{
	cykwin_event_t ev;
	int r, flags, key;
	while ((r = cykwin_next_event(conn, &ev, 0)) > 0) {
		switch (ev.type) {
		case CYKWIN_EVENT_KEY:
			if (!ev.value) break;
			key = links_key(&ev, &flags);
			if (!key) break;
			if ((flags & (KBD_CTRL | KBD_ALT)) == KBD_ALT && key >= '0' && key <= '9') {
				switch_virtual_device((key - '1' + 10) % 10);
				break;
			}
			if (current_virtual_device && current_virtual_device->keyboard_handler)
				current_virtual_device->keyboard_handler(current_virtual_device, key, flags);
			break;
		case CYKWIN_EVENT_POINTER_MOTION:
			mouse_event(ev.x, ev.y, mouse_buttons & 1 ? B_LEFT | B_DRAG :
					       mouse_buttons & 2 ? B_RIGHT | B_DRAG :
					       mouse_buttons & 4 ? B_MIDDLE | B_DRAG : B_MOVE);
			break;
		case CYKWIN_EVENT_BUTTON: {
			int f = button_flag(ev.button);
			int bit = f == B_LEFT ? 1 : f == B_RIGHT ? 2 : 4;
			if (!f) break;
			if (ev.value) mouse_buttons |= bit;
			else mouse_buttons &= ~bit;
			mouse_event(ev.x, ev.y, f | (ev.value ? B_DOWN : B_UP));
			break;
		}
		case CYKWIN_EVENT_WHEEL:
			for (int i = ev.value; i < 0; i++) mouse_event(ev.x, ev.y, B_WHEELUP | B_MOVE);
			for (int i = ev.value; i > 0; i--) mouse_event(ev.x, ev.y, B_WHEELDOWN | B_MOVE);
			break;
		case CYKWIN_EVENT_FOCUS:
			if (!ev.focused && mouse_buttons) {
				int held = mouse_buttons;
				mouse_buttons = 0;
				if (held & 1) mouse_event(mouse_x, mouse_y, B_LEFT | B_UP);
				if (held & 2) mouse_event(mouse_x, mouse_y, B_RIGHT | B_UP);
				if (held & 4) mouse_event(mouse_x, mouse_y, B_MIDDLE | B_UP);
			}
			break;
		case CYKWIN_EVENT_CONFIGURE:
			resize_screen(ev.width, ev.height);
			break;
		case CYKWIN_EVENT_CLOSE:
			if (current_virtual_device && current_virtual_device->keyboard_handler)
				current_virtual_device->keyboard_handler(current_virtual_device, KBD_CLOSE, 0);
			else
				terminate_loop = 1;
			break;
		}
	}
	if (r < 0) terminate_loop = 1; /* the desktop has gone */
}

static void cykwin_read_handler(void *ignore)
{
	cykwin_process_events(NULL);
}

/* ---------------------------------------------------------------------- */
/* Driver                                                                  */
/* ---------------------------------------------------------------------- */

static unsigned char *cykwin_init_driver(unsigned char *param, unsigned char *ignore)
{
	int w = 900, h = 640;
	int sw, sh;

	conn = cykwin_connect("links");
	if (!conn) return stracpy(cast_uchar "Cannot connect to the CykOS window server.\n");
	sw = cykwin_screen_width(conn);
	sh = cykwin_screen_height(conn);
	if (param && *param) {
		char *end;
		unsigned long pw = strtoul(cast_const_char param, &end, 10);
		if (*end == 'x' && pw) {
			w = (int)pw;
			h = (int)strtoul(end + 1, NULL, 10);
		}
	}
	if (w > sw - 40) w = sw - 40;
	if (h > sh - 80) h = sh - 80;
	if (w < 320) w = 320;
	if (h < 200) h = 200;
	win = cykwin_window_create(conn, "Links", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, w, h, CYKWIN_WINDOW_OPAQUE);
	screen = win ? mem_alloc_mayfail((size_t)w * (size_t)h * 4) : NULL;
	if (!screen) {
		cykwin_disconnect(conn);
		conn = NULL;
		win = NULL;
		return stracpy(cast_uchar "Cannot create the window.\n");
	}
	cykwin_window_set_size_limits(win, 320, 200, 0, 0);
	memset(screen, 0, (size_t)w * (size_t)h * 4);
	screen_w = w;
	screen_h = h;
	dirty.x1 = dirty.x2 = 0;

	cykwin_driver.depth = 196;               /* 32-bit 0x00RRGGBB */
	cykwin_driver.get_color = get_color_fn(cykwin_driver.depth);
	if (!cykwin_driver.get_color) internal_error("Unknown bit depth %x", cykwin_driver.depth);
	cykwin_driver.x = screen_w;
	cykwin_driver.y = screen_h;

	{
		unsigned char p[32];
		snprintf(cast_char p, sizeof p, "%dx%d", screen_w, screen_h);
		cykwin_param = stracpy(p);
	}

	init_virtual_devices(&cykwin_driver, NUMBER_OF_DEVICES);
	set_handlers(cykwin_fd(conn), cykwin_read_handler, NULL, NULL);
	mark_dirty(0, 0, screen_w, screen_h);
	return NULL;
}

static void cykwin_shutdown_driver(void)
{
	shutdown_virtual_devices();
	if (conn) {
		set_handlers(cykwin_fd(conn), NULL, NULL, NULL);
		cykwin_disconnect(conn);
	}
	conn = NULL;
	win = NULL;
	if (screen) mem_free(screen), screen = NULL;
	if (cykwin_param) mem_free(cykwin_param), cykwin_param = NULL;
}

static void cykwin_emergency_shutdown(void)
{
}

static unsigned char *cykwin_get_driver_param(void)
{
	return cykwin_param;
}

static void cykwin_set_title(struct graphics_device *dev, unsigned char *title)
{
	if (!win || !title) return;
	if (dev != current_virtual_device) return;
	{
		char t[CYKWIN_TITLE_MAX];
		size_t n = strlen(cast_const_char title);
		/* Titles longer than the protocol allows are cut. */
		if (n >= sizeof t) n = sizeof t - 1;
		memcpy(t, title, n);
		t[n] = 0;
		cykwin_window_set_title(win, t);
	}
}

/* ---------------------------------------------------------------------- */
/* Bitmaps and drawing                                                     */
/* ---------------------------------------------------------------------- */

static int cykwin_get_empty_bitmap(struct bitmap *bmp)
{
	if (bmp->x && (unsigned)bmp->x * (unsigned)bmp->y / (unsigned)bmp->x != (unsigned)bmp->y) goto fail;
	if ((unsigned)bmp->x * (unsigned)bmp->y > (unsigned)MAXINT / 4) goto fail;
	bmp->skip = (ssize_t)bmp->x * 4;
	bmp->data = mem_alloc_mayfail((size_t)bmp->x * (size_t)bmp->y * 4 + 1);
	if (!bmp->data) goto fail;
	bmp->flags = bmp->data;
	return 0;
fail:
	bmp->data = NULL;
	bmp->flags = NULL;
	return -1;
}

static void cykwin_register_bitmap(struct bitmap *bmp)
{
}

static void *cykwin_prepare_strip(struct bitmap *bmp, int top, int lines)
{
	if (!bmp->flags) return NULL;
	return (unsigned char *)bmp->data + bmp->skip * top;
}

static void cykwin_commit_strip(struct bitmap *bmp, int top, int lines)
{
}

static void cykwin_unregister_bitmap(struct bitmap *bmp)
{
	if (bmp->flags) mem_free(bmp->flags);
	bmp->flags = NULL;
}

static void cykwin_draw_bitmap(struct graphics_device *dev, struct bitmap *bmp, int x, int y)
{
	int sx = 0, sy = 0, w, h;
	if (!bmp->flags) return;
	TEST_INACTIVITY
	CLIP_DRAW_BITMAP
	w = bmp->x;
	h = bmp->y;
	if (x < dev->clip.x1) { sx = dev->clip.x1 - x; w -= sx; x = dev->clip.x1; }
	if (y < dev->clip.y1) { sy = dev->clip.y1 - y; h -= sy; y = dev->clip.y1; }
	if (x + w > dev->clip.x2) w = dev->clip.x2 - x;
	if (y + h > dev->clip.y2) h = dev->clip.y2 - y;
	if (x + w > screen_w) w = screen_w - x;
	if (y + h > screen_h) h = screen_h - y;
	if (w <= 0 || h <= 0) return;
	for (int row = 0; row < h; row++)
		memcpy(screen + (y + row) * screen_w + x,
		       (unsigned char *)bmp->data + (sy + row) * bmp->skip + sx * 4, (size_t)w * 4);
	mark_dirty(x, y, x + w, y + h);
}

static void cykwin_fill_area(struct graphics_device *dev, int x1, int y1, int x2, int y2, long color)
{
	TEST_INACTIVITY
	CLIP_FILL_AREA
	if (x2 > screen_w) x2 = screen_w;
	if (y2 > screen_h) y2 = screen_h;
	for (int row = y1; row < y2; row++) {
		unsigned *p = screen + row * screen_w;
		for (int col = x1; col < x2; col++) p[col] = (unsigned)color;
	}
	mark_dirty(x1, y1, x2, y2);
}

static void cykwin_draw_hline(struct graphics_device *dev, int x1, int y, int x2, long color)
{
	TEST_INACTIVITY
	CLIP_DRAW_HLINE
	if (y >= screen_h) return;
	if (x2 > screen_w) x2 = screen_w;
	for (int col = x1; col < x2; col++) screen[y * screen_w + col] = (unsigned)color;
	mark_dirty(x1, y, x2, y + 1);
}

static void cykwin_draw_vline(struct graphics_device *dev, int x, int y1, int y2, long color)
{
	TEST_INACTIVITY
	CLIP_DRAW_VLINE
	if (x >= screen_w) return;
	if (y2 > screen_h) y2 = screen_h;
	for (int row = y1; row < y2; row++) screen[row * screen_w + x] = (unsigned)color;
	mark_dirty(x, y1, x + 1, y2);
}

/* Moves the clip area's contents by (scx, scy); the uncovered strip is
 * redrawn by the caller. */
static int cykwin_scroll(struct graphics_device *dev, struct rect_set **ignore, int scx, int scy)
{
	int x1 = dev->clip.x1, x2 = dev->clip.x2, y1 = dev->clip.y1, y2 = dev->clip.y2;
	int w, h;
	TEST_INACTIVITY_0
	if (x2 > screen_w) x2 = screen_w;
	if (y2 > screen_h) y2 = screen_h;
	w = x2 - x1 - (scx >= 0 ? scx : -scx);
	h = y2 - y1 - (scy >= 0 ? scy : -scy);
	if (w > 0 && h > 0) {
		int src_x = scx >= 0 ? x1 : x1 - scx;
		int dst_x = scx >= 0 ? x1 + scx : x1;
		if (scy > 0) {
			for (int row = h - 1; row >= 0; row--)
				memmove(screen + (y1 + scy + row) * screen_w + dst_x,
					screen + (y1 + row) * screen_w + src_x, (size_t)w * 4);
		} else {
			for (int row = 0; row < h; row++)
				memmove(screen + (y1 + row) * screen_w + dst_x,
					screen + (y1 - scy + row) * screen_w + src_x, (size_t)w * 4);
		}
	}
	mark_dirty(x1, y1, x2, y2);
	return 1;
}

static void cykwin_set_clip_area(struct graphics_device *dev)
{
}

struct graphics_driver cykwin_driver = {
	cast_uchar "cykwin",
	cykwin_init_driver,
	init_virtual_device,
	shutdown_virtual_device,
	cykwin_shutdown_driver,
	cykwin_emergency_shutdown,
	NULL,
	cykwin_get_driver_param,
	NULL,
	NULL,
	NULL,
	cykwin_get_empty_bitmap,
	cykwin_register_bitmap,
	cykwin_prepare_strip,
	cykwin_commit_strip,
	cykwin_unregister_bitmap,
	cykwin_draw_bitmap,
	NULL,
	cykwin_fill_area,
	cykwin_draw_hline,
	cykwin_draw_vline,
	cykwin_scroll,
	cykwin_set_clip_area,
	NULL,                   /* flush: presented from a bottom half */
	NULL,                   /* block */
	NULL,                   /* unblock */
	NULL,                   /* set_palette */
	NULL,                   /* get_real_colors */
	cykwin_set_title,
	NULL,                   /* exec */
	NULL,                   /* set_clipboard_text */
	NULL,                   /* get_clipboard_text */
	0,                      /* depth */
	0, 0,                   /* size */
	GD_UNICODE_KEYS,        /* flags */
	NULL,                   /* param */
};

#endif
