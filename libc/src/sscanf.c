/* scanf family: conversions d i u o x X p f F e E g G a A s c [set] n %,
 * assignment suppression (*), field widths and the length modifiers hh h l
 * ll q L j z t. Streams are read one character at a time, so input after the
 * last conversion stays in the stream for the next read. As in other C
 * libraries, only one character of lookahead is pushed back: "1e+x" read by
 * %f consumes "1e+" and fails. */
#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef struct {
    const char* str;     /* string source, or NULL */
    FILE* stream;
    int consumed;        /* characters read, for %n */
} input_t;

static int in_get(input_t* in) {
    int c;
    if (in->str) c = *in->str ? (unsigned char)*in->str++ : EOF;
    else c = fgetc(in->stream);
    if (c != EOF) in->consumed++;
    return c;
}

static void in_unget(input_t* in, int c) {
    if (c == EOF) return;
    in->consumed--;
    if (in->str) in->str--;
    else ungetc(c, in->stream);
}

static int in_skip_space(input_t* in) {
    int c;
    while ((c = in_get(in)) != EOF && isspace(c)) {}
    in_unget(in, c);
    return c;
}

enum { LEN_NONE, LEN_HH, LEN_H, LEN_L, LEN_LL, LEN_BIG_L, LEN_J, LEN_Z, LEN_T };

/* Token collector bounded by the field width and the buffer. */
typedef struct {
    char text[512];
    int len;
    int width;
    int c;               /* current lookahead character */
} token_t;

static void tok_start(token_t* t, input_t* in, int width) {
    t->len = 0;
    t->width = width > 0 && width < (int)sizeof(t->text) - 1 ? width : (int)sizeof(t->text) - 1;
    t->c = in_get(in);
}

/* Appends the lookahead if it satisfies `ok`; returns whether it did. */
static int tok_take(token_t* t, input_t* in, int ok) {
    if (!ok || t->c == EOF || t->len >= t->width) return 0;
    t->text[t->len++] = (char)t->c;
    t->c = in_get(in);
    return 1;
}

static void tok_finish(token_t* t, input_t* in) {
    in_unget(in, t->c);
    t->text[t->len] = '\0';
}

static int is_digit_in(int c, int base) {
    if (c == EOF) return 0;
    if (base <= 10) return c >= '0' && c < '0' + base;
    return isdigit(c) || (tolower(c) >= 'a' && tolower(c) < 'a' + base - 10);
}

/* Reads an integer; returns 0 on a matching failure. */
static int scan_integer(input_t* in, int width, int base, token_t* t) {
    tok_start(t, in, width);
    tok_take(t, in, t->c == '+' || t->c == '-');
    if ((base == 0 || base == 16) && t->c == '0') {
        tok_take(t, in, 1);
        if (tok_take(t, in, t->c == 'x' || t->c == 'X')) base = 16;
        else if (base == 0) base = 8;
    } else if (base == 0) {
        base = 10;
    }
    int digits = t->len && t->text[t->len - 1] == '0';
    while (tok_take(t, in, is_digit_in(t->c, base))) digits = 1;
    tok_finish(t, in);
    return digits ? base : 0;
}

static int take_word(token_t* t, input_t* in, const char* word) {
    int n = 0;
    while (word[n] && tok_take(t, in, tolower(t->c) == word[n])) n++;
    return n;
}

/* Reads a floating-point number in strtod syntax; returns 0 on failure. */
static int scan_float(input_t* in, int width, token_t* t) {
    tok_start(t, in, width);
    tok_take(t, in, t->c == '+' || t->c == '-');
    int c = tolower(t->c);
    if (c == 'i') {
        if (take_word(t, in, "inf") != 3) { tok_finish(t, in); return 0; }
        take_word(t, in, "inity");
    } else if (c == 'n') {
        if (take_word(t, in, "nan") != 3) { tok_finish(t, in); return 0; }
        if (tok_take(t, in, t->c == '(')) {
            while (tok_take(t, in, isalnum(t->c) || t->c == '_')) {}
            tok_take(t, in, t->c == ')');
        }
    } else {
        int base = 10, digits = 0;
        if (t->c == '0') {
            tok_take(t, in, 1);
            digits = 1;
            if (tok_take(t, in, t->c == 'x' || t->c == 'X')) { base = 16; digits = 0; }
        }
        while (tok_take(t, in, is_digit_in(t->c, base))) digits = 1;
        if (tok_take(t, in, t->c == '.')) {
            while (tok_take(t, in, is_digit_in(t->c, base))) digits = 1;
        }
        if (digits && tok_take(t, in, tolower(t->c) == (base == 16 ? 'p' : 'e'))) {
            tok_take(t, in, t->c == '+' || t->c == '-');
            while (tok_take(t, in, isdigit(t->c))) {}
        }
    }
    tok_finish(t, in);
    char* end;
    strtod(t->text, &end);
    return t->len > 0 && *end == '\0';
}

