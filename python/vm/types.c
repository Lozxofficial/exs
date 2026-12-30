// The built-in types: their objects, repr, items, iteration, and making
// objects by calling a type (int("5"), list(x), and user classes).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "names.h"

#define TYPEDEF(n, lay) Type n##_type = {.h = {.type = &type_type}, .layout = lay, .builtin = 1};
TYPEDEF(type, L_TYPE)
TYPEDEF(object, L_INSTANCE)
TYPEDEF(none, L_NONE)
TYPEDEF(notimpl, L_NOTIMPL)
TYPEDEF(ellipsis, L_ELLIPSIS)
TYPEDEF(bool, L_BOOL)
TYPEDEF(int, L_INT)
TYPEDEF(float, L_FLOAT)
TYPEDEF(str, L_STR)
TYPEDEF(bytes, L_BYTES)
TYPEDEF(bytearray, L_BYTEARRAY)
TYPEDEF(tuple, L_TUPLE)
TYPEDEF(list, L_LIST)
TYPEDEF(dict, L_DICT)
TYPEDEF(set, L_SETOBJ)
TYPEDEF(frozenset, L_FROZENSET)
TYPEDEF(range, L_RANGE)
TYPEDEF(slice, L_SLICE)
TYPEDEF(func, L_FUNC)
TYPEDEF(builtin, L_BUILTIN)
TYPEDEF(method, L_METHOD)
TYPEDEF(module, L_MODULE)
TYPEDEF(code, L_CODE)
TYPEDEF(cell, L_CELL)
TYPEDEF(gen, L_GEN)
TYPEDEF(iter, L_ITER)
TYPEDEF(property, L_PROPERTY)
TYPEDEF(staticmethod, L_STATICMETHOD)
TYPEDEF(classmethod, L_CLASSMETHOD)
TYPEDEF(super, L_SUPER)
TYPEDEF(file, L_FILE)
TYPEDEF(dictview, L_DICTVIEW)
TYPEDEF(frame, L_FRAME)

Obj none_obj = {.type = &none_type};
Obj notimpl_obj = {.type = &notimpl_type};
Obj ellipsis_obj = {.type = &ellipsis_type};
IntObj true_obj = {.h = {.type = &bool_type}, .v = 1};
IntObj false_obj = {.h = {.type = &bool_type}, .v = 0};

static Obj *static_types;   // a list keeping the static types' dicts alive

void add_method(Type *t, const char *name, CFunc fn) {
    dict_set_str(t->dict, name, new_builtin(name, fn, NULL, 1));
}

void add_func(Obj *dict, const char *name, CFunc fn) { dict_set_str(dict, name, new_builtin(name, fn, NULL, 0)); }

static void add_classmethod(Type *t, const char *name, CFunc fn) {
    WrapObj *w = gc_alloc(&classmethod_type, sizeof(WrapObj));
    w->f = new_builtin(name, fn, NULL, 1);   // called with the class as self
    dict_set_str(t->dict, name, (Obj *)w);
}

static void add_staticmethod(Type *t, const char *name, CFunc fn) {
    WrapObj *w = gc_alloc(&staticmethod_type, sizeof(WrapObj));
    w->f = new_builtin(name, fn, NULL, 0);
    dict_set_str(t->dict, name, (Obj *)w);
}

// --- argument helpers ---

int check_args(const char *fname, int argc, int min, int max) {
    if (argc < min || argc > max) {
        if (min == 1 && max == 1)
            return raise_i(TypeError, "%s() takes exactly one argument (%d given)", fname, argc);
        if (min == max)
            return raise_i(TypeError, "%s() takes exactly %d argument%s (%d given)", fname, min, min == 1 ? "" : "s", argc);
        if (argc < min)
            return raise_i(TypeError, "%s() takes at least %d argument%s (%d given)", fname, min, min == 1 ? "" : "s", argc);
        return raise_i(TypeError, "%s() takes at most %d argument%s (%d given)", fname, max, max == 1 ? "" : "s", argc);
    }
    return 0;
}

int check_no_kw(const char *fname, Obj *kwnames) {
    if (kwnames && T(kwnames)->n) return raise_i(TypeError, "%s() takes no keyword arguments", fname);
    return 0;
}

Obj *kwarg(int argc, Obj **argv, Obj *kwnames, const char *name) {
    if (!kwnames) return NULL;
    for (int64_t i = 0; i < T(kwnames)->n; i++)
        if (str_eqz(T(kwnames)->items[i], name)) return argv[argc + i];
    return NULL;
}

// --- repr ---

static Obj *repr_stack[256];
static int nrepr;

static int repr_enter(Obj *o) {
    for (int i = 0; i < nrepr; i++)
        if (repr_stack[i] == o) return 1;
    if (nrepr < 256) repr_stack[nrepr++] = o;
    return 0;
}
static void repr_leave(Obj *o) {
    if (nrepr && repr_stack[nrepr - 1] == o) nrepr--;
}

static int repr_items(Buf *b, Obj **items, int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        if (i) buf_adds(b, ", ");
        Obj *r = repr(items[i]);
        if (!r) return -1;
        buf_addobj(b, r);
    }
    return 0;
}

static Obj *qualified_name(Type *t) {
    Obj *mod = t->dict ? dict_get(t->dict, N(__module__)) : NULL;
    if (!mod) mod = t->module;
    Obj *q = t->dict ? dict_get(t->dict, N(__qualname__)) : NULL;
    if (!q) q = t->name;
    if (mod && IS(mod, str) && !str_eqz(mod, "builtins")) return new_strf("%s.%s", S(mod)->s, S(q)->s);
    return q;
}

