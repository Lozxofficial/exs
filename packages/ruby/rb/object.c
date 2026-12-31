// Classes, modules, methods, instance variables and constants; and the
// methods of BasicObject, Object, Kernel, Module and Class.
#include "node.h"

VALUE cBasicObject, cObject, cModule, cClass, mKernel, mComparable, mEnumerable, cNilClass, cTrueClass, cFalseClass,
    cNumeric, cInteger, cFloat, cString, cSymbol, cArray, cHash, cRange, cProc, cMethod, cRegexp, cMatchData,
    cException, cStandardError, cRuntimeError, cArgumentError, cTypeError, cNameError, cNoMethodError,
    cZeroDivisionError, cIndexError, cKeyError, cStopIteration, cRangeError, cFrozenError, cNotImplementedError,
    cIOError, cLocalJumpError, cFloatDomainError, cSystemExit, cScriptError, cLoadError, cSyntaxError,
    cSystemStackError, cEncodingError, cIO, cFile, mMath, cTime, cEnumerator, cRandom, cErrno, cSecurityError,
    cInterrupt, cSignalException, cUncaughtThrowError, cNoMatchingPatternError, cFiberError, cThreadError, cEOFError,
    cRegexpError;
VALUE main_obj, v_stdout, v_stderr, v_stdin, g_argv, last_match = Qnil;
Table *globals;
uint64_t method_serial = 1;
static Table *generic_iv; // instance variables of objects that aren't T_OBJECT/T_CLASS

extern VALUE errinfo;

static VALUE class_boot(VALUE super, VALUE meta_class) {
    VALUE k = obj_alloc(T_CLASS, meta_class);
    ClassExt *x = xcalloc(1, sizeof *x);
    CX(k) = x;
    x->name = Qnil;
    x->super = super ? super : Qnil;
    x->incs = Qnil;
    x->prepends = Qnil;
    x->mtab = tbl_new();
    x->consts = tbl_new();
    x->meta = Qnil;
    x->attached = Qnil;
    x->lexparent = Qnil;
    x->anc = Qnil;
    x->itype = super && super != Qnil ? CX(super)->itype : T_OBJECT;
    return k;
}

VALUE class_new(VALUE super, const char *name, VALUE under) {
    VALUE k = class_boot(super, cClass);
    if (name) {
        if (under && under != Qnil && under != cObject) CX(k)->name = str_fmt("%s::%s", cname(under), name);
        else CX(k)->name = str_cstr(name);
        const_set(under && under != Qnil ? under : cObject, intern(name), k);
        CX(k)->lexparent = under ? under : Qnil;
    }
    // the metaclass inherits from the superclass's metaclass
    if (super && super != Qnil && CX(super)->meta != Qnil) singleton_class(k);
    return k;
}

VALUE module_new(const char *name, VALUE under) {
    VALUE k = class_boot(Qnil, cModule);
    RBASIC(k)->flags |= FL_MODULE;
    if (name) {
        if (under && under != Qnil && under != cObject) CX(k)->name = str_fmt("%s::%s", cname(under), name);
        else CX(k)->name = str_cstr(name);
        const_set(under && under != Qnil ? under : cObject, intern(name), k);
    }
    return k;
}

VALUE class_of(VALUE v) {
    if (FIXNUM_P(v)) return cInteger;
    if (SYMBOL_P(v)) return cSymbol;
    if (v == Qnil) return cNilClass;
    if (v == Qtrue) return cTrueClass;
    if (v == Qfalse) return cFalseClass;
    return RBASIC(v)->klass;
}

VALUE obj_class(VALUE v) {
    VALUE k = class_of(v);
    while (k != Qnil && (RBASIC(k)->flags & FL_SINGLETON)) k = CX(k)->super;
    return k;
}

VALUE singleton_class(VALUE obj) {
    if (obj == Qnil) return cNilClass;
    if (obj == Qtrue) return cTrueClass;
    if (obj == Qfalse) return cFalseClass;
    if (!HEAP_P(obj) || FLOAT_P(obj) || BIGNUM_P(obj)) return rb_raise(cTypeError, "can't define singleton");
    VALUE k = RBASIC(obj)->klass;
    if ((RBASIC(k)->flags & FL_SINGLETON) && CX(k)->attached == obj) return k;
    VALUE super;
    if (CLASS_P(obj)) {
        if (RBASIC(obj)->flags & FL_MODULE) super = cModule;
        else if (CX(obj)->super == Qnil) super = cClass;
        else {
            super = singleton_class(CX(obj)->super);
        }
    } else super = k;
    VALUE s = class_boot(super, cClass);
    RBASIC(s)->flags |= FL_SINGLETON;
    CX(s)->attached = obj;
    CX(s)->itype = CX(super)->itype;
    RBASIC(obj)->klass = s;
    if (CLASS_P(obj)) CX(obj)->meta = s;
    method_serial++;
    return s;
}

VALUE class_name(VALUE k) {
    if (!CLASS_P(k)) return str_cstr("?");
    if (CX(k)->name != Qnil) return CX(k)->name;
    if (RBASIC(k)->flags & FL_SINGLETON) {
        VALUE a = obj_inspect(CX(k)->attached);
        return str_fmt("#<Class:%s>", a == Qundef ? "?" : str_cz(a));
    }
    return str_fmt("#<%s:0x%012lx>", (RBASIC(k)->flags & FL_MODULE) ? "Module" : "Class", (unsigned long)k);
}

const char *cname(VALUE k) { return str_cz(class_name(k)); }
const char *obj_cname(VALUE v) {
    if (v == Qnil) return "nil";
    if (v == Qtrue) return "true";
    if (v == Qfalse) return "false";
    return cname(obj_class(v));
}

Method *method_entry_new(int kind, ID name, VALUE owner) {
    Method *m = xcalloc(1, sizeof *m);
    m->kind = kind;
    m->name = name;
    m->owner = owner;
    m->proc = Qnil;
    m->max = -1;
    return m;
}

void method_add(VALUE klass, ID id, Method *m) {
    m->owner = klass;
    tbl_set(CX(klass)->mtab, id, (uintptr_t)m);
    method_serial++;
}

void defm(VALUE klass, const char *name, CFunc fn, int min, int max) {
    Method *m = method_entry_new(M_CFUNC, intern(name), klass);
    m->fn = fn;
    m->min = min;
    m->max = max;
    method_add(klass, m->name, m);
}

void defpriv(VALUE klass, const char *name, CFunc fn, int min, int max) {
    defm(klass, name, fn, min, max);
    Method *m;
    tbl_get(CX(klass)->mtab, intern(name), (uintptr_t *)&m);
    m->visi = VIS_PRIVATE;
}

void defs(VALUE obj, const char *name, CFunc fn, int min, int max) { defm(singleton_class(obj), name, fn, min, max); }

void defconst(VALUE klass, const char *name, VALUE v) { const_set(klass, intern(name), v); }

void const_set(VALUE klass, ID id, VALUE v) { tbl_set(CX(klass)->consts, id, v); }

bool const_get_at(VALUE klass, ID id, VALUE *out) {
    uintptr_t v;
    if (!CLASS_P(klass)) return false;
    if (tbl_get(CX(klass)->consts, id, &v)) {
        *out = v;
        return true;
    }
    return false;
}

