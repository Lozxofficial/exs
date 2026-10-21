// java.lang.String objects from C, the intern table, and the conversions of
// numbers to text that Double.toString and Float.toString specify.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"

Object *new_string_utf16(const uint16_t *chars, int32_t len) {
    Object *a = new_array('C', len);
    if (!a) return 0;
    memcpy(ADATA(a, uint16_t), chars, (size_t)len * 2);
    Object *s = alloc_object(vm.c_string);
    if (!s) return 0;
    FIELDS(s)[vm.f_string_value].l = a;
    return s;
}

// Decodes UTF-8, also accepting the class file's forms (a two-byte zero and
// surrogates encoded one by one), into UTF-16. Returns the number of units.
static int32_t decode_utf8(const uint8_t *s, size_t n, uint16_t *out) {
    int32_t len = 0;
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        uint32_t cp;
        int extra;
        if (c < 0x80) {
            cp = c;
            extra = 0;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F;
            extra = 1;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F;
            extra = 2;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07;
            extra = 3;
        } else {
            cp = 0xFFFD;
            extra = 0;
        }
        i++;
        for (int k = 0; k < extra; k++) {
            if (i >= n || (s[i] & 0xC0) != 0x80) {
                cp = 0xFFFD;
                break;
            }
            cp = cp << 6 | (s[i++] & 0x3F);
        }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            if (out) {
                out[len] = 0xD800 + (cp >> 10);
                out[len + 1] = 0xDC00 + (cp & 0x3FF);
            }
            len += 2;
        } else {
            if (out) out[len] = cp;
            len++;
        }
    }
    return len;
}

Object *new_string_mutf8(const char *s, size_t n) {
    int32_t len = decode_utf8((const uint8_t *)s, n, 0);
    Object *a = new_array('C', len);
    if (!a) return 0;
    decode_utf8((const uint8_t *)s, n, ADATA(a, uint16_t));
    Object *str = alloc_object(vm.c_string);
    if (!str) return 0;
    FIELDS(str)[vm.f_string_value].l = a;
    return str;
}

Object *new_string(const char *utf8) {
    return new_string_mutf8(utf8, strlen(utf8));
}

uint16_t *string_chars(Object *s, int32_t *len) {
    Object *a = FIELDS(s)[vm.f_string_value].l;
    *len = ALEN(a);
    return ADATA(a, uint16_t);
}

