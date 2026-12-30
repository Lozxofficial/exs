// Integer (fixnums and bignums), Float, Math.
#include "ruby.h"

VALUE cMathDomainError_placeholder(void);

// --- bignums: magnitude in 32-bit limbs, least significant first ---
static VALUE big_alloc(long n, int neg) {
    VALUE b = obj_alloc(T_BIGNUM, cInteger);
    RBIG(b)->d = xcalloc(n ? n : 1, sizeof(uint32_t));
    RBIG(b)->n = n;
    RBIG(b)->neg = neg;
    RBASIC(b)->flags |= FL_FROZEN;
    return b;
}

VALUE big_norm(VALUE b) {
    RBignum *x = RBIG(b);
    while (x->n > 0 && x->d[x->n - 1] == 0) x->n--;
    if (x->n == 0) return INT2FIX(0);
    if (x->n <= 2) {
        uint64_t m = x->d[0] | (x->n > 1 ? (uint64_t)x->d[1] << 32 : 0);
        if (m <= (uint64_t)FIX_MAX) return INT2FIX(x->neg ? -(int64_t)m : (int64_t)m);
        if (x->neg && m == (uint64_t)FIX_MAX + 1) return INT2FIX(FIX_MIN);
    }
    return b;
}

VALUE big_from_ll(int64_t n) {
    uint64_t m = n < 0 ? -(uint64_t)n : (uint64_t)n;
    VALUE b = big_alloc(2, n < 0);
    RBIG(b)->d[0] = (uint32_t)m;
    RBIG(b)->d[1] = (uint32_t)(m >> 32);
    if (!RBIG(b)->d[1]) RBIG(b)->n = 1;
    return b;
}

VALUE to_big(VALUE v) { return FIXNUM_P(v) ? big_from_ll(FIX2LONG(v)) : v; }

static int mag_cmp(RBignum *a, RBignum *b) {
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (long i = a->n - 1; i >= 0; i--)
        if (a->d[i] != b->d[i]) return a->d[i] < b->d[i] ? -1 : 1;
    return 0;
}

int big_cmp(VALUE a, VALUE b) {
    a = to_big(a), b = to_big(b);
    RBignum *x = RBIG(a), *y = RBIG(b);
    bool xz = x->n == 0, yz = y->n == 0;
    int xs = xz ? 0 : x->neg ? -1 : 1, ys = yz ? 0 : y->neg ? -1 : 1;
    if (xs != ys) return xs < ys ? -1 : 1;
    int c = mag_cmp(x, y);
    return xs < 0 ? -c : c;
}

static VALUE mag_add(RBignum *a, RBignum *b, int neg) {
    long n = (a->n > b->n ? a->n : b->n) + 1;
    VALUE r = big_alloc(n, neg);
    uint64_t c = 0;
    for (long i = 0; i < n; i++) {
        uint64_t s = c + (i < a->n ? a->d[i] : 0) + (i < b->n ? b->d[i] : 0);
        RBIG(r)->d[i] = (uint32_t)s;
        c = s >> 32;
    }
    return r;
}

static VALUE mag_sub(RBignum *a, RBignum *b, int neg) { // |a| >= |b|
    VALUE r = big_alloc(a->n, neg);
    int64_t br = 0;
    for (long i = 0; i < a->n; i++) {
        int64_t s = (int64_t)a->d[i] - (i < b->n ? b->d[i] : 0) - br;
        br = s < 0;
        if (s < 0) s += (int64_t)1 << 32;
        RBIG(r)->d[i] = (uint32_t)s;
    }
    return r;
}

static VALUE big_addsub(VALUE a, VALUE b, bool sub) {
    a = to_big(a), b = to_big(b);
    RBignum *x = RBIG(a), *y = RBIG(b);
    int yneg = sub ? !y->neg : y->neg;
    if (x->neg == yneg) return big_norm(mag_add(x, y, x->neg));
    if (mag_cmp(x, y) >= 0) return big_norm(mag_sub(x, y, x->neg));
    return big_norm(mag_sub(y, x, yneg));
}

VALUE big_add(VALUE a, VALUE b) { return big_addsub(a, b, false); }
VALUE big_sub(VALUE a, VALUE b) { return big_addsub(a, b, true); }

VALUE big_mul(VALUE a, VALUE b) {
    a = to_big(a), b = to_big(b);
    RBignum *x = RBIG(a), *y = RBIG(b);
    VALUE r = big_alloc(x->n + y->n, x->neg != y->neg);
    uint32_t *d = RBIG(r)->d;
    for (long i = 0; i < x->n; i++) {
        uint64_t c = 0;
        for (long j = 0; j < y->n; j++) {
            uint64_t t = (uint64_t)x->d[i] * y->d[j] + d[i + j] + c;
            d[i + j] = (uint32_t)t;
            c = t >> 32;
        }
        d[i + y->n] = (uint32_t)c;
    }
    return big_norm(r);
}

