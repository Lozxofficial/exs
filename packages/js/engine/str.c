// Strings: UTF-16 text, interning, and exact number <-> text conversion.

static Str *str_new(uint32_t len) {
    Str *s = gc_alloc(sizeof(Str) + (size_t)len * 2, GC_STR);
    s->len = len;
    return s;
}

// Decodes UTF-8 (invalid bytes become U+FFFD) into UTF-16.
static Str *str_from_utf8(const char *p, size_t n) {
    const unsigned char *s = (const unsigned char *)p;
    bool ascii = true;
    for (size_t i = 0; i < n; i++)
        if (s[i] >= 0x80) {
            ascii = false;
            break;
        }
    if (ascii) {
        Str *r = str_new(n);
        for (size_t i = 0; i < n; i++) r->c[i] = s[i];
        return r;
    }
    SB b;
    sb_init(&b);
    for (size_t i = 0; i < n;) {
        uint32_t c = s[i], need, min;
        if (c < 0x80) {
            sb_ch(&b, c);
            i++;
            continue;
        } else if ((c & 0xE0) == 0xC0) need = 1, c &= 0x1F, min = 0x80;
        else if ((c & 0xF0) == 0xE0) need = 2, c &= 0x0F, min = 0x800;
        else if ((c & 0xF8) == 0xF0) need = 3, c &= 0x07, min = 0x10000;
        else {
            sb_ch(&b, 0xFFFD);
            i++;
            continue;
        }
        size_t j = 1;
        for (; j <= need; j++) {
            if (i + j >= n || (s[i + j] & 0xC0) != 0x80) break;
            c = c << 6 | (s[i + j] & 0x3F);
        }
        if (j <= need || c < min || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) {
            sb_ch(&b, 0xFFFD);
            i += j;
            continue;
        }
        sb_ch(&b, c);
        i += need + 1;
    }
    Str *r = sb_done(&b);
    return r;
}

static Str *str_c(const char *s) { return str_from_utf8(s, strlen(s)); }

// UTF-8 encoding; lone surrogates become U+FFFD.
static char *str_utf8(Str *s, size_t *outlen) {
    size_t cap = (size_t)s->len * 3 + 1, n = 0;
    char *o = xmalloc(cap);
    for (uint32_t i = 0; i < s->len; i++) {
        uint32_t c = s->c[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s->len && s->c[i + 1] >= 0xDC00 && s->c[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s->c[i + 1] - 0xDC00);
            i++;
        } else if (c >= 0xD800 && c < 0xE000)
            c = 0xFFFD;
        if (c < 0x80) o[n++] = c;
        else if (c < 0x800) o[n++] = 0xC0 | c >> 6, o[n++] = 0x80 | (c & 0x3F);
        else if (c < 0x10000)
            o[n++] = 0xE0 | c >> 12, o[n++] = 0x80 | (c >> 6 & 0x3F), o[n++] = 0x80 | (c & 0x3F);
        else
            o[n++] = 0xF0 | c >> 18, o[n++] = 0x80 | (c >> 12 & 0x3F), o[n++] = 0x80 | (c >> 6 & 0x3F),
            o[n++] = 0x80 | (c & 0x3F);
    }
    o[n] = 0;
    if (outlen) *outlen = n;
    return o;
}

static uint32_t hash_u16(const uint16_t *c, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ c[i]) * 16777619u;
    return h | 1;
}

static uint32_t str_hash(Str *s) {
    if (!s->hash) s->hash = hash_u16(s->c, s->len);
    return s->hash;
}

static bool str_eq(Str *a, Str *b) {
    if (a == b) return true;
    if (a->len != b->len) return false;
    if (a->interned && b->interned) return false;
    return !memcmp(a->c, b->c, (size_t)a->len * 2);
}

static int str_cmp(Str *a, Str *b) {
    uint32_t n = a->len < b->len ? a->len : b->len;
    for (uint32_t i = 0; i < n; i++)
        if (a->c[i] != b->c[i]) return a->c[i] < b->c[i] ? -1 : 1;
    return a->len < b->len ? -1 : a->len > b->len;
}

