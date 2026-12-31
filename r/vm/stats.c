// Random numbers (R's Mersenne Twister, Inversion normals, Rejection
// sampling), distributions, sorting and summary statistics.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include "r.h"

#ifndef M_PI
#define M_PI 3.141592653589793238462643383280
#endif

// --- gamma ---
static const double lanczos_g = 7;
static const double lanczos_c[9] = {
    0.99999999999980993, 676.5203681218851, -1259.1392167224028,
    771.32342877765313, -176.61502916214059, 12.507343278686905,
    -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7};

static double lanczos_sum(double x) { // x > 0, returns A(x) for Gamma(x+1)
    double a = lanczos_c[0];
    for (int i = 1; i < 9; i++) a += lanczos_c[i] / (x + i);
    return a;
}

double r_gammafn(double x) {
    if (isnan(x)) return x;
    if (x == floor(x)) {
        if (x <= 0) return NAN;
        if (x <= 171) {
            double r = 1;
            for (int i = 2; i < (int)x; i++) r *= i;
            return r;
        }
        return INFINITY;
    }
    if (x < 0.5) return M_PI / (sin(M_PI * x) * r_gammafn(1 - x));
    if (x > 171.7) return INFINITY;
    x -= 1;
    double t = x + lanczos_g + 0.5;
    return sqrt(2 * M_PI) * pow(t, (x + 0.5) / 2) * exp(-t) * pow(t, (x + 0.5) / 2) * lanczos_sum(x);
}

double r_lgammafn(double x) {
    if (isnan(x)) return x;
    if (x <= 0 && x == floor(x)) return INFINITY;
    if (x == 1 || x == 2) return 0;
    if (x < 0.5) return log(M_PI / fabs(sin(M_PI * x))) - r_lgammafn(1 - x);
    if (x < 15 && x == floor(x)) return log(r_gammafn(x));
    x -= 1;
    double t = x + lanczos_g + 0.5;
    return 0.5 * log(2 * M_PI) + (x + 0.5) * log(t) - t + log(lanczos_sum(x));
}

// --- Mersenne Twister, seeded the way R seeds it ---
#define MT_N 624
#define MT_M 397
static uint32_t dummy[MT_N + 1];
static uint32_t *mt = dummy + 1;
static int mti = MT_N + 1;
static int seeded;

static void mt_sgenrand(uint32_t seed) {
    for (int i = 0; i < MT_N; i++) {
        mt[i] = seed & 0xffff0000u;
        seed = 69069 * seed + 1;
        mt[i] |= (seed & 0xffff0000u) >> 16;
        seed = 69069 * seed + 1;
    }
    mti = MT_N;
}

static double mt_genrand(void) {
    static const uint32_t mag01[2] = {0x0, 0x9908b0dfu};
    uint32_t y;
    mti = (int)dummy[0];
    if (mti >= MT_N) {
        int kk;
        if (mti == MT_N + 1) mt_sgenrand(4357);
        for (kk = 0; kk < MT_N - MT_M; kk++) {
            y = (mt[kk] & 0x80000000u) | (mt[kk + 1] & 0x7fffffffu);
            mt[kk] = mt[kk + MT_M] ^ (y >> 1) ^ mag01[y & 0x1];
        }
        for (; kk < MT_N - 1; kk++) {
            y = (mt[kk] & 0x80000000u) | (mt[kk + 1] & 0x7fffffffu);
            mt[kk] = mt[kk + (MT_M - MT_N)] ^ (y >> 1) ^ mag01[y & 0x1];
        }
        y = (mt[MT_N - 1] & 0x80000000u) | (mt[0] & 0x7fffffffu);
        mt[MT_N - 1] = mt[MT_M - 1] ^ (y >> 1) ^ mag01[y & 0x1];
        mti = 0;
    }
    y = mt[mti++];
    y ^= (y >> 11);
    y ^= (y << 7) & 0x9d2c5680u;
    y ^= (y << 15) & 0xefc60000u;
    y ^= (y >> 18);
    dummy[0] = (uint32_t)mti;
    return (double)y * 2.3283064365386963e-10;
}

static void rng_seed(uint32_t seed) {
    for (int j = 0; j < 50; j++) seed = 69069 * seed + 1;
    for (int j = 0; j < MT_N + 1; j++) {
        seed = 69069 * seed + 1;
        dummy[j] = seed;
    }
    dummy[0] = MT_N;
    mti = MT_N;
    seeded = 1;
}

static void ensure_seeded(void) {
    if (seeded) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    rng_seed((uint32_t)(ts.tv_sec ^ (ts.tv_nsec << 16) ^ ((uint32_t)getpid() << 16)));
}

double unif_rand(void) {
    ensure_seeded();
    const double i2_32m1 = 2.328306437080797e-10;
    double x = mt_genrand();
    if (x <= 0.0) return 0.5 * i2_32m1;
    if (1.0 - x <= 0.0) return 1.0 - 0.5 * i2_32m1;
    return x;
}

