// Arithmetic, comparison and logic operators, math functions and summaries.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <float.h>
#include "r.h"

enum { A_ADD, A_SUB, A_MUL, A_DIV, A_POW, A_MOD, A_IDIV };
enum { C_EQ, C_NE, C_LT, C_GT, C_LE, C_GE };

static const char *arith_names[] = {"+", "-", "*", "/", "^", "%%", "%/%"};

static double r_fmod(double x, double y) {
    if (y == 0) return NAN;
    double q = x / y;
    if (fabs(q) * DBL_EPSILON > 1 && isfinite(q)) return 0;
    double tmp = x - floor(q) * y;
    return tmp - floor(tmp / y) * y;
}

static double r_pow(double x, double y) {
    if (x == 1. || y == 0.) return 1.;
    if (r_isna(x) || r_isna(y)) return R_NaReal;
    if (x == 0.) {
        if (y > 0.) return 0.;
        else if (y < 0) return INFINITY;
        else return y;
    }
    if (isfinite(x) && isfinite(y)) {
        if (y == 2.0) return x * x;
        return pow(x, y);
    }
    if (isnan(x) || isnan(y)) return x + y;
    if (!isfinite(x)) {
        if (x > 0) return (y < 0.) ? 0. : INFINITY;
        else {
            if (isfinite(y) && y == floor(y)) return (y < 0.) ? 0. : (r_fmod(y, 2.) != 0 ? x : -x);
        }
    }
    if (!isfinite(y)) {
        if (x >= 0) {
            if (y > 0) return (x >= 1) ? INFINITY : 0.;
            else return (x < 1) ? INFINITY : 0.;
        }
    }
    return NAN;
}

static void arith_attrs(Obj *r, Obj *x, Obj *y, int64_t n) {
    // attributes of both, the first argument's win; names from the one of the result's length
    if (y->attr && LEN(y) == n) {
        Obj *a = y->attr;
        for (int64_t i = 0; i + 1 < LEN(a); i += 2) setattr(r, OBJS(a)[i], OBJS(a)[i + 1]);
    }
    if (x->attr && LEN(x) == n) {
        Obj *a = x->attr;
        for (int64_t i = 0; i + 1 < LEN(a); i += 2) setattr(r, OBJS(a)[i], OBJS(a)[i + 1]);
    } else if (x->attr) {
        Obj *a = x->attr;
        for (int64_t i = 0; i + 1 < LEN(a); i += 2)
            if (OBJS(a)[i] != S_names && OBJS(a)[i] != S_dim && OBJS(a)[i] != S_dimnames) setattr(r, OBJS(a)[i], OBJS(a)[i + 1]);
    }
}

static void check_lengths(int64_t nx, int64_t ny, Obj *call) {
    if (nx > 0 && ny > 0) {
        int64_t a = nx > ny ? nx : ny, b = nx > ny ? ny : nx;
        if (a % b) rwarning(call, "longer object length is not a multiple of shorter object length");
    }
}

static int numericish(Obj *x) { return x->type == T_LGL || x->type == T_INT || x->type == T_DBL || x->type == T_NULL; }

Obj *arith_op(int op, Obj *x, Obj *y, Obj *call) {
    if (!numericish(x) || !numericish(y)) rerror(call, "non-numeric argument to binary operator");
    if (inherits(x, "factor") || inherits(y, "factor")) {
        rwarning(call, "'%s' not meaningful for factors", arith_names[op]);
        Obj *r = alloc_vec(T_LGL, LEN(x) > LEN(y) ? LEN(x) : LEN(y));
        for (int64_t i = 0; i < LEN(r); i++) LGLS(r)[i] = NA_LGL;
        return r;
    }
    int64_t nx = LEN(x), ny = LEN(y);
    int64_t n = nx == 0 || ny == 0 ? 0 : nx > ny ? nx : ny;
    check_lengths(nx, ny, call);
    int dbl = x->type == T_DBL || y->type == T_DBL || op == A_DIV || op == A_POW;
    Obj *r;
    if (dbl) {
        r = alloc_vec(T_DBL, n);
        double *rv = DBLS(r);
        for (int64_t i = 0; i < n; i++) {
            int64_t ix = i % nx, iy = i % ny;
            double a = x->type == T_DBL ? DBLS(x)[ix] : (INTS(x)[ix] == NA_INT ? R_NaReal : INTS(x)[ix]);
            double b = y->type == T_DBL ? DBLS(y)[iy] : (INTS(y)[iy] == NA_INT ? R_NaReal : INTS(y)[iy]);
            double v;
            switch (op) {
            case A_ADD: v = a + b; break;
            case A_SUB: v = a - b; break;
            case A_MUL: v = a * b; break;
            case A_DIV: v = a / b; break;
            case A_POW: v = r_pow(a, b); break;
            case A_MOD: v = r_fmod(a, b); break;
            default: v = floor(a / b); break;
            }
            if (r_isna(a) || r_isna(b)) { if (!(op == A_POW && (a == 1 || b == 0))) v = R_NaReal; }
            rv[i] = v;
        }
    } else {
        r = alloc_vec(T_INT, n);
        int *rv = INTS(r);
        int ovf = 0;
        for (int64_t i = 0; i < n; i++) {
            int a = INTS(x)[i % nx], b = INTS(y)[i % ny];
            if (a == NA_INT || b == NA_INT) { rv[i] = NA_INT; continue; }
            int64_t v;
            switch (op) {
            case A_ADD: v = (int64_t)a + b; break;
            case A_SUB: v = (int64_t)a - b; break;
            case A_MUL: v = (int64_t)a * b; break;
            case A_MOD:
                if (b == 0) { rv[i] = NA_INT; continue; }
                v = a % b;
                if (v && ((v < 0) != (b < 0))) v += b;
                break;
            default:
                if (b == 0) { rv[i] = NA_INT; continue; }
                v = (int64_t)floor((double)a / (double)b);
                break;
            }
            if (v > INT32_MAX || v <= INT32_MIN) { rv[i] = NA_INT; ovf = 1; }
            else rv[i] = (int)v;
        }
        if (ovf) rwarning(call, "NAs produced by integer overflow");
    }
    if (x->attr || y->attr) { protect(r); arith_attrs(r, x, y, n); unprotect(1); }
    return r;
}

