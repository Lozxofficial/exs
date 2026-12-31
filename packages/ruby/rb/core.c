// Exceptions, Range, Proc, nil/true/false, Kernel functions, Time, Random,
// Process, GC, and the common IDs.
#include "ruby.h"

#define NARGS VALUE self, int argc, VALUE *argv, VALUE blk
#define UNUSED (void)argc, (void)argv, (void)blk

extern VALUE errinfo;
uint64_t rng_next(void);
void rng_seed(uint64_t s);

ID id_each, id_call, id_to_s, id_inspect, id_eq, id_eqq, id_eql, id_hash, id_cmp, id_plus, id_minus, id_mul,
    id_div, id_mod, id_lt, id_le, id_gt, id_ge, id_aref, id_aset, id_initialize, id_method_missing, id_to_ary,
    id_to_a, id_to_str, id_to_proc, id_coerce, id_respond_to, id_new, id_message, id_succ, id_to_i, id_to_f,
    id_pow, id_ltlt, id_neq, id_not, id_and, id_or, id_xor, id_uminus, id_inherited, id_included, id_extended,
    id_to_h, id_backtrace, id_exception, id_size, id_length, id_lambda, id_initialize_copy, id_match,
    id_respond_to_missing, id_method_added, id_const_missing, id_to_sym;

void ids_init(void) {
    id_each = intern("each");
    id_call = intern("call");
    id_to_s = intern("to_s");
    id_inspect = intern("inspect");
    id_eq = intern("==");
    id_eqq = intern("===");
    id_eql = intern("eql?");
    id_hash = intern("hash");
    id_cmp = intern("<=>");
    id_plus = intern("+");
    id_minus = intern("-");
    id_mul = intern("*");
    id_div = intern("/");
    id_mod = intern("%");
    id_lt = intern("<");
    id_le = intern("<=");
    id_gt = intern(">");
    id_ge = intern(">=");
    id_aref = intern("[]");
    id_aset = intern("[]=");
    id_initialize = intern("initialize");
    id_method_missing = intern("method_missing");
    id_to_ary = intern("to_ary");
    id_to_a = intern("to_a");
    id_to_str = intern("to_str");
    id_to_proc = intern("to_proc");
    id_coerce = intern("coerce");
    id_respond_to = intern("respond_to?");
    id_new = intern("new");
    id_message = intern("message");
    id_succ = intern("succ");
    id_to_i = intern("to_i");
    id_to_f = intern("to_f");
    id_pow = intern("**");
    id_ltlt = intern("<<");
    id_neq = intern("!=");
    id_not = intern("!");
    id_and = intern("&");
    id_or = intern("|");
    id_xor = intern("^");
    id_uminus = intern("-@");
    id_inherited = intern("inherited");
    id_included = intern("included");
    id_extended = intern("extended");
    id_to_h = intern("to_h");
    id_backtrace = intern("backtrace");
    id_exception = intern("exception");
    id_size = intern("size");
    id_length = intern("length");
    id_lambda = intern("lambda");
    id_initialize_copy = intern("initialize_copy");
    id_match = intern("=~");
    id_respond_to_missing = intern("respond_to_missing?");
    id_method_added = intern("method_added");
    id_const_missing = intern("const_missing");
    id_to_sym = intern("to_sym");
}

// ===================== exceptions =====================
static VALUE ex_initialize(NARGS) {
    (void)blk;
    ivar_set(self, intern("@message"), argc ? argv[0] : Qnil);
    return Qnil;
}

static VALUE ex_s_exception(NARGS) { return funcallv(self, id_new, argc, argv, blk); }

static VALUE ex_exception(NARGS) {
    (void)blk;
    if (!argc || argv[0] == self) return self;
    VALUE e = funcall(self, intern("clone"), 0);
    CK(e);
    ivar_set(e, intern("@message"), argv[0]);
    return e;
}

static VALUE ex_to_s(NARGS) {
    UNUSED;
    VALUE m = ivar_get(self, intern("@message"));
    if (m == Qnil) return class_name(obj_class(self));
    if (STRING_P(m)) return m;
    return obj_to_s(m);
}

static VALUE ex_message(NARGS) {
    UNUSED;
    return funcall(self, id_to_s, 0);
}

static VALUE ex_detailed_message(NARGS) {
    (void)blk;
    VALUE m = funcall(self, id_message, 0);
    CK(m);
    bool hl = false;
    if (argc && HASH_P(argv[argc - 1])) {
        VALUE v;
        if (hash_lookup(argv[argc - 1], SYM("highlight"), &v)) hl = RTEST(v);
    }
    (void)hl;
    VALUE s = str_dup(m);
    str_cats(s, " (");
    str_append(s, class_name(obj_class(self)));
    str_cats(s, ")");
    return s;
}

static VALUE ex_full_message(NARGS) {
    UNUSED;
    VALUE bt = ivar_get(self, intern("@__backtrace"));
    VALUE m = funcall(self, id_message, 0);
    CK(m);
    VALUE s = str_new("", 0);
    if (ARRAY_P(bt) && RARY(bt)->len) {
        str_append(s, RARY(bt)->ptr[0]);
        str_cats(s, ": ");
    }
    str_append(s, m);
    str_cats(s, " (");
    str_append(s, class_name(obj_class(self)));
    str_cats(s, ")");
    if (ARRAY_P(bt))
        for (long i = 1; i < RARY(bt)->len; i++) {
            str_cats(s, "\n\tfrom ");
            str_append(s, RARY(bt)->ptr[i]);
        }
    return s;
}

static VALUE ex_inspect(NARGS) {
    UNUSED;
    VALUE m = funcall(self, id_to_s, 0);
    CK(m);
    VALUE cn = class_name(obj_class(self));
    if (!STRING_P(m) || RSTR(m)->len == 0) return cn;
    VALUE s = str_cstr("#<");
    str_append(s, cn);
    str_cats(s, ": ");
    str_append(s, m);
    str_cats(s, ">");
    return s;
}

static VALUE ex_backtrace(NARGS) {
    UNUSED;
    return ivar_get(self, intern("@__backtrace"));
}

static VALUE ex_set_backtrace(NARGS) {
    UNUSED;
    VALUE bt = argv[0];
    if (STRING_P(bt)) bt = ary_from(1, &bt);
    ivar_set(self, intern("@__backtrace"), bt);
    return bt;
}

static VALUE ex_cause(NARGS) { UNUSED; return ivar_get(self, intern("@cause")); }

static VALUE ex_eq(NARGS) {
    UNUSED;
    VALUE o = argv[0];
    if (o == self) return Qtrue;
    if (obj_class(o) != obj_class(self)) return Qfalse;
    VALUE a = funcall(self, id_message, 0), b = funcall(o, id_message, 0);
    CK(a);
    CK(b);
    return rb_equal(a, b);
}

static VALUE ex_ivar_reader(VALUE self, const char *iv) { return ivar_get(self, intern(iv)); }
static VALUE nameerr_name(NARGS) { UNUSED; return ex_ivar_reader(self, "@name"); }
static VALUE nameerr_receiver(NARGS) { UNUSED; return ex_ivar_reader(self, "@receiver"); }
static VALUE keyerr_key(NARGS) { UNUSED; return ex_ivar_reader(self, "@key"); }
static VALUE stopiter_result(NARGS) { UNUSED; return ex_ivar_reader(self, "@result"); }

static VALUE nameerr_init(NARGS) {
    (void)blk;
    ivar_set(self, intern("@message"), argc > 0 ? argv[0] : Qnil);
    int n = argc;
    if (n && HASH_P(argv[n - 1])) {
        VALUE v;
        if (hash_lookup(argv[n - 1], SYM("receiver"), &v)) ivar_set(self, intern("@receiver"), v);
        if (hash_lookup(argv[n - 1], SYM("key"), &v)) ivar_set(self, intern("@key"), v);
        n--;
    }
    if (n > 1) ivar_set(self, intern("@name"), argv[1]);
    return Qnil;
}

static VALUE sysexit_init(NARGS) {
    (void)blk;
    VALUE status = INT2FIX(0), msg = str_cstr("exit");
    int i = 0;
    if (i < argc && (FIXNUM_P(argv[i]) || argv[i] == Qtrue || argv[i] == Qfalse)) {
        status = argv[i] == Qtrue ? INT2FIX(0) : argv[i] == Qfalse ? INT2FIX(1) : argv[i];
        i++;
    }
    if (i < argc) msg = argv[i];
    ivar_set(self, intern("@message"), msg);
    ivar_set(self, intern("@status"), status);
    return Qnil;
}
static VALUE sysexit_status(NARGS) { UNUSED; return ex_ivar_reader(self, "@status"); }
static VALUE sysexit_success(NARGS) { UNUSED; return BOOL(ex_ivar_reader(self, "@status") == INT2FIX(0)); }

static VALUE frozen_receiver(NARGS) { UNUSED; return ex_ivar_reader(self, "@receiver"); }

static VALUE exc_class(const char *name, VALUE super, VALUE under) {
    VALUE c = class_new(super, name, under ? under : 0);
    return c;
}

VALUE mErrnoMod;
static VALUE cSystemCallError;

