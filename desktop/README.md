# The desktop

This directory holds the CykOS desktop: the window server `cykws`
(`server/`), the session starter `startde`, the bar `cykpanel` and the
desktop programs. It builds on two libraries in the tree, `libcykgfx`
(2D drawing) and `libcykwin` (the window-server client and the `cykui`
toolkit). The top-level `README.md` has the overview, and `ROADMAP.md` the roadmap.

## Design

CykOS-x86 is the modern member of a family whose other member, CykOS-65,
runs on the Cykomputer, a W65C02-based home computer. CykOS-65 stays
deliberately limited: a one-bit desktop a 6502 can draw. CykOS-x86 has no
such limits; its desktop, CykDE, uses colour, gradients, antialiasing and
translucency freely, and keeps the family resemblance through a few shared
things:

- **The CykOS logo and mark,** in colour (`gfx_draw_cykos_logo_colour`,
  `gfx_draw_cykos_mark_colour`).
- **The band:** the logo's yellow, red and blue stripes
  (`gfx_draw_cykos_band`, colours `GFX_CYK_YELLOW`, `GFX_CYK_RED`,
  `GFX_CYK_BLUE`). It marks every title bar as a small badge, underlines
  the Home tab and sets off the Home menu's header.
- **The 8x16 Spleen font,** bold for titles, tabs and buttons.
- **The top tab menu:** a row of tabs hanging from the top edge of the
  screen. At the left are Home, Windows, Edit, File and Settings: the first
  two act on the desktop, and the other three on the application in use. At
  the right are the network's state and the clock (see "The bar" below).

The rest of the look is the theme in `cykgfx.h` (`GFX_THEME_*`): ink-blue
text on light surfaces, navy for the Home tab and menu header, CykOS blue as
the accent for selections, focus and default buttons, red for close and shut
down, rounded corners (`GFX_THEME_RADIUS`) and soft shadows
(`gfx_draw_shadow`). The icons for windows and the session (close, minimise,
maximise, restore, power, restart, log out, tick) are drawn by
`gfx_draw_icon`. The window server, `cykpanel`, `cykui` and the desktop
programs draw with these.

## Graphics library

`libcykgfx` (`libcykgfx/`, `#include <cykgfx.h>`) is the 2D drawing library that the desktop and graphical programs build on. It draws into surfaces of 32-bit premultiplied-alpha pixels, laid out like the framebuffer, so a surface can be in ordinary memory, in shared memory or on the screen itself (`gfx_screen_open`). It provides:

- **Drawing:** clipping and sub-surface views, fills, gradients, alpha blending, copies (including overlapping ones, for scrolling) and nearest or bilinear scaling.
- **Shapes:** one-pixel and antialiased lines, rectangle outlines, and rounded rectangles and circles with antialiased edges.
- **The CykDE theme** (see "Design"): the `GFX_THEME_*` colours, the band, soft shadows (`gfx_draw_shadow`), antialiased strokes (`gfx_stroke_line`) and the desktop's icons (`gfx_draw_icon`).
- **The look of CykOS-65:** `GFX_BLACK` and `GFX_WHITE`, 8x8 patterns (`gfx_fill_pattern`, with `GFX_PATTERN_GRAY` and others, and `gfx_pattern_parse` for names or 16 hex digits), inverting (`gfx_invert_rect`), checkerboard dimming (`gfx_dim_rect`), rounded boxes on the pixel grid (`gfx_draw_round_box`) and the one-bit logo (`gfx_draw_cykos_logo`). The pattern and `logo:` wallpapers use them.
- **The classic 3D look:** a gray palette (`GFX_FACE`, `GFX_HILIGHT`, `GFX_SHADOW`, ...), raised, pressed, sunken and window bevels (`gfx_draw_bevel`), etched lines, dithered fills, dotted focus outlines and small arrows, kept for programs that want them; the desktop itself no longer uses them.
- **Text:** PSF1 and PSF2 console fonts with their Unicode tables, UTF-8 text, and bold, underline and inverse styles. The Spleen 8x16 font is built in. All the Spleen sizes (5x8, 6x12, 8x16, 12x24, 16x32, 32x64; BSD licence) are installed in `/usr/share/fonts`.
- **Images:** PNG, JPEG (including progressive and CMYK), WebP and BMP loading through the libpng, libjpeg-turbo and libwebp ports, and PNG saving.