char *string_utf8(Object *s) {
    if (!s) return 0;
    int32_t n;
    uint16_t *c = string_chars(s, &n);
    char *out = xmalloc((size_t)n * 3 + 1), *p = out;
    for (int32_t i = 0; i < n; i++) {
        uint32_t cp = c[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n && c[i + 1] >= 0xDC00 && c[i + 1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (c[i + 1] - 0xDC00);
            i++;
        }
        if (cp < 0x80) {
            *p++ = cp;
        } else if (cp < 0x800) {
            *p++ = 0xC0 | cp >> 6;
            *p++ = 0x80 | (cp & 0x3F);
        } else if (cp < 0x10000) {
            *p++ = 0xE0 | cp >> 12;
            *p++ = 0x80 | (cp >> 6 & 0x3F);
            *p++ = 0x80 | (cp & 0x3F);
        } else {
            *p++ = 0xF0 | cp >> 18;
            *p++ = 0x80 | (cp >> 12 & 0x3F);
            *p++ = 0x80 | (cp >> 6 & 0x3F);
            *p++ = 0x80 | (cp & 0x3F);
        }
    }
    *p = 0;
    return out;
}

bool string_equals(Object *a, Object *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    int32_t na, nb;
    uint16_t *ca = string_chars(a, &na), *cb = string_chars(b, &nb);
    return na == nb && !memcmp(ca, cb, (size_t)na * 2);
}

// --- the intern table ---

static Object **itab;
static size_t icap, icount;

static uint32_t chars_hash(Object *s) {
    int32_t n;
    uint16_t *c = string_chars(s, &n);
    uint32_t h = 0;
    for (int32_t i = 0; i < n; i++) h = 31 * h + c[i];
    return h;
}

Object *intern(Object *s) {
    if (icount * 2 >= icap) {
        size_t ncap = icap ? icap * 2 : 1024;
        Object **n = xcalloc(ncap, sizeof(Object *));
        for (size_t i = 0; i < icap; i++)
            if (itab[i]) {
                size_t k = chars_hash(itab[i]) & (ncap - 1);
                while (n[k]) k = (k + 1) & (ncap - 1);
                n[k] = itab[i];
            }
        free(itab);
        itab = n;
        icap = ncap;
    }
    size_t k = chars_hash(s) & (icap - 1);
    while (itab[k]) {
        if (string_equals(itab[k], s)) return itab[k];
        k = (k + 1) & (icap - 1);
    }
    itab[k] = s;
    icount++;
    return s;
}

void intern_mark_roots(void (*mark)(Object *)) {
    for (size_t i = 0; i < icap; i++)
        if (itab[i]) mark(itab[i]);
}

// --- shortest decimal digits ---
//
// Burger and Dybvig's free-format algorithm on exact big integers: the
// shortest digits that lie within the interval of reals rounding to the
// value, the closest to it when there is a choice.

#define LIMBS 80
typedef struct {
    uint32_t w[LIMBS];
    int n; // limbs in use
} Big;

static void big_set(Big *b, uint64_t v) {
    memset(b, 0, sizeof *b);
    b->w[0] = (uint32_t)v;
    b->w[1] = (uint32_t)(v >> 32);
    b->n = b->w[1] ? 2 : b->w[0] ? 1 : 0;
}

static void big_mul_small(Big *b, uint32_t m) {
    uint64_t carry = 0;
    for (int i = 0; i < b->n; i++) {
        uint64_t t = (uint64_t)b->w[i] * m + carry;
        b->w[i] = (uint32_t)t;
        carry = t >> 32;
    }
    if (carry) b->w[b->n++] = (uint32_t)carry;
}

static void big_shl(Big *b, int bits) {
    int words = bits / 32, r = bits % 32;
    if (!b->n) return;
    for (int i = b->n - 1 + words + 1; i >= 0; i--) {
        uint64_t hi = i - words >= 0 && i - words < b->n ? b->w[i - words] : 0;
        uint64_t lo = i - words - 1 >= 0 && i - words - 1 < b->n ? b->w[i - words - 1] : 0;
        b->w[i] = r ? (uint32_t)(hi << r | lo >> (32 - r)) : (uint32_t)hi;
    }
    b->n += words + 1;
    while (b->n && !b->w[b->n - 1]) b->n--;
}

static int big_cmp(const Big *a, const Big *b) {
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (int i = a->n - 1; i >= 0; i--)
        if (a->w[i] != b->w[i]) return a->w[i] < b->w[i] ? -1 : 1;
    return 0;
}

static void big_add(Big *r, const Big *a, const Big *b) {
    uint64_t carry = 0;
    int n = a->n > b->n ? a->n : b->n;
    for (int i = 0; i < n; i++) {
        uint64_t t = (uint64_t)(i < a->n ? a->w[i] : 0) + (i < b->n ? b->w[i] : 0) + carry;
        r->w[i] = (uint32_t)t;
        carry = t >> 32;
    }
    r->n = n;
    if (carry) r->w[r->n++] = (uint32_t)carry;
}

static void big_sub(Big *a, const Big *b) { // a -= b, a >= b
    int64_t borrow = 0;
    for (int i = 0; i < a->n; i++) {
        int64_t t = (int64_t)a->w[i] - (i < b->n ? b->w[i] : 0) - borrow;
        borrow = t < 0;
        a->w[i] = (uint32_t)(t + (borrow ? ((int64_t)1 << 32) : 0));
    }
    while (a->n && !a->w[a->n - 1]) a->n--;
}

// sum compared with s: a + b <=> s
static int big_cmp_sum(const Big *a, const Big *b, const Big *s) {
    Big t;
    big_add(&t, a, b);
    return big_cmp(&t, s);
}

int shortest_digits(double d, int bits, char *digits, int *exp) {
    uint64_t f;
    int e;
    bool min_exp;
    if (bits == 24) {
        float fl = (float)d;
        uint32_t u;
        memcpy(&u, &fl, 4);
        int be = u >> 23 & 0xFF;
        f = u & 0x7FFFFF;
        if (be) f |= 0x800000;
        e = (be ? be : 1) - 127 - 23;
        min_exp = be <= 1;
    } else {
        uint64_t u;
        memcpy(&u, &d, 8);
        int be = u >> 52 & 0x7FF;
        f = u & 0xFFFFFFFFFFFFFull;
        if (be) f |= 1ull << 52;
        e = (be ? be : 1) - 1023 - 52;
        min_exp = be <= 1;
    }
    if (!f) {
        digits[0] = '0';
        digits[1] = 0;
        *exp = 1;
        return 1;
    }
    bool even = !(f & 1);
    bool unequal = f == (1ull << (bits - 1)) && !min_exp; // the gap below is half the gap above
    Big r, s, mp, mm;
    if (e >= 0) {
        big_set(&r, f);
        big_shl(&r, e + (unequal ? 2 : 1));
        big_set(&s, unequal ? 4 : 2);
        big_set(&mp, 1);
        big_shl(&mp, e + (unequal ? 1 : 0));
        big_set(&mm, 1);
        big_shl(&mm, e);
    } else {
        big_set(&r, f);
        big_shl(&r, unequal ? 2 : 1);
        big_set(&s, 1);
        big_shl(&s, -e + (unequal ? 2 : 1));
        big_set(&mp, unequal ? 2 : 1);
        big_set(&mm, 1);
    }
    // scale so that the first digit comes next: estimate k, then fix it
    int k = (int)((e + bits - 1) * 0.30102999566398114) + 1;
    if (k > 0) {
        for (int i = 0; i < k; i++) big_mul_small(&s, 10);
    } else {
        for (int i = 0; i < -k; i++) {
            big_mul_small(&r, 10);
            big_mul_small(&mp, 10);
            big_mul_small(&mm, 10);
        }
    }
    for (;;) {
        int c = big_cmp_sum(&r, &mp, &s);
        if (c > 0 || (c == 0 && even)) {
            big_mul_small(&s, 10);
            k++;
            continue;
        }
        Big r10 = r, mp10 = mp;
        big_mul_small(&r10, 10);
        big_mul_small(&mp10, 10);
        c = big_cmp_sum(&r10, &mp10, &s);
        if (c < 0 || (c == 0 && !even)) {
            r = r10;
            mp = mp10;
            big_mul_small(&mm, 10);
            k--;
            continue;
        }
        break;
    }
    Big r0 = r, s0 = s; // for the two-digit rounding below
    int n = 0;
    for (;;) {
        big_mul_small(&r, 10);
        big_mul_small(&mp, 10);
        big_mul_small(&mm, 10);
        int digit = 0;
        while (big_cmp(&r, &s) >= 0) {
            big_sub(&r, &s);
            digit++;
        }
        int c1 = big_cmp(&r, &mm), c2 = big_cmp_sum(&r, &mp, &s);
        bool low = even ? c1 <= 0 : c1 < 0, high = even ? c2 >= 0 : c2 > 0;
        if (!low && !high) {
            digits[n++] = '0' + digit;
            continue;
        }
        if (low && high) {
            Big r2 = r;
            big_shl(&r2, 1);
            int c = big_cmp(&r2, &s);
            if (c > 0 || (c == 0 && (digit & 1))) digit++;
        } else if (high) {
            digit++;
        }
        digits[n++] = '0' + digit;
        break;
    }
    // Java prints at least two significant digits: with one, use the value
    // rounded to two (4.9E-324, not 5.0E-324)
    if (n == 1) {
        int d2[2];
        for (int i = 0; i < 2; i++) {
            big_mul_small(&r0, 10);
            d2[i] = 0;
            while (big_cmp(&r0, &s0) >= 0) {
                big_sub(&r0, &s0);
                d2[i]++;
            }
        }
        big_shl(&r0, 1);
        int c = big_cmp(&r0, &s0);
        if (c > 0 || (c == 0 && (d2[1] & 1))) {
            if (++d2[1] == 10) {
                d2[1] = 0;
                if (++d2[0] == 10) {
                    d2[0] = 1;
                    k++;
                }
            }
        }
        digits[0] = '0' + d2[0];
        digits[1] = '0' + d2[1];
        n = d2[1] ? 2 : 1;
    }
    digits[n] = 0;
    *exp = k;
    return n;
}

static int format_java(double d, int bits, char *out) {
    char *p = out;
    if (d != d) return sprintf(out, "NaN");
    if (d < 0 || (d == 0 && 1 / d < 0)) {
        *p++ = '-';
        d = -d;
    }
    if (d == __builtin_inf()) return (int)(p - out) + sprintf(p, "Infinity");
    if (d == 0) return (int)(p - out) + sprintf(p, "0.0");
    char dig[32];
    int k, n = shortest_digits(d, bits, dig, &k);
    int e = k - 1; // d = d1.d2d3... * 10^e
    if (e >= -3 && e < 7) {
        if (e >= 0) {
            for (int i = 0; i <= e; i++) *p++ = i < n ? dig[i] : '0';
            *p++ = '.';
            if (n > e + 1)
                for (int i = e + 1; i < n; i++) *p++ = dig[i];
            else
                *p++ = '0';
        } else {
            *p++ = '0';
            *p++ = '.';
            for (int i = 0; i < -e - 1; i++) *p++ = '0';
            for (int i = 0; i < n; i++) *p++ = dig[i];
        }
        *p = 0;
    } else {
        *p++ = dig[0];
        *p++ = '.';
        if (n > 1)
            for (int i = 1; i < n; i++) *p++ = dig[i];
        else
            *p++ = '0';
        p += sprintf(p, "E%d", e);
    }
    return (int)(p - out);
}

int format_double(double d, char *out) {
    return format_java(d, 53, out);
}

int format_float(float f, char *out) {
    return format_java(f, 24, out);
}