static VALUE errno_class(int e) {
    const char *nm = e == ENOENT ? "ENOENT" : e == EACCES ? "EACCES" : e == EEXIST ? "EEXIST" : e == EISDIR ? "EISDIR"
                   : e == ENOTDIR ? "ENOTDIR" : e == ENOTEMPTY ? "ENOTEMPTY" : e == EINVAL ? "EINVAL" : e == EPIPE ? "EPIPE"
                   : e == EBADF ? "EBADF" : 0;
    VALUE c;
    if (nm && const_get_at(mErrnoMod, intern(nm), &c)) return c;
    return cSystemCallError;
}

VALUE raise_errno(int e, const char *where, const char *path) {
    return rb_raise(errno_class(e), "%s @ %s - %s", strerror(e), where, path);
}

void init_exceptions(void) {
    cException = exc_class("Exception", cObject, 0);
    VALUE c = cException;
    defs(c, "exception", ex_s_exception, 0, -1);
    defpriv(c, "initialize", ex_initialize, 0, 1);
    defm(c, "exception", ex_exception, 0, 1);
    defm(c, "to_s", ex_to_s, 0, 0);
    defm(c, "message", ex_message, 0, 0);
    defm(c, "detailed_message", ex_detailed_message, 0, 1);
    defm(c, "full_message", ex_full_message, 0, 1);
    defm(c, "inspect", ex_inspect, 0, 0);
    defm(c, "backtrace", ex_backtrace, 0, 0);
    defm(c, "set_backtrace", ex_set_backtrace, 1, 1);
    defm(c, "cause", ex_cause, 0, 0);
    defm(c, "==", ex_eq, 1, 1);

    VALUE noMem = exc_class("NoMemoryError", cException, 0);
    (void)noMem;
    cScriptError = exc_class("ScriptError", cException, 0);
    cLoadError = exc_class("LoadError", cScriptError, 0);
    cNotImplementedError = exc_class("NotImplementedError", cScriptError, 0);
    cSyntaxError = exc_class("SyntaxError", cScriptError, 0);
    cSecurityError = exc_class("SecurityError", cException, 0);
    cSignalException = exc_class("SignalException", cException, 0);
    cInterrupt = exc_class("Interrupt", cSignalException, 0);
    cSystemExit = exc_class("SystemExit", cException, 0);
    defpriv(cSystemExit, "initialize", sysexit_init, 0, 2);
    defm(cSystemExit, "status", sysexit_status, 0, 0);
    defm(cSystemExit, "success?", sysexit_success, 0, 0);
    cSystemStackError = exc_class("SystemStackError", cException, 0);
    cStandardError = exc_class("StandardError", cException, 0);
    VALUE se = cStandardError;
    cArgumentError = exc_class("ArgumentError", se, 0);
    cUncaughtThrowError = exc_class("UncaughtThrowError", cArgumentError, 0);
    cEncodingError = exc_class("EncodingError", se, 0);
    cFiberError = exc_class("FiberError", se, 0);
    cIOError = exc_class("IOError", se, 0);
    cEOFError = exc_class("EOFError", cIOError, 0);
    cIndexError = exc_class("IndexError", se, 0);
    cKeyError = exc_class("KeyError", cIndexError, 0);
    defpriv(cKeyError, "initialize", nameerr_init, 0, -1);
    defm(cKeyError, "key", keyerr_key, 0, 0);
    defm(cKeyError, "receiver", nameerr_receiver, 0, 0);
    cStopIteration = exc_class("StopIteration", cIndexError, 0);
    defm(cStopIteration, "result", stopiter_result, 0, 0);
    exc_class("ClosedQueueError", cStopIteration, 0);
    cLocalJumpError = exc_class("LocalJumpError", se, 0);
    cNameError = exc_class("NameError", se, 0);
    defpriv(cNameError, "initialize", nameerr_init, 0, -1);
    defm(cNameError, "name", nameerr_name, 0, 0);
    defm(cNameError, "receiver", nameerr_receiver, 0, 0);
    cNoMethodError = exc_class("NoMethodError", cNameError, 0);
    cRangeError = exc_class("RangeError", se, 0);
    cFloatDomainError = exc_class("FloatDomainError", cRangeError, 0);
    cRegexpError = exc_class("RegexpError", se, 0);
    cRuntimeError = exc_class("RuntimeError", se, 0);
    cFrozenError = exc_class("FrozenError", cRuntimeError, 0);
    defpriv(cFrozenError, "initialize", nameerr_init, 0, -1);
    defm(cFrozenError, "receiver", frozen_receiver, 0, 0);
    cSystemCallError = exc_class("SystemCallError", se, 0);
    cThreadError = exc_class("ThreadError", se, 0);
    cTypeError = exc_class("TypeError", se, 0);
    cZeroDivisionError = exc_class("ZeroDivisionError", se, 0);
    cNoMatchingPatternError = exc_class("NoMatchingPatternError", se, 0);
    VALUE nmpk = exc_class("NoMatchingPatternKeyError", cNoMatchingPatternError, 0);
    defpriv(nmpk, "initialize", nameerr_init, 0, -1);
    defm(nmpk, "key", keyerr_key, 0, 0);
    mErrnoMod = module_new("Errno", 0);
    cErrno = mErrnoMod;
    static const char *errs[] = {"ENOENT", "EACCES", "EEXIST", "EISDIR", "ENOTDIR", "ENOTEMPTY", "EINVAL", "EPIPE", "EBADF"};
    for (unsigned i = 0; i < sizeof errs / sizeof *errs; i++) exc_class(errs[i], cSystemCallError, mErrnoMod);
    VALUE *roots[] = {&cException, &cScriptError, &cLoadError, &cNotImplementedError, &cSyntaxError, &cSecurityError,
                      &cSignalException, &cInterrupt, &cSystemExit, &cSystemStackError, &cStandardError,
                      &cArgumentError, &cUncaughtThrowError, &cEncodingError, &cFiberError, &cIOError, &cEOFError,
                      &cIndexError, &cKeyError, &cStopIteration, &cLocalJumpError, &cNameError, &cNoMethodError,
                      &cRangeError, &cFloatDomainError, &cRegexpError, &cRuntimeError, &cFrozenError, &cThreadError,
                      &cTypeError, &cZeroDivisionError, &cNoMatchingPatternError, &mErrnoMod, &cSystemCallError};
    for (unsigned i = 0; i < sizeof roots / sizeof *roots; i++) gc_register(roots[i]);
}

// ===================== Range =====================
VALUE range_new(VALUE b, VALUE e, bool excl) {
    if (b != Qnil && e != Qnil && !(FIXNUM_P(b) && FIXNUM_P(e))) {
        int c;
        VALUE r = rb_cmp(b, e, &c);
        if (r == Qundef) {
            unw.kind = U_NONE;
            r = Qnil;
        }
        if (r == Qnil) return rb_raise(cArgumentError, "bad value for range");
    }
    VALUE r = obj_alloc(T_RANGE, cRange);
    RRANGE(r)->beg = b;
    RRANGE(r)->end = e;
    if (excl) RBASIC(r)->flags |= FL_EXCL;
    RBASIC(r)->flags |= FL_FROZEN;
    return r;
}

bool range_bounds(VALUE r, long len, long *beg, long *cnt) {
    VALUE bv = RRANGE(r)->beg, ev = RRANGE(r)->end;
    long b = bv == Qnil ? 0 : FIXNUM_P(bv) ? FIX2LONG(bv) : FLOAT_P(bv) ? (long)FLOATV(bv) : 0;
    long e;
    if (ev == Qnil) e = len;
    else {
        e = FIXNUM_P(ev) ? FIX2LONG(ev) : FLOAT_P(ev) ? (long)FLOATV(ev) : len;
        if (e < 0) e += len;
        if (!(RBASIC(r)->flags & FL_EXCL)) e++;
    }
    if (b < 0) b += len;
    if (b < 0 || b > len) return false;
    if (e > len) e = len;
    *beg = b;
    *cnt = e - b < 0 ? 0 : e - b;
    return true;
}

static VALUE rg_s_new(NARGS) {
    (void)blk, (void)self;
    return range_new(argv[0], argv[1], argc > 2 && RTEST(argv[2]));
}
static VALUE rg_begin(NARGS) { UNUSED; return RRANGE(self)->beg; }
static VALUE rg_end(NARGS) { UNUSED; return RRANGE(self)->end; }
static VALUE rg_excl(NARGS) { UNUSED; return BOOL(RBASIC(self)->flags & FL_EXCL); }

static VALUE rg_eq(NARGS) {
    UNUSED;
    VALUE o = argv[0];
    if (!RANGE_P(o)) return Qfalse;
    if ((RBASIC(o)->flags & FL_EXCL) != (RBASIC(self)->flags & FL_EXCL)) return Qfalse;
    VALUE r = rb_equal(RRANGE(self)->beg, RRANGE(o)->beg);
    if (r != Qtrue) return r;
    return rb_equal(RRANGE(self)->end, RRANGE(o)->end);
}

static VALUE rg_hash(NARGS) { UNUSED; return INT2FIX((intptr_t)(obj_hash(self) >> 3)); }

static VALUE rg_str(VALUE self, ID conv) {
    VALUE s = str_new("", 0);
    if (RRANGE(self)->beg != Qnil || conv == id_to_s) {
        VALUE b = funcall(RRANGE(self)->beg, conv, 0);
        CK(b);
        str_append(s, b);
    }
    str_cats(s, (RBASIC(self)->flags & FL_EXCL) ? "..." : "..");
    if (RRANGE(self)->end != Qnil || conv == id_to_s) {
        VALUE e = funcall(RRANGE(self)->end, conv, 0);
        CK(e);
        str_append(s, e);
    }
    return s;
}
static VALUE rg_to_s(NARGS) { UNUSED; return rg_str(self, id_to_s); }
static VALUE rg_inspect(NARGS) { UNUSED; return rg_str(self, id_inspect); }

