// tr [-d] [-s] set1 [set2]: translate, squeeze or delete characters
// Sets take ranges (a-z), escapes (\n \t \\) and [:upper:] [:lower:] [:digit:] [:space:] [:alpha:] [:alnum:].
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int class_set(const char *name, unsigned char *out) {
    int (*fn)(int) = !strcmp(name, "upper") ? isupper : !strcmp(name, "lower") ? islower
        : !strcmp(name, "digit") ? isdigit : !strcmp(name, "space") ? isspace
        : !strcmp(name, "alpha") ? isalpha : !strcmp(name, "alnum") ? isalnum
        : !strcmp(name, "punct") ? ispunct : 0;
    if (!fn) return -1;
    int n = 0;
    for (int c = 0; c < 256; c++)
        if (fn(c)) out[n++] = (unsigned char)c;
    return n;
}

static int esc(const char **p) {
    const char *s = *p;
    int c = (unsigned char)*s++;
    if (c == '\\' && *s) {
        c = (unsigned char)*s++;
        c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == '0' ? 0 : c;
    }
    *p = s;
    return c;
}

// expands a set into out[]; returns its length
static int expand(const char *s, unsigned char *out) {
    int n = 0;
    while (*s && n < 1024) {
        if (!strncmp(s, "[:", 2)) {
            const char *end = strstr(s, ":]");
            if (end) {
                char name[16] = "";
                snprintf(name, sizeof(name), "%.*s", (int)(end - s - 2), s + 2);
                int k = class_set(name, out + n);
                if (k >= 0) {
                    n += k;
                    s = end + 2;
                    continue;
                }
            }
        }
        int a = esc(&s);
        if (s[0] == '-' && s[1]) {
            s++;
            int b = esc(&s);
            for (int c = a; c <= b && n < 1024; c++) out[n++] = (unsigned char)c;
        } else {
            out[n++] = (unsigned char)a;
        }
    }
    return n;
}

int main(int argc, char **argv) {
    int del = 0, squeeze = 0, opt;
    while ((opt = getopt(argc, argv, "ds")) != -1) {
        if (opt == 'd') del = 1;
        else if (opt == 's') squeeze = 1;
        else return 2;
    }
    if (optind >= argc || (!del && !squeeze && optind + 2 != argc)) {
        fprintf(stderr, "usage: tr [-ds] set1 [set2]\n");
        return 2;
    }
    static unsigned char s1[1280], s2[1280];
    int n1 = expand(argv[optind], s1);
    int n2 = optind + 1 < argc ? expand(argv[optind + 1], s2) : 0;
    int map[256], in1[256] = {0}, in2[256] = {0};
    for (int c = 0; c < 256; c++) map[c] = c;
    for (int i = 0; i < n1; i++) in1[s1[i]] = 1;
    for (int i = 0; i < n2; i++) in2[s2[i]] = 1;
    if (!del && n2)
        for (int i = 0; i < n1; i++) map[s1[i]] = s2[i < n2 ? i : n2 - 1];
    // squeeze applies to set2 when translating, else to set1
    int *sq = (n2 && !del) || (del && n2) ? in2 : in1;
    int c, last = -1;
    while ((c = getchar()) != EOF) {
        if (del && in1[c]) continue;
        c = map[c];
        if (squeeze && c == last && sq[c]) continue;
        putchar(c);
        last = c;
    }
    return 0;
}
