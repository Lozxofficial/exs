// lisp_lib.h: equality, hash tables, sequences and the C builtins.

// ---------- equality ----------
static bool eql(V a, V b) {
    if (a == b) return true;
    if (!IS_PTR(a) || !IS_PTR(b) || a->type != b->type) return false;
    switch (a->type) {
    case T_FLOAT: return a->u.num == b->u.num && signbit(a->u.num) == signbit(b->u.num);
    case T_BIGNUM: return int_cmp(a, b) == 0;
    case T_RATIO: return eql(a->u.rat.num, b->u.rat.num) && eql(a->u.rat.den, b->u.rat.den);
    }
    return false;
}

static bool equal(V a, V b) {
    for (;;) {
        if (eql(a, b)) return true;
        if (!IS_PTR(a) || !IS_PTR(b) || a->type != b->type) return false;
        if (a->type == T_STRING)
            return a->u.str.len == b->u.str.len && !memcmp(a->u.str.s, b->u.str.s, a->u.str.len);
        if (a->type != T_CONS) return false;
        if (!equal(CAR(a), CAR(b))) return false;
        a = CDR(a);
        b = CDR(b);
    }
}

static bool equalp(V a, V b) {
    if (eql(a, b)) return true;
    if (numberp(a) && numberp(b)) return num_cmp(a, b) == 0;
    if (IS_CHR(a) && IS_CHR(b)) return tolower(CHR(a)) == tolower(CHR(b));
    if (!IS_PTR(a) || !IS_PTR(b)) return false;
    if (a->type == T_STRING && b->type == T_STRING)
        return a->u.str.len == b->u.str.len && !strncasecmp(a->u.str.s, b->u.str.s, a->u.str.len);
    if ((a->type == T_STRING || a->type == T_VECTOR) && (b->type == T_STRING || b->type == T_VECTOR)) {
        int64_t n = length(a);
        if (n != length(b)) return false;
        for (int64_t i = 0; i < n; i++) {
            V x = a->type == T_STRING ? MKCHR((unsigned char)a->u.str.s[i]) : a->u.vec.items[i];
            V y = b->type == T_STRING ? MKCHR((unsigned char)b->u.str.s[i]) : b->u.vec.items[i];
            if (!equalp(x, y)) return false;
        }
        return true;
    }
    if (a->type != b->type) return false;
    if (a->type == T_CONS) return equalp(CAR(a), CAR(b)) && equalp(CDR(a), CDR(b));
    if (a->type == T_ARRAY) return equal(a->u.arr.dims, b->u.arr.dims) && equalp(a->u.arr.data, b->u.arr.data);
    if (a->type == T_INSTANCE && a->u.inst.cls == b->u.inst.cls && a->u.inst.cls->u.cls->kind == CK_STRUCT)
        return equalp(a->u.inst.slots, b->u.inst.slots);
    if (a->type == T_HASH) {
        Hash *x = a->u.hash, *y = b->u.hash;
        return x->count == y->count && x->kind == y->kind && x->count == 0;
    }
    return false;
}

// ---------- hash tables ----------
static uint64_t mix(uint64_t h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return h;
}

static uint64_t sxhash(V x, int kind, int depth) {
    if (IS_FIX(x)) return kind == 3 ? mix((uint64_t)(double)FIX(x) ^ 7) : mix((uint64_t)x);
    if (IS_CHR(x)) return mix(kind == 3 ? (uint64_t)tolower(CHR(x)) : (uint64_t)CHR(x));
    if (kind == 0) return mix((uint64_t)(uintptr_t)x);
    switch (x->type) {
    case T_FLOAT: {
        if (kind == 3 && x->u.num == trunc(x->u.num) && fabs(x->u.num) < 1e18) return mix((uint64_t)(double)(int64_t)x->u.num ^ 7);
        uint64_t b;
        memcpy(&b, &x->u.num, 8);
        return mix(b);
    }
    case T_BIGNUM: return mix(hash_bytes((const char *)x->u.big.d, x->u.big.n * 4));
    case T_RATIO: return mix(sxhash(x->u.rat.num, kind, depth) * 31 + sxhash(x->u.rat.den, kind, depth));
    }
    if (kind == 1) return mix((uint64_t)(uintptr_t)x);
    switch (x->type) {
    case T_STRING:
        if (kind == 3) {
            uint64_t h = 1469598103934665603ull;
            for (size_t i = 0; i < x->u.str.len; i++) h = (h ^ (unsigned)tolower((unsigned char)x->u.str.s[i])) * 1099511628211ull;
            return h;
        }
        return hash_bytes(x->u.str.s, x->u.str.len);
    case T_CONS: {
        if (depth > 4) return 17;
        uint64_t h = 31;
        int k = 0;
        for (; CONSP(x) && k < 8; x = CDR(x), k++) h = h * 31 + sxhash(CAR(x), kind, depth + 1);
        return mix(h);
    }
    case T_VECTOR:
        if (kind == 3) {
            uint64_t h = 37 + x->u.vec.len;
            for (size_t i = 0; i < x->u.vec.len && i < 8; i++) h = h * 31 + sxhash(x->u.vec.items[i], kind, depth + 1);
            return mix(h);
        }
        break;
    }
    if (kind == 3 && x->type == T_INSTANCE) return 41;
    return mix((uint64_t)(uintptr_t)x);
}

static bool hash_eq(Hash *h, V a, V b) {
    switch (h->kind) {
    case 0: return a == b;
    case 1: return eql(a, b);
    case 2: return equal(a, b);
    default: return equalp(a, b);
    }
}

static V make_hash(V test, size_t size) {
    V v = alloc(T_HASH);
    Hash *h = xmalloc(sizeof *h);
    memset(h, 0, sizeof *h);
    const char *n = sym_name(test);
    h->kind = !strcmp(n, "EQ") ? 0 : !strcmp(n, "EQL") ? 1 : !strcmp(n, "EQUAL") ? 2 : !strcmp(n, "EQUALP") ? 3 : -1;
    if (h->kind < 0) lerror("unsupported hash table test ~S", test);
    h->test = test;
    size_t cap = 16;
    while (cap < size * 2) cap *= 2;
    h->cap = cap;
    h->keys = calloc(cap, sizeof(V));
    h->vals = calloc(cap, sizeof(V));
    v->u.hash = h;
    return v;
}

static long hash_find(Hash *h, V key) {
    size_t i = sxhash(key, h->kind, 0) & (h->cap - 1);
    for (;;) {
        V k = h->keys[i];
        if (!k) return -1;
        if (k != UNBOUND && hash_eq(h, k, key)) return (long)i;
        i = (i + 1) & (h->cap - 1);
    }
}

static V hash_get(V table, V key, bool *found) {
    Hash *h = table->u.hash;
    long i = hash_find(h, key);
    *found = i >= 0;
    return i >= 0 ? h->vals[i] : NIL;
}

static void hash_put(V table, V key, V val);

static void hash_grow(Hash *h) {
    size_t oc = h->cap;
    V *ok = h->keys, *ov = h->vals;
    size_t nc = h->count * 4 > oc ? oc * 2 : oc;
    h->cap = nc;
    h->keys = calloc(nc, sizeof(V));
    h->vals = calloc(nc, sizeof(V));
    h->count = h->used = 0;
    for (size_t i = 0; i < oc; i++)
        if (ok[i] && ok[i] != UNBOUND) {
            size_t j = sxhash(ok[i], h->kind, 0) & (nc - 1);
            while (h->keys[j]) j = (j + 1) & (nc - 1);
            h->keys[j] = ok[i];
            h->vals[j] = ov[i];
            h->count++;
            h->used++;
        }
    free(ok);
    free(ov);
}

static void hash_put(V table, V key, V val) {
    Hash *h = table->u.hash;
    long i = hash_find(h, key);
    if (i >= 0) { h->vals[i] = val; return; }
    if ((h->used + 1) * 4 > h->cap * 3) hash_grow(h);
    size_t j = sxhash(key, h->kind, 0) & (h->cap - 1);
    while (h->keys[j] && h->keys[j] != UNBOUND) j = (j + 1) & (h->cap - 1);
    if (!h->keys[j]) h->used++;
    h->keys[j] = key;
    h->vals[j] = val;
    h->count++;
}

static bool hash_rem(V table, V key) {
    Hash *h = table->u.hash;
    long i = hash_find(h, key);
    if (i < 0) return false;
    h->keys[i] = UNBOUND;
    h->vals[i] = NIL;
    h->count--;
    return true;
}

// ---------- sequences ----------
static int64_t length(V seq) {
    if (seq == NIL) return 0;
    if (!IS_PTR(seq)) type_error(seq, "SEQUENCE");
    switch (seq->type) {
    case T_CONS: {
        int64_t n = 0;
        for (; CONSP(seq); seq = CDR(seq)) n++;
        if (seq != NIL) type_error(seq, "LIST");
        return n;
    }
    case T_STRING: return (int64_t)seq->u.str.len;
    case T_VECTOR: return (int64_t)seq->u.vec.len;
    }
    type_error(seq, "SEQUENCE");
}

static bool seqp(V x) { return LISTP(x) || STRINGP(x) || VECTORP(x); }

// A sequence's elements as an array (a malloc'd copy for lists and strings).
typedef struct { V *items; int64_t n; bool owned; } SeqView;

static void seq_view(V seq, SeqView *sv) {
    if (VECTORP(seq)) { sv->items = seq->u.vec.items; sv->n = seq->u.vec.len; sv->owned = false; return; }
    int64_t n = length(seq);
    sv->items = xmalloc((n ? n : 1) * sizeof(V));
    sv->n = n;
    sv->owned = true;
    if (STRINGP(seq)) for (int64_t i = 0; i < n; i++) sv->items[i] = MKCHR((unsigned char)seq->u.str.s[i]);
    else { int64_t i = 0; for (V l = seq; l != NIL; l = CDR(l)) sv->items[i++] = CAR(l); }
}
static void seq_done(SeqView *sv) { if (sv->owned) free(sv->items); }

// A new sequence of the same kind as proto (list, string or vector).
static V seq_like(V proto, V *items, int64_t n) {
    if (STRINGP(proto)) {
        V s = make_string(NULL, n);
        for (int64_t i = 0; i < n; i++) {
            if (!IS_CHR(items[i])) type_error(items[i], "CHARACTER");
            s->u.str.s[i] = (char)CHR(items[i]);
        }
        return s;
    }
    if (VECTORP(proto)) {
        V v = make_vector(n, NIL);
        memcpy(v->u.vec.items, items, n * sizeof(V));
        return v;
    }
    return list_from((int)n, items, NIL);
}
static V list_from64(int64_t n, V *items) {
    V l = NIL;
    for (int64_t i = n - 1; i >= 0; i--) l = cons(items[i], l);
    return l;
}

static V elt(V seq, int64_t i) {
    if (i < 0) type_error(MKFIX(i), "(INTEGER 0)");
    if (LISTP(seq)) {
        V l = seq;
        for (int64_t k = 0; k < i && CONSP(l); k++) l = CDR(l);
        if (!CONSP(l)) lerror("index ~S is too large for ~S", MKFIX(i), seq);
        return CAR(l);
    }
    if (STRINGP(seq)) {
        if ((size_t)i >= seq->u.str.len) lerror("index ~S is too large for ~S", MKFIX(i), seq);
        return MKCHR((unsigned char)seq->u.str.s[i]);
    }
    if (VECTORP(seq)) {
        if ((size_t)i >= seq->u.vec.len) lerror("index ~S is too large for ~S", MKFIX(i), seq);
        return seq->u.vec.items[i];
    }
    type_error(seq, "SEQUENCE");
}

