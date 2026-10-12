// calc [expression]: evaluates arithmetic with + - * / % ^, parentheses,
// the constants pi and e, and sqrt sin cos tan log ln exp abs floor ceil.
// Without an argument it reads one expression per line; "ans" is the last result.
#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *p;
static jmp_buf fail;
static const char *error;
static double ans;

static void bad(const char *msg) {
    error = msg;
    longjmp(fail, 1);
}

static void skip(void) {
    while (isspace((unsigned char)*p)) p++;
}

static double expr(void);

static double primary(void) {
    skip();
    if (*p == '(') {
        p++;
        double v = expr();
        skip();
        if (*p++ != ')') bad("missing )");
        return v;
    }
    if (*p == '-') return p++, -primary();
    if (*p == '+') return p++, primary();
    if (isdigit((unsigned char)*p) || *p == '.') {
        char *end;
        double v = strtod(p, &end);
        if (end == p) bad("bad number");
        p = end;
        return v;
    }
    if (isalpha((unsigned char)*p)) {
        char name[16];
        int n = 0;
        while (isalnum((unsigned char)*p) && n < 15) name[n++] = *p++;
        name[n] = 0;
        if (!strcmp(name, "pi")) return M_PI;
        if (!strcmp(name, "e")) return M_E;
        if (!strcmp(name, "ans")) return ans;
        static const struct {
            const char *name;
            double (*fn)(double);
        } fns[] = {{"sqrt", sqrt}, {"sin", sin},     {"cos", cos},     {"tan", tan},   {"log", log10},
                   {"ln", log},    {"exp", exp},     {"abs", fabs},    {"floor", floor}, {"ceil", ceil},
                   {"asin", asin}, {"acos", acos},   {"atan", atan},   {"round", round}};
        for (size_t i = 0; i < sizeof(fns) / sizeof(fns[0]); i++)
            if (!strcmp(name, fns[i].name)) return fns[i].fn(primary());
        bad("unknown name");
    }
    bad(*p ? "unexpected character" : "expression ends too soon");
    return 0;
}

static double power(void) {
    double b = primary();
    skip();
    if (*p == '^') {
        p++;
        return pow(b, power()); // right associative
    }
    return b;
}

static double term(void) {
    double v = power();
    for (;;) {
        skip();
        if (*p == '*') p++, v *= power();
        else if (*p == '/') p++, v /= power();
        else if (*p == '%') p++, v = fmod(v, power());
        else return v;
    }
}

static double expr(void) {
    double v = term();
    for (;;) {
        skip();
        if (*p == '+') p++, v += term();
        else if (*p == '-') p++, v -= term();
        else return v;
    }
}

static int eval(const char *s) {
    p = s;
    if (setjmp(fail)) {
        fprintf(stderr, "calc: %s\n", error);
        return 1;
    }
    double v = expr();
    skip();
    if (*p) bad("unexpected character");
    ans = v;
    if (v == (long long)v && fabs(v) < 1e15) printf("%lld\n", (long long)v);
    else printf("%.10g\n", v);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        char buf[1024] = "";
        for (int i = 1; i < argc; i++) {
            strncat(buf, argv[i], sizeof(buf) - strlen(buf) - 2);
            strcat(buf, " ");
        }
        return eval(buf);
    }
    char line[1024];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\n")] = 0;
        if (!strcmp(line, "q") || !strcmp(line, "quit")) break;
        if (line[0]) eval(line);
    }
    return 0;
}