Obj *builtin_repr(Obj *o) {
    Buf b = {0};
    switch (LAYOUT(o)) {
    case L_NONE: return intern("None");
    case L_NOTIMPL: return intern("NotImplemented");
    case L_ELLIPSIS: return intern("Ellipsis");
    case L_BOOL: return intern(o == True ? "True" : "False");
    case L_INT: return int_repr(o, 10);
    case L_FLOAT: return float_repr(((FloatObj *)o)->v);
    case L_STR: return str_repr(o);
    case L_BYTES: case L_BYTEARRAY: return bytes_repr(o);
    case L_TUPLE:
        if (repr_enter(o)) return intern("(...)");
        buf_addc(&b, '(');
        if (repr_items(&b, T(o)->items, T(o)->n)) {
            repr_leave(o);
            buf_free(&b);
            return NULL;
        }
        if (T(o)->n == 1) buf_addc(&b, ',');
        buf_addc(&b, ')');
        repr_leave(o);
        return buf_str(&b);
    case L_LIST:
        if (repr_enter(o)) return intern("[...]");
        buf_addc(&b, '[');
        if (repr_items(&b, L(o)->items, L(o)->n)) {
            repr_leave(o);
            buf_free(&b);
            return NULL;
        }
        buf_addc(&b, ']');
        repr_leave(o);
        return buf_str(&b);
    case L_DICT: {
        if (repr_enter(o)) return intern("{...}");
        buf_addc(&b, '{');
        int64_t pos = 0;
        Obj *k, *v;
        int first = 1;
        while (dict_next(o, &pos, &k, &v)) {
            if (!first) buf_adds(&b, ", ");
            first = 0;
            Obj *rk = repr(k);
            if (!rk) goto fail_d;
            buf_addobj(&b, rk);
            buf_adds(&b, ": ");
            Obj *rv = repr(v);
            if (!rv) goto fail_d;
            buf_addobj(&b, rv);
        }
        buf_addc(&b, '}');
        repr_leave(o);
        return buf_str(&b);
    fail_d:
        repr_leave(o);
        buf_free(&b);
        return NULL;
    }
    case L_SETOBJ: case L_FROZENSET: {
        int frozen = IS(o, frozenset);
        if (!SET(o)->used) return new_strz(frozen ? "frozenset()" : "set()");
        if (repr_enter(o)) return new_strf("%s(...)", type_name(o));
        if (frozen) buf_adds(&b, "frozenset(");
        buf_addc(&b, '{');
        int64_t pos = 0;
        Obj *k;
        int first = 1;
        while (set_next(o, &pos, &k)) {
            if (!first) buf_adds(&b, ", ");
            first = 0;
            Obj *rk = repr(k);
            if (!rk) {
                repr_leave(o);
                buf_free(&b);
                return NULL;
            }
            buf_addobj(&b, rk);
        }
        buf_addc(&b, '}');
        if (frozen) buf_addc(&b, ')');
        repr_leave(o);
        return buf_str(&b);
    }
    case L_RANGE: {
        RangeObj *r = (RangeObj *)o;
        if (r->step == 1) return new_strf("range(%lld, %lld)", (long long)r->start, (long long)r->stop);
        return new_strf("range(%lld, %lld, %lld)", (long long)r->start, (long long)r->stop, (long long)r->step);
    }
    case L_SLICE: {
        SliceObj *s = (SliceObj *)o;
        Obj *a = repr(s->start), *c = repr(s->stop), *d = repr(s->step);
        if (!a || !c || !d) return NULL;
        return new_strf("slice(%s, %s, %s)", S(a)->s, S(c)->s, S(d)->s);
    }
    case L_FUNC: return new_strf("<function %s at %p>", S(F(o)->qualname)->s, (void *)o);
    case L_BUILTIN: {
        BuiltinObj *f = (BuiltinObj *)o;
        if (f->self && !IS(f->self, module))
            return new_strf("<built-in method %s of %s object at %p>", f->name, type_name(f->self), (void *)f->self);
        if (f->method) return new_strf("<method '%s' objects>", f->name);
        return new_strf("<built-in function %s>", f->name);
    }
    case L_METHOD: {
        MethodObj *m = (MethodObj *)o;
        Obj *r = repr(m->self);
        if (!r) return NULL;
        const char *qn = IS(m->func, func) ? S(F(m->func)->qualname)->s
                         : IS(m->func, builtin) ? ((BuiltinObj *)m->func)->name : "?";
        if (IS(m->func, builtin)) return new_strf("<built-in method %s of %s object at %p>", qn, type_name(m->self), (void *)m->self);
        return new_strf("<bound method %s of %s>", qn, S(r)->s);
    }
    case L_TYPE: return new_strf("<class '%s'>", S(qualified_name(TY(o)))->s);
    case L_MODULE: {
        ModuleObj *m = (ModuleObj *)o;
        Obj *f = dict_get(m->dict, N(__file__));
        if (f && IS(f, str)) return new_strf("<module '%s' from '%s'>", S(m->name)->s, S(f)->s);
        return new_strf("<module '%s' (built-in)>", S(m->name)->s);
    }
    case L_CODE: return new_strf("<code object %s at %p, file \"%s\", line %d>", S(((Code *)o)->name)->s, (void *)o,
                                 S(((Code *)o)->filename)->s, ((Code *)o)->firstline);
    case L_CELL: return new_strf("<cell at %p>", (void *)o);
    case L_GEN: return new_strf("<generator object %s at %p>", S(((GenObj *)o)->name)->s, (void *)o);
    case L_ITER: {
        static const char *names[] = {"iterator", "list_iterator", "tuple_iterator", "str_ascii_iterator",
                                      "bytes_iterator", "range_iterator", "dict_keyiterator", "set_iterator",
                                      "enumerate", "zip", "map", "filter", "reversed", "callable_iterator", "file"};
        return new_strf("<%s object at %p>", names[((IterObj *)o)->kind], (void *)o);
    }
    case L_PROPERTY: return new_strf("<property object at %p>", (void *)o);
    case L_STATICMETHOD: return new_strf("<staticmethod(%s)>", S(repr(((WrapObj *)o)->f))->s);
    case L_CLASSMETHOD: return new_strf("<classmethod(%s)>", S(repr(((WrapObj *)o)->f))->s);
    case L_SUPER: return new_strf("<super: <class '%s'>, <%s object>>", S(((SuperObj *)o)->t->name)->s, type_name(((SuperObj *)o)->obj));
    case L_FILE: {
        FileObj *f = (FileObj *)o;
        Obj *n = repr(f->name);
        if (f->binary) return new_strf("<_io.BufferedReader name=%s>", S(n)->s);
        return new_strf("<_io.TextIOWrapper name=%s mode='%s' encoding='UTF-8'>", S(n)->s, S(f->mode)->s);
    }
    case L_DICTVIEW: {
        DictViewObj *v = (DictViewObj *)o;
        Obj *l = list_from_iter(o);
        if (!l) return NULL;
        Obj *r = repr(l);
        if (!r) return NULL;
        return new_strf("%s(%s)", v->kind == 0 ? "dict_keys" : v->kind == 1 ? "dict_values" : "dict_items", S(r)->s);
    }
    case L_INSTANCE: return new_strf("<%s object at %p>", S(qualified_name(TYPE(o)))->s, (void *)o);
    }
    return new_strf("<%s object at %p>", type_name(o), (void *)o);
}

// --- sequences ---

Obj *seq_concat(Obj *a, Obj *b) {
    if (IS(a, list)) {
        Obj *r = new_list(L(a)->n + L(b)->n);
        memcpy(L(r)->items, L(a)->items, L(a)->n * sizeof(Obj *));
        memcpy(L(r)->items + L(a)->n, L(b)->items, L(b)->n * sizeof(Obj *));
        return r;
    }
    Obj *r = new_tuple(T(a)->n + T(b)->n);
    memcpy(T(r)->items, T(a)->items, T(a)->n * sizeof(Obj *));
    memcpy(T(r)->items + T(a)->n, T(b)->items, T(b)->n * sizeof(Obj *));
    return r;
}

Obj *bytes_concat(Obj *a, Obj *b) {
    unsigned char *x = IS(a, bytes) ? ((BytesObj *)a)->s : ((ByteArrayObj *)a)->s;
    unsigned char *y = IS(b, bytes) ? ((BytesObj *)b)->s : ((ByteArrayObj *)b)->s;
    int64_t nx = IS(a, bytes) ? ((BytesObj *)a)->len : ((ByteArrayObj *)a)->len;
    int64_t ny = IS(b, bytes) ? ((BytesObj *)b)->len : ((ByteArrayObj *)b)->len;
    char *t = xmalloc(nx + ny + 1);
    memcpy(t, x, nx);
    memcpy(t + nx, y, ny);
    Obj *r = new_bytes(t, nx + ny);
    free(t);
    if (IS(a, bytearray)) {
        extern Obj *new_bytearray(const void *s, int64_t n);
        return new_bytearray(((BytesObj *)r)->s, nx + ny);
    }
    return r;
}

Obj *new_bytearray(const void *s, int64_t n) {
    ByteArrayObj *b = gc_alloc(&bytearray_type, sizeof(ByteArrayObj));
    b->cap = n + 8;
    b->s = xmalloc(b->cap);
    if (n) memcpy(b->s, s, n);
    b->len = n;
    return (Obj *)b;
}

