// ls [-l] [path...]
#include "../lib/ulib.h"

static int long_fmt;

static void show(const char *dir, const char *name, int type) {
    const char *color = type == DT_DIR ? "\033[94m" : type == DT_CHR ? "\033[93m" : "";
    if (!long_fmt) {
        printf("%s%s\033[0m%s\n", color, name, type == DT_DIR ? "/" : "");
        return;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    struct stat st = {0};
    stat(path, &st);
    char kind = type == DT_DIR ? 'd' : type == DT_CHR ? 'c' : '-';
    char perms[10];
    for (int i = 0; i < 9; i++) perms[i] = (st.st_mode >> (8 - i)) & 1 ? "rwxrwxrwx"[i] : '-';
    perms[9] = 0;
    printf("%c%s %8ld  %s%s\033[0m\n", kind, perms, st.st_size, color, name);
}

static int list(const char *path) {
    struct stat st;
    if (stat(path, &st) < 0) {
        dprintf(2, "ls: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if ((st.st_mode & S_IFMT) != S_IFDIR) {
        show(".", path, (st.st_mode & S_IFMT) == S_IFCHR ? DT_CHR : DT_REG);
        return 0;
    }
    int fd = open(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0) {
        dprintf(2, "ls: %s: %s\n", path, strerror(errno));
        return 1;
    }
    char buf[4096];
    int n;
    while ((n = getdents64(fd, buf, sizeof(buf))) > 0) {
        for (int off = 0; off < n;) {
            struct dirent *d = (struct dirent *)(buf + off);
            if (d->d_name[0] != '.') show(path, d->d_name, d->d_type);
            off += d->d_reclen;
        }
    }
    close(fd);
    return 0;
}

int main(int argc, char **argv) {
    int i = 1, rc = 0;
    if (i < argc && !strcmp(argv[i], "-l")) long_fmt = 1, i++;
    if (i == argc) return list(".");
    int many = argc - i > 1;
    for (; i < argc; i++) {
        if (many) printf("%s:\n", argv[i]);
        rc |= list(argv[i]);
    }
    return rc;
}