static void set_elt(V seq, int64_t i, V val) {
    if (LISTP(seq)) {
        V l = seq;
        for (int64_t k = 0; k < i && CONSP(l); k++) l = CDR(l);
        if (!CONSP(l)) lerror("index ~S is too large for ~S", MKFIX(i), seq);
        CAR(l) = val;
        return;
    }
    if (STRINGP(seq)) {
        if (i < 0 || (size_t)i >= seq->u.str.len) lerror("index ~S is too large for ~S", MKFIX(i), seq);
        if (!IS_CHR(val)) type_error(val, "CHARACTER");
        seq->u.str.s[i] = (char)CHR(val);
        return;
    }
    if (VECTORP(seq)) {
        if (i < 0 || (size_t)i >= seq->u.vec.len) lerror("index ~S is too large for ~S", MKFIX(i), seq);
        seq->u.vec.items[i] = val;
        return;
    }
    type_error(seq, "SEQUENCE");
}

// keyword arguments of the sequence functions
typedef struct {
    V test, test_not, key, from_end, count, initial_value;
    int64_t start, end;
    bool has_end, has_init;
} KArgs;

static V KW_TEST, KW_TEST_NOT, KW_KEY, KW_FROM_END, KW_START, KW_END, KW_COUNT, KW_INITIAL_VALUE,
    KW_START1, KW_END1, KW_START2, KW_END2;

static void kargs(int n, V *a, int from, KArgs *k) {
    memset(k, 0, sizeof *k);
    k->test = k->test_not = k->key = k->from_end = k->count = NIL;
    k->initial_value = NIL;
    if ((n - from) & 1) program_error("odd number of keyword arguments: ~S", list_from(n - from, a + from, NIL));
    for (int i = from; i + 1 < n; i += 2) {
        V kw = a[i], v = a[i + 1];
        if (kw == KW_TEST) k->test = v;
        else if (kw == KW_TEST_NOT) k->test_not = v;
        else if (kw == KW_KEY) k->key = v;
        else if (kw == KW_FROM_END) k->from_end = v;
        else if (kw == KW_START) k->start = fixval(v);
        else if (kw == KW_END) { if (v != NIL) { k->end = fixval(v); k->has_end = true; } }
        else if (kw == KW_COUNT) k->count = v;
        else if (kw == KW_INITIAL_VALUE) { k->initial_value = v; k->has_init = true; }
        else if (kw == KW_ALLOW) continue;
    }
}
static inline V kkey(KArgs *k, V x) { return k->key == NIL ? x : funcall1(k->key, x); }
static inline bool ktest(KArgs *k, V item, V x) {
    x = kkey(k, x);
    if (k->test_not != NIL) return funcall2(k->test_not, item, x) == NIL;
    if (k->test == NIL) return eql(item, x);
    return funcall2(k->test, item, x) != NIL;
}
static void krange(KArgs *k, int64_t n) {
    if (!k->has_end) k->end = n;
    if (k->start < 0 || k->end > n || k->start > k->end)
        lerror("bad bounding indices ~S ~S for a sequence of length ~S", MKFIX(k->start), MKFIX(k->end), MKFIX(n));
}

// Builtins take (n, args). Helpers for argument checking:
#define ARG_STRING(x) (STRINGP(x) ? (x) : (type_error(x, "STRING"), NIL))
static V check_list(V x) { if (!LISTP(x)) type_error(x, "LIST"); return x; }
static V check_symbol(V x) { if (!SYMBOLP(x)) type_error(x, "SYMBOL"); return x; }
static int check_char(V x) { if (!IS_CHR(x)) type_error(x, "CHARACTER"); return CHR(x); }

static V values_n(int n, V *vals) {
    if (n > MV_MAX) n = MV_MAX;
    for (int i = 0; i < n; i++) mv[i] = vals[i];
    mv_n = n;
    return n ? vals[0] : NIL;
}
static V values2(V a, V b) {
    mv[0] = a;
    mv[1] = b;
    mv_n = 2;
    return a;
}

// string designator: string, symbol or character
static V string_des(V x) {
    if (STRINGP(x)) return x;
    if (SYMBOLP(x)) return SYM(x)->name;
    if (IS_CHR(x)) { char c = (char)CHR(x); return make_string(&c, 1); }
    type_error(x, "(OR STRING SYMBOL CHARACTER)");
}

// ---------- builtins: numbers ----------
#define B(name) static V name(int n, V *a)

B(f_add) { V r = MKFIX(0); for (int i = 0; i < n; i++) r = arith(OP_ADD, r, a[i]); if (n == 1) check_num(a[0]); return r; }
B(f_mul) { V r = MKFIX(1); for (int i = 0; i < n; i++) r = arith(OP_MUL, r, a[i]); if (n == 1) check_num(a[0]); return r; }
B(f_sub) {
    if (n == 1) return num_neg(a[0]);
    V r = a[0];
    for (int i = 1; i < n; i++) r = arith(OP_SUB, r, a[i]);
    return r;
}
B(f_div) {
    if (n == 1) return arith(OP_DIV, MKFIX(1), a[0]);
    V r = a[0];
    for (int i = 1; i < n; i++) r = arith(OP_DIV, r, a[i]);
    return r;
}
static V compare_chain(int n, V *a, int op) {
    for (int i = 0; i < n; i++) check_num(a[i]);
    for (int i = 0; i + 1 < n; i++) {
        int c = num_cmp(a[i], a[i + 1]);
        bool ok = op == 0 ? c == 0 : op == 1 ? c < 0 : op == 2 ? c > 0 : op == 3 ? c <= 0 : c >= 0;
        if (!ok) return NIL;
    }
    return T;
}
B(f_numeq) { return compare_chain(n, a, 0); }
B(f_lt) { return compare_chain(n, a, 1); }
B(f_gt) { return compare_chain(n, a, 2); }
B(f_le) { return compare_chain(n, a, 3); }
B(f_ge) { return compare_chain(n, a, 4); }
B(f_numne) {
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (num_cmp(a[i], a[j]) == 0) return NIL;
    return T;
}
B(f_max) {
    V r = check_num(a[0]);
    for (int i = 1; i < n; i++) if (num_cmp(a[i], r) > 0) r = a[i];
    return r;
}
B(f_min) {
    V r = check_num(a[0]);
    for (int i = 1; i < n; i++) if (num_cmp(a[i], r) < 0) r = a[i];
    return r;
}
B(f_1plus) { return arith(OP_ADD, a[0], MKFIX(1)); }
B(f_1minus) { return arith(OP_SUB, a[0], MKFIX(1)); }
B(f_abs) { return num_sign(a[0]) < 0 ? num_neg(a[0]) : a[0]; }
B(f_zerop) { return BOOL(num_zerop(a[0])); }
B(f_plusp) { return BOOL(num_sign(a[0]) > 0); }
B(f_minusp) { return BOOL(num_sign(a[0]) < 0); }
B(f_evenp) {
    check_int(a[0]);
    return BOOL(IS_FIX(a[0]) ? !(FIX(a[0]) & 1) : !(a[0]->u.big.d[0] & 1));
}
B(f_oddp) { return f_evenp(n, a) == NIL ? T : NIL; }
B(f_numberp) { return BOOL(numberp(a[0])); }
B(f_integerp) { return BOOL(integerp(a[0])); }
B(f_rationalp) { return BOOL(rationalp(a[0])); }
B(f_floatp) { return BOOL(floatp(a[0])); }
B(f_realp) { return BOOL(numberp(a[0])); }
B(f_complexp) { (void)a; return NIL; }

static V rounding(int mode, int n, V *a) {
    V q, r;
    num_round(mode, a[0], n > 1 ? a[1] : MKFIX(1), &q, &r);
    return values2(q, r);
}
B(f_floor) { return rounding(R_FLOOR, n, a); }
B(f_ceiling) { return rounding(R_CEILING, n, a); }
B(f_truncate) { return rounding(R_TRUNCATE, n, a); }
B(f_round) { return rounding(R_ROUND, n, a); }
static V frounding(int mode, int n, V *a) {
    V q, r;
    num_round(mode, a[0], n > 1 ? a[1] : MKFIX(1), &q, &r);
    return values2(make_float(to_double(q)), r);
}
B(f_ffloor) { return frounding(R_FLOOR, n, a); }
B(f_fceiling) { return frounding(R_CEILING, n, a); }
B(f_ftruncate) { return frounding(R_TRUNCATE, n, a); }
B(f_fround) { return frounding(R_ROUND, n, a); }
B(f_mod) { V q, r; num_round(R_FLOOR, a[0], a[1], &q, &r); return r; }
B(f_rem) { V q, r; num_round(R_TRUNCATE, a[0], a[1], &q, &r); return r; }
B(f_gcd) { V r = MKFIX(0); for (int i = 0; i < n; i++) r = int_gcd(r, check_int(a[i])); return r; }
B(f_lcm) {
    V r = MKFIX(1);
    for (int i = 0; i < n; i++) {
        V x = check_int(a[i]);
        if (int_zerop(x)) return MKFIX(0);
        V g = int_gcd(r, x), q, rem;
        int_truncate(int_mul(r, x), g, &q, &rem);
        r = int_sign(q) < 0 ? int_neg(q) : q;
    }
    return r;
}
B(f_expt) { return num_expt(check_num(a[0]), check_num(a[1])); }
B(f_sqrt) {
    check_num(a[0]);
    if (integerp(a[0]) && int_sign(a[0]) >= 0) {
        V r = isqrt_int(a[0]);
        if (int_cmp(int_mul(r, r), a[0]) == 0 && false) return r;
    }
    double d = to_double(a[0]);
    if (d < 0) lerror("SQRT of a negative number ~S: complex numbers are not supported", a[0]);
    return make_float(sqrt(d));
}
B(f_isqrt) { return isqrt_int(check_int(a[0])); }
B(f_exp) { return make_float(exp(to_double(a[0]))); }
B(f_log) {
    double x = to_double(a[0]);
    if (x <= 0 && n == 1) lerror("LOG of ~S: complex numbers are not supported", a[0]);
    if (n > 1) return make_float(log(x) / log(to_double(a[1])));
    return make_float(log(x));
}
#define MATH1(name, fn) B(name) { return make_float(fn(to_double(a[0]))); }
MATH1(f_sin, sin) MATH1(f_cos, cos) MATH1(f_tan, tan) MATH1(f_asin, asin) MATH1(f_acos, acos)
MATH1(f_sinh, sinh) MATH1(f_cosh, cosh) MATH1(f_tanh, tanh) MATH1(f_asinh, asinh) MATH1(f_acosh, acosh) MATH1(f_atanh, atanh)
B(f_atan) { return make_float(n > 1 ? atan2(to_double(a[0]), to_double(a[1])) : atan(to_double(a[0]))); }
B(f_float) { return floatp(a[0]) ? a[0] : make_float(to_double(check_num(a[0]))); }
B(f_rational) {
    if (rationalp(a[0])) return a[0];
    double d = to_double(a[0]);
    int e;
    double m = frexp(d, &e);
    V num = double_to_int(ldexp(m, 53));
    e -= 53;
    if (e >= 0) return int_ash(num, e);
    return make_ratio(num, int_ash(MKFIX(1), -e));
}
B(f_numerator) { if (!rationalp(a[0])) type_error(a[0], "RATIONAL"); return numer(a[0]); }
B(f_denominator) { if (!rationalp(a[0])) type_error(a[0], "RATIONAL"); return denom(a[0]); }
B(f_signum) {
    int s = num_sign(a[0]);
    if (floatp(a[0])) return make_float(s);
    return MKFIX(s);
}
B(f_logand) { V r = MKFIX(-1); for (int i = 0; i < n; i++) r = int_logop(0, r, check_int(a[i])); return r; }
B(f_logior) { V r = MKFIX(0); for (int i = 0; i < n; i++) r = int_logop(1, r, check_int(a[i])); return r; }
B(f_logxor) { V r = MKFIX(0); for (int i = 0; i < n; i++) r = int_logop(2, r, check_int(a[i])); return r; }
B(f_lognot) { return int_sub(MKFIX(-1), check_int(a[0])); }
B(f_ash) { return int_ash(check_int(a[0]), fixval(a[1])); }
B(f_logbitp) { return BOOL(int_logop(0, int_ash(check_int(a[1]), -fixval(a[0])), MKFIX(1)) == MKFIX(1)); }
B(f_logtest) { return BOOL(!int_zerop(int_logop(0, check_int(a[0]), check_int(a[1])))); }
B(f_integer_length) {
    V x = check_int(a[0]);
    if (int_sign(x) < 0) x = int_sub(MKFIX(-1), x);
    int64_t len = 0;
    while (!int_zerop(x)) { x = int_ash(x, -1); len++; }
    return MKFIX(len);
}
B(f_logcount) {
    V x = check_int(a[0]);
    if (int_sign(x) < 0) x = int_sub(MKFIX(-1), x);
    int64_t c = 0;
    while (!int_zerop(x)) {
        if (int_logop(0, x, MKFIX(1)) == MKFIX(1)) c++;
        x = int_ash(x, -1);
    }
    return MKFIX(c);
}

