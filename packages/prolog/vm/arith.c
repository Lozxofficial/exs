// Arithmetic: is/2 and comparison, with unbounded integers.
#include "pl.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// --- big integers (temporaries live in an arena that is reset per evaluation) ---
typedef struct {
    bool neg;
    size_t n;
    uint32_t *l;
} Big;

static char *arena;
static size_t arena_top, arena_cap;
static void *amalloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (arena_top + n > arena_cap) {
        // grow by chaining is complex; just allocate a fresh bigger arena when empty enough
        size_t c = arena_cap ? arena_cap : 1 << 16;
        while (arena_top + n > c) c *= 2;
        if (arena_top == 0) {
            free(arena);
            arena = malloc(c);
        } else {
            // keep old pointers valid: leak the old arena into a list
            static char **old;
            static size_t nold;
            old = realloc(old, (nold + 1) * sizeof(char *));
            old[nold++] = arena;
            arena = malloc(c);
            arena_top = 0;
        }
        if (!arena) fatal("out of memory");
        arena_cap = c;
    }
    void *p = arena + arena_top;
    arena_top += n;
    return p;
}
void arith_reset(void) { arena_top = 0; }

static Big *big_new(size_t n) {
    Big *b = amalloc(sizeof(Big));
    b->neg = false;
    b->n = n;
    b->l = amalloc((n ? n : 1) * 4);
    memset(b->l, 0, (n ? n : 1) * 4);
    return b;
}
static void big_trim(Big *b) {
    while (b->n && !b->l[b->n - 1]) b->n--;
    if (!b->n) b->neg = false;
}
static Big *big_from_i(sint v) {
    Big *b = big_new(2);
    uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    b->neg = v < 0;
    b->l[0] = (uint32_t)m;
    b->l[1] = (uint32_t)(m >> 32);
    big_trim(b);
    return b;
}
static bool big_to_i(const Big *b, sint *out) {
    if (b->n > 2) return false;
    uint64_t m = (b->n > 0 ? b->l[0] : 0) | (b->n > 1 ? (uint64_t)b->l[1] << 32 : 0);
    if (!b->neg && m > (uint64_t)INT64_MAX) return false;
    if (b->neg && m > (uint64_t)INT64_MAX + 1) return false;
    *out = b->neg ? (sint)(0 - m) : (sint)m;
    return true;
}
static int mag_cmp(const Big *a, const Big *b) {
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (size_t i = a->n; i-- > 0;)
        if (a->l[i] != b->l[i]) return a->l[i] < b->l[i] ? -1 : 1;
    return 0;
}
static int big_cmp(const Big *a, const Big *b) {
    if (a->neg != b->neg) return a->neg ? -1 : 1;
    int c = mag_cmp(a, b);
    return a->neg ? -c : c;
}
static Big *mag_add(const Big *a, const Big *b) {
    size_t n = (a->n > b->n ? a->n : b->n) + 1;
    Big *r = big_new(n);
    uint64_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c += (uint64_t)(i < a->n ? a->l[i] : 0) + (i < b->n ? b->l[i] : 0);
        r->l[i] = (uint32_t)c;
        c >>= 32;
    }
    big_trim(r);
    return r;
}
static Big *mag_sub(const Big *a, const Big *b) { // |a| >= |b|
    Big *r = big_new(a->n);
    int64_t c = 0;
    for (size_t i = 0; i < a->n; i++) {
        c += (int64_t)a->l[i] - (i < b->n ? b->l[i] : 0);
        r->l[i] = (uint32_t)c;
        c = c < 0 ? -1 : 0;
    }
    big_trim(r);
    return r;
}
static Big *big_add(const Big *a, const Big *b) {
    Big *r;
    if (a->neg == b->neg) {
        r = mag_add(a, b);
        r->neg = a->neg;
    } else if (mag_cmp(a, b) >= 0) {
        r = mag_sub(a, b);
        r->neg = a->neg;
    } else {
        r = mag_sub(b, a);
        r->neg = b->neg;
    }
    big_trim(r);
    return r;
}
static Big *big_neg(const Big *a) {
    Big *r = big_new(a->n);
    memcpy(r->l, a->l, a->n * 4);
    r->neg = !a->neg;
    big_trim(r);
    return r;
}
static Big *big_sub(const Big *a, const Big *b) { return big_add(a, big_neg(b)); }
static Big *big_mul(const Big *a, const Big *b) {
    Big *r = big_new(a->n + b->n);
    for (size_t i = 0; i < a->n; i++) {
        uint64_t c = 0;
        for (size_t j = 0; j < b->n; j++) {
            c += (uint64_t)a->l[i] * b->l[j] + r->l[i + j];
            r->l[i + j] = (uint32_t)c;
            c >>= 32;
        }
        r->l[i + b->n] = (uint32_t)c;
    }
    r->neg = a->neg != b->neg;
    big_trim(r);
    return r;
}
// truncating division of magnitudes: q = |a| / |b|, r = |a| % |b|
static void mag_divmod(const Big *a, const Big *b, Big **q, Big **r) {
    if (b->n == 1) { // fast path
        Big *qq = big_new(a->n);
        uint64_t rem = 0;
        for (size_t i = a->n; i-- > 0;) {
            uint64_t cur = (rem << 32) | a->l[i];
            qq->l[i] = (uint32_t)(cur / b->l[0]);
            rem = cur % b->l[0];
        }
        big_trim(qq);
        *q = qq;
        *r = big_from_i((sint)rem);
        return;
    }
    // shift-subtract, one bit at a time
    Big *qq = big_new(a->n), *rr = big_new(b->n + 1);
    rr->n = 0;
    for (size_t i = a->n * 32; i-- > 0;) {
        // rr = rr * 2 + bit
        uint32_t carry = (a->l[i / 32] >> (i % 32)) & 1;
        for (size_t k = 0; k < rr->n; k++) {
            uint32_t nc = rr->l[k] >> 31;
            rr->l[k] = (rr->l[k] << 1) | carry;
            carry = nc;
        }
        if (carry) rr->l[rr->n++] = carry;
        if (mag_cmp(rr, b) >= 0) {
            Big *d = mag_sub(rr, b);
            memset(rr->l, 0, (b->n + 1) * 4);
            memcpy(rr->l, d->l, d->n * 4);
            rr->n = d->n;
            qq->l[i / 32] |= 1u << (i % 32);
        }
    }
    big_trim(qq);
    big_trim(rr);
    *q = qq;
    *r = rr;
}
static double big_to_f(const Big *b) {
    double d = 0;
    for (size_t i = b->n; i-- > 0;) d = d * 4294967296.0 + b->l[i];
    return b->neg ? -d : d;
}
static Big *big_from_f(double d) {
    bool neg = d < 0;
    if (neg) d = -d;
    size_t n = 1;
    double t = d;
    while (t >= 4294967296.0) {
        t /= 4294967296.0;
        n++;
    }
    Big *b = big_new(n);
    for (size_t i = n; i-- > 0;) {
        double p = ldexp(1.0, (int)(32 * i));
        double digit = floor(d / p);
        b->l[i] = (uint32_t)digit;
        d -= digit * p;
    }
    b->neg = neg;
    big_trim(b);
    return b;
}

