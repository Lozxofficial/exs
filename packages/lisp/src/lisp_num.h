// lisp_num.h: the numeric tower: fixnums, bignums, ratios and floats.

// ---------- magnitudes (little-endian arrays of 32-bit digits) ----------
static size_t mag_trim(const uint32_t *d, size_t n) {
    while (n && !d[n - 1]) n--;
    return n;
}
static int mag_cmp(const uint32_t *a, size_t an, const uint32_t *b, size_t bn) {
    an = mag_trim(a, an);
    bn = mag_trim(b, bn);
    if (an != bn) return an < bn ? -1 : 1;
    for (size_t i = an; i-- > 0;)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

typedef struct { uint32_t *d; size_t n; bool neg; uint32_t small[2]; } Big;

// A temporary bignum view of an integer (fixnums use the small buffer).
static void to_big(V x, Big *b) {
    if (IS_FIX(x)) {
        int64_t v = FIX(x);
        b->neg = v < 0;
        uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        b->small[0] = (uint32_t)m;
        b->small[1] = (uint32_t)(m >> 32);
        b->d = b->small;
        b->n = mag_trim(b->small, 2);
    } else {
        b->d = x->u.big.d;
        b->n = x->u.big.n;
        b->neg = x->flags & F_NEG;
    }
}

// Makes an integer from a magnitude (takes ownership of d).
static V make_int(uint32_t *d, size_t n, bool neg) {
    n = mag_trim(d, n);
    if (n <= 2) {
        uint64_t m = n == 0 ? 0 : n == 1 ? d[0] : ((uint64_t)d[1] << 32 | d[0]);
        if (m <= (uint64_t)FIX_MAX) {
            free(d);
            return MKFIX(neg ? -(int64_t)m : (int64_t)m);
        }
        if (neg && m == (uint64_t)FIX_MAX + 1) {
            free(d);
            return MKFIX(FIX_MIN);
        }
    }
    V v = alloc(T_BIGNUM);
    v->u.big.d = d;
    v->u.big.n = n;
    if (neg && n) v->flags |= F_NEG;
    return v;
}

static V int_from_u64(uint64_t m, bool neg) {
    uint32_t *d = xmalloc(2 * sizeof(uint32_t));
    d[0] = (uint32_t)m;
    d[1] = (uint32_t)(m >> 32);
    return make_int(d, 2, neg);
}
static V int_from_i64(int64_t v) {
    if (v >= FIX_MIN && v <= FIX_MAX) return MKFIX(v);
    return int_from_u64(v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v, v < 0);
}

static uint32_t *mag_addv(const Big *a, const Big *b, size_t *rn) {
    size_t n = (a->n > b->n ? a->n : b->n) + 1;
    uint32_t *r = xmalloc(n * sizeof(uint32_t));
    uint64_t carry = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t s = carry + (i < a->n ? a->d[i] : 0) + (i < b->n ? b->d[i] : 0);
        r[i] = (uint32_t)s;
        carry = s >> 32;
    }
    *rn = n;
    return r;
}
// |a| - |b|, requires |a| >= |b|
static uint32_t *mag_subv(const Big *a, const Big *b, size_t *rn) {
    uint32_t *r = xmalloc((a->n ? a->n : 1) * sizeof(uint32_t));
    int64_t borrow = 0;
    for (size_t i = 0; i < a->n; i++) {
        int64_t s = (int64_t)a->d[i] - (i < b->n ? b->d[i] : 0) - borrow;
        borrow = s < 0;
        r[i] = (uint32_t)(s + (borrow ? ((int64_t)1 << 32) : 0));
    }
    *rn = a->n;
    return r;
}

static V big_add(const Big *a, const Big *b) {
    size_t n;
    uint32_t *r;
    if (a->neg == b->neg) {
        r = mag_addv(a, b, &n);
        return make_int(r, n, a->neg);
    }
    int c = mag_cmp(a->d, a->n, b->d, b->n);
    if (c == 0) return MKFIX(0);
    if (c > 0) {
        r = mag_subv(a, b, &n);
        return make_int(r, n, a->neg);
    }
    r = mag_subv(b, a, &n);
    return make_int(r, n, b->neg);
}