Colours given to drawing functions are ordinary `0xAARRGGBB` values. Functions that create something return `NULL` and set `errno`. Programs that use the library are linked for the high address layout (`toolchain/cykos-high.ld`, the default of the bundled GCC), because the image decoders do not fit in the 576 KiB of an ordinary app. On CykOS itself they build with `gcc prog.c -lcykgfx -lpng -ljpeg -lwebp -lz`; in this tree, add the program to `GFX_APP_SRCS` in the Makefile. `/USR/BIN/TESTS/GFXTEST.BIN` checks the library against exact pixel values and reference images (`tests/gfx/`, made by `make_assets.py`). `gfxtest demo [MODE] [SECONDS]` draws a sample desktop scene on the screen, and `gfxtest shot FILE.png` saves the same scene to a file.

## Window server

`cykws` (`desktop/server/`, installed as `/usr/bin/cykws.bin`) is the desktop's display server and window manager. It takes the screen and the keyboard and mouse (`/dev/input`), and draws the wallpaper, the window frames and a mouse pointer. It composes the desktop in an off-screen buffer and copies only the areas that changed to the framebuffer, so moving the pointer rewrites a few hundred pixels rather than the whole screen.

`cykws [-m MODE] [-w WALLPAPER] [-e PROGRAM [ARGS...]] [-t SECONDS] [-v]` takes these options:
- `-m`: the display mode, 4–9; the default is 6 (1024x768). If the display cannot show the mode, the server uses mode 9, the display's own size.
- `-w`: the background: `cykde`, a navy gradient crossed by faint stripes in the band's colours, with the CykOS logo on a white card in the bottom right corner; `pattern:NAME` (white, light, ltgray, gray, dkgray, black) or `pattern:` and 16 hex digits (8 rows of 8 pixels, black on white); `logo:` and a pattern, the pattern with the CykOS logo on a white box in the bottom right corner; a colour written `#RRGGBB`; or an image, scaled and cropped to fill the screen. The default is `cykde`, which an image that cannot be loaded also gives. The images in `/usr/share/wallpapers` include `default.jpg`, made by `data/wallpapers/make_default.py`.
- `-e`: the session program. The server starts it once it is ready, with `CYKWS_SOCKET` set, and quits when it exits. If the program fails, the server reports its exit status once the text console is back. `startde` uses this.
- `-t`: quit after that many seconds, for tests.
- `-v`: print how much was redrawn.

Ctrl+Alt+Q quits back to the text console, and Ctrl+Alt+Backspace stops the server from the kernel if it stops responding. `-q` makes the server quit when its last client disconnects, for tests.

Programs open windows with `libcykwin` (`libcykwin/`, `#include <cykwin.h>`):

```c
cykwin_conn_t* c = cykwin_connect("hello");
cykwin_window_t* w = cykwin_window_create(c, "Hello", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, 320, 200, 0);
gfx_surface_t* s = cykwin_window_surface(w);    /* draw with libcykgfx */
gfx_clear(s, GFX_RGB(255, 255, 255));
cykwin_window_present(w, 0, 0);                  /* or just the rectangles that changed */
cykwin_event_t ev;
while (cykwin_next_event(c, &ev, -1) > 0) { /* keys, pointer, focus ... */ }
```

How it works:
- **Connection:** a client connects to the server over an AF_UNIX `SOCK_SEQPACKET` socket, `/tmp/cykws.socket` (or `$CYKWS_SOCKET`). The messages are defined in `cykwin_protocol.h`.
- **Drawing:** window contents live in memfd buffers that the server maps read-only, so pixels are never copied through the socket. Each window has two buffers. After `present()`, the next surface is the other buffer: the server has finished with it, and it already holds the last frame. A window may be translucent, and windows marked opaque are composed faster.
- **Input:** the pointer goes to the window under it, or to the window holding it while a button is down. The keyboard goes to the focused window, and key events carry the character typed (US layout). Clicking a window focuses it and raises it.
- **Clients that fail:** a client that sends a malformed request is disconnected, and a client that exits loses its windows.
- **Screen capture:** `cykwin_capture()` copies an area of the screen.
- **Clipboard:** the server keeps one clipboard of UTF-8 text (up to 16 MiB) for all programs. `cykwin_clipboard_set()` and `cykwin_clipboard_get()` pass the text in a memfd, and the other programs get a `CYKWIN_EVENT_CLIPBOARD_CHANGED` event when it changes. The terminal, the text editor, `cykui` text fields and the browser use it; `cykclip` reads and sets it from the command line.

