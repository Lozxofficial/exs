// Values: strings, arrays, conversions and comparison.
#include "php.h"

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("php: out of memory\n", stderr);
        exit(255);
    }
    return p;
}

void *xcalloc(size_t n, size_t m) {
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) {
        fputs("php: out of memory\n", stderr);
        exit(255);
    }
    return p;
}

void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        fputs("php: out of memory\n", stderr);
        exit(255);
    }
    return p;
}

// --- strings ------------------------------------------------------------------------------------

Str *str_alloc(size_t n) {
    Str *s = xmalloc(sizeof(Str) + n + 1);
    s->rc = 1;
    s->hash = 0;
    s->len = n;
    s->data[n] = 0;
    return s;
}

Str *str_new(const char *p, size_t n) {
    Str *s = str_alloc(n);
    if (n) memcpy(s->data, p, n);
    return s;
}

Str *str_c(const char *p) { return str_new(p, strlen(p)); }

Str *str_fmt(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[256];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < (int)sizeof(tmp)) return str_new(tmp, n);
    Str *s = str_alloc(n);
    va_start(ap, fmt);
    vsnprintf(s->data, n + 1, fmt, ap);
    va_end(ap);
    return s;
}

Str *str_intern(const char *p) {
    Str *s = str_c(p);
    s->rc = 1 << 30;
    return s;
}

Str *str_lower(Str *s) {
    Str *r = str_alloc(s->len);
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        r->data[i] = c >= 'A' && c <= 'Z' ? c + 32 : c;
    }
    return r;
}

uint32_t str_hash(Str *s) {
    if (s->hash) return s->hash;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < s->len; i++) h = (h ^ (uint8_t)s->data[i]) * 16777619u;
    if (!h) h = 1;
    s->hash = h;
    return h;
}

bool str_eq(Str *a, Str *b) {
    return a == b || (a->len == b->len && (!a->hash || !b->hash || a->hash == b->hash) &&
                      !memcmp(a->data, b->data, a->len));
}

bool str_eqc(Str *a, const char *c) {
    size_t n = strlen(c);
    return a->len == n && !memcmp(a->data, c, n);
}

// --- buffers ------------------------------------------------------------------------------------

void buf_put(Buf *b, const void *p, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2 + 16;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->len, p, n);
    b->len += n;
    b->s[b->len] = 0;
}

void buf_putc(Buf *b, char c) { buf_put(b, &c, 1); }
void buf_puts(Buf *b, const char *s) { buf_put(b, s, strlen(s)); }

void buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < (int)sizeof(tmp)) {
        buf_put(b, tmp, n);
        return;
    }
    char *big = xmalloc(n + 1);
    va_start(ap, fmt);
    vsnprintf(big, n + 1, fmt, ap);
    va_end(ap);
    buf_put(b, big, n);
    free(big);
}

Str *buf_str(Buf *b) {
    Str *s = str_new(b->s ? b->s : "", b->len);
    free(b->s);
    b->s = NULL;
    b->len = b->cap = 0;
    return s;
}

// --- arrays -------------------------------------------------------------------------------------

static uint32_t int_hash(int64_t k) {
    uint64_t x = (uint64_t)k;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (uint32_t)x;
}

Arr *arr_new(uint32_t cap) {
    Arr *a = xcalloc(1, sizeof(Arr));
    a->rc = 1;
    if (cap < 4) cap = 4;
    a->cap = cap;
    a->b = xmalloc(sizeof(Bucket) * cap);
    a->hash = xmalloc(sizeof(int32_t) * cap * 2);
    memset(a->hash, 0xff, sizeof(int32_t) * cap * 2);
    return a;
}

static void arr_rehash(Arr *a) {
    uint32_t mask = a->cap * 2 - 1;
    memset(a->hash, 0xff, sizeof(int32_t) * a->cap * 2);
    for (uint32_t i = 0; i < a->used; i++) {
        Bucket *bk = &a->b[i];
        if (bk->v.t == T_UNDEF) continue;
        uint32_t slot = bk->h & mask;
        bk->next = a->hash[slot];
        a->hash[slot] = i;
    }
}