static V int_add(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) {
        int64_t r = FIX(a) + FIX(b); // cannot overflow int64 (63-bit operands)
        return int_from_i64(r);
    }
    Big x, y;
    to_big(a, &x);
    to_big(b, &y);
    return big_add(&x, &y);
}
static V int_neg(V a) {
    if (IS_FIX(a)) return int_from_i64(-FIX(a));
    Big x;
    to_big(a, &x);
    uint32_t *d = xmalloc(x.n * sizeof(uint32_t));
    memcpy(d, x.d, x.n * sizeof(uint32_t));
    return make_int(d, x.n, !x.neg);
}
static V int_sub(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) return int_from_i64(FIX(a) - FIX(b));
    Big x, y;
    to_big(a, &x);
    to_big(b, &y);
    y.neg = !y.neg;
    return big_add(&x, &y);
}
static V int_mul(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) {
        int64_t r;
        if (!__builtin_mul_overflow(FIX(a), FIX(b), &r)) return int_from_i64(r);
    }
    Big x, y;
    to_big(a, &x);
    to_big(b, &y);
    size_t n = x.n + y.n + 1;
    uint32_t *r = calloc(n, sizeof(uint32_t));
    for (size_t i = 0; i < x.n; i++) {
        uint64_t carry = 0;
        for (size_t j = 0; j < y.n; j++) {
            uint64_t t = (uint64_t)x.d[i] * y.d[j] + r[i + j] + carry;
            r[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        size_t k = i + y.n;
        while (carry) {
            uint64_t t = (uint64_t)r[k] + carry;
            r[k++] = (uint32_t)t;
            carry = t >> 32;
        }
    }
    return make_int(r, n, x.neg != y.neg);
}
static int int_sign(V a) {
    if (IS_FIX(a)) return FIX(a) < 0 ? -1 : FIX(a) > 0;
    return (a->flags & F_NEG) ? -1 : 1;
}
static int int_cmp(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) return FIX(a) < FIX(b) ? -1 : FIX(a) > FIX(b);
    Big x, y;
    to_big(a, &x);
    to_big(b, &y);
    if (x.neg != y.neg) return x.neg ? -1 : 1;
    int c = mag_cmp(x.d, x.n, y.d, y.n);
    return x.neg ? -c : c;
}
static bool int_zerop(V a) { return a == MKFIX(0); }

static _Noreturn void div_by_zero(V op, V a, V b) {
    signal_error(make_condition("DIVISION-BY-ZERO",
                                list(4, intern_kw("OPERATION"), op, intern_kw("OPERANDS"), list(2, a, b))));
}

// Truncating division of magnitudes: q = a / b, r = a % b.
static void mag_divmod(const Big *a, const Big *b, uint32_t **q, size_t *qn, uint32_t **r, size_t *rn) {
    size_t an = a->n;
    *q = calloc(an ? an : 1, sizeof(uint32_t));
    *qn = an ? an : 1;
    if (b->n == 1) {
        uint64_t rem = 0;
        for (size_t i = an; i-- > 0;) {
            uint64_t cur = rem << 32 | a->d[i];
            (*q)[i] = (uint32_t)(cur / b->d[0]);
            rem = cur % b->d[0];
        }
        *r = xmalloc(sizeof(uint32_t));
        (*r)[0] = (uint32_t)rem;
        *rn = 1;
        return;
    }
    // shift-subtract, one bit at a time
    size_t n = b->n + 1;
    uint32_t *rem = calloc(n, sizeof(uint32_t));
    for (size_t bit = an * 32; bit-- > 0;) {
        // rem = rem << 1 | bit
        uint32_t carry = (a->d[bit / 32] >> (bit % 32)) & 1;
        for (size_t i = 0; i < n; i++) {
            uint32_t nc = rem[i] >> 31;
            rem[i] = rem[i] << 1 | carry;
            carry = nc;
        }
        if (mag_cmp(rem, n, b->d, b->n) >= 0) {
            int64_t borrow = 0;
            for (size_t i = 0; i < n; i++) {
                int64_t s = (int64_t)rem[i] - (i < b->n ? b->d[i] : 0) - borrow;
                borrow = s < 0;
                rem[i] = (uint32_t)(s + (borrow ? ((int64_t)1 << 32) : 0));
            }
            (*q)[bit / 32] |= 1u << (bit % 32);
        }
    }
    *r = rem;
    *rn = n;
}

