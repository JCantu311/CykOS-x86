# WPE WebKit for CykOS

Goal: a modern web engine on CykOS. WPE WebKit was chosen over Chromium
because it builds with GCC and CMake, still supports 32-bit x86, needs no
Rust, and its JavaScript engine has a portable interpreter that works
without a JIT.

Source: `wpewebkit-2.54.4.tar.xz` from wpewebkit.org (sha256 in
`build.sh`), downloaded into `~/.cache/cykos-ports/dl` by `ports/lib.sh`.

## Status

| Stage | State |
|---|---|
| ICU 79.1 (`ports/icu`) | done; full data as a file, `/usr/share/icu/79.1/icudt79l.dat` (33 MB) |
| JavaScriptCore + `jsc` shell (`build.sh jsc`) | done; runs in CykOS |
| GLib, HarfBuzz, fontconfig, libxml2, SQLite and base graphics libraries | staged in `toolchain/ports-root/usr` |
| libpsl 0.21.5, nghttp2 1.65.0, OpenSSL 3.4.1 and libsoup 3.6.5 | built and staged |
| glib-networking OpenSSL module | built and staged as a loadable GIO module; CykOS GCC keeps static executables as its default and honors `-shared` |
| Mesa 24.3.4 softpipe, surfaceless EGL and GLES2 | done; `EGLTEST.BIN` loads `libEGL.so.1` with `dlopen`, clears an FBO and reads it back in QEMU |
| libepoxy 1.5.10 | built and staged |
| libgpg-error, libgcrypt, libtasn1, libxkbcommon, libxslt | built and staged |
| libwpe 1.16.2 | static `libwpe-1.0.a` with the xkbcommon input helpers; WebKit no longer uses it (legacy API off) |
| WebCore and WebKit | done; shared library `libWPEWebKit-2.0.so.1` (125 MB), with `WPEWebProcess` and `WPENetworkProcess` (1.2 MB each) in `/usr/libexec/wpe-webkit-2.0` (see "How WebKit is configured") |
| CykOS WPE platform (`platform-cykos/`) | done; `cykbrowse` renders a local page with CSS (gradients, rounded corners, DejaVu fonts found through fontconfig) and JavaScript in a cykws window, and the page title reaches the window title (QEMU, 2026-12-09) |
| Kernel signal delivery | done; the nested WTF suspend/resume case passes (THREADTEST) |
| `eventfd` and `epoll` | done in the kernel and libc; GLib 2.84.0 was configured before they existed and still uses `poll` |

`jsc` runs `tests/jstest.js` with 0 failures. The test covers classes,
generators, BigInt, Unicode regular expressions, Intl (number, date,
collation, segmentation through ICU), WeakRef, typed arrays, ES2023
methods and async ordering. The interpreter runs about 12 million simple
loop iterations per second under KVM.

## Building

    make cross-toolchain              # once
    ports/icu/build.sh
    ports/wpewebkit/build.sh jsc
    ports/build-all.sh                # every dependency, in order
    ports/wpewebkit/build.sh webkit   # WebCore, WebKit, the CykOS platform, cykbrowse
    make                              # the image gets jsc, cykbrowse and the WebKit helpers

`build.sh browser` relinks only `cykbrowse`.

Then, in CykOS: `jsc file.js` or `jsc -e 'print(1+1)'`.

## How JavaScriptCore is configured

- The `JSCOnly` port is used, with a static `libJavaScriptCore.a` and the
  generic event loop.
- WebKit's defaults for 32-bit x86 apply: the C loop interpreter (no JIT,
  no WebAssembly, no sampling profiler) and the system allocator.
- The code is built with frame pointers, so with `CYKOS_BACKTRACE=1` an
  `abort()` prints return addresses. On the build machine,
  `i686-cykos-addr2line -f -C -e ~/.cache/cykos-ports/build/jsc-build/bin/jsc ADDR...`
  turns them into function names.

## Patches (`patches/`)

- `0001`: libpas keeps its pointer pair in a 64-bit integer when the
  compiler has no 128-bit type (GCC on 32-bit x86). Upstream only covers
  Clang and 32-bit ARM there.
- `0002`: `OS(CYKOS)` in WTF. CykOS gets the memory status used by
  Linux and FreeBSD, read through `sysinfo()`. CykOS reports system-wide
  memory in use, not per-process use.

- `0003`: the CykOS WPE platform. It adds the `ENABLE_WPE_PLATFORM_CYKOS`
  option and builds `Source/WebKit/WPEPlatform/wpe/cykos`, which
  `build.sh` copies from `platform-cykos/`. It also makes WTF use the
  generic memory-footprint code on systems that are not Linux; WPE
  otherwise assumes Linux. When the target is CykOS, WebKit is built as
  a static library (see below), and pages are painted on the CPU: the
  WPE preferences turn hardware acceleration and compositing off (WPE's
  compositor always uses GL), and the web process never asks for
  accelerated image buffers. CykOS has no GPU, and Skia could not create
  its GPU context on Mesa's softpipe GLES 2.
