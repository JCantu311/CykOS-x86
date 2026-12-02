#ifndef RTC_H
#define RTC_H

/* Wall-clock time from the CMOS real-time clock (read at boot, UTC). */
void rtc_init(void);
int rtc_is_valid(void);
/* Current time: seconds since 1970-01-01 UTC and microseconds. */
void rtc_now(unsigned int* seconds, unsigned int* microseconds);

#endif