static double qnorm_std(double p) {
    if (isnan(p)) return p;
    if (p <= 0) return p == 0 ? -INFINITY : NAN;
    if (p >= 1) return p == 1 ? INFINITY : NAN;
    double q = p - 0.5, r, val;
    if (fabs(q) <= .425) {
        r = .180625 - q * q;
        val = q * (((((((r * 2509.0809287301226727 + 33430.575583588128105) * r + 67265.770927008700853) * r +
                       45921.953931549871457) * r + 13731.693765509461125) * r + 1971.5909503065514427) * r +
                     133.14166789178437745) * r + 3.387132872796366608) /
              (((((((r * 5226.495278852545925 + 28729.085735721942674) * r + 39307.89580009271061) * r +
                   21213.794301586595867) * r + 5394.1960214247511077) * r + 687.1870074920579083) * r +
                42.313330701600911252) * r + 1.);
        return val;
    }
    r = q < 0 ? p : 1 - p;
    r = sqrt(-log(r));
    if (r <= 5.) {
        r += -1.6;
        val = (((((((r * 7.7454501427834140764e-4 + .0227238449892691845833) * r + .24178072517745061177) * r +
                   1.27045825245236838258) * r + 3.64784832476320460504) * r + 5.7694972214606914055) * r +
                4.6303378461565452959) * r + 1.42343711074968357734) /
              (((((((r * 1.05075007164441684324e-9 + 5.475938084995344946e-4) * r + .0151986665636164571966) * r +
                   .14810397642748007459) * r + .68976733498510000455) * r + 1.6763848301838038494) * r +
                2.05319162663775882187) * r + 1.);
    } else {
        r += -5.;
        val = (((((((r * 2.01033439929228813265e-7 + 2.71155556874348757815e-5) * r + .0012426609473880784386) * r +
                   .026532189526576123093) * r + .29656057182850489123) * r + 1.7848265399172913358) * r +
                5.4637849111641143699) * r + 6.6579046435011037772) /
              (((((((r * 2.04426310338993978564e-15 + 1.4215117583164458887e-7) * r + 1.8463183175100546818e-5) * r +
                   7.868691311456132591e-4) * r + .0148753612908506148525) * r + .13692988092273580531) * r +
                .59983220655588793769) * r + 1.);
    }
    return q < 0 ? -val : val;
}

double norm_rand(void) {
    const double BIG = 134217728;
    double u = unif_rand();
    u = (int)(BIG * u) + unif_rand();
    return qnorm_std(u / BIG);
}

static double exp_rand(void) {
    static const double q[] = {
        0.6931471805599453, 0.9333736875190459, 0.9888777961838675, 0.9984959252914960040,
        0.9998292811061389, 0.9999833164100727, 0.9999985508193743, 0.9999998906925558,
        0.9999999924734159, 0.9999999995283275, 0.9999999999728814, 0.9999999999985598,
        0.9999999999999289, 0.9999999999999968, 0.9999999999999999, 1.0000000000000000};
    double a = 0.;
    double u = unif_rand();
    while (u <= 0. || u >= 1.) u = unif_rand();
    for (;;) {
        u += u;
        if (u > 1.) break;
        a += q[0];
    }
    u -= 1.;
    if (u <= q[0]) return a + u;
    int i = 0;
    double ustar = unif_rand(), umin = ustar;
    do {
        ustar = unif_rand();
        if (umin > ustar) umin = ustar;
        i++;
    } while (u > q[i]);
    return a + umin * q[0];
}

static double rbits(int bits) {
    int64_t v = 0;
    for (int n = 0; n <= bits; n += 16) {
        int v1 = (int)floor(unif_rand() * 65536);
        v = 65536 * v + v1;
    }
    return (double)(v & ((((int64_t)1) << bits) - 1));
}

static double unif_index(double dn) {
    if (dn <= 0) return 0.0;
    int bits = (int)ceil(log2(dn));
    double dv;
    do { dv = rbits(bits); } while (dn <= dv);
    return dv;
}

BI(bi_set_seed) {
    if (argv[0] == R_Nil) { seeded = 0; ensure_seeded(); }
    else {
        int s = as_int1(argv[0]);
        if (s == NA_INT) rerror(call, "supplied seed is not a valid integer");
        rng_seed((uint32_t)s);
    }
    R_Visible = 0;
    return R_Nil;
}

static int64_t n_arg(Obj *call, Obj *n) {
    if (LEN(n) > 1) return LEN(n);
    double d = as_dbl1(n);
    if (isnan(d) || d < 0) rerror(call, "invalid arguments");
    return (int64_t)d;
}

static double par(Obj *p, int64_t i, double def) {
    if (!p) return def;
    if (LEN(p) == 0) return NAN;
    return as_dbl1(vec_elt(p, i % LEN(p)));
}

BI(bi_runif) {
    const char *f[] = {"n", "min", "max"};
    Obj *a[3];
    MATCH(f, a);
    int64_t n = n_arg(call, a[0]);
    Obj *r = alloc_vec(T_DBL, n);
    for (int64_t i = 0; i < n; i++) {
        double lo = par(a[1], i, 0), hi = par(a[2], i, 1);
        if (lo == hi) { DBLS(r)[i] = lo; continue; }
        double u;
        do { u = unif_rand(); } while (u <= 0 || u >= 1);
        DBLS(r)[i] = lo + (hi - lo) * u;
    }
    return r;
}

BI(bi_rnorm) {
    const char *f[] = {"n", "mean", "sd"};
    Obj *a[3];
    MATCH(f, a);
    int64_t n = n_arg(call, a[0]);
    Obj *r = alloc_vec(T_DBL, n);
    for (int64_t i = 0; i < n; i++) {
        double mu = par(a[1], i, 0), sd = par(a[2], i, 1);
        DBLS(r)[i] = sd == 0 || !isfinite(mu) ? mu : mu + sd * norm_rand();
    }
    return r;
}

BI(bi_rexp) {
    const char *f[] = {"n", "rate"};
    Obj *a[2];
    MATCH(f, a);
    int64_t n = n_arg(call, a[0]);
    Obj *r = alloc_vec(T_DBL, n);
    for (int64_t i = 0; i < n; i++) DBLS(r)[i] = exp_rand() / par(a[1], i, 1);
    return r;
}

