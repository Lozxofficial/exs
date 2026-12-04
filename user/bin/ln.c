// ln -s [-f] target link   (only symbolic links: exs filesystems have no hard links)
// ln -s [-f] target... dir
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int make(const char *target, const char *link, int force) {
    if (force) unlink(link);
    if (symlink(target, link) == 0) return 0;
    fprintf(stderr, "ln: %s: %s\n", link, strerror(errno));
    return 1;
}

int main(int argc, char **argv) {
    int opt, sym = 0, force = 0;
    while ((opt = getopt(argc, argv, "sf")) != -1) {
        if (opt == 's') sym = 1;
        else if (opt == 'f') force = 1;
        else return 2;
    }
    int n = argc - optind;
    if (!sym) {
        fprintf(stderr, "ln: only symbolic links (-s) are supported\n");
        return 1;
    }
    if (n < 1) {
        fprintf(stderr, "usage: ln -s [-f] target [link | dir]\n");
        return 2;
    }
    struct stat st;
    const char *last = argv[argc - 1];
    if (n == 1 || (n >= 2 && stat(last, &st) == 0 && S_ISDIR(st.st_mode))) {
        // ln -s a/b c/d dir: dir/b and dir/d; ln -s a/b: ./b
        const char *dir = n == 1 ? "." : last;
        int rc = 0;
        for (int i = optind; i < (n == 1 ? argc : argc - 1); i++) {
            const char *base = strrchr(argv[i], '/');
            base = base && base[1] ? base + 1 : argv[i];
            char path[1024];
            snprintf(path, sizeof(path), "%s/%s", dir, base);
            rc |= make(argv[i], path, force);
        }
        return rc;
    }
    if (n != 2) {
        fprintf(stderr, "ln: %s is not a directory\n", last);
        return 1;
    }
    return make(argv[optind], last, force);
}