### Window management

Windows have a one-pixel frame with rounded top corners and a soft shadow, and a title bar 31 pixels high: the band as a small badge, the title in bold, and minimise, maximise (restore, when maximised) and close buttons on the right. The button under the pointer lights up, the close button in red. The focused window has a darker frame, a larger shadow and its title and badge in full colour; other windows are drawn quieter, and their buttons work too. Fixed-size windows have no maximise button.
- **Moving and resizing:** drag the title bar to move a window, and drag its edges or corners to resize it. The pointer changes shape over the edges.
- **Maximising:** double-clicking the title bar maximises a window or restores it. The maximise button does the same. A maximised window fills the screen except for docks such as the bar. A new window that would not fit on the screen with its frame is asked to shrink to fit.
- **Keyboard:** Alt+Tab brings up the windows in turn, and Alt+F4 asks the focused window to close. The Super (Windows) key pressed on its own, or Ctrl+Esc, opens the bar's Home menu: the server sends docks a `CYK_KEY_LEFTMETA` press.
- **Minimising:** a minimised window disappears until it is chosen in the bar's Windows menu.
- **Closing:** the close button only asks the program; the program decides when to close.

The server decides a window's size. It sends a `CYKWIN_EVENT_CONFIGURE` event with the new size, and the program answers with `cykwin_window_resize()` and a `present()` at that size. The server has only one CONFIGURE outstanding per window, so a slow program does not fall behind a drag.

Programs control their windows with these flags and calls:
- **Window flags** (given to `cykwin_window_create`):
  - `CYKWIN_WINDOW_OPAQUE`: the window has no transparency.
  - `UNDECORATED`: no frame.
  - `NO_FOCUS`: the window never takes the keyboard.
  - `FIXED_SIZE`: the user cannot resize or maximise the window.
  - `DOCK`: a panel, kept above normal windows and out of their maximised area.
  - `POPUP`: a menu, on top of everything. It gets a CLOSE event when the user clicks outside it.
- **Other calls:**
  - `cykwin_window_set_size_limits`;
  - `cykwin_window_set_cursor`, with the arrow, text, hand, four resize shapes, or hidden;
  - `cykwin_window_set_state`, to maximise, minimise or restore.

Taskbars call `cykwin_subscribe()` to receive a `CYKWIN_EVENT_WINDOW_INFO` event for every window: its serial number, title and state, and when it goes away. `cykwin_window_action()` then activates, minimises or closes a window by its serial number. `cykwin_set_wallpaper()` changes the background.

**Application menus.** A program publishes the commands of each of its windows with `cykwin_window_set_menu(window, items, count)`:
- Each item (`cykwin_menu_item_t`) names its menu ("File", "Edit" or "Settings"), an id, a label, an optional shortcut shown at the right, and flags: `CYKWIN_MENU_DISABLED`, `CYKWIN_MENU_CHECKED` or `CYKWIN_MENU_SEPARATOR`.
- The program sets the whole menu again to change an item, for example to move a check mark.
- When the user chooses an item, the window gets a `CYKWIN_EVENT_MENU` event whose value is the item's id.
- The menu travels in a memfd, as one line per item: `menu`, `id`, `flags`, `label` and `shortcut`, separated by tabs. It can be up to `CYKWIN_MENU_MAX` (64 KiB).
- `CYKWIN_EVENT_WINDOW_INFO` carries a `menu_version` that changes with the menu (0: no menu).
- A taskbar reads the menu with `cykwin_menu_get(conn, serial, &count)` (free the result with `free`) and runs an item with `cykwin_menu_activate(conn, serial, id)`. Like `cykwin_window_action`, both are for trusted clients.

