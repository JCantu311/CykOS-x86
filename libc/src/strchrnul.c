#include <string.h>

/* GNU strchrnul(): like strchr(), but returns the terminating NUL instead of
 * NULL when c is not found. */
char* strchrnul(const char* s, int c) {
    while (*s && *s != (char)c) s++;
    return (char*)s;
}