static uint64_t rng_state = 0x853c49e6748fea9bull;
static uint64_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}
B(f_random) {
    V lim = a[0];
    if (floatp(lim)) return make_float((rng_next() >> 11) * (1.0 / 9007199254740992.0) * lim->u.num);
    check_int(lim);
    if (int_sign(lim) <= 0) type_error(lim, "(OR (INTEGER 1) (FLOAT (0.0)))");
    if (IS_FIX(lim)) return MKFIX((int64_t)(rng_next() % (uint64_t)FIX(lim)));
    // bignum: random digits then mod
    V r = MKFIX(0);
    for (size_t i = 0; i <= lim->u.big.n; i++) r = int_add(int_ash(r, 32), MKFIX(rng_next() & 0xFFFFFFFF));
    V q, m;
    int_floor(r, lim, &q, &m);
    return m;
}
B(f_make_random_state) { (void)a; return T; }

B(f_parse_integer) {
    V s = ARG_STRING(a[0]);
    KArgs k;
    int64_t start = 0, end = s->u.str.len;
    int base = 10;
    bool junk = false;
    for (int i = 1; i + 1 < n; i += 2) {
        if (a[i] == KW_START) start = fixval(a[i + 1]);
        else if (a[i] == KW_END && a[i + 1] != NIL) end = fixval(a[i + 1]);
        else if (a[i] == intern_kw("RADIX")) base = (int)fixval(a[i + 1]);
        else if (a[i] == intern_kw("JUNK-ALLOWED")) junk = a[i + 1] != NIL;
    }
    (void)k;
    const char *t = s->u.str.s;
    int64_t i = start;
    while (i < end && isspace((unsigned char)t[i])) i++;
    int64_t j = i;
    if (j < end && (t[j] == '+' || t[j] == '-')) j++;
    int64_t digits_start = j;
    while (j < end) {
        int c = toupper((unsigned char)t[j]), dv = isdigit(c) ? c - '0' : isalpha(c) ? c - 'A' + 10 : 99;
        if (dv >= base) break;
        j++;
    }
    int64_t stop = j;
    while (j < end && isspace((unsigned char)t[j])) j++;
    if (stop == digits_start || (j < end && !junk)) {
        if (junk) return values2(NIL, MKFIX(stop == digits_start ? i : stop));
        signal_error(make_condition("PARSE-ERROR", list(4, intern_kw("FORMAT-CONTROL"), mkstr("junk in string ~S"), intern_kw("FORMAT-ARGUMENTS"), list(1, s))));
    }
    V r = parse_int(t + i, stop - i, base);
    return values2(r, MKFIX(junk ? stop : j));
}

// ---------- builtins: conses and lists ----------
B(f_cons) { return cons(a[0], a[1]); }
B(f_car) { return car(a[0]); }
B(f_cdr) { return cdr(a[0]); }
B(f_list) { return list_from(n, a, NIL); }
B(f_list_star) { return list_from(n - 1, a, a[n - 1]); }
B(f_consp) { return BOOL(CONSP(a[0])); }
B(f_listp) { return BOOL(LISTP(a[0])); }
B(f_atom) { return BOOL(!CONSP(a[0])); }
B(f_null) { return BOOL(a[0] == NIL); }
B(f_endp) { check_list(a[0]); return BOOL(a[0] == NIL); }
B(f_rplaca) { if (!CONSP(a[0])) type_error(a[0], "CONS"); CAR(a[0]) = a[1]; return a[0]; }
B(f_rplacd) { if (!CONSP(a[0])) type_error(a[0], "CONS"); CDR(a[0]) = a[1]; return a[0]; }
B(f_set_car) { if (!CONSP(a[1])) type_error(a[1], "CONS"); CAR(a[1]) = a[0]; return a[0]; }
B(f_set_cdr) { if (!CONSP(a[1])) type_error(a[1], "CONS"); CDR(a[1]) = a[0]; return a[0]; }
B(f_nth) { V l = a[1]; for (int64_t i = fixval(a[0]); i > 0 && l != NIL; i--) l = cdr(l); return car(l); }
B(f_nthcdr) { V l = a[1]; for (int64_t i = fixval(a[0]); i > 0 && l != NIL; i--) l = cdr(l); return l; }
B(f_set_nth) {
    V l = a[2];
    for (int64_t i = fixval(a[1]); i > 0; i--) l = cdr(l);
    if (!CONSP(l)) lerror("(SETF NTH): index ~S is too large", a[1]);
    CAR(l) = a[0];
    return a[0];
}
B(f_append) {
    if (n == 0) return NIL;
    V result = a[n - 1];
    for (int i = n - 2; i >= 0; i--) {
        check_list(a[i]);
        V head = NIL, tail = NIL;
        for (V l = a[i]; CONSP(l); l = CDR(l)) {
            V c = cons(CAR(l), NIL);
            if (head == NIL) head = c; else CDR(tail) = c;
            tail = c;
        }
        if (head != NIL) { CDR(tail) = result; result = head; }
    }
    return result;
}
B(f_nconc) {
    V result = NIL, last = NIL;
    for (int i = 0; i < n; i++) {
        V l = a[i];
        if (l == NIL) continue;
        if (result == NIL) result = l;
        else CDR(last) = l;
        if (!CONSP(l)) break;
        while (CONSP(CDR(l))) l = CDR(l);
        last = l;
    }
    return result;
}
B(f_revappend) { V r = a[1]; for (V l = a[0]; CONSP(l); l = CDR(l)) r = cons(CAR(l), r); return r; }
B(f_nreconc) { V r = a[1], l = a[0]; while (CONSP(l)) { V nx = CDR(l); CDR(l) = r; r = l; l = nx; } return r; }
B(f_last) {
    int64_t k = n > 1 ? fixval(a[1]) : 1;
    V l = check_list(a[0]);
    int64_t len = 0;
    for (V p = l; CONSP(p); p = CDR(p)) len++;
    for (int64_t i = 0; i < len - k; i++) l = CDR(l);
    return l;
}
B(f_butlast) {
    int64_t k = n > 1 ? fixval(a[1]) : 1;
    int64_t len = length(a[0]);
    V head = NIL, tail = NIL, l = a[0];
    for (int64_t i = 0; i < len - k; i++, l = CDR(l)) {
        V c = cons(CAR(l), NIL);
        if (head == NIL) head = c; else CDR(tail) = c;
        tail = c;
    }
    return head;
}
B(f_nbutlast) {
    int64_t k = n > 1 ? fixval(a[1]) : 1;
    int64_t len = length(a[0]);
    if (len <= k) return NIL;
    V l = a[0];
    for (int64_t i = 0; i < len - k - 1; i++) l = CDR(l);
    CDR(l) = NIL;
    return a[0];
}
B(f_copy_list) {
    V head = NIL, tail = NIL, l = a[0];
    for (; CONSP(l); l = CDR(l)) {
        V c = cons(CAR(l), NIL);
        if (head == NIL) head = c; else CDR(tail) = c;
        tail = c;
    }
    if (tail != NIL) CDR(tail) = l;
    else return l;
    return head;
}
static V copy_tree(V x) { return CONSP(x) ? cons(copy_tree(CAR(x)), copy_tree(CDR(x))) : x; }
B(f_copy_tree) { return copy_tree(a[0]); }
B(f_make_list) {
    V init = NIL;
    for (int i = 1; i + 1 < n; i += 2) if (a[i] == intern_kw("INITIAL-ELEMENT")) init = a[i + 1];
    V l = NIL;
    for (int64_t i = fixval(a[0]); i > 0; i--) l = cons(init, l);
    return l;
}
B(f_list_length) {
    int64_t k = 0;
    V slow = a[0], fast = a[0];
    for (;;) {
        if (fast == NIL) return MKFIX(k);
        if (!CONSP(fast)) type_error(fast, "LIST");
        fast = CDR(fast); k++;
        if (fast == NIL) return MKFIX(k);
        fast = CDR(fast); k++;
        slow = CDR(slow);
        if (fast == slow) return NIL;
    }
}
B(f_member) {
    KArgs k;
    kargs(n, a, 2, &k);
    for (V l = check_list(a[1]); CONSP(l); l = CDR(l))
        if (ktest(&k, a[0], CAR(l))) return l;
    return NIL;
}
static V member_if(int n, V *a, bool want) {
    KArgs k;
    kargs(n, a, 2, &k);
    for (V l = check_list(a[1]); CONSP(l); l = CDR(l))
        if ((funcall1(a[0], kkey(&k, CAR(l))) != NIL) == want) return l;
    return NIL;
}
B(f_member_if) { return member_if(n, a, true); }
B(f_member_if_not) { return member_if(n, a, false); }
B(f_assoc) {
    KArgs k;
    kargs(n, a, 2, &k);
    for (V l = check_list(a[1]); CONSP(l); l = CDR(l))
        if (CONSP(CAR(l)) && ktest(&k, a[0], CAR(CAR(l)))) return CAR(l);
    return NIL;
}
static V assoc_if(int n, V *a, bool want, bool r) {
    KArgs k;
    kargs(n, a, 2, &k);
    for (V l = check_list(a[1]); CONSP(l); l = CDR(l))
        if (CONSP(CAR(l)) && (funcall1(a[0], kkey(&k, r ? CDR(CAR(l)) : CAR(CAR(l)))) != NIL) == want) return CAR(l);
    return NIL;
}
B(f_assoc_if) { return assoc_if(n, a, true, false); }
B(f_assoc_if_not) { return assoc_if(n, a, false, false); }
B(f_rassoc) {
    KArgs k;
    kargs(n, a, 2, &k);
    for (V l = check_list(a[1]); CONSP(l); l = CDR(l))
        if (CONSP(CAR(l)) && ktest(&k, a[0], CDR(CAR(l)))) return CAR(l);
    return NIL;
}
B(f_rassoc_if) { return assoc_if(n, a, true, true); }
B(f_acons) { return cons(cons(a[0], a[1]), a[2]); }
B(f_pairlis) {
    V r = n > 2 ? a[2] : NIL;
    for (V k = a[0], v = a[1]; CONSP(k) && CONSP(v); k = CDR(k), v = CDR(v)) r = cons(cons(CAR(k), CAR(v)), r);
    return r;
}
B(f_getf) {
    for (V l = a[0]; CONSP(l) && CONSP(CDR(l)); l = CDDR(l))
        if (CAR(l) == a[1]) return CADR(l);
    return n > 2 ? a[2] : NIL;
}
// (%putf plist indicator value) -> new plist
B(f_putf) {
    for (V l = a[0]; CONSP(l) && CONSP(CDR(l)); l = CDDR(l))
        if (CAR(l) == a[1]) { CAR(CDR(l)) = a[2]; return a[0]; }
    return cons(a[1], cons(a[2], a[0]));
}
// (%remf plist indicator) -> (values new-plist removed-p)
B(f_remf) {
    V prev = NIL;
    for (V l = a[0]; CONSP(l) && CONSP(CDR(l)); prev = CDR(l), l = CDDR(l))
        if (CAR(l) == a[1]) {
            if (prev == NIL) return values2(CDDR(l), T);
            CDR(prev) = CDDR(l);
            return values2(a[0], T);
        }
    return values2(a[0], NIL);
}
B(f_get_properties) {
    for (V l = a[0]; CONSP(l) && CONSP(CDR(l)); l = CDDR(l))
        if (memq(CAR(l), a[1])) { mv[0] = CAR(l); mv[1] = CADR(l); mv[2] = l; mv_n = 3; return CAR(l); }
    mv[0] = mv[1] = mv[2] = NIL;
    mv_n = 3;
    return NIL;
}
B(f_get) {
    check_symbol(a[0]);
    for (V l = SYM(a[0])->plist; CONSP(l) && CONSP(CDR(l)); l = CDDR(l))
        if (CAR(l) == a[1]) return CADR(l);
    return n > 2 ? a[2] : NIL;
}
B(f_set_get) {
    // ((setf get) value symbol indicator)
    V sym = check_symbol(a[1]);
    for (V l = SYM(sym)->plist; CONSP(l) && CONSP(CDR(l)); l = CDDR(l))
        if (CAR(l) == a[2]) { CAR(CDR(l)) = a[0]; return a[0]; }
    SYM(sym)->plist = cons(a[2], cons(a[0], SYM(sym)->plist));
    return a[0];
}
B(f_remprop) {
    V sym = check_symbol(a[0]);
    V prev = NIL;
    for (V l = SYM(sym)->plist; CONSP(l) && CONSP(CDR(l)); prev = CDR(l), l = CDDR(l))
        if (CAR(l) == a[1]) {
            if (prev == NIL) SYM(sym)->plist = CDDR(l);
            else CDR(prev) = CDDR(l);
            return T;
        }
    return NIL;
}
B(f_symbol_plist) { return SYM(check_symbol(a[0]))->plist; }
B(f_set_symbol_plist) { SYM(check_symbol(a[1]))->plist = a[0]; return a[0]; }
static V subst_tree(V new, V old, V tree, KArgs *k, bool ifp, bool want) {
    bool hit = ifp ? (funcall1(old, kkey(k, tree)) != NIL) == want : ktest(k, old, tree);
    if (hit) return new;
    if (!CONSP(tree)) return tree;
    V a = subst_tree(new, old, CAR(tree), k, ifp, want), d = subst_tree(new, old, CDR(tree), k, ifp, want);
    if (a == CAR(tree) && d == CDR(tree)) return tree;
    return cons(a, d);
}
B(f_subst) { KArgs k; kargs(n, a, 3, &k); return subst_tree(a[0], a[1], a[2], &k, false, true); }
B(f_subst_if) { KArgs k; kargs(n, a, 3, &k); return subst_tree(a[0], a[1], a[2], &k, true, true); }
static V sublis_tree(V alist, V tree, KArgs *k) {
    for (V l = alist; CONSP(l); l = CDR(l))
        if (ktest(k, CAR(CAR(l)), tree)) return CDR(CAR(l));
    if (!CONSP(tree)) return tree;
    V a = sublis_tree(alist, CAR(tree), k), d = sublis_tree(alist, CDR(tree), k);
    if (a == CAR(tree) && d == CDR(tree)) return tree;
    return cons(a, d);
}
B(f_sublis) { KArgs k; kargs(n, a, 2, &k); return sublis_tree(a[0], a[1], &k); }
static bool tree_equal(V x, V y, KArgs *k) {
    if (CONSP(x) && CONSP(y)) return tree_equal(CAR(x), CAR(y), k) && tree_equal(CDR(x), CDR(y), k);
    if (CONSP(x) || CONSP(y)) return false;
    return k->test == NIL ? eql(x, y) : funcall2(k->test, x, y) != NIL;
}
B(f_tree_equal) { KArgs k; kargs(n, a, 2, &k); return BOOL(tree_equal(a[0], a[1], &k)); }
B(f_ldiff) {
    V head = NIL, tail = NIL, l = a[0];
    for (; CONSP(l) && l != a[1]; l = CDR(l)) {
        V c = cons(CAR(l), NIL);
        if (head == NIL) head = c; else CDR(tail) = c;
        tail = c;
    }
    if (tail != NIL && l != a[1]) CDR(tail) = l;
    return head;
}
B(f_tailp) {
    for (V l = a[1];; l = CDR(l)) {
        if (eql(l, a[0])) return T;
        if (!CONSP(l)) return NIL;
    }
}