- `0004`: build fixes found while compiling for CykOS:
  - bundled xdgmime: two of its globals are renamed, because they clash
    with the copy inside static libgio;
  - GStreamer libraries are only linked when `USE_GSTREAMER` is on. Without
    this, a `-NOTFOUND` value made CMake drop every public WebKit library;
  - the `NowPlayingInfo` IPC serializer matches the struct's layout when
    fullscreen video is off;
  - `DRM_FORMAT_XRGB8888` gets a fallback value when there are no DRM
    headers;
  - a static WebKit archive carries the objects of WTF, JavaScriptCore,
    bmalloc, WebCore and the JavaScriptCore interpreter, which CMake
    otherwise links only into a shared WebKit.
- `0005`: every WebKit process registers glib-networking's OpenSSL TLS
  backend (`Source/WebKit/Shared/glib/CykOSTLSBackend.h`), which is linked
  into WebKit. GIO loads its modules with `dlopen`, which cannot add one to
  a static program. The network process needs it for HTTPS connections;
  the UI and web processes for the certificates (`GTlsCertificate`) passed
  between processes, so `webkit_web_view_get_tls_info` gives the page's
  certificate. The UI process registers it when its first
  `WebKitWebContext` is made. Certificates are checked against
  `/etc/ssl/ca-certificates.crt` (OpenSSL reads `SSL_CERT_FILE`, which the
  shell sets).
