#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

/* getpass(): prompts on stderr and reads a line from stdin with echo off.
 * Returns a static buffer (at most 127 characters are kept). */
char* getpass(const char* prompt) {
    static char buf[128];
    struct termios saved, quiet;
    int restore = tcgetattr(STDIN_FILENO, &saved) == 0;
    if (restore) {
        quiet = saved;
        quiet.c_lflag &= ~(tcflag_t)(ECHO | ECHOE | ECHOK | ECHONL);
        quiet.c_lflag |= ICANON;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
    }
    if (prompt) {
        write(STDERR_FILENO, prompt, strlen(prompt));
    }
    size_t len = 0;
    for (;;) {
        char c;
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n <= 0 || c == '\n' || c == '\r') break;
        if (len < sizeof(buf) - 1) buf[len++] = c;
    }
    buf[len] = '\0';
    if (restore) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
        write(STDERR_FILENO, "\n", 1);
    }
    return buf;
}
