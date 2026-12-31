// sin, cos, tan and the hyperbolic functions, correctly reduced (fdlibm's
// kernels), since exs's libc loses accuracy near multiples of pi.
#include <math.h>
#include "r.h"

static const double S1 = -1.66666666666666324348e-01, S2 = 8.33333333332248946124e-03,
                    S3 = -1.98412698298579493134e-04, S4 = 2.75573137070700676789e-06,
                    S5 = -2.50507602534068634195e-08, S6 = 1.58969099521155010221e-10;
static const double C1 = 4.16666666666666019037e-02, C2 = -1.38888888888741095749e-03,
                    C3 = 2.48015872894767294178e-05, C4 = -2.75573143513906633035e-07,
                    C5 = 2.08757232129817482790e-09, C6 = -1.13596475577881948265e-11;

static double ksin(double x, double y, int iy) {
    double z = x * x, v = z * x;
    double r = S2 + z * (S3 + z * (S4 + z * (S5 + z * S6)));
    if (iy == 0) return x + v * (S1 + z * r);
    return x - ((z * (0.5 * y - v * r) - y) - v * S1);
}

static double kcos(double x, double y) {
    double z = x * x;
    double r = z * (C1 + z * (C2 + z * (C3 + z * (C4 + z * (C5 + z * C6)))));
    double hz = 0.5 * z, w = 1.0 - hz;
    return w + (((1.0 - w) - hz) + (z * r - x * y));
}

// x = n * pi/2 + y[0] + y[1]; returns n mod 4, or -1 if x is too large here
static int reduce(double x, double *y) {
    static const double invpio2 = 6.36619772367581382433e-01;
    static const double pio2_1 = 1.57079632673412561417e+00, pio2_1t = 6.07710050650619224932e-11;
    static const double pio2_2 = 6.07710050630396597660e-11, pio2_2t = 2.02226624879595063154e-21;
    static const double pio2_3 = 2.02226624871116645580e-21, pio2_3t = 8.47842766036889956997e-32;
    if (fabs(x) > 1e8) return -1;
    double fn = floor(x * invpio2 + 0.5);
    double r = x - fn * pio2_1, w = fn * pio2_1t, t;
    t = r; w = fn * pio2_2; r = t - w; w = fn * pio2_2t - ((t - r) - w);
    t = r; w = fn * pio2_3; r = t - w; w = fn * pio2_3t - ((t - r) - w);
    y[0] = r - w;
    y[1] = (r - y[0]) - w;
    long n = (long)fn;
    return (int)(n & 3);
}

double r_sin(double x) {
    if (isnan(x) || isinf(x)) return NAN;
    if (fabs(x) < 0.7853981633974483) return fabs(x) < 1e-9 ? x : ksin(x, 0, 0);
    double y[2];
    int n = reduce(x, y);
    if (n < 0) return sin(x);
    switch (n) {
    case 0: return ksin(y[0], y[1], 1);
    case 1: return kcos(y[0], y[1]);
    case 2: return -ksin(y[0], y[1], 1);
    default: return -kcos(y[0], y[1]);
    }
}

double r_cos(double x) {
    if (isnan(x) || isinf(x)) return NAN;
    if (fabs(x) < 0.7853981633974483) return kcos(x, 0);
    double y[2];
    int n = reduce(x, y);
    if (n < 0) return cos(x);
    switch (n) {
    case 0: return kcos(y[0], y[1]);
    case 1: return -ksin(y[0], y[1], 1);
    case 2: return -kcos(y[0], y[1]);
    default: return ksin(y[0], y[1], 1);
    }
}

double r_tan(double x) {
    if (isnan(x) || isinf(x)) return NAN;
    double y[2] = {x, 0};
    int n = fabs(x) < 0.7853981633974483 ? 0 : reduce(x, y);
    if (n < 0) return tan(x);
    double s = ksin(y[0], y[1], 1), c = kcos(y[0], y[1]);
    return n & 1 ? -c / s : s / c;
}

double r_sinh(double x) {
    double ax = fabs(x), h = x < 0 ? -0.5 : 0.5;
    if (isnan(x)) return x;
    if (ax < 22) {
        if (ax < 1e-9) return x;
        double t = r_expm1(ax);
        if (ax < 1) return h * (2.0 * t - t * t / (t + 1.0));
        return h * (t + t / (t + 1.0));
    }
    if (ax < 709.78) return h * exp(ax);
    double w = exp(0.5 * ax);
    return (h * w) * w;
}

double r_cosh(double x) {
    double ax = fabs(x);
    if (isnan(x)) return x;
    if (ax < 0.34657359027997264) {
        double t = r_expm1(ax), w = 1 + t;
        if (ax < 1e-27) return w;
        return 1 + (t * t) / (w + w);
    }
    if (ax < 22) { double t = exp(ax); return 0.5 * t + 0.5 / t; }
    if (ax < 709.78) return 0.5 * exp(ax);
    double w = exp(0.5 * ax);
    return (0.5 * w) * w;
}

double r_tanh(double x) {
    double ax = fabs(x), z;
    if (isnan(x)) return x;
    if (ax < 22) {
        if (ax < 1e-18) return x;
        if (ax >= 1) { double t = r_expm1(2 * ax); z = 1 - 2 / (t + 2); }
        else { double t = r_expm1(-2 * ax); z = -t / (t + 2); }
    } else z = 1;
    return x < 0 ? -z : z;
}

// expm1 by Kahan's trick (exs's libc expm1 loses digits); exp and log are exact enough
double r_expm1(double x) {
    if (isnan(x)) return x;
    if (fabs(x) < 1e-5) return x + x * x / 2 + x * x * x / 6;
    if (fabs(x) > 0.5) return exp(x) - 1;
    double u = exp(x);
    if (u == 1.0) return x;
    double um1 = u - 1.0;
    if (um1 == -1.0) return -1.0;
    return um1 * x / log(u);
}
