/* Wide-character classification and mapping for Unicode code points.
 * ASCII defers to <ctype.h>. Beyond ASCII, compact range tables stand in
 * for the Unicode database: punctuation and symbols by block, spaces by
 * code point, letters are the remaining printable characters, and case
 * mapping covers Latin, Greek, Cyrillic, Armenian and fullwidth Latin. */
#include <wctype.h>
#include <ctype.h>
#include <string.h>

#define ASCII(wc) ((wc) >= 0 && (wc) < 128)

typedef struct { unsigned int first, last; } range_t;

static int in_ranges(unsigned int c, const range_t* r, size_t count) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (c < r[mid].first) hi = mid;
        else if (c > r[mid].last) lo = mid + 1;
        else return 1;
    }
    return 0;
}
#define IN(c, table) in_ranges((unsigned int)(c), table, sizeof(table) / sizeof(table[0]))

/* Punctuation and symbols outside ASCII. */
static const range_t g_punct[] = {
    {0x00A1, 0x00A9}, {0x00AB, 0x00B4}, {0x00B6, 0x00B9}, {0x00BB, 0x00BF},
    {0x00D7, 0x00D7}, {0x00F7, 0x00F7}, {0x02C2, 0x02C5}, {0x02D2, 0x02DF},
    {0x037E, 0x037E}, {0x0387, 0x0387}, {0x055A, 0x055F}, {0x0589, 0x058A},
    {0x05BE, 0x05BE}, {0x05C0, 0x05C0}, {0x05C3, 0x05C3}, {0x05C6, 0x05C6},
    {0x05F3, 0x05F4}, {0x0609, 0x060D}, {0x061B, 0x061B}, {0x061D, 0x061F},
    {0x066A, 0x066D}, {0x06D4, 0x06D4}, {0x0964, 0x0965}, {0x0970, 0x0970},
    {0x0E3F, 0x0E3F}, {0x0E4F, 0x0E4F}, {0x0E5A, 0x0E5B}, {0x10FB, 0x10FB},
    {0x2010, 0x2027}, {0x2030, 0x205E}, {0x207A, 0x207E}, {0x208A, 0x208E},
    {0x20A0, 0x20CF}, {0x2100, 0x2101}, {0x2103, 0x2106}, {0x2108, 0x2109},
    {0x2114, 0x2114}, {0x2116, 0x2118}, {0x211E, 0x2123}, {0x2125, 0x2125},
    {0x2127, 0x2127}, {0x2129, 0x2129}, {0x212E, 0x212E}, {0x213A, 0x213B},
    {0x2140, 0x2144}, {0x214A, 0x214D}, {0x214F, 0x214F}, {0x2190, 0x2BFF},
    {0x2CF9, 0x2CFC}, {0x2CFE, 0x2CFF}, {0x2E00, 0x2E7F}, {0x2FF0, 0x2FFF},
    {0x3001, 0x3004}, {0x3008, 0x3020}, {0x3030, 0x3030}, {0x303D, 0x303F},
    {0x30A0, 0x30A0}, {0x30FB, 0x30FB}, {0xFD3E, 0xFD3F}, {0xFE10, 0xFE19},
    {0xFE30, 0xFE6B}, {0xFF01, 0xFF0F}, {0xFF1A, 0xFF20}, {0xFF3B, 0xFF40},
    {0xFF5B, 0xFF65}, {0xFFE0, 0xFFEE}, {0xFFFC, 0xFFFD}, {0x1F000, 0x1FBFF},
};

/* Spaces (no-break spaces are not, as in other C libraries). */
static const range_t g_space[] = {
    {0x1680, 0x1680}, {0x2000, 0x2006}, {0x2008, 0x200A}, {0x2028, 0x2029},
    {0x205F, 0x205F}, {0x3000, 0x3000},
};

static int valid_char(wint_t wc) {
    return wc >= 0 && wc <= 0x10FFFF && !(wc >= 0xD800 && wc <= 0xDFFF) &&
           (wc & 0xFFFE) != 0xFFFE && !(wc >= 0xFDD0 && wc <= 0xFDEF);
}

int iswcntrl(wint_t wc) {
    if (ASCII(wc)) return iscntrl(wc);
    return (wc >= 0x80 && wc < 0xA0) || wc == 0x2028 || wc == 0x2029;
}

int iswspace(wint_t wc) {
    if (ASCII(wc)) return isspace(wc);
    return wc == 0x85 || IN(wc, g_space);
}

int iswblank(wint_t wc) {
    if (ASCII(wc)) return wc == ' ' || wc == '\t';
    return IN(wc, g_space) && wc != 0x2028 && wc != 0x2029;
}

int iswprint(wint_t wc) {
    if (ASCII(wc)) return isprint(wc);
    return valid_char(wc) && !iswcntrl(wc);
}

int iswgraph(wint_t wc) {
    if (ASCII(wc)) return isgraph(wc);
    return iswprint(wc) && !iswspace(wc) && wc != 0xA0 && wc != 0x2007 && wc != 0x202F;
}

int iswpunct(wint_t wc) {
    if (ASCII(wc)) return ispunct(wc);
    return valid_char(wc) && IN(wc, g_punct);
}

int iswalpha(wint_t wc) {
    if (ASCII(wc)) return isalpha(wc);
    return iswgraph(wc) && !IN(wc, g_punct);
}