// cover?: beg <= v and v < / <= end
static VALUE range_cover(VALUE self, VALUE v) {
    VALUE b = RRANGE(self)->beg, e = RRANGE(self)->end;
    int c;
    if (b != Qnil) {
        VALUE r = rb_cmp(b, v, &c);
        CK(r);
        if (r == Qnil || c > 0) return Qfalse;
    }
    if (e != Qnil) {
        VALUE r = rb_cmp(v, e, &c);
        CK(r);
        if (r == Qnil) return Qfalse;
        if ((RBASIC(self)->flags & FL_EXCL) ? c >= 0 : c > 0) return Qfalse;
    }
    return Qtrue;
}

static VALUE rg_cover(NARGS) {
    UNUSED;
    VALUE v = argv[0];
    if (RANGE_P(v)) {
        VALUE a = RRANGE(v)->beg, z = RRANGE(v)->end;
        if (a != Qnil) {
            VALUE r = range_cover(self, a);
            if (r != Qtrue) return r;
        } else if (RRANGE(self)->beg != Qnil) return Qfalse;
        if (z == Qnil) return BOOL(RRANGE(self)->end == Qnil);
        if ((RBASIC(v)->flags & FL_EXCL) && !(RBASIC(self)->flags & FL_EXCL) && INTEGER_P(z)) {
            VALUE zz = funcall(z, id_minus, 1, INT2FIX(1));
            CK(zz);
            return range_cover(self, zz);
        }
        if ((RBASIC(v)->flags & FL_EXCL) == (RBASIC(self)->flags & FL_EXCL) || !(RBASIC(v)->flags & FL_EXCL)) {
            if ((RBASIC(self)->flags & FL_EXCL) && !(RBASIC(v)->flags & FL_EXCL)) return range_cover(self, z);
            int c;
            if (RRANGE(self)->end == Qnil) return Qtrue;
            VALUE r = rb_cmp(z, RRANGE(self)->end, &c);
            CK(r);
            return BOOL(r == Qtrue && c <= 0);
        }
        return range_cover(self, z);
    }
    return range_cover(self, v);
}

static VALUE rg_include(NARGS) {
    UNUSED;
    VALUE v = argv[0], b = RRANGE(self)->beg;
    if (STRING_P(b) && STRING_P(v) && RSTR(b)->len == 1 && RRANGE(self)->end != Qnil &&
        STRING_P(RRANGE(self)->end) && RSTR(RRANGE(self)->end)->len == 1 && RSTR(v)->len != 1)
        return Qfalse;
    return range_cover(self, v);
}

static VALUE rg_size(NARGS) {
    UNUSED;
    VALUE b = RRANGE(self)->beg, e = RRANGE(self)->end;
    if (!INTEGER_P(b) && !FLOAT_P(b)) {
        if (b == Qnil && (INTEGER_P(e) || FLOAT_P(e))) return rb_raise(cTypeError, "can't iterate from NilClass");
        if (b == Qnil) return Qnil;
        return rb_raise(cTypeError, "can't iterate from %s", obj_cname(b));
    }
    if (e == Qnil) return flo_new(INFINITY);
    if (FIXNUM_P(b) && FIXNUM_P(e)) {
        long n = FIX2LONG(e) - FIX2LONG(b) + ((RBASIC(self)->flags & FL_EXCL) ? 0 : 1);
        return INT2FIX(n < 0 ? 0 : n);
    }
    double bd, ed;
    num_coerce_dbl(b, &bd);
    if (!num_coerce_dbl(e, &ed)) return Qnil;
    if (isinf(ed)) return flo_new(INFINITY);
    double n = floor(ed - bd);
    if (!(RBASIC(self)->flags & FL_EXCL) || bd + n < ed) n += 1;
    return n < 0 ? INT2FIX(0) : dbl_to_int(n);
}

static VALUE rg_to_a(NARGS) {
    (void)argc, (void)argv;
    VALUE b = RRANGE(self)->beg, e = RRANGE(self)->end;
    if (e == Qnil) return rb_raise(cRangeError, "cannot convert endless range to an array");
    if (FIXNUM_P(b) && FIXNUM_P(e)) {
        long lo = FIX2LONG(b), hi = FIX2LONG(e) - ((RBASIC(self)->flags & FL_EXCL) ? 1 : 0);
        VALUE a = ary_new_cap(hi >= lo ? hi - lo + 1 : 0);
        for (long i = lo; i <= hi; i++) ary_push(a, INT2FIX(i));
        return a;
    }
    // generic: Enumerable#to_a from the prelude
    return funcallv(self, intern("__enum_to_a"), 0, 0, blk);
}

static VALUE rg_first(NARGS) {
    (void)blk;
    VALUE b = RRANGE(self)->beg;
    if (!argc) {
        if (b == Qnil) return rb_raise(cRangeError, "cannot get the first element of beginless range");
        return b;
    }
    long n;
    if (!to_long(argv[0], &n)) return Qundef;
    if (n < 0) return rb_raise(cArgumentError, "negative array size (or size too big)");
    if (FIXNUM_P(b) && (FIXNUM_P(RRANGE(self)->end) || RRANGE(self)->end == Qnil)) {
        VALUE a = ary_new();
        long hi = RRANGE(self)->end == Qnil ? FIX_MAX : FIX2LONG(RRANGE(self)->end) - ((RBASIC(self)->flags & FL_EXCL) ? 1 : 0);
        for (long i = FIX2LONG(b); i <= hi && RARY(a)->len < n; i++) ary_push(a, INT2FIX(i));
        return a;
    }
    return funcall(self, intern("__enum_first"), 1, argv[0]);
}

static VALUE rg_last(NARGS) {
    (void)blk;
    VALUE e = RRANGE(self)->end;
    if (!argc) {
        if (e == Qnil) return rb_raise(cRangeError, "cannot get the last element of endless range");
        return e;
    }
    VALUE a = rg_to_a(self, 0, 0, Qnil);
    CK(a);
    long n = FIX2LONG(argv[0]), len = RARY(a)->len;
    if (n > len) n = len;
    return ary_from(n, RARY(a)->ptr + len - n);
}

// ===================== Proc =====================
static VALUE pr_call(NARGS) { return proc_call_self(self, RPROC(self)->self, argc, argv, blk, 0); }
static VALUE pr_to_proc(NARGS) { UNUSED; return self; }
static VALUE pr_lambda_p(NARGS) { UNUSED; return BOOL(RBASIC(self)->flags & FL_LAMBDA); }

static int proc_iseq_arity(Iseq *is, bool lambda) {
    int req = is->req + is->post;
    bool kwreq = false;
    for (int i = 0; i < is->nkw; i++) kwreq |= is->kwreq[i];
    if (kwreq) req++;
    if (is->rest >= 0 || (lambda && is->opt > 0) || (!lambda && is->opt > 0 && !is->auto_splat))
        return -req - 1;
    if (!lambda && is->opt > 0) return -req - 1;
    return req;
}

static VALUE pr_arity(NARGS) {
    UNUSED;
    RProc *p = RPROC(self);
    if (!p->iseq) {
        if (SYMBOL_P(p->self)) return INT2FIX(-2);
        return funcall(p->self, intern("arity"), 0);
    }
    bool lambda = RBASIC(self)->flags & FL_LAMBDA;
    Iseq *is = p->iseq;
    if (!lambda && is->opt == 0 && is->rest < 0 && is->req + is->post > 0 && is->npos == 0) return INT2FIX(0);
    return INT2FIX(proc_iseq_arity(is, lambda));
}

static VALUE pr_parameters(NARGS) {
    UNUSED;
    RProc *p = RPROC(self);
    if (!p->iseq) return ary_new();
    bool lambda = RBASIC(self)->flags & FL_LAMBDA;
    Iseq *is = p->iseq;
    VALUE a = ary_new();
    for (int i = 0; i < is->npos; i++) {
        int li = is->pos[i];
        const char *kind = i < is->req ? (lambda ? "req" : "opt") : i < is->req + is->opt ? "opt" : (lambda ? "req" : "opt");
        VALUE pair = ary_new();
        ary_push(pair, SYM(kind));
        if (is->lnames && is->lnames[li] && id_name(is->lnames[li])[0] != '*') ary_push(pair, ID2SYM(is->lnames[li]));
        ary_push(a, pair);
        if (i == is->req + is->opt - 1 && is->rest >= 0) {
        }
    }
    if (is->rest >= 0) ary_push(a, ary_new2(SYM("rest"), ID2SYM(is->lnames[is->rest])));
    for (int i = 0; i < is->nkw; i++) ary_push(a, ary_new2(SYM(is->kwreq[i] ? "keyreq" : "key"), ID2SYM(is->kwn[i])));
    if (is->kwrest >= 0) ary_push(a, ary_new2(SYM("keyrest"), ID2SYM(is->lnames[is->kwrest])));
    if (is->block >= 0) ary_push(a, ary_new2(SYM("block"), ID2SYM(is->lnames[is->block])));
    return a;
}

