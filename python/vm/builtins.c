// The built-in functions (print, len, range...) and making objects of the
// built-in types by calling them (int("5"), list(x), property(f)...).
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "names.h"
#include "ops.h"

#define B(name) static Obj *name(Obj *self, int argc, Obj **argv, Obj *kw)
#define ARGS(fname, lo, hi) if (check_args(fname, argc, lo, hi)) return NULL
#define NOKW(fname) if (check_no_kw(fname, kw)) return NULL

extern Obj *new_bytearray(const void *s, int64_t n);
extern Obj *ascii_repr(Obj *o);
extern int list_extend(Obj *l, Obj *it);
extern Obj *builtin_iter(Obj *o);
extern Obj *source_cache;

static int sub_has(Obj *o, Obj *name) {
    for (int64_t i = 0; i < T(TYPE(o)->mro)->n; i++) {
        Type *b = TY(T(TYPE(o)->mro)->items[i]);
        if (b->builtin) break;
        if (dict_get(b->dict, name)) return 1;
    }
    return 0;
}

static int nkw(Obj *kw) { return kw ? (int)T(kw)->n : 0; }

// --- numbers from strings ---

static Obj *strip_ws(const char *s, int64_t n, int64_t *a, int64_t *b) {
    *a = 0;
    *b = n;
    while (*a < *b && isspace((unsigned char)s[*a])) (*a)++;
    while (*b > *a && isspace((unsigned char)s[*b - 1])) (*b)--;
    return NULL;
}

static Obj *int_from_obj(Obj *x) {
    if (IS_EXACT(x, int)) return x;
    if (IS(x, int) && !is_subinst(x)) return x;
    if (IS(x, int)) {
        int found;
        Obj *r = call_special(x, N(__int__), 0, NULL, &found);
        if (!found) r = x;
        if (!r || IS_EXACT(r, int)) return r;
        return I(r)->big ? int_binop(r, new_int(0), OP_ADD) : new_int(I(r)->v);
    }
    if (IS(x, bool)) return new_int(x == True);
    if (IS(x, float)) {
        double v = ((FloatObj *)x)->v;
        if (isnan(v)) return raise(ValueError, "cannot convert float NaN to integer");
        if (isinf(v)) return raise(OverflowError, "cannot convert float infinity to integer");
        return int_from_double(trunc(v));
    }
    if (IS(x, str) || IS(x, bytes) || IS(x, bytearray)) {
        const char *s = IS(x, str) ? S(x)->s : (const char *)(IS(x, bytes) ? ((BytesObj *)x)->s : ((ByteArrayObj *)x)->s);
        int64_t n = IS(x, str) ? S(x)->len : IS(x, bytes) ? ((BytesObj *)x)->len : ((ByteArrayObj *)x)->len;
        int64_t a, b;
        strip_ws(s, n, &a, &b);
        Obj *r = int_parse(s + a, b - a, 10);
        if (!r && vm.exc && exc_is(ValueError)) {
            clear_exc();
            Obj *rr = IS(x, str) ? repr(x) : repr(x);
            return raise(ValueError, "invalid literal for int() with base 10: %s", rr ? S(rr)->s : "?");
        }
        return r;
    }
    int found;
    Obj *r = call_special(x, N(__int__), 0, NULL, &found);
    if (found) {
        if (r && !is_int(r)) return raise(TypeError, "__int__ returned non-int (type %s)", type_name(r));
        return r;
    }
    r = call_special(x, N(__index__), 0, NULL, &found);
    if (found) return r;
    r = call_special(x, N(__trunc__), 0, NULL, &found);
    if (found) return r;
    return raise(TypeError, "int() argument must be a string, a bytes-like object or a real number, not '%s'", type_name(x));
}

static Obj *float_from_str(const char *s, int64_t n, Obj *orig) {
    int64_t a, b;
    strip_ws(s, n, &a, &b);
    char *t = xmalloc(b - a + 1);
    int64_t k = 0;
    int bad = 0;
    for (int64_t i = a; i < b; i++) {
        if (s[i] == '_') {
            // only between digits
            if (i == a || i + 1 >= b || !isdigit((unsigned char)s[i - 1]) || !isdigit((unsigned char)s[i + 1])) bad = 1;
            continue;
        }
        t[k++] = s[i];
    }
    t[k] = 0;
    const char *p = t;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    double v = 0;
    int ok = 0;
    if (!bad) {
        if (!strcasecmp(p, "inf") || !strcasecmp(p, "infinity")) {
            v = INFINITY;
            ok = 1;
        } else if (!strcasecmp(p, "nan")) {
            v = NAN;
            ok = 1;
        } else if (*p && *p != '+' && *p != '-') {
            v = parse_double(p, &ok);
        }
    }
    free(t);
    if (!ok) {
        Obj *r = repr(orig);
        return raise(ValueError, "could not convert string to float: %s", r ? S(r)->s : "?");
    }
    return new_float(neg ? -v : v);
}

Obj *float_from_obj(Obj *x) {
    if (IS_EXACT(x, float)) return x;
    if (IS(x, float) && !(is_subinst(x) && sub_has(x, N(__float__)))) return new_float(((FloatObj *)x)->v);
    if (is_int(x)) {
        int of = 0;
        double d = int_to_double(IS(x, bool) ? new_int(x == True) : x, &of);
        if (of) return raise(OverflowError, "int too large to convert to float");
        return new_float(d);
    }
    if (IS(x, str)) return float_from_str(S(x)->s, S(x)->len, x);
    if (IS(x, bytes)) return float_from_str((char *)((BytesObj *)x)->s, ((BytesObj *)x)->len, x);
    int found;
    Obj *r = call_special(x, N(__float__), 0, NULL, &found);
    if (found) {
        if (r && !IS(r, float)) return raise(TypeError, "%s.__float__ returned non-float (type %s)", type_name(x), type_name(r));
        return r;
    }
    r = call_special(x, N(__index__), 0, NULL, &found);
    if (found) return r ? float_from_obj(r) : NULL;
    return raise(TypeError, "float() argument must be a string or a real number, not '%s'", type_name(x));
}

// --- bytes from things ---

static Obj *bytes_from(Obj *x, Obj *enc, int array) {
    Buf b = {0};
    if (IS(x, str)) {
        if (!enc) return raise(TypeError, "string argument without an encoding");
        Obj *r = call_method(x, "encode", 1, &enc);
        if (!r) return NULL;
        if (!array) return r;
        return new_bytearray(((BytesObj *)r)->s, ((BytesObj *)r)->len);
    }
    if (is_int(x)) {
        int err = 0;
        int64_t n = index_of(x, &err);
        if (err) return NULL;
        if (n < 0) return raise(ValueError, "negative count");
        char *z = xcalloc(n + 1, 1);
        Obj *r = array ? new_bytearray(z, n) : new_bytes(z, n);
        free(z);
        return r;
    }
    if (IS(x, bytes) || IS(x, bytearray)) {
        int64_t n = IS(x, bytes) ? ((BytesObj *)x)->len : ((ByteArrayObj *)x)->len;
        unsigned char *s = IS(x, bytes) ? ((BytesObj *)x)->s : ((ByteArrayObj *)x)->s;
        return array ? new_bytearray(s, n) : new_bytes(s, n);
    }
    int found;
    if (!array) {
        Obj *r = call_special(x, N(__bytes__), 0, NULL, &found);
        if (found) return r;
    }
    Obj *it = iter(x);
    if (!it) {
        clear_exc();
        return raise(TypeError, "cannot convert '%s' object to bytes", type_name(x));
    }
    Obj *v;
    while ((v = next(it))) {
        int err = 0;
        int64_t c = index_of(v, &err);
        if (err) {
            buf_free(&b);
            return NULL;
        }
        if (c < 0 || c > 255) {
            buf_free(&b);
            return raise(ValueError, "bytes must be in range(0, 256)");
        }
        buf_addc(&b, (char)c);
    }
    if (vm.exc) {
        buf_free(&b);
        return NULL;
    }
    Obj *r = array ? new_bytearray(b.s, b.len) : new_bytes(b.s ? b.s : "", b.len);
    buf_free(&b);
    return r;
}

// --- super ---

