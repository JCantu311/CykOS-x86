/* yes - writes a line over and over.
 *   yes [STRING...]
 * The line is the arguments joined by spaces, or "y". It stops when the
 * output cannot be written, as when the reader of a pipe ends ("yes | head"):
 * CykOS has no SIGPIPE to stop it. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char** argv) {
    static char buf[8192];
    size_t line = 0;
    if (argc < 2) {
        buf[0] = 'y';
        line = 1;
    } else {
        for (int i = 1; i < argc; i++) {
            size_t n = strlen(argv[i]);
            if (line + n + 2 > sizeof(buf)) {
                fputs("yes: arguments too long\n", stderr);
                return 1;
            }
            if (i > 1) buf[line++] = ' ';
            memcpy(buf + line, argv[i], n);
            line += n;
        }
    }
    buf[line++] = '\n';
    /* Fill the buffer with whole lines, so each write is large. */
    size_t len = line;
    while (len + line <= sizeof(buf)) {
        memcpy(buf + len, buf, line);
        len += line;
    }
    for (;;) {
        size_t done = 0;
        while (done < len) {
            ssize_t w = write(1, buf + done, len - done);
            if (w <= 0) return 0;
            done += (size_t)w;
        }
    }
}
