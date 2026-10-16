// realpath path...: absolute paths with . and .. resolved
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        char buf[4096];
        if (!realpath(argv[i], buf)) {
            fprintf(stderr, "realpath: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        puts(buf);
    }
    return rc;
}
