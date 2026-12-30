// Exact conversions between floats and decimal text. The C library's printf
// and strtod are not always correctly rounded (the exs libc's are not), and
// Prolog output has to match other systems digit for digit, so this does the
// work with the big integers from arith.c.
#include "pl.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static Big *big_u64(uint64_t v) {
    Big *b = big_new(2);
    b->l[0] = (uint32_t)v;
    b->l[1] = (uint32_t)(v >> 32);
    big_trim(b);
    return b;
}
static Big *big_mul_small(const Big *a, uint32_t m) {
    Big *r = big_new(a->n + 1);
    uint64_t c = 0;
    for (size_t i = 0; i < a->n; i++) {
        c += (uint64_t)a->l[i] * m;
        r->l[i] = (uint32_t)c;
        c >>= 32;
    }
    r->l[a->n] = (uint32_t)c;
    big_trim(r);
    return r;
}
static Big *big_shl(const Big *a, int s) {
    Big *r = big_new(a->n + (size_t)s / 32 + 1);
    size_t w = (size_t)s / 32;
    int bsh = s % 32;
    for (size_t i = 0; i < a->n; i++) {
        uint64_t v = (uint64_t)a->l[i] << bsh;
        r->l[i + w] |= (uint32_t)v;
        r->l[i + w + 1] |= (uint32_t)(v >> 32);
    }
    big_trim(r);
    return r;
}
static Big *big_pow_small(uint32_t base, int e) {
    Big *r = big_u64(1);
    while (e >= 13) { // 5^13 and 10^9 fit in 32 bits; keep it simple
        uint32_t m = 1;
        for (int k = 0; k < 9; k++) m *= base;
        r = big_mul_small(r, m);
        e -= 9;
    }
    while (e-- > 0) r = big_mul_small(r, base);
    return r;
}
static size_t big_bits(const Big *a) {
    if (!a->n) return 0;
    size_t n = (a->n - 1) * 32;
    for (uint32_t top = a->l[a->n - 1]; top; top >>= 1) n++;
    return n;
}

// q * 2^e2, rounded to a double (to nearest, ties to even); sticky says that
// nonzero bits below q were dropped already.
static double make_double(uint64_t q, int e2, bool sticky) {
    if (!q) return 0;
    int len = 64 - __builtin_clzll(q);
    int top = len - 1 + e2; // binary exponent of the leading bit
    if (top > 1023) return HUGE_VAL;
    int prec = 53;
    if (top < -1022) prec = 53 - (-1022 - top);
    int drop = len - prec;
    if (drop > 0) {
        uint64_t rem, half;
        if (drop >= 64) {
            // everything is below the last place: zero or the smallest step
            bool up = drop == 64 ? (q > (1ull << 63) || (q == (1ull << 63) && sticky)) : false;
            return up ? ldexp(1.0, e2 + drop) : 0.0;
        }
        rem = q & ((1ull << drop) - 1);
        half = 1ull << (drop - 1);
        q >>= drop;
        e2 += drop;
        if (rem > half || (rem == half && (sticky || (q & 1)))) q++;
    }
    return ldexp((double)q, e2);
}

// a big integer as the nearest double
static double big_to_double(const Big *a) {
    size_t bits = big_bits(a);
    if (bits == 0) return 0;
    double d;
    if (bits <= 64) {
        uint64_t v = a->l[0] | (a->n > 1 ? (uint64_t)a->l[1] << 32 : 0);
        d = make_double(v, 0, false);
    } else {
        size_t s = bits - 64; // keep the top 64 bits, the rest is sticky
        uint64_t v = 0;
        for (int k = 63; k >= 0; k--) {
            size_t bit = s + (size_t)k;
            v = (v << 1) | ((a->l[bit / 32] >> (bit % 32)) & 1);
        }
        bool sticky = false;
        for (size_t bit = 0; bit < s && !sticky; bit++)
            if ((a->l[bit / 32] >> (bit % 32)) & 1) sticky = true;
        d = s > 2000 ? HUGE_VAL : make_double(v, (int)s, sticky);
    }
    return a->neg ? -d : d;
}

// decimal text (digits, '.', exponent; '_' digit groups already removed) to
// the nearest double
double text_to_double(const char *s) {
    size_t mark = arena_top;
    bool neg = false;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    Big *n = big_u64(0);
    long e10 = 0;
    bool frac = false, any = false;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') {
            if (n->n || *s != '0') n = big_add(big_mul_small(n, 10), big_u64((uint64_t)(*s - '0')));
            if (frac) e10--;
            any = true;
        } else if (*s == '.' && !frac)
            frac = true;
        else
            break;
    }
    if (any && (*s == 'e' || *s == 'E')) {
        s++;
        bool eneg = false;
        if (*s == '-' || *s == '+') eneg = *s++ == '-';
        long x = 0;
        for (; *s >= '0' && *s <= '9'; s++)
            if (x < 100000) x = x * 10 + (*s - '0');
        e10 += eneg ? -x : x;
    }
    double d;
    long digits = 0;
    { // number of decimal digits of n, roughly (bits * log10(2))
        digits = (long)(big_bits(n) * 30103 / 100000) + 1;
    }
    if (!n->n)
        d = 0;
    else if (digits + e10 > 330)
        d = HUGE_VAL;
    else if (digits + e10 < -345)
        d = 0;
    else if (e10 >= 0)
        d = big_to_double(big_mul(n, big_pow_small(10, (int)e10)));
    else {
        Big *den = big_pow_small(10, (int)-e10);
        // scale so the quotient has at least 66 bits
        long sh = 66 - ((long)big_bits(n) - (long)big_bits(den));
        Big *num = n;
        if (sh > 0) num = big_shl(n, (int)sh);
        else if (sh < 0) den = big_shl(den, (int)-sh);
        Big *q, *r;
        mag_divmod(num, den, &q, &r);
        // q has 66 or 67 bits: take the top 64 and fold the rest into sticky
        size_t qb = big_bits(q);
        size_t low = qb > 64 ? qb - 64 : 0;
        uint64_t v = 0;
        for (size_t k = qb; k-- > low;) v = (v << 1) | ((q->l[k / 32] >> (k % 32)) & 1);
        bool sticky = r->n != 0;
        for (size_t k = 0; k < low && !sticky; k++)
            if ((q->l[k / 32] >> (k % 32)) & 1) sticky = true;
        d = make_double(v, (int)((long)low - sh), sticky);
    }
    arena_top = mark;
    return neg ? -d : d;
}

