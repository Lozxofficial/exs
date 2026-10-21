// date [-u] [+format]: the current date and time, in the time zone (/usr/etc/timezone), or in UTC with -u
#include <stdio.h>
#include <string.h>
#include <time.h>

int main(int argc, char **argv) {
    time_t now = time(0);
    char buf[256];
    struct tm tm;
    int i = 1;
    int utc = argc > i && !strcmp(argv[i], "-u");
    if (utc) i++;
    const char *fmt = argc > i && argv[i][0] == '+' ? argv[i] + 1 : "%a %b %e %H:%M:%S %Z %Y";
    if (utc) gmtime_r(&now, &tm);
    else localtime_r(&now, &tm);
    if (!strftime(buf, sizeof(buf), fmt, &tm)) return 1;
    puts(buf);
    return 0;
}
