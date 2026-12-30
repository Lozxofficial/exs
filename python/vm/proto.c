// The object protocols: attributes, calls, repr/str, truth, hashing,
// comparisons, operators, items, iteration. Built-in types are handled in C;
// instances of classes go through their special methods (__add__ and so on).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "names.h"

#define X_DEF(n) Obj *N_##n;
NAMES(X_DEF)
#undef X_DEF

void names_init(void) {
#define X_INIT(n) N_##n = intern(#n); gc_root(&N_##n);
    NAMES(X_INIT)
#undef X_INIT
}

Type *type_of(Obj *o) { return o->type; }

const char *type_name(Obj *o) { return S(TYPE(o)->name)->s; }

int is_subtype(Type *a, Type *b) {
    if (a == b || b == &object_type) return 1;
    Obj *mro = a->mro;
    if (!mro) {
        for (Type *t = a; t; t = t->base)
            if (t == b) return 1;
        return 0;
    }
    for (int64_t i = 0; i < T(mro)->n; i++)
        if (T(mro)->items[i] == (Obj *)b) return 1;
    return 0;
}

int isinstance(Obj *o, Type *t) { return is_subtype(TYPE(o), t); }

Obj *type_lookup(Type *t, Obj *name) {
    Obj *mro = t->mro;
    if (!mro) return t->dict ? dict_get(t->dict, name) : NULL;
    for (int64_t i = 0; i < T(mro)->n; i++) {
        Type *b = TY(T(mro)->items[i]);
        if (!b->dict) continue;
        Obj *v = dict_get(b->dict, name);
        if (v) return v;
    }
    return NULL;
}

// a class whose metaclass is user-written: the metaclass's special methods apply to it
static int is_metainst(Obj *o) { return LAYOUT(o) == L_TYPE && !TYPE(o)->builtin; }
static int is_ext(Obj *o) { return is_subinst(o) || is_metainst(o); }
static int is_user(Obj *o) { return LAYOUT(o) == L_INSTANCE || is_ext(o); }

// the attribute dict of an object that has one per instance
static Obj *inst_dict(Obj *o) {
    if (LAYOUT(o) == L_INSTANCE) return ((InstanceObj *)o)->dict;
    if (is_subinst(o)) {
        Obj **d = slot_dict(o);
        if (!*d) *d = new_dict();
        return *d;
    }
    return NULL;
}

// a special method of a subclass of a built-in type, from the classes above the built-in one
static Obj *sub_lookup(Type *t, Obj *name) {
    Obj *mro = t->mro;
    for (int64_t i = 0; i < T(mro)->n; i++) {
        Type *b = TY(T(mro)->items[i]);
        if (b->builtin) break;
        Obj *v = b->dict ? dict_get(b->dict, name) : NULL;
        if (v) return v;
    }
    return NULL;
}

static int has_method(Obj *descr, const char *name) {
    return descr && LAYOUT(descr) == L_INSTANCE && type_lookup(TYPE(descr), intern(name));
}

// calls func with self put before the arguments
static Obj *call_with_self(Obj *func, Obj *self, int argc, Obj **argv, Obj *kwnames) {
    int nkw = kwnames ? (int)T(kwnames)->n : 0;
    Obj *small[8];
    Obj **args = argc + nkw + 1 <= 8 ? small : xmalloc((argc + nkw + 1) * sizeof(Obj *));
    args[0] = self;
    if (argc + nkw) memcpy(args + 1, argv, (argc + nkw) * sizeof(Obj *));
    Obj *r = call(func, argc + 1, args, kwnames);
    if (args != small) free(args);
    return r;
}

// binds a value found on a class to obj (an instance) or to the class
static Obj *bind(Obj *v, Obj *obj, Type *cls) {
    switch (LAYOUT(v)) {
    case L_FUNC: return obj ? new_method(v, obj) : v;
    case L_BUILTIN:
        if (((BuiltinObj *)v)->method && !((BuiltinObj *)v)->self && obj) return new_method(v, obj);
        return v;
    case L_STATICMETHOD: return ((WrapObj *)v)->f;
    case L_CLASSMETHOD: return new_method(((WrapObj *)v)->f, (Obj *)cls);
    case L_PROPERTY:
        if (!obj) return v;
        if (!((PropertyObj *)v)->fget) return raise(AttributeError, "property of '%s' object has no getter", S(cls->name)->s);
        return call1(((PropertyObj *)v)->fget, obj);
    case L_INSTANCE: {
        Obj *get = type_lookup(TYPE(v), N(__get__));
        if (get) {
            Obj *args[3] = {v, obj ? obj : None, (Obj *)cls};
            return call(get, 3, args, NULL);
        }
        return v;
    }
    default: return v;
    }
}

Obj *call_special(Obj *o, Obj *name, int argc, Obj **argv, int *found) {
    Obj *d = is_ext(o) ? sub_lookup(TYPE(o), name) : type_lookup(TYPE(o), name);
    if (!d) {
        if (found) *found = 0;
        return NULL;
    }
    if (found) *found = 1;
    switch (LAYOUT(d)) {
    case L_FUNC: return call_with_self(d, o, argc, argv, NULL);
    case L_BUILTIN:
        if (((BuiltinObj *)d)->method && !((BuiltinObj *)d)->self) {
            vm.native++;
            Obj *r = ((BuiltinObj *)d)->fn(o, argc, argv, NULL);
            vm.native--;
            return r;
        }
        return call(d, argc, argv, NULL);
    case L_STATICMETHOD: return call(((WrapObj *)d)->f, argc, argv, NULL);
    case L_CLASSMETHOD: return call_with_self(((WrapObj *)d)->f, (Obj *)TYPE(o), argc, argv, NULL);
    default: {
        if (d == None) {
            if (found) *found = 0;
            return NULL;
        }
        Obj *b = bind(d, o, TYPE(o));
        if (!b) return NULL;
        return call(b, argc, argv, NULL);
    }
    }
}

Obj *call_method(Obj *o, const char *name, int argc, Obj **argv) {
    Obj *f = getattr(o, intern(name));
    if (!f) return NULL;
    return call(f, argc, argv, NULL);
}

// --- attributes ---

static Obj *func_attr(FuncObj *f, Obj *name) {
    if (name == N(__name__)) return f->name;
    if (name == N(__qualname__)) return f->qualname;
    if (name == N(__module__)) return f->module ? f->module : None;
    if (name == N(__doc__)) return f->doc ? f->doc : None;
    if (name == N(__defaults__)) return f->defaults ? f->defaults : None;
    if (name == N(__kwdefaults__)) return f->kwdefaults ? f->kwdefaults : None;
    if (name == N(__code__)) return (Obj *)f->code;
    if (name == N(__globals__)) return f->globals;
    if (name == N(__closure__)) return f->closure ? f->closure : None;
    if (name == N(__dict__)) {
        if (!f->dict) f->dict = new_dict();
        return f->dict;
    }
    if (name == N(__annotations__)) {
        if (!f->annotations) f->annotations = new_dict();
        return f->annotations;
    }
    if (f->dict) return dict_get(f->dict, name);
    return NULL;
}