// set operations
static bool in_list(V item, V lst, KArgs *k) {
    V key = kkey(k, item);
    for (V l = lst; CONSP(l); l = CDR(l))
        if (ktest(k, key, CAR(l))) return true;
    return false;
}
B(f_adjoin) {
    KArgs k;
    kargs(n, a, 2, &k);
    return in_list(a[0], a[1], &k) ? a[1] : cons(a[0], a[1]);
}
B(f_union) {
    KArgs k;
    kargs(n, a, 2, &k);
    V r = a[1];
    for (V l = a[0]; CONSP(l); l = CDR(l))
        if (!in_list(CAR(l), a[1], &k)) r = cons(CAR(l), r);
    return r;
}
B(f_intersection) {
    KArgs k;
    kargs(n, a, 2, &k);
    V r = NIL;
    for (V l = a[0]; CONSP(l); l = CDR(l))
        if (in_list(CAR(l), a[1], &k)) r = cons(CAR(l), r);
    return nreverse_list(r);
}
B(f_set_difference) {
    KArgs k;
    kargs(n, a, 2, &k);
    V r = NIL;
    for (V l = a[0]; CONSP(l); l = CDR(l))
        if (!in_list(CAR(l), a[1], &k)) r = cons(CAR(l), r);
    return nreverse_list(r);
}
B(f_set_exclusive_or) {
    KArgs k;
    kargs(n, a, 2, &k);
    V r = NIL;
    for (V l = a[0]; CONSP(l); l = CDR(l))
        if (!in_list(CAR(l), a[1], &k)) r = cons(CAR(l), r);
    for (V l = a[1]; CONSP(l); l = CDR(l))
        if (!in_list(CAR(l), a[0], &k)) r = cons(CAR(l), r);
    return nreverse_list(r);
}
B(f_subsetp) {
    KArgs k;
    kargs(n, a, 2, &k);
    for (V l = a[0]; CONSP(l); l = CDR(l))
        if (!in_list(CAR(l), a[1], &k)) return NIL;
    return T;
}

// ---------- builtins: sequences ----------
B(f_length) { return MKFIX(length(a[0])); }
B(f_elt) { return elt(a[0], fixval(a[1])); }
B(f_set_elt) { set_elt(a[1], fixval(a[2]), a[0]); return a[0]; }
B(f_subseq) {
    V s = a[0];
    int64_t start = fixval(a[1]);
    int64_t len = length(s);
    int64_t end = n > 2 && a[2] != NIL ? fixval(a[2]) : len;
    if (start < 0 || end > len || start > end) lerror("bad bounding indices ~S ~S for ~S", a[1], n > 2 ? a[2] : NIL, s);
    if (STRINGP(s)) return make_string(s->u.str.s + start, end - start);
    if (VECTORP(s)) {
        V v = make_vector(end - start, NIL);
        memcpy(v->u.vec.items, s->u.vec.items + start, (end - start) * sizeof(V));
        return v;
    }
    V l = s;
    for (int64_t i = 0; i < start; i++) l = CDR(l);
    V head = NIL, tail = NIL;
    for (int64_t i = start; i < end; i++, l = CDR(l)) {
        V c = cons(CAR(l), NIL);
        if (head == NIL) head = c; else CDR(tail) = c;
        tail = c;
    }
    return head;
}
B(f_set_subseq) {
    // ((setf subseq) new seq start [end])
    int64_t start = fixval(a[2]);
    int64_t end = n > 3 && a[3] != NIL ? fixval(a[3]) : length(a[1]);
    int64_t m = length(a[0]);
    for (int64_t i = 0; i < m && start + i < end; i++) set_elt(a[1], start + i, elt(a[0], i));
    return a[0];
}
B(f_copy_seq) {
    V args[2] = {a[0], MKFIX(0)};
    return f_subseq(2, args);
}
B(f_reverse) {
    if (LISTP(a[0])) {
        V r = NIL;
        for (V l = a[0]; CONSP(l); l = CDR(l)) r = cons(CAR(l), r);
        return r;
    }
    SeqView sv;
    seq_view(a[0], &sv);
    V *tmp = xmalloc((sv.n ? sv.n : 1) * sizeof(V));
    for (int64_t i = 0; i < sv.n; i++) tmp[i] = sv.items[sv.n - 1 - i];
    V r = seq_like(a[0], tmp, sv.n);
    free(tmp);
    seq_done(&sv);
    return r;
}
B(f_nreverse) {
    if (LISTP(a[0])) return nreverse_list(a[0]);
    if (STRINGP(a[0])) {
        char *s = a[0]->u.str.s;
        for (size_t i = 0, j = a[0]->u.str.len; i + 1 < j; i++, j--) { char t = s[i]; s[i] = s[j - 1]; s[j - 1] = t; }
        return a[0];
    }
    if (VECTORP(a[0])) {
        V *s = a[0]->u.vec.items;
        for (size_t i = 0, j = a[0]->u.vec.len; i + 1 < j; i++, j--) { V t = s[i]; s[i] = s[j - 1]; s[j - 1] = t; }
        return a[0];
    }
    type_error(a[0], "SEQUENCE");
}

// mode: 0 item, 1 if, 2 if-not
static bool seq_hit(int mode, V item, V x, KArgs *k) {
    if (mode == 0) return ktest(k, item, x);
    bool r = funcall1(item, kkey(k, x)) != NIL;
    return mode == 1 ? r : !r;
}

static V find_pos(int n, V *a, int mode, bool want_pos) {
    KArgs k;
    kargs(n, a, 2, &k);
    SeqView sv;
    seq_view(a[1], &sv);
    krange(&k, sv.n);
    V result = NIL;
    if (k.from_end != NIL) {
        for (int64_t i = k.end - 1; i >= k.start; i--)
            if (seq_hit(mode, a[0], sv.items[i], &k)) { result = want_pos ? MKFIX(i) : sv.items[i]; break; }
    } else {
        for (int64_t i = k.start; i < k.end; i++)
            if (seq_hit(mode, a[0], sv.items[i], &k)) { result = want_pos ? MKFIX(i) : sv.items[i]; break; }
    }
    seq_done(&sv);
    return result;
}
B(f_find) { return find_pos(n, a, 0, false); }
B(f_find_if) { return find_pos(n, a, 1, false); }
B(f_find_if_not) { return find_pos(n, a, 2, false); }
B(f_position) { return find_pos(n, a, 0, true); }
B(f_position_if) { return find_pos(n, a, 1, true); }
B(f_position_if_not) { return find_pos(n, a, 2, true); }

static V count_seq(int n, V *a, int mode) {
    KArgs k;
    kargs(n, a, 2, &k);
    SeqView sv;
    seq_view(a[1], &sv);
    krange(&k, sv.n);
    int64_t c = 0;
    for (int64_t i = k.start; i < k.end; i++)
        if (seq_hit(mode, a[0], sv.items[i], &k)) c++;
    seq_done(&sv);
    return MKFIX(c);
}
B(f_count) { return count_seq(n, a, 0); }
B(f_count_if) { return count_seq(n, a, 1); }
B(f_count_if_not) { return count_seq(n, a, 2); }

