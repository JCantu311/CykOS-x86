/* getopt(), getopt_long() and getopt_long_only() with GNU semantics:
 *
 * - Arguments are permuted so that options may follow operands
 *   ("prog file -x"); when parsing ends, optind is the first operand. A
 *   leading '+' in optstring, or POSIXLY_CORRECT in the environment, stops
 *   at the first operand instead; a leading '-' returns each operand as the
 *   argument of option 1.
 * - A ':' after any '+'/'-' prefix makes missing arguments return ':' and
 *   suppresses messages; otherwise opterr controls the messages.
 * - Setting optind to 0 restarts parsing from argv[1].
 * - Long options may be abbreviated to any unambiguous prefix.
 */
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char* optarg = NULL;
int optind = 1;
int opterr = 1;
int optopt = '?';

static int g_initialized;
static const char* g_nextchar;       /* rest of the current "-abc" cluster */
static int g_first_nonopt;            /* operands skipped so far: [first, last) */
static int g_last_nonopt;
static enum { PERMUTE, REQUIRE_ORDER, RETURN_IN_ORDER } g_ordering;

/* Moves the block of operands [g_first_nonopt, g_last_nonopt) after the
 * options in [g_last_nonopt, optind), keeping both in their order. */
static void exchange(char** argv) {
    int bottom = g_first_nonopt, middle = g_last_nonopt, top = optind;
    while (top > middle && middle > bottom) {
        if (top - middle > middle - bottom) {
            int len = middle - bottom;
            for (int i = 0; i < len; i++) {
                char* t = argv[bottom + i];
                argv[bottom + i] = argv[top - len + i];
                argv[top - len + i] = t;
            }
            top -= len;
        } else {
            int len = top - middle;
            for (int i = 0; i < len; i++) {
                char* t = argv[bottom + i];
                argv[bottom + i] = argv[middle + i];
                argv[middle + i] = t;
            }
            bottom += len;
        }
    }
    g_first_nonopt += optind - g_last_nonopt;
    g_last_nonopt = optind;
}

static const char* initialize(const char* optstring) {
    g_first_nonopt = g_last_nonopt = optind;
    g_nextchar = NULL;
    if (optstring[0] == '-') { g_ordering = RETURN_IN_ORDER; optstring++; }
    else if (optstring[0] == '+') { g_ordering = REQUIRE_ORDER; optstring++; }
    else if (getenv("POSIXLY_CORRECT")) g_ordering = REQUIRE_ORDER;
    else g_ordering = PERMUTE;
    g_initialized = 1;
    return optstring;
}

static int is_operand(char* const argv[], int i) {
    return argv[i][0] != '-' || argv[i][1] == '\0';
}

/* Handles "--name[=value]" (or "-name" for getopt_long_only) starting at
 * g_nextchar. Returns the option's result, or -2 if long_only should fall
 * back to a short option. */
static int long_option(int argc, char** argv, const char* optstring,
                       const struct option* longopts, int* longindex,
                       int long_only, int print_errors, const char* prefix) {
    const char* name = g_nextchar;
    const char* end = name;
    optarg = NULL;                           /* "-W name" left the name here */
    while (*end && *end != '=') end++;
    size_t len = (size_t)(end - name);
    int found = -1, exact = 0, ambiguous = 0;
    for (int i = 0; longopts[i].name; i++) {
        if (strncmp(longopts[i].name, name, len) != 0) continue;
        if (strlen(longopts[i].name) == len) { found = i; exact = 1; break; }
        if (found < 0) found = i;
        else if (long_only || longopts[i].has_arg != longopts[found].has_arg ||
                 longopts[i].flag != longopts[found].flag ||
                 longopts[i].val != longopts[found].val) ambiguous = 1;
    }
    if (ambiguous && !exact) {
        if (print_errors) {
            fprintf(stderr, "%s: option '%s%.*s' is ambiguous; possibilities:", argv[0], prefix, (int)len, name);
            for (int i = 0; longopts[i].name; i++)
                if (strncmp(longopts[i].name, name, len) == 0)
                    fprintf(stderr, " '%s%s'", prefix, longopts[i].name);
            fputc('\n', stderr);
        }
        g_nextchar = NULL;
        optind++;
        optopt = 0;
        return '?';
    }
    if (found < 0) {
        /* getopt_long_only: "-x" that is not a long option may be short. */
        if (long_only && argv[optind][1] != '-' && strchr(optstring, *g_nextchar)) return -2;
        if (print_errors)
            fprintf(stderr, "%s: unrecognized option '%s%s'\n", argv[0], prefix, name);
        g_nextchar = NULL;
        optind++;
        optopt = 0;
        return '?';
    }
    const struct option* o = &longopts[found];
    optind++;
    g_nextchar = NULL;
    if (*end == '=') {
        if (o->has_arg == no_argument) {
            if (print_errors)
                fprintf(stderr, "%s: option '%s%s' doesn't allow an argument\n", argv[0], prefix, o->name);
            optopt = o->val;
            return '?';
        }
        optarg = (char*)end + 1;
    } else if (o->has_arg == required_argument) {
        if (optind < argc) {
            optarg = argv[optind++];
        } else {
            if (print_errors)
                fprintf(stderr, "%s: option '%s%s' requires an argument\n", argv[0], prefix, o->name);
            optopt = o->val;
            return optstring[0] == ':' ? ':' : '?';
        }
    }
    if (longindex) *longindex = found;
    if (o->flag) {
        *o->flag = o->val;
        return 0;
    }
    return o->val;
}

