// Array. Iteration methods (each, map, select...) are in the prelude, in Ruby.
#include "ruby.h"

#define NARGS VALUE self, int argc, VALUE *argv, VALUE blk
#define UNUSED (void)argc, (void)argv, (void)blk

static void ary_reserve(VALUE a, long n) {
    RArray *r = RARY(a);
    if (n > r->cap) {
        long nc = r->cap ? r->cap * 2 : 4;
        while (nc < n) nc *= 2;
        r->ptr = xrealloc(r->ptr, nc * sizeof(VALUE));
        r->cap = nc;
    }
}

VALUE ary_new_cap(long cap) {
    VALUE a = obj_alloc(T_ARRAY, cArray);
    if (cap) ary_reserve(a, cap);
    return a;
}
VALUE ary_new(void) { return ary_new_cap(0); }

VALUE ary_from(long n, const VALUE *p) {
    // copy first (see str_new), and keep p's owner reachable until then
    VALUE *buf = xmalloc((n ? n : 1) * sizeof(VALUE));
    if (n) memcpy(buf, p, n * sizeof(VALUE));
    VALUE a = obj_alloc(T_ARRAY, cArray);
    GC_GUARD_PTR(p);
    RARY(a)->ptr = buf;
    RARY(a)->len = RARY(a)->cap = n;
    return a;
}

VALUE ary_new2(VALUE x, VALUE y) {
    VALUE v[2] = {x, y};
    return ary_from(2, v);
}

void ary_push(VALUE a, VALUE v) {
    ary_reserve(a, RARY(a)->len + 1);
    RARY(a)->ptr[RARY(a)->len++] = v;
}

VALUE ary_entry(VALUE a, long i) {
    if (i < 0) i += RARY(a)->len;
    return i >= 0 && i < RARY(a)->len ? RARY(a)->ptr[i] : Qnil;
}

void ary_store(VALUE a, long i, VALUE v) {
    if (i >= RARY(a)->len) {
        ary_reserve(a, i + 1);
        for (long k = RARY(a)->len; k < i; k++) RARY(a)->ptr[k] = Qnil;
        RARY(a)->len = i + 1;
    }
    RARY(a)->ptr[i] = v;
}

VALUE ary_dup(VALUE a) { return ary_from(RARY(a)->len, RARY(a)->ptr); }

VALUE ary_concat(VALUE a, VALUE b) {
    long n = RARY(b)->len;
    ary_reserve(a, RARY(a)->len + n);
    memmove(RARY(a)->ptr + RARY(a)->len, RARY(b)->ptr, n * sizeof(VALUE));
    RARY(a)->len += n;
    return a;
}

VALUE to_ary(VALUE v) {
    if (ARRAY_P(v)) return v;
    if (HEAP_P(v) && respond_to(v, id_to_ary, true)) {
        VALUE r = funcall(v, id_to_ary, 0);
        CK(r);
        return ARRAY_P(r) ? r : Qnil;
    }
    return Qnil;
}

VALUE splat_to_ary(VALUE v) {
    if (ARRAY_P(v)) return ary_dup(v);
    if (v == Qnil) return ary_new();
    if (HASH_P(v)) return funcall(v, id_to_a, 0);
    if (HEAP_P(v) && respond_to(v, id_to_a, true)) {
        VALUE r = funcall(v, id_to_a, 0);
        CK(r);
        if (ARRAY_P(r)) return r;
    }
    return ary_from(1, &v);
}

static VALUE ary_frozen_check(VALUE a) {
    if (RBASIC(a)->flags & FL_FROZEN) {
        VALUE s = ary_inspect(a);
        return rb_raise(cFrozenError, "can't modify frozen Array: %s", s == Qundef ? "" : str_cz(s));
    }
    return Qnil;
}
#define MODIFY(a) CK(ary_frozen_check(a))

// --- equality and comparison used everywhere ---
VALUE rb_equal(VALUE a, VALUE b) {
    if (a == b) return Qtrue;
    if (FIXNUM_P(a) && FIXNUM_P(b)) return Qfalse;
    if (SYMBOL_P(a) || SYMBOL_P(b)) return Qfalse;
    if (STRING_P(a) && STRING_P(b)) return BOOL(str_eq(a, b));
    VALUE r = funcall(a, id_eq, 1, b);
    CK(r);
    return BOOL(RTEST(r));
}

VALUE rb_eql(VALUE a, VALUE b) {
    if (a == b) return Qtrue;
    if (!HEAP_P(a) || !HEAP_P(b)) return Qfalse;
    if (STRING_P(a) && STRING_P(b)) return BOOL(str_eq(a, b));
    if (FLOAT_P(a) && FLOAT_P(b)) return BOOL(FLOATV(a) == FLOATV(b));
    if (BIGNUM_P(a) && BIGNUM_P(b)) return BOOL(big_cmp(a, b) == 0);
    if (ARRAY_P(a) && ARRAY_P(b)) {
        if (RARY(a)->len != RARY(b)->len) return Qfalse;
        for (long i = 0; i < RARY(a)->len; i++) {
            VALUE r = rb_eql(RARY(a)->ptr[i], RARY(b)->ptr[i]);
            if (r != Qtrue) return r;
        }
        return Qtrue;
    }
    VALUE r = funcall(a, intern("eql?"), 1, b);
    CK(r);
    return BOOL(RTEST(r));
}

