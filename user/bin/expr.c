// expr: evaluate an integer or string expression, each part a separate argument
//   expr 3 + 4 '*' 2      expr length text     expr text : 'regex' is not supported
// Operators, lowest first: |  &  = != < <= > >=  + -  * / %
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char **av;
static int ac, pos, bad;

typedef struct { long n; const char *s; } val; // s set: a string that is not a number

static int is_num(const char *s, long *out) {
    char *end;
    if (!*s) return 0;
    *out = strtol(s, &end, 10);
    return !*end;
}

static val mk(const char *s) {
    val v = {0, s};
    if (is_num(s, &v.n)) v.s = 0;
    return v;
}
static val num(long n) { return (val){n, 0}; }
static int truth(val v) { return v.s ? *v.s != 0 : v.n != 0; }
static const char *peek(void) { return pos < ac ? av[pos] : 0; }
static int is(const char *op) { return peek() && !strcmp(peek(), op); }

static val e_or(void);

static val prim(void) {
    if (pos >= ac) {
        bad = 1;
        return num(0);
    }
    if (is("(")) {
        pos++;
        val v = e_or();
        if (!is(")")) bad = 1;
        pos++;
        return v;
    }
    if (is("length") && pos + 1 < ac) {
        pos++;
        return num((long)strlen(av[pos++]));
    }
    return mk(av[pos++]);
}

static val e_mul(void) {
    val a = prim();
    while (is("*") || is("/") || is("%")) {
        char op = av[pos++][0];
        val b = prim();
        if (a.s || b.s || (op != '*' && b.n == 0)) {
            fprintf(stderr, "expr: %s\n", a.s || b.s ? "non-integer argument" : "division by zero");
            exit(2);
        }
        a = num(op == '*' ? a.n * b.n : op == '/' ? a.n / b.n : a.n % b.n);
    }
    return a;
}

static val e_add(void) {
    val a = e_mul();
    while (is("+") || is("-")) {
        char op = av[pos++][0];
        val b = e_mul();
        if (a.s || b.s) {
            fprintf(stderr, "expr: non-integer argument\n");
            exit(2);
        }
        a = num(op == '+' ? a.n + b.n : a.n - b.n);
    }
    return a;
}

static val e_cmp(void) {
    val a = e_add();
    static const char *ops[] = {"=", "!=", "<", "<=", ">", ">="};
    for (;;) {
        int i = 0;
        while (i < 6 && !is(ops[i])) i++;
        if (i == 6) return a;
        pos++;
        val b = e_add();
        long c;
        if (a.s || b.s) {
            char x[32], y[32];
            snprintf(x, sizeof(x), "%ld", a.n), snprintf(y, sizeof(y), "%ld", b.n);
            c = strcmp(a.s ? a.s : x, b.s ? b.s : y);
        } else {
            c = a.n < b.n ? -1 : a.n > b.n;
        }
        int r = i == 0 ? c == 0 : i == 1 ? c != 0 : i == 2 ? c < 0 : i == 3 ? c <= 0 : i == 4 ? c > 0 : c >= 0;
        a = num(r);
    }
}

static val e_and(void) {
    val a = e_cmp();
    while (is("&")) {
        pos++;
        val b = e_cmp();
        if (!truth(a) || !truth(b)) a = num(0);
    }
    return a;
}

static val e_or(void) {
    val a = e_and();
    while (is("|")) {
        pos++;
        val b = e_and();
        if (!truth(a)) a = b;
    }
    return a;
}

int main(int argc, char **argv) {
    av = argv, ac = argc, pos = 1;
    if (argc < 2) {
        fprintf(stderr, "usage: expr expression\n");
        return 2;
    }
    val v = e_or();
    if (bad || pos != ac) {
        fprintf(stderr, "expr: syntax error\n");
        return 2;
    }
    if (v.s) puts(v.s);
    else printf("%ld\n", v.n);
    return !truth(v);
}