// truncate: quotient toward zero, remainder with the sign of a
static void int_truncate(V a, V b, V *q, V *r) {
    if (int_zerop(b)) div_by_zero(intern("TRUNCATE"), a, b);
    if (IS_FIX(a) && IS_FIX(b)) {
        int64_t x = FIX(a), y = FIX(b);
        *q = int_from_i64(x / y);
        *r = MKFIX(x % y);
        return;
    }
    Big x, y;
    to_big(a, &x);
    to_big(b, &y);
    uint32_t *qd, *rd;
    size_t qn, rn;
    mag_divmod(&x, &y, &qd, &qn, &rd, &rn);
    *q = make_int(qd, qn, x.neg != y.neg);
    *r = make_int(rd, rn, x.neg);
}
static void int_floor(V a, V b, V *q, V *r) {
    int_truncate(a, b, q, r);
    if (!int_zerop(*r) && (int_sign(*r) != int_sign(b))) {
        *q = int_sub(*q, MKFIX(1));
        *r = int_add(*r, b);
    }
}
static V int_gcd(V a, V b) {
    if (int_sign(a) < 0) a = int_neg(a);
    if (int_sign(b) < 0) b = int_neg(b);
    while (!int_zerop(b)) {
        if (IS_FIX(a) && IS_FIX(b)) {
            int64_t x = FIX(a), y = FIX(b);
            while (y) { int64_t t = x % y; x = y; y = t; }
            return MKFIX(x);
        }
        V q, r;
        int_truncate(a, b, &q, &r);
        a = b;
        b = r;
    }
    return a;
}

static double int_to_double(V a) {
    if (IS_FIX(a)) return (double)FIX(a);
    double d = 0;
    for (size_t i = a->u.big.n; i-- > 0;) d = d * 4294967296.0 + a->u.big.d[i];
    return (a->flags & F_NEG) ? -d : d;
}

static V double_to_int(double d) {
    if (isnan(d) || isinf(d)) lerror("cannot convert ~S to an integer", make_float(d));
    d = trunc(d);
    if (fabs(d) < 4e18) return int_from_i64((int64_t)d);
    bool neg = d < 0;
    d = fabs(d);
    int e;
    double m = frexp(d, &e); // d = m * 2^e, 0.5 <= m < 1
    // take 53 bits of mantissa, then shift
    uint64_t mant = (uint64_t)ldexp(m, 53);
    V r = int_from_u64(mant, false);
    int shift = e - 53;
    V two = MKFIX(2);
    while (shift-- > 0) r = int_mul(r, two);
    return neg ? int_neg(r) : r;
}