static void revsort(double *a, int *ib, int n) {
    int l, j, ir, i;
    double ra;
    int ii;
    if (n <= 1) return;
    a--;
    ib--;
    l = (n >> 1) + 1;
    ir = n;
    for (;;) {
        if (l > 1) {
            l = l - 1;
            ra = a[l];
            ii = ib[l];
        } else {
            ra = a[ir];
            ii = ib[ir];
            a[ir] = a[1];
            ib[ir] = ib[1];
            if (--ir == 1) {
                a[1] = ra;
                ib[1] = ii;
                return;
            }
        }
        i = l;
        j = l << 1;
        while (j <= ir) {
            if (j < ir && a[j] > a[j + 1]) ++j;
            if (ra > a[j]) {
                a[i] = a[j];
                ib[i] = ib[j];
                j += (i = j);
            } else j = ir + 1;
        }
        a[i] = ra;
        ib[i] = ii;
    }
}

BI(bi_sample_int) {
    const char *f[] = {"n", "size", "replace", "prob", "useHash"};
    Obj *a[5];
    MATCH(f, a);
    double dn = as_dbl1(a[0]);
    if (isnan(dn) || dn < 0) rerror(call, "invalid first argument");
    int n = (int)dn;
    int k = a[1] && a[1] != R_Nil ? as_int1(a[1]) : n;
    int replace = a[2] && as_lgl1(a[2]) == 1;
    Obj *prob = a[3] && a[3] != R_Nil ? coerce_vec(a[3], T_DBL) : NULL;
    if (k == NA_INT || k < 0) rerror(call, "invalid '%s' argument", "size");
    if (!replace && k > n) rerror(call, "cannot take a sample larger than the population when 'replace = FALSE'");
    Obj *r = alloc_vec(T_INT, k);
    protect(r);
    if (prob) {
        protect(prob);
        if (LEN(prob) != n) rerror(call, "incorrect number of probabilities");
        double *p = xmalloc(sizeof(double) * (size_t)(n ? n : 1));
        int *perm = xmalloc(sizeof(int) * (size_t)(n ? n : 1));
        double sum = 0;
        int npos = 0;
        for (int i = 0; i < n; i++) {
            double v = DBLS(prob)[i];
            if (!isfinite(v) || v < 0) rerror(call, "NA in probability vector");
            sum += v;
            if (v > 0) npos++;
        }
        if (npos == 0 || (!replace && k > npos)) rerror(call, "too few positive probabilities");
        for (int i = 0; i < n; i++) { p[i] = DBLS(prob)[i] / sum; perm[i] = i + 1; }
        revsort(p, perm, n);
        if (replace) {
            for (int i = 1; i < n; i++) p[i] += p[i - 1];
            for (int i = 0; i < k; i++) {
                double rU = unif_rand();
                int j;
                for (j = 0; j < n - 1; j++) if (rU <= p[j]) break;
                INTS(r)[i] = perm[j];
            }
        } else {
            double total = 1;
            int n1 = n - 1;
            for (int i = 0; i < k; i++, n1--) {
                double rT = total * unif_rand(), mass = 0;
                int j;
                for (j = 0; j < n1; j++) {
                    mass += p[j];
                    if (rT <= mass) break;
                }
                INTS(r)[i] = perm[j];
                total -= p[j];
                for (int m = j; m < n1; m++) { p[m] = p[m + 1]; perm[m] = perm[m + 1]; }
            }
        }
        free(p);
        free(perm);
        unprotect(1);
    } else if (replace || k < 2) {
        for (int i = 0; i < k; i++) INTS(r)[i] = (int)(unif_index(dn) + 1);
    } else {
        int *x = xmalloc(sizeof(int) * (size_t)n);
        for (int i = 0; i < n; i++) x[i] = i;
        int m = n;
        for (int i = 0; i < k; i++) {
            int j = (int)unif_index(m);
            INTS(r)[i] = x[j] + 1;
            x[j] = x[--m];
        }
        free(x);
    }
    unprotect(1);
    return r;
}

// --- distributions ---
static double erfc_pos(double x) { // x >= 0
    if (x < 3) {
        // erf by its Taylor series
        double sum = 0, term = x, x2 = x * x;
        for (int n = 0; n < 200; n++) {
            double t = term / (2 * n + 1);
            sum += t;
            if (fabs(t) < 1e-17 * fabs(sum)) break;
            term *= -x2 / (n + 1);
        }
        return 1 - 2 / sqrt(M_PI) * sum;
    }
    // continued fraction x + (1/2)/(x + (2/2)/(x + (3/2)/(x + ...))) by Lentz
    double tiny = 1e-300, f = x, C = f, D = 0;
    for (int i = 1; i < 500; i++) {
        double an = i * 0.5;
        D = x + an * D;
        if (fabs(D) < tiny) D = tiny;
        C = x + an / C;
        if (fabs(C) < tiny) C = tiny;
        D = 1 / D;
        double delta = C * D;
        f *= delta;
        if (fabs(delta - 1) < 1e-16) break;
    }
    return exp(-x * x) / sqrt(M_PI) / f;
}

static double pnorm_std(double x) {
    if (isnan(x)) return x;
    double z = x / sqrt(2.0);
    if (z >= 0) return 1 - 0.5 * erfc_pos(z);
    return 0.5 * erfc_pos(-z);
}

typedef double (*Dist3)(double x, double a, double b, int flag1, int flag2);

