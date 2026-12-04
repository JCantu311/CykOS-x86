#include <string.h>

/* GNU memrchr(): the last occurrence of c in the first n bytes of s. */
void* memrchr(const void* s, int c, size_t n) {
    const unsigned char* p = (const unsigned char*)s + n;
    while (n--) {
        if (*--p == (unsigned char)c) return (void*)p;
    }
    return NULL;
}
