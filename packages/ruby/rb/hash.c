// Hash: insertion ordered, with an open addressing index over the entries.
// A deleted entry keeps its slot (key Qundef) until the table is compacted.
#include "ruby.h"

#define NARGS VALUE self, int argc, VALUE *argv, VALUE blk
#define UNUSED (void)argc, (void)argv, (void)blk

static uint64_t hmix(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

// Errors from a user's #hash leave UNWINDING set; callers check it.
uint64_t obj_hash(VALUE v) {
    if (!HEAP_P(v)) return hmix(v);
    switch (TYPE_OF(v)) {
    case T_STRING: return str_hash(v);
    case T_FLOAT:
    case T_BIGNUM: return num_hash(v);
    case T_ARRAY: {
        uint64_t h = 0x9e3779b97f4a7c15ULL + RARY(v)->len;
        for (long i = 0; i < RARY(v)->len; i++) {
            VALUE e = RARY(v)->ptr[i];
            h = hmix(h ^ (e == v ? 7 : obj_hash(e)));
            if (UNWINDING) return 0;
        }
        return h;
    }
    case T_HASH: {
        uint64_t h = 0x51ed27ULL;
        HTab *t = RHASH(v)->t;
        for (long i = 0; i < t->len; i++)
            if (t->e[i].k != Qundef) h += hmix(t->e[i].h ^ (t->e[i].v == v ? 7 : obj_hash(t->e[i].v)));
        return h;
    }
    case T_RANGE:
        return hmix(obj_hash(RRANGE(v)->beg) * 31 + obj_hash(RRANGE(v)->end) + (RBASIC(v)->flags & FL_EXCL));
    }
    Method *m = method_lookup(class_of(v), id_hash);
    if (!m || (m->kind == M_CFUNC && m->owner == mKernel)) return hmix(v);
    VALUE r = call_method(v, m, id_hash, 0, 0, Qnil);
    if (r == Qundef) return 0;
    if (FIXNUM_P(r)) return hmix((uint64_t)FIX2LONG(r));
    if (BIGNUM_P(r)) return num_hash(r);
    return hmix(r);
}

static HTab *htab_new(void) {
    HTab *t = xcalloc(1, sizeof(HTab));
    return t;
}

void htab_free(HTab *t) {
    if (!t) return;
    free(t->e);
    free(t->idx);
    free(t);
}

void htab_mark(HTab *t) {
    if (!t) return;
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) {
            gc_mark_value(t->e[i].k);
            gc_mark_value(t->e[i].v);
        }
}

static void reindex(HTab *t) {
    long need = 8;
    while (need < t->cap * 2) need *= 2;
    if (need != t->icap) {
        free(t->idx);
        t->idx = xmalloc(need * sizeof(int32_t));
        t->icap = need;
    }
    memset(t->idx, 0xff, t->icap * sizeof(int32_t));
    for (long i = 0; i < t->len; i++) {
        if (t->e[i].k == Qundef) continue;
        long j = t->e[i].h & (t->icap - 1);
        while (t->idx[j] >= 0) j = (j + 1) & (t->icap - 1);
        t->idx[j] = (int32_t)i;
    }
}

static void compact(HTab *t) {
    long j = 0;
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) t->e[j++] = t->e[i];
    t->len = j;
}

static bool key_eq(HTab *t, VALUE a, VALUE b) {
    if (a == b) return true;
    if (t->ident) return false;
    VALUE r = rb_eql(a, b);
    return r == Qtrue;
}

static long find(HTab *t, VALUE k, uint64_t h) {
    if (!t->icap) return -1;
    long j = h & (t->icap - 1);
    while (t->idx[j] >= 0) {
        HEnt *e = &t->e[t->idx[j]];
        if (e->k != Qundef && e->h == h) {
            if (key_eq(t, e->k, k)) return t->idx[j];
            if (UNWINDING) return -1;
        }
        j = (j + 1) & (t->icap - 1);
    }
    return -1;
}

static uint64_t key_hash(HTab *t, VALUE k) { return t->ident ? hmix(k) : obj_hash(k); }

VALUE hash_new(void) {
    VALUE h = obj_alloc(T_HASH, cHash);
    RHASH(h)->t = htab_new();
    RHASH(h)->ifnone = Qnil;
    RHASH(h)->defproc = Qnil;
    return h;
}