// *out = -1/0/1; returns Qtrue, Qnil if not comparable, Qundef on error
VALUE rb_cmp(VALUE a, VALUE b, int *out) {
    if (FIXNUM_P(a) && FIXNUM_P(b)) {
        *out = (FIX2LONG(a) > FIX2LONG(b)) - (FIX2LONG(a) < FIX2LONG(b));
        return Qtrue;
    }
    if (STRING_P(a) && STRING_P(b)) {
        long n = RSTR(a)->len < RSTR(b)->len ? RSTR(a)->len : RSTR(b)->len;
        int c = memcmp(RSTR(a)->ptr, RSTR(b)->ptr, n);
        if (c == 0) c = (RSTR(a)->len > RSTR(b)->len) - (RSTR(a)->len < RSTR(b)->len);
        *out = c < 0 ? -1 : c > 0;
        return Qtrue;
    }
    if (FLOAT_P(a) && FLOAT_P(b)) {
        double x = FLOATV(a), y = FLOATV(b);
        if (isnan(x) || isnan(y)) return Qnil;
        *out = (x > y) - (x < y);
        return Qtrue;
    }
    VALUE r = funcall(a, id_cmp, 1, b);
    CK(r);
    if (r == Qnil) return Qnil;
    if (FIXNUM_P(r)) *out = FIX2LONG(r) < 0 ? -1 : FIX2LONG(r) > 0;
    else if (BIGNUM_P(r)) *out = RBIG(r)->neg ? -1 : 1;
    else if (FLOAT_P(r)) *out = FLOATV(r) < 0 ? -1 : FLOATV(r) > 0;
    else return Qnil;
    return Qtrue;
}

static VALUE cmp_failed(VALUE a, VALUE b) {
    VALUE s = obj_inspect(b);
    if (s == Qundef) return Qundef;
    if (FIXNUM_P(b) || FLOAT_P(b) || b == Qnil || b == Qtrue || b == Qfalse)
        return rb_raise(cArgumentError, "comparison of %s with %s failed", obj_cname(a), str_cz(s));
    return rb_raise(cArgumentError, "comparison of %s with %s failed", obj_cname(a), obj_cname(b));
}

VALUE ary_inspect(VALUE a) {
    VALUE s = str_new("[", 1);
    for (long i = 0; i < RARY(a)->len; i++) {
        if (i) str_cats(s, ", ");
        VALUE e = RARY(a)->ptr[i];
        VALUE x = e == a ? str_cstr("[...]") : obj_inspect(e);
        CK(x);
        str_append(s, x);
    }
    str_cats(s, "]");
    return s;
}

static VALUE join_into(VALUE out, VALUE a, VALUE sep, int depth) {
    if (depth > 100) return rb_raise(cArgumentError, "recursive array join");
    for (long i = 0; i < RARY(a)->len; i++) {
        if (i && sep != Qnil) str_append(out, sep);
        VALUE e = RARY(a)->ptr[i];
        if (ARRAY_P(e)) {
            CK(join_into(out, e, sep, depth + 1));
            continue;
        }
        VALUE x = obj_to_s(e);
        CK(x);
        if (!STRING_P(x)) x = obj_inspect_default(e);
        str_append(out, x);
    }
    return out;
}

VALUE ary_join(VALUE a, VALUE sep) {
    VALUE out = str_new("", 0);
    return join_into(out, a, sep, 0);
}

// --- methods ---
static VALUE a_s_new(NARGS) {
    VALUE a = ary_new();
    RBASIC(a)->klass = self;
    if (argc >= 1) {
        if (ARRAY_P(argv[0]) && argc == 1) return ary_concat(a, argv[0]);
        long n;
        if (!to_long(argv[0], &n)) return Qundef;
        if (n < 0) return rb_raise(cArgumentError, "negative array size");
        for (long i = 0; i < n; i++) {
            VALUE v = argc > 1 ? argv[1] : Qnil;
            if (blk != Qnil) {
                v = yield1(blk, INT2FIX(i));
                CK(v);
            }
            ary_push(a, v);
        }
    } else {
        Method *m = method_lookup(self, id_initialize);
        if (m && m->kind != M_CFUNC) CK(call_method(a, m, id_initialize, argc, argv, blk));
    }
    return a;
}

static VALUE a_s_aref(NARGS) {
    (void)blk;
    VALUE a = ary_from(argc, argv);
    RBASIC(a)->klass = self;
    return a;
}

bool range_bounds(VALUE r, long len, long *beg, long *cnt);

