# NetSurf for CykOS

[NetSurf 3.11](https://www.netsurf-browser.org/), a web browser with its own
HTML/CSS layout engine, GPL-2.0 (the libraries are MIT). Source:
`third_party/netsurf-all-3.11`, the unmodified `netsurf-all-3.11.tar.gz` with
every NetSurf library (sha256
`4dea880ff3c2f698bfd62c982b259340f9abcd7f67e6c8eb2b32c61f71644b7b`; NetSurf
publishes no checksums or signatures for it).

Built by the main Makefile as `bin/NETSURF.BIN` (installed as
`/USR/BIN/NETSURF.BIN`, the desktop's "Web Browser"):

    netsurf [URL]                  open URL (default: the home page in Choices)
    netsurf -w 1000 -h 700 [URL]   another window size (desktop only)

- With the desktop running, NetSurf opens in a window of it.
- Without it (from the text console), NetSurf runs full screen: it switches
  the display to a graphics mode and reads the keyboard and mouse from
  `/dev/input`. Ctrl+Q quits; Ctrl+Alt+Backspace also quits.

Links stays the browser for the terminal (`links URL`).

## What it has

- Text drawn with FreeType 2.15 (`third_party/freetype-2.15.0`) in the DejaVu
  fonts (`third_party/dejavu-fonts-2.37`, installed in
  `/usr/share/fonts/dejavu`), anti-aliased and in every size and style a page
  asks for.
- JavaScript on QuickJS-ng 0.18 (`third_party/quickjs-ng-0.18.0`, ES2023:
  classes, arrow functions, `let`/`const`, template literals, destructuring,
  Promises, `async`/`await`, generators, Map/Set, Proxy, typed arrays,
  modern RegExp) instead of NetSurf's Duktape (ES5). NetSurf's bindings are
  unchanged: they talk to QuickJS through `js/duktape.c`, which implements
  the Duktape API on it.
- A fuller DOM (`js/dom.js`, run in every page before its own scripts):
  `querySelector(All)` with CSS3 selectors (and `:is`, `:where`, `:has`),
  `classList`, `dataset`, `style`, `innerHTML`/`outerHTML`/`innerText`,
  `insertAdjacentHTML`, `append`/`prepend`/`before`/`after`/`replaceWith`,
  event constructors, `MutationObserver`, `fetch()` and `XMLHttpRequest`,
  `localStorage`/`sessionStorage` (for the page's lifetime),
  `requestAnimationFrame`, `URL`, `TextEncoder`, `structuredClone`,
  `new Image()`/`Option()`/`Audio()`, a 2D canvas context that keeps its
  state but draws nothing, and more.
  The header comment of `dom.js` lists it all.
- Pages that change their DOM from script are laid out again: NetSurf
  normally builds its box tree once, and the patch rebuilds it (keeping form
  controls, their contents and loaded images) when scripts add, remove or
  change elements, text, classes or styles after the page has loaded.

## Build

`build.sh` runs NetSurf's own build system (the `netsurf-all` makefile with
`TARGET=framebuffer HOST=i686-cykos`), because NetSurf generates much of its
source at build time (perl and gperf tables in the libraries, JavaScript
bindings from WebIDL with nsgenbind, icons converted to C):

1. It copies the sources to `bin/netsurf/src` and applies `cykos.patch` there;
   the copy is made again when the patch changes, and otherwise the upstream
   makefiles rebuild only what changed. `surface_cykos.c`, `Makefile.config`,
   `js/duktape.c` and `js/duktape.h` are copied in when they differ, and
   NetSurf's `polyfill.js` is replaced by itself followed by `js/dom.js`.
2. `i686-cykos-gcc` and `-ar` (in `bin/netsurf/tools`) wrap
   `toolchain/i686-cykos-gcc`. Empty `libm.a` and `libiconv.a` answer `-lm`
   and `-liconv`, which are part of the CykOS libc.
3. pkg-config sees only the generated files in `bin/netsurf/pkgconfig`, for
   the libraries the main Makefile builds: curl (HTTP and HTTPS through
   wolfSSL), libpng, libjpeg, libwebp, zlib, Expat, FreeType and libcykwin.
   QuickJS (`bin/libquickjs.a`) is linked through `Makefile.config`.
4. gperf is built for the build machine from `third_party/gperf-3.3` when it
   is not installed (libhubbub needs it).

The output of a build from the main Makefile is in `bin/netsurf-build.log`.
The resources (`Messages`, stylesheets, `Choices`) are collected in
`bin/netsurf/res` and installed in `/usr/share/netsurf`.

To change a patched NetSurf file, edit it in `bin/netsurf/src`, then make the
patch again: for each file the patch lists, `diff -u` the copy in
`third_party/netsurf-all-3.11` (as `a/PATH`) against the edited one (as
`b/PATH`), and rebuild. The work tree is copied again from the pristine
sources whenever the patch changes, so edits that are not in the patch are
lost.

## Files

- `surface_cykos.c` - the libnsfb surface `cykos`. NetSurf draws into a 32-bit
  back buffer; the changed area is copied to the window (through libcykwin)
  or to the screen (through libcykgfx) when NetSurf next waits for input. Keys
  are translated from Linux key codes to libnsfb's. In a window the window
  server draws the pointer, in the shape the frontend names through the
  surface parameter `pointer=NAME`; full screen, the surface draws it.
- `js/duktape.c`, `js/duktape.h` - the Duktape API on QuickJS-ng: Duktape's
  value stack, threads (one QuickJS realm per document), hidden properties
  (private symbols), finalizers and error handling. The mapping is explained
  at the top of `duktape.c`.
- `js/dom.js` - the DOM implemented in JavaScript on NetSurf's core bindings.
- `cykos.patch` - the changes to the NetSurf sources:
  - libnsfb: the `cykos` surface type, built when the `cykwin` pkg-config
    package exists.
  - libdom: keeps an element's cached class list in step with its `class`
    attribute.
  - html content handler: rebuilds the box tree after DOM changes (with
    css `select.c` dropping libcss's per-node data, and `object.c` reusing
    the old tree's images); text areas know their element, so scripts see
    what was typed; a click a script cancels (`preventDefault()`) does not
    follow the link or submit the form.
  - `dukky.c`: per-realm prototypes (QuickJS gives each thread its own
    built-ins) and the native `__cykosFetch`/`__cykosFetchAbort` behind
    `fetch()` and `XMLHttpRequest`, which load through NetSurf's cache.
  - `generics.js`: array-like proxies accept string keys, as Proxy traps get.
  - framebuffer frontend: links libcykwin; names the pointer shape for the
    surface; corrected shifted keys of the US layout; Delete, and only
    printable characters, in the URL bar.
  - `utils/config.h`: on CykOS there is no `<regex.h>` (NetSurf's stand-in is
    used), no `dirfd`/`fstatat`/`unlinkat`, and `strchrnul` exists.
- `Makefile.config` - build options: the `cykos` surface, FreeType with the
  DejaVu fonts, QuickJS through the Duktape bindings, no OpenSSL-specific
  code (certificate details), resources in `/usr/share/netsurf`.
- `Choices` - default options: home page, window size, JavaScript on, the CA
  bundle `/ETC/SSL/CA-CERTIFICATES.CRT`.

## Limits

- Typing uses a US keyboard layout (the frontend maps keys to characters).
- Scripts cannot see the layout: element sizes and positions
  (`getBoundingClientRect`, `offsetWidth`, ...) are zero, and
  `getComputedStyle` reports only inline styles.
- `fetch()`/`XMLHttpRequest` support GET, HEAD and POST with a text or
  URL-encoded body; custom request headers are not sent. Reading another
  origin's response needs CORS approval.
- No ES modules: `<script type="module">` is skipped, so pages run their
  `nomodule` fallback (as in browsers without modules).
- No `<canvas>` drawing (only ImageData access), WebGL, WebSockets, Web Workers, or storage that outlives the page.
- NetSurf's layout engine has flexbox but no CSS grid, so some modern sites
  lay out imperfectly.
