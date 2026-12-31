// Structs and unions: layout, bit-fields, passing and returning by value.
#include <stdio.h>
#include <string.h>
#include <stddef.h>

struct S1 { char c; int i; };
struct S2 { char a; double d; char b; };
struct small { int a, b; };
struct mix { double d; int i; };
struct fl { float a, b, c; };
struct big { long a, b, c, d; };
struct bits { unsigned a : 3; signed b : 5; unsigned c : 12; int d : 1; };
union U { int i; float f; char c[8]; };
struct __attribute__((packed)) P { char c; int i; };
struct flex { int n; int data[]; };

static struct small mk(int a, int b) { return (struct small){a, b}; }
static struct mix mkmix(double d, int i) { struct mix m = {d, i}; return m; }
static struct fl mkfl(float a) { return (struct fl){a, a * 2, a * 3}; }
static struct big mkbig(long x) { struct big b = {x, x + 1, x + 2, x + 3}; return b; }
static long sum_big(struct big b) { return b.a + b.b + b.c + b.d; }
static double sum_mix(struct mix m, struct small s, struct fl f) { return m.d + m.i + s.a + s.b + f.a + f.b + f.c; }
static long many(int a, int b, int c, int d, int e, int f, int g, struct big h, double x, int i) {
    return a + b + c + d + e + f + g + h.a + h.d + (long)x + i;
}

int main(void) {
    printf("%zu %zu %zu %zu\n", sizeof(struct S1), sizeof(struct S2), offsetof(struct S2, b), sizeof(struct P));
    struct small s = mk(3, 4);
    struct mix m = mkmix(2.5, 7);
    struct fl f = mkfl(1.5f);
    struct big bg = mkbig(10);
    printf("%d %d %.1f %d %.1f %.1f %.1f %ld\n", s.a, s.b, m.d, m.i, f.a, f.b, f.c, sum_big(bg));
    printf("%.1f\n", sum_mix(m, s, f));
    printf("%ld\n", many(1, 2, 3, 4, 5, 6, 7, bg, 8.9, 9));
    struct bits bt = {5, -3, 1000, -1};
    printf("%u %d %u %d %zu\n", bt.a, bt.b, bt.c, bt.d, sizeof bt);
    bt.a += 4;
    bt.b = 15;
    bt.c |= 0x800;
    printf("%u %d %u\n", bt.a, bt.b, bt.c);
    union U u;
    u.f = 1.0f;
    printf("%x %zu\n", u.i, sizeof u);
    struct S1 a1 = {1, 2}, a2;
    a2 = a1;
    a2.i++;
    printf("%d %d\n", a1.i, a2.i);
    struct { int x; struct { int y, z; }; union { int w; char q; }; } anon = {1, {2, 3}, {4}};
    printf("%d %d %d %d\n", anon.x, anon.y, anon.z, anon.w);
    struct S1 arr[3] = {[2] = {.i = 9, .c = 'x'}, [0].i = 1};
    printf("%d %d %c %d\n", arr[0].i, arr[1].i, arr[2].c, arr[2].i);
    struct flex *fx = __builtin_alloca(sizeof(struct flex) + 3 * sizeof(int));
    fx->n = 3;
    for (int i = 0; i < 3; i++) fx->data[i] = i * i;
    printf("%zu %d\n", sizeof(struct flex), fx->data[2]);
    struct S1 *ps = &arr[2];
    printf("%d %d\n", ps->i, (*ps).c);
    char buf[20];
    memset(buf, 'z', sizeof buf);
    struct small zero = {0};
    printf("%d %d %d\n", zero.a, zero.b, buf[19]);
    return 0;
}
