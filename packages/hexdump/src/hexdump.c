// hexdump [-n bytes] [file]: canonical hex + ASCII dump
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    long limit = -1;
    int opt;
    while ((opt = getopt(argc, argv, "n:")) != -1) {
        if (opt != 'n') return 2;
        limit = atol(optarg);
    }
    FILE *f = optind < argc ? fopen(argv[optind], "r") : stdin;
    if (!f) {
        fprintf(stderr, "hexdump: %s: %s\n", argv[optind], strerror(errno));
        return 1;
    }
    unsigned char row[16];
    long off = 0;
    size_t n;
    while ((limit < 0 || off < limit) &&
           (n = fread(row, 1, limit < 0 || limit - off >= 16 ? 16 : (size_t)(limit - off), f)) > 0) {
        printf("%08lx  ", off);
        for (size_t i = 0; i < 16; i++) {
            if (i < n) printf("%02x ", row[i]);
            else printf("   ");
            if (i == 7) putchar(' ');
        }
        printf(" |");
        for (size_t i = 0; i < n; i++) putchar(isprint(row[i]) ? row[i] : '.');
        printf("|\n");
        off += n;
    }
    printf("%08lx\n", off);
    return 0;
}
