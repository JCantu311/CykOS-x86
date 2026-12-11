/* cykclip - the desktop clipboard from the command line.
 *
 *     cykclip              print the clipboard's text
 *     cykclip -s TEXT      put TEXT on the clipboard
 *     cykclip -i           put what is read from standard input on it
 *
 * Needs a running window server (cykws), which keeps the clipboard. */
#include <cykwin.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int usage(void) {
    fprintf(stderr, "usage: cykclip [-s TEXT | -i]\n");
    return 2;
}

/* All of standard input, in a growing buffer. */
static char* read_input(size_t* length) {
    size_t cap = 4096, len = 0;
    char* buf = (char*)malloc(cap);
    while (buf) {
        if (len == cap) {
            char* bigger = (char*)realloc(buf, cap * 2);
            if (!bigger) break;
            buf = bigger;
            cap *= 2;
        }
        ssize_t n = read(STDIN_FILENO, buf + len, cap - len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            *length = len;
            return buf;
        }
        len += (size_t)n;
    }
    free(buf);
    return 0;
}

int main(int argc, char** argv) {
    const char* set = 0;
    int from_input = 0;
    if (argc == 3 && !strcmp(argv[1], "-s")) set = argv[2];
    else if (argc == 2 && !strcmp(argv[1], "-i")) from_input = 1;
    else if (argc != 1) return usage();

    cykwin_conn_t* c = cykwin_connect("cykclip");
    if (!c) {
        fprintf(stderr, "cykclip: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    int status = 0;
    if (set || from_input) {
        size_t length = set ? strlen(set) : 0;
        char* text = from_input ? read_input(&length) : 0;
        if (from_input && !text) {
            fprintf(stderr, "cykclip: cannot read standard input\n");
            status = 1;
        } else if (cykwin_clipboard_set(c, set ? set : text, length) < 0) {
            fprintf(stderr, "cykclip: %s\n", strerror(errno));
            status = 1;
        } else {
            /* A round trip, so the server has the text before we leave. */
            free(cykwin_clipboard_get(c, 0));
        }
        free(text);
    } else {
        size_t length;
        char* text = cykwin_clipboard_get(c, &length);
        if (!text) {
            fprintf(stderr, "cykclip: %s\n", strerror(errno));
            status = 1;
        } else {
            fwrite(text, 1, length, stdout);
            if (length && text[length - 1] != '\n' && isatty(STDOUT_FILENO)) putchar('\n');
            free(text);
        }
    }
    cykwin_disconnect(c);
    return status;
}
