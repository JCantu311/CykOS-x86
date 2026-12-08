/* Locales. CykOS has two character sets: the "C" ("POSIX") locale, where a
 * byte is a character, and UTF-8, which every other locale name selects
 * ("C.UTF-8", "en_US.UTF-8", ...). setlocale(cat, "") reads LC_ALL, then
 * LC_<category>, then LANG, and defaults to "C.UTF-8". Collation, numeric,
 * monetary and time formats are always those of the "C" locale. */
#include <locale.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include "locale_impl.h"

int __cykos_ctype_utf8 = 0;

#define CATEGORY_COUNT 7
#define NAME_MAX_LEN 64
static char g_names[CATEGORY_COUNT][NAME_MAX_LEN] = {
    "C", "C", "C", "C", "C", "C", "C"
};
static char g_all_name[CATEGORY_COUNT * (NAME_MAX_LEN + 1)];

static struct lconv g_lconv = {
    .decimal_point     = ".",
    .thousands_sep     = "",
    .grouping          = "",
    .int_curr_symbol   = "",
    .currency_symbol   = "",
    .mon_decimal_point = "",
    .mon_thousands_sep = "",
    .mon_grouping      = "",
    .positive_sign     = "",
    .negative_sign     = "",
    .int_frac_digits   = 127,
    .frac_digits       = 127,
    .p_cs_precedes     = 127,
    .p_sep_by_space    = 127,
    .n_cs_precedes     = 127,
    .n_sep_by_space    = 127,
    .p_sign_posn       = 127,
    .n_sign_posn       = 127,
};

static const char* const g_env_names[CATEGORY_COUNT] = {
    "LC_ALL", "LC_COLLATE", "LC_CTYPE", "LC_MONETARY",
    "LC_NUMERIC", "LC_TIME", "LC_MESSAGES"
};

static int is_utf8_name(const char* name) {
    for (const char* p = name; *p; p++) {
        if (strncasecmp(p, "utf-8", 5) == 0 || strncasecmp(p, "utf8", 4) == 0)
            return 1;
    }
    return 0;
}

/* The canonical name of a supported locale, or NULL. */
static const char* resolve(const char* name) {
    if (strcmp(name, "C") == 0 || strcmp(name, "POSIX") == 0) return "C";
    if (strlen(name) >= NAME_MAX_LEN) return NULL;
    if (is_utf8_name(name)) return name;
    return NULL;
}

static const char* from_environment(int category) {
    const char* v = getenv("LC_ALL");
    if (!v || !*v) v = getenv(g_env_names[category]);
    if (!v || !*v) v = getenv("LANG");
    if (!v || !*v) v = "C.UTF-8";
    return v;
}

static void set_category(int category, const char* name) {
    strcpy(g_names[category], name);
    if (category == LC_CTYPE) __cykos_ctype_utf8 = strcmp(name, "C") != 0;
}

static const char* query_all(void) {
    int same = 1;
    for (int c = 2; c < CATEGORY_COUNT; c++)
        if (strcmp(g_names[c], g_names[1]) != 0) same = 0;
    if (same) return g_names[1];
    /* Mixed: a string setlocale(LC_ALL, ...) accepts back. */
    g_all_name[0] = '\0';
    for (int c = 1; c < CATEGORY_COUNT; c++) {
        if (c > 1) strcat(g_all_name, ";");
        strcat(g_all_name, g_names[c]);
    }
    return g_all_name;
}

char* setlocale(int category, const char* locale) {
    if (category < 0 || category >= CATEGORY_COUNT) {
        errno = EINVAL;
        return NULL;
    }
    if (!locale) return (char*)(category == LC_ALL ? query_all() : g_names[category]);

    if (category != LC_ALL) {
        const char* name = resolve(*locale ? locale : from_environment(category));
        if (!name) return NULL;
        set_category(category, name);
        return g_names[category];
    }

    /* LC_ALL: one name, "" (each category from the environment), or the
     * ';'-separated list query_all() returns. */
    const char* names[CATEGORY_COUNT];
    char list[sizeof(g_all_name)];
    if (*locale && strchr(locale, ';')) {
        if (strlen(locale) >= sizeof(list)) return NULL;
        strcpy(list, locale);
        char* p = list;
        for (int c = 1; c < CATEGORY_COUNT; c++) {
            char* sep = strchr(p, ';');
            if (sep) *sep = '\0';
            else if (c != CATEGORY_COUNT - 1) return NULL;
            names[c] = resolve(p);
            if (!names[c]) return NULL;
            p = sep ? sep + 1 : p + strlen(p);
        }
    } else {
        for (int c = 1; c < CATEGORY_COUNT; c++) {
            names[c] = resolve(*locale ? locale : from_environment(c));
            if (!names[c]) return NULL;
        }
    }
    for (int c = 1; c < CATEGORY_COUNT; c++) {
        char copy[NAME_MAX_LEN];
        strcpy(copy, names[c]);          /* names may point into g_names */
        set_category(c, copy);
    }
    return (char*)query_all();
}

struct lconv* localeconv(void) {
    return &g_lconv;
}

size_t __ctype_get_mb_cur_max(void) {
    return __cykos_ctype_utf8 ? 4 : 1;
}
