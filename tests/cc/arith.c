// Integer and floating-point arithmetic, conversions, and comparisons.
#include <stdio.h>
#include <stdint.h>
#include <limits.h>

static int64_t sdiv(int64_t a, int64_t b) { return a / b; }
static uint64_t udiv(uint64_t a, uint64_t b) { return a / b; }

int main(void) {
    int a = 7, b = -3;
    printf("%d %d %d %d\n", a / b, a % b, -a / 2, -a % 2);
    unsigned u = 0xffffffffu;
    printf("%u %u %d\n", u + 1, u >> 4, (int)u);
    long l = LONG_MIN;
    printf("%ld %ld\n", l, l + 1);
    printf("%lld %llu\n", (long long)sdiv(-100, 7), (unsigned long long)udiv(~0ULL, 3));
    unsigned char c = 250;
    c += 10;
    signed char sc = 127;
    sc++;
    printf("%d %d\n", c, sc);
    short s = -1;
    unsigned short us = s;
    printf("%d %u %d\n", s, us, s == -1);
    printf("%d %d\n", -1 < 0u, -1L < 0u);
    printf("%d %d %d\n", 1 << 31 < 0, (1u << 31) > 0, (int)(1ull << 40 >> 38));
    double d = 1.0 / 3;
    float f = 2.5f;
    printf("%.10f %.3f %.3f\n", d, f * 2, d + f);
    printf("%d %ld %u %lu\n", (int)-2.7, (long)1e18, (unsigned)3.99, (unsigned long)1.8e19);
    printf("%d %d\n", (double)(unsigned long)18000000000000000000UL == 18e18, (float)(~0UL) == 18446744073709551616.0f);
    printf("%d %d %d %d\n", d < f, d > f, d == d, 0.1 + 0.2 == 0.3);
    double z = 0.0, nan = z / z;
    printf("%d %d %d\n", nan == nan, nan != nan, !nan);
    printf("%g %g %g\n", -0.0, 1e300 * 1e300, -f);
    int x = 10;
    x += 5; x -= 3; x *= 4; x /= 3; x %= 7; x <<= 3; x >>= 1; x &= 0x3c; x |= 1; x ^= 0xff;
    printf("%d\n", x);
    int i = 5;
    int j = i++ + ++i;
    printf("%d %d\n", i, j);
    long arr[4] = {1, 2, 3, 4};
    long *p = arr;
    p += 2;
    printf("%ld %ld %ld\n", *p, p[-1], (long)(p - arr));
    printf("%d %d %d\n", 5 > 3 && 2 > 1, 0 || 0, !!42);
    printf("%d\n", (a > 0) ? a : b);
    printf("%zu %zu %zu %zu %zu\n", sizeof(char), sizeof(short), sizeof(long), sizeof(float), sizeof(long double) >= 8);
    _Bool bb = 256;
    printf("%d %d\n", bb, (_Bool)0.1);
    printf("%x %o %#x\n", 255, 8, 16);
    uint32_t h = 2166136261u;
    for (const char *q = "hash me"; *q; q++) h = (h ^ (unsigned char)*q) * 16777619u;
    printf("%u\n", h);
    long long big = 1;
    for (int k = 0; k < 62; k++) big *= 2;
    printf("%lld\n", big);
    return 0;
}
