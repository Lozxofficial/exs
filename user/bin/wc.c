// wc [-lwc] [file...]: count lines, words and bytes
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int show_l, show_w, show_c;
static long tl, tw, tc;

static void print(long l, long w, long c, const char *name) {
    if (show_l) printf("%7ld ", l);
    if (show_w) printf("%7ld ", w);
    if (show_c) printf("%7ld ", c);
    printf("%s\n", name);
}

static int count(FILE *f, const char *name) {
    long l = 0, w = 0, c = 0;
    int in_word = 0, ch;
    while ((ch = fgetc(f)) != EOF) {
        c++;
        if (ch == '\n') l++;
        if (isspace(ch)) in_word = 0;
        else if (!in_word) in_word = 1, w++;
    }
    print(l, w, c, name);
    tl += l, tw += w, tc += c;
    return 0;
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "lwc")) != -1) {
        if (opt == 'l') show_l = 1;
        else if (opt == 'w') show_w = 1;
        else if (opt == 'c') show_c = 1;
        else return 2;
    }
    if (!show_l && !show_w && !show_c) show_l = show_w = show_c = 1;
    if (optind == argc) return count(stdin, "");
    int rc = 0;
    for (int i = optind; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "wc: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        count(f, argv[i]);
        fclose(f);
    }
    if (argc - optind > 1) print(tl, tw, tc, "total");
    return rc;
}
