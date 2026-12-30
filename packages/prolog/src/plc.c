// plc: compiles Prolog files into a program. "plc hello.pl" writes ./hello;
// "plc -o prog a.pl b.pl" names the program. The work is done by prolog -c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    const char *out = NULL;
    char **files = calloc((size_t)argc + 1, sizeof(char *));
    int n = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            puts("usage: plc [-o program] file.pl ...\n"
                 "Compiles Prolog files into a program you run directly (./program).\n"
                 "The program runs initialization(main, main), or main/0 if there is no such directive.");
            return 0;
        } else
            files[n++] = argv[i];
    }
    if (!n) {
        fprintf(stderr, "plc: no input files (try plc --help)\n");
        return 2;
    }
    char def[4096];
    if (!out) { // hello.pl -> hello
        const char *base = strrchr(files[0], '/');
        base = base ? base + 1 : files[0];
        snprintf(def, sizeof def, "%s", base);
        char *dot = strrchr(def, '.');
        if (dot && dot != def) *dot = 0;
        if (!strcmp(def, base)) strncat(def, ".out", sizeof def - strlen(def) - 1);
        out = def;
    }
    char **args = calloc((size_t)n + 6, sizeof(char *));
    int k = 0;
    args[k++] = "prolog";
    args[k++] = "-c";
    for (int i = 0; i < n; i++) args[k++] = files[i];
    args[k++] = "-o";
    args[k++] = (char *)out;
    args[k] = NULL;
    // the prolog beside plc first (a build tree), then the installed one
    const char *slash = strrchr(argv[0], '/');
    if (slash) {
        char near[4096];
        snprintf(near, sizeof near, "%.*sprolog", (int)(slash - argv[0] + 1), argv[0]);
        execv(near, args);
    }
    execv("/usr/bin/prolog", args);
    execvp("prolog", args);
    perror("plc: can't run prolog");
    return 1;
}
