/* cykos_gr.c - Links graphics driver for CykOS.
 *
 * Uses the high-resolution 32-bit display modes (SYS_GFX_MODE 4-8), the PS/2
 * mouse (SYS_MOUSE_POLL) and the keyboard through the CykShell terminal in
 * raw mode (Links' own escape-sequence parser, as in the svgalib/fb drivers).
 *
 * Drawing goes to a 32-bit back buffer; the changed rectangle is sent to the
 * screen in one SYS_GFX_BITMAP call after each round of events, with the
 * mouse pointer composited on top.
 *
 * Part of the CykOS port of Links; GPL-2.0-or-later like Links. */

#include "cfg.h"

#ifdef GRDRV_CYKOS

#include "links.h"
#include "arrow.inc"

#define NUMBER_OF_DEVICES 10
#define MOUSE_POLL_MS 20

#define SYS_GFX_MODE   187
#define SYS_GFX_INFO   196
#define SYS_GFX_BITMAP 197
#define SYS_MOUSE_POLL 239
#define BITMAP_XRGB32  6

struct cykos_info { unsigned width, height, pitch, bpp, format; unsigned char *fb; };
struct cykos_bitmap { unsigned width, height, stride, format; const unsigned char *pixels; };
struct cykos_mouse { int x, y, buttons, wheel; };

static int cykos_sys(int n, int a, int b)
{
	int r;
	__asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b) : "memory");
	return r;
}

extern struct graphics_driver cykos_driver;

static unsigned char *cykos_param;
static int in_graphics_mode;
static int video_mode;
static unsigned *screen;          /* back buffer, screen_w * screen_h */
static unsigned *scratch;         /* composition buffer for presenting */
static int screen_w, screen_h;
static struct rect dirty;         /* empty when x1 >= x2 */
static int present_pending;
static struct itrm *cykos_kbd;
static struct graphics_device *cykos_old_vd;
static struct timer *mouse_timer;
static int have_mouse;
static int mouse_x, mouse_y, mouse_buttons;
static unsigned cursor_black, cursor_white;

#define TEST_INACTIVITY		if (dev != current_virtual_device || !dev->clip.x2) return;
#define TEST_INACTIVITY_0	if (dev != current_virtual_device || !dev->clip.x2) return 0;

/* ---------------------------------------------------------------------- */
/* Presenting the back buffer                                              */
/* ---------------------------------------------------------------------- */

static void cykos_present(void *ignore);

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
		register_bottom_half(cykos_present, NULL);
	}
}

static void mark_cursor_dirty(void)
{
	mark_dirty(mouse_x, mouse_y, mouse_x + arrow_width, mouse_y + arrow_height);
}

static void cykos_present(void *ignore)
{
	int x, y, w, h;
	struct cykos_bitmap bm;
	present_pending = 0;
	if (!in_graphics_mode || dirty.x1 >= dirty.x2) return;
	x = dirty.x1; y = dirty.y1;
	w = dirty.x2 - x; h = dirty.y2 - y;
	dirty.x1 = dirty.x2 = 0;
	for (int row = 0; row < h; row++)
		memcpy(scratch + row * w, screen + (y + row) * screen_w + x, (size_t)w * 4);
	if (have_mouse) {
		/* Pointer: arrow.inc holds two bit rows per line (black, white). */
		for (int cy = 0; cy < arrow_height; cy++) {
			int sy = mouse_y + cy;
			if (sy < y || sy >= y + h) continue;
			for (int cx = 0; cx < arrow_width; cx++) {
				int sx = mouse_x + cx;
				unsigned bit = 1U << (arrow_width - cx - 1);
				if (sx < x || sx >= x + w) continue;
				if (arrow[2 * cy] & bit) scratch[(sy - y) * w + (sx - x)] = cursor_black;
				else if (arrow[2 * cy + 1] & bit) scratch[(sy - y) * w + (sx - x)] = cursor_white;
			}
		}
	}
	bm.width = (unsigned)w;
	bm.height = (unsigned)h;
	bm.stride = (unsigned)w * 4;
	bm.format = BITMAP_XRGB32;
	bm.pixels = (const unsigned char *)scratch;
	cykos_sys(SYS_GFX_BITMAP, (x << 16) | (y & 0xFFFF), (int)&bm);
}