// truncated division of magnitudes (Knuth D); returns quotient, *rem gets remainder
static void mag_divmod(const uint32_t *u0, long m, const uint32_t *v0, long n, uint32_t *q, uint32_t *r) {
    if (n == 1) {
        uint64_t rem = 0;
        for (long i = m - 1; i >= 0; i--) {
            uint64_t cur = (rem << 32) | u0[i];
            q[i] = (uint32_t)(cur / v0[0]);
            rem = cur % v0[0];
        }
        r[0] = (uint32_t)rem;
        return;
    }
    int s = __builtin_clz(v0[n - 1]);
    uint32_t *u = xcalloc(m + 1, 4), *v = xcalloc(n, 4);
    for (long i = n - 1; i > 0; i--) v[i] = (v0[i] << s) | (s ? (uint32_t)((uint64_t)v0[i - 1] >> (32 - s)) : 0);
    v[0] = v0[0] << s;
    u[m] = s ? (uint32_t)((uint64_t)u0[m - 1] >> (32 - s)) : 0;
    for (long i = m - 1; i > 0; i--) u[i] = (u0[i] << s) | (s ? (uint32_t)((uint64_t)u0[i - 1] >> (32 - s)) : 0);
    u[0] = u0[0] << s;
    for (long j = m - n; j >= 0; j--) {
        uint64_t num = ((uint64_t)u[j + n] << 32) | u[j + n - 1];
        uint64_t qhat = num / v[n - 1], rhat = num % v[n - 1];
        while (qhat >= ((uint64_t)1 << 32) || qhat * v[n - 2] > ((rhat << 32) | u[j + n - 2])) {
            qhat--;
            rhat += v[n - 1];
            if (rhat >= ((uint64_t)1 << 32)) break;
        }
        int64_t borrow = 0;
        uint64_t carry = 0;
        for (long i = 0; i < n; i++) {
            uint64_t p = qhat * v[i] + carry;
            carry = p >> 32;
            int64_t t = (int64_t)u[i + j] - (int64_t)(uint32_t)p - borrow;
            borrow = t < 0;
            u[i + j] = (uint32_t)t;
        }
        int64_t t = (int64_t)u[j + n] - (int64_t)carry - borrow;
        u[j + n] = (uint32_t)t;
        if (t < 0) {
            qhat--;
            uint64_t c = 0;
            for (long i = 0; i < n; i++) {
                uint64_t s2 = (uint64_t)u[i + j] + v[i] + c;
                u[i + j] = (uint32_t)s2;
                c = s2 >> 32;
            }
            u[j + n] += (uint32_t)c;
        }
        q[j] = (uint32_t)qhat;
    }
    for (long i = 0; i < n; i++) r[i] = (u[i] >> s) | (s && i + 1 <= m ? (uint32_t)((uint64_t)u[i + 1] << (32 - s)) : 0);
    free(u);
    free(v);
}

// floored division (Ruby semantics)
VALUE big_divmod(VALUE a, VALUE b, VALUE *mod) {
    a = to_big(a), b = to_big(b);
    RBignum *x = RBIG(a), *y = RBIG(b);
    if (y->n == 0) return rb_raise(cZeroDivisionError, "divided by 0");
    VALUE q, r;
    if (mag_cmp(x, y) < 0) {
        q = big_alloc(1, 0);
        r = big_alloc(x->n, x->neg);
        memcpy(RBIG(r)->d, x->d, x->n * 4);
    } else {
        q = big_alloc(x->n - y->n + 1, x->neg != y->neg);
        r = big_alloc(y->n, x->neg);
        mag_divmod(x->d, x->n, y->d, y->n, RBIG(q)->d, RBIG(r)->d);
    }
    q = big_norm(q);
    r = big_norm(r);
    bool rnz = !(FIXNUM_P(r) && FIX2LONG(r) == 0);
    if (rnz && (x->neg != y->neg)) {
        q = big_sub(q, INT2FIX(1));
        r = big_add(r, b);
    }
    if (mod) *mod = r;
    return q;
}

double big_to_dbl(VALUE b) {
    RBignum *x = RBIG(b);
    double d = 0;
    for (long i = x->n - 1; i >= 0; i--) d = d * 4294967296.0 + x->d[i];
    return x->neg ? -d : d;
}

VALUE big_to_s(VALUE b, int base) {
    b = to_big(b);
    RBignum *x = RBIG(b);
    if (x->n == 0) return str_cstr("0");
    long n = x->n;
    uint32_t *t = xmalloc(n * 4);
    memcpy(t, x->d, n * 4);
    char *buf = xmalloc(n * 32 + 2);
    long len = 0;
    while (n > 0) {
        uint64_t rem = 0;
        for (long i = n - 1; i >= 0; i--) {
            uint64_t cur = (rem << 32) | t[i];
            t[i] = (uint32_t)(cur / base);
            rem = cur % base;
        }
        buf[len++] = "0123456789abcdefghijklmnopqrstuvwxyz"[rem];
        while (n > 0 && t[n - 1] == 0) n--;
    }
    if (x->neg) buf[len++] = '-';
    for (long i = 0; i < len / 2; i++) {
        char c = buf[i];
        buf[i] = buf[len - 1 - i];
        buf[len - 1 - i] = c;
    }
    VALUE s = str_new(buf, len);
    free(t);
    free(buf);
    return s;
}

VALUE big_parse(const char *s, long n, int base) {
    VALUE r = INT2FIX(0);
    bool neg = false;
    long i = 0;
    if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
    VALUE B = INT2FIX(base);
    for (; i < n; i++) {
        int c = tolower((unsigned char)s[i]), d;
        if (c == '_') continue;
        if (isdigit(c)) d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else break;
        if (d >= base) break;
        r = big_add(big_mul(r, B), INT2FIX(d));
    }
    return neg ? big_sub(INT2FIX(0), r) : r;
}

VALUE dbl_to_int(double d) {
    if (isnan(d) || isinf(d)) return rb_raise(cFloatDomainError, isnan(d) ? "NaN" : d < 0 ? "-Infinity" : "Infinity");
    d = trunc(d);
    if (d > -4.0e18 && d < 4.0e18) return LONG2NUM((int64_t)d);
    bool neg = d < 0;
    d = fabs(d);
    int e;
    frexp(d, &e);
    long n = e / 32 + 1;
    VALUE b = big_alloc(n, neg);
    for (long i = n - 1; i >= 0; i--) {
        double p = ldexp(1.0, 32 * (int)i);
        double q = floor(d / p);
        RBIG(b)->d[i] = (uint32_t)q;
        d -= q * p;
    }
    return big_norm(b);
}

// --- integers in general ---
VALUE int_new(int64_t n) { return LONG2NUM(n); }

VALUE flo_new(double d) {
    VALUE f = obj_alloc(T_FLOAT, cFloat);
    RFLOAT(f)->d = d;
    RBASIC(f)->flags |= FL_FROZEN;
    return f;
}

double num_to_dbl(VALUE v) {
    if (FIXNUM_P(v)) return (double)FIX2LONG(v);
    if (FLOAT_P(v)) return FLOATV(v);
    if (BIGNUM_P(v)) return big_to_dbl(v);
    return 0;
}