bool hash_lookup(VALUE h, VALUE k, VALUE *v) {
    HTab *t = RHASH(h)->t;
    if (!t->count) return false;
    uint64_t hv = key_hash(t, k);
    if (UNWINDING) return false;
    long i = find(t, k, hv);
    if (i < 0) return false;
    *v = t->e[i].v;
    return true;
}

static VALUE hash_default(VALUE h, VALUE k) {
    if (RHASH(h)->defproc != Qnil) {
        VALUE args[2] = {h, k};
        return funcallv(RHASH(h)->defproc, id_call, 2, args, Qnil);
    }
    return RHASH(h)->ifnone;
}

VALUE hash_aref(VALUE h, VALUE k) {
    VALUE v;
    if (hash_lookup(h, k, &v)) return v;
    if (UNWINDING) return Qundef;
    if (class_of(h) != cHash) {
        Method *m = method_lookup(class_of(h), intern("default"));
        if (m && m->kind != M_CFUNC) return call_method(h, m, intern("default"), 1, &k, Qnil);
    }
    return hash_default(h, k);
}

static VALUE hash_frozen_check(VALUE h) {
    if (RBASIC(h)->flags & FL_FROZEN) {
        VALUE s = hash_inspect(h);
        return rb_raise(cFrozenError, "can't modify frozen Hash: %s", s == Qundef ? "" : str_cz(s));
    }
    return Qnil;
}
#define MODIFY(h) CK(hash_frozen_check(h))

VALUE hash_aset(VALUE h, VALUE k, VALUE v) {
    HTab *t = RHASH(h)->t;
    uint64_t hv = key_hash(t, k);
    if (UNWINDING) return Qundef;
    long i = find(t, k, hv);
    if (UNWINDING) return Qundef;
    if (i >= 0) {
        t->e[i].v = v;
        return v;
    }
    if (STRING_P(k) && !t->ident && !(RBASIC(k)->flags & FL_FROZEN)) {
        k = str_dup(k);
        RBASIC(k)->flags |= FL_FROZEN;
    }
    if (t->len == t->cap) {
        if (t->count < t->len / 2) compact(t);
        else {
            t->cap = t->cap ? t->cap * 2 : 4;
            t->e = xrealloc(t->e, t->cap * sizeof(HEnt));
        }
        reindex(t);
    }
    t->e[t->len] = (HEnt){k, v, hv};
    long j = hv & (t->icap - 1);
    while (t->idx[j] >= 0) j = (j + 1) & (t->icap - 1);
    t->idx[j] = (int32_t)t->len;
    t->len++;
    t->count++;
    return v;
}

// Returns the value, or Qundef with UNWINDING clear if it wasn't there.
VALUE hash_delete(VALUE h, VALUE k) {
    HTab *t = RHASH(h)->t;
    if (!t->count) return Qundef;
    uint64_t hv = key_hash(t, k);
    if (UNWINDING) return Qundef;
    long i = find(t, k, hv);
    if (i < 0) return Qundef;
    VALUE v = t->e[i].v;
    t->e[i].k = Qundef;
    t->e[i].v = Qnil;
    t->count--;
    if (!t->count) {
        t->len = 0;
        reindex(t);
    }
    return v;
}

static void hash_clear(VALUE h) {
    HTab *t = RHASH(h)->t;
    t->len = t->count = 0;
    if (t->icap) memset(t->idx, 0xff, t->icap * sizeof(int32_t));
}

static bool simple_sym_key(ID id) {
    const char *s = id_name(id);
    long n = id_len(id);
    if (!n) return false;
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_' || (unsigned char)s[0] >= 0x80)) return false;
    for (long i = 1; i < n; i++) {
        unsigned char c = s[i];
        if (isalnum(c) || c == '_' || c >= 0x80) continue;
        if ((c == '?' || c == '!') && i == n - 1) continue;
        return false;
    }
    return true;
}

static int inspect_depth;