static Obj *make_super(int argc, Obj **argv) {
    Type *t;
    Obj *obj;
    if (argc == 0) {
        Frame *f = vm.frame;
        if (!f) return raise(RuntimeError, "super(): no current frame");
        Code *c = f->code;
        int idx = -1;
        for (int64_t i = 0; i < T(c->freevars)->n; i++)
            if (str_eqz(T(c->freevars)->items[i], "__class__")) idx = c->ncells + (int)i;
        if (idx < 0) return raise(RuntimeError, "super(): __class__ cell not found");
        Obj *cls = ((CellObj *)f->cells[idx])->v;
        if (!cls || !is_type(cls)) return raise(RuntimeError, "super(): empty __class__ cell");
        if (c->argcount == 0 && !(c->flags & CO_VARARGS)) return raise(RuntimeError, "super(): no arguments");
        obj = f->fast[0];
        for (int i = 0; i < c->ncells; i++)
            if (c->cell2arg && c->cell2arg[i] == 0) obj = ((CellObj *)f->cells[i])->v;
        if (!obj) return raise(RuntimeError, "super(): arg[0] deleted");
        t = TY(cls);
    } else {
        if (!is_type(argv[0])) return raise(TypeError, "super() argument 1 must be a type, not %s", type_name(argv[0]));
        t = TY(argv[0]);
        obj = argc > 1 ? argv[1] : None;
    }
    if (obj != None && !isinstance(obj, t) && !(is_type(obj) && is_subtype(TY(obj), t)))
        return raise(TypeError, "super(type, obj): obj must be an instance or subtype of type");
    SuperObj *s = gc_alloc(&super_type, sizeof(SuperObj));
    s->t = t;
    s->obj = obj;
    return (Obj *)s;
}

// --- calling a built-in type ---

static Obj *fill_from(Obj *c, Obj *src, int is_set) {
    if (!src) return c;
    if (is_set) {
        Obj *it = iter(src);
        if (!it) return NULL;
        Obj *v;
        while ((v = next(it)))
            if (set_add(c, v)) return NULL;
        return vm.exc ? NULL : c;
    }
    return list_extend(c, src) ? NULL : c;
}

Obj *make_builtin_obj(Type *t, int argc, Obj **argv, Obj *kw) {
    const char *tn = S(t->name)->s;
    if (t == &none_type) return None;
    if (t == &bool_type) {
        NOKW("bool");
        ARGS("bool", 0, 1);
        if (!argc) return False;
        int b = truthy(argv[0]);
        return b < 0 ? NULL : py_bool(b);
    }
    if (t == &int_type) {
        Obj *x = argc ? argv[0] : NULL;
        Obj *base = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "base");
        if (argc > 2) return raise(TypeError, "int() takes at most 2 arguments (%d given)", argc);
        if (!x) {
            if (base) return raise(TypeError, "int() missing string argument");
            return new_int(0);
        }
        if (!base) return int_from_obj(x);
        int err = 0;
        int64_t bv = index_of(base, &err);
        if (err) return NULL;
        if (bv != 0 && (bv < 2 || bv > 36)) return raise(ValueError, "int() base must be >= 2 and <= 36, or 0");
        if (!IS(x, str) && !IS(x, bytes) && !IS(x, bytearray)) return raise(TypeError, "int() can't convert non-string with explicit base");
        const char *s = IS(x, str) ? S(x)->s : (const char *)((BytesObj *)x)->s;
        int64_t n = IS(x, str) ? S(x)->len : ((BytesObj *)x)->len;
        int64_t a, b;
        strip_ws(s, n, &a, &b);
        Obj *r = int_parse(s + a, b - a, (int)bv);
        if (!r && exc_is(ValueError)) {
            clear_exc();
            Obj *rr = repr(x);
            return raise(ValueError, "invalid literal for int() with base %d: %s", (int)bv, rr ? S(rr)->s : "?");
        }
        return r;
    }
    if (t == &float_type) {
        NOKW("float");
        ARGS("float", 0, 1);
        return argc ? float_from_obj(argv[0]) : new_float(0.0);
    }
    if (t == &str_type) {
        Obj *x = argc ? argv[0] : kwarg(argc, argv, kw, "object");
        Obj *enc = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "encoding");
        Obj *errs = argc > 2 ? argv[2] : kwarg(argc, argv, kw, "errors");
        if (!x) return intern("");
        if (enc || errs) {
            if (!IS(x, bytes) && !IS(x, bytearray)) return raise(TypeError, "decoding str is not supported");
            Obj *a[2] = {enc ? enc : intern("utf-8"), errs ? errs : intern("strict")};
            return call_method(x, "decode", 2, a);
        }
        return str(x);
    }
    if (t == &bytes_type || t == &bytearray_type) {
        int array = t == &bytearray_type;
        Obj *x = argc ? argv[0] : kwarg(argc, argv, kw, "source");
        Obj *enc = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "encoding");
        if (!x) return array ? new_bytearray("", 0) : new_bytes("", 0);
        return bytes_from(x, enc, array);
    }
    if (t == &tuple_type) {
        NOKW("tuple");
        ARGS("tuple", 0, 1);
        if (!argc) return new_tuple(0);
        if (IS_EXACT(argv[0], tuple)) return argv[0];
        return seq_to_tuple(argv[0]);
    }
    if (t == &list_type) {
        NOKW("list");
        ARGS("list", 0, 1);
        return fill_from(new_list(0), argc ? argv[0] : NULL, 0);
    }
    if (t == &set_type || t == &frozenset_type) {
        NOKW(tn);
        ARGS(tn, 0, 1);
        if (t == &frozenset_type && argc && IS_EXACT(argv[0], frozenset)) return argv[0];
        return fill_from(new_set(t == &frozenset_type), argc ? argv[0] : NULL, 1);
    }
    if (t == &dict_type) {
        ARGS("dict", 0, 1);
        Obj *d = new_dict();
        if (argc && dict_update(d, argv[0])) return NULL;
        for (int i = 0; i < nkw(kw); i++) dict_set(d, T(kw)->items[i], argv[argc + i]);
        return d;
    }
    if (t == &range_type) {
        NOKW("range");
        if (argc < 1 || argc > 3) {
            if (!argc) return raise(TypeError, "range expected at least 1 argument, got 0");
            return raise(TypeError, "range expected at most 3 arguments, got %d", argc);
        }
        int64_t a = 0, b, c = 1;
        int err = 0;
        for (int i = 0; i < argc; i++)
            if (!is_int(argv[i]) && LAYOUT(argv[i]) != L_INSTANCE)
                return raise(TypeError, "'%s' object cannot be interpreted as an integer", type_name(argv[i]));
        if (argc == 1) b = index_of(argv[0], &err);
        else {
            a = index_of(argv[0], &err);
            if (!err) b = index_of(argv[1], &err);
            if (!err && argc == 3) c = index_of(argv[2], &err);
        }
        if (err) return NULL;
        if (!c) return raise(ValueError, "range() arg 3 must not be zero");
        return new_range(a, b, c);
    }
    if (t == &slice_type) {
        ARGS("slice", 1, 3);
        if (argc == 1) return new_slice(None, argv[0], None);
        return new_slice(argv[0], argv[1], argc > 2 ? argv[2] : None);
    }
    if (t == &property_type) {
        PropertyObj *p = gc_alloc(&property_type, sizeof(PropertyObj));
        Obj *g = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "fget");
        Obj *s = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "fset");
        Obj *d = argc > 2 ? argv[2] : kwarg(argc, argv, kw, "fdel");
        Obj *doc = argc > 3 ? argv[3] : kwarg(argc, argv, kw, "doc");
        p->fget = g == None ? NULL : g;
        p->fset = s == None ? NULL : s;
        p->fdel = d == None ? NULL : d;
        if (!doc && p->fget) {
            doc = getattr_opt(p->fget, N(__doc__));
            if (vm.exc) clear_exc();
        }
        p->doc = doc ? doc : None;
        return (Obj *)p;
    }
    if (t == &staticmethod_type || t == &classmethod_type) {
        NOKW(tn);
        ARGS(tn, 1, 1);
        WrapObj *w = gc_alloc(t, sizeof(WrapObj));
        w->f = argv[0];
        return (Obj *)w;
    }
    if (t == &super_type) {
        ARGS("super", 0, 2);
        return make_super(argc, argv);
    }
    if (t == &object_type) return new_instance(t);
    return raise(TypeError, "cannot create '%s' instances", tn);
}

static void add_dunders(void);

// --- output ---

static Obj *sys_attr(const char *name) {
    Obj *sys = dict_get_str(vm.modules, "sys");
    if (!sys) return NULL;
    return dict_get_str(((ModuleObj *)sys)->dict, name);
}

static int write_to(Obj *file, Obj *s) {
    if (IS(file, file)) {
        FileObj *f = (FileObj *)file;
        if (f->closed || !f->f) return raise_i(ValueError, "I/O operation on closed file.");
        fwrite(S(s)->s, 1, S(s)->len, f->f);
        return 0;
    }
    Obj *r = call_method(file, "write", 1, &s);
    return r ? 0 : -1;
}

static void flush_file(Obj *file) {
    if (IS(file, file)) {
        if (((FileObj *)file)->f && !((FileObj *)file)->closed) fflush(((FileObj *)file)->f);
        return;
    }
    Obj *fl = getattr_opt(file, intern("flush"));
    if (fl) call0(fl);
    if (vm.exc) clear_exc();
}