void arr_compact(Arr *a) {
    if (a->count == a->used) return;
    uint32_t j = 0, newpos = a->count;
    for (uint32_t i = 0; i < a->used; i++) {
        if (a->b[i].v.t == T_UNDEF) continue;
        if (i == a->pos) newpos = j;
        if (i != j) a->b[j] = a->b[i];
        j++;
    }
    if (a->pos >= a->used) newpos = j;
    a->pos = newpos;
    a->used = j;
    arr_rehash(a);
}

static void arr_grow(Arr *a) {
    if (a->count < a->used * 3 / 4 && a->used >= 8) {
        arr_compact(a);
        if (a->used < a->cap) return;
    }
    a->cap *= 2;
    a->b = xrealloc(a->b, sizeof(Bucket) * a->cap);
    a->hash = xrealloc(a->hash, sizeof(int32_t) * a->cap * 2);
    arr_compact(a);
    arr_rehash(a);
}

Arr *arr_dup(Arr *a) {
    Arr *n = xcalloc(1, sizeof(Arr));
    n->rc = 1;
    n->cap = a->cap;
    n->used = a->used;
    n->count = a->count;
    n->next_index = a->next_index;
    n->pos = a->pos;
    n->b = xmalloc(sizeof(Bucket) * a->cap);
    n->hash = xmalloc(sizeof(int32_t) * a->cap * 2);
    memcpy(n->b, a->b, sizeof(Bucket) * a->used);
    memcpy(n->hash, a->hash, sizeof(int32_t) * a->cap * 2);
    for (uint32_t i = 0; i < n->used; i++) {
        Bucket *bk = &n->b[i];
        if (bk->v.t == T_UNDEF) continue;
        if (bk->key) bk->key->rc++;
        // a reference with only this array holding it is copied as a value
        if (bk->v.t == T_REF && bk->v.r->rc == 1) {
            bk->v = copy_val(bk->v);
        } else
            incref(bk->v);
    }
    return n;
}

Arr *arr_sep(Value *slot) {
    if (slot->t != T_ARR) return NULL;
    if (slot->a->rc > 1) {
        Arr *n = arr_dup(slot->a);
        slot->a->rc--;
        slot->a = n;
    }
    return slot->a;
}

bool key_normalize(Value k, Value *out) {
    k = deref(k);
    switch (k.t) {
    case T_INT: *out = k; return true;
    case T_STR: {
        // decimal integer strings are integer keys
        const char *s = k.s->data;
        size_t n = k.s->len;
        if (n > 0 && n < 20 && (s[0] != '0' || n == 1)) {
            size_t i = s[0] == '-' ? 1 : 0;
            if (i < n && !(s[0] == '-' && s[1] == '0')) {
                int64_t v = 0;
                bool ok = true;
                for (; i < n; i++) {
                    if (s[i] < '0' || s[i] > '9') {
                        ok = false;
                        break;
                    }
                    v = v * 10 + (s[i] - '0');
                }
                if (ok) {
                    *out = v_int(s[0] == '-' ? -v : v);
                    return true;
                }
            }
        }
        *out = k;
        return true;
    }
    case T_BOOL: *out = v_int(k.b); return true;
    case T_FLOAT:
        if (isnan(k.d) || isinf(k.d)) *out = v_int(0);
        else *out = v_int((int64_t)k.d);
        return true;
    case T_NULL:
    case T_UNDEF: *out = v_str(str_intern("")); return true;
    case T_RES: *out = v_int(k.res->id); return true;
    default: return false;
    }
}

static int32_t find_bucket(Arr *a, Value k, uint32_t *hp) {
    uint32_t h = k.t == T_INT ? int_hash(k.i) : str_hash(k.s);
    *hp = h;
    int32_t i = a->hash[h & (a->cap * 2 - 1)];
    while (i >= 0) {
        Bucket *bk = &a->b[i];
        if (bk->h == h) {
            if (k.t == T_INT ? (!bk->key && bk->ik == k.i) : (bk->key && str_eq(bk->key, k.s))) return i;
        }
        i = bk->next;
    }
    return -1;
}

