// du [-sh] [path...]: disk usage of directories (the sizes of the files in them)
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int summary, human;

static void show(long long bytes, const char *path) {
    if (human) {
        const char *units = "BKMGT";
        double v = (double)bytes;
        int u = 0;
        while (v >= 1024 && u < 4) v /= 1024, u++;
        if (u == 0) printf("%-7lld %s\n", bytes, path);
        else printf("%-7.1f%c %s\n", v, units[u], path);
    } else {
        printf("%-7lld %s\n", (bytes + 1023) / 1024, path);
    }
}

static long long du(const char *path, int depth) {
    struct stat st;
    if ((depth ? lstat : stat)(path, &st) < 0) { // links below the starting point are not followed
        fprintf(stderr, "du: %s: %s\n", path, strerror(errno));
        return 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (depth == 0) show(st.st_size, path);
        return st.st_size;
    }
    long long total = 0;
    DIR *d = opendir(path);
    if (d) {
        for (struct dirent *e; (e = readdir(d));) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char sub[1024];
            snprintf(sub, sizeof(sub), "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", e->d_name);
            total += du(sub, depth + 1);
        }
        closedir(d);
    }
    if (!summary || depth == 0) show(total, path);
    return total;
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "sh")) != -1) {
        if (opt == 's') summary = 1;
        else if (opt == 'h') human = 1;
        else return 2;
    }
    if (optind == argc) du(".", 0);
    for (int i = optind; i < argc; i++) du(argv[i], 0);
    return 0;
}
