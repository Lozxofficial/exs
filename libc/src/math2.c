// More of math.h: hyperbolic and inverse hyperbolic functions, expm1,
// log1p, cbrt, nextafter, remainder, and float versions, built on the
// functions in math.c.
#include <math.h>
#include <stdint.h>
#include <string.h>

double expm1(double x) {
    if (fabs(x) < 1e-5) return x + x * x / 2 + x * x * x / 6;
    return exp(x) - 1;
}

double log1p(double x) {
    double u = 1 + x;
    if (u == 1) return x;
    return log(u) - ((u - 1) - x) / u; // corrects the rounding of 1 + x
}

double sinh(double x) {
    double t = expm1(fabs(x));
    double r = (t + t / (t + 1)) / 2;
    return x < 0 ? -r : r;
}

double cosh(double x) {
    double t = exp(fabs(x));
    return (t + 1 / t) / 2;
}

double tanh(double x) {
    if (fabs(x) > 22) return x < 0 ? -1 : 1;
    double t = expm1(2 * fabs(x));
    double r = t / (t + 2);
    return x < 0 ? -r : r;
}

double asinh(double x) {
    double a = fabs(x), r;
    if (a > 1e8) r = log(a) + 0.6931471805599453;
    else r = log1p(a + a * a / (1 + sqrt(1 + a * a)));
    return x < 0 ? -r : r;
}

double acosh(double x) {
    if (x < 1) return NAN;
    if (x > 1e8) return log(x) + 0.6931471805599453;
    return log1p(x - 1 + sqrt((x - 1) * (x + 1)));
}

double atanh(double x) {
    double a = fabs(x);
    if (a > 1) return NAN;
    if (a == 1) return x < 0 ? -INFINITY : INFINITY;
    double r = 0.5 * log1p(2 * a / (1 - a));
    return x < 0 ? -r : r;
}

double cbrt(double x) {
    if (x == 0 || isnan(x) || isinf(x)) return x;
    double a = fabs(x), r = pow(a, 1.0 / 3);
    r = r - (r * r * r - a) / (3 * r * r); // one Newton step polishes the last bits
    return x < 0 ? -r : r;
}

double nextafter(double x, double y) {
    if (isnan(x) || isnan(y)) return x + y;
    if (x == y) return y;
    uint64_t u;
    memcpy(&u, &x, 8);
    if (x == 0) u = 1 | (y < 0 ? 1ULL << 63 : 0);
    else if ((x < y) == (x > 0)) u++;
    else u--;
    double r;
    memcpy(&r, &u, 8);
    return r;
}

double remainder(double x, double y) {
    if (y == 0 || isinf(x) || isnan(x) || isnan(y)) return NAN;
    double r = fmod(x, y), ay = fabs(y);
    if (fabs(r) * 2 > ay || (fabs(r) * 2 == ay && fmod(fabs(x / y) - fabs(r / y), 2) >= 1))
        r += r > 0 ? -ay : ay;
    return r;
}

float nextafterf(float x, float y) {
    if (isnan(x) || isnan(y)) return x + y;
    if (x == y) return y;
    uint32_t u;
    memcpy(&u, &x, 4);
    if (x == 0) u = 1 | (y < 0 ? 1U << 31 : 0);
    else if ((x < y) == (x > 0)) u++;
    else u--;
    float r;
    memcpy(&r, &u, 4);
    return r;
}

float acosf(float x) { return (float)acos(x); }
float asinf(float x) { return (float)asin(x); }
float atanf(float x) { return (float)atan(x); }
float atan2f(float y, float x) { return (float)atan2(y, x); }
float tanf(float x) { return (float)tan(x); }
float sinhf(float x) { return (float)sinh(x); }
float coshf(float x) { return (float)cosh(x); }
float tanhf(float x) { return (float)tanh(x); }
float asinhf(float x) { return (float)asinh(x); }
float acoshf(float x) { return (float)acosh(x); }
float atanhf(float x) { return (float)atanh(x); }
float expf(float x) { return (float)exp(x); }
float expm1f(float x) { return (float)expm1(x); }
float logf(float x) { return (float)log(x); }
float log10f(float x) { return (float)log10(x); }
float log2f(float x) { return (float)log2(x); }
float log1pf(float x) { return (float)log1p(x); }
float cbrtf(float x) { return (float)cbrt(x); }
float hypotf(float x, float y) { return (float)hypot(x, y); }
float remainderf(float x, float y) { return (float)remainder(x, y); }
float fmodf(float x, float y) { return (float)fmod(x, y); }
float roundf(float x) { return (float)round(x); }
float truncf(float x) { return (float)trunc(x); }
