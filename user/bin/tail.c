// tail [-n lines] [file...]: the last lines of files
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// keeps the last n lines in a ring of strings
static void tail(FILE *f, long n) {
    if (n <= 0) return;
    char **ring = calloc(n, sizeof(char *));
    long count = 0;
    char *line = 0;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        free(ring[count % n]);
        ring[count % n] = strdup(line);
        count++;
    }
    for (long i = count > n ? count - n : 0; i < count; i++) {
        fputs(ring[i % n], stdout);
        free(ring[i % n]);
    }
    free(line);
    free(ring);
}

int main(int argc, char **argv) {
    long n = 10;
    int opt, rc = 0;
    while ((opt = getopt(argc, argv, "n:")) != -1) {
        if (opt != 'n') return 2;
        n = atol(optarg);
    }
    if (optind == argc) tail(stdin, n);
    for (int i = optind; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "tail: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        if (argc - optind > 1) printf("%s==> %s <==\n", i > optind ? "\n" : "", argv[i]);
        tail(f, n);
        fclose(f);
    }
    return rc;
}