// ---------- integers as text ----------
static V int_to_string(V a, int base) {
    char buf[80];
    static const char digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    if (IS_FIX(a)) {
        int64_t v = FIX(a);
        uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        int i = 79;
        buf[i] = 0;
        do { buf[--i] = digits[m % base]; m /= base; } while (m);
        if (v < 0) buf[--i] = '-';
        return mkstr(buf + i);
    }
    // repeated division of a copy of the magnitude
    size_t n = a->u.big.n;
    uint32_t *d = xmalloc(n * sizeof(uint32_t));
    memcpy(d, a->u.big.d, n * sizeof(uint32_t));
    V out = make_buffer();
    while (n) {
        uint64_t rem = 0;
        for (size_t i = n; i-- > 0;) {
            uint64_t cur = rem << 32 | d[i];
            d[i] = (uint32_t)(cur / base);
            rem = cur % base;
        }
        str_push(out, digits[rem]);
        n = mag_trim(d, n);
    }
    free(d);
    if (a->flags & F_NEG) str_push(out, '-');
    // reverse
    char *s = out->u.str.s;
    for (size_t i = 0, j = out->u.str.len - 1; i < j; i++, j--) {
        char t = s[i]; s[i] = s[j]; s[j] = t;
    }
    out->flags = 0;
    return out;
}

// Parses digits in base; returns NULL if s is not an integer.
static V parse_int(const char *s, size_t n, int base) {
    size_t i = 0;
    bool neg = false;
    if (i < n && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
    if (i == n) return NULL;
    V r = MKFIX(0), b = MKFIX(base);
    int64_t acc = 0;
    int accn = 0;
    for (; i < n; i++) {
        int c = toupper((unsigned char)s[i]), dv;
        if (c >= '0' && c <= '9') dv = c - '0';
        else if (c >= 'A' && c <= 'Z') dv = c - 'A' + 10;
        else return NULL;
        if (dv >= base) return NULL;
        // accumulate small chunks in acc to avoid bignum work per digit
        acc = acc * base + dv;
        if (++accn == 12) {
            int64_t p = 1;
            for (int k = 0; k < accn; k++) p *= base;
            r = int_add(int_mul(r, MKFIX(p)), MKFIX(acc));
            acc = 0;
            accn = 0;
        }
    }
    if (accn) {
        int64_t p = 1;
        for (int k = 0; k < accn; k++) p *= base;
        r = int_add(int_mul(r, MKFIX(p)), MKFIX(acc));
    }
    (void)b;
    return neg ? int_neg(r) : r;
}

// ---------- the tower ----------
static bool integerp(V x) { return IS_FIX(x) || (IS_PTR(x) && x->type == T_BIGNUM); }
static bool rationalp(V x) { return integerp(x) || (IS_PTR(x) && x->type == T_RATIO); }
static bool floatp(V x) { return IS_PTR(x) && x->type == T_FLOAT; }
static bool numberp(V x) { return rationalp(x) || floatp(x); }

static V check_num(V x) {
    if (!numberp(x)) type_error(x, "NUMBER");
    return x;
}
static V check_int(V x) {
    if (!integerp(x)) type_error(x, "INTEGER");
    return x;
}
static int64_t fixval(V x) {
    if (!IS_FIX(x)) type_error(x, "FIXNUM");
    return FIX(x);
}

static V make_ratio(V n, V d) {
    if (int_zerop(d)) div_by_zero(intern("/"), n, d);
    if (int_sign(d) < 0) { n = int_neg(n); d = int_neg(d); }
    V g = int_gcd(n, d);
    if (g != MKFIX(1)) {
        V r;
        int_truncate(n, g, &n, &r);
        int_truncate(d, g, &d, &r);
    }
    if (d == MKFIX(1)) return n;
    V v = alloc(T_RATIO);
    v->u.rat.num = n;
    v->u.rat.den = d;
    return v;
}
static V numer(V x) { return integerp(x) ? x : x->u.rat.num; }
static V denom(V x) { return integerp(x) ? MKFIX(1) : x->u.rat.den; }

static double to_double(V x) {
    if (IS_FIX(x)) return (double)FIX(x);
    switch (x->type) {
    case T_FLOAT: return x->u.num;
    case T_BIGNUM: return int_to_double(x);
    case T_RATIO: {
        double n = int_to_double(x->u.rat.num), d = int_to_double(x->u.rat.den);
        if (isinf(n) || isinf(d)) {
            // scale both down
            V q, r;
            int_truncate(x->u.rat.num, x->u.rat.den, &q, &r);
            return int_to_double(q) + int_to_double(r) / int_to_double(x->u.rat.den);
        }
        return n / d;
    }
    }
    type_error(x, "REAL");
}

enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV };

static V arith(int op, V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) {
        int64_t x = FIX(a), y = FIX(b), r;
        switch (op) {
        case OP_ADD: return int_from_i64(x + y);
        case OP_SUB: return int_from_i64(x - y);
        case OP_MUL:
            if (!__builtin_mul_overflow(x, y, &r)) return int_from_i64(r);
            return int_mul(a, b);
        case OP_DIV:
            if (y && x % y == 0) return int_from_i64(x / y);
            return make_ratio(a, b);
        }
    }
    check_num(a);
    check_num(b);
    if (floatp(a) || floatp(b)) {
        double x = to_double(a), y = to_double(b);
        switch (op) {
        case OP_ADD: return make_float(x + y);
        case OP_SUB: return make_float(x - y);
        case OP_MUL: return make_float(x * y);
        default:
            if (y == 0) div_by_zero(intern("/"), a, b);
            return make_float(x / y);
        }
    }
    if (integerp(a) && integerp(b)) {
        switch (op) {
        case OP_ADD: return int_add(a, b);
        case OP_SUB: return int_sub(a, b);
        case OP_MUL: return int_mul(a, b);
        default: return make_ratio(a, b);
        }
    }
    V an = numer(a), ad = denom(a), bn = numer(b), bd = denom(b);
    switch (op) {
    case OP_ADD: return make_ratio(int_add(int_mul(an, bd), int_mul(bn, ad)), int_mul(ad, bd));
    case OP_SUB: return make_ratio(int_sub(int_mul(an, bd), int_mul(bn, ad)), int_mul(ad, bd));
    case OP_MUL: return make_ratio(int_mul(an, bn), int_mul(ad, bd));
    default:
        if (int_zerop(bn)) div_by_zero(intern("/"), a, b);
        return make_ratio(int_mul(an, bd), int_mul(ad, bn));
    }
}

static int num_cmp(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) return FIX(a) < FIX(b) ? -1 : FIX(a) > FIX(b);
    check_num(a);
    check_num(b);
    if (floatp(a) || floatp(b)) {
        double x = to_double(a), y = to_double(b);
        return x < y ? -1 : x > y;
    }
    if (integerp(a) && integerp(b)) return int_cmp(a, b);
    return int_cmp(int_mul(numer(a), denom(b)), int_mul(numer(b), denom(a)));
}

static int num_sign(V a) {
    if (IS_FIX(a)) return FIX(a) < 0 ? -1 : FIX(a) > 0;
    check_num(a);
    if (floatp(a)) return a->u.num < 0 ? -1 : a->u.num > 0;
    return int_sign(numer(a));
}

static bool num_zerop(V a) { return num_sign(a) == 0; }

static V num_neg(V a) { return arith(OP_SUB, MKFIX(0), a); }