Obj *builtin_print_to(Obj *file, Obj *s) {
    if (!file) file = sys_attr("stdout");
    if (!file || file == None) return None;
    if (write_to(file, s) || write_to(file, intern("\n"))) return NULL;
    return None;
}

B(b_print) {
    Obj *sep = kwarg(argc, argv, kw, "sep"), *end = kwarg(argc, argv, kw, "end");
    Obj *file = kwarg(argc, argv, kw, "file"), *fl = kwarg(argc, argv, kw, "flush");
    for (int i = 0; i < nkw(kw); i++) {
        Obj *k = T(kw)->items[i];
        if (!str_eqz(k, "sep") && !str_eqz(k, "end") && !str_eqz(k, "file") && !str_eqz(k, "flush"))
            return raise(TypeError, "'%s' is an invalid keyword argument for print()", S(k)->s);
    }
    if (!sep || sep == None) sep = intern(" ");
    else if (!IS(sep, str)) return raise(TypeError, "sep must be None or a string, not %s", type_name(sep));
    if (!end || end == None) end = intern("\n");
    else if (!IS(end, str)) return raise(TypeError, "end must be None or a string, not %s", type_name(end));
    if (!file || file == None) file = sys_attr("stdout");
    if (!file || file == None) return None;
    if (IS(file, file)) {
        // one buffer, one write
        Buf b = {0};
        for (int i = 0; i < argc; i++) {
            Obj *s = str(argv[i]);
            if (!s) {
                buf_free(&b);
                return NULL;
            }
            if (i) buf_addobj(&b, sep);
            buf_addobj(&b, s);
        }
        buf_addobj(&b, end);
        FileObj *f = (FileObj *)file;
        if (f->closed || !f->f) {
            buf_free(&b);
            return raise(ValueError, "I/O operation on closed file.");
        }
        if (b.len) fwrite(b.s, 1, b.len, f->f);
        buf_free(&b);
        if (f->f == stderr || (fl && truthy(fl))) fflush(f->f);
        return None;
    }
    for (int i = 0; i < argc; i++) {
        Obj *s = str(argv[i]);
        if (!s) return NULL;
        if (i && write_to(file, sep)) return NULL;
        if (write_to(file, s)) return NULL;
    }
    if (write_to(file, end)) return NULL;
    if (fl && truthy(fl)) flush_file(file);
    return None;
}

B(b_input) {
    ARGS("input", 0, 1);
    Obj *out = sys_attr("stdout");
    if (argc) {
        Obj *s = str(argv[0]);
        if (!s) return NULL;
        if (out && write_to(out, s)) return NULL;
    }
    if (out) flush_file(out);
    Obj *in = sys_attr("stdin");
    if (!in || in == None) return raise(RuntimeError, "input(): lost sys.stdin");
    Obj *line;
    if (IS(in, file)) {
        FileObj *f = (FileObj *)in;
        if (f->closed || !f->f) return raise(ValueError, "I/O operation on closed file.");
        Buf b = {0};
        int c, got = 0;
        while ((c = fgetc(f->f)) != EOF) {
            got = 1;
            if (c == '\n') break;
            buf_addc(&b, (char)c);
        }
        if (!got) {
            buf_free(&b);
            return raise(EOFError, "EOF when reading a line");
        }
        if (b.len && b.s[b.len - 1] == '\r') b.len--;
        return buf_str(&b);
    }
    line = call_method(in, "readline", 0, NULL);
    if (!line) return NULL;
    if (!IS(line, str)) return raise(TypeError, "readline() returned non-str");
    if (!S(line)->len) return raise(EOFError, "EOF when reading a line");
    int64_t n = S(line)->len;
    if (S(line)->s[n - 1] == '\n') n--;
    return new_str(S(line)->s, n);
}

// --- the simple ones ---

B(b_len) {
    NOKW("len");
    ARGS("len", 1, 1);
    int64_t n = length(argv[0]);
    if (n < 0) return NULL;
    return new_int(n);
}

B(b_abs) {
    ARGS("abs", 1, 1);
    Obj *x = argv[0];
    if (is_int(x)) {
        if (IS(x, bool)) x = new_int(x == True);
        return int_sign(x) < 0 ? int_neg(x) : x;
    }
    if (IS(x, float)) return new_float(fabs(((FloatObj *)x)->v));
    int found;
    Obj *r = call_special(x, N(__abs__), 0, NULL, &found);
    if (found) return r;
    return raise(TypeError, "bad operand type for abs(): '%s'", type_name(x));
}

static Obj *all_any(Obj *x, int want_all) {
    Obj *it = iter(x);
    if (!it) return NULL;
    Obj *v;
    while ((v = next(it))) {
        int b = truthy(v);
        if (b < 0) return NULL;
        if (want_all && !b) return False;
        if (!want_all && b) return True;
    }
    if (vm.exc) return NULL;
    return py_bool(want_all);
}
B(b_all) { ARGS("all", 1, 1); return all_any(argv[0], 1); }
B(b_any) { ARGS("any", 1, 1); return all_any(argv[0], 0); }

B(b_repr) { ARGS("repr", 1, 1); return repr(argv[0]); }
B(b_ascii) { ARGS("ascii", 1, 1); return ascii_repr(argv[0]); }

static Obj *int_arg(Obj *x) {
    if (is_int(x)) return IS(x, bool) ? new_int(x == True) : x;
    int found;
    Obj *r = call_special(x, N(__index__), 0, NULL, &found);
    if (found) return r;
    return raise(TypeError, "'%s' object cannot be interpreted as an integer", type_name(x));
}
B(b_bin) { ARGS("bin", 1, 1); Obj *x = int_arg(argv[0]); return x ? int_repr(x, 2) : NULL; }
B(b_oct) { ARGS("oct", 1, 1); Obj *x = int_arg(argv[0]); return x ? int_repr(x, 8) : NULL; }
B(b_hex) { ARGS("hex", 1, 1); Obj *x = int_arg(argv[0]); return x ? int_repr(x, 16) : NULL; }

int is_callable(Obj *o) {
    switch (LAYOUT(o)) {
    case L_FUNC: case L_BUILTIN: case L_METHOD: case L_TYPE: return 1;
    case L_STATICMETHOD: return 1;
    default: return type_lookup(TYPE(o), N(__call__)) != NULL;
    }
}
B(b_callable) { ARGS("callable", 1, 1); return py_bool(is_callable(argv[0])); }

B(b_chr) {
    ARGS("chr", 1, 1);
    int err = 0;
    if (!is_int(argv[0]) && LAYOUT(argv[0]) != L_INSTANCE)
        return raise(TypeError, "'%s' object cannot be interpreted as an integer", type_name(argv[0]));
    int64_t c = index_of(argv[0], &err);
    if (err) return NULL;
    if (c < 0 || c > 0x10ffff) return raise(ValueError, "chr() arg not in range(0x110000)");
    char u[4];
    int n;
    utf8_encode((uint32_t)c, u, &n);
    return new_str(u, n);
}

B(b_ord) {
    ARGS("ord", 1, 1);
    Obj *x = argv[0];
    if (IS(x, str)) {
        if (S(x)->clen != 1) return raise(TypeError, "ord() expected a character, but string of length %ld found", (long)S(x)->clen);
        int64_t i = 0;
        return new_int(utf8_decode(S(x)->s, S(x)->len, &i));
    }
    if (IS(x, bytes) || IS(x, bytearray)) {
        int64_t n = IS(x, bytes) ? ((BytesObj *)x)->len : ((ByteArrayObj *)x)->len;
        if (n != 1) return raise(TypeError, "ord() expected a character, but string of length %ld found", (long)n);
        return new_int(IS(x, bytes) ? ((BytesObj *)x)->s[0] : ((ByteArrayObj *)x)->s[0]);
    }
    return raise(TypeError, "ord() expected string of length 1, but %s found", type_name(x));
}

B(b_divmod) {
    ARGS("divmod", 2, 2);
    Obj *a = argv[0], *b = argv[1];
    if ((is_int(a) || IS(a, float)) && (is_int(b) || IS(b, float))) {
        Obj *q = binop(a, b, OP_FLOORDIV);
        if (!q) return NULL;
        Obj *r = binop(a, b, OP_MOD);
        if (!r) return NULL;
        return tuple_pack(2, q, r);
    }
    int found;
    Obj *r = call_special(a, N(__divmod__), 1, &b, &found);
    if (found && r != NotImpl) return r;
    if (found && !r) return NULL;
    r = call_special(b, N(__rdivmod__), 1, &a, &found);
    if (found && r != NotImpl) return r;
    if (found && !r) return NULL;
    return raise(TypeError, "unsupported operand type(s) for divmod(): '%s' and '%s'", type_name(a), type_name(b));
}