Programs using it link with `-lcykwin -lcykgfx -lpng -ljpeg -lwebp -lz`. `/USR/BIN/TESTS/WINTEST.BIN` starts a private server and checks the protocol against captured pixels. `wintest input SECONDS` prints the input its two windows receive, `wintest wm SECONDS` prints the window-manager events of two decorated windows, and `wintest demo SECONDS` animates a few windows. Programs with the high address layout map memory between 0x40000000 and 0x5EFF0000; their heap ends there.

## Desktop

`startde` starts the desktop from the console; choose **Log Out** at the bottom of the Home menu to return to it. To start the desktop at every login, set `start_at_boot = yes` in its settings: `AUTOEXEC.SHE` runs `startde --boot`, which does nothing otherwise.

The settings are in `/etc/cykde/session.conf`, which the Settings program also edits:

```ini
mode = 6                                   # display mode 4-9 (see Graphics in the top-level README)
wallpaper = cykde                          # cykde, pattern:NAME, pattern:16 hex digits, logo:NAME, #RRGGBB or an image file
start_at_boot = no
autostart = /usr/bin/cykterm.bin           # a program to start with the desktop; repeatable
```

### How a session runs

1. `startde` runs `cykws -e startde --session`.
2. The session part starts the `autostart` programs and then becomes the bar, `cykpanel`.
3. **Log out** ends the panel. The server sees its session program end and quits, and the programs still open exit when their connection closes.

The session ends through these exits; nothing is killed.

### The bar

The bar (`cykpanel`) is a dock 34 pixels high along the top of the screen. Its tabs hang down from the screen's top edge; the network's state and the clock are at the right:
- **Home** (the navy tab with the CykOS mark and the band along its bottom): the desktop's main menu. It holds:
  - a header with the date;
  - the pinned programs from `/etc/cykde/launcher.conf`, one `Label = command arguments` line each (a line `-` puts a separator between them);
  - a folder for each category of the programs installed (see "Program metadata" below). A folder opens in place, showing its programs under it; one folder is open at a time;
  - About CykOS;
  - along the bottom, three buttons:
    - **Log Out** ends the session.
    - **Restart** and **Shut Down** ask first, then ask every open window to close (as its close button does), and restart or power off once they are gone; a program that has not closed after 8 seconds brings up a dialog offering to go ahead anyway.
- **Windows,** with the number of open windows: Minimise Window and Close Window, which act on the window last in use, then every window, the one last in use ticked and minimised ones in gray. Choosing a window brings it up, restoring it if it was minimised.
- **Edit, File and Settings:** the commands that the window last in use publishes in menus of those names (see "Application menus" above), with their shortcuts at the right. The panel adds its own items:
  - File ends with Close Window.
  - Settings ends with Desktop Settings, which starts the Settings program.
  - Edit says so when the window has nothing to edit, or when no window is in use.

  An open menu follows a change of window or of its menu. A minimised window counts as not in use.
- **The network,** left of the clock, with three bars:
  - all lit and the address shown when the computer has an IPv4 address;
  - one lit and "Connecting..." while the link is up and DHCP has not answered;
  - none lit and "Disconnected" (no link) or "No network" (no network card).

  Resting the pointer on it shows the card, the link, the address with its prefix, the gateway, the name server and the hardware address. The state is read every 2 seconds through `getifaddrs`'s system call, `cyk_net_get_info` (`<cykos/netinfo.h>`).
- **The clock** at the right; resting the pointer on it shows the date.

Press on a tab and drag to an item to choose it, or click the tab to leave the menu open and click an item. Menus open below the bar, under their tab. While a menu is open, moving over another tab opens it. The Super key on its own, or Ctrl+Esc, opens Home. In the menus:
- Up and Down move through the items, folders and power buttons.
- Right opens a folder, then goes into it; Left goes back to the folder, then closes it.
- Left and Right move along the power buttons, and elsewhere switch menus.
- Enter chooses or opens a folder; Escape closes the menu.

### Program metadata

A desktop program describes itself for the Home menu with one line at file scope, from `cykwin.h`:

