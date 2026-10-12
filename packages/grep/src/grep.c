// grep [-ivnc] pattern [file...]
// Regular expressions: literals, . * + ? ^ $ [abc] [^a-z] and \ escapes.
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool icase, invert, numbers, count_only;

static bool eq(char a, char b) { return icase ? tolower((unsigned char)a) == tolower((unsigned char)b) : a == b; }

// Length of the pattern atom at p (a char, an escape, '.', or a [class]).
static int atom_len(const char *p) {
    if (*p == '\\' && p[1]) return 2;
    if (*p != '[') return 1;
    const char *q = p + 1;
    if (*q == '^') q++;
    if (*q == ']') q++;
    while (*q && *q != ']') q++;
    return *q ? q - p + 1 : 1;
}

static bool atom_matches(const char *p, char c) {
    if (*p == '.') return true;
    if (*p == '\\') return eq(p[1], c);
    if (*p != '[' || atom_len(p) == 1) return eq(*p, c);
    const char *q = p + 1;
    bool neg = *q == '^', hit = false;
    if (neg) q++;
    for (bool first = true; *q && (*q != ']' || first); q++, first = false) {
        if (q[1] == '-' && q[2] && q[2] != ']') {
            char lo = q[0], hi = q[2];
            if ((c >= lo && c <= hi) || (icase && tolower((unsigned char)c) >= tolower((unsigned char)lo) &&
                                         tolower((unsigned char)c) <= tolower((unsigned char)hi)))
                hit = true;
            q += 2;
        } else if (eq(*q, c)) {
            hit = true;
        }
    }
    return hit != neg;
}

// Does pattern p match text t starting exactly at t?
static bool match_here(const char *p, const char *t) {
    if (!*p) return true;
    if (p[0] == '$' && !p[1]) return !*t;
    int n = atom_len(p);
    char op = p[n];
    if (op == '*' || op == '+' || op == '?') {
        int max = op == '?' ? 1 : 1 << 30, min = op == '+' ? 1 : 0;
        int k = 0;
        while (k < max && t[k] && atom_matches(p, t[k])) k++;
        for (; k >= min; k--) // longest first, then back off
            if (match_here(p + n + 1, t + k)) return true;
        return false;
    }
    return *t && atom_matches(p, *t) && match_here(p + n, t + 1);
}

static bool match(const char *p, const char *t) {
    if (*p == '^') return match_here(p + 1, t);
    do
        if (match_here(p, t)) return true;
    while (*t++);
    return false;
}

static long grep(FILE *f, const char *pattern, const char *name, bool show_name) {
    char *line = 0;
    size_t cap = 0;
    long lineno = 0, hits = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) >= 0) {
        lineno++;
        if (n && line[n - 1] == '\n') line[--n] = 0;
        if (match(pattern, line) == invert) continue;
        hits++;
        if (count_only) continue;
        if (show_name) printf("\033[95m%s\033[0m:", name);
        if (numbers) printf("\033[92m%ld\033[0m:", lineno);
        printf("%s\n", line);
    }
    free(line);
    if (count_only) {
        if (show_name) printf("%s:", name);
        printf("%ld\n", hits);
    }
    return hits;
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "ivnc")) != -1) {
        if (opt == 'i') icase = true;
        else if (opt == 'v') invert = true;
        else if (opt == 'n') numbers = true;
        else if (opt == 'c') count_only = true;
        else return 2;
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: grep [-ivnc] pattern [file...]\n");
        return 2;
    }
    const char *pattern = argv[optind++];
    long hits = 0;
    int rc = 0;
    if (optind == argc) hits = grep(stdin, pattern, "", false);
    for (int i = optind; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "grep: %s: %s\n", argv[i], strerror(errno));
            rc = 2;
            continue;
        }
        hits += grep(f, pattern, argv[i], argc - optind > 1);
        fclose(f);
    }
    return rc ? rc : hits ? 0 : 1;
}
