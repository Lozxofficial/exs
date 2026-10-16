// cut -f list [-d sep] | -c list [file...]: print selected fields or characters
// A list is like 1,3-5,7- .
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXPOS 1024
static char want[MAXPOS + 2]; // want[i]: position i (1-based) is selected; want[MAXPOS+1]: everything after
static char delim = '\t';
static int by_chars, only_delimited;

static int parse_list(const char *s) {
    while (*s) {
        char *end;
        long a = 1, b;
        if (*s != '-') a = strtol(s, &end, 10), s = end;
        if (*s == '-') {
            s++;
            b = isdigit((unsigned char)*s) ? strtol(s, &end, 10) : MAXPOS + 1;
            if (isdigit((unsigned char)*s)) s = end;
        } else {
            b = a;
        }
        if (a < 1 || b < a) return -1;
        for (long i = a; i <= b && i <= MAXPOS + 1; i++) want[i] = 1;
        if (*s == ',') s++;
        else if (*s) return -1;
    }
    return 0;
}

static int selected(long i) { return want[i <= MAXPOS ? i : MAXPOS + 1]; }

static void cut(FILE *f) {
    char *line = 0;
    size_t cap = 0;
    ssize_t len;
    while ((len = getline(&line, &cap, f)) > 0) {
        if (line[len - 1] == '\n') line[--len] = 0;
        if (by_chars) {
            for (ssize_t i = 0; i < len; i++)
                if (selected(i + 1)) putchar(line[i]);
        } else {
            if (!strchr(line, delim)) {
                if (!only_delimited) puts(line);
                continue;
            }
            long field = 1;
            int first = 1;
            for (char *p = line;; field++) {
                char *q = strchr(p, delim);
                if (selected(field)) {
                    if (!first) putchar(delim);
                    fwrite(p, 1, q ? (size_t)(q - p) : strlen(p), stdout);
                    first = 0;
                }
                if (!q) break;
                p = q + 1;
            }
        }
        putchar('\n');
    }
    free(line);
}

int main(int argc, char **argv) {
    const char *list = 0;
    int opt;
    while ((opt = getopt(argc, argv, "f:c:d:s")) != -1) {
        if (opt == 'f') list = optarg;
        else if (opt == 'c') list = optarg, by_chars = 1;
        else if (opt == 'd') delim = optarg[0];
        else if (opt == 's') only_delimited = 1;
        else return 2;
    }
    if (!list || parse_list(list) < 0) {
        fprintf(stderr, "usage: cut -f list [-d sep] [-s] | -c list [file...]\n");
        return 2;
    }
    if (optind == argc) cut(stdin);
    int rc = 0;
    for (int i = optind; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "cut: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        cut(f);
        fclose(f);
    }
    return rc;
}
