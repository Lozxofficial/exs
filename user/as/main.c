// as: the assembler command.
//
//   as hello.s                 makes hello.o
//   as -o out.o a.s            names the object
//   as -x hello.s              makes the program hello, ready to run
//   as -x -e main -o prog p.s  starts it at main instead of _start
//
// Several input files are read one after the other as one source, like GNU
// as does; "-" or no file reads standard input.
#include "as.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(void) {
    fprintf(stderr,
            "usage: as [-x] [-e entry] [-o output] file.s ...\n"
            "  -o file   write the output here (default: file.o, or file for -x)\n"
            "  -x        make a program to run (from this source alone, no libraries)\n"
            "  -e name   with -x, start at name instead of _start\n"
            "x86-64, GNU syntax (AT&T; .intel_syntax noprefix for Intel).\n");
    exit(2);
}

static char *slurp(FILE *f, size_t *len) {
    size_t cap = 65536, n = 0;
    char *b = malloc(cap);
    if (!b) return NULL;
    for (;;) {
        if (n + 1 >= cap) {
            cap *= 2;
            char *nb = realloc(b, cap);
            if (!nb) return free(b), NULL;
            b = nb;
        }
        size_t r = fread(b + n, 1, cap - n - 1, f);
        if (!r) break;
        n += r;
    }
    b[n] = 0;
    *len = n;
    return b;
}

int main(int argc, char **argv) {
    const char *out = NULL, *entry = NULL;
    int exe = 0;
    const char *files[256];
    int nfiles = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strncmp(a, "-o", 2) && a[2]) out = a + 2;
        else if (!strcmp(a, "-x")) exe = 1;
        else if (!strcmp(a, "-e") && i + 1 < argc) entry = argv[++i];
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) usage();
        else if (!strcmp(a, "--64") || !strcmp(a, "-g") || !strcmp(a, "-c") || !strcmp(a, "-Q") || !strncmp(a, "-W", 2)) {
        } // what GNU as callers pass; nothing to do
        else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "as: unknown option %s\n", a);
            usage();
        } else if (nfiles < 256)
            files[nfiles++] = a;
    }
    if (entry && !exe) {
        fprintf(stderr, "as: -e goes with -x\n");
        return 2;
    }
    if (!nfiles) files[nfiles++] = "-";

    // all inputs, one after the other
    char *text = NULL;
    size_t len = 0;
    for (int i = 0; i < nfiles; i++) {
        FILE *f = strcmp(files[i], "-") ? fopen(files[i], "r") : stdin;
        if (!f) {
            fprintf(stderr, "as: can't open %s\n", files[i]);
            return 1;
        }
        size_t n;
        char *t = slurp(f, &n);
        if (f != stdin) fclose(f);
        if (!t) {
            fprintf(stderr, "as: out of memory\n");
            return 1;
        }
        char *nt = realloc(text, len + n + 2);
        if (!nt) return 1;
        text = nt;
        memcpy(text + len, t, n);
        len += n;
        text[len++] = '\n';
        text[len] = 0;
        free(t);
    }

    const char *name = strcmp(files[0], "-") ? files[0] : "<stdin>";
    char defout[1024];
    if (!out) {
        if (!strcmp(name, "<stdin>")) snprintf(defout, sizeof(defout), exe ? "a.out" : "a.o");
        else {
            const char *base = strrchr(name, '/');
            base = base ? base + 1 : name;
            const char *dot = strrchr(base, '.');
            size_t n = dot && dot != base ? (size_t)(dot - base) : strlen(base);
            snprintf(defout, sizeof(defout), "%.*s%s", (int)n, base, exe ? "" : ".o");
            if (exe && !dot) snprintf(defout, sizeof(defout), "%s.out", base);
        }
        out = defout;
    }

    static char err[8192];
    unsigned char *obj;
    size_t objlen;
    int rc = exe ? as_assemble_exe(text, name, entry, &obj, &objlen, err, sizeof(err))
                 : as_assemble(text, name, &obj, &objlen, err, sizeof(err));
    free(text);
    if (rc) {
        fputs(err[0] ? err : "as: failed\n", stderr);
        return 1;
    }
    unlink(out);
    int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, exe ? 0755 : 0644);
    if (fd < 0) {
        fprintf(stderr, "as: can't write %s\n", out);
        return 1;
    }
    size_t done = 0;
    while (done < objlen) {
        ssize_t w = write(fd, obj + done, objlen - done);
        if (w <= 0) {
            fprintf(stderr, "as: can't write %s\n", out);
            close(fd);
            return 1;
        }
        done += (size_t)w;
    }
    close(fd);
    free(obj);
    return 0;
}