/* ---------------------------------------------------------------------- */
/* Keyboard and mouse                                                      */
/* ---------------------------------------------------------------------- */

static void cykos_key_in(struct itrm *p, unsigned char *ev_, int size)
{
	int vd;
	struct links_event *ev = (struct links_event *)(void *)ev_;
	if (size != sizeof(struct links_event)) return;
	if (ev->ev == EV_ABORT) terminate_loop = 1;
	if (ev->ev != EV_KBD) return;
	if (ev->y & KBD_PASTING) goto skip;
	if ((ev->y & (KBD_CTRL | KBD_ALT)) == KBD_ALT && ev->x >= '0' && ev->x <= '9') {
		vd = (ev->x - '1' + 10) % 10;
		switch_virtual_device(vd);
		return;
	}
skip:
	if (g_kbd_codepage(&cykos_driver) != utf8_table && ev->x >= 128 && ev->x <= 255)
		if ((ev->x = cp2u(ev->x, g_kbd_codepage(&cykos_driver))) == -1) return;
	if (current_virtual_device && current_virtual_device->keyboard_handler)
		current_virtual_device->keyboard_handler(current_virtual_device, ev->x, ev->y);
}

static void mouse_event(int flags)
{
	if (current_virtual_device && current_virtual_device->mouse_handler)
		current_virtual_device->mouse_handler(current_virtual_device, mouse_x, mouse_y, flags);
}

static void cykos_mouse_poll(void *ignore)
{
	struct cykos_mouse m;
	static const int button_flag[3] = { B_LEFT, B_RIGHT, B_MIDDLE };
	mouse_timer = install_timer(MOUSE_POLL_MS, cykos_mouse_poll, NULL);
	if (!in_graphics_mode || cykos_sys(SYS_MOUSE_POLL, (int)&m, 0) != 0) return;
	if (m.x != mouse_x || m.y != mouse_y) {
		mark_cursor_dirty();
		mouse_x = m.x;
		mouse_y = m.y;
		mark_cursor_dirty();
		mouse_event(m.buttons & 1 ? B_LEFT | B_DRAG :
			    m.buttons & 2 ? B_RIGHT | B_DRAG :
			    m.buttons & 4 ? B_MIDDLE | B_DRAG : B_MOVE);
	}
	for (int i = 0; i < 3; i++) {
		int was = mouse_buttons & (1 << i), now = m.buttons & (1 << i);
		if (was != now) mouse_event(button_flag[i] | (now ? B_DOWN : B_UP));
	}
	mouse_buttons = m.buttons;
	for (; m.wheel < 0; m.wheel++) mouse_event(B_WHEELUP | B_MOVE);
	for (; m.wheel > 0; m.wheel--) mouse_event(B_WHEELDOWN | B_MOVE);
}

/* ---------------------------------------------------------------------- */
/* Video mode                                                              */
/* ---------------------------------------------------------------------- */

static const struct { int w, h, mode; } modes[] = {
	{ 640, 480, 4 }, { 800, 600, 5 }, { 1024, 768, 6 }, { 1280, 720, 7 }, { 1280, 1024, 8 }
};

static int set_graphics(int mode)
{
	struct cykos_info info;
	if (cykos_sys(SYS_GFX_MODE, mode, 0) != 0) return -1;
	if (cykos_sys(SYS_GFX_INFO, (int)&info, 0) != 0 || info.bpp != 32) {
		cykos_sys(SYS_GFX_MODE, 0, 0);
		return -1;
	}
	screen_w = (int)info.width;
	screen_h = (int)info.height;
	in_graphics_mode = 1;
	return 0;
}

static void set_text(void)
{
	if (in_graphics_mode) {
		cykos_sys(SYS_GFX_MODE, 0, 0);
		in_graphics_mode = 0;
	}
}