// attributes of built-in objects that aren't methods
static Obj *special_attr(Obj *o, Obj *name) {
    const char *n = S(name)->s;
    if (name == N(__class__)) return (Obj *)TYPE(o);
    switch (LAYOUT(o)) {
    case L_FUNC: return func_attr(F(o), name);
    case L_BUILTIN:
        if (name == N(__name__) || name == N(__qualname__)) return new_strz(((BuiltinObj *)o)->name);
        if (name == N(__self__)) return ((BuiltinObj *)o)->self ? ((BuiltinObj *)o)->self : None;
        if (name == N(__doc__)) return None;
        if (name == N(__module__)) return intern("builtins");
        break;
    case L_METHOD: {
        MethodObj *m = (MethodObj *)o;
        if (name == N(__self__)) return m->self;
        if (name == N(__func__)) return m->func;
        Obj *v = getattr_opt(m->func, name);
        return v;
    }
    case L_MODULE:
        if (name == N(__dict__)) return ((ModuleObj *)o)->dict;
        break;
    case L_INSTANCE:
        if (name == N(__dict__)) return ((InstanceObj *)o)->dict;
        if (isinstance(o, BaseException)) {
            if (name == N(__traceback__) || name == N(__cause__) || name == N(__context__)) return None;
            if (name == N(__suppress_context__)) return False;
        }
        break;
    case L_RANGE: {
        RangeObj *r = (RangeObj *)o;
        if (!strcmp(n, "start")) return new_int(r->start);
        if (!strcmp(n, "stop")) return new_int(r->stop);
        if (!strcmp(n, "step")) return new_int(r->step);
        break;
    }
    case L_SLICE: {
        SliceObj *s = (SliceObj *)o;
        if (!strcmp(n, "start")) return s->start;
        if (!strcmp(n, "stop")) return s->stop;
        if (!strcmp(n, "step")) return s->step;
        break;
    }
    case L_INT: case L_BOOL:
        if (!strcmp(n, "real") || !strcmp(n, "numerator")) return IS(o, bool) ? new_int(o == True) : o;
        if (!strcmp(n, "imag")) return new_int(0);
        if (!strcmp(n, "denominator")) return new_int(1);
        break;
    case L_FLOAT:
        if (!strcmp(n, "real")) return o;
        if (!strcmp(n, "imag")) return new_float(0);
        break;
    case L_PROPERTY: {
        PropertyObj *p = (PropertyObj *)o;
        if (!strcmp(n, "fget")) return p->fget ? p->fget : None;
        if (!strcmp(n, "fset")) return p->fset ? p->fset : None;
        if (!strcmp(n, "fdel")) return p->fdel ? p->fdel : None;
        if (name == N(__doc__)) return p->doc ? p->doc : None;
        break;
    }
    case L_STATICMETHOD: case L_CLASSMETHOD:
        if (name == N(__func__) || name == N(__wrapped__)) return ((WrapObj *)o)->f;
        break;
    case L_GEN:
        if (name == N(__name__) || name == N(__qualname__)) return ((GenObj *)o)->name;
        if (!strcmp(n, "gi_running")) return py_bool(((GenObj *)o)->running);
        break;
    case L_CODE: {
        Code *c = (Code *)o;
        if (!strcmp(n, "co_name")) return c->name;
        if (!strcmp(n, "co_filename")) return c->filename;
        if (!strcmp(n, "co_firstlineno")) return new_int(c->firstline);
        if (!strcmp(n, "co_argcount")) return new_int(c->argcount);
        if (!strcmp(n, "co_varnames")) return c->varnames;
        if (!strcmp(n, "co_consts")) return tuple_from_list(c->consts);
        if (!strcmp(n, "co_names")) return c->names;
        break;
    }
    case L_FILE: {
        FileObj *f = (FileObj *)o;
        if (!strcmp(n, "name")) return f->name;
        if (!strcmp(n, "mode")) return f->mode;
        if (!strcmp(n, "closed")) return py_bool(f->closed);
        if (!strcmp(n, "encoding")) return intern("utf-8");
        break;
    }
    case L_CELL:
        if (!strcmp(n, "cell_contents")) {
            if (!((CellObj *)o)->v) return raise(ValueError, "Cell is empty");
            return ((CellObj *)o)->v;
        }
        break;
    }
    return NULL;
}

static Obj *type_getattr(Type *t, Obj *name) {
    if (name == N(__name__)) return t->name;
    if (name == N(__qualname__)) {
        Obj *q = t->dict ? dict_get(t->dict, N(__qualname__)) : NULL;
        return q ? q : t->name;
    }
    if (name == N(__mro__)) return t->mro;
    if (name == N(__bases__)) return t->bases ? t->bases : new_tuple(0);
    if (name == N(__base__)) return t->base ? (Obj *)t->base : None;
    if (name == N(__dict__)) return t->dict;
    if (name == N(__class__)) return (Obj *)TYPE(t);
    if (name == N(__module__)) {
        Obj *m = t->dict ? dict_get(t->dict, N(__module__)) : NULL;
        if (m) return m;
        return t->module ? t->module : intern("builtins");
    }
    if (name == N(__doc__)) {
        Obj *d = t->dict ? dict_get(t->dict, N(__doc__)) : NULL;
        return d ? d : None;
    }
    Obj *v = type_lookup(t, name);
    if (v) {
        if (LAYOUT(v) == L_INSTANCE && type_lookup(TYPE(v), N(__get__))) {
            Obj *args[3] = {v, None, (Obj *)t};
            return call(type_lookup(TYPE(v), N(__get__)), 3, args, NULL);
        }
        if (IS(v, classmethod)) return new_method(((WrapObj *)v)->f, (Obj *)t);
        if (IS(v, staticmethod)) return ((WrapObj *)v)->f;
        return v;
    }
    // the metaclass: type's own methods (mro, __subclasses__), or a metaclass's
    Type *meta = TYPE(t);
    v = type_lookup(meta, name);
    if (v) return bind(v, (Obj *)t, meta);
    if (name == N(__annotations__)) return new_dict();
    return raise(AttributeError, "type object '%s' has no attribute '%s'", S(t->name)->s, S(name)->s);
}

static Obj *attr_error(Obj *o, Obj *name) {
    if (IS(o, module)) {
        Obj *mn = ((ModuleObj *)o)->name;
        return raise(AttributeError, "module '%s' has no attribute '%s'", S(mn)->s, S(name)->s);
    }
    return raise(AttributeError, "'%s' object has no attribute '%s'", type_name(o), S(name)->s);
}

Obj *getattr(Obj *o, Obj *name) {
    if (!IS(name, str)) return raise(TypeError, "attribute name must be string, not '%s'", type_name(name));
    Type *t = TYPE(o);
    if (t->layout == L_TYPE) return type_getattr(TY(o), name);
    if (t->layout == L_MODULE) {
        Obj *v = dict_get(((ModuleObj *)o)->dict, name);
        if (v) return v;
        if (vm.exc) return NULL;
        if (name == N(__dict__)) return ((ModuleObj *)o)->dict;
        Obj *ga = dict_get(((ModuleObj *)o)->dict, N(__getattr__));
        if (ga) return call1(ga, name);
        return attr_error(o, name);
    }
    if (t->layout == L_SUPER) {
        SuperObj *s = (SuperObj *)o;
        // look in the MRO of the object's type, after s->t
        Type *ot = is_type(s->obj) && is_subtype(TY(s->obj), s->t) ? TY(s->obj) : TYPE(s->obj);
        Obj *mro = ot->mro;
        int64_t i = 0;
        for (; i < T(mro)->n; i++)
            if (T(mro)->items[i] == (Obj *)s->t) break;
        for (i++; i < T(mro)->n; i++) {
            Type *b = TY(T(mro)->items[i]);
            Obj *v = b->dict ? dict_get(b->dict, name) : NULL;
            if (v) {
                if (is_type(s->obj) && ot == TY(s->obj)) {
                    // super() in a classmethod
                    if (IS(v, classmethod)) return new_method(((WrapObj *)v)->f, s->obj);
                    if (IS(v, staticmethod)) return ((WrapObj *)v)->f;
                    if (IS(v, builtin) && name == N(__new__)) return v;
                    return v;
                }
                if (name == N(__new__) && (IS(v, func) || IS(v, builtin))) return v;
                return bind(v, s->obj, ot);
            }
        }
        return raise(AttributeError, "'super' object has no attribute '%s'", S(name)->s);
    }
    Obj *descr = type_lookup(t, name);
    Obj *idict = inst_dict(o);
    if (idict) {
        // data descriptors (properties, and objects with __set__) come first
        if (descr && (IS(descr, property) || has_method(descr, "__set__"))) return bind(descr, o, t);
        if (name == N(__dict__)) return idict;
        Obj *v = dict_get(idict, name);
        if (v) return v;
        if (vm.exc) return NULL;
        if (descr) return bind(descr, o, t);
        Obj *sv = special_attr(o, name);
        if (sv || vm.exc) return sv;
        if (t->has_getattr) {
            Obj *ga = type_lookup(t, N(__getattr__));
            if (ga) return call_special(o, N(__getattr__), 1, &name, NULL);
        }
        return attr_error(o, name);
    }
    if (t->layout == L_FUNC && F(o)->dict) {
        Obj *v = dict_get(F(o)->dict, name);
        if (v) return v;
    }
    Obj *sv = special_attr(o, name);
    if (sv || vm.exc) return sv;
    if (descr) return bind(descr, o, t);
    return attr_error(o, name);
}