VALUE const_lookup(VALUE klass, ID id, bool inherit) {
    VALUE v;
    if (const_get_at(klass, id, &v)) return v;
    if (!inherit) return Qundef;
    VALUE anc = ancestors(klass);
    for (long i = 0; i < RARY(anc)->len; i++) {
        VALUE c = RARY(anc)->ptr[i];
        if (klass != cObject && (c == cObject || c == mKernel || c == cBasicObject)) continue;
        if (const_get_at(c, id, &v)) return v;
    }
    if (klass == cObject || (RBASIC(klass)->flags & FL_MODULE)) {
        if (const_get_at(cObject, id, &v) && klass == cObject) return v;
    }
    return Qundef;
}

// --- ancestors and method lookup ---
static void anc_add_module(VALUE list, VALUE mod) {
    for (long i = 0; i < RARY(list)->len; i++)
        if (RARY(list)->ptr[i] == mod) return;
    VALUE pre = CX(mod)->prepends;
    if (pre != Qnil)
        for (long i = RARY(pre)->len - 1; i >= 0; i--) anc_add_module(list, RARY(pre)->ptr[i]);
    ary_push(list, mod);
    VALUE inc = CX(mod)->incs;
    if (inc != Qnil)
        for (long i = RARY(inc)->len - 1; i >= 0; i--) anc_add_module(list, RARY(inc)->ptr[i]);
}

VALUE ancestors(VALUE klass) {
    ClassExt *x = CX(klass);
    if (x->anc != Qnil && x->anc_serial == method_serial) return x->anc;
    VALUE list = ary_new();
    for (VALUE c = klass; c != Qnil; c = CX(c)->super) anc_add_module(list, c);
    x->anc = list;
    x->anc_serial = method_serial;
    return list;
}

typedef struct { VALUE klass; ID id; uint64_t serial; Method *m; } MCache;
#define MCACHE 4096
static MCache mcache[MCACHE];

static Method *lookup_slow(VALUE klass, ID id) {
    VALUE anc = ancestors(klass);
    for (long i = 0; i < RARY(anc)->len; i++) {
        uintptr_t m;
        if (tbl_get(CX(RARY(anc)->ptr[i])->mtab, id, &m)) {
            Method *me = (Method *)m;
            return me->kind == M_UNDEF ? 0 : me;
        }
    }
    return 0;
}

Method *method_lookup(VALUE klass, ID id) {
    unsigned h = (unsigned)(((klass >> 4) ^ (klass >> 12) ^ (id * 2654435761u)) & (MCACHE - 1));
    MCache *c = &mcache[h];
    if (c->klass == klass && c->id == id && c->serial == method_serial) return c->m;
    Method *m = lookup_slow(klass, id);
    c->klass = klass;
    c->id = id;
    c->serial = method_serial;
    c->m = m;
    return m;
}

Method *method_lookup_super(VALUE klass, VALUE owner, ID id) {
    VALUE anc = ancestors(klass);
    long i = 0;
    for (; i < RARY(anc)->len; i++)
        if (RARY(anc)->ptr[i] == owner) break;
    for (i++; i < RARY(anc)->len; i++) {
        uintptr_t m;
        if (tbl_get(CX(RARY(anc)->ptr[i])->mtab, id, &m)) {
            Method *me = (Method *)m;
            return me->kind == M_UNDEF ? 0 : me;
        }
    }
    return 0;
}

bool class_inherits(VALUE klass, VALUE sup) {
    VALUE anc = ancestors(klass);
    for (long i = 0; i < RARY(anc)->len; i++)
        if (RARY(anc)->ptr[i] == sup) return true;
    return false;
}

bool obj_is_kind_of(VALUE obj, VALUE klass) {
    VALUE k = class_of(obj);
    if (k == klass) return true;
    return class_inherits(k, klass);
}

void include_module(VALUE klass, VALUE mod) {
    if (CX(klass)->incs == Qnil) CX(klass)->incs = ary_new();
    VALUE l = CX(klass)->incs;
    for (long i = 0; i < RARY(l)->len; i++)
        if (RARY(l)->ptr[i] == mod) return;
    ary_push(l, mod);
    method_serial++;
}

bool respond_to(VALUE obj, ID id, bool priv) {
    Method *m = method_lookup(class_of(obj), id);
    if (!m) return false;
    return priv || m->visi != VIS_PRIVATE;
}

VALUE check_frozen(VALUE obj) {
    if (HEAP_P(obj) && (RBASIC(obj)->flags & FL_FROZEN)) {
        VALUE s = obj_inspect(obj);
        return rb_raise(cFrozenError, "can't modify frozen %s: %s", obj_cname(obj), s == Qundef ? "" : str_cz(s));
    }
    return Qnil;
}

// --- instance variables ---
static VALUE *generic_slot(VALUE obj, bool create) {
    if (!generic_iv) generic_iv = tbl_new();
    uintptr_t h;
    if (!tbl_get(generic_iv, obj, &h)) {
        if (!create) return 0;
        VALUE o = obj_alloc(T_OBJECT, cObject);
        gc_register(xcalloc(1, sizeof(VALUE)));
        tbl_set(generic_iv, obj, o);
        h = o;
    }
    static VALUE tmp;
    tmp = h;
    return &tmp;
}

VALUE ivar_get(VALUE obj, ID id) {
    if (IS_T(obj, T_OBJECT)) {
        RObject *o = ROBJ(obj);
        for (long i = 0; i < o->n; i += 2)
            if (o->iv[i] == INT2FIX(id)) return o->iv[i + 1];
        return Qnil;
    }
    if (IS_T(obj, T_CLASS)) {
        ClassExt *x = CX(obj);
        for (long i = 0; i < x->niv; i++)
            if (x->ivn[i] == id) return x->iv[i];
        return Qnil;
    }
    if (!HEAP_P(obj)) return Qnil;
    VALUE *h = generic_slot(obj, false);
    return h ? ivar_get(*h, id) : Qnil;
}

bool ivar_defined(VALUE obj, ID id) {
    if (IS_T(obj, T_OBJECT)) {
        RObject *o = ROBJ(obj);
        for (long i = 0; i < o->n; i += 2)
            if (o->iv[i] == INT2FIX(id)) return true;
        return false;
    }
    if (IS_T(obj, T_CLASS)) {
        ClassExt *x = CX(obj);
        for (long i = 0; i < x->niv; i++)
            if (x->ivn[i] == id) return true;
        return false;
    }
    if (!HEAP_P(obj)) return false;
    VALUE *h = generic_slot(obj, false);
    return h ? ivar_defined(*h, id) : false;
}

VALUE ivar_set(VALUE obj, ID id, VALUE v) {
    if (IS_T(obj, T_OBJECT)) {
        RObject *o = ROBJ(obj);
        for (long i = 0; i < o->n; i += 2)
            if (o->iv[i] == INT2FIX(id)) return o->iv[i + 1] = v;
        if (o->n + 2 > o->cap) {
            o->cap = o->cap ? o->cap * 2 : 8;
            o->iv = xrealloc(o->iv, o->cap * sizeof(VALUE));
        }
        o->iv[o->n] = INT2FIX(id);
        o->iv[o->n + 1] = v;
        o->n += 2;
        return v;
    }
    if (IS_T(obj, T_CLASS)) {
        ClassExt *x = CX(obj);
        for (long i = 0; i < x->niv; i++)
            if (x->ivn[i] == id) return x->iv[i] = v;
        if (x->niv == x->civ) {
            x->civ = x->civ ? x->civ * 2 : 4;
            x->iv = xrealloc(x->iv, x->civ * sizeof(VALUE));
            x->ivn = xrealloc(x->ivn, x->civ * sizeof(ID));
        }
        x->ivn[x->niv] = id;
        x->iv[x->niv++] = v;
        return v;
    }
    if (!HEAP_P(obj)) return v;
    VALUE *h = generic_slot(obj, true);
    return ivar_set(*h, id, v);
}