bool num_coerce_dbl(VALUE v, double *out) {
    if (FIXNUM_P(v) || FLOAT_P(v) || BIGNUM_P(v)) {
        *out = num_to_dbl(v);
        return true;
    }
    return false;
}

bool to_long(VALUE v, long *out) {
    if (FIXNUM_P(v)) {
        *out = FIX2LONG(v);
        return true;
    }
    if (FLOAT_P(v)) {
        *out = (long)FLOATV(v);
        return true;
    }
    if (BIGNUM_P(v)) {
        rb_raise(cRangeError, "bignum too big to convert into 'long'");
        return false;
    }
    if (v == Qnil) rb_raise(cTypeError, "no implicit conversion from nil to integer");
    else rb_raise(cTypeError, "no implicit conversion of %s into Integer", obj_cname(v));
    return false;
}

VALUE int_plus(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b)) return LONG2NUM(FIX2LONG(a) + FIX2LONG(b));
    return big_add(a, b);
}
VALUE int_minus(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b)) return LONG2NUM(FIX2LONG(a) - FIX2LONG(b));
    return big_sub(a, b);
}
VALUE int_mul(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b)) {
        intptr_t r;
        if (!__builtin_mul_overflow(FIX2LONG(a), FIX2LONG(b), &r) && FIXABLE(r)) return INT2FIX(r);
    }
    return big_mul(a, b);
}
VALUE int_cmp(VALUE a, VALUE b) {
    if (FIXNUM_P(a) && FIXNUM_P(b)) return INT2FIX((FIX2LONG(a) > FIX2LONG(b)) - (FIX2LONG(a) < FIX2LONG(b)));
    return INT2FIX(big_cmp(a, b));
}

static VALUE int_divmod_v(VALUE a, VALUE b, VALUE *mod) {
    if (FIXNUM_P(a) && FIXNUM_P(b)) {
        intptr_t x = FIX2LONG(a), y = FIX2LONG(b);
        if (y == 0) return rb_raise(cZeroDivisionError, "divided by 0");
        intptr_t q = x / y, r = x % y;
        if (r != 0 && ((r < 0) != (y < 0))) q--, r += y;
        if (mod) *mod = INT2FIX(r);
        return LONG2NUM(q);
    }
    return big_divmod(a, b, mod);
}

VALUE num_to_s(VALUE v, int base) {
    if (FIXNUM_P(v)) {
        char buf[80];
        intptr_t n = FIX2LONG(v);
        if (base == 10) {
            snprintf(buf, sizeof buf, "%ld", (long)n);
            return str_cstr(buf);
        }
        return big_to_s(v, base);
    }
    if (BIGNUM_P(v)) return big_to_s(v, base);
    return flo_to_s(FLOATV(v));
}

VALUE flo_to_s(double d) {
    if (isnan(d)) return str_cstr("NaN");
    if (isinf(d)) return str_cstr(d < 0 ? "-Infinity" : "Infinity");
    if (d == 0) return str_cstr(signbit(d) ? "-0.0" : "0.0");
    char buf[64];
    int prec;
    for (prec = 1; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
        if (strtod(buf, 0) == d) break;
    }
    // buf: d.ddddde[+-]XX ; digits and exponent
    char digits[32];
    int nd = 0;
    char *p = buf;
    bool neg = false;
    if (*p == '-') neg = true, p++;
    for (; *p && *p != 'e'; p++)
        if (isdigit((unsigned char)*p)) digits[nd++] = *p;
    int exp10 = atoi(p + 1);
    while (nd > 1 && digits[nd - 1] == '0') nd--;
    char out[64];
    int o = 0;
    if (neg) out[o++] = '-';
    if (exp10 >= 16 || exp10 < -4) {
        out[o++] = digits[0];
        out[o++] = '.';
        if (nd > 1)
            for (int i = 1; i < nd; i++) out[o++] = digits[i];
        else out[o++] = '0';
        o += snprintf(out + o, sizeof out - o, "e%c%02d", exp10 < 0 ? '-' : '+', abs(exp10));
    } else if (exp10 >= 0) {
        for (int i = 0; i <= exp10; i++) out[o++] = i < nd ? digits[i] : '0';
        out[o++] = '.';
        if (nd > exp10 + 1)
            for (int i = exp10 + 1; i < nd; i++) out[o++] = digits[i];
        else out[o++] = '0';
    } else {
        out[o++] = '0';
        out[o++] = '.';
        for (int i = 0; i < -exp10 - 1; i++) out[o++] = '0';
        for (int i = 0; i < nd; i++) out[o++] = digits[i];
    }
    return str_new(out, o);
}

uint64_t num_hash(VALUE v) {
    if (FLOAT_P(v)) {
        double d = FLOATV(v);
        if (d == floor(d) && fabs(d) < 1e18) return (uint64_t)(int64_t)d * 0x9E3779B97F4A7C15ULL + 7;
        uint64_t u;
        memcpy(&u, &d, 8);
        return u * 0x9E3779B97F4A7C15ULL;
    }
    if (BIGNUM_P(v)) {
        uint64_t h = RBIG(v)->neg;
        for (long i = 0; i < RBIG(v)->n; i++) h = h * 31 + RBIG(v)->d[i];
        return h;
    }
    return (uint64_t)FIX2LONG(v) * 0x9E3779B97F4A7C15ULL;
}

static VALUE coerce_fail(VALUE b, const char *into) {
    if (b == Qnil) return rb_raise(cTypeError, "nil can't be coerced into %s", into);
    return rb_raise(cTypeError, "%s can't be coerced into %s", obj_cname(b), into);
}

static VALUE try_coerce(VALUE a, VALUE b, ID op) {
    // b.coerce(a) => [x, y]; x op y
    if (HEAP_P(b) && respond_to(b, id_coerce, true)) {
        VALUE r = funcall(b, id_coerce, 1, a);
        CK(r);
        if (ARRAY_P(r) && RARY(r)->len == 2) return funcall(RARY(r)->ptr[0], op, 1, RARY(r)->ptr[1]);
    }
    return coerce_fail(b, FLOAT_P(a) ? "Float" : "Integer");
}