Obj *getattr_str(Obj *o, const char *name) { return getattr(o, intern(name)); }

Obj *getattr_opt(Obj *o, Obj *name) {
    Obj *v = getattr(o, name);
    if (!v && exc_is(AttributeError)) clear_exc();
    return v;
}

int setattr(Obj *o, Obj *name, Obj *v) {
    Type *t = TYPE(o);
    if (!IS(name, str)) return raise_i(TypeError, "attribute name must be string, not '%s'", type_name(name));
    Obj *idict = inst_dict(o);
    if (idict) {
        Obj *descr = type_lookup(t, name);
        if (descr && IS(descr, property)) {
            PropertyObj *p = (PropertyObj *)descr;
            if (!p->fset) return raise_i(AttributeError, "property '%s' of '%s' object has no setter", S(name)->s, S(t->name)->s);
            Obj *args[2] = {o, v};
            return call(p->fset, 2, args, NULL) ? 0 : -1;
        }
        if (descr && LAYOUT(descr) == L_INSTANCE) {
            Obj *set = type_lookup(TYPE(descr), N(__set__));
            if (set) {
                Obj *args[3] = {descr, o, v};
                return call(set, 3, args, NULL) ? 0 : -1;
            }
        }
        if (t->has_setattr) {
            Obj *sa = type_lookup(t, N(__setattr__));
            if (sa && !(IS(sa, builtin) && ((BuiltinObj *)sa)->fn == NULL)) {
                Obj *args[2] = {name, v};
                Obj *r = call_special(o, N(__setattr__), 2, args, NULL);
                return r ? 0 : -1;
            }
        }
        if (name == N(__class__)) {
            if (!is_type(v)) return raise_i(TypeError, "__class__ must be set to a class");
            o->type = TY(v);
            return 0;
        }
        if (name == N(__dict__)) {
            if (!IS(v, dict)) return raise_i(TypeError, "__dict__ must be set to a dictionary");
            if (LAYOUT(o) == L_INSTANCE) ((InstanceObj *)o)->dict = v;
            else *slot_dict(o) = v;
            return 0;
        }
        return dict_set(idict, name, v);
    }
    if (t->layout == L_TYPE) {
        Type *ty = TY(o);
        if (ty->builtin && !ty->mro) return raise_i(TypeError, "cannot set '%s' attribute of immutable type '%s'", S(name)->s, S(ty->name)->s);
        if (ty->builtin && ty->layout != L_INSTANCE)
            return raise_i(TypeError, "cannot set '%s' attribute of immutable type '%s'", S(name)->s, S(ty->name)->s);
        if (name == N(__name__)) {
            ty->name = v;
            return 0;
        }
        if (name == N(__getattr__)) ty->has_getattr = 1;
        if (name == N(__setattr__)) ty->has_setattr = 1;
        return dict_set(ty->dict, name, v);
    }
    if (t->layout == L_MODULE) return dict_set(((ModuleObj *)o)->dict, name, v);
    if (t->layout == L_FUNC) {
        FuncObj *f = F(o);
        if (name == N(__name__)) { f->name = v; return 0; }
        if (name == N(__qualname__)) { f->qualname = v; return 0; }
        if (name == N(__doc__)) { f->doc = v; return 0; }
        if (name == N(__module__)) { f->module = v; return 0; }
        if (name == N(__defaults__)) { f->defaults = v == None ? NULL : v; return 0; }
        if (name == N(__kwdefaults__)) { f->kwdefaults = v == None ? NULL : v; return 0; }
        if (!f->dict) f->dict = new_dict();
        return dict_set(f->dict, name, v);
    }
    if (special_attr(o, name)) return raise_i(AttributeError, "readonly attribute");
    clear_exc();
    return raise_i(AttributeError, "'%s' object has no attribute '%s' and no __dict__ for setting new attributes",
                   type_name(o), S(name)->s);
}

int delattr(Obj *o, Obj *name) {
    Type *t = TYPE(o);
    Obj *d = NULL;
    if (inst_dict(o)) {
        Obj *descr = type_lookup(t, name);
        if (descr && IS(descr, property)) {
            PropertyObj *p = (PropertyObj *)descr;
            if (!p->fdel) return raise_i(AttributeError, "property '%s' of '%s' object has no deleter", S(name)->s, S(t->name)->s);
            return call1(p->fdel, o) ? 0 : -1;
        }
        d = inst_dict(o);
    } else if (t->layout == L_TYPE) d = TY(o)->dict;
    else if (t->layout == L_MODULE) d = ((ModuleObj *)o)->dict;
    else if (t->layout == L_FUNC) d = F(o)->dict;
    if (!d) return raise_i(AttributeError, "'%s' object has no attribute '%s'", type_name(o), S(name)->s);
    int r = dict_del(d, name);
    if (r == 1) {
        attr_error(o, name);
        return -1;
    }
    return r;
}

// --- calling ---

extern Obj *type_call(Type *t, int argc, Obj **argv, Obj *kwnames);

Obj *call(Obj *f, int argc, Obj **argv, Obj *kwnames) {
    switch (LAYOUT(f)) {
    case L_FUNC: {
        vm.native++;
        Obj *r = call_function(f, argc, argv, kwnames, NULL);
        vm.native--;
        return r;
    }
    case L_BUILTIN: {
        BuiltinObj *b = (BuiltinObj *)f;
        Obj *r;
        vm.native++;
        if (b->method && !b->self) {
            if (argc < 1) {
                vm.native--;
                return raise(TypeError, "unbound method %s() needs an argument", b->name);
            }
            r = b->fn(argv[0], argc - 1, argv + 1, kwnames);
        } else r = b->fn(b->self, argc, argv, kwnames);
        vm.native--;
        return r;
    }
    case L_METHOD: {
        MethodObj *m = (MethodObj *)f;
        if (IS(m->func, builtin) && ((BuiltinObj *)m->func)->method && !((BuiltinObj *)m->func)->self) {
            vm.native++;
            Obj *r = ((BuiltinObj *)m->func)->fn(m->self, argc, argv, kwnames);
            vm.native--;
            return r;
        }
        return call_with_self(m->func, m->self, argc, argv, kwnames);
    }
    case L_TYPE:
        if (is_metainst(f)) {
            Obj *c = sub_lookup(TYPE(f), N(__call__));
            if (c) {
                Obj *b = bind(c, f, TYPE(f));
                if (!b) return NULL;
                return call(b, argc, argv, kwnames);
            }
        }
        return type_call(TY(f), argc, argv, kwnames);
    case L_STATICMETHOD: return call(((WrapObj *)f)->f, argc, argv, kwnames);
    default: {
        Obj *c = type_lookup(TYPE(f), N(__call__));
        if (c) {
            Obj *b = bind(c, f, TYPE(f));
            if (!b) return NULL;
            return call(b, argc, argv, kwnames);
        }
        return raise(TypeError, "'%s' object is not callable", type_name(f));
    }
    }
}