static VALUE a_aref(NARGS) {
    (void)blk;
    long len = RARY(self)->len;
    if (argc == 2) {
        long b, n;
        if (!to_long(argv[0], &b) || !to_long(argv[1], &n)) return Qundef;
        if (b < 0) b += len;
        if (b < 0 || b > len || n < 0) return Qnil;
        if (b + n > len) n = len - b;
        return ary_from(n, RARY(self)->ptr + b);
    }
    VALUE a = argv[0];
    if (FIXNUM_P(a)) return ary_entry(self, FIX2LONG(a));
    if (RANGE_P(a)) {
        long b, n;
        if (!range_bounds(a, len, &b, &n)) return Qnil;
        return ary_from(n, RARY(self)->ptr + b);
    }
    long i;
    if (!to_long(a, &i)) return Qundef;
    return ary_entry(self, i);
}

static VALUE a_aset(NARGS) {
    (void)blk;
    MODIFY(self);
    long len = RARY(self)->len;
    long b, n;
    VALUE v = argv[argc - 1];
    if (argc == 2 && !RANGE_P(argv[0])) {
        long i;
        if (!to_long(argv[0], &i)) return Qundef;
        if (i < 0) i += len;
        if (i < 0) return rb_raise(cIndexError, "index %ld too small for array; minimum: -%ld", FIX2LONG(argv[0]), len);
        ary_store(self, i, v);
        return v;
    }
    if (argc == 3) {
        if (!to_long(argv[0], &b) || !to_long(argv[1], &n)) return Qundef;
        if (b < 0) b += len;
        if (b < 0) return rb_raise(cIndexError, "index out of array");
    } else {
        VALUE r = argv[0];
        long rb = 0, re = 0;
        if (!to_long(RRANGE(r)->beg == Qnil ? INT2FIX(0) : RRANGE(r)->beg, &rb)) return Qundef;
        if (RRANGE(r)->end == Qnil) re = len;
        else if (!to_long(RRANGE(r)->end, &re)) return Qundef;
        if (rb < 0) rb += len;
        if (re < 0) re += len;
        if (!(RBASIC(r)->flags & FL_EXCL) && RRANGE(r)->end != Qnil) re++;
        b = rb;
        n = re - rb;
        if (n < 0) n = 0;
    }
    if (b > len) {
        ary_store(self, b - 1 < 0 ? 0 : b - 1, b - 1 < len ? ary_entry(self, b - 1) : Qnil);
        len = RARY(self)->len;
    }
    if (b + n > len) n = len - b;
    VALUE rep = ARRAY_P(v) ? v : ary_from(1, &v);
    long rn = RARY(rep)->len;
    long nl = len - n + rn;
    VALUE *np = xmalloc((nl ? nl : 1) * sizeof(VALUE));
    memcpy(np, RARY(self)->ptr, b * sizeof(VALUE));
    memcpy(np + b, RARY(rep)->ptr, rn * sizeof(VALUE));
    memcpy(np + b + rn, RARY(self)->ptr + b + n, (len - b - n) * sizeof(VALUE));
    free(RARY(self)->ptr);
    RARY(self)->ptr = np;
    RARY(self)->len = RARY(self)->cap = nl;
    return v;
}

static VALUE a_at(NARGS) {
    UNUSED;
    long i;
    if (!to_long(argv[0], &i)) return Qundef;
    return ary_entry(self, i);
}

static VALUE a_first(NARGS) {
    (void)blk;
    if (!argc) return ary_entry(self, 0);
    long n = FIX2LONG(argv[0]);
    if (n < 0) return rb_raise(cArgumentError, "negative array size");
    if (n > RARY(self)->len) n = RARY(self)->len;
    return ary_from(n, RARY(self)->ptr);
}

static VALUE a_last(NARGS) {
    (void)blk;
    if (!argc) return ary_entry(self, -1);
    long n = FIX2LONG(argv[0]), len = RARY(self)->len;
    if (n > len) n = len;
    return ary_from(n, RARY(self)->ptr + len - n);
}

static VALUE a_push(NARGS) {
    (void)blk;
    MODIFY(self);
    for (int i = 0; i < argc; i++) ary_push(self, argv[i]);
    return self;
}

static VALUE a_pop(NARGS) {
    (void)blk;
    MODIFY(self);
    if (argc) {
        long n = FIX2LONG(argv[0]), len = RARY(self)->len;
        if (n > len) n = len;
        VALUE r = ary_from(n, RARY(self)->ptr + len - n);
        RARY(self)->len -= n;
        return r;
    }
    if (!RARY(self)->len) return Qnil;
    return RARY(self)->ptr[--RARY(self)->len];
}

static VALUE a_shift(NARGS) {
    (void)blk;
    MODIFY(self);
    long len = RARY(self)->len;
    if (argc) {
        long n = FIX2LONG(argv[0]);
        if (n > len) n = len;
        VALUE r = ary_from(n, RARY(self)->ptr);
        memmove(RARY(self)->ptr, RARY(self)->ptr + n, (len - n) * sizeof(VALUE));
        RARY(self)->len -= n;
        return r;
    }
    if (!len) return Qnil;
    VALUE v = RARY(self)->ptr[0];
    memmove(RARY(self)->ptr, RARY(self)->ptr + 1, (len - 1) * sizeof(VALUE));
    RARY(self)->len--;
    return v;
}