static Obj *modpow(Obj *base, Obj *exp, Obj *mod) {
    if (int_sign(mod) == 0) return raise(ValueError, "pow() 3rd argument cannot be 0");
    int negmod = int_sign(mod) < 0;
    Obj *m = negmod ? int_neg(mod) : mod;
    if (int_sign(exp) < 0) {
        // the inverse of base modulo m
        Obj *a = int_binop(base, m, OP_MOD), *b = m, *x0 = new_int(1), *x1 = new_int(0);
        while (int_sign(b) != 0) {
            Obj *q = int_binop(a, b, OP_FLOORDIV);
            Obj *t = int_binop(a, int_binop(q, b, OP_MUL), OP_SUB);
            a = b;
            b = t;
            t = int_binop(x0, int_binop(q, x1, OP_MUL), OP_SUB);
            x0 = x1;
            x1 = t;
        }
        if (int_cmp(a, new_int(1)) != 0) return raise(ValueError, "base is not invertible for the given modulus");
        base = int_binop(x0, m, OP_MOD);
        exp = int_neg(exp);
    }
    Obj *r = new_int(1);
    Obj *bb = int_binop(base, m, OP_MOD);
    Obj *e = exp;
    while (int_sign(e) > 0) {
        if (I(int_binop(e, new_int(1), OP_AND))->v) r = int_binop(int_binop(r, bb, OP_MUL), m, OP_MOD);
        e = int_binop(e, new_int(1), OP_RSHIFT);
        if (int_sign(e) > 0) bb = int_binop(int_binop(bb, bb, OP_MUL), m, OP_MOD);
    }
    r = int_binop(r, m, OP_MOD);
    if (negmod && int_sign(r) != 0) r = int_binop(r, m, OP_SUB);
    if (int_cmp(m, new_int(1)) == 0) r = new_int(0);
    return r;
}

B(b_pow) {
    Obj *base = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "base");
    Obj *exp = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "exp");
    Obj *mod = argc > 2 ? argv[2] : kwarg(argc, argv, kw, "mod");
    if (!base || !exp) return raise(TypeError, "pow() missing required argument");
    if (mod && mod != None) {
        if (!is_int(base) || !is_int(exp) || !is_int(mod))
            return raise(TypeError, "pow() 3rd argument not allowed unless all arguments are integers");
        return modpow(int_arg(base), int_arg(exp), int_arg(mod));
    }
    return binop(base, exp, OP_POW);
}

static Obj *round_float(double v, Obj *nd) {
    if (!nd || nd == None) {
        if (isnan(v)) return raise(ValueError, "cannot convert float NaN to integer");
        if (isinf(v)) return raise(OverflowError, "cannot convert float infinity to integer");
        double r = py_rint(v);   // half to even
        return int_from_double(r);
    }
    int err = 0;
    int64_t n = index_of(nd, &err);
    if (err) return NULL;
    if (!isfinite(v) || v == 0) return new_float(v);
    if (n > 330) return new_float(v);
    if (n < -330) return new_float(0.0 * v);
    if (n >= 0) {
        // exact decimal rounding, half to even, then back to a double
        Obj *s = format_float(v, 'f', (int)n, 0);
        int ok;
        double r = parse_double(S(s)->s[0] == '-' ? S(s)->s + 1 : S(s)->s, &ok);
        if (S(s)->s[0] == '-') r = -r;
        if (r == 0) r = py_copysign(0.0, v);
        return new_float(r);
    }
    // round to tens, hundreds...: through the exact integer
    Obj *iv = int_from_double(trunc(v));
    Obj *p = int_binop(new_int(10), new_int(-n), OP_POW);
    Obj *exact = int_from_double(v);
    (void)iv;
    // v is an integer here when |v| >= 2^53; otherwise do it on the float exactly enough
    double fp = fmod(v, 1.0);
    Obj *q = int_binop(exact, p, OP_FLOORDIV);
    Obj *rem = int_binop(exact, p, OP_MOD);
    Obj *twice = int_binop(rem, new_int(2), OP_MUL);
    int c = int_cmp(twice, p);
    if (c == 0 && fp != 0) c = fp > 0 ? 1 : -1;
    if (c > 0 || (c == 0 && I(int_binop(q, new_int(1), OP_AND))->v)) q = int_binop(q, new_int(1), OP_ADD);
    int of = 0;
    double r = int_to_double(int_binop(q, p, OP_MUL), &of);
    if (of) return raise(OverflowError, "rounded value too large to represent");
    if (r == 0) r = py_copysign(0.0, v);
    return new_float(r);
}

B(b_round) {
    Obj *x = argc ? argv[0] : kwarg(argc, argv, kw, "number");
    Obj *nd = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "ndigits");
    if (!x) return raise(TypeError, "round() missing required argument 'number' (pos 1)");
    if (IS(x, float)) return round_float(((FloatObj *)x)->v, nd);
    if (is_int(x)) {
        if (IS(x, bool)) x = new_int(x == True);
        if (!nd || nd == None) return x;
        int err = 0;
        int64_t n = index_of(nd, &err);
        if (err) return NULL;
        if (n >= 0) return x;
        Obj *p = int_binop(new_int(10), new_int(-n), OP_POW);
        Obj *q = int_binop(x, p, OP_FLOORDIV), *rem = int_binop(x, p, OP_MOD);
        int c = int_cmp(int_binop(rem, new_int(2), OP_MUL), p);
        if (c > 0 || (c == 0 && I(int_binop(q, new_int(1), OP_AND))->v)) q = int_binop(q, new_int(1), OP_ADD);
        return int_binop(q, p, OP_MUL);
    }
    int found;
    Obj *r = call_special(x, N(__round__), nd && nd != None ? 1 : 0, &nd, &found);
    if (found) return r;
    return raise(TypeError, "type %s doesn't define __round__ method", type_name(x));
}

static Obj *min_max(int argc, Obj **argv, Obj *kw, int want_max) {
    const char *name = want_max ? "max" : "min";
    Obj *key = kwarg(argc, argv, kw, "key"), *dflt = kwarg(argc, argv, kw, "default");
    if (key == None) key = NULL;
    for (int i = 0; i < nkw(kw); i++) {
        Obj *k = T(kw)->items[i];
        if (!str_eqz(k, "key") && !str_eqz(k, "default"))
            return raise(TypeError, "%s() got an unexpected keyword argument '%s'", name, S(k)->s);
    }
    if (!argc) return raise(TypeError, "%s expected at least 1 argument, got 0", name);
    Obj *it;
    if (argc == 1) {
        it = iter(argv[0]);
        if (!it) return NULL;
    } else {
        if (dflt) return raise(TypeError, "Cannot specify a default for %s() with multiple positional arguments", name);
        Obj *t = new_tuple(argc);
        memcpy(T(t)->items, argv, argc * sizeof(Obj *));
        it = iter(t);
    }
    Obj *best = NULL, *bestk = NULL, *v;
    while ((v = next(it))) {
        Obj *k = key ? call1(key, v) : v;
        if (!k) return NULL;
        if (!best) {
            best = v;
            bestk = k;
            continue;
        }
        int c = want_max ? lt(bestk, k) : lt(k, bestk);
        if (c < 0) return NULL;
        if (c) {
            best = v;
            bestk = k;
        }
    }
    if (vm.exc) return NULL;
    if (!best) {
        if (dflt) return dflt;
        return raise(ValueError, "%s() iterable argument is empty", name);
    }
    return best;
}
B(b_max) { return min_max(argc, argv, kw, 1); }
B(b_min) { return min_max(argc, argv, kw, 0); }

B(b_sum) {
    Obj *start = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "start");
    if (argc < 1) return raise(TypeError, "sum() takes at least 1 positional argument (0 given)");
    if (start && (IS(start, str))) return raise(TypeError, "sum() can't sum strings [use ''.join(seq) instead]");
    if (start && IS(start, bytes)) return raise(TypeError, "sum() can't sum bytes [use b''.join(seq) instead]");
    Obj *it = iter(argv[0]);
    if (!it) return NULL;
    Obj *acc = start ? start : new_int(0);
    Obj *v;
    // floats: compensated summation, as CPython 3.12 does
    while ((v = next(it))) {
        if (IS(acc, float) && (IS(v, float) || (is_int(v) && !I(v)->big))) {
            double f = ((FloatObj *)acc)->v, c = 0.0;
            Obj *cur = v;
            while (1) {
                double x;
                if (IS(cur, float)) x = ((FloatObj *)cur)->v;
                else if (is_int(cur) && !I(cur)->big) x = (double)I(cur)->v;
                else break;
                double t = f + x;
                if (fabs(f) >= fabs(x)) c += (f - t) + x;
                else c += (x - t) + f;
                f = t;
                cur = next(it);
                if (!cur) break;
            }
            if (c && isfinite(c)) f += c;
            acc = new_float(f);
            if (!cur) break;
            v = cur;
        }
        acc = binop(acc, v, OP_ADD);
        if (!acc) return NULL;
    }
    if (vm.exc) return NULL;
    return acc;
}