Obj *call0(Obj *f) { return call(f, 0, NULL, NULL); }
Obj *call1(Obj *f, Obj *a) { return call(f, 1, &a, NULL); }
Obj *call2(Obj *f, Obj *a, Obj *b) {
    Obj *args[2] = {a, b};
    return call(f, 2, args, NULL);
}

// --- repr and str ---

extern Obj *builtin_repr(Obj *o);   // types.c

static int repr_depth;

Obj *repr(Obj *o) {
    if (is_user(o)) {
        if (++repr_depth > 200) {
            repr_depth--;
            return raise(RecursionError, "maximum recursion depth exceeded while getting the repr of an object");
        }
        int found;
        Obj *r = call_special(o, N(__repr__), 0, NULL, &found);
        repr_depth--;
        if (found || !is_ext(o)) {
            if (r && !IS(r, str)) return raise(TypeError, "__repr__ returned non-string (type %s)", type_name(r));
            return r;
        }
    }
    if (++repr_depth > 500) {
        repr_depth--;
        return raise(RecursionError, "maximum recursion depth exceeded while getting the repr of an object");
    }
    Obj *r = builtin_repr(o);
    repr_depth--;
    return r;
}

Obj *str(Obj *o) {
    if (IS_EXACT(o, str)) return o;
    if (is_user(o)) {
        int found;
        Obj *r = call_special(o, N(__str__), 0, NULL, &found);
        if (found || !is_ext(o)) {
            if (r && !IS(r, str)) return raise(TypeError, "__str__ returned non-string (type %s)", type_name(r));
            return r;
        }
        if (IS(o, str)) return new_str(S(o)->s, S(o)->len);
        if (!IS(o, float)) return repr(o);
    }
    if (IS(o, float)) return float_repr(((FloatObj *)o)->v);
    return repr(o);
}

// --- truth ---

int truthy(Obj *o) {
    if (o == True) return 1;
    if (o == False || o == None) return 0;
    if (is_ext(o) && (sub_lookup(TYPE(o), N(__bool__)) || sub_lookup(TYPE(o), N(__len__)))) {
        int found;
        Obj *r = call_special(o, N(__bool__), 0, NULL, &found);
        if (found) {
            if (!r) return -1;
            return r == True;
        }
        int64_t n = length(o);
        return n < 0 ? -1 : n != 0;
    }
    switch (LAYOUT(o)) {
    case L_INT: return int_sign(o) != 0;
    case L_FLOAT: return ((FloatObj *)o)->v != 0;
    case L_STR: return S(o)->len != 0;
    case L_BYTES: return ((BytesObj *)o)->len != 0;
    case L_BYTEARRAY: return ((ByteArrayObj *)o)->len != 0;
    case L_TUPLE: return T(o)->n != 0;
    case L_LIST: return L(o)->n != 0;
    case L_DICT: return D(o)->live != 0;
    case L_SETOBJ: case L_FROZENSET: return SET(o)->used != 0;
    case L_RANGE: return length(o) != 0;
    case L_DICTVIEW: return D(((DictViewObj *)o)->dict)->live != 0;
    case L_INSTANCE: {
        int found;
        Obj *r = call_special(o, N(__bool__), 0, NULL, &found);
        if (found) {
            if (!r) return -1;
            if (!IS(r, bool)) return raise_i(TypeError, "__bool__ should return bool, returned %s", type_name(r));
            return r == True;
        }
        r = call_special(o, N(__len__), 0, NULL, &found);
        if (found) {
            if (!r) return -1;
            int err = 0;
            int64_t n = index_of(r, &err);
            if (err) return -1;
            return n != 0;
        }
        return 1;
    }
    default: return 1;
    }
}

// --- hashing ---

int64_t hash_layout(Obj *o, int *err);

int64_t hash(Obj *o, int *err) {
    if (is_ext(o)) {
        Obj *h = sub_lookup(TYPE(o), N(__hash__));
        if (h == None) {
            *err = 1;
            raise(TypeError, "unhashable type: '%s'", type_name(o));
            return -1;
        }
        if (h) {
            Obj *r = call_special(o, N(__hash__), 0, NULL, NULL);
            if (!r || !is_int(r)) {
                *err = 1;
                if (r) raise(TypeError, "__hash__ method should return an integer");
                return -1;
            }
            int64_t v = int_hash(r);
            return v == -1 ? -2 : v;
        }
    }
    return hash_layout(o, err);
}

int64_t hash_layout(Obj *o, int *err) {
    switch (LAYOUT(o)) {
    case L_STR: return str_hash(o);
    case L_INT: case L_BOOL: return int_hash(o);
    case L_FLOAT: {
        double v = ((FloatObj *)o)->v;
        if (v == floor(v) && fabs(v) < 9e18) {
            int64_t i = (int64_t)v;
            return i == -1 ? -2 : int_hash(new_int(i));
        }
        return float_hash(v);
    }
    case L_NONE: return 0xFCA86420;
    case L_TUPLE: {
        const uint64_t P1 = 11400714785074694791ULL, P2 = 14029467366897019727ULL, P5 = 2870177450012600261ULL;
        uint64_t acc = P5;
        for (int64_t i = 0; i < T(o)->n; i++) {
            uint64_t lane = (uint64_t)hash(T(o)->items[i], err);
            if (*err) return -1;
            acc += lane * P2;
            acc = (acc << 31) | (acc >> 33);
            acc *= P1;
        }
        acc += (uint64_t)T(o)->n ^ (P5 ^ 3527539UL);
        if (acc == (uint64_t)-1) return 1546275796;
        return (int64_t)acc;
    }
    case L_BYTES: {
        BytesObj *b = (BytesObj *)o;
        if (b->hash != -1) return b->hash;
        Obj *s = new_str((char *)b->s, b->len);
        b->hash = str_hash(s);
        return b->hash;
    }
    case L_FROZENSET: {
        SetObj *s = SET(o);
        if (s->hash != -1) return s->hash;
        uint64_t h = 0;
        int64_t pos = 0;
        Obj *k;
        while (set_next(o, &pos, &k)) {
            uint64_t x = (uint64_t)hash(k, err);
            if (*err) return -1;
            h ^= ((x ^ 89869747UL) ^ (x << 16)) * 3644798167UL;
        }
        h ^= ((uint64_t)s->used + 1) * 1927868237UL;
        h = h * 69069U + 907133923UL;
        if (h == (uint64_t)-1) h = 590923713UL;
        s->hash = (int64_t)h;
        return s->hash;
    }
    case L_LIST: case L_DICT: case L_SETOBJ: case L_BYTEARRAY: case L_DICTVIEW:
        *err = 1;
        raise(TypeError, "unhashable type: '%s'", type_name(o));
        return -1;
    case L_INSTANCE: {
        Obj *h = type_lookup(TYPE(o), N(__hash__));
        if (h == None) {
            *err = 1;
            raise(TypeError, "unhashable type: '%s'", type_name(o));
            return -1;
        }
        if (h && !IS(h, builtin)) {
            Obj *r = call_special(o, N(__hash__), 0, NULL, NULL);
            if (!r) {
                *err = 1;
                return -1;
            }
            if (!is_int(r)) {
                *err = 1;
                raise(TypeError, "__hash__ method should return an integer");
                return -1;
            }
            int64_t v = int_hash(r);
            return v == -1 ? -2 : v;
        }
        return (int64_t)((uintptr_t)o >> 4);
    }
    case L_METHOD: {
        int64_t a = hash(((MethodObj *)o)->self, err);
        if (*err) {
            *err = 0;
            clear_exc();
            a = (int64_t)(uintptr_t)((MethodObj *)o)->self;
        }
        return a ^ (int64_t)((uintptr_t)((MethodObj *)o)->func >> 4);
    }
    case L_RANGE: {
        RangeObj *r = (RangeObj *)o;
        return (r->start * 1000003) ^ (r->stop * 31) ^ r->step;
    }
    case L_SLICE:
        *err = 1;
        raise(TypeError, "unhashable type: 'slice'");
        return -1;
    default: return (int64_t)((uintptr_t)o >> 4);
    }
}

