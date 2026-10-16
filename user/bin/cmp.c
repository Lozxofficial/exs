// cmp [-s] file1 file2: say where two files first differ
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int silent = 0, opt;
    while ((opt = getopt(argc, argv, "s")) != -1) {
        if (opt != 's') return 2;
        silent = 1;
    }
    if (argc - optind != 2) {
        fprintf(stderr, "usage: cmp [-s] file1 file2\n");
        return 2;
    }
    FILE *f[2];
    for (int i = 0; i < 2; i++) {
        const char *name = argv[optind + i];
        f[i] = strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f[i]) {
            fprintf(stderr, "cmp: %s: %s\n", name, strerror(errno));
            return 2;
        }
    }
    long byte = 1, line = 1;
    for (;; byte++) {
        int a = fgetc(f[0]), b = fgetc(f[1]);
        if (a == EOF && b == EOF) return 0;
        if (a != b) {
            if (silent) return 1;
            if (a == EOF || b == EOF)
                printf("cmp: EOF on %s after byte %ld\n", argv[optind + (a == EOF ? 0 : 1)], byte - 1);
            else
                printf("%s %s differ: byte %ld, line %ld\n", argv[optind], argv[optind + 1], byte, line);
            return 1;
        }
        if (a == '\n') line++;
    }
}
