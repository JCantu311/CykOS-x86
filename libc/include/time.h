#ifndef _TIME_H
#define _TIME_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <sys/types.h>

typedef long clock_t;

#define CLOCKS_PER_SEC 1000

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
    long tm_gmtoff;       /* seconds east of UTC (BSD/GNU); CykOS keeps UTC */
    const char* tm_zone;  /* time zone abbreviation (BSD/GNU) */
};

struct timespec {
    time_t tv_sec;
    long tv_nsec;
};

typedef int clockid_t;
#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_RAW      4
#define CLOCK_BOOTTIME           7

int clock_gettime(clockid_t clock_id, struct timespec* tp);
clock_t clock(void);
time_t time(time_t* tloc);
double difftime(time_t time1, time_t time0);
struct tm* gmtime(const time_t* timep);
struct tm* localtime(const time_t* timep);
struct tm* gmtime_r(const time_t* timep, struct tm* result);
struct tm* localtime_r(const time_t* timep, struct tm* result);
char* asctime(const struct tm* tm);
char* ctime(const time_t* timep);
time_t mktime(struct tm* tm);
size_t strftime(char* s, size_t max, const char* format, const struct tm* tm);
/* POSIX: the second form takes a locale_t (<locale.h>); every locale formats
 * times as the C locale does. */
struct __cykos_locale;
size_t strftime_l(char* s, size_t max, const char* format, const struct tm* tm, struct __cykos_locale* locale);
char*  strptime(const char* s, const char* format, struct tm* tm);
time_t timegm(struct tm* tm);

#define TIME_UTC 1
int timespec_get(struct timespec* ts, int base);
int nanosleep(const struct timespec* req, struct timespec* rem);
int clock_nanosleep(clockid_t clock_id, int flags, const struct timespec* req, struct timespec* rem);
int clock_getres(clockid_t clock_id, struct timespec* res);
#define TIMER_ABSTIME 1

/* Time zones: CykOS keeps UTC. */
extern char* tzname[2];
extern long timezone;
extern int daylight;
void tzset(void);

#ifdef __cplusplus
}
#endif

#endif /* _TIME_H */