// decimal text of a big integer
void big_format(Buf *out, const uint32_t *limbs, size_t n, bool neg) {
    if (!n) {
        buf_addc(out, '0');
        return;
    }
    uint32_t *t = malloc(n * 4);
    memcpy(t, limbs, n * 4);
    char *digits = malloc(n * 10 + 2);
    size_t nd = 0;
    while (n) {
        uint64_t rem = 0;
        for (size_t i = n; i-- > 0;) {
            uint64_t cur = (rem << 32) | t[i];
            t[i] = (uint32_t)(cur / 1000000000u);
            rem = cur % 1000000000u;
        }
        while (n && !t[n - 1]) n--;
        for (int k = 0; k < 9; k++) {
            digits[nd++] = (char)('0' + rem % 10);
            rem /= 10;
            if (!n && !rem) break;
        }
    }
    while (nd > 1 && digits[nd - 1] == '0') nd--;
    if (neg) buf_addc(out, '-');
    while (nd) buf_addc(out, digits[--nd]);
    free(t);
    free(digits);
}

// a big integer from decimal (or other base) digits, for the reader
term big_parse(const char *s, size_t len, int base) {
    size_t cap = len / 8 + 2;
    uint32_t *l = calloc(cap, 4);
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        int c = s[i], d;
        if (c == '_') continue;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else break;
        uint64_t carry = (uint64_t)d;
        for (size_t k = 0; k < n; k++) {
            carry += (uint64_t)l[k] * (uint64_t)base;
            l[k] = (uint32_t)carry;
            carry >>= 32;
        }
        if (carry) l[n++] = (uint32_t)carry;
    }
    term t = make_big(false, l, n);
    free(l);
    return t;
}
term make_big(bool neg, const uint32_t *limbs, size_t n);
const uint32_t *big_limbs(term t, size_t *n, bool *neg);