Value *arr_get(Arr *a, Value key) {
    Value k;
    if (!key_normalize(key, &k)) return NULL;
    uint32_t h;
    int32_t i = find_bucket(a, k, &h);
    return i < 0 ? NULL : &a->b[i].v;
}

Value *arr_get_str(Arr *a, Str *k) { return arr_get(a, v_str(k)); }
Value *arr_get_int(Arr *a, int64_t k) { return arr_get(a, v_int(k)); }
Value *arr_get_cs(Arr *a, const char *k) {
    Str *s = str_c(k);
    Value *r = arr_get(a, v_str(s));
    free(s);
    return r;
}

Value *arr_lookup_or_add(Arr *a, Value k, bool *added) {
    uint32_t h;
    int32_t i = find_bucket(a, k, &h);
    if (i >= 0) {
        if (added) *added = false;
        return &a->b[i].v;
    }
    if (a->used >= a->cap) arr_grow(a);
    i = a->used++;
    Bucket *bk = &a->b[i];
    bk->h = h;
    if (k.t == T_INT) {
        bk->key = NULL;
        bk->ik = k.i;
        if (k.i >= a->next_index) a->next_index = k.i == INT64_MAX ? k.i : k.i + 1;
    } else {
        bk->key = k.s;
        k.s->rc++;
        bk->ik = 0;
    }
    bk->v = v_null();
    uint32_t slot = h & (a->cap * 2 - 1);
    bk->next = a->hash[slot];
    a->hash[slot] = i;
    a->count++;
    if (added) *added = true;
    return &bk->v;
}

void arr_set(Arr *a, Value key, Value v) {
    Value k;
    if (!key_normalize(key, &k)) {
        decref(v);
        return;
    }
    Value *slot = arr_lookup_or_add(a, k, NULL);
    Value old = *slot;
    *slot = v;
    decref(old);
}

void arr_set_str(Arr *a, Str *k, Value v) { arr_set(a, v_str(k), v); }
void arr_set_int(Arr *a, int64_t k, Value v) { arr_set(a, v_int(k), v); }
void arr_set_cs(Arr *a, const char *k, Value v) {
    Str *s = str_c(k);
    arr_set(a, v_str(s), v);
    decref(v_str(s));
}

void arr_push(Arr *a, Value v) { arr_set(a, v_int(a->next_index), v); }

bool arr_del(Arr *a, Value key) {
    Value k;
    if (!key_normalize(key, &k)) return false;
    uint32_t h;
    int32_t i = find_bucket(a, k, &h);
    if (i < 0) return false;
    // unlink from the chain
    int32_t *pp = &a->hash[h & (a->cap * 2 - 1)];
    while (*pp != i) pp = &a->b[*pp].next;
    *pp = a->b[i].next;
    Bucket *bk = &a->b[i];
    Value old = bk->v;
    bk->v = v_undef();
    if (bk->key) decref(v_str(bk->key));
    bk->key = NULL;
    a->count--;
    decref(old);
    return true;
}

Value arr_key_at(Arr *a, uint32_t i) {
    Bucket *bk = &a->b[i];
    if (bk->key) {
        bk->key->rc++;
        return v_str(bk->key);
    }
    return v_int(bk->ik);
}

uint32_t arr_next_live(Arr *a, uint32_t i) {
    while (i < a->used && a->b[i].v.t == T_UNDEF) i++;
    return i;
}

void arr_reindex(Arr *a) {
    arr_compact(a);
    int64_t n = 0;
    for (uint32_t i = 0; i < a->used; i++) {
        Bucket *bk = &a->b[i];
        if (!bk->key) {
            bk->ik = n++;
            bk->h = int_hash(bk->ik);
        }
    }
    a->next_index = n;
    arr_rehash(a);
}