static double d_norm(double x, double mu, double sd, int lg, int unused) {
    double z = (x - mu) / sd;
    double v = -0.5 * z * z - log(sd) - 0.5 * log(2 * M_PI);
    return lg ? v : exp(v);
}
static double p_norm(double x, double mu, double sd, int lower, int lg) {
    double p = pnorm_std((x - mu) / sd);
    if (!lower) p = pnorm_std(-(x - mu) / sd);
    return lg ? log(p) : p;
}
static double q_norm(double p, double mu, double sd, int lower, int lg) {
    if (lg) p = exp(p);
    if (!lower) p = 1 - p;
    return mu + sd * qnorm_std(p);
}
static double d_unif(double x, double a, double b, int lg, int unused) {
    double v = x >= a && x <= b ? 1 / (b - a) : 0;
    return lg ? log(v) : v;
}
static double p_unif(double x, double a, double b, int lower, int lg) {
    double v = x <= a ? 0 : x >= b ? 1 : (x - a) / (b - a);
    if (!lower) v = 1 - v;
    return lg ? log(v) : v;
}
static double q_unif(double p, double a, double b, int lower, int lg) {
    if (lg) p = exp(p);
    if (!lower) p = 1 - p;
    return a + p * (b - a);
}
static double d_binom(double x, double n, double p, int lg, int unused) {
    if (x < 0 || x > n || x != floor(x)) return lg ? -INFINITY : 0;
    double v = r_lgammafn(n + 1) - r_lgammafn(x + 1) - r_lgammafn(n - x + 1);
    v += (x > 0 ? x * log(p) : 0) + (n - x > 0 ? (n - x) * log1p(-p) : 0);
    if (!lg) {
        double e = exp(v);
        // exact for small cases
        return e;
    }
    return v;
}
static double p_binom(double x, double n, double p, int lower, int lg) {
    double s = 0;
    x = floor(x + 1e-7);
    for (double k = 0; k <= x && k <= n; k++) s += d_binom(k, n, p, 0, 0);
    if (s > 1) s = 1;
    if (!lower) s = 1 - s;
    return lg ? log(s) : s;
}
static double d_pois(double x, double lambda, double unused, int lg, int unused2) {
    if (x < 0 || x != floor(x)) return lg ? -INFINITY : 0;
    double v = x * log(lambda) - lambda - r_lgammafn(x + 1);
    if (lambda == 0) v = x == 0 ? 0 : -INFINITY;
    return lg ? v : exp(v);
}
static double p_pois(double x, double lambda, double unused, int lower, int lg) {
    double s = 0;
    x = floor(x + 1e-7);
    for (double k = 0; k <= x; k++) s += d_pois(k, lambda, 0, 0, 0);
    if (s > 1) s = 1;
    if (!lower) s = 1 - s;
    return lg ? log(s) : s;
}
static double d_exp(double x, double rate, double unused, int lg, int unused2) {
    double v = x < 0 ? 0 : rate * exp(-rate * x);
    return lg ? log(v) : v;
}
static double p_exp(double x, double rate, double unused, int lower, int lg) {
    double v = x <= 0 ? 0 : -expm1(-rate * x);
    if (!lower) v = 1 - v;
    return lg ? log(v) : v;
}
static double q_exp(double p, double rate, double unused, int lower, int lg) {
    if (lg) p = exp(p);
    if (!lower) p = 1 - p;
    return -log1p(-p) / rate;
}

static Obj *dist_call(Obj *call, int argc, Obj **argv, Obj **names, const char *xname, const char *p1, double d1,
                      const char *p2, double d2, int is_density, Dist3 fn) {
    const char *f[] = {xname, p1, p2 ? p2 : "..unused", is_density ? "log" : "lower.tail", is_density ? "..unused2" : "log.p"};
    Obj *a[5];
    MATCH(f, a);
    if (!a[0]) rerror(call, "argument \"%s\" is missing, with no default", xname);
    Obj *x = coerce_vec(a[0], T_DBL);
    protect(x);
    int64_t n = LEN(x);
    if (a[1] && LEN(a[1]) > n) n = LEN(a[1]);
    if (a[2] && LEN(a[2]) > n) n = LEN(a[2]);
    if (LEN(x) == 0) n = 0;
    int flag1 = is_density ? (a[3] ? as_lgl1(a[3]) == 1 : 0) : (a[3] ? as_lgl1(a[3]) == 1 : 1);
    int flag2 = a[4] ? as_lgl1(a[4]) == 1 : 0;
    Obj *r = alloc_vec(T_DBL, n);
    int nan = 0;
    for (int64_t i = 0; i < n; i++) {
        double xi = DBLS(x)[i % LEN(x)];
        double pa = par(a[1], i, d1), pb = par(a[2], i, d2);
        if (isnan(xi) || isnan(pa) || isnan(pb)) { DBLS(r)[i] = xi + pa + pb; continue; }
        double v = fn(xi, pa, pb, flag1, flag2);
        if (isnan(v)) nan = 1;
        DBLS(r)[i] = v;
    }
    if (nan) rwarning(call, "NaNs produced");
    if (LEN(x) == n) {
        Obj *nm = getattr(a[0], S_names);
        if (nm != R_Nil) setattr(r, S_names, nm);
    }
    unprotect(1);
    return r;
}

