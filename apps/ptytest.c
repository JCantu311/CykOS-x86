/* ptytest - checks pseudo-terminals: /dev/ptmx and /dev/pts/N, the line
 * discipline (canonical editing, echo, CR/NL, VMIN/VTIME, end of file),
 * window sizes, the interrupt key and hang-ups, and a shell running on a
 * pty through forkpty. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <cykos/syscall.h>

static int failures;

static void check(int ok, const char* what, int value) {
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", what, value);
    if (!ok) failures++;
}

static unsigned int now_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

/* Everything the master can read within `ms` milliseconds. */
static int drain(int master, char* buf, int size, int ms) {
    int got = 0;
    unsigned int end = now_ms() + (unsigned int)ms;
    while (got < size - 1 && (int)(end - now_ms()) > 0) {
        struct pollfd p = { master, POLLIN, 0 };
        if (poll(&p, 1, 20) <= 0) continue;
        if (!(p.revents & POLLIN)) break;
        int n = (int)read(master, buf + got, (size_t)(size - 1 - got));
        if (n <= 0) break;
        got += n;
    }
    buf[got] = 0;
    return got;
}

static int child_status(pid_t pid) {
    int status = -1;
    if (waitpid(pid, &status, 0) != pid) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void basics(void) {
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    check(master >= 0, "posix_openpt", master);
    char* name = ptsname(master);
    int early = name ? open(name, O_RDWR) : -1;
    check(early < 0, "the slave is locked until unlockpt", errno);
    check(grantpt(master) == 0 && unlockpt(master) == 0 && name && strncmp(name, "/dev/pts/", 9) == 0,
          "grantpt, unlockpt, ptsname", 0);
    int slave = open(name, O_RDWR);
    check(slave >= 0 && isatty(slave) && isatty(master), "the slave opens and is a terminal", slave);

    char buf[256];
    write(master, "hello\r", 6);
    int n = (int)read(slave, buf, sizeof(buf));
    check(n == 6 && memcmp(buf, "hello\n", 6) == 0, "a typed line reaches the slave (CR becomes NL)", n);
    drain(master, buf, sizeof(buf), 50);
    check(strcmp(buf, "hello\r\n") == 0, "and is echoed", (int)strlen(buf));

    write(master, "abx\x7f" "c \x17word\x15" "fine\n", 17);
    n = (int)read(slave, buf, sizeof(buf));
    check(n == 5 && memcmp(buf, "fine\n", 5) == 0, "erase, word erase and kill edit the line", n);
    drain(master, buf, sizeof(buf), 50);
    check(strstr(buf, "\b \b") != 0, "erasing echoes backspace-space-backspace", 0);

    write(master, "partial", 7);
    struct pollfd p = { slave, POLLIN, 0 };
    check(poll(&p, 1, 30) == 0, "an unfinished line is not readable", p.revents);
    write(master, "\n", 1);
    n = (int)read(slave, buf, 3);
    int rest = (int)read(slave, buf + 3, sizeof(buf) - 3);
    check(n == 3 && rest == 5 && memcmp(buf, "partial\n", 8) == 0, "a line can be read in pieces", rest);

    write(master, "\x04", 1);
    check(read(slave, buf, sizeof(buf)) == 0, "^D on an empty line is end of file", 0);
    write(master, "ab\x04", 3);
    check(read(slave, buf, sizeof(buf)) == 2, "^D after text ends the line without a newline", 0);
    drain(master, buf, sizeof(buf), 50);

    write(slave, "out\n", 4);
    drain(master, buf, sizeof(buf), 50);
    check(strcmp(buf, "out\r\n") == 0, "output NL becomes CR NL", (int)strlen(buf));

    struct termios t;
    tcgetattr(slave, &t);
    struct termios raw = t;
    cfmakeraw(&raw);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(slave, TCSANOW, &raw);
    write(master, "q\r\x03", 3);
    n = (int)read(slave, buf, sizeof(buf));
    check(n == 3 && memcmp(buf, "q\r\x03", 3) == 0, "raw mode: bytes pass unchanged and at once", n);
    check(drain(master, buf, sizeof(buf), 30) == 0, "raw mode: no echo", 0);
    write(slave, "x\n", 2);
    drain(master, buf, sizeof(buf), 50);
    check(strcmp(buf, "x\n") == 0, "raw mode: no output processing", (int)strlen(buf));

    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 2;
    tcsetattr(slave, TCSANOW, &raw);
    unsigned int t0 = now_ms();
    n = (int)read(slave, buf, sizeof(buf));
    unsigned int waited = now_ms() - t0;
    check(n == 0 && waited >= 180 && waited < 600, "VMIN 0, VTIME 2: a read times out after 0.2 s", (int)waited);
    raw.c_cc[VTIME] = 0;
    tcsetattr(slave, TCSANOW, &raw);
    check(read(slave, buf, sizeof(buf)) == 0, "VMIN 0, VTIME 0: a read returns at once", 0);
    tcsetattr(slave, TCSANOW, &t);

    struct winsize ws = { 40, 132, 0, 0 }, got;
    check(ioctl(master, TIOCSWINSZ, &ws) == 0 && ioctl(slave, TIOCGWINSZ, &got) == 0 && got.ws_row == 40 &&
          got.ws_col == 132, "the window size set on the master reaches the slave", got.ws_col);
    close(slave);
    char tmp[8];
    check(read(master, tmp, sizeof(tmp)) < 0 && errno == EIO, "the master reads EIO once the slave is closed",
          errno);
    close(master);
}

/* ^C stops the programs on the terminal but not its session leader. */
static void interrupt(void) {
    int master, slave;
    check(openpty(&master, &slave, 0, 0, 0) == 0, "openpty", errno);
    ioctl(slave, TIOCSCTTY, 0);   /* this process leads the session */
    pid_t pid = fork();
    if (pid == 0) {
        char buf[16];
        for (;;) read(slave, buf, sizeof(buf));   /* blocked reading the terminal */
    }
    usleep(100000);
    write(master, "\x03", 1);
    int st = child_status(pid);
    char buf[64];
    drain(master, buf, sizeof(buf), 50);
    check(st == 130, "^C stops a program on the terminal (status 130)", st);
    check(strcmp(buf, "^C") == 0, "and echoes ^C", (int)strlen(buf));

    pid = fork();
    if (pid == 0) {
        for (volatile unsigned int i = 0;; i++) {}   /* spinning, no system calls */
    }
    usleep(100000);
    write(master, "\x1c", 1);
    check(child_status(pid) == 131, "^\\ stops even a program that never calls the kernel (status 131)", 0);

    /* The leader counts the keys; no other program may read (and clear) it. */
    pid = fork();
    if (pid == 0) {
        unsigned int n = 0;
        int r = ioctl(slave, TIOCCYKINTR, &n);
        _exit(r < 0 && errno == EACCES ? 0 : 1);
    }
    check(child_status(pid) == 0, "TIOCCYKINTR is refused to a program that is not the leader", 0);
    unsigned int count = 99;
    check(ioctl(slave, TIOCCYKINTR, &count) == 0 && count == 2, "the leader reads both interrupt keys",
          (int)count);
    check(ioctl(slave, TIOCCYKINTR, &count) == 0 && count == 0, "and the count is then reset", (int)count);
    check(ioctl(master, TIOCCYKINTR, &count) < 0 && errno == EACCES, "the master side may not read it", errno);
    close(slave);
    close(master);

    /* Closing the master hangs up: everyone on the slave is stopped. */
    pid = fork();
    if (pid == 0) {
        int m, s;
        if (openpty(&m, &s, 0, 0, 0) != 0) _exit(1);
        pid_t user = fork();
        if (user == 0) {
            close(m);
            char b[8];
            for (;;) read(s, b, sizeof(b));
        }
        usleep(50000);
        close(m);
        int status = -1;
        waitpid(user, &status, 0);
        _exit(WIFEXITED(status) ? WEXITSTATUS(status) : 2);
    }
    check(child_status(pid) == 129, "closing the master stops the programs on the slave (status 129)", 0);
}

/* A real shell on a pty, as a terminal window will run it. */
static void shell(void) {
    int master;
    struct winsize ws = { 25, 80, 0, 0 };
    pid_t pid = forkpty(&master, 0, 0, &ws);
    if (pid == 0) {
        char* argv[] = { "sh", 0 };
        execv("/usr/bin/sh.bin", argv);
        _exit(127);
    }
    check(pid > 0, "forkpty", pid);
    if (pid <= 0) return;
    char out[2048];
    drain(master, out, sizeof(out), 300);
    const char* commands = "tty_ok=yes\recho pty-42 $tty_ok\r";
    write(master, commands, strlen(commands));
    int got = drain(master, out, sizeof(out), 1500);
    check(strstr(out, "pty-42 yes\r\n") != 0, "sh runs commands typed at the pty", got);
    if (!strstr(out, "pty-42")) {   /* show what came back */
        for (int i = 0; i < got; i++) {
            unsigned char c = (unsigned char)out[i];
            if (c >= 32 && c < 127) putchar(c);
            else printf("<%02x>", c);
        }
        putchar('\n');
    }
    write(master, "exit 7\r", strlen("exit 7\r"));
    drain(master, out, sizeof(out), 1000);
    int status = -1;
    int st = waitpid(pid, &status, WNOHANG) == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    check(st == 7, "sh exits with its status", st);
    close(master);
}

static void churn(void) {
    int ok = 1, i;
    for (i = 0; ok && i < 200; i++) {
        int m, s;
        ok = openpty(&m, &s, 0, 0, 0) == 0;
        if (!ok) break;
        write(m, "x\n", 2);
        char b[4];
        ok = read(s, b, sizeof(b)) == 2;
        close(s);
        close(m);
    }
    check(ok, "200 ptys opened and closed", i);
}

int main(void) {
    basics();
    interrupt();
    shell();
    churn();
    printf("ptytest: %d failed\n", failures);
    return failures ? 1 : 0;
}
