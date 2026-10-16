// tee [-a] [file...]: copy standard input to standard output and to files
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int append = 0, opt, rc = 0;
    while ((opt = getopt(argc, argv, "a")) != -1) {
        if (opt != 'a') return 2;
        append = 1;
    }
    FILE *out[32];
    int n = 0;
    for (int i = optind; i < argc && n < 32; i++) {
        if (!(out[n] = fopen(argv[i], append ? "a" : "w"))) {
            fprintf(stderr, "tee: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        n++;
    }
    char buf[4096];
    ssize_t len;
    while ((len = read(0, buf, sizeof(buf))) > 0) {
        write(1, buf, len);
        for (int i = 0; i < n; i++) fwrite(buf, 1, len, out[i]);
    }
    for (int i = 0; i < n; i++) fclose(out[i]);
    return rc;
}
