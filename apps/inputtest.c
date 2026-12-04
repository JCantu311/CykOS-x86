/* inputtest - checks /dev/input.
 *   inputtest            rules of the device (grab, EBUSY, EAGAIN, fork, release)
 *   inputtest watch [S]  print events for S seconds (default 10) or until Esc
 *   inputtest hang [child] [nofb]
 *                        take the screen and input, then spin without system
 *                        calls (in a forked child with "child"; without
 *                        drawing with "nofb"): Ctrl+Alt+Backspace must
 *                        bring the shell back */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cykos/input.h>
#include <cykos/syscall.h>

static int failures;

static void check(int ok, const char* what, int value) {
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", what, value);
    if (!ok) failures++;
}

static int sys1(int n, int a) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a) : "memory");
    return r;
}

static unsigned int now_ms(void) {
    return (unsigned int)sys1(SYS_GET_TICKS_MS, 0);
}

static int rules(void) {
    check(sizeof(cyk_input_event_t) == 24, "event size", (int)sizeof(cyk_input_event_t));
    int fd = open(CYK_INPUT_DEVICE, O_RDONLY | O_NONBLOCK);
    check(fd >= 0, "open grabs input", fd);
    if (fd < 0) return 1;

    int again = open(CYK_INPUT_DEVICE, O_RDONLY);
    check(again < 0 && errno == EBUSY, "second open is EBUSY", errno);

    cyk_input_event_t ev[4];
    int n = (int)read(fd, ev, sizeof(ev));
    check(n < 0 && errno == EAGAIN, "empty non-blocking read is EAGAIN", errno);
    n = (int)read(fd, ev, 10);
    check(n < 0 && errno == EINVAL, "read smaller than an event is EINVAL", errno);
    n = (int)write(fd, ev, sizeof(ev[0]));
    check(n < 0 && errno == EINVAL, "write is EINVAL", errno);

    struct pollfd p = { fd, POLLIN, 0 };
    unsigned int t0 = now_ms();
    int r = poll(&p, 1, 50);
    unsigned int waited = now_ms() - t0;
    check(r == 0 && waited >= 45, "poll times out without input", (int)waited);

    unsigned char mouse_state[16];
    check(sys1(SYS_MOUSE_POLL, (int)mouse_state) == -EBUSY, "mouse poll is EBUSY while grabbed", 0);
    check(sys1(SYS_TRY_KEY_EVENT, 0) == -1, "raw key events are withheld", 0);

    /* A forked child shares the grab; its exit does not end it. */
    pid_t child = fork();
    if (child == 0) {
        struct pollfd cp = { fd, POLLIN, 0 };
        int pr = poll(&cp, 1, 0);
        close(fd);
        _exit(pr == 0 && !(cp.revents & POLLERR) ? 0 : 1);
    }
    int status = -1;
    waitpid(child, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "child can use the inherited descriptor",
          WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    again = open(CYK_INPUT_DEVICE, O_RDONLY);
    check(again < 0 && errno == EBUSY, "grab survives the child's close", errno);

    int dup_fd = dup(fd);
    close(fd);
    again = open(CYK_INPUT_DEVICE, O_RDONLY);
    check(again < 0 && errno == EBUSY, "grab survives while a dup is open", errno);
    close(dup_fd);
    fd = open(CYK_INPUT_DEVICE, O_RDONLY);
    check(fd >= 0, "last close releases the grab", fd);
    if (fd >= 0) close(fd);
    check(sys1(SYS_MOUSE_POLL, (int)mouse_state) != -EBUSY, "mouse poll works after release", 0);

    printf("inputtest: %d failed\n", failures);
    return failures ? 1 : 0;
}

static const char* type_name(int type) {
    switch (type) {
        case CYK_EV_KEY: return "key";
        case CYK_EV_MOTION: return "motion";
        case CYK_EV_BUTTON: return "button";
        case CYK_EV_WHEEL: return "wheel";
        default: return "?";
    }
}

static int watch(int seconds) {
    int fd = open(CYK_INPUT_DEVICE, O_RDONLY);
    if (fd < 0) {
        printf("open %s: errno %d\n", CYK_INPUT_DEVICE, errno);
        return 1;
    }
    printf("watching input for %d s (Esc ends)\n", seconds);
    unsigned int end = now_ms() + (unsigned int)seconds * 1000u;
    int count = 0, done = 0;
    while (!done && (int)(end - now_ms()) > 0) {
        struct pollfd p = { fd, POLLIN, 0 };
        int r = poll(&p, 1, (int)(end - now_ms()));
        if (r <= 0) continue;
        if (p.revents & POLLERR) {
            printf("grab ended from outside\n");
            break;
        }
        cyk_input_event_t ev[16];
        int n = (int)read(fd, ev, sizeof(ev));
        for (int i = 0; n > 0 && i < n / (int)sizeof(ev[0]); i++) {
            cyk_input_event_t* e = &ev[i];
            printf("%s code=%d value=%d pos=%d,%d d=%d,%d mods=%#x\n", type_name(e->type),
                   e->code, e->value, e->x, e->y, e->dx, e->dy, e->modifiers);
            count++;
            if (e->type == CYK_EV_KEY && e->code == CYK_KEY_ESC && e->value == 0) done = 1;
        }
    }
    close(fd);
    printf("inputtest: %d events\n", count);
    return 0;
}

static void hang(int draw) {
    if (sys1(SYS_GFX_MODE, 6) != 0) _exit(2);
    unsigned char* fb = (unsigned char*)sys1(SYS_GFX_MAP, 0);
    if ((int)fb <= 0 || open(CYK_INPUT_DEVICE, O_RDONLY) < 0) _exit(3);
    for (unsigned int i = 0;; i++) {
        if (draw) ((volatile unsigned int*)fb)[i % (1024u * 768u)] = i * 2654435761u;
    }
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "hang") == 0) {
        int child = 0, draw = 1;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "child") == 0) child = 1;
            if (strcmp(argv[i], "nofb") == 0) draw = 0;
        }
        if (!child) hang(draw);
        pid_t pid = fork();
        if (pid == 0) hang(draw);
        int status = -1;
        int r = waitpid(pid, &status, 0);
        printf("hang: waitpid %d, status %d\n", r, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "watch") == 0)
        return watch(argc > 2 ? atoi(argv[2]) : 10);
    return rules();
}
