/* termtest - checks and demonstrates the CykShell terminal.
 *
 *   termtest [-v]     self-checks (-v lists passes too): window size, termios get/set, raw mode
 *                     with VMIN/VTIME, O_NONBLOCK, and escape-sequence cursor
 *                     handling verified through cursor position reports
 *   termtest keys     shows the bytes each key sends (raw mode; q quits)
 *   termtest mouse    shows xterm mouse reports (SGR 1006, via select(); q quits)
 *   termtest demo     colours, line drawing and UTF-8 text
 *
 * Uses the libc termios.h / sys/ioctl.h interfaces. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>

#include <termios.h>
#include <sys/ioctl.h>
#include <sys/select.h>

static int g_fail;
static int g_total;
static int g_verbose;
/* Results are collected and printed at the end: printing while the cursor
 * tests run would move the cursor under test. */
static char g_results[4096];
static int g_results_len;

static void check(const char* name, int ok, const char* detail) {
    g_total++;
    if ((!ok || g_verbose) && g_results_len < (int)sizeof(g_results) - 1)
        g_results_len += snprintf(g_results + g_results_len, sizeof(g_results) - (size_t)g_results_len,
                                  "%s %s%s%s\n", ok ? "PASS" : "FAIL", name,
                                  ok || !detail ? "" : ": ", ok || !detail ? "" : detail);
    if (!ok) g_fail++;
}

static void put(const char* s) {
    write(1, s, strlen(s));
}

static int set_raw(const struct termios* base, int vmin, int vtime) {
    struct termios raw = *base;
    cfmakeraw(&raw);
    raw.c_oflag |= OPOST; /* keep newline translation for the checks */
    raw.c_cc[VMIN] = (cc_t)vmin;
    raw.c_cc[VTIME] = (cc_t)vtime;
    return tcsetattr(0, TCSAFLUSH, &raw);
}

/* Sends CSI 6n and parses the ESC [ row ; col R reply (raw mode). */
static int cursor_position(int* row, int* col) {
    char reply[32];
    int len = 0;
    put("\x1b[6n");
    while (len < (int)sizeof(reply) - 1) {
        int n = read(0, reply + len, 1);
        if (n <= 0) break;
        len += n;
        if (reply[len - 1] == 'R') break;
    }
    reply[len] = 0;
    return (len >= 6 && sscanf(reply, "\x1b[%d;%dR", row, col) == 2) ? 0 : -1;
}

static char g_pos[48];

static int expect_cursor(const char* sequence, int want_row, int want_col) {
    int row = 0, col = 0;
    put(sequence);
    if (cursor_position(&row, &col) != 0) { snprintf(g_pos, sizeof(g_pos), "no reply"); return 0; }
    snprintf(g_pos, sizeof(g_pos), "at %d;%d, want %d;%d", row, col, want_row, want_col);
    return row == want_row && col == want_col;
}