static void store_signed(va_list* ap, int length, long long v) {
    switch (length) {
        case LEN_HH: *va_arg(*ap, signed char*) = (signed char)v; break;
        case LEN_H: *va_arg(*ap, short*) = (short)v; break;
        case LEN_L: *va_arg(*ap, long*) = (long)v; break;
        case LEN_LL: case LEN_BIG_L: case LEN_J: *va_arg(*ap, long long*) = v; break;
        case LEN_Z: *va_arg(*ap, size_t*) = (size_t)v; break;
        case LEN_T: *va_arg(*ap, ptrdiff_t*) = (ptrdiff_t)v; break;
        default: *va_arg(*ap, int*) = (int)v; break;
    }
}

/* Parses a %[ scanset at fmt (just after '['); fills set and returns the
 * character after the closing ']'. */
static const char* parse_scanset(const char* fmt, unsigned char set[256]) {
    int invert = 0;
    if (*fmt == '^') { invert = 1; fmt++; }
    memset(set, 0, 256);
    if (*fmt == ']') { set[']'] = 1; fmt++; }
    while (*fmt && *fmt != ']') {
        unsigned char lo = (unsigned char)*fmt++;
        if (*fmt == '-' && fmt[1] && fmt[1] != ']') {
            unsigned char hi = (unsigned char)fmt[1];
            for (int c = lo; c <= hi; c++) set[c] = 1;
            fmt += 2;
        } else {
            set[lo] = 1;
        }
    }
    if (invert) for (int c = 0; c < 256; c++) set[c] = !set[c];
    return *fmt == ']' ? fmt + 1 : fmt;
}

