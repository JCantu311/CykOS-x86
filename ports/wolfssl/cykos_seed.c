/* wolfSSL random seed for CykOS: the kernel's getrandom() generator. */
#include <unistd.h>

int cykos_wolfssl_seed(unsigned char* output, unsigned int size) {
    while (size) {
        unsigned int n = size > 256u ? 256u : size;
        if (getentropy(output, n) != 0) return -1;
        output += n;
        size -= n;
    }
    return 0;
}