static VALUE pr_inspect(NARGS) {
    UNUSED;
    RProc *p = RPROC(self);
    char buf[512];
    const char *lam = (RBASIC(self)->flags & FL_LAMBDA) ? " (lambda)" : "";
    if (p->iseq) snprintf(buf, sizeof buf, "#<Proc:0x%016lx %s:%d%s>", (unsigned long)self, p->iseq->file, p->iseq->first_line, lam);
    else if (SYMBOL_P(p->self)) snprintf(buf, sizeof buf, "#<Proc:0x%016lx(&:%s)%s>", (unsigned long)self, id_name(SYM2ID(p->self)), lam);
    else snprintf(buf, sizeof buf, "#<Proc:0x%016lx (lambda)>", (unsigned long)self);
    return str_cstr(buf);
}

static VALUE pr_s_new(NARGS) {
    UNUSED;
    (void)self;
    if (blk == Qnil) return rb_raise(cArgumentError, "tried to create Proc object without a block");
    return blk;
}

static VALUE pr_eq(NARGS) { UNUSED; return BOOL(self == argv[0]); }

// ===================== nil, true, false =====================
static VALUE nil_to_s(NARGS) { UNUSED; (void)self; return str_new("", 0); }
static VALUE nil_to_a(NARGS) { UNUSED; (void)self; return ary_new(); }
static VALUE nil_to_h(NARGS) { UNUSED; (void)self; return hash_new(); }
static VALUE nil_to_i(NARGS) { UNUSED; (void)self; return INT2FIX(0); }
static VALUE nil_to_f(NARGS) { UNUSED; (void)self; return flo_new(0.0); }
static VALUE nil_inspect(NARGS) { UNUSED; (void)self; return str_cstr("nil"); }
static VALUE nil_and(NARGS) { UNUSED; (void)self; return Qfalse; }
static VALUE nil_or(NARGS) { UNUSED; (void)self; return BOOL(RTEST(argv[0])); }
static VALUE true_to_s(NARGS) { UNUSED; (void)self; return str_cstr("true"); }
static VALUE true_and(NARGS) { UNUSED; (void)self; return BOOL(RTEST(argv[0])); }
static VALUE true_or(NARGS) { UNUSED; (void)self; return Qtrue; }
static VALUE true_xor(NARGS) { UNUSED; (void)self; return BOOL(!RTEST(argv[0])); }
static VALUE false_to_s(NARGS) { UNUSED; (void)self; return str_cstr("false"); }

// ===================== Kernel =====================
VALUE enum_for(VALUE obj, const char *meth, int argc, VALUE *argv) {
    VALUE en = const_lookup(cObject, intern("Enumerator"), false);
    CK(en);
    VALUE args[3] = {obj, SYM(meth), ary_from(argc, argv)};
    return funcallv(en, intern("__for"), 3, args, Qnil);
}

static VALUE k_block_given(NARGS) {
    UNUSED;
    (void)self;
    return BOOL(cf >= frames && cf->block != Qnil);
}

static VALUE k_lambda(NARGS) {
    UNUSED;
    (void)self;
    if (blk == Qnil) return rb_raise(cArgumentError, "tried to create Proc object without a block");
    if (RPROC(blk)->iseq && !(RBASIC(blk)->flags & FL_LAMBDA)) {
        RBASIC(blk)->flags |= FL_LAMBDA;
        RPROC(blk)->brk = new_id();
    }
    return blk;
}

static VALUE k_proc(NARGS) { return pr_s_new(self, argc, argv, blk); }

static VALUE k_raise(NARGS) {
    (void)blk, (void)self;
    VALUE cause = Qundef;
    if (argc && HASH_P(argv[argc - 1])) {
        VALUE v;
        if (hash_lookup(argv[argc - 1], SYM("cause"), &v)) {
            cause = v;
            argc--;
        }
    }
    VALUE exc;
    if (argc == 0) {
        if (errinfo != Qnil) return raise_exc(errinfo);
        exc = exc_new(cRuntimeError, "unhandled exception");
    } else if (STRING_P(argv[0]) && argc == 1) {
        exc = exc_new_str(cRuntimeError, argv[0]);
    } else {
        if (!respond_to(argv[0], id_exception, true)) return rb_raise(cTypeError, "exception class/object expected");
        exc = funcallv(argv[0], id_exception, argc > 1 ? 1 : 0, argv + 1, Qnil);
        CK(exc);
        if (!obj_is_kind_of(exc, cException)) return rb_raise(cTypeError, "exception object expected");
        if (argc > 2) ivar_set(exc, intern("@__backtrace"), argv[2]);
    }
    if (cause != Qundef) ivar_set(exc, intern("@cause"), cause);
    else if (errinfo != Qnil && errinfo != exc && !ivar_defined(exc, intern("@cause")))
        ivar_set(exc, intern("@cause"), errinfo);
    return raise_exc(exc);
}

static VALUE catch_tags;

static VALUE k_catch(NARGS) {
    (void)self;
    VALUE tag = argc ? argv[0] : rb_obj_alloc(cObject);
    ary_push(catch_tags, tag);
    long depth = RARY(catch_tags)->len;
    VALUE v = yield1(blk, tag);
    RARY(catch_tags)->len = depth - 1;
    if (v == Qundef && unw.kind == U_THROW && unw.ttag == tag) {
        v = unw.val;
        unw.kind = U_NONE;
        unw.val = Qnil;
        unw.ttag = Qnil;
    }
    return v;
}

static VALUE k_throw(NARGS) {
    (void)blk, (void)self;
    VALUE tag = argv[0];
    bool found = false;
    for (long i = RARY(catch_tags)->len - 1; i >= 0; i--) {
        VALUE t = RARY(catch_tags)->ptr[i];
        if (t == tag || (!SYMBOL_P(t) && !FIXNUM_P(t) && rb_equal(t, tag) == Qtrue)) {
            tag = t;
            found = true;
            break;
        }
    }
    if (!found) {
        VALUE s = obj_inspect(argv[0]);
        CK(s);
        VALUE e = exc_new(cUncaughtThrowError, "uncaught throw %s", str_cz(s));
        ivar_set(e, intern("@tag"), argv[0]);
        return raise_exc(e);
    }
    unw.kind = U_THROW;
    unw.ttag = tag;
    unw.val = argc > 1 ? argv[1] : Qnil;
    return Qundef;
}

static VALUE k_format(NARGS) {
    (void)blk, (void)self;
    return str_format(argc, argv);
}

static VALUE parse_int_str(VALUE s, int base, bool strict) {
    const char *p = RSTR(s)->ptr, *end = p + RSTR(s)->len;
    while (p < end && isspace((unsigned char)*p)) p++;
    while (end > p && isspace((unsigned char)end[-1])) end--;
    bool neg = false;
    if (p < end && (*p == '+' || *p == '-')) neg = *p++ == '-';
    if (end - p > 1 && p[0] == '0') {
        char c = tolower((unsigned char)p[1]);
        int b = c == 'x' ? 16 : c == 'b' ? 2 : c == 'o' ? 8 : c == 'd' ? 10 : 0;
        if (b && (base == 0 || base == b)) {
            base = b;
            p += 2;
        } else if (base == 0) {
            base = 8;
            p++;
        }
    }
    if (base == 0) base = 10;
    char *digits = xmalloc(end - p + 2);
    long n = 0;
    bool bad = p == end && !(base == 8 && p[-1] == '0');
    for (const char *q = p; q < end; q++) {
        if (*q == '_' && q > p && q + 1 < end && q[-1] != '_') continue;
        int d = isdigit((unsigned char)*q) ? *q - '0' : isalpha((unsigned char)*q) ? tolower((unsigned char)*q) - 'a' + 10 : 99;
        if (d >= base) {
            bad = true;
            break;
        }
        digits[n++] = *q;
    }
    if (!n && !(base == 8 && p > RSTR(s)->ptr && p[-1] == '0' && p == end)) bad = true;
    if (bad && strict) {
        free(digits);
        VALUE q = str_inspect(s);
        return rb_raise(cArgumentError, "invalid value for Integer(): %s", str_cz(q));
    }
    VALUE v = n ? big_parse(digits, n, base) : INT2FIX(0);
    free(digits);
    if (neg) v = funcall(v, id_uminus, 0);
    return v;
}

static VALUE k_Integer(NARGS) {
    (void)blk, (void)self;
    bool exc = true;
    if (argc > 1 && HASH_P(argv[argc - 1])) {
        VALUE v;
        if (hash_lookup(argv[argc - 1], SYM("exception"), &v)) exc = RTEST(v);
        argc--;
    }
    VALUE x = argv[0];
    VALUE r;
    if (INTEGER_P(x)) return x;
    if (FLOAT_P(x)) {
        if (isnan(FLOATV(x)) || isinf(FLOATV(x))) {
            if (!exc) return Qnil;
            return rb_raise(cFloatDomainError, "%s", isnan(FLOATV(x)) ? "NaN" : FLOATV(x) > 0 ? "Infinity" : "-Infinity");
        }
        return dbl_to_int(trunc(FLOATV(x)));
    }
    if (x == Qnil) {
        if (!exc) return Qnil;
        return rb_raise(cTypeError, "can't convert nil into Integer");
    }
    if (STRING_P(x)) {
        r = parse_int_str(x, argc > 1 ? (int)FIX2LONG(argv[1]) : 0, true);
    } else r = funcall(x, respond_to(x, intern("to_int"), true) ? intern("to_int") : id_to_i, 0);
    if (r == Qundef && !exc && unw.kind == U_RAISE) {
        unw.kind = U_NONE;
        return Qnil;
    }
    return r;
}

