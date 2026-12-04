/* clear - clears the terminal and its scrollback. */
#include <unistd.h>

int main(void) {
    static const char seq[] = "\033[H\033[2J\033[3J";
    return write(1, seq, sizeof(seq) - 1) == (ssize_t)(sizeof(seq) - 1) ? 0 : 1;
}
