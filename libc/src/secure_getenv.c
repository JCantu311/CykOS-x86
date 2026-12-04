#include <stdlib.h>

/* GNU secure_getenv(): getenv() that returns NULL in set-user-ID programs.
 * CykOS has no set-user-ID programs, so it is plain getenv(). */
char* secure_getenv(const char* name) {
    return getenv(name);
}
