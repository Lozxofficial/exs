// getopt, exec helpers and the C locale.
#include <errno.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern const char *__progname;

char *optarg;
int optind = 1, opterr = 1, optopt;

int getopt(int argc, char *const argv[], const char *opts) {
    static int pos = 1; // position inside a group like -abc
    if (optind == 0) optind = 1, pos = 1;
    if (optind >= argc || !argv[optind] || argv[optind][0] != '-' || !argv[optind][1]) return -1;
    if (!strcmp(argv[optind], "--")) {
        optind++;
        return -1;
    }
    int c = argv[optind][pos];
    const char *spec = c == ':' ? 0 : strchr(opts, c);
    int quiet = opts[0] == ':';
    if (!spec) {
        optopt = c;
        if (opterr && !quiet) fprintf(stderr, "%s: unknown option -%c\n", __progname, c);
        if (!argv[optind][++pos]) optind++, pos = 1;
        return '?';
    }
    if (spec[1] == ':') {
        if (argv[optind][pos + 1]) {
            optarg = &argv[optind][pos + 1];
        } else if (optind + 1 < argc) {
            optarg = argv[++optind];
        } else {
            optopt = c;
            optind++;
            pos = 1;
            if (quiet) return ':';
            if (opterr) fprintf(stderr, "%s: option -%c needs a value\n", __progname, c);
            return '?';
        }
        optind++;
        pos = 1;
        return c;
    }
    if (!argv[optind][++pos]) optind++, pos = 1;
    return c;
}

int execv(const char *path, char *const argv[]) { return execve(path, argv, environ); }

int execvp(const char *file, char *const argv[]) {
    if (strchr(file, '/')) return execve(file, argv, environ);
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/bin:/usr/bin";
    char buf[1024];
    int last = ENOENT;
    while (*path) {
        const char *colon = strchrnul(path, ':');
        int len = colon - path;
        snprintf(buf, sizeof(buf), "%.*s/%s", len ? len : 1, len ? path : ".", file);
        execve(buf, argv, environ);
        if (errno != ENOENT) last = errno;
        path = *colon ? colon + 1 : colon;
    }
    errno = last;
    return -1;
}

#define COLLECT_ARGS()                                                                                               \
    va_list ap;                                                                                                      \
    int n = 1;                                                                                                       \
    va_start(ap, arg);                                                                                               \
    while (va_arg(ap, char *)) n++;                                                                                  \
    va_end(ap);                                                                                                      \
    char *argv[n + 1];                                                                                               \
    argv[0] = (char *)arg;                                                                                           \
    va_start(ap, arg);                                                                                               \
    for (int i = 1; i <= n; i++) argv[i] = va_arg(ap, char *);                                                       \
    va_end(ap)

int execl(const char *path, const char *arg, ...) {
    COLLECT_ARGS();
    return execve(path, argv, environ);
}

int execlp(const char *file, const char *arg, ...) {
    COLLECT_ARGS();
    return execvp(file, argv);
}

char *setlocale(int category, const char *locale) {
    if (!locale || !*locale || !strcmp(locale, "C") || !strcmp(locale, "POSIX")) return "C";
    return 0;
}

struct lconv *localeconv(void) {
    static struct lconv c = {".", "", ""};
    return &c;
}
