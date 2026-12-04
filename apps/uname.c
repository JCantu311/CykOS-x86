/* uname - prints the system's name.
 *   uname [-a] [-s] [-n] [-r] [-v] [-m] */
#include <stdio.h>
#include <sys/utsname.h>

int main(int argc, char** argv) {
    struct utsname u;
    if (uname(&u) != 0) return 1;
    int s = 0, n = 0, r = 0, v = 0, m = 0;
    for (int i = 1; i < argc; i++)
        for (const char* o = argv[i] + (argv[i][0] == '-'); *o; o++) switch (*o) {
            case 'a': s = n = r = v = m = 1; break;
            case 's': s = 1; break;
            case 'n': n = 1; break;
            case 'r': r = 1; break;
            case 'v': v = 1; break;
            case 'm': m = 1; break;
            default: fprintf(stderr, "usage: uname [-a] [-s] [-n] [-r] [-v] [-m]\n"); return 2;
            }
    if (!(n || r || v || m)) s = 1;
    const char* parts[5] = { s ? u.sysname : 0, n ? u.nodename : 0, r ? u.release : 0, v ? u.version : 0,
                             m ? u.machine : 0 };
    int first = 1;
    for (int i = 0; i < 5; i++)
        if (parts[i]) {
            printf(first ? "%s" : " %s", parts[i]);
            first = 0;
        }
    putchar('\n');
    return 0;
}
