// <time.h>: calendar conversion. Local time is UTC moved by a fixed offset
// (no daylight saving), read from /usr/etc/timezone, which the Settings app
// writes, or else /etc/timezone.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

time_t time(time_t *t) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (t) *t = ts.tv_sec;
    return ts.tv_sec;
}

clock_t clock(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) < 0) return -1;
    return ts.tv_sec * CLOCKS_PER_SEC + ts.tv_nsec / 1000;
}

double difftime(time_t a, time_t b) { return (double)(a - b); }


// Days since 1970-01-01 for a civil date (any year), after Howard Hinnant.
static long days_from_civil(long y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

struct tm *gmtime_r(const time_t *t, struct tm *tm) {
    long days = *t / 86400, secs = *t % 86400;
    if (secs < 0) secs += 86400, days--;
    tm->tm_hour = secs / 3600;
    tm->tm_min = secs / 60 % 60;
    tm->tm_sec = secs % 60;
    tm->tm_wday = (int)((days % 7 + 11) % 7); // 1970-01-01 was a Thursday
    long z = days + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = yoe + era * 400;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    int d = doy - (153 * mp + 2) / 5 + 1;
    int m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    tm->tm_year = y - 1900;
    tm->tm_mon = m - 1;
    tm->tm_mday = d;
    tm->tm_yday = days - days_from_civil(y, 1, 1);
    tm->tm_isdst = 0;
    tm->tm_gmtoff = 0;
    tm->tm_zone = "UTC";
    return tm;
}

struct tm *gmtime(const time_t *t) {
    static struct tm tm;
    return gmtime_r(t, &tm);
}
// --- time zones -------------------------------------------------------------------

int __timezone_parse(const char *s, long *offset) {
    while (*s == ' ' || *s == '\t') s++;
    if ((s[0] == 'U' || s[0] == 'u') && (s[1] == 'T' || s[1] == 't') && (s[2] == 'C' || s[2] == 'c')) s += 3;
    else if ((s[0] == 'G' || s[0] == 'g') && (s[1] == 'M' || s[1] == 'm') && (s[2] == 'T' || s[2] == 't')) s += 3;
    long sign = 1, h = 0, m = 0;
    if (*s == '+' || *s == '-') {
        sign = *s++ == '-' ? -1 : 1;
        int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) h = h * 10 + *s++ - '0', digits++;
        if (!digits) return -1;
        if (digits > 2) { // +0530
            if (digits != 4) return -1;
            m = h % 100, h /= 100;
        } else if (*s == ':') {
            s++;
            if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return -1;
            m = (s[0] - '0') * 10 + s[1] - '0';
            s += 2;
        }
    }
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    if (*s || h > 14 || m > 59 || h * 60 + m > 14 * 60) return -1;
    *offset = sign * (h * 3600 + m * 60);
    return 0;
}

static long tz_offset;
static char tz_name[16] = "UTC";
static time_t tz_read_at = -1;

static int tz_read(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    long off;
    if (n <= 0) return -1;
    buf[n] = 0;
    if (__timezone_parse(buf, &off) < 0) return -1;
    tz_offset = off;
    long a = (off < 0 ? -off : off) / 60;
    if (!off) strcpy(tz_name, "UTC");
    else snprintf(tz_name, sizeof(tz_name), "UTC%c%02ld:%02ld", off < 0 ? '-' : '+', a / 60, a % 60);
    return 0;
}

// The offset, read again once a second at most, so a change shows within a second.
static long tz_current(void) {
    time_t now = time(0);
    if (now == tz_read_at) return tz_offset;
    tz_read_at = now;
    if (tz_read("/usr/etc/timezone") < 0 && tz_read("/etc/timezone") < 0) {
        tz_offset = 0;
        strcpy(tz_name, "UTC");
    }
    return tz_offset;
}

struct tm *localtime_r(const time_t *t, struct tm *tm) {
    long off = tz_current();
    time_t local = *t + off;
    gmtime_r(&local, tm);
    tm->tm_gmtoff = off;
    tm->tm_zone = tz_name;
    return tm;
}

struct tm *localtime(const time_t *t) {
    static struct tm tm;
    return localtime_r(t, &tm);
}