// --- comparisons ---

static const int reflected_cmp[] = {CMP_GT, CMP_GE, CMP_EQ, CMP_NE, CMP_LT, CMP_LE};
static Obj **cmp_names[] = {&N___lt__, &N___le__, &N___eq__, &N___ne__, &N___gt__, &N___ge__};
static const char *cmp_ops[] = {"<", "<=", "==", "!=", ">", ">="};

static int cmp_result(int c, int op) {
    switch (op) {
    case CMP_LT: return c < 0;
    case CMP_LE: return c <= 0;
    case CMP_EQ: return c == 0;
    case CMP_NE: return c != 0;
    case CMP_GT: return c > 0;
    case CMP_GE: return c >= 0;
    }
    return 0;
}

static int is_number(Obj *o) { return LAYOUT(o) == L_INT || LAYOUT(o) == L_BOOL || LAYOUT(o) == L_FLOAT; }

static double num_val(Obj *o, int *overflow) {
    if (IS(o, float)) {
        *overflow = 0;
        return ((FloatObj *)o)->v;
    }
    return int_to_double(o, overflow);
}

static Obj *seq_compare(Obj **a, int64_t na, Obj **b, int64_t nb, int op) {
    int64_t i = 0;
    for (; i < na && i < nb; i++) {
        if (a[i] == b[i]) continue;
        int r = eq(a[i], b[i]);
        if (r < 0) return NULL;
        if (!r) break;
    }
    if (i >= na || i >= nb) return py_bool(cmp_result(na < nb ? -1 : na > nb, op));
    if (op == CMP_EQ) return False;
    if (op == CMP_NE) return True;
    return richcompare(a[i], b[i], op);
}

// built-in types; NotImpl when they don't compare
Obj *builtin_compare(Obj *a, Obj *b, int op) {
    int la = LAYOUT(a), lb = LAYOUT(b);
    if ((la == L_INT || la == L_BOOL) && (lb == L_INT || lb == L_BOOL)) return py_bool(cmp_result(int_cmp(a, b), op));
    if (is_number(a) && is_number(b)) {
        // an int against a float: exactly, also beyond 2^53
        if (la != L_FLOAT || lb != L_FLOAT) {
            Obj *i = la == L_FLOAT ? b : a;
            double f = ((FloatObj *)(la == L_FLOAT ? a : b))->v;
            int sign = la == L_FLOAT ? -1 : 1;  // int on the left: 1
            if (isnan(f)) return py_bool(op == CMP_NE);
            int c;
            if (isinf(f)) c = f > 0 ? -1 : 1;
            else {
                double fl = floor(f);
                Obj *fi = int_from_double(fl);
                c = int_cmp(i, fi);
                if (c == 0 && f != fl) c = -1;
            }
            return py_bool(cmp_result(c * sign, op));
        }
        int o1, o2;
        double x = num_val(a, &o1), y = num_val(b, &o2);
        switch (op) {
        case CMP_LT: return py_bool(x < y);
        case CMP_LE: return py_bool(x <= y);
        case CMP_EQ: return py_bool(x == y);
        case CMP_NE: return py_bool(x != y);
        case CMP_GT: return py_bool(x > y);
        case CMP_GE: return py_bool(x >= y);
        }
    }
    if (la == L_STR && lb == L_STR) {
        if (op == CMP_EQ) return py_bool(str_eq(a, b));
        if (op == CMP_NE) return py_bool(!str_eq(a, b));
        int64_t n = S(a)->len < S(b)->len ? S(a)->len : S(b)->len;
        int c = memcmp(S(a)->s, S(b)->s, n);
        if (!c) c = S(a)->len < S(b)->len ? -1 : S(a)->len > S(b)->len;
        return py_bool(cmp_result(c, op));
    }
    if ((la == L_BYTES || la == L_BYTEARRAY) && (lb == L_BYTES || lb == L_BYTEARRAY)) {
        unsigned char *x = la == L_BYTES ? ((BytesObj *)a)->s : ((ByteArrayObj *)a)->s;
        unsigned char *y = lb == L_BYTES ? ((BytesObj *)b)->s : ((ByteArrayObj *)b)->s;
        int64_t nx = la == L_BYTES ? ((BytesObj *)a)->len : ((ByteArrayObj *)a)->len;
        int64_t ny = lb == L_BYTES ? ((BytesObj *)b)->len : ((ByteArrayObj *)b)->len;
        int64_t n = nx < ny ? nx : ny;
        int c = n ? memcmp(x, y, n) : 0;
        if (!c) c = nx < ny ? -1 : nx > ny;
        return py_bool(cmp_result(c, op));
    }
    if (la == L_TUPLE && lb == L_TUPLE) return seq_compare(T(a)->items, T(a)->n, T(b)->items, T(b)->n, op);
    if (la == L_LIST && lb == L_LIST) return seq_compare(L(a)->items, L(a)->n, L(b)->items, L(b)->n, op);
    if ((la == L_SETOBJ || la == L_FROZENSET) && (lb == L_SETOBJ || lb == L_FROZENSET)) {
        // subset tests
        int64_t na = SET(a)->used, nb = SET(b)->used;
        Obj *x = a, *y = b;
        int want_sub;   // x <= y?
        switch (op) {
        case CMP_EQ: case CMP_NE: case CMP_LE: case CMP_LT: want_sub = 1; break;
        default: want_sub = 0; x = b; y = a;
        }
        (void)want_sub;
        int64_t nx = SET(x)->used, ny = SET(y)->used;
        int sub = nx <= ny;
        if (sub) {
            int64_t pos = 0;
            Obj *k;
            while (set_next(x, &pos, &k)) {
                int r = set_contains(y, k);
                if (r < 0) return NULL;
                if (!r) {
                    sub = 0;
                    break;
                }
            }
        }
        switch (op) {
        case CMP_EQ: return py_bool(sub && na == nb);
        case CMP_NE: return py_bool(!(sub && na == nb));
        case CMP_LE: case CMP_GE: return py_bool(sub);
        case CMP_LT: case CMP_GT: return py_bool(sub && nx < ny);
        }
    }
    if (la == L_DICT && lb == L_DICT && (op == CMP_EQ || op == CMP_NE)) {
        if (D(a)->live != D(b)->live) return py_bool(op == CMP_NE);
        int64_t pos = 0;
        Obj *k, *v;
        while (dict_next(a, &pos, &k, &v)) {
            Obj *w = dict_get(b, k);
            if (!w) {
                if (vm.exc) return NULL;
                return py_bool(op == CMP_NE);
            }
            int r = eq(v, w);
            if (r < 0) return NULL;
            if (!r) return py_bool(op == CMP_NE);
        }
        return py_bool(op == CMP_EQ);
    }
    if (la == L_RANGE && lb == L_RANGE && (op == CMP_EQ || op == CMP_NE)) {
        RangeObj *x = (RangeObj *)a, *y = (RangeObj *)b;
        int64_t n1 = length(a), n2 = length(b);
        int same = n1 == n2 && (n1 == 0 || (x->start == y->start && (n1 == 1 || x->step == y->step)));
        return py_bool(op == CMP_EQ ? same : !same);
    }
    if (la == L_DICTVIEW && lb == L_DICTVIEW && (op == CMP_EQ || op == CMP_NE)) {
        Obj *x = set_copy(list_from_iter(a), 0), *y = NULL;
        (void)x;
        Obj *sa = new_set(0), *sb = new_set(0);
        Obj *la2 = list_from_iter(a), *lb2 = list_from_iter(b);
        if (!la2 || !lb2) return NULL;
        for (int64_t i = 0; i < L(la2)->n; i++) set_add(sa, L(la2)->items[i]);
        for (int64_t i = 0; i < L(lb2)->n; i++) set_add(sb, L(lb2)->items[i]);
        (void)y;
        return builtin_compare(sa, sb, op);
    }
    if (op == CMP_EQ || op == CMP_NE) {
        if (la == L_METHOD && lb == L_METHOD) {
            int same = ((MethodObj *)a)->func == ((MethodObj *)b)->func && ((MethodObj *)a)->self == ((MethodObj *)b)->self;
            return py_bool(op == CMP_EQ ? same : !same);
        }
        if (la == L_SLICE && lb == L_SLICE) {
            SliceObj *x = (SliceObj *)a, *y = (SliceObj *)b;
            Obj *t1 = tuple_pack(3, x->start, x->stop, x->step), *t2 = tuple_pack(3, y->start, y->stop, y->step);
            return builtin_compare(t1, t2, op);
        }
    }
    return NotImpl;
}