static VALUE k_Float(NARGS) {
    (void)blk, (void)self;
    bool exc = true;
    if (argc > 1 && HASH_P(argv[argc - 1])) {
        VALUE v;
        if (hash_lookup(argv[argc - 1], SYM("exception"), &v)) exc = RTEST(v);
    }
    VALUE x = argv[0];
    if (FLOAT_P(x)) return x;
    if (INTEGER_P(x)) {
        double d;
        num_coerce_dbl(x, &d);
        return flo_new(d);
    }
    if (STRING_P(x)) {
        const char *s = str_cz(x);
        char *buf = xmalloc(strlen(s) + 1), *o = buf;
        for (const char *q = s; *q; q++)
            if (*q != '_') *o++ = *q;
        *o = 0;
        char *end;
        double d = strtod(buf, &end);
        while (*end && isspace((unsigned char)*end)) end++;
        bool ok = end != buf && !*end;
        free(buf);
        if (!ok) {
            if (!exc) return Qnil;
            VALUE q = str_inspect(x);
            return rb_raise(cArgumentError, "invalid value for Float(): %s", str_cz(q));
        }
        return flo_new(d);
    }
    if (x == Qnil) {
        if (!exc) return Qnil;
        return rb_raise(cTypeError, "can't convert nil into Float");
    }
    return funcall(x, id_to_f, 0);
}

static VALUE k_String(NARGS) {
    UNUSED;
    (void)self;
    if (STRING_P(argv[0])) return argv[0];
    return obj_to_s(argv[0]);
}

static VALUE k_Array(NARGS) {
    UNUSED;
    (void)self;
    VALUE x = argv[0];
    if (x == Qnil) return ary_new();
    if (ARRAY_P(x)) return x;
    VALUE a = to_ary(x);
    CK(a);
    if (a != Qnil) return a;
    if (respond_to(x, id_to_a, true)) {
        a = funcall(x, id_to_a, 0);
        CK(a);
        if (ARRAY_P(a)) return a;
    }
    return ary_from(1, &x);
}

static VALUE k_Hash(NARGS) {
    UNUSED;
    (void)self;
    VALUE x = argv[0];
    if (x == Qnil || (ARRAY_P(x) && !RARY(x)->len)) return hash_new();
    if (HASH_P(x)) return x;
    return funcall(x, intern("to_hash"), 0);
}

static VALUE k_rand(NARGS) {
    (void)blk, (void)self;
    VALUE x = argc ? argv[0] : Qnil;
    double u = (rng_next() >> 11) * (1.0 / 9007199254740992.0);
    if (x == Qnil || x == INT2FIX(0)) return flo_new(u);
    if (FLOAT_P(x)) return flo_new(u * FLOATV(x));
    if (RANGE_P(x)) {
        VALUE b = RRANGE(x)->beg, e = RRANGE(x)->end;
        if (FIXNUM_P(b) && FIXNUM_P(e)) {
            long lo = FIX2LONG(b), hi = FIX2LONG(e) - ((RBASIC(x)->flags & FL_EXCL) ? 1 : 0);
            if (hi < lo) return Qnil;
            return INT2FIX(lo + (long)(rng_next() % (uint64_t)(hi - lo + 1)));
        }
        double bd, ed;
        if (num_coerce_dbl(b, &bd) && num_coerce_dbl(e, &ed)) return flo_new(bd + u * (ed - bd));
        return rb_raise(cArgumentError, "invalid argument");
    }
    long n;
    if (!to_long(x, &n)) return Qundef;
    if (n < 0) n = -n;
    return INT2FIX((long)(rng_next() % (uint64_t)n));
}

static uint64_t last_seed;
static VALUE k_srand(NARGS) {
    (void)blk, (void)self;
    uint64_t old = last_seed;
    long s = argc ? FIX2LONG(argv[0]) : (long)time(0);
    last_seed = s;
    rng_seed(s * 6364136223846793005ULL + 1442695040888963407ULL);
    for (int i = 0; i < 4; i++) rng_next();
    return INT2FIX((long)(old & FIX_MAX));
}

static VALUE k_sleep(NARGS) {
    (void)blk, (void)self;
    double d = 0;
    if (argc) num_coerce_dbl(argv[0], &d);
    flush_stdout();
    time_t t0 = time(0);
    if (d > 0) {
        struct timespec ts = {(time_t)d, (long)((d - floor(d)) * 1e9)};
        nanosleep(&ts, 0);
    }
    return INT2FIX((long)(time(0) - t0 + 0.5));
}

static VALUE at_exit_procs;

static VALUE k_at_exit(NARGS) {
    UNUSED;
    (void)self;
    if (blk == Qnil) return rb_raise(cArgumentError, "called without a block");
    ary_push(at_exit_procs, blk);
    return blk;
}

void run_at_exit(void) {
    while (RARY(at_exit_procs)->len) {
        VALUE p = RARY(at_exit_procs)->ptr[--RARY(at_exit_procs)->len];
        VALUE r = funcall(p, id_call, 0);
        if (r == Qundef && unw.kind == U_RAISE) {
            VALUE e = unw.val;
            unw.kind = U_NONE;
            if (!obj_is_kind_of(e, cSystemExit)) error_print(e);
        }
        unw.kind = U_NONE;
    }
}

static VALUE k_exit(NARGS) {
    (void)blk, (void)self;
    VALUE st = argc ? argv[0] : Qtrue;
    VALUE e = funcall(cSystemExit, id_new, 1, st);
    CK(e);
    return raise_exc(e);
}

static VALUE k_exit_bang(NARGS) {
    (void)blk, (void)self;
    flush_stdout();
    VALUE st = argc ? argv[0] : Qfalse;
    _exit(st == Qtrue ? 0 : st == Qfalse ? 1 : (int)FIX2LONG(st));
}

static VALUE k_abort(NARGS) {
    (void)blk, (void)self;
    flush_stdout();
    VALUE msg = argc ? argv[0] : Qnil;
    if (msg != Qnil) fprintf(stderr, "%s\n", str_cz(msg));
    else if (errinfo != Qnil) error_print(errinfo);
    VALUE args[2] = {INT2FIX(1), msg != Qnil ? msg : str_cstr("exit")};
    VALUE e = funcallv(cSystemExit, id_new, 2, args, Qnil);
    CK(e);
    return raise_exc(e);
}

static VALUE k_caller(NARGS) {
    (void)blk, (void)self;
    long skip = argc ? FIX2LONG(argv[0]) : 1;
    VALUE bt = current_backtrace(0);
    VALUE a = ary_new();
    for (long i = skip + 1; i < RARY(bt)->len; i++) ary_push(a, RARY(bt)->ptr[i]);
    return a;
}

static VALUE k_method_name(NARGS) {
    UNUSED;
    (void)self;
    if (cf < frames || !cf->me) return Qnil;
    return ID2SYM(cf->me->name);
}

static const char *cur_file(void) {
    for (Frame *f = cf; f >= frames; f--)
        if (f->iseq && f->iseq->file) return f->iseq->file;
    return "-";
}

static VALUE k_dir(NARGS) {
    UNUSED;
    (void)self;
    const char *f = cur_file();
    const char *sl = strrchr(f, '/');
    if (!sl) {
        char buf[1024];
        if (!getcwd(buf, sizeof buf)) return str_cstr(".");
        return str_cstr(buf);
    }
    return str_new(f, sl == f ? 1 : sl - f);
}

static VALUE k_eval(NARGS) {
    (void)blk;
    VALUE src = to_str(argv[0]);
    CK(src);
    const char *file = argc > 2 ? str_cz(argv[2]) : "(eval)";
    int line = argc > 3 ? (int)FIX2LONG(argv[3]) : 1;
    char *fcopy = xmalloc(strlen(file) + 1);
    strcpy(fcopy, file);
    return eval_string(RSTR(src)->ptr, RSTR(src)->len, fcopy, line, cf >= frames ? cf->self : self,
                       cf >= frames ? cf->cref : top_cref);
}

// --- require ---
static VALUE loaded_features;

static bool file_exists(const char *p) {
    FILE *f = fopen(p, "r");
    if (!f) return false;
    fclose(f);
    return true;
}

static VALUE require_path(const char *path) {
    VALUE key = str_cstr(path);
    for (long i = 0; i < RARY(loaded_features)->len; i++)
        if (str_eq(RARY(loaded_features)->ptr[i], key)) return Qfalse;
    ary_push(loaded_features, key);
    VALUE r = load_file(path, false);
    if (r == Qundef) {
        RARY(loaded_features)->len--;
        return Qundef;
    }
    return Qtrue;
}

static const char *builtin_features[] = {"set", "pp", "prettyprint", "enumerator", "rational", "complex", "thread",
                                         "fiber", "stringio", "bigdecimal", "English", "time", "date", 0};

