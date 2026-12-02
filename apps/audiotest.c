/* audiotest - checks PCM streaming through the kernel sound API.
 *
 * Plays 1 s of a 440 Hz sine wave and then 0.5 s at 880 Hz, keeping about
 * 100 ms queued, and reports what the driver accepted. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

#define SYS_SOUND_GET_CAPS      195
#define SYS_SOUND_STREAM_OPEN   234
#define SYS_SOUND_STREAM_WRITE  235
#define SYS_SOUND_STREAM_QUEUED 236
#define SYS_SOUND_STREAM_CLOSE  237
#define SOUND_CAP_STREAM 0x20

static int sys3(int n, int a, int b, int c) {
    int r;
    asm volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

static long g_max_gap, g_min_queued = 1 << 30;
static int g_target_ms = 100;

static void play(int rate, double freq, double seconds, unsigned long* written) {
    clock_t last = clock();
    short buf[2 * 512];
    long total = (long)(rate * seconds);
    long frame = 0;
    static double phase = 0.0;
    double step = 2.0 * 3.14159265358979 * freq / rate;
    while (frame < total) {
        int queued = sys3(SYS_SOUND_STREAM_QUEUED, 0, 0, 0);
        clock_t now = clock();
        if (now - last > g_max_gap) g_max_gap = now - last;
        last = now;
        if (*written > 40000 && queued < g_min_queued) g_min_queued = queued;
        if (queued > rate * 4 / 1000 * g_target_ms) {
            usleep(5000);
            continue;
        }
        int n = 512;
        if (frame + n > total) n = (int)(total - frame);
        for (int i = 0; i < n; i++) {
            short v = (short)(12000.0 * sin(phase));
            phase += step;
            if (phase > 6.28318530717959) phase -= 6.28318530717959;
            buf[2 * i] = v;
            buf[2 * i + 1] = v;
        }
        int off = 0;
        while (off < n * 4) {
            int w = sys3(SYS_SOUND_STREAM_WRITE, (int)((char*)buf + off), n * 4 - off, 0);
            if (w < 0) { printf("write failed: %d\n", w); return; }
            off += w;
            *written += (unsigned long)w;
        }
        frame += n;
    }
}

int main(int argc, char** argv) {
    if (argc > 1) g_target_ms = atoi(argv[1]);
    int caps = sys3(SYS_SOUND_GET_CAPS, 0, 0, 0);
    printf("caps 0x%x%s\n", caps, (caps & SOUND_CAP_STREAM) ? " (streaming)" : "");
    int rate = sys3(SYS_SOUND_STREAM_OPEN, 48000, 0, 0);
    if (rate <= 0) {
        printf("stream_open failed: %d\n", rate);
        return 1;
    }
    printf("stream open at %d Hz\n", rate);
    unsigned long written = 0;
    clock_t t0 = clock();
    play(rate, 440.0, 1.0, &written);
    play(rate, 880.0, 0.5, &written);
    while (sys3(SYS_SOUND_STREAM_QUEUED, 0, 0, 0) > 1100) {
        usleep(5000);
    }
    clock_t t1 = clock();
    sys3(SYS_SOUND_STREAM_CLOSE, 0, 0, 0);
    printf("wrote %lu bytes in %ld ms; longest stall %ld ms; lowest queue %ld bytes\n",
           written, (long)(t1 - t0), g_max_gap, g_min_queued);
    printf("AUDIOTEST DONE\n");
    return 0;
}
