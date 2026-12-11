#include <time.h>
#include <sys/time.h>
#include "syscall.h"

#include <errno.h>
#include <locale.h>
#include <string.h>

/* Base epoch: 2026-01-01 00:00:00 UTC */
#define CYKOS_EPOCH_BASE 1767225600L

static struct tm g_tm_buf;

clock_t clock(void) {
    return (clock_t)__syscall0(SYS_GET_TICKS_MS);
}

/* Wall-clock time from the kernel's real-time clock. (These used to count
 * from a fixed 2026-01-01 at boot, which breaks certificate validity checks
 * and file times.) Kernels without the clock syscalls fall back to that. */
time_t time(time_t* tloc) {
    int r = __syscall1(SYS_TIME, 0);
    time_t now = r > 0 ? (time_t)r
                       : CYKOS_EPOCH_BASE + (time_t)((unsigned int)__syscall0(SYS_GET_TICKS_MS) / 1000u);
    if (tloc) *tloc = now;
    return now;
}

int gettimeofday(struct timeval* tv, struct timezone* tz) {
    if (tv) {
        unsigned int raw[2];
        if (__syscall2(SYS_GETTIMEOFDAY, (int)raw, 0) == 0) {
            tv->tv_sec = (time_t)raw[0];
            tv->tv_usec = (long)raw[1];
        } else {
            unsigned int ms = (unsigned int)__syscall0(SYS_GET_TICKS_MS);
            tv->tv_sec = CYKOS_EPOCH_BASE + (time_t)(ms / 1000u);
            tv->tv_usec = (long)((ms % 1000u) * 1000u);
        }
    }
    if (tz) {
        tz->tz_minuteswest = 0;
        tz->tz_dsttime = 0;
    }
    return 0;
}

int clock_gettime(clockid_t clock_id, struct timespec* tp) {
    if (!tp) {
        errno = EFAULT;
        return -1;
    }
    unsigned int raw[2];
    int r = __syscall2(SYS_CLOCK_GETTIME, (int)clock_id, (int)raw);
    if (r < 0) return __syscall_fail(r, EIO);
    tp->tv_sec = (time_t)raw[0];
    tp->tv_nsec = (long)raw[1];
    return 0;
}

double difftime(time_t time1, time_t time0) {
    return (double)(time1 - time0);
}