static Obj *unary_minus(Obj *x, Obj *call) {
    if (!numericish(x)) rerror(call, "invalid argument to unary operator");
    int64_t n = LEN(x);
    Obj *r;
    if (x->type == T_DBL) {
        r = alloc_vec(T_DBL, n);
        for (int64_t i = 0; i < n; i++) DBLS(r)[i] = -DBLS(x)[i];
    } else {
        r = alloc_vec(T_INT, n);
        for (int64_t i = 0; i < n; i++) INTS(r)[i] = INTS(x)[i] == NA_INT ? NA_INT : -INTS(x)[i];
    }
    copy_attrs(r, x);
    return r;
}

static int str_cmp(Obj *a, Obj *b) { return strcmp(CS(a), CS(b)); }

static Obj *factor_labels(Obj *x) {
    if (!inherits(x, "factor")) return x;
    return coerce_vec(x, T_STR);
}

Obj *compare_op(int op, Obj *x, Obj *y, Obj *call) {
    x = factor_labels(x);
    protect(x);
    y = factor_labels(y);
    protect(y);
    if (x->type == T_SYM) x = mk_str(x->sym.name);
    if (y->type == T_SYM) y = mk_str(y->sym.name);
    if ((!is_atomic(x) && x->type != T_NULL) || (!is_atomic(y) && y->type != T_NULL)) {
        if (x->type == T_LIST || y->type == T_LIST) {
            // lists of length-1 atomics compare elementwise
        }
        rerror(call, "comparison (%s) is possible only for atomic and list types", (const char *[]){"==", "!=", "<", ">", "<=", ">="}[op]);
    }
    int64_t nx = LEN(x), ny = LEN(y);
    int64_t n = nx == 0 || ny == 0 ? 0 : nx > ny ? nx : ny;
    check_lengths(nx, ny, call);
    Obj *r = alloc_vec(T_LGL, n);
    protect(r);
    if (x->type == T_STR || y->type == T_STR) {
        Obj *a = as_char_vec(x);
        protect(a);
        Obj *b = as_char_vec(y);
        protect(b);
        for (int64_t i = 0; i < n; i++) {
            Obj *p = OBJS(a)[i % nx], *q = OBJS(b)[i % ny];
            if (p == R_NaString || q == R_NaString) { LGLS(r)[i] = NA_LGL; continue; }
            int c = str_cmp(p, q);
            int v;
            switch (op) {
            case C_EQ: v = c == 0; break;
            case C_NE: v = c != 0; break;
            case C_LT: v = c < 0; break;
            case C_GT: v = c > 0; break;
            case C_LE: v = c <= 0; break;
            default: v = c >= 0; break;
            }
            LGLS(r)[i] = v;
        }
        unprotect(2);
    } else if (x->type == T_DBL || y->type == T_DBL) {
        for (int64_t i = 0; i < n; i++) {
            int64_t ix = i % nx, iy = i % ny;
            double a = x->type == T_DBL ? DBLS(x)[ix] : (INTS(x)[ix] == NA_INT ? NAN : INTS(x)[ix]);
            double b = y->type == T_DBL ? DBLS(y)[iy] : (INTS(y)[iy] == NA_INT ? NAN : INTS(y)[iy]);
            if (isnan(a) || isnan(b)) { LGLS(r)[i] = NA_LGL; continue; }
            int v;
            switch (op) {
            case C_EQ: v = a == b; break;
            case C_NE: v = a != b; break;
            case C_LT: v = a < b; break;
            case C_GT: v = a > b; break;
            case C_LE: v = a <= b; break;
            default: v = a >= b; break;
            }
            LGLS(r)[i] = v;
        }
    } else {
        for (int64_t i = 0; i < n; i++) {
            int a = INTS(x)[i % nx], b = INTS(y)[i % ny];
            if (a == NA_INT || b == NA_INT) { LGLS(r)[i] = NA_LGL; continue; }
            int v;
            switch (op) {
            case C_EQ: v = a == b; break;
            case C_NE: v = a != b; break;
            case C_LT: v = a < b; break;
            case C_GT: v = a > b; break;
            case C_LE: v = a <= b; break;
            default: v = a >= b; break;
            }
            LGLS(r)[i] = v;
        }
    }
    // names and dims
    Obj *src = LEN(x) == n ? x : y;
    Obj *nm = getattr(src, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    Obj *dim = getattr(x, S_dim);
    if (dim == R_Nil) dim = getattr(y, S_dim);
    if (dim != R_Nil) {
        setattr(r, S_dim, dim);
        Obj *dn = getattr(x, S_dimnames);
        if (dn == R_Nil) dn = getattr(y, S_dimnames);
        if (dn != R_Nil) setattr(r, S_dimnames, dn);
    }
    unprotect(3);
    return r;
}

static Obj *logic_op(int and, Obj *x, Obj *y, Obj *call) {
    if (!(is_atomic(x) || x->type == T_NULL) || !(is_atomic(y) || y->type == T_NULL) || x->type == T_STR || y->type == T_STR)
        rerror(call, "operations are possible only for numeric, logical or complex types");
    int64_t nx = LEN(x), ny = LEN(y);
    int64_t n = nx == 0 || ny == 0 ? 0 : nx > ny ? nx : ny;
    check_lengths(nx, ny, call);
    Obj *a = coerce_vec(x, T_LGL);
    protect(a);
    Obj *b = coerce_vec(y, T_LGL);
    protect(b);
    Obj *r = alloc_vec(T_LGL, n);
    for (int64_t i = 0; i < n; i++) {
        int p = LGLS(a)[i % nx], q = LGLS(b)[i % ny];
        int v;
        if (and) v = p == 0 || q == 0 ? 0 : (p == NA_LGL || q == NA_LGL) ? NA_LGL : 1;
        else v = p == 1 || q == 1 ? 1 : (p == NA_LGL || q == NA_LGL) ? NA_LGL : 0;
        LGLS(r)[i] = v;
    }
    protect(r);
    Obj *src = LEN(x) == n ? x : y;
    Obj *nm = getattr(src, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    Obj *dim = getattr(src, S_dim);
    if (dim != R_Nil) setattr(r, S_dim, dim);
    unprotect(3);
    return r;
}

// --- builtins for the operators ---
#define ARITH_BI(name, op)                                                                  \
    static Obj *name(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {              \
        if (argc == 2) return arith_op(op, argv[0], argv[1], call);                         \
        if (argc == 1 && op == A_SUB) return unary_minus(argv[0], call);                    \
        if (argc == 1 && op == A_ADD) {                                                     \
            if (!numericish(argv[0])) rerror(call, "invalid argument to unary operator");   \
            return argv[0];                                                                 \
        }                                                                                   \
        rerror(call, "operator needs two arguments");                                       \
    }
ARITH_BI(bi_add, A_ADD)
ARITH_BI(bi_sub, A_SUB)
ARITH_BI(bi_mul, A_MUL)
ARITH_BI(bi_div, A_DIV)
ARITH_BI(bi_pow, A_POW)
ARITH_BI(bi_mod, A_MOD)
ARITH_BI(bi_idiv, A_IDIV)

#define CMP_BI(name, op)                                                                    \
    static Obj *name(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {              \
        if (argc != 2) rerror(call, "operator needs two arguments");                        \
        return compare_op(op, argv[0], argv[1], call);                                      \
    }
CMP_BI(bi_eq, C_EQ)
CMP_BI(bi_ne, C_NE)
CMP_BI(bi_lt, C_LT)
CMP_BI(bi_gt, C_GT)
CMP_BI(bi_le, C_LE)
CMP_BI(bi_ge, C_GE)

static Obj *bi_and(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc != 2) rerror(call, "operator needs two arguments");
    return logic_op(1, argv[0], argv[1], call);
}
static Obj *bi_or(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc != 2) rerror(call, "operator needs two arguments");
    return logic_op(0, argv[0], argv[1], call);
}
static Obj *bi_not(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc != 1) rerror(call, "operator needs one argument");
    Obj *x = argv[0];
    if (!(is_atomic(x) || x->type == T_NULL) || x->type == T_STR) rerror(call, "invalid argument type");
    Obj *a = coerce_vec(x, T_LGL);
    protect(a);
    Obj *r = alloc_vec(T_LGL, LEN(a));
    for (int64_t i = 0; i < LEN(a); i++) LGLS(r)[i] = LGLS(a)[i] == NA_LGL ? NA_LGL : !LGLS(a)[i];
    protect(r);
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil) { setattr(r, S_dim, dim); setattr(r, S_dimnames, getattr(x, S_dimnames)); }
    unprotect(2);
    return r;
}
static Obj *bi_xor(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    if (argc != 2) rerror(call, "xor needs two arguments");
    Obj *a = logic_op(0, argv[0], argv[1], call);
    protect(a);
    Obj *b = logic_op(1, argv[0], argv[1], call);
    for (int64_t i = 0; i < LEN(a); i++) {
        int p = LGLS(a)[i], q = LGLS(b)[i];
        LGLS(a)[i] = p == NA_LGL || q == NA_LGL ? NA_LGL : p && !q;
    }
    unprotect(1);
    return a;
}
static Obj *bi_isTRUE(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *x = argv[0];
    return mk_lgl(x->type == T_LGL && LEN(x) == 1 && LGLS(x)[0] == 1);
}
static Obj *bi_isFALSE(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *x = argv[0];
    return mk_lgl(x->type == T_LGL && LEN(x) == 1 && LGLS(x)[0] == 0);
}

