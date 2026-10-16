// seq [-s sep] [first [step]] last: print a sequence of numbers
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    const char *sep = "\n";
    int opt;
    while ((opt = getopt(argc, argv, "s:")) != -1) {
        if (opt != 's') return 2;
        sep = optarg;
    }
    int n = argc - optind;
    if (n < 1 || n > 3) {
        fprintf(stderr, "usage: seq [-s sep] [first [step]] last\n");
        return 2;
    }
    double first = 1, step = 1, last = strtod(argv[argc - 1], 0);
    if (n >= 2) first = strtod(argv[optind], 0);
    if (n == 3) step = strtod(argv[optind + 1], 0);
    if (step == 0) return 1;
    // integers print as integers; otherwise use as many decimals as the inputs
    int decimals = 0;
    for (int i = optind; i < argc; i++) {
        const char *dot = strchr(argv[i], '.');
        if (dot && (int)strlen(dot + 1) > decimals) decimals = (int)strlen(dot + 1);
    }
    int first_out = 1;
    for (long i = 0;; i++) {
        double v = first + i * step;
        if (step > 0 ? v > last + 1e-9 : v < last - 1e-9) break;
        if (!first_out) fputs(sep, stdout);
        printf("%.*f", decimals, v);
        first_out = 0;
    }
    if (!first_out) putchar('\n');
    return 0;
}
