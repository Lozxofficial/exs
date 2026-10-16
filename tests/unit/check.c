/* The runner for check.h: runs every registered test, prints PASS/FAIL lines
 * and writes the results as JSON (argv[1]). A failed CHECK ends its test. */
#include "check.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>

static struct test *tests, **tail = &tests;
static jmp_buf bail;
static char failure[1024];

void check_register(struct test *t) {
    *tail = t;
    tail = &t->next;
}

void check_fail(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    int n = snprintf(failure, sizeof failure, "%s:%d: ", file, line);
    va_start(ap, fmt);
    vsnprintf(failure + n, sizeof failure - n, fmt, ap);
    va_end(ap);
    longjmp(bail, 1);
}

static void json_str(FILE *f, const char *s) {
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fprintf(f, "\\%c", *s);
        else if ((unsigned char)*s < 0x20) fprintf(f, "\\u%04x", *s);
        else fputc(*s, f);
    }
    fputc('"', f);
}

int main(int argc, char **argv) {
    FILE *out = argc > 1 ? fopen(argv[1], "w") : 0;
    int passed = 0, failed = 0;
    if (out) fprintf(out, "{\"suite\": \"unit\", \"checks\": [\n");
    for (struct test *t = tests; t; t = t->next) {
        failure[0] = 0;
        if (!setjmp(bail)) t->fn();
        int ok = !failure[0];
        ok ? passed++ : failed++;
        printf("%s  %s [%s]%s%s\n", ok ? "PASS" : "FAIL", t->name, t->reqs, ok ? "" : "\n      ", failure);
        if (out) {
            fprintf(out, "%s {\"name\": ", t == tests ? "" : ",\n");
            json_str(out, t->name);
            fprintf(out, ", \"reqs\": ");
            json_str(out, t->reqs);
            fprintf(out, ", \"source\": ");
            char where[512];
            snprintf(where, sizeof where, "%s:%d", t->file, t->line);
            json_str(out, where);
            fprintf(out, ", \"result\": \"%s\"", ok ? "pass" : "fail");
            if (!ok) {
                fprintf(out, ", \"detail\": ");
                json_str(out, failure);
            }
            fprintf(out, "}");
        }
    }
    if (out) {
        fprintf(out, "\n], \"result\": \"%s\"}\n", failed ? "fail" : "pass");
        fclose(out);
    }
    printf("%d passed, %d failed\n", passed, failed);
    return failed != 0;
}
