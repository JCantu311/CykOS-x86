/* fnmatch(): '*', '?', bracket expressions ([abc], [a-z], [!x], [^x],
 * [[:alpha:]] classes) and backslash escapes, with the POSIX flags and GNU's
 * FNM_CASEFOLD and FNM_LEADING_DIR. Characters are single bytes. */
#include <fnmatch.h>
#include <ctype.h>
#include <string.h>

static int fold(int c, int flags) {
    return (flags & FNM_CASEFOLD) ? tolower(c) : c;
}

static int class_match(const char* name, size_t len, int c) {
    static const struct { const char* name; int (*fn)(int); } classes[] = {
        { "alnum", isalnum }, { "alpha", isalpha }, { "cntrl", iscntrl },
        { "digit", isdigit }, { "graph", isgraph }, { "lower", islower },
        { "print", isprint }, { "punct", ispunct }, { "space", isspace },
        { "upper", isupper }, { "xdigit", isxdigit },
    };
    if (len == 5 && strncmp(name, "blank", 5) == 0) return c == ' ' || c == '\t';
    for (unsigned int i = 0; i < sizeof(classes) / sizeof(classes[0]); i++)
        if (strlen(classes[i].name) == len && strncmp(name, classes[i].name, len) == 0)
            return classes[i].fn(c) != 0;
    return 0;
}

/* Matches the bracket expression at *pp against c. Returns 1 or 0 and moves
 * *pp past the closing ']'; returns -1 if the bracket is not closed (the '['
 * is then an ordinary character). */
static int bracket(const char** pp, int c, int flags) {
    const char* p = *pp + 1;
    int negate = 0, matched = 0;
    if (*p == '!' || *p == '^') { negate = 1; p++; }
    int first = 1;
    while (*p && (first || *p != ']')) {
        first = 0;
        if (p[0] == '[' && p[1] == ':') {
            const char* end = strstr(p + 2, ":]");
            if (end) {
                int cc = c;
                if ((flags & FNM_CASEFOLD) && (end - p - 2 == 5) &&
                    (strncmp(p + 2, "upper", 5) == 0 || strncmp(p + 2, "lower", 5) == 0))
                    cc = isalpha(c) ? c : -1;
                if (cc >= 0 && class_match(p + 2, (size_t)(end - p - 2), cc)) matched = 1;
                p = end + 2;
                continue;
            }
        }
        int lo = (unsigned char)*p;
        if (lo == '\\' && !(flags & FNM_NOESCAPE) && p[1]) lo = (unsigned char)*++p;
        p++;
        int hi = lo;
        if (p[0] == '-' && p[1] && p[1] != ']') {
            hi = (unsigned char)p[1];
            p += 2;
            if (hi == '\\' && !(flags & FNM_NOESCAPE) && *p) hi = (unsigned char)*p++;
        }
        if (fold(c, flags) >= fold(lo, flags) && fold(c, flags) <= fold(hi, flags)) matched = 1;
        else if ((flags & FNM_CASEFOLD) && c >= lo && c <= hi) matched = 1;
    }
    if (*p != ']') return -1;
    *pp = p + 1;
    return matched != negate;
}

static int match(const char* p, const char* s, const char* string, int flags) {
    for (;;) {
        int c = (unsigned char)*s;
        int leading_period = c == '.' && (flags & FNM_PERIOD) &&
            (s == string || ((flags & FNM_PATHNAME) && s[-1] == '/'));
        switch (*p) {
        case '\0':
            if (c == '\0') return 0;
            if ((flags & FNM_LEADING_DIR) && c == '/') return 0;
            return FNM_NOMATCH;
        case '?':
            if (c == '\0' || leading_period) return FNM_NOMATCH;
            if (c == '/' && (flags & FNM_PATHNAME)) return FNM_NOMATCH;
            p++; s++;
            continue;
        case '*':
            if (leading_period) return FNM_NOMATCH;
            while (*p == '*') p++;
            if (*p == '\0') {
                if (!(flags & FNM_PATHNAME) || (flags & FNM_LEADING_DIR)) return 0;
                return strchr(s, '/') ? FNM_NOMATCH : 0;
            }
            for (;; s++) {
                if (match(p, s, string, flags & ~FNM_PERIOD) == 0) return 0;
                if (*s == '\0' || (*s == '/' && (flags & FNM_PATHNAME))) return FNM_NOMATCH;
            }
        case '[': {
            if (c == '\0' || leading_period) return FNM_NOMATCH;
            if (c == '/' && (flags & FNM_PATHNAME)) return FNM_NOMATCH;
            const char* q = p;
            int r = bracket(&q, c, flags);
            if (r < 0) {                      /* unclosed: literal '[' */
                if (c != '[') return FNM_NOMATCH;
                p++; s++;
                continue;
            }
            if (!r) return FNM_NOMATCH;
            p = q; s++;
            continue;
        }
        case '\\':
            if (!(flags & FNM_NOESCAPE) && p[1]) p++;
            /* fall through */
        default:
            if (fold(c, flags) != fold((unsigned char)*p, flags)) return FNM_NOMATCH;
            p++; s++;
            continue;
        }
    }
}

int fnmatch(const char* pattern, const char* string, int flags) {
    return match(pattern, string, string, flags);
}
