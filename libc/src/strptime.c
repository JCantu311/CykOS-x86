/* strptime() for the C locale: the POSIX conversions (%a %A %b %B %h %c %C
 * %d %e %D %H %I %j %m %M %n %t %p %r %R %S %T %x %X %y %Y %%) plus %z and
 * %s from GNU. Whitespace in the format matches any amount of whitespace. */
#include <time.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>

static const char* const g_days[7] = {
    "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char* const g_months[12] = {
    "January", "February", "March", "April", "May", "June", "July",
    "August", "September", "October", "November", "December" };

/* Reads a decimal number of at most `width` digits in [lo, hi]. */
static const char* number(const char* s, int width, int lo, int hi, int* out) {
    while (isspace((unsigned char)*s)) s++;
    int v = 0, n = 0;
    while (n < width && isdigit((unsigned char)*s)) {
        v = v * 10 + (*s++ - '0');
        n++;
    }
    if (n == 0 || v < lo || v > hi) return NULL;
    *out = v;
    return s;
}

/* Matches a full or three-letter name from `names`; returns the index. */
static const char* name(const char* s, const char* const* names, int count, int* out) {
    for (int i = 0; i < count; i++) {
        size_t full = strlen(names[i]);
        if (strncasecmp(s, names[i], full) == 0) { *out = i; return s + full; }
    }
    for (int i = 0; i < count; i++) {
        if (strncasecmp(s, names[i], 3) == 0) { *out = i; return s + 3; }
    }
    return NULL;
}