// --- conversions --------------------------------------------------------------------------------

// Parses a number at the start of s. Returns 1 for an int, 2 for a float, 0
// if s is not numeric. Leading whitespace is allowed, and trailing whitespace;
// with allow_trailing, anything after a number.
int numeric_str(const char *s, size_t n, int64_t *ip, double *dp, bool allow_trailing) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\v' || s[i] == '\f'))
        i++;
    size_t start = i;
    if (i < n && (s[i] == '+' || s[i] == '-')) i++;
    size_t digits = i;
    while (i < n && s[i] >= '0' && s[i] <= '9') i++;
    bool is_float = false;
    size_t intdigits = i - digits;
    size_t fracdigits = 0;
    if (i < n && s[i] == '.') {
        size_t j = i + 1;
        while (j < n && s[j] >= '0' && s[j] <= '9') j++;
        fracdigits = j - i - 1;
        if (intdigits || fracdigits) {
            is_float = true;
            i = j;
        }
    }
    if (!intdigits && !fracdigits) return 0;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        size_t j = i + 1;
        if (j < n && (s[j] == '+' || s[j] == '-')) j++;
        if (j < n && s[j] >= '0' && s[j] <= '9') {
            while (j < n && s[j] >= '0' && s[j] <= '9') j++;
            is_float = true;
            i = j;
        }
    }
    size_t end = i;
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\v' || s[i] == '\f'))
        i++;
    if (i < n && !allow_trailing) return 0;
    char tmp[64];
    size_t len = end - start;
    char *buf = len < sizeof(tmp) ? tmp : xmalloc(len + 1);
    memcpy(buf, s + start, len);
    buf[len] = 0;
    int r;
    if (!is_float) {
        // integers that overflow become floats
        bool neg = buf[0] == '-';
        const char *p = buf + (buf[0] == '-' || buf[0] == '+');
        uint64_t v = 0;
        bool over = false;
        for (; *p; p++) {
            uint64_t nv = v * 10 + (*p - '0');
            if (v > (UINT64_MAX - 9) / 10 || nv > (uint64_t)INT64_MAX + (neg ? 1 : 0)) {
                over = true;
                break;
            }
            v = nv;
        }
        if (over) {
            *dp = strtod(buf, NULL);
            r = 2;
        } else {
            *ip = neg ? (int64_t)(0 - v) : (int64_t)v;
            r = 1;
        }
    } else {
        *dp = strtod(buf, NULL);
        r = 2;
    }
    if (buf != tmp) free(buf);
    return r;
}

bool to_bool(Value v) {
    v = deref(v);
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: return false;
    case T_BOOL: return v.b;
    case T_INT: return v.i != 0;
    case T_FLOAT: return v.d != 0;
    case T_STR: return !(v.s->len == 0 || (v.s->len == 1 && v.s->data[0] == '0'));
    case T_ARR: return v.a->count != 0;
    default: return true;
    }
}

static int64_t dbl_to_int(double d) {
    if (isnan(d) || isinf(d)) return 0;
    if (d >= 9.2233720368547758e18 || d < -9.2233720368547758e18) {
        // PHP wraps modulo 2^64 on 64-bit platforms
        double m = fmod(d, 18446744073709551616.0);
        if (m < 0) m += 18446744073709551616.0;
        return (int64_t)(uint64_t)m;
    }
    return (int64_t)d;
}

int64_t to_int(Value v) {
    v = deref(v);
    switch (v.t) {
    case T_BOOL: return v.b;
    case T_INT: return v.i;
    case T_FLOAT: return dbl_to_int(v.d);
    case T_STR: {
        int64_t i;
        double d;
        int r = numeric_str(v.s->data, v.s->len, &i, &d, true);
        if (r == 1) return i;
        if (r == 2) return dbl_to_int(d);
        return 0;
    }
    case T_ARR: return v.a->count ? 1 : 0;
    case T_OBJ: return 1;
    case T_RES: return v.res->id;
    default: return 0;
    }
}

