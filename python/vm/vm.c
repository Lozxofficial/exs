// The virtual machine: runs a code object's bytecode in a frame.
#include <stdlib.h>
#include <string.h>

#include "names.h"
#include "ops.h"

VM vm;
Obj *source_cache;
static int yielded_flag;   // set when a frame returned because it yielded

extern int class_created(Type *t, Obj *kwargs);

Frame *new_frame(Code *c, Obj *globals, Obj *locals) {
    int n = c->nlocals + c->ncells + c->nfrees + c->stacksize;
    Frame *f = xcalloc(1, sizeof(Frame) + n * sizeof(Obj *));
    f->h.type = &frame_type;
    f->code = c;
    f->globals = globals;
    f->locals = locals;
    f->builtins = vm.builtins;
    f->fast = f->vals;
    f->cells = f->vals + c->nlocals;
    f->stack = f->cells + c->ncells + c->nfrees;
    f->nvals = n;
    return f;
}

void free_frame(Frame *f) { free(f); }

// --- calling a Python function: arguments into the frame's locals ---

static Obj *too_many_positional(FuncObj *fn, int given) {
    Code *c = fn->code;
    int ndef = fn->defaults ? (int)T(fn->defaults)->n : 0;
    if (ndef)
        return raise(TypeError, "%s() takes from %d to %d positional arguments but %d %s given", S(fn->qualname)->s,
                     c->argcount - ndef, c->argcount, given, given == 1 ? "was" : "were");
    return raise(TypeError, "%s() takes %d positional argument%s but %d %s given", S(fn->qualname)->s, c->argcount,
                 c->argcount == 1 ? "" : "s", given, given == 1 ? "was" : "were");
}

static int bind_args(FuncObj *fn, Frame *f, int argc, Obj **argv, Obj *kwnames) {
    Code *c = fn->code;
    Obj **fast = f->fast;
    int npos = c->argcount, nkwonly = c->kwonlycount;
    int nkw = kwnames ? (int)T(kwnames)->n : 0;
    int vi = npos + nkwonly;                       // *args
    int ki = vi + ((c->flags & CO_VARARGS) ? 1 : 0); // **kwargs
    int n = argc < npos ? argc : npos;
    for (int i = 0; i < n; i++) fast[i] = argv[i];
    if (c->flags & CO_VARARGS) {
        int extra = argc > npos ? argc - npos : 0;
        Obj *t = new_tuple(extra);
        for (int i = 0; i < extra; i++) T(t)->items[i] = argv[npos + i];
        fast[vi] = t;
    } else if (argc > npos) {
        too_many_positional(fn, argc);
        return -1;
    }
    Obj *kwdict = NULL;
    if (c->flags & CO_VARKW) {
        kwdict = new_dict();
        fast[ki] = kwdict;
    }
    Obj **names = T(c->varnames)->items;
    for (int k = 0; k < nkw; k++) {
        Obj *name = T(kwnames)->items[k], *v = argv[argc + k];
        int j = -1;
        for (int i = c->posonlycount; i < npos + nkwonly; i++)
            if (names[i] == name || str_eq(names[i], name)) {
                j = i;
                break;
            }
        if (j < 0) {
            if (kwdict) {
                dict_set(kwdict, name, v);
                continue;
            }
            for (int i = 0; i < c->posonlycount; i++)
                if (str_eq(names[i], name))
                    return raise_i(TypeError, "%s() got some positional-only arguments passed as keyword arguments: '%s'",
                                   S(fn->qualname)->s, S(name)->s);
            return raise_i(TypeError, "%s() got an unexpected keyword argument '%s'", S(fn->qualname)->s, S(name)->s);
        }
        if (fast[j]) return raise_i(TypeError, "%s() got multiple values for argument '%s'", S(fn->qualname)->s, S(name)->s);
        fast[j] = v;
    }
    // defaults for what wasn't given
    if (argc < npos) {
        int ndef = fn->defaults ? (int)T(fn->defaults)->n : 0;
        int first_def = npos - ndef;
        Obj *missing = NULL;
        for (int i = argc; i < npos; i++) {
            if (fast[i]) continue;
            if (i >= first_def) fast[i] = T(fn->defaults)->items[i - first_def];
            else {
                if (!missing) missing = new_list(0);
                list_append(missing, names[i]);
            }
        }
        if (missing) {
            Buf b = {0};
            int64_t m = L(missing)->n;
            for (int64_t i = 0; i < m; i++) {
                if (i) buf_adds(&b, m == 2 ? " and " : i == m - 1 ? ", and " : ", ");
                buf_addf(&b, "'%s'", S(L(missing)->items[i])->s);
            }
            Obj *s = buf_str(&b);
            return raise_i(TypeError, "%s() missing %ld required positional argument%s: %s", S(fn->qualname)->s, (long)m,
                           m == 1 ? "" : "s", S(s)->s);
        }
    }
    if (nkwonly) {
        Obj *missing = NULL;
        for (int i = npos; i < npos + nkwonly; i++) {
            if (fast[i]) continue;
            Obj *d = fn->kwdefaults ? dict_get(fn->kwdefaults, names[i]) : NULL;
            if (d) fast[i] = d;
            else {
                if (!missing) missing = new_list(0);
                list_append(missing, names[i]);
            }
        }
        if (missing) {
            Buf b = {0};
            int64_t m = L(missing)->n;
            for (int64_t i = 0; i < m; i++) {
                if (i) buf_adds(&b, m == 2 ? " and " : i == m - 1 ? ", and " : ", ");
                buf_addf(&b, "'%s'", S(L(missing)->items[i])->s);
            }
            Obj *s = buf_str(&b);
            return raise_i(TypeError, "%s() missing %ld required keyword-only argument%s: %s", S(fn->qualname)->s,
                           (long)m, m == 1 ? "" : "s", S(s)->s);
        }
    }
    return 0;
}

static void setup_cells(FuncObj *fn, Frame *f) {
    Code *c = fn->code;
    for (int i = 0; i < c->ncells; i++) {
        int a = c->cell2arg[i];
        f->cells[i] = new_cell(a >= 0 ? f->fast[a] : NULL);
    }
    for (int i = 0; i < c->nfrees; i++) f->cells[c->ncells + i] = T(fn->closure)->items[i];
}