// remove / substitute
static V remove_seq(int n, V *a, int mode, bool subst, int argoff) {
    // subst: (substitute new old seq ...): a[0] new, item a[1], seq a[2]
    V newv = subst ? a[0] : NIL;
    V item = a[argoff];
    V seq = a[argoff + 1];
    KArgs k;
    kargs(n, a, argoff + 2, &k);
    SeqView sv;
    seq_view(seq, &sv);
    krange(&k, sv.n);
    int64_t limit = k.count == NIL ? INT64_MAX : fixval(k.count);
    V *out = xmalloc((sv.n ? sv.n : 1) * sizeof(V));
    int64_t m = 0;
    bool *hit = calloc(sv.n ? sv.n : 1, 1);
    int64_t done = 0;
    if (k.from_end != NIL) {
        for (int64_t i = k.end - 1; i >= k.start && done < limit; i--)
            if (seq_hit(mode, item, sv.items[i], &k)) { hit[i] = 1; done++; }
    } else {
        for (int64_t i = k.start; i < k.end && done < limit; i++)
            if (seq_hit(mode, item, sv.items[i], &k)) { hit[i] = 1; done++; }
    }
    for (int64_t i = 0; i < sv.n; i++) {
        if (!hit[i]) out[m++] = sv.items[i];
        else if (subst) out[m++] = newv;
    }
    V r = done ? seq_like(seq, out, m) : seq;
    free(out);
    free(hit);
    seq_done(&sv);
    return r;
}
B(f_remove) { return remove_seq(n, a, 0, false, 0); }
B(f_remove_if) { return remove_seq(n, a, 1, false, 0); }
B(f_remove_if_not) { return remove_seq(n, a, 2, false, 0); }
B(f_substitute) { return remove_seq(n, a, 0, true, 1); }
B(f_substitute_if) { return remove_seq(n, a, 1, true, 1); }
B(f_substitute_if_not) { return remove_seq(n, a, 2, true, 1); }

B(f_remove_duplicates) {
    KArgs k;
    kargs(n, a, 1, &k);
    SeqView sv;
    seq_view(a[0], &sv);
    krange(&k, sv.n);
    V *out = xmalloc((sv.n ? sv.n : 1) * sizeof(V));
    int64_t m = 0;
    for (int64_t i = 0; i < sv.n; i++) {
        bool dup = false;
        if (i >= k.start && i < k.end) {
            V key = kkey(&k, sv.items[i]);
            if (k.from_end != NIL) {
                for (int64_t j = k.start; j < i && !dup; j++) if (ktest(&k, kkey(&k, sv.items[j]), sv.items[i]) && (void)key, ktest(&k, key, sv.items[j])) dup = true;
            } else {
                for (int64_t j = i + 1; j < k.end && !dup; j++) if (ktest(&k, key, sv.items[j])) dup = true;
            }
        }
        if (!dup) out[m++] = sv.items[i];
    }
    V r = seq_like(a[0], out, m);
    free(out);
    seq_done(&sv);
    return r;
}

B(f_fill) {
    KArgs k;
    kargs(n, a, 2, &k);
    int64_t len = length(a[0]);
    krange(&k, len);
    if (VECTORP(a[0])) for (int64_t i = k.start; i < k.end; i++) a[0]->u.vec.items[i] = a[1];
    else if (STRINGP(a[0])) for (int64_t i = k.start; i < k.end; i++) a[0]->u.str.s[i] = (char)check_char(a[1]);
    else {
        V l = a[0];
        for (int64_t i = 0; i < k.end; i++, l = CDR(l)) if (i >= k.start) CAR(l) = a[1];
    }
    return a[0];
}
B(f_replace) {
    int64_t s1 = 0, e1 = length(a[0]), s2 = 0, e2 = length(a[1]);
    for (int i = 2; i + 1 < n; i += 2) {
        if (a[i] == KW_START1) s1 = fixval(a[i + 1]);
        else if (a[i] == KW_END1 && a[i + 1] != NIL) e1 = fixval(a[i + 1]);
        else if (a[i] == KW_START2) s2 = fixval(a[i + 1]);
        else if (a[i] == KW_END2 && a[i + 1] != NIL) e2 = fixval(a[i + 1]);
    }
    SeqView src;
    seq_view(a[1], &src);
    int64_t cnt = e1 - s1 < e2 - s2 ? e1 - s1 : e2 - s2;
    V *tmp = xmalloc((cnt > 0 ? cnt : 1) * sizeof(V));
    for (int64_t i = 0; i < cnt; i++) tmp[i] = src.items[s2 + i];
    for (int64_t i = 0; i < cnt; i++) set_elt(a[0], s1 + i, tmp[i]);
    free(tmp);
    seq_done(&src);
    return a[0];
}
B(f_search) {
    KArgs k;
    kargs(n, a, 2, &k);
    int64_t s1 = 0, e1 = length(a[0]), s2 = 0, e2 = length(a[1]);
    for (int i = 2; i + 1 < n; i += 2) {
        if (a[i] == KW_START1) s1 = fixval(a[i + 1]);
        else if (a[i] == KW_END1 && a[i + 1] != NIL) e1 = fixval(a[i + 1]);
        else if (a[i] == KW_START2) s2 = fixval(a[i + 1]);
        else if (a[i] == KW_END2 && a[i + 1] != NIL) e2 = fixval(a[i + 1]);
    }
    SeqView x, y;
    seq_view(a[0], &x);
    seq_view(a[1], &y);
    V result = NIL;
    int64_t pl = e1 - s1;
    if (k.from_end != NIL) {
        for (int64_t i = e2 - pl; i >= s2; i--) {
            int64_t j = 0;
            for (; j < pl; j++) if (!ktest(&k, kkey(&k, x.items[s1 + j]), y.items[i + j])) break;
            if (j == pl) { result = MKFIX(i); break; }
        }
    } else {
        for (int64_t i = s2; i + pl <= e2; i++) {
            int64_t j = 0;
            for (; j < pl; j++) if (!ktest(&k, kkey(&k, x.items[s1 + j]), y.items[i + j])) break;
            if (j == pl) { result = MKFIX(i); break; }
        }
    }
    seq_done(&x);
    seq_done(&y);
    return result;
}
B(f_mismatch) {
    KArgs k;
    kargs(n, a, 2, &k);
    SeqView x, y;
    seq_view(a[0], &x);
    seq_view(a[1], &y);
    int64_t i = 0;
    V r = NIL;
    if (k.from_end != NIL) {
        int64_t p = x.n, q = y.n;
        while (p > 0 && q > 0 && ktest(&k, kkey(&k, x.items[p - 1]), y.items[q - 1])) { p--; q--; }
        r = (p == 0 && q == 0) ? NIL : MKFIX(p);
    } else {
        while (i < x.n && i < y.n && ktest(&k, kkey(&k, x.items[i]), y.items[i])) i++;
        r = (i == x.n && i == y.n) ? NIL : MKFIX(i);
    }
    seq_done(&x);
    seq_done(&y);
    return r;
}

// sort: merge sort on an array (stable)
static V sort_pred, sort_key;
static bool sort_less(V x, V y) {
    if (sort_key != NIL) { x = funcall1(sort_key, x); y = funcall1(sort_key, y); }
    return funcall2(sort_pred, x, y) != NIL;
}
static void merge_sort(V *items, V *tmp, int64_t n) {
    if (n < 2) return;
    int64_t mid = n / 2;
    merge_sort(items, tmp, mid);
    merge_sort(items + mid, tmp, n - mid);
    int64_t i = 0, j = mid, k = 0;
    while (i < mid && j < n) {
        if (sort_less(items[j], items[i])) tmp[k++] = items[j++];
        else tmp[k++] = items[i++];
    }
    while (i < mid) tmp[k++] = items[i++];
    while (j < n) tmp[k++] = items[j++];
    memcpy(items, tmp, n * sizeof(V));
}
B(f_sort) {
    V seq = a[0];
    V saved_p = sort_pred, saved_k = sort_key;
    sort_pred = a[1];
    sort_key = NIL;
    for (int i = 2; i + 1 < n; i += 2) if (a[i] == KW_KEY) sort_key = a[i + 1];
    SeqView sv;
    seq_view(seq, &sv);
    V *work = xmalloc((sv.n ? sv.n : 1) * sizeof(V));
    memcpy(work, sv.items, sv.n * sizeof(V));
    V *tmp = xmalloc((sv.n ? sv.n : 1) * sizeof(V));
    // the work array is not scanned by the GC: keep the elements reachable
    // through the original sequence, which we only overwrite at the end
    merge_sort(work, tmp, sv.n);
    V r;
    if (LISTP(seq)) {
        V l = seq;
        for (int64_t i = 0; i < sv.n; i++, l = CDR(l)) CAR(l) = work[i];
        r = seq;
    } else if (VECTORP(seq)) {
        memcpy(seq->u.vec.items, work, sv.n * sizeof(V));
        r = seq;
    } else {
        for (int64_t i = 0; i < sv.n; i++) seq->u.str.s[i] = (char)CHR(work[i]);
        r = seq;
    }
    free(work);
    free(tmp);
    seq_done(&sv);
    sort_pred = saved_p;
    sort_key = saved_k;
    return r;
}
B(f_merge) {
    // (merge type s1 s2 pred &key key)
    V saved_p = sort_pred, saved_k = sort_key;
    sort_pred = a[3];
    sort_key = NIL;
    for (int i = 4; i + 1 < n; i += 2) if (a[i] == KW_KEY) sort_key = a[i + 1];
    SeqView x, y;
    seq_view(a[1], &x);
    seq_view(a[2], &y);
    V *out = xmalloc((x.n + y.n + 1) * sizeof(V));
    int64_t i = 0, j = 0, k = 0;
    while (i < x.n && j < y.n) {
        if (sort_less(y.items[j], x.items[i])) out[k++] = y.items[j++];
        else out[k++] = x.items[i++];
    }
    while (i < x.n) out[k++] = x.items[i++];
    while (j < y.n) out[k++] = y.items[j++];
    V t = a[0];
    V r = sym_is(t, "LIST") ? list_from64(k, out) : sym_is(t, "STRING") ? seq_like(mkstr(""), out, k) : seq_like(make_vector(0, NIL), out, k);
    free(out);
    seq_done(&x);
    seq_done(&y);
    sort_pred = saved_p;
    sort_key = saved_k;
    return r;
}

B(f_reduce) {
    KArgs k;
    kargs(n, a, 2, &k);
    SeqView sv;
    seq_view(a[1], &sv);
    krange(&k, sv.n);
    V f = a[0];
    int64_t cnt = k.end - k.start;
    V acc;
    V r;
    if (cnt == 0) {
        r = k.has_init ? k.initial_value : apply(f, 0, NULL);
    } else if (k.from_end != NIL) {
        int64_t i = k.end - 1;
        acc = k.has_init ? k.initial_value : kkey(&k, sv.items[i--]);
        for (; i >= k.start; i--) acc = funcall2(f, kkey(&k, sv.items[i]), acc);
        r = acc;
    } else {
        int64_t i = k.start;
        acc = k.has_init ? k.initial_value : kkey(&k, sv.items[i++]);
        for (; i < k.end; i++) acc = funcall2(f, acc, kkey(&k, sv.items[i]));
        r = acc;
    }
    seq_done(&sv);
    return r;
}

