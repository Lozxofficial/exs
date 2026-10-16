// sort [-rnuf] [-k field] [-t sep] [file...]: sort lines
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int reverse, numeric, unique, fold, key;
static char sep;

static char **lines;
static size_t n, cap;

static void slurp(FILE *f) {
    char *line = 0;
    size_t lcap = 0;
    ssize_t len;
    while ((len = getline(&line, &lcap, f)) > 0) {
        if (line[len - 1] == '\n') line[len - 1] = 0;
        if (n == cap) lines = realloc(lines, (cap = cap ? cap * 2 : 256) * sizeof(char *));
        lines[n++] = strdup(line);
    }
    free(line);
}

// the start of field `key` (1-based): split on sep, or on runs of blanks
static const char *field(const char *s) {
    for (int k = 1; k < key; k++) {
        if (sep) {
            const char *p = strchr(s, sep);
            if (!p) return "";
            s = p + 1;
        } else {
            while (*s == ' ' || *s == '\t') s++;
            while (*s && *s != ' ' && *s != '\t') s++;
        }
    }
    return s;
}

static int compare(const char *a, const char *b) {
    if (key) a = field(a), b = field(b);
    if (numeric) {
        double x = strtod(a, 0), y = strtod(b, 0);
        if (x != y) return x < y ? -1 : 1;
    }
    return fold ? strcasecmp(a, b) : strcmp(a, b);
}

static int cmp(const void *pa, const void *pb) {
    int r = compare(*(char *const *)pa, *(char *const *)pb);
    return reverse ? -r : r;
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "rnufk:t:")) != -1) {
        if (opt == 'r') reverse = 1;
        else if (opt == 'n') numeric = 1;
        else if (opt == 'u') unique = 1;
        else if (opt == 'f') fold = 1;
        else if (opt == 'k') key = atoi(optarg);
        else if (opt == 't') sep = optarg[0];
        else return 2;
    }
    int rc = 0;
    if (optind == argc) slurp(stdin);
    for (int i = optind; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "sort: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        slurp(f);
        fclose(f);
    }
    qsort(lines, n, sizeof(char *), cmp);
    for (size_t i = 0; i < n; i++)
        if (!unique || i == 0 || compare(lines[i - 1], lines[i])) puts(lines[i]);
    return rc;
}