static VALUE a_unshift(NARGS) {
    (void)blk;
    MODIFY(self);
    long len = RARY(self)->len;
    ary_reserve(self, len + argc);
    memmove(RARY(self)->ptr + argc, RARY(self)->ptr, len * sizeof(VALUE));
    memcpy(RARY(self)->ptr, argv, argc * sizeof(VALUE));
    RARY(self)->len += argc;
    return self;
}

static VALUE a_insert(NARGS) {
    (void)blk;
    MODIFY(self);
    long i = FIX2LONG(argv[0]), len = RARY(self)->len;
    if (i < 0) i += len + 1;
    if (i < 0) return rb_raise(cIndexError, "index %ld too small for array", FIX2LONG(argv[0]));
    if (i > len) {
        ary_store(self, i - 1, Qnil);
        len = RARY(self)->len;
    }
    int n = argc - 1;
    ary_reserve(self, len + n);
    memmove(RARY(self)->ptr + i + n, RARY(self)->ptr + i, (len - i) * sizeof(VALUE));
    memcpy(RARY(self)->ptr + i, argv + 1, n * sizeof(VALUE));
    RARY(self)->len += n;
    return self;
}

static VALUE a_length(NARGS) { UNUSED; return INT2FIX(RARY(self)->len); }
static VALUE a_empty(NARGS) { UNUSED; return BOOL(RARY(self)->len == 0); }

static VALUE a_eq(NARGS) {
    UNUSED;
    VALUE b = argv[0];
    if (!ARRAY_P(b)) return Qfalse;
    if (RARY(self)->len != RARY(b)->len) return Qfalse;
    for (long i = 0; i < RARY(self)->len && i < RARY(b)->len; i++) {
        VALUE r = rb_equal(RARY(self)->ptr[i], RARY(b)->ptr[i]);
        if (r != Qtrue) return r;
    }
    return Qtrue;
}

static VALUE a_eql(NARGS) {
    UNUSED;
    if (!ARRAY_P(argv[0])) return Qfalse;
    return rb_eql(self, argv[0]);
}

static VALUE a_hash(NARGS) {
    UNUSED;
    return INT2FIX((intptr_t)(obj_hash(self) >> 3));
}

static VALUE a_cmp(NARGS) {
    UNUSED;
    VALUE b = argv[0];
    if (!ARRAY_P(b)) return Qnil;
    for (long i = 0; i < RARY(self)->len && i < RARY(b)->len; i++) {
        int c;
        VALUE r = rb_cmp(RARY(self)->ptr[i], RARY(b)->ptr[i], &c);
        if (r != Qtrue) return r;
        if (c) return INT2FIX(c);
    }
    long x = RARY(self)->len, y = RARY(b)->len;
    return INT2FIX((x > y) - (x < y));
}

static VALUE a_plus(NARGS) {
    UNUSED;
    VALUE b = to_ary(argv[0]);
    CK(b);
    if (b == Qnil) return rb_raise(cTypeError, "no implicit conversion of %s into Array", obj_cname(argv[0]));
    VALUE r = ary_dup(self);
    return ary_concat(r, b);
}

static VALUE a_concat(NARGS) {
    (void)blk;
    MODIFY(self);
    for (int i = 0; i < argc; i++) {
        VALUE b = to_ary(argv[i]);
        CK(b);
        if (b == Qnil) return rb_raise(cTypeError, "no implicit conversion of %s into Array", obj_cname(argv[i]));
        ary_concat(self, b == self ? ary_dup(b) : b);
    }
    return self;
}

// a hash used as a set of elements
static VALUE set_of(VALUE a) {
    VALUE h = hash_new();
    for (long i = 0; i < RARY(a)->len; i++)
        if (hash_aset(h, RARY(a)->ptr[i], Qtrue) == Qundef) return Qundef;
    return h;
}

static bool in_set(VALUE h, VALUE v) {
    VALUE d;
    return hash_lookup(h, v, &d);
}

static VALUE a_minus(NARGS) {
    UNUSED;
    VALUE b = to_ary(argv[0]);
    CK(b);
    VALUE h = set_of(b);
    CK(h);
    VALUE r = ary_new();
    for (long i = 0; i < RARY(self)->len; i++)
        if (!in_set(h, RARY(self)->ptr[i])) ary_push(r, RARY(self)->ptr[i]);
    return r;
}

static VALUE a_and(NARGS) {
    UNUSED;
    VALUE b = to_ary(argv[0]);
    CK(b);
    VALUE h = set_of(b);
    CK(h);
    VALUE seen = hash_new(), r = ary_new();
    for (long i = 0; i < RARY(self)->len; i++) {
        VALUE v = RARY(self)->ptr[i];
        if (in_set(h, v) && !in_set(seen, v)) {
            ary_push(r, v);
            hash_aset(seen, v, Qtrue);
        }
    }
    return r;
}

static VALUE a_or(NARGS) {
    UNUSED;
    VALUE seen = hash_new(), r = ary_new();
    VALUE lists[2] = {self, argv[0]};
    for (int k = 0; k < 2; k++)
        for (long i = 0; i < RARY(lists[k])->len; i++) {
            VALUE v = RARY(lists[k])->ptr[i];
            if (!in_set(seen, v)) {
                ary_push(r, v);
                if (hash_aset(seen, v, Qtrue) == Qundef) return Qundef;
            }
        }
    return r;
}