// map over several sequences: calls f with the i-th elements
static V map_seqs(V type, V f, int nseq, V *seqs, bool collect) {
    SeqView views[nseq ? nseq : 1];
    int64_t len = INT64_MAX;
    for (int i = 0; i < nseq; i++) {
        seq_view(seqs[i], &views[i]);
        if (views[i].n < len) len = views[i].n;
    }
    if (nseq == 0) len = 0;
    V head = NIL, tail = NIL;
    V args[nseq ? nseq : 1];
    for (int64_t j = 0; j < len; j++) {
        for (int i = 0; i < nseq; i++) args[i] = views[i].items[j];
        V r = apply(f, nseq, args);
        if (collect) {
            V c = cons(r, NIL);
            if (head == NIL) head = c; else CDR(tail) = c;
            tail = c;
        }
    }
    for (int i = 0; i < nseq; i++) seq_done(&views[i]);
    if (!collect || type == NIL) return NIL;
    if (sym_is(type, "LIST") || sym_is(type, "CONS")) return head;
    int64_t m = length(head);
    V items[1];
    (void)items;
    if (sym_is(type, "STRING") || sym_is(type, "SIMPLE-STRING") || (CONSP(type) && sym_is(CAR(type), "STRING"))) {
        V s = make_string(NULL, m);
        int64_t i = 0;
        for (V l = head; l != NIL; l = CDR(l)) s->u.str.s[i++] = (char)check_char(CAR(l));
        return s;
    }
    V v = make_vector(m, NIL);
    int64_t i = 0;
    for (V l = head; l != NIL; l = CDR(l)) v->u.vec.items[i++] = CAR(l);
    return v;
}
B(f_map) { return map_seqs(a[0], a[1], n - 2, a + 2, true); }
B(f_map_into) {
    V target = a[0];
    V r = map_seqs(intern("LIST"), a[1], n - 2, a + 2, true);
    int64_t i = 0, len = length(target);
    for (V l = r; l != NIL && i < len; l = CDR(l), i++) set_elt(target, i, CAR(l));
    return target;
}
// mapcar & co. on lists (stop at the shortest)
static V maplists(int n, V *a, bool on_cars, int collect) {
    // collect: 0 none (return first list), 1 list, 2 nconc
    int nl = n - 1;
    V lists[nl];
    for (int i = 0; i < nl; i++) lists[i] = a[i + 1];
    V head = NIL, tail = NIL;
    V args[nl];
    for (;;) {
        for (int i = 0; i < nl; i++) {
            if (!CONSP(lists[i])) goto done;
            args[i] = on_cars ? CAR(lists[i]) : lists[i];
        }
        V r = apply(a[0], nl, args);
        for (int i = 0; i < nl; i++) lists[i] = CDR(lists[i]);
        if (collect == 1) {
            V c = cons(r, NIL);
            if (head == NIL) head = c; else CDR(tail) = c;
            tail = c;
        } else if (collect == 2 && r != NIL) {
            if (head == NIL) head = r; else CDR(tail) = r;
            tail = r;
            while (CONSP(CDR(tail))) tail = CDR(tail);
        }
    }
done:
    return collect ? head : a[1];
}
B(f_mapcar) { return maplists(n, a, true, 1); }
B(f_mapc) { return maplists(n, a, true, 0); }
B(f_mapcan) { return maplists(n, a, true, 2); }
B(f_maplist) { return maplists(n, a, false, 1); }
B(f_mapl) { return maplists(n, a, false, 0); }
B(f_mapcon) { return maplists(n, a, false, 2); }

static V every_some(int n, V *a, int kind) {
    // kind: 0 every, 1 some, 2 notany, 3 notevery
    int ns = n - 1;
    SeqView views[ns];
    int64_t len = INT64_MAX;
    for (int i = 0; i < ns; i++) {
        seq_view(a[i + 1], &views[i]);
        if (views[i].n < len) len = views[i].n;
    }
    V args[ns];
    V result = (kind == 0 || kind == 2) ? T : NIL;
    for (int64_t j = 0; j < len; j++) {
        for (int i = 0; i < ns; i++) args[i] = views[i].items[j];
        V r = apply(a[0], ns, args);
        if (kind == 0 && r == NIL) { result = NIL; break; }
        if (kind == 1 && r != NIL) { result = r; break; }
        if (kind == 2 && r != NIL) { result = NIL; break; }
        if (kind == 3 && r == NIL) { result = T; break; }
    }
    for (int i = 0; i < ns; i++) seq_done(&views[i]);
    return result;
}
B(f_every) { return every_some(n, a, 0); }
B(f_some) { return every_some(n, a, 1); }
B(f_notany) { return every_some(n, a, 2); }
B(f_notevery) { return every_some(n, a, 3); }

B(f_concatenate) {
    V type = a[0];
    V all = NIL;
    for (int i = n - 1; i >= 1; i--) {
        SeqView sv;
        seq_view(a[i], &sv);
        for (int64_t j = sv.n - 1; j >= 0; j--) all = cons(sv.items[j], all);
        seq_done(&sv);
    }
    if (sym_is(type, "LIST")) return all;
    return map_seqs(type, intern("IDENTITY"), 1, &all, true);
}

