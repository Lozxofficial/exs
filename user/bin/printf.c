// printf format [arg...]: formatted output, like the C function
// Handles %d %i %u %x %X %o %c %s %f %e %g %% with flags and widths, and \n \t \\ \e escapes;
// the format repeats while arguments are left.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int rc;

static const char *escape(const char *p) {
    switch (*p) {
    case 'n': putchar('\n'); break;
    case 't': putchar('\t'); break;
    case 'r': putchar('\r'); break;
    case 'e': putchar('\033'); break;
    case 'a': putchar('\a'); break;
    case '\\': putchar('\\'); break;
    case '0': {
        int c = 0, k = 0;
        while (k < 3 && p[1] >= '0' && p[1] <= '7') c = c * 8 + (*++p - '0'), k++;
        putchar(c);
        break;
    }
    default: putchar('\\'); putchar(*p);
    }
    return p;
}

static long long int_arg(const char *s) {
    if (s[0] == '\'' || s[0] == '"') return (unsigned char)s[1];
    char *end;
    long long v = strtoll(s, &end, 0);
    if (*end) {
        fprintf(stderr, "printf: %s: not a number\n", s);
        rc = 1;
    }
    return v;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: printf format [arg...]\n");
        return 2;
    }
    const char *fmt = argv[1];
    int ai = 2;
    do {
        int used = 0;
        for (const char *p = fmt; *p; p++) {
            if (*p == '\\' && p[1]) {
                p = escape(p + 1);
                continue;
            }
            if (*p != '%') {
                putchar(*p);
                continue;
            }
            if (p[1] == '%') {
                putchar('%');
                p++;
                continue;
            }
            // copy the spec: flags, width, precision, conversion
            char spec[32] = "%";
            int n = 1;
            p++;
            while (*p && strchr("-+ #0123456789.", *p) && n < 28) spec[n++] = *p++;
            char conv = *p;
            if (!conv) break;
            const char *arg = ai < argc ? argv[ai++] : "";
            used = 1;
            switch (conv) {
            case 'd': case 'i':
                spec[n++] = 'l', spec[n++] = 'l', spec[n++] = 'd';
                printf(spec, int_arg(*arg ? arg : "0"));
                break;
            case 'u': case 'x': case 'X': case 'o':
                spec[n++] = 'l', spec[n++] = 'l', spec[n++] = conv;
                printf(spec, (unsigned long long)int_arg(*arg ? arg : "0"));
                break;
            case 'f': case 'e': case 'g': case 'E': case 'G':
                spec[n++] = conv;
                printf(spec, strtod(arg, 0));
                break;
            case 'c':
                spec[n++] = 'c';
                printf(spec, arg[0]);
                break;
            case 's':
                spec[n++] = 's';
                printf(spec, arg);
                break;
            case 'b':
                for (const char *q = arg; *q; q++) {
                    if (*q == '\\' && q[1]) q = escape(q + 1);
                    else putchar(*q);
                }
                break;
            default:
                fprintf(stderr, "printf: %%%c: unknown conversion\n", conv);
                return 1;
            }
        }
        if (!used) break;
    } while (ai < argc);
    return rc;
}