static VALUE a_times(NARGS) {
    UNUSED;
    if (STRING_P(argv[0])) return ary_join(self, argv[0]);
    long n;
    if (!to_long(argv[0], &n)) return Qundef;
    if (n < 0) return rb_raise(cArgumentError, "negative argument");
    VALUE r = ary_new_cap(RARY(self)->len * n);
    for (long i = 0; i < n; i++) ary_concat(r, self);
    return r;
}

static VALUE a_join(NARGS) {
    (void)blk;
    VALUE sep = argc && argv[0] != Qnil ? argv[0] : Qnil;
    if (sep != Qnil) {
        sep = to_str(sep);
        CK(sep);
    }
    return ary_join(self, sep);
}

static VALUE a_reverse(NARGS) {
    UNUSED;
    long n = RARY(self)->len;
    VALUE r = ary_new_cap(n);
    for (long i = 0; i < n; i++) RARY(r)->ptr[i] = RARY(self)->ptr[n - 1 - i];
    RARY(r)->len = n;
    return r;
}

static VALUE a_reverse_b(NARGS) {
    UNUSED;
    MODIFY(self);
    long n = RARY(self)->len;
    for (long i = 0; i < n / 2; i++) {
        VALUE t = RARY(self)->ptr[i];
        RARY(self)->ptr[i] = RARY(self)->ptr[n - 1 - i];
        RARY(self)->ptr[n - 1 - i] = t;
    }
    return self;
}

static VALUE a_rotate(NARGS) {
    (void)blk;
    long n = RARY(self)->len, k = argc ? FIX2LONG(argv[0]) : 1;
    VALUE r = ary_new_cap(n);
    if (!n) return r;
    k %= n;
    if (k < 0) k += n;
    for (long i = 0; i < n; i++) RARY(r)->ptr[i] = RARY(self)->ptr[(i + k) % n];
    RARY(r)->len = n;
    return r;
}

static VALUE a_rotate_b(NARGS) {
    MODIFY(self);
    VALUE r = a_rotate(self, argc, argv, blk);
    memcpy(RARY(self)->ptr, RARY(r)->ptr, RARY(r)->len * sizeof(VALUE));
    return self;
}

static VALUE a_include(NARGS) {
    UNUSED;
    for (long i = 0; i < RARY(self)->len; i++) {
        VALUE r = rb_equal(RARY(self)->ptr[i], argv[0]);
        CK(r);
        if (r == Qtrue) return Qtrue;
    }
    return Qfalse;
}

static VALUE a_index(NARGS) {
    if (argc == 0 && blk == Qnil) return enum_for(self, "index", 0, 0);
    for (long i = 0; i < RARY(self)->len; i++) {
        VALUE r = argc ? rb_equal(RARY(self)->ptr[i], argv[0]) : yield1(blk, RARY(self)->ptr[i]);
        CK(r);
        if (RTEST(r)) return INT2FIX(i);
    }
    return Qnil;
}

static VALUE a_rindex(NARGS) {
    for (long i = RARY(self)->len - 1; i >= 0; i--) {
        if (i >= RARY(self)->len) continue;
        VALUE r = argc ? rb_equal(RARY(self)->ptr[i], argv[0]) : yield1(blk, RARY(self)->ptr[i]);
        CK(r);
        if (RTEST(r)) return INT2FIX(i);
    }
    return Qnil;
}

static VALUE a_delete(NARGS) {
    MODIFY(self);
    VALUE found = Qnil;
    long j = 0;
    for (long i = 0; i < RARY(self)->len; i++) {
        VALUE e = RARY(self)->ptr[i];
        VALUE r = rb_equal(e, argv[0]);
        CK(r);
        if (r == Qtrue) found = e;
        else RARY(self)->ptr[j++] = e;
    }
    RARY(self)->len = j;
    if (found == Qnil && blk != Qnil) return yield1(blk, argv[0]);
    (void)argc;
    return found;
}

static VALUE a_delete_at(NARGS) {
    UNUSED;
    MODIFY(self);
    long i = FIX2LONG(argv[0]), len = RARY(self)->len;
    if (i < 0) i += len;
    if (i < 0 || i >= len) return Qnil;
    VALUE v = RARY(self)->ptr[i];
    memmove(RARY(self)->ptr + i, RARY(self)->ptr + i + 1, (len - i - 1) * sizeof(VALUE));
    RARY(self)->len--;
    return v;
}

static VALUE a_slice_b(NARGS) {
    MODIFY(self);
    if (argc == 1 && FIXNUM_P(argv[0])) return a_delete_at(self, argc, argv, blk);
    VALUE r = a_aref(self, argc, argv, blk);
    CK(r);
    if (r == Qnil) return Qnil;
    long b, n, len = RARY(self)->len;
    if (argc == 2) {
        b = FIX2LONG(argv[0]);
        if (b < 0) b += len;
    } else {
        range_bounds(argv[0], len, &b, &n);
    }
    n = RARY(r)->len;
    memmove(RARY(self)->ptr + b, RARY(self)->ptr + b + n, (len - b - n) * sizeof(VALUE));
    RARY(self)->len -= n;
    return r;
}