VALUE cvar_get(VALUE klass, ID id) {
    for (VALUE c = klass; c != Qnil; c = CX(c)->super) {
        ClassExt *x = CX(c);
        for (long i = 0; i < x->niv; i++)
            if (x->ivn[i] == id) return x->iv[i];
        if (x->incs != Qnil)
            for (long j = 0; j < RARY(x->incs)->len; j++) {
                ClassExt *m = CX(RARY(x->incs)->ptr[j]);
                for (long i = 0; i < m->niv; i++)
                    if (m->ivn[i] == id) return m->iv[i];
            }
    }
    return Qundef;
}

void cvar_set(VALUE klass, ID id, VALUE v) {
    for (VALUE c = klass; c != Qnil; c = CX(c)->super) {
        ClassExt *x = CX(c);
        for (long i = 0; i < x->niv; i++)
            if (x->ivn[i] == id) {
                x->iv[i] = v;
                return;
            }
    }
    ivar_set(klass, id, v);
}

VALUE rb_obj_alloc(VALUE klass) {
    int t = CX(klass)->itype;
    VALUE o;
    switch (t) {
    case T_ARRAY: o = ary_new(); break;
    case T_HASH: o = hash_new(); break;
    case T_STRING: o = str_new("", 0); break;
    default: return obj_alloc(T_OBJECT, klass);
    }
    RBASIC(o)->klass = klass;
    return o;
}

VALUE obj_inspect_default(VALUE obj) {
    return str_fmt("#<%s>", obj_cname(obj));
}

// --- BasicObject / Kernel ---
static VALUE k_initialize(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argv, (void)blk;
    (void)argc;
    return Qnil;
}

static VALUE k_class(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return obj_class(self);
}

static VALUE k_singleton_class(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return singleton_class(self);
}

static VALUE k_eq(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    return BOOL(self == argv[0]);
}

static VALUE k_neq(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    VALUE r = funcall(self, id_eq, 1, argv[0]);
    CK(r);
    return BOOL(!RTEST(r));
}

static VALUE k_not(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return BOOL(!RTEST(self));
}

static VALUE k_eqq(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    if (self == argv[0]) return Qtrue;
    return funcall(self, id_eq, 1, argv[0]);
}

static VALUE k_match(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argc, (void)argv, (void)blk;
    return Qnil;
}

static VALUE k_cmp(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    if (self == argv[0]) return INT2FIX(0);
    VALUE r = funcall(self, id_eq, 1, argv[0]);
    CK(r);
    return RTEST(r) ? INT2FIX(0) : Qnil;
}

static VALUE k_hash(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return INT2FIX((intptr_t)(obj_hash(self) >> 3));
}

static VALUE k_object_id(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    if (FIXNUM_P(self)) return INT2FIX(2 * FIX2LONG(self) + 1);
    return INT2FIX((intptr_t)(self >> 3));
}

static VALUE k_freeze(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    if (HEAP_P(self)) RBASIC(self)->flags |= FL_FROZEN;
    return self;
}

static VALUE k_frozen(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return BOOL(FROZEN_P(self));
}

static VALUE k_nil_p(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return BOOL(self == Qnil);
}

static VALUE k_itself(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return self;
}

static VALUE k_to_s(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    if (self == main_obj) return str_cstr("main");
    return str_fmt("#<%s>", obj_cname(self));
}

static VALUE k_inspect(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    if (self == main_obj) return str_cstr("main");
    if (!IS_T(self, T_OBJECT) || ROBJ(self)->n == 0) {
        Method *m = method_lookup(class_of(self), id_to_s);
        if (m && !(m->kind == M_CFUNC && m->fn == k_to_s)) return funcall(self, id_to_s, 0);
        return str_fmt("#<%s>", obj_cname(self));
    }
    VALUE s = str_fmt("#<%s", obj_cname(self));
    RObject *o = ROBJ(self);
    for (long i = 0; i < o->n; i += 2) {
        ID id = FIX2LONG(o->iv[i]);
        if (id_name(id)[1] == '_' && id_name(id)[2] == '_') continue;
        str_cats(s, i ? ", " : " ");
        str_cats(s, id_name(id));
        str_cats(s, "=");
        VALUE v = obj_inspect(o->iv[i + 1]);
        CK(v);
        str_append(s, v);
    }
    str_cats(s, ">");
    return s;
}

static VALUE k_is_a(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    if (!CLASS_P(argv[0])) return rb_raise(cTypeError, "class or module required");
    return BOOL(obj_is_kind_of(self, argv[0]));
}

static VALUE k_instance_of(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    return BOOL(obj_class(self) == argv[0]);
}

static ID sym_or_str_id(VALUE v) {
    if (SYMBOL_P(v)) return SYM2ID(v);
    if (STRING_P(v)) return intern2(RSTR(v)->ptr, RSTR(v)->len);
    return 0;
}

static VALUE k_respond_to(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    ID id = sym_or_str_id(argv[0]);
    if (!id) return Qfalse;
    if (respond_to(self, id, argc > 1 && RTEST(argv[1]))) return Qtrue;
    Method *rm = method_lookup(class_of(self), id_respond_to_missing);
    if (rm && rm->kind != M_CFUNC) {
        VALUE args[2] = {ID2SYM(id), argc > 1 ? argv[1] : Qfalse};
        VALUE r = call_method(self, rm, id_respond_to_missing, 2, args, Qnil);
        CK(r);
        return BOOL(RTEST(r));
    }
    return Qfalse;
}

static VALUE k_respond_to_missing(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argc, (void)argv, (void)blk;
    return Qfalse;
}

static VALUE k_send(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (argc < 1) return rb_raise(cArgumentError, "no method name given");
    ID id = sym_or_str_id(argv[0]);
    if (!id) return rb_raise(cTypeError, "not a symbol nor a string");
    return funcallv(self, id, argc - 1, argv + 1, blk);
}

static VALUE k_public_send(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (argc < 1) return rb_raise(cArgumentError, "no method name given");
    ID id = sym_or_str_id(argv[0]);
    if (!id) return rb_raise(cTypeError, "not a symbol nor a string");
    return funcallv_pub(self, id, argc - 1, argv + 1, blk);
}

static VALUE method_obj(VALUE recv, ID id, Method *m) {
    VALUE o = obj_alloc(T_METHOD, cMethod);
    RMETH(o)->recv = recv;
    RMETH(o)->me = m;
    RMETH(o)->name = id;
    RMETH(o)->owner = m->owner;
    return o;
}

static VALUE k_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    ID id = sym_or_str_id(argv[0]);
    Method *m = id ? method_lookup(class_of(self), id) : 0;
    if (!m) {
        char buf[64];
        snprintf(buf, sizeof buf, "%s", obj_cname(self));
        VALUE e = exc_new(cNameError, "undefined method '%s' for %s '%s'", id ? id_name(id) : "?",
                          CLASS_P(self) ? "class" : "an instance of", CLASS_P(self) ? cname(self) : buf);
        return raise_exc(e);
    }
    return method_obj(self, id, m);
}

static void collect_methods(VALUE klass, VALUE out, bool singleton_only, int visi) {
    VALUE anc = ancestors(klass);
    VALUE seen = hash_new();
    for (long i = 0; i < RARY(anc)->len; i++) {
        VALUE c = RARY(anc)->ptr[i];
        if (singleton_only && !(RBASIC(c)->flags & FL_SINGLETON)) break;
        if (c == cObject || c == mKernel || c == cBasicObject) {
            if (klass != c) break;
        }
        Table *t = CX(c)->mtab;
        for (long j = 0; j < t->cap; j++) {
            if (!t->keys[j] || t->keys[j] == (uintptr_t)-1) continue;
            Method *m = (Method *)t->vals[j];
            VALUE sym = ID2SYM(t->keys[j]);
            VALUE dummy;
            if (hash_lookup(seen, sym, &dummy)) continue;
            hash_aset(seen, sym, Qtrue);
            if (m->kind == M_UNDEF) continue;
            if (visi >= 0 ? m->visi != visi : m->visi == VIS_PRIVATE) continue;
            ary_push(out, sym);
        }
    }
}

