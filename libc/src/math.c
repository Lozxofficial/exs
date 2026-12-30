// <math.h> on top of the x87 unit, which has instructions for the hard
// parts (sin, cos, log2, 2^x, atan, remainders) in 80-bit precision. On ARM
// those parts are in aarch64/math.c instead.
#include <math.h>
#include <stdint.h>

static inline uint64_t bits(double x) {
    union {
        double d;
        uint64_t u;
    } v = {x};
    return v.u;
}
static inline double from_bits(uint64_t u) {
    union {
        uint64_t u;
        double d;
    } v = {u};
    return v.d;
}

double fabs(double x) { return from_bits(bits(x) & ~(1ULL << 63)); }
#if !defined(__aarch64__) // (ARM: aarch64/math.c)
double sqrt(double x) {
    double r;
    __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}
#endif

double trunc(double x) {
    int e = (int)((bits(x) >> 52) & 0x7FF) - 1023;
    if (e >= 52) return x;                                   // already an integer (or inf/nan)
    if (e < 0) return from_bits(bits(x) & (1ULL << 63));     // |x| < 1: signed zero
    return from_bits(bits(x) & ~((1ULL << (52 - e)) - 1));   // clear fraction bits
}
double floor(double x) {
    double t = trunc(x);
    return t > x ? t - 1 : t;
}
double ceil(double x) {
    double t = trunc(x);
    return t < x ? t + 1 : t;
}
double round(double x) { return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5); }

double modf(double x, double *ip) {
    double t = trunc(x);
    *ip = t;
    return isinf(x) ? from_bits(bits(x) & (1ULL << 63)) : x - t;
}

#if !defined(__aarch64__) // (ARM: aarch64/math.c)
double fmod(double x, double y) {
    long double a = x, b = y;
    __asm__("1: fprem\n\t"
            "fnstsw %%ax\n\t"
            "testw $0x400, %%ax\n\t"
            "jnz 1b"
            : "+t"(a)
            : "u"(b)
            : "ax", "cc");
    return (double)a;
}

double ldexp(double x, int e) {
    long double r = x;
    long double n = e;
    __asm__("fscale" : "+t"(r) : "u"(n));
    return (double)r;
}
#endif

double frexp(double x, int *e) {
    if (x == 0 || isnan(x) || isinf(x)) {
        *e = 0;
        return x;
    }
    int k = 0;
    if (!((bits(x) >> 52) & 0x7FF)) { // subnormal: scale up first
        x *= 0x1p64;
        k = -64;
    }
    int ex = (int)((bits(x) >> 52) & 0x7FF) - 1022;
    *e = ex + k;
    return from_bits((bits(x) & ~(0x7FFULL << 52)) | (1022ULL << 52));
}

#if !defined(__aarch64__) // (ARM: aarch64/math.c)
// log2(x) * y in one instruction
static long double fyl2x(long double x, long double y) {
    long double r;
    __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

// 2^x for any x: split into integer and fraction, f2xm1 the fraction, fscale.
static long double exp2l_(long double x) {
    long double i = x, f;
    __asm__("frndint" : "+t"(i));
    f = x - i;
    __asm__("f2xm1" : "+t"(f));
    f += 1;
    __asm__("fscale" : "+t"(f) : "u"(i));
    return f;
}

double log2(double x) {
    if (x < 0 || isnan(x)) return NAN;
    if (x == 0) return -INFINITY;
    return (double)fyl2x(x, 1.0L);
}
double log(double x) {
    if (x < 0 || isnan(x)) return NAN;
    if (x == 0) return -INFINITY;
    return (double)fyl2x(x, 0.693147180559945309417232121458L);
}
double log10(double x) {
    if (x < 0 || isnan(x)) return NAN;
    if (x == 0) return -INFINITY;
    return (double)fyl2x(x, 0.301029995663981195213738894724L);
}

double exp(double x) {
    if (isnan(x)) return x;
    if (x > 710) return INFINITY;
    if (x < -746) return 0;
    return (double)exp2l_(x * 1.44269504088896340735992468100L);
}

double pow(double x, double y) {
    if (y == 0) return 1;
    if (x == 1) return 1;
    if (isnan(x) || isnan(y)) return NAN;
    double yi = trunc(y);
    int y_int = yi == y;
    if (y_int && fabs(y) <= 64) { // exact for small integer powers
        long double r = 1, b = x;
        long n = (long)fabs(y);
        for (; n; n >>= 1, b *= b)
            if (n & 1) r *= b;
        return (double)(y < 0 ? 1 / r : r);
    }
    if (x == 0) return y < 0 ? INFINITY : 0;
    if (x < 0) {
        if (!y_int) return NAN;
        int odd = fmod(fabs(y), 2) == 1;
        double r = (double)exp2l_(fyl2x(-x, y));
        return odd ? -r : r;
    }
    return (double)exp2l_(fyl2x(x, y));
}

double sin(double x) {
    if (isinf(x) || isnan(x)) return NAN;
    long double r = fmod(x, 2 * M_PI);
    __asm__("fsin" : "+t"(r));
    return (double)r;
}
double cos(double x) {
    if (isinf(x) || isnan(x)) return NAN;
    long double r = fmod(x, 2 * M_PI);
    __asm__("fcos" : "+t"(r));
    return (double)r;
}
#endif
double tan(double x) { return sin(x) / cos(x); }

#if !defined(__aarch64__) // (ARM: aarch64/math.c)
double atan2(double y, double x) {
    long double r;
    __asm__("fpatan" : "=t"(r) : "0"((long double)x), "u"((long double)y) : "st(1)");
    return (double)r;
}
double atan(double x) { return atan2(x, 1.0); }
#endif
double asin(double x) {
    if (x < -1 || x > 1) return NAN;
    return atan2(x, sqrt((1 - x) * (1 + x)));
}
double acos(double x) {
    if (x < -1 || x > 1) return NAN;
    return atan2(sqrt((1 - x) * (1 + x)), x);
}
#if !defined(__aarch64__) // (ARM: aarch64/math.c)
double hypot(double x, double y) {
    long double a = x, b = y;
    return (double)sqrt((double)(a * a + b * b));
}
#endif

float fabsf(float x) { return (float)fabs(x); }
#if !defined(__aarch64__) // (ARM: aarch64/math.c)
float sqrtf(float x) {
    float r;
    __asm__("sqrtss %1, %0" : "=x"(r) : "x"(x));
    return r;
}
#endif
float floorf(float x) { return (float)floor(x); }
float ceilf(float x) { return (float)ceil(x); }
float sinf(float x) { return (float)sin(x); }
float cosf(float x) { return (float)cos(x); }
float powf(float x, float y) { return (float)pow(x, y); }