static VALUE ipow(VALUE a, long e) {
    VALUE r = INT2FIX(1);
    while (e > 0) {
        if (e & 1) r = int_mul(r, a);
        e >>= 1;
        if (e) a = int_mul(a, a);
    }
    return r;
}

enum { OPLUS, OMINUS, OMUL, ODIV, OMOD, OPOW, OCMP };

VALUE num_binop(VALUE a, VALUE b, int op) {
    static const char *names[] = {"+", "-", "*", "/", "%", "**", "<=>"};
    bool ai = INTEGER_P(a), bi = INTEGER_P(b);
    if (ai && bi) {
        switch (op) {
        case OPLUS: return int_plus(a, b);
        case OMINUS: return int_minus(a, b);
        case OMUL: return int_mul(a, b);
        case ODIV: return int_divmod_v(a, b, 0);
        case OMOD: {
            VALUE m;
            CK(int_divmod_v(a, b, &m));
            return m;
        }
        case OPOW: {
            if (BIGNUM_P(b)) return rb_raise(cArgumentError, "exponent too large");
            long e = FIX2LONG(b);
            if (e < 0) return flo_new(pow(num_to_dbl(a), (double)e));
            return ipow(a, e);
        }
        case OCMP: return int_cmp(a, b);
        }
    }
    double x, y;
    if (!num_coerce_dbl(a, &x)) return Qnil;
    if (!num_coerce_dbl(b, &y)) {
        if (op == OCMP) return Qnil;
        return try_coerce(a, b, intern(names[op]));
    }
    switch (op) {
    case OPLUS: return flo_new(x + y);
    case OMINUS: return flo_new(x - y);
    case OMUL: return flo_new(x * y);
    case ODIV:
        if (!FLOAT_P(a) && !FLOAT_P(b) && y == 0) return rb_raise(cZeroDivisionError, "divided by 0");
        return flo_new(x / y);
    case OMOD: {
        double m = fmod(x, y);
        if (y != 0 && m != 0 && ((m < 0) != (y < 0))) m += y;
        return flo_new(m);
    }
    case OPOW: return flo_new(pow(x, y));
    case OCMP:
        if (isnan(x) || isnan(y)) return Qnil;
        return INT2FIX((x > y) - (x < y));
    }
    return Qnil;
}

#define NARGS VALUE self, int argc, VALUE *argv, VALUE blk
#define UNUSED (void)argc, (void)argv, (void)blk

static VALUE n_plus(NARGS) { UNUSED; return num_binop(self, argv[0], OPLUS); }
static VALUE n_minus(NARGS) { UNUSED; return num_binop(self, argv[0], OMINUS); }
static VALUE n_mul(NARGS) { UNUSED; return num_binop(self, argv[0], OMUL); }
static VALUE n_div(NARGS) { UNUSED; return num_binop(self, argv[0], ODIV); }
static VALUE n_mod(NARGS) { UNUSED; return num_binop(self, argv[0], OMOD); }
static VALUE n_pow(NARGS) {
    UNUSED;
    if (argc == 2) {
        // pow(e, mod)
        VALUE b = self, e = argv[0], m = argv[1], r = INT2FIX(1);
        CK(num_binop(b, m, OMOD));
        b = num_binop(b, m, OMOD);
        while (RTEST(int_cmp(e, INT2FIX(0))) && FIX2LONG(int_cmp(e, INT2FIX(0))) > 0) {
            VALUE rem;
            VALUE q = int_divmod_v(e, INT2FIX(2), &rem);
            if (FIX2LONG(rem) == 1) r = num_binop(int_mul(r, b), m, OMOD);
            b = num_binop(int_mul(b, b), m, OMOD);
            e = q;
        }
        return r;
    }
    return num_binop(self, argv[0], OPOW);
}
static VALUE n_cmp(NARGS) { UNUSED; return num_binop(self, argv[0], OCMP); }

static int cmp_or_fail(VALUE a, VALUE b, bool *ok) {
    VALUE r = num_binop(a, b, OCMP);
    *ok = r != Qnil && r != Qundef;
    if (!*ok && r != Qundef) {
        VALUE s = obj_inspect(b);
        rb_raise(cArgumentError, "comparison of %s with %s failed", obj_cname(a), s == Qundef ? "?" : str_cz(s));
    }
    return *ok ? (int)FIX2LONG(r) : 0;
}

static VALUE n_lt(NARGS) { UNUSED; bool ok; int c = cmp_or_fail(self, argv[0], &ok); return ok ? BOOL(c < 0) : Qundef; }
static VALUE n_le(NARGS) { UNUSED; bool ok; int c = cmp_or_fail(self, argv[0], &ok); return ok ? BOOL(c <= 0) : Qundef; }
static VALUE n_gt(NARGS) { UNUSED; bool ok; int c = cmp_or_fail(self, argv[0], &ok); return ok ? BOOL(c > 0) : Qundef; }
static VALUE n_ge(NARGS) { UNUSED; bool ok; int c = cmp_or_fail(self, argv[0], &ok); return ok ? BOOL(c >= 0) : Qundef; }

static VALUE n_eq(NARGS) {
    UNUSED;
    VALUE b = argv[0];
    if (!(FIXNUM_P(b) || FLOAT_P(b) || BIGNUM_P(b))) {
        if (HEAP_P(b) && !STRING_P(b) && !ARRAY_P(b) && !HASH_P(b) && respond_to(b, id_eq, false) &&
            method_lookup(class_of(b), id_eq)->kind != M_CFUNC)
            return funcall(b, id_eq, 1, self);
        return Qfalse;
    }
    VALUE r = num_binop(self, b, OCMP);
    return BOOL(r != Qnil && FIX2LONG(r) == 0);
}