```c
CYKWIN_APP("Chess", "Games", "");
CYKWIN_APP("Links", "Internet", "args=-g");          /* arguments the menu passes */
CYKWIN_APP("Media Player", "Multimedia", "needs=file"); /* only opens files: not in the menu */
```

The line puts an ELF note in a section of its own, `.cykos.app`, which is not loaded into memory (owner `CykOS`, type 1, text of `key=value` lines: `name`, `category`, `args`, `needs`). `cykwin_app_read(path)` reads it back, looking only at the ELF header, the section table and that section. A program built elsewhere can be given one with `objcopy --add-section`. When `makeext2.py` cuts the unloaded tail off a large program, it keeps this section, with a section table of its own.

The bar looks through every directory in `$PATH` each time Home opens. It reads a file again only if its time or size has changed, and shows each program once, by name, in its category's folder. Programs without a category are under Other. The categories in use are Accessories (Terminal, Files, Text Editor), Games (Chess, Cykis, Doom), Graphics (Image Viewer, Graphics Demo), Internet (Links, NetSurf, WebKit Browser), Multimedia (Media Player, opened from Files) and System (Settings).

### Programs

Each program is in `desktop/` and installed in `/usr/bin`. Each also puts its commands in the bar's Edit, File and Settings menus:
- Terminal: New Terminal, Copy, Paste.
- Files: Open, New Folder, Terminal Here, Up, Home Folder, Refresh, Delete, Type a Location.
- Text Editor: New, Open, Save, Undo, Cut, Copy, Paste, Select All.
- Image Viewer: Previous/Next Image, Fit to Window, Actual Size, Zoom In/Out.
- Settings: Apply.
- Cykis: New Game, Pause, Sound (ticked while on).
- Chess: New Game as White/Black, Undo Move, Flip Board, and the bot's strength (the one in use ticked).

The programs:
- **Terminal** (`cykterm [-g COLSxROWS] [-d DIR] [-e PROGRAM ARGS...]`): an xterm-compatible terminal (`TERM=xterm-256color`) on a pseudo-terminal, running `sh`.
  - It supports 16, 256 and 24-bit colour, the alternate screen and window titles.
  - Shift+PageUp/PageDown or the wheel scroll back through 1000 lines.
  - Dragging copies text; the middle button, Shift+Insert or Ctrl+Shift+V pastes.
  - CykShell drives the text console directly, so it cannot run in a terminal.
- **Files** (`cykfiles [DIR]`): a file manager. Double-click or Enter opens an item:
  - folders open in place;
  - images open in the image viewer;
  - video and sound files (MP4, MKV, WebM, MOV, AVI, MPEG, Ogg, MP3, FLAC, WAV, M4A, AAC, Opus) open in the media player, when the FFmpeg port is installed;
  - `.bin` programs run;
  - other files open in the text editor.

  Its toolbar has Up, Home, New folder, Delete (press twice) and Terminal, which opens a terminal in the folder shown.