double to_float(Value v) {
    v = deref(v);
    switch (v.t) {
    case T_BOOL: return v.b;
    case T_INT: return (double)v.i;
    case T_FLOAT: return v.d;
    case T_STR: {
        int64_t i;
        double d;
        int r = numeric_str(v.s->data, v.s->len, &i, &d, true);
        if (r == 1) return (double)i;
        if (r == 2) return d;
        return 0;
    }
    case T_ARR: return v.a->count ? 1 : 0;
    case T_OBJ: return 1;
    case T_RES: return v.res->id;
    default: return 0;
    }
}

Value to_number(Value v, bool *ok) {
    v = deref(v);
    if (ok) *ok = true;
    switch (v.t) {
    case T_INT:
    case T_FLOAT: return v;
    case T_STR: {
        int64_t i;
        double d;
        int r = numeric_str(v.s->data, v.s->len, &i, &d, false);
        if (!r) {
            r = numeric_str(v.s->data, v.s->len, &i, &d, true);
            if (ok) *ok = false;
        }
        if (r == 1) return v_int(i);
        if (r == 2) return v_float(d);
        return v_int(0);
    }
    case T_NULL:
    case T_UNDEF: return v_int(0);
    case T_BOOL: return v_int(v.b);
    case T_ARR:
        if (ok) *ok = false;
        return v_int(v.a->count ? 1 : 0);
    default:
        if (ok) *ok = false;
        return v_int(1);
    }
}

// Formats d like PHP: prec significant digits (precision ini, 14 for echo)
// or, with prec -1, the shortest string that reads back as d (var_dump).
void fmt_double(Buf *b, double d, int prec) {
    if (isnan(d)) {
        buf_puts(b, "NAN");
        return;
    }
    if (isinf(d)) {
        buf_puts(b, d < 0 ? "-INF" : "INF");
        return;
    }
    if (d == 0) {
        buf_puts(b, signbit(d) ? "-0" : "0");
        return;
    }
    char digits[40];
    int p = prec;
    if (prec < 0) {
        for (p = 1; p <= 17; p++) {
            snprintf(digits, sizeof(digits), "%.*e", p - 1, d);
            if (strtod(digits, NULL) == d) break;
        }
    }
    snprintf(digits, sizeof(digits), "%.*e", p - 1, d);
    // digits: [-]D.DDDDe[+-]XX
    char *s = digits;
    bool neg = false;
    if (*s == '-') {
        neg = true;
        s++;
    }
    char mant[40];
    int nm = 0;
    char *e = strchr(s, 'e');
    for (char *q = s; q < e; q++)
        if (*q != '.') mant[nm++] = *q;
    while (nm > 1 && mant[nm - 1] == '0') nm--;
    mant[nm] = 0;
    int exp = atoi(e + 1);
    if (neg) buf_putc(b, '-');
    int limit = prec < 0 ? 15 : prec;
    if (exp < -4 || exp >= limit) {
        // exponent form: 1.0E+25
        buf_putc(b, mant[0]);
        buf_putc(b, '.');
        if (nm > 1) buf_put(b, mant + 1, nm - 1);
        else buf_putc(b, '0');
        buf_printf(b, "E%c%d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
    } else if (exp < 0) {
        buf_puts(b, "0.");
        for (int i = -1; i > exp; i--) buf_putc(b, '0');
        buf_put(b, mant, nm);
    } else {
        if (nm <= exp + 1) {
            buf_put(b, mant, nm);
            for (int i = nm; i <= exp; i++) buf_putc(b, '0');
        } else {
            buf_put(b, mant, exp + 1);
            buf_putc(b, '.');
            buf_put(b, mant + exp + 1, nm - exp - 1);
        }
    }
}

Str *to_str(Value v) {
    v = deref(v);
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: return str_new("", 0);
    case T_BOOL: return v.b ? str_new("1", 1) : str_new("", 0);
    case T_INT: return str_fmt("%lld", (long long)v.i);
    case T_FLOAT: {
        Buf b = {0};
        fmt_double(&b, v.d, 14);
        return buf_str(&b);
    }
    case T_STR: v.s->rc++; return v.s;
    case T_ARR: return str_c("Array");
    case T_OBJ: return str_fmt("Object(%s)", v.o->cls->name->data);
    case T_RES: return str_fmt("Resource id #%d", v.res->id);
    default: return str_c("");
    }
}