static VALUE k_methods(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new();
    collect_methods(class_of(self), out, false, -1);
    return out;
}

static VALUE k_singleton_methods(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new();
    VALUE k = class_of(self);
    if (RBASIC(k)->flags & FL_SINGLETON) collect_methods(k, out, true, -1);
    return out;
}

static VALUE k_ivars(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new();
    if (IS_T(self, T_OBJECT))
        for (long i = 0; i < ROBJ(self)->n; i += 2) {
            ID id = FIX2LONG(ROBJ(self)->iv[i]);
            if (id_name(id)[1] != '_' || id_name(id)[2] != '_') ary_push(out, ID2SYM(id));
        }
    if (IS_T(self, T_CLASS))
        for (long i = 0; i < CX(self)->niv; i++)
            if (id_name(CX(self)->ivn[i])[1] != '@') ary_push(out, ID2SYM(CX(self)->ivn[i]));
    return out;
}

static VALUE k_ivar_get(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    ID id = sym_or_str_id(argv[0]);
    return ivar_get(self, id);
}

static VALUE k_ivar_set(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    CK(check_frozen(self));
    return ivar_set(self, sym_or_str_id(argv[0]), argv[1]);
}

static VALUE k_ivar_defined(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    return BOOL(ivar_defined(self, sym_or_str_id(argv[0])));
}

static void copy_ivars(VALUE to, VALUE from) {
    if (IS_T(from, T_OBJECT) && IS_T(to, T_OBJECT)) {
        RObject *o = ROBJ(from);
        for (long i = 0; i < o->n; i += 2) ivar_set(to, FIX2LONG(o->iv[i]), o->iv[i + 1]);
    }
}

VALUE obj_dup(VALUE self, bool clone) {
    if (!HEAP_P(self) || FLOAT_P(self) || BIGNUM_P(self)) return self;
    VALUE k = obj_class(self), o;
    switch (TYPE_OF(self)) {
    case T_STRING: o = str_new(RSTR(self)->ptr, RSTR(self)->len); break;
    case T_ARRAY: o = ary_dup(self); break;
    case T_HASH: {
        o = hash_new();
        HTab *t = RHASH(self)->t;
        for (long i = 0; t && i < t->len; i++)
            if (t->e[i].k != Qundef) hash_aset(o, t->e[i].k, t->e[i].v);
        RHASH(o)->ifnone = RHASH(self)->ifnone;
        RHASH(o)->defproc = RHASH(self)->defproc;
        break;
    }
    case T_OBJECT:
        o = obj_alloc(T_OBJECT, k);
        copy_ivars(o, self);
        break;
    case T_RANGE: o = range_new(RRANGE(self)->beg, RRANGE(self)->end, RBASIC(self)->flags & FL_EXCL); break;
    case T_PROC:
        o = obj_alloc(T_PROC, cProc);
        memcpy((char *)o + sizeof(RBasic), (char *)self + sizeof(RBasic), sizeof(RProc) - sizeof(RBasic));
        RBASIC(o)->flags = RBASIC(self)->flags & ~FL_FROZEN;
        break;
    case T_CLASS: {
        o = class_new(CX(self)->super, 0, Qnil);
        RBASIC(o)->flags = RBASIC(self)->flags & ~FL_FROZEN;
        Table *t = CX(self)->mtab;
        for (long i = 0; i < t->cap; i++)
            if (t->keys[i] && t->keys[i] != (uintptr_t)-1) {
                Method *m = xmalloc(sizeof *m);
                *m = *(Method *)t->vals[i];
                method_add(o, t->keys[i], m);
            }
        if (CX(self)->incs != Qnil) CX(o)->incs = ary_dup(CX(self)->incs);
        return o;
    }
    default: return self;
    }
    RBASIC(o)->klass = k;
    if (!IS_T(self, T_OBJECT) && IS_T(self, T_STRING)) {
    }
    if (clone) {
        if (RBASIC(self)->flags & FL_FROZEN) RBASIC(o)->flags |= FL_FROZEN;
        VALUE sk = class_of(self);
        if ((RBASIC(sk)->flags & FL_SINGLETON) && TYPE_OF(o) == T_OBJECT) {
            VALUE ns = singleton_class(o);
            Table *t = CX(sk)->mtab;
            for (long i = 0; i < t->cap; i++)
                if (t->keys[i] && t->keys[i] != (uintptr_t)-1) tbl_set(CX(ns)->mtab, t->keys[i], t->vals[i]);
            method_serial++;
        }
    }
    Method *ic = method_lookup(class_of(o), id_initialize_copy);
    if (ic && ic->kind != M_CFUNC) CK(call_method(o, ic, id_initialize_copy, 1, &self, Qnil));
    return o;
}

static VALUE k_dup(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return obj_dup(self, false);
}

static VALUE k_clone(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE o = obj_dup(self, true);
    if (argc && HASH_P(argv[0])) {
        VALUE fz;
        if (hash_lookup(argv[0], SYM("freeze"), &fz) && fz == Qfalse && HEAP_P(o)) RBASIC(o)->flags &= ~FL_FROZEN;
    }
    return o;
}

static VALUE k_extend(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    for (int i = 0; i < argc; i++) {
        VALUE s = singleton_class(self);
        CK(s);
        include_module(s, argv[i]);
        Method *m = method_lookup(class_of(argv[i]), id_extended);
        if (m && m->kind != M_CFUNC) CK(call_method(argv[i], m, id_extended, 1, &self, Qnil));
    }
    return self;
}

static VALUE k_instance_eval(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (blk == Qnil) {
        if (argc && STRING_P(argv[0])) return eval_string(RSTR(argv[0])->ptr, RSTR(argv[0])->len, "(eval)", 1, self, 0);
        return rb_raise(cArgumentError, "wrong number of arguments (given 0, expected 1..3)");
    }
    CRef *cr = xcalloc(1, sizeof *cr);
    VALUE sc = (HEAP_P(self) && !FLOAT_P(self)) ? singleton_class(self) : obj_class(self);
    cr->klass = sc;
    cr->next = RPROC(blk)->cref;
    return proc_call_self(blk, self, 1, &self, Qnil, cr);
}

static VALUE k_instance_exec(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (blk == Qnil) return rb_raise(cLocalJumpError, "no block given (yield)");
    return proc_call_self(blk, self, argc, argv, Qnil, 0);
}

static VALUE k_define_singleton_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    VALUE body = argc > 1 ? argv[1] : blk;
    if (!PROC_P(body) && !IS_T(body, T_METHOD)) return rb_raise(cArgumentError, "tried to create Proc object without a block");
    if (IS_T(body, T_METHOD)) body = make_lambda_from_method(body);
    VALUE s = singleton_class(self);
    CK(s);
    ID id = sym_or_str_id(argv[0]);
    Method *m = method_entry_new(M_BMETHOD, id, s);
    m->proc = body;
    method_add(s, id, m);
    return ID2SYM(id);
}

static VALUE k_instance_variables_hash(VALUE self, int argc, VALUE *argv, VALUE blk) {
    return k_ivars(self, argc, argv, blk);
}

