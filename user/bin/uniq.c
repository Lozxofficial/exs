// uniq [-cdui] [input [output]]: drop repeated adjacent lines
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int counts, only_dups, only_uniq, fold;

static void emit(FILE *out, const char *line, long count) {
    if (!line || (only_dups && count < 2) || (only_uniq && count > 1)) return;
    if (counts) fprintf(out, "%7ld %s", count, line);
    else fputs(line, out);
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "cdui")) != -1) {
        if (opt == 'c') counts = 1;
        else if (opt == 'd') only_dups = 1;
        else if (opt == 'u') only_uniq = 1;
        else if (opt == 'i') fold = 1;
        else return 2;
    }
    FILE *in = stdin, *out = stdout;
    if (optind < argc && strcmp(argv[optind], "-") && !(in = fopen(argv[optind], "r"))) {
        fprintf(stderr, "uniq: %s: %s\n", argv[optind], strerror(errno));
        return 1;
    }
    if (optind + 1 < argc && !(out = fopen(argv[optind + 1], "w"))) {
        fprintf(stderr, "uniq: %s: %s\n", argv[optind + 1], strerror(errno));
        return 1;
    }
    char *prev = 0, *line = 0;
    size_t cap = 0;
    long count = 0;
    while (getline(&line, &cap, in) > 0) {
        if (prev && !(fold ? strcasecmp(prev, line) : strcmp(prev, line))) {
            count++;
            continue;
        }
        emit(out, prev, count);
        free(prev);
        prev = strdup(line);
        count = 1;
    }
    emit(out, prev, count);
    fclose(out);
    return 0;
}