BI(bi_dnorm) { return dist_call(call, argc, argv, names, "x", "mean", 0, "sd", 1, 1, d_norm); }
BI(bi_pnorm) { return dist_call(call, argc, argv, names, "q", "mean", 0, "sd", 1, 0, p_norm); }
BI(bi_qnorm) { return dist_call(call, argc, argv, names, "p", "mean", 0, "sd", 1, 0, q_norm); }
BI(bi_dunif) { return dist_call(call, argc, argv, names, "x", "min", 0, "max", 1, 1, d_unif); }
BI(bi_punif) { return dist_call(call, argc, argv, names, "q", "min", 0, "max", 1, 0, p_unif); }
BI(bi_qunif) { return dist_call(call, argc, argv, names, "p", "min", 0, "max", 1, 0, q_unif); }
BI(bi_dbinom) { return dist_call(call, argc, argv, names, "x", "size", NAN, "prob", NAN, 1, d_binom); }
BI(bi_pbinom) { return dist_call(call, argc, argv, names, "q", "size", NAN, "prob", NAN, 0, p_binom); }
BI(bi_dpois) { return dist_call(call, argc, argv, names, "x", "lambda", NAN, NULL, 0, 1, d_pois); }
BI(bi_ppois) { return dist_call(call, argc, argv, names, "q", "lambda", NAN, NULL, 0, 0, p_pois); }
BI(bi_dexp) { return dist_call(call, argc, argv, names, "x", "rate", 1, NULL, 0, 1, d_exp); }
BI(bi_pexp) { return dist_call(call, argc, argv, names, "q", "rate", 1, NULL, 0, 0, p_exp); }
BI(bi_qexp) { return dist_call(call, argc, argv, names, "p", "rate", 1, NULL, 0, 0, q_exp); }

// --- sorting ---
typedef struct {
    int nkeys;
    Obj **keys;
    int *decr;
    int nalast;
} OrdCtx;

static int key_isna(Obj *k, int64_t i) {
    switch (k->type) {
    case T_LGL: case T_INT: return INTS(k)[i] == NA_INT;
    case T_DBL: return isnan(DBLS(k)[i]);
    case T_STR: return OBJS(k)[i] == R_NaString;
    default: return 0;
    }
}

static int key_cmp(Obj *k, int64_t a, int64_t b) {
    switch (k->type) {
    case T_LGL: case T_INT: { int x = INTS(k)[a], y = INTS(k)[b]; return x < y ? -1 : x > y; }
    case T_DBL: { double x = DBLS(k)[a], y = DBLS(k)[b]; return x < y ? -1 : x > y; }
    case T_STR: return strcmp(CS(OBJS(k)[a]), CS(OBJS(k)[b]));
    default: return 0;
    }
}

static int ord_cmp(OrdCtx *c, int64_t a, int64_t b) {
    for (int k = 0; k < c->nkeys; k++) {
        Obj *key = c->keys[k];
        int na = key_isna(key, a), nb = key_isna(key, b);
        if (na || nb) {
            if (na && nb) continue;
            // NAs go last (or first)
            int r = na ? 1 : -1;
            return c->nalast ? r : -r;
        }
        int r = key_cmp(key, a, b);
        if (r) return c->decr[k] ? -r : r;
    }
    return 0;
}

static void merge_sort(OrdCtx *c, int64_t *idx, int64_t *tmp, int64_t n) {
    if (n < 2) return;
    if (n < 12) {
        for (int64_t i = 1; i < n; i++) {
            int64_t v = idx[i], j = i;
            while (j > 0 && ord_cmp(c, idx[j - 1], v) > 0) { idx[j] = idx[j - 1]; j--; }
            idx[j] = v;
        }
        return;
    }
    int64_t h = n / 2;
    merge_sort(c, idx, tmp, h);
    merge_sort(c, idx + h, tmp, n - h);
    int64_t i = 0, j = h, k = 0;
    while (i < h && j < n) tmp[k++] = ord_cmp(c, idx[j], idx[i]) < 0 ? idx[j++] : idx[i++];
    while (i < h) tmp[k++] = idx[i++];
    while (j < n) tmp[k++] = idx[j++];
    memcpy(idx, tmp, sizeof(int64_t) * (size_t)n);
}

static Obj *sort_key(Obj *x) {
    if (inherits(x, "factor")) { Obj *r = shallow_dup(x); r->attr = R_Nil; return r; }
    if (x->type == T_LIST) rerror(R_Nil, "unimplemented type 'list' in 'orderVector1'\n");
    if (!is_atomic(x)) rerror(R_Nil, "argument is not a vector");
    return x;
}

// 0-based permutation, NA handled by nalast (1 last, 0 first, -1 drop)
static int64_t *order_idx(int nkeys, Obj **keys, int *decr, int nalast, int64_t *nout) {
    int64_t n = nkeys ? LEN(keys[0]) : 0;
    int64_t *idx = xmalloc(sizeof(int64_t) * (size_t)(n ? n : 1));
    int64_t *tmp = xmalloc(sizeof(int64_t) * (size_t)(n ? n : 1));
    int64_t m = 0;
    for (int64_t i = 0; i < n; i++) {
        if (nalast < 0) {
            int na = 0;
            for (int k = 0; k < nkeys; k++) na |= key_isna(keys[k], i);
            if (na) continue;
        }
        idx[m++] = i;
    }
    OrdCtx c = {nkeys, keys, decr, nalast != 0};
    merge_sort(&c, idx, tmp, m);
    free(tmp);
    *nout = m;
    return idx;
}

Obj *do_order(int nkeys, Obj **keys, int decreasing, Obj *call) {
    int decr[nkeys ? nkeys : 1];
    for (int k = 0; k < nkeys; k++) {
        decr[k] = decreasing;
        if (LEN(keys[k]) != LEN(keys[0])) rerror(call, "argument lengths differ");
    }
    int64_t m;
    int64_t *idx = order_idx(nkeys, keys, decr, 1, &m);
    Obj *r = alloc_vec(T_INT, m);
    for (int64_t i = 0; i < m; i++) INTS(r)[i] = (int)idx[i] + 1;
    free(idx);
    return r;
}