static int scan(input_t* in, const char* fmt, va_list ap_in) {
    va_list ap;
    va_copy(ap, ap_in);
    int assigned = 0;
    int converted = 0;    /* conversions attempted successfully, for EOF */
    token_t tok;

    while (*fmt) {
        if (isspace((unsigned char)*fmt)) {
            while (isspace((unsigned char)*fmt)) fmt++;
            in_skip_space(in);
            continue;
        }
        if (*fmt != '%' || fmt[1] == '%') {
            if (*fmt == '%') { fmt++; in_skip_space(in); }
            int c = in_get(in);
            if (c != (unsigned char)*fmt) {
                in_unget(in, c);
                if (c == EOF && !converted) { va_end(ap); return EOF; }
                break;
            }
            fmt++;
            continue;
        }

        fmt++;
        int suppress = 0;
        if (*fmt == '*') { suppress = 1; fmt++; }
        int width = 0;
        while (isdigit((unsigned char)*fmt)) width = width * 10 + (*fmt++ - '0');
        int length = LEN_NONE;
        switch (*fmt) {
            case 'h': length = fmt[1] == 'h' ? LEN_HH : LEN_H; fmt += fmt[1] == 'h' ? 2 : 1; break;
            case 'l': length = fmt[1] == 'l' ? LEN_LL : LEN_L; fmt += fmt[1] == 'l' ? 2 : 1; break;
            case 'q': length = LEN_LL; fmt++; break;
            case 'L': length = LEN_BIG_L; fmt++; break;
            case 'j': length = LEN_J; fmt++; break;
            case 'z': length = LEN_Z; fmt++; break;
            case 't': length = LEN_T; fmt++; break;
            default: break;
        }
        char conv = *fmt++;
        if (!conv) break;

        if (conv == 'n') {
            if (!suppress) store_signed(&ap, length, in->consumed);
            continue;
        }
        if (conv != 'c' && conv != '[') {
            if (in_skip_space(in) == EOF) {
                va_end(ap);
                return converted ? assigned : EOF;
            }
        }

        int ok = 1;
        switch (conv) {
            case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'p': {
                int base = conv == 'd' || conv == 'u' ? 10 : conv == 'i' ? 0 : conv == 'o' ? 8 : 16;
                base = scan_integer(in, width, base, &tok);
                if (!base) { ok = 0; break; }
                if (suppress) break;
                if (conv == 'p') {
                    *va_arg(ap, void**) = (void*)(uintptr_t)strtoul(tok.text, NULL, 16);
                } else if (conv == 'd' || conv == 'i') {
                    store_signed(&ap, length, strtoll(tok.text, NULL, base));
                } else {
                    store_signed(&ap, length, (long long)strtoull(tok.text, NULL, base));
                }
                assigned++;
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
                if (!scan_float(in, width, &tok)) { ok = 0; break; }
                if (suppress) break;
                if (length == LEN_L) *va_arg(ap, double*) = strtod(tok.text, NULL);
                else if (length == LEN_BIG_L) *va_arg(ap, long double*) = strtold(tok.text, NULL);
                else *va_arg(ap, float*) = strtof(tok.text, NULL);
                assigned++;
                break;
            }
            case 's': case '[': case 'c': {
                unsigned char set[256];
                if (conv == '[') fmt = parse_scanset(fmt, set);
                int limit = width ? width : (conv == 'c' ? 1 : 0x7FFFFFFF);
                char* out = suppress ? NULL : va_arg(ap, char*);
                wchar_t* wout = NULL;
                if (length == LEN_L) { wout = (wchar_t*)out; out = NULL; }
                /* n counts input bytes; with %l the multibyte characters
                 * are decoded and stored from wn on. */
                int n = 0, wn = 0, at_eof = 0;
                mbstate_t st = {0, 0};
                while (n < limit) {
                    int c = in_get(in);
                    if (c == EOF) { at_eof = 1; break; }
                    if (conv == 's' ? isspace(c) : conv == '[' ? !set[c] : 0) { in_unget(in, c); break; }
                    if (out) out[n] = (char)c;
                    n++;
                    if (length == LEN_L) {
                        char ch = (char)c;
                        wchar_t wc;
                        size_t r = mbrtowc(&wc, &ch, 1, &st);
                        if (r == (size_t)-1) { ok = 0; break; }
                        if (r != (size_t)-2) {
                            if (wout) wout[wn] = wc;
                            wn++;
                        }
                    }
                }
                if (!ok) break;
                if (length == LEN_L && !mbsinit(&st)) { ok = 0; break; }
                if (n == 0 && at_eof) {   /* input failure */
                    va_end(ap);
                    return converted ? assigned : EOF;
                }
                if (n == 0 || (conv == 'c' && n < limit)) { ok = 0; break; }
                if (conv != 'c') {
                    if (out) out[n] = '\0';
                    if (wout) wout[wn] = 0;
                }
                if (!suppress) assigned++;
                break;
            }
            default:
                ok = 0;
                break;
        }
        if (!ok) break;
        converted = 1;
    }
    va_end(ap);
    return assigned;
}

int vsscanf(const char* input, const char* format, va_list ap) {
    if (!input || !format) return EOF;
    input_t in = { input, NULL, 0 };
    return scan(&in, format, ap);
}

int sscanf(const char* input, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vsscanf(input, format, ap);
    va_end(ap);
    return r;
}

int vfscanf(FILE* stream, const char* format, va_list ap) {
    if (!stream || !format) return EOF;
    input_t in = { NULL, stream, 0 };
    return scan(&in, format, ap);
}

int fscanf(FILE* stream, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vfscanf(stream, format, ap);
    va_end(ap);
    return r;
}

int vscanf(const char* format, va_list ap) {
    return vfscanf(stdin, format, ap);
}

int scanf(const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vfscanf(stdin, format, ap);
    va_end(ap);
    return r;
}