// floor/ceiling/truncate/round of a/b: quotient and remainder
enum { R_FLOOR, R_CEILING, R_TRUNCATE, R_ROUND };
static void num_round(int mode, V a, V b, V *q, V *r) {
    check_num(a);
    check_num(b);
    if (floatp(a) || floatp(b)) {
        double x = to_double(a), y = to_double(b);
        if (y == 0) div_by_zero(intern("FLOOR"), a, b);
        double t = x / y, qq;
        switch (mode) {
        case R_FLOOR: qq = floor(t); break;
        case R_CEILING: qq = ceil(t); break;
        case R_TRUNCATE: qq = trunc(t); break;
        default: {
            qq = floor(t + 0.5);
            if (qq - t == 0.5 && fmod(qq, 2) != 0) qq -= 1; // to even
        }
        }
        *q = double_to_int(qq);
        *r = make_float(x - qq * y);
        return;
    }
    // rationals: a/b = n/d
    V n = arith(OP_DIV, a, b);
    V num = numer(n), den = denom(n), qq, rr;
    int_truncate(num, den, &qq, &rr);
    if (!int_zerop(rr)) {
        bool neg = int_sign(num) < 0;
        switch (mode) {
        case R_FLOOR: if (neg) qq = int_sub(qq, MKFIX(1)); break;
        case R_CEILING: if (!neg) qq = int_add(qq, MKFIX(1)); break;
        case R_TRUNCATE: break;
        default: {
            // compare 2|rr| with den
            V twice = int_mul(MKFIX(2), int_sign(rr) < 0 ? int_neg(rr) : rr);
            int c = int_cmp(twice, den);
            if (c > 0 || (c == 0 && (IS_FIX(qq) ? (FIX(qq) & 1) : (qq->u.big.d[0] & 1))))
                qq = neg ? int_sub(qq, MKFIX(1)) : int_add(qq, MKFIX(1));
        }
        }
    }
    *q = qq;
    *r = arith(OP_SUB, a, arith(OP_MUL, qq, b));
}

static V num_expt(V base, V power) {
    if (integerp(power) && rationalp(base)) {
        bool neg = int_sign(power) < 0;
        V p = neg ? int_neg(power) : power;
        V result = MKFIX(1), b = base;
        while (!int_zerop(p)) {
            V q, r;
            int_truncate(p, MKFIX(2), &q, &r);
            if (r != MKFIX(0)) result = arith(OP_MUL, result, b);
            p = q;
            if (!int_zerop(p)) b = arith(OP_MUL, b, b);
        }
        return neg ? arith(OP_DIV, MKFIX(1), result) : result;
    }
    if (integerp(power) && floatp(base)) return make_float(pow(base->u.num, to_double(power)));
    return make_float(pow(to_double(base), to_double(power)));
}

static V isqrt_int(V n) {
    if (int_sign(n) < 0) type_error(n, "(INTEGER 0 *)");
    if (IS_FIX(n)) {
        int64_t v = FIX(n), r = (int64_t)sqrt((double)v);
        while (r * r > v) r--;
        while ((r + 1) * (r + 1) <= v) r++;
        return MKFIX(r);
    }
    // Newton's method
    V x = double_to_int(sqrt(int_to_double(n)));
    for (;;) {
        V q, r;
        int_truncate(n, x, &q, &r);
        V y;
        int_truncate(int_add(x, q), MKFIX(2), &y, &r);
        if (int_cmp(y, x) >= 0) {
            // x is close: fix up
            while (int_cmp(int_mul(x, x), n) > 0) x = int_sub(x, MKFIX(1));
            while (int_cmp(int_mul(int_add(x, MKFIX(1)), int_add(x, MKFIX(1))), n) <= 0) x = int_add(x, MKFIX(1));
            return x;
        }
        x = y;
    }
}

// Bitwise operations on integers via two's complement on 64 bits when they
// fit, else on bignum digit arrays.
static V int_logop(int op, V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) {
        int64_t x = FIX(a), y = FIX(b);
        return MKFIX(op == 0 ? (x & y) : op == 1 ? (x | y) : (x ^ y));
    }
    // two's complement over enough digits
    Big x, y;
    to_big(a, &x);
    to_big(b, &y);
    size_t n = (x.n > y.n ? x.n : y.n) + 1;
    uint32_t *ta = calloc(n, 4), *tb = calloc(n, 4), *r = calloc(n, 4);
    for (size_t i = 0; i < x.n; i++) ta[i] = x.d[i];
    for (size_t i = 0; i < y.n; i++) tb[i] = y.d[i];
    uint32_t *t[2] = {ta, tb};
    bool negs[2] = {x.neg, y.neg};
    for (int k = 0; k < 2; k++)
        if (negs[k]) {
            uint64_t c = 1;
            for (size_t i = 0; i < n; i++) {
                uint64_t s = (uint64_t)(uint32_t)~t[k][i] + c;
                t[k][i] = (uint32_t)s;
                c = s >> 32;
            }
        }
    for (size_t i = 0; i < n; i++) r[i] = op == 0 ? (ta[i] & tb[i]) : op == 1 ? (ta[i] | tb[i]) : (ta[i] ^ tb[i]);
    bool neg = r[n - 1] >> 31;
    if (neg) {
        uint64_t c = 1;
        for (size_t i = 0; i < n; i++) {
            uint64_t s = (uint64_t)(uint32_t)~r[i] + c;
            r[i] = (uint32_t)s;
            c = s >> 32;
        }
    }
    free(ta);
    free(tb);
    return make_int(r, n, neg);
}

