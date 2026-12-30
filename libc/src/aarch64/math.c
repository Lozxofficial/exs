// The hard parts of <math.h> for ARM, which has no x87 unit to lean on (see
// ../math.c for the PC versions): square roots in hardware, the rest in C
// with the usual reductions and polynomials (after fdlibm), accurate to an
// ulp or two in double precision.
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

double sqrt(double x) {
    double r;
    __asm__("fsqrt %d0, %d1" : "=w"(r) : "w"(x));
    return r;
}

float sqrtf(float x) {
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
    return r;
}

// x * 2^n, also into and out of the subnormals (after musl's scalbn)
double ldexp(double x, int n) {
    double y = x;
    if (n > 1023) {
        y *= 0x1p1023;
        n -= 1023;
        if (n > 1023) {
            y *= 0x1p1023;
            n -= 1023;
            if (n > 1023) n = 1023;
        }
    } else if (n < -1022) {
        y *= 0x1p-1022 * 0x1p53;
        n += 1022 - 53;
        if (n < -1022) {
            y *= 0x1p-1022 * 0x1p53;
            n += 1022 - 53;
            if (n < -1022) n = -1022;
        }
    }
    return y * from_bits((uint64_t)(0x3FF + n) << 52);
}

// The exact remainder of x / y with the sign of x (after musl's fmod).
double fmod(double x, double y) {
    uint64_t ux = bits(x), uy = bits(y);
    int ex = ux >> 52 & 0x7FF, ey = uy >> 52 & 0x7FF;
    uint64_t sx = ux >> 63, i;
    if (uy << 1 == 0 || isnan(y) || ex == 0x7FF) return (x * y) / (x * y);
    if (ux << 1 <= uy << 1) {
        if (ux << 1 == uy << 1) return 0 * x;
        return x;
    }
    // normalize x and y
    if (!ex) {
        for (i = ux << 12; i >> 63 == 0; ex--, i <<= 1) {
        }
        ux <<= -ex + 1;
    } else {
        ux &= -1ULL >> 12;
        ux |= 1ULL << 52;
    }
    if (!ey) {
        for (i = uy << 12; i >> 63 == 0; ey--, i <<= 1) {
        }
        uy <<= -ey + 1;
    } else {
        uy &= -1ULL >> 12;
        uy |= 1ULL << 52;
    }
    // x mod y
    for (; ex > ey; ex--) {
        i = ux - uy;
        if (i >> 63 == 0) {
            if (i == 0) return 0 * x;
            ux = i;
        }
        ux <<= 1;
    }
    i = ux - uy;
    if (i >> 63 == 0) {
        if (i == 0) return 0 * x;
        ux = i;
    }
    for (; ux >> 52 == 0; ux <<= 1, ex--) {
    }
    // scale the result
    if (ex > 0) {
        ux -= 1ULL << 52;
        ux |= (uint64_t)ex << 52;
    } else {
        ux >>= -ex + 1;
    }
    ux |= sx << 63;
    return from_bits(ux);
}

static const double ln2_hi = 6.93147180369123816490e-01, ln2_lo = 1.90821492927058770002e-10;

// e^x: x = k ln2 + r with |r| <= ln2/2, e^r from a polynomial, times 2^k
double exp(double x) {
    if (isnan(x)) return x;
    if (x > 709.782712893384) return INFINITY;
    if (x < -745.1332191019412) return 0;
    double kd = x * 1.44269504088896338700e+00;
    int k = (int)(kd < 0 ? kd - 0.5 : kd + 0.5);
    double hi = x - k * ln2_hi, lo = k * ln2_lo, r = hi - lo;
    // fdlibm's rational form: e^r = 1 + r + r*c/(2-c), c = r - r^2 P(r^2)
    double t = r * r;
    double c = r - t * (1.66666666666666019037e-01 +
                        t * (-2.77777777770155933842e-03 +
                             t * (6.61375632143793436117e-05 +
                                  t * (-1.65339022054652515390e-06 + t * 4.13813679705723846039e-08))));
    double y = 1 - ((lo - (r * c) / (2 - c)) - hi);
    return ldexp(y, k);
}

// log(x): x = 2^k m with m in [sqrt(1/2), sqrt(2)), log m = 2 atanh(f/(2+f))
double log(double x) {
    if (isnan(x) || x < 0) return NAN;
    if (x == 0) return -INFINITY;
    if (isinf(x)) return x;
    int k;
    double m = frexp(x, &k); // [0.5, 1)
    if (m < 0.70710678118654752440) {
        m *= 2;
        k--;
    }
    double f = m - 1, s = f / (2 + f), z = s * s, w = z * z;
    double t1 = w * (3.999999999940941908e-01 + w * (2.222219843214978396e-01 + w * 1.531383769920937332e-01));
    double t2 = z * (6.666666666666735130e-01 +
                     w * (2.857142874366239149e-01 + w * (1.818357216161805012e-01 + w * 1.479819860511658591e-01)));
    double R = t2 + t1, hfsq = 0.5 * f * f;
    return k * ln2_hi - ((hfsq - (s * (hfsq + R) + k * ln2_lo)) - f);
}

