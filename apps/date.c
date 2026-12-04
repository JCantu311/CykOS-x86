/* date - prints the date and time.
 *   date [+FORMAT]
 * FORMAT is as for strftime; the default is "%a %b %e %H:%M:%S %Z %Y". */
#include <stdio.h>
#include <time.h>

int main(int argc, char** argv) {
    const char* format = argc > 1 && argv[1][0] == '+' ? argv[1] + 1 : "%a %b %e %H:%M:%S %Z %Y";
    time_t now = time(0);
    struct tm tm;
    localtime_r(&now, &tm);
    char out[256];
    if (!strftime(out, sizeof(out), format, &tm)) out[0] = 0;
    puts(out);
    return 0;
}
