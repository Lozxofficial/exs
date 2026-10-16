// tac [file...]: print lines in reverse order
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void tac(FILE *f) {
    char **lines = 0, *line = 0;
    size_t n = 0, cap = 0, lcap = 0;
    while (getline(&line, &lcap, f) > 0) {
        if (n == cap) lines = realloc(lines, (cap = cap ? cap * 2 : 64) * sizeof(char *));
        lines[n++] = strdup(line);
    }
    while (n--) {
        fputs(lines[n], stdout);
        if (!strchr(lines[n], '\n')) putchar('\n');
        free(lines[n]);
    }
    free(lines);
    free(line);
}

int main(int argc, char **argv) {
    if (argc == 1) tac(stdin);
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "tac: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        tac(f);
        fclose(f);
    }
    return rc;
}