VALUE hash_inspect(VALUE h) {
    HTab *t = RHASH(h)->t;
    if (!t->count) return str_cstr("{}");
    if (inspect_depth > 64) return str_cstr("{...}");
    VALUE s = str_new("{", 1);
    bool first = true;
    inspect_depth++;
    for (long i = 0; i < t->len; i++) {
        if (t->e[i].k == Qundef) continue;
        if (!first) str_cats(s, ", ");
        first = false;
        VALUE k = t->e[i].k, v = t->e[i].v;
        if (SYMBOL_P(k)) {
            ID id = SYM2ID(k);
            if (simple_sym_key(id)) {
                str_cat(s, id_name(id), id_len(id));
            } else {
                VALUE q = str_inspect(str_new(id_name(id), id_len(id)));
                str_append(s, q);
            }
            str_cats(s, ": ");
        } else {
            VALUE ks = k == h ? str_cstr("{...}") : obj_inspect(k);
            if (ks == Qundef) {
                inspect_depth--;
                return Qundef;
            }
            str_append(s, ks);
            str_cats(s, " => ");
        }
        VALUE vs = v == h ? str_cstr("{...}") : obj_inspect(v);
        if (vs == Qundef) {
            inspect_depth--;
            return Qundef;
        }
        str_append(s, vs);
    }
    inspect_depth--;
    str_cats(s, "}");
    return s;
}

static VALUE to_hash(VALUE v) {
    if (HASH_P(v)) return v;
    if (HEAP_P(v) && respond_to(v, intern("to_hash"), true)) {
        VALUE r = funcall(v, intern("to_hash"), 0);
        CK(r);
        if (HASH_P(r)) return r;
    }
    return rb_raise(cTypeError, "no implicit conversion of %s into Hash", obj_cname(v));
}

// --- methods ---
static VALUE h_s_new(NARGS) {
    VALUE h = hash_new();
    RBASIC(h)->klass = self;
    int n = argc;
    if (n && HASH_P(argv[n - 1]) && n > 0) {
        VALUE cap;
        if (hash_lookup(argv[n - 1], SYM("capacity"), &cap)) n--;
    }
    if (blk != Qnil) {
        if (n) return arity_error(n, 0, 0);
        RHASH(h)->defproc = blk;
    } else if (n) {
        if (n > 1) return arity_error(n, 0, 1);
        RHASH(h)->ifnone = argv[0];
    }
    Method *m = method_lookup(self, id_initialize);
    if (m && m->kind != M_CFUNC) CK(call_method(h, m, id_initialize, argc, argv, blk));
    return h;
}

static VALUE h_s_aref(NARGS) {
    (void)blk;
    VALUE h = hash_new();
    RBASIC(h)->klass = self;
    if (argc == 1 && HASH_P(argv[0])) {
        HTab *t = RHASH(argv[0])->t;
        for (long i = 0; i < t->len; i++)
            if (t->e[i].k != Qundef) hash_aset(h, t->e[i].k, t->e[i].v);
        return h;
    }
    if (argc == 1 && ARRAY_P(argv[0])) {
        VALUE a = argv[0];
        for (long i = 0; i < RARY(a)->len; i++) {
            VALUE p = RARY(a)->ptr[i];
            if (!ARRAY_P(p) || RARY(p)->len < 1 || RARY(p)->len > 2)
                return rb_raise(cArgumentError, "wrong element type %s at %ld (expected array)", obj_cname(p), i);
            CK(hash_aset(h, RARY(p)->ptr[0], ary_entry(p, 1)));
        }
        return h;
    }
    if (argc % 2) return rb_raise(cArgumentError, "odd number of arguments for Hash");
    for (int i = 0; i < argc; i += 2) CK(hash_aset(h, argv[i], argv[i + 1]));
    return h;
}

static VALUE h_aref(NARGS) { UNUSED; return hash_aref(self, argv[0]); }

static VALUE h_aset(NARGS) {
    UNUSED;
    MODIFY(self);
    return hash_aset(self, argv[0], argv[1]);
}

static VALUE h_fetch(NARGS) {
    VALUE v;
    if (hash_lookup(self, argv[0], &v)) return v;
    if (UNWINDING) return Qundef;
    if (blk != Qnil) return yield1(blk, argv[0]);
    if (argc > 1) return argv[1];
    VALUE ks = obj_inspect(argv[0]);
    CK(ks);
    VALUE e = exc_new(cKeyError, "key not found: %s", str_cz(ks));
    ivar_set(e, intern("@receiver"), self);
    ivar_set(e, intern("@key"), argv[0]);
    return raise_exc(e);
}