Obj *seq_repeat(Obj *seq, Obj *nobj) {
    int err = 0;
    int64_t n = index_of(nobj, &err);
    if (err) return NULL;
    if (n < 0) n = 0;
    switch (LAYOUT(seq)) {
    case L_STR: {
        int64_t len = S(seq)->len;
        if (len && n > (INT64_C(1) << 40) / len) return raise(MemoryError, "");
        StrObj *r = gc_alloc(&str_type, sizeof(StrObj) + len * n + 1);
        for (int64_t i = 0; i < n; i++) memcpy(r->s + i * len, S(seq)->s, len);
        r->s[len * n] = 0;
        r->len = len * n;
        r->clen = S(seq)->clen * n;
        r->hash = -1;
        return (Obj *)r;
    }
    case L_BYTES: case L_BYTEARRAY: {
        int64_t len = IS(seq, bytes) ? ((BytesObj *)seq)->len : ((ByteArrayObj *)seq)->len;
        unsigned char *s = IS(seq, bytes) ? ((BytesObj *)seq)->s : ((ByteArrayObj *)seq)->s;
        char *t = xmalloc(len * n + 1);
        for (int64_t i = 0; i < n; i++) memcpy(t + i * len, s, len);
        Obj *r = IS(seq, bytes) ? new_bytes(t, len * n) : new_bytearray(t, len * n);
        free(t);
        return r;
    }
    case L_LIST: {
        int64_t len = L(seq)->n;
        if (len && n > (INT64_C(1) << 32) / len) return raise(MemoryError, "");
        Obj *r = new_list(len * n);
        for (int64_t i = 0; i < n; i++) memcpy(L(r)->items + i * len, L(seq)->items, len * sizeof(Obj *));
        return r;
    }
    case L_TUPLE: {
        int64_t len = T(seq)->n;
        if (len && n > (INT64_C(1) << 32) / len) return raise(MemoryError, "");
        Obj *r = new_tuple(len * n);
        for (int64_t i = 0; i < n; i++) memcpy(T(r)->items + i * len, T(seq)->items, len * sizeof(Obj *));
        return r;
    }
    }
    return NotImpl;
}

int list_extend(Obj *l, Obj *it) {
    if (IS(it, list) || IS(it, tuple)) {
        int64_t n = IS(it, list) ? L(it)->n : T(it)->n;
        Obj **src = IS(it, list) ? L(it)->items : T(it)->items;
        ListObj *d = L(l);
        if (d->n + n > d->cap) {
            d->cap = d->n + n + 4;
            d->items = xrealloc(d->items, d->cap * sizeof(Obj *));
            src = IS(it, list) ? L(it)->items : T(it)->items;   // l and it may be the same list
        }
        memmove(d->items + d->n, src, n * sizeof(Obj *));
        d->n += n;
        return 0;
    }
    Obj *i = iter(it);
    if (!i) return -1;
    Obj *v;
    while ((v = next(i))) list_append(l, v);
    return vm.exc ? -1 : 0;
}

Obj *set_binop(Obj *a, Obj *b, int op, int inplace) {
    Obj *r = inplace ? a : new_set(IS(a, frozenset));
    int64_t pos = 0;
    Obj *k;
    switch (op) {
    case OP_OR:
        if (!inplace)
            while (set_next(a, &pos, &k)) set_add(r, k);
        pos = 0;
        while (set_next(b, &pos, &k))
            if (set_add(r, k)) return NULL;
        return r;
    case OP_AND: {
        Obj *res = new_set(IS(a, frozenset));
        while (set_next(a, &pos, &k)) {
            int c = set_contains(b, k);
            if (c < 0) return NULL;
            if (c) set_add(res, k);
        }
        if (inplace) {
            SetObj *x = SET(a), *y = SET(res);
            Entry *t = x->t;
            x->t = y->t;
            x->mask = y->mask;
            x->used = y->used;
            x->fill = y->fill;
            y->t = t;
            return a;
        }
        return res;
    }
    case OP_SUB: {
        if (inplace) {
            Obj *items = list_from_iter(b);
            if (!items) return NULL;
            for (int64_t i = 0; i < L(items)->n; i++)
                if (set_discard(a, L(items)->items[i]) < 0) return NULL;
            return a;
        }
        while (set_next(a, &pos, &k)) {
            int c = set_contains(b, k);
            if (c < 0) return NULL;
            if (!c) set_add(r, k);
        }
        return r;
    }
    case OP_XOR: {
        Obj *res = new_set(IS(a, frozenset));
        while (set_next(a, &pos, &k)) {
            int c = set_contains(b, k);
            if (c < 0) return NULL;
            if (!c) set_add(res, k);
        }
        pos = 0;
        while (set_next(b, &pos, &k)) {
            int c = set_contains(a, k);
            if (c < 0) return NULL;
            if (!c) set_add(res, k);
        }
        if (inplace) {
            SetObj *x = SET(a), *y = SET(res);
            Entry *t = x->t;
            x->t = y->t;
            x->mask = y->mask;
            x->used = y->used;
            x->fill = y->fill;
            y->t = t;
            return a;
        }
        return res;
    }
    }
    return NotImpl;
}

// --- items ---

static int64_t norm_index(Obj *k, int64_t len, const char *what, int *err) {
    int64_t i = index_of(k, err);
    if (*err) {
        if (exc_is(TypeError)) {
            clear_exc();
            raise(TypeError, "%s indices must be integers or slices, not %s", what, type_name(k));
        }
        return 0;
    }
    if (i < 0) i += len;
    if (i < 0 || i >= len) {
        *err = 1;
        raise(IndexError, "%s index out of range", what);
    }
    return i;
}

Obj *builtin_getitem(Obj *o, Obj *k) {
    int err = 0;
    switch (LAYOUT(o)) {
    case L_LIST: case L_TUPLE: {
        int lst = IS(o, list);
        int64_t n = lst ? L(o)->n : T(o)->n;
        Obj **items = lst ? L(o)->items : T(o)->items;
        if (IS(k, slice)) {
            int64_t start, stop, step;
            if (slice_indices(k, n, &start, &stop, &step)) return NULL;
            int64_t count = 0;
            if (step > 0 && stop > start) count = (stop - start - 1) / step + 1;
            if (step < 0 && start > stop) count = (start - stop - 1) / (-step) + 1;
            Obj *r = lst ? new_list(count) : new_tuple(count);
            Obj **dst = lst ? L(r)->items : T(r)->items;
            for (int64_t i = 0; i < count; i++) dst[i] = items[start + i * step];
            return r;
        }
        int64_t i = norm_index(k, n, lst ? "list" : "tuple", &err);
        if (err) return NULL;
        return items[i];
    }
    case L_STR: {
        if (IS(k, slice)) {
            int64_t start, stop, step;
            if (slice_indices(k, S(o)->clen, &start, &stop, &step)) return NULL;
            return str_slice(o, start, stop, step);
        }
        int64_t i = norm_index(k, S(o)->clen, "string", &err);
        if (err) return NULL;
        return str_index(o, i);
    }
    case L_BYTES: case L_BYTEARRAY: {
        int ba = IS(o, bytearray);
        int64_t n = ba ? ((ByteArrayObj *)o)->len : ((BytesObj *)o)->len;
        unsigned char *s = ba ? ((ByteArrayObj *)o)->s : ((BytesObj *)o)->s;
        if (IS(k, slice)) {
            int64_t start, stop, step;
            if (slice_indices(k, n, &start, &stop, &step)) return NULL;
            Buf b = {0};
            if (step > 0)
                for (int64_t i = start; i < stop; i += step) buf_addc(&b, (char)s[i]);
            else
                for (int64_t i = start; i > stop; i += step) buf_addc(&b, (char)s[i]);
            Obj *r = ba ? new_bytearray(b.s, b.len) : new_bytes(b.s ? b.s : "", b.len);
            buf_free(&b);
            return r;
        }
        int64_t i = norm_index(k, n, ba ? "bytearray" : "index", &err);
        if (err) return NULL;
        return new_int(s[i]);
    }
    case L_RANGE: {
        RangeObj *r = (RangeObj *)o;
        int64_t n = length(o);
        if (IS(k, slice)) {
            int64_t start, stop, step;
            if (slice_indices(k, n, &start, &stop, &step)) return NULL;
            return new_range(r->start + start * r->step, r->start + stop * r->step, r->step * step);
        }
        int64_t i = norm_index(k, n, "range object", &err);
        if (err) return NULL;
        return new_int(r->start + i * r->step);
    }
    case L_DICT: {
        Obj *v = dict_get(o, k);
        if (v) return v;
        if (vm.exc) return NULL;
        return raise_obj(new_exception(KeyError, k));
    }
    }
    if (IS(o, func) || IS(o, builtin) || IS(o, method))
        return raise(TypeError, "'%s' object is not subscriptable", type_name(o));
    return raise(TypeError, "'%s' object is not subscriptable", type_name(o));
}

