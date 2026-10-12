// CMOS real-time clock: read once at boot, then the timer keeps time.
#include "kernel.h"
#include "arch.h"

static uint64_t boot_epoch; // wall-clock seconds at timer tick 0

static uint8_t cmos(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

// Days since 1970-01-01 for a date in the Gregorian calendar.
static uint64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int era = y / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint64_t)era * 146097 + doe - 719468;
}

void rtc_init(void) {
    uint8_t sec, min, hour, day, mon, year, century, status_b;
    // read until two passes agree, so an update in progress cannot tear it
    for (int tries = 0; tries < 10; tries++) {
        while (cmos(0x0A) & 0x80) {
        }
        sec = cmos(0x00), min = cmos(0x02), hour = cmos(0x04);
        day = cmos(0x07), mon = cmos(0x08), year = cmos(0x09), century = cmos(0x32);
        if (sec == cmos(0x00) && min == cmos(0x02) && hour == cmos(0x04) && day == cmos(0x07)) break;
    }
    status_b = cmos(0x0B);
    bool pm = hour & 0x80;
    hour &= 0x7F;
    if (!(status_b & 0x04)) { // BCD
#define BCD(x) ((x) = ((x) & 0x0F) + ((x) >> 4) * 10)
        BCD(sec), BCD(min), BCD(hour), BCD(day), BCD(mon), BCD(year), BCD(century);
    }
    if (!(status_b & 0x02) && pm) hour = (hour + 12) % 24; // 12-hour clock
    int full_year = (century >= 19 && century <= 30 ? century * 100 : 2000) + year;
    if (mon < 1 || mon > 12 || day < 1 || day > 31) {
        kprintf("rtc: clock not set, starting at 2026-01-01\n");
        full_year = 2026, mon = 1, day = 1, hour = min = sec = 0;
    }
    uint64_t now = days_from_civil(full_year, mon, day) * 86400 + hour * 3600 + min * 60 + sec;
    uint64_t hz = timer_hz() ? timer_hz() : 100;
    boot_epoch = now - timer_ticks() / hz;
    kprintf("rtc: %d-%02d-%02d %02d:%02d:%02d UTC\n", full_year, mon, day, hour, min, sec);
}

uint64_t time_now(void) {
    uint32_t hz = timer_hz();
    return boot_epoch + (hz ? timer_ticks() / hz : 0);
}