time_t timegm(struct tm *tm) {
    long y = tm->tm_year + 1900L, m = tm->tm_mon;
    y += m / 12;
    m %= 12;
    if (m < 0) m += 12, y--;
    time_t t = (days_from_civil(y, m + 1, 1) + tm->tm_mday - 1) * 86400L + tm->tm_hour * 3600L + tm->tm_min * 60L +
               tm->tm_sec;
    gmtime_r(&t, tm); // normalise the fields
    return t;
}
time_t mktime(struct tm *tm) {
    time_t t = timegm(tm) - tz_current();
    localtime_r(&t, tm); // the fields normalised, with the zone
    return t;
}

static const char *const wday_name[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *const mon_name[] = {"January", "February", "March",     "April",   "May",      "June",
                                       "July",    "August",   "September", "October", "November", "December"};

size_t strftime(char *buf, size_t size, const char *fmt, const struct tm *tm) {
    size_t n = 0;
    char tmp[64];
    for (; *fmt; fmt++) {
        const char *add = tmp;
        if (*fmt != '%') {
            tmp[0] = *fmt;
            tmp[1] = 0;
        } else {
            switch (*++fmt) {
            case 'a': snprintf(tmp, sizeof(tmp), "%.3s", wday_name[tm->tm_wday % 7]); break;
            case 'A': add = wday_name[tm->tm_wday % 7]; break;
            case 'b':
            case 'h': snprintf(tmp, sizeof(tmp), "%.3s", mon_name[tm->tm_mon % 12]); break;
            case 'B': add = mon_name[tm->tm_mon % 12]; break;
            case 'c':
                snprintf(tmp, sizeof(tmp), "%.3s %.3s %2d %02d:%02d:%02d %d", wday_name[tm->tm_wday % 7],
                         mon_name[tm->tm_mon % 12], tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec,
                         tm->tm_year + 1900);
                break;
            case 'd': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_mday); break;
            case 'e': snprintf(tmp, sizeof(tmp), "%2d", tm->tm_mday); break;
            case 'D':
                snprintf(tmp, sizeof(tmp), "%02d/%02d/%02d", tm->tm_mon + 1, tm->tm_mday, tm->tm_year % 100);
                break;
            case 'F':
                snprintf(tmp, sizeof(tmp), "%d-%02d-%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
                break;
            case 'H': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_hour); break;
            case 'I': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_hour % 12 ? tm->tm_hour % 12 : 12); break;
            case 'j': snprintf(tmp, sizeof(tmp), "%03d", tm->tm_yday + 1); break;
            case 'm': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_mon + 1); break;
            case 'M': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_min); break;
            case 'n': add = "\n"; break;
            case 'p': add = tm->tm_hour < 12 ? "AM" : "PM"; break;
            case 'R': snprintf(tmp, sizeof(tmp), "%02d:%02d", tm->tm_hour, tm->tm_min); break;
            case 'S': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_sec); break;
            case 's': {
                struct tm copy = *tm;
                snprintf(tmp, sizeof(tmp), "%ld", (long)timegm(&copy));
                break;
            }
            case 't': add = "\t"; break;
            case 'T':
                snprintf(tmp, sizeof(tmp), "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec);
                break;
            case 'u': snprintf(tmp, sizeof(tmp), "%d", tm->tm_wday ? tm->tm_wday : 7); break;
            case 'w': snprintf(tmp, sizeof(tmp), "%d", tm->tm_wday); break;
            case 'y': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_year % 100); break;
            case 'Y': snprintf(tmp, sizeof(tmp), "%d", tm->tm_year + 1900); break;
            case 'z': {
                long off = tm->tm_gmtoff, a = (off < 0 ? -off : off) / 60;
                snprintf(tmp, sizeof(tmp), "%c%02ld%02ld", off < 0 ? '-' : '+', a / 60, a % 60);
                break;
            }
            case 'Z': add = tm->tm_zone ? tm->tm_zone : "UTC"; break;
            case '%': add = "%"; break;
            default: return 0;
            }
        }
        size_t len = strlen(add);
        if (n + len >= size) return 0;
        memcpy(buf + n, add, len);
        n += len;
    }
    buf[n] = 0;
    return n;
}

char *asctime(const struct tm *tm) {
    static char buf[32];
    strftime(buf, sizeof(buf), "%a %b %e %H:%M:%S %Y\n", tm);
    return buf;
}

char *ctime(const time_t *t) { return asctime(localtime(t)); }