const char *type_name(Value v) {
    v = deref(v);
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: return "null";
    case T_BOOL: return "bool";
    case T_INT: return "int";
    case T_FLOAT: return "float";
    case T_STR: return "string";
    case T_ARR: return "array";
    case T_OBJ: return v.o->cls->name->data;
    case T_RES: return "resource";
    default: return "unknown";
    }
}

const char *type_name_dbg(Value v) {
    v = deref(v);
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: return "NULL";
    case T_BOOL: return "boolean";
    case T_INT: return "integer";
    case T_FLOAT: return "double";
    case T_STR: return "string";
    case T_ARR: return "array";
    case T_OBJ: return "object";
    case T_RES: return "resource";
    default: return "unknown type";
    }
}

// --- comparison ---------------------------------------------------------------------------------

static int cmp_num(double a, double b) { return a < b ? -1 : a > b ? 1 : 0; }
static int cmp_int(int64_t a, int64_t b) { return a < b ? -1 : a > b ? 1 : 0; }

static int cmp_str(Str *a, Str *b) {
    size_t n = a->len < b->len ? a->len : b->len;
    int c = memcmp(a->data, b->data, n);
    if (c) return c < 0 ? -1 : 1;
    return a->len < b->len ? -1 : a->len > b->len ? 1 : 0;
}

// Compares two strings the PHP 8 way: numerically when both are numeric.
static int cmp_smart_str(Str *a, Str *b) {
    int64_t ia, ib;
    double da, db;
    int ra = numeric_str(a->data, a->len, &ia, &da, false);
    if (ra) {
        int rb = numeric_str(b->data, b->len, &ib, &db, false);
        if (rb) {
            if (ra == 1 && rb == 1) return cmp_int(ia, ib);
            return cmp_num(ra == 1 ? (double)ia : da, rb == 1 ? (double)ib : db);
        }
    }
    return cmp_str(a, b);
}

static int cmp_arr(Arr *a, Arr *b) {
    if (a->count != b->count) return a->count < b->count ? -1 : 1;
    for (uint32_t i = 0; i < a->used; i++) {
        Bucket *bk = &a->b[i];
        if (bk->v.t == T_UNDEF) continue;
        Value *o = arr_get(b, bk->key ? v_str(bk->key) : v_int(bk->ik));
        if (!o) return 2;
        int c = compare(bk->v, *o);
        if (c) return c;
    }
    return 0;
}

// Compares a number with a string, PHP 8 style.
static int cmp_num_str(Value n, Str *s) {
    int64_t i;
    double d;
    int r = numeric_str(s->data, s->len, &i, &d, false);
    if (r) {
        if (n.t == T_INT && r == 1) return cmp_int(n.i, i);
        return cmp_num(n.t == T_INT ? (double)n.i : n.d, r == 1 ? (double)i : d);
    }
    Str *ns = to_str(n);
    int c = cmp_str(ns, s);
    decref(v_str(ns));
    return c;
}