static int run_checks(void) {
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    int r = ioctl(1, TIOCGWINSZ, &ws);
    check("TIOCGWINSZ", r == 0 && ws.ws_col >= 80 && ws.ws_row >= 25, "unexpected size");

    struct termios orig;
    r = tcgetattr(0, &orig);
    check("TCGETS cooked defaults", r == 0 && (orig.c_lflag & (ICANON | ECHO | ISIG)) == (ICANON | ECHO | ISIG) &&
          (orig.c_oflag & OPOST) && orig.c_cc[VMIN] == 1, NULL);
    check("tcgetattr on a closed fd: EBADF", tcgetattr(7, &orig) < 0 && errno == EBADF, NULL);
    {
        int fd = open("/USR/BIN/TESTS/TERMTEST.BIN", O_RDONLY);
        errno = 0;
        int bad = fd >= 0 ? tcgetattr(fd, &orig) : 0;
        check("tcgetattr on a file: ENOTTY", fd >= 0 && bad < 0 && errno == ENOTTY, NULL);
        errno = 0;
        check("isatty on a file is 0 (ENOTTY)", fd >= 0 && isatty(fd) == 0 && errno == ENOTTY, NULL);
        errno = 0;
        check("isatty on a closed fd is 0 (EBADF)", isatty(9) == 0 && errno == EBADF, NULL);
        if (fd >= 0) close(fd);
    }
    tcgetattr(0, &orig);
    check("isatty(0)", isatty(0) == 1, NULL);

    /* Raw mode, poll-style read: VMIN=0 VTIME=0 returns at once. */
    r = set_raw(&orig, 0, 0);
    char c;
    int n = read(0, &c, 1);
    check("raw VMIN=0 VTIME=0 read returns 0", r == 0 && n == 0, NULL);

    /* VMIN=0 VTIME=2: waits about 200 ms. */
    set_raw(&orig, 0, 2);
    unsigned long t0 = (unsigned long)clock();
    n = read(0, &c, 1);
    unsigned long waited = ((unsigned long)clock() - t0) * 1000ul / CLOCKS_PER_SEC;
    char detail[64];
    snprintf(detail, sizeof(detail), "n=%d waited=%lums", n, waited);
    check("raw VTIME timeout", n == 0 && waited >= 150 && waited < 1000, detail);

    /* Cursor reports verify the escape-sequence interpreter. */
    set_raw(&orig, 1, 0);
    check("CUP + DSR", expect_cursor("\x1b[5;10H", 5, 10), NULL);
    check("CUU/CUF", expect_cursor("\x1b[2A\x1b[3C", 3, 13), g_pos);
    check("CUB clamps at column 1", expect_cursor("\x1b[200D", 3, 1), g_pos);
    check("CHA + VPA", expect_cursor("\x1b[40G\x1b[7d", 7, 40), g_pos);
    check("save/restore cursor", expect_cursor("\x1b[s\x1b[1;1H\x1b[u", 7, 40), NULL);
    check("tab stops", expect_cursor("\x1b[7;1H\tx\t", 7, 17), NULL);
    check("pending wrap at last column", expect_cursor("\x1b[8;79Hab", 8, 80), NULL);
    check("autowrap on next glyph", expect_cursor("c", 9, 2), g_pos);
    check("UTF-8 counts as one cell", expect_cursor("\x1b[10;1H\xe2\x94\x80\xc3\xa9", 10, 3), NULL);
    check("CR LF in OPOST", expect_cursor("\x1b[10;5H\n", 11, 1), NULL);
    {
        struct termios noopost;
        tcgetattr(0, &noopost);
        noopost.c_oflag &= ~OPOST;
        tcsetattr(0, TCSANOW, &noopost);
        check("LF without OPOST keeps column", expect_cursor("\x1b[11;5H\n", 12, 5), NULL);
        noopost.c_oflag |= OPOST;
        tcsetattr(0, TCSANOW, &noopost);
    }
    check("scroll region homes cursor", expect_cursor("\x1b[3;20r", 1, 1), NULL);
    check("CUD stops at bottom margin", expect_cursor("\x1b[5;1H\x1b[50B", 20, 1), NULL);
    put("\x1b[r");
    put("\x1b[13;1H\x1b[J");

    int avail = -1;
    r = ioctl(0, FIONREAD, &avail);
    check("FIONREAD", r == 0 && avail == 0, NULL);

    /* O_NONBLOCK on stdin in canonical mode: no complete line -> EAGAIN. */
    tcsetattr(0, TCSAFLUSH, &orig);
    int fl = fcntl(0, F_GETFL);
    fcntl(0, F_SETFL, fl | O_NONBLOCK);
    errno = 0;
    n = read(0, &c, 1);
    check("O_NONBLOCK read gives EAGAIN", n < 0 && errno == EAGAIN, NULL);
    fcntl(0, F_SETFL, fl);

    int on = 1, off = 0;
    ioctl(0, FIONBIO, &on);
    errno = 0;
    n = read(0, &c, 1);
    check("FIONBIO makes stdin non-blocking", n < 0 && errno == EAGAIN, NULL);
    ioctl(0, FIONBIO, &off);
    check("FIONBIO off clears O_NONBLOCK", (fcntl(0, F_GETFL) & O_NONBLOCK) == 0, NULL);
    check("tcflush/tcdrain", tcflush(0, TCIFLUSH) == 0 && tcdrain(1) == 0, NULL);
    {
        struct termios sp = orig;
        check("cfsetospeed/cfgetospeed", cfsetospeed(&sp, B115200) == 0 &&
              cfgetospeed(&sp) == B115200 && cfgetispeed(&sp) == B115200, NULL);
    }
    check("tcsetattr rejects bad action", tcsetattr(0, 99, &orig) < 0 && errno == EINVAL, NULL);

    struct termios after;
    tcgetattr(0, &after);
    check("termios restored", memcmp(&after, &orig, sizeof(orig)) == 0, NULL);

    put("\x1b[2J\x1b[H");
    fputs(g_results, stdout);
    printf("%s: %d of %d checks passed\n", g_fail ? "FAILED" : "ALL PASSED", g_total - g_fail, g_total);
    return g_fail ? 1 : 0;
}