static VALUE h_key_p(NARGS) {
    UNUSED;
    VALUE v;
    if (hash_lookup(self, argv[0], &v)) return Qtrue;
    return UNWINDING ? Qundef : Qfalse;
}

static VALUE h_value_p(NARGS) {
    UNUSED;
    HTab *t = RHASH(self)->t;
    for (long i = 0; i < t->len; i++) {
        if (t->e[i].k == Qundef) continue;
        VALUE r = rb_equal(t->e[i].v, argv[0]);
        CK(r);
        if (r == Qtrue) return Qtrue;
    }
    return Qfalse;
}

static VALUE h_key(NARGS) {
    UNUSED;
    HTab *t = RHASH(self)->t;
    for (long i = 0; i < t->len; i++) {
        if (t->e[i].k == Qundef) continue;
        VALUE r = rb_equal(t->e[i].v, argv[0]);
        CK(r);
        if (r == Qtrue) return t->e[i].k;
    }
    return Qnil;
}

static VALUE h_delete(NARGS) {
    (void)argc;
    MODIFY(self);
    VALUE v = hash_delete(self, argv[0]);
    if (v != Qundef) return v;
    if (UNWINDING) return Qundef;
    if (blk != Qnil) return yield1(blk, argv[0]);
    return Qnil;
}

static VALUE h_size(NARGS) { UNUSED; return INT2FIX(RHASH(self)->t->count); }
static VALUE h_empty(NARGS) { UNUSED; return BOOL(RHASH(self)->t->count == 0); }

static VALUE h_keys(NARGS) {
    UNUSED;
    HTab *t = RHASH(self)->t;
    VALUE a = ary_new_cap(t->count);
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) ary_push(a, t->e[i].k);
    return a;
}

static VALUE h_values(NARGS) {
    UNUSED;
    HTab *t = RHASH(self)->t;
    VALUE a = ary_new_cap(t->count);
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) ary_push(a, t->e[i].v);
    return a;
}

static VALUE h_to_a(NARGS) {
    UNUSED;
    HTab *t = RHASH(self)->t;
    VALUE a = ary_new_cap(t->count);
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) ary_push(a, ary_new2(t->e[i].k, t->e[i].v));
    return a;
}

static VALUE h_inspect(NARGS) { UNUSED; return hash_inspect(self); }

static VALUE h_to_h(NARGS) {
    UNUSED;
    if (class_of(self) == cHash) return self;
    VALUE h = hash_new();
    HTab *t = RHASH(self)->t;
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) hash_aset(h, t->e[i].k, t->e[i].v);
    return h;
}

static VALUE h_eq(NARGS) {
    UNUSED;
    VALUE o = argv[0];
    if (o == self) return Qtrue;
    if (!HASH_P(o)) return Qfalse;
    if (RHASH(o)->t->count != RHASH(self)->t->count) return Qfalse;
    HTab *t = RHASH(self)->t;
    for (long i = 0; i < t->len; i++) {
        if (t->e[i].k == Qundef) continue;
        VALUE v;
        if (!hash_lookup(o, t->e[i].k, &v)) return UNWINDING ? Qundef : Qfalse;
        VALUE r = rb_equal(t->e[i].v, v);
        if (r != Qtrue) return r;
    }
    return Qtrue;
}

static VALUE h_hash(NARGS) { UNUSED; return INT2FIX((intptr_t)(obj_hash(self) >> 3)); }

static VALUE h_default(NARGS) {
    (void)blk;
    if (argc && RHASH(self)->defproc != Qnil) return hash_default(self, argv[0]);
    return RHASH(self)->ifnone;
}

static VALUE h_set_default(NARGS) {
    UNUSED;
    MODIFY(self);
    RHASH(self)->ifnone = argv[0];
    RHASH(self)->defproc = Qnil;
    return argv[0];
}

static VALUE h_default_proc(NARGS) { UNUSED; return RHASH(self)->defproc; }

static VALUE h_set_default_proc(NARGS) {
    UNUSED;
    MODIFY(self);
    RHASH(self)->defproc = argv[0];
    if (argv[0] != Qnil) RHASH(self)->ifnone = Qnil;
    return argv[0];
}