- `0006`: view transitions (`document.startViewTransition()` and
  cross-document `@view-transition`) are skipped when accelerated
  compositing is off. A view transition switches the page to compositing
  mode, and the non-composited renderer that CykOS uses aborts when it is
  asked for graphics layers, which ended the web process on any page using
  them (YouTube's watch pages). A skipped transition still runs the page's
  update callback, so the page changes without the animation, as the
  specification does for hidden documents.

## How WebKit is configured

`build.sh webkit` turns off what needs libraries CykOS does not have, or
that a first version does not need: GObject introspection and
documentation, media (GStreamer: video, Web Audio, WebRTC, media
recording and streams, encrypted media), speech synthesis, spell
checking, gamepads, WebXR, WebDriver, accessibility (ATK), JPEG XL, AVIF,
WOFF2, colour management (LCMS), hyphenation, journald, libbacktrace,
sysprof and the DRM, headless and Wayland platforms. JIT and
WebAssembly stay off, as for `jsc`. `unifdef`, a build-time tool, is
compiled for the host from WebKit's bundled copy.

The legacy libwpe API is off (`ENABLE_WPE_LEGACY_API=OFF`); only the
WPEPlatform API is used.

**Shared WebKit.** CMake builds WebKit as a static archive
(`libWPEWebKit-2.0.a`) and its programs statically. `build.sh shared`
(run at the end of `build.sh webkit`) then links the archive, the CykOS
window libraries and WebKit's static dependencies (`pkg-config --static`,
without `-lEGL`, because libepoxy opens Mesa's EGL with `dlopen`) into one
shared library, `libWPEWebKit-2.0.so.1`, and links the web process, the
network process, the injected bundle and `cykbrowse` again against it
(`-specs=cykos-dynamic.specs`, see `toolchain/cykos-dynamic.specs`). The
library leaves libc, libstdc++ and the unwinder to the program that loads
it, so there is one of each in a process. The kernel loads the library
(`DT_NEEDED`) and links the program: 125 MB for the library (158 MB until
ICU's data became a separate file) and 1.2 MB a program, against 135-142 MB
for each static program before (2026-12-10). The library's read-only pages
come from the kernel's file cache, so the processes share them; only the
writable data and the pages relocations change are private. Unstripped copies are in
`~/.cache/cykos-ports/build/webkit-build/shared` (for `addr2line`).
`libPAL.a`, `libSkia.a` and `libxdgmime.a`, which CMake does not
install, are copied to `usr/lib/wpe-webkit-2.0/static` for programs that
embed WebKit statically.

**cykbrowse** (`browser/cykbrowse.c`) is a small browser: one cykws
window on the CykOS platform with a tab strip (a WebKit view per tab, a
close box on each, `+` for a new one) and a toolbar with back, forward,
reload (stop while loading), an address field, a bookmark star and a load
progress line, all drawn in the CykDE theme (see "Design" in `desktop/README.md`). Keys: Ctrl+L or F6 edit the address (Enter goes, Escape gives up;
without a scheme it gets `https://`, or `file://` for a path; in the field
Ctrl+A, Ctrl+C, Ctrl+X and Ctrl+V work with the desktop clipboard),
Alt+Left and Alt+Right go back and forward, F5 or Ctrl+R reloads, Ctrl+S
saves the page. In the page, text is selected with the mouse (double click
for a word) and Ctrl+C / Ctrl+V copy and paste through the desktop
clipboard. What WebKit cannot show, and attachments, are downloaded into
`~/Downloads` under the name the server suggests (`name (2).ext` and so on
when it is taken); the toolbar shows the progress at its right end.
Tabs: Ctrl+T opens one, Ctrl+W closes it, Ctrl+Tab / Ctrl+Shift+Tab (or
Ctrl+Page Down / Up) and Ctrl+1..9 switch; links with `target="_blank"`
and `window.open` open tabs, and a middle click or Ctrl+click on a link
opens it in a tab behind. Ctrl+F finds in the page as you type (Enter or
F3 for the next match, Shift for the previous, the count in the field).
Ctrl+= and Ctrl+- zoom, Ctrl+0 resets (per tab). Ctrl+D or the star
bookmarks the page; Ctrl+B and Ctrl+H show the pages `cykbrowse:bookmarks`
and `cykbrowse:history` (a custom URI scheme; the data is in
`~/.config/cykbrowse/bookmarks` and `history`, one tab-separated line per
entry). `cykbrowse URL...` opens a tab for each URL; progress, the title,
the certificate of an https page, downloads, tab switches, find results
and zoom are printed to its terminal.

## The CykOS WPE platform

`platform-cykos/` implements the WPEPlatform API on top of `libcykwin`:
- **Display:** connects to cykws. Its socket is watched in the GLib main
  loop. It offers no EGL display, so WebKit renders with the CPU into
  shared-memory buffers.
- **Toplevel:** one cykws window. It handles title, resize and
  maximise/minimise. Fullscreen maps to maximise. A program can reserve a
  strip at the top of the window for its own toolbar
  (`wpe_toplevel_cykos_set_chrome`, `wpe_toplevel_cykos_redraw_chrome` in
  `WPEToplevelCykOS.h`): it draws the strip with libcykgfx, gets every key
  first and the pointer events inside the strip, and the web view takes
  the rest of the window. A toplevel can hold several views (tabs): the
  last mapped one gets the input and its frames are shown; a program hides
  the others with `wpe_view_set_visible`. A hidden view's latest frame is
  kept (and the shown one's saved when it is hidden), so switching shows
  the page at once.
- **View:** copies each frame (premultiplied ARGB, the libcykgfx layout)
  into the window and presents it. Buffers are reported rendered and
  released at most 60 times a second.
- **Input:** keys are CykOS key codes, which follow evdev numbering, so
  XKB keycode = code + 8. The keyval comes from the code point the layout
  produced, or from a built-in US keymap for keys that type nothing (CykOS
  ships no XKB data). Pointer, button (with click counting), wheel, focus,
  configure and close events are forwarded. Typing into a form, clicking a
  link and wheel scrolling were checked in QEMU (2026-12-09).
- **Clipboard:** cykws's clipboard, shared with every program
  (`cykwin_clipboard_set`/`get`). The display's `WPEClipboard` sends what
  WebKit copies to cykws, reads text from it when WebKit pastes, and hears
  of other programs' copies through `CLIPBOARD_CHANGED`. Text only.

To work on WebKit itself, keep a git copy of the tree (`git init` and
commit the unpacked release), edit it, and save `git diff` as patches here.

## What CykOS gained along the way

These are general improvements, not tailored to WebKit:
- **Kernel:**
  - `mprotect` (syscall 125, as on Linux i386) and `madvise` (219);
  - `SYS_MEMINFO` (243);
  - `/dev/random` and `/dev/urandom`;
  - linker-script headers: `__ehdr_start`, a read/execute text segment
    and a read/write data segment;
  - POSIX record locks (`fcntl` `F_GETLK`, `F_SETLK`, `F_SETLKW`,
    `src/kernel/filelock.c`), which SQLite needs: libsoup's cookie and HSTS
    databases failed with "disk I/O error" without them; `flock` as well;
  - shared file offsets: descriptors copied by `dup` or `fork` share one
    offset, so WebKit's processes no longer overwrite each other's output
    in a shared log;
  - periodic write-back: data written to files that stay open reaches the
    disk within about 5 seconds (WebKit's helper processes keep their copy
    of standard output open), and a `sync` command.
- **libc:**
  - memory: `mprotect`, `madvise`, `posix_madvise`, `mincore`, `msync`
    and `mlock`; `mmap` now honours `prot`;
  - system information: `sysinfo()` and `_SC_PHYS_PAGES`;
  - program headers: `<elf.h>`, `<link.h>`, `dl_iterate_phdr` and
    `dladdr`;
  - kernel-backed signals: `<sys/ucontext.h>`, `siginfo_t`, `sa_sigaction`,
    masks, `sigsuspend` and `pthread_kill`, including WTF's nested
    suspend/resume pattern on a blocked worker; `SA_RESTART` behavior,
    alternate stacks, synchronous fault signals and floating-point context
    save/restore are not implemented;
  - `<fenv.h>`;
  - POSIX locale objects: `newlocale`, `uselocale`, `duplocale`,
    `freelocale` and `nl_langinfo_l`, with a per-thread locale (Skia);
  - `sigaction` uses `sa_restorer` only with `SA_RESTORER`, as on Linux:
    programs leave that field uninitialized, and the kernel rejected the
    garbage (WTF's start-up aborted);
  - `SOMAXCONN` is 4096 (Linux's value; the kernel clamps the backlog). At
    8 it was below GLib's default backlog of 10, so GSocket's
    `listen-backlog` property failed to register;
  - `nanosleep` and `timegm` divide in 32 bits, so programs linked without
    libgcc can use them.
- **Build:** the ports infrastructure (`ports/lib.sh`,
  `toolchain/cykos.cmake` and `toolchain/ports-root`).

## Running it

In CykOS, from the desktop's terminal or as a cykws session:

    cykbrowse file:///home/user/page.html
    cykws -e /usr/bin/cykbrowse https://example.org/

`cykbrowse` prints `loading`, `loaded`, `failed`, `title`, `certificate`,
download, `tab`, `found`, `zoom` and `bookmarked` lines on its standard output. The web and network processes start from
`/usr/libexec/wpe-webkit-2.0`. Each loads `/usr/lib/libWPEWebKit-2.0.so.1`
(125 MB) and maps ICU's data file; start-up takes a few seconds under KVM.

Known messages that do not matter: "Overriding existing handler for
signal 10" (GLib's and WTF's handlers) and the missing `timedate1` D-Bus
service. The web process loads the injected bundle
(`/usr/lib/wpe-webkit-2.0/injected-bundle`, linked against the shared
WebKit) since 2026-12-10.

## Next steps

1. **Browse the web:** done (2026-12-10). HTTPS pages load with their
   certificate in every process; Wikipedia and GitHub pages render fully
   (styles, web fonts, SVG and images, GitHub's scripts) in under a minute
   under KVM; text selection, the clipboard and downloads work. GitHub's
   page used to crash the web process: with no fontconfig configuration
   (conf.d) in the image no font matched a generic family, and WebKit's
   last-resort font at size 0 then collided with its font cache's empty
   key (a release assert). Text in scripts DejaVu lacks used to show as
   empty boxes; `ports/fonts/build.sh` now installs Noto fallback fonts
   for Chinese, Japanese and Korean (Noto Sans CJK SC, regular and bold),
   Devanagari, Bengali, Tamil and Thai, and Noto Color Emoji, about 60 MB
   in `/usr/share/fonts/noto` (2026-12-11). Possible next steps: memory use with several
   heavy pages, and speed (the C loop interpreter, CPU painting).
2. **Browser window:** done (toolbar 2026-12-09; tabs, find in page,
   zoom, bookmarks and history 2026-12-10). Possible additions: more
   windows, a history search or completion in the address field, editing
   bookmarks, session restore.
   The window fits the screen: cykws asks a new window that would not fit
   with its frame to shrink, and the platform follows that CONFIGURE.
3. **Smaller programs:** done (2026-12-10): WebKit is one shared library
   (125 MB) and its programs are 1.2 MB each; the image shrank from 1 GiB to
   768 MB. The library's read-only pages are shared between processes
   through the kernel's file cache, and ICU's data is a file
   (`/usr/share/icu/79.1/icudt79l.dat`) that `jsc` and WebKit map.
4. **Regressions:** the QEMU suite (`tests/qemu/run_regressions.py`)
   passes 14/14 on the image with WebKit (2026-12-10), and so does HTTPS
   `git clone` (`--net`). `tests/qemu/test_cykbrowse.py` checks a local
   page, input (typing, a link click, scrolling), the toolbar (address
   entry, back and forward by key and by mouse), the clipboard (paste from
   and copy to `cykclip`), selecting a word with a double click, downloads
   (Ctrl+S and a file WebKit cannot show), tabs (a `target="_blank"`
   link, Ctrl+T, Ctrl+1, Ctrl+W, Ctrl+Tab), find and zoom, bookmarks and
   history and, with `--net`,
   https://example.com/, a Wikipedia article and a GitHub repository page.