Obj *richcompare(Obj *a, Obj *b, int op) {
    if (!is_user(a) && !is_user(b)) {
        Obj *r = builtin_compare(a, b, op);
        if (r != NotImpl) return r;
    } else {
        // the right operand's reflected method first if its type is a subclass
        int tried_b = 0;
        if (is_user(b) && TYPE(a) != TYPE(b) && is_subtype(TYPE(b), TYPE(a))) {
            tried_b = 1;
            int found;
            Obj *r = call_special(b, *cmp_names[reflected_cmp[op]], 1, &a, &found);
            if (found) {
                if (!r) return NULL;
                if (r != NotImpl) return r;
            }
        }
        if (is_user(a)) {
            int found;
            Obj *r = call_special(a, *cmp_names[op], 1, &b, &found);
            if (found) {
                if (!r) return NULL;
                if (r != NotImpl) return r;
            }
        }
        if (!is_user(a) || is_ext(a)) {
            Obj *r = builtin_compare(a, b, op);
            if (r != NotImpl) return r;
        }
        if (is_user(b) && !tried_b) {
            int found;
            Obj *r = call_special(b, *cmp_names[reflected_cmp[op]], 1, &a, &found);
            if (found) {
                if (!r) return NULL;
                if (r != NotImpl) return r;
            }
        }
    }
    if (op == CMP_EQ) return py_bool(a == b);
    if (op == CMP_NE) return py_bool(a != b);
    return raise(TypeError, "'%s' not supported between instances of '%s' and '%s'", cmp_ops[op], type_name(a), type_name(b));
}

int eq(Obj *a, Obj *b) {
    if (a == b) return 1;
    if (IS(a, str) && IS(b, str)) return str_eq(a, b);
    if (IS(a, int) && IS(b, int) && !I(a)->big && !I(b)->big) return I(a)->v == I(b)->v;
    Obj *r = richcompare(a, b, CMP_EQ);
    if (!r) return -1;
    if (r == True) return 1;
    if (r == False) return 0;
    return truthy(r);
}

int lt(Obj *a, Obj *b) {
    if (IS(a, int) && IS(b, int) && !I(a)->big && !I(b)->big) return I(a)->v < I(b)->v;
    Obj *r = richcompare(a, b, CMP_LT);
    if (!r) return -1;
    if (r == True) return 1;
    if (r == False) return 0;
    return truthy(r);
}

// --- operators ---

static Obj **op_names[NBINOPS][3] = {
    {&N___add__, &N___radd__, &N___iadd__}, {&N___sub__, &N___rsub__, &N___isub__},
    {&N___mul__, &N___rmul__, &N___imul__}, {&N___matmul__, &N___rmatmul__, &N___imatmul__},
    {&N___truediv__, &N___rtruediv__, &N___itruediv__}, {&N___floordiv__, &N___rfloordiv__, &N___ifloordiv__},
    {&N___mod__, &N___rmod__, &N___imod__}, {&N___pow__, &N___rpow__, &N___ipow__},
    {&N___lshift__, &N___rlshift__, &N___ilshift__}, {&N___rshift__, &N___rrshift__, &N___irshift__},
    {&N___and__, &N___rand__, &N___iand__}, {&N___xor__, &N___rxor__, &N___ixor__},
    {&N___or__, &N___ror__, &N___ior__},
};
static const char *op_syms[] = {"+", "-", "*", "@", "/", "//", "%", "** or pow()", "<<", ">>", "&", "^", "|"};

extern Obj *seq_repeat(Obj *seq, Obj *n);       // types.c
extern Obj *seq_concat(Obj *a, Obj *b);
extern Obj *set_binop(Obj *a, Obj *b, int op, int inplace);
extern Obj *bytes_concat(Obj *a, Obj *b);