static void intern_grow(void) {
    uint32_t oc = R.capintern;
    Str **old = R.intern;
    R.capintern = oc ? oc * 2 : 1024;
    R.intern = xcalloc(R.capintern, sizeof(Str *));
    R.nintern = 0;
    for (uint32_t i = 0; i < oc; i++) {
        Str *s = old[i];
        if (s && s != (Str *)1) {
            uint32_t m = R.capintern - 1, j = str_hash(s) & m;
            while (R.intern[j]) j = (j + 1) & m;
            R.intern[j] = s;
            R.nintern++;
        }
    }
    free(old);
}

static Str *intern_lookup(const uint16_t *c, uint32_t n, uint32_t h, uint32_t *slot) {
    uint32_t m = R.capintern - 1, j = h & m, tomb = UINT32_MAX;
    for (;;) {
        Str *s = R.intern[j];
        if (!s) break;
        if (s == (Str *)1) {
            if (tomb == UINT32_MAX) tomb = j;
        } else if (s->hash == h && s->len == n && (!n || !memcmp(s->c, c, (size_t)n * 2)))
            return s;
        j = (j + 1) & m;
    }
    *slot = tomb != UINT32_MAX ? tomb : j;
    return NULL;
}

static Str *intern_str(Str *s) {
    if (s->interned) return s;
    if ((R.nintern + 1) * 2 > R.capintern) intern_grow();
    uint32_t h = str_hash(s), slot;
    Str *f = intern_lookup(s->c, s->len, h, &slot);
    if (f) return f;
    s->interned = 1;
    if (!R.intern[slot]) R.nintern++;
    R.intern[slot] = s;
    return s;
}

static Str *intern_u16(const uint16_t *c, uint32_t n) {
    if ((R.nintern + 1) * 2 > R.capintern) intern_grow();
    uint32_t h = hash_u16(c, n), slot;
    Str *f = intern_lookup(c, n, h, &slot);
    if (f) return f;
    Str *s = str_new(n);
    memcpy(s->c, c, (size_t)n * 2);
    s->hash = h;
    s->interned = 1;
    if (!R.intern[slot]) R.nintern++;
    R.intern[slot] = s;
    return s;
}

static Str *intern_utf8(const char *s, size_t n) {
    uint16_t buf[64];
    bool ascii = n <= 64;
    for (size_t i = 0; ascii && i < n; i++) {
        if ((unsigned char)s[i] >= 0x80) ascii = false;
        else buf[i] = (unsigned char)s[i];
    }
    if (ascii) return intern_u16(buf, n);
    return intern_str(str_from_utf8(s, n));
}

static Str *intern_c(const char *s) { return intern_utf8(s, strlen(s)); }
__attribute__((unused)) static Str *S(const char *s) { return intern_c(s); }

static Str *str_concat(Str *a, Str *b) {
    if (!a->len) return b;
    if (!b->len) return a;
    if ((uint64_t)a->len + b->len > (1u << 30)) {
        throw_error(E_RANGE, "Invalid string length");
        return NULL;
    }
    Str *s = str_new(a->len + b->len);
    memcpy(s->c, a->c, (size_t)a->len * 2);
    memcpy(s->c + a->len, b->c, (size_t)b->len * 2);
    return s;
}

static Str *str_sub(Str *s, uint32_t from, uint32_t to) {
    if (from >= to) return intern_u16(NULL, 0);
    if (from == 0 && to == s->len) return s;
    if (to - from == 1 && s->c[from] < 128) return intern_u16(s->c + from, 1);
    Str *r = str_new(to - from);
    memcpy(r->c, s->c + from, (size_t)(to - from) * 2);
    return r;
}

static bool str_is_index(Str *s, uint32_t *out) {
    if (s->index_state == 0) {
        s->index_state = 2;
        if (s->len > 0 && s->len <= 10 && !(s->len > 1 && s->c[0] == '0')) {
            uint64_t v = 0;
            uint32_t i = 0;
            for (; i < s->len; i++) {
                if (s->c[i] < '0' || s->c[i] > '9') break;
                v = v * 10 + (s->c[i] - '0');
            }
            if (i == s->len && v < 4294967295u) {
                s->index_state = 1;
                s->index = (uint32_t)v;
            }
        }
    }
    if (s->index_state == 1) {
        *out = s->index;
        return true;
    }
    return false;
}