static VALUE n_eql(NARGS) {
    UNUSED;
    VALUE b = argv[0];
    if (FLOAT_P(self) != FLOAT_P(b)) return Qfalse;
    if (!(FIXNUM_P(b) || FLOAT_P(b) || BIGNUM_P(b))) return Qfalse;
    return n_eq(self, argc, argv, blk);
}

static VALUE n_hash(NARGS) { UNUSED; return INT2FIX((intptr_t)(num_hash(self) >> 3)); }

static VALUE n_uminus(NARGS) {
    UNUSED;
    if (FLOAT_P(self)) return flo_new(-FLOATV(self));
    return int_minus(INT2FIX(0), self);
}
static VALUE n_uplus(NARGS) { UNUSED; return self; }

static VALUE n_to_s(NARGS) {
    (void)blk;
    int base = 10;
    if (argc) {
        long b;
        if (!to_long(argv[0], &b)) return Qundef;
        if (b < 2 || b > 36) return rb_raise(cArgumentError, "invalid radix %ld", b);
        base = (int)b;
    }
    return num_to_s(self, base);
}

static VALUE n_to_i(NARGS) {
    UNUSED;
    if (FLOAT_P(self)) return dbl_to_int(FLOATV(self));
    return self;
}
static VALUE n_to_f(NARGS) { UNUSED; return FLOAT_P(self) ? self : flo_new(num_to_dbl(self)); }

static VALUE n_abs(NARGS) {
    UNUSED;
    if (FLOAT_P(self)) return flo_new(fabs(FLOATV(self)));
    if (FIX2LONG(int_cmp(self, INT2FIX(0))) < 0) return int_minus(INT2FIX(0), self);
    return self;
}

static VALUE n_zero(NARGS) { UNUSED; return BOOL(num_to_dbl(self) == 0); }
static VALUE n_positive(NARGS) { UNUSED; return BOOL(num_to_dbl(self) > 0); }
static VALUE n_negative(NARGS) { UNUSED; return BOOL(num_to_dbl(self) < 0); }
static VALUE n_nonzero(NARGS) { UNUSED; return num_to_dbl(self) == 0 ? Qnil : self; }

static VALUE n_coerce(NARGS) {
    UNUSED;
    if (INTEGER_P(self) && INTEGER_P(argv[0])) return ary_new2(argv[0], self);
    double x;
    if (!num_coerce_dbl(argv[0], &x)) {
        if (STRING_P(argv[0])) {
            char *e;
            x = strtod(str_cz(argv[0]), &e);
        } else return coerce_fail(argv[0], "Float");
    }
    return ary_new2(flo_new(x), flo_new(num_to_dbl(self)));
}

static VALUE n_divmod(NARGS) {
    UNUSED;
    if (INTEGER_P(self) && INTEGER_P(argv[0])) {
        VALUE m;
        VALUE q = int_divmod_v(self, argv[0], &m);
        CK(q);
        return ary_new2(q, m);
    }
    double x = num_to_dbl(self), y;
    if (!num_coerce_dbl(argv[0], &y)) return coerce_fail(argv[0], "Float");
    if (y == 0) return rb_raise(cZeroDivisionError, "divided by 0");
    double q = floor(x / y);
    double m = x - q * y;
    return ary_new2(dbl_to_int(q), flo_new(m));
}

static VALUE n_div_int(NARGS) {
    UNUSED;
    if (INTEGER_P(self) && INTEGER_P(argv[0])) return int_divmod_v(self, argv[0], 0);
    double y;
    if (!num_coerce_dbl(argv[0], &y)) return coerce_fail(argv[0], "Integer");
    if (y == 0) return rb_raise(cZeroDivisionError, "divided by 0");
    return dbl_to_int(floor(num_to_dbl(self) / y));
}

static VALUE n_fdiv(NARGS) {
    UNUSED;
    return flo_new(num_to_dbl(self) / num_to_dbl(argv[0]));
}

static VALUE n_remainder(NARGS) {
    UNUSED;
    if (INTEGER_P(self) && INTEGER_P(argv[0]) && FIXNUM_P(self) && FIXNUM_P(argv[0])) {
        if (FIX2LONG(argv[0]) == 0) return rb_raise(cZeroDivisionError, "divided by 0");
        return INT2FIX(FIX2LONG(self) % FIX2LONG(argv[0]));
    }
    return flo_new(fmod(num_to_dbl(self), num_to_dbl(argv[0])));
}

static VALUE n_integer_p(NARGS) { UNUSED; return BOOL(INTEGER_P(self)); }

static VALUE round_digits(VALUE self, long nd, int mode) {
    // mode: 0 round, 1 floor, 2 ceil, 3 truncate
    if (INTEGER_P(self)) {
        if (nd >= 0) return self;
        VALUE p = ipow(INT2FIX(10), -nd);
        VALUE m;
        VALUE q = int_divmod_v(self, p, &m);
        VALUE base = int_mul(q, p);
        if (FIXNUM_P(m) && FIX2LONG(m) == 0) return self;
        switch (mode) {
        case 1: return base;
        case 2: return int_plus(base, p);
        case 3: return FIX2LONG(int_cmp(self, INT2FIX(0))) < 0 ? int_plus(base, p) : base;
        default: {
            VALUE twice = int_mul(m, INT2FIX(2));
            int c = (int)FIX2LONG(int_cmp(twice, p));
            if (c > 0 || (c == 0 && FIX2LONG(int_cmp(self, INT2FIX(0))) >= 0)) return int_plus(base, p);
            return base;
        }
        }
    }
    double d = FLOATV(self);
    if (nd == 0 || isinf(d) || isnan(d)) {
        double r = mode == 1 ? floor(d) : mode == 2 ? ceil(d) : mode == 3 ? trunc(d) : round(d);
        return dbl_to_int(r);
    }
    if (nd > 0) {
        if (nd > 15) return self;
        double p = pow(10, (double)nd);
        double x = d * p;
        double r = mode == 1 ? floor(x) : mode == 2 ? ceil(x) : mode == 3 ? trunc(x) : round(x);
        if (mode == 0) {
            // round half away from zero using the decimal representation
            char buf[64];
            snprintf(buf, sizeof buf, "%.*f", (int)nd, d);
            double alt = strtod(buf, 0);
            double cand = r / p;
            if (fabs(alt - d) <= fabs(cand - d) + 1e-15) return flo_new(cand);
            return flo_new(alt);
        }
        return flo_new(r / p);
    }
    double p = pow(10, (double)-nd);
    double x = d / p;
    double r = mode == 1 ? floor(x) : mode == 2 ? ceil(x) : mode == 3 ? trunc(x) : round(x);
    return dbl_to_int(r * p);
}

