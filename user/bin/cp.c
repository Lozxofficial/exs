// cp [-r] source... dest
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int recursive;

static int copy_file(const char *from, const char *to) {
    int in = open(from, O_RDONLY);
    if (in < 0) {
        fprintf(stderr, "cp: %s: %s\n", from, strerror(errno));
        return 1;
    }
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        fprintf(stderr, "cp: %s: %s\n", to, strerror(errno));
        close(in);
        return 1;
    }
    char buf[16384];
    ssize_t n;
    int rc = 0;
    while ((n = read(in, buf, sizeof(buf))) > 0)
        if (write(out, buf, n) != n) {
            fprintf(stderr, "cp: %s: %s\n", to, strerror(errno));
            rc = 1;
            break;
        }
    close(in);
    close(out);
    return rc || n < 0;
}

static int copy(const char *from, const char *to) {
    struct stat st;
    if (stat(from, &st) < 0) {
        fprintf(stderr, "cp: %s: %s\n", from, strerror(errno));
        return 1;
    }
    if (!S_ISDIR(st.st_mode)) return copy_file(from, to);
    if (!recursive) {
        fprintf(stderr, "cp: %s: is a directory (use -r)\n", from);
        return 1;
    }
    if (mkdir(to, 0755) < 0 && errno != EEXIST) {
        fprintf(stderr, "cp: %s: %s\n", to, strerror(errno));
        return 1;
    }
    DIR *d = opendir(from);
    if (!d) return 1;
    int rc = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char a[1024], b[1024];
        snprintf(a, sizeof(a), "%s/%s", from, e->d_name);
        snprintf(b, sizeof(b), "%s/%s", to, e->d_name);
        rc |= copy(a, b);
    }
    closedir(d);
    return rc;
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "rR")) != -1) {
        if (opt == '?') return 2;
        recursive = 1;
    }
    if (argc - optind < 2) {
        fprintf(stderr, "usage: cp [-r] source... dest\n");
        return 2;
    }
    const char *dest = argv[argc - 1];
    struct stat st;
    int into_dir = stat(dest, &st) == 0 && S_ISDIR(st.st_mode);
    if (argc - optind > 2 && !into_dir) {
        fprintf(stderr, "cp: %s: not a directory\n", dest);
        return 1;
    }
    int rc = 0;
    for (int i = optind; i < argc - 1; i++) {
        char target[1024];
        if (into_dir) {
            const char *base = strrchr(argv[i], '/');
            snprintf(target, sizeof(target), "%s/%s", dest, base ? base + 1 : argv[i]);
        } else {
            snprintf(target, sizeof(target), "%s", dest);
        }
        rc |= copy(argv[i], target);
    }
    return rc;
}
