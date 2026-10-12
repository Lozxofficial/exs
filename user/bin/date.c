// date [+format]: the current date and time (UTC)
#include <stdio.h>
#include <time.h>

int main(int argc, char **argv) {
    time_t now = time(0);
    char buf[256];
    const char *fmt = argc > 1 && argv[1][0] == '+' ? argv[1] + 1 : "%a %b %e %H:%M:%S UTC %Y";
    if (!strftime(buf, sizeof(buf), fmt, gmtime(&now))) return 1;
    puts(buf);
    return 0;
}