static Str *small_ints[256];

static Str *str_from_index(uint32_t i) {
    if (i < 256 && small_ints[i]) return small_ints[i];
    char buf[16];
    snprintf(buf, sizeof(buf), "%u", i);
    Str *s = intern_c(buf);
    return s;
}

// --- string builder ---

static void sb_init(SB *b) {
    b->c = NULL;
    b->len = b->cap = 0;
}
static void sb_grow(SB *b, uint32_t need) {
    if (b->len + need <= b->cap) return;
    uint32_t nc = b->cap ? b->cap * 2 : 32;
    while (nc < b->len + need) nc *= 2;
    b->c = xrealloc(b->c, (size_t)nc * 2);
    b->cap = nc;
}
static void sb_ch(SB *b, uint32_t ch) {
    if (ch >= 0x10000) {
        sb_grow(b, 2);
        ch -= 0x10000;
        b->c[b->len++] = 0xD800 + (ch >> 10);
        b->c[b->len++] = 0xDC00 + (ch & 0x3FF);
    } else {
        sb_grow(b, 1);
        b->c[b->len++] = ch;
    }
}
static void sb_u16(SB *b, const uint16_t *c, uint32_t n) {
    sb_grow(b, n);
    if (n) memcpy(b->c + b->len, c, (size_t)n * 2);
    b->len += n;
}
static void sb_str(SB *b, Str *s) { sb_u16(b, s->c, s->len); }
static void sb_cstr(SB *b, const char *s) {
    size_t n = strlen(s);
    bool ascii = true;
    for (size_t i = 0; i < n; i++) ascii &= (unsigned char)s[i] < 0x80;
    if (ascii) {
        sb_grow(b, n);
        for (size_t i = 0; i < n; i++) b->c[b->len++] = (unsigned char)s[i];
    } else
        sb_str(b, str_from_utf8(s, n));
}
static Str *sb_done(SB *b) {
    Str *s = str_new(b->len);
    if (b->len) memcpy(s->c, b->c, (size_t)b->len * 2);
    free(b->c);
    b->c = NULL;
    b->len = b->cap = 0;
    return s;
}
static void sb_free(SB *b) {
    free(b->c);
    b->c = NULL;
}

// --- big integers, for exact decimal conversion ---

#define BN_WORDS 160
typedef struct {
    uint32_t w[BN_WORDS];
    int n; // used words
} BN;