B(b_sorted) {
    if (argc != 1) return raise(TypeError, "sorted expected 1 argument, got %d", argc);
    Obj *l = list_from_iter(argv[0]);
    if (!l) return NULL;
    Obj *key = kwarg(argc, argv, kw, "key"), *rev = kwarg(argc, argv, kw, "reverse");
    int r = rev ? truthy(rev) : 0;
    if (sorted_list(l, key, r)) return NULL;
    return l;
}

B(b_reversed) {
    ARGS("reversed", 1, 1);
    Obj *x = argv[0];
    int found;
    if (LAYOUT(x) == L_INSTANCE) {
        Obj *r = call_special(x, N(__reversed__), 0, NULL, &found);
        if (found) return r;
    }
    if (IS(x, range)) {
        RangeObj *g = (RangeObj *)x;
        int64_t n = length(x);
        IterObj *it = (IterObj *)new_iter(IT_RANGE, NULL);
        it->i = g->start + (n - 1) * g->step;
        it->step = -g->step;
        it->n = n;
        return (Obj *)it;
    }
    if (IS(x, dict) || IS(x, dictview)) {
        Obj *l = list_from_iter(x);
        if (!l) return NULL;
        x = l;
    }
    if (IS(x, set) || IS(x, frozenset) || LAYOUT(x) == L_ITER || LAYOUT(x) == L_GEN)
        return raise(TypeError, "'%s' object is not reversible", type_name(x));
    int64_t n = length(x);
    if (n < 0) {
        clear_exc();
        return raise(TypeError, "'%s' object is not reversible", type_name(x));
    }
    IterObj *it = (IterObj *)new_iter(IT_REVERSED, x);
    it->i = n - 1;
    return (Obj *)it;
}

B(b_enumerate) {
    Obj *x = argc ? argv[0] : kwarg(argc, argv, kw, "iterable");
    Obj *start = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "start");
    if (!x) return raise(TypeError, "enumerate() missing required argument 'iterable'");
    Obj *it = iter(x);
    if (!it) return NULL;
    IterObj *e = (IterObj *)new_iter(IT_ENUMERATE, it);
    if (start) {
        if (!is_int(start)) return raise(TypeError, "'%s' object cannot be interpreted as an integer", type_name(start));
        if (I(start)->big) e->a = start;
        else e->i = I(start)->v;
    }
    return (Obj *)e;
}

static Obj *iters_of(int argc, Obj **argv) {
    Obj *t = new_tuple(argc);
    for (int i = 0; i < argc; i++) {
        Obj *it = iter(argv[i]);
        if (!it) return NULL;
        T(t)->items[i] = it;
    }
    return t;
}

B(b_zip) {
    Obj *strict = kwarg(argc, argv, kw, "strict");
    Obj *its = iters_of(argc, argv);
    if (!its) return NULL;
    IterObj *z = (IterObj *)new_iter(IT_ZIP, its);
    z->step = strict ? truthy(strict) : 0;
    return (Obj *)z;
}

B(b_map) {
    NOKW("map");
    if (argc < 2) return raise(TypeError, "map() must have at least two arguments.");
    Obj *its = iters_of(argc - 1, argv + 1);
    if (!its) return NULL;
    IterObj *m = (IterObj *)new_iter(IT_MAP, its);
    m->a = argv[0];
    return (Obj *)m;
}

B(b_filter) {
    NOKW("filter");
    ARGS("filter", 2, 2);
    Obj *it = iter(argv[1]);
    if (!it) return NULL;
    IterObj *f = (IterObj *)new_iter(IT_FILTER, it);
    f->a = argv[0];
    return (Obj *)f;
}

B(b_iter) {
    ARGS("iter", 1, 2);
    if (argc == 1) return iter(argv[0]);
    if (!is_callable(argv[0])) return raise(TypeError, "iter(v, w): v must be callable");
    IterObj *it = (IterObj *)new_iter(IT_CALLABLE, NULL);
    it->a = argv[0];
    it->b = argv[1];
    return (Obj *)it;
}

B(b_next) {
    ARGS("next", 1, 2);
    Obj *x = argv[0];
    if (LAYOUT(x) == L_INSTANCE && !type_lookup(TYPE(x), N(__next__)))
        return raise(TypeError, "'%s' object is not an iterator", type_name(x));
    if (LAYOUT(x) != L_INSTANCE && LAYOUT(x) != L_ITER && LAYOUT(x) != L_GEN && LAYOUT(x) != L_FILE)
        return raise(TypeError, "'%s' object is not an iterator", type_name(x));
    if (IS(x, gen)) {
        int y;
        Obj *r = gen_send((GenObj *)x, None, &y);
        if (!r) {
            if (argc > 1 && exc_is(StopIteration)) {
                clear_exc();
                return argv[1];
            }
            return NULL;
        }
        if (!y) {
            if (argc > 1) return argv[1];
            return raise_obj(new_exception(StopIteration, r == None ? NULL : r));
        }
        return r;
    }
    Obj *v = next(x);
    if (v) return v;
    if (vm.exc) {
        if (argc > 1 && exc_is(StopIteration)) {
            clear_exc();
            return argv[1];
        }
        return NULL;
    }
    if (argc > 1) return argv[1];
    return raise(StopIteration, "");
}

static int isinstance_any(Obj *o, Obj *cls, int sub) {
    if (IS(cls, tuple)) {
        for (int64_t i = 0; i < T(cls)->n; i++) {
            int r = isinstance_any(o, T(cls)->items[i], sub);
            if (r) return r;
        }
        return 0;
    }
    if (!is_type(cls))
        return raise_i(TypeError, sub ? "issubclass() arg 2 must be a class, a tuple of classes, or a union"
                                      : "isinstance() arg 2 must be a type, a tuple of types, or a union");
    // a metaclass's __instancecheck__ / __subclasscheck__ (abc.ABCMeta)
    Type *meta = TYPE(cls);
    if (meta != &type_type) {
        Obj *chk = type_lookup(meta, sub ? N(__subclasscheck__) : N(__instancecheck__));
        if (chk && IS(chk, func)) {
            Obj *a[2] = {cls, o};
            Obj *r = call(chk, 2, a, NULL);
            if (!r) return -1;
            return truthy(r);
        }
    }
    if (sub) {
        if (!is_type(o)) return raise_i(TypeError, "issubclass() arg 1 must be a class");
        return is_subtype(TY(o), TY(cls));
    }
    if (isinstance(o, TY(cls))) return 1;
    // obj.__class__ can be a property (mocks)...
    return 0;
}
B(b_isinstance) {
    ARGS("isinstance", 2, 2);
    int r = isinstance_any(argv[0], argv[1], 0);
    return r < 0 ? NULL : py_bool(r);
}
B(b_issubclass) {
    ARGS("issubclass", 2, 2);
    int r = isinstance_any(argv[0], argv[1], 1);
    return r < 0 ? NULL : py_bool(r);
}

