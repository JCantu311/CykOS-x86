#include "rtc.h"
#include "cykastd.h"
#include "module.h"

/*
 * Wall-clock time. The CMOS real-time clock is read once at boot; after that
 * time advances with the 1 kHz PIT tick. The RTC is assumed to hold UTC, as
 * QEMU and Unix-like systems keep it (a PC set up by Windows keeps local time
 * there instead).
 */

#define CMOS_ADDRESS 0x70
#define CMOS_DATA    0x71

static unsigned int g_boot_epoch;   /* seconds since 1970 at g_boot_ms */
static unsigned int g_boot_ms;
static int g_rtc_valid;

static unsigned char cmos_read(unsigned char reg) {
    outb(CMOS_ADDRESS, (unsigned char)(0x80u | reg));  /* keep NMI disabled while selecting */
    return inb(CMOS_DATA);
}

static int cmos_updating(void) {
    return (cmos_read(0x0A) & 0x80u) != 0;
}

typedef struct {
    unsigned char second, minute, hour, day, month, year, century;
} cmos_time_t;

static void cmos_snapshot(cmos_time_t* t) {
    unsigned int guard = 0;
    while (cmos_updating() && ++guard < 1000000u) { }
    t->second = cmos_read(0x00);
    t->minute = cmos_read(0x02);
    t->hour = cmos_read(0x04);
    t->day = cmos_read(0x07);
    t->month = cmos_read(0x08);
    t->year = cmos_read(0x09);
    t->century = cmos_read(0x32);
}

static unsigned int bcd(unsigned char v) {
    return (v & 0x0Fu) + ((v >> 4) * 10u);
}

/* Days from 1970-01-01 to the given civil date (proleptic Gregorian). */
static unsigned int days_from_civil(unsigned int y, unsigned int m, unsigned int d) {
    y -= m <= 2;
    unsigned int era = y / 400u;
    unsigned int yoe = y - era * 400u;
    unsigned int doy = (153u * (m + (m > 2 ? (unsigned int)-3 : 9u)) + 2u) / 5u + d - 1u;
    unsigned int doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097u + doe - 719468u;
}

void rtc_init(void) {
    cmos_time_t a, b;
    /* Read until two consecutive snapshots agree (no update in between). */
    cmos_snapshot(&a);
    for (int tries = 0; tries < 5; tries++) {
        cmos_snapshot(&b);
        if (a.second == b.second && a.minute == b.minute && a.hour == b.hour &&
            a.day == b.day && a.month == b.month && a.year == b.year) break;
        a = b;
    }
    unsigned char status_b = cmos_read(0x0B);
    int binary = (status_b & 0x04u) != 0;
    int hour24 = (status_b & 0x02u) != 0;
    int pm = (b.hour & 0x80u) != 0;
    unsigned int second = binary ? b.second : bcd(b.second);
    unsigned int minute = binary ? b.minute : bcd(b.minute);
    unsigned int hour = binary ? (b.hour & 0x7Fu) : bcd(b.hour & 0x7Fu);
    unsigned int day = binary ? b.day : bcd(b.day);
    unsigned int month = binary ? b.month : bcd(b.month);
    unsigned int year = binary ? b.year : bcd(b.year);
    unsigned int century = binary ? b.century : bcd(b.century);
    if (!hour24) {
        if (hour == 12) hour = 0;
        if (pm) hour += 12;
    }
    year += (century >= 19 && century <= 30) ? century * 100u : 2000u;

    g_rtc_valid = second < 60 && minute < 60 && hour < 24 && day >= 1 && day <= 31 &&
                  month >= 1 && month <= 12 && year >= 2000 && year < 2200;
    g_boot_ms = idt_get_millis();
    if (g_rtc_valid) {
        g_boot_epoch = days_from_civil(year, month, day) * 86400u + hour * 3600u + minute * 60u + second;
    } else {
        g_boot_epoch = 1767225600u;   /* 2026-01-01: better than 1970 */
        print_color_string("[RTC] CMOS clock unreadable; using a default date.\n", VGA_YELLOW);
    }
}

int rtc_is_valid(void) {
    return g_rtc_valid;
}

void rtc_now(unsigned int* seconds, unsigned int* microseconds) {
    unsigned int elapsed = idt_get_millis() - g_boot_ms;
    if (seconds) *seconds = g_boot_epoch + elapsed / 1000u;
    if (microseconds) *microseconds = (elapsed % 1000u) * 1000u;
}
