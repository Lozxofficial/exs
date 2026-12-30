// Numbers: ints of any size (small ones in an int64, big ones as limbs),
// float arithmetic, and exact conversions between floats and decimal text
// (repr gives the shortest digits that read back as the same float).
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "py.h"

// --- big integers: magnitude in 32-bit limbs ---

static Big *big_new(int cap) {
    Big *b = xmalloc(sizeof(Big));
    b->cap = cap > 1 ? cap : 1;
    b->d = xcalloc(b->cap, sizeof(uint32_t));
    b->n = 0;
    b->sign = 0;
    return b;
}

void big_free(Big *b) {
    if (!b) return;
    free(b->d);
    free(b);
}

static void big_reserve(Big *b, int n) {
    if (n > b->cap) {
        b->d = xrealloc(b->d, n * sizeof(uint32_t));
        memset(b->d + b->cap, 0, (n - b->cap) * sizeof(uint32_t));
        b->cap = n;
    }
}

static void big_norm(Big *b) {
    while (b->n && !b->d[b->n - 1]) b->n--;
    if (!b->n) b->sign = 0;
}

static Big *big_from_i64(int64_t v) {
    Big *b = big_new(2);
    uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    b->d[0] = (uint32_t)m;
    b->d[1] = (uint32_t)(m >> 32);
    b->n = 2;
    b->sign = v < 0 ? -1 : 1;
    big_norm(b);
    return b;
}

static Big *big_from_u64(uint64_t m) {
    Big *b = big_new(2);
    b->d[0] = (uint32_t)m;
    b->d[1] = (uint32_t)(m >> 32);
    b->n = 2;
    b->sign = 1;
    big_norm(b);
    return b;
}

static Big *big_copy(Big *a) {
    Big *b = big_new(a->n);
    memcpy(b->d, a->d, a->n * sizeof(uint32_t));
    b->n = a->n;
    b->sign = a->sign;
    return b;
}

static int big_fits(Big *b, int64_t *v) {
    if (b->n > 2) return 0;
    uint64_t m = b->n ? b->d[0] : 0;
    if (b->n == 2) m |= (uint64_t)b->d[1] << 32;
    if (b->sign >= 0) {
        if (m > (uint64_t)INT64_MAX) return 0;
        *v = (int64_t)m;
    } else {
        if (m > (uint64_t)INT64_MAX + 1) return 0;
        *v = (int64_t)(0 - m);
    }
    return 1;
}

static int mag_cmp(Big *a, Big *b) {
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (int i = a->n - 1; i >= 0; i--)
        if (a->d[i] != b->d[i]) return a->d[i] < b->d[i] ? -1 : 1;
    return 0;
}

static Big *mag_add(Big *a, Big *b) {
    int n = (a->n > b->n ? a->n : b->n) + 1;
    Big *r = big_new(n);
    uint64_t carry = 0;
    for (int i = 0; i < n; i++) {
        uint64_t s = carry + (i < a->n ? a->d[i] : 0) + (i < b->n ? b->d[i] : 0);
        r->d[i] = (uint32_t)s;
        carry = s >> 32;
    }
    r->n = n;
    r->sign = 1;
    big_norm(r);
    return r;
}

static Big *mag_sub(Big *a, Big *b) {  // |a| >= |b|
    Big *r = big_new(a->n);
    int64_t borrow = 0;
    for (int i = 0; i < a->n; i++) {
        int64_t s = (int64_t)a->d[i] - borrow - (i < b->n ? b->d[i] : 0);
        borrow = s < 0;
        if (s < 0) s += (int64_t)1 << 32;
        r->d[i] = (uint32_t)s;
    }
    r->n = a->n;
    r->sign = 1;
    big_norm(r);
    return r;
}

static Big *big_add(Big *a, Big *b) {
    if (!a->sign) return big_copy(b);
    if (!b->sign) return big_copy(a);
    Big *r;
    if (a->sign == b->sign) {
        r = mag_add(a, b);
        if (r->n) r->sign = a->sign;
    } else if (mag_cmp(a, b) >= 0) {
        r = mag_sub(a, b);
        if (r->n) r->sign = a->sign;
    } else {
        r = mag_sub(b, a);
        if (r->n) r->sign = b->sign;
    }
    return r;
}

static Big *big_neg(Big *a) {
    Big *r = big_copy(a);
    r->sign = -r->sign;
    return r;
}

static Big *big_sub(Big *a, Big *b) {
    Big *nb = big_neg(b);
    Big *r = big_add(a, nb);
    big_free(nb);
    return r;
}