B(b_getattr) {
    ARGS("getattr", 2, 3);
    if (!IS(argv[1], str)) return raise(TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
    Obj *v = getattr(argv[0], argv[1]);
    if (!v && argc > 2 && exc_is(AttributeError)) {
        clear_exc();
        return argv[2];
    }
    return v;
}
B(b_setattr) {
    ARGS("setattr", 3, 3);
    if (!IS(argv[1], str)) return raise(TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
    return setattr(argv[0], intern_str(argv[1]), argv[2]) ? NULL : None;
}
B(b_delattr) {
    ARGS("delattr", 2, 2);
    return delattr(argv[0], intern_str(argv[1])) ? NULL : None;
}
B(b_hasattr) {
    ARGS("hasattr", 2, 2);
    if (!IS(argv[1], str)) return raise(TypeError, "attribute name must be string, not '%s'", type_name(argv[1]));
    Obj *v = getattr(argv[0], argv[1]);
    if (v) return True;
    if (exc_is(AttributeError)) {
        clear_exc();
        return False;
    }
    return NULL;
}

B(b_hash) {
    ARGS("hash", 1, 1);
    int err = 0;
    int64_t h = hash(argv[0], &err);
    if (err) return NULL;
    return new_int(h);
}

B(b_id) {
    ARGS("id", 1, 1);
    return new_int((int64_t)(uintptr_t)argv[0]);
}

B(b_format) {
    ARGS("format", 1, 2);
    Obj *spec = argc > 1 ? argv[1] : intern("");
    if (!IS(spec, str)) return raise(TypeError, "format() argument 2 must be str, not %s", type_name(spec));
    return format_obj(argv[0], spec);
}

// dir(): the names an object has, sorted
static void add_keys(Obj *set, Obj *dict) {
    if (!dict || !IS(dict, dict)) return;
    int64_t pos = 0;
    Obj *k, *v;
    while (dict_next(dict, &pos, &k, &v))
        if (IS(k, str)) set_add(set, k);
}

Obj *obj_dir(Obj *o) {
    Obj *names = new_set(0);
    if (IS(o, module)) add_keys(names, ((ModuleObj *)o)->dict);
    else if (is_type(o)) {
        Obj *mro = TY(o)->mro;
        for (int64_t i = 0; i < T(mro)->n; i++) add_keys(names, TY(T(mro)->items[i])->dict);
    } else {
        if (LAYOUT(o) == L_INSTANCE) add_keys(names, ((InstanceObj *)o)->dict);
        if (IS(o, func) && F(o)->dict) add_keys(names, F(o)->dict);
        Obj *mro = TYPE(o)->mro;
        for (int64_t i = 0; i < T(mro)->n; i++) add_keys(names, TY(T(mro)->items[i])->dict);
        if (LAYOUT(o) == L_INSTANCE || IS(o, func)) set_add(names, N(__class__));
    }
    Obj *l = list_from_iter(names);
    sorted_list(l, NULL, 0);
    return l;
}

Obj *frame_locals(Frame *f) {
    if (!f) return new_dict();
    if (f->locals) return f->locals;
    Obj *d = new_dict();
    Code *c = f->code;
    for (int i = 0; i < c->nlocals && i < T(c->varnames)->n; i++)
        if (f->fast[i]) dict_set(d, T(c->varnames)->items[i], f->fast[i]);
    for (int i = 0; i < c->ncells; i++) {
        Obj *v = ((CellObj *)f->cells[i])->v;
        if (v) dict_set(d, T(c->cellvars)->items[i], v);
    }
    for (int i = 0; i < c->nfrees; i++) {
        Obj *v = ((CellObj *)f->cells[c->ncells + i])->v;
        if (v && !(c->flags & CO_CLASS)) dict_set(d, T(c->freevars)->items[i], v);
    }
    return d;
}

B(b_dir) {
    ARGS("dir", 0, 1);
    if (!argc) {
        Obj *l = list_from_iter(frame_locals(vm.frame));
        sorted_list(l, NULL, 0);
        return l;
    }
    int found;
    if (LAYOUT(argv[0]) == L_INSTANCE) {
        Obj *r = call_special(argv[0], N(__dir__), 0, NULL, &found);
        if (found) {
            if (!r) return NULL;
            Obj *l = list_from_iter(r);
            if (l) sorted_list(l, NULL, 0);
            return l;
        }
    }
    return obj_dir(argv[0]);
}

B(b_globals) {
    ARGS("globals", 0, 0);
    return vm.frame ? vm.frame->globals : new_dict();
}
B(b_locals) {
    ARGS("locals", 0, 0);
    return frame_locals(vm.frame);
}
B(b_vars) {
    ARGS("vars", 0, 1);
    if (!argc) return frame_locals(vm.frame);
    Obj *d = getattr(argv[0], N(__dict__));
    if (!d && exc_is(AttributeError)) {
        clear_exc();
        return raise(TypeError, "vars() argument must have __dict__ attribute");
    }
    return d;
}

// eval, exec, compile
static Obj *source_of(Obj *x, const char **out) {
    if (IS(x, str)) {
        *out = S(x)->s;
        return x;
    }
    if (IS(x, bytes)) {
        Obj *s = new_str((char *)((BytesObj *)x)->s, ((BytesObj *)x)->len);
        *out = S(s)->s;
        return s;
    }
    return raise(TypeError, "exec() arg 1 must be a string, bytes or code object");
}

static Obj *run_codeobj(Code *c, Obj *g, Obj *l) {
    if (!dict_get(g, N(__builtins__))) dict_set(g, N(__builtins__), vm.builtins);
    return run_code(c, g, l);
}

static Obj *eval_exec(int argc, Obj **argv, Obj *kw, int mode) {
    const char *name = mode == MODE_EVAL ? "eval" : "exec";
    if (check_args(name, argc, 1, 3)) return NULL;
    Obj *g = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "globals");
    Obj *l = argc > 2 ? argv[2] : kwarg(argc, argv, kw, "locals");
    if (g == None) g = NULL;
    if (l == None) l = NULL;
    if (g && !IS(g, dict)) return raise(TypeError, "%s() globals must be a dict, not %s", name, type_name(g));
    if (!g) {
        g = vm.frame ? vm.frame->globals : new_dict();
        if (!l) l = frame_locals(vm.frame);
    }
    if (!l) l = g;
    if (IS(argv[0], code)) return run_codeobj((Code *)argv[0], g, l);
    const char *src;
    Obj *s = source_of(argv[0], &src);
    if (!s) return NULL;
    if (mode == MODE_EVAL) {
        while (*src == ' ' || *src == '\t') src++;
    }
    if (!dict_get(g, N(__builtins__))) dict_set(g, N(__builtins__), vm.builtins);
    Obj *r = exec_source(src, "<string>", g, l, mode);
    if (!r) return NULL;
    return mode == MODE_EVAL ? r : None;
}
B(b_eval) { return eval_exec(argc, argv, kw, MODE_EVAL); }
B(b_exec) { return eval_exec(argc, argv, kw, MODE_EXEC); }

B(b_compile) {
    Obj *src = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "source");
    Obj *fname = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "filename");
    Obj *mode = argc > 2 ? argv[2] : kwarg(argc, argv, kw, "mode");
    if (!src || !fname || !mode) return raise(TypeError, "compile() missing required argument");
    const char *s;
    if (!source_of(src, &s)) return NULL;
    int m = str_eqz(mode, "eval") ? MODE_EVAL : str_eqz(mode, "single") ? MODE_SINGLE : str_eqz(mode, "exec") ? MODE_EXEC : -1;
    if (m < 0) return raise(ValueError, "compile() mode must be 'exec', 'eval' or 'single'");
    Obj *fn = str(fname);
    if (!fn) return NULL;
    if (!source_cache) {
        source_cache = new_dict();
        gc_root(&source_cache);
    }
    dict_set(source_cache, fn, IS(src, str) ? src : new_strz(s));
    gc_paused++;
    Code *c = compile_source(s, S(fn)->s, m);
    gc_paused--;
    return (Obj *)c;
}

B(b_import) {
    Obj *name = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "name");
    Obj *g = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "globals");
    Obj *fl = argc > 3 ? argv[3] : kwarg(argc, argv, kw, "fromlist");
    Obj *lv = argc > 4 ? argv[4] : kwarg(argc, argv, kw, "level");
    if (!name || !IS(name, str)) return raise(TypeError, "__import__() argument 1 must be str");
    int level = lv ? (int)I(lv)->v : 0;
    if (fl && (fl == None || !truthy(fl))) fl = NULL;
    return import_module(intern_str(name), g && g != None ? g : NULL, fl, level);
}

B(b_open) {
    Obj *file = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "file");
    Obj *mode = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "mode");
    if (!file) return raise(TypeError, "open() missing required argument 'file' (pos 1)");
    if (mode && !IS(mode, str)) return raise(TypeError, "open() argument 'mode' must be str, not %s", type_name(mode));
    if (is_int(file)) {
        int64_t fd = I(file)->v;
        const char *m = mode ? S(mode)->s : "r";
        FILE *fp = fd == 0 ? stdin : fd == 1 ? stdout : fd == 2 ? stderr : NULL;
        if (!fp) return raise(OSError, "[Errno 9] Bad file descriptor");
        return new_file(fp, "<fd>", m, 0);
    }
    Obj *path = file;
    if (!IS(path, str)) {
        int found;
        Obj *p = call_special(file, intern("__fspath__"), 0, NULL, &found);
        if (!found) return raise(TypeError, "expected str, bytes or os.PathLike object, not %s", type_name(file));
        if (!p) return NULL;
        path = p;
    }
    return file_open(path, mode ? S(mode)->s : "r");
}

#include <errno.h>
Obj *new_file(FILE *f, const char *name, const char *mode, int owned) {
    FileObj *o = gc_alloc(&file_type, sizeof(FileObj));
    o->f = f;
    o->name = new_strz(name);
    o->mode = new_strz(mode);
    o->binary = strchr(mode, 'b') != NULL;
    o->readable = strchr(mode, 'r') || strchr(mode, '+');
    o->writable = strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, 'x') || strchr(mode, '+');
    o->owned = owned;
    return (Obj *)o;
}

