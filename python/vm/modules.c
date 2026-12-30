// The modules written in C (sys, math, time, os, os.path, _random, gc) and
// the import system: finding .py files and packages on sys.path.
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "names.h"
#include "ops.h"

#define B(name) static Obj *name(Obj *self, int argc, Obj **argv, Obj *kw)
#define ARGS(fname, lo, hi) if (check_args(fname, argc, lo, hi)) return NULL

extern Obj *float_from_obj(Obj *x);
extern int is_callable(Obj *o);

static double num_arg(Obj *o, int *err) {
    if (IS(o, float)) return ((FloatObj *)o)->v;
    if (is_int(o)) {
        int of = 0;
        double d = int_to_double(IS(o, bool) ? new_int(o == True) : o, &of);
        if (of) {
            *err = 1;
            raise(OverflowError, "int too large to convert to float");
        }
        return d;
    }
    Obj *f = float_from_obj(o);
    if (!f) {
        *err = 1;
        if (exc_is(ValueError)) {
            clear_exc();
            raise(TypeError, "must be real number, not %s", type_name(o));
        }
        return 0;
    }
    return ((FloatObj *)f)->v;
}

static Obj *module_new(const char *name) {
    Obj *m = new_module(intern(name));
    dict_set_str(vm.modules, name, m);
    return m;
}
static Obj *mdict(Obj *m) { return ((ModuleObj *)m)->dict; }

// --- math ---

static Obj *math_result(double r, int domain_ok) {
    if (isnan(r) && !domain_ok) return raise(ValueError, "math domain error");
    if (isinf(r) && !domain_ok) return raise(OverflowError, "math range error");
    return new_float(r);
}

