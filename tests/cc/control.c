// Control flow: switch with ranges and fallthrough, goto, computed goto, loops.
#include <stdio.h>

static const char *kind(int c) {
    switch (c) {
    case 'a' ... 'z': return "lower";
    case 'A' ... 'Z': return "upper";
    case '0': case '1': case '2': return "low digit";
    case '3' ... '9': return "digit";
    default: return "other";
    }
}

static int fall(int x) {
    int r = 0;
    switch (x) {
    case 1: r += 1;
    case 2: r += 10;
        break;
    case 3: { r = 100; }
    default: r += 1000;
    }
    return r;
}

static int computed(int n) {
    static void *labels[] = {&&zero, &&one, &&two};
    int r = 0;
    goto *labels[n % 3];
zero: r += 1;
one: r += 10;
two: r += 100;
    return r;
}

static long sw64(long x) {
    switch (x) {
    case 10000000000L: return 1;
    case -5: return 2;
    }
    return 0;
}

int main(void) {
    printf("%s %s %s %s %s\n", kind('q'), kind('Q'), kind('1'), kind('7'), kind('#'));
    printf("%d %d %d %d\n", fall(1), fall(2), fall(3), fall(9));
    printf("%d %d %d\n", computed(0), computed(1), computed(5));
    printf("%ld %ld %ld\n", sw64(10000000000L), sw64(-5), sw64(3));
    int i = 0, sum = 0;
loop:
    if (i < 10) { sum += i; i++; goto loop; }
    printf("%d\n", sum);
    sum = 0;
    for (int j = 0; j < 100; j++) {
        if (j % 3 == 0) continue;
        if (j > 50) break;
        sum += j;
    }
    do { sum--; } while (sum > 1000);
    printf("%d\n", sum);
    int n = 0;
    while (1) { if (++n == 7) break; }
    printf("%d\n", n);
    int k = ({ int t = 5; t * t; });
    printf("%d %d\n", k, 3 ?: 4);
    return 0;
}