// --- numbers ---
enum { N_INT, N_FLT, N_BIG };
typedef struct {
    int k;
    sint i;
    double f;
    Big *b;
} Num;

static Num ni(sint i) { return (Num){N_INT, i, 0, NULL}; }
static Num nf(double f) { return (Num){N_FLT, 0, f, NULL}; }
static Num nb(Big *b) {
    sint i;
    if (big_to_i(b, &i)) return ni(i);
    return (Num){N_BIG, 0, 0, b};
}
static Big *as_big(Num a) { return a.k == N_BIG ? a.b : big_from_i(a.i); }
static double as_f(Num a) { return a.k == N_FLT ? a.f : a.k == N_INT ? (double)a.i : big_to_f(a.b); }

static Num num_of_term(term t) {
    if (TAG(t) == TAG_INT) return ni(INTVAL(t));
    if (is_float(t)) return nf(get_float(t));
    size_t n;
    bool neg;
    const uint32_t *l = big_limbs(t, &n, &neg);
    Big *b = big_new(n);
    memcpy(b->l, l, n * 4);
    b->neg = neg;
    return nb(b);
}

static term num_to_term(Num a) {
    if (a.k == N_INT) return make_int(a.i);
    if (a.k == N_FLT) {
        if (isnan(a.f)) eval_error("undefined");
        if (isinf(a.f)) eval_error("float_overflow");
        return make_float(a.f);
    }
    return make_big(a.b->neg, a.b->l, a.b->n);
}