static int list_set_slice(Obj *l, Obj *sl, Obj *v) {
    int64_t start, stop, step;
    if (slice_indices(sl, L(l)->n, &start, &stop, &step)) return -1;
    Obj *items = v == NULL ? new_list(0) : list_from_iter(v);
    if (!items) return -1;
    if (step == 1) {
        if (stop < start) stop = start;
        int64_t old = stop - start, nn = L(items)->n;
        ListObj *d = L(l);
        int64_t newlen = d->n - old + nn;
        if (newlen > d->cap) {
            d->cap = newlen + 4;
            d->items = xrealloc(d->items, d->cap * sizeof(Obj *));
        }
        memmove(d->items + start + nn, d->items + stop, (d->n - stop) * sizeof(Obj *));
        memcpy(d->items + start, L(items)->items, nn * sizeof(Obj *));
        d->n = newlen;
        return 0;
    }
    int64_t count = 0;
    if (step > 0 && stop > start) count = (stop - start - 1) / step + 1;
    if (step < 0 && start > stop) count = (start - stop - 1) / (-step) + 1;
    if (!v) {
        // delete an extended slice
        ListObj *d = L(l);
        char *gone = xcalloc(d->n, 1);
        for (int64_t i = 0; i < count; i++) gone[start + i * step] = 1;
        int64_t j = 0;
        for (int64_t i = 0; i < d->n; i++)
            if (!gone[i]) d->items[j++] = d->items[i];
        d->n = j;
        free(gone);
        return 0;
    }
    if (L(items)->n != count)
        return raise_i(ValueError, "attempt to assign sequence of size %ld to extended slice of size %ld",
                       (long)L(items)->n, (long)count);
    for (int64_t i = 0; i < count; i++) L(l)->items[start + i * step] = L(items)->items[i];
    return 0;
}

int builtin_setitem(Obj *o, Obj *k, Obj *v) {
    int err = 0;
    switch (LAYOUT(o)) {
    case L_LIST: {
        if (IS(k, slice)) return list_set_slice(o, k, v);
        int64_t i = norm_index(k, L(o)->n, "list assignment", &err);
        if (err) return -1;
        L(o)->items[i] = v;
        return 0;
    }
    case L_DICT: return dict_set(o, k, v);
    case L_BYTEARRAY: {
        ByteArrayObj *b = (ByteArrayObj *)o;
        int64_t i = norm_index(k, b->len, "bytearray", &err);
        if (err) return -1;
        int64_t x = index_of(v, &err);
        if (err) return -1;
        if (x < 0 || x > 255) return raise_i(ValueError, "byte must be in range(0, 256)");
        b->s[i] = (unsigned char)x;
        return 0;
    }
    }
    return raise_i(TypeError, "'%s' object does not support item assignment", type_name(o));
}

int builtin_delitem(Obj *o, Obj *k) {
    int err = 0;
    switch (LAYOUT(o)) {
    case L_LIST: {
        if (IS(k, slice)) return list_set_slice(o, k, NULL);
        int64_t i = norm_index(k, L(o)->n, "list assignment", &err);
        if (err) return -1;
        memmove(L(o)->items + i, L(o)->items + i + 1, (L(o)->n - i - 1) * sizeof(Obj *));
        L(o)->n--;
        return 0;
    }
    case L_DICT: {
        int r = dict_del(o, k);
        if (r == 1) {
            raise_obj(new_exception(KeyError, k));
            return -1;
        }
        return r;
    }
    }
    return raise_i(TypeError, "'%s' object doesn't support item deletion", type_name(o));
}

extern int64_t str_find(Obj *s, Obj *sub, int64_t start, int64_t end);

int builtin_contains(Obj *o, Obj *k) {
    switch (LAYOUT(o)) {
    case L_LIST: case L_TUPLE: {
        int lst = IS(o, list);
        for (int64_t i = 0; i < (lst ? L(o)->n : T(o)->n); i++) {
            Obj *x = lst ? L(o)->items[i] : T(o)->items[i];
            if (x == k) return 1;
            int r = eq(x, k);
            if (r) return r;
        }
        return 0;
    }
    case L_STR:
        if (!IS(k, str)) return raise_i(TypeError, "'in <string>' requires string as left operand, not %s", type_name(k));
        if (!S(k)->len) return 1;
        return memmem(S(o)->s, S(o)->len, S(k)->s, S(k)->len) != NULL;
    case L_BYTES: case L_BYTEARRAY: {
        unsigned char *s = IS(o, bytes) ? ((BytesObj *)o)->s : ((ByteArrayObj *)o)->s;
        int64_t n = IS(o, bytes) ? ((BytesObj *)o)->len : ((ByteArrayObj *)o)->len;
        if (is_int(k)) {
            int64_t c = I(k)->v;
            return memchr(s, (int)c, n) != NULL;
        }
        if (IS(k, bytes)) return !((BytesObj *)k)->len || memmem(s, n, ((BytesObj *)k)->s, ((BytesObj *)k)->len) != NULL;
        return raise_i(TypeError, "a bytes-like object is required, not '%s'", type_name(k));
    }
    case L_DICT: {
        Obj *v = dict_get(o, k);
        if (vm.exc) return -1;
        return v != NULL;
    }
    case L_SETOBJ: case L_FROZENSET: return set_contains(o, k);
    case L_DICTVIEW: {
        DictViewObj *v = (DictViewObj *)o;
        if (v->kind == 0) {
            Obj *x = dict_get(v->dict, k);
            if (vm.exc) return -1;
            return x != NULL;
        }
        if (v->kind == 2) {
            if (!IS(k, tuple) || T(k)->n != 2) return 0;
            Obj *x = dict_get(v->dict, T(k)->items[0]);
            if (!x) return vm.exc ? -1 : 0;
            return eq(x, T(k)->items[1]);
        }
        return -2;
    }
    case L_RANGE: {
        RangeObj *r = (RangeObj *)o;
        if (!IS(k, int) && !IS(k, bool)) return -2;
        if (I(k)->big) return 0;
        int64_t v = I(k)->v;
        if (r->step > 0 ? (v < r->start || v >= r->stop) : (v > r->start || v <= r->stop)) return 0;
        return (v - r->start) % r->step == 0;
    }
    }
    return -2;
}

// --- iteration ---