static int is_leap(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

char* strptime(const char* s, const char* format, struct tm* tm) {
    int century = -1, year_in_century = -1, pm = -1, hour12 = -1;
    int have_yday = 0, have_mon = 0, have_mday = 0, have_year = 0;
    int v;
    for (const char* f = format; *f; f++) {
        if (isspace((unsigned char)*f)) {
            while (isspace((unsigned char)*s)) s++;
            continue;
        }
        if (*f != '%') {
            if (*s != *f) return NULL;
            s++;
            continue;
        }
        f++;
        if (*f == 'E' || *f == 'O') f++;          /* alternative forms: same as plain */
        switch (*f) {
        case '%': if (*s != '%') return NULL; s++; break;
        case 'n': case 't': while (isspace((unsigned char)*s)) s++; break;
        case 'a': case 'A':
            if (!(s = name(s, g_days, 7, &v))) return NULL;
            tm->tm_wday = v;
            break;
        case 'b': case 'B': case 'h':
            if (!(s = name(s, g_months, 12, &v))) return NULL;
            tm->tm_mon = v; have_mon = 1;
            break;
        case 'c':
            if (!(s = strptime(s, "%a %b %e %H:%M:%S %Y", tm))) return NULL;
            have_mon = have_mday = have_year = 1;
            break;
        case 'C':
            if (!(s = number(s, 2, 0, 99, &century))) return NULL;
            have_year = 1;
            break;
        case 'd': case 'e':
            if (!(s = number(s, 2, 1, 31, &v))) return NULL;
            tm->tm_mday = v; have_mday = 1;
            break;
        case 'D':
            if (!(s = strptime(s, "%m/%d/%y", tm))) return NULL;
            have_mon = have_mday = have_year = 1;
            break;
        case 'H':
            if (!(s = number(s, 2, 0, 23, &v))) return NULL;
            tm->tm_hour = v; hour12 = -1;
            break;
        case 'I':
            if (!(s = number(s, 2, 1, 12, &v))) return NULL;
            hour12 = v;
            break;
        case 'j':
            if (!(s = number(s, 3, 1, 366, &v))) return NULL;
            tm->tm_yday = v - 1; have_yday = 1;
            break;
        case 'm':
            if (!(s = number(s, 2, 1, 12, &v))) return NULL;
            tm->tm_mon = v - 1; have_mon = 1;
            break;
        case 'M':
            if (!(s = number(s, 2, 0, 59, &v))) return NULL;
            tm->tm_min = v;
            break;
        case 'p':
            while (isspace((unsigned char)*s)) s++;
            if (strncasecmp(s, "AM", 2) == 0) pm = 0;
            else if (strncasecmp(s, "PM", 2) == 0) pm = 1;
            else return NULL;
            s += 2;
            break;
        case 'r':
            if (!(s = strptime(s, "%I:%M:%S %p", tm))) return NULL;
            break;
        case 'R':
            if (!(s = strptime(s, "%H:%M", tm))) return NULL;
            break;
        case 's': {                                /* GNU: seconds since the epoch */
            while (isspace((unsigned char)*s)) s++;
            long long secs = 0;
            int neg = *s == '-';
            if (*s == '-' || *s == '+') s++;
            if (!isdigit((unsigned char)*s)) return NULL;
            while (isdigit((unsigned char)*s)) secs = secs * 10 + (*s++ - '0');
            time_t t = (time_t)(neg ? -secs : secs);
            struct tm* lt = localtime(&t);
            if (!lt) return NULL;
            *tm = *lt;
            break;
        }
        case 'S':
            if (!(s = number(s, 2, 0, 60, &v))) return NULL;
            tm->tm_sec = v;
            break;
        case 'T': case 'X':
            if (!(s = strptime(s, "%H:%M:%S", tm))) return NULL;
            break;
        case 'u':
            if (!(s = number(s, 1, 1, 7, &v))) return NULL;
            tm->tm_wday = v % 7;
            break;
        case 'w':
            if (!(s = number(s, 1, 0, 6, &v))) return NULL;
            tm->tm_wday = v;
            break;
        case 'x':
            if (!(s = strptime(s, "%m/%d/%y", tm))) return NULL;
            have_mon = have_mday = have_year = 1;
            break;
        case 'y':
            if (!(s = number(s, 2, 0, 99, &year_in_century))) return NULL;
            have_year = 1;
            break;
        case 'Y': {
            while (isspace((unsigned char)*s)) s++;
            int neg = 0;
            if (*s == '-' || *s == '+') { neg = *s == '-'; s++; }
            if (!(s = number(s, 4, 0, 9999, &v))) return NULL;
            tm->tm_year = (neg ? -v : v) - 1900;
            century = year_in_century = -1;
            have_year = 1;
            break;
        }
        case 'z': {                                /* GNU: +hhmm, -hh:mm or Z */
            while (isspace((unsigned char)*s)) s++;
            if (*s == 'Z') { s++; break; }
            if (*s != '+' && *s != '-') return NULL;
            s++;
            int digits = 0;
            while (digits < 4 && (isdigit((unsigned char)*s) || (digits == 2 && *s == ':'))) {
                if (*s != ':') digits++;
                s++;
            }
            if (digits != 2 && digits != 4) return NULL;
            break;                                 /* struct tm has no offset field */
        }
        case 'Z':                                  /* time zone name: skipped */
            while (isalpha((unsigned char)*s)) s++;
            break;
        default:
            return NULL;
        }
    }
    if (century >= 0 || year_in_century >= 0) {
        int yy = year_in_century >= 0 ? year_in_century : 0;
        int cc = century >= 0 ? century : (yy < 69 ? 20 : 19);
        tm->tm_year = cc * 100 + yy - 1900;
    }
    if (hour12 >= 0) tm->tm_hour = (hour12 % 12) + (pm == 1 ? 12 : 0);
    else if (pm == 1 && tm->tm_hour < 12) tm->tm_hour += 12;
    /* Derive the day of the year and the weekday when the date is known. */
    if (have_year && have_mon && have_mday && !have_yday) {
        static const int before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
        int year = tm->tm_year + 1900;
        tm->tm_yday = before[tm->tm_mon] + tm->tm_mday - 1 + (tm->tm_mon > 1 && is_leap(year));
    }
    if (have_year && have_yday && !(have_mon && have_mday)) {
        static const int month_days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        int day = tm->tm_yday, mon = 0;
        while (mon < 11) {
            int len = month_days[mon] + (mon == 1 && is_leap(tm->tm_year + 1900));
            if (day < len) break;
            day -= len;
            mon++;
        }
        tm->tm_mon = mon;
        tm->tm_mday = day + 1;
    }
    if (have_year && (have_yday || (have_mon && have_mday))) {
        int y = tm->tm_year + 1900 - 1;               /* days since 0001-01-01 (Monday) */
        long days = 365L * y + y / 4 - y / 100 + y / 400 + tm->tm_yday;
        tm->tm_wday = (int)((days + 1) % 7);
        if (tm->tm_wday < 0) tm->tm_wday += 7;
    }
    return (char*)s;
}