static int getopt_internal(int argc, char* const argv_const[], const char* optstring,
                           const struct option* longopts, int* longindex, int long_only) {
    char** argv = (char**)argv_const;   /* GNU getopt permutes argv in place */
    optarg = NULL;
    if (argc < 1 || !optstring) return -1;
    if (optind == 0 || !g_initialized) {
        if (optind == 0) optind = 1;
        optstring = initialize(optstring);
    } else if (optstring[0] == '-' || optstring[0] == '+') {
        optstring++;
    }
    int print_errors = opterr && optstring[0] != ':';

    if (!g_nextchar || !*g_nextchar) {
        /* Keep the operand block consistent if the caller moved optind. */
        if (g_last_nonopt > optind) g_last_nonopt = optind;
        if (g_first_nonopt > optind) g_first_nonopt = optind;

        if (g_ordering == PERMUTE) {
            if (g_first_nonopt != g_last_nonopt && g_last_nonopt != optind) exchange(argv);
            else if (g_last_nonopt != optind) g_first_nonopt = optind;
            while (optind < argc && is_operand(argv, optind)) optind++;
            g_last_nonopt = optind;
        }
        if (optind != argc && strcmp(argv[optind], "--") == 0) {
            optind++;
            if (g_first_nonopt != g_last_nonopt && g_last_nonopt != optind) exchange(argv);
            else if (g_first_nonopt == g_last_nonopt) g_first_nonopt = optind;
            g_last_nonopt = argc;
            optind = argc;
        }
        if (optind == argc) {
            if (g_first_nonopt != g_last_nonopt) optind = g_first_nonopt;
            return -1;
        }
        if (is_operand(argv, optind)) {
            if (g_ordering == REQUIRE_ORDER) return -1;
            optarg = argv[optind++];
            return 1;                         /* RETURN_IN_ORDER */
        }
        /* A new option element. */
        if (longopts && argv[optind][1] == '-') {
            g_nextchar = argv[optind] + 2;
            return long_option(argc, argv, optstring, longopts, longindex, long_only, print_errors, "--");
        }
        g_nextchar = argv[optind] + 1;
        if (longopts && long_only && (argv[optind][2] || !strchr(optstring, argv[optind][1]))) {
            /* "-abc" is a long option if it matches one, else short options
             * (a lone "-x" naming a short option is always the short one). */
            int r = long_option(argc, argv, optstring, longopts, longindex, 1, print_errors, "-");
            if (r != -2) return r;
        }
    }

    /* Next short option in the current cluster. */
    char c = *g_nextchar++;
    const char* spec = strchr(optstring, c);
    if (*g_nextchar == '\0') optind++;
    if (!spec || c == ':' || c == ';') {
        if (print_errors) fprintf(stderr, "%s: invalid option -- '%c'\n", argv[0], c);
        optopt = (unsigned char)c;
        return '?';
    }
    if (spec[0] == 'W' && spec[1] == ';' && longopts) {
        /* "-W foo" means "--foo". */
        if (*g_nextchar) {
            optarg = (char*)g_nextchar;
            optind++;
        } else if (optind < argc) {
            optarg = argv[optind++];
        } else {
            if (print_errors) fprintf(stderr, "%s: option requires an argument -- '%c'\n", argv[0], c);
            optopt = (unsigned char)c;
            g_nextchar = NULL;
            return optstring[0] == ':' ? ':' : '?';
        }
        g_nextchar = optarg;
        optind--;                            /* long_option() counts the element */
        return long_option(argc, argv, optstring, longopts, longindex, 0, print_errors, "-W ");
    }
    if (spec[1] == ':') {
        if (spec[2] == ':') {                /* optional argument: only "-xVALUE" */
            if (*g_nextchar) {
                optarg = (char*)g_nextchar;
                optind++;
            }
        } else if (*g_nextchar) {
            optarg = (char*)g_nextchar;
            optind++;
        } else if (optind < argc) {
            optarg = argv[optind++];
        } else {
            if (print_errors) fprintf(stderr, "%s: option requires an argument -- '%c'\n", argv[0], c);
            optopt = (unsigned char)c;
            g_nextchar = NULL;
            return optstring[0] == ':' ? ':' : '?';
        }
        g_nextchar = NULL;
    }
    return (unsigned char)c;
}

int getopt(int argc, char* const argv[], const char* optstring) {
    return getopt_internal(argc, argv, optstring, NULL, NULL, 0);
}

int getopt_long(int argc, char* const argv[], const char* optstring,
                const struct option* longopts, int* longindex) {
    return getopt_internal(argc, argv, optstring, longopts, longindex, 0);
}

int getopt_long_only(int argc, char* const argv[], const char* optstring,
                     const struct option* longopts, int* longindex) {
    return getopt_internal(argc, argv, optstring, longopts, longindex, 1);
}