static VALUE k_method_missing(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    if (argc < 1 || !SYMBOL_P(argv[0])) return rb_raise(cArgumentError, "no method name given");
    return no_method_error(self, SYM2ID(argv[0]), false, false);
}

static VALUE k_enum_for(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    const char *m = argc ? id_name(sym_or_str_id(argv[0])) : "each";
    return enum_for(self, m, argc > 0 ? argc - 1 : 0, argv + 1);
}

// --- Module ---
static VALUE mod_name(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    if (CX(self)->name == Qnil) return Qnil;
    return str_dup(CX(self)->name);
}

static VALUE mod_to_s(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return str_dup(class_name(self));
}

static VALUE mod_eqq(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    return BOOL(obj_is_kind_of(argv[0], self));
}

static VALUE mod_lt(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    if (!CLASS_P(argv[0])) return rb_raise(cTypeError, "compared with non class/module");
    if (self == argv[0]) return Qfalse;
    if (class_inherits(self, argv[0])) return Qtrue;
    if (class_inherits(argv[0], self)) return Qfalse;
    return Qnil;
}

static VALUE mod_le(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (self == argv[0]) return Qtrue;
    return mod_lt(self, argc, argv, blk);
}

static VALUE mod_gt(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    VALUE a = argv[0];
    return mod_lt(a, 1, &self, Qnil);
}

static VALUE mod_ge(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    if (self == argv[0]) return Qtrue;
    return mod_lt(argv[0], 1, &self, Qnil);
}

static VALUE mod_ancestors(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return ary_dup(ancestors(self));
}

static VALUE mod_instance_methods(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    VALUE out = ary_new();
    if (argc && !RTEST(argv[0])) {
        Table *t = CX(self)->mtab;
        for (long j = 0; j < t->cap; j++)
            if (t->keys[j] && t->keys[j] != (uintptr_t)-1 && ((Method *)t->vals[j])->visi != VIS_PRIVATE &&
                ((Method *)t->vals[j])->kind != M_UNDEF)
                ary_push(out, ID2SYM(t->keys[j]));
        return out;
    }
    collect_methods(self, out, false, -1);
    return out;
}

static VALUE mod_private_instance_methods(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new();
    Table *t = CX(self)->mtab;
    for (long j = 0; j < t->cap; j++)
        if (t->keys[j] && t->keys[j] != (uintptr_t)-1 && ((Method *)t->vals[j])->visi == VIS_PRIVATE)
            ary_push(out, ID2SYM(t->keys[j]));
    return out;
}

static VALUE mod_method_defined(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    Method *m = method_lookup(self, sym_or_str_id(argv[0]));
    return BOOL(m && m->visi != VIS_PRIVATE);
}

static VALUE mod_private_method_defined(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    Method *m = method_lookup(self, sym_or_str_id(argv[0]));
    return BOOL(m && m->visi == VIS_PRIVATE);
}

static VALUE mod_instance_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    ID id = sym_or_str_id(argv[0]);
    Method *m = method_lookup(self, id);
    if (!m) return rb_raise(cNameError, "undefined method '%s' for class '%s'", id_name(id), cname(self));
    return method_obj(Qundef, id, m);
}

static void add_attr(VALUE self, ID id, bool r, bool w) {
    char buf[256];
    snprintf(buf, sizeof buf, "@%s", id_name(id));
    ID iv = intern(buf);
    int visi = VIS_PUBLIC;
    extern Frame *cf;
    if (cf >= frames && cf->cref && cf->cref->klass == self) visi = cf->cref->visi == VIS_MODFUNC ? VIS_PUBLIC : cf->cref->visi;
    if (r) {
        Method *m = method_entry_new(M_ATTR_R, id, self);
        m->ivar = iv;
        m->visi = visi;
        method_add(self, id, m);
    }
    if (w) {
        snprintf(buf, sizeof buf, "%s=", id_name(id));
        Method *m = method_entry_new(M_ATTR_W, intern(buf), self);
        m->ivar = iv;
        m->visi = visi;
        method_add(self, intern(buf), m);
    }
}

static VALUE attr_common(VALUE self, int argc, VALUE *argv, bool r, bool w) {
    VALUE out = ary_new();
    for (int i = 0; i < argc; i++) {
        ID id = sym_or_str_id(argv[i]);
        if (!id) return rb_raise(cTypeError, "%s is not a symbol nor a string", obj_cname(argv[i]));
        add_attr(self, id, r, w);
        if (r) ary_push(out, ID2SYM(id));
        if (w) ary_push(out, str_fmt("%s=", id_name(id))), RARY(out)->ptr[RARY(out)->len - 1] = SYM(str_cz(RARY(out)->ptr[RARY(out)->len - 1]));
    }
    return out;
}

static VALUE mod_attr_accessor(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    return attr_common(self, argc, argv, true, true);
}
static VALUE mod_attr_reader(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    return attr_common(self, argc, argv, true, false);
}
static VALUE mod_attr_writer(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    return attr_common(self, argc, argv, false, true);
}

static VALUE mod_include(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    for (int i = argc - 1; i >= 0; i--) {
        if (!CLASS_P(argv[i]) || !(RBASIC(argv[i])->flags & FL_MODULE))
            return rb_raise(cTypeError, "wrong argument type %s (expected Module)", obj_cname(argv[i]));
        include_module(self, argv[i]);
        Method *m = method_lookup(class_of(argv[i]), id_included);
        if (m && m->kind != M_CFUNC) CK(call_method(argv[i], m, id_included, 1, &self, Qnil));
    }
    return self;
}

static VALUE mod_prepend(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    for (int i = 0; i < argc; i++) {
        if (CX(self)->prepends == Qnil) CX(self)->prepends = ary_new();
        ary_push(CX(self)->prepends, argv[i]);
        method_serial++;
        Method *m = method_lookup(class_of(argv[i]), intern("prepended"));
        if (m && m->kind != M_CFUNC) CK(call_method(argv[i], m, intern("prepended"), 1, &self, Qnil));
    }
    return self;
}

static VALUE mod_include_p(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    return BOOL(self != argv[0] && (RBASIC(argv[0])->flags & FL_MODULE) && class_inherits(self, argv[0]));
}

static VALUE mod_included_modules(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new(), anc = ancestors(self);
    for (long i = 0; i < RARY(anc)->len; i++)
        if (RBASIC(RARY(anc)->ptr[i])->flags & FL_MODULE) ary_push(out, RARY(anc)->ptr[i]);
    return out;
}

static VALUE set_visibility(VALUE self, int argc, VALUE *argv, int visi) {
    if (argc == 0) {
        // affects the methods defined after it in the class body
        if (cf >= frames && cf->cref && (cf->flags & F_CLASS || cf->cref->klass == self)) {
            CRef *c = cf->cref;
            if (c->klass == self) c->visi = visi;
        }
        return Qnil;
    }
    VALUE list = argc == 1 && ARRAY_P(argv[0]) ? argv[0] : ary_from(argc, argv);
    for (long i = 0; i < RARY(list)->len; i++) {
        ID id = sym_or_str_id(RARY(list)->ptr[i]);
        Method *m = method_lookup(self, id);
        if (!m) return rb_raise(cNameError, "undefined method '%s' for class '%s'", id_name(id), cname(self));
        if (visi == VIS_MODFUNC) {
            Method *s = xmalloc(sizeof *s);
            *s = *m;
            s->visi = VIS_PUBLIC;
            method_add(singleton_class(self), id, s);
            visi = VIS_PRIVATE;
        }
        if (m->owner == self) {
            m->visi = visi;
            method_serial++;
        } else {
            Method *c = xmalloc(sizeof *c);
            *c = *m;
            c->visi = visi;
            method_add(self, id, c);
        }
    }
    return argc == 1 ? argv[0] : ary_from(argc, argv);
}