static void bn_set(BN *a, uint64_t v) {
    memset(a, 0, sizeof(*a));
    a->w[0] = (uint32_t)v;
    a->w[1] = (uint32_t)(v >> 32);
    a->n = a->w[1] ? 2 : a->w[0] ? 1 : 0;
}
static void bn_mul_small(BN *a, uint32_t m) {
    uint64_t carry = 0;
    for (int i = 0; i < a->n; i++) {
        uint64_t t = (uint64_t)a->w[i] * m + carry;
        a->w[i] = (uint32_t)t;
        carry = t >> 32;
    }
    if (carry && a->n < BN_WORDS) a->w[a->n++] = (uint32_t)carry;
}
static void bn_add_small(BN *a, uint32_t v) {
    uint64_t carry = v;
    for (int i = 0; carry && i < BN_WORDS; i++) {
        uint64_t t = (uint64_t)a->w[i] + carry;
        a->w[i] = (uint32_t)t;
        carry = t >> 32;
        if (i >= a->n) a->n = i + 1;
    }
}
static void bn_shl(BN *a, int bits) {
    if (!a->n || bits <= 0) return;
    int ws = bits / 32, bs = bits % 32;
    int nn = a->n + ws + 1;
    if (nn > BN_WORDS) nn = BN_WORDS;
    for (int i = nn - 1; i >= 0; i--) {
        uint64_t hi = i - ws >= 0 && i - ws < a->n ? a->w[i - ws] : 0;
        uint64_t lo = i - ws - 1 >= 0 && i - ws - 1 < a->n ? a->w[i - ws - 1] : 0;
        a->w[i] = bs ? (uint32_t)(hi << bs | lo >> (32 - bs)) : (uint32_t)hi;
    }
    a->n = nn;
    while (a->n && !a->w[a->n - 1]) a->n--;
}
static void bn_pow10(BN *a, int e) {
    while (e >= 9) bn_mul_small(a, 1000000000), e -= 9;
    static const uint32_t p[] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000};
    if (e > 0) bn_mul_small(a, p[e]);
}
static int bn_cmp(const BN *a, const BN *b) {
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (int i = a->n - 1; i >= 0; i--)
        if (a->w[i] != b->w[i]) return a->w[i] < b->w[i] ? -1 : 1;
    return 0;
}
static void bn_add(BN *r, const BN *a, const BN *b) {
    uint64_t carry = 0;
    int n = a->n > b->n ? a->n : b->n;
    for (int i = 0; i < n; i++) {
        uint64_t t = (uint64_t)(i < a->n ? a->w[i] : 0) + (i < b->n ? b->w[i] : 0) + carry;
        r->w[i] = (uint32_t)t;
        carry = t >> 32;
    }
    r->n = n;
    if (carry && n < BN_WORDS) r->w[r->n++] = 1;
}
static void bn_sub(BN *a, const BN *b) { // a -= b, a >= b
    int64_t borrow = 0;
    for (int i = 0; i < a->n; i++) {
        int64_t t = (int64_t)a->w[i] - (i < b->n ? b->w[i] : 0) - borrow;
        borrow = t < 0;
        a->w[i] = (uint32_t)(t + (borrow ? ((int64_t)1 << 32) : 0));
    }
    while (a->n && !a->w[a->n - 1]) a->n--;
}

// Shortest decimal digits that read back as d (Steele & White / Burger &
// Dybvig free-format printing). d > 0, finite. Returns the digit count;
// d = 0.digits * 10^*k.
static int shortest_digits(double d, char *digits, int *k) {
    uint64_t bits;
    memcpy(&bits, &d, 8);
    int be = (int)(bits >> 52 & 0x7FF);
    uint64_t f = bits & ((1ull << 52) - 1);
    int e;
    if (be) f |= 1ull << 52, e = be - 1075;
    else e = -1074;
    bool even = !(f & 1);
    BN r, s, mp, mm;
    bool unequal = be > 1 && f == 1ull << 52; // the gap below is half the gap above
    if (e >= 0) {
        bn_set(&r, f);
        bn_shl(&r, e + (unequal ? 2 : 1));
        bn_set(&s, unequal ? 4 : 2);
        bn_set(&mp, 1);
        bn_shl(&mp, e + (unequal ? 1 : 0));
        bn_set(&mm, 1);
        bn_shl(&mm, e);
    } else {
        bn_set(&r, f);
        bn_shl(&r, unequal ? 2 : 1);
        bn_set(&s, 1);
        bn_shl(&s, -e + (unequal ? 2 : 1));
        bn_set(&mp, unequal ? 2 : 1);
        bn_set(&mm, 1);
    }
    int kk = (int)ceil(log10(d) - 1e-10);
    if (kk >= 0) bn_pow10(&s, kk);
    else {
        bn_pow10(&r, -kk);
        bn_pow10(&mp, -kk);
        bn_pow10(&mm, -kk);
    }
    // fix the estimate
    BN t;
    for (;;) {
        bn_add(&t, &r, &mp);
        int c = bn_cmp(&t, &s);
        if (c > 0 || (even && c == 0)) {
            bn_mul_small(&s, 10);
            kk++;
        } else
            break;
    }
    for (;;) {
        BN r10 = r, mp10 = mp;
        bn_mul_small(&r10, 10);
        bn_mul_small(&mp10, 10);
        bn_add(&t, &r10, &mp10);
        int c = bn_cmp(&t, &s);
        if (c < 0 || (!even && c == 0)) {
            r = r10;
            mp = mp10;
            bn_mul_small(&mm, 10);
            kk--;
        } else
            break;
    }
    int n = 0;
    for (;;) {
        bn_mul_small(&r, 10);
        bn_mul_small(&mp, 10);
        bn_mul_small(&mm, 10);
        int dgt = 0;
        while (bn_cmp(&r, &s) >= 0) {
            bn_sub(&r, &s);
            dgt++;
        }
        int c1 = bn_cmp(&r, &mm);
        bool tc1 = c1 < 0 || (even && c1 == 0);
        bn_add(&t, &r, &mp);
        int c2 = bn_cmp(&t, &s);
        bool tc2 = c2 > 0 || (even && c2 == 0);
        if (!tc1 && !tc2) {
            digits[n++] = '0' + dgt;
            if (n > 40) break;
            continue;
        }
        if (tc1 && !tc2) digits[n++] = '0' + dgt;
        else if (!tc1 && tc2) digits[n++] = '0' + dgt + 1;
        else {
            BN r2 = r;
            bn_shl(&r2, 1);
            int c = bn_cmp(&r2, &s);
            digits[n++] = '0' + dgt + (c > 0 || (c == 0 && (dgt & 1)));
        }
        break;
    }
    *k = kk;
    return n;
}

