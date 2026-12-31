// Initializers, strings, _Generic, compound literals, atomics, inline asm, globals.
#include <stdio.h>
#include <string.h>
#include <setjmp.h>

int g_arr[5] = {1, 2, [4] = 5};
char g_str[] = "global";
const char *g_ptrs[] = {"a", "bb", g_str + 2};
int *g_p = &g_arr[3];
struct { int a; char *s; } g_st = {7, "st"};
int g_tentative;
int g_tentative;
static int g_static = 3;
double g_d = 1.0 / 4;
long g_diff = (char *)&g_arr[3] - (char *)&g_arr[0];
static int (*g_fp)(const char *) = puts;
_Thread_local int g_tls = 41;

#define TYPE(x) _Generic((x), int: "int", double: "double", char *: "char*", default: "other")

static jmp_buf jb;
static void jump(int v) { longjmp(jb, v); }

int main(void) {
    printf("%d %d %d %d %s %s %s\n", g_arr[0], g_arr[3], g_arr[4], *g_p + 1, g_str, g_ptrs[1], g_ptrs[2]);
    printf("%d %s %d %d %.2f %ld\n", g_st.a, g_st.s, g_tentative, g_static, g_d, g_diff);
    g_fp("via pointer");
    g_tls++;
    printf("%d\n", g_tls);
    char s[10] = "hi";
    char t[] = {'a', 'b', 0};
    printf("%s %s %zu %zu %d\n", s, t, sizeof s, sizeof "abc", s[5]);
    printf("%s %s %s %s\n", TYPE(1), TYPE(1.0), TYPE("x"), TYPE(1L));
    int *cl = (int[]){10, 20, 30};
    printf("%d\n", cl[1] + ((struct { int q; }){5}).q);
    int v = 5, old;
    old = __atomic_fetch_add(&v, 3, 5);
    printf("%d %d\n", old, v);
    int exp = 8;
    printf("%d %d\n", __atomic_compare_exchange_n(&v, &exp, 100, 0, 5, 5), v);
    printf("%d %d\n", __sync_val_compare_and_swap(&v, 1, 2), __sync_lock_test_and_set(&v, 9));
    long r;
    __asm__("lea (%1,%2,4), %0" : "=r"(r) : "r"(10L), "r"(3L));
    unsigned lo, hi;
    __asm__ volatile("mov $5, %%eax; mov $6, %%edx" : "=a"(lo), "=d"(hi));
    int acc = 1;
    __asm__("add %1, %0" : "+r"(acc) : "ri"(41));
    printf("%ld %u %u %d\n", r, lo, hi, acc);
    printf("%d %d %d %d\n", __builtin_popcount(0xff0f), __builtin_clz(1), __builtin_ctzl(1L << 40), __builtin_bswap32(0x11223344) == 0x44332211);
    int jr = setjmp(jb);
    if (jr == 0) jump(7);
    printf("jumped %d\n", jr);
    printf("%s %d\n", __func__, __LINE__);
    char multi[] = "abc" "def"
                   "ghi";
    printf("%s %c %d\n", multi, "xyz"[1], '\n');
    unsigned char esc[] = "\x41\101\t\\\"";
    printf("%d %d %d %d %d\n", esc[0], esc[1], esc[2], esc[3], esc[4]);
    return 0;
}