Obj *builtin_iter(Obj *o) {
    IterObj *it;
    switch (LAYOUT(o)) {
    case L_LIST: return new_iter(IT_LIST, o);
    case L_TUPLE: return new_iter(IT_TUPLE, o);
    case L_STR: return new_iter(IT_STR, o);
    case L_BYTES: case L_BYTEARRAY: return new_iter(IT_BYTES, o);
    case L_RANGE: {
        RangeObj *r = (RangeObj *)o;
        it = (IterObj *)new_iter(IT_RANGE, NULL);
        it->i = r->start;
        it->step = r->step;
        it->n = length(o);
        return (Obj *)it;
    }
    case L_DICT:
        it = (IterObj *)new_iter(IT_DICT, o);
        it->n = D(o)->live;
        it->step = 0;
        return (Obj *)it;
    case L_DICTVIEW:
        it = (IterObj *)new_iter(IT_DICT, ((DictViewObj *)o)->dict);
        it->n = D(it->src)->live;
        it->step = ((DictViewObj *)o)->kind;
        return (Obj *)it;
    case L_SETOBJ: case L_FROZENSET:
        it = (IterObj *)new_iter(IT_SET, o);
        it->n = SET(o)->used;
        return (Obj *)it;
    case L_ITER: case L_GEN: case L_FILE: return o;
    }
    return raise(TypeError, "'%s' object is not iterable", type_name(o));
}

Obj *iter_next(IterObj *it) {
    switch (it->kind) {
    case IT_LIST:
        if (it->src && it->i < L(it->src)->n) return L(it->src)->items[it->i++];
        it->src = NULL;
        return NULL;
    case IT_TUPLE:
        if (it->src && it->i < T(it->src)->n) return T(it->src)->items[it->i++];
        it->src = NULL;
        return NULL;
    case IT_STR: {
        if (!it->src || it->i >= S(it->src)->len) {
            it->src = NULL;
            return NULL;
        }
        StrObj *s = S(it->src);
        unsigned char c = (unsigned char)s->s[it->i];
        if (c < 0x80) {
            it->i++;
            static Obj *chars[128];
            if (!chars[c]) {
                char t = (char)c;
                chars[c] = new_str(&t, 1);
                gc_root(&chars[c]);
            }
            return chars[c];
        }
        int64_t start = it->i;
        utf8_decode(s->s, s->len, &it->i);
        return new_str(s->s + start, it->i - start);
    }
    case IT_BYTES: {
        if (!it->src) return NULL;
        int64_t n = IS(it->src, bytes) ? ((BytesObj *)it->src)->len : ((ByteArrayObj *)it->src)->len;
        unsigned char *s = IS(it->src, bytes) ? ((BytesObj *)it->src)->s : ((ByteArrayObj *)it->src)->s;
        if (it->i < n) return new_int(s[it->i++]);
        it->src = NULL;
        return NULL;
    }
    case IT_RANGE:
        if (it->n <= 0) return NULL;
        it->n--;
        it->i += it->step;
        return new_int(it->i - it->step);
    case IT_DICT: {
        if (!it->src) return NULL;
        DictObj *d = D(it->src);
        if (d->live != it->n) {
            it->n = -1;
            return raise(RuntimeError, "dictionary changed size during iteration");
        }
        Obj *k, *v;
        if (!dict_next(it->src, &it->i, &k, &v)) {
            it->src = NULL;
            return NULL;
        }
        if (it->step == 0) return k;
        if (it->step == 1) return v;
        return tuple_pack(2, k, v);
    }
    case IT_SET: {
        if (!it->src) return NULL;
        if (SET(it->src)->used != it->n) {
            it->n = -1;
            return raise(RuntimeError, "Set changed size during iteration");
        }
        Obj *k;
        if (!set_next(it->src, &it->i, &k)) {
            it->src = NULL;
            return NULL;
        }
        return k;
    }
    case IT_ENUMERATE: {
        Obj *v = next(it->src);
        if (!v) return NULL;
        Obj *idx = it->a ? it->a : new_int(it->i);
        if (it->a) it->a = int_binop(it->a, new_int(1), OP_ADD);
        else if (it->i == INT64_MAX) it->a = int_binop(new_int(it->i), new_int(1), OP_ADD);
        it->i++;
        return tuple_pack(2, idx, v);
    }
    case IT_ZIP: {
        TupleObj *its = T(it->src);
        if (!its->n) return NULL;
        Obj *r = new_tuple(its->n);
        for (int64_t i = 0; i < its->n; i++) {
            Obj *v = next(its->items[i]);
            if (!v) {
                if (!vm.exc && it->step) {
                    // strict=True: all must end together
                    if (i > 0) return raise(ValueError, "zip() argument %ld is shorter than argument%s 1%s", (long)i + 1, i > 1 ? "s" : "", i > 1 ? "-" : "");
                    for (int64_t j = 1; j < its->n; j++) {
                        Obj *w = next(its->items[j]);
                        if (w) return raise(ValueError, "zip() argument %ld is longer than argument%s 1%s", (long)j + 1, j > 1 ? "s" : "", j > 1 ? "-" : "");
                        if (vm.exc) return NULL;
                    }
                }
                return NULL;
            }
            T(r)->items[i] = v;
        }
        return r;
    }
    case IT_MAP: {
        TupleObj *its = T(it->src);
        Obj *small[8];
        Obj **args = its->n <= 8 ? small : xmalloc(its->n * sizeof(Obj *));
        for (int64_t i = 0; i < its->n; i++) {
            args[i] = next(its->items[i]);
            if (!args[i]) {
                if (args != small) free(args);
                return NULL;
            }
        }
        Obj *r = call(it->a, (int)its->n, args, NULL);
        if (args != small) free(args);
        return r;
    }
    case IT_FILTER:
        while (1) {
            Obj *v = next(it->src);
            if (!v) return NULL;
            Obj *t = it->a == None ? v : call1(it->a, v);
            if (!t) return NULL;
            int b = truthy(t);
            if (b < 0) return NULL;
            if (b) return v;
        }
    case IT_REVERSED: {
        if (it->i < 0 || !it->src) return NULL;
        if (IS(it->src, list)) {
            if (it->i >= L(it->src)->n) {
                it->i = -1;
                return NULL;
            }
            return L(it->src)->items[it->i--];
        }
        Obj *v = getitem(it->src, new_int(it->i));
        it->i--;
        if (!v && (exc_is(IndexError) || exc_is(StopIteration))) {
            clear_exc();
            it->i = -1;
        }
        return v;
    }
    case IT_SEQ: {
        if (!it->src) return NULL;
        Obj *v = getitem(it->src, new_int(it->i++));
        if (!v && (exc_is(IndexError) || exc_is(StopIteration))) {
            clear_exc();
            it->src = NULL;
        }
        return v;
    }
    case IT_CALLABLE: {
        if (!it->a) return NULL;
        Obj *v = call0(it->a);
        if (!v) {
            if (exc_is(StopIteration)) clear_exc();
            return NULL;
        }
        int r = eq(v, it->b);
        if (r < 0) return NULL;
        if (r) {
            it->a = NULL;
            return NULL;
        }
        return v;
    }
    }
    return NULL;
}

// --- classes ---

static Obj *c3_merge(Obj *seqs) {
    Obj *out = new_list(0);
    while (1) {
        int nonempty = 0;
        for (int64_t i = 0; i < L(seqs)->n; i++)
            if (L(L(seqs)->items[i])->n) nonempty = 1;
        if (!nonempty) return out;
        Obj *cand = NULL;
        for (int64_t i = 0; i < L(seqs)->n && !cand; i++) {
            Obj *s = L(seqs)->items[i];
            if (!L(s)->n) continue;
            Obj *head = L(s)->items[0];
            int in_tail = 0;
            for (int64_t j = 0; j < L(seqs)->n && !in_tail; j++) {
                Obj *t = L(seqs)->items[j];
                for (int64_t k = 1; k < L(t)->n; k++)
                    if (L(t)->items[k] == head) in_tail = 1;
            }
            if (!in_tail) cand = head;
        }
        if (!cand) return raise(TypeError, "Cannot create a consistent method resolution order (MRO)");
        list_append(out, cand);
        for (int64_t i = 0; i < L(seqs)->n; i++) {
            Obj *s = L(seqs)->items[i];
            if (L(s)->n && L(s)->items[0] == cand) {
                memmove(L(s)->items, L(s)->items + 1, (L(s)->n - 1) * sizeof(Obj *));
                L(s)->n--;
            }
        }
    }
}

