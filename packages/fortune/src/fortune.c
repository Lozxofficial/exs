// fortune: prints a random entry from /usr/share/fortune/fortunes
// (entries are separated by lines holding a single %).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(void) {
    const char *path = "/usr/share/fortune/fortunes";
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return 1;
    }
    char *entries[512];
    int n = 0;
    char line[512], buf[4096] = "";
    while (fgets(line, sizeof(line), f)) {
        if (!strcmp(line, "%\n")) {
            if (buf[0] && n < 512) entries[n++] = strdup(buf);
            buf[0] = 0;
        } else if (strlen(buf) + strlen(line) < sizeof(buf)) {
            strcat(buf, line);
        }
    }
    if (buf[0] && n < 512) entries[n++] = strdup(buf);
    fclose(f);
    if (!n) return 1;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    srand((unsigned)(ts.tv_nsec ^ time(0)));
    fputs(entries[rand() % n], stdout);
    return 0;
}
