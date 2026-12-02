/* timetest - shows the wall-clock time and random bytes from the kernel. */
#include <stdio.h>
#include <time.h>
#include <sys/random.h>
#include <unistd.h>

int main(void) {
    time_t now = time(NULL);
    struct tm* t = gmtime(&now);
    char text[64];
    strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S UTC", t);
    printf("time: %ld (%s)\n", (long)now, text);
    struct timespec mono;
    if (clock_gettime(CLOCK_MONOTONIC, &mono) == 0)
        printf("uptime: %ld.%03ld s\n", (long)mono.tv_sec, mono.tv_nsec / 1000000L);
    for (int round = 0; round < 2; round++) {
        unsigned char bytes[16];
        if (getentropy(bytes, sizeof bytes) != 0) { printf("getentropy failed\n"); return 1; }
        printf("random:");
        for (int i = 0; i < 16; i++) printf(" %02x", bytes[i]);
        printf("\n");
    }
    return 0;
}