static VALUE k_require(NARGS) {
    UNUSED;
    (void)self;
    VALUE name = to_str(argv[0]);
    CK(name);
    const char *n = str_cz(name);
    for (int i = 0; builtin_features[i]; i++)
        if (!strcmp(n, builtin_features[i])) return Qfalse;
    char buf[1024];
    const char *ext = strlen(n) > 3 && !strcmp(n + strlen(n) - 3, ".rb") ? "" : ".rb";
    if (n[0] == '/' || (n[0] == '.' && (n[1] == '/' || (n[1] == '.' && n[2] == '/')))) {
        snprintf(buf, sizeof buf, "%s%s", n, ext);
        if (file_exists(buf)) return require_path(buf);
    } else {
        VALUE lp = get_gvar_c("$LOAD_PATH");
        if (ARRAY_P(lp))
            for (long i = 0; i < RARY(lp)->len; i++) {
                VALUE d = RARY(lp)->ptr[i];
                if (!STRING_P(d)) continue;
                snprintf(buf, sizeof buf, "%s/%s%s", str_cz(d), n, ext);
                if (file_exists(buf)) return require_path(buf);
            }
    }
    VALUE e = exc_new(cLoadError, "cannot load such file -- %s", n);
    ivar_set(e, intern("@path"), name);
    return raise_exc(e);
}

static VALUE k_require_relative(NARGS) {
    UNUSED;
    VALUE name = to_str(argv[0]);
    CK(name);
    const char *f = cur_file();
    const char *sl = strrchr(f, '/');
    char buf[1024];
    const char *n = str_cz(name);
    const char *ext = strlen(n) > 3 && !strcmp(n + strlen(n) - 3, ".rb") ? "" : ".rb";
    if (n[0] == '/') snprintf(buf, sizeof buf, "%s%s", n, ext);
    else if (sl) snprintf(buf, sizeof buf, "%.*s/%s%s", (int)(sl - f), f, n, ext);
    else snprintf(buf, sizeof buf, "%s%s", n, ext);
    if (!file_exists(buf)) return rb_raise(cLoadError, "cannot load such file -- %s", buf);
    (void)self;
    return require_path(buf);
}

static VALUE k_load(NARGS) {
    UNUSED;
    (void)self;
    VALUE name = to_str(argv[0]);
    CK(name);
    return load_file(str_cz(name), false);
}

static VALUE k_binding(NARGS) {
    UNUSED;
    (void)self;
    return rb_raise(cNotImplementedError, "binding is not supported");
}

static VALUE k_system(NARGS) {
    UNUSED;
    (void)self;
    return rb_raise(cNotImplementedError, "system() is not supported on exs");
}

static VALUE k_frozen_literal(NARGS) { UNUSED; return self; }

// ===================== Time =====================
static VALUE time_new_at(VALUE klass, double t, long utc_off) {
    VALUE o = rb_obj_alloc(klass);
    ivar_set(o, intern("@__t"), flo_new(t));
    ivar_set(o, intern("@__off"), INT2FIX(utc_off));
    return o;
}

static double time_val(VALUE t) {
    VALUE v = ivar_get(t, intern("@__t"));
    return FLOAT_P(v) ? FLOATV(v) : 0;
}

static double now_real(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0 && ts.tv_sec > 0) return ts.tv_sec + ts.tv_nsec / 1e9;
    return (double)time(0);
}

static VALUE tm_s_now(NARGS) { UNUSED; return time_new_at(self, now_real(), 0); }

static VALUE tm_s_at(NARGS) {
    UNUSED;
    double d;
    if (IS_T(argv[0], T_OBJECT) && obj_is_kind_of(argv[0], cTime)) d = time_val(argv[0]);
    else if (!num_coerce_dbl(argv[0], &d)) return rb_raise(cTypeError, "can't convert %s into an exact number", obj_cname(argv[0]));
    return time_new_at(self, d, 0);
}

