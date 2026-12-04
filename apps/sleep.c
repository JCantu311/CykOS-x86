/* sleep - waits a number of seconds (fractions allowed).
 *   sleep SECONDS */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: sleep SECONDS\n");
        return 2;
    }
    /* Whole and fractional parts by hand: no floating point needed. */
    const char* p = argv[1];
    unsigned long whole = strtoul(p, (char**)&p, 10), micro = 0;
    if (*p == '.') {
        unsigned long scale = 100000;
        for (p++; *p >= '0' && *p <= '9' && scale; p++, scale /= 10) micro += (unsigned long)(*p - '0') * scale;
    }
    while (whole--) usleep(1000000);
    if (micro) usleep((unsigned int)micro);
    return 0;
}
