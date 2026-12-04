/* Wide-character classification and mapping. The character set is single
 * byte (see <wctype.h>), so each function defers to <ctype.h> for ASCII and
 * rejects everything else. */
#include <wctype.h>
#include <ctype.h>
#include <string.h>

#define ASCII(wc) ((wc) >= 0 && (wc) < 128)

int iswalnum(wint_t wc)  { return ASCII(wc) && isalnum(wc); }
int iswalpha(wint_t wc)  { return ASCII(wc) && isalpha(wc); }
int iswblank(wint_t wc)  { return wc == ' ' || wc == '\t'; }
int iswcntrl(wint_t wc)  { return ASCII(wc) && iscntrl(wc); }
int iswdigit(wint_t wc)  { return ASCII(wc) && isdigit(wc); }
int iswgraph(wint_t wc)  { return ASCII(wc) && isgraph(wc); }
int iswlower(wint_t wc)  { return ASCII(wc) && islower(wc); }
int iswprint(wint_t wc)  { return ASCII(wc) && isprint(wc); }
int iswpunct(wint_t wc)  { return ASCII(wc) && ispunct(wc); }
int iswspace(wint_t wc)  { return ASCII(wc) && isspace(wc); }
int iswupper(wint_t wc)  { return ASCII(wc) && isupper(wc); }
int iswxdigit(wint_t wc) { return ASCII(wc) && isxdigit(wc); }

wint_t towlower(wint_t wc) { return ASCII(wc) ? (wint_t)tolower(wc) : wc; }
wint_t towupper(wint_t wc) { return ASCII(wc) ? (wint_t)toupper(wc) : wc; }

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