Obj *call_function(Obj *func, int argc, Obj **argv, Obj *kwnames, Obj *locals) {
    FuncObj *fn = F(func);
    Code *c = fn->code;
    Frame *f = new_frame(c, fn->globals, locals);
    if (bind_args(fn, f, argc, argv, kwnames)) {
        free_frame(f);
        return NULL;
    }
    // the frame isn't on the frame list yet: keep its locals alive through the cells
    vm.frame ? (void)0 : (void)0;
    f->back = vm.frame;
    vm.frame = f;
    if (c->ncells || c->nfrees) setup_cells(fn, f);
    vm.frame = f->back;
    if (c->flags & CO_GENERATOR) {
        GenObj *g = gc_alloc(&gen_type, sizeof(GenObj));
        g->frame = f;
        g->name = fn->name;
        f->gen = g;
        return (Obj *)g;
    }
    Obj *r = eval_frame(f);
    free_frame(f);
    return r;
}

// --- generators ---

static Obj *run(Frame *f, int throwing);

Obj *gen_send(GenObj *g, Obj *v, int *yielded) {
    *yielded = 0;
    if (g->running) return raise(ValueError, "generator already executing");
    if (g->done || !g->frame) return None;
    Frame *f = g->frame;
    if (f->ip == 0) {
        if (v != None) return raise(TypeError, "can't send non-None value to a just-started generator");
    } else {
        f->stack[f->sp++] = v;
    }
    g->running = 1;
    Obj *r = run(f, 0);
    g->running = 0;
    if (r && yielded_flag) {
        yielded_flag = 0;
        *yielded = 1;
        return r;
    }
    yielded_flag = 0;
    g->done = 1;
    g->frame = NULL;
    free_frame(f);
    if (!r && exc_is(StopIteration)) {
        Obj *cause = vm.exc;
        Obj *e = new_exception(RuntimeError, new_strz("generator raised StopIteration"));
        dict_set_str(((InstanceObj *)e)->dict, "__cause__", cause);
        return raise_obj(e);
    }
    return r;
}

Obj *gen_throw(GenObj *g, Obj *exc, int *yielded) {
    *yielded = 0;
    if (g->running) return raise(ValueError, "generator already executing");
    if (g->done || !g->frame) return raise_obj(exc);
    Frame *f = g->frame;
    if (f->ip == 0) {
        g->done = 1;
        g->frame = NULL;
        free_frame(f);
        return raise_obj(exc);
    }
    g->running = 1;
    vm.exc = exc;
    vm.tb_fresh = 1;
    Obj *r = run(f, 1);
    g->running = 0;
    if (r && yielded_flag) {
        yielded_flag = 0;
        *yielded = 1;
        return r;
    }
    yielded_flag = 0;
    g->done = 1;
    g->frame = NULL;
    free_frame(f);
    if (!r && exc_is(StopIteration) && vm.exc != exc) {
        Obj *e = new_exception(RuntimeError, new_strz("generator raised StopIteration"));
        return raise_obj(e);
    }
    return r;
}

// --- helpers for the instructions ---

static Obj *load_global(Frame *f, Obj *name) {
    Obj *v = dict_get(f->globals, name);
    if (v) return v;
    if (vm.exc) return NULL;
    v = dict_get(f->builtins, name);
    if (v) return v;
    if (vm.exc) return NULL;
    return raise(NameError, "name '%s' is not defined", S(name)->s);
}

static Obj *make_function(Frame *f, int flags, Code *code, Obj *qualname, Obj *closure, Obj *kwdefaults, Obj *defaults) {
    FuncObj *fn = gc_alloc(&func_type, sizeof(FuncObj));
    fn->code = code;
    fn->globals = f->globals;
    fn->defaults = defaults;
    fn->kwdefaults = kwdefaults;
    fn->closure = closure;
    fn->name = code->name;
    fn->qualname = qualname;
    fn->module = dict_get(f->globals, N(__name__));
    if (vm.exc) clear_exc();
    if (L(code->consts)->n && IS(L(code->consts)->items[0], str) && (code->flags & CO_NESTED) &&
        !(code->flags & CO_COMPREHENSION))
        fn->doc = L(code->consts)->items[0];
    (void)flags;
    return (Obj *)fn;
}

static int unpack(Frame *f, Obj *seq, int n) {
    Obj **items;
    int64_t len;
    Obj *l = NULL;
    if (IS(seq, tuple)) {
        items = T(seq)->items;
        len = T(seq)->n;
    } else if (IS(seq, list)) {
        items = L(seq)->items;
        len = L(seq)->n;
    } else {
        Obj *it = iter(seq);
        if (!it) {
            if (exc_is(TypeError)) {
                clear_exc();
                return raise_i(TypeError, "cannot unpack non-iterable %s object", type_name(seq));
            }
            return -1;
        }
        l = new_list(0);
        Obj *v;
        while ((v = next(it))) {
            list_append(l, v);
            if (L(l)->n > n) break;
        }
        if (vm.exc) return -1;
        items = L(l)->items;
        len = L(l)->n;
    }
    if (len < n) return raise_i(ValueError, "not enough values to unpack (expected %d, got %ld)", n, (long)len);
    if (len > n) {
        if (l) return raise_i(ValueError, "too many values to unpack (expected %d)", n);
        return raise_i(ValueError, "too many values to unpack (expected %d, got %ld)", n, (long)len);
    }
    for (int i = n - 1; i >= 0; i--) f->stack[f->sp++] = items[i];
    return 0;
}

static int unpack_ex(Frame *f, Obj *seq, int before, int after) {
    Obj *l = list_from_iter(seq);
    if (!l) {
        if (exc_is(TypeError)) {
            clear_exc();
            return raise_i(TypeError, "cannot unpack non-iterable %s object", type_name(seq));
        }
        return -1;
    }
    int64_t len = L(l)->n;
    if (len < before + after)
        return raise_i(ValueError, "not enough values to unpack (expected at least %d, got %ld)", before + after, (long)len);
    for (int i = 0; i < after; i++) f->stack[f->sp++] = L(l)->items[len - 1 - i];
    Obj *mid = new_list(len - before - after);
    for (int64_t i = 0; i < len - before - after; i++) L(mid)->items[i] = L(l)->items[before + i];
    f->stack[f->sp++] = mid;
    for (int i = before - 1; i >= 0; i--) f->stack[f->sp++] = L(l)->items[i];
    return 0;
}