static Obj *compute_mro(Type *t) {
    Obj *seqs = new_list(0);
    for (int64_t i = 0; i < T(t->bases)->n; i++) {
        Type *b = TY(T(t->bases)->items[i]);
        list_append(seqs, list_from_iter(b->mro));
    }
    list_append(seqs, list_from_iter(t->bases));
    Obj *merged = c3_merge(seqs);
    if (!merged) return NULL;
    list_insert(merged, 0, (Obj *)t);
    return tuple_from_list(merged);
}

Obj *new_type(Obj *name, Obj *bases, Obj *dict) {
    int layout = L_INSTANCE;
    if (!T(bases)->n) bases = tuple_pack(1, (Obj *)&object_type);
    for (int64_t i = 0; i < T(bases)->n; i++) {
        Obj *b = T(bases)->items[i];
        if (!is_type(b)) return raise(TypeError, "bases must be types");
        if (TY(b)->final) return raise(TypeError, "type '%s' is not an acceptable base type", S(TY(b)->name)->s);
        int bl = TY(b)->layout;
        if (bl == L_INSTANCE) continue;
        if (bl != L_TYPE && bl != L_INT && bl != L_FLOAT && bl != L_STR && bl != L_BYTES && bl != L_TUPLE &&
            bl != L_LIST && bl != L_DICT && bl != L_SETOBJ && bl != L_FROZENSET && bl != L_BYTEARRAY)
            return raise(TypeError, "type '%s' is not an acceptable base type", S(TY(b)->name)->s);
        if (layout != L_INSTANCE && layout != bl) return raise(TypeError, "multiple bases have instance lay-out conflict");
        layout = bl;
    }
    Type *t = gc_alloc(&type_type, sizeof(Type));
    t->name = name;
    t->bases = bases;
    t->base = TY(T(bases)->items[0]);
    t->dict = dict;
    t->layout = layout;
    t->module = dict_get(dict, N(__module__));
    Obj *mro = compute_mro(t);
    if (!mro) return NULL;
    t->mro = mro;
    // implicit classmethods and staticmethods
    Obj *v;
    if ((v = dict_get(dict, N(__init_subclass__))) && IS(v, func)) {
        WrapObj *w = gc_alloc(&classmethod_type, sizeof(WrapObj));
        w->f = v;
        dict_set(dict, N(__init_subclass__), (Obj *)w);
    }
    if ((v = dict_get(dict, N(__class_getitem__))) && IS(v, func)) {
        WrapObj *w = gc_alloc(&classmethod_type, sizeof(WrapObj));
        w->f = v;
        dict_set(dict, N(__class_getitem__), (Obj *)w);
    }
    // a class that defines __eq__ but not __hash__ is unhashable
    if (dict_get(dict, N(__eq__)) && !dict_get(dict, N(__hash__))) dict_set(dict, N(__hash__), None);
    for (int64_t i = 0; i < T(mro)->n; i++) {
        Type *b = TY(T(mro)->items[i]);
        if (b->dict && dict_get(b->dict, N(__getattr__))) t->has_getattr = 1;
        if (b->dict && dict_get(b->dict, N(__setattr__)) && b != &object_type) t->has_setattr = 1;
    }
    return (Obj *)t;
}

// after the class exists: __set_name__ and the bases' __init_subclass__
int class_created(Type *t, Obj *kwargs) {
    int64_t pos = 0;
    Obj *k, *v;
    Obj *items = new_list(0);
    while (dict_next(t->dict, &pos, &k, &v)) list_append(items, tuple_pack(2, k, v));
    for (int64_t i = 0; i < L(items)->n; i++) {
        Obj *kv = L(items)->items[i];
        Obj *val = T(kv)->items[1];
        if (LAYOUT(val) == L_INSTANCE && type_lookup(TYPE(val), N(__set_name__))) {
            Obj *args[2] = {(Obj *)t, T(kv)->items[0]};
            if (!call_special(val, N(__set_name__), 2, args, NULL)) return -1;
        }
    }
    // super(t, t).__init_subclass__(**kwargs)
    Obj *mro = t->mro;
    for (int64_t i = 1; i < T(mro)->n; i++) {
        Type *b = TY(T(mro)->items[i]);
        Obj *isc = b->dict ? dict_get(b->dict, N(__init_subclass__)) : NULL;
        if (!isc) continue;
        if (IS(isc, classmethod) && !IS(((WrapObj *)isc)->f, builtin)) {
            int nkw = kwargs ? (int)D(kwargs)->live : 0;
            Obj **args = xmalloc((nkw + 2) * sizeof(Obj *));
            Obj *names = new_tuple(nkw);
            args[0] = (Obj *)t;
            int64_t p = 0, j = 0;
            Obj *kk, *vv;
            while (kwargs && dict_next(kwargs, &p, &kk, &vv)) {
                T(names)->items[j] = kk;
                args[1 + j++] = vv;
            }
            Obj *r = call(((WrapObj *)isc)->f, 1, args, nkw ? names : NULL);
            free(args);
            if (!r) return -1;
        } else if (kwargs && D(kwargs)->live) {
            return raise_i(TypeError, "%s.__init_subclass__() takes no keyword arguments", S(t->name)->s);
        }
        break;
    }
    return 0;
}

// --- calling a type ---

extern Obj *make_builtin_obj(Type *t, int argc, Obj **argv, Obj *kwnames);   // builtins.c

static Obj *object_new_fn, *object_init_fn;
extern Obj *builtin_new(Type *t, int argc, Obj **argv, Obj *kwnames);   // builtins.c
extern int builtin_init(Obj *o, int argc, Obj **argv, Obj *kwnames);

// the user-written class above a class's built-in base, holding name, or NULL
static Obj *user_lookup(Type *t, Obj *name) {
    for (int64_t i = 0; i < T(t->mro)->n; i++) {
        Type *b = TY(T(t->mro)->items[i]);
        if (b->builtin) break;
        Obj *v = dict_get(b->dict, name);
        if (v) return v;
    }
    return NULL;
}

// calling a class derived from a built-in type (class Counter(dict))
static Obj *subclass_call(Type *t, int argc, Obj **argv, Obj *kwnames) {
    int nkw = kwnames ? (int)T(kwnames)->n : 0;
    Obj **args = xmalloc((argc + nkw + 1) * sizeof(Obj *));
    args[0] = (Obj *)t;
    if (argc + nkw) memcpy(args + 1, argv, (argc + nkw) * sizeof(Obj *));
    Obj *newf = user_lookup(t, N(__new__));
    Obj *obj;
    if (newf) {
        if (IS(newf, staticmethod)) newf = ((WrapObj *)newf)->f;
        obj = call(newf, argc + 1, args, kwnames);
    } else obj = builtin_new(t, argc, argv, kwnames);
    if (!obj || !isinstance(obj, t)) {
        free(args);
        return obj;
    }
    Obj *init = user_lookup(t, N(__init__));
    Obj *r = None;
    if (init) {
        args[0] = obj;
        r = call(init, argc + 1, args, kwnames);
        if (r && r != None) r = raise(TypeError, "__init__() should return None, not '%s'", type_name(r));
    } else if (builtin_init(obj, argc, argv, kwnames)) r = NULL;
    free(args);
    return r ? obj : NULL;
}