// Number::toString(10).
static void num_format(double d, char *buf) {
    if (d != d) {
        strcpy(buf, "NaN");
        return;
    }
    if (d == 0) {
        strcpy(buf, "0");
        return;
    }
    char *o = buf;
    if (d < 0) *o++ = '-', d = -d;
    if (isinf(d)) {
        strcpy(o, "Infinity");
        return;
    }
    if (d < 1e15 && d == floor(d)) {
        snprintf(o, 32, "%llu", (unsigned long long)d);
        return;
    }
    char dg[48];
    int n_, k;
    int nd = shortest_digits(d, dg, &k);
    n_ = k; // d = 0.dg * 10^k, so the point is after n_ digits
    (void)n_;
    int n = k;
    if (nd <= n && n <= 21) {
        memcpy(o, dg, nd);
        o += nd;
        for (int i = nd; i < n; i++) *o++ = '0';
        *o = 0;
    } else if (0 < n && n <= 21) {
        memcpy(o, dg, n);
        o += n;
        *o++ = '.';
        memcpy(o, dg + n, nd - n);
        o[nd - n] = 0;
    } else if (-6 < n && n <= 0) {
        *o++ = '0';
        *o++ = '.';
        for (int i = 0; i < -n; i++) *o++ = '0';
        memcpy(o, dg, nd);
        o[nd] = 0;
    } else {
        *o++ = dg[0];
        if (nd > 1) {
            *o++ = '.';
            memcpy(o, dg + 1, nd - 1);
            o += nd - 1;
        }
        sprintf(o, "e%c%d", n - 1 >= 0 ? '+' : '-', abs(n - 1));
    }
}

// Exact decimal digits of d (> 0) to a fixed number of digits after the
// point (toFixed) or significant digits (toPrecision / toExponential).
// mode 0: frac digits after point; mode 1: sig significant digits.
// Returns digits without point; *k = position of the point (d ~ 0.digits*10^k).
static int exact_digits(double d, int mode, int want, char *out, int *k) {
    uint64_t bits;
    memcpy(&bits, &d, 8);
    int be = (int)(bits >> 52 & 0x7FF);
    uint64_t f = bits & ((1ull << 52) - 1);
    int e;
    if (be) f |= 1ull << 52, e = be - 1075;
    else e = -1074;
    // d = f * 2^e = num / den
    BN num, den;
    bn_set(&num, f);
    bn_set(&den, 1);
    if (e >= 0) bn_shl(&num, e);
    else bn_shl(&den, -e);
    // integer part digits count
    int kk = d >= 1 ? (int)floor(log10(d)) + 1 : (int)floor(log10(d)) + 1;
    // normalise so that num/den in [0.1, 1) * 10^kk
    BN tden = den;
    if (kk >= 0) bn_pow10(&tden, kk);
    else bn_pow10(&num, -kk);
    // fix estimate
    while (bn_cmp(&num, &tden) >= 0) {
        bn_mul_small(&tden, 10);
        kk++;
    }
    for (;;) {
        BN t = num;
        bn_mul_small(&t, 10);
        if (bn_cmp(&t, &tden) < 0) {
            num = t;
            kk--;
        } else
            break;
    }
    int ndig = mode == 0 ? kk + want : want;
    if (ndig < 0) {
        *k = kk;
        return -1; // rounds to 0 (or to one unit; caller handles)
    }
    int n = 0;
    for (int i = 0; i < ndig && i < 1100; i++) {
        bn_mul_small(&num, 10);
        int dg = 0;
        while (bn_cmp(&num, &tden) >= 0) {
            bn_sub(&num, &tden);
            dg++;
        }
        out[n++] = '0' + dg;
    }
    // round half up (as JS toFixed does on the exact value)
    BN t = num;
    bn_shl(&t, 1);
    if (bn_cmp(&t, &tden) >= 0) {
        int i = n - 1;
        while (i >= 0 && out[i] == '9') out[i--] = '0';
        if (i >= 0) out[i]++;
        else {
            memmove(out + 1, out, n);
            out[0] = '1';
            kk++;
            if (mode == 1) n--; // keep the requested count
            else n++;
        }
    }
    *k = kk;
    return n;
}