static VALUE merge_into(VALUE h, VALUE o, VALUE blk) {
    o = to_hash(o);
    CK(o);
    HTab *t = RHASH(o)->t;
    for (long i = 0; i < t->len; i++) {
        if (t->e[i].k == Qundef) continue;
        VALUE k = t->e[i].k, v = t->e[i].v, old;
        if (blk != Qnil && hash_lookup(h, k, &old)) {
            VALUE args[3] = {k, old, v};
            v = yield(blk, 3, args);
            CK(v);
        }
        if (UNWINDING) return Qundef;
        CK(hash_aset(h, k, v));
        t = RHASH(o)->t;
    }
    return h;
}

static VALUE h_update(NARGS) {
    MODIFY(self);
    for (int i = 0; i < argc; i++) CK(merge_into(self, argv[i], blk));
    return self;
}

static VALUE h_merge(NARGS) {
    VALUE h = funcall(self, intern("dup"), 0);
    CK(h);
    RBASIC(h)->flags &= ~FL_FROZEN;
    for (int i = 0; i < argc; i++) CK(merge_into(h, argv[i], blk));
    return h;
}

static VALUE h_clear(NARGS) {
    UNUSED;
    MODIFY(self);
    hash_clear(self);
    return self;
}

static VALUE h_replace(NARGS) {
    UNUSED;
    MODIFY(self);
    VALUE o = to_hash(argv[0]);
    CK(o);
    if (o == self) return self;
    hash_clear(self);
    RHASH(self)->ifnone = RHASH(o)->ifnone;
    RHASH(self)->defproc = RHASH(o)->defproc;
    return merge_into(self, o, Qnil);
}

static VALUE h_invert(NARGS) {
    UNUSED;
    VALUE h = hash_new();
    HTab *t = RHASH(self)->t;
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) CK(hash_aset(h, t->e[i].v, t->e[i].k));
    return h;
}

static VALUE h_compare_by_identity(NARGS) {
    UNUSED;
    MODIFY(self);
    HTab *t = RHASH(self)->t;
    t->ident = true;
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) t->e[i].h = hmix(t->e[i].k);
    reindex(t);
    return self;
}

static VALUE h_identity_p(NARGS) { UNUSED; return BOOL(RHASH(self)->t->ident); }

static VALUE h_values_at(NARGS) {
    (void)blk;
    VALUE a = ary_new();
    for (int i = 0; i < argc; i++) {
        VALUE v = hash_aref(self, argv[i]);
        CK(v);
        ary_push(a, v);
    }
    return a;
}

static VALUE h_fetch_values(NARGS) {
    VALUE a = ary_new();
    for (int i = 0; i < argc; i++) {
        VALUE v = h_fetch(self, 1, argv + i, blk);
        CK(v);
        ary_push(a, v);
    }
    return a;
}

static VALUE h_dig(NARGS) {
    (void)blk;
    VALUE v = hash_aref(self, argv[0]);
    CK(v);
    if (argc == 1 || v == Qnil) return v;
    return funcallv(v, intern("dig"), argc - 1, argv + 1, Qnil);
}

static VALUE h_shift(NARGS) {
    UNUSED;
    MODIFY(self);
    HTab *t = RHASH(self)->t;
    for (long i = 0; i < t->len; i++)
        if (t->e[i].k != Qundef) {
            VALUE r = ary_new2(t->e[i].k, t->e[i].v);
            hash_delete(self, t->e[i].k);
            return r;
        }
    return Qnil;
}

static VALUE h_first(NARGS) {
    (void)blk;
    HTab *t = RHASH(self)->t;
    long n = argc ? FIX2LONG(argv[0]) : 1;
    VALUE a = ary_new();
    for (long i = 0; i < t->len && RARY(a)->len < n; i++)
        if (t->e[i].k != Qundef) ary_push(a, ary_new2(t->e[i].k, t->e[i].v));
    if (!argc) return ary_entry(a, 0);
    return a;
}

static VALUE h_slice(NARGS) {
    (void)blk;
    VALUE h = hash_new();
    for (int i = 0; i < argc; i++) {
        VALUE v;
        if (hash_lookup(self, argv[i], &v)) hash_aset(h, argv[i], v);
        if (UNWINDING) return Qundef;
    }
    return h;
}