// calling a subclass of type: M(name, bases, ns) makes a class whose type is M
static Obj *call_metaclass(Type *t, int argc, Obj **argv, Obj *kwnames) {
    int nkw = kwnames ? (int)T(kwnames)->n : 0;
    if (argc == 1 && !nkw) return (Obj *)TYPE(argv[0]);
    if (argc != 3) return raise(TypeError, "type() takes 1 or 3 arguments");
    Obj **args = xmalloc((argc + nkw + 1) * sizeof(Obj *));
    args[0] = (Obj *)t;
    if (argc + nkw) memcpy(args + 1, argv, (argc + nkw) * sizeof(Obj *));
    Obj *newf = type_lookup(t, N(__new__));
    if (newf && IS(newf, staticmethod)) newf = ((WrapObj *)newf)->f;
    Obj *cls;
    if (newf && !IS(newf, builtin)) cls = call(newf, argc + 1, args, kwnames);
    else {
        Obj *d = dict_copy(argv[2]);
        if (!dict_get(d, N(__module__))) dict_set(d, N(__module__), intern("__main__"));
        cls = new_type(argv[0], argv[1], d);
        if (cls) {
            cls->type = t;
            if (class_created(TY(cls), NULL)) cls = NULL;
        }
    }
    if (cls && isinstance(cls, t)) {
        Obj *init = type_lookup(t, N(__init__));
        if (init && IS(init, func)) {
            args[0] = cls;
            if (!call(init, argc + 1, args, kwnames)) cls = NULL;
        }
    }
    free(args);
    return cls;
}

Obj *type_call(Type *t, int argc, Obj **argv, Obj *kwnames) {
    if (t == &type_type) {
        int nkw = kwnames ? (int)T(kwnames)->n : 0;
        if (argc == 1 && !nkw) return (Obj *)TYPE(argv[0]);
        if (argc != 3) return raise(TypeError, "type() takes 1 or 3 arguments");
        if (!IS(argv[0], str) || !IS(argv[1], tuple) || !IS(argv[2], dict))
            return raise(TypeError, "type.__new__() argument types must be str, tuple, dict");
        Obj *d = dict_copy(argv[2]);
        if (!dict_get(d, N(__module__))) dict_set(d, N(__module__), intern("__main__"));
        Obj *c = new_type(argv[0], argv[1], d);
        if (!c) return NULL;
        if (class_created(TY(c), NULL)) return NULL;
        return c;
    }
    if (t->layout != L_INSTANCE) {
        if (t->layout == L_TYPE) return call_metaclass(t, argc, argv, kwnames);
        if (t->builtin) return make_builtin_obj(t, argc, argv, kwnames);
        return subclass_call(t, argc, argv, kwnames);
    }
    if (t->builtin && t->dict && dict_get(t->dict, intern("__abstract__")))
        return raise(TypeError, "cannot instantiate %s", S(t->name)->s);
    Obj *newf = type_lookup(t, N(__new__));
    Obj *obj;
    int custom_new = newf && newf != object_new_fn;
    if (custom_new) {
        if (IS(newf, staticmethod)) newf = ((WrapObj *)newf)->f;
        int nkw = kwnames ? (int)T(kwnames)->n : 0;
        Obj **args = xmalloc((argc + nkw + 1) * sizeof(Obj *));
        args[0] = (Obj *)t;
        if (argc + nkw) memcpy(args + 1, argv, (argc + nkw) * sizeof(Obj *));
        obj = call(newf, argc + 1, args, kwnames);
        free(args);
        if (!obj) return NULL;
        if (!isinstance(obj, t)) return obj;
    } else {
        obj = new_instance(t);
    }
    // abstract methods left unimplemented
    Obj *abs = type_lookup(t, N(__abstractmethods__));
    if (abs && (IS(abs, frozenset) || IS(abs, set)) && SET(abs)->used) {
        Obj *names = new_list(0);
        int64_t pos = 0;
        Obj *k;
        while (set_next(abs, &pos, &k)) list_append(names, k);
        sorted_list(names, NULL, 0);
        Buf b = {0};
        for (int64_t i = 0; i < L(names)->n; i++) {
            if (i) buf_adds(&b, i == L(names)->n - 1 ? " and " : ", ");
            buf_addf(&b, "'%s'", S(L(names)->items[i])->s);
        }
        Obj *msg = buf_str(&b);
        return raise(TypeError, "Can't instantiate abstract class %s without an implementation for abstract method%s %s",
                     S(t->name)->s, L(names)->n > 1 ? "s" : "", S(msg)->s);
    }
    Obj *init = type_lookup(t, N(__init__));
    int nkw = kwnames ? (int)T(kwnames)->n : 0;
    if (init == object_init_fn) {
        if ((argc || nkw) && !custom_new) return raise(TypeError, "%s() takes no arguments", S(t->name)->s);
        return obj;
    }
    Obj *r;
    if (IS(init, func)) {
        Obj *small[8];
        Obj **args = argc + nkw + 1 <= 8 ? small : xmalloc((argc + nkw + 1) * sizeof(Obj *));
        args[0] = obj;
        if (argc + nkw) memcpy(args + 1, argv, (argc + nkw) * sizeof(Obj *));
        r = call_function(init, argc + 1, args, kwnames, NULL);
        if (args != small) free(args);
    } else if (IS(init, builtin)) {
        r = ((BuiltinObj *)init)->fn(obj, argc, argv, kwnames);
    } else {
        Obj *b = getattr(obj, N(__init__));
        if (!b) return NULL;
        r = call(b, argc, argv, kwnames);
    }
    if (!r) return NULL;
    if (r != None) return raise(TypeError, "__init__() should return None, not '%s'", type_name(r));
    return obj;
}

// --- object's methods: the defaults every class has ---

static Obj *object_init(Obj *self, int argc, Obj **argv, Obj *kw) { return None; }

static Obj *object_new(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (argc < 1 || !is_type(argv[0])) return raise(TypeError, "object.__new__(X): X is not a type object");
    Type *t = TY(argv[0]);
    if (t->layout != L_INSTANCE) return t->builtin ? make_builtin_obj(t, argc - 1, argv + 1, kw) : builtin_new(t, argc - 1, argv + 1, kw);
    return new_instance(t);
}

static Obj *object_repr(Obj *self, int argc, Obj **argv, Obj *kw) {
    return new_strf("<%s object at %p>", S(qualified_name(TYPE(self)))->s, (void *)self);
}

static Obj *object_str(Obj *self, int argc, Obj **argv, Obj *kw) { return repr(self); }

static Obj *object_eq(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__eq__", argc, 1, 1)) return NULL;
    return self == argv[0] ? True : NotImpl;
}

static Obj *object_ne(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__ne__", argc, 1, 1)) return NULL;
    int found;
    Obj *r = call_special(self, N(__eq__), 1, argv, &found);
    if (!found) return self == argv[0] ? False : NotImpl;
    if (!r || r == NotImpl) return r;
    int t = truthy(r);
    if (t < 0) return NULL;
    return py_bool(!t);
}

static Obj *object_hash(Obj *self, int argc, Obj **argv, Obj *kw) { return new_int((int64_t)((uintptr_t)self >> 4)); }

static Obj *object_setattr(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__setattr__", argc, 2, 2)) return NULL;
    if (LAYOUT(self) == L_INSTANCE) {
        Obj *descr = type_lookup(TYPE(self), argv[0]);
        if (descr && IS(descr, property)) {
            PropertyObj *p = (PropertyObj *)descr;
            if (!p->fset) return raise(AttributeError, "property '%s' of '%s' object has no setter", S(argv[0])->s, type_name(self));
            Obj *a[2] = {self, argv[1]};
            return call(p->fset, 2, a, NULL) ? None : NULL;
        }
        if (dict_set(((InstanceObj *)self)->dict, argv[0], argv[1])) return NULL;
        return None;
    }
    if (is_subinst(self)) {
        Obj **d = slot_dict(self);
        if (!*d) *d = new_dict();
        return dict_set(*d, argv[0], argv[1]) ? NULL : None;
    }
    if (setattr(self, argv[0], argv[1])) return NULL;
    return None;
}