static VALUE mod_private(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    return set_visibility(self, argc, argv, VIS_PRIVATE);
}
static VALUE mod_public(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    return set_visibility(self, argc, argv, VIS_PUBLIC);
}
static VALUE mod_protected(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    return set_visibility(self, argc, argv, VIS_PROTECTED);
}
static VALUE mod_module_function(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    return set_visibility(self, argc, argv, VIS_MODFUNC);
}

static VALUE mod_private_class_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    VALUE s = singleton_class(self);
    set_visibility(s, argc, argv, VIS_PRIVATE);
    return Qnil;
}

static VALUE mod_public_class_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    set_visibility(singleton_class(self), argc, argv, VIS_PUBLIC);
    return Qnil;
}

static VALUE mod_noop(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argc, (void)argv, (void)blk;
    return Qnil;
}

static VALUE mod_define_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    ID id = sym_or_str_id(argv[0]);
    VALUE body = argc > 1 ? argv[1] : blk;
    if (IS_T(body, T_METHOD)) {
        Method *m = xmalloc(sizeof *m);
        *m = *RMETH(body)->me;
        m->name = id;
        method_add(self, id, m);
        return ID2SYM(id);
    }
    if (!PROC_P(body)) return rb_raise(cArgumentError, "tried to create Proc object without a block");
    Method *m = method_entry_new(M_BMETHOD, id, self);
    m->proc = body;
    if (cf >= frames && cf->cref && cf->cref->klass == self && cf->cref->visi == VIS_PRIVATE) m->visi = VIS_PRIVATE;
    method_add(self, id, m);
    return ID2SYM(id);
}

static VALUE mod_alias_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    ID nid = sym_or_str_id(argv[0]), oid = sym_or_str_id(argv[1]);
    Method *m = method_lookup(self, oid);
    if (!m) return rb_raise(cNameError, "undefined method '%s' for class '%s'", id_name(oid), cname(self));
    Method *c = xmalloc(sizeof *c);
    *c = *m;
    VALUE owner = m->owner;
    method_add(self, nid, c);
    c->owner = owner;
    return ID2SYM(nid);
}

static VALUE mod_remove_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    for (int i = 0; i < argc; i++) {
        ID id = sym_or_str_id(argv[i]);
        if (!tbl_del(CX(self)->mtab, id))
            return rb_raise(cNameError, "method '%s' not defined in %s", id_name(id), cname(self));
        method_serial++;
    }
    return self;
}

static VALUE mod_undef_method(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)blk;
    for (int i = 0; i < argc; i++) {
        ID id = sym_or_str_id(argv[i]);
        method_add(self, id, method_entry_new(M_UNDEF, id, self));
    }
    return self;
}

static VALUE mod_const_get(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    VALUE name = argv[0];
    if (SYMBOL_P(name)) name = str_cstr(id_name(SYM2ID(name)));
    if (!STRING_P(name)) return rb_raise(cTypeError, "%s is not a symbol nor a string", obj_cname(name));
    const char *s = str_cz(name);
    VALUE cur = self;
    while (*s) {
        const char *e = strstr(s, "::");
        long n = e ? e - s : (long)strlen(s);
        if (n == 0) {
            cur = cObject;
            s = e + 2;
            continue;
        }
        ID id = intern2(s, n);
        VALUE v = const_lookup(cur, id, true);
        if (v == Qundef && !const_get_at(cObject, id, &v)) return rb_raise(cNameError, "uninitialized constant %s", id_name(id));
        cur = v;
        if (!e) break;
        s = e + 2;
    }
    return cur;
}

static VALUE mod_const_set(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    ID id = sym_or_str_id(argv[0]);
    const_set(self, id, argv[1]);
    if (CLASS_P(argv[1]) && CX(argv[1])->name == Qnil) {
        if (self == cObject) CX(argv[1])->name = str_cstr(id_name(id));
        else CX(argv[1])->name = str_fmt("%s::%s", cname(self), id_name(id));
    }
    return argv[1];
}

static VALUE mod_const_defined(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    ID id = sym_or_str_id(argv[0]);
    VALUE v;
    return BOOL(const_lookup(self, id, true) != Qundef || const_get_at(cObject, id, &v));
}

static VALUE mod_constants(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new();
    Table *t = CX(self)->consts;
    for (long i = 0; i < t->cap; i++)
        if (t->keys[i] && t->keys[i] != (uintptr_t)-1) ary_push(out, ID2SYM(t->keys[i]));
    return out;
}

static VALUE mod_cvar_get(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    VALUE v = cvar_get(self, sym_or_str_id(argv[0]));
    if (v == Qundef) return rb_raise(cNameError, "uninitialized class variable %s in %s", id_name(sym_or_str_id(argv[0])), cname(self));
    return v;
}

static VALUE mod_cvar_set(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    cvar_set(self, sym_or_str_id(argv[0]), argv[1]);
    return argv[1];
}

static VALUE mod_cvar_defined(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    return BOOL(cvar_get(self, sym_or_str_id(argv[0])) != Qundef);
}

static VALUE mod_class_variables(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new();
    for (long i = 0; i < CX(self)->niv; i++)
        if (id_name(CX(self)->ivn[i])[1] == '@') ary_push(out, ID2SYM(CX(self)->ivn[i]));
    return out;
}

static VALUE mod_module_eval(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (blk == Qnil) {
        if (argc && STRING_P(argv[0])) {
            CRef *cr = xcalloc(1, sizeof *cr);
            cr->klass = self;
            cr->next = top_cref;
            return eval_string(RSTR(argv[0])->ptr, RSTR(argv[0])->len, "(eval)", 1, self, cr);
        }
        return rb_raise(cArgumentError, "no block given");
    }
    CRef *cr = xcalloc(1, sizeof *cr);
    cr->klass = self;
    cr->next = RPROC(blk)->cref;
    return proc_call_self(blk, self, 1, &self, Qnil, cr);
}

static VALUE mod_class_exec(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (blk == Qnil) return rb_raise(cArgumentError, "no block given");
    CRef *cr = xcalloc(1, sizeof *cr);
    cr->klass = self;
    cr->next = RPROC(blk)->cref;
    return proc_call_self(blk, self, argc, argv, Qnil, cr);
}

static VALUE mod_hash(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return INT2FIX((intptr_t)(self >> 3));
}

static VALUE mod_instance_variable_get(VALUE self, int argc, VALUE *argv, VALUE blk) {
    return k_ivar_get(self, argc, argv, blk);
}

static VALUE mod_freeze(VALUE self, int argc, VALUE *argv, VALUE blk) { return k_freeze(self, argc, argv, blk); }

static VALUE mod_module_new(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argc, (void)argv;
    VALUE m = module_new(0, Qnil);
    if (blk != Qnil) CK(mod_module_eval(m, 0, 0, blk));
    return m;
}

// --- Class ---
static VALUE cls_new(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (RBASIC(self)->flags & FL_SINGLETON) return rb_raise(cTypeError, "can't create instance of singleton class");
    VALUE o = rb_obj_alloc(self);
    Method *m = method_lookup(self, id_initialize);
    if (m) CK(call_method(o, m, id_initialize, argc, argv, blk));
    return o;
}

static VALUE cls_allocate(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return rb_obj_alloc(self);
}

static VALUE cls_superclass(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE s = CX(self)->super;
    while (s != Qnil && (RBASIC(s)->flags & FL_SINGLETON) && !(RBASIC(self)->flags & FL_SINGLETON)) s = CX(s)->super;
    return s;
}