static VALUE n_round(NARGS) {
    (void)blk;
    long nd = 0;
    if (argc && FIXNUM_P(argv[0])) nd = FIX2LONG(argv[0]);
    if (argc && HASH_P(argv[argc - 1])) {
        VALUE h;
        if (hash_lookup(argv[argc - 1], SYM("half"), &h) && h == SYM("even") && FLOAT_P(self) && nd == 0) {
            double d = FLOATV(self), r = round(d);
            if (fabs(d - trunc(d)) == 0.5) r = 2.0 * round(d / 2.0);
            return dbl_to_int(r);
        }
    }
    return round_digits(self, nd, 0);
}
static VALUE n_floor(NARGS) { (void)blk; return round_digits(self, argc ? FIX2LONG(argv[0]) : 0, 1); }
static VALUE n_ceil(NARGS) { (void)blk; return round_digits(self, argc ? FIX2LONG(argv[0]) : 0, 2); }
static VALUE n_truncate(NARGS) { (void)blk; return round_digits(self, argc ? FIX2LONG(argv[0]) : 0, 3); }

// --- Integer only ---
static VALUE i_even(NARGS) {
    UNUSED;
    if (BIGNUM_P(self)) return BOOL(!(RBIG(self)->d[0] & 1));
    return BOOL(!(FIX2LONG(self) & 1));
}
static VALUE i_odd(NARGS) {
    UNUSED;
    if (BIGNUM_P(self)) return BOOL(RBIG(self)->d[0] & 1);
    return BOOL(FIX2LONG(self) & 1);
}
static VALUE i_succ(NARGS) { UNUSED; return int_plus(self, INT2FIX(1)); }
static VALUE i_pred(NARGS) { UNUSED; return int_minus(self, INT2FIX(1)); }
static VALUE i_chr(NARGS) {
    UNUSED;
    long c = FIX2LONG(self);
    if (c < 0 || c > 0x10FFFF) return rb_raise(cRangeError, "%ld out of char range", c);
    char buf[4];
    int n;
    if (c < 0x80 || (argc == 0 && c < 256)) buf[0] = c, n = 1;
    else if (c < 0x800) buf[0] = 0xC0 | (c >> 6), buf[1] = 0x80 | (c & 63), n = 2;
    else if (c < 0x10000) buf[0] = 0xE0 | (c >> 12), buf[1] = 0x80 | ((c >> 6) & 63), buf[2] = 0x80 | (c & 63), n = 3;
    else buf[0] = 0xF0 | (c >> 18), buf[1] = 0x80 | ((c >> 12) & 63), buf[2] = 0x80 | ((c >> 6) & 63), buf[3] = 0x80 | (c & 63), n = 4;
    return str_new(buf, n);
}
static VALUE i_ord(NARGS) { UNUSED; return self; }

static VALUE i_bitop(VALUE self, VALUE b, int op) {
    if (!FIXNUM_P(self) || !FIXNUM_P(b)) {
        if (!INTEGER_P(b)) return coerce_fail(b, "Integer");
        return rb_raise(cNotImplementedError, "bit operations on big integers are not supported");
    }
    intptr_t x = FIX2LONG(self), y = FIX2LONG(b);
    switch (op) {
    case 0: return INT2FIX(x & y);
    case 1: return INT2FIX(x | y);
    case 2: return INT2FIX(x ^ y);
    }
    return Qnil;
}
static VALUE i_and(NARGS) { UNUSED; return i_bitop(self, argv[0], 0); }
static VALUE i_or(NARGS) { UNUSED; return i_bitop(self, argv[0], 1); }
static VALUE i_xor(NARGS) { UNUSED; return i_bitop(self, argv[0], 2); }
static VALUE i_inv(NARGS) { UNUSED; return int_minus(INT2FIX(-1), self); }

static VALUE shift(VALUE self, long n) {
    if (n >= 0) {
        if (FIXNUM_P(self) && n < 61) {
            intptr_t x = FIX2LONG(self);
            intptr_t r = x * ((intptr_t)1 << n);
            if (x == 0 || (r / ((intptr_t)1 << n) == x && FIXABLE(r))) return INT2FIX(r);
        }
        return int_mul(self, ipow(INT2FIX(2), n));
    }
    n = -n;
    if (FIXNUM_P(self)) {
        if (n >= 63) return INT2FIX(FIX2LONG(self) < 0 ? -1 : 0);
        return INT2FIX(FIX2LONG(self) >> n);
    }
    return int_divmod_v(self, ipow(INT2FIX(2), n), 0);
}
static VALUE i_lshift(NARGS) {
    UNUSED;
    long n;
    if (!to_long(argv[0], &n)) return Qundef;
    return shift(self, n);
}
static VALUE i_rshift(NARGS) {
    UNUSED;
    long n;
    if (!to_long(argv[0], &n)) return Qundef;
    return shift(self, -n);
}
static VALUE i_aref(NARGS) {
    UNUSED;
    long n = FIX2LONG(argv[0]);
    if (FIXNUM_P(self)) return INT2FIX(n >= 63 ? FIX2LONG(self) < 0 : (FIX2LONG(self) >> n) & 1);
    VALUE m;
    int_divmod_v(shift(self, -n), INT2FIX(2), &m);
    return m;
}

