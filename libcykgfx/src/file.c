/* libcykgfx: reading a whole file into memory. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "internal.h"

int gfx__read_file(const char* path, size_t max, uint8_t** out, size_t* out_size) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return -1;
    uint8_t* buf = 0;
    size_t used = 0, capacity = 0;
    for (;;) {
        if (used == capacity) {
            if (capacity >= max) {
                fclose(fp);
                free(buf);
                errno = EFBIG;
                return -1;
            }
            capacity = capacity ? capacity * 2 : 65536;
            if (capacity > max) capacity = max;
            uint8_t* grown = (uint8_t*)realloc(buf, capacity);
            if (!grown) {
                fclose(fp);
                free(buf);
                errno = ENOMEM;
                return -1;
            }
            buf = grown;
        }
        size_t n = fread(buf + used, 1, capacity - used, fp);
        if (n == 0) break;
        used += n;
    }
    int failed = ferror(fp);
    fclose(fp);
    if (failed) {
        free(buf);
        errno = EIO;
        return -1;
    }
    *out = buf;
    *out_size = used;
    return 0;
}
