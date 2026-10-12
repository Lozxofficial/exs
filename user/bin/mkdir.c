// mkdir [-p] dir...
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int make_parents(char *path) {
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        int r = mkdir(path, 0755);
        *p = '/';
        if (r < 0 && errno != EEXIST) return -1;
    }
    return mkdir(path, 0755) < 0 && errno != EEXIST ? -1 : 0;
}

int main(int argc, char **argv) {
    int rc = 0, parents = 0, opt;
    while ((opt = getopt(argc, argv, "p")) != -1) {
        if (opt != 'p') return 2;
        parents = 1;
    }
    for (int i = optind; i < argc; i++) {
        int r = parents ? make_parents(argv[i]) : mkdir(argv[i], 0755);
        if (r < 0) fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno)), rc = 1;
    }
    return rc;
}
