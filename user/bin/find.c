// find [path...] [-name pattern] [-type f|d] [-maxdepth n]: list files under directories
// Patterns use * ? and [...] like the shell.
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char *name_pat;
static char type_want;
static int maxdepth = -1;
static int rc;

static int match(const char *p, const char *s) {
    for (; *p; p++, s++) {
        if (*p == '*') {
            while (p[1] == '*') p++;
            for (const char *t = s;; t++) {
                if (match(p + 1, t)) return 1;
                if (!*t) return 0;
            }
        }
        if (!*s) return 0;
        if (*p == '?') continue;
        if (*p == '[') {
            const char *q = p + 1;
            int neg = *q == '!' || *q == '^', ok = 0;
            if (neg) q++;
            for (; *q && *q != ']'; q++) {
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    if (*s >= q[0] && *s <= q[2]) ok = 1;
                    q += 2;
                } else if (*q == *s) {
                    ok = 1;
                }
            }
            if (!*q || ok == neg) return 0;
            p = q;
            continue;
        }
        if (*p != *s) return 0;
    }
    return !*s;
}

static void walk(const char *path, int depth) {
    struct stat st;
    if ((depth ? lstat : stat)(path, &st) < 0) { // links below the starting point are not followed
        fprintf(stderr, "find: %s: %s\n", path, strerror(errno));
        rc = 1;
        return;
    }
    const char *base = strrchr(path, '/');
    base = base && base[1] ? base + 1 : path;
    int ok = (!name_pat || match(name_pat, base)) &&
             (!type_want || (type_want == 'd') == !!S_ISDIR(st.st_mode));
    if (ok) puts(path);
    if (!S_ISDIR(st.st_mode) || (maxdepth >= 0 && depth >= maxdepth)) return;
    DIR *d = opendir(path);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sub[1024];
        snprintf(sub, sizeof(sub), "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", e->d_name);
        walk(sub, depth + 1);
    }
    closedir(d);
}

int main(int argc, char **argv) {
    int i = 1;
    const char *paths[64];
    int n = 0;
    for (; i < argc && argv[i][0] != '-' && n < 64; i++) paths[n++] = argv[i];
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-name") && i + 1 < argc) name_pat = argv[++i];
        else if (!strcmp(argv[i], "-type") && i + 1 < argc) type_want = argv[++i][0];
        else if (!strcmp(argv[i], "-maxdepth") && i + 1 < argc) maxdepth = atoi(argv[++i]);
        else {
            fprintf(stderr, "find: unknown option %s\nusage: find [path...] [-name pattern] [-type f|d] [-maxdepth n]\n", argv[i]);
            return 2;
        }
    }
    if (!n) paths[n++] = ".";
    for (int k = 0; k < n; k++) walk(paths[k], 0);
    return rc;
}