#define MATH1(pyname, expr, check) \
    B(m_##pyname) { \
        ARGS(#pyname, 1, 1); \
        int err = 0; \
        double x = num_arg(argv[0], &err); \
        if (err) return NULL; \
        double r = (expr); \
        if (!isnan(x) && !isinf(x) && (check)) return math_result(r, 0); \
        return new_float(r); \
    }
MATH1(sqrt, sqrt(x), x < 0)
MATH1(exp, exp(x), isinf(r))
MATH1(sin, sin(x), 0)
MATH1(cos, cos(x), 0)
MATH1(tan, tan(x), 0)
MATH1(asin, asin(x), x < -1 || x > 1)
MATH1(acos, acos(x), x < -1 || x > 1)
MATH1(atan, atan(x), 0)
MATH1(sinh, sinh(x), isinf(r))
MATH1(cosh, cosh(x), isinf(r))
MATH1(tanh, tanh(x), 0)
MATH1(asinh, asinh(x), 0)
MATH1(acosh, acosh(x), x < 1)
MATH1(atanh, atanh(x), x <= -1 || x >= 1)
MATH1(expm1, expm1(x), isinf(r))
MATH1(log1p, log1p(x), x <= -1)
MATH1(log2, log2(x), x <= 0)
MATH1(log10, log10(x), x <= 0)
MATH1(cbrt, cbrt(x), 0)
MATH1(fabs, fabs(x), 0)
MATH1(degrees, x * (180.0 / M_PI), 0)
MATH1(radians, x * (M_PI / 180.0), 0)
static volatile double two = 2.0; // clang would make pow(2, x) exp2, which exs libm lacks
MATH1(exp2, pow(two, x), isinf(r))

static Obj *log_of(Obj *o) {
    // big ints: log of the leading digits plus the bits shifted off
    if (is_int(o) && I(o)->big) {
        if (int_sign(o) <= 0) return raise(ValueError, "math domain error");
        int bits = int_bit_length(o);
        Obj *top = int_binop(o, new_int(bits - 60), OP_RSHIFT);
        int of = 0;
        double t = int_to_double(top, &of);
        return new_float(log(t) + (bits - 60) * M_LN2);
    }
    int err = 0;
    double x = num_arg(o, &err);
    if (err) return NULL;
    if (isnan(x)) return new_float(x);
    if (x <= 0) return raise(ValueError, x == 0 ? "math domain error" : "math domain error");
    return new_float(log(x));
}
B(m_log) {
    ARGS("log", 1, 2);
    Obj *a = log_of(argv[0]);
    if (!a || argc == 1) return a;
    Obj *b = log_of(argv[1]);
    if (!b) return NULL;
    if (((FloatObj *)b)->v == 0) return raise(ZeroDivisionError, "float division by zero");
    return new_float(((FloatObj *)a)->v / ((FloatObj *)b)->v);
}

static Obj *to_int_result(Obj *x, Obj *name, double (*fn)(double)) {
    if (is_int(x)) return IS(x, bool) ? new_int(x == True) : x;
    if (IS(x, float)) {
        double v = ((FloatObj *)x)->v;
        if (isnan(v)) return raise(ValueError, "cannot convert float NaN to integer");
        if (isinf(v)) return raise(OverflowError, "cannot convert float infinity to integer");
        return int_from_double(fn(v));
    }
    int found;
    Obj *r = call_special(x, name, 0, NULL, &found);
    if (found) return r;
    int err = 0;
    double v = num_arg(x, &err);
    if (err) return NULL;
    return int_from_double(fn(v));
}
B(m_floor) { ARGS("floor", 1, 1); return to_int_result(argv[0], N(__floor__), floor); }
B(m_ceil) { ARGS("ceil", 1, 1); return to_int_result(argv[0], N(__ceil__), ceil); }
B(m_trunc) { ARGS("trunc", 1, 1); return to_int_result(argv[0], N(__trunc__), trunc); }

B(m_pow) {
    ARGS("pow", 2, 2);
    int err = 0;
    double x = num_arg(argv[0], &err), y = err ? 0 : num_arg(argv[1], &err);
    if (err) return NULL;
    if (x == 0 && y < 0) return raise(ValueError, "math domain error");
    if (x < 0 && isfinite(y) && y != floor(y)) return raise(ValueError, "math domain error");
    double r = pow(x, y);
    if (isinf(r) && isfinite(x) && isfinite(y)) return raise(OverflowError, "math range error");
    return new_float(r);
}

#define MATH2(pyname, expr) \
    B(m_##pyname) { \
        ARGS(#pyname, 2, 2); \
        int err = 0; \
        double x = num_arg(argv[0], &err), y = err ? 0 : num_arg(argv[1], &err); \
        if (err) return NULL; \
        return new_float(expr); \
    }
MATH2(atan2, atan2(x, y))
MATH2(copysign, py_copysign(x, y))
MATH2(remainder, remainder(x, y))
MATH2(nextafter, nextafter(x, y))

B(m_fmod) {
    ARGS("fmod", 2, 2);
    int err = 0;
    double x = num_arg(argv[0], &err), y = err ? 0 : num_arg(argv[1], &err);
    if (err) return NULL;
    if (y == 0 && !isnan(x)) return raise(ValueError, "math domain error");
    if (isinf(x) && !isnan(y)) return raise(ValueError, "math domain error");
    return new_float(fmod(x, y));
}

B(m_hypot) {
    double s = 0, mx = 0;
    double *v = xmalloc((argc + 1) * sizeof(double));
    for (int i = 0; i < argc; i++) {
        int err = 0;
        v[i] = fabs(num_arg(argv[i], &err));
        if (err) {
            free(v);
            return NULL;
        }
        if (v[i] > mx) mx = v[i];
    }
    if (argc == 2) {
        double r = hypot(v[0], v[1]);
        free(v);
        return new_float(r);
    }
    for (int i = 0; i < argc; i++) {
        if (isinf(v[i])) {
            free(v);
            return new_float(INFINITY);
        }
    }
    if (mx == 0 || isnan(mx)) {
        free(v);
        return new_float(mx);
    }
    for (int i = 0; i < argc; i++) s += (v[i] / mx) * (v[i] / mx);
    free(v);
    return new_float(mx * sqrt(s));
}

B(m_isnan) { ARGS("isnan", 1, 1); int e = 0; double x = num_arg(argv[0], &e); return e ? NULL : py_bool(isnan(x)); }
B(m_isinf) { ARGS("isinf", 1, 1); int e = 0; double x = num_arg(argv[0], &e); return e ? NULL : py_bool(isinf(x)); }
B(m_isfinite) { ARGS("isfinite", 1, 1); int e = 0; double x = num_arg(argv[0], &e); return e ? NULL : py_bool(isfinite(x)); }

B(m_isclose) {
    ARGS("isclose", 2, 2);
    int err = 0;
    double a = num_arg(argv[0], &err), b = err ? 0 : num_arg(argv[1], &err);
    if (err) return NULL;
    Obj *rt = kwarg(argc, argv, kw, "rel_tol"), *at = kwarg(argc, argv, kw, "abs_tol");
    double rel = rt ? num_arg(rt, &err) : 1e-9, abs_ = at ? num_arg(at, &err) : 0.0;
    if (err) return NULL;
    if (rel < 0 || abs_ < 0) return raise(ValueError, "tolerances must be non-negative");
    if (a == b) return True;
    if (isinf(a) || isinf(b)) return False;
    double d = fabs(b - a);
    return py_bool(d <= fabs(rel * b) || d <= fabs(rel * a) || d <= abs_);
}

B(m_modf) {
    ARGS("modf", 1, 1);
    int err = 0;
    double x = num_arg(argv[0], &err);
    if (err) return NULL;
    if (isinf(x)) return tuple_pack(2, new_float(py_copysign(0.0, x)), new_float(x));
    double ip;
    double fp = modf(x, &ip);
    return tuple_pack(2, new_float(fp), new_float(ip));
}
B(m_frexp) {
    ARGS("frexp", 1, 1);
    int err = 0;
    double x = num_arg(argv[0], &err);
    if (err) return NULL;
    int e = 0;
    double m = (isnan(x) || isinf(x) || x == 0) ? x : frexp(x, &e);
    return tuple_pack(2, new_float(m), new_int(e));
}
B(m_ldexp) {
    ARGS("ldexp", 2, 2);
    int err = 0;
    double x = num_arg(argv[0], &err);
    if (err) return NULL;
    int64_t e = index_of(argv[1], &err);
    if (err) return NULL;
    if (e > 100000) e = 100000;
    if (e < -100000) e = -100000;
    double r = ldexp(x, (int)e);
    if (isinf(r) && isfinite(x)) return raise(OverflowError, "math range error");
    return new_float(r);
}

static Obj *int_only(Obj *o, const char *fn) {
    if (is_int(o)) return IS(o, bool) ? new_int(o == True) : o;
    int found;
    Obj *r = call_special(o, N(__index__), 0, NULL, &found);
    if (found) return r;
    return raise(TypeError, "'%s' object cannot be interpreted as an integer", type_name(o));
}

B(m_factorial) {
    ARGS("factorial", 1, 1);
    if (IS(argv[0], float)) return raise(TypeError, "'float' object cannot be interpreted as an integer");
    Obj *n = int_only(argv[0], "factorial");
    if (!n) return NULL;
    if (int_sign(n) < 0) return raise(ValueError, "factorial() not defined for negative values");
    if (I(n)->big) return raise(OverflowError, "factorial() argument should not exceed 9223372036854775807");
    int64_t k = I(n)->v;
    // multiply in a balanced tree so big results stay fast
    Obj *l = new_list(0);
    for (int64_t i = 2; i <= k; i++) list_append(l, new_int(i));
    if (!L(l)->n) return new_int(1);
    while (L(l)->n > 1) {
        int64_t m = 0;
        for (int64_t i = 0; i < L(l)->n; i += 2)
            L(l)->items[m++] = i + 1 < L(l)->n ? int_binop(L(l)->items[i], L(l)->items[i + 1], OP_MUL) : L(l)->items[i];
        L(l)->n = m;
    }
    return L(l)->items[0];
}

static Obj *gcd2(Obj *a, Obj *b) {
    if (int_sign(a) < 0) a = int_neg(a);
    if (int_sign(b) < 0) b = int_neg(b);
    while (int_sign(b) != 0) {
        Obj *t = int_binop(a, b, OP_MOD);
        a = b;
        b = t;
    }
    return a;
}
B(m_gcd) {
    Obj *g = new_int(0);
    for (int i = 0; i < argc; i++) {
        Obj *x = int_only(argv[i], "gcd");
        if (!x) return NULL;
        g = gcd2(g, x);
    }
    return g;
}
B(m_lcm) {
    Obj *l = new_int(1);
    for (int i = 0; i < argc; i++) {
        Obj *x = int_only(argv[i], "lcm");
        if (!x) return NULL;
        if (int_sign(x) == 0) return new_int(0);
        Obj *g = gcd2(l, x);
        l = int_binop(int_binop(l, g, OP_FLOORDIV), x, OP_MUL);
        if (int_sign(l) < 0) l = int_neg(l);
    }
    return l;
}
B(m_isqrt) {
    ARGS("isqrt", 1, 1);
    Obj *n = int_only(argv[0], "isqrt");
    if (!n) return NULL;
    if (int_sign(n) < 0) return raise(ValueError, "isqrt() argument must be nonnegative");
    if (int_sign(n) == 0) return new_int(0);
    // Newton's method from above
    int bits = int_bit_length(n);
    Obj *x = int_binop(new_int(1), new_int((bits + 1) / 2 + 1), OP_LSHIFT);
    while (1) {
        Obj *y = int_binop(int_binop(x, int_binop(n, x, OP_FLOORDIV), OP_ADD), new_int(1), OP_RSHIFT);
        if (int_cmp(y, x) >= 0) return x;
        x = y;
    }
}
static Obj *perm_comb(Obj *nn, Obj *kk, int comb) {
    Obj *n = int_only(nn, "comb"), *k = n ? int_only(kk, "comb") : NULL;
    if (!k) return NULL;
    if (int_sign(n) < 0) return raise(ValueError, "n must be a non-negative integer");
    if (int_sign(k) < 0) return raise(ValueError, "k must be a non-negative integer");
    if (int_cmp(k, n) > 0) return new_int(0);
    if (comb) {
        Obj *nk = int_binop(n, k, OP_SUB);
        if (int_cmp(nk, k) < 0) k = nk;
    }
    Obj *r = new_int(1);
    int64_t kv = I(k)->v;
    for (int64_t i = 0; i < kv; i++) {
        r = int_binop(r, int_binop(n, new_int(i), OP_SUB), OP_MUL);
        if (comb) r = int_binop(r, new_int(i + 1), OP_FLOORDIV);
    }
    return r;
}
B(m_comb) { ARGS("comb", 2, 2); return perm_comb(argv[0], argv[1], 1); }
B(m_perm) {
    ARGS("perm", 1, 2);
    if (argc == 1 || argv[1] == None) return m_factorial(self, 1, argv, NULL);
    return perm_comb(argv[0], argv[1], 0);
}

B(m_prod) {
    ARGS("prod", 1, 1);
    Obj *start = kwarg(argc, argv, kw, "start");
    Obj *acc = start ? start : new_int(1);
    Obj *it = iter(argv[0]);
    if (!it) return NULL;
    Obj *v;
    while ((v = next(it))) {
        acc = binop(acc, v, OP_MUL);
        if (!acc) return NULL;
    }
    return vm.exc ? NULL : acc;
}

// fsum: Shewchuk's exact partials, as CPython does
B(m_fsum) {
    ARGS("fsum", 1, 1);
    Obj *it = iter(argv[0]);
    if (!it) return NULL;
    int n = 0, cap = 32;
    double *p = xmalloc(cap * sizeof(double));
    double special = 0, inf_sum = 0;
    Obj *o;
    while ((o = next(it))) {
        int err = 0;
        double x = num_arg(o, &err);
        if (err) {
            free(p);
            return NULL;
        }
        if (!isfinite(x)) {
            if (isinf(x)) inf_sum += x;
            special += x;
            continue;
        }
        int i = 0;
        for (int j = 0; j < n; j++) {
            double y = p[j];
            if (fabs(x) < fabs(y)) {
                double t = x;
                x = y;
                y = t;
            }
            double hi = x + y, lo = y - (hi - x);
            if (lo != 0.0) p[i++] = lo;
            x = hi;
        }
        n = i;
        if (n >= cap) {
            cap *= 2;
            p = xrealloc(p, cap * sizeof(double));
        }
        p[n++] = x;
    }
    if (vm.exc) {
        free(p);
        return NULL;
    }
    if (special != 0.0) {
        free(p);
        if (isnan(inf_sum)) return raise(ValueError, "-inf + inf in fsum");
        return new_float(special);
    }
    double hi = 0.0;
    if (n > 0) {
        hi = p[--n];
        double lo = 0;
        while (n > 0) {
            double x = hi, y = p[--n];
            hi = x + y;
            double yr = hi - x;
            lo = y - yr;
            if (lo != 0.0) break;
        }
        if (n > 0 && ((lo < 0.0 && p[n - 1] < 0.0) || (lo > 0.0 && p[n - 1] > 0.0))) {
            double y = lo * 2.0, x = hi + y, yr = x - hi;
            if (y == yr) hi = x;
        }
    }
    free(p);
    return new_float(hi);
}

B(m_dist) {
    ARGS("dist", 2, 2);
    Obj *a = seq_to_tuple(argv[0]), *b = a ? seq_to_tuple(argv[1]) : NULL;
    if (!b) return NULL;
    if (T(a)->n != T(b)->n) return raise(ValueError, "both points must have the same number of dimensions");
    Obj **d = xmalloc((T(a)->n + 1) * sizeof(Obj *));
    for (int64_t i = 0; i < T(a)->n; i++) {
        int err = 0;
        double x = num_arg(T(a)->items[i], &err) - num_arg(T(b)->items[i], &err);
        if (err) {
            free(d);
            return NULL;
        }
        d[i] = new_float(x);
    }
    Obj *r = m_hypot(NULL, (int)T(a)->n, d, NULL);
    free(d);
    return r;
}

static double lanczos_gamma(double x) {
    // Lanczos approximation (g=7, n=9)
    static const double c[] = {0.99999999999980993, 676.5203681218851, -1259.1392167224028,
                               771.32342877765313, -176.61502916214059, 12.507343278686905,
                               -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7};
    if (x < 0.5) return M_PI / (sin(M_PI * x) * lanczos_gamma(1 - x));
    x -= 1;
    double a = c[0], t = x + 7.5;
    for (int i = 1; i < 9; i++) a += c[i] / (x + i);
    return sqrt(2 * M_PI) * pow(t, x + 0.5) * exp(-t) * a;
}
B(m_gamma) {
    ARGS("gamma", 1, 1);
    int err = 0;
    double x = num_arg(argv[0], &err);
    if (err) return NULL;
    if (x <= 0 && x == floor(x)) return raise(ValueError, "math domain error");
    if (x == floor(x) && x < 23) {
        double r = 1;
        for (int i = 2; i < (int)x; i++) r *= i;
        return new_float(r);
    }
    return new_float(lanczos_gamma(x));
}
B(m_lgamma) {
    ARGS("lgamma", 1, 1);
    int err = 0;
    double x = num_arg(argv[0], &err);
    if (err) return NULL;
    if (x <= 0 && x == floor(x)) return raise(ValueError, "math domain error");
    return new_float(log(fabs(lanczos_gamma(x))));
}
static double erf_(double x) {
    // Abramowitz-Stegun 7.1.26 is too rough; use a series / continued fraction
    double ax = fabs(x);
    if (ax < 2.5) {
        double sum = ax, term = ax, x2 = ax * ax;
        for (int n = 1; n < 100; n++) {
            term *= -x2 / n;
            double t = term / (2 * n + 1);
            sum += t;
            if (fabs(t) < 1e-17 * fabs(sum)) break;
        }
        double r = 2 / sqrt(M_PI) * sum;
        return x < 0 ? -r : r;
    }
    // erfc continued fraction
    double f = 0;
    for (int n = 60; n >= 1; n--) f = n / 2.0 / (ax + f);
    double r = 1 - exp(-ax * ax) / sqrt(M_PI) / (ax + f);
    return x < 0 ? -r : r;
}
B(m_erf) { ARGS("erf", 1, 1); int e = 0; double x = num_arg(argv[0], &e); return e ? NULL : new_float(erf_(x)); }
B(m_erfc) { ARGS("erfc", 1, 1); int e = 0; double x = num_arg(argv[0], &e); return e ? NULL : new_float(1 - erf_(x)); }

static void math_init(void) {
    Obj *m = module_new("math");
    Obj *d = mdict(m);
    static const struct { const char *n; CFunc f; } fns[] = {
        {"sqrt", m_sqrt}, {"exp", m_exp}, {"sin", m_sin}, {"cos", m_cos}, {"tan", m_tan},
        {"asin", m_asin}, {"acos", m_acos}, {"atan", m_atan}, {"sinh", m_sinh}, {"cosh", m_cosh},
        {"tanh", m_tanh}, {"asinh", m_asinh}, {"acosh", m_acosh}, {"atanh", m_atanh},
        {"expm1", m_expm1}, {"log1p", m_log1p}, {"log2", m_log2}, {"log10", m_log10},
        {"cbrt", m_cbrt}, {"fabs", m_fabs}, {"degrees", m_degrees}, {"radians", m_radians},
        {"exp2", m_exp2}, {"log", m_log}, {"floor", m_floor}, {"ceil", m_ceil}, {"trunc", m_trunc},
        {"pow", m_pow}, {"atan2", m_atan2}, {"copysign", m_copysign}, {"remainder", m_remainder},
        {"nextafter", m_nextafter}, {"fmod", m_fmod}, {"hypot", m_hypot}, {"isnan", m_isnan},
        {"isinf", m_isinf}, {"isfinite", m_isfinite}, {"isclose", m_isclose}, {"modf", m_modf},
        {"frexp", m_frexp}, {"ldexp", m_ldexp}, {"factorial", m_factorial}, {"gcd", m_gcd},
        {"lcm", m_lcm}, {"isqrt", m_isqrt}, {"comb", m_comb}, {"perm", m_perm}, {"prod", m_prod},
        {"fsum", m_fsum}, {"dist", m_dist}, {"gamma", m_gamma}, {"lgamma", m_lgamma},
        {"erf", m_erf}, {"erfc", m_erfc},
    };
    for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) add_func(d, fns[i].n, fns[i].f);
    dict_set_str(d, "pi", new_float(M_PI));
    dict_set_str(d, "e", new_float(M_E));
    dict_set_str(d, "tau", new_float(2 * M_PI));
    dict_set_str(d, "inf", new_float(INFINITY));
    dict_set_str(d, "nan", new_float(NAN));
}

// --- time ---

static double now(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
B(t_time) { return new_float(now(CLOCK_REALTIME)); }
B(t_time_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return int_binop(int_binop(new_int(ts.tv_sec), new_int(1000000000), OP_MUL), new_int(ts.tv_nsec), OP_ADD);
}
B(t_monotonic) { return new_float(now(CLOCK_MONOTONIC)); }
B(t_monotonic_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return new_int((int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec);
}
B(t_process_time) { return new_float((double)clock() / CLOCKS_PER_SEC); }
B(t_sleep) {
    ARGS("sleep", 1, 1);
    int err = 0;
    double s = num_arg(argv[0], &err);
    if (err) return NULL;
    if (s < 0) return raise(ValueError, "sleep length must be non-negative");
    fflush(stdout);
    struct timespec ts = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
    nanosleep(&ts, NULL);
    return None;
}

static Obj *struct_time(struct tm *tm) {
    Obj *t = new_tuple(9);
    int64_t v[9] = {tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec,
                    (tm->tm_wday + 6) % 7, tm->tm_yday + 1, tm->tm_isdst};
    for (int i = 0; i < 9; i++) T(t)->items[i] = new_int(v[i]);
    return t;
}
static int tm_from(Obj *o, struct tm *tm) {
    Obj *t = seq_to_tuple(o);
    if (!t) return -1;
    if (T(t)->n < 9) return raise_i(TypeError, "time tuple must have 9 items");
    int64_t v[9];
    for (int i = 0; i < 9; i++) {
        int err = 0;
        v[i] = index_of(T(t)->items[i], &err);
        if (err) return -1;
    }
    memset(tm, 0, sizeof *tm);
    tm->tm_year = (int)v[0] - 1900;
    tm->tm_mon = (int)v[1] - 1;
    tm->tm_mday = (int)v[2];
    tm->tm_hour = (int)v[3];
    tm->tm_min = (int)v[4];
    tm->tm_sec = (int)v[5];
    tm->tm_wday = (int)(v[6] + 1) % 7;
    tm->tm_yday = (int)v[7] - 1;
    tm->tm_isdst = (int)v[8];
    return 0;
}
static Obj *time_conv(int argc, Obj **argv, int local) {
    time_t t;
    if (argc && argv[0] != None) {
        int err = 0;
        double s = num_arg(argv[0], &err);
        if (err) return NULL;
        t = (time_t)floor(s);
    } else t = time(NULL);
    struct tm tm;
    if (local) localtime_r(&t, &tm);
    else gmtime_r(&t, &tm);
    return struct_time(&tm);
}
B(t_gmtime) { ARGS("gmtime", 0, 1); return time_conv(argc, argv, 0); }
B(t_localtime) { ARGS("localtime", 0, 1); return time_conv(argc, argv, 1); }
B(t_mktime) {
    ARGS("mktime", 1, 1);
    struct tm tm;
    if (tm_from(argv[0], &tm)) return NULL;
    return new_float((double)mktime(&tm));
}
B(t_strftime) {
    ARGS("strftime", 1, 2);
    if (!IS(argv[0], str)) return raise(TypeError, "strftime() argument 1 must be str");
    struct tm tm;
    if (argc > 1) {
        if (tm_from(argv[1], &tm)) return NULL;
    } else {
        time_t t = time(NULL);
        localtime_r(&t, &tm);
    }
    size_t cap = 256 + S(argv[0])->len * 8;
    char *buf = xmalloc(cap);
    size_t n = strftime(buf, cap, S(argv[0])->s, &tm);
    Obj *r = new_str(buf, n);
    free(buf);
    return r;
}
B(t_ctime) {
    ARGS("ctime", 0, 1);
    time_t t = time(NULL);
    if (argc && argv[0] != None) {
        int err = 0;
        t = (time_t)num_arg(argv[0], &err);
        if (err) return NULL;
    }
    struct tm tm;
    localtime_r(&t, &tm);
    char buf[64];
    strftime(buf, sizeof buf, "%a %b %e %H:%M:%S %Y", &tm);
    return new_strz(buf);
}
B(t_asctime) {
    ARGS("asctime", 0, 1);
    struct tm tm;
    if (argc) {
        if (tm_from(argv[0], &tm)) return NULL;
    } else {
        time_t t = time(NULL);
        localtime_r(&t, &tm);
    }
    char buf[64];
    strftime(buf, sizeof buf, "%a %b %e %H:%M:%S %Y", &tm);
    return new_strz(buf);
}

static void time_init(void) {
    Obj *d = mdict(module_new("time"));
    add_func(d, "time", t_time);
    add_func(d, "time_ns", t_time_ns);
    add_func(d, "monotonic", t_monotonic);
    add_func(d, "monotonic_ns", t_monotonic_ns);
    add_func(d, "perf_counter", t_monotonic);
    add_func(d, "perf_counter_ns", t_monotonic_ns);
    add_func(d, "process_time", t_process_time);
    add_func(d, "sleep", t_sleep);
    add_func(d, "gmtime", t_gmtime);
    add_func(d, "localtime", t_localtime);
    add_func(d, "mktime", t_mktime);
    add_func(d, "strftime", t_strftime);
    add_func(d, "ctime", t_ctime);
    add_func(d, "asctime", t_asctime);
    dict_set_str(d, "timezone", new_int(0));
    dict_set_str(d, "tzname", tuple_pack(2, intern("UTC"), intern("UTC")));
}

// --- os and os.path ---

static Obj *os_error(Obj *path) {
    int en = errno;
    Type *t = en == ENOENT ? FileNotFoundError : en == EEXIST ? FileExistsError : en == EISDIR ? IsADirectoryError
            : en == ENOTDIR ? NotADirectoryError : en == EACCES || en == EPERM ? PermissionError : OSError;
    const char *msg = en == ENOENT ? "No such file or directory" : strerror(en);
    Obj *e = new_exception(t, NULL);
    Obj *d = ((InstanceObj *)e)->dict;
    dict_set_str(d, "args", tuple_pack(2, new_int(en), new_strz(msg)));
    dict_set_str(d, "errno", new_int(en));
    dict_set_str(d, "strerror", new_strz(msg));
    dict_set_str(d, "filename", path ? path : None);
    return raise_obj(e);
}

static Obj *path_arg(Obj *o) {
    if (IS(o, str)) return o;
    if (IS(o, bytes)) return new_str((char *)((BytesObj *)o)->s, ((BytesObj *)o)->len);
    int found;
    Obj *r = call_special(o, intern("__fspath__"), 0, NULL, &found);
    if (found) return r;
    return raise(TypeError, "expected str, bytes or os.PathLike object, not %s", type_name(o));
}

B(os_getcwd) {
    char buf[4096];
    if (!getcwd(buf, sizeof buf)) return os_error(NULL);
    return new_strz(buf);
}
B(os_chdir) {
    ARGS("chdir", 1, 1);
    Obj *p = path_arg(argv[0]);
    if (!p) return NULL;
    if (chdir(S(p)->s)) return os_error(p);
    return None;
}
B(os_listdir) {
    ARGS("listdir", 0, 1);
    Obj *p = argc ? path_arg(argv[0]) : intern(".");
    if (!p) return NULL;
    DIR *d = opendir(S(p)->s);
    if (!d) return os_error(p);
    Obj *l = new_list(0);
    struct dirent *e;
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) list_append(l, new_strz(e->d_name));
    closedir(d);
    return l;
}
B(os_mkdir) {
    ARGS("mkdir", 1, 2);
    Obj *p = path_arg(argv[0]);
    if (!p) return NULL;
    if (mkdir(S(p)->s, 0777)) return os_error(p);
    return None;
}
B(os_makedirs) {
    ARGS("makedirs", 1, 3);
    Obj *p = path_arg(argv[0]);
    if (!p) return NULL;
    Obj *eo = argc > 2 ? argv[2] : kwarg(argc, argv, kw, "exist_ok");
    int exist_ok = eo ? truthy(eo) : 0;
    char *s = strdup(S(p)->s);
    for (char *q = s + 1; *q; q++) {
        if (*q != '/') continue;
        *q = 0;
        mkdir(s, 0777);
        *q = '/';
    }
    free(s);
    if (mkdir(S(p)->s, 0777)) {
        struct stat st;
        if (errno == EEXIST && exist_ok && !stat(S(p)->s, &st) && S_ISDIR(st.st_mode)) return None;
        return os_error(p);
    }
    return None;
}
B(os_remove) {
    ARGS("remove", 1, 1);
    Obj *p = path_arg(argv[0]);
    if (!p) return NULL;
    if (unlink(S(p)->s)) return os_error(p);
    return None;
}
B(os_rmdir) {
    ARGS("rmdir", 1, 1);
    Obj *p = path_arg(argv[0]);
    if (!p) return NULL;
    if (rmdir(S(p)->s)) return os_error(p);
    return None;
}
B(os_rename) {
    ARGS("rename", 2, 2);
    Obj *a = path_arg(argv[0]), *b = a ? path_arg(argv[1]) : NULL;
    if (!b) return NULL;
    if (rename(S(a)->s, S(b)->s)) return os_error(a);
    return None;
}
B(os_getenv) {
    ARGS("getenv", 1, 2);
    if (!IS(argv[0], str)) return raise(TypeError, "str expected, not %s", type_name(argv[0]));
    const char *v = getenv(S(argv[0])->s);
    if (!v) return argc > 1 ? argv[1] : None;
    return new_strz(v);
}
B(os_getpid) { return new_int(getpid()); }
B(os_stat) {
    ARGS("stat", 1, 1);
    Obj *p = path_arg(argv[0]);
    if (!p) return NULL;
    struct stat st;
    if (stat(S(p)->s, &st)) return os_error(p);
    // a stat_result-like object: an instance with the fields as attributes
    Obj *mod = dict_get_str(vm.modules, "os");
    Obj *cls = mod ? dict_get_str(mdict(mod), "stat_result") : NULL;
    Obj *r = cls ? new_instance(TY(cls)) : new_dict();
    Obj *d = cls ? ((InstanceObj *)r)->dict : r;
    dict_set_str(d, "st_mode", new_int(st.st_mode));
    dict_set_str(d, "st_size", new_int(st.st_size));
    dict_set_str(d, "st_mtime", new_float((double)st.st_mtime));
    dict_set_str(d, "st_atime", new_float((double)st.st_atime));
    dict_set_str(d, "st_ctime", new_float((double)st.st_ctime));
    dict_set_str(d, "st_ino", new_int(st.st_ino));
    dict_set_str(d, "st_nlink", new_int(st.st_nlink));
    dict_set_str(d, "st_uid", new_int(st.st_uid));
    dict_set_str(d, "st_gid", new_int(st.st_gid));
    return r;
}
B(os_system) {
    ARGS("system", 1, 1);
    if (!IS(argv[0], str)) return raise(TypeError, "system() argument must be str");
    fflush(stdout);
    return new_int(system(S(argv[0])->s));
}
B(os_urandom) {
    ARGS("urandom", 1, 1);
    int err = 0;
    int64_t n = index_of(argv[0], &err);
    if (err) return NULL;
    unsigned char *b = xmalloc(n + 1);
    FILE *f = fopen("/dev/urandom", "rb");
    size_t got = f ? fread(b, 1, n, f) : 0;
    if (f) fclose(f);
    uint64_t x = (uint64_t)time(NULL) ^ ((uint64_t)clock() << 20) ^ (uintptr_t)b;
    for (int64_t i = (int64_t)got; i < n; i++) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        b[i] = (unsigned char)x;
    }
    Obj *r = new_bytes(b, n);
    free(b);
    return r;
}
static int path_stat(Obj *o, struct stat *st, Obj **p) {
    *p = path_arg(o);
    if (!*p) {
        clear_exc();
        return -1;
    }
    return stat(S(*p)->s, st);
}
B(p_exists) {
    ARGS("exists", 1, 1);
    struct stat st;
    Obj *p;
    return py_bool(!path_stat(argv[0], &st, &p));
}
B(p_isfile) {
    ARGS("isfile", 1, 1);
    struct stat st;
    Obj *p;
    return py_bool(!path_stat(argv[0], &st, &p) && S_ISREG(st.st_mode));
}
B(p_isdir) {
    ARGS("isdir", 1, 1);
    struct stat st;
    Obj *p;
    return py_bool(!path_stat(argv[0], &st, &p) && S_ISDIR(st.st_mode));
}
B(p_getsize) {
    ARGS("getsize", 1, 1);
    struct stat st;
    Obj *p;
    if (path_stat(argv[0], &st, &p)) return p ? os_error(p) : NULL;
    return new_int(st.st_size);
}

B(os_getattr) {
    ARGS("__getattr__", 1, 1);
    if (IS(argv[0], str) && str_eqz(argv[0], "path")) {
        Obj *m = import_module(intern("posixpath"), NULL, NULL, 0);
        if (!m) return NULL;
        Obj *os = dict_get_str(vm.modules, "os");
        if (os) dict_set_str(mdict(os), "path", m);
        dict_set_str(vm.modules, "os.path", m);
        return m;
    }
    return raise(AttributeError, "module 'os' has no attribute '%s'", IS(argv[0], str) ? S(argv[0])->s : "?");
}

static void os_init(void) {
    Obj *d = mdict(module_new("os"));
    add_func(d, "getcwd", os_getcwd);
    add_func(d, "chdir", os_chdir);
    add_func(d, "listdir", os_listdir);
    add_func(d, "mkdir", os_mkdir);
    add_func(d, "makedirs", os_makedirs);
    add_func(d, "remove", os_remove);
    add_func(d, "unlink", os_remove);
    add_func(d, "rmdir", os_rmdir);
    add_func(d, "rename", os_rename);
    add_func(d, "replace", os_rename);
    add_func(d, "getenv", os_getenv);
    add_func(d, "getpid", os_getpid);
    add_func(d, "stat", os_stat);
    add_func(d, "system", os_system);
    add_func(d, "urandom", os_urandom);
    add_func(d, "__getattr__", os_getattr);
    dict_set_str(d, "sep", intern("/"));
    dict_set_str(d, "linesep", intern("\n"));
    dict_set_str(d, "curdir", intern("."));
    dict_set_str(d, "pardir", intern(".."));
    dict_set_str(d, "pathsep", intern(":"));
    dict_set_str(d, "name", intern("posix"));
    extern char **environ;
    Obj *env = new_dict();
    for (char **e = environ; e && *e; e++) {
        char *eq = strchr(*e, '=');
        if (eq) dict_set(env, new_str(*e, eq - *e), new_strz(eq + 1));
    }
    dict_set_str(d, "environ", env);
    // os.path's C half; the rest is lib/python/os.py... kept here so no file is needed
    Obj *pd = mdict(module_new("_ospath"));
    add_func(pd, "exists", p_exists);
    add_func(pd, "isfile", p_isfile);
    add_func(pd, "isdir", p_isdir);
    add_func(pd, "getsize", p_getsize);
}

// --- _random: the Mersenne Twister, as CPython's ---

typedef struct { uint32_t mt[624]; int i; } MT;

static void mt_init(MT *m, uint32_t s) {
    m->mt[0] = s;
    for (int i = 1; i < 624; i++) m->mt[i] = 1812433253U * (m->mt[i - 1] ^ (m->mt[i - 1] >> 30)) + i;
    m->i = 624;
}
static void mt_init_array(MT *m, uint32_t *key, int len) {
    mt_init(m, 19650218U);
    int i = 1, j = 0;
    for (int k = len > 624 ? len : 624; k; k--) {
        m->mt[i] = (m->mt[i] ^ ((m->mt[i - 1] ^ (m->mt[i - 1] >> 30)) * 1664525U)) + key[j] + j;
        i++;
        j++;
        if (i >= 624) {
            m->mt[0] = m->mt[623];
            i = 1;
        }
        if (j >= len) j = 0;
    }
    for (int k = 623; k; k--) {
        m->mt[i] = (m->mt[i] ^ ((m->mt[i - 1] ^ (m->mt[i - 1] >> 30)) * 1566083941U)) - i;
        i++;
        if (i >= 624) {
            m->mt[0] = m->mt[623];
            i = 1;
        }
    }
    m->mt[0] = 0x80000000U;
}
static uint32_t mt_next(MT *m) {
    static const uint32_t mag[2] = {0, 0x9908b0dfU};
    uint32_t y;
    if (m->i >= 624) {
        int k;
        for (k = 0; k < 624 - 397; k++) {
            y = (m->mt[k] & 0x80000000U) | (m->mt[k + 1] & 0x7fffffffU);
            m->mt[k] = m->mt[k + 397] ^ (y >> 1) ^ mag[y & 1];
        }
        for (; k < 623; k++) {
            y = (m->mt[k] & 0x80000000U) | (m->mt[k + 1] & 0x7fffffffU);
            m->mt[k] = m->mt[k + (397 - 624)] ^ (y >> 1) ^ mag[y & 1];
        }
        y = (m->mt[623] & 0x80000000U) | (m->mt[0] & 0x7fffffffU);
        m->mt[623] = m->mt[396] ^ (y >> 1) ^ mag[y & 1];
        m->i = 0;
    }
    y = m->mt[m->i++];
    y ^= y >> 11;
    y ^= (y << 7) & 0x9d2c5680U;
    y ^= (y << 15) & 0xefc60000U;
    y ^= y >> 18;
    return y;
}

// the generator's state lives in a bytes object stored on the Python instance as _state
static MT *state_of(Obj *self) {
    Obj *s = getattr_str(self, "_state");
    if (!s) return NULL;
    return (MT *)((BytesObj *)s)->s;
}
B(r_seed) {
    // _random.seed(self, n): n an int (None means time)
    ARGS("seed", 2, 2);
    Obj *s = new_bytes(NULL, sizeof(MT));
    if (setattr(argv[0], intern("_state"), s)) return NULL;
    MT *m = (MT *)((BytesObj *)s)->s;
    Obj *n = argv[1];
    if (n == None) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        n = new_int((int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec);
    }
    if (!is_int(n)) return raise(TypeError, "seed must be an int");
    if (int_sign(n) < 0) n = int_neg(n);
    // 32-bit chunks, least significant first
    uint32_t key[256];
    int len = 0;
    while (int_sign(n) > 0 && len < 256) {
        key[len++] = (uint32_t)I(int_binop(n, new_int(0xffffffffLL), OP_AND))->v;
        n = int_binop(n, new_int(32), OP_RSHIFT);
    }
    if (!len) key[len++] = 0;
    mt_init_array(m, key, len);
    return None;
}
B(r_random) {
    ARGS("random", 1, 1);
    MT *m = state_of(argv[0]);
    if (!m) return NULL;
    uint32_t a = mt_next(m) >> 5, b = mt_next(m) >> 6;
    return new_float((a * 67108864.0 + b) * (1.0 / 9007199254740992.0));
}
B(r_getrandbits) {
    ARGS("getrandbits", 2, 2);
    MT *m = state_of(argv[0]);
    if (!m) return NULL;
    int err = 0;
    int64_t k = index_of(argv[1], &err);
    if (err) return NULL;
    if (k < 0) return raise(ValueError, "number of bits must be non-negative");
    if (k == 0) return new_int(0);
    if (k <= 32) return new_int(mt_next(m) >> (32 - k));
    Obj *r = new_int(0);
    int64_t shift = 0;
    while (k > 0) {
        uint32_t w = mt_next(m);
        if (k < 32) w >>= 32 - k;
        r = int_binop(r, int_binop(new_int(w), new_int(shift), OP_LSHIFT), OP_OR);
        shift += 32;
        k -= 32;
    }
    return r;
}
B(r_getstate) {
    ARGS("getstate", 1, 1);
    MT *m = state_of(argv[0]);
    if (!m) return NULL;
    Obj *t = new_tuple(625);
    for (int i = 0; i < 624; i++) T(t)->items[i] = new_int(m->mt[i]);
    T(t)->items[624] = new_int(m->i);
    return t;
}
B(r_setstate) {
    ARGS("setstate", 2, 2);
    Obj *t = seq_to_tuple(argv[1]);
    if (!t) return NULL;
    if (T(t)->n != 625) return raise(ValueError, "state vector is the wrong size");
    Obj *s = new_bytes(NULL, sizeof(MT));
    MT *m = (MT *)((BytesObj *)s)->s;
    for (int i = 0; i < 624; i++) m->mt[i] = (uint32_t)I(T(t)->items[i])->v;
    m->i = (int)I(T(t)->items[624])->v;
    if (setattr(argv[0], intern("_state"), s)) return NULL;
    return None;
}

static void random_init(void) {
    Obj *d = mdict(module_new("_random"));
    add_func(d, "seed", r_seed);
    add_func(d, "random", r_random);
    add_func(d, "getrandbits", r_getrandbits);
    add_func(d, "getstate", r_getstate);
    add_func(d, "setstate", r_setstate);
}

// --- sys ---

B(sys_exit) {
    ARGS("exit", 0, 1);
    Obj *e = new_exception(SystemExit, argc ? argv[0] : NULL);
    dict_set_str(((InstanceObj *)e)->dict, "code", argc ? argv[0] : None);
    return raise_obj(e);
}
B(sys_getrecursionlimit) { return new_int(vm.maxdepth); }
B(sys_setrecursionlimit) {
    ARGS("setrecursionlimit", 1, 1);
    int err = 0;
    int64_t n = index_of(argv[0], &err);
    if (err) return NULL;
    if (n < 1) return raise(ValueError, "recursion limit must be greater or equal than 1");
    vm.maxdepth = n > 20000 ? 20000 : (int)n;
    return None;
}
B(sys_exc_info) {
    if (vm.nexc) {
        Obj *e = vm.excstack[vm.nexc - 1];
        Obj *tb = getattr_opt(e, N(__traceback__));
        if (vm.exc && !tb) clear_exc();
        return tuple_pack(3, (Obj *)TYPE(e), e, tb ? tb : None);
    }
    return tuple_pack(3, None, None, None);
}
B(sys_exception) { return vm.nexc ? vm.excstack[vm.nexc - 1] : None; }
B(sys_getsizeof) {
    ARGS("getsizeof", 1, 2);
    return new_int(argv[0]->size ? argv[0]->size : 16);
}
B(sys_intern) {
    ARGS("intern", 1, 1);
    if (!IS(argv[0], str)) return raise(TypeError, "intern() argument must be str");
    return intern_str(argv[0]);
}
B(sys_getdefaultencoding) { return intern("utf-8"); }

// sys._getframe(depth): an object with the frame's f_globals, f_locals, f_lineno, f_code and f_back
extern Obj *frame_locals(Frame *f);
static Obj *frame_cls;
static Obj *frame_info(Frame *f, int depth) {
    if (!f) return None;
    if (!frame_cls) {
        frame_cls = new_type(intern("frame"), new_tuple(0), new_dict());
        gc_root(&frame_cls);
    }
    Obj *o = new_instance(TY(frame_cls));
    Obj *d = ((InstanceObj *)o)->dict;
    dict_set_str(d, "f_globals", f->globals);
    dict_set_str(d, "f_locals", frame_locals(f));
    dict_set_str(d, "f_lineno", new_int(f->code->nops ? f->code->lines[f->ip > 0 ? f->ip - 1 : 0] : 0));
    Obj *code = new_instance(TY(frame_cls));
    Obj *cd = ((InstanceObj *)code)->dict;
    dict_set_str(cd, "co_name", f->code->name);
    dict_set_str(cd, "co_filename", f->code->filename);
    dict_set_str(cd, "co_qualname", f->code->qualname);
    dict_set_str(d, "f_code", code);
    dict_set_str(d, "f_back", depth < 64 ? frame_info(f->back, depth + 1) : None);
    return o;
}
B(sys_getframe) {
    ARGS("_getframe", 0, 1);
    int err = 0;
    int64_t depth = argc ? index_of(argv[0], &err) : 0;
    if (err) return NULL;
    Frame *f = vm.frame;
    for (int64_t i = 0; i < depth && f; i++) f = f->back;
    if (!f) return raise(ValueError, "call stack is not deep enough");
    return frame_info(f, 60);
}

static void sys_init(void) {
    Obj *m = module_new("sys");
    Obj *d = mdict(m);
    add_func(d, "exit", sys_exit);
    add_func(d, "getrecursionlimit", sys_getrecursionlimit);
    add_func(d, "setrecursionlimit", sys_setrecursionlimit);
    add_func(d, "exc_info", sys_exc_info);
    add_func(d, "exception", sys_exception);
    add_func(d, "getsizeof", sys_getsizeof);
    add_func(d, "intern", sys_intern);
    add_func(d, "getdefaultencoding", sys_getdefaultencoding);
    add_func(d, "_getframe", sys_getframe);
    dict_set_str(d, "stdout", new_file(stdout, "<stdout>", "w", 0));
    dict_set_str(d, "stderr", new_file(stderr, "<stderr>", "w", 0));
    dict_set_str(d, "stdin", new_file(stdin, "<stdin>", "r", 0));
    dict_set_str(d, "__stdout__", dict_get_str(d, "stdout"));
    dict_set_str(d, "__stderr__", dict_get_str(d, "stderr"));
    dict_set_str(d, "__stdin__", dict_get_str(d, "stdin"));
    dict_set_str(d, "path", vm.path);
    dict_set_str(d, "argv", vm.argv);
    dict_set_str(d, "modules", vm.modules);
    dict_set_str(d, "maxsize", new_int(INT64_MAX));
    dict_set_str(d, "byteorder", intern("little"));
#ifndef __linux__
    dict_set_str(d, "platform", intern("exs"));
#else
    dict_set_str(d, "platform", intern("linux"));
#endif
    dict_set_str(d, "implementation", intern("exs"));
    dict_set_str(d, "version", new_strz(PY_VERSION " (exs Python)"));
    dict_set_str(d, "version_info", tuple_pack(5, new_int(3), new_int(PY_VERSION_HEX_MINOR), new_int(0), intern("final"), new_int(0)));
    dict_set_str(d, "executable", new_strz(vm.home ? vm.home : ""));
    dict_set_str(d, "builtin_module_names", tuple_pack(7, intern("sys"), intern("builtins"), intern("math"),
                                                       intern("time"), intern("os"), intern("_random"), intern("gc")));
    Obj *fi = new_dict();
    dict_set_str(fi, "max", new_float(1.7976931348623157e308));
    dict_set_str(fi, "min", new_float(2.2250738585072014e-308));
    dict_set_str(fi, "epsilon", new_float(2.220446049250313e-16));
    dict_set_str(fi, "dig", new_int(15));
    dict_set_str(fi, "mant_dig", new_int(53));
    dict_set_str(d, "_float_info", fi);
}

B(gc_collect_f) {
    gc_collect();
    return new_int(0);
}
B(gc_noop) { return None; }

// --- import ---

static int file_kind(const char *path) {
    struct stat st;
    if (stat(path, &st)) return 0;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

static Obj *run_module_file(Obj *name, const char *path, int is_pkg, const char *pkgdir) {
    Obj *m = new_module(name);
    Obj *d = mdict(m);
    dict_set_str(d, "__file__", new_strz(path));
    dict_set(d, N(__builtins__), vm.builtins);
    if (is_pkg) {
        dict_set_str(d, "__path__", list_from_iter(tuple_pack(1, new_strz(pkgdir))));
        dict_set_str(d, "__package__", name);
    } else {
        const char *dot = strrchr(S(name)->s, '.');
        dict_set_str(d, "__package__", dot ? new_str(S(name)->s, dot - S(name)->s) : intern(""));
    }
    dict_set(vm.modules, name, m);
    Obj *r = run_file(path, d);
    if (!r) {
        Obj *saved = vm.exc;
        vm.exc = NULL;
        dict_del(vm.modules, name);
        vm.exc = saved;
        return NULL;
    }
    // the module may have replaced itself in sys.modules
    Obj *final = dict_get(vm.modules, name);
    return final ? final : m;
}

// find name (the last part, short) in the directories of 'path' (a list)
static Obj *find_and_load(Obj *full, const char *shortname, Obj *path) {
    if (!path || !IS(path, list)) return NULL;
    for (int64_t i = 0; i < L(path)->n; i++) {
        Obj *dir = L(path)->items[i];
        if (!IS(dir, str)) continue;
        const char *ds = S(dir)->len ? S(dir)->s : ".";
        size_t n = strlen(ds) + strlen(shortname) + 32;
        char *p = xmalloc(n);
        snprintf(p, n, "%s/%s", ds, shortname);
        if (file_kind(p) == 2) {
            char *init = xmalloc(n + 16);
            snprintf(init, n + 16, "%s/__init__.py", p);
            if (file_kind(init) == 1) {
                Obj *r = run_module_file(full, init, 1, p);
                free(init);
                free(p);
                return r ? r : (Obj *)-1;
            }
            free(init);
        }
        snprintf(p, n, "%s/%s.py", ds, shortname);
        if (file_kind(p) == 1) {
            Obj *r = run_module_file(full, p, 0, NULL);
            free(p);
            return r ? r : (Obj *)-1;
        }
        free(p);
    }
    return NULL;
}

static Obj *not_found(Obj *name) {
    Obj *e = new_exception(ModuleNotFoundError, new_strf("No module named '%s'", S(name)->s));
    dict_set_str(((InstanceObj *)e)->dict, "name", name);
    return raise_obj(e);
}

Obj *builtin_module(Obj *name) {
    Obj *m = dict_get(vm.modules, name);
    return m;
}

// import one dotted name, its parents first; returns the module
static Obj *import_one(Obj *full) {
    Obj *m = dict_get(vm.modules, full);
    if (m) return m;
    const char *s = S(full)->s;
    const char *dot = strrchr(s, '.');
    Obj *path = vm.path;
    Obj *parent = NULL;
    const char *shortname = s;
    if (dot) {
        parent = import_one(new_str(s, dot - s));
        if (!parent) return NULL;
        // importing the parent may have imported this one
        m = dict_get(vm.modules, full);
        if (m) return m;
        path = getattr_opt(parent, N(__path__));
        if (vm.exc) clear_exc();
        if (!path) {
            // a module that isn't a package but has a module attribute (os.path)
            Obj *sub = getattr_opt(parent, intern(dot + 1));
            if (vm.exc) clear_exc();
            if (sub && IS(sub, module)) {
                dict_set(vm.modules, full, sub);
                return sub;
            }
            return not_found(full);
        }
        shortname = dot + 1;
    }
    m = find_and_load(full, shortname, path);
    if (m == (Obj *)-1) return NULL;
    if (!m) return not_found(full);
    if (parent && IS(parent, module)) dict_set(mdict(parent), intern(shortname), m);
    return m;
}

Obj *import_module(Obj *name, Obj *globals, Obj *fromlist, int level) {
    Obj *full = name;
    if (level > 0) {
        Obj *pkg = globals ? dict_get_str(globals, "__package__") : NULL;
        if (!pkg || pkg == None || !S(pkg)->len) {
            Obj *mn = globals ? dict_get_str(globals, "__name__") : NULL;
            if (mn && IS(mn, str)) {
                if (globals && dict_get_str(globals, "__path__")) pkg = mn;
                else {
                    const char *d = strrchr(S(mn)->s, '.');
                    pkg = d ? new_str(S(mn)->s, d - S(mn)->s) : NULL;
                }
            }
        }
        if (!pkg || !IS(pkg, str) || !S(pkg)->len)
            return raise(ImportError, "attempted relative import with no known parent package");
        const char *ps = S(pkg)->s;
        int64_t plen = S(pkg)->len;
        for (int i = 1; i < level; i++) {
            while (plen > 0 && ps[plen - 1] != '.') plen--;
            if (plen == 0) return raise(ImportError, "attempted relative import beyond top-level package");
            plen--;
        }
        Obj *base = new_str(ps, plen);
        full = S(name)->len ? new_strf("%s.%s", S(base)->s, S(name)->s) : base;
    }
    if (!S(full)->len) return raise(ValueError, "Empty module name");
    full = intern_str(full);
    Obj *m = import_one(full);
    if (!m) return NULL;
    if (!fromlist || fromlist == None) {
        if (level > 0) return m;
        // "import a.b.c" binds a
        const char *dot = strchr(S(full)->s, '.');
        if (!dot) return m;
        return dict_get(vm.modules, intern_str(new_str(S(full)->s, dot - S(full)->s)));
    }
    // from a import b: b may be a submodule
    Obj *path = getattr_opt(m, N(__path__));
    if (vm.exc) clear_exc();
    if (path && IS(fromlist, tuple)) {
        for (int64_t i = 0; i < T(fromlist)->n; i++) {
            Obj *n = T(fromlist)->items[i];
            if (!IS(n, str) || str_eqz(n, "*")) continue;
            if (dict_get(mdict(m), n)) continue;
            Obj *sub = import_one(intern_str(new_strf("%s.%s", S(full)->s, S(n)->s)));
            if (!sub) {
                if (exc_is(ModuleNotFoundError)) clear_exc();
                else return NULL;
            }
        }
    }
    return m;
}

Obj *module_add(const char *name) { return module_new(name); }

void modules_init(void) {
    Obj *bm = module_new("builtins");
    ((ModuleObj *)bm)->dict = vm.builtins;
    sys_init();
    math_init();
    time_init();
    os_init();
    random_init();
    Obj *g = mdict(module_new("gc"));
    add_func(g, "collect", gc_collect_f);
    add_func(g, "enable", gc_noop);
    add_func(g, "disable", gc_noop);
}