Obj *r_sort(Obj *x, int decreasing) {
    Obj *k = sort_key(x);
    protect(k);
    int64_t m;
    int decr = decreasing;
    int64_t *idx = order_idx(1, &k, &decr, -1, &m);
    Obj *ix = alloc_vec(T_INT, m);
    for (int64_t i = 0; i < m; i++) INTS(ix)[i] = (int)idx[i] + 1;
    free(idx);
    protect(ix);
    Obj *r = subset(x, 1, &ix, 1, R_Nil);
    unprotect(2);
    return r;
}

BI(bi_sort) {
    const char *f[] = {"x", "decreasing", "na.last", "..."};
    Obj *a[4];
    MATCH(f, a);
    Obj *x = a[0];
    if (x == R_Nil) return R_Nil;
    int decr = a[1] && as_lgl1(a[1]) == 1;
    int nalast = -1;
    if (a[2] && a[2]->type == T_LGL && LGLS(a[2])[0] != NA_LGL) nalast = LGLS(a[2])[0];
    Obj *k = sort_key(x);
    protect(k);
    int64_t m;
    int64_t *idx = order_idx(1, &k, &decr, nalast, &m);
    Obj *ix = alloc_vec(T_INT, m);
    for (int64_t i = 0; i < m; i++) INTS(ix)[i] = (int)idx[i] + 1;
    free(idx);
    protect(ix);
    Obj *r = subset(x, 1, &ix, 1, call);
    unprotect(2);
    return r;
}

BI(bi_order) {
    int decr_all = 0, nalast = 1;
    Obj *decrv = NULL;
    Obj *keys[argc ? argc : 1];
    int nk = 0;
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "decreasing")) { decrv = argv[i]; decr_all = as_lgl1(argv[i]) == 1; continue; }
        if (nm && !strcmp(nm, "na.last")) {
            int v = as_lgl1(argv[i]);
            nalast = v == NA_LGL ? -1 : v;
            continue;
        }
        if (nm && !strcmp(nm, "method")) continue;
        keys[nk++] = sort_key(argv[i]);
    }
    if (nk == 0) return alloc_vec(T_INT, 0);
    int decr[nk];
    for (int k = 0; k < nk; k++) {
        decr[k] = decrv && LEN(decrv) == nk ? LGLS(decrv)[k] == 1 : decr_all;
        if (LEN(keys[k]) != LEN(keys[0])) rerror(call, "argument lengths differ");
    }
    int64_t m;
    int64_t *idx = order_idx(nk, keys, decr, nalast, &m);
    Obj *r = alloc_vec(T_INT, m);
    for (int64_t i = 0; i < m; i++) INTS(r)[i] = (int)idx[i] + 1;
    free(idx);
    return r;
}

