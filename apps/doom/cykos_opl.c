/* Builds the Nuked OPL3 emulator for DOOM's music. DOOM itself is compiled
 * for size (-Os); the emulator runs for every audio sample, so it is
 * compiled for speed instead. */
#pragma GCC optimize("O2")
#include "../../third_party/nuked-opl3/opl3.c"
