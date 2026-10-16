// sha256sum [-c list] [file...]: SHA-256 checksums of files, or check them against a list
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../pkg/sha256.c" // sha256_hex, shared with pkg

// reads a whole file (or stdin for "-") into memory
static char *slurp(const char *name, size_t *len) {
    FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
    if (!f) return 0;
    size_t cap = 65536, n = 0;
    char *buf = malloc(cap);
    size_t got;
    while ((got = fread(buf + n, 1, cap - n, f)) > 0) {
        n += got;
        if (n == cap) buf = realloc(buf, cap *= 2);
    }
    if (f != stdin) fclose(f);
    *len = n;
    return buf;
}

static int hash(const char *name, char hex[65]) {
    size_t len;
    char *data = slurp(name, &len);
    if (!data) {
        fprintf(stderr, "sha256sum: %s: %s\n", name, strerror(errno));
        return -1;
    }
    sha256_hex(data, len, hex);
    free(data);
    return 0;
}

static int check(const char *list) {
    FILE *f = strcmp(list, "-") ? fopen(list, "r") : stdin;
    if (!f) {
        fprintf(stderr, "sha256sum: %s: %s\n", list, strerror(errno));
        return 1;
    }
    char *line = 0;
    size_t cap = 0;
    ssize_t len;
    int bad = 0;
    while ((len = getline(&line, &cap, f)) > 0) {
        if (line[len - 1] == '\n') line[--len] = 0;
        if (len < 66) continue;
        char *name = line + 64;
        while (*name == ' ' || *name == '*') name++;
        char hex[65];
        int ok = hash(name, hex) == 0 && !strncmp(hex, line, 64);
        printf("%s: %s\n", name, ok ? "OK" : "FAILED");
        bad += !ok;
    }
    free(line);
    if (bad) fprintf(stderr, "sha256sum: %d computed checksum%s did NOT match\n", bad, bad == 1 ? "" : "s");
    return bad != 0;
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "c:")) != -1) {
        if (opt != 'c') return 2;
        return check(optarg);
    }
    if (optind == argc) argv[--optind] = "-";
    int rc = 0;
    for (int i = optind; i < argc; i++) {
        char hex[65];
        if (hash(argv[i], hex) < 0) {
            rc = 1;
            continue;
        }
        printf("%s  %s\n", hex, argv[i]);
    }
    return rc;
}