static VALUE a_clear(NARGS) {
    UNUSED;
    MODIFY(self);
    RARY(self)->len = 0;
    return self;
}

static VALUE a_compact(NARGS) {
    UNUSED;
    VALUE r = ary_new();
    for (long i = 0; i < RARY(self)->len; i++)
        if (RARY(self)->ptr[i] != Qnil) ary_push(r, RARY(self)->ptr[i]);
    return r;
}

static VALUE a_compact_b(NARGS) {
    MODIFY(self);
    VALUE r = a_compact(self, argc, argv, blk);
    if (RARY(r)->len == RARY(self)->len) return Qnil;
    RARY(self)->len = 0;
    ary_concat(self, r);
    return self;
}

static VALUE flatten(VALUE out, VALUE a, long depth, int level) {
    if (level > 1000) return rb_raise(cArgumentError, "tried to flatten recursive array");
    for (long i = 0; i < RARY(a)->len; i++) {
        VALUE e = RARY(a)->ptr[i];
        if (ARRAY_P(e) && depth != 0) CK(flatten(out, e, depth - 1, level + 1));
        else ary_push(out, e);
    }
    return out;
}

static VALUE a_flatten(NARGS) {
    (void)blk;
    long d = argc && argv[0] != Qnil ? FIX2LONG(argv[0]) : -1;
    return flatten(ary_new(), self, d, 0);
}

static VALUE a_flatten_b(NARGS) {
    MODIFY(self);
    VALUE r = a_flatten(self, argc, argv, blk);
    CK(r);
    RARY(self)->len = 0;
    ary_concat(self, r);
    return self;
}

static VALUE a_uniq(NARGS) {
    UNUSED;
    VALUE seen = hash_new(), r = ary_new();
    for (long i = 0; i < RARY(self)->len; i++) {
        VALUE v = RARY(self)->ptr[i], key = v;
        if (blk != Qnil) {
            key = yield1(blk, v);
            CK(key);
        }
        if (!in_set(seen, key)) {
            if (hash_aset(seen, key, Qtrue) == Qundef) return Qundef;
            ary_push(r, v);
        }
    }
    return r;
}

static VALUE a_uniq_b(NARGS) {
    MODIFY(self);
    VALUE r = a_uniq(self, argc, argv, blk);
    CK(r);
    if (RARY(r)->len == RARY(self)->len) return Qnil;
    RARY(self)->len = 0;
    ary_concat(self, r);
    return self;
}

// merge sort, so a comparison that raises leaves things consistent
static VALUE sort_blk;
static bool sort_err;

static int sort_cmp(VALUE a, VALUE b) {
    if (sort_err) return 0;
    int c = 0;
    if (sort_blk != Qnil) {
        VALUE args[2] = {a, b};
        VALUE r = yield(sort_blk, 2, args);
        if (r == Qundef) {
            sort_err = true;
            return 0;
        }
        if (FIXNUM_P(r)) return FIX2LONG(r) < 0 ? -1 : FIX2LONG(r) > 0;
        if (FLOAT_P(r)) return FLOATV(r) < 0 ? -1 : FLOATV(r) > 0;
        if (r == Qnil) {
            cmp_failed(a, b);
            sort_err = true;
            return 0;
        }
        return 0;
    }
    VALUE r = rb_cmp(a, b, &c);
    if (r == Qundef) {
        sort_err = true;
        return 0;
    }
    if (r == Qnil) {
        cmp_failed(a, b);
        sort_err = true;
    }
    return c;
}

static void msort(VALUE *v, VALUE *tmp, long n) {
    if (n < 2 || sort_err) return;
    if (n <= 8) {
        for (long i = 1; i < n; i++) {
            VALUE x = v[i];
            long j = i - 1;
            while (j >= 0 && sort_cmp(v[j], x) > 0) {
                v[j + 1] = v[j];
                j--;
            }
            v[j + 1] = x;
        }
        return;
    }
    long m = n / 2;
    msort(v, tmp, m);
    msort(v + m, tmp, n - m);
    long i = 0, j = m, k = 0;
    while (i < m && j < n) tmp[k++] = sort_cmp(v[j], v[i]) < 0 ? v[j++] : v[i++];
    while (i < m) tmp[k++] = v[i++];
    while (j < n) tmp[k++] = v[j++];
    memcpy(v, tmp, n * sizeof(VALUE));
}

VALUE ary_sort_bang(VALUE a, VALUE blk) {
    long n = RARY(a)->len;
    VALUE work = ary_dup(a);
    VALUE tmpa = ary_new_cap(n);
    VALUE saved_blk = sort_blk;
    bool saved_err = sort_err;
    sort_blk = blk;
    sort_err = false;
    msort(RARY(work)->ptr, RARY(tmpa)->ptr, n);
    bool err = sort_err;
    sort_blk = saved_blk;
    sort_err = saved_err;
    GC_GUARD(work);
    GC_GUARD(tmpa);
    if (err) return Qundef;
    memcpy(RARY(a)->ptr, RARY(work)->ptr, n * sizeof(VALUE));
    return a;
}