static Obj *call_ex(Obj *func, Obj *args, Obj *kw) {
    if (!IS(args, tuple)) {
        args = seq_to_tuple(args);
        if (!args) return NULL;
    }
    int argc = (int)T(args)->n;
    if (!kw || !D(kw)->live) return call(func, argc, T(args)->items, NULL);
    int nkw = (int)D(kw)->live;
    Obj **argv = xmalloc((argc + nkw) * sizeof(Obj *));
    memcpy(argv, T(args)->items, argc * sizeof(Obj *));
    Obj *names = new_tuple(nkw);
    int64_t pos = 0, i = 0;
    Obj *k, *v;
    while (dict_next(kw, &pos, &k, &v)) {
        if (!IS(k, str)) {
            free(argv);
            return raise(TypeError, "keywords must be strings");
        }
        T(names)->items[i] = intern_str(k);
        argv[argc + i++] = v;
    }
    Obj *r = call(func, argc, argv, names);
    free(argv);
    return r;
}

static Obj *build_class(Frame *f, Obj *body, Obj *name, Obj *bases, Obj *kw) {
    Obj *meta = kw ? dict_get(kw, N(metaclass)) : NULL;
    if (meta) {
        kw = dict_copy(kw);
        dict_del(kw, N(metaclass));
    } else {
        meta = (Obj *)&type_type;
        // the most derived metaclass of the bases
        for (int64_t i = 0; i < T(bases)->n; i++) {
            Obj *b = T(bases)->items[i];
            Type *bt = TYPE(b);
            if (bt != &type_type && is_subtype(bt, TY(meta))) meta = (Obj *)bt;
        }
    }
    // bases may provide __mro_entries__ (typing.Generic[T] and such): use the class itself
    Obj *ns = new_dict();
    Obj *cell = call_function(body, 0, NULL, NULL, ns);
    if (!cell) return NULL;
    Obj *cls;
    if (meta == (Obj *)&type_type || !is_type(meta)) {
        if (!is_type(meta)) {
            Obj *args[3] = {name, bases, ns};
            cls = call(meta, 3, args, NULL);
            if (!cls) return NULL;
        } else {
            cls = new_type(name, bases, ns);
            if (!cls) return NULL;
            if (class_created(TY(cls), kw)) return NULL;
        }
    } else {
        // a metaclass (a subclass of type)
        Obj *newf = type_lookup(TY(meta), N(__new__));
        Obj *args[4] = {meta, name, bases, ns};
        if (newf && IS(newf, staticmethod)) newf = ((WrapObj *)newf)->f;
        int nkw = kw ? (int)D(kw)->live : 0;
        Obj *knames = NULL;
        Obj **argv = xmalloc((4 + nkw) * sizeof(Obj *));
        memcpy(argv, args, sizeof args);
        if (nkw) {
            knames = new_tuple(nkw);
            int64_t pos = 0, i = 0;
            Obj *k, *v;
            while (dict_next(kw, &pos, &k, &v)) {
                T(knames)->items[i] = k;
                argv[4 + i++] = v;
            }
        }
        if (newf && IS(newf, func)) cls = call(newf, 4, argv, knames);
        else {
            cls = new_type(name, bases, ns);
            if (cls) {
                cls->type = TY(meta);
                if (class_created(TY(cls), NULL)) cls = NULL;
            }
        }
        if (!cls) {
            free(argv);
            return NULL;
        }
        Obj *init = type_lookup(TY(meta), N(__init__));
        if (init && IS(init, func) && isinstance(cls, TY(meta))) {
            argv[0] = cls;
            if (!call(init, 4, argv, knames)) {
                free(argv);
                return NULL;
            }
        }
        free(argv);
    }
    if (IS(cell, cell)) ((CellObj *)cell)->v = cls;
    return cls;
}

static Obj *match_class(Obj *subj, Obj *cls, Obj *names, int npos) {
    if (!is_type(cls)) return raise(TypeError, "called match pattern must be a class");
    if (!isinstance(subj, TY(cls))) return None;
    int64_t nk = T(names)->n;
    Obj *r = new_tuple(npos + nk);
    if (npos) {
        Type *t = TY(cls);
        int self_match = t->builtin && t->layout != L_INSTANCE;
        if (self_match) {
            if (npos > 1) return raise(TypeError, "%s() accepts 1 positional sub-pattern (%d given)", S(t->name)->s, npos);
            T(r)->items[0] = subj;
        } else {
            Obj *ma = type_lookup(t, N(__match_args__));
            if (!ma) return raise(TypeError, "%s() accepts 0 positional sub-patterns (%d given)", S(t->name)->s, npos);
            if (!IS(ma, tuple)) return raise(TypeError, "%s.__match_args__ must be a tuple", S(t->name)->s);
            if (npos > T(ma)->n)
                return raise(TypeError, "%s() accepts %ld positional sub-patterns (%d given)", S(t->name)->s, (long)T(ma)->n, npos);
            for (int i = 0; i < npos; i++) {
                Obj *v = getattr_opt(subj, T(ma)->items[i]);
                if (!v) return vm.exc ? NULL : None;
                T(r)->items[i] = v;
            }
        }
    }
    for (int64_t i = 0; i < nk; i++) {
        Obj *v = getattr_opt(subj, T(names)->items[i]);
        if (!v) return vm.exc ? NULL : None;
        T(r)->items[npos + i] = v;
    }
    return r;
}

static int import_star(Frame *f, Obj *m) {
    Obj *dest = f->locals ? f->locals : f->globals;
    Obj *md = IS(m, module) ? ((ModuleObj *)m)->dict : NULL;
    if (!md) return raise_i(TypeError, "import * from a non-module");
    Obj *all = dict_get(md, N(__all__));
    if (all) {
        Obj *l = list_from_iter(all);
        if (!l) return -1;
        for (int64_t i = 0; i < L(l)->n; i++) {
            Obj *name = L(l)->items[i];
            Obj *v = dict_get(md, name);
            if (!v) return raise_i(AttributeError, "module '%s' has no attribute '%s'", S(((ModuleObj *)m)->name)->s, S(name)->s);
            dict_set(dest, name, v);
        }
        return 0;
    }
    int64_t pos = 0;
    Obj *k, *v;
    Obj *items = new_list(0);
    while (dict_next(md, &pos, &k, &v))
        if (IS(k, str) && S(k)->s[0] != '_') list_append(items, tuple_pack(2, k, v));
    for (int64_t i = 0; i < L(items)->n; i++) dict_set(dest, T(L(items)->items[i])->items[0], T(L(items)->items[i])->items[1]);
    return 0;
}