static V int_ash(V a, int64_t count) {
    if (count >= 0) {
        if (IS_FIX(a) && count < 62) {
            int64_t v = FIX(a);
            if (v == 0) return a;
            int64_t r = v << count;
            if ((r >> count) == v && r >= FIX_MIN && r <= FIX_MAX) return MKFIX(r);
        }
        V r = a;
        while (count >= 30) { r = int_mul(r, MKFIX((int64_t)1 << 30)); count -= 30; }
        return int_mul(r, MKFIX((int64_t)1 << count));
    }
    count = -count;
    if (IS_FIX(a)) return MKFIX(count >= 63 ? (FIX(a) < 0 ? -1 : 0) : FIX(a) >> count);
    V q, r;
    V p = int_ash(MKFIX(1), count);
    int_floor(a, p, &q, &r);
    return q;
}

static V num_to_string(V n, int base) {
    if (integerp(n)) return int_to_string(n, base);
    if (IS_PTR(n) && n->type == T_RATIO) {
        V s = int_to_string(n->u.rat.num, base), d = int_to_string(n->u.rat.den, base);
        str_push(s, '/');
        str_append(s, d->u.str.s, d->u.str.len);
        return s;
    }
    double d = n->u.num;
    char buf[64];
    if (isnan(d)) return mkstr("#<NaN>");
    if (isinf(d)) return mkstr(d > 0 ? "#.SB-EXT:DOUBLE-FLOAT-POSITIVE-INFINITY" : "#.SB-EXT:DOUBLE-FLOAT-NEGATIVE-INFINITY");
    // shortest digits that read back the same
    int prec;
    for (prec = 1; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
        if (strtod(buf, NULL) == d) break;
    }
    // buf is d.ddde[+-]XX; decide on fixed or exponent notation
    char mant[32];
    int exp10;
    {
        char *e = strchr(buf, 'e');
        exp10 = atoi(e + 1);
        size_t k = 0;
        for (char *p = buf; p < e; p++)
            if (isdigit((unsigned char)*p)) mant[k++] = *p;
        mant[k] = 0;
    }
    bool neg = d < 0 || (d == 0 && signbit(d));
    int nd = (int)strlen(mant);
    char out[96];
    int o = 0;
    if (neg) out[o++] = '-';
    if (exp10 >= -3 && exp10 < 7) {
        if (exp10 < 0) {
            out[o++] = '0';
            out[o++] = '.';
            for (int i = -1; i > exp10; i--) out[o++] = '0';
            for (int i = 0; i < nd; i++) out[o++] = mant[i];
        } else {
            for (int i = 0; i <= exp10; i++) out[o++] = i < nd ? mant[i] : '0';
            out[o++] = '.';
            if (nd > exp10 + 1)
                for (int i = exp10 + 1; i < nd; i++) out[o++] = mant[i];
            else out[o++] = '0';
        }
        out[o] = 0;
    } else {
        out[o++] = mant[0];
        out[o++] = '.';
        if (nd > 1) for (int i = 1; i < nd; i++) out[o++] = mant[i];
        else out[o++] = '0';
        o += snprintf(out + o, sizeof out - o, "e%d", exp10);
    }
    return mkstr(out);
}