// --- math ---
static int nan_warn;
static Obj *math1(Obj *x, double (*f)(double), Obj *call) {
    if (!numericish(x) || inherits(x, "factor")) rerror(call, "non-numeric argument to mathematical function");
    int64_t n = LEN(x);
    Obj *r = alloc_vec(T_DBL, n);
    nan_warn = 0;
    for (int64_t i = 0; i < n; i++) {
        double a = x->type == T_DBL ? DBLS(x)[i] : (INTS(x)[i] == NA_INT ? R_NaReal : INTS(x)[i]);
        if (r_isna(a)) { DBLS(r)[i] = R_NaReal; continue; }
        double v = f(a);
        if (isnan(v) && !isnan(a)) nan_warn = 1;
        DBLS(r)[i] = v;
    }
    copy_attrs(r, x);
    if (nan_warn) rwarning(call, "NaNs produced");
    return r;
}

static double d_sign(double x) { return isnan(x) ? x : x > 0 ? 1 : x < 0 ? -1 : 0; }
static double d_gamma(double x) { return r_gammafn(x); }
static double d_lgamma(double x) { return r_lgammafn(x); }
static double d_digamma(double x) {
    double r = 0;
    while (x < 6) { r -= 1 / x; x += 1; }
    double f = 1 / (x * x);
    return r + log(x) - 0.5 / x - f * (1.0 / 12 - f * (1.0 / 120 - f * (1.0 / 252 - f * (1.0 / 240 - f / 132))));
}
static double d_log(double x) { return log(x); }

