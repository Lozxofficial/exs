// test expression: exit 0 if the expression is true, 1 if false
//   -e -f -d -s -r -w -x file   -z -n string   s1 = s2   s1 != s2
//   n1 -eq -ne -lt -le -gt -ge n2   ! expr   expr -a expr   expr -o expr   ( expr )
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char **av;
static int ac, pos, bad;

static const char *next(void) { return pos < ac ? av[pos++] : (bad = 1, ""); }
static const char *peek(void) { return pos < ac ? av[pos] : 0; }

static int expr_or(void);

static int unary_file(char op, const char *path) {
    struct stat st;
    if (stat(path, &st) < 0) return 0;
    switch (op) {
    case 'e': return 1;
    case 'f': return S_ISREG(st.st_mode);
    case 'd': return S_ISDIR(st.st_mode);
    case 's': return st.st_size > 0;
    case 'r': return access(path, R_OK) == 0;
    case 'w': return access(path, W_OK) == 0;
    case 'x': return access(path, X_OK) == 0;
    }
    return 0;
}

static int primary(void) {
    const char *a = next();
    if (!strcmp(a, "!")) return !primary();
    if (!strcmp(a, "(")) {
        int r = expr_or();
        if (strcmp(next(), ")")) bad = 1;
        return r;
    }
    if (a[0] == '-' && a[1] && !a[2] && strchr("efdsrwxzn", a[1]) && peek()) {
        const char *b = next();
        if (a[1] == 'z') return !*b;
        if (a[1] == 'n') return *b != 0;
        return unary_file(a[1], b);
    }
    const char *op = peek();
    if (op && (!strcmp(op, "=") || !strcmp(op, "==") || !strcmp(op, "!="))) {
        pos++;
        int eq = !strcmp(a, next());
        return op[0] == '!' ? !eq : eq;
    }
    static const char *ops[] = {"-eq", "-ne", "-lt", "-le", "-gt", "-ge"};
    for (int i = 0; op && i < 6; i++) {
        if (strcmp(op, ops[i])) continue;
        pos++;
        long x = atol(a), y = atol(next());
        switch (i) {
        case 0: return x == y;
        case 1: return x != y;
        case 2: return x < y;
        case 3: return x <= y;
        case 4: return x > y;
        default: return x >= y;
        }
    }
    return *a != 0; // a lone string is true when not empty
}

static int expr_and(void) {
    int r = primary();
    while (peek() && !strcmp(peek(), "-a")) {
        pos++;
        r = primary() && r;
    }
    return r;
}

static int expr_or(void) {
    int r = expr_and();
    while (peek() && !strcmp(peek(), "-o")) {
        pos++;
        r = expr_and() || r;
    }
    return r;
}

int main(int argc, char **argv) {
    av = argv, ac = argc, pos = 1;
    if (ac <= 1) return 1;
    int r = expr_or();
    if (bad || pos != ac) {
        fprintf(stderr, "test: bad expression\n");
        return 2;
    }
    return !r;
}
