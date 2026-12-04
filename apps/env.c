/* env - prints the environment, or runs a program with more variables.
 *   env [NAME=VALUE...] [PROGRAM [ARGS...]] */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char** environ;

int main(int argc, char** argv) {
    int i = 1;
    for (; i < argc && strchr(argv[i], '='); i++) putenv(argv[i]);
    if (i < argc) {
        execvp(argv[i], &argv[i]);
        fprintf(stderr, "env: %s: %s\n", argv[i], strerror(errno));
        return 127;
    }
    for (char** e = environ; e && *e; e++) puts(*e);
    return 0;
}