static VALUE i_gcd(NARGS) {
    UNUSED;
    VALUE a = n_abs(self, 0, 0, Qnil), b = n_abs(argv[0], 0, 0, Qnil);
    while (!(FIXNUM_P(b) && FIX2LONG(b) == 0)) {
        VALUE m;
        int_divmod_v(a, b, &m);
        a = b;
        b = m;
    }
    return a;
}
static VALUE i_lcm(NARGS) {
    UNUSED;
    VALUE g = i_gcd(self, 1, argv, Qnil);
    if (FIXNUM_P(g) && FIX2LONG(g) == 0) return INT2FIX(0);
    return n_abs(int_mul(int_divmod_v(self, g, 0), argv[0]), 0, 0, Qnil);
}
static VALUE i_bit_length(NARGS) {
    UNUSED;
    if (FIXNUM_P(self)) {
        intptr_t x = FIX2LONG(self);
        if (x < 0) x = ~x;
        int n = 0;
        while (x) n++, x >>= 1;
        return INT2FIX(n);
    }
    return INT2FIX((RBIG(self)->n - 1) * 32 + (32 - __builtin_clz(RBIG(self)->d[RBIG(self)->n - 1])));
}
static VALUE i_digits(NARGS) {
    (void)blk;
    VALUE base = argc ? argv[0] : INT2FIX(10);
    if (FIX2LONG(int_cmp(self, INT2FIX(0))) < 0) return rb_raise(cMathDomainError_placeholder(), "out of domain");
    VALUE out = ary_new(), n = self;
    if (FIXNUM_P(n) && FIX2LONG(n) == 0) {
        ary_push(out, INT2FIX(0));
        return out;
    }
    while (!(FIXNUM_P(n) && FIX2LONG(n) == 0)) {
        VALUE m;
        n = int_divmod_v(n, base, &m);
        ary_push(out, m);
    }
    return out;
}
static VALUE i_size(NARGS) { UNUSED; return INT2FIX(BIGNUM_P(self) ? RBIG(self)->n * 4 : 8); }

static VALUE int_sqrt(NARGS) {
    (void)self, (void)argc, (void)blk;
    VALUE n = argv[0];
    if (!INTEGER_P(n)) n = n_to_i(n, 0, 0, Qnil);
    if (FIX2LONG(int_cmp(n, INT2FIX(0))) < 0) return rb_raise(cMathDomainError_placeholder(), "Numerical argument is out of domain - \"isqrt\"");
    if (FIXNUM_P(n)) {
        long x = FIX2LONG(n), r = (long)sqrt((double)x);
        while (r * r > x) r--;
        while ((r + 1) * (r + 1) <= x) r++;
        return INT2FIX(r);
    }
    // Newton on bignums
    VALUE x = dbl_to_int(sqrt(big_to_dbl(n)));
    for (int i = 0; i < 100; i++) {
        VALUE y = int_divmod_v(int_plus(x, int_divmod_v(n, x, 0)), INT2FIX(2), 0);
        if (big_cmp(y, x) == 0) break;
        x = y;
    }
    while (big_cmp(int_mul(x, x), n) > 0) x = int_minus(x, INT2FIX(1));
    while (big_cmp(int_mul(int_plus(x, INT2FIX(1)), int_plus(x, INT2FIX(1))), n) <= 0) x = int_plus(x, INT2FIX(1));
    return x;
}

// --- Float only ---
static VALUE f_nan(NARGS) { UNUSED; return BOOL(isnan(FLOATV(self))); }
static VALUE f_infinite(NARGS) {
    UNUSED;
    double d = FLOATV(self);
    return isinf(d) ? INT2FIX(d < 0 ? -1 : 1) : Qnil;
}
static VALUE f_finite(NARGS) { UNUSED; return BOOL(isfinite(FLOATV(self))); }

// --- Math ---
#define MATH1(name, fn)                                                                                              \
    static VALUE m_##name(NARGS) {                                                                                   \
        (void)self, (void)argc, (void)blk;                                                                           \
        double x;                                                                                                    \
        if (!num_coerce_dbl(argv[0], &x)) return rb_raise(cTypeError, "can't convert %s into Float", obj_cname(argv[0])); \
        return flo_new(fn(x));                                                                                       \
    }
MATH1(sin, sin) MATH1(cos, cos) MATH1(tan, tan) MATH1(asin, asin) MATH1(acos, acos) MATH1(atan, atan)
MATH1(exp, exp) MATH1(log2, log2) MATH1(log10, log10) MATH1(sinh, sinh) MATH1(cosh, cosh) MATH1(tanh, tanh)
MATH1(cbrt, cbrt)

static VALUE cMathDomain;
VALUE cMathDomainError_placeholder(void) { return cMathDomain; }

static VALUE m_sqrt(NARGS) {
    (void)self, (void)argc, (void)blk;
    double x;
    if (!num_coerce_dbl(argv[0], &x)) return rb_raise(cTypeError, "can't convert %s into Float", obj_cname(argv[0]));
    if (x < 0) return rb_raise(cMathDomain, "Numerical argument is out of domain - \"sqrt\"");
    return flo_new(sqrt(x));
}
static VALUE m_log(NARGS) {
    (void)self, (void)blk;
    double x;
    if (!num_coerce_dbl(argv[0], &x)) return rb_raise(cTypeError, "can't convert %s into Float", obj_cname(argv[0]));
    if (x < 0) return rb_raise(cMathDomain, "Numerical argument is out of domain - \"log\"");
    double r = log(x);
    if (argc > 1) r /= log(num_to_dbl(argv[1]));
    return flo_new(r);
}
static VALUE m_atan2(NARGS) {
    (void)self, (void)argc, (void)blk;
    return flo_new(atan2(num_to_dbl(argv[0]), num_to_dbl(argv[1])));
}
static VALUE m_hypot(NARGS) {
    (void)self, (void)argc, (void)blk;
    return flo_new(hypot(num_to_dbl(argv[0]), num_to_dbl(argv[1])));
}
static VALUE m_pow(NARGS) {
    (void)self, (void)argc, (void)blk;
    return flo_new(pow(num_to_dbl(argv[0]), num_to_dbl(argv[1])));
}

static VALUE f_to_s(NARGS) { UNUSED; return flo_to_s(FLOATV(self)); }

