// Functions: varargs, function pointers, recursion, static locals, VLAs, K&R.
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

struct pt { double x, y; };
struct tri { int a, b, c; };

static double vsum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    double s = 0;
    for (int i = 0; i < n; i++) {
        int kind = va_arg(ap, int);
        if (kind == 0) s += va_arg(ap, int);
        else if (kind == 1) s += va_arg(ap, double);
        else if (kind == 2) { struct pt p = va_arg(ap, struct pt); s += p.x * p.y; }
        else if (kind == 3) { struct tri t = va_arg(ap, struct tri); s += t.a + t.b + t.c; }
        else s += va_arg(ap, long);
    }
    va_end(ap);
    return s;
}

static int my_printf(char *buf, const char *fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(buf, 100, fmt, ap);
    char tmp[100];
    vsnprintf(tmp, 100, fmt, aq);
    va_end(aq);
    va_end(ap);
    return n + (strcmp(buf, tmp) == 0) * 1000;
}

static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static int counter(void) { static int c = 10; return c++; }
static int add(int a, int b) { return a + b; }
static int mul(int a, int b) { return a * b; }
static int apply(int (*f)(int, int), int a, int b) { return f(a, b); }
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static int vla(int n) {
    int a[n][n + 1];
    for (int i = 0; i < n; i++)
        for (int j = 0; j <= n; j++) a[i][j] = i * j;
    return a[n - 1][n] + (int)sizeof(a);
}
int old_style(a, b) int a; char *b; { return a + (int)strlen(b); }
static float fsq(float x) { return x * x; }
static double many_d(double a, double b, double c, double d, double e, double f, double g, double h, double i, double j) {
    return a + b + c + d + e + f + g + h + i * 2 + j * 3;
}

int main(void) {
    struct pt p = {1.5, 4};
    struct tri t = {1, 2, 3};
    printf("%.2f\n", vsum(6, 0, 5, 1, 2.25, 2, p, 3, t, 4, 1L << 40, 0, -1));
    char buf[100];
    int n = my_printf(buf, "%s-%d-%.1f", "x", 42, 2.5);
    printf("%s %d\n", buf, n);
    printf("%d %d %d %d\n", fib(20), counter(), counter(), counter());
    int (*ops[])(int, int) = {add, mul};
    printf("%d %d\n", apply(ops[0], 6, 7), apply(*ops[1], 6, 7));
    int arr[] = {5, 3, 9, 1, 7};
    qsort(arr, 5, sizeof(int), cmp);
    printf("%d %d %d %d %d\n", arr[0], arr[1], arr[2], arr[3], arr[4]);
    printf("%d %d\n", vla(4), old_style(3, "four"));
    printf("%.2f %.1f\n", fsq(1.5f), many_d(1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
    char *dup = strdup("heap");
    printf("%s %zu\n", dup, strlen(dup));
    free(dup);
    return 0;
}