// days from civil (Howard Hinnant)
static long days_from_civil(long y, long m, long d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(long z, long *y, long *m, long *d) {
    z += 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long yy = yoe + era * 400;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp + (mp < 10 ? 3 : -9);
    *y = yy + (*m <= 2);
}

static VALUE tm_s_new(NARGS) {
    (void)blk;
    if (!argc) return tm_s_now(self, 0, 0, Qnil);
    long f[6] = {1970, 1, 1, 0, 0, 0};
    double sec = 0;
    for (int i = 0; i < argc && i < 6; i++) {
        if (i == 5) {
            num_coerce_dbl(argv[i], &sec);
            continue;
        }
        if (argv[i] == Qnil) continue;
        if (STRING_P(argv[i])) f[i] = atol(str_cz(argv[i]));
        else if (!to_long(argv[i], &f[i])) return Qundef;
    }
    double t = days_from_civil(f[0], f[1], f[2]) * 86400.0 + f[3] * 3600 + f[4] * 60 + sec;
    return time_new_at(self, t, 0);
}

typedef struct { long year, mon, day, hour, min, sec, wday, yday; double frac; } Civil;

static Civil civil(VALUE t) {
    double v = time_val(t) + FIX2LONG(ivar_get(t, intern("@__off")) == Qnil ? INT2FIX(0) : ivar_get(t, intern("@__off")));
    double fl = floor(v);
    long secs = (long)fl;
    long days = secs >= 0 ? secs / 86400 : -((-secs + 86399) / 86400);
    long rem = secs - days * 86400;
    Civil c;
    civil_from_days(days, &c.year, &c.mon, &c.day);
    c.hour = rem / 3600;
    c.min = rem / 60 % 60;
    c.sec = rem % 60;
    c.wday = ((days % 7) + 11) % 7; // 1970-01-01 was a Thursday
    c.yday = days - days_from_civil(c.year, 1, 1) + 1;
    c.frac = v - fl;
    return c;
}

static VALUE tm_field(VALUE self, int which) {
    Civil c = civil(self);
    long v[] = {c.year, c.mon, c.day, c.hour, c.min, c.sec, c.wday, c.yday};
    return INT2FIX(v[which]);
}
static VALUE tm_year(NARGS) { UNUSED; return tm_field(self, 0); }
static VALUE tm_mon(NARGS) { UNUSED; return tm_field(self, 1); }
static VALUE tm_day(NARGS) { UNUSED; return tm_field(self, 2); }
static VALUE tm_hour(NARGS) { UNUSED; return tm_field(self, 3); }
static VALUE tm_min(NARGS) { UNUSED; return tm_field(self, 4); }
static VALUE tm_sec(NARGS) { UNUSED; return tm_field(self, 5); }
static VALUE tm_wday(NARGS) { UNUSED; return tm_field(self, 6); }
static VALUE tm_yday(NARGS) { UNUSED; return tm_field(self, 7); }
static VALUE tm_usec(NARGS) { UNUSED; return INT2FIX((long)(civil(self).frac * 1e6)); }
static VALUE tm_nsec(NARGS) { UNUSED; return INT2FIX((long)(civil(self).frac * 1e9)); }
static VALUE tm_to_f(NARGS) { UNUSED; return flo_new(time_val(self)); }
static VALUE tm_to_i(NARGS) { UNUSED; return INT2FIX((long)floor(time_val(self))); }
static VALUE tm_utc(NARGS) { UNUSED; return self; }
static VALUE tm_utc_p(NARGS) { UNUSED; return Qtrue; }
static VALUE tm_zone(NARGS) { UNUSED; return str_cstr("UTC"); }
static VALUE tm_utc_offset(NARGS) { UNUSED; return INT2FIX(0); }

static VALUE tm_plus(NARGS) {
    UNUSED;
    double d;
    if (!num_coerce_dbl(argv[0], &d)) return rb_raise(cTypeError, "can't convert %s into an exact number", obj_cname(argv[0]));
    return time_new_at(obj_class(self), time_val(self) + d, 0);
}

static VALUE tm_minus(NARGS) {
    UNUSED;
    if (HEAP_P(argv[0]) && obj_is_kind_of(argv[0], cTime)) return flo_new(time_val(self) - time_val(argv[0]));
    double d;
    if (!num_coerce_dbl(argv[0], &d)) return rb_raise(cTypeError, "can't convert %s into an exact number", obj_cname(argv[0]));
    return time_new_at(obj_class(self), time_val(self) - d, 0);
}

static VALUE tm_cmp(NARGS) {
    UNUSED;
    if (!HEAP_P(argv[0]) || !obj_is_kind_of(argv[0], cTime)) return Qnil;
    double a = time_val(self), b = time_val(argv[0]);
    return INT2FIX((a > b) - (a < b));
}

static VALUE tm_eq(NARGS) {
    UNUSED;
    if (!HEAP_P(argv[0]) || !obj_is_kind_of(argv[0], cTime)) return Qfalse;
    return BOOL(time_val(self) == time_val(argv[0]));
}

static const char *mon_names[] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                  "September", "October", "November", "December"};
static const char *day_names[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

static VALUE time_format(VALUE self, const char *fmt) {
    Civil c = civil(self);
    VALUE out = str_new("", 0);
    char b[64];
    for (const char *p = fmt; *p; p++) {
        if (*p != '%' || !p[1]) {
            str_cat(out, p, 1);
            continue;
        }
        p++;
        char flag = 0;
        if (*p == '-' || *p == '0' || *p == '^') flag = *p++;
        int width = 0;
        while (isdigit((unsigned char)*p)) width = width * 10 + (*p++ - '0');
        const char *num = flag == '-' ? "%ld" : "%02ld";
        b[0] = 0;
        switch (*p) {
        case 'Y': snprintf(b, sizeof b, "%ld", c.year); break;
        case 'C': snprintf(b, sizeof b, "%02ld", c.year / 100); break;
        case 'y': snprintf(b, sizeof b, "%02ld", c.year % 100); break;
        case 'm': snprintf(b, sizeof b, num, c.mon); break;
        case 'd': snprintf(b, sizeof b, num, c.day); break;
        case 'e': snprintf(b, sizeof b, flag == '-' ? "%ld" : "%2ld", c.day); break;
        case 'j': snprintf(b, sizeof b, flag == '-' ? "%ld" : "%03ld", c.yday); break;
        case 'H': snprintf(b, sizeof b, num, c.hour); break;
        case 'k': snprintf(b, sizeof b, "%2ld", c.hour); break;
        case 'I': snprintf(b, sizeof b, num, c.hour % 12 ? c.hour % 12 : 12); break;
        case 'l': snprintf(b, sizeof b, "%2ld", c.hour % 12 ? c.hour % 12 : 12); break;
        case 'M': snprintf(b, sizeof b, num, c.min); break;
        case 'S': snprintf(b, sizeof b, num, c.sec); break;
        case 'L': snprintf(b, sizeof b, "%03ld", (long)(c.frac * 1000)); break;
        case 'N': {
            int w = width ? width : 9;
            snprintf(b, sizeof b, "%09ld", (long)(c.frac * 1e9));
            b[w < 9 ? w : 9] = 0;
            width = 0;
            break;
        }
        case 'p': strcpy(b, c.hour < 12 ? "AM" : "PM"); break;
        case 'P': strcpy(b, c.hour < 12 ? "am" : "pm"); break;
        case 'B': strcpy(b, mon_names[c.mon - 1]); break;
        case 'b': case 'h': snprintf(b, sizeof b, "%.3s", mon_names[c.mon - 1]); break;
        case 'A': strcpy(b, day_names[c.wday]); break;
        case 'a': snprintf(b, sizeof b, "%.3s", day_names[c.wday]); break;
        case 'u': snprintf(b, sizeof b, "%ld", c.wday ? c.wday : 7); break;
        case 'w': snprintf(b, sizeof b, "%ld", c.wday); break;
        case 'z': strcpy(b, "+0000"); break;
        case 'Z': strcpy(b, "UTC"); break;
        case 's': snprintf(b, sizeof b, "%ld", (long)floor(time_val(self))); break;
        case 'F': snprintf(b, sizeof b, "%ld-%02ld-%02ld", c.year, c.mon, c.day); break;
        case 'D': case 'x': snprintf(b, sizeof b, "%02ld/%02ld/%02ld", c.mon, c.day, c.year % 100); break;
        case 'T': case 'X': snprintf(b, sizeof b, "%02ld:%02ld:%02ld", c.hour, c.min, c.sec); break;
        case 'R': snprintf(b, sizeof b, "%02ld:%02ld", c.hour, c.min); break;
        case 'c':
            snprintf(b, sizeof b, "%.3s %.3s %2ld %02ld:%02ld:%02ld %ld", day_names[c.wday], mon_names[c.mon - 1], c.day,
                     c.hour, c.min, c.sec, c.year);
            break;
        case '%': strcpy(b, "%"); break;
        case 'n': strcpy(b, "\n"); break;
        case 't': strcpy(b, "\t"); break;
        default: snprintf(b, sizeof b, "%%%c", *p); break;
        }
        if (flag == '^')
            for (char *q = b; *q; q++) *q = toupper((unsigned char)*q);
        long bl = strlen(b);
        for (long k = bl; k < width; k++) str_cat(out, isdigit((unsigned char)b[0]) ? "0" : " ", 1);
        str_cats(out, b);
    }
    return out;
}

static VALUE tm_strftime(NARGS) {
    UNUSED;
    VALUE f = to_str(argv[0]);
    CK(f);
    return time_format(self, str_cz(f));
}
static VALUE tm_to_s(NARGS) { UNUSED; return time_format(self, "%Y-%m-%d %H:%M:%S +0000"); }
static VALUE tm_inspect(NARGS) {
    UNUSED;
    Civil c = civil(self);
    if (c.frac > 0) {
        VALUE s = time_format(self, "%Y-%m-%d %H:%M:%S.%N");
        while (RSTR(s)->len && RSTR(s)->ptr[RSTR(s)->len - 1] == '0') RSTR(s)->len--;
        str_cats(s, " UTC");
        return s;
    }
    return time_format(self, "%Y-%m-%d %H:%M:%S UTC");
}

// ===================== Random =====================
typedef struct { uint64_t s; } RandState;

static uint64_t rs_next(RandState *r) {
    r->s ^= r->s << 13;
    r->s ^= r->s >> 7;
    r->s ^= r->s << 17;
    return r->s;
}

static VALUE rnd_s_new(NARGS) {
    (void)blk;
    VALUE o = obj_alloc(T_DATA, self);
    RandState *r = calloc(1, sizeof *r);
    long seed = argc ? FIX2LONG(argv[0]) : (long)time(0) ^ (long)(uintptr_t)r;
    r->s = (uint64_t)seed * 6364136223846793005ULL + 1442695040888963407ULL;
    if (!r->s) r->s = 1;
    for (int i = 0; i < 4; i++) rs_next(r);
    RDATA(o)->ptr = r;
    RDATA(o)->free = free;
    ivar_set(o, intern("@seed"), argc ? argv[0] : INT2FIX(seed & 0xffffffff));
    return o;
}

static VALUE rnd_rand(NARGS) {
    (void)blk;
    if (TYPE_OF(self) != T_DATA) return k_rand(self, argc, argv, blk);
    RandState *r = RDATA(self)->ptr;
    double u = (rs_next(r) >> 11) * (1.0 / 9007199254740992.0);
    VALUE x = argc ? argv[0] : Qnil;
    if (x == Qnil) return flo_new(u);
    if (FLOAT_P(x)) return flo_new(u * FLOATV(x));
    if (RANGE_P(x) && FIXNUM_P(RRANGE(x)->beg) && FIXNUM_P(RRANGE(x)->end)) {
        long lo = FIX2LONG(RRANGE(x)->beg), hi = FIX2LONG(RRANGE(x)->end) - ((RBASIC(x)->flags & FL_EXCL) ? 1 : 0);
        return INT2FIX(lo + (long)(rs_next(r) % (uint64_t)(hi - lo + 1)));
    }
    long n;
    if (!to_long(x, &n)) return Qundef;
    if (n <= 0) return rb_raise(cArgumentError, "invalid argument - %ld", n);
    return INT2FIX((long)(rs_next(r) % (uint64_t)n));
}

static VALUE rnd_seed(NARGS) { UNUSED; return ivar_get(self, intern("@seed")); }

static VALUE rnd_bytes(NARGS) {
    UNUSED;
    long n = FIX2LONG(argv[0]);
    VALUE s = str_buf(n);
    for (long i = 0; i < n; i++) {
        char c = (char)(rng_next() & 0xff);
        str_cat(s, &c, 1);
    }
    return s;
}

// ===================== Process, GC =====================
static VALUE pr_clock_gettime(NARGS) {
    (void)blk, (void)self;
    struct timespec ts;
    long clk = argc ? FIX2LONG(argv[0]) : 1;
    clock_gettime(clk == 0 ? CLOCK_REALTIME : CLOCK_MONOTONIC, &ts);
    double t = ts.tv_sec + ts.tv_nsec / 1e9;
    if (argc > 1 && SYMBOL_P(argv[1])) {
        const char *u = id_name(SYM2ID(argv[1]));
        if (!strcmp(u, "millisecond")) return INT2FIX((long)(t * 1000));
        if (!strcmp(u, "microsecond")) return INT2FIX((long)(t * 1e6));
        if (!strcmp(u, "nanosecond")) return INT2FIX((long)(t * 1e9));
        if (!strcmp(u, "second")) return INT2FIX((long)t);
        if (!strcmp(u, "float_millisecond")) return flo_new(t * 1000);
    }
    return flo_new(t);
}

static VALUE pr_pid(NARGS) { UNUSED; (void)self; return INT2FIX(getpid()); }
static VALUE gc_start(NARGS) { UNUSED; (void)self; gc_collect(); return Qnil; }
static VALUE gc_count_m(NARGS) { UNUSED; (void)self; return INT2FIX((long)gc_count); }
static VALUE gc_noop(NARGS) { UNUSED; (void)self; return Qfalse; }

extern char **environ;

void init_core(void) {
    gc_register(&catch_tags);
    gc_register(&at_exit_procs);
    gc_register(&loaded_features);
    catch_tags = ary_new();
    at_exit_procs = ary_new();
    loaded_features = ary_new();

    cRange = class_new(cObject, "Range", 0);
    CX(cRange)->itype = T_RANGE;
    include_module(cRange, mEnumerable);
    gc_register(&cRange);
    VALUE c = cRange;
    defs(c, "new", rg_s_new, 2, 3);
    defm(c, "begin", rg_begin, 0, 0);
    defm(c, "end", rg_end, 0, 0);
    defm(c, "first", rg_first, 0, 1);
    defm(c, "last", rg_last, 0, 1);
    defm(c, "exclude_end?", rg_excl, 0, 0);
    defm(c, "==", rg_eq, 1, 1);
    defm(c, "eql?", rg_eq, 1, 1);
    defm(c, "hash", rg_hash, 0, 0);
    defm(c, "to_s", rg_to_s, 0, 0);
    defm(c, "inspect", rg_inspect, 0, 0);
    defm(c, "cover?", rg_cover, 1, 1);
    defm(c, "include?", rg_include, 1, 1);
    defm(c, "member?", rg_include, 1, 1);
    defm(c, "===", rg_cover, 1, 1);
    defm(c, "size", rg_size, 0, 0);
    defm(c, "to_a", rg_to_a, 0, 0);
    defm(c, "to_ary", rg_to_a, 0, 0);
    defm(c, "entries", rg_to_a, 0, 0);

    cProc = class_new(cObject, "Proc", 0);
    gc_register(&cProc);
    c = cProc;
    defs(c, "new", pr_s_new, 0, 0);
    defm(c, "call", pr_call, 0, -1);
    defm(c, "()", pr_call, 0, -1);
    defm(c, "yield", pr_call, 0, -1);
    defm(c, "[]", pr_call, 0, -1);
    defm(c, "===", pr_call, 0, -1);
    defm(c, "to_proc", pr_to_proc, 0, 0);
    defm(c, "lambda?", pr_lambda_p, 0, 0);
    defm(c, "arity", pr_arity, 0, 0);
    defm(c, "parameters", pr_parameters, 0, 1);
    defm(c, "inspect", pr_inspect, 0, 0);
    defm(c, "to_s", pr_inspect, 0, 0);
    defm(c, "==", pr_eq, 1, 1);

    cNilClass = class_new(cObject, "NilClass", 0);
    cTrueClass = class_new(cObject, "TrueClass", 0);
    cFalseClass = class_new(cObject, "FalseClass", 0);
    gc_register(&cNilClass), gc_register(&cTrueClass), gc_register(&cFalseClass);
    defm(cNilClass, "to_s", nil_to_s, 0, 0);
    defm(cNilClass, "to_a", nil_to_a, 0, 0);
    defm(cNilClass, "to_h", nil_to_h, 0, 0);
    defm(cNilClass, "to_i", nil_to_i, 0, 0);
    defm(cNilClass, "to_f", nil_to_f, 0, 0);
    defm(cNilClass, "inspect", nil_inspect, 0, 0);
    defm(cNilClass, "&", nil_and, 1, 1);
    defm(cNilClass, "|", nil_or, 1, 1);
    defm(cNilClass, "^", nil_or, 1, 1);
    defm(cTrueClass, "to_s", true_to_s, 0, 0);
    defm(cTrueClass, "inspect", true_to_s, 0, 0);
    defm(cTrueClass, "&", true_and, 1, 1);
    defm(cTrueClass, "|", true_or, 1, 1);
    defm(cTrueClass, "^", true_xor, 1, 1);
    defm(cFalseClass, "to_s", false_to_s, 0, 0);
    defm(cFalseClass, "inspect", false_to_s, 0, 0);
    defm(cFalseClass, "&", nil_and, 1, 1);
    defm(cFalseClass, "|", nil_or, 1, 1);
    defm(cFalseClass, "^", nil_or, 1, 1);

    VALUE k = mKernel;
    defpriv(k, "block_given?", k_block_given, 0, 0);
    defpriv(k, "lambda", k_lambda, 0, 0);
    defpriv(k, "proc", k_proc, 0, 0);
    defpriv(k, "raise", k_raise, 0, 4);
    defpriv(k, "fail", k_raise, 0, 4);
    defpriv(k, "catch", k_catch, 0, 1);
    defpriv(k, "throw", k_throw, 1, 2);
    defpriv(k, "format", k_format, 1, -1);
    defpriv(k, "sprintf", k_format, 1, -1);
    defpriv(k, "Integer", k_Integer, 1, 3);
    defpriv(k, "Float", k_Float, 1, 2);
    defpriv(k, "String", k_String, 1, 1);
    defpriv(k, "Array", k_Array, 1, 1);
    defpriv(k, "Hash", k_Hash, 1, 1);
    defpriv(k, "rand", k_rand, 0, 1);
    defpriv(k, "srand", k_srand, 0, 1);
    defpriv(k, "sleep", k_sleep, 0, 1);
    defpriv(k, "at_exit", k_at_exit, 0, 0);
    defpriv(k, "exit", k_exit, 0, 1);
    defpriv(k, "exit!", k_exit_bang, 0, 1);
    defpriv(k, "abort", k_abort, 0, 1);
    defpriv(k, "caller", k_caller, 0, 2);
    defpriv(k, "__method__", k_method_name, 0, 0);
    defpriv(k, "__dir__", k_dir, 0, 0);
    defpriv(k, "eval", k_eval, 1, 4);
    defpriv(k, "require", k_require, 1, 1);
    defpriv(k, "require_relative", k_require_relative, 1, 1);
    defpriv(k, "load", k_load, 1, 2);
    defpriv(k, "binding", k_binding, 0, 0);
    defpriv(k, "system", k_system, 0, -1);
    defpriv(k, "`", k_system, 1, 1);
    (void)k_frozen_literal;

    cTime = class_new(cObject, "Time", 0);
    gc_register(&cTime);
    include_module(cTime, mComparable);
    c = cTime;
    defs(c, "now", tm_s_now, 0, 0);
    defs(c, "at", tm_s_at, 1, 2);
    defs(c, "new", tm_s_new, 0, 7);
    defs(c, "utc", tm_s_new, 1, 7);
    defs(c, "gm", tm_s_new, 1, 7);
    defs(c, "local", tm_s_new, 1, 7);
    defs(c, "mktime", tm_s_new, 1, 7);
    defm(c, "year", tm_year, 0, 0);
    defm(c, "month", tm_mon, 0, 0);
    defm(c, "mon", tm_mon, 0, 0);
    defm(c, "day", tm_day, 0, 0);
    defm(c, "mday", tm_day, 0, 0);
    defm(c, "hour", tm_hour, 0, 0);
    defm(c, "min", tm_min, 0, 0);
    defm(c, "sec", tm_sec, 0, 0);
    defm(c, "usec", tm_usec, 0, 0);
    defm(c, "nsec", tm_nsec, 0, 0);
    defm(c, "wday", tm_wday, 0, 0);
    defm(c, "yday", tm_yday, 0, 0);
    defm(c, "to_f", tm_to_f, 0, 0);
    defm(c, "to_i", tm_to_i, 0, 0);
    defm(c, "utc", tm_utc, 0, 0);
    defm(c, "getutc", tm_utc, 0, 0);
    defm(c, "localtime", tm_utc, 0, 1);
    defm(c, "utc?", tm_utc_p, 0, 0);
    defm(c, "zone", tm_zone, 0, 0);
    defm(c, "utc_offset", tm_utc_offset, 0, 0);
    defm(c, "+", tm_plus, 1, 1);
    defm(c, "-", tm_minus, 1, 1);
    defm(c, "<=>", tm_cmp, 1, 1);
    defm(c, "==", tm_eq, 1, 1);
    defm(c, "strftime", tm_strftime, 1, 1);
    defm(c, "to_s", tm_to_s, 0, 0);
    defm(c, "inspect", tm_inspect, 0, 0);

    cRandom = class_new(cObject, "Random", 0);
    gc_register(&cRandom);
    defs(cRandom, "new", rnd_s_new, 0, 1);
    defs(cRandom, "rand", rnd_rand, 0, 1);
    defs(cRandom, "new_seed", rnd_seed, 0, 0);
    defs(cRandom, "bytes", rnd_bytes, 1, 1);
    defm(cRandom, "rand", rnd_rand, 0, 1);
    defm(cRandom, "seed", rnd_seed, 0, 0);
    defm(cRandom, "bytes", rnd_bytes, 1, 1);

    VALUE proc_mod = module_new("Process", 0);
    defconst(proc_mod, "CLOCK_REALTIME", INT2FIX(0));
    defconst(proc_mod, "CLOCK_MONOTONIC", INT2FIX(1));
    defconst(proc_mod, "CLOCK_PROCESS_CPUTIME_ID", INT2FIX(2));
    defs(proc_mod, "clock_gettime", pr_clock_gettime, 1, 2);
    defs(proc_mod, "pid", pr_pid, 0, 0);
    VALUE gcm = module_new("GC", 0);
    defs(gcm, "start", gc_start, 0, 1);
    defs(gcm, "count", gc_count_m, 0, 0);
    defs(gcm, "disable", gc_noop, 0, 0);
    defs(gcm, "enable", gc_noop, 0, 0);

    defconst(cObject, "RUBY_VERSION", str_cstr(RUBY_VERSION));
    defconst(cObject, "RUBY_PLATFORM", str_cstr("x86_64-exs"));
    defconst(cObject, "RUBY_ENGINE", str_cstr("exs-ruby"));
    defconst(cObject, "RUBY_ENGINE_VERSION", str_cstr(EXS_RUBY_VERSION));
    defconst(cObject, "RUBY_RELEASE_DATE", str_cstr("2026-12-30"));
    defconst(cObject, "RUBY_PATCHLEVEL", INT2FIX(0));
    defconst(cObject, "RUBY_COPYRIGHT", str_cstr("exs-ruby - a Ruby for exs"));

    VALUE env = hash_new();
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq) continue;
        hash_aset(env, str_new(*e, eq - *e), str_cstr(eq + 1));
    }
    defconst(cObject, "ENV", env);
    set_gvar_c("$LOADED_FEATURES", loaded_features);
    set_gvar_c("$\"", loaded_features);
}