#define MATH_BI(name, f)                                                                    \
    static Obj *name(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {              \
        if (argc < 1) rerror(call, "0 arguments passed to '%s' which requires 1", #f);      \
        return math1(argv[0], f, call);                                                     \
    }
MATH_BI(bi_sqrt, sqrt)
MATH_BI(bi_exp, exp)
MATH_BI(bi_expm1, r_expm1)
MATH_BI(bi_log1p, log1p)
MATH_BI(bi_log2, log2)
MATH_BI(bi_log10, log10)
MATH_BI(bi_sin, r_sin)
MATH_BI(bi_cos, r_cos)
MATH_BI(bi_tan, r_tan)
MATH_BI(bi_asin, asin)
MATH_BI(bi_acos, acos)
MATH_BI(bi_atan, atan)
MATH_BI(bi_sinh, r_sinh)
MATH_BI(bi_cosh, r_cosh)
MATH_BI(bi_tanh, r_tanh)
MATH_BI(bi_gamma, d_gamma)
MATH_BI(bi_lgamma, d_lgamma)
MATH_BI(bi_digamma, d_digamma)

static Obj *bi_log(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    const char *f[] = {"x", "base"};
    Obj *a[2];
    match_args(call, argc, argv, names, f, ARRLEN(f), a);
    if (!a[0]) rerror(call, "argument \"x\" is missing, with no default");
    Obj *r = math1(a[0], d_log, call);
    if (a[1]) {
        double b = log(as_dbl1(a[1]));
        for (int64_t i = 0; i < LEN(r); i++) DBLS(r)[i] /= b;
    }
    return r;
}

static Obj *int_or_dbl_map(Obj *x, double (*f)(double), Obj *call, int keep_int) {
    if (!numericish(x)) rerror(call, "non-numeric argument to mathematical function");
    if (keep_int && (x->type == T_INT || x->type == T_LGL)) {
        Obj *r = alloc_vec(T_INT, LEN(x));
        for (int64_t i = 0; i < LEN(x); i++) INTS(r)[i] = INTS(x)[i] == NA_INT ? NA_INT : (int)f(INTS(x)[i]);
        copy_attrs(r, x);
        return r;
    }
    return math1(x, f, call);
}
static Obj *bi_abs(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return int_or_dbl_map(argv[0], fabs, call, 1); }
static Obj *bi_floor(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return math1(argv[0], floor, call); }
static Obj *bi_ceiling(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return math1(argv[0], ceil, call); }
static Obj *bi_trunc(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return math1(argv[0], trunc, call); }
static Obj *bi_sign(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return math1(argv[0], d_sign, call); }

static double nearbyint_d(double x) {
    double f = floor(x), d = x - f;
    if (d > 0.5) return f + 1;
    if (d < 0.5) return f;
    return fmod(f, 2) == 0 ? f : f + 1;
}

double r_round(double x, int digits) {
    if (isnan(x) || isinf(x)) return x;
    if (digits > 308) return x;
    if (digits == 0) return nearbyint_d(x);
    if (digits < -308) return 0;
    double sgn = 1;
    if (x < 0) { sgn = -1; x = -x; }
    if (digits > 0 && (double)digits + (log10(x) + 1) > 15) return sgn * x;
    double p10 = pow(10, digits);
    double xp = x * p10;
    double lo = floor(xp), hi = ceil(xp);
    double x1 = lo / p10, x2 = hi / p10;
    if (digits < 0) { x1 = lo / p10; x2 = hi / p10; }
    double d1 = x - x1, d2 = x2 - x;
    double r;
    if (d1 < d2) r = x1;
    else if (d2 < d1) r = x2;
    else r = fmod(lo, 2) == 0 ? x1 : x2;
    return sgn * r;
}

double r_signif(double x, int digits) {
    if (isnan(x) || isinf(x) || x == 0) return x;
    if (digits < 1) digits = 1;
    if (digits > 22) return x;
    char buf[64];
    snprintf(buf, sizeof buf, "%.*e", digits - 1, x);
    return strtod(buf, NULL);
}

static Obj *bi_round(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    const char *f[] = {"x", "digits"};
    Obj *a[2];
    match_args(call, argc, argv, names, f, ARRLEN(f), a);
    Obj *x = a[0];
    int d = a[1] ? as_int1(a[1]) : 0;
    if (!numericish(x)) rerror(call, "non-numeric argument to mathematical function");
    if (x->type != T_DBL) return x;
    Obj *r = alloc_vec(T_DBL, LEN(x));
    for (int64_t i = 0; i < LEN(x); i++) DBLS(r)[i] = r_isna(DBLS(x)[i]) ? R_NaReal : r_round(DBLS(x)[i], d);
    copy_attrs(r, x);
    return r;
}
static Obj *bi_signif(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    const char *f[] = {"x", "digits"};
    Obj *a[2];
    match_args(call, argc, argv, names, f, ARRLEN(f), a);
    Obj *x = a[0];
    int d = a[1] ? as_int1(a[1]) : 6;
    if (!numericish(x)) rerror(call, "non-numeric argument to mathematical function");
    if (x->type != T_DBL) return x;
    Obj *r = alloc_vec(T_DBL, LEN(x));
    for (int64_t i = 0; i < LEN(x); i++) DBLS(r)[i] = r_isna(DBLS(x)[i]) ? R_NaReal : r_signif(DBLS(x)[i], d);
    copy_attrs(r, x);
    return r;
}

static Obj *bi_atan2(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *y = coerce_vec(argv[0], T_DBL);
    protect(y);
    Obj *x = coerce_vec(argv[1], T_DBL);
    protect(x);
    int64_t n = LEN(x) > LEN(y) ? LEN(x) : LEN(y);
    if (!LEN(x) || !LEN(y)) n = 0;
    Obj *r = alloc_vec(T_DBL, n);
    for (int64_t i = 0; i < n; i++) DBLS(r)[i] = atan2(DBLS(y)[i % LEN(y)], DBLS(x)[i % LEN(x)]);
    unprotect(2);
    return r;
}

static double choose(double n, double k) {
    k = nearbyint_d(k);
    if (k < 0) return 0;
    if (k == 0) return 1;
    if (n == floor(n)) {
        if (n >= 0 && k > n) return 0;
        if (n >= 0 && k > n / 2) k = n - k;
        if (k < 30) {
            double r = n;
            for (int j = 2; j <= k; j++) r *= (n - j + 1) / j;
            return nearbyint_d(r);
        }
        return nearbyint_d(exp(r_lgammafn(n + 1) - r_lgammafn(k + 1) - r_lgammafn(n - k + 1)));
    }
    double r = n;
    for (int j = 2; j <= k; j++) r *= (n - j + 1) / j;
    return r;
}

static Obj *bi_choose(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *a = coerce_vec(argv[0], T_DBL);
    protect(a);
    Obj *b = coerce_vec(argv[1], T_DBL);
    protect(b);
    int64_t n = LEN(a) > LEN(b) ? LEN(a) : LEN(b);
    Obj *r = alloc_vec(T_DBL, n);
    for (int64_t i = 0; i < n; i++) DBLS(r)[i] = choose(DBLS(a)[i % LEN(a)], DBLS(b)[i % LEN(b)]);
    unprotect(2);
    return r;
}
static double factorial(double x) { return x < 0 ? NAN : x <= 170 && x == floor(x) ? nearbyint_d(r_gammafn(x + 1)) : r_gammafn(x + 1); }
MATH_BI(bi_factorial, factorial)

// cumulative
static Obj *cum(Obj *x, int kind, Obj *call) {
    int64_t n = LEN(x);
    if (x->type == T_INT || x->type == T_LGL) {
        if (kind == 1) {
            Obj *d = coerce_vec(x, T_DBL);
            protect(d);
            Obj *r = cum(d, kind, call);
            unprotect(1);
            return r;
        }
        Obj *r = alloc_vec(T_INT, n);
        int64_t acc = 0;
        int na = 0;
        for (int64_t i = 0; i < n; i++) {
            int v = INTS(x)[i];
            if (na || v == NA_INT) { na = 1; INTS(r)[i] = NA_INT; continue; }
            if (i == 0) acc = v;
            else if (kind == 0) acc += v;
            else if (kind == 2) acc = v > acc ? v : acc;
            else acc = v < acc ? v : acc;
            if (acc > INT32_MAX || acc < -INT32_MAX) { rwarning(call, "integer overflow in 'cumsum'; use 'cumsum(as.numeric(.))'"); na = 1; INTS(r)[i] = NA_INT; continue; }
            INTS(r)[i] = (int)acc;
        }
        Obj *nm = getattr(x, S_names);
        if (nm != R_Nil) setattr(r, S_names, nm);
        return r;
    }
    if (x->type != T_DBL) {
        Obj *d = coerce_vec(x, T_DBL);
        protect(d);
        Obj *r = cum(d, kind, call);
        unprotect(1);
        return r;
    }
    Obj *r = alloc_vec(T_DBL, n);
    long double acc = 0;
    int na = 0;
    for (int64_t i = 0; i < n; i++) {
        double v = DBLS(x)[i];
        if (na) { DBLS(r)[i] = R_NaReal; continue; }
        if (isnan(v) && kind >= 2) { na = 1; DBLS(r)[i] = v; continue; }
        if (i == 0) acc = v;
        else if (kind == 0) acc += v;
        else if (kind == 1) acc *= v;
        else if (kind == 2) acc = v > acc ? v : acc;
        else acc = v < acc ? v : acc;
        DBLS(r)[i] = (double)acc;
    }
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    return r;
}
static Obj *bi_cumsum(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return cum(argv[0], 0, call); }
static Obj *bi_cumprod(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return cum(argv[0], 1, call); }
static Obj *bi_cummax(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return cum(argv[0], 2, call); }
static Obj *bi_cummin(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return cum(argv[0], 3, call); }

// --- summaries: sum, prod, max, min, range, all, any ---
static int take_narm(int *argc, Obj **argv, Obj **names, Obj **vals) {
    int narm = 0, k = 0;
    for (int i = 0; i < *argc; i++) {
        if (names && names[i] && !strcmp(names[i]->sym.name, "na.rm")) { narm = as_lgl1(argv[i]) == 1; continue; }
        vals[k++] = argv[i];
    }
    *argc = k;
    return narm;
}

static Obj *bi_sum(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *v[argc ? argc : 1];
    int narm = take_narm(&argc, argv, names, v);
    int isdbl = 0;
    for (int i = 0; i < argc; i++) {
        if (!numericish(v[i]) || inherits(v[i], "factor")) rerror(call, "invalid 'type' (%s) of argument", type_name(v[i]));
        if (v[i]->type == T_DBL) isdbl = 1;
    }
    if (isdbl) {
        long double s = 0;
        for (int i = 0; i < argc; i++) {
            Obj *x = v[i];
            for (int64_t k = 0; k < LEN(x); k++) {
                double d = x->type == T_DBL ? DBLS(x)[k] : (INTS(x)[k] == NA_INT ? R_NaReal : INTS(x)[k]);
                if (narm && isnan(d)) continue;
                s += d;
            }
        }
        return mk_dbl((double)s);
    }
    int64_t s = 0;
    for (int i = 0; i < argc; i++) {
        Obj *x = v[i];
        for (int64_t k = 0; k < LEN(x); k++) {
            int d = INTS(x)[k];
            if (d == NA_INT) { if (narm) continue; return mk_int(NA_INT); }
            s += d;
        }
    }
    if (s > INT32_MAX || s < -INT32_MAX) {
        rwarning(call, "integer overflow - use sum(as.numeric(.))");
        return mk_int(NA_INT);
    }
    return mk_int((int)s);
}

static Obj *bi_prod(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *v[argc ? argc : 1];
    int narm = take_narm(&argc, argv, names, v);
    long double s = 1;
    for (int i = 0; i < argc; i++) {
        Obj *x = v[i];
        if (!numericish(x)) rerror(call, "invalid 'type' (%s) of argument", type_name(x));
        for (int64_t k = 0; k < LEN(x); k++) {
            double d = x->type == T_DBL ? DBLS(x)[k] : (INTS(x)[k] == NA_INT ? R_NaReal : INTS(x)[k]);
            if (narm && isnan(d)) continue;
            s *= d;
        }
    }
    return mk_dbl((double)s);
}

static Obj *minmax(Obj *call, int argc, Obj **argv, Obj **names, int ismax) {
    Obj *v[argc ? argc : 1];
    int narm = take_narm(&argc, argv, names, v);
    Type t = T_NULL;
    for (int i = 0; i < argc; i++) {
        Obj *x = v[i];
        if (inherits(x, "factor")) {
            if (!inherits(x, "ordered")) rerror(call, "'%s' not meaningful for factors", ismax ? "max" : "min");
        }
        if (!(is_atomic(x) || x->type == T_NULL)) rerror(call, "invalid 'type' (%s) of argument", type_name(x));
        t = higher_type(t, x->type);
    }
    if (t == T_STR) {
        Obj *best = NULL;
        for (int i = 0; i < argc; i++) {
            Obj *x = as_char_vec(v[i]);
            for (int64_t k = 0; k < LEN(x); k++) {
                Obj *c = OBJS(x)[k];
                if (c == R_NaString) { if (narm) continue; return mk_strobj(R_NaString); }
                if (!best || (ismax ? strcmp(CS(c), CS(best)) > 0 : strcmp(CS(c), CS(best)) < 0)) best = c;
            }
        }
        if (!best) rerror(call, "no non-missing arguments to %s; returning %s", ismax ? "max" : "min", ismax ? "-Inf" : "Inf");
        return mk_strobj(best);
    }
    if (t == T_INT || t == T_LGL) {
        int found = 0, best = 0;
        for (int i = 0; i < argc; i++) {
            Obj *x = v[i];
            for (int64_t k = 0; k < LEN(x); k++) {
                int d = INTS(x)[k];
                if (d == NA_INT) { if (narm) continue; return mk_int(NA_INT); }
                if (!found || (ismax ? d > best : d < best)) best = d;
                found = 1;
            }
        }
        if (found) return mk_int(best);
    }
    double best = ismax ? -INFINITY : INFINITY;
    int found = 0, nan = 0;
    for (int i = 0; i < argc; i++) {
        Obj *x = v[i];
        for (int64_t k = 0; k < LEN(x); k++) {
            double d = x->type == T_DBL ? DBLS(x)[k] : (INTS(x)[k] == NA_INT ? R_NaReal : INTS(x)[k]);
            if (isnan(d)) {
                if (narm) continue;
                if (r_isna(d)) return mk_dbl(R_NaReal);
                nan = 1;
                continue;
            }
            if (ismax ? d > best : d < best) best = d;
            found = 1;
        }
    }
    if (nan) return mk_dbl(NAN);
    if (!found) rwarning(call, "no non-missing arguments to %s; returning %s", ismax ? "max" : "min", ismax ? "-Inf" : "Inf");
    return mk_dbl(best);
}
static Obj *bi_max(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return minmax(call, argc, argv, names, 1); }
static Obj *bi_min(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return minmax(call, argc, argv, names, 0); }
static Obj *bi_range(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    Obj *a = minmax(call, argc, argv, names, 0);
    protect(a);
    Obj *b = minmax(call, argc, argv, names, 1);
    protect(b);
    Obj *av[2] = {a, b};
    Obj *r = do_c(2, av, NULL, call);
    unprotect(2);
    return r;
}

static Obj *allany(Obj *call, int argc, Obj **argv, Obj **names, int isall) {
    Obj *v[argc ? argc : 1];
    int narm = take_narm(&argc, argv, names, v);
    int na = 0;
    for (int i = 0; i < argc; i++) {
        Obj *x = v[i];
        if (x->type == T_STR || x->type == T_LIST) rerror(call, "invalid 'type' (%s) of argument", type_name(x));
        if (x->type == T_DBL) rwarning(call, "coercing argument of type 'double' to logical");
        Obj *l = coerce_vec(x, T_LGL);
        for (int64_t k = 0; k < LEN(l); k++) {
            int b = LGLS(l)[k];
            if (b == NA_LGL) { if (!narm) na = 1; continue; }
            if (isall && !b) return mk_lgl(0);
            if (!isall && b) return mk_lgl(1);
        }
    }
    if (na) return mk_lgl(NA_LGL);
    return mk_lgl(isall);
}
static Obj *bi_all(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return allany(call, argc, argv, names, 1); }
static Obj *bi_any(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return allany(call, argc, argv, names, 0); }

static Obj *pminmax(Obj *call, int argc, Obj **argv, Obj **names, int ismax) {
    Obj *v[argc ? argc : 1];
    int narm = take_narm(&argc, argv, names, v);
    if (argc == 0) rerror(call, "no arguments");
    int64_t n = 0;
    Type t = T_LGL;
    for (int i = 0; i < argc; i++) {
        if (LEN(v[i]) > n) n = LEN(v[i]);
        t = higher_type(t, v[i]->type);
    }
    for (int i = 0; i < argc; i++) if (LEN(v[i]) == 0) return alloc_vec(t, 0);
    Obj *r = alloc_vec(t == T_STR ? T_STR : t == T_DBL ? T_DBL : T_INT, n);
    protect(r);
    for (int64_t k = 0; k < n; k++) {
        if (r->type == T_DBL) {
            double best = NAN;
            int set = 0, na = 0;
            for (int i = 0; i < argc; i++) {
                Obj *x = v[i];
                int64_t j = k % LEN(x);
                double d = x->type == T_DBL ? DBLS(x)[j] : (INTS(x)[j] == NA_INT ? R_NaReal : INTS(x)[j]);
                if (isnan(d)) { na = 1; continue; }
                if (!set || (ismax ? d > best : d < best)) best = d;
                set = 1;
            }
            DBLS(r)[k] = na && !narm ? R_NaReal : set ? best : R_NaReal;
        } else if (r->type == T_INT) {
            int best = 0, set = 0, na = 0;
            for (int i = 0; i < argc; i++) {
                int d = INTS(v[i])[k % LEN(v[i])];
                if (d == NA_INT) { na = 1; continue; }
                if (!set || (ismax ? d > best : d < best)) best = d;
                set = 1;
            }
            INTS(r)[k] = na && !narm ? NA_INT : set ? best : NA_INT;
        } else {
            Obj *best = NULL;
            for (int i = 0; i < argc; i++) {
                Obj *c = elt_as_char(v[i], k % LEN(v[i]));
                if (c == R_NaString) continue;
                if (!best || (ismax ? strcmp(CS(c), CS(best)) > 0 : strcmp(CS(c), CS(best)) < 0)) best = c;
            }
            OBJS(r)[k] = best ? best : R_NaString;
        }
    }
    copy_attrs(r, v[0]);
    if (LEN(v[0]) != n) r->attr = NULL;
    unprotect(1);
    return r;
}
static Obj *bi_pmax(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return pminmax(call, argc, argv, names, 1); }
static Obj *bi_pmin(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) { return pminmax(call, argc, argv, names, 0); }

static Obj *bi_mean(Obj *call, int argc, Obj **argv, Obj **names, Obj *env) {
    const char *f[] = {"x", "trim", "na.rm", "..."};
    Obj *a[4];
    match_args(call, argc, argv, names, f, ARRLEN(f), a);
    Obj *x = a[0];
    if (!x) rerror(call, "argument \"x\" is missing, with no default");
    int narm = a[2] && as_lgl1(a[2]) == 1;
    if (!numericish(x) || inherits(x, "factor")) {
        rwarning(call, "argument is not numeric or logical: returning NA");
        return mk_dbl(R_NaReal);
    }
    int64_t n = 0;
    long double s = 0;
    for (int64_t i = 0; i < LEN(x); i++) {
        double d = x->type == T_DBL ? DBLS(x)[i] : (INTS(x)[i] == NA_INT ? R_NaReal : INTS(x)[i]);
        if (isnan(d)) { if (narm) continue; return mk_dbl(r_isna(d) ? R_NaReal : NAN); }
        s += d;
        n++;
    }
    if (n == 0) return mk_dbl(NAN);
    s /= n;
    if (x->type == T_DBL && isfinite((double)s)) {
        long double t = 0;
        for (int64_t i = 0; i < LEN(x); i++) {
            double d = DBLS(x)[i];
            if (isnan(d)) continue;
            t += d - s;
        }
        s += t / n;
    }
    return mk_dbl((double)s);
}

void arith_init(void) {
    def_builtin("+", bi_add, BI_EAGER);
    def_builtin("-", bi_sub, BI_EAGER);
    def_builtin("*", bi_mul, BI_EAGER);
    def_builtin("/", bi_div, BI_EAGER);
    def_builtin("^", bi_pow, BI_EAGER);
    def_builtin("%%", bi_mod, BI_EAGER);
    def_builtin("%/%", bi_idiv, BI_EAGER);
    def_builtin("==", bi_eq, BI_EAGER);
    def_builtin("!=", bi_ne, BI_EAGER);
    def_builtin("<", bi_lt, BI_EAGER);
    def_builtin(">", bi_gt, BI_EAGER);
    def_builtin("<=", bi_le, BI_EAGER);
    def_builtin(">=", bi_ge, BI_EAGER);
    def_builtin("&", bi_and, BI_EAGER);
    def_builtin("|", bi_or, BI_EAGER);
    def_builtin("!", bi_not, BI_EAGER);
    def_builtin("xor", bi_xor, BI_EAGER);
    def_builtin("isTRUE", bi_isTRUE, BI_EAGER);
    def_builtin("isFALSE", bi_isFALSE, BI_EAGER);
    def_builtin("sqrt", bi_sqrt, BI_EAGER);
    def_builtin("exp", bi_exp, BI_EAGER);
    def_builtin("expm1", bi_expm1, BI_EAGER);
    def_builtin("log1p", bi_log1p, BI_EAGER);
    def_builtin("log2", bi_log2, BI_EAGER);
    def_builtin("log10", bi_log10, BI_EAGER);
    def_builtin("log", bi_log, BI_EAGER);
    def_builtin("sin", bi_sin, BI_EAGER);
    def_builtin("cos", bi_cos, BI_EAGER);
    def_builtin("tan", bi_tan, BI_EAGER);
    def_builtin("asin", bi_asin, BI_EAGER);
    def_builtin("acos", bi_acos, BI_EAGER);
    def_builtin("atan", bi_atan, BI_EAGER);
    def_builtin("sinh", bi_sinh, BI_EAGER);
    def_builtin("cosh", bi_cosh, BI_EAGER);
    def_builtin("tanh", bi_tanh, BI_EAGER);
    def_builtin("atan2", bi_atan2, BI_EAGER);
    def_builtin("gamma", bi_gamma, BI_EAGER);
    def_builtin("lgamma", bi_lgamma, BI_EAGER);
    def_builtin("digamma", bi_digamma, BI_EAGER);
    def_builtin("factorial", bi_factorial, BI_EAGER);
    def_builtin("choose", bi_choose, BI_EAGER);
    def_builtin("abs", bi_abs, BI_EAGER);
    def_builtin("floor", bi_floor, BI_EAGER);
    def_builtin("ceiling", bi_ceiling, BI_EAGER);
    def_builtin("trunc", bi_trunc, BI_EAGER);
    def_builtin("sign", bi_sign, BI_EAGER);
    def_builtin("round", bi_round, BI_EAGER);
    def_builtin("signif", bi_signif, BI_EAGER);
    def_builtin("cumsum", bi_cumsum, BI_EAGER);
    def_builtin("cumprod", bi_cumprod, BI_EAGER);
    def_builtin("cummax", bi_cummax, BI_EAGER);
    def_builtin("cummin", bi_cummin, BI_EAGER);
    def_builtin("sum", bi_sum, BI_EAGER);
    def_builtin("prod", bi_prod, BI_EAGER);
    def_builtin("max", bi_max, BI_EAGER);
    def_builtin("min", bi_min, BI_EAGER);
    def_builtin("range", bi_range, BI_EAGER);
    def_builtin("all", bi_all, BI_EAGER);
    def_builtin("any", bi_any, BI_EAGER);
    def_builtin("pmax", bi_pmax, BI_EAGER);
    def_builtin("pmin", bi_pmin, BI_EAGER);
    def_builtin("mean", bi_mean, BI_EAGER | 16);
}