BI(bi_rank) {
    const char *f[] = {"x", "na.last", "ties.method"};
    Obj *a[3];
    MATCH(f, a);
    Obj *x = sort_key(a[0]);
    protect(x);
    const char *ties = a[2] ? as_cstr1(a[2]) : "average";
    int64_t n = LEN(x), m;
    int decr = 0;
    int64_t *idx = order_idx(1, &x, &decr, 1, &m);
    int is_avg = !strcmp(ties, "average");
    Obj *r = alloc_vec(is_avg ? T_DBL : T_INT, n);
    OrdCtx c = {1, &x, &decr, 1};
    for (int64_t i = 0; i < m;) {
        int64_t j = i;
        while (j + 1 < m && ord_cmp(&c, idx[i], idx[j + 1]) == 0) j++;
        for (int64_t k = i; k <= j; k++) {
            int64_t p = idx[k];
            if (key_isna(x, p)) { if (is_avg) DBLS(r)[p] = R_NaReal; else INTS(r)[p] = NA_INT; continue; }
            if (is_avg) DBLS(r)[p] = (i + j + 2) / 2.0;
            else if (!strcmp(ties, "min")) INTS(r)[p] = (int)i + 1;
            else if (!strcmp(ties, "max")) INTS(r)[p] = (int)j + 1;
            else INTS(r)[p] = (int)k + 1; // first
        }
        i = j + 1;
    }
    free(idx);
    Obj *nm = getattr(a[0], S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    unprotect(1);
    return r;
}


// --- statistics ---
static Obj *num_vec(Obj *call, Obj *x) {
    if (x->type == T_STR || x->type == T_LIST) rerror(call, "need numeric data");
    return coerce_vec(x, T_DBL);
}

static int narm_arg(int argc, Obj **argv, Obj **names) {
    for (int i = 0; i < argc; i++)
        if (names && names[i] && !strcmp(names[i]->sym.name, "na.rm")) return as_lgl1(argv[i]) == 1;
    return 0;
}

static int cmp_dbl(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

// values without NA (or NULL if NA present and !narm)
static double *clean_values(Obj *x, int narm, int64_t *n, int *hasna) {
    double *v = xmalloc(sizeof(double) * (size_t)(LEN(x) ? LEN(x) : 1));
    int64_t m = 0;
    *hasna = 0;
    for (int64_t i = 0; i < LEN(x); i++) {
        double d = DBLS(x)[i];
        if (isnan(d)) { *hasna = 1; if (narm) continue; }
        v[m++] = d;
    }
    *n = m;
    return v;
}

BI(bi_median) {
    Obj *x0 = argv[0];
    int narm = narm_arg(argc, argv, names) || (argc > 1 && (!names || !names[1]) && as_lgl1(argv[1]) == 1);
    if (x0->type == T_STR) rerror(call, "need numeric data");
    int isint = x0->type == T_INT || x0->type == T_LGL;
    Obj *x = num_vec(call, x0);
    protect(x);
    int64_t n;
    int hasna;
    double *v = clean_values(x, narm, &n, &hasna);
    unprotect(1);
    if (hasna && !narm) { free(v); return isint ? mk_int(NA_INT) : mk_dbl(R_NaReal); }
    if (n == 0) { free(v); return isint ? mk_int(NA_INT) : mk_dbl(R_NaReal); }
    qsort(v, (size_t)n, sizeof(double), cmp_dbl);
    double m = n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
    free(v);
    if (isint && n % 2) return mk_int((int)m);
    return mk_dbl(m);
}

BI(bi_quantile) {
    const char *f[] = {"x", "probs", "na.rm", "names", "type"};
    Obj *a[5];
    MATCH(f, a);
    Obj *x = num_vec(call, a[0]);
    protect(x);
    Obj *probs;
    if (a[1]) probs = coerce_vec(a[1], T_DBL);
    else {
        probs = alloc_vec(T_DBL, 5);
        for (int i = 0; i < 5; i++) DBLS(probs)[i] = i * 0.25;
    }
    protect(probs);
    int narm = a[2] && as_lgl1(a[2]) == 1;
    int want_names = !a[3] || as_lgl1(a[3]) == 1;
    int type = a[4] ? as_int1(a[4]) : 7;
    int64_t n;
    int hasna;
    double *v = clean_values(x, narm, &n, &hasna);
    if (hasna && !narm) rerror(call, "missing values and NaN's not allowed if 'na.rm' is FALSE");
    qsort(v, (size_t)n, sizeof(double), cmp_dbl);
    Obj *r = alloc_vec(T_DBL, LEN(probs));
    protect(r);
    for (int64_t i = 0; i < LEN(probs); i++) {
        double p = DBLS(probs)[i];
        if (p < -1e-12 || p > 1 + 1e-12) rerror(call, "'probs' outside [0,1]");
        if (n == 0) { DBLS(r)[i] = R_NaReal; continue; }
        if (type == 7) {
            double h = (n - 1) * p;
            int64_t lo = (int64_t)floor(h + 4 * 2.220446e-16);
            int64_t hi = (int64_t)ceil(h);
            if (hi >= n) hi = n - 1;
            if (lo >= n) lo = n - 1;
            double frac = h - lo;
            DBLS(r)[i] = v[lo] + (frac > 0 ? frac * (v[hi] - v[lo]) : 0);
        } else {
            // type 1..6 approximated by type 7; 1 and 2 handled
            double np = n * p;
            int64_t j = (int64_t)floor(np);
            double g = np - j;
            if (type == 1) DBLS(r)[i] = v[g > 0 ? (j < n ? j : n - 1) : (j > 0 ? j - 1 : 0)];
            else if (type == 2) DBLS(r)[i] = g > 0 ? v[j < n ? j : n - 1] : (v[j > 0 ? j - 1 : 0] + v[j < n ? j : n - 1]) / 2;
            else {
                double h = (n - 1) * p;
                int64_t lo = (int64_t)floor(h), hi = (int64_t)ceil(h);
                DBLS(r)[i] = v[lo] + (h - lo) * (v[hi] - v[lo]);
            }
        }
    }
    free(v);
    if (want_names) {
        Obj *nm = alloc_vec(T_STR, LEN(probs));
        protect(nm);
        for (int64_t i = 0; i < LEN(probs); i++) {
            // formatC(100 * probs, format = "fg", width = 1, digits = 7) followed by "%"
            char b[64];
            double pc = 100 * DBLS(probs)[i];
            snprintf(b, sizeof b, "%.7g", pc);
            strcat(b, "%");
            OBJS(nm)[i] = mk_char(b);
        }
        setattr(r, S_names, nm);
        unprotect(1);
    }
    unprotect(3);
    return r;
}

static double mean_of(double *v, int64_t n) {
    long double s = 0;
    for (int64_t i = 0; i < n; i++) s += v[i];
    s /= n;
    if (isfinite((double)s)) {
        long double t = 0;
        for (int64_t i = 0; i < n; i++) t += v[i] - s;
        s += t / n;
    }
    return (double)s;
}

static double cov_of(double *x, double *y, int64_t n) {
    double mx = mean_of(x, n), my = mean_of(y, n);
    long double s = 0;
    for (int64_t i = 0; i < n; i++) s += (x[i] - mx) * (long double)(y[i] - my);
    return (double)(s / (n - 1));
}

BI(bi_var) {
    const char *f[] = {"x", "y", "na.rm", "use"};
    Obj *a[4];
    MATCH(f, a);
    int narm = a[2] && as_lgl1(a[2]) == 1;
    Obj *x = num_vec(call, a[0]);
    protect(x);
    if (a[1] && a[1] != R_Nil) {
        Obj *y = num_vec(call, a[1]);
        protect(y);
        if (LEN(x) != LEN(y)) rerror(call, "incompatible dimensions");
        double r = LEN(x) < 2 ? R_NaReal : cov_of(DBLS(x), DBLS(y), LEN(x));
        unprotect(2);
        return mk_dbl(r);
    }
    if (getattr(a[0], S_dim) != R_Nil) {
        // covariance matrix of the columns
        int nr = nrows(a[0]), nc = ncols(a[0]);
        Obj *r = alloc_vec(T_DBL, (int64_t)nc * nc);
        protect(r);
        for (int i = 0; i < nc; i++)
            for (int j = 0; j < nc; j++) DBLS(r)[i + j * nc] = cov_of(DBLS(x) + (int64_t)i * nr, DBLS(x) + (int64_t)j * nr, nr);
        Obj *dim = alloc_vec(T_INT, 2);
        INTS(dim)[0] = INTS(dim)[1] = nc;
        setattr(r, S_dim, dim);
        Obj *dn = getattr(a[0], S_dimnames);
        if (dn != R_Nil && OBJS(dn)[1] != R_Nil) {
            Obj *d2 = mk_list(2);
            OBJS(d2)[0] = OBJS(d2)[1] = OBJS(dn)[1];
            setattr(r, S_dimnames, d2);
        }
        unprotect(2);
        return r;
    }
    int64_t n;
    int hasna;
    double *v = clean_values(x, narm, &n, &hasna);
    unprotect(1);
    double r = hasna && !narm ? R_NaReal : n < 2 ? R_NaReal : cov_of(v, v, n);
    free(v);
    return mk_dbl(r);
}

BI(bi_sd) {
    const char *f[] = {"x", "na.rm"};
    Obj *a[2];
    MATCH(f, a);
    int narm = a[1] && as_lgl1(a[1]) == 1;
    Obj *x = num_vec(call, a[0]);
    protect(x);
    int64_t n;
    int hasna;
    double *v = clean_values(x, narm, &n, &hasna);
    unprotect(1);
    double r = hasna && !narm ? R_NaReal : n < 2 ? R_NaReal : sqrt(cov_of(v, v, n));
    free(v);
    return mk_dbl(r);
}

BI(bi_cor) {
    const char *f[] = {"x", "y", "use", "method"};
    Obj *a[4];
    MATCH(f, a);
    Obj *x = num_vec(call, a[0]);
    protect(x);
    if (!a[1] || a[1] == R_Nil) {
        if (getattr(a[0], S_dim) == R_Nil) rerror(call, "supply both 'x' and 'y' or a matrix-like 'x'");
        int nr = nrows(a[0]), nc = ncols(a[0]);
        Obj *r = alloc_vec(T_DBL, (int64_t)nc * nc);
        protect(r);
        for (int i = 0; i < nc; i++)
            for (int j = 0; j < nc; j++) {
                double *xi = DBLS(x) + (int64_t)i * nr, *xj = DBLS(x) + (int64_t)j * nr;
                DBLS(r)[i + j * nc] = i == j ? 1 : cov_of(xi, xj, nr) / sqrt(cov_of(xi, xi, nr) * cov_of(xj, xj, nr));
            }
        Obj *dim = alloc_vec(T_INT, 2);
        INTS(dim)[0] = INTS(dim)[1] = nc;
        setattr(r, S_dim, dim);
        Obj *dn = getattr(a[0], S_dimnames);
        if (dn != R_Nil && OBJS(dn)[1] != R_Nil) {
            Obj *d2 = mk_list(2);
            OBJS(d2)[0] = OBJS(d2)[1] = OBJS(dn)[1];
            setattr(r, S_dimnames, d2);
        }
        unprotect(2);
        return r;
    }
    Obj *y = num_vec(call, a[1]);
    protect(y);
    if (LEN(x) != LEN(y)) rerror(call, "incompatible dimensions");
    const char *method = a[3] ? as_cstr1(a[3]) : "pearson";
    double *xv = DBLS(x), *yv = DBLS(y);
    int64_t n = LEN(x);
    double *rx = NULL, *ry = NULL;
    if (!strcmp(method, "spearman")) {
        Obj *rk[2];
        for (int s = 0; s < 2; s++) {
            Obj *args[1] = {s ? y : x};
            rk[s] = bi_rank(call, 1, args, NULL, env);
            protect(rk[s]);
        }
        rx = DBLS(rk[0]);
        ry = DBLS(rk[1]);
        xv = rx;
        yv = ry;
    }
    double r = cov_of(xv, yv, n) / sqrt(cov_of(xv, xv, n) * cov_of(yv, yv, n));
    if (r > 1) r = 1;
    if (r < -1) r = -1;
    unprotect(rx ? 4 : 2);
    return mk_dbl(r);
}


void stats_init(void) {
    def_builtin("set.seed", bi_set_seed, BI_EAGER);
    def_builtin("runif", bi_runif, BI_EAGER);
    def_builtin("rnorm", bi_rnorm, BI_EAGER);
    def_builtin("rexp", bi_rexp, BI_EAGER);
    def_builtin("sample.int", bi_sample_int, BI_EAGER);
    def_builtin("dnorm", bi_dnorm, BI_EAGER);
    def_builtin("pnorm", bi_pnorm, BI_EAGER);
    def_builtin("qnorm", bi_qnorm, BI_EAGER);
    def_builtin("dunif", bi_dunif, BI_EAGER);
    def_builtin("punif", bi_punif, BI_EAGER);
    def_builtin("qunif", bi_qunif, BI_EAGER);
    def_builtin("dbinom", bi_dbinom, BI_EAGER);
    def_builtin("pbinom", bi_pbinom, BI_EAGER);
    def_builtin("dpois", bi_dpois, BI_EAGER);
    def_builtin("ppois", bi_ppois, BI_EAGER);
    def_builtin("dexp", bi_dexp, BI_EAGER);
    def_builtin("pexp", bi_pexp, BI_EAGER);
    def_builtin("qexp", bi_qexp, BI_EAGER);
    def_builtin("sort", bi_sort, BI_EAGER | 16);
    def_builtin("sort.default", bi_sort, BI_EAGER);
    def_builtin("order", bi_order, BI_EAGER);
    def_builtin("rank", bi_rank, BI_EAGER);
    def_builtin("median", bi_median, BI_EAGER | 16);
    def_builtin("quantile", bi_quantile, BI_EAGER | 16);
    def_builtin("var", bi_var, BI_EAGER);
    def_builtin("sd", bi_sd, BI_EAGER);
    def_builtin("cor", bi_cor, BI_EAGER);
    def_builtin("cov", bi_var, BI_EAGER);
}
