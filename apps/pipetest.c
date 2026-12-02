/* pipetest - checks pipe(2) semantics: 64 KiB capacity, O_NONBLOCK reads and
 * writes (EAGAIN), end of file, and EPIPE without readers. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

static int g_fail;

static void check(const char* name, int ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) g_fail++;
}

int main(void) {
    static char buf[70000];
    int fd[2];
    check("pipe()", pipe(fd) == 0);
    check("write end reports O_WRONLY", (fcntl(fd[1], F_GETFL) & O_ACCMODE) == O_WRONLY);

    fcntl(fd[0], F_SETFL, fcntl(fd[0], F_GETFL) | O_NONBLOCK);
    fcntl(fd[1], F_SETFL, fcntl(fd[1], F_GETFL) | O_NONBLOCK);

    errno = 0;
    check("non-blocking read of empty pipe: EAGAIN", read(fd[0], buf, 10) < 0 && errno == EAGAIN);

    memset(buf, 'x', sizeof buf);
    int w = (int)write(fd[1], buf, sizeof buf);
    check("non-blocking write fills 64 KiB", w == 65536);
    errno = 0;
    check("write to full pipe: EAGAIN", write(fd[1], buf, 1) < 0 && errno == EAGAIN);

    int total = 0, r;
    while ((r = (int)read(fd[0], buf, 4096)) > 0) total += r;
    check("reads back everything", total == 65536 && r < 0 && errno == EAGAIN);

    close(fd[1]);
    check("read after writer closed: end of file", read(fd[0], buf, 10) == 0);
    close(fd[0]);

    check("second pipe()", pipe(fd) == 0);
    close(fd[0]);
    errno = 0;
    check("write without readers: EPIPE", write(fd[1], "a", 1) < 0 && errno == EPIPE);
    close(fd[1]);

    printf("%s: %d failure(s)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail != 0;
}