- **Text Editor** (`cykedit [FILE]`): a UTF-8 editor with selection by mouse or Shift and the clipboard keys. Ctrl+Z undoes, Ctrl+S saves, and Ctrl+O and Ctrl+N open and start a file. Enter keeps the line's indentation. Closing with unsaved changes asks for a second press.
- **Image Viewer** (`cykview [IMAGE]`): shows PNG, JPEG, WebP and BMP images, fitted to the window or zoomed with the wheel or + and -. Left and Right go through the other images in the folder, and dragging moves a zoomed image.
- **Settings** (`cyksettings`): screen resolution, wallpaper (an image or a plain colour, applied at once), whether the desktop starts at login, and whether a terminal opens with it.
- **Graphics Demo** (`cykdemo`): an animated plasma, cube and balls, with the frame rate.
- **Doom** (`cykdoom`): DoomGeneric in a window that can be resized or maximised (see DoomGeneric in the top-level README).
- **Media Player** (`cykplay [-n] [-x] FILE|URL`, from the FFmpeg port, `ports/ffmpeg`): plays video and sound files, and HTTP or HTTPS URLs. Video is scaled into the window keeping its shape; sound goes to the HDA PCM stream, whose clock the pictures follow (without a sound device, or with `-n`, the wall clock). Space pauses (after the end, plays again), Left/Right seek 10 seconds and Down/Up 60, M mutes, F maximises, Escape or Q quits; `-x` quits at the end. A box in the corner shows the time while paused or ended; for sound alone the window shows the name and time.
- **Chess** (`cykchess`): chess against a bot. Drag a piece, or click it and then a square; the squares it can go to are marked, and a pawn reaching the last rank asks what it becomes. All the rules are kept: castling, en passant, promotion, check, checkmate, stalemate, threefold repetition, the fifty-move rule and insufficient material. The panel shows the moves in algebraic notation, with New: White and New: Black, Undo (the player's last move and the bot's reply), Flip Board, and the bot's strength (Easy, Medium, Hard: 0.3, 1 and 3 seconds a move). Keys: N new game, U or Backspace undo, F flip, Escape drops the piece. `cykchess -b` plays Black, `-l hard` sets the strength. The rules (`desktop/chess/chess.c`) and the bot (`search.c`: iterative-deepening alpha-beta with a quiescence search, a transposition table, null moves and material plus piece-square evaluation) are tested on the host by `python3 tests/test_chess.py` (perft counts from the standard positions). The bot thinks on its own thread. The pieces' bitmaps come from `make_pieces.py`; the board is drawn in the theme's blue-grays, with the last move tinted yellow and a king in check in red.
- **Cykis** (`cykiswin`): the falling-blocks game in a resizable window, each piece in its own colour, with hold, a five-piece queue, pause and high scores. Left/Right move, Up or X and Z or Ctrl turn, Down drops faster, Space drops at once, C or Shift holds, P or Escape pauses (as does switching to another window), M turns the sound off, F2 starts again, Q quits; after a game, Enter plays again and Up/Down choose the starting level (`apps/games/README.md`).
- **Web Browser** (`netsurf`): NetSurf, the browser in the Home menu (see `ports/netsurf/`).
- **Other browsers:** `cykbrowse URL` is the WPE WebKit browser, with tabs, find, zoom, bookmarks and history (see `ports/wpewebkit/README.md`). `links -g` is Links in graphics mode: with a desktop running it opens in a window, and on the text console it takes the whole screen; `-driver cykwin` or `-driver cykos` chooses one.

The terminal runs `sh` (`/usr/bin/sh.bin`), which shows the working directory in its prompt (or `$PS1`). These command-line programs are installed for it:
- `ls [-a] [-l] [-1]`, `cat`, `head` and `tail` `[-n N]`;
- `grep [-i] [-v] [-n] [-c] [-F] PATTERN`;
- `rm [-r] [-f]`, `mkdir [-p]`, `rmdir`;
- `sleep`, `date [+FORMAT]`, `uname [-a]`, `env` and `clear`;
- `cykclip` prints the desktop clipboard, `cykclip -s TEXT` sets it and `cykclip -i` sets it from standard input.

### Toolkit

Desktop programs are built on `cykui` (`#include <cykui.h>`, part of `libcykwin`), a small widget toolkit in the CykDE theme: rounded buttons that light up under the pointer (the focused one filled with the accent colour), checkboxes filled and ticked when checked, rounded fields and lists ringed in the accent colour while focused, selections in white on the accent colour, list icons as colour swatches, gray text for disabled controls, and slim scroll bars with a rounded thumb. It provides:
- **Widgets:** labels, group boxes, buttons, checkboxes, single-line text fields, lists with icons and a scrollbar, scrollbars, and canvases that the program draws and drives.
- **Layout:** a program places its widgets in a layout callback, which runs again whenever the window is resized.
- **Keyboard:** Tab moves between widgets.
- **Other services:** timers, the desktop clipboard in text fields (Ctrl+C, Ctrl+X, Ctrl+V), `ui_spawn` for starting other programs, and `ui_window_set_menu`, which publishes a window's bar menus and calls the program back with the chosen item's id.

`ui_run` serves all of a program's windows. To build a new desktop program in this tree, add it to `DESKTOP_PROGS` in the Makefile, with its directory in `DESKTOP_DIR_name`.
