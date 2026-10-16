// nl [-a] [file...]: number lines (blank lines too with -a)
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int all;
static long number = 1;

static void nl(FILE *f) {
    char *line = 0;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        if (!all && line[0] == '\n') printf("       %s", line);
        else printf("%6ld\t%s", number++, line);
    }
    free(line);
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "a")) != -1) {
        if (opt != 'a') return 2;
        all = 1;
    }
    if (optind == argc) nl(stdin);
    int rc = 0;
    for (int i = optind; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "nl: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        nl(f);
        fclose(f);
    }
    return rc;
}