// --- double -> decimal ---
typedef struct {
    char dg[1100]; // significant digits, no trailing zeros; nd == 0 for zero
    int nd;
    int dexp; // value = 0.dg * 10^dexp
} Dec;

static void exact_digits(double d, Dec *out) {
    out->nd = 0;
    out->dexp = 1;
    if (d == 0) return;
    size_t mark = arena_top;
    int e;
    double f = frexp(fabs(d), &e);
    uint64_t m = (uint64_t)ldexp(f, 53);
    e -= 53;
    while (!(m & 1)) {
        m >>= 1;
        e++;
    }
    Big *n = big_u64(m);
    int scale = 0;
    if (e >= 0) n = big_shl(n, e);
    else {
        n = big_mul(n, big_pow_small(5, -e));
        scale = -e;
    }
    Buf b = {0};
    big_format(&b, n->l, n->n, false);
    int len = (int)b.len;
    while (len > 1 && b.s[len - 1] == '0') len--;
    memcpy(out->dg, b.s, (size_t)len);
    out->nd = len;
    out->dexp = (int)b.len - scale;
    free(b.s);
    arena_top = mark;
}

// round to the first `keep` digits (ties to even, as printf does)
static void dec_round(Dec *x, long keep) {
    if (keep >= x->nd) return;
    if (keep < 0) {
        x->nd = 0;
        return;
    }
    int k = (int)keep;
    char c = x->dg[k];
    bool up = c > '5' || (c == '5' && (x->nd > k + 1 || (k > 0 && ((x->dg[k - 1] - '0') & 1))));
    x->nd = k;
    if (up) {
        int i = k - 1;
        while (i >= 0 && x->dg[i] == '9') i--;
        if (i < 0) {
            x->dg[0] = '1';
            x->nd = 1;
            x->dexp++;
        } else {
            x->dg[i]++;
            x->nd = i + 1;
        }
    }
    while (x->nd > 0 && x->dg[x->nd - 1] == '0') x->nd--;
}
static char dec_at(const Dec *x, long p) { return p >= 0 && p < x->nd ? x->dg[p] : '0'; }

static void put_fixed(Buf *b, const Dec *x, int prec) {
    if (x->nd == 0 || x->dexp <= 0) buf_addc(b, '0');
    else
        for (long p = 0; p < x->dexp; p++) buf_addc(b, dec_at(x, p));
    if (prec > 0) {
        buf_addc(b, '.');
        for (int i = 0; i < prec; i++) buf_addc(b, x->nd ? dec_at(x, (long)x->dexp + i) : '0');
    }
}
static void put_exp(Buf *b, const Dec *x, int prec, char e) {
    buf_addc(b, x->nd ? x->dg[0] : '0');
    if (prec > 0) {
        buf_addc(b, '.');
        for (int i = 1; i <= prec; i++) buf_addc(b, dec_at(x, i));
    }
    int ex = x->nd ? x->dexp - 1 : 0;
    buf_printf(b, "%c%c%02d", e, ex < 0 ? '-' : '+', ex < 0 ? -ex : ex);
}

// printf-style %.<prec><conv> for conv in f e E g G
void format_double(Buf *b, double d, int prec, char conv) {
    if (isnan(d)) {
        buf_adds(b, conv == 'E' || conv == 'G' ? "NAN" : "nan");
        return;
    }
    if (signbit(d)) buf_addc(b, '-');
    if (isinf(d)) {
        buf_adds(b, conv == 'E' || conv == 'G' ? "INF" : "inf");
        return;
    }
    if (prec < 0) prec = 6;
    if (prec > 1000) prec = 1000;
    Dec x;
    exact_digits(d, &x);
    if (conv == 'f' || conv == 'F') {
        dec_round(&x, (long)x.dexp + prec);
        put_fixed(b, &x, prec);
    } else if (conv == 'e' || conv == 'E') {
        dec_round(&x, prec + 1);
        put_exp(b, &x, prec, conv);
    } else {
        int P = prec == 0 ? 1 : prec;
        dec_round(&x, P);
        int X = x.nd ? x.dexp - 1 : 0;
        size_t start = b->len;
        if (P > X && X >= -4) put_fixed(b, &x, P - 1 - X);
        else put_exp(b, &x, P - 1, conv == 'G' ? 'E' : 'e');
        // drop trailing zeros of the fraction (no '#' flag)
        char *s = b->s + start;
        char *dot = memchr(s, '.', b->len - start);
        if (dot) {
            char *e = memchr(s, conv == 'G' ? 'E' : 'e', b->len - start);
            char *end = e ? e : b->s + b->len;
            char *z = end;
            while (z > dot + 1 && z[-1] == '0') z--;
            if (z == dot + 1) z = dot;
            size_t tail = (size_t)(b->s + b->len - end);
            memmove(z, end, tail);
            b->len = (size_t)(z - b->s) + tail;
            b->s[b->len] = 0;
        }
    }
}