int compare(Value a, Value b) {
    a = deref(a);
    b = deref(b);
    if (a.t == T_UNDEF) a.t = T_NULL;
    if (b.t == T_UNDEF) b.t = T_NULL;
    switch (a.t * 16 + b.t) {
    case T_INT * 16 + T_INT: return cmp_int(a.i, b.i);
    case T_INT * 16 + T_FLOAT: return cmp_num((double)a.i, b.d);
    case T_FLOAT * 16 + T_INT: return cmp_num(a.d, (double)b.i);
    case T_FLOAT * 16 + T_FLOAT: return cmp_num(a.d, b.d);
    case T_STR * 16 + T_STR: return cmp_smart_str(a.s, b.s);
    case T_NULL * 16 + T_NULL: return 0;
    case T_NULL * 16 + T_STR: return b.s->len ? -1 : 0;
    case T_STR * 16 + T_NULL: return a.s->len ? 1 : 0;
    case T_INT * 16 + T_STR:
    case T_FLOAT * 16 + T_STR: return cmp_num_str(a, b.s);
    case T_STR * 16 + T_INT:
    case T_STR * 16 + T_FLOAT: return -cmp_num_str(b, a.s);
    case T_ARR * 16 + T_ARR: return cmp_arr(a.a, b.a);
    case T_OBJ * 16 + T_OBJ: {
        if (a.o == b.o) return 0;
        if (a.o->cls != b.o->cls) return 2;
        return cmp_arr(a.o->props, b.o->props);
    }
    default: break;
    }
    if (a.t == T_BOOL || b.t == T_BOOL || a.t == T_NULL || b.t == T_NULL) {
        bool x = to_bool(a), y = to_bool(b);
        return x == y ? 0 : x ? 1 : -1;
    }
    if (a.t == T_ARR) return 1;
    if (b.t == T_ARR) return -1;
    if (a.t == T_OBJ && b.t == T_STR) {
        Str *s = NULL;
        if (a.o->cls->tostring && val_to_str_obj(g_vm, a, &s)) {
            int c = cmp_str(s, b.s);
            decref(v_str(s));
            return c;
        }
        return 1;
    }
    if (b.t == T_OBJ && a.t == T_STR) return -compare(b, a);
    if (a.t == T_OBJ) return 1;
    if (b.t == T_OBJ) return -1;
    return cmp_num(to_float(a), to_float(b));
}

bool loose_eq(Value a, Value b) {
    a = deref(a);
    b = deref(b);
    if (a.t == T_STR && b.t == T_STR) {
        if (str_eq(a.s, b.s)) return true;
        return cmp_smart_str(a.s, b.s) == 0 && numeric_str(a.s->data, a.s->len, &(int64_t){0}, &(double){0}, false);
    }
    if (a.t == T_OBJ && b.t == T_OBJ && a.o->cls != b.o->cls) return false;
    if (a.t == T_ARR && b.t == T_ARR) {
        if (a.a->count != b.a->count) return false;
        for (uint32_t i = 0; i < a.a->used; i++) {
            Bucket *bk = &a.a->b[i];
            if (bk->v.t == T_UNDEF) continue;
            Value *o = arr_get(b.a, bk->key ? v_str(bk->key) : v_int(bk->ik));
            if (!o || !loose_eq(bk->v, *o)) return false;
        }
        return true;
    }
    return compare(a, b) == 0;
}

bool strict_eq(Value a, Value b) {
    a = deref(a);
    b = deref(b);
    if (a.t == T_UNDEF) a.t = T_NULL;
    if (b.t == T_UNDEF) b.t = T_NULL;
    if (a.t != b.t) return false;
    switch (a.t) {
    case T_NULL: return true;
    case T_BOOL: return a.b == b.b;
    case T_INT: return a.i == b.i;
    case T_FLOAT: return a.d == b.d;
    case T_STR: return str_eq(a.s, b.s);
    case T_ARR: {
        if (a.a == b.a) return true;
        if (a.a->count != b.a->count) return false;
        uint32_t i = arr_next_live(a.a, 0), j = arr_next_live(b.a, 0);
        while (i < a.a->used && j < b.a->used) {
            Bucket *x = &a.a->b[i], *y = &b.a->b[j];
            if ((x->key == NULL) != (y->key == NULL)) return false;
            if (x->key ? !str_eq(x->key, y->key) : x->ik != y->ik) return false;
            if (!strict_eq(x->v, y->v)) return false;
            i = arr_next_live(a.a, i + 1);
            j = arr_next_live(b.a, j + 1);
        }
        return true;
    }
    case T_OBJ: return a.o == b.o;
    case T_RES: return a.res == b.res;
    default: return false;
    }
}