static inline double fma_(double a, double b, double c) {
    double r;
    __asm__("fmadd %d0, %d1, %d2, %d3" : "=w"(r) : "w"(a), "w"(b), "w"(c));
    return r;
}

// log x as hi + lo, for pow: x = 2^k m, log m = 2 atanh(s) = 2s + 2s^3/3 + ...
// with s = f / (2 + f) in double-double; for x > 0 and finite.
static void log_dd(double x, double *hi, double *lo) {
    int k;
    double m = frexp(x, &k);
    if (m < 0.70710678118654752440) {
        m *= 2;
        k--;
    }
    double f = m - 1;                                 // (exact: m is in [0.7, 1.4))
    double d = 2 + f, dlo = f - (d - 2);              // 2 + f = d + dlo
    double s = f / d, slo = (fma_(-s, d, f) - s * dlo) / d; // f / (2 + f) = s + slo
    double z = s * s;
    double tail = s * z *
                  (6.666666666666735130e-01 +
                   z * (3.999999999940941908e-01 +
                        z * (2.857142874366239149e-01 +
                             z * (2.222219843214978396e-01 +
                                  z * (1.818357216161805012e-01 + z * (1.531383769920937332e-01 + z * 1.479819860511658591e-01))))));
    double a = k * ln2_hi, b = 2 * s;              // k ln2_hi is exact (ln2_hi has 32 bits)
    double h = a + b, err = a - h + b;              // a and b: |a| >= |b| or a == 0
    if (fabs(b) > fabs(a)) err = b - h + a;
    double l = err + k * ln2_lo + 2 * slo + tail;
    *hi = h + l; // renormalized: lo is below an ulp of hi
    *lo = (h - *hi) + l;
}

double log2(double x) { return log(x) * 1.44269504088896340736; }
double log10(double x) { return log(x) * 0.43429448190325182765; }

double pow(double x, double y) {
    if (y == 0) return 1;
    if (x == 1) return 1;
    if (isnan(x) || isnan(y)) return NAN;
    double yi = trunc(y);
    int y_int = yi == y;
    if (y_int && fabs(y) <= 64) { // exact (or nearly) for small integer powers
        double r = 1, b = x;
        long n = (long)fabs(y);
        for (; n; n >>= 1, b *= b)
            if (n & 1) r *= b;
        return y < 0 ? 1 / r : r;
    }
    if (isinf(y)) {
        double a = fabs(x);
        if (a == 1) return 1;
        return (a > 1) == (y > 0) ? INFINITY : 0;
    }
    if (x == 0) return y < 0 ? INFINITY : 0;
    int neg = 0;
    if (x < 0) {
        if (!y_int) return NAN;
        neg = fmod(fabs(y), 2) == 1;
        x = -x;
    }
    // e^(y log x), with log x and the product in double-double (hi + lo) so
    // a large exponent does not magnify log's rounding error
    double lhi, llo;
    log_dd(x, &lhi, &llo);
    double phi = y * lhi, plo = fma_(y, lhi, -phi) + y * llo;
    if (phi > 709.8) return neg ? -INFINITY : INFINITY;
    if (phi < -745.2) return neg ? -0.0 : 0;
    double r = exp(phi);
    r += r * plo;
    return neg ? -r : r;
}

// --- trigonometry -----------------------------------------------------------------

// sin and cos on [-pi/4, pi/4] (fdlibm's __kernel_sin and __kernel_cos)
static double ksin(double x, double y) {
    double z = x * x, v = z * x;
    double r = 8.33333333332248946124e-03 +
               z * (-1.98412698298579493134e-04 +
                    z * (2.75573137070700676789e-06 + z * (-2.50507602534068634195e-08 + z * 1.58969099521155010221e-10)));
    return x - ((z * (0.5 * y - v * r) - y) - v * -1.66666666666666324348e-01);
}

static double kcos(double x, double y) {
    double z = x * x;
    double r = z * (4.16666666666666019037e-02 +
                    z * (-1.38888888888741095749e-03 +
                         z * (2.48015872894767294178e-05 +
                              z * (-2.75573143513906633035e-07 +
                                   z * (2.08757232129817482790e-09 + z * -1.13596475577881948265e-11)))));
    double hz = 0.5 * z, w = 1 - hz;
    return w + (((1 - w) - hz) + (z * r - x * y));
}

