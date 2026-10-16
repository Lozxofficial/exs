// rev [file...]: reverse the characters of each line
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void rev(FILE *f) {
    char *line = 0;
    size_t cap = 0;
    ssize_t len;
    while ((len = getline(&line, &cap, f)) > 0) {
        int nl = line[len - 1] == '\n';
        for (ssize_t i = len - nl - 1; i >= 0; i--) putchar(line[i]);
        if (nl) putchar('\n');
    }
    free(line);
}

int main(int argc, char **argv) {
    if (argc == 1) rev(stdin);
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "rev: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        rev(f);
        fclose(f);
    }
    return rc;
}
