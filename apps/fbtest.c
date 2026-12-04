/* fbtest - checks framebuffer mapping and screen ownership (SYS_GFX_MAP).
 *   fbtest [MODE] [SECONDS]  map the framebuffer of MODE (4-8, default 6), draw,
 *                            hold SECONDS (default 0) and report the checks
 *   fbtest crash [MODE]      fault while owning the screen: the kernel must
 *                            return to the text console
 *   fbtest crash MODE child  the same for a forked child that owns the screen */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>

#include <cykos/syscall.h>

typedef struct { unsigned int width, height, pitch, bpp, format; unsigned char* fb; } info_t;

static int sys(int n, int a, int b) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b) : "memory");
    return r;
}

static int failures;
static char report[2048];
static unsigned int report_len;

/* printf output is held while graphics are on; collect it and print at the end. */
static void check(int ok, const char* what, int value) {
    if (!ok) failures++;
    int n = snprintf(report + report_len, sizeof(report) - report_len, "%s %s (%d)\n",
                     ok ? "ok  " : "FAIL", what, value);
    if (n > 0 && report_len + (unsigned int)n < sizeof(report)) report_len += (unsigned int)n;
}

static void fill(unsigned char* fb, const info_t* info, unsigned int x0, unsigned int y0,
                 unsigned int w, unsigned int h, unsigned int color) {
    for (unsigned int y = y0; y < y0 + h && y < info->height; y++) {
        unsigned int* row = (unsigned int*)(fb + y * info->pitch);
        for (unsigned int x = x0; x < x0 + w && x < info->width; x++) row[x] = color;
    }
}

int main(int argc, char** argv) {
    int crash = argc > 1 && strcmp(argv[1], "crash") == 0;
    int arg = crash ? 2 : 1;
    int mode = argc > arg ? atoi(argv[arg]) : 6;
    int seconds = !crash && argc > 2 ? atoi(argv[2]) : 0;

    check(sys(SYS_GFX_MAP, 0, 0) == -22, "map refused in text mode", sys(SYS_GFX_MAP, 0, 0));
    if (sys(SYS_GFX_MODE, mode, 0) != 0) {
        printf("mode %d is not available\n", mode);
        return 1;
    }
    unsigned int size = 0;
    int address = sys(SYS_GFX_MAP, (int)&size, 0);
    if (address <= 0) {
        sys(SYS_GFX_MODE, 0, 0);
        printf("FAIL map returned %d\n", address);
        return 1;
    }
    unsigned char* fb = (unsigned char*)address;
    info_t info;
    sys(SYS_GFX_INFO, (int)&info, 0);
    check(info.fb == fb, "info reports the mapping", (int)info.fb);
    check(size >= info.pitch * info.height, "mapping covers the screen", (int)size);
    check(sys(SYS_GFX_MAP, 0, 0) == address, "second map returns the same address", 0);

    for (unsigned int y = 0; y < info.height; y++) {
        unsigned int* row = (unsigned int*)(fb + y * info.pitch);
        for (unsigned int x = 0; x < info.width; x++)
            row[x] = ((x * 255 / info.width) << 16) | ((y * 255 / info.height) << 8) | 0x40;
    }

    if (crash) {
        fill(fb, &info, 0, 0, info.width, 32, 0xFF0000);
        if (argc > 3 && strcmp(argv[3], "child") == 0) {
            /* A forked child that owns the screen crashes: the screen must
             * return to text and the parent must survive. */
            sys(SYS_GFX_UNMAP, 0, 0);
            pid_t owner = fork();
            if (owner == 0) {
                int a = sys(SYS_GFX_MAP, 0, 0);
                if (a > 0) fill((unsigned char*)a, &info, 0, 40, info.width, 32, 0x0000FF);
                *(volatile int*)0 = 1;
                _exit(a > 0 ? 0 : 1);
            }
            int st = -1;
            waitpid(owner, &st, 0);
            printf("crash child: status %d, mode after %d\n",
                   WIFEXITED(st) ? WEXITSTATUS(st) : -1, sys(SYS_GFX_MODE, -1, 0));
            return 0;
        }
        *(volatile int*)0 = 1;   /* page fault while owning the screen */
        return 1;
    }

    /* A child shares the mapping but not the ownership. */
    pid_t child = fork();
    if (child == 0) {
        int busy_mode = sys(SYS_GFX_MODE, 4, 0);
        int busy_map = sys(SYS_GFX_MAP, 0, 0);
        int busy_rect = sys(SYS_GFX_RECT, (10 << 16) | 10, (10 << 16) | 10);
        fill(fb, &info, 100, 100, 200, 150, 0xFFFFFF);   /* through the shared mapping */
        _exit((busy_mode == -16 ? 0 : 1) | (busy_map == -16 ? 0 : 2) | (busy_rect == -16 ? 0 : 4));
    }
    int status = -1;
    waitpid(child, &status, 0);
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 255;
    check(code == 0, "child gets EBUSY for mode/map/draw", code);
    unsigned int pixel = ((unsigned int*)(fb + 150 * info.pitch))[150];
    check(pixel == 0xFFFFFF, "child drew through the shared mapping", (int)pixel);
    check(sys(SYS_GFX_MODE, -1, 0) == mode, "mode unchanged by the child", sys(SYS_GFX_MODE, -1, 0));

    if (seconds > 0) sleep((unsigned)seconds);

    /* Releasing the screen takes the mapping away from children too. */
    int pipefd[2];
    pipe(pipefd);
    child = fork();
    if (child == 0) {
        char go;
        close(pipefd[1]);
        read(pipefd[0], &go, 1);    /* wait until the parent released the screen */
        fill(fb, &info, 0, 0, 16, 16, 0x00FF00);   /* must fault now */
        _exit(0);
    }
    close(pipefd[0]);
    check(sys(SYS_GFX_UNMAP, 0, 0) == 0, "unmap", 0);
    check(sys(SYS_GFX_UNMAP, 0, 0) == -22, "second unmap refused", 0);
    write(pipefd[1], "g", 1);
    close(pipefd[1]);
    status = -1;
    waitpid(child, &status, 0);
    code = WIFEXITED(status) ? WEXITSTATUS(status) : 255;
    check(code == 128 + 14, "child loses the mapping on release", code);
    sys(SYS_GFX_MODE, 0, 0);
    fputs(report, stdout);
    printf("fbtest: %d failed (%ux%u, pitch %u, mapped %u KiB at %p)\n",
           failures, info.width, info.height, info.pitch, size / 1024, (void*)fb);
    return failures ? 1 : 0;
}