static void add_traceback(Frame *f) {
    Obj *exc = vm.exc;
    if (!exc || LAYOUT(exc) != L_INSTANCE) return;
    Obj *d = ((InstanceObj *)exc)->dict;
    Obj *tb = dict_get_str(d, "__tb__");
    if (vm.tb_fresh || !tb) {
        tb = new_list(0);
        dict_set_str(d, "__tb__", tb);
        vm.tb_fresh = 0;
    }
    int line = f->ip > 0 ? f->code->lines[f->ip - 1] : f->code->firstline;
    list_append(tb, tuple_pack(3, f->code->filename, new_int(line), f->code->name));
}

// --- the interpreter loop ---

#define PUSH(v) (f->stack[f->sp++] = (v))
#define POP() (f->stack[--f->sp])
#define TOP() (f->stack[f->sp - 1])
#define PEEK(n) (f->stack[f->sp - (n)])
#define SET_TOP(v) (f->stack[f->sp - 1] = (v))
#define NAME(i) (T(c->names)->items[i])

Obj *eval_frame(Frame *f) { return run(f, 0); }

static Obj *run(Frame *f, int throwing) {
    if (vm.depth >= vm.maxdepth) {
        if (throwing) return NULL;
        return raise(RecursionError, "maximum recursion depth exceeded");
    }
    vm.depth++;
    f->back = vm.frame;
    vm.frame = f;
    f->excbase = vm.nexc;
    Code *c = f->code;
    uint32_t *ops = c->ops;
    Obj **fast = f->fast;
    Obj *tb_exc = NULL;
    Obj *retval = NULL;
    if (throwing) goto error;
    for (;;) {
        uint32_t ins = ops[f->ip++];
        int arg = (int)(ins >> 8);
        switch (ins & 0xff) {
        case NOP: break;
        case POP_TOP: f->sp--; break;
        case ROT_TWO: {
            Obj *a = TOP();
            SET_TOP(PEEK(2));
            PEEK(2) = a;
            break;
        }
        case ROT_THREE: {
            Obj *a = TOP();
            SET_TOP(PEEK(2));
            PEEK(2) = PEEK(3);
            PEEK(3) = a;
            break;
        }
        case ROT_FOUR: {
            Obj *a = TOP();
            SET_TOP(PEEK(2));
            PEEK(2) = PEEK(3);
            PEEK(3) = PEEK(4);
            PEEK(4) = a;
            break;
        }
        case DUP_TOP: {
            Obj *v = TOP();
            PUSH(v);
            break;
        }
        case DUP_TOP_TWO: {
            Obj *a = PEEK(2), *b = TOP();
            PUSH(a);
            PUSH(b);
            break;
        }
        case LOAD_CONST: PUSH(L(c->consts)->items[arg]); break;
        case LOAD_FAST: {
            Obj *v = fast[arg];
            if (!v) {
                raise(UnboundLocalError, "cannot access local variable '%s' where it is not associated with a value",
                      S(T(c->varnames)->items[arg])->s);
                goto error;
            }
            PUSH(v);
            break;
        }
        case STORE_FAST: fast[arg] = POP(); break;
        case DELETE_FAST:
            if (!fast[arg]) {
                raise(UnboundLocalError, "cannot access local variable '%s' where it is not associated with a value",
                      S(T(c->varnames)->items[arg])->s);
                goto error;
            }
            fast[arg] = NULL;
            break;
        case LOAD_DEREF: {
            Obj *v = ((CellObj *)f->cells[arg])->v;
            if (!v) {
                Obj *name = arg < c->ncells ? T(c->cellvars)->items[arg] : T(c->freevars)->items[arg - c->ncells];
                if (arg < c->ncells)
                    raise(UnboundLocalError, "cannot access local variable '%s' where it is not associated with a value", S(name)->s);
                else
                    raise(NameError, "cannot access free variable '%s' where it is not associated with a value in enclosing scope", S(name)->s);
                goto error;
            }
            PUSH(v);
            break;
        }
        case STORE_DEREF: ((CellObj *)f->cells[arg])->v = POP(); break;
        case DELETE_DEREF: ((CellObj *)f->cells[arg])->v = NULL; break;
        case LOAD_CLASSDEREF: {
            Obj *name = arg < c->ncells ? T(c->cellvars)->items[arg] : T(c->freevars)->items[arg - c->ncells];
            Obj *v = f->locals ? dict_get(f->locals, name) : NULL;
            if (!v) v = ((CellObj *)f->cells[arg])->v;
            if (!v) {
                raise(NameError, "name '%s' is not defined", S(name)->s);
                goto error;
            }
            PUSH(v);
            break;
        }
        case LOAD_CLOSURE: PUSH(f->cells[arg]); break;
        case LOAD_GLOBAL: {
            Obj *v = load_global(f, NAME(arg));
            if (!v) goto error;
            PUSH(v);
            break;
        }
        case LOAD_BUILTIN: {
            Obj *v = dict_get(vm.builtins, NAME(arg));
            if (!v) {
                raise(NameError, "name '%s' is not defined", S(NAME(arg))->s);
                goto error;
            }
            PUSH(v);
            break;
        }
        case STORE_GLOBAL:
            if (dict_set(f->globals, NAME(arg), TOP())) goto error;
            f->sp--;
            break;
        case DELETE_GLOBAL: {
            int r = dict_del(f->globals, NAME(arg));
            if (r < 0) goto error;
            if (r) {
                raise(NameError, "name '%s' is not defined", S(NAME(arg))->s);
                goto error;
            }
            break;
        }
        case LOAD_NAME: {
            Obj *name = NAME(arg);
            Obj *v = f->locals ? dict_get(f->locals, name) : NULL;
            if (!v && !vm.exc) v = load_global(f, name);
            if (!v) goto error;
            PUSH(v);
            break;
        }
        case STORE_NAME:
            if (dict_set(f->locals ? f->locals : f->globals, NAME(arg), TOP())) goto error;
            f->sp--;
            break;
        case DELETE_NAME: {
            int r = dict_del(f->locals ? f->locals : f->globals, NAME(arg));
            if (r < 0) goto error;
            if (r) {
                raise(NameError, "name '%s' is not defined", S(NAME(arg))->s);
                goto error;
            }
            break;
        }
        case LOAD_ATTR: {
            Obj *v = getattr(TOP(), NAME(arg));
            if (!v) goto error;
            SET_TOP(v);
            break;
        }
        case STORE_ATTR: {
            Obj *o = TOP(), *v = PEEK(2);
            if (setattr(o, NAME(arg), v)) goto error;
            f->sp -= 2;
            break;
        }
        case DELETE_ATTR:
            if (delattr(TOP(), NAME(arg))) goto error;
            f->sp--;
            break;
        case LOAD_METHOD: {
            Obj *o = TOP(), *name = NAME(arg);
            Type *t = TYPE(o);
            Obj *d = NULL;
            if (t->layout == L_INSTANCE) {
                d = type_lookup(t, name);
                if (d && IS(d, func) && !dict_get(((InstanceObj *)o)->dict, name)) {
                    SET_TOP(d);
                    PUSH(o);
                    break;
                }
            } else if (t->layout != L_TYPE && t->layout != L_MODULE && t->layout != L_SUPER) {
                d = type_lookup(t, name);
                if (d && IS(d, builtin) && ((BuiltinObj *)d)->method && !((BuiltinObj *)d)->self) {
                    SET_TOP(d);
                    PUSH(o);
                    break;
                }
            }
            Obj *v = getattr(o, name);
            if (!v) goto error;
            SET_TOP(v);
            PUSH(NULL);
            break;
        }
        case CALL_METHOD: {
            Obj *self = PEEK(arg + 1), *func = PEEK(arg + 2);
            Obj *r;
            if (self) r = call(func, arg + 1, &PEEK(arg + 1), NULL);
            else r = call(func, arg, arg ? &PEEK(arg) : NULL, NULL);
            if (!r) goto error;
            f->sp -= arg + 2;
            PUSH(r);
            break;
        }
        case BINARY_SUBSCR: {
            Obj *o = PEEK(2), *k = TOP(), *r;
            if (IS(o, list) && IS(k, int) && !I(k)->big) {
                int64_t i = I(k)->v;
                if (i < 0) i += L(o)->n;
                if (i >= 0 && i < L(o)->n) {
                    f->sp--;
                    SET_TOP(L(o)->items[i]);
                    break;
                }
            }
            r = getitem(o, k);
            if (!r) goto error;
            f->sp--;
            SET_TOP(r);
            break;
        }
        case STORE_SUBSCR: {
            Obj *k = TOP(), *o = PEEK(2), *v = PEEK(3);
            if (IS(o, list) && IS(k, int) && !I(k)->big) {
                int64_t i = I(k)->v;
                if (i < 0) i += L(o)->n;
                if (i >= 0 && i < L(o)->n) {
                    L(o)->items[i] = v;
                    f->sp -= 3;
                    break;
                }
            }
            if (setitem(o, k, v)) goto error;
            f->sp -= 3;
            break;
        }
        case DELETE_SUBSCR:
            if (delitem(PEEK(2), TOP())) goto error;
            f->sp -= 2;
            break;
        case BUILD_SLICE: {
            Obj *step = arg == 3 ? POP() : None;
            Obj *stop = POP();
            SET_TOP(new_slice(TOP(), stop, step));
            break;
        }
        case BINARY_OP: case INPLACE_OP: {
            Obj *a = PEEK(2), *b = TOP(), *r;
            if (IS(a, int) && IS(b, int) && !I(a)->big && !I(b)->big) {
                int64_t x = I(a)->v, y = I(b)->v, z;
                if (arg == OP_ADD && !__builtin_add_overflow(x, y, &z)) {
                    r = new_int(z);
                    goto binop_done;
                }
                if (arg == OP_SUB && !__builtin_sub_overflow(x, y, &z)) {
                    r = new_int(z);
                    goto binop_done;
                }
            }
            if ((ins & 0xff) == INPLACE_OP) r = inplace_op(a, b, arg);
            else r = binop(a, b, arg);
            if (!r) goto error;
        binop_done:
            f->sp--;
            SET_TOP(r);
            break;
        }
        case UNARY_OP: {
            Obj *r = unaryop(TOP(), arg);
            if (!r) goto error;
            SET_TOP(r);
            break;
        }
        case COMPARE_OP: {
            Obj *a = PEEK(2), *b = TOP(), *r;
            switch (arg) {
            case CMP_IS: r = py_bool(a == b); break;
            case CMP_ISNOT: r = py_bool(a != b); break;
            case CMP_IN: case CMP_NOTIN: {
                int t = contains(b, a);
                if (t < 0) goto error;
                r = py_bool(arg == CMP_IN ? t : !t);
                break;
            }
            default:
                if (IS(a, int) && IS(b, int) && !I(a)->big && !I(b)->big) {
                    int64_t x = I(a)->v, y = I(b)->v;
                    int t = arg == CMP_LT ? x < y : arg == CMP_LE ? x <= y : arg == CMP_EQ ? x == y
                          : arg == CMP_NE ? x != y : arg == CMP_GT ? x > y : x >= y;
                    r = py_bool(t);
                    break;
                }
                r = richcompare(a, b, arg);
                if (!r) goto error;
            }
            f->sp--;
            SET_TOP(r);
            break;
        }
        case JUMP: f->ip = arg; break;
        case POP_JUMP_IF_FALSE: case POP_JUMP_IF_TRUE: {
            Obj *v = TOP();
            int t = v == True ? 1 : v == False ? 0 : truthy(v);
            if (t < 0) goto error;
            f->sp--;
            if (t == ((ins & 0xff) == POP_JUMP_IF_TRUE)) f->ip = arg;
            break;
        }
        case JUMP_IF_FALSE_OR_POP: case JUMP_IF_TRUE_OR_POP: {
            Obj *v = TOP();
            int t = v == True ? 1 : v == False ? 0 : truthy(v);
            if (t < 0) goto error;
            if (t == ((ins & 0xff) == JUMP_IF_TRUE_OR_POP)) f->ip = arg;
            else f->sp--;
            break;
        }
        case GET_ITER: {
            Obj *it = iter(TOP());
            if (!it) goto error;
            SET_TOP(it);
            break;
        }
        case FOR_ITER: {
            Obj *it = TOP(), *v;
            if (IS(it, iter)) {
                IterObj *i = (IterObj *)it;
                if (i->kind == IT_RANGE) {
                    if (i->n > 0) {
                        i->n--;
                        i->i += i->step;
                        PUSH(new_int(i->i - i->step));
                        break;
                    }
                    f->sp--;
                    f->ip = arg;
                    break;
                }
                if (i->kind == IT_LIST && i->src) {
                    if (i->i < L(i->src)->n) {
                        PUSH(L(i->src)->items[i->i++]);
                        break;
                    }
                    i->src = NULL;
                    f->sp--;
                    f->ip = arg;
                    break;
                }
            }
            v = next(it);
            if (v) {
                PUSH(v);
                break;
            }
            if (vm.exc) goto error;
            f->sp--;
            f->ip = arg;
            break;
        }
        case BUILD_TUPLE: {
            Obj *t = new_tuple(arg);
            for (int i = 0; i < arg; i++) T(t)->items[i] = f->stack[f->sp - arg + i];
            f->sp -= arg;
            PUSH(t);
            break;
        }
        case BUILD_LIST: {
            Obj *l = new_list(arg);
            for (int i = 0; i < arg; i++) L(l)->items[i] = f->stack[f->sp - arg + i];
            f->sp -= arg;
            PUSH(l);
            break;
        }
        case BUILD_SET: {
            Obj *s = new_set(0);
            for (int i = 0; i < arg; i++)
                if (set_add(s, f->stack[f->sp - arg + i])) goto error;
            f->sp -= arg;
            PUSH(s);
            break;
        }
        case BUILD_MAP: {
            Obj *d = new_dict();
            for (int i = 0; i < arg; i++)
                if (dict_set(d, f->stack[f->sp - 2 * arg + 2 * i], f->stack[f->sp - 2 * arg + 2 * i + 1])) goto error;
            f->sp -= 2 * arg;
            PUSH(d);
            break;
        }
        case LIST_APPEND: {
            Obj *v = POP();
            list_append(PEEK(arg), v);
            break;
        }
        case SET_ADD: {
            Obj *v = TOP();
            if (set_add(PEEK(arg + 1), v)) goto error;
            f->sp--;
            break;
        }
        case MAP_ADD: {
            Obj *v = TOP(), *k = PEEK(2);
            if (dict_set(PEEK(arg + 2), k, v)) goto error;
            f->sp -= 2;
            break;
        }
        case LIST_EXTEND: {
            Obj *it = TOP();
            extern int list_extend(Obj *, Obj *);
            if (list_extend(PEEK(arg + 1), it)) {
                if (exc_is(TypeError) && !IS(it, iter) && LAYOUT(it) != L_INSTANCE) {
                    clear_exc();
                    raise(TypeError, "Value after * must be an iterable, not %s", type_name(it));
                }
                goto error;
            }
            f->sp--;
            break;
        }
        case SET_UPDATE: {
            Obj *l = list_from_iter(TOP());
            if (!l) goto error;
            for (int64_t i = 0; i < L(l)->n; i++)
                if (set_add(PEEK(arg + 1), L(l)->items[i])) goto error;
            f->sp--;
            break;
        }
        case DICT_UPDATE: {
            Obj *o = TOP();
            if (dict_update(PEEK(arg + 1), o)) {
                if (exc_is(TypeError) || exc_is(AttributeError)) {
                    clear_exc();
                    raise(TypeError, "'%s' object is not a mapping", type_name(o));
                }
                goto error;
            }
            f->sp--;
            break;
        }
        case DICT_MERGE: {
            Obj *o = TOP(), *d = PEEK(arg + 1);
            Obj *src = o;
            if (!IS(o, dict)) {
                src = new_dict();
                if (dict_update(src, o)) {
                    clear_exc();
                    raise(TypeError, "argument after ** must be a mapping, not %s", type_name(o));
                    goto error;
                }
            }
            int64_t pos = 0;
            Obj *k, *v;
            while (dict_next(src, &pos, &k, &v)) {
                if (dict_get(d, k)) {
                    Obj *fn = f->sp >= arg + 3 ? PEEK(arg + 3) : NULL;
                    const char *ks = IS(k, str) ? S(k)->s : "?";
                    if (fn && IS(fn, method)) fn = ((MethodObj *)fn)->func;
                    if (fn && IS(fn, func))
                        raise(TypeError, "%s%s%s() got multiple values for keyword argument '%s'",
                              F(fn)->module && IS(F(fn)->module, str) ? S(F(fn)->module)->s : "",
                              F(fn)->module && IS(F(fn)->module, str) ? "." : "", S(F(fn)->qualname)->s, ks);
                    else if (fn && IS(fn, builtin))
                        raise(TypeError, "%s() got multiple values for keyword argument '%s'", ((BuiltinObj *)fn)->name, ks);
                    else raise(TypeError, "got multiple values for keyword argument '%s'", ks);
                    goto error;
                }
                dict_set(d, k, v);
            }
            f->sp--;
            break;
        }
        case LIST_TO_TUPLE: SET_TOP(tuple_from_list(TOP())); break;
        case UNPACK_SEQUENCE: {
            Obj *seq = TOP();
            f->sp--;
            if (unpack(f, seq, arg)) {
                PUSH(seq);
                goto error;
            }
            break;
        }
        case UNPACK_EX: {
            Obj *seq = TOP();
            f->sp--;
            if (unpack_ex(f, seq, arg & 0xff, arg >> 8)) goto error;
            break;
        }
        case CALL: {
            Obj *func = PEEK(arg + 1), *r;
            if (IS(func, func)) {
                r = call_function(func, arg, &PEEK(arg), NULL, NULL);
            } else r = call(func, arg, arg ? &PEEK(arg) : NULL, NULL);
            if (!r) goto error;
            f->sp -= arg + 1;
            PUSH(r);
            break;
        }
        case CALL_KW: {
            Obj *names = TOP();
            int nkw = (int)T(names)->n;
            Obj *func = PEEK(arg + 2);
            Obj *r = call(func, arg - nkw, &PEEK(arg + 1), names);
            if (!r) goto error;
            f->sp -= arg + 2;
            PUSH(r);
            break;
        }
        case CALL_EX: {
            Obj *kw = (arg & 1) ? TOP() : NULL;
            Obj *args = PEEK((arg & 1) + 1), *func = PEEK((arg & 1) + 2);
            Obj *r = call_ex(func, args, kw);
            if (!r) goto error;
            f->sp -= 2 + (arg & 1);
            PUSH(r);
            break;
        }
        case MAKE_FUNCTION: {
            Obj *qualname = POP();
            Code *code = (Code *)POP();
            Obj *closure = (arg & MF_CLOSURE) ? POP() : NULL;
            Obj *ann = (arg & MF_ANNOTATIONS) ? POP() : NULL;
            Obj *kwdefaults = (arg & MF_KWDEFAULTS) ? POP() : NULL;
            Obj *defaults = (arg & MF_DEFAULTS) ? POP() : NULL;
            Obj *fn = make_function(f, arg, code, qualname, closure, kwdefaults, defaults);
            F(fn)->annotations = ann;
            PUSH(fn);
            break;
        }
        case RETURN_VALUE:
            retval = POP();
            goto done;
        case YIELD_VALUE:
            retval = POP();
            yielded_flag = 1;
            goto suspend;
        case YIELD_FROM: {
            Obj *v = TOP(), *it = PEEK(2), *r;
            int yielded = 0;
            if (IS(it, gen)) {
                r = gen_send((GenObj *)it, v, &yielded);
                if (!r) goto error;
            } else if (v == None) {
                r = next(it);
                if (r) yielded = 1;
                else if (vm.exc) goto error;
                else r = None;
            } else {
                r = call_method(it, "send", 1, &v);
                if (r) yielded = 1;
                else if (exc_is(StopIteration)) {
                    Obj *e = vm.exc;
                    clear_exc();
                    Obj *a = exc_args(e);
                    r = T(a)->n ? T(a)->items[0] : None;
                } else goto error;
            }
            f->sp--;
            if (yielded) {
                // the value sent next lands on the stack and this instruction runs again
                f->ip--;
                retval = r;
                yielded_flag = 1;
                goto suspend;
            }
            SET_TOP(r);
            break;
        }
        case GET_YIELD_FROM_ITER:
            if (!IS(TOP(), gen)) {
                Obj *it = iter(TOP());
                if (!it) goto error;
                SET_TOP(it);
            }
            break;
        case SETUP_TRY:
            if (f->nblocks >= MAX_BLOCKS) {
                raise(SystemError, "too many nested blocks");
                goto error;
            }
            f->blocks[f->nblocks++] = (Block){arg, f->sp, vm.nexc - f->excbase};
            break;
        case SETUP_WITH: {
            Obj *mgr = TOP();
            Obj *enter = getattr_opt(mgr, N(__enter__));
            Obj *exitf = enter ? getattr_opt(mgr, N(__exit__)) : NULL;
            if (!enter || !exitf) {
                if (!vm.exc)
                    raise(TypeError, "'%s' object does not support the context manager protocol", type_name(mgr));
                goto error;
            }
            SET_TOP(exitf);
            Obj *r = call0(enter);
            if (!r) goto error;
            if (f->nblocks >= MAX_BLOCKS) {
                raise(SystemError, "too many nested blocks");
                goto error;
            }
            f->blocks[f->nblocks++] = (Block){arg, f->sp, vm.nexc - f->excbase};
            PUSH(r);
            break;
        }
        case POP_BLOCK: f->nblocks--; break;
        case POP_EXCEPT:
            if (vm.nexc > f->excbase) vm.nexc--;
            break;
        case RAISE: {
            if (arg == 0) {
                if (!vm.nexc) {
                    raise(RuntimeError, "No active exception to reraise");
                    goto error;
                }
                vm.exc = vm.excstack[vm.nexc - 1];
                vm.tb_fresh = 0;
                goto error;
            }
            Obj *cause = arg == 2 ? POP() : NULL;
            Obj *exc = POP();
            if (is_type(exc)) {
                if (!is_subtype(TY(exc), BaseException)) {
                    raise(TypeError, "exceptions must derive from BaseException");
                    goto error;
                }
                exc = call0(exc);
                if (!exc) goto error;
            }
            if (!isinstance(exc, BaseException)) {
                raise(TypeError, "exceptions must derive from BaseException");
                goto error;
            }
            Obj *d = ((InstanceObj *)exc)->dict;
            if (cause) {
                if (is_type(cause)) {
                    cause = call0(cause);
                    if (!cause) goto error;
                }
                if (cause != None && !isinstance(cause, BaseException)) {
                    raise(TypeError, "exception causes must derive from BaseException");
                    goto error;
                }
                dict_set_str(d, "__cause__", cause);
                dict_set_str(d, "__suppress_context__", True);
            }
            if (vm.nexc && vm.excstack[vm.nexc - 1] != exc) dict_set_str(d, "__context__", vm.excstack[vm.nexc - 1]);
            raise_obj(exc);
            goto error;
        }
        case RERAISE:
            vm.exc = POP();
            vm.tb_fresh = 0;
            tb_exc = vm.exc;   // this frame is already in its traceback
            goto error;
        case JUMP_IF_NOT_EXC_MATCH: {
            Obj *t = TOP(), *exc = PEEK(2);
            int ok = is_type(t) && is_subtype(TY(t), BaseException);
            if (IS(t, tuple)) {
                ok = 1;
                for (int64_t i = 0; i < T(t)->n; i++)
                    if (!is_type(T(t)->items[i]) || !is_subtype(TY(T(t)->items[i]), BaseException)) ok = 0;
            }
            if (!ok) {
                raise(TypeError, "catching classes that do not inherit from BaseException is not allowed");
                goto error;
            }
            f->sp--;
            if (!exc_matches(exc, t)) f->ip = arg;
            break;
        }
        case WITH_EXCEPT: {
            Obj *exc = TOP(), *exitf = PEEK(2);
            Obj *args[3] = {(Obj *)TYPE(exc), exc, None};
            Obj *r = call(exitf, 3, args, NULL);
            if (!r) goto error;
            int t = truthy(r);
            if (t < 0) goto error;
            f->sp -= 2;
            if (vm.nexc > f->excbase) vm.nexc--;
            if (!t) {
                vm.exc = exc;
                vm.tb_fresh = 0;
                tb_exc = exc;
                goto error;
            }
            break;
        }
        case IMPORT_NAME: {
            Obj *fromlist = TOP(), *level = PEEK(2);
            Obj *m = import_module(NAME(arg), f->globals, fromlist, (int)I(level)->v);
            if (!m) goto error;
            f->sp--;
            SET_TOP(m);
            break;
        }
        case IMPORT_FROM: {
            Obj *m = TOP(), *name = NAME(arg);
            Obj *v = getattr_opt(m, name);
            if (!v && !vm.exc && IS(m, module)) {
                // a submodule not imported yet
                Obj *full = new_strf("%s.%s", S(((ModuleObj *)m)->name)->s, S(name)->s);
                v = import_module(full, f->globals, tuple_pack(1, name), 0);
                if (!v) {
                    if (exc_is(ModuleNotFoundError)) {
                        clear_exc();
                        Obj *file = dict_get(((ModuleObj *)m)->dict, N(__file__));
                        if (file && IS(file, str))
                            raise(ImportError, "cannot import name '%s' from '%s' (%s)", S(name)->s,
                                  S(((ModuleObj *)m)->name)->s, S(file)->s);
                        else
                            raise(ImportError, "cannot import name '%s' from '%s' (unknown location)", S(name)->s,
                                  S(((ModuleObj *)m)->name)->s);
                    }
                    goto error;
                }
            }
            if (!v) goto error;
            PUSH(v);
            break;
        }
        case IMPORT_STAR:
            if (import_star(f, TOP())) goto error;
            f->sp--;
            break;
        case BUILD_CLASS: {
            Obj *kw = TOP(), *bases = PEEK(2), *name = PEEK(3), *body = PEEK(4);
            Obj *cls = build_class(f, body, name, bases, kw);
            if (!cls) goto error;
            f->sp -= 4;
            PUSH(cls);
            break;
        }
        case FORMAT_VALUE: {
            Obj *spec = (arg & 4) ? TOP() : NULL;
            Obj *v = PEEK((arg & 4) ? 2 : 1);
            int conv = arg & 3;
            if (conv == 1) v = str(v);
            else if (conv == 2 || conv == 3) v = repr(v);
            if (!v) goto error;
            Obj *r = (!spec && IS(v, str)) ? v : format_obj(v, spec ? spec : intern(""));
            if (!r) goto error;
            if (spec) f->sp--;
            SET_TOP(r);
            break;
        }
        case BUILD_STRING: {
            int64_t total = 0;
            for (int i = 0; i < arg; i++) total += S(f->stack[f->sp - arg + i])->len;
            StrObj *s = gc_alloc(&str_type, sizeof(StrObj) + total + 1);
            int64_t pos = 0, cl = 0;
            for (int i = 0; i < arg; i++) {
                StrObj *p = S(f->stack[f->sp - arg + i]);
                memcpy(s->s + pos, p->s, p->len);
                pos += p->len;
                cl += p->clen;
            }
            s->s[total] = 0;
            s->len = total;
            s->clen = cl;
            s->hash = -1;
            f->sp -= arg;
            PUSH((Obj *)s);
            break;
        }
        case LOAD_ASSERTION_ERROR: PUSH((Obj *)AssertionError); break;
        case PRINT_EXPR: {
            Obj *v = TOP();
            if (v != None) {
                Obj *r = repr(v);
                if (!r) goto error;
                dict_set_str(vm.builtins, "_", v);
                builtin_print_to(NULL, r);
            }
            f->sp--;
            break;
        }
        case SETUP_ANNOTATIONS: {
            Obj *d = f->locals ? f->locals : f->globals;
            if (!dict_get(d, N(__annotations__))) dict_set(d, N(__annotations__), new_dict());
            break;
        }
        case MATCH_SEQUENCE: {
            Obj *o = TOP();
            int l = LAYOUT(o);
            int ok = l == L_LIST || l == L_TUPLE || l == L_RANGE;
            if (l == L_INSTANCE && type_lookup(TYPE(o), N(__getitem__)) && type_lookup(TYPE(o), N(__len__)) &&
                !type_lookup(TYPE(o), N(keys)))
                ok = 1;
            SET_TOP(py_bool(ok));
            break;
        }
        case MATCH_MAPPING: {
            Obj *o = TOP();
            int ok = IS(o, dict) || (LAYOUT(o) == L_INSTANCE && type_lookup(TYPE(o), N(keys)) &&
                                     type_lookup(TYPE(o), N(__getitem__)));
            SET_TOP(py_bool(ok));
            break;
        }
        case MATCH_CLASS: {
            Obj *names = TOP(), *cls = PEEK(2), *subj = PEEK(3);
            Obj *r = match_class(subj, cls, names, arg);
            if (!r) goto error;
            f->sp -= 2;
            SET_TOP(r);
            break;
        }
        case GET_LEN: {
            int64_t n = length(TOP());
            if (n < 0) goto error;
            SET_TOP(new_int(n));
            break;
        }
        default:
            raise(SystemError, "unknown opcode %d", (int)(ins & 0xff));
            goto error;
        }
        continue;
    error:
        if (!vm.exc) raise(SystemError, "error without an exception set");
        if (tb_exc != vm.exc) {
            add_traceback(f);
            tb_exc = vm.exc;
        }
        if (f->nblocks > 0) {
            Block b = f->blocks[--f->nblocks];
            f->sp = b.sp;
            vm.nexc = f->excbase + b.excdepth;
            if (vm.nexc < f->excbase) vm.nexc = f->excbase;
            if (vm.nexc == vm.capexc) {
                vm.capexc = vm.capexc ? vm.capexc * 2 : 16;
                vm.excstack = xrealloc(vm.excstack, vm.capexc * sizeof(Obj *));
            }
            Obj *exc = vm.exc;
            vm.excstack[vm.nexc++] = exc;
            vm.exc = NULL;
            PUSH(exc);
            f->ip = b.handler;
            continue;
        }
        retval = NULL;
        goto done;
    }
done:
    f->nblocks = 0;
suspend:
    vm.nexc = f->excbase;
    vm.frame = f->back;
    f->back = NULL;
    vm.depth--;
    return retval;
}

