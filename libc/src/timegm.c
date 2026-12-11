#include <time.h>
#include <errno.h>

/* timegm(): the inverse of gmtime() (C23; BSD and GNU before that). Fields
 * out of range are normalised as mktime() does; tm is updated to match. */
time_t timegm(struct tm* tm) {
    /* Divisions are 32-bit, so programs linked without libgcc need no
     * __divdi3. A year more than 7 million years from 1970 cannot be
     * brought back into time_t's range by the other fields (tm_mday moves
     * the date by at most about 5.9 million years), so it overflows. */
    long year = (long)(tm->tm_mon / 12);
    long mon = tm->tm_mon % 12;
    if (mon < 0) { mon += 12; year--; }
    long long full_year = (long long)tm->tm_year + 1900 + year;
    if (full_year < 1970 - 7000000LL || full_year > 1970 + 7000000LL) {
        errno = EOVERFLOW;
        return (time_t)-1;
    }
    /* Days from 1970-01-01 to the first of the month (proleptic Gregorian). */
    long y = (long)full_year - (mon < 2);
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long mp = (mon + 10) % 12;                          /* March = 0 (mon is 0-based) */
    long doy = (153 * mp + 2) / 5;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long long days = (long long)era * 146097 + doe - 719468;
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
