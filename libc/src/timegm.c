#include <time.h>
#include <errno.h>

/* timegm(): the inverse of gmtime() (C23; BSD and GNU before that). Fields
 * out of range are normalised as mktime() does; tm is updated to match. */
time_t timegm(struct tm* tm) {
    long long year = (long long)tm->tm_year + 1900;
    long long mon = tm->tm_mon;
    year += mon / 12;
    mon %= 12;
    if (mon < 0) { mon += 12; year--; }
    /* Days from 1970-01-01 to the first of the month (proleptic Gregorian). */
    long long y = year - (mon < 2);
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long mp = (mon + 10) % 12;                     /* March = 0 (mon is 0-based) */
    long long doy = (153 * mp + 2) / 5;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long long days = era * 146097 + doe - 719468;
    long long secs = ((days + tm->tm_mday - 1) * 24 + tm->tm_hour) * 3600LL
                     + (long long)tm->tm_min * 60 + tm->tm_sec;
    if (secs != (long long)(time_t)secs) {            /* does not fit time_t */
        errno = EOVERFLOW;
        return (time_t)-1;
    }
    time_t t = (time_t)secs;
    struct tm* norm = gmtime(&t);
    if (norm) *tm = *norm;
    return t;
}