static void show_keys(void) {
    struct termios orig;
    tcgetattr(0, &orig);
    set_raw(&orig, 1, 0);
    put("Press keys to see the bytes they send; 'q' quits.\r\n");
    for (;;) {
        unsigned char buf[32];
        int n = read(0, buf, sizeof(buf));
        if (n <= 0) break;
        char line[160];
        int len = 0;
        for (int i = 0; i < n && len < (int)sizeof(line) - 8; i++) {
            unsigned char b = buf[i];
            if (b == 0x1B) len += snprintf(line + len, sizeof(line) - len, "ESC ");
            else if (b < 0x20) len += snprintf(line + len, sizeof(line) - len, "^%c ", b + 0x40);
            else if (b == 0x7F) len += snprintf(line + len, sizeof(line) - len, "DEL ");
            else len += snprintf(line + len, sizeof(line) - len, "%c ", b);
        }
        len += snprintf(line + len, sizeof(line) - len, "\r\n");
        write(1, line, len);
        if (n == 1 && buf[0] == 'q') break;
    }
    tcsetattr(0, TCSAFLUSH, &orig);
}

static void show_mouse(void) {
    struct termios orig;
    tcgetattr(0, &orig);
    set_raw(&orig, 1, 0);
    put("\x1b[?1002h\x1b[?1006hClick, drag or scroll; 'q' quits.\r\n");
    for (;;) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(0, &rd);
        struct timeval tv = { 5, 0 };
        int s = select(1, &rd, NULL, NULL, &tv);
        if (s == 0) { put("(no input for 5 s)\r\n"); continue; }
        if (s < 0) break;
        unsigned char buf[64];
        int n = read(0, buf, sizeof(buf) - 1);
        if (n <= 0) break;
        if (n == 1 && buf[0] == 'q') break;
        buf[n] = 0;
        char line[160];
        int len = snprintf(line, sizeof(line), "%d bytes:", n);
        for (int i = 0; i < n && len < (int)sizeof(line) - 8; i++)
            len += snprintf(line + len, sizeof(line) - len, buf[i] == 0x1B ? " ESC" : "%c", buf[i]);
        len += snprintf(line + len, sizeof(line) - len, "\r\n");
        write(1, line, len);
    }
    put("\x1b[?1006l\x1b[?1002l");
    tcsetattr(0, TCSAFLUSH, &orig);
}

static void demo(void) {
    put("\x1b[1mColours:\x1b[0m\n");
    for (int i = 0; i < 8; i++) {
        char s[48];
        snprintf(s, sizeof(s), "\x1b[%dm %d \x1b[0m\x1b[%dm %d \x1b[0m", 30 + i, i, 90 + i, i + 8);
        put(s);
    }
    put("\n");
    for (int i = 0; i < 8; i++) {
        char s[32];
        snprintf(s, sizeof(s), "\x1b[%d;30m  %d  ", 40 + i, i);
        put(s);
    }
    put("\x1b[0m \x1b[7m reverse \x1b[0m\n");
    put("UTF-8: \xe2\x94\x8c\xe2\x94\x80\xe2\x94\x80\xe2\x94\x90 caf\xc3\xa9 \xc2\xbd \xe2\x96\x91\xe2\x96\x92\xe2\x96\x93\xe2\x96\x88\n");
    put("       \xe2\x94\x94\xe2\x94\x80\xe2\x94\x80\xe2\x94\x98\n");
    put("DEC graphics: \x1b(0lqqk x  x mqqj\x1b(B\n");
    put("\x1b[31merror-coloured\x1b[0m text, then \x1b[1;32mbold green\x1b[0m.\n");
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "keys") == 0) { show_keys(); return 0; }
    if (argc > 1 && strcmp(argv[1], "mouse") == 0) { show_mouse(); return 0; }
    if (argc > 1 && strcmp(argv[1], "demo") == 0) { demo(); return 0; }
    g_verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    return run_checks();
}
