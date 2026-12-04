// rm [-rf] path...
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int recursive, force;

static int remove_path(const char *path) {
    struct stat st;
    if (lstat(path, &st) < 0) { // a link is removed itself, never what it points to
        if (force && errno == ENOENT) return 0;
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (S_ISDIR(st.st_mode)) {
        if (!recursive) {
            fprintf(stderr, "rm: %s: is a directory (use -r)\n", path);
            return 1;
        }
        int rc = 0;
        // removing entries shifts the directory under us, so re-open until empty
        for (int again = 1; again;) {
            again = 0;
            DIR *d = opendir(path);
            if (!d) break;
            for (struct dirent *e; (e = readdir(d));) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char child[1024];
                snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
                if (remove_path(child)) rc = 1;
                else again = 1;
            }
            closedir(d);
            if (rc) break;
        }
        if (!rc && rmdir(path) < 0) {
            fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
            rc = 1;
        }
        return rc;
    }
    if (unlink(path) < 0) {
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    int opt, rc = 0;
    while ((opt = getopt(argc, argv, "rRf")) != -1) {
        if (opt == 'r' || opt == 'R') recursive = 1;
        else if (opt == 'f') force = 1;
        else return 2;
    }
    for (int i = optind; i < argc; i++) rc |= remove_path(argv[i]);
    return rc;
}