// ---------- builtins: characters and strings ----------
B(f_char_code) { return MKFIX(check_char(a[0])); }
B(f_code_char) { return MKCHR(fixval(a[0])); }
B(f_char_upcase) { return MKCHR(toupper(check_char(a[0]))); }
B(f_char_downcase) { return MKCHR(tolower(check_char(a[0]))); }
B(f_alpha_char_p) { return BOOL(isalpha(check_char(a[0]))); }
B(f_alphanumericp) { return BOOL(isalnum(check_char(a[0]))); }
B(f_upper_case_p) { return BOOL(isupper(check_char(a[0]))); }
B(f_lower_case_p) { return BOOL(islower(check_char(a[0]))); }
B(f_both_case_p) { return BOOL(isalpha(check_char(a[0]))); }
B(f_graphic_char_p) { int c = check_char(a[0]); return BOOL(c >= 32 && c != 127); }
B(f_characterp) { return BOOL(IS_CHR(a[0])); }
B(f_digit_char_p) {
    int c = toupper(check_char(a[0]));
    int base = n > 1 ? (int)fixval(a[1]) : 10;
    int d = isdigit(c) ? c - '0' : isalpha(c) ? c - 'A' + 10 : 99;
    return d < base ? MKFIX(d) : NIL;
}
B(f_digit_char) {
    int64_t d = fixval(a[0]);
    int base = n > 1 ? (int)fixval(a[1]) : 10;
    if (d < 0 || d >= base) return NIL;
    return MKCHR("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[d]);
}
B(f_char_name) {
    const char *nm = char_name(check_char(a[0]));
    return nm ? mkstr(nm) : NIL;
}
B(f_name_char) {
    V s = string_des(a[0]);
    for (size_t i = 0; i < sizeof char_names / sizeof *char_names; i++)
        if (!strcasecmp(s->u.str.s, char_names[i].name)) return MKCHR(char_names[i].code);
    return NIL;
}
static V char_compare(int n, V *a, int op, bool ci) {
    for (int i = 0; i + 1 < n; i++) {
        int x = check_char(a[i]), y = check_char(a[i + 1]);
        if (ci) { x = tolower(x); y = tolower(y); }
        bool ok = op == 0 ? x == y : op == 1 ? x < y : op == 2 ? x > y : op == 3 ? x <= y : x >= y;
        if (!ok) return NIL;
    }
    if (n == 1) check_char(a[0]);
    return T;
}
B(f_char_eq) { return char_compare(n, a, 0, false); }
B(f_char_lt) { return char_compare(n, a, 1, false); }
B(f_char_gt) { return char_compare(n, a, 2, false); }
B(f_char_le) { return char_compare(n, a, 3, false); }
B(f_char_ge) { return char_compare(n, a, 4, false); }
B(f_char_equal) { return char_compare(n, a, 0, true); }
B(f_char_lessp) { return char_compare(n, a, 1, true); }
B(f_char_greaterp) { return char_compare(n, a, 2, true); }
B(f_char_ne) {
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (check_char(a[i]) == check_char(a[j])) return NIL;
    return T;
}

B(f_stringp) { return BOOL(STRINGP(a[0])); }
B(f_string) { return string_des(a[0]); }
B(f_char) {
    V s = ARG_STRING(a[0]);
    int64_t i = fixval(a[1]);
    if (i < 0 || (size_t)i >= s->u.str.len) lerror("index ~S is out of bounds for ~S", a[1], s);
    return MKCHR((unsigned char)s->u.str.s[i]);
}
B(f_set_char) {
    V s = ARG_STRING(a[1]);
    int64_t i = fixval(a[2]);
    if (i < 0 || (size_t)i >= s->u.str.len) lerror("index ~S is out of bounds for ~S", a[2], s);
    s->u.str.s[i] = (char)check_char(a[0]);
    return a[0];
}
B(f_make_string) {
    V s = make_string(NULL, fixval(a[0]));
    for (int i = 1; i + 1 < n; i += 2)
        if (a[i] == intern_kw("INITIAL-ELEMENT")) memset(s->u.str.s, check_char(a[i + 1]), s->u.str.len);
    return s;
}
static void string_bounds(int n, V *a, int from, V s, int64_t *start, int64_t *end) {
    *start = 0;
    *end = s->u.str.len;
    for (int i = from; i + 1 < n; i += 2) {
        if (a[i] == KW_START) *start = fixval(a[i + 1]);
        else if (a[i] == KW_END && a[i + 1] != NIL) *end = fixval(a[i + 1]);
    }
}
static V string_case(int n, V *a, int mode, bool destructive) {
    V src = string_des(a[0]);
    V s = destructive ? src : make_string(src->u.str.s, src->u.str.len);
    int64_t start, end;
    string_bounds(n, a, 1, s, &start, &end);
    char *t = s->u.str.s;
    bool word = false;
    for (int64_t i = start; i < end; i++) {
        unsigned char c = t[i];
        if (mode == 0) t[i] = toupper(c);
        else if (mode == 1) t[i] = tolower(c);
        else {
            if (isalnum(c)) { t[i] = word ? tolower(c) : toupper(c); word = true; }
            else word = false;
        }
    }
    return s;
}
B(f_string_upcase) { return string_case(n, a, 0, false); }
B(f_string_downcase) { return string_case(n, a, 1, false); }
B(f_string_capitalize) { return string_case(n, a, 2, false); }
B(f_nstring_upcase) { return string_case(n, a, 0, true); }
B(f_nstring_downcase) { return string_case(n, a, 1, true); }
B(f_nstring_capitalize) { return string_case(n, a, 2, true); }
static V string_trim(int n, V *a, bool left, bool right) {
    V bag = a[0];
    V s = string_des(a[1]);
    SeqView sv;
    seq_view(bag, &sv);
    int64_t start = 0, end = s->u.str.len;
#define IN_BAG(c) ({ bool _f = false; for (int64_t _i = 0; _i < sv.n; _i++) if (IS_CHR(sv.items[_i]) && CHR(sv.items[_i]) == (unsigned char)(c)) _f = true; _f; })
    if (left) while (start < end && IN_BAG(s->u.str.s[start])) start++;
    if (right) while (end > start && IN_BAG(s->u.str.s[end - 1])) end--;
#undef IN_BAG
    seq_done(&sv);
    return make_string(s->u.str.s + start, end - start);
}
B(f_string_trim) { return string_trim(n, a, true, true); }
B(f_string_left_trim) { return string_trim(n, a, true, false); }
B(f_string_right_trim) { return string_trim(n, a, false, true); }

// string comparisons: return the mismatch index or NIL
static V string_cmp(int n, V *a, int op, bool ci) {
    V x = string_des(a[0]), y = string_des(a[1]);
    int64_t s1 = 0, e1 = x->u.str.len, s2 = 0, e2 = y->u.str.len;
    for (int i = 2; i + 1 < n; i += 2) {
        if (a[i] == KW_START1) s1 = fixval(a[i + 1]);
        else if (a[i] == KW_END1 && a[i + 1] != NIL) e1 = fixval(a[i + 1]);
        else if (a[i] == KW_START2) s2 = fixval(a[i + 1]);
        else if (a[i] == KW_END2 && a[i + 1] != NIL) e2 = fixval(a[i + 1]);
    }
    int64_t i = s1, j = s2;
    int c = 0;
    while (i < e1 && j < e2) {
        int p = (unsigned char)x->u.str.s[i], q = (unsigned char)y->u.str.s[j];
        if (ci) { p = tolower(p); q = tolower(q); }
        if (p != q) { c = p < q ? -1 : 1; break; }
        i++;
        j++;
    }
    if (c == 0) c = (i == e1 && j == e2) ? 0 : (i == e1 ? -1 : 1);
    bool ok = op == 0 ? c == 0 : op == 1 ? c < 0 : op == 2 ? c > 0 : op == 3 ? c <= 0 : op == 4 ? c >= 0 : c != 0;
    if (!ok) return NIL;
    return op == 0 ? T : MKFIX(i);
}
B(f_string_eq) { return string_cmp(n, a, 0, false); }
B(f_string_lt) { return string_cmp(n, a, 1, false); }
B(f_string_gt) { return string_cmp(n, a, 2, false); }
B(f_string_le) { return string_cmp(n, a, 3, false); }
B(f_string_ge) { return string_cmp(n, a, 4, false); }
B(f_string_ne) { return string_cmp(n, a, 5, false); }
B(f_string_equal) { return string_cmp(n, a, 0, true); }
B(f_string_lessp) { return string_cmp(n, a, 1, true); }
B(f_string_greaterp) { return string_cmp(n, a, 2, true); }
B(f_string_not_greaterp) { return string_cmp(n, a, 3, true); }
B(f_string_not_lessp) { return string_cmp(n, a, 4, true); }
B(f_string_not_equal) { return string_cmp(n, a, 5, true); }

// ---------- builtins: symbols ----------
B(f_symbolp) { return BOOL(SYMBOLP(a[0])); }
B(f_keywordp) { return BOOL(SYMBOLP(a[0]) && (SYM(a[0])->flags & SYM_KEYWORD)); }
B(f_symbol_name) { return SYM(check_symbol(a[0]))->name; }
B(f_symbol_package) {
    check_symbol(a[0]);
    if (SYM(a[0])->flags & SYM_KEYWORD) return mkstr("KEYWORD");
    return SYM(a[0])->interned || a[0] == NIL ? mkstr("COMMON-LISP-USER") : NIL;
}
B(f_make_symbol) { return make_symbol(make_string(ARG_STRING(a[0])->u.str.s, a[0]->u.str.len)); }
static int64_t gensym_counter = 1;
B(f_gensym) {
    char buf[64];
    const char *prefix = n > 0 && STRINGP(a[0]) ? a[0]->u.str.s : "G";
    snprintf(buf, sizeof buf, "%s%lld", prefix, (long long)gensym_counter++);
    return make_symbol(mkstr(buf));
}
B(f_intern) {
    V s = ARG_STRING(a[0]);
    bool kw = n > 1 && ((STRINGP(a[1]) && !strcmp(a[1]->u.str.s, "KEYWORD")) || (SYMBOLP(a[1]) && !strcmp(sym_name(a[1]), "KEYWORD")));
    V existing = find_symbol(s->u.str.s, s->u.str.len, kw);
    V sym = intern_n(s->u.str.s, s->u.str.len, kw);
    return values2(sym, existing ? intern_kw(kw ? "EXTERNAL" : "INTERNAL") : NIL);
}
B(f_find_symbol) {
    V s = ARG_STRING(a[0]);
    bool kw = n > 1 && ((STRINGP(a[1]) && !strcmp(a[1]->u.str.s, "KEYWORD")) || (SYMBOLP(a[1]) && !strcmp(sym_name(a[1]), "KEYWORD")));
    if (!kw && !strcmp(s->u.str.s, "NIL")) return values2(NIL, intern_kw("INTERNAL"));
    V y = find_symbol(s->u.str.s, s->u.str.len, kw);
    return y ? values2(y, intern_kw("INTERNAL")) : values2(NIL, NIL);
}
B(f_symbol_value) { return sym_value(check_symbol(a[0])); }
B(f_set) {
    V s = check_symbol(a[0]);
    if (SYM(s)->flags & SYM_CONSTANT) program_error("cannot set the constant ~S", s);
    SYM(s)->value = a[1];
    return a[1];
}
B(f_set_symbol_value) { V args[2] = {a[1], a[0]}; return f_set(2, args); }
B(f_boundp) { return BOOL(SYM(check_symbol(a[0]))->value != UNBOUND); }
B(f_makunbound) { SYM(check_symbol(a[0]))->value = UNBOUND; return a[0]; }
B(f_fboundp) {
    if (CONSP(a[0])) return BOOL(SYM(CADR(a[0]))->setf != NIL);
    return BOOL(SYM(check_symbol(a[0]))->fn != UNBOUND || SYM(a[0])->sf);
}
B(f_fmakunbound) {
    if (CONSP(a[0])) SYM(CADR(a[0]))->setf = NIL;
    else SYM(check_symbol(a[0]))->fn = UNBOUND;
    return a[0];
}
B(f_symbol_function) { return function_named(a[0], NIL); }
B(f_set_symbol_function) {
    if (CONSP(a[1])) SYM(CADR(a[1]))->setf = a[0];
    else SYM(check_symbol(a[1]))->fn = a[0];
    return a[0];
}
B(f_macro_function) {
    V s = check_symbol(a[0]);
    V f = SYM(s)->fn;
    return (f != UNBOUND && f->type == T_MACRO) ? f->u.mac.fn : NIL;
}
B(f_set_macro_function) { SYM(check_symbol(a[1]))->fn = make_macro(a[0]); return a[0]; }
B(f_special_operator_p) { return BOOL(SYMBOLP(a[0]) && SYM(a[0])->sf && SYM(a[0])->sf < SF_DEFUN); }
B(f_proclaim_special) {
    for (int i = 0; i < n; i++) SYM(check_symbol(a[i]))->flags |= SYM_SPECIAL;
    return NIL;
}
B(f_proclaim_constant) {
    V s = check_symbol(a[0]);
    SYM(s)->flags |= SYM_CONSTANT | SYM_SPECIAL;
    SYM(s)->value = a[1];
    return s;
}
B(f_constantp) {
    V x = a[0];
    if (SYMBOLP(x)) return BOOL(SYM(x)->flags & SYM_CONSTANT);
    if (CONSP(x)) return BOOL(CAR(x) == QUOTE);
    return T;
}
B(f_set_deftype) { SYM(check_symbol(a[0]))->type = a[1]; return a[0]; }

// ---------- builtins: equality, types, functions ----------
B(f_eq) { return BOOL(a[0] == a[1]); }
B(f_eql) { return BOOL(eql(a[0], a[1])); }
B(f_equal) { return BOOL(equal(a[0], a[1])); }
B(f_equalp) { return BOOL(equalp(a[0], a[1])); }
B(f_not) { return BOOL(a[0] == NIL); }
B(f_identity) { return a[0]; }
B(f_values) { return values_n(n, a); }
B(f_values_list) {
    int k = (int)length(a[0]);
    if (k > MV_MAX) k = MV_MAX;
    V l = a[0];
    for (int i = 0; i < k; i++) { mv[i] = CAR(l); l = CDR(l); }
    mv_n = k;
    return k ? mv[0] : NIL;
}
B(f_funcall) { return apply(a[0], n - 1, a + 1); }
B(f_apply) {
    V last = a[n - 1];
    int64_t m = length(check_list(last));
    int total = (int)(n - 2 + m);
    if (total > 1 << 20) lerror("too many arguments for APPLY");
    V *argv = total <= 256 ? alloca((total ? total : 1) * sizeof(V)) : xmalloc(total * sizeof(V));
    int k = 0;
    for (int i = 1; i < n - 1; i++) argv[k++] = a[i];
    for (V l = last; l != NIL; l = CDR(l)) argv[k++] = CAR(l);
    V r;
    if (total > 256) {
        // the malloc'd array is not scanned by the GC, but every element is
        // also reachable from the argument list on our stack
        r = apply(a[0], total, argv);
        int saved = mv_n;
        free(argv);
        mv_n = saved;
    } else r = apply(a[0], total, argv);
    return r;
}
B(f_functionp) { return BOOL(IS_PTR(a[0]) && (a[0]->type == T_CLOSURE || a[0]->type == T_BUILTIN || a[0]->type == T_GENERIC)); }
B(f_typep) { return BOOL(typep(a[0], a[1])); }
B(f_type_of) { return type_of_obj(a[0]); }
B(f_class_of) { return class_of(a[0]); }
B(f_find_class) {
    V c = find_class(a[0], n < 2 || a[1] != NIL);
    return c;
}
B(f_class_name) {
    if (!IS_PTR(a[0]) || a[0]->type != T_CLASS) type_error(a[0], "CLASS");
    return a[0]->u.cls->name;
}
B(f_subtypep) {
    V x = a[0], y = a[1];
    if (y == T) return values2(T, T);
    if (x == NIL) return values2(T, T);
    V cx = SYMBOLP(x) || (IS_PTR(x) && x->type == T_CLASS) ? find_class(x, false) : NIL;
    V cy = SYMBOLP(y) || (IS_PTR(y) && y->type == T_CLASS) ? find_class(y, false) : NIL;
    if (cx != NIL && cy != NIL) return values2(BOOL(subclassp(cx, cy)), T);
    if (equal(x, y)) return values2(T, T);
    return values2(NIL, NIL);
}
B(f_eval) { return eval(a[0], NIL, NIL); }
B(f_macroexpand_1) {
    bool e;
    V r = macroexpand_1(a[0], NIL, &e);
    return values2(r, BOOL(e));
}
B(f_macroexpand) {
    bool e, any = false;
    V r = a[0];
    do { r = macroexpand_1(r, NIL, &e); any |= e; } while (e);
    return values2(r, BOOL(any));
}
B(f_error_fn);
B(f_constantly_call) { (void)n; (void)a; return NIL; }

// ---------- builtins: vectors and arrays ----------
B(f_vector) {
    V v = make_vector(n, NIL);
    memcpy(v->u.vec.items, a, n * sizeof(V));
    return v;
}
B(f_vectorp) { return BOOL(VECTORP(a[0]) || STRINGP(a[0])); }
B(f_simple_vector_p) { return BOOL(VECTORP(a[0]) && !(a[0]->flags & (F_ADJUSTABLE | F_FILLPTR))); }
B(f_arrayp) { return BOOL(VECTORP(a[0]) || STRINGP(a[0]) || (IS_PTR(a[0]) && a[0]->type == T_ARRAY)); }

static void fill_contents(V data, int64_t *pos, V contents, int rank) {
    if (rank == 0) { data->u.vec.items[(*pos)++] = contents; return; }
    SeqView sv;
    seq_view(contents, &sv);
    for (int64_t i = 0; i < sv.n; i++) fill_contents(data, pos, sv.items[i], rank - 1);
    seq_done(&sv);
}

B(f_make_array) {
    V dims = a[0];
    V init = NIL, contents = UNBOUND, fillp = NIL, adjustable = NIL, etype = T;
    for (int i = 1; i + 1 < n; i += 2) {
        const char *k = sym_name(a[i]);
        if (!strcmp(k, "INITIAL-ELEMENT")) init = a[i + 1];
        else if (!strcmp(k, "INITIAL-CONTENTS")) contents = a[i + 1];
        else if (!strcmp(k, "FILL-POINTER")) fillp = a[i + 1];
        else if (!strcmp(k, "ADJUSTABLE")) adjustable = a[i + 1];
        else if (!strcmp(k, "ELEMENT-TYPE")) etype = a[i + 1];
    }
    if (IS_FIX(dims)) dims = list(1, dims);
    int rank = (int)length(dims);
    int64_t total = 1;
    for (V d = dims; d != NIL; d = CDR(d)) total *= fixval(CAR(d));
    bool is_string = sym_is(etype, "CHARACTER") || sym_is(etype, "BASE-CHAR") || sym_is(etype, "STANDARD-CHAR");
    if (rank == 1 && is_string) {
        V s = make_string(NULL, total);
        if (IS_CHR(init)) memset(s->u.str.s, CHR(init), total);
        if (contents != UNBOUND) {
            SeqView sv;
            seq_view(contents, &sv);
            for (int64_t i = 0; i < sv.n && i < total; i++) s->u.str.s[i] = (char)check_char(sv.items[i]);
            seq_done(&sv);
        }
        if (fillp != NIL) { s->flags |= F_FILLPTR; s->u.str.len = fillp == T ? total : fixval(fillp); s->u.str.s[s->u.str.len] = 0; }
        if (adjustable != NIL) s->flags |= F_ADJUSTABLE;
        return s;
    }
    if (sym_is(etype, "BIT") || (CONSP(etype) && (sym_is(CAR(etype), "UNSIGNED-BYTE") || sym_is(CAR(etype), "INTEGER") || sym_is(CAR(etype), "MOD"))) || sym_is(etype, "FIXNUM"))
        if (init == NIL) init = MKFIX(0);
    if (sym_is(etype, "SINGLE-FLOAT") || sym_is(etype, "DOUBLE-FLOAT") || sym_is(etype, "FLOAT"))
        if (init == NIL) init = make_float(0);
    V data = make_vector(total, init);
    if (contents != UNBOUND) {
        int64_t pos = 0;
        fill_contents(data, &pos, contents, rank);
    }
    if (rank == 1) {
        if (fillp != NIL) { data->flags |= F_FILLPTR; data->u.vec.len = fillp == T ? total : fixval(fillp); }
        if (adjustable != NIL) data->flags |= F_ADJUSTABLE;
        return data;
    }
    V arr = alloc(T_ARRAY);
    arr->u.arr.dims = dims;
    arr->u.arr.data = data;
    return arr;
}

static int64_t row_major_index(V arr, int n, V *subs) {
    int64_t idx = 0;
    V d = arr->u.arr.dims;
    for (int i = 0; i < n; i++, d = CDR(d)) {
        if (d == NIL) lerror("wrong number of subscripts for ~S", arr);
        int64_t s = fixval(subs[i]), dim = FIX(CAR(d));
        if (s < 0 || s >= dim) lerror("index ~S is out of bounds for ~S", subs[i], arr);
        idx = idx * dim + s;
    }
    if (d != NIL) lerror("wrong number of subscripts for ~S", arr);
    return idx;
}

static V *aref_place(V arr, int n, V *subs) {
    if (VECTORP(arr)) {
        if (n != 1) lerror("wrong number of subscripts for ~S", arr);
        int64_t i = fixval(subs[0]);
        if (i < 0 || (size_t)i >= arr->u.vec.cap || ((size_t)i >= arr->u.vec.len && !(arr->flags & F_FILLPTR)))
            lerror("index ~S is out of bounds for ~S", subs[0], arr);
        return &arr->u.vec.items[i];
    }
    if (IS_PTR(arr) && arr->type == T_ARRAY) return &arr->u.arr.data->u.vec.items[row_major_index(arr, n, subs)];
    type_error(arr, "ARRAY");
}
B(f_aref) {
    if (STRINGP(a[0])) {
        int64_t i = fixval(a[1]);
        if (i < 0 || (size_t)i >= a[0]->u.str.cap - 1) lerror("index ~S is out of bounds for ~S", a[1], a[0]);
        return MKCHR((unsigned char)a[0]->u.str.s[i]);
    }
    return *aref_place(a[0], n - 1, a + 1);
}
B(f_set_aref) {
    // ((setf aref) value array subscripts...)
    if (STRINGP(a[1])) {
        V args[3] = {a[0], a[1], a[2]};
        return f_set_char(3, args);
    }
    *aref_place(a[1], n - 2, a + 2) = a[0];
    return a[0];
}
B(f_row_major_aref) {
    if (IS_PTR(a[0]) && a[0]->type == T_ARRAY) return elt(a[0]->u.arr.data, fixval(a[1]));
    return elt(a[0], fixval(a[1]));
}
B(f_set_row_major_aref) {
    if (IS_PTR(a[1]) && a[1]->type == T_ARRAY) set_elt(a[1]->u.arr.data, fixval(a[2]), a[0]);
    else set_elt(a[1], fixval(a[2]), a[0]);
    return a[0];
}
B(f_array_dimensions) {
    if (IS_PTR(a[0]) && a[0]->type == T_ARRAY) return a[0]->u.arr.dims;
    if (VECTORP(a[0])) return list(1, MKFIX(a[0]->u.vec.cap < a[0]->u.vec.len ? a[0]->u.vec.len : (a[0]->flags & F_FILLPTR) ? a[0]->u.vec.cap : a[0]->u.vec.len));
    if (STRINGP(a[0])) return list(1, MKFIX((a[0]->flags & F_FILLPTR) ? a[0]->u.str.cap - 1 : a[0]->u.str.len));
    type_error(a[0], "ARRAY");
}
B(f_array_rank) { return MKFIX(length(f_array_dimensions(1, a))); }
B(f_array_dimension) {
    V d = f_array_dimensions(1, a);
    for (int64_t i = fixval(a[1]); i > 0; i--) d = cdr(d);
    return car(d);
}
B(f_array_total_size) {
    int64_t t = 1;
    for (V d = f_array_dimensions(1, a); d != NIL; d = CDR(d)) t *= FIX(CAR(d));
    return MKFIX(t);
}
B(f_array_in_bounds_p) {
    V d = f_array_dimensions(1, a);
    for (int i = 1; i < n; i++, d = CDR(d)) {
        if (d == NIL) return NIL;
        int64_t s = fixval(a[i]);
        if (s < 0 || s >= FIX(CAR(d))) return NIL;
    }
    return BOOL(d == NIL);
}
B(f_svref) { return *aref_place(a[0], 1, a + 1); }
B(f_set_svref) { *aref_place(a[1], 1, a + 2) = a[0]; return a[0]; }
B(f_fill_pointer) {
    if (VECTORP(a[0]) && (a[0]->flags & F_FILLPTR)) return MKFIX(a[0]->u.vec.len);
    if (STRINGP(a[0]) && (a[0]->flags & F_FILLPTR)) return MKFIX(a[0]->u.str.len);
    type_error(a[0], "(AND VECTOR (SATISFIES ARRAY-HAS-FILL-POINTER-P))");
}
B(f_set_fill_pointer) {
    int64_t fp = fixval(a[0]);
    if (VECTORP(a[1])) {
        if (fp < 0 || (size_t)fp > a[1]->u.vec.cap) lerror("fill pointer ~S is too large", a[0]);
        a[1]->u.vec.len = fp;
    } else if (STRINGP(a[1])) {
        if (fp < 0 || (size_t)fp >= a[1]->u.str.cap) lerror("fill pointer ~S is too large", a[0]);
        a[1]->u.str.len = fp;
        a[1]->u.str.s[fp] = 0;
    }
    return a[0];
}
B(f_array_has_fill_pointer_p) { return BOOL(IS_PTR(a[0]) && (a[0]->type == T_VECTOR || a[0]->type == T_STRING) && (a[0]->flags & F_FILLPTR)); }
B(f_adjustable_array_p) { return BOOL(IS_PTR(a[0]) && (a[0]->type == T_VECTOR || a[0]->type == T_STRING) && (a[0]->flags & F_ADJUSTABLE)); }
B(f_vector_push) {
    V v = a[1];
    if (STRINGP(v)) {
        if (v->u.str.len + 1 >= v->u.str.cap) return NIL;
        str_push(v, check_char(a[0]));
        return MKFIX(v->u.str.len - 1);
    }
    if (!VECTORP(v)) type_error(v, "VECTOR");
    if (v->u.vec.len >= v->u.vec.cap) return NIL;
    v->u.vec.items[v->u.vec.len++] = a[0];
    return MKFIX(v->u.vec.len - 1);
}
B(f_vector_push_extend) {
    V v = a[1];
    if (STRINGP(v)) { str_push(v, check_char(a[0])); return MKFIX(v->u.str.len - 1); }
    if (!VECTORP(v)) type_error(v, "VECTOR");
    vec_push(v, a[0]);
    return MKFIX(v->u.vec.len - 1);
}
B(f_vector_pop) {
    V v = a[0];
    if (STRINGP(v)) {
        if (!v->u.str.len) lerror("VECTOR-POP: ~S is empty", v);
        int c = (unsigned char)v->u.str.s[--v->u.str.len];
        v->u.str.s[v->u.str.len] = 0;
        return MKCHR(c);
    }
    if (!VECTORP(v)) type_error(v, "VECTOR");
    if (!v->u.vec.len) lerror("VECTOR-POP: ~S is empty", v);
    return v->u.vec.items[--v->u.vec.len];
}
B(f_adjust_array) {
    V v = a[0];
    V dims = a[1];
    int64_t size = IS_FIX(dims) ? FIX(dims) : fixval(car(dims));
    V init = NIL, fillp = UNBOUND;
    for (int i = 2; i + 1 < n; i += 2) {
        if (a[i] == intern_kw("INITIAL-ELEMENT")) init = a[i + 1];
        if (a[i] == intern_kw("FILL-POINTER")) fillp = a[i + 1];
    }
    if (STRINGP(v)) {
        if ((size_t)size + 1 > v->u.str.cap) {
            v->u.str.s = xrealloc(v->u.str.s, size + 1);
            for (size_t i = v->u.str.cap - 1; i < (size_t)size; i++) v->u.str.s[i] = IS_CHR(init) ? CHR(init) : ' ';
            v->u.str.cap = size + 1;
        }
        if (!(v->flags & F_FILLPTR) || v->u.str.len > (size_t)size) v->u.str.len = size;
        if (fillp != UNBOUND && fillp != NIL) v->u.str.len = fillp == T ? size : fixval(fillp);
        v->u.str.s[v->u.str.len] = 0;
        return v;
    }
    if (!VECTORP(v)) type_error(v, "VECTOR");
    if ((size_t)size > v->u.vec.cap) {
        v->u.vec.items = xrealloc(v->u.vec.items, size * sizeof(V));
        for (size_t i = v->u.vec.cap; i < (size_t)size; i++) v->u.vec.items[i] = init;
        v->u.vec.cap = size;
    }
    if (!(v->flags & F_FILLPTR)) {
        for (size_t i = v->u.vec.len; i < (size_t)size; i++) v->u.vec.items[i] = init;
        v->u.vec.len = size;
    } else if (v->u.vec.len > (size_t)size) v->u.vec.len = size;
    if (fillp != UNBOUND && fillp != NIL) { v->flags |= F_FILLPTR; v->u.vec.len = fillp == T ? size : fixval(fillp); }
    return v;
}

// ---------- builtins: hash tables ----------
B(f_make_hash_table) {
    V test = intern("EQL");
    size_t size = 16;
    for (int i = 0; i + 1 < n; i += 2) {
        if (a[i] == KW_TEST) {
            V t = a[i + 1];
            if (IS_PTR(t) && t->type == T_BUILTIN) t = t->u.bi.name;
            test = t;
        } else if (a[i] == intern_kw("SIZE")) size = fixval(a[i + 1]);
    }
    return make_hash(test, size);
}
static V check_hash(V h) { if (!IS_PTR(h) || h->type != T_HASH) type_error(h, "HASH-TABLE"); return h; }
B(f_gethash) {
    bool found;
    V v = hash_get(check_hash(a[1]), a[0], &found);
    if (!found && n > 2) v = a[2];
    return values2(v, BOOL(found));
}
B(f_set_gethash) {
    // ((setf gethash) value key table [default])
    hash_put(check_hash(a[2]), a[1], a[0]);
    return a[0];
}
B(f_remhash) { return BOOL(hash_rem(check_hash(a[1]), a[0])); }
B(f_clrhash) {
    Hash *h = check_hash(a[0])->u.hash;
    memset(h->keys, 0, h->cap * sizeof(V));
    memset(h->vals, 0, h->cap * sizeof(V));
    h->count = h->used = 0;
    return a[0];
}
B(f_hash_table_count) { return MKFIX(check_hash(a[0])->u.hash->count); }
B(f_hash_table_p) { return BOOL(IS_PTR(a[0]) && a[0]->type == T_HASH); }
B(f_hash_table_test) { return check_hash(a[0])->u.hash->test; }
B(f_hash_table_size) { return MKFIX(check_hash(a[0])->u.hash->cap); }
// the entries as a list of (key . value), for maphash and loops
B(f_hash_entries) {
    Hash *h = check_hash(a[0])->u.hash;
    V r = NIL;
    for (size_t i = h->cap; i-- > 0;)
        if (h->keys[i] && h->keys[i] != UNBOUND) r = cons(cons(h->keys[i], h->vals[i]), r);
    return r;
}
B(f_maphash) {
    V entries = f_hash_entries(1, a + 1);
    for (V l = entries; l != NIL; l = CDR(l)) funcall2(a[0], CAR(CAR(l)), CDR(CAR(l)));
    return NIL;
}
B(f_sxhash) { return MKFIX(sxhash(a[0], 2, 0) & 0x3FFFFFFFFFFFFFFull); }