static VALUE a_sort(NARGS) {
    UNUSED;
    VALUE r = ary_dup(self);
    return ary_sort_bang(r, blk);
}

static VALUE a_sort_b(NARGS) {
    UNUSED;
    MODIFY(self);
    return ary_sort_bang(self, blk);
}

static VALUE a_to_a(NARGS) {
    UNUSED;
    if (class_of(self) != cArray) return ary_dup(self);
    return self;
}
static VALUE a_inspect(NARGS) { UNUSED; return ary_inspect(self); }

static VALUE a_replace(NARGS) {
    UNUSED;
    MODIFY(self);
    VALUE b = to_ary(argv[0]);
    CK(b);
    b = ary_dup(b);
    RARY(self)->len = 0;
    ary_concat(self, b);
    return self;
}

static VALUE a_fill(NARGS) {
    MODIFY(self);
    if (blk != Qnil) {
        for (long i = 0; i < RARY(self)->len; i++) {
            VALUE v = yield1(blk, INT2FIX(i));
            CK(v);
            RARY(self)->ptr[i] = v;
        }
        return self;
    }
    long start = argc > 1 && argv[1] != Qnil ? FIX2LONG(argv[1]) : 0;
    long len = RARY(self)->len;
    if (start < 0) start += len;
    long n = argc > 2 ? FIX2LONG(argv[2]) : len - start;
    for (long i = start; i < start + n; i++) ary_store(self, i, argv[0]);
    return self;
}

static VALUE a_values_at(NARGS) {
    (void)blk;
    VALUE r = ary_new();
    for (int i = 0; i < argc; i++) ary_push(r, ary_entry(self, FIX2LONG(argv[i])));
    return r;
}

static VALUE a_assoc(NARGS) {
    UNUSED;
    for (long i = 0; i < RARY(self)->len; i++) {
        VALUE e = RARY(self)->ptr[i];
        if (ARRAY_P(e) && RARY(e)->len > 0) {
            VALUE r = rb_equal(RARY(e)->ptr[0], argv[0]);
            CK(r);
            if (r == Qtrue) return e;
        }
    }
    return Qnil;
}

static VALUE a_transpose(NARGS) {
    UNUSED;
    long n = RARY(self)->len;
    VALUE r = ary_new();
    if (!n) return r;
    long m = RARY(RARY(self)->ptr[0])->len;
    for (long j = 0; j < m; j++) {
        VALUE row = ary_new();
        for (long i = 0; i < n; i++) {
            VALUE e = RARY(self)->ptr[i];
            if (!ARRAY_P(e) || RARY(e)->len != m)
                return rb_raise(cIndexError, "element size differs (%ld should be %ld)", ARRAY_P(e) ? RARY(e)->len : 0, m);
            ary_push(row, RARY(e)->ptr[j]);
        }
        ary_push(r, row);
    }
    return r;
}

static VALUE a_product(NARGS) {
    (void)blk;
    VALUE r = ary_new();
    for (long i = 0; i < RARY(self)->len; i++) ary_push(r, ary_from(1, RARY(self)->ptr + i));
    for (int k = 0; k < argc; k++) {
        VALUE nr = ary_new(), b = argv[k];
        for (long i = 0; i < RARY(r)->len; i++)
            for (long j = 0; j < RARY(b)->len; j++) {
                VALUE t = ary_dup(RARY(r)->ptr[i]);
                ary_push(t, RARY(b)->ptr[j]);
                ary_push(nr, t);
            }
        r = nr;
    }
    return r;
}

static uint64_t rng_state = 88172645463325252ULL;
uint64_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}
void rng_seed(uint64_t s) { rng_state = s ? s : 88172645463325252ULL; }

static VALUE a_shuffle(NARGS) {
    UNUSED;
    VALUE r = ary_dup(self);
    long n = RARY(r)->len;
    for (long i = n - 1; i > 0; i--) {
        long j = rng_next() % (i + 1);
        VALUE t = RARY(r)->ptr[i];
        RARY(r)->ptr[i] = RARY(r)->ptr[j];
        RARY(r)->ptr[j] = t;
    }
    return r;
}

static VALUE a_shuffle_b(NARGS) {
    MODIFY(self);
    VALUE r = a_shuffle(self, argc, argv, blk);
    memcpy(RARY(self)->ptr, RARY(r)->ptr, RARY(r)->len * sizeof(VALUE));
    return self;
}

static VALUE a_sample(NARGS) {
    (void)blk;
    long n = RARY(self)->len;
    if (!argc) return n ? RARY(self)->ptr[rng_next() % n] : Qnil;
    VALUE s = a_shuffle(self, 0, 0, Qnil);
    long k = FIX2LONG(argv[0]);
    if (k < n) RARY(s)->len = k;
    return s;
}

static VALUE a_dig(NARGS) {
    (void)blk;
    VALUE v = a_aref(self, 1, argv, Qnil);
    CK(v);
    if (argc == 1 || v == Qnil) return v;
    return funcallv(v, intern("dig"), argc - 1, argv + 1, Qnil);
}

static VALUE a_frozen_dup(NARGS) { UNUSED; return ary_dup(self); }

