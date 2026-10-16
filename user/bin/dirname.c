// dirname path...: each path without its last part
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: dirname path...\n");
        return 2;
    }
    for (int i = 1; i < argc; i++) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s", argv[i]);
        size_t len = strlen(buf);
        while (len > 1 && buf[len - 1] == '/') buf[--len] = 0;
        char *slash = strrchr(buf, '/');
        if (!slash) {
            puts(".");
            continue;
        }
        while (slash > buf && slash[-1] == '/') slash--;
        if (slash == buf) slash++;
        *slash = 0;
        puts(buf);
    }
    return 0;
}