static Big *big_mul(Big *a, Big *b) {
    if (!a->sign || !b->sign) return big_new(1);
    Big *r = big_new(a->n + b->n);
    for (int i = 0; i < a->n; i++) {
        uint64_t carry = 0, ai = a->d[i];
        if (!ai) continue;
        for (int j = 0; j < b->n; j++) {
            uint64_t t = ai * b->d[j] + r->d[i + j] + carry;
            r->d[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        int k = i + b->n;
        while (carry) {
            uint64_t t = (uint64_t)r->d[k] + carry;
            r->d[k++] = (uint32_t)t;
            carry = t >> 32;
        }
    }
    r->n = a->n + b->n;
    r->sign = a->sign * b->sign;
    big_norm(r);
    return r;
}

static uint32_t mag_divmod_small(Big *a, uint32_t d, Big **q) {
    Big *r = big_new(a->n);
    uint64_t rem = 0;
    for (int i = a->n - 1; i >= 0; i--) {
        uint64_t cur = (rem << 32) | a->d[i];
        r->d[i] = (uint32_t)(cur / d);
        rem = cur % d;
    }
    r->n = a->n;
    r->sign = 1;
    big_norm(r);
    if (q) *q = r;
    else big_free(r);
    return (uint32_t)rem;
}

static int bitlen32(uint32_t x) { return x ? 32 - __builtin_clz(x) : 0; }

static int big_bitlen(Big *a) { return a->n ? (a->n - 1) * 32 + bitlen32(a->d[a->n - 1]) : 0; }

static Big *mag_shl(Big *a, int s) {
    int words = s / 32, bits = s % 32;
    Big *r = big_new(a->n + words + 1);
    for (int i = a->n - 1; i >= 0; i--) {
        uint64_t v = (uint64_t)a->d[i] << bits;
        r->d[i + words + 1] |= (uint32_t)(v >> 32);
        r->d[i + words] |= (uint32_t)v;
    }
    r->n = a->n + words + 1;
    r->sign = a->sign ? 1 : 0;
    big_norm(r);
    return r;
}

static Big *mag_shr(Big *a, int s) {
    int words = s / 32, bits = s % 32;
    if (words >= a->n) return big_new(1);
    Big *r = big_new(a->n - words);
    for (int i = 0; i < a->n - words; i++) {
        uint64_t v = a->d[i + words];
        if (i + words + 1 < a->n) v |= (uint64_t)a->d[i + words + 1] << 32;
        r->d[i] = (uint32_t)(v >> bits);
    }
    r->n = a->n - words;
    r->sign = 1;
    big_norm(r);
    return r;
}

// Knuth's algorithm D on magnitudes: q = |a| / |b|, r = |a| % |b|
static void mag_divmod(Big *a, Big *b, Big **q, Big **r) {
    if (mag_cmp(a, b) < 0) {
        *q = big_new(1);
        *r = big_copy(a);
        (*r)->sign = (*r)->n ? 1 : 0;
        return;
    }
    if (b->n == 1) {
        uint32_t rem = mag_divmod_small(a, b->d[0], q);
        *r = big_from_u64(rem);
        return;
    }
    int s = 32 - bitlen32(b->d[b->n - 1]);
    Big *u = mag_shl(a, s), *v = mag_shl(b, s);
    int n = v->n, m = a->n + 1 - n;
    big_reserve(u, a->n + 2);
    u->n = a->n + 1;
    Big *qq = big_new(m + 1);
    uint64_t B = (uint64_t)1 << 32;
    for (int j = m - 1; j >= 0; j--) {
        uint64_t num = ((uint64_t)u->d[j + n] << 32) | u->d[j + n - 1];
        uint64_t qhat = num / v->d[n - 1], rhat = num % v->d[n - 1];
        while (qhat >= B || qhat * v->d[n - 2] > ((rhat << 32) | u->d[j + n - 2])) {
            qhat--;
            rhat += v->d[n - 1];
            if (rhat >= B) break;
        }
        int64_t borrow = 0;
        uint64_t carry = 0;
        for (int i = 0; i < n; i++) {
            uint64_t p = qhat * v->d[i] + carry;
            carry = p >> 32;
            int64_t t = (int64_t)u->d[i + j] - borrow - (int64_t)(uint32_t)p;
            borrow = t < 0;
            u->d[i + j] = (uint32_t)t;
        }
        int64_t t = (int64_t)u->d[j + n] - borrow - (int64_t)carry;
        u->d[j + n] = (uint32_t)t;
        if (t < 0) {
            qhat--;
            uint64_t c = 0;
            for (int i = 0; i < n; i++) {
                uint64_t s2 = (uint64_t)u->d[i + j] + v->d[i] + c;
                u->d[i + j] = (uint32_t)s2;
                c = s2 >> 32;
            }
            u->d[j + n] += (uint32_t)c;
        }
        qq->d[j] = (uint32_t)qhat;
    }
    qq->n = m;
    qq->sign = 1;
    big_norm(qq);
    u->n = n;
    big_norm(u);
    u->sign = u->n ? 1 : 0;
    Big *rr = mag_shr(u, s);
    big_free(u);
    big_free(v);
    *q = qq;
    *r = rr;
}

// floor division and modulo, Python's way
static void big_floordivmod(Big *a, Big *b, Big **q, Big **r) {
    Big *qq, *rr;
    mag_divmod(a, b, &qq, &rr);
    if (qq->n) qq->sign = a->sign * b->sign;
    if (rr->n) rr->sign = a->sign;
    if (rr->n && rr->sign != b->sign) {
        // round toward minus infinity
        Big *one = big_from_i64(1);
        Big *q2 = big_sub(qq, one);
        Big *r2 = big_add(rr, b);
        big_free(one);
        big_free(qq);
        big_free(rr);
        qq = q2;
        rr = r2;
    }
    if (q) *q = qq;
    else big_free(qq);
    if (r) *r = rr;
    else big_free(rr);
}

// --- int objects ---

Obj *int_from_big(Big *b) {
    big_norm(b);
    int64_t v;
    if (big_fits(b, &v)) {
        big_free(b);
        return new_int(v);
    }
    IntObj *o = gc_alloc(&int_type, sizeof(IntObj));
    o->big = b;
    o->v = b->sign;
    return (Obj *)o;
}

Big *big_from_int(Obj *o) {
    if (I(o)->big) return big_copy(I(o)->big);
    return big_from_i64(I(o)->v);
}

int int_sign(Obj *a) {
    if (I(a)->big) return I(a)->big->sign;
    return I(a)->v > 0 ? 1 : I(a)->v < 0 ? -1 : 0;
}

int int_cmp(Obj *a, Obj *b) {
    if (!I(a)->big && !I(b)->big) return I(a)->v < I(b)->v ? -1 : I(a)->v > I(b)->v;
    Big *x = big_from_int(a), *y = big_from_int(b);
    int r;
    if (x->sign != y->sign) r = x->sign < y->sign ? -1 : 1;
    else r = x->sign * mag_cmp(x, y);
    big_free(x);
    big_free(y);
    return r;
}

int int_bit_length(Obj *a) {
    if (!I(a)->big) {
        int64_t v = I(a)->v;
        uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        return m ? 64 - __builtin_clzll(m) : 0;
    }
    return big_bitlen(I(a)->big);
}

double int_to_double(Obj *a, int *overflow) {
    *overflow = 0;
    if (!I(a)->big) return (double)I(a)->v;
    Big *b = I(a)->big;
    int bl = big_bitlen(b);
    if (bl > 1024) {
        *overflow = 1;
        return 0;
    }
    // the top 64 bits, rounded, scaled
    double r;
    if (bl <= 64) {
        uint64_t m = b->d[0] | (b->n > 1 ? (uint64_t)b->d[1] << 32 : 0);
        r = (double)m;
    } else {
        int sh = bl - 64;
        Big *t = mag_shr(b, sh);
        uint64_t m = t->d[0] | (t->n > 1 ? (uint64_t)t->d[1] << 32 : 0);
        // sticky bit for correct rounding
        int sticky = 0;
        for (int i = 0; i < sh / 32 && !sticky; i++)
            if (b->d[i]) sticky = 1;
        if (!sticky && sh % 32 && (b->d[sh / 32] & ((1u << (sh % 32)) - 1))) sticky = 1;
        if (sticky) m |= 1;
        big_free(t);
        r = ldexp((double)m, sh);
    }
    if (isinf(r)) *overflow = 1;
    return b->sign < 0 ? -r : r;
}

Obj *int_from_double(double d) {
    if (d > -9.2e18 && d < 9.2e18) return new_int((int64_t)d);
    int e;
    double m = frexp(fabs(d), &e);   // |d| = m * 2^e, 0.5 <= m < 1
    uint64_t mant = (uint64_t)ldexp(m, 53);
    Big *b = big_from_u64(mant);
    Big *r = mag_shl(b, e - 53);
    big_free(b);
    r->sign = d < 0 ? -1 : 1;
    return int_from_big(r);
}

int64_t int_hash(Obj *a) {
    const uint64_t P = ((uint64_t)1 << 61) - 1;
    if (!I(a)->big) {
        int64_t v = I(a)->v;
        if (v > -(int64_t)P && v < (int64_t)P) return v == -1 ? -2 : v;
        uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        int64_t h = (int64_t)(m % P);
        if (v < 0) h = -h;
        return h == -1 ? -2 : h;
    }
    Big *b = I(a)->big;
    uint64_t x = 0;
    for (int i = b->n - 1; i >= 0; i--) {
        // x = (x * 2^32 + d) mod P
        x = ((x << 32) & P) | (x >> (61 - 32));
        x += b->d[i];
        if (x >= P) x -= P;
    }
    int64_t h = (int64_t)x;
    if (b->sign < 0) h = -h;
    return h == -1 ? -2 : h;
}

Obj *int_repr(Obj *a, int base) {
    char tmp[80];
    if (!I(a)->big) {
        int64_t v = I(a)->v;
        if (base == 10) {
            int n = snprintf(tmp, sizeof tmp, "%lld", (long long)v);
            return new_str(tmp, n);
        }
        uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        char *p = tmp + sizeof tmp;
        *--p = 0;
        do {
            int d = (int)(m % base);
            *--p = (char)(d < 10 ? '0' + d : 'a' + d - 10);
            m /= base;
        } while (m);
        if (base == 16) { *--p = 'x'; *--p = '0'; }
        else if (base == 8) { *--p = 'o'; *--p = '0'; }
        else if (base == 2) { *--p = 'b'; *--p = '0'; }
        if (v < 0) *--p = '-';
        return new_strz(p);
    }
    Big *b = big_copy(I(a)->big);
    int neg = b->sign < 0;
    b->sign = 1;
    Buf out = {0};
    uint32_t chunk = base == 10 ? 1000000000u : base == 16 ? 0x10000000u : base == 8 ? 0x40000000u : 0x80000000u;
    int digits = base == 10 ? 9 : base == 16 ? 7 : base == 8 ? 10 : 31;
    while (b->n) {
        Big *q;
        uint32_t r = mag_divmod_small(b, chunk, &q);
        big_free(b);
        b = q;
        for (int i = 0; i < digits; i++) {
            int d = r % base;
            r /= base;
            buf_addc(&out, (char)(d < 10 ? '0' + d : 'a' + d - 10));
            if (!b->n && !r) break;
        }
    }
    big_free(b);
    // reverse, trim leading zeros
    while (out.len > 1 && out.s[out.len - 1] == '0') out.len--;
    Buf r = {0};
    if (neg) buf_addc(&r, '-');
    if (base == 16) buf_adds(&r, "0x");
    else if (base == 8) buf_adds(&r, "0o");
    else if (base == 2) buf_adds(&r, "0b");
    for (int64_t i = out.len - 1; i >= 0; i--) buf_addc(&r, out.s[i]);
    buf_free(&out);
    return buf_str(&r);
}

Obj *int_parse(const char *s, int64_t len, int base) {
    int64_t i = 0, e = len;
    while (i < e && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f' || s[i] == '\v')) i++;
    while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\n' || s[e - 1] == '\r' || s[e - 1] == '\f' || s[e - 1] == '\v')) e--;
    int neg = 0;
    int64_t start = i;
    if (i < e && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
    if (base == 0) {
        if (i + 1 < e && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) base = 16, i += 2;
        else if (i + 1 < e && s[i] == '0' && (s[i + 1] == 'o' || s[i + 1] == 'O')) base = 8, i += 2;
        else if (i + 1 < e && s[i] == '0' && (s[i + 1] == 'b' || s[i + 1] == 'B')) base = 2, i += 2;
        else {
            base = 10;
            // "010" isn't allowed with base 0
            if (i + 1 < e && s[i] == '0') {
                for (int64_t k = i; k < e; k++)
                    if (s[k] != '0' && s[k] != '_') goto bad;
            }
        }
        if (i < e && s[i] == '_') i++;
    } else if (base == 16 && i + 1 < e && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) i += 2;
    else if (base == 8 && i + 1 < e && s[i] == '0' && (s[i + 1] == 'o' || s[i + 1] == 'O')) i += 2;
    else if (base == 2 && i + 1 < e && s[i] == '0' && (s[i + 1] == 'b' || s[i + 1] == 'B')) i += 2;
    if (i >= e) goto bad;
    {
        Big *acc = NULL;
        uint64_t small = 0;
        int overflow = 0, prev_us = 1;
        for (int64_t k = i; k < e; k++) {
            char c = s[k];
            if (c == '_') {
                if (prev_us) goto bad_free;
                prev_us = 1;
                continue;
            }
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
            if (d >= base) goto bad_free;
            prev_us = 0;
            if (!overflow) {
                if (small > (UINT64_MAX - d) / base) {
                    overflow = 1;
                    acc = big_from_u64(small);
                } else {
                    small = small * base + d;
                    continue;
                }
            }
            // acc = acc * base + d
            Big *mb = big_from_u64(base), *db = big_from_u64(d);
            Big *t = big_mul(acc, mb);
            if (!t->sign && d) t->sign = 1;
            Big *t2 = big_add(t, db);
            big_free(acc);
            big_free(t);
            big_free(mb);
            big_free(db);
            acc = t2;
        }
        if (prev_us) goto bad_free;
        if (!overflow) acc = big_from_u64(small);
        if (neg && acc->n) acc->sign = -1;
        return int_from_big(acc);
    bad_free:
        big_free(acc);
    }
bad:
    {
        Obj *str = new_str(s + start - (start > 0 ? 0 : 0), len - (start > 0 ? start : 0));
        (void)str;
        Obj *r = repr(new_str(s, len));
        if (!r) return NULL;
        raise(ValueError, "invalid literal for int() with base %d: %s", base ? base : 10, S(r)->s);
    }
    return NULL;
}

Obj *int_neg(Obj *a) {
    if (!I(a)->big && I(a)->v != INT64_MIN) return new_int(-I(a)->v);
    Big *b = big_from_int(a);
    b->sign = -b->sign;
    return int_from_big(b);
}

Obj *int_invert(Obj *a) {
    // ~a == -a - 1
    Obj *n = int_neg(a);
    return int_binop(n, new_int(1), OP_SUB);
}

// two's complement limbs of b (n limbs), for bitwise operators
static void to_twos(Big *b, uint32_t *out, int n) {
    for (int i = 0; i < n; i++) out[i] = i < b->n ? b->d[i] : 0;
    if (b->sign < 0) {
        uint64_t carry = 1;
        for (int i = 0; i < n; i++) {
            uint64_t v = (uint64_t)(uint32_t)~out[i] + carry;
            out[i] = (uint32_t)v;
            carry = v >> 32;
        }
    }
}

static Big *from_twos(uint32_t *in, int n) {
    Big *r = big_new(n);
    int neg = (in[n - 1] >> 31) & 1;
    if (neg) {
        uint64_t carry = 1;
        for (int i = 0; i < n; i++) {
            uint64_t v = (uint64_t)(uint32_t)~in[i] + carry;
            r->d[i] = (uint32_t)v;
            carry = v >> 32;
        }
    } else memcpy(r->d, in, n * sizeof(uint32_t));
    r->n = n;
    r->sign = neg ? -1 : 1;
    big_norm(r);
    return r;
}

static Obj *big_binop(Obj *a, Obj *b, int op) {
    Big *x = big_from_int(a), *y = big_from_int(b), *r = NULL;
    switch (op) {
    case OP_ADD: r = big_add(x, y); break;
    case OP_SUB: r = big_sub(x, y); break;
    case OP_MUL: r = big_mul(x, y); break;
    case OP_FLOORDIV: case OP_MOD:
        if (!y->sign) {
            big_free(x);
            big_free(y);
            return raise(ZeroDivisionError, op == OP_MOD ? "integer modulo by zero" : "integer division or modulo by zero");
        }
        if (op == OP_FLOORDIV) big_floordivmod(x, y, &r, NULL);
        else big_floordivmod(x, y, NULL, &r);
        break;
    case OP_AND: case OP_OR: case OP_XOR: {
        int n = (x->n > y->n ? x->n : y->n) + 1;
        uint32_t *p = xmalloc(n * 4), *q = xmalloc(n * 4);
        to_twos(x, p, n);
        to_twos(y, q, n);
        for (int i = 0; i < n; i++) p[i] = op == OP_AND ? p[i] & q[i] : op == OP_OR ? p[i] | q[i] : p[i] ^ q[i];
        r = from_twos(p, n);
        free(p);
        free(q);
        break;
    }
    }
    big_free(x);
    big_free(y);
    return int_from_big(r);
}

static Obj *int_pow(Obj *a, Obj *b) {
    if (int_sign(b) < 0) {
        int o1, o2;
        double x = int_to_double(a, &o1), y = int_to_double(b, &o2);
        if (x == 0) return raise(ZeroDivisionError, "0.0 cannot be raised to a negative power");
        return new_float(pow(x, y));
    }
    if (I(b)->big) {
        // only 0, 1 and -1 can be raised that far
        if (!I(a)->big && (I(a)->v == 0 || I(a)->v == 1)) return a;
        if (!I(a)->big && I(a)->v == -1) return new_int(I(b)->big->d[0] & 1 ? -1 : 1);
        return raise(OverflowError, "exponent too large");
    }
    int64_t e = I(b)->v;
    if (!I(a)->big) {
        // small results without big arithmetic
        int64_t base = I(a)->v, r = 1;
        int64_t ee = e, bb = base;
        int ok = 1;
        while (ee) {
            if (ee & 1)
                if (__builtin_mul_overflow(r, bb, &r)) { ok = 0; break; }
            ee >>= 1;
            if (ee && __builtin_mul_overflow(bb, bb, &bb)) { ok = 0; break; }
        }
        if (ok) return new_int(r);
    }
    Big *base = big_from_int(a), *r = big_from_i64(1);
    while (e) {
        if (e & 1) {
            Big *t = big_mul(r, base);
            big_free(r);
            r = t;
        }
        e >>= 1;
        if (e) {
            Big *t = big_mul(base, base);
            big_free(base);
            base = t;
        }
    }
    big_free(base);
    return int_from_big(r);
}

static Obj *int_shift(Obj *a, Obj *b, int left) {
    if (int_sign(b) < 0) return raise(ValueError, "negative shift count");
    if (I(b)->big) {
        if (left && int_sign(a)) return raise(OverflowError, "too many digits in integer");
        return new_int(int_sign(a) < 0 ? -1 : 0);
    }
    int64_t s = I(b)->v;
    if (!I(a)->big) {
        int64_t v = I(a)->v;
        if (!left) return new_int(s >= 64 ? (v < 0 ? -1 : 0) : v >> s);
        if (s < 62 && v >= -(INT64_C(1) << (62 - s)) && v < (INT64_C(1) << (62 - s))) return new_int(v * (INT64_C(1) << s));
    }
    if (s > (1 << 26)) return raise(OverflowError, "too many digits in integer");
    Big *x = big_from_int(a);
    if (left) {
        Big *r = mag_shl(x, (int)s);
        r->sign = r->n ? x->sign : 0;
        big_free(x);
        return int_from_big(r);
    }
    // right shift of a negative number rounds toward minus infinity
    Big *r = mag_shr(x, (int)s);
    if (x->sign < 0) {
        Big *back = mag_shl(r, (int)s);
        int exact = mag_cmp(back, x) == 0;
        big_free(back);
        r->sign = r->n ? -1 : 0;
        if (!exact) {
            Big *one = big_from_i64(1), *t = big_sub(r, one);
            big_free(one);
            big_free(r);
            r = t;
        }
        if (!r->n) {
            big_free(r);
            r = big_from_i64(x->n ? -1 : 0);
        }
    }
    big_free(x);
    return int_from_big(r);
}

static int64_t floordiv64(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return q;
}
static int64_t mod64(int64_t a, int64_t b) {
    int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) r += b;
    return r;
}

Obj *int_binop(Obj *a, Obj *b, int op) {
    if (op == OP_TRUEDIV) {
        int o1, o2;
        if (!int_sign(b)) return raise(ZeroDivisionError, "division by zero");
        if (!I(a)->big && !I(b)->big) {
            int64_t x = I(a)->v, y = I(b)->v;
            if (x > -(INT64_C(1) << 53) && x < (INT64_C(1) << 53) && y > -(INT64_C(1) << 53) && y < (INT64_C(1) << 53))
                return new_float((double)x / (double)y);
        }
        double x = int_to_double(a, &o1), y = int_to_double(b, &o2);
        if (o1 || o2) {
            // scale both down
            int bl = int_bit_length(a) > int_bit_length(b) ? int_bit_length(a) : int_bit_length(b);
            int sh = bl - 1000;
            Obj *a2 = int_shift(a, new_int(sh), 0), *b2 = int_shift(b, new_int(sh), 0);
            x = int_to_double(a2, &o1);
            y = int_to_double(b2, &o2);
            if (y == 0) return raise(OverflowError, "integer division result too large for a float");
        }
        double r = x / y;
        if (isinf(r)) return raise(OverflowError, "integer division result too large for a float");
        return new_float(r);
    }
    if (op == OP_POW) return int_pow(a, b);
    if (op == OP_LSHIFT || op == OP_RSHIFT) return int_shift(a, b, op == OP_LSHIFT);
    if (op == OP_MATMUL) return NotImpl;
    if (!I(a)->big && !I(b)->big) {
        int64_t x = I(a)->v, y = I(b)->v, r;
        switch (op) {
        case OP_ADD: if (!__builtin_add_overflow(x, y, &r)) return new_int(r); break;
        case OP_SUB: if (!__builtin_sub_overflow(x, y, &r)) return new_int(r); break;
        case OP_MUL: if (!__builtin_mul_overflow(x, y, &r)) return new_int(r); break;
        case OP_FLOORDIV:
            if (!y) return raise(ZeroDivisionError, "integer division or modulo by zero");
            if (!(x == INT64_MIN && y == -1)) return new_int(floordiv64(x, y));
            break;
        case OP_MOD:
            if (!y) return raise(ZeroDivisionError, "integer modulo by zero");
            if (y == -1) return new_int(0);
            return new_int(mod64(x, y));
        case OP_AND: return new_int(x & y);
        case OP_OR: return new_int(x | y);
        case OP_XOR: return new_int(x ^ y);
        }
    }
    return big_binop(a, b, op);
}

// --- floats ---

Obj *float_binop(double a, double b, int op) {
    switch (op) {
    case OP_ADD: return new_float(a + b);
    case OP_SUB: return new_float(a - b);
    case OP_MUL: return new_float(a * b);
    case OP_TRUEDIV:
        if (b == 0) return raise(ZeroDivisionError, "float division by zero");
        return new_float(a / b);
    case OP_FLOORDIV: case OP_MOD: {
        if (b == 0) return raise(ZeroDivisionError, op == OP_MOD ? "float modulo" : "float floor division by zero");
        double mod = fmod(a, b), div = (a - mod) / b;
        if (mod) {
            if ((b < 0) != (mod < 0)) {
                mod += b;
                div -= 1.0;
            }
        } else mod = py_copysign(0.0, b);
        double floordiv;
        if (div) {
            floordiv = floor(div);
            if (div - floordiv > 0.5) floordiv += 1.0;
        } else floordiv = py_copysign(0.0, a / b);
        return new_float(op == OP_MOD ? mod : floordiv);
    }
    case OP_POW: {
        if (a == 0 && b < 0) return raise(ZeroDivisionError, "0.0 cannot be raised to a negative power");
        if (a < 0 && b != floor(b)) return raise(ValueError, "math domain error: negative number to a fractional power (complex numbers aren't supported)");
        double r = pow(a, b);
        if (isinf(r) && !isinf(a) && !isinf(b)) return raise(OverflowError, "(34, 'Numerical result out of range')");
        return new_float(r);
    }
    }
    return NotImpl;
}

int64_t float_hash(double v) {
    const uint64_t P = ((uint64_t)1 << 61) - 1;
    if (isinf(v)) return v > 0 ? 314159 : -314159;
    if (isnan(v)) return 0;
    int e;
    double m = frexp(v, &e);
    int sign = 1;
    if (m < 0) {
        sign = -1;
        m = -m;
    }
    uint64_t x = 0;
    while (m) {
        x = ((x << 28) & P) | x >> (61 - 28);
        m *= 268435456.0;
        e -= 28;
        uint64_t y = (uint64_t)m;
        m -= y;
        x += y;
        if (x >= P) x -= P;
    }
    e = e >= 0 ? e % 61 : 61 - 1 - ((-1 - e) % 61);
    x = ((x << e) & P) | x >> (61 - e);
    int64_t h = (int64_t)x * sign;
    return h == -1 ? -2 : h;
}

// --- exact decimal conversion ---

static Big *pow5(int n) {
    Big *r = big_from_i64(1);
    Big *f = big_from_u64(1220703125);   // 5^13
    while (n >= 13) {
        Big *t = big_mul(r, f);
        big_free(r);
        r = t;
        n -= 13;
    }
    big_free(f);
    uint64_t rest = 1;
    while (n--) rest *= 5;
    Big *rb = big_from_u64(rest);
    Big *t = big_mul(r, rb);
    big_free(r);
    big_free(rb);
    return t;
}

static Big *pow10_big(int n) {
    Big *f = pow5(n);
    Big *r = mag_shl(f, n);
    big_free(f);
    return r;
}

// the exact decimal digits of |v| (finite, non-zero) and the position of the point
static char *exact_digits(double v, int *decpt) {
    int e;
    double m = frexp(fabs(v), &e);
    uint64_t mant = (uint64_t)ldexp(m, 53);
    e -= 53;
    while (mant && !(mant & 1)) {
        mant >>= 1;
        e++;
    }
    Big *n = big_from_u64(mant);
    int scale = 0;
    if (e >= 0) {
        Big *t = mag_shl(n, e);
        big_free(n);
        n = t;
    } else {
        Big *p = pow5(-e);
        Big *t = big_mul(n, p);
        big_free(n);
        big_free(p);
        n = t;
        scale = e;   // value = n * 10^e
    }
    Obj *tmp = int_from_big(n);
    Obj *s = int_repr(tmp, 10);
    int len = (int)S(s)->len;
    char *d = xmalloc(len + 1);
    memcpy(d, S(s)->s, len + 1);
    *decpt = len + scale;
    // drop trailing zeros
    while (len > 1 && d[len - 1] == '0') d[--len] = 0;
    return d;
}

// rounds digits (decimal point at *decpt) to keep 'keep' digits, half to even
static void round_digits(char *d, int keep, int *decpt) {
    int len = (int)strlen(d);
    if (keep >= len) return;
    if (keep < 0) {
        d[0] = 0;
        return;
    }
    int up;
    char c = d[keep];
    if (c > '5') up = 1;
    else if (c < '5') up = 0;
    else {
        up = 0;
        for (int i = keep + 1; i < len; i++)
            if (d[i] != '0') up = 1;
        if (!up) up = keep > 0 ? (d[keep - 1] - '0') & 1 : 0;   // a tie: to even
    }
    d[keep] = 0;
    if (up) {
        int i = keep - 1;
        while (i >= 0 && d[i] == '9') d[i--] = '0';
        if (i >= 0) d[i]++;
        else {
            memmove(d + 1, d, keep + 1);
            d[0] = '1';
            (*decpt)++;
        }
    }
    // keep at least one digit
    if (!d[0]) {
        d[0] = '0';
        d[1] = 0;
    }
}

static double make_double(Big *q, int exp2, int sticky, int neg) {
    // q * 2^exp2 rounded to a double
    int L = big_bitlen(q);
    if (!L) return neg ? -0.0 : 0.0;
    int top = L - 1 + exp2;
    if (top > 1023) return neg ? -INFINITY : INFINITY;
    int shift = L - 53;
    if (-1074 - exp2 > shift) shift = -1074 - exp2;
    uint64_t m;
    if (shift <= 0) {
        m = q->d[0] | (q->n > 1 ? (uint64_t)q->d[1] << 32 : 0);
        if (shift < 0) {
            m <<= -shift;
        }
    } else {
        Big *t = mag_shr(q, shift);
        m = t->n ? t->d[0] | (t->n > 1 ? (uint64_t)t->d[1] << 32 : 0) : 0;
        big_free(t);
        int half = (q->d[(shift - 1) / 32] >> ((shift - 1) % 32)) & 1;
        int rest = sticky;
        for (int i = 0; i < (shift - 1) / 32 && !rest; i++)
            if (q->d[i]) rest = 1;
        if (!rest && (shift - 1) % 32 && (q->d[(shift - 1) / 32] & ((1u << ((shift - 1) % 32)) - 1))) rest = 1;
        if (half && (rest || (m & 1))) m++;
    }
    int e2 = exp2 + shift;   // value = m * 2^e2
    if (m == ((uint64_t)1 << 53)) {
        m >>= 1;
        e2++;
    }
    uint64_t bits;
    if (m >= ((uint64_t)1 << 52)) {
        int biased = e2 + 52 + 1023;
        if (biased >= 2047) return neg ? -INFINITY : INFINITY;
        bits = ((uint64_t)biased << 52) | (m & (((uint64_t)1 << 52) - 1));
    } else {
        bits = m;   // subnormal (e2 == -1074)
    }
    if (neg) bits |= (uint64_t)1 << 63;
    double r;
    memcpy(&r, &bits, 8);
    return r;
}

double parse_double(const char *s, int *ok) {
    *ok = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    int neg = 0;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    if (!strncasecmp(s, "inf", 3)) {
        const char *e = s + 3;
        if (!strncasecmp(s, "infinity", 8)) e = s + 8;
        while (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r') e++;
        if (*e) return 0;
        *ok = 1;
        return neg ? -INFINITY : INFINITY;
    }
    if (!strncasecmp(s, "nan", 3)) {
        const char *e = s + 3;
        while (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r') e++;
        if (*e) return 0;
        *ok = 1;
        return NAN;
    }
    char digits[800];
    int nd = 0, exp10 = 0, seen = 0, dot = 0, sticky = 0, prev_us = 0;
    for (; *s; s++) {
        if (*s == '_') {
            if (!seen || prev_us) return 0;
            prev_us = 1;
            continue;
        }
        if (*s >= '0' && *s <= '9') {
            prev_us = 0;
            seen = 1;
            if (nd == 0 && *s == '0') {
                if (dot) exp10--;
                continue;
            }
            if (nd < (int)sizeof digits - 1) {
                digits[nd++] = *s;
                if (dot) exp10--;
            } else {
                if (*s != '0') sticky = 1;
                if (!dot) exp10++;
            }
        } else if (*s == '.' && !dot) {
            if (prev_us) return 0;
            dot = 1;
        } else break;
    }
    if (!seen || prev_us) return 0;
    if (*s == 'e' || *s == 'E') {
        s++;
        int eneg = 0, ev = 0, any = 0;
        if (*s == '+' || *s == '-') eneg = *s++ == '-';
        while (*s >= '0' && *s <= '9') {
            if (ev < 100000) ev = ev * 10 + (*s - '0');
            s++;
            any = 1;
        }
        if (!any) return 0;
        exp10 += eneg ? -ev : ev;
    }
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    if (*s) return 0;
    *ok = 1;
    if (!nd) return neg ? -0.0 : 0.0;
    if (nd + exp10 > 310) return neg ? -INFINITY : INFINITY;
    if (nd + exp10 < -330) return neg ? -0.0 : 0.0;
    digits[nd] = 0;
    // fast path: exactly representable digits and power of ten
    if (nd <= 15 && exp10 >= -22 && exp10 <= 22 && !sticky) {
        double v = (double)strtoll(digits, NULL, 10);
        static const double p10[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
                                     1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
        v = exp10 >= 0 ? v * p10[exp10] : v / p10[-exp10];
        return neg ? -v : v;
    }
    Obj *D = int_parse(digits, nd, 10);
    Big *d = big_from_int(D);
    if (sticky) {
        // more digits than kept: count them as a 1 far below
        Big *t = mag_shl(d, 1);
        big_free(d);
        d = t;
        Big *one = big_from_i64(1), *t2 = big_add(d, one);
        big_free(d);
        big_free(one);
        d = t2;
        // value = d/2 * 10^exp10: fold the /2 into the binary exponent below
    }
    double r;
    int extra = sticky ? -1 : 0;
    if (exp10 >= 0) {
        Big *p = pow10_big(exp10);
        Big *n = big_mul(d, p);
        big_free(p);
        r = make_double(n, extra, 0, neg);
        big_free(n);
    } else {
        Big *S10 = pow10_big(-exp10);
        int k = 54 + big_bitlen(S10) - big_bitlen(d) + 1;
        if (k < 0) k = 0;
        Big *num = mag_shl(d, k), *q, *rem;
        mag_divmod(num, S10, &q, &rem);
        r = make_double(q, -k + extra, rem->n != 0, neg);
        big_free(num);
        big_free(q);
        big_free(rem);
        big_free(S10);
    }
    big_free(d);
    return r;
}

// mode 0: shortest digits that read back as v; 1: prec significant digits;
// 2: prec digits after the point. buf gets the digits, *decpt the point's place.
int double_digits(double v, int mode, int prec, char *buf, int *decpt, int *neg) {
    *neg = signbit(v) != 0;
    if (v == 0) {
        strcpy(buf, "0");
        *decpt = 1;
        return 1;
    }
    char *d = exact_digits(v, decpt);
    int len = (int)strlen(d);
    if (mode == 0) {
        for (int p = 1; p <= 17; p++) {
            if (p >= len) break;
            char tmp[32];
            memcpy(tmp, d, p + 1);
            tmp[p] = d[p];
            memcpy(tmp, d, len < 31 ? len + 1 : 31);
            tmp[len < 31 ? len : 31] = 0;
            // round to p digits
            char *t = xmalloc(len + 2);
            strcpy(t, d);
            int dp = *decpt;
            round_digits(t, p, &dp);
            // read it back
            char text[64];
            snprintf(text, sizeof text, "0.%se%d", t, dp);
            int ok;
            double back = parse_double(text, &ok);
            if (back == fabs(v)) {
                strcpy(buf, t);
                *decpt = dp;
                free(t);
                free(d);
                int n = (int)strlen(buf);
                while (n > 1 && buf[n - 1] == '0') buf[--n] = 0;
                return n;
            }
            free(t);
        }
        if (len > 17) round_digits(d, 17, decpt);
        strcpy(buf, d);
        free(d);
        return (int)strlen(buf);
    }
    int keep = mode == 1 ? prec : *decpt + prec;
    if (keep < 0) {
        strcpy(buf, "0");
        *decpt = 1 - prec;   // all zeros
        free(d);
        if (mode == 2) *decpt = 0;
        return 1;
    }
    if (keep == 0) {
        // rounds to 0 or to one unit in the first kept place
        int up = d[0] > '5' || (d[0] == '5' && len > 1);
        if (up) {
            strcpy(buf, "1");
            (*decpt)++;
        } else {
            strcpy(buf, "0");
            *decpt = mode == 2 ? 0 : *decpt;
        }
        free(d);
        return 1;
    }
    round_digits(d, keep, decpt);
    strcpy(buf, d);
    free(d);
    return (int)strlen(buf);
}

// formats like Python's format(v, 'e'/'f'/'g'/'r'), prec < 0 for the default
Obj *format_float(double v, char type, int prec, int alt) {
    if (isnan(v)) return new_strz(type >= 'A' && type <= 'Z' ? "NAN" : "nan");
    if (isinf(v)) return new_strz(v > 0 ? (type >= 'A' && type <= 'Z' ? "INF" : "inf") : (type >= 'A' && type <= 'Z' ? "-INF" : "-inf"));
    char *digits = xmalloc(1200);
    int decpt, neg;
    Buf b = {0};
    char lt = (char)(type | 32);
    if (lt == 'r') {
        // repr: shortest, fixed notation unless the exponent is < -4 or >= 16
        int n = double_digits(v, 0, 0, digits, &decpt, &neg);
        if (neg) buf_addc(&b, '-');
        if (decpt > -4 && decpt <= 16) {
            if (decpt <= 0) {
                buf_adds(&b, "0.");
                for (int i = 0; i < -decpt; i++) buf_addc(&b, '0');
                buf_adds(&b, digits);
            } else if (decpt >= n) {
                buf_adds(&b, digits);
                for (int i = n; i < decpt; i++) buf_addc(&b, '0');
                buf_adds(&b, ".0");
            } else {
                buf_add(&b, digits, decpt);
                buf_addc(&b, '.');
                buf_adds(&b, digits + decpt);
            }
        } else {
            buf_addc(&b, digits[0]);
            if (n > 1) {
                buf_addc(&b, '.');
                buf_adds(&b, digits + 1);
            }
            int e = decpt - 1;
            buf_addf(&b, "e%c%02d", e < 0 ? '-' : '+', e < 0 ? -e : e);
        }
        free(digits);
        return buf_str(&b);
    }
    if (prec < 0) prec = 6;
    if (lt == 'f' || lt == '%') {
        int n = double_digits(v, 2, prec, digits, &decpt, &neg);
        if (neg && !(n == 1 && digits[0] == '0' && 0)) buf_addc(&b, '-');
        // integer part
        if (decpt <= 0) buf_addc(&b, '0');
        else
            for (int i = 0; i < decpt; i++) buf_addc(&b, i < n ? digits[i] : '0');
        if (prec || alt) buf_addc(&b, '.');
        for (int i = 0; i < prec; i++) {
            int k = decpt + i;
            buf_addc(&b, k >= 0 && k < n ? digits[k] : '0');
        }
    } else if (lt == 'e') {
        int n = double_digits(v, 1, prec + 1, digits, &decpt, &neg);
        if (neg) buf_addc(&b, '-');
        buf_addc(&b, digits[0]);
        if (prec || alt) buf_addc(&b, '.');
        for (int i = 1; i <= prec; i++) buf_addc(&b, i < n ? digits[i] : '0');
        int e = v == 0 ? 0 : decpt - 1;
        buf_addf(&b, "%c%c%02d", type == 'E' ? 'E' : 'e', e < 0 ? '-' : '+', e < 0 ? -e : e);
    } else {  // g
        if (prec == 0) prec = 1;
        int n = double_digits(v, 1, prec, digits, &decpt, &neg);
        int e = v == 0 ? 0 : decpt - 1;
        if (neg) buf_addc(&b, '-');
        if (e >= -4 && e < prec) {
            // fixed, without trailing zeros (unless alt)
            int frac = prec - 1 - e;
            if (decpt <= 0) buf_addc(&b, '0');
            else
                for (int i = 0; i < decpt; i++) buf_addc(&b, i < n ? digits[i] : '0');
            Buf f = {0};
            for (int i = 0; i < frac; i++) {
                int k = decpt + i;
                buf_addc(&f, k >= 0 && k < n ? digits[k] : '0');
            }
            if (!alt)
                while (f.len && f.s[f.len - 1] == '0') f.len--;
            if (f.len || alt) {
                buf_addc(&b, '.');
                buf_add(&b, f.s ? f.s : "", f.len);
            }
            buf_free(&f);
        } else {
            buf_addc(&b, digits[0]);
            Buf f = {0};
            for (int i = 1; i < prec; i++) buf_addc(&f, i < n ? digits[i] : '0');
            if (!alt)
                while (f.len && f.s[f.len - 1] == '0') f.len--;
            if (f.len || alt) {
                buf_addc(&b, '.');
                buf_add(&b, f.s ? f.s : "", f.len);
            }
            buf_free(&f);
            buf_addf(&b, "%c%c%02d", type == 'G' ? 'E' : 'e', e < 0 ? '-' : '+', e < 0 ? -e : e);
        }
    }
    free(digits);
    return buf_str(&b);
}

Obj *float_repr(double v) { return format_float(v, 'r', 0, 0); }