static unsigned char *cykos_init_driver(unsigned char *param, unsigned char *ignore)
{
	int want_w = 1024, want_h = 768, chosen = -1;
	struct cykos_mouse m;
	size_t pixels;

	if (param && *param) {
		char *end;
		unsigned long w = strtoul(cast_const_char param, &end, 10);
		if (*end == 'x') {
			want_w = (int)w;
			want_h = (int)strtoul(end + 1, NULL, 10);
		}
	}
	/* The requested size if available, else the largest that is not bigger. */
	for (int i = (int)array_elements(modes) - 1; i >= 0; i--) {
		if (modes[i].w > want_w || modes[i].h > want_h) continue;
		if (set_graphics(modes[i].mode) == 0) { chosen = i; break; }
	}
	if (chosen < 0)
		return stracpy(cast_uchar "No high-resolution video mode is available.\nCykOS needs a Bochs VBE compatible display (QEMU -vga std, VirtualBox VBoxVGA/VBoxSVGA).\n");
	video_mode = modes[chosen].mode;

	pixels = (size_t)screen_w * (size_t)screen_h;
	screen = mem_alloc_mayfail(pixels * 4);
	scratch = mem_alloc_mayfail(pixels * 4);
	if (!screen || !scratch) {
		set_text();
		if (screen) mem_free(screen), screen = NULL;
		if (scratch) mem_free(scratch), scratch = NULL;
		return stracpy(cast_uchar "Not enough memory for the screen buffer.\n");
	}
	memset(screen, 0, pixels * 4);
	dirty.x1 = dirty.x2 = 0;

	cykos_driver.depth = 196;                /* 32-bit 0x00RRGGBB */
	cykos_driver.get_color = get_color_fn(cykos_driver.depth);
	if (!cykos_driver.get_color) internal_error("Unknown bit depth %x", cykos_driver.depth);
	cykos_driver.x = screen_w;
	cykos_driver.y = screen_h;
	cursor_black = (unsigned)cykos_driver.get_color(0x000000);
	cursor_white = (unsigned)cykos_driver.get_color(0xffffff);

	{
		unsigned char p[32];
		snprintf(cast_char p, sizeof p, "%dx%d", screen_w, screen_h);
		cykos_param = stracpy(p);
	}

	kbd_set_raw = 1;
	init_virtual_devices(&cykos_driver, NUMBER_OF_DEVICES);
	cykos_kbd = handle_svgalib_keyboard(cykos_key_in);

	have_mouse = cykos_sys(SYS_MOUSE_POLL, (int)&m, 0) == 0;
	if (have_mouse) {
		mouse_x = m.x;
		mouse_y = m.y;
		mouse_buttons = m.buttons;
		mouse_timer = install_timer(MOUSE_POLL_MS, cykos_mouse_poll, NULL);
	}
	mark_dirty(0, 0, screen_w, screen_h);
	return NULL;
}

static void cykos_shutdown_driver(void)
{
	shutdown_virtual_devices();
	if (mouse_timer) kill_timer(mouse_timer), mouse_timer = NULL;
	svgalib_free_trm(cykos_kbd);
	set_text();
	if (screen) mem_free(screen), screen = NULL;
	if (scratch) mem_free(scratch), scratch = NULL;
	if (cykos_param) mem_free(cykos_param), cykos_param = NULL;
}

static void cykos_emergency_shutdown(void)
{
	set_text();
}

static unsigned char *cykos_get_driver_param(void)
{
	return cykos_param;
}

/* ---------------------------------------------------------------------- */
/* Bitmaps and drawing                                                     */
/* ---------------------------------------------------------------------- */

static int cykos_get_empty_bitmap(struct bitmap *bmp)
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

static void cykos_register_bitmap(struct bitmap *bmp)
{
}

static void *cykos_prepare_strip(struct bitmap *bmp, int top, int lines)
{
	if (!bmp->flags) return NULL;
	return (unsigned char *)bmp->data + bmp->skip * top;
}

static void cykos_commit_strip(struct bitmap *bmp, int top, int lines)
{
}

static void cykos_unregister_bitmap(struct bitmap *bmp)
{
	if (bmp->flags) mem_free(bmp->flags);
	bmp->flags = NULL;
}