Obj *builtin_binop(Obj *a, Obj *b, int op) {
    int la = LAYOUT(a), lb = LAYOUT(b);
    int ia = la == L_INT || la == L_BOOL, ib = lb == L_INT || lb == L_BOOL;
    if (ia && ib) {
        if (la == L_BOOL && lb == L_BOOL && (op == OP_AND || op == OP_OR || op == OP_XOR)) {
            int x = a == True, y = b == True;
            return py_bool(op == OP_AND ? x & y : op == OP_OR ? x | y : x ^ y);
        }
        Obj *x = la == L_BOOL ? new_int(a == True) : a, *y = lb == L_BOOL ? new_int(b == True) : b;
        return int_binop(x, y, op);
    }
    if ((ia || la == L_FLOAT) && (ib || lb == L_FLOAT)) {
        if (op >= OP_LSHIFT || op == OP_MATMUL) return NotImpl;
        int o1, o2;
        double x = num_val(a, &o1), y = num_val(b, &o2);
        if (o1 || o2) return raise(OverflowError, "int too large to convert to float");
        return float_binop(x, y, op);
    }
    switch (op) {
    case OP_ADD:
        if (la == L_STR && lb == L_STR) return str_concat(a, b);
        if (la == L_LIST && lb == L_LIST) return seq_concat(a, b);
        if (la == L_TUPLE && lb == L_TUPLE) return seq_concat(a, b);
        if ((la == L_BYTES || la == L_BYTEARRAY) && (lb == L_BYTES || lb == L_BYTEARRAY)) return bytes_concat(a, b);
        break;
    case OP_MUL:
        if ((la == L_STR || la == L_LIST || la == L_TUPLE || la == L_BYTES || la == L_BYTEARRAY) && ib) return seq_repeat(a, b);
        if ((lb == L_STR || lb == L_LIST || lb == L_TUPLE || lb == L_BYTES || lb == L_BYTEARRAY) && ia) return seq_repeat(b, a);
        break;
    case OP_MOD:
        if (la == L_STR) return str_mod(a, b);
        if (la == L_BYTES) {
            Obj *s = str_mod(new_str((char *)((BytesObj *)a)->s, ((BytesObj *)a)->len), b);
            if (!s) return NULL;
            return new_bytes(S(s)->s, S(s)->len);
        }
        break;
    case OP_SUB: case OP_AND: case OP_OR: case OP_XOR:
        if ((la == L_SETOBJ || la == L_FROZENSET) && (lb == L_SETOBJ || lb == L_FROZENSET)) return set_binop(a, b, op, 0);
        if (la == L_DICTVIEW && ((DictViewObj *)a)->kind != 1) {
            Obj *sa = new_set(0), *l = list_from_iter(a);
            for (int64_t i = 0; i < L(l)->n; i++) set_add(sa, L(l)->items[i]);
            Obj *sb = new_set(0), *lb2 = list_from_iter(b);
            if (!lb2) return NULL;
            for (int64_t i = 0; i < L(lb2)->n; i++) set_add(sb, L(lb2)->items[i]);
            return set_binop(sa, sb, op, 0);
        }
        if (op == OP_OR && la == L_DICT && lb == L_DICT) {
            Obj *d = dict_copy(a);
            if (dict_update(d, b)) return NULL;
            return d;
        }
        break;
    }
    return NotImpl;
}

static Obj *binop_error(Obj *a, Obj *b, int op) {
    if (op == OP_ADD && IS(a, str))
        return raise(TypeError, "can only concatenate str (not \"%s\") to str", type_name(b));
    if (op == OP_ADD && (IS(a, list) || IS(a, tuple)) && LAYOUT(b) != L_INSTANCE)
        return raise(TypeError, "can only concatenate %s (not \"%s\") to %s", type_name(a), type_name(b), type_name(a));
    if (op == OP_MUL && (IS(a, str) || IS(a, list) || IS(a, tuple)) && !is_user(b))
        return raise(TypeError, "can't multiply sequence by non-int of type '%s'", type_name(b));
    if (op == OP_MUL && (IS(b, str) || IS(b, list) || IS(b, tuple)) && !is_user(a))
        return raise(TypeError, "can't multiply sequence by non-int of type '%s'", type_name(a));
    return raise(TypeError, "unsupported operand type(s) for %s: '%s' and '%s'", op_syms[op], type_name(a), type_name(b));
}

Obj *binop(Obj *a, Obj *b, int op) {
    if (!is_user(a) && !is_user(b)) {
        Obj *r = builtin_binop(a, b, op);
        if (r != NotImpl) return r;
        return binop_error(a, b, op);
    }
    int tried_b = 0;
    if (is_user(b) && TYPE(a) != TYPE(b) && is_subtype(TYPE(b), TYPE(a))) {
        tried_b = 1;
        int found;
        Obj *r = call_special(b, *op_names[op][1], 1, &a, &found);
        if (found) {
            if (!r) return NULL;
            if (r != NotImpl) return r;
        }
    }
    if (is_user(a)) {
        int found;
        Obj *r = call_special(a, *op_names[op][0], 1, &b, &found);
        if (found) {
            if (!r) return NULL;
            if (r != NotImpl) return r;
        }
    }
    if (!is_user(a) || is_ext(a)) {
        Obj *r = builtin_binop(a, b, op);
        if (r != NotImpl) return r;
    }
    if (is_user(b) && !tried_b && TYPE(a) != TYPE(b)) {
        int found;
        Obj *r = call_special(b, *op_names[op][1], 1, &a, &found);
        if (found) {
            if (!r) return NULL;
            if (r != NotImpl) return r;
        }
    }
    return binop_error(a, b, op);
}

extern int list_extend(Obj *l, Obj *it);

Obj *inplace_op(Obj *a, Obj *b, int op) {
    if (is_ext(a)) {
        int found;
        Obj *r = call_special(a, *op_names[op][2], 1, &b, &found);
        if (found) {
            if (!r) return NULL;
            if (r != NotImpl) return r;
        }
        if (sub_lookup(TYPE(a), *op_names[op][0])) return binop(a, b, op);
    }
    switch (LAYOUT(a)) {
    case L_LIST:
        if (op == OP_ADD) {
            if (list_extend(a, b)) return NULL;
            return a;
        }
        if (op == OP_MUL && is_int(b)) {
            Obj *r = seq_repeat(a, b);
            if (!r) return NULL;
            ListObj *l = L(a);
            free(l->items);
            l->items = L(r)->items;
            l->n = L(r)->n;
            l->cap = L(r)->cap;
            L(r)->items = xmalloc(sizeof(Obj *));
            L(r)->n = 0;
            L(r)->cap = 1;
            return a;
        }
        break;
    case L_SETOBJ:
        if ((op == OP_OR || op == OP_AND || op == OP_SUB || op == OP_XOR) && (IS(b, set) || IS(b, frozenset)))
            return set_binop(a, b, op, 1);
        break;
    case L_DICT:
        if (op == OP_OR) {
            if (dict_update(a, b)) return NULL;
            return a;
        }
        break;
    case L_INSTANCE: {
        int found;
        Obj *r = call_special(a, *op_names[op][2], 1, &b, &found);
        if (found) {
            if (!r) return NULL;
            if (r != NotImpl) return r;
        }
        break;
    }
    }
    return binop(a, b, op);
}

Obj *unaryop(Obj *a, int op) {
    if (op != U_NOT && is_ext(a)) {
        int found;
        Obj *r = call_special(a, op == U_NEG ? N(__neg__) : op == U_POS ? N(__pos__) : N(__invert__), 0, NULL, &found);
        if (found) return r;
    }
    if (op == U_NOT) {
        int t = truthy(a);
        if (t < 0) return NULL;
        return py_bool(!t);
    }
    switch (LAYOUT(a)) {
    case L_INT: case L_BOOL: {
        Obj *v = IS(a, bool) ? new_int(a == True) : a;
        if (op == U_NEG) return int_neg(v);
        if (op == U_POS) return v;
        return int_invert(v);
    }
    case L_FLOAT:
        if (op == U_NEG) return new_float(-((FloatObj *)a)->v);
        if (op == U_POS) return a;
        break;
    case L_INSTANCE: {
        Obj *name = op == U_NEG ? N(__neg__) : op == U_POS ? N(__pos__) : N(__invert__);
        int found;
        Obj *r = call_special(a, name, 0, NULL, &found);
        if (found) return r;
        break;
    }
    }
    return raise(TypeError, "bad operand type for unary %s: '%s'", op == U_NEG ? "-" : op == U_POS ? "+" : "~", type_name(a));
}

// --- indexes ---

int64_t index_of(Obj *o, int *err) {
    if (IS(o, bool)) return o == True;
    if (IS(o, int)) {
        if (I(o)->big) {
            *err = 1;
            raise(IndexError, "cannot fit 'int' into an index-sized integer");
            return -1;
        }
        return I(o)->v;
    }
    if (is_user(o)) {
        int found;
        Obj *r = call_special(o, N(__index__), 0, NULL, &found);
        if (found) {
            if (!r) {
                *err = 1;
                return -1;
            }
            return index_of(r, err);
        }
    }
    *err = 1;
    raise(TypeError, "'%s' object cannot be interpreted as an integer", type_name(o));
    return -1;
}