Obj *file_open(Obj *path, const char *mode) {
    char m[8];
    int k = 0;
    int bad = 0, kinds = 0;
    for (const char *p = mode; *p; p++) {
        if (strchr("rwax", *p)) kinds++;
        else if (!strchr("bt+", *p)) bad = 1;
    }
    if (bad || kinds != 1) return raise(ValueError, "invalid mode: '%s'", mode);
    char base = 'r';
    for (const char *p = mode; *p; p++)
        if (strchr("rwax", *p)) base = *p;
    int plus = strchr(mode, '+') != NULL;
    if (base == 'x') {
        FILE *t = fopen(S(path)->s, "r");
        if (t) {
            fclose(t);
            Obj *e = new_exception(FileExistsError, NULL);
            dict_set_str(((InstanceObj *)e)->dict, "args", tuple_pack(2, new_int(EEXIST), new_strz("File exists")));
            dict_set_str(((InstanceObj *)e)->dict, "errno", new_int(EEXIST));
            dict_set_str(((InstanceObj *)e)->dict, "strerror", new_strz("File exists"));
            dict_set_str(((InstanceObj *)e)->dict, "filename", path);
            return raise_obj(e);
        }
        base = 'w';
    }
    m[k++] = base;
    if (plus) m[k++] = '+';
    m[k++] = 'b';
    m[k] = 0;
    FILE *f = fopen(S(path)->s, m);
    if (!f) {
        int en = errno;
        Type *t = en == ENOENT ? FileNotFoundError : en == EISDIR ? IsADirectoryError : en == EACCES ? PermissionError : OSError;
        const char *msg = en == ENOENT ? "No such file or directory" : en == EISDIR ? "Is a directory" : en == EACCES ? "Permission denied" : strerror(en);
        Obj *e = new_exception(t, NULL);
        dict_set_str(((InstanceObj *)e)->dict, "args", tuple_pack(2, new_int(en), new_strz(msg)));
        dict_set_str(((InstanceObj *)e)->dict, "errno", new_int(en));
        dict_set_str(((InstanceObj *)e)->dict, "strerror", new_strz(msg));
        dict_set_str(((InstanceObj *)e)->dict, "filename", path);
        return raise_obj(e);
    }
    char full[8];
    snprintf(full, sizeof full, "%c%s%s", strchr(mode, 'x') ? 'x' : base, plus ? "+" : "", strchr(mode, 'b') ? "b" : "");
    Obj *o = new_file(f, S(path)->s, full, 1);
    ((FileObj *)o)->name = path;
    return o;
}

B(b_exit) {
    ARGS("exit", 0, 1);
    Obj *e = new_exception(SystemExit, argc ? argv[0] : NULL);
    dict_set_str(((InstanceObj *)e)->dict, "code", argc ? argv[0] : None);
    return raise_obj(e);
}

B(b_breakpoint) { return None; }

void builtins_init(void) {
    Obj *b = vm.builtins;
    static const struct { const char *name; Type *t; } types[] = {
        {"type", &type_type}, {"object", &object_type}, {"bool", &bool_type}, {"int", &int_type},
        {"float", &float_type}, {"str", &str_type}, {"bytes", &bytes_type}, {"bytearray", &bytearray_type},
        {"tuple", &tuple_type}, {"list", &list_type}, {"dict", &dict_type}, {"set", &set_type},
        {"frozenset", &frozenset_type}, {"range", &range_type}, {"slice", &slice_type},
        {"property", &property_type}, {"staticmethod", &staticmethod_type},
        {"classmethod", &classmethod_type}, {"super", &super_type},
    };
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) dict_set_str(b, types[i].name, (Obj *)types[i].t);
    dict_set_str(b, "None", None);
    dict_set_str(b, "True", True);
    dict_set_str(b, "False", False);
    dict_set_str(b, "NotImplemented", NotImpl);
    dict_set_str(b, "Ellipsis", Ellipsis);
    dict_set_str(b, "__debug__", True);
    dict_set_str(b, "__name__", intern("builtins"));
    static const struct { const char *name; CFunc fn; } fns[] = {
        {"print", b_print}, {"input", b_input}, {"len", b_len}, {"abs", b_abs}, {"all", b_all},
        {"any", b_any}, {"repr", b_repr}, {"ascii", b_ascii}, {"bin", b_bin}, {"oct", b_oct},
        {"hex", b_hex}, {"callable", b_callable}, {"chr", b_chr}, {"ord", b_ord}, {"divmod", b_divmod},
        {"pow", b_pow}, {"round", b_round}, {"max", b_max}, {"min", b_min}, {"sum", b_sum},
        {"sorted", b_sorted}, {"reversed", b_reversed}, {"enumerate", b_enumerate}, {"zip", b_zip},
        {"map", b_map}, {"filter", b_filter}, {"iter", b_iter}, {"next", b_next},
        {"isinstance", b_isinstance}, {"issubclass", b_issubclass}, {"getattr", b_getattr},
        {"setattr", b_setattr}, {"delattr", b_delattr}, {"hasattr", b_hasattr}, {"hash", b_hash},
        {"id", b_id}, {"format", b_format}, {"dir", b_dir}, {"globals", b_globals},
        {"locals", b_locals}, {"vars", b_vars}, {"eval", b_eval}, {"exec", b_exec},
        {"compile", b_compile}, {"__import__", b_import}, {"open", b_open}, {"exit", b_exit},
        {"quit", b_exit}, {"breakpoint", b_breakpoint},
    };
    for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) add_func(b, fns[i].name, fns[i].fn);
    add_dunders();
}

// --- subclasses of built-in types ---

extern Obj *builtin_compare(Obj *a, Obj *b, int op);
extern Obj *builtin_binop(Obj *a, Obj *b, int op);
extern Obj *builtin_getitem(Obj *o, Obj *k);
extern int builtin_setitem(Obj *o, Obj *k, Obj *v);
extern int builtin_delitem(Obj *o, Obj *k);
extern int builtin_contains(Obj *o, Obj *k);
extern Obj *builtin_repr(Obj *o);
extern int64_t hash_layout(Obj *o, int *err);

static Type *builtin_base(Type *t) {
    for (int64_t i = 0; i < T(t->mro)->n; i++) {
        Type *b = TY(T(t->mro)->items[i]);
        if (b->builtin && b->layout == t->layout) return b;
    }
    return &object_type;
}

static int64_t layout_size(Obj *o) {
    if (o->size) return o->size;
    switch (LAYOUT(o)) {
    case L_INT: return sizeof(IntObj);
    case L_FLOAT: return sizeof(FloatObj);
    case L_STR: return sizeof(StrObj) + S(o)->len + 1;
    case L_BYTES: return sizeof(BytesObj) + ((BytesObj *)o)->len + 1;
    case L_TUPLE: return sizeof(TupleObj) + T(o)->n * sizeof(Obj *);
    default: return sizeof(InstanceObj);
    }
}

// a copy of a built-in object as an instance of the subclass t; buffers move to the copy
static Obj *as_subclass(Obj *v, Type *t) {
    int64_t size = layout_size(v);
    Obj *o = gc_alloc(t, ((size + 7) & ~7) + sizeof(Obj *));
    uint32_t mark = o->mark;
    Obj *next = o->gcnext;
    memcpy((char *)o + sizeof(Obj), (char *)v + sizeof(Obj), size - sizeof(Obj));
    o->mark = mark;
    o->gcnext = next;
    *slot_dict(o) = NULL;
    switch (LAYOUT(v)) {
    case L_INT: I(v)->big = NULL; break;
    case L_LIST: L(v)->items = NULL; L(v)->n = L(v)->cap = 0; break;
    case L_DICT: D(v)->e = NULL; D(v)->ix = NULL; D(v)->n = D(v)->live = D(v)->cap = D(v)->isize = 0; break;
    case L_SETOBJ: case L_FROZENSET: SET(v)->t = NULL; SET(v)->used = SET(v)->fill = 0; SET(v)->mask = -1; break;
    case L_BYTEARRAY: ((ByteArrayObj *)v)->s = NULL; ((ByteArrayObj *)v)->len = 0; break;
    }
    if (IS(o, str)) S(o)->hash = -1;
    return o;
}

// cls.__new__(cls, ...) for a class derived from a built-in type
Obj *builtin_new(Type *t, int argc, Obj **argv, Obj *kwnames) {
    Type *base = builtin_base(t);
    Obj *v;
    switch (base->layout) {
    case L_LIST: v = new_list(0); break;
    case L_DICT: v = new_dict(); break;
    case L_SETOBJ: v = new_set(0); break;
    case L_BYTEARRAY: v = new_bytearray("", 0); break;
    default: {
        // immutable: the value comes from the arguments; ignore keywords the subclass takes
        v = make_builtin_obj(base, argc, argv, base == &int_type || base == &str_type ? kwnames : NULL);
        if (!v) return NULL;
    }
    }
    if (t == base) return v;
    return as_subclass(v, t);
}

