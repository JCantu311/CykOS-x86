#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* floor, frexp, ldexp and strtod come from the CykOS libc (exact IEEE 754
 * implementations), replacing the approximations that used to be here. */

unsigned int cykos_lua_makeseed(void) {
    static unsigned int state = 0x9E3779B9u;
    state ^= (unsigned int)&state;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}