int slice_indices(Obj *o, int64_t len, int64_t *start, int64_t *stop, int64_t *step) {
    SliceObj *s = (SliceObj *)o;
    int err = 0;
    *step = s->step == None ? 1 : index_of(s->step, &err);
    if (err) return -1;
    if (*step == 0) return raise_i(ValueError, "slice step cannot be zero");
    int64_t lo = *step < 0 ? -1 : 0, hi = *step < 0 ? len - 1 : len;
    if (s->start == None) *start = *step < 0 ? hi : lo;
    else {
        *start = index_of(s->start, &err);
        if (err) return -1;
        if (*start < 0) {
            *start += len;
            if (*start < lo) *start = lo;
        } else if (*start > hi) *start = hi;
    }
    if (s->stop == None) *stop = *step < 0 ? lo : hi;
    else {
        *stop = index_of(s->stop, &err);
        if (err) return -1;
        if (*stop < 0) {
            *stop += len;
            if (*stop < lo) *stop = lo;
        } else if (*stop > hi) *stop = hi;
    }
    return 0;
}

extern Obj *builtin_getitem(Obj *o, Obj *k);
extern int builtin_setitem(Obj *o, Obj *k, Obj *v);
extern int builtin_delitem(Obj *o, Obj *k);

Obj *getitem(Obj *o, Obj *k) {
    if (is_user(o)) {
        int found;
        Obj *r = call_special(o, N(__getitem__), 1, &k, &found);
        if (found) return r;
        if (!is_ext(o)) return raise(TypeError, "'%s' object is not subscriptable", type_name(o));
        if (IS(o, dict)) {
            // a dict subclass's __missing__
            Obj *v = dict_get(o, k);
            if (v || vm.exc) return v;
            Obj *mf = sub_lookup(TYPE(o), N(__missing__));
            if (mf) return call_special(o, N(__missing__), 1, &k, NULL);
        }
    }
    if (is_type(o)) {
        // list[int] and the like: a generic alias, which here is the class itself
        Obj *cg = type_lookup(TY(o), N(__class_getitem__));
        if (cg) {
            Obj *b = IS(cg, classmethod) ? new_method(((WrapObj *)cg)->f, o) : cg;
            if (IS(cg, func)) b = new_method(cg, o);
            return call1(b, k);
        }
        return o;
    }
    return builtin_getitem(o, k);
}

int setitem(Obj *o, Obj *k, Obj *v) {
    if (is_user(o)) {
        int found;
        Obj *args[2] = {k, v};
        Obj *r = call_special(o, N(__setitem__), 2, args, &found);
        if (found) return r ? 0 : -1;
        if (!is_ext(o)) return raise_i(TypeError, "'%s' object does not support item assignment", type_name(o));
    }
    return builtin_setitem(o, k, v);
}

int delitem(Obj *o, Obj *k) {
    if (is_user(o)) {
        int found;
        Obj *r = call_special(o, N(__delitem__), 1, &k, &found);
        if (found) return r ? 0 : -1;
        if (!is_ext(o)) return raise_i(TypeError, "'%s' object doesn't support item deletion", type_name(o));
    }
    return builtin_delitem(o, k);
}

int64_t length(Obj *o) {
    if (is_ext(o) && sub_lookup(TYPE(o), N(__len__))) {
        Obj *r = call_special(o, N(__len__), 0, NULL, NULL);
        if (!r) return -1;
        int err = 0;
        int64_t n = index_of(r, &err);
        if (err) return -1;
        if (n < 0) return raise_i(ValueError, "__len__() should return >= 0");
        return n;
    }
    switch (LAYOUT(o)) {
    case L_STR: return S(o)->clen;
    case L_BYTES: return ((BytesObj *)o)->len;
    case L_BYTEARRAY: return ((ByteArrayObj *)o)->len;
    case L_TUPLE: return T(o)->n;
    case L_LIST: return L(o)->n;
    case L_DICT: return D(o)->live;
    case L_SETOBJ: case L_FROZENSET: return SET(o)->used;
    case L_DICTVIEW: return D(((DictViewObj *)o)->dict)->live;
    case L_RANGE: {
        RangeObj *r = (RangeObj *)o;
        if (r->step > 0 && r->start < r->stop) return (r->stop - r->start - 1) / r->step + 1;
        if (r->step < 0 && r->start > r->stop) return (r->start - r->stop - 1) / (-r->step) + 1;
        return 0;
    }
    case L_INSTANCE: {
        int found;
        Obj *r = call_special(o, N(__len__), 0, NULL, &found);
        if (found) {
            if (!r) return -1;
            int err = 0;
            int64_t n = index_of(r, &err);
            if (err) return -1;
            if (n < 0) return raise_i(ValueError, "__len__() should return >= 0");
            return n;
        }
        break;
    }
    }
    return raise_i(TypeError, "object of type '%s' has no len()", type_name(o));
}

extern int builtin_contains(Obj *o, Obj *k);   // -2: not a container

int contains(Obj *o, Obj *k) {
    if (is_user(o)) {
        int found;
        Obj *r = call_special(o, N(__contains__), 1, &k, &found);
        if (found) {
            if (!r) return -1;
            return truthy(r);
        }
    }
    if (!is_user(o) || is_ext(o)) {
        int r = builtin_contains(o, k);
        if (r != -2) return r;
    }
    // search by iterating
    Obj *it = iter(o);
    if (!it) {
        if (exc_is(TypeError)) {
            clear_exc();
            return raise_i(TypeError, "argument of type '%s' is not iterable", type_name(o));
        }
        return -1;
    }
    Obj *v;
    while ((v = next(it))) {
        int r = eq(v, k);
        if (r) return r;
    }
    return vm.exc ? -1 : 0;
}

extern Obj *builtin_iter(Obj *o);
extern Obj *iter_next(IterObj *it);

Obj *iter(Obj *o) {
    if (is_user(o)) {
        int found;
        Obj *r = call_special(o, N(__iter__), 0, NULL, &found);
        if (found) {
            if (!r) return NULL;
            if (!is_user(r) && LAYOUT(r) != L_ITER && LAYOUT(r) != L_GEN && LAYOUT(r) != L_FILE)
                return raise(TypeError, "iter() returned non-iterator of type '%s'", type_name(r));
            return r;
        }
        if (!is_ext(o)) {
            if (type_lookup(TYPE(o), N(__getitem__))) return new_iter(IT_SEQ, o);
            return raise(TypeError, "'%s' object is not iterable", type_name(o));
        }
    }
    return builtin_iter(o);
}

Obj *next(Obj *it) {
    switch (LAYOUT(it)) {
    case L_ITER: return iter_next((IterObj *)it);
    case L_GEN: {
        int yielded;
        Obj *r = gen_send((GenObj *)it, None, &yielded);
        if (!r) {
            if (exc_is(StopIteration)) clear_exc();
            return NULL;
        }
        if (!yielded) return NULL;
        return r;
    }
    case L_FILE: {
        Obj *line = call_method(it, "readline", 0, NULL);
        if (!line) return NULL;
        if (!length(line)) return NULL;
        return line;
    }
    default: {
        int found;
        Obj *r = call_special(it, N(__next__), 0, NULL, &found);
        if (!found) return raise(TypeError, "'%s' object is not an iterator", type_name(it));
        if (!r && exc_is(StopIteration)) {
            clear_exc();
            return NULL;
        }
        return r;
    }
    }
}
