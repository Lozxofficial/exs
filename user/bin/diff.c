// diff file1 file2: the lines that differ, in the classic "2c2 < old --- > new" form
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char **line; int n; } text;

static int load(const char *name, text *t) {
    FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
    if (!f) {
        fprintf(stderr, "diff: %s: %s\n", name, strerror(errno));
        return -1;
    }
    char *line = 0;
    size_t cap = 0, tcap = 0;
    while (getline(&line, &cap, f) > 0) {
        if (t->n == (int)tcap) t->line = realloc(t->line, (tcap = tcap ? tcap * 2 : 64) * sizeof(char *));
        t->line[t->n++] = strdup(line);
    }
    free(line);
    if (f != stdin) fclose(f);
    return 0;
}

static void range(int a, int b) { // 1-based, inclusive
    if (a == b) printf("%d", a);
    else printf("%d,%d", a, b);
}

static void show(const char *mark, char *s) {
    printf("%s%s", mark, s);
    if (!strchr(s, '\n')) printf("\n\\ No newline at end of file\n");
}

// prints the hunk where a[i0..i1) was replaced by b[j0..j1)
static void hunk(text *a, int i0, int i1, text *b, int j0, int j1) {
    if (i0 == i1 && j0 == j1) return;
    if (i0 == i1) range(i0, i0), putchar('a'), range(j0 + 1, j1);
    else if (j0 == j1) range(i0 + 1, i1), putchar('d'), range(j0, j0);
    else range(i0 + 1, i1), putchar('c'), range(j0 + 1, j1);
    putchar('\n');
    for (int i = i0; i < i1; i++) show("< ", a->line[i]);
    if (i0 < i1 && j0 < j1) puts("---");
    for (int j = j0; j < j1; j++) show("> ", b->line[j]);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: diff file1 file2\n");
        return 2;
    }
    text a = {0}, b = {0};
    if (load(argv[1], &a) < 0 || load(argv[2], &b) < 0) return 2;
    // skip the common start and end, then a longest-common-subsequence table for the middle
    int pre = 0;
    while (pre < a.n && pre < b.n && !strcmp(a.line[pre], b.line[pre])) pre++;
    int suf = 0;
    while (suf < a.n - pre && suf < b.n - pre && !strcmp(a.line[a.n - 1 - suf], b.line[b.n - 1 - suf])) suf++;
    int n = a.n - pre - suf, m = b.n - pre - suf;
    if (!n && !m) return 0;
    if ((long)(n + 1) * (m + 1) > 16L * 1024 * 1024) {
        fprintf(stderr, "diff: files too different to compare\n");
        return 2;
    }
    int *lcs = calloc((size_t)(n + 1) * (m + 1), sizeof(int));
#define L(i, j) lcs[(size_t)(i) * (m + 1) + (j)]
    for (int i = n - 1; i >= 0; i--)
        for (int j = m - 1; j >= 0; j--)
            L(i, j) = !strcmp(a.line[pre + i], b.line[pre + j]) ? L(i + 1, j + 1) + 1
                    : L(i + 1, j) > L(i, j + 1) ? L(i + 1, j) : L(i, j + 1);
    int i = 0, j = 0, hi = 0, hj = 0;
    while (i < n || j < m) {
        if (i < n && j < m && !strcmp(a.line[pre + i], b.line[pre + j])) {
            hunk(&a, pre + hi, pre + i, &b, pre + hj, pre + j);
            i++, j++;
            hi = i, hj = j;
        } else if (j < m && (i == n || L(i, j + 1) >= L(i + 1, j))) {
            j++;
        } else {
            i++;
        }
    }
    hunk(&a, pre + hi, pre + i, &b, pre + hj, pre + j);
    return 1;
}
