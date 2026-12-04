// ls [-la] [path...]
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int long_fmt, show_all;

static void show(const char *dir, const char *name, int type) {
    const char *color = type == DT_DIR ? "\033[94m" : type == DT_CHR ? "\033[93m" : type == DT_LNK ? "\033[96m" : "";
    if (!long_fmt) {
        printf("%s%s\033[0m%s\n", color, name, type == DT_DIR ? "/" : "");
        return;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    struct stat st = {0};
    lstat(path, &st);
    char kind = type == DT_DIR ? 'd' : type == DT_CHR ? 'c' : type == DT_LNK ? 'l' : '-';
    char target[512] = "";
    ssize_t n = type == DT_LNK ? readlink(path, target + 4, sizeof(target) - 5) : -1;
    if (n >= 0) {
        memcpy(target, " -> ", 4);
        target[4 + n] = 0;
    }
    char perms[10];
    for (int i = 0; i < 9; i++) perms[i] = (st.st_mode >> (8 - i)) & 1 ? "rwxrwxrwx"[i] : '-';
    perms[9] = 0;
    char when[32] = "";
    time_t t = st.st_mtime;
    if (t > 86400 * 365) strftime(when, sizeof(when), "%Y-%m-%d %H:%M", localtime(&t));
    printf("%c%s %8ld %16s  %s%s\033[0m%s\n", kind, perms, (long)st.st_size, when, color, name, target);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int list(const char *path) {
    struct stat st;
    if (stat(path, &st) < 0) {
        fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
        return 1;
    }
    struct stat lst;
    if (!S_ISDIR(st.st_mode) || (long_fmt && path[strlen(path) - 1] != '/' && !lstat(path, &lst) && S_ISLNK(lst.st_mode))) {
        // a link named on its own is shown as a link with -l (as ls -l does), its directory without
        int link = !lstat(path, &lst) && S_ISLNK(lst.st_mode);
        show(path[0] == '/' ? "" : ".", path, link ? DT_LNK : S_ISCHR(st.st_mode) ? DT_CHR : DT_REG);
        return 0;
    }
    DIR *d = opendir(path);
    if (!d) {
        fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
        return 1;
    }
    // collect "<type><name>" strings so the listing can be sorted
    char **names = 0;
    size_t n = 0, cap = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] == '.' && !show_all) continue;
        if (n == cap) names = realloc(names, (cap = cap ? cap * 2 : 32) * sizeof(char *));
        size_t len = strlen(e->d_name);
        names[n] = malloc(len + 2);
        names[n][0] = (char)e->d_type;
        memcpy(names[n] + 1, e->d_name, len + 1);
        n++;
    }
    closedir(d);
    qsort(names, n, sizeof(char *), by_name);
    for (size_t i = 0; i < n; i++) {
        show(path, names[i] + 1, names[i][0]);
        free(names[i]);
    }
    free(names);
    return 0;
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "la")) != -1) {
        if (opt == 'l') long_fmt = 1;
        else if (opt == 'a') show_all = 1;
        else return 2;
    }
    if (optind == argc) return list(".");
    int rc = 0, many = argc - optind > 1;
    for (int i = optind; i < argc; i++) {
        if (many) printf("%s:\n", argv[i]);
        rc |= list(argv[i]);
    }
    return rc;
}
