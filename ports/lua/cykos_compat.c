#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* floor, frexp and ldexp now come from the CykOS libc (exact IEEE 754
 * implementations), replacing the approximations that used to be here. */

double strtod(const char* text, char** endptr) {
    const char* p = text;
    while (*p == ' ' || (*p >= '\t' && *p <= '\r')) p++;
    int negative = 0;
    if (*p == '+' || *p == '-') { negative = (*p == '-'); p++; }

    double value = 0.0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10.0 + (*p++ - '0');
        digits++;
    }
    if (*p == '.') {
        p++;
        double place = 0.1;
        while (*p >= '0' && *p <= '9') {
            value += (*p++ - '0') * place;
            place *= 0.1;
            digits++;
        }
    }
    if (!digits) {
        if (endptr) *endptr = (char*)text;
        return 0.0;
    }

    int exponent_negative = 0;
    int exponent = 0;
    const char* exponent_mark = p;
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') { exponent_negative = (*p == '-'); p++; }
        if (*p < '0' || *p > '9') {
            p = exponent_mark;
        } else {
            while (*p >= '0' && *p <= '9') {
                if (exponent < 400) exponent = exponent * 10 + (*p - '0');
                p++;
            }
        }
    }
    if (exponent > 400) exponent = 400;
    while (exponent-- > 0) value = exponent_negative ? value * 0.1 : value * 10.0;
    if (negative) value = -value;
    if (endptr) *endptr = (char*)p;
    return value;
}

unsigned int cykos_lua_makeseed(void) {
    static unsigned int state = 0x9E3779B9u;
    state ^= (unsigned int)&state;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}