static VALUE a_pack(NARGS) {
    UNUSED;
    const char *f = str_cz(argv[0]);
    VALUE out = str_new("", 0);
    if (!strcmp(f, "U*")) {
        for (long i = 0; i < RARY(self)->len; i++) {
            VALUE c = funcall(RARY(self)->ptr[i], intern("chr"), 1, str_cstr("UTF-8"));
            CK(c);
            str_append(out, c);
        }
        return out;
    }
    if (!strcmp(f, "C*") || !strcmp(f, "c*")) {
        for (long i = 0; i < RARY(self)->len; i++) {
            char c = (char)FIX2LONG(RARY(self)->ptr[i]);
            str_cat(out, &c, 1);
        }
        return out;
    }
    return rb_raise(cNotImplementedError, "pack format %s", f);
}

void init_array(void) {
    cArray = class_new(cObject, "Array", 0);
    CX(cArray)->itype = T_ARRAY;
    include_module(cArray, mEnumerable);
    gc_register(&cArray);
    gc_register(&sort_blk);
    sort_blk = Qnil;
    VALUE c = cArray;
    defs(c, "new", a_s_new, 0, 2);
    defs(c, "[]", a_s_aref, 0, -1);
    defm(c, "[]", a_aref, 1, 2);
    defm(c, "slice", a_aref, 1, 2);
    defm(c, "[]=", a_aset, 2, 3);
    defm(c, "at", a_at, 1, 1);
    defm(c, "first", a_first, 0, 1);
    defm(c, "last", a_last, 0, 1);
    defm(c, "push", a_push, 0, -1);
    defm(c, "append", a_push, 0, -1);
    defm(c, "<<", a_push, 1, 1);
    defm(c, "pop", a_pop, 0, 1);
    defm(c, "shift", a_shift, 0, 1);
    defm(c, "unshift", a_unshift, 0, -1);
    defm(c, "prepend", a_unshift, 0, -1);
    defm(c, "insert", a_insert, 1, -1);
    defm(c, "length", a_length, 0, 0);
    defm(c, "size", a_length, 0, 0);
    defm(c, "empty?", a_empty, 0, 0);
    defm(c, "==", a_eq, 1, 1);
    defm(c, "eql?", a_eql, 1, 1);
    defm(c, "hash", a_hash, 0, 0);
    defm(c, "<=>", a_cmp, 1, 1);
    defm(c, "+", a_plus, 1, 1);
    defm(c, "-", a_minus, 1, 1);
    defm(c, "difference", a_minus, 1, 1);
    defm(c, "&", a_and, 1, 1);
    defm(c, "intersection", a_and, 1, 1);
    defm(c, "|", a_or, 1, 1);
    defm(c, "union", a_or, 1, 1);
    defm(c, "*", a_times, 1, 1);
    defm(c, "concat", a_concat, 0, -1);
    defm(c, "join", a_join, 0, 1);
    defm(c, "reverse", a_reverse, 0, 0);
    defm(c, "reverse!", a_reverse_b, 0, 0);
    defm(c, "rotate", a_rotate, 0, 1);
    defm(c, "rotate!", a_rotate_b, 0, 1);
    defm(c, "include?", a_include, 1, 1);
    defm(c, "member?", a_include, 1, 1);
    defm(c, "index", a_index, 0, 1);
    defm(c, "find_index", a_index, 0, 1);
    defm(c, "rindex", a_rindex, 0, 1);
    defm(c, "delete", a_delete, 1, 1);
    defm(c, "delete_at", a_delete_at, 1, 1);
    defm(c, "slice!", a_slice_b, 1, 2);
    defm(c, "clear", a_clear, 0, 0);
    defm(c, "compact", a_compact, 0, 0);
    defm(c, "compact!", a_compact_b, 0, 0);
    defm(c, "flatten", a_flatten, 0, 1);
    defm(c, "flatten!", a_flatten_b, 0, 1);
    defm(c, "uniq", a_uniq, 0, 0);
    defm(c, "uniq!", a_uniq_b, 0, 0);
    defm(c, "sort", a_sort, 0, 0);
    defm(c, "sort!", a_sort_b, 0, 0);
    defm(c, "to_a", a_to_a, 0, 0);
    defm(c, "entries", a_to_a, 0, 0);
    defm(c, "to_ary", a_to_a, 0, 0);
    defm(c, "inspect", a_inspect, 0, 0);
    defm(c, "to_s", a_inspect, 0, 0);
    defm(c, "replace", a_replace, 1, 1);
    defm(c, "fill", a_fill, 0, 3);
    defm(c, "values_at", a_values_at, 0, -1);
    defm(c, "assoc", a_assoc, 1, 1);
    defm(c, "transpose", a_transpose, 0, 0);
    defm(c, "product", a_product, 0, -1);
    defm(c, "shuffle", a_shuffle, 0, 1);
    defm(c, "shuffle!", a_shuffle_b, 0, 1);
    defm(c, "sample", a_sample, 0, 2);
    defm(c, "dig", a_dig, 1, -1);
    defm(c, "pack", a_pack, 1, 1);
    (void)a_frozen_dup;
}