int iswdigit(wint_t wc)  { return wc >= '0' && wc <= '9'; }
int iswxdigit(wint_t wc) { return ASCII(wc) && isxdigit(wc); }
int iswalnum(wint_t wc)  { return iswdigit(wc) || iswalpha(wc); }

/* ---- Case mapping ---- */

/* kind 0: lower = upper + delta for the whole range.
 * kind 1: pairs, upper at even code points, lower at the next one.
 * kind 2: pairs, upper at odd code points, lower at the next one. */
typedef struct { unsigned int first, last; int delta; int kind; } case_range_t;

static const case_range_t g_case[] = {   /* ranges of upper-case letters */
    {0x00C0, 0x00D6, 32, 0}, {0x00D8, 0x00DE, 32, 0},
    {0x0100, 0x012F, 1, 1}, {0x0132, 0x0137, 1, 1}, {0x0139, 0x0148, 1, 2},
    {0x014A, 0x0177, 1, 1}, {0x0179, 0x017E, 1, 2},
    {0x01CD, 0x01DC, 1, 2}, {0x01DE, 0x01EF, 1, 1}, {0x01F8, 0x021F, 1, 1},
    {0x0222, 0x0233, 1, 1}, {0x0246, 0x024F, 1, 1},
    {0x0370, 0x0373, 1, 1}, {0x0386, 0x0386, 38, 0}, {0x0388, 0x038A, 37, 0},
    {0x038C, 0x038C, 64, 0}, {0x038E, 0x038F, 63, 0}, {0x0391, 0x03A1, 32, 0},
    {0x03A3, 0x03AB, 32, 0}, {0x03D8, 0x03EF, 1, 1},
    {0x0400, 0x040F, 80, 0}, {0x0410, 0x042F, 32, 0}, {0x0460, 0x0481, 1, 1},
    {0x048A, 0x04BF, 1, 1}, {0x04C0, 0x04C0, 15, 0}, {0x04C1, 0x04CE, 1, 2},
    {0x04D0, 0x052F, 1, 1}, {0x0531, 0x0556, 48, 0},
    {0x1E00, 0x1E95, 1, 1}, {0x1EA0, 0x1EFF, 1, 1},
    {0xFF21, 0xFF3A, 32, 0},
};

static int is_upper_in(const case_range_t* r, unsigned int c) {
    if (c < r->first || c > r->last) return 0;
    if (r->kind == 1) return (c & 1) == 0;
    if (r->kind == 2) return (c & 1) == 1;
    return 1;
}

static int is_lower_in(const case_range_t* r, unsigned int c) {
    if (r->kind == 0) return c >= r->first + r->delta && c <= r->last + r->delta;
    unsigned int up = c - 1;
    return c > r->first && up >= r->first && up <= r->last && is_upper_in(r, up);
}

wint_t towlower(wint_t wc) {
    if (ASCII(wc)) return (wint_t)tolower(wc);
    if (wc == 0x130) return 'i';
    if (wc == 0x178) return 0xFF;
    for (size_t i = 0; i < sizeof(g_case) / sizeof(g_case[0]); i++)
        if (is_upper_in(&g_case[i], (unsigned int)wc)) return wc + g_case[i].delta;
    return wc;
}

wint_t towupper(wint_t wc) {
    if (ASCII(wc)) return (wint_t)toupper(wc);
    if (wc == 0xFF) return 0x178;
    if (wc == 0xB5) return 0x39C;
    if (wc == 0x131) return 'I';
    if (wc == 0x17F) return 'S';
    if (wc == 0x3C2) return 0x3A3;
    for (size_t i = 0; i < sizeof(g_case) / sizeof(g_case[0]); i++)
        if (is_lower_in(&g_case[i], (unsigned int)wc)) return wc - g_case[i].delta;
    return wc;
}

int iswlower(wint_t wc) {
    if (ASCII(wc)) return islower(wc);
    return towupper(wc) != wc || wc == 0xDF;
}

int iswupper(wint_t wc) {
    if (ASCII(wc)) return isupper(wc);
    return towlower(wc) != wc;
}

/* ---- By name ---- */

static const char* const g_classes[] = {
    "alnum", "alpha", "blank", "cntrl", "digit", "graph",
    "lower", "print", "punct", "space", "upper", "xdigit",
};
static int (*const g_class_fns[])(wint_t) = {
    iswalnum, iswalpha, iswblank, iswcntrl, iswdigit, iswgraph,
    iswlower, iswprint, iswpunct, iswspace, iswupper, iswxdigit,
};

wctype_t wctype(const char* name) {
    for (unsigned int i = 0; i < sizeof(g_classes) / sizeof(g_classes[0]); i++)
        if (name && strcmp(name, g_classes[i]) == 0) return i + 1;
    return 0;
}

int iswctype(wint_t wc, wctype_t desc) {
    if (desc == 0 || desc > sizeof(g_classes) / sizeof(g_classes[0])) return 0;
    return g_class_fns[desc - 1](wc) != 0;
}

wctrans_t wctrans(const char* name) {
    if (name && strcmp(name, "tolower") == 0) return 1;
    if (name && strcmp(name, "toupper") == 0) return 2;
    return 0;
}

wint_t towctrans(wint_t wc, wctrans_t desc) {
    if (desc == 1) return towlower(wc);
    if (desc == 2) return towupper(wc);
    return wc;
}