static void cykos_draw_bitmap(struct graphics_device *dev, struct bitmap *bmp, int x, int y)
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
	if (w <= 0 || h <= 0) return;
	for (int row = 0; row < h; row++)
		memcpy(screen + (y + row) * screen_w + x,
		       (unsigned char *)bmp->data + (sy + row) * bmp->skip + sx * 4, (size_t)w * 4);
	mark_dirty(x, y, x + w, y + h);
}

static void cykos_fill_area(struct graphics_device *dev, int x1, int y1, int x2, int y2, long color)
{
	TEST_INACTIVITY
	CLIP_FILL_AREA
	for (int row = y1; row < y2; row++) {
		unsigned *p = screen + row * screen_w;
		for (int col = x1; col < x2; col++) p[col] = (unsigned)color;
	}
	mark_dirty(x1, y1, x2, y2);
}

static void cykos_draw_hline(struct graphics_device *dev, int x1, int y, int x2, long color)
{
	TEST_INACTIVITY
	CLIP_DRAW_HLINE
	for (int col = x1; col < x2; col++) screen[y * screen_w + col] = (unsigned)color;
	mark_dirty(x1, y, x2, y + 1);
}

static void cykos_draw_vline(struct graphics_device *dev, int x, int y1, int y2, long color)
{
	TEST_INACTIVITY
	CLIP_DRAW_VLINE
	for (int row = y1; row < y2; row++) screen[row * screen_w + x] = (unsigned)color;
	mark_dirty(x, y1, x + 1, y2);
}

/* Moves the clip area's contents by (scx, scy); the uncovered strip is
 * redrawn by the caller. */
static int cykos_scroll(struct graphics_device *dev, struct rect_set **ignore, int scx, int scy)
{
	int x1 = dev->clip.x1, x2 = dev->clip.x2, y1 = dev->clip.y1, y2 = dev->clip.y2;
	int w, h;
	TEST_INACTIVITY_0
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

static void cykos_set_clip_area(struct graphics_device *dev)
{
}

static int cykos_block(struct graphics_device *dev)
{
	if (cykos_old_vd) return 1;
	cykos_old_vd = current_virtual_device;
	current_virtual_device = NULL;
	svgalib_block_itrm(cykos_kbd);
	set_text();
	return 0;
}

static int cykos_unblock(struct graphics_device *dev)
{
	if (current_virtual_device) {
		internal_error("cykos_unblock called without cykos_block");
		return 0;
	}
	if (set_graphics(video_mode) != 0)
		fatal_exit("cykos: unable to restore the video mode");
	svgalib_unblock_itrm(cykos_kbd);
	current_virtual_device = cykos_old_vd;
	cykos_old_vd = NULL;
	mark_dirty(0, 0, screen_w, screen_h);
	if (current_virtual_device)
		current_virtual_device->redraw_handler(current_virtual_device, &current_virtual_device->size);
	return 0;
}

struct graphics_driver cykos_driver = {
	cast_uchar "cykos",
	cykos_init_driver,
	init_virtual_device,
	shutdown_virtual_device,
	cykos_shutdown_driver,
	cykos_emergency_shutdown,
	NULL,
	cykos_get_driver_param,
	NULL,
	NULL,
	NULL,
	cykos_get_empty_bitmap,
	cykos_register_bitmap,
	cykos_prepare_strip,
	cykos_commit_strip,
	cykos_unregister_bitmap,
	cykos_draw_bitmap,
	NULL,
	cykos_fill_area,
	cykos_draw_hline,
	cykos_draw_vline,
	cykos_scroll,
	cykos_set_clip_area,
	NULL,                   /* flush: presented from a bottom half */
	cykos_block,
	cykos_unblock,
	NULL,                   /* set_palette */
	NULL,                   /* get_real_colors */
	NULL,                   /* set_title */
	NULL,                   /* exec */
	NULL,                   /* set_clipboard_text */
	NULL,                   /* get_clipboard_text */
	0,                      /* depth */
	0, 0,                   /* size */
	GD_NEED_CODEPAGE,       /* flags */
	NULL,                   /* param */
};

#endif