// x - n pi/2 as y0 + y1, with pi/2 in three parts (good while |x| < 2^20 pi/2;
// beyond that the result loses bits, as many simple libms do)
static int reduce(double x, double *y0, double *y1) {
    static const double invpio2 = 6.36619772367581382433e-01, pio2_1 = 1.57079632673412561417e+00,
                        pio2_1t = 6.07710050650619224932e-11, pio2_2 = 6.07710050630396597660e-11,
                        pio2_2t = 2.02226624879595063154e-21, pio2_3 = 2.02226624871116645580e-21,
                        pio2_3t = 8.47842766036889956997e-32;
    double fn = x * invpio2;
    fn = fn < 0 ? -floor(-fn + 0.5) : floor(fn + 0.5);
    int n = (int)(int64_t)fn;
    // (pio2_1t = pio2_2 + pio2_2t and pio2_2t = pio2_3 + pio2_3t: each step
    // takes the next 33 bits of pi/2, as fdlibm's __ieee754_rem_pio2 does)
    double r = x - fn * pio2_1, w = fn * pio2_1t;
    if (fabs(fn) > 0x1p16) {
        double t = r;
        w = fn * pio2_2;
        r = t - w;
        w = fn * pio2_2t - ((t - r) - w);
        t = r;
        w = fn * pio2_3;
        r = t - w;
        w = fn * pio2_3t - ((t - r) - w);
    } else if (fabs(fn) > 16) {
        double t = r;
        w = fn * pio2_2;
        r = t - w;
        w = fn * pio2_2t - ((t - r) - w);
    }
    *y0 = r - w;
    *y1 = (r - *y0) - w;
    return n;
}

double sin(double x) {
    if (isinf(x) || isnan(x)) return NAN;
    if (fabs(x) < 0.7853981633974483) return ksin(x, 0);
    double a, b;
    int n = reduce(x, &a, &b);
    switch (n & 3) {
    case 0: return ksin(a, b);
    case 1: return kcos(a, b);
    case 2: return -ksin(a, b);
    default: return -kcos(a, b);
    }
}

double cos(double x) {
    if (isinf(x) || isnan(x)) return NAN;
    if (fabs(x) < 0.7853981633974483) return kcos(x, 0);
    double a, b;
    int n = reduce(x, &a, &b);
    switch (n & 3) {
    case 0: return kcos(a, b);
    case 1: return -ksin(a, b);
    case 2: return -kcos(a, b);
    default: return ksin(a, b);
    }
}

// atan (fdlibm's s_atan.c)
static const double atanhi[] = {4.63647609000806093515e-01, 7.85398163397448278999e-01, 9.82793723247329054082e-01,
                                1.57079632679489655800e+00};
static const double atanlo[] = {2.26987774529616870924e-17, 3.06161699786838301793e-17, 1.39033110312309984516e-17,
                                6.12323399573676603587e-17};
static const double aT[] = {3.33333333333329318027e-01,  -1.99999999998764832476e-01, 1.42857142725034663711e-01,
                            -1.11111104054623557880e-01, 9.09088713343650656196e-02,  -7.69187620504482999495e-02,
                            6.66107313738753120669e-02,  -5.83357013379057348645e-02, 4.97687799461593236017e-02,
                            -3.65315727442169155270e-02, 1.62858201153657823623e-02};

double atan(double x) {
    if (isnan(x)) return x;
    double a = fabs(x);
    if (a > 0x1p66) return x < 0 ? -atanhi[3] - atanlo[3] : atanhi[3] + atanlo[3];
    int id;
    if (a < 0.4375) {
        if (a < 0x1p-27) return x;
        id = -1;
    } else if (a < 1.1875) {
        if (a < 0.6875) id = 0, a = (2 * a - 1) / (2 + a);
        else id = 1, a = (a - 1) / (a + 1);
    } else if (a < 2.4375) {
        id = 2, a = (a - 1.5) / (1 + 1.5 * a);
    } else {
        id = 3, a = -1 / a;
    }
    double z = a * a, w = z * z;
    double s1 = z * (aT[0] + w * (aT[2] + w * (aT[4] + w * (aT[6] + w * (aT[8] + w * aT[10])))));
    double s2 = w * (aT[1] + w * (aT[3] + w * (aT[5] + w * (aT[7] + w * aT[9]))));
    if (id < 0) return x - x * (s1 + s2);
    double r = atanhi[id] - ((a * (s1 + s2) - atanlo[id]) - a);
    return x < 0 ? -r : r;
}

double atan2(double y, double x) {
    if (isnan(x) || isnan(y)) return x + y;
    static const double pi = 3.1415926535897931160e+00, pi_lo = 1.2246467991473531772e-16;
    if (x == 1) return atan(y);
    int sy = signbit(y), sx = signbit(x);
    if (y == 0) return sx ? (sy ? -pi : pi) : y; // atan2(+-0, -x) = +-pi, atan2(+-0, +x) = +-0
    if (x == 0) return sy ? -pi / 2 : pi / 2;
    if (isinf(x)) {
        if (isinf(y)) return sx ? (sy ? -3 * pi / 4 : 3 * pi / 4) : (sy ? -pi / 4 : pi / 4);
        return sx ? (sy ? -pi : pi) : (sy ? -0.0 : 0.0);
    }
    if (isinf(y)) return sy ? -pi / 2 : pi / 2;
    double z = atan(fabs(y / x));
    if (sx) z = pi - (z - pi_lo);
    return sy ? -z : z;
}

double hypot(double x, double y) {
    x = fabs(x), y = fabs(y);
    if (isinf(x) || isinf(y)) return INFINITY;
    if (isnan(x) || isnan(y)) return NAN;
    if (x < y) {
        double t = x;
        x = y, y = t;
    }
    if (x == 0) return 0;
    double r = y / x;
    return x * sqrt(1 + r * r);
}