static Str *num_to_str(double d) {
    if (d >= 0 && d < 256 && d == (int)d && !(d == 0 && signbit(d))) return str_from_index((uint32_t)d);
    char buf[64];
    num_format(d, buf);
    return str_c(buf);
}

// Exact decimal to double: an estimate, corrected by comparing with the
// halfway points in big integers.
static double parse_number_exact(const char *s, size_t n) {
    char digits[800];
    int nd = 0, exp10 = 0;
    bool sticky = false, seen_point = false;
    size_t i = 0;
    for (; i < n; i++) {
        char c = s[i];
        if (c == '.') {
            seen_point = true;
            continue;
        }
        if (c == '_') continue;
        if (c < '0' || c > '9') break;
        if (nd == 0 && c == '0') {
            if (seen_point) exp10--;
            continue;
        }
        if (nd < 780) {
            digits[nd++] = c;
            if (seen_point) exp10--;
        } else {
            if (c != '0') sticky = true;
            if (!seen_point) exp10++;
        }
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        bool neg = false;
        if (i < n && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
        long e = 0;
        for (; i < n && s[i] >= '0' && s[i] <= '9'; i++)
            if (e < 100000) e = e * 10 + (s[i] - '0');
        exp10 += neg ? -e : e;
    }
    if (nd == 0) return 0;
    // value = digits * 10^exp10
    if (nd + exp10 > 310) return INFINITY;
    if (nd + exp10 < -330) return 0;
    // fast path: exact in double
    if (nd <= 15 && !sticky && exp10 >= -22 && exp10 <= 22) {
        double v = 0;
        for (int j = 0; j < nd; j++) v = v * 10 + (digits[j] - '0');
        static const double p10[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
                                     1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
        return exp10 >= 0 ? v * p10[exp10] : v / p10[-exp10];
    }
    char buf[840];
    memcpy(buf, digits, nd);
    snprintf(buf + nd, 40, "e%d", exp10);
    double x = strtod(buf, NULL);
    if (isinf(x)) x = 1.7976931348623157e308;
    // the decimal as an integer (sticky adds a tiny bit)
    for (int iter = 0; iter < 64; iter++) {
        if (x == 0) x = 4.9406564584124654e-324;
        uint64_t bits;
        memcpy(&bits, &x, 8);
        int be = (int)(bits >> 52 & 0x7FF);
        uint64_t m = bits & ((1ull << 52) - 1);
        int e;
        if (be) m |= 1ull << 52, e = be - 1075;
        else e = -1074;
        // compare D*10^exp10 with (2m+1)*2^(e-1)
        BN lhs, rhs;
        bn_set(&lhs, 0);
        for (int j = 0; j < nd; j++) {
            bn_mul_small(&lhs, 10);
            bn_add_small(&lhs, digits[j] - '0');
        }
        if (sticky) {
            bn_mul_small(&lhs, 10);
            bn_add_small(&lhs, 1);
        }
        int ex = exp10 - (sticky ? 1 : 0);
        bn_set(&rhs, 2 * m + 1);
        int e2 = e - 1;
        if (ex >= 0) bn_pow10(&lhs, ex);
        else bn_pow10(&rhs, -ex);
        if (e2 >= 0) bn_shl(&rhs, e2);
        else bn_shl(&lhs, -e2);
        int c = bn_cmp(&lhs, &rhs);
        if (c > 0 || (c == 0 && (m & 1))) {
            double nx = nextafter(x, INFINITY);
            if (isinf(nx)) return nx;
            // also check the lower half of the next value isn't needed: loop again
            x = nx;
            continue;
        }
        // compare with the lower halfway point (2m-1)*2^(e-1) (or below for powers of two)
        BN lhs2, rhs2;
        bn_set(&lhs2, 0);
        for (int j = 0; j < nd; j++) {
            bn_mul_small(&lhs2, 10);
            bn_add_small(&lhs2, digits[j] - '0');
        }
        if (sticky) {
            bn_mul_small(&lhs2, 10);
            bn_add_small(&lhs2, 1);
        }
        bool pow2 = be > 1 && m == 1ull << 52;
        if (pow2) {
            bn_set(&rhs2, 4 * m - 1);
            e2 = e - 2;
        } else {
            bn_set(&rhs2, 2 * m - 1);
            e2 = e - 1;
        }
        if (ex >= 0) bn_pow10(&lhs2, ex);
        else bn_pow10(&rhs2, -ex);
        if (e2 >= 0) bn_shl(&rhs2, e2);
        else bn_shl(&lhs2, -e2);
        c = bn_cmp(&lhs2, &rhs2);
        if (c < 0 || (c == 0 && (m & 1))) {
            x = nextafter(x, 0);
            continue;
        }
        return x;
    }
    return x;
}

// StringToNumber: whitespace-trimmed decimal, hex/octal/binary, Infinity.
static bool is_js_space(uint32_t c) {
    return c == 9 || c == 10 || c == 11 || c == 12 || c == 13 || c == 32 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000 || c == 0xFEFF;
}

static double str_to_num(Str *s) {
    uint32_t a = 0, b = s->len;
    while (a < b && is_js_space(s->c[a])) a++;
    while (b > a && is_js_space(s->c[b - 1])) b--;
    if (a == b) return 0;
    char buf[1024];
    uint32_t n = b - a;
    if (n >= sizeof(buf)) return NAN;
    for (uint32_t i = 0; i < n; i++) {
        if (s->c[a + i] > 127) return NAN;
        buf[i] = (char)s->c[a + i];
    }
    buf[n] = 0;
    if (n > 2 && buf[0] == '0' && strchr("xXoObB", buf[1])) {
        int base = (buf[1] | 32) == 'x' ? 16 : (buf[1] | 32) == 'o' ? 8 : 2;
        double v = 0;
        for (uint32_t i = 2; i < n; i++) {
            int c = buf[i], dg;
            if (c >= '0' && c <= '9') dg = c - '0';
            else if ((c | 32) >= 'a' && (c | 32) <= 'z') dg = (c | 32) - 'a' + 10;
            else return NAN;
            if (dg >= base) return NAN;
            v = v * base + dg;
        }
        return v;
    }
    const char *p = buf;
    bool neg = false;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if (!strcmp(p, "Infinity")) return neg ? -INFINITY : INFINITY;
    // validate: digits [. digits] [e[+-]digits]
    const char *q = p;
    bool any = false;
    while (*q >= '0' && *q <= '9') q++, any = true;
    if (*q == '.') {
        q++;
        while (*q >= '0' && *q <= '9') q++, any = true;
    }
    if (!any) return NAN;
    if (*q == 'e' || *q == 'E') {
        q++;
        if (*q == '+' || *q == '-') q++;
        if (!(*q >= '0' && *q <= '9')) return NAN;
        while (*q >= '0' && *q <= '9') q++;
    }
    if (*q) return NAN;
    double v = parse_number_exact(p, q - p);
    return neg ? -v : v;
}

static int hexv(uint16_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 32;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