static int is_leap_year(int year) {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

struct tm* gmtime(const time_t* timep) {
    static const int mdays[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    time_t t = timep ? *timep : 0;
    long days = t / 86400L;
    long rem = t % 86400L;
    if (rem < 0) { rem += 86400L; days--; }

    g_tm_buf.tm_hour = (int)(rem / 3600L);
    rem %= 3600L;
    g_tm_buf.tm_min = (int)(rem / 60L);
    g_tm_buf.tm_sec = (int)(rem % 60L);
    g_tm_buf.tm_wday = (int)((days + 4L) % 7L);
    if (g_tm_buf.tm_wday < 0) g_tm_buf.tm_wday += 7;

    int year = 1970;
    while (days >= (is_leap_year(year) ? 366 : 365)) {
        days -= is_leap_year(year) ? 366 : 365;
        year++;
    }
    while (days < 0) {
        year--;
        days += is_leap_year(year) ? 366 : 365;
    }
    g_tm_buf.tm_year = year - 1900;
    g_tm_buf.tm_yday = (int)days;

    int mon = 0;
    while (mon < 12) {
        int dim = mdays[mon] + ((mon == 1 && is_leap_year(year)) ? 1 : 0);
        if (days < dim) break;
        days -= dim;
        mon++;
    }
    g_tm_buf.tm_mon = mon;
    g_tm_buf.tm_mday = (int)days + 1;
    g_tm_buf.tm_isdst = 0;
    g_tm_buf.tm_gmtoff = 0;
    g_tm_buf.tm_zone = "UTC";
    return &g_tm_buf;
}

struct tm* localtime(const time_t* timep) {
    return gmtime(timep);
}

struct tm* gmtime_r(const time_t* timep, struct tm* result) {
    struct tm* t = gmtime(timep);
    if (!t || !result) return (void*)0;
    *result = *t;
    return result;
}

struct tm* localtime_r(const time_t* timep, struct tm* result) {
    return gmtime_r(timep, result);
}

char* asctime(const struct tm* tm) {
    static char buf[32];
    if (!tm) return (void*)0;
    strftime(buf, sizeof(buf), "%a %b %d %H:%M:%S %Y\n", tm);
    return buf;
}

char* ctime(const time_t* timep) {
    return asctime(localtime(timep));
}

time_t mktime(struct tm* tm) {
    if (!tm) return (time_t)-1;
    static const int mdays[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int year = tm->tm_year + 1900;
    long days = 0;
    for (int y = 1970; y < year; y++) {
        days += is_leap_year(y) ? 366 : 365;
    }
    for (int m = 0; m < tm->tm_mon && m < 12; m++) {
        days += mdays[m] + ((m == 1 && is_leap_year(year)) ? 1 : 0);
    }
    days += (tm->tm_mday - 1);
    return days * 86400L + tm->tm_hour * 3600L + tm->tm_min * 60L + tm->tm_sec;
}

/* strftime, for the C locale. Conversions: those of C11 and POSIX (%a %A %b
 * %B %c %C %d %D %e %F %g %G %h %H %I %j %m %M %n %p %r %R %S %t %T %u %U
 * %V %w %W %x %X %y %Y %z %Z %%) and the GNU ones %k %l %P %s; the E and O
 * modifiers are accepted and ignored, and the GNU flags - (no padding),
 * _ (pad with spaces), 0 (pad with zeros) and ^ (upper case) are honoured,
 * as is a field width. */

static const char* const ft_days[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char* const ft_months[12] = { "January", "February", "March",     "April",   "May",      "June",
                                           "July",    "August",   "September", "October", "November", "December" };

typedef struct {
    char* s;
    size_t max, pos;
    int overflow;
} ft_out_t;

static void ft_put(ft_out_t* o, char c) {
    if (o->pos + 1 < o->max) o->s[o->pos++] = c;
    else o->overflow = 1;
}

/* Text, padded on the left with spaces to `width`; upper-cased if asked. */
static void ft_text(ft_out_t* o, const char* t, size_t n, int width, int upper) {
    for (int k = (int)n; k < width; k++) ft_put(o, ' ');
    for (size_t i = 0; i < n; i++) ft_put(o, upper && t[i] >= 'a' && t[i] <= 'z' ? (char)(t[i] - 32) : t[i]);
}

/* A number at least `digits` wide, padded with `pad` ('0', ' ' or 0 for
 * none); a field width overrides `digits`. */
static void ft_num(ft_out_t* o, long v, int digits, char pad, int flag, int width) {
    if (flag == '-') pad = 0;
    else if (flag == '_') pad = ' ';
    else if (flag == '0') pad = '0';
    if (width) digits = width;
    char tmp[24];
    int n = 0, neg = v < 0;
    unsigned long u = neg ? 0ul - (unsigned long)v : (unsigned long)v;
    do {
        tmp[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u && n < (int)sizeof(tmp));
    int len = n + neg;
    if (pad == ' ')
        for (; len < digits; len++) ft_put(o, ' ');
    if (neg) ft_put(o, '-');
    if (pad == '0')
        for (; len < digits; len++) ft_put(o, '0');
    while (n) ft_put(o, tmp[--n]);
}

static int ft_is_leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

/* The ISO 8601 week-based year and week number of tm. */
static void ft_iso_week(const struct tm* tm, int* year_out, int* week_out) {
    int year = tm->tm_year + 1900;
    int wday = (tm->tm_wday + 6) % 7; /* Monday 0 */
    int week = (tm->tm_yday - wday + 10) / 7;
    if (week < 1) {
        year--;
        int days = ft_is_leap(year) ? 366 : 365;
        week = (tm->tm_yday + days - wday + 10) / 7;
    } else {
        int days = ft_is_leap(year) ? 366 : 365;
        if (tm->tm_yday - wday + 3 >= days) { /* Thursday of this week is next year */
            year++;
            week = 1;
        }
    }
    *year_out = year;
    *week_out = week;
}

static void ft_format(ft_out_t* o, const char* f, const struct tm* tm) {
    for (; *f && !o->overflow; f++) {
        if (*f != '%') {
            ft_put(o, *f);
            continue;
        }
        const char* start = f;
        f++;
        int flag = 0, width = 0, upper = 0;
        while (*f == '-' || *f == '_' || *f == '0' || *f == '^' || *f == '#') {
            if (*f == '^') upper = 1;
            else if (*f != '#') flag = *f;
            f++;
        }
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        if (*f == 'E' || *f == 'O') f++;
        int mon = tm->tm_mon >= 0 && tm->tm_mon < 12 ? tm->tm_mon : -1;
        int wday = tm->tm_wday >= 0 && tm->tm_wday < 7 ? tm->tm_wday : -1;
        int hour12 = tm->tm_hour % 12 ? tm->tm_hour % 12 : 12;
        const char* t;
        switch (*f) {
        case 'a': t = wday < 0 ? "?" : ft_days[wday]; ft_text(o, t, wday < 0 ? 1 : 3, width, upper); break;
        case 'A': t = wday < 0 ? "?" : ft_days[wday]; ft_text(o, t, strlen(t), width, upper); break;
        case 'b':
        case 'h': t = mon < 0 ? "?" : ft_months[mon]; ft_text(o, t, mon < 0 ? 1 : 3, width, upper); break;
        case 'B': t = mon < 0 ? "?" : ft_months[mon]; ft_text(o, t, strlen(t), width, upper); break;
        case 'c': ft_format(o, "%a %b %e %H:%M:%S %Y", tm); break;
        case 'C': ft_num(o, (tm->tm_year + 1900) / 100, 2, '0', flag, width); break;
        case 'd': ft_num(o, tm->tm_mday, 2, '0', flag, width); break;
        case 'D': ft_format(o, "%m/%d/%y", tm); break;
        case 'e': ft_num(o, tm->tm_mday, 2, ' ', flag, width); break;
        case 'F': ft_format(o, "%Y-%m-%d", tm); break;
        case 'g':
        case 'G': {
            int y, w;
            ft_iso_week(tm, &y, &w);
            if (*f == 'g') ft_num(o, ((y % 100) + 100) % 100, 2, '0', flag, width);
            else ft_num(o, y, 1, '0', flag, width);
            break;
        }
        case 'H': ft_num(o, tm->tm_hour, 2, '0', flag, width); break;
        case 'I': ft_num(o, hour12, 2, '0', flag, width); break;
        case 'j': ft_num(o, tm->tm_yday + 1, 3, '0', flag, width); break;
        case 'k': ft_num(o, tm->tm_hour, 2, ' ', flag, width); break;
        case 'l': ft_num(o, hour12, 2, ' ', flag, width); break;
        case 'm': ft_num(o, tm->tm_mon + 1, 2, '0', flag, width); break;
        case 'M': ft_num(o, tm->tm_min, 2, '0', flag, width); break;
        case 'n': ft_put(o, '\n'); break;
        case 'p': ft_text(o, tm->tm_hour < 12 ? "AM" : "PM", 2, width, 0); break;
        case 'P': ft_text(o, tm->tm_hour < 12 ? "am" : "pm", 2, width, 0); break;
        case 'r': ft_format(o, "%I:%M:%S %p", tm); break;
        case 'R': ft_format(o, "%H:%M", tm); break;
        case 's': {
            struct tm copy = *tm;
            ft_num(o, (long)timegm(&copy) - tm->tm_gmtoff, 1, '0', flag, width);
            break;
        }
        case 'S': ft_num(o, tm->tm_sec, 2, '0', flag, width); break;
        case 't': ft_put(o, '\t'); break;
        case 'T': ft_format(o, "%H:%M:%S", tm); break;
        case 'u': ft_num(o, wday == 0 ? 7 : wday, 1, '0', flag, width); break;
        case 'U': ft_num(o, (tm->tm_yday + 7 - tm->tm_wday) / 7, 2, '0', flag, width); break;
        case 'V': {
            int y, w;
            ft_iso_week(tm, &y, &w);
            ft_num(o, w, 2, '0', flag, width);
            break;
        }
        case 'w': ft_num(o, tm->tm_wday, 1, '0', flag, width); break;
        case 'W': ft_num(o, (tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7, 2, '0', flag, width); break;
        case 'x': ft_format(o, "%m/%d/%y", tm); break;
        case 'X': ft_format(o, "%H:%M:%S", tm); break;
        case 'y': ft_num(o, ((tm->tm_year + 1900) % 100 + 100) % 100, 2, '0', flag, width); break;
        case 'Y': ft_num(o, tm->tm_year + 1900, 1, '0', flag, width); break;
        case 'z': {
            long off = tm->tm_gmtoff;
            ft_put(o, off < 0 ? '-' : '+');
            if (off < 0) off = -off;
            ft_num(o, off / 3600 * 100 + off / 60 % 60, 4, '0', 0, 0);
            break;
        }
        case 'Z': t = tm->tm_zone ? tm->tm_zone : "UTC"; ft_text(o, t, strlen(t), width, upper); break;
        case '%': ft_put(o, '%'); break;
        case 0: f--; /* a lone % at the end: copied */ /* fall through */
        default:
            for (const char* c = start; c <= f; c++) ft_put(o, *c);
            break;
        }
    }
}

size_t strftime(char* s, size_t max, const char* format, const struct tm* tm) {
    if (!s || max == 0 || !format || !tm) return 0;
    ft_out_t o = { s, max, 0, 0 };
    ft_format(&o, format, tm);
    if (o.overflow) {
        s[0] = '\0';
        return 0;
    }
    s[o.pos] = '\0';
    return o.pos;
}

size_t strftime_l(char* s, size_t max, const char* format, const struct tm* tm, locale_t loc) {
    (void)loc; /* every locale formats times as the C locale does */
    return strftime(s, max, format, tm);
}

int timespec_get(struct timespec* ts, int base) {
    if (base != TIME_UTC || clock_gettime(CLOCK_REALTIME, ts) != 0) return 0;
    return base;
}

int clock_getres(clockid_t clock_id, struct timespec* res) {
    (void)clock_id;
    if (res) {
        res->tv_sec = 0;
        res->tv_nsec = 1000000;   /* the system clock ticks in milliseconds */
    }
    return 0;
}

/* Sleeps are rounded up to whole milliseconds. A signal does not cut a
 * sleep short (its handler runs when the sleep ends), so *rem is always
 * zero. */
int nanosleep(const struct timespec* req, struct timespec* rem) {
    if (!req || req->tv_nsec < 0 || req->tv_nsec >= 1000000000L || req->tv_sec < 0) {
        errno = EINVAL;
        return -1;
    }
    /* tv_nsec + 999999 < 2^31: a 32-bit division, so programs linked
     * without libgcc need no __udivdi3. */
    unsigned long long ms = (unsigned long long)req->tv_sec * 1000ull +
                            (unsigned long)(req->tv_nsec + 999999L) / 1000000ul;
    while (ms > 0) {
        unsigned int chunk = ms > 0x7FFFFFFFull ? 0x7FFFFFFFu : (unsigned int)ms;
        __syscall1(SYS_MSLEEP, (int)chunk);
        ms -= chunk;
    }
    if (rem) { rem->tv_sec = 0; rem->tv_nsec = 0; }
    return 0;
}

int clock_nanosleep(clockid_t clock_id, int flags, const struct timespec* req, struct timespec* rem) {
    if (!(flags & TIMER_ABSTIME)) return nanosleep(req, rem) == 0 ? 0 : errno;
    struct timespec now, delta;
    if (clock_gettime(clock_id, &now) != 0) return errno;
    delta.tv_sec = req->tv_sec - now.tv_sec;
    delta.tv_nsec = req->tv_nsec - now.tv_nsec;
    if (delta.tv_nsec < 0) { delta.tv_sec--; delta.tv_nsec += 1000000000L; }
    if (delta.tv_sec < 0) return 0;
    return nanosleep(&delta, NULL) == 0 ? 0 : errno;
}

char* tzname[2] = { (char*)"UTC", (char*)"UTC" };
long timezone = 0;
int daylight = 0;

void tzset(void) {
}

int getitimer(int which, struct itimerval* value) {
    if (which < ITIMER_REAL || which > ITIMER_PROF || !value) {
        errno = EINVAL;
        return -1;
    }
    value->it_interval.tv_sec = value->it_interval.tv_usec = 0;
    value->it_value.tv_sec = value->it_value.tv_usec = 0;
    return 0;
}

int setitimer(int which, const struct itimerval* value, struct itimerval* old) {
    (void)which; (void)value; (void)old;
    errno = ENOSYS;
    return -1;
}