static VALUE cls_class_new(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self;
    VALUE sup = argc ? argv[0] : cObject;
    if (!CLASS_P(sup) || (RBASIC(sup)->flags & FL_MODULE)) return rb_raise(cTypeError, "superclass must be a Class");
    VALUE k = class_new(sup, 0, Qnil);
    Method *ih = method_lookup(class_of(sup), id_inherited);
    if (ih && ih->kind != M_CFUNC) CK(call_method(sup, ih, id_inherited, 1, &k, Qnil));
    if (blk != Qnil) CK(mod_module_eval(k, 0, 0, blk));
    return k;
}

static VALUE cls_inherited(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argc, (void)argv, (void)blk;
    return Qnil;
}

static VALUE cls_instance_methods_false(VALUE self, int argc, VALUE *argv, VALUE blk) {
    return mod_instance_methods(self, argc, argv, blk);
}

static VALUE cls_subclasses(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argc, (void)argv, (void)blk;
    return ary_new();
}

// --- Method objects ---
static VALUE meth_call(VALUE self, int argc, VALUE *argv, VALUE blk) {
    if (RMETH(self)->recv == Qundef) return rb_raise(cNoMethodError, "undefined method 'call' for an unbound method");
    return call_method(RMETH(self)->recv, RMETH(self)->me, RMETH(self)->name, argc, argv, blk);
}

static VALUE meth_to_proc(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return make_lambda_from_method(self);
}

static int iseq_arity(Iseq *is, bool lambda) {
    if (!lambda && is->type == IS_BLOCK) {
        if (is->rest >= 0 || is->opt) return -(is->req + is->post) - 1;
        return is->req + is->post;
    }
    bool kwreq = false;
    for (int i = 0; i < is->nkw; i++) kwreq |= is->kwreq[i];
    int n = is->req + is->post + (kwreq ? 1 : 0);
    if (is->rest >= 0 || is->opt) return -n - 1;
    return n;
}

int method_arity(Method *m) {
    switch (m->kind) {
    case M_ISEQ: return iseq_arity(m->iseq, true);
    case M_CFUNC: return m->max == m->min ? m->min : -m->min - 1;
    case M_ATTR_R: return 0;
    case M_ATTR_W: return 1;
    case M_BMETHOD: return RPROC(m->proc)->iseq ? iseq_arity(RPROC(m->proc)->iseq, true) : -1;
    }
    return -1;
}

static VALUE meth_arity(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return INT2FIX(method_arity(RMETH(self)->me));
}

static VALUE meth_name(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return ID2SYM(RMETH(self)->name);
}

static VALUE meth_owner(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return RMETH(self)->owner;
}

static VALUE meth_receiver(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return RMETH(self)->recv;
}

static VALUE meth_unbind(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE o = method_obj(Qundef, RMETH(self)->name, RMETH(self)->me);
    return o;
}

static VALUE meth_bind(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)blk;
    return method_obj(argv[0], RMETH(self)->name, RMETH(self)->me);
}

static VALUE meth_inspect(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    return str_fmt("#<Method: %s#%s>", cname(RMETH(self)->owner), id_name(RMETH(self)->name));
}

static VALUE meth_parameters(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    VALUE out = ary_new();
    Method *m = RMETH(self)->me;
    Iseq *is = m->kind == M_ISEQ ? m->iseq : m->kind == M_BMETHOD && RPROC(m->proc)->iseq ? RPROC(m->proc)->iseq : 0;
    if (!is) return out;
    for (int i = 0; i < is->npos; i++) {
        const char *kind = i < is->req ? "req" : i < is->req + is->opt ? "opt" : "req";
        ary_push(out, ary_new2(SYM(kind), ID2SYM(is->lnames[is->pos[i]])));
    }
    if (is->rest >= 0) ary_push(out, ary_new2(SYM("rest"), ID2SYM(is->lnames[is->rest])));
    for (int i = 0; i < is->nkw; i++) ary_push(out, ary_new2(SYM(is->kwreq[i] ? "keyreq" : "key"), ID2SYM(is->kwn[i])));
    if (is->kwrest >= 0) ary_push(out, ary_new2(SYM("keyrest"), ID2SYM(is->lnames[is->kwrest])));
    if (is->block >= 0) ary_push(out, ary_new2(SYM("block"), ID2SYM(is->lnames[is->block])));
    return out;
}

static VALUE meth_source_location(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)argc, (void)argv, (void)blk;
    Method *m = RMETH(self)->me;
    if (m->kind != M_ISEQ) return Qnil;
    return ary_new2(str_cstr(m->iseq->file), INT2FIX(m->iseq->first_line));
}