void init_numeric(void) {
    cNumeric = class_new(cObject, "Numeric", 0);
    include_module(cNumeric, mComparable);
    cInteger = class_new(cNumeric, "Integer", 0);
    cFloat = class_new(cNumeric, "Float", 0);
    mMath = module_new("Math", 0);
    VALUE *r[] = {&cNumeric, &cInteger, &cFloat, &mMath, &cMathDomain};
    for (unsigned i = 0; i < sizeof r / sizeof *r; i++) gc_register(r[i]);
    VALUE num[] = {cInteger, cFloat};
    for (int k = 0; k < 2; k++) {
        VALUE c = num[k];
        defm(c, "+", n_plus, 1, 1);
        defm(c, "-", n_minus, 1, 1);
        defm(c, "*", n_mul, 1, 1);
        defm(c, "/", n_div, 1, 1);
        defm(c, "%", n_mod, 1, 1);
        defm(c, "modulo", n_mod, 1, 1);
        defm(c, "**", n_pow, 1, 2);
        defm(c, "pow", n_pow, 1, 2);
        defm(c, "<=>", n_cmp, 1, 1);
        defm(c, "<", n_lt, 1, 1);
        defm(c, "<=", n_le, 1, 1);
        defm(c, ">", n_gt, 1, 1);
        defm(c, ">=", n_ge, 1, 1);
        defm(c, "==", n_eq, 1, 1);
        defm(c, "===", n_eq, 1, 1);
        defm(c, "eql?", n_eql, 1, 1);
        defm(c, "hash", n_hash, 0, 0);
        defm(c, "-@", n_uminus, 0, 0);
        defm(c, "+@", n_uplus, 0, 0);
        defm(c, "to_i", n_to_i, 0, 0);
        defm(c, "to_int", n_to_i, 0, 0);
        defm(c, "to_f", n_to_f, 0, 0);
        defm(c, "abs", n_abs, 0, 0);
        defm(c, "magnitude", n_abs, 0, 0);
        defm(c, "zero?", n_zero, 0, 0);
        defm(c, "positive?", n_positive, 0, 0);
        defm(c, "negative?", n_negative, 0, 0);
        defm(c, "nonzero?", n_nonzero, 0, 0);
        defm(c, "coerce", n_coerce, 1, 1);
        defm(c, "divmod", n_divmod, 1, 1);
        defm(c, "div", n_div_int, 1, 1);
        defm(c, "fdiv", n_fdiv, 1, 1);
        defm(c, "remainder", n_remainder, 1, 1);
        defm(c, "integer?", n_integer_p, 0, 0);
        defm(c, "round", n_round, 0, 2);
        defm(c, "floor", n_floor, 0, 1);
        defm(c, "ceil", n_ceil, 0, 1);
        defm(c, "truncate", n_truncate, 0, 1);
    }
    defm(cInteger, "to_s", n_to_s, 0, 1);
    defm(cInteger, "inspect", n_to_s, 0, 0);
    defm(cInteger, "even?", i_even, 0, 0);
    defm(cInteger, "odd?", i_odd, 0, 0);
    defm(cInteger, "succ", i_succ, 0, 0);
    defm(cInteger, "next", i_succ, 0, 0);
    defm(cInteger, "pred", i_pred, 0, 0);
    defm(cInteger, "chr", i_chr, 0, 1);
    defm(cInteger, "ord", i_ord, 0, 0);
    defm(cInteger, "&", i_and, 1, 1);
    defm(cInteger, "|", i_or, 1, 1);
    defm(cInteger, "^", i_xor, 1, 1);
    defm(cInteger, "~", i_inv, 0, 0);
    defm(cInteger, "<<", i_lshift, 1, 1);
    defm(cInteger, ">>", i_rshift, 1, 1);
    defm(cInteger, "[]", i_aref, 1, 1);
    defm(cInteger, "gcd", i_gcd, 1, 1);
    defm(cInteger, "lcm", i_lcm, 1, 1);
    defm(cInteger, "bit_length", i_bit_length, 0, 0);
    defm(cInteger, "digits", i_digits, 0, 1);
    defm(cInteger, "size", i_size, 0, 0);
    defs(cInteger, "sqrt", int_sqrt, 1, 1);
    defm(cFloat, "to_s", f_to_s, 0, 0);
    defm(cFloat, "inspect", f_to_s, 0, 0);
    defm(cFloat, "nan?", f_nan, 0, 0);
    defm(cFloat, "infinite?", f_infinite, 0, 0);
    defm(cFloat, "finite?", f_finite, 0, 0);
    defconst(cFloat, "INFINITY", flo_new(INFINITY));
    defconst(cFloat, "NAN", flo_new(NAN));
    defconst(cFloat, "EPSILON", flo_new(2.220446049250313e-16));
    defconst(cFloat, "MAX", flo_new(1.7976931348623157e308));
    defconst(cFloat, "MIN", flo_new(2.2250738585072014e-308));
    defconst(cFloat, "DIG", INT2FIX(15));

    cMathDomain = class_new(cArgumentError, "DomainError", mMath);
    defconst(mMath, "PI", flo_new(M_PI));
    defconst(mMath, "E", flo_new(M_E));
    const char *names[] = {"sin", "cos", "tan", "asin", "acos", "atan", "exp", "log2", "log10", "sinh", "cosh", "tanh", "cbrt", "sqrt"};
    CFunc fns[] = {m_sin, m_cos, m_tan, m_asin, m_acos, m_atan, m_exp, m_log2, m_log10, m_sinh, m_cosh, m_tanh, m_cbrt, m_sqrt};
    for (int i = 0; i < 14; i++) {
        defs(mMath, names[i], fns[i], 1, 1);
        defpriv(mMath, names[i], fns[i], 1, 1);
    }
    defs(mMath, "log", m_log, 1, 2);
    defs(mMath, "atan2", m_atan2, 2, 2);
    defs(mMath, "hypot", m_hypot, 2, 2);
    defs(mMath, "pow", m_pow, 2, 2);
}