static int num_cmp(Num a, Num b) {
    if (a.k == N_FLT || b.k == N_FLT) {
        double x = as_f(a), y = as_f(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    if (a.k == N_INT && b.k == N_INT) return a.i < b.i ? -1 : a.i > b.i;
    return big_cmp(as_big(a), as_big(b));
}

int compare_numbers(term a, term b) {
    Num x = num_of_term(a), y = num_of_term(b);
    int c;
    if (x.k == N_FLT && y.k == N_FLT) c = x.f < y.f ? -1 : x.f > y.f ? 1 : 0;
    else c = num_cmp(x, y);
    if (!c && (x.k == N_FLT) != (y.k == N_FLT)) c = x.k == N_FLT ? -1 : 1;
    arith_reset();
    return c;
}

// --- the evaluable functions ---
enum {
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_MOD, OP_REM, OP_DIVF, OP_NEG, OP_POS, OP_ABS, OP_SIGN, OP_MIN,
    OP_MAX, OP_SQRT, OP_SIN, OP_COS, OP_TAN, OP_ASIN, OP_ACOS, OP_ATAN, OP_ATAN2, OP_EXP, OP_LOG, OP_LOG2ARG,
    OP_LOG2, OP_POW, OP_CARET, OP_FLOAT, OP_INTEGER, OP_FIP, OP_FFP, OP_TRUNC, OP_ROUND, OP_CEIL, OP_FLOOR,
    OP_SHR, OP_SHL, OP_AND, OP_OR, OP_XOR, OP_NOT, OP_MSB, OP_GCD, OP_SUCC, OP_PLUS, OP_RANDOM, OP_RANDOMF,
    OP_SINH, OP_COSH, OP_TANH, OP_ASINH, OP_ACOSH, OP_ATANH, OP_COPYSIGN, OP_CMPFLAGS, OP_TRUNCATE2, OP_COT,
    OP_LSB, OP_POPCOUNT, OP_ATAN2B, OP_NOPS
};
static const struct {
    const char *name;
    int arity, op;
} opdefs[] = {
    {"+", 2, OP_ADD},       {"-", 2, OP_SUB},        {"*", 2, OP_MUL},         {"/", 2, OP_DIV},
    {"//", 2, OP_IDIV},     {"mod", 2, OP_MOD},      {"rem", 2, OP_REM},       {"div", 2, OP_DIVF},
    {"-", 1, OP_NEG},       {"+", 1, OP_POS},        {"abs", 1, OP_ABS},       {"sign", 1, OP_SIGN},
    {"min", 2, OP_MIN},     {"max", 2, OP_MAX},      {"sqrt", 1, OP_SQRT},     {"sin", 1, OP_SIN},
    {"cos", 1, OP_COS},     {"tan", 1, OP_TAN},      {"asin", 1, OP_ASIN},     {"acos", 1, OP_ACOS},
    {"atan", 1, OP_ATAN},   {"atan", 2, OP_ATAN2},   {"atan2", 2, OP_ATAN2B},  {"exp", 1, OP_EXP},
    {"log", 1, OP_LOG},     {"log", 2, OP_LOG2ARG},  {"log2", 1, OP_LOG2},     {"**", 2, OP_POW},
    {"^", 2, OP_CARET},     {"float", 1, OP_FLOAT},  {"integer", 1, OP_INTEGER}, {"float_integer_part", 1, OP_FIP},
    {"float_fractional_part", 1, OP_FFP}, {"truncate", 1, OP_TRUNC}, {"round", 1, OP_ROUND},
    {"ceiling", 1, OP_CEIL}, {"floor", 1, OP_FLOOR}, {">>", 2, OP_SHR},     {"<<", 2, OP_SHL},
    {"/\\", 2, OP_AND},     {"\\/", 2, OP_OR},       {"xor", 2, OP_XOR},       {"\\", 1, OP_NOT},
    {"msb", 1, OP_MSB},     {"gcd", 2, OP_GCD},      {"succ", 1, OP_SUCC},     {"plus", 2, OP_PLUS},
    {"random", 1, OP_RANDOM}, {"random_float", 0, OP_RANDOMF}, {"sinh", 1, OP_SINH}, {"cosh", 1, OP_COSH},
    {"tanh", 1, OP_TANH},   {"asinh", 1, OP_ASINH},  {"acosh", 1, OP_ACOSH},   {"atanh", 1, OP_ATANH},
    {"copysign", 2, OP_COPYSIGN}, {"cot", 1, OP_COT}, {"lsb", 1, OP_LSB},     {"popcount", 1, OP_POPCOUNT},
    {"truncate", 2, OP_TRUNCATE2},
};
static int *fun_op;    // functor index -> op + 1 (0: not evaluable)
static size_t fun_op_n;

int arith_op_of(uint32_t f) { return f < fun_op_n ? fun_op[f] - 1 : -1; }

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;
uint64_t pl_random(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}
void pl_seed(uint64_t s) { rng_state = s ? s : 0x9e3779b97f4a7c15ull; }

static void need_intn(Num a) {
    if (a.k == N_FLT) type_error("integer", make_float(a.f));
}
static Num int_result_f(double d) { // float -> integer (for round etc.)
    if (isnan(d) || isinf(d)) eval_error("undefined");
    if (d >= -9.2e18 && d <= 9.2e18) return ni((sint)d);
    return nb(big_from_f(d));
}
static Num check_f(double d) {
    if (isnan(d)) eval_error("undefined");
    if (isinf(d)) eval_error("float_overflow");
    return nf(d);
}

static Num ipow(Num base, sint e) {
    Num r = ni(1);
    Big *rb = big_from_i(1), *bb = as_big(base);
    (void)r;
    while (e > 0) {
        if (e & 1) rb = big_mul(rb, bb);
        e >>= 1;
        if (e) bb = big_mul(bb, bb);
        if (rb->n > 1 << 20) resource_error("memory");
    }
    return nb(rb);
}

static Num floordiv(Num a, Num b, bool want_mod, bool floor_it) {
    need_intn(a);
    need_intn(b);
    if (b.k == N_INT && b.i == 0) eval_error("zero_divisor");
    if (a.k == N_INT && b.k == N_INT && !(a.i == INT64_MIN && b.i == -1)) {
        sint q = a.i / b.i, r = a.i % b.i;
        if (floor_it && r && ((r < 0) != (b.i < 0))) {
            q--;
            r += b.i;
        }
        return want_mod ? ni(r) : ni(q);
    }
    Big *x = as_big(a), *y = as_big(b), *q, *r;
    mag_divmod(x, y, &q, &r);
    q->neg = x->neg != y->neg;
    r->neg = x->neg;
    big_trim(q);
    big_trim(r);
    if (floor_it && r->n && r->neg != y->neg) {
        q = big_sub(q, big_from_i(1));
        r = big_add(r, y);
    }
    return want_mod ? nb(r) : nb(q);
}

static Num gcd(Num a, Num b) {
    need_intn(a);
    need_intn(b);
    if (a.k == N_INT && b.k == N_INT && a.i != INT64_MIN && b.i != INT64_MIN) {
        sint x = a.i < 0 ? -a.i : a.i, y = b.i < 0 ? -b.i : b.i;
        while (y) {
            sint t = x % y;
            x = y;
            y = t;
        }
        return ni(x);
    }
    Big *x = as_big(a), *y = as_big(b);
    x = big_new(0) == NULL ? x : x;
    while (y->n) {
        Big *q, *r;
        mag_divmod(x, y, &q, &r);
        x = y;
        y = r;
    }
    Big *r = big_new(x->n);
    memcpy(r->l, x->l, x->n * 4);
    return nb(r);
}

static Num apply(int op, Num a, Num b) {
    switch (op) {
    case OP_ADD:
    case OP_PLUS:
        if (a.k == N_INT && b.k == N_INT) {
            sint r;
            if (!__builtin_add_overflow(a.i, b.i, &r)) return ni(r);
        }
        if (a.k == N_FLT || b.k == N_FLT) return check_f(as_f(a) + as_f(b));
        return nb(big_add(as_big(a), as_big(b)));
    case OP_SUB:
        if (a.k == N_INT && b.k == N_INT) {
            sint r;
            if (!__builtin_sub_overflow(a.i, b.i, &r)) return ni(r);
        }
        if (a.k == N_FLT || b.k == N_FLT) return check_f(as_f(a) - as_f(b));
        return nb(big_sub(as_big(a), as_big(b)));
    case OP_MUL:
        if (a.k == N_INT && b.k == N_INT) {
            sint r;
            if (!__builtin_mul_overflow(a.i, b.i, &r)) return ni(r);
        }
        if (a.k == N_FLT || b.k == N_FLT) return check_f(as_f(a) * as_f(b));
        return nb(big_mul(as_big(a), as_big(b)));
    case OP_DIV:
        if (a.k != N_FLT && b.k != N_FLT) {
            if (b.k == N_INT && b.i == 0) eval_error("zero_divisor");
            Num r = floordiv(a, b, true, false);
            if (r.k == N_INT && r.i == 0) return floordiv(a, b, false, false);
            return check_f(as_f(a) / as_f(b));
        }
        if (as_f(b) == 0.0 && a.k != N_FLT && b.k != N_FLT) eval_error("zero_divisor");
        if (as_f(b) == 0.0) eval_error("zero_divisor");
        return check_f(as_f(a) / as_f(b));
    case OP_IDIV: return floordiv(a, b, false, false);
    case OP_REM: return floordiv(a, b, true, false);
    case OP_MOD: return floordiv(a, b, true, true);
    case OP_DIVF: return floordiv(a, b, false, true);
    case OP_NEG:
        if (a.k == N_INT && a.i != INT64_MIN) return ni(-a.i);
        if (a.k == N_FLT) return nf(-a.f);
        return nb(big_neg(as_big(a)));
    case OP_POS: return a;
    case OP_ABS:
        if (a.k == N_FLT) return nf(fabs(a.f));
        if (a.k == N_INT && a.i != INT64_MIN) return ni(a.i < 0 ? -a.i : a.i);
        {
            Big *x = big_neg(as_big(a));
            x->neg = false;
            return nb(x);
        }
    case OP_SIGN:
        if (a.k == N_FLT) return nf(a.f > 0 ? 1.0 : a.f < 0 ? -1.0 : 0.0);
        if (a.k == N_INT) return ni(a.i > 0 ? 1 : a.i < 0 ? -1 : 0);
        return ni(a.b->neg ? -1 : 1);
    case OP_MIN: return num_cmp(a, b) <= 0 ? a : b;
    case OP_MAX: return num_cmp(a, b) >= 0 ? a : b;
    case OP_SQRT:
        if (as_f(a) < 0) eval_error("undefined");
        return nf(sqrt(as_f(a)));
    case OP_SIN: return nf(sin(as_f(a)));
    case OP_COS: return nf(cos(as_f(a)));
    case OP_TAN: return check_f(tan(as_f(a)));
    case OP_COT: return check_f(1.0 / tan(as_f(a)));
    case OP_ASIN: return check_f(asin(as_f(a)));
    case OP_ACOS: return check_f(acos(as_f(a)));
    case OP_ATAN: return nf(atan(as_f(a)));
    case OP_ATAN2:
    case OP_ATAN2B:
        if (as_f(a) == 0 && as_f(b) == 0) eval_error("undefined");
        return nf(atan2(as_f(a), as_f(b)));
    case OP_SINH: return check_f(sinh(as_f(a)));
    case OP_COSH: return check_f(cosh(as_f(a)));
    case OP_TANH: return nf(tanh(as_f(a)));
    case OP_ASINH: return nf(asinh(as_f(a)));
    case OP_ACOSH: return check_f(acosh(as_f(a)));
    case OP_ATANH: return check_f(atanh(as_f(a)));
    case OP_EXP: return check_f(exp(as_f(a)));
    case OP_LOG:
        if (as_f(a) <= 0) {
            if (a.k != N_FLT && as_f(a) == 0) eval_error("undefined");
            eval_error("undefined");
        }
        return nf(log(as_f(a)));
    case OP_LOG2ARG:
        if (as_f(a) <= 0 || as_f(b) <= 0) eval_error("undefined");
        return check_f(log(as_f(b)) / log(as_f(a)));
    case OP_LOG2:
        if (as_f(a) <= 0) eval_error("undefined");
        return nf(log2(as_f(a)));
    case OP_COPYSIGN: return nf(copysign(as_f(a), as_f(b)));
    case OP_POW:
    case OP_CARET:
        if (a.k != N_FLT && b.k != N_FLT) {
            if (b.k == N_BIG) resource_error("memory");
            if (b.i < 0) {
                if (a.k == N_INT && a.i == 1) return ni(1);
                if (a.k == N_INT && a.i == -1) return ni(b.i % 2 ? -1 : 1);
                if (op == OP_POW) return check_f(pow(as_f(a), as_f(b)));
                if (a.k == N_INT && a.i == 0) eval_error("zero_divisor");
                type_error("float", make_int(a.i));
            }
            return ipow(a, b.i);
        }
        if (op == OP_CARET) type_error("integer", num_to_term(a.k == N_FLT ? a : b));
        return check_f(pow(as_f(a), as_f(b)));
    case OP_FLOAT: return nf(as_f(a));
    case OP_INTEGER:
        if (a.k != N_FLT) return a;
        return int_result_f(round(a.f));
    case OP_FIP: return nf(trunc(as_f(a)));
    case OP_FFP: return nf(as_f(a) - trunc(as_f(a)));
    case OP_TRUNC:
        if (a.k != N_FLT) return a;
        return int_result_f(trunc(a.f));
    case OP_ROUND:
        if (a.k != N_FLT) return a;
        return int_result_f(round(a.f));
    case OP_CEIL:
        if (a.k != N_FLT) return a;
        return int_result_f(ceil(a.f));
    case OP_FLOOR:
        if (a.k != N_FLT) return a;
        return int_result_f(floor(a.f));
    case OP_SHR:
    case OP_SHL: {
        need_intn(a);
        need_intn(b);
        if (b.k != N_INT) resource_error("memory");
        sint s = b.i;
        bool left = op == OP_SHL;
        if (s < 0) {
            s = -s;
            left = !left;
        }
        if (left) {
            if (a.k == N_INT && s < 62) {
                sint lim = (sint)1 << (62 - s);
                if (a.i < lim && a.i > -lim) return ni(a.i * ((sint)1 << s));
            }
            return nb(big_mul(as_big(a), as_big(ipow(ni(2), s))));
        }
        if (a.k == N_INT) return ni(s >= 63 ? (a.i < 0 ? -1 : 0) : a.i >> s);
        return floordiv(a, ipow(ni(2), s), false, true);
    }
    case OP_AND:
    case OP_OR:
    case OP_XOR:
        need_intn(a);
        need_intn(b);
        if (a.k != N_INT || b.k != N_INT) repr_error("int64");
        return ni(op == OP_AND ? (a.i & b.i) : op == OP_OR ? (a.i | b.i) : (a.i ^ b.i));
    case OP_NOT:
        need_intn(a);
        if (a.k != N_INT) repr_error("int64");
        return ni(~a.i);
    case OP_MSB:
        need_intn(a);
        if (a.k == N_INT) {
            if (a.i <= 0) type_error("not_less_than_one", make_int(a.i));
            return ni(63 - __builtin_clzll((uint64_t)a.i));
        }
        return ni((sint)(a.b->n - 1) * 32 + 31 - __builtin_clz(a.b->l[a.b->n - 1]));
    case OP_LSB:
        need_intn(a);
        if (a.k != N_INT || a.i <= 0) repr_error("int64");
        return ni(__builtin_ctzll((uint64_t)a.i));
    case OP_POPCOUNT:
        need_intn(a);
        if (a.k != N_INT) repr_error("int64");
        return ni(__builtin_popcountll((uint64_t)a.i));
    case OP_GCD: return gcd(a, b);
    case OP_SUCC: return apply(OP_ADD, a, ni(1));
    case OP_RANDOM:
        need_intn(a);
        if (a.k != N_INT || a.i <= 0) dom_error("positive_integer", num_to_term(a));
        return ni((sint)(pl_random() % (uint64_t)a.i));
    case OP_RANDOMF: return nf((double)(pl_random() >> 11) / 9007199254740992.0);
    case OP_TRUNCATE2: return apply(OP_TRUNC, a, b);
    }
    return a;
}

static double cputime(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    static double start = -1;
    double now = ts.tv_sec + ts.tv_nsec / 1e9;
    if (start < 0) start = now;
    return now - start;
}
double pl_cputime(void) { return cputime(); }

static Num eval(term t, int depth) {
    t = deref(t);
    if (depth > 100000) resource_error("stack");
    switch (TAG(t)) {
    case TAG_INT: return ni(INTVAL(t));
    case TAG_REF: inst_error();
    case TAG_BOX:
        if (is_string(t)) {
            size_t n;
            const char *s = string_data(t, &n);
            if (n == 1) return ni((uint8_t)s[0]);
            type_error("evaluable", t);
        }
        return num_of_term(t);
    case TAG_ATM: {
        const char *n = ANAME(t);
        if (!strcmp(n, "pi")) return nf(M_PI);
        if (!strcmp(n, "e")) return nf(M_E);
        if (!strcmp(n, "inf") || !strcmp(n, "infinite")) return nf(INFINITY);
        if (!strcmp(n, "nan")) return nf(NAN);
        if (!strcmp(n, "epsilon")) return nf(2.220446049250313e-16);
        if (!strcmp(n, "max_tagged_integer")) return ni(SMALL_MAX);
        if (!strcmp(n, "min_tagged_integer")) return ni(SMALL_MIN);
        if (!strcmp(n, "random")) return ni((sint)(pl_random() >> 2));
        if (!strcmp(n, "random_float")) return apply(OP_RANDOMF, ni(0), ni(0));
        if (!strcmp(n, "cputime")) return nf(cputime());
        if (!strcmp(n, "realtime")) return ni((sint)time(NULL));
        if (!strcmp(n, "max_integer")) return ni(INT64_MAX);
        if (!strcmp(n, "min_integer")) return ni(INT64_MIN);
        if (!strcmp(n, "[]")) type_error("evaluable", t);
        term pi[2] = {t, MKINT(0)};
        type_error("evaluable", make_struct(f_slash, pi));
    }
    case TAG_STR: {
        uint32_t f = (uint32_t)VAL(H[VAL(t)]);
        if (f == f_dot && deref(H[VAL(t) + 2]) == a_nil) return eval(H[VAL(t) + 1], depth + 1);
        int op = arith_op_of(f);
        if (op < 0) {
            term pi[2] = {MK(TAG_ATM, functors[f].atom), MKINT(functors[f].arity)};
            type_error("evaluable", make_struct(f_slash, pi));
        }
        Num a = ni(0), b = ni(0);
        if (functors[f].arity >= 1) a = eval(H[VAL(t) + 1], depth + 1);
        if (functors[f].arity >= 2) b = eval(H[VAL(t) + 2], depth + 1);
        return apply(op, a, b);
    }
    }
    type_error("evaluable", t);
}

term eval_to_term(term expr) {
    Num n = eval(expr, 0);
    term r = num_to_term(n);
    arith_reset();
    return r;
}

int arith_compare(term a, term b) {
    Num x = eval(a, 0), y = eval(b, 0);
    int c = num_cmp(x, y);
    arith_reset();
    return c;
}

// --- the compiled-code evaluation stack (compile.c emits E_* ops) ---
static Num *es;
static size_t es_top, es_cap;
void es_push_term(term t) {
    if (es_top == es_cap) {
        es_cap = es_cap ? es_cap * 2 : 64;
        es = realloc(es, es_cap * sizeof(Num));
    }
    es[es_top++] = eval(t, 0);
}
void es_op(int op, int arity) {
    Num b = arity >= 2 ? es[--es_top] : ni(0);
    Num a = arity >= 1 ? es[--es_top] : ni(0);
    if (es_top == es_cap) {
        es_cap = es_cap ? es_cap * 2 : 64;
        es = realloc(es, es_cap * sizeof(Num));
    }
    es[es_top++] = apply(op, a, b);
}
term es_pop_term(void) {
    term r = num_to_term(es[--es_top]);
    if (!es_top) arith_reset();
    return r;
}
int es_compare(void) { // pops two
    Num b = es[--es_top], a = es[--es_top];
    int c = num_cmp(a, b);
    if (!es_top) arith_reset();
    return c;
}
void es_clear(void) {
    es_top = 0;
    arith_reset();
}

void arith_init(void) {
    fun_op_n = 0;
    for (size_t i = 0; i < sizeof opdefs / sizeof opdefs[0]; i++) {
        uint32_t f = functor_of(intern_z(opdefs[i].name), (uint32_t)opdefs[i].arity);
        if (f >= fun_op_n) {
            size_t n = f + 1;
            fun_op = realloc(fun_op, n * sizeof(int));
            memset(fun_op + fun_op_n, 0, (n - fun_op_n) * sizeof(int));
            fun_op_n = n;
        }
        fun_op[f] = opdefs[i].op + 1;
    }
}

// integer formatting for the writer
void format_int(Buf *b, sint i) { buf_printf(b, "%lld", (long long)i); }

void format_big(Buf *b, term t) {
    size_t n;
    bool neg;
    const uint32_t *l = big_limbs(t, &n, &neg);
    big_format(b, l, n, neg);
}
