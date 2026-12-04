#include <stdlib.h>
#include <errno.h>

/* reallocarray() (POSIX 2024): realloc(ptr, nmemb * size) with an overflow
 * check on the multiplication. */
void* reallocarray(void* ptr, size_t nmemb, size_t size) {
    size_t bytes;
    if (__builtin_mul_overflow(nmemb, size, &bytes)) {
        errno = ENOMEM;
        return NULL;
    }
    return realloc(ptr, bytes);
}
