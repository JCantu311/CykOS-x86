/* mousetest - prints pointer position, buttons and wheel changes for N seconds. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <cykos/syscall.h>

typedef struct { int x, y, buttons, wheel; } mouse_t;

static int poll_mouse(mouse_t* m) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_MOUSE_POLL), "b"(m) : "memory");
    return r;
}

int main(int argc, char** argv) {
    int seconds = argc > 1 ? atoi(argv[1]) : 10;
    mouse_t m, last = { -1, -1, -1, 0 };
    if (poll_mouse(&m) != 0) { printf("no mouse\n"); return 1; }
    clock_t end = clock() + seconds * CLOCKS_PER_SEC;
    while (clock() < end) {
        poll_mouse(&m);
        if (m.x != last.x || m.y != last.y || m.buttons != last.buttons || m.wheel) {
            printf("x=%d y=%d buttons=%d wheel=%d\n", m.x, m.y, m.buttons, m.wheel);
            last = m;
        }
        usleep(20000);
    }
    return 0;
}
