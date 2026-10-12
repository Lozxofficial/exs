// head [-n lines] [file...]
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void head(FILE *f, long n) {
    int c;
    while (n > 0 && (c = fgetc(f)) != EOF) {
        putchar(c);
        if (c == '\n') n--;
    }
}

int main(int argc, char **argv) {
    long n = 10;
    int opt, rc = 0;
    while ((opt = getopt(argc, argv, "n:")) != -1) {
        if (opt != 'n') return 2;
        n = atol(optarg);
    }
    if (optind == argc) head(stdin, n);
    for (int i = optind; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "head: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        if (argc - optind > 1) printf("%s==> %s <==\n", i > optind ? "\n" : "", argv[i]);
        head(f, n);
        fclose(f);
    }
    return rc;
}