void init_object(void) {
    globals = tbl_new();
    // the core hierarchy, built by hand
    cBasicObject = class_boot(0, 0);
    cObject = class_boot(cBasicObject, 0);
    cModule = class_boot(cObject, 0);
    cClass = class_boot(cModule, 0);
    RBASIC(cBasicObject)->klass = RBASIC(cObject)->klass = RBASIC(cModule)->klass = RBASIC(cClass)->klass = cClass;
    CX(cBasicObject)->name = str_cstr("BasicObject");
    CX(cObject)->name = str_cstr("Object");
    CX(cModule)->name = str_cstr("Module");
    CX(cClass)->name = str_cstr("Class");
    const_set(cObject, intern("BasicObject"), cBasicObject);
    const_set(cObject, intern("Object"), cObject);
    const_set(cObject, intern("Module"), cModule);
    const_set(cObject, intern("Class"), cClass);
    singleton_class(cBasicObject);
    singleton_class(cObject);
    singleton_class(cModule);
    singleton_class(cClass);
    mKernel = module_new("Kernel", 0);
    include_module(cObject, mKernel);
    mComparable = module_new("Comparable", 0);
    mEnumerable = module_new("Enumerable", 0);

    VALUE *rootv[] = {&cBasicObject, &cObject, &cModule, &cClass, &mKernel, &mComparable, &mEnumerable,
                      &main_obj, &v_stdout, &v_stderr, &v_stdin, &g_argv, &last_match};
    for (unsigned i = 0; i < sizeof rootv / sizeof *rootv; i++) gc_register(rootv[i]);

    defpriv(cBasicObject, "initialize", k_initialize, 0, -1);
    defm(cBasicObject, "==", k_eq, 1, 1);
    defm(cBasicObject, "equal?", k_eq, 1, 1);
    defm(cBasicObject, "!", k_not, 0, 0);
    defm(cBasicObject, "!=", k_neq, 1, 1);
    defm(cBasicObject, "__send__", k_send, 1, -1);
    defm(cBasicObject, "__id__", k_object_id, 0, 0);
    defm(cBasicObject, "instance_eval", k_instance_eval, 0, 3);
    defm(cBasicObject, "instance_exec", k_instance_exec, 0, -1);
    defpriv(cBasicObject, "method_missing", k_method_missing, 0, -1);
    defpriv(cBasicObject, "singleton_method_added", mod_noop, 1, 1);

    defm(mKernel, "class", k_class, 0, 0);
    defm(mKernel, "singleton_class", k_singleton_class, 0, 0);
    defm(mKernel, "eql?", k_eq, 1, 1);
    defm(mKernel, "===", k_eqq, 1, 1);
    defm(mKernel, "=~", k_match, 1, 1);
    defm(mKernel, "<=>", k_cmp, 1, 1);
    defm(mKernel, "hash", k_hash, 0, 0);
    defm(mKernel, "object_id", k_object_id, 0, 0);
    defm(mKernel, "freeze", k_freeze, 0, 0);
    defm(mKernel, "frozen?", k_frozen, 0, 0);
    defm(mKernel, "nil?", k_nil_p, 0, 0);
    defm(mKernel, "itself", k_itself, 0, 0);
    defm(mKernel, "to_s", k_to_s, 0, 0);
    defm(mKernel, "inspect", k_inspect, 0, 0);
    defm(mKernel, "is_a?", k_is_a, 1, 1);
    defm(mKernel, "kind_of?", k_is_a, 1, 1);
    defm(mKernel, "instance_of?", k_instance_of, 1, 1);
    defm(mKernel, "respond_to?", k_respond_to, 1, 2);
    defpriv(mKernel, "respond_to_missing?", k_respond_to_missing, 2, 2);
    defm(mKernel, "send", k_send, 1, -1);
    defm(mKernel, "public_send", k_public_send, 1, -1);
    defm(mKernel, "method", k_method, 1, 1);
    defm(mKernel, "public_method", k_method, 1, 1);
    defm(mKernel, "methods", k_methods, 0, 1);
    defm(mKernel, "public_methods", k_methods, 0, 1);
    defm(mKernel, "singleton_methods", k_singleton_methods, 0, 1);
    defm(mKernel, "instance_variables", k_instance_variables_hash, 0, 0);
    defm(mKernel, "instance_variable_get", k_ivar_get, 1, 1);
    defm(mKernel, "instance_variable_set", k_ivar_set, 2, 2);
    defm(mKernel, "instance_variable_defined?", k_ivar_defined, 1, 1);
    defm(mKernel, "dup", k_dup, 0, 0);
    defm(mKernel, "clone", k_clone, 0, 1);
    defm(mKernel, "extend", k_extend, 1, -1);
    defm(mKernel, "define_singleton_method", k_define_singleton_method, 1, 2);
    defm(mKernel, "enum_for", k_enum_for, 0, -1);
    defm(mKernel, "to_enum", k_enum_for, 0, -1);

    defm(cModule, "name", mod_name, 0, 0);
    defm(cModule, "to_s", mod_to_s, 0, 0);
    defm(cModule, "inspect", mod_to_s, 0, 0);
    defm(cModule, "===", mod_eqq, 1, 1);
    defm(cModule, "==", k_eq, 1, 1);
    defm(cModule, "<", mod_lt, 1, 1);
    defm(cModule, "<=", mod_le, 1, 1);
    defm(cModule, ">", mod_gt, 1, 1);
    defm(cModule, ">=", mod_ge, 1, 1);
    defm(cModule, "hash", mod_hash, 0, 0);
    defm(cModule, "ancestors", mod_ancestors, 0, 0);
    defm(cModule, "instance_methods", mod_instance_methods, 0, 1);
    defm(cModule, "public_instance_methods", mod_instance_methods, 0, 1);
    defm(cModule, "private_instance_methods", mod_private_instance_methods, 0, 1);
    defm(cModule, "method_defined?", mod_method_defined, 1, 2);
    defm(cModule, "public_method_defined?", mod_method_defined, 1, 2);
    defm(cModule, "private_method_defined?", mod_private_method_defined, 1, 2);
    defm(cModule, "instance_method", mod_instance_method, 1, 1);
    defm(cModule, "attr_accessor", mod_attr_accessor, 0, -1);
    defm(cModule, "attr_reader", mod_attr_reader, 0, -1);
    defm(cModule, "attr", mod_attr_reader, 0, -1);
    defm(cModule, "attr_writer", mod_attr_writer, 0, -1);
    defm(cModule, "include", mod_include, 1, -1);
    defm(cModule, "prepend", mod_prepend, 1, -1);
    defm(cModule, "include?", mod_include_p, 1, 1);
    defm(cModule, "included_modules", mod_included_modules, 0, 0);
    defpriv(cModule, "included", mod_noop, 1, 1);
    defpriv(cModule, "extended", mod_noop, 1, 1);
    defpriv(cModule, "prepended", mod_noop, 1, 1);
    defpriv(cModule, "method_added", mod_noop, 1, 1);
    defm(cModule, "private", mod_private, 0, -1);
    defm(cModule, "public", mod_public, 0, -1);
    defm(cModule, "protected", mod_protected, 0, -1);
    defm(cModule, "module_function", mod_module_function, 0, -1);
    defm(cModule, "private_class_method", mod_private_class_method, 0, -1);
    defm(cModule, "public_class_method", mod_public_class_method, 0, -1);
    defm(cModule, "private_constant", mod_noop, 0, -1);
    defm(cModule, "public_constant", mod_noop, 0, -1);
    defm(cModule, "define_method", mod_define_method, 1, 2);
    defm(cModule, "alias_method", mod_alias_method, 2, 2);
    defm(cModule, "remove_method", mod_remove_method, 0, -1);
    defm(cModule, "undef_method", mod_undef_method, 0, -1);
    defm(cModule, "const_get", mod_const_get, 1, 2);
    defm(cModule, "const_set", mod_const_set, 2, 2);
    defm(cModule, "const_defined?", mod_const_defined, 1, 2);
    defm(cModule, "constants", mod_constants, 0, 1);
    defm(cModule, "class_variable_get", mod_cvar_get, 1, 1);
    defm(cModule, "class_variable_set", mod_cvar_set, 2, 2);
    defm(cModule, "class_variable_defined?", mod_cvar_defined, 1, 1);
    defm(cModule, "class_variables", mod_class_variables, 0, 1);
    defm(cModule, "module_eval", mod_module_eval, 0, 3);
    defm(cModule, "class_eval", mod_module_eval, 0, 3);
    defm(cModule, "module_exec", mod_class_exec, 0, -1);
    defm(cModule, "class_exec", mod_class_exec, 0, -1);
    defm(cModule, "instance_variable_get", mod_instance_variable_get, 1, 1);
    defm(cModule, "freeze", mod_freeze, 0, 0);
    defs(cModule, "new", mod_module_new, 0, 0);

    defm(cClass, "new", cls_new, 0, -1);
    defm(cClass, "allocate", cls_allocate, 0, 0);
    defm(cClass, "superclass", cls_superclass, 0, 0);
    defm(cClass, "subclasses", cls_subclasses, 0, 0);
    defpriv(cClass, "inherited", cls_inherited, 1, 1);
    defm(cClass, "instance_methods", cls_instance_methods_false, 0, 1);
    defs(cClass, "new", cls_class_new, 0, 1);

    cMethod = class_new(cObject, "Method", 0);
    defm(cMethod, "call", meth_call, 0, -1);
    defm(cMethod, "()", meth_call, 0, -1);
    defm(cMethod, "[]", meth_call, 0, -1);
    defm(cMethod, "===", meth_call, 0, -1);
    defm(cMethod, "to_proc", meth_to_proc, 0, 0);
    defm(cMethod, "arity", meth_arity, 0, 0);
    defm(cMethod, "name", meth_name, 0, 0);
    defm(cMethod, "owner", meth_owner, 0, 0);
    defm(cMethod, "receiver", meth_receiver, 0, 0);
    defm(cMethod, "unbind", meth_unbind, 0, 0);
    defm(cMethod, "bind", meth_bind, 1, 1);
    defm(cMethod, "inspect", meth_inspect, 0, 0);
    defm(cMethod, "to_s", meth_inspect, 0, 0);
    defm(cMethod, "parameters", meth_parameters, 0, 0);
    defm(cMethod, "source_location", meth_source_location, 0, 0);
    const_set(cObject, intern("UnboundMethod"), cMethod);
    gc_register(&cMethod);
    (void)errinfo;
}