// list.__init__ and the like: fill a mutable object from the arguments
int builtin_init(Obj *o, int argc, Obj **argv, Obj *kwnames) {
    int nkw = kwnames ? (int)T(kwnames)->n : 0;
    switch (LAYOUT(o)) {
    case L_LIST:
        if (argc > 1) return raise_i(TypeError, "list expected at most 1 argument, got %d", argc);
        L(o)->n = 0;
        return argc ? list_extend(o, argv[0]) : 0;
    case L_DICT:
        if (argc > 1) return raise_i(TypeError, "dict expected at most 1 argument, got %d", argc);
        if (argc && dict_update(o, argv[0])) return -1;
        for (int i = 0; i < nkw; i++)
            if (dict_set(o, T(kwnames)->items[i], argv[argc + i])) return -1;
        return 0;
    case L_SETOBJ:
        if (argc > 1) return raise_i(TypeError, "set expected at most 1 argument, got %d", argc);
        return argc && !fill_from(o, argv[0], 1) ? -1 : 0;
    case L_BYTEARRAY:
        if (argc) {
            Obj *b = bytes_from(argv[0], argc > 1 ? argv[1] : NULL, 1);
            if (!b) return -1;
            ByteArrayObj *d = (ByteArrayObj *)o, *s = (ByteArrayObj *)b;
            free(d->s);
            d->s = s->s;
            d->len = s->len;
            d->cap = s->cap;
            s->s = NULL;
            s->len = 0;
        }
        return 0;
    }
    return 0;
}

#define W(name) static Obj *name(Obj *self, int argc, Obj **argv, Obj *kw)
W(w_new) {
    if (argc < 1 || !is_type(argv[0])) return raise(TypeError, "__new__(X): X is not a type object");
    Type *t = TY(argv[0]);
    if (t->builtin) return make_builtin_obj(t, argc - 1, argv + 1, kw);
    return builtin_new(t, argc - 1, argv + 1, kw);
}
W(w_init) { return builtin_init(self, argc, argv, kw) ? NULL : None; }
W(w_getitem) { ARGS("__getitem__", 1, 1); return builtin_getitem(self, argv[0]); }
W(w_setitem) { ARGS("__setitem__", 2, 2); return builtin_setitem(self, argv[0], argv[1]) ? NULL : None; }
W(w_delitem) { ARGS("__delitem__", 1, 1); return builtin_delitem(self, argv[0]) ? NULL : None; }
W(w_contains) {
    ARGS("__contains__", 1, 1);
    int r = builtin_contains(self, argv[0]);
    return r < 0 ? NULL : py_bool(r);
}
W(w_iter) { return builtin_iter(self); }
W(w_repr) { return builtin_repr(self); }
W(w_str) { return IS(self, str) ? new_str(S(self)->s, S(self)->len) : IS(self, float) ? float_repr(((FloatObj *)self)->v) : builtin_repr(self); }
W(w_len) {
    switch (LAYOUT(self)) {
    case L_STR: return new_int(S(self)->clen);
    case L_BYTES: return new_int(((BytesObj *)self)->len);
    case L_BYTEARRAY: return new_int(((ByteArrayObj *)self)->len);
    case L_TUPLE: return new_int(T(self)->n);
    case L_LIST: return new_int(L(self)->n);
    case L_DICT: return new_int(D(self)->live);
    case L_SETOBJ: case L_FROZENSET: return new_int(SET(self)->used);
    }
    int64_t n = length(self);
    return n < 0 ? NULL : new_int(n);
}
W(w_hash) {
    int err = 0;
    int64_t h = hash_layout(self, &err);
    return err ? NULL : new_int(h);
}
W(w_bool) {
    if (is_int(self)) return py_bool(int_sign(self) != 0);
    if (IS(self, float)) return py_bool(((FloatObj *)self)->v != 0);
    Obj *n = w_len(self, 0, NULL, NULL);
    return n ? py_bool(I(n)->v != 0) : NULL;
}
#define CMPW(name, op) W(name) { ARGS(#name, 1, 1); return builtin_compare(self, argv[0], op); }
CMPW(w_lt, CMP_LT) CMPW(w_le, CMP_LE) CMPW(w_eq, CMP_EQ) CMPW(w_ne, CMP_NE) CMPW(w_gt, CMP_GT) CMPW(w_ge, CMP_GE)
#define BINW(name, rname, op) \
    W(name) { ARGS(#name, 1, 1); return builtin_binop(self, argv[0], op); } \
    W(rname) { ARGS(#rname, 1, 1); return builtin_binop(argv[0], self, op); }
BINW(w_add, w_radd, OP_ADD) BINW(w_sub, w_rsub, OP_SUB) BINW(w_mul, w_rmul, OP_MUL)
BINW(w_truediv, w_rtruediv, OP_TRUEDIV) BINW(w_floordiv, w_rfloordiv, OP_FLOORDIV) BINW(w_mod, w_rmod, OP_MOD)
BINW(w_pow, w_rpow, OP_POW) BINW(w_lshift, w_rlshift, OP_LSHIFT) BINW(w_rshift, w_rrshift, OP_RSHIFT)
BINW(w_and, w_rand, OP_AND) BINW(w_xor, w_rxor, OP_XOR) BINW(w_or, w_ror, OP_OR)
W(w_neg) { return IS(self, float) ? new_float(-((FloatObj *)self)->v) : int_neg(IS(self, bool) ? new_int(self == True) : self); }
W(w_int) { return IS(self, float) ? int_from_obj(self) : new_int(0) == NULL ? NULL : (I(self)->big ? int_binop(self, new_int(0), OP_ADD) : new_int(I(self)->v)); }
W(w_float) { return float_from_obj(IS(self, float) ? new_float(((FloatObj *)self)->v) : self); }
W(w_format) {
    ARGS("__format__", 1, 1);
    extern Obj *format_builtin(Obj *o, Obj *spec);
    return format_builtin(self, argv[0]);
}

static void add_dunders(void) {
    Type *seqs[] = {&range_type, &dictview_type};
    for (int i = 0; i < 2; i++) {
        add_method(seqs[i], "__len__", w_len);
        add_method(seqs[i], "__iter__", w_iter);
        add_method(seqs[i], "__contains__", w_contains);
    }
    add_method(&range_type, "__getitem__", w_getitem);
    Type *types[] = {&int_type, &float_type, &str_type, &bytes_type, &tuple_type, &list_type, &dict_type,
                     &set_type, &frozenset_type, &bytearray_type};
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        Type *t = types[i];
        int l = t->layout;
        dict_set_str(t->dict, "__new__", new_builtin("__new__", w_new, NULL, 0));
        add_method(t, "__repr__", w_repr);
        add_method(t, "__str__", w_str);
        add_method(t, "__hash__", w_hash);
        add_method(t, "__format__", w_format);
        add_method(t, "__eq__", w_eq); add_method(t, "__ne__", w_ne); add_method(t, "__lt__", w_lt);
        add_method(t, "__le__", w_le); add_method(t, "__gt__", w_gt); add_method(t, "__ge__", w_ge);
        if (l == L_LIST || l == L_DICT || l == L_SETOBJ || l == L_BYTEARRAY) add_method(t, "__init__", w_init);
        if (l != L_INT && l != L_FLOAT) {
            add_method(t, "__len__", w_len);
            add_method(t, "__contains__", w_contains);
            add_method(t, "__iter__", w_iter);
        }
        if (l != L_INT && l != L_FLOAT && l != L_SETOBJ && l != L_FROZENSET) add_method(t, "__getitem__", w_getitem);
        if (l == L_LIST || l == L_DICT || l == L_BYTEARRAY) {
            add_method(t, "__setitem__", w_setitem);
            add_method(t, "__delitem__", w_delitem);
        }
        add_method(t, "__add__", w_add); add_method(t, "__radd__", w_radd);
        add_method(t, "__mul__", w_mul); add_method(t, "__rmul__", w_rmul);
        add_method(t, "__mod__", w_mod); add_method(t, "__rmod__", w_rmod);
        add_method(t, "__or__", w_or); add_method(t, "__ror__", w_ror);
        add_method(t, "__and__", w_and); add_method(t, "__rand__", w_rand);
        add_method(t, "__sub__", w_sub); add_method(t, "__rsub__", w_rsub);
        add_method(t, "__xor__", w_xor); add_method(t, "__rxor__", w_rxor);
        if (l == L_INT || l == L_FLOAT) {
            add_method(t, "__truediv__", w_truediv); add_method(t, "__rtruediv__", w_rtruediv);
            add_method(t, "__floordiv__", w_floordiv); add_method(t, "__rfloordiv__", w_rfloordiv);
            add_method(t, "__pow__", w_pow); add_method(t, "__rpow__", w_rpow);
            add_method(t, "__neg__", w_neg); add_method(t, "__bool__", w_bool);
            add_method(t, "__int__", w_int); add_method(t, "__float__", w_float);
        }
        if (l == L_INT) {
            add_method(t, "__lshift__", w_lshift); add_method(t, "__rlshift__", w_rlshift);
            add_method(t, "__rshift__", w_rshift); add_method(t, "__rrshift__", w_rrshift);
        }
    }
}