static Obj *object_getattribute(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__getattribute__", argc, 1, 1)) return NULL;
    if (LAYOUT(self) == L_INSTANCE) {
        Obj *v = dict_get(((InstanceObj *)self)->dict, argv[0]);
        if (v) return v;
    }
    return getattr(self, argv[0]);
}

static Obj *object_delattr(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__delattr__", argc, 1, 1)) return NULL;
    if (LAYOUT(self) == L_INSTANCE) {
        int r = dict_del(((InstanceObj *)self)->dict, argv[0]);
        if (r == 1) return raise(AttributeError, "'%s' object has no attribute '%s'", type_name(self), S(argv[0])->s);
        return r ? NULL : None;
    }
    return delattr(self, argv[0]) ? NULL : None;
}

static Obj *object_format(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__format__", argc, 1, 1)) return NULL;
    if (IS(argv[0], str) && S(argv[0])->len)
        return raise(TypeError, "unsupported format string passed to %s.__format__", type_name(self));
    return str(self);
}

static Obj *object_init_subclass(Obj *self, int argc, Obj **argv, Obj *kw) { return None; }

static Obj *object_dir(Obj *self, int argc, Obj **argv, Obj *kw) { return obj_dir(self); }

static Obj *object_reduce_ex(Obj *self, int argc, Obj **argv, Obj *kw) {
    return raise(TypeError, "cannot pickle '%s' object", type_name(self));
}

static Obj *object_sizeof(Obj *self, int argc, Obj **argv, Obj *kw) { return new_int(self->size ? self->size : 16); }

static Obj *object_subclasshook(Obj *self, int argc, Obj **argv, Obj *kw) { return NotImpl; }

// type's own methods
static Obj *type_mro(Obj *self, int argc, Obj **argv, Obj *kw) { return list_from_iter(TY(self)->mro); }
static Obj *type_subclasses(Obj *self, int argc, Obj **argv, Obj *kw) { return new_list(0); }
static Obj *type_instancecheck(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__instancecheck__", argc, 1, 1)) return NULL;
    return py_bool(isinstance(argv[0], TY(self)));
}
static Obj *type_subclasscheck(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("__subclasscheck__", argc, 1, 1)) return NULL;
    if (!is_type(argv[0])) return raise(TypeError, "issubclass() arg 1 must be a class");
    return py_bool(is_subtype(TY(argv[0]), TY(self)));
}
static Obj *type_new(Obj *self, int argc, Obj **argv, Obj *kw) {
    // type.__new__(mcs, name, bases, ns)
    if (argc != 4) return raise(TypeError, "type.__new__() takes exactly 3 arguments (%d given)", argc - 1);
    Obj *c = new_type(argv[1], argv[2], dict_copy(argv[3]));
    if (!c) return NULL;
    if (is_type(argv[0]) && argv[0] != (Obj *)&type_type) c->type = TY(argv[0]);
    if (class_created(TY(c), NULL)) return NULL;
    return c;
}
static Obj *type_init(Obj *self, int argc, Obj **argv, Obj *kw) { return None; }
static Obj *type_or(Obj *self, int argc, Obj **argv, Obj *kw) {
    // int | None in annotations: a tuple, which isinstance takes
    if (check_args("__or__", argc, 1, 1)) return NULL;
    return tuple_pack(2, self, argv[0] == None ? (Obj *)&none_type : argv[0]);
}

static Type *all_static[] = {
    &type_type, &object_type, &none_type, &notimpl_type, &ellipsis_type, &bool_type, &int_type,
    &float_type, &str_type, &bytes_type, &bytearray_type, &tuple_type, &list_type, &dict_type, &set_type,
    &frozenset_type, &range_type, &slice_type, &func_type, &builtin_type, &method_type, &module_type,
    &code_type, &cell_type, &gen_type, &iter_type, &property_type, &staticmethod_type,
    &classmethod_type, &super_type, &file_type, &dictview_type, &frame_type,
};
static const char *static_names[] = {
    "type", "object", "NoneType", "NotImplementedType", "ellipsis", "bool", "int", "float", "str",
    "bytes", "bytearray", "tuple", "list", "dict", "set", "frozenset", "range", "slice", "function",
    "builtin_function_or_method", "method", "module", "code", "cell", "generator", "iterator",
    "property", "staticmethod", "classmethod", "super", "TextIOWrapper", "dict_view", "frame",
};

extern void methods_init(void);

void types_init(void) {
    static_types = new_list(0);
    gc_root(&static_types);
    size_t n = sizeof all_static / sizeof *all_static;
    for (size_t i = 0; i < n; i++) {
        Type *t = all_static[i];
        t->name = intern(static_names[i]);
        t->dict = new_dict();
        t->module = intern("builtins");
        if (t != &object_type) t->base = &object_type;
        list_append(static_types, (Obj *)t);
    }
    bool_type.base = &int_type;
    bool_type.final = 1;
    none_type.final = 1;
    func_type.final = 1;
    for (size_t i = 0; i < n; i++) {
        Type *t = all_static[i];
        if (t == &object_type) t->mro = tuple_pack(1, (Obj *)t);
        else if (t == &bool_type) t->mro = tuple_pack(3, (Obj *)t, (Obj *)&int_type, (Obj *)&object_type);
        else t->mro = tuple_pack(2, (Obj *)t, (Obj *)&object_type);
        t->bases = tuple_pack(1, (Obj *)(t->base ? t->base : &object_type));
        if (t == &object_type) t->bases = new_tuple(0);
    }
    add_method(&object_type, "__init__", object_init);
    object_init_fn = dict_get_str(object_type.dict, "__init__");
    WrapObj *nw = gc_alloc(&staticmethod_type, sizeof(WrapObj));
    nw->f = new_builtin("__new__", object_new, NULL, 0);
    dict_set_str(object_type.dict, "__new__", nw->f);
    object_new_fn = nw->f;
    add_method(&object_type, "__repr__", object_repr);
    add_method(&object_type, "__str__", object_str);
    add_method(&object_type, "__eq__", object_eq);
    add_method(&object_type, "__ne__", object_ne);
    add_method(&object_type, "__hash__", object_hash);
    add_method(&object_type, "__setattr__", object_setattr);
    add_method(&object_type, "__getattribute__", object_getattribute);
    add_method(&object_type, "__delattr__", object_delattr);
    add_method(&object_type, "__format__", object_format);
    add_method(&object_type, "__dir__", object_dir);
    add_method(&object_type, "__reduce_ex__", object_reduce_ex);
    add_method(&object_type, "__sizeof__", object_sizeof);
    add_classmethod(&object_type, "__init_subclass__", object_init_subclass);
    add_classmethod(&object_type, "__subclasshook__", object_subclasshook);
    add_method(&type_type, "mro", type_mro);
    add_method(&type_type, "__subclasses__", type_subclasses);
    add_method(&type_type, "__instancecheck__", type_instancecheck);
    add_method(&type_type, "__subclasscheck__", type_subclasscheck);
    add_method(&type_type, "__init__", type_init);
    add_method(&type_type, "__or__", type_or);
    add_method(&type_type, "__ror__", type_or);
    dict_set_str(type_type.dict, "__new__", new_builtin("__new__", type_new, NULL, 0));
    (void)add_staticmethod;
    methods_init();
}