// --- running modules and source ---

Obj *run_code(Code *c, Obj *globals, Obj *locals) {
    if (!dict_get(globals, N(__builtins__))) dict_set(globals, N(__builtins__), vm.builtins);
    Frame *f = new_frame(c, globals, locals ? locals : globals);
    Obj *r = eval_frame(f);
    free_frame(f);
    return r;
}

Obj *exec_source(const char *src, const char *filename, Obj *globals, Obj *locals, int mode) {
    if (!source_cache) {
        source_cache = new_dict();
        gc_root(&source_cache);
    }
    Obj *fname = new_strz(filename);
    if (filename[0] != '<' || !strcmp(filename, "<string>") || !strcmp(filename, "<stdin>"))
        dict_set(source_cache, fname, new_strz(src));
    gc_paused++;
    Code *c = compile_source(src, filename, mode);
    gc_paused--;
    if (!c) return NULL;
    return run_code(c, globals, locals);
}

char *read_file(const char *path, int64_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, n);
    fclose(f);
    if (!b.s) buf_add(&b, "", 0);
    if (len) *len = b.len;
    return b.s;
}

Obj *run_file(const char *path, Obj *globals) {
    char *src = read_file(path, NULL);
    if (!src) return raise(FileNotFoundError, "can't open file '%s': No such file or directory", path);
    // a UTF-8 byte order mark is skipped
    const char *s = src;
    if ((unsigned char)s[0] == 0xef && (unsigned char)s[1] == 0xbb && (unsigned char)s[2] == 0xbf) s += 3;
    Obj *r = exec_source(s, path, globals, NULL, MODE_EXEC);
    free(src);
    return r;
}