static VALUE h_except(NARGS) {
    (void)blk;
    VALUE h = h_to_a(self, 0, 0, Qnil);
    VALUE r = hash_new();
    for (long i = 0; i < RARY(h)->len; i++) {
        VALUE p = RARY(h)->ptr[i];
        hash_aset(r, RARY(p)->ptr[0], RARY(p)->ptr[1]);
    }
    for (int i = 0; i < argc; i++) {
        hash_delete(r, argv[i]);
        if (UNWINDING) return Qundef;
    }
    return r;
}

static VALUE h_assoc(NARGS) {
    UNUSED;
    VALUE v;
    if (hash_lookup(self, argv[0], &v)) return ary_new2(argv[0], v);
    return UNWINDING ? Qundef : Qnil;
}

static VALUE h_rehash(NARGS) {
    UNUSED;
    HTab *t = RHASH(self)->t;
    VALUE pairs = h_to_a(self, 0, 0, Qnil);
    hash_clear(self);
    (void)t;
    for (long i = 0; i < RARY(pairs)->len; i++) {
        VALUE p = RARY(pairs)->ptr[i];
        CK(hash_aset(self, RARY(p)->ptr[0], RARY(p)->ptr[1]));
    }
    return self;
}

static VALUE h_to_proc(NARGS) {
    UNUSED;
    return funcall(self, intern("method"), 1, SYM("[]"));
}

void init_hash(void) {
    cHash = class_new(cObject, "Hash", 0);
    CX(cHash)->itype = T_HASH;
    include_module(cHash, mEnumerable);
    VALUE c = cHash;
    defs(c, "new", h_s_new, 0, -1);
    defs(c, "[]", h_s_aref, 0, -1);
    defm(c, "[]", h_aref, 1, 1);
    defm(c, "[]=", h_aset, 2, 2);
    defm(c, "store", h_aset, 2, 2);
    defm(c, "fetch", h_fetch, 1, 2);
    defm(c, "key?", h_key_p, 1, 1);
    defm(c, "has_key?", h_key_p, 1, 1);
    defm(c, "include?", h_key_p, 1, 1);
    defm(c, "member?", h_key_p, 1, 1);
    defm(c, "value?", h_value_p, 1, 1);
    defm(c, "has_value?", h_value_p, 1, 1);
    defm(c, "key", h_key, 1, 1);
    defm(c, "delete", h_delete, 1, 1);
    defm(c, "size", h_size, 0, 0);
    defm(c, "length", h_size, 0, 0);
    defm(c, "empty?", h_empty, 0, 0);
    defm(c, "keys", h_keys, 0, 0);
    defm(c, "values", h_values, 0, 0);
    defm(c, "to_a", h_to_a, 0, 0);
    defm(c, "entries", h_to_a, 0, 0);
    defm(c, "inspect", h_inspect, 0, 0);
    defm(c, "to_s", h_inspect, 0, 0);
    defm(c, "to_hash", h_to_h, 0, 0);
    defm(c, "__to_h", h_to_h, 0, 0);
    defm(c, "==", h_eq, 1, 1);
    defm(c, "eql?", h_eq, 1, 1);
    defm(c, "hash", h_hash, 0, 0);
    defm(c, "default", h_default, 0, 1);
    defm(c, "default=", h_set_default, 1, 1);
    defm(c, "default_proc", h_default_proc, 0, 0);
    defm(c, "default_proc=", h_set_default_proc, 1, 1);
    defm(c, "merge", h_merge, 0, -1);
    defm(c, "merge!", h_update, 0, -1);
    defm(c, "update", h_update, 0, -1);
    defm(c, "clear", h_clear, 0, 0);
    defm(c, "replace", h_replace, 1, 1);
    defm(c, "invert", h_invert, 0, 0);
    defm(c, "compare_by_identity", h_compare_by_identity, 0, 0);
    defm(c, "compare_by_identity?", h_identity_p, 0, 0);
    defm(c, "values_at", h_values_at, 0, -1);
    defm(c, "fetch_values", h_fetch_values, 0, -1);
    defm(c, "dig", h_dig, 1, -1);
    defm(c, "shift", h_shift, 0, 0);
    defm(c, "__first", h_first, 0, 1);
    defm(c, "slice", h_slice, 0, -1);
    defm(c, "except", h_except, 0, -1);
    defm(c, "assoc", h_assoc, 1, 1);
    defm(c, "rehash", h_rehash, 0, 0);
    defm(c, "to_proc", h_to_proc, 0, 0);
}
