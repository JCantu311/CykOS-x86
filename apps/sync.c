/* sync: write every cached filesystem change to the disk. */
#include <unistd.h>

int main(void) {
    sync();
    return 0;
}
