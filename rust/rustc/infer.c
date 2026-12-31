// Type inference: checks one function instance (a function with concrete
// generic arguments) at a time, recording each expression's type, the
// function each call goes to, and the adjustments (auto-deref, auto-ref,
// coercions) lowering has to make.
#include <stdlib.h>
#include <string.h>
#include "infer.h"

List instances, inst_queue;

static const char *S_self, *S_Self, *S_new;
static void init_names(void) {
    if (S_self) return;
    S_self = intern0("self");
    S_Self = intern0("Self");
    S_new = intern0("new");
}

// ---------- instances ----------

typedef struct IEnt {
    struct IEnt *next;
    Instance *in;
} IEnt;
static IEnt *itable[4096];

static uint32_t hash_str(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static void default_type_vars(Type *t) {
    t = ty_resolve(t);
    if (!t) return;
    if (t->kind == TY_VAR) {
        if (t->var_kind == VAR_INT) ty_unify(t, T_I32);
        else if (t->var_kind == VAR_FLOAT) ty_unify(t, T_F64);
        else ty_unify(t, T_UNIT);  // unconstrained: nothing depends on it
        return;
    }
    for (int i = 0; i < t->nargs; i++)
        if (t->args[i]) default_type_vars(t->args[i]);
    if (t->ret) default_type_vars(t->ret);
}

static Instance *instance_find(const char *key) {
    for (IEnt *e = itable[hash_str(key) % 4096]; e; e = e->next)
        if (!strcmp(e->in->key, key)) return e->in;
    return NULL;
}

static void instance_add(Instance *in) {
    in->idx = instances.len;
    list_push(&instances, in);
    list_push(&inst_queue, in);
    IEnt *e = xmalloc(sizeof *e);
    e->in = in;
    uint32_t h = hash_str(in->key) % 4096;
    e->next = itable[h];
    itable[h] = e;
}

Instance *instance_get(Callee *c, Loc loc) {
    Buf b = {0};
    buf_printf(&b, "%p|", (void *)c->fn);
    Type **targs = xmalloc((c->ntargs + 1) * sizeof(Type *));
    for (int i = 0; i < c->ntargs; i++) {
        default_type_vars(c->targs[i]);
        targs[i] = ty_deep(c->targs[i]);
        buf_adds(&b, ty_mangle(targs[i]));
        buf_addc(&b, ',');
    }
    Type *self = NULL;
    if (c->self_ty) {
        default_type_vars(c->self_ty);
        self = ty_deep(c->self_ty);
        buf_adds(&b, "|S=");
        buf_adds(&b, ty_mangle(self));
    }
    Instance *in = instance_find(b.s);
    if (in) return in;
    in = xmalloc(sizeof(Instance));
    in->kind = INST_FN;
    in->fn = c->fn;
    in->targs = targs;
    in->ntargs = c->ntargs;
    in->self_ty = self;
    in->key = b.s;
    (void)loc;
    instance_add(in);
    return in;
}

Instance *instance_closure(Instance *parent, ClosureInfo *cl) {
    const char *key = fmt("closure|%p|%s", (void *)cl, parent->key);
    Instance *in = instance_find(key);
    if (in) return in;
    in = xmalloc(sizeof(Instance));
    in->kind = INST_CLOSURE;
    in->fn = cl->node->fn;
    in->cl = cl;
    in->parent = parent;
    in->key = key;
    instance_add(in);
    return in;
}

// ---------- recording ----------

static Type *rec(Ctx *cx, Node *e, Type *t) {
    if (e->id >= cx->in->nids) fatal_at(e->loc, "internal error: node id %d out of range %d", e->id, cx->in->nids);
    cx->in->ty[e->id] = t;
    return t;
}

static _Noreturn void mismatch(Loc loc, Type *expected, Type *found) {
    fatal_at(loc, "mismatched types: expected `%s`, found `%s`", ty_str(expected), ty_str(found));
}


// An expected type that a value usually reaches by unsized coercion
// (Box<dyn Trait>, &dyn Trait, Rc<[T]>): only a hint for calls, not a constraint.
static bool unsize_target(Type *t) {
    t = ty_resolve(t);
    if ((t->kind == TY_REF || t->kind == TY_ADT) && t->nargs > 0) {
        Type *a = ty_resolve(t->args[0]);
        return a->kind == TY_DYN;
    }
    return false;
}

// Is the trait in scope for method calls written in module m? Only checked
// in the user's crate: std is written knowing what it calls.
static bool trait_in_scope(Module *m, TraitDef *tr) {
    Module *r = m;
    while (r && r->parent) r = r->parent;
    if (!m || r != crate_root) return true;
    Module *tm = tr->mod;
    while (tm && tm->parent) tm = tm->parent;
    if (tm == crate_root) return true;  // the crate's own traits
    Def d;
    if (lookup_name(m, tr->name, 0, &d) && d.kind == DEF_ITEM && d.item->kind == I_TRAIT && d.item->trait == tr) return true;
    return false;
}
static void unify_or_die(Loc loc, Type *expected, Type *found) {
    if (!ty_unify(expected, found)) mismatch(loc, ty_deep(expected), ty_deep(found));
}

// ---------- scopes ----------

static Local *new_local(Ctx *cx, const char *name, Type *t, bool mut, Node *decl) {
    Local *l = xmalloc(sizeof(Local));
    l->name = name;
    l->ty = t;
    l->mut = mut;
    l->decl = decl;
    l->closure = cx->closure;
    l->id = cx->in->locals.len;
    list_push(&cx->in->locals, l);
    return l;
}

static void push_local(Ctx *cx, Local *l) {
    Scope *s = xmalloc(sizeof(Scope));
    s->up = cx->scope;
    s->local = l;
    cx->scope = s;
}

static Local *find_local(Ctx *cx, const char *name) {
    for (Scope *s = cx->scope; s; s = s->up)
        if (s->local && s->local->name == name) return s->local;
    return NULL;
}

// a use of local l from inside closures: each closure between the use and
// the declaration captures it
static void note_capture(Ctx *cx, Local *l) {
    for (ClosureInfo *c = cx->closure; c && c != l->closure; c = c->parent) {
        bool have = false;
        for (int i = 0; i < c->captures.len; i++)
            if (c->captures.items[i] == l) have = true;
        if (!have) list_push(&c->captures, l);
    }
}

// ---------- signatures ----------

typedef struct Sig {
    Type **params;
    int n;
    Type *ret;
    bool has_self;
} Sig;

static bool has_impl_trait(Node *t) {
    if (!t) return false;
    if (t->kind == T_IMPL) return true;
    if (has_impl_trait(t->a)) return true;
    if (t->kind == T_TUPLE)
        for (int i = 0; i < t->list.len; i++)
            if (has_impl_trait(t->list.items[i])) return true;
    if (t->kind == T_PATH)
        for (int i = 0; i < t->path->segs.len; i++) {
            PathSeg *s = t->path->segs.items[i];
            for (int k = 0; k < s->args.len; k++)
                if (has_impl_trait(s->args.items[k])) return true;
        }
    return false;
}

static Type *self_param_type(Env *env, FnDecl *fd) {
    Type *st = env->self_ty;
    switch (fd->self_kind) {
    case SELF_VALUE: return st;
    case SELF_REF: return ty_ref(st, false);
    case SELF_MUTREF: return ty_ref(st, true);
    case SELF_TYPED: return conv(env, fd->self_ty);
    }
    return NULL;
}

static Sig callee_sig(Ctx *cx, Callee *c, Loc loc) {
    FnDecl *fd = c->fn;
    Env env = {0};
    env.ctx = cx;
    env_for_fn(&env, fd, c->targs, c->ntargs, c->self_ty);
    env.loc = loc;
    Sig s = {0};
    s.has_self = fd->self_kind != SELF_NONE;
    s.n = s.has_self + fd->params.len;
    s.params = xmalloc((s.n + 1) * sizeof(Type *));
    int k = 0;
    if (s.has_self) s.params[k++] = self_param_type(&env, fd);
    for (int i = 0; i < fd->params.len; i++) s.params[k++] = conv(&env, ((Param *)fd->params.items[i])->ty);
    if (fd->ret && has_impl_trait(fd->ret)) {
        // the body decides: infer that instance now
        for (int i = 0; i < c->ntargs; i++)
            if (ty_has_vars(c->targs[i])) {
                solve_obligs(cx, false);
                if (ty_has_vars(c->targs[i]))
                    fatal_at(loc, "type annotations needed to call `%s` (it returns `impl Trait`)", fd->name);
            }
        Instance *in = instance_get(c, loc);
        if (!in->ty) infer_instance(in);
        if (!in->ret_ty) fatal_at(loc, "recursive call of a function returning `impl Trait`");
        s.ret = in->ret_ty;
    } else s.ret = fd->ret ? conv(&env, fd->ret) : T_UNIT;
    return s;
}

static Callee *new_callee(FnDecl *fd, Type **parent_args, int nparent_given, List *own_args, Env *env, Loc loc) {
    Callee *c = xmalloc(sizeof(Callee));
    c->fn = fd;
    int np;
    int n = fn_ngenerics(fd, &np);
    c->ntargs = n;
    c->targs = xmalloc((n + 1) * sizeof(Type *));
    for (int i = 0; i < np; i++) c->targs[i] = i < nparent_given && parent_args[i] ? parent_args[i] : ty_var(0);
    int own = n - np;
    if (own_args && own_args->len && own_args->len != own) {
        // impl Trait parameters can't be named
        int named = 0;
        for (int i = 0; i < own; i++)
            if (strncmp(((GenericParam *)fd->generics->params.items[i])->name, "impl#", 5)) named++;
        if (own_args->len != named)
            fatal_at(loc, "function takes %d generic arguments but %d were supplied", named, own_args->len);
    }
    for (int i = 0; i < own; i++)
        c->targs[np + i] = own_args && i < own_args->len ? conv(env, own_args->items[i]) : ty_var(0);
    return c;
}

// ---------- forward declarations ----------

static Type *check(Ctx *cx, Node *e, Type *expected);
static Type *check_coerce(Ctx *cx, Node *e, Type *expected);
static void check_pat(Ctx *cx, Node *p, Type *t, int dm, List *or_binds);
static Type *check_block(Ctx *cx, Node *b, Type *expected);
static void coerce(Ctx *cx, Node *e, Type *actual, Type *expected);
static TraitDef *T_(const char *lang) { return lang_trait(lang); }

// ---------- autoderef ----------

// One deref step: builtin for references and Box-like lang items through
// the Deref trait. Returns NULL when the type can't be dereferenced.
static Type *deref_once(Ctx *cx, Type *t, bool *overloaded) {
    t = ty_resolve(t);
    *overloaded = false;
    if (t->kind == TY_REF) return ty_resolve(t->args[0]);
    if (t->kind == TY_ADT) {
        TraitDef *dt = T_("Deref");
        Type **ia;
        int mark = trail_mark();
        ImplDef *im = find_impl(dt, t, NULL, 0, &ia);
        trail_undo(mark);
        if (!im) return NULL;
        *overloaded = true;
        return ty_resolve(project(&cx->env, dt, t, NULL, 0, intern0("Target"), (Loc){0}));
    }
    return NULL;
}

// ---------- method lookup ----------

static List inherent_impls;
static void collect_inherent(void) {
    static bool done;
    if (done) return;
    done = true;
    for (int i = 0; i < all_impls.len; i++) {
        ImplDef *im = all_impls.items[i];
        if (!im->trait_path) list_push(&inherent_impls, im);
    }
    // the trait impls list per trait is built lazily by find_impl; force it
    if (all_traits.len) {
        Type *dummy = T_UNIT;
        TraitDef *tr = all_traits.items[0];
        int m = trail_mark();
        in_probe++;
        find_impl(tr, dummy, NULL, 0, NULL);
        in_probe--;
        trail_undo(m);
    }
}

// quick filter: can impl `im`'s self type possibly be `t`?
static bool impl_head_ok(ImplDef *im, Type *t) {
    t = ty_resolve(t);
    if (im->for_int) return t->kind == TY_INT || (t->kind == TY_VAR && t->var_kind == VAR_INT);
    if (im->for_float) return t->kind == TY_FLOAT || (t->kind == TY_VAR && t->var_kind == VAR_FLOAT);
    Node *st = im->self_ty;
    switch (st->kind) {
    case T_REF: return t->kind == TY_REF;
    case T_PTR: return t->kind == TY_PTR;
    case T_SLICE: return t->kind == TY_SLICE;
    case T_ARRAY: return t->kind == TY_ARRAY;
    case T_TUPLE: return t->kind == TY_TUPLE;
    case T_FN: return t->kind == TY_FNPTR;
    case T_DYN: return t->kind == TY_DYN;
    case T_PATH: {
        Path *p = st->path;
        if (p->segs.len == 1 && !p->global) {
            const char *nm = ((PathSeg *)p->segs.items[0])->name;
            for (int i = 0; i < im->generics->params.len; i++)
                if (((GenericParam *)im->generics->params.items[i])->name == nm) return true;  // blanket
            static const char *prims[] = {"i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize"};
            for (int i = 0; i < 12; i++)
                if (!strcmp(nm, prims[i])) return t->kind == TY_INT && t->ik == i;
            if (!strcmp(nm, "str")) return t->kind == TY_STR;
            if (!strcmp(nm, "bool")) return t->kind == TY_BOOL;
            if (!strcmp(nm, "char")) return t->kind == TY_CHAR;
            if (!strcmp(nm, "f64")) return t->kind == TY_FLOAT && t->ik == 64;
            if (!strcmp(nm, "f32")) return t->kind == TY_FLOAT && t->ik == 32;
        }
        if (t->kind != TY_ADT) {
            // could be an alias or Self
            return t->kind != TY_VAR;
        }
        const char *last = ((PathSeg *)p->segs.items[p->segs.len - 1])->name;
        return last == t->adt->name || p->segs.len > 1;
    }
    }
    return true;
}

typedef struct Pick {
    FnDecl *fn;
    ImplDef *impl;
    TraitDef *trait;
    Type **iargs;   // impl args (or NULL)
    Type *self_ty;  // Self
    bool is_dyn;
    bool deferred;  // trait method, impl chosen later
} Pick;

static bool self_kind_ok(FnDecl *f, int want) {
    if (f->self_kind == want) return true;
    if (want == SELF_VALUE && f->self_kind == SELF_TYPED) return true;
    return false;
}

static bool supertrait_has(TraitDef *tr, const char *name, TraitDef **found, int depth) {
    if (trait_method(tr, name)) {
        *found = tr;
        return true;
    }
    if (depth > 8) return false;
    for (int i = 0; i < tr->supers.len; i++) {
        Path *p = tr->supers.items[i];
        Def d;
        if (resolve_path_partial(tr->mod, p, 0, &d, tr->loc) == p->segs.len && d.kind == DEF_ITEM &&
            d.item->kind == I_TRAIT && supertrait_has(d.item->trait, name, found, depth + 1))
            return true;
    }
    return false;
}

// Methods named `name` whose Self is x and whose receiver kind is want.
static bool probe_self(Ctx *cx, Type *x, const char *name, int want, Pick *out) {
    x = ty_resolve(x);
    if (x->kind == TY_VAR && x->var_kind == VAR_GENERAL) return false;
    // inherent impls first
    for (int i = 0; i < inherent_impls.len; i++) {
        ImplDef *im = inherent_impls.items[i];
        FnDecl *f = impl_method(im, name);
        if (!f || !self_kind_ok(f, want) || !impl_head_ok(im, x)) continue;
        int mark = trail_mark();
        Type **args = fresh_impl_args(im);
        Type *st = impl_self_type(im, args);
        in_probe++;
        bool ok = ty_unify(st, x);
        in_probe--;
        if (!ok) {
            trail_undo(mark);
            continue;
        }
        out->fn = f;
        out->impl = im;
        out->iargs = args;
        out->self_ty = x;
        return true;
    }
    // dyn Trait: methods of the trait and its supertraits
    if (x->kind == TY_DYN) {
        TraitDef *tr;
        if (supertrait_has(x->dyn->trait, name, &tr, 0)) {
            FnDecl *f = trait_method(tr, name);
            if (self_kind_ok(f, want)) {
                out->fn = f;
                out->trait = tr;
                out->self_ty = x;
                out->is_dyn = true;
                return true;
            }
        }
    }
    // traits
    for (int i = 0; i < all_traits.len; i++) {
        TraitDef *tr = all_traits.items[i];
        FnDecl *f = trait_method(tr, name);
        if (!f || !self_kind_ok(f, want)) continue;
        if (fn_trait_of(tr)) continue;
        if (!trait_in_scope(cx->env.mod, tr)) continue;
        int count = 0;
        int mark = trail_mark();
        in_probe++;
        for (int k = 0; k < tr->impls.len; k++) {
            ImplDef *im = tr->impls.items[k];
            if (!impl_head_ok(im, x)) continue;
            int m2 = trail_mark();
            Type **args = fresh_impl_args(im);
            if (ty_unify(impl_self_type(im, args), x)) {
                trail_undo(m2);
                Type **a2;
                if (type_implements(tr, x, NULL, 0, 0)) count++;
                (void)a2;
                break;
            }
            trail_undo(m2);
        }
        in_probe--;
        trail_undo(mark);
        if (!count) continue;
        out->fn = f;
        out->trait = tr;
        out->self_ty = x;
        // the impl, if it is already clear
        Type **iargs;
        int m3 = trail_mark();
        ImplDef *im = find_impl(tr, x, NULL, 0, &iargs);
        if (im) {
            FnDecl *f2 = impl_method(im, name);
            out->impl = im;
            out->iargs = iargs;
            if (f2) out->fn = f2;
        } else {
            trail_undo(m3);
            out->deferred = true;
        }
        return true;
    }
    return false;
}

// Rust's method probe: for each autoderef step, by value, then &, then &mut.
static bool lookup_method(Ctx *cx, Type *recv, const char *name, Loc loc, Pick *pick, Adjust *adj) {
    collect_inherent();
    Type *steps[9];
    bool over[9];
    int n = 0;
    Type *t = ty_resolve(recv);
    steps[n] = t;
    over[n] = false;
    n++;
    while (n < 8) {
        bool ov;
        Type *d = deref_once(cx, t, &ov);
        if (!d) break;
        steps[n] = d;
        over[n] = ov;
        n++;
        t = d;
    }
    // arrays: also as slices
    bool unsize = false;
    Type *last = ty_resolve(steps[n - 1]);
    if (last->kind == TY_ARRAY) {
        steps[n] = ty_slice(last->args[0]);
        over[n] = false;
        n++;
        unsize = true;
    }
    for (int i = 0; i < n; i++) {
        Type *s = ty_resolve(steps[i]);
        bool is_unsize_step = unsize && i == n - 1;
        // by value: self, &self on &U, &mut self on &mut U
        if (!is_unsize_step) {
            Pick p = {0};
            if (probe_self(cx, s, name, SELF_VALUE, &p) ||
                (s->kind == TY_REF && !s->mut && probe_self(cx, s->args[0], name, SELF_REF, &p)) ||
                (s->kind == TY_REF && s->mut && probe_self(cx, s->args[0], name, SELF_MUTREF, &p)) ||
                (s->kind == TY_REF && s->mut && probe_self(cx, s->args[0], name, SELF_REF, &p))) {
                *pick = p;
                memset(adj, 0, sizeof *adj);
                adj->derefs = i;
                for (int k = 0; k <= i; k++) {
                    adj->overloaded[k] = over[k];
                    adj->steps[k] = steps[k];
                }
                // &mut U used as &U: reborrow (same pointer)
                return true;
            }
        }
        // autoref
        for (int m = 0; m < 2; m++) {
            Pick p = {0};
            int want = m == 0 ? SELF_REF : SELF_MUTREF;
            if (probe_self(cx, s, name, want, &p) || probe_self(cx, ty_ref(s, m == 1), name, SELF_VALUE, &p)) {
                *pick = p;
                memset(adj, 0, sizeof *adj);
                adj->derefs = is_unsize_step ? i - 1 : i;
                for (int k = 0; k <= i; k++) {
                    adj->overloaded[k] = over[k];
                    adj->steps[k] = steps[k];
                }
                adj->autoref = m + 1;
                adj->unsize = is_unsize_step;
                return true;
            }
        }
    }
    (void)loc;
    return false;
}

static Callee *pick_callee(Ctx *cx, Pick *p, List *turbofish, Loc loc) {
    Callee *c;
    Env env = {0};
    env.ctx = cx;
    env.mod = cx->env.mod;
    env.self_ty = cx->env.self_ty;
    for (int i = 0; i < cx->env.n; i++) {
        env.names[i] = cx->env.names[i];
        env.types[i] = cx->env.types[i];
        env.gens[i] = cx->env.gens[i];
    }
    env.n = cx->env.n;
    if (p->fn->impl) {
        c = new_callee(p->fn, p->iargs, p->impl->generics->params.len, turbofish, &env, loc);
    } else {
        // trait method: Self, trait args, own
        int nt = p->trait->generics->params.len;
        Type **pa = xmalloc((nt + 2) * sizeof(Type *));
        pa[0] = p->self_ty;
        for (int i = 0; i < nt; i++) pa[1 + i] = ty_var(0);
        if (p->impl && !p->deferred) {
            // the impl's trait arguments
            Env e2 = {0};
            e2.ctx = cx;
            env_for_impl(&e2, p->impl, p->iargs);
            e2.self_ty = p->self_ty;
            int n2;
            Type **ta = trait_args_from_path(&e2, p->trait, p->impl->trait_path, &n2);
            for (int i = 0; i < nt && i < n2; i++) pa[1 + i] = ta[i];
        }
        c = new_callee(p->fn, pa, 1 + nt, turbofish, &env, loc);
        c->trait = p->trait;
        c->deferred = p->deferred || p->is_dyn;
        if (p->is_dyn) c->deferred = true;
    }
    c->self_ty = p->self_ty;
    sig_obligations(cx, p->fn, c->targs, c->ntargs, c->self_ty, loc);
    return c;
}

// ---------- calls ----------

static void check_args(Ctx *cx, Node *call, List *args, Sig *s, int skip, Loc loc) {
    int want = s->n - skip;
    if (args->len != want)
        fatal_at(loc, "this function takes %d argument%s but %d %s supplied", want, want == 1 ? "" : "s", args->len,
                 args->len == 1 ? "was" : "were");
    // closures last: their parameter types often come from the other arguments
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < args->len; i++) {
            Node *a = args->items[i];
            bool is_closure = a->kind == E_CLOSURE;
            if ((pass == 0) == is_closure) continue;
            if (pass == 1) solve_obligs(cx, false);
            check_coerce(cx, a, s->params[skip + i]);
        }
    (void)call;
}

static Type *variant_type(Ctx *cx, AdtDef *a, PathSeg *seg, Loc loc) {
    int np = a->generics->params.len;
    Type **args = xmalloc((np + 1) * sizeof(Type *));
    for (int i = 0; i < np; i++) args[i] = seg && i < seg->args.len ? conv(&cx->env, seg->args.items[i]) : ty_var(0);
    (void)loc;
    return ty_adt(a, args, np);
}

// What a value path names.
enum { VP_LOCAL, VP_FN, VP_CTOR, VP_UNIT, VP_CONST, VP_STATIC, VP_CGEN };
typedef struct VPath {
    int kind;
    Local *local;
    Callee *callee;
    Variant *variant;
    Type *adt_ty;
    Item *item;
} VPath;

static Callee *const_callee(Ctx *cx, Item *it, Type **parent_args, int nparent, Type *self_ty, Loc loc) {
    if (!it->init_fn) {
        FnDecl *fd = xmalloc(sizeof(FnDecl));
        fd->name = it->name;
        fd->loc = it->loc;
        fd->ret = it->ty;
        fd->body = it->expr;
        fd->nids = it->nids;
        fd->mod = it->mod;
        fd->generics = xmalloc(sizeof(Generics));
        it->init_fn = fd;
    }
    (void)cx;
    (void)loc;
    Callee *c = xmalloc(sizeof(Callee));
    c->fn = it->init_fn;
    c->ntargs = nparent;
    c->targs = parent_args;
    c->self_ty = self_ty;
    return c;
}

// associated item `name` of type `base` (inherent impls, then traits)
static bool assoc_value(Ctx *cx, Type *base, const char *name, PathSeg *seg, VPath *vp, Loc loc) {
    collect_inherent();
    base = ty_resolve(base);
    // enum variants through an alias or Self
    if (base->kind == TY_ADT && base->adt->kind == ADT_ENUM) {
        for (int i = 0; i < base->adt->variants.len; i++) {
            Variant *v = base->adt->variants.items[i];
            if (v->name == name) {
                vp->kind = v->kind == VK_TUPLE ? VP_CTOR : VP_UNIT;
                vp->variant = v;
                vp->adt_ty = base;
                return true;
            }
        }
    }
    for (int i = 0; i < inherent_impls.len; i++) {
        ImplDef *im = inherent_impls.items[i];
        if (!impl_head_ok(im, base)) continue;
        FnDecl *f = impl_method(im, name);
        Item *ci = NULL;
        for (int k = 0; k < im->consts.len; k++)
            if (((Item *)im->consts.items[k])->name == name) ci = im->consts.items[k];
        if (!f && !ci) continue;
        int mark = trail_mark();
        Type **args = fresh_impl_args(im);
        if (!ty_unify(impl_self_type(im, args), base)) {
            trail_undo(mark);
            continue;
        }
        if (ci) {
            vp->kind = VP_CONST;
            vp->callee = const_callee(cx, ci, args, im->generics->params.len, base, loc);
            ci->init_fn->impl = im;
            return true;
        }
        vp->kind = VP_FN;
        vp->callee = new_callee(f, args, im->generics->params.len, seg ? &seg->args : NULL, &cx->env, loc);
        vp->callee->self_ty = base;
        return true;
    }
    for (int i = 0; i < all_traits.len; i++) {
        TraitDef *tr = all_traits.items[i];
        FnDecl *f = trait_method(tr, name);
        Item *ci = NULL;
        for (int k = 0; k < tr->consts.len; k++)
            if (((Item *)tr->consts.items[k])->name == name) ci = tr->consts.items[k];
        if (!f && !ci) continue;
        if (!type_implements(tr, base, NULL, 0, 0)) continue;
        if (base->kind == TY_VAR) continue;
        Pick p = {0};
        p.fn = f;
        p.trait = tr;
        p.self_ty = base;
        Type **iargs;
        int mark = trail_mark();
        ImplDef *im = find_impl(tr, base, NULL, 0, &iargs);
        if (ci) {
            // an associated const: from the impl, or the trait's default
            if (!im) fatal_at(loc, "cannot pick the impl for `%s::%s`", ty_str(base), name);
            Item *ici = NULL;
            for (int k = 0; k < im->consts.len; k++)
                if (((Item *)im->consts.items[k])->name == name) ici = im->consts.items[k];
            if (ici) {
                vp->kind = VP_CONST;
                vp->callee = const_callee(cx, ici, iargs, im->generics->params.len, base, loc);
                ici->init_fn->impl = im;
                return true;
            }
            Type **pa = xmalloc(2 * sizeof(Type *));
            pa[0] = base;
            vp->kind = VP_CONST;
            vp->callee = const_callee(cx, ci, pa, 1, base, loc);
            ci->init_fn->trait = tr;
            return true;
        }
        if (im) {
            FnDecl *f2 = impl_method(im, name);
            p.impl = im;
            p.iargs = iargs;
            if (f2) p.fn = f2;
        } else {
            trail_undo(mark);
            p.deferred = true;
        }
        vp->kind = VP_FN;
        vp->callee = pick_callee(cx, &p, seg ? &seg->args : NULL, loc);
        return true;
    }
    return false;
}

static Item *is_unit_def(Def *d) {
    if (d->kind == DEF_ITEM && d->item->kind == I_STRUCT) {
        Variant *v = d->item->adt->variants.items[0];
        if (v->kind == VK_UNIT) return d->item;
    }
    return NULL;
}

static bool resolve_vpath(Ctx *cx, Node *e, Path *p, VPath *vp, bool want_value) {
    init_names();
    memset(vp, 0, sizeof *vp);
    int n = p->segs.len;
    PathSeg *s0 = p->segs.items[0];
    Loc loc = e->loc;
    if (n == 1 && !p->global && !p->qself) {
        Local *l = find_local(cx, s0->name);
        if (l) {
            vp->kind = VP_LOCAL;
            vp->local = l;
            return true;
        }
        // a const generic parameter
        for (int i = cx->env.n - 1; i >= 0; i--) {
            if (cx->env.names[i] != s0->name || !cx->env.gens[i]) continue;
            Generics *g = cx->env.gens[i];
            for (int k = 0; k < g->params.len; k++) {
                GenericParam *gp = g->params.items[k];
                if (gp->name == s0->name && gp->is_const) {
                    vp->kind = VP_CGEN;
                    vp->adt_ty = cx->env.types[i];
                    vp->item = (Item *)gp;
                    return true;
                }
            }
        }
    }
    // <T as Trait>::name / <T>::name
    if (p->qself) {
        Type *base = conv(&cx->env, p->qself);
        const char *name = ((PathSeg *)p->segs.items[n - 1])->name;
        PathSeg *last = p->segs.items[n - 1];
        if (p->qtrait) {
            TraitDef *tr = path_trait(cx->env.mod, p->qtrait, loc);
            FnDecl *f = trait_method(tr, name);
            if (!f) fatal_at(loc, "no method `%s` in trait `%s`", name, tr->name);
            Pick pk = {.fn = f, .trait = tr, .self_ty = base, .deferred = true};
            int nt;
            Type **ta = trait_args_from_path(&cx->env, tr, p->qtrait, &nt);
            vp->kind = VP_FN;
            vp->callee = pick_callee(cx, &pk, &last->args, loc);
            for (int i = 0; i < nt; i++) ty_unify(vp->callee->targs[1 + i], ta[i]);
            return true;
        }
        if (!assoc_value(cx, base, name, last, vp, loc))
            fatal_at(loc, "no function or associated item named `%s` found for `%s`", name, ty_str(base));
        return true;
    }
    // Self::x, T::x
    if (!p->global && n == 2) {
        Type *base = NULL;
        if (s0->name == S_Self) base = cx->env.self_ty;
        else
            for (int i = cx->env.n - 1; i >= 0; i--)
                if (cx->env.names[i] == s0->name) base = cx->env.types[i];
        if (base) {
            PathSeg *last = p->segs.items[1];
            if (!assoc_value(cx, base, last->name, last, vp, loc))
                fatal_at(loc, "no function or associated item named `%s` found for `%s`", last->name, ty_str(base));
            return true;
        }
    }
    if (n == 1 && s0->name == S_Self && cx->env.self_ty) {
        // Self as a unit/tuple struct constructor
        Type *st = ty_resolve(cx->env.self_ty);
        if (st->kind == TY_ADT && st->adt->kind == ADT_STRUCT) {
            Variant *v = st->adt->variants.items[0];
            vp->kind = v->kind == VK_TUPLE ? VP_CTOR : VP_UNIT;
            vp->variant = v;
            vp->adt_ty = st;
            return true;
        }
    }
    Def d;
    int got = resolve_path_partial(cx->env.mod, p, 1, &d, loc);
    if (got == 0) {
        if (!want_value) return false;
        fatal_at(loc, "cannot find value `%s` in this scope", ((PathSeg *)p->segs.items[n - 1])->name);
    }
    PathSeg *seg = p->segs.items[got - 1];
    if (got == n) {
        switch (d.kind) {
        case DEF_ITEM: {
            Item *it = d.item;
            if (it->kind == I_FN) {
                vp->kind = VP_FN;
                vp->callee = new_callee(it->fn, NULL, 0, &seg->args, &cx->env, loc);
                sig_obligations(cx, it->fn, vp->callee->targs, vp->callee->ntargs, NULL, loc);
                return true;
            }
            if (it->kind == I_CONST) {
                vp->kind = VP_CONST;
                vp->callee = const_callee(cx, it, NULL, 0, NULL, loc);
                return true;
            }
            if (it->kind == I_STATIC) {
                vp->kind = VP_STATIC;
                vp->item = it;
                return true;
            }
            if (it->kind == I_STRUCT) {
                Variant *v = it->adt->variants.items[0];
                if (v->kind == VK_STRUCT) fatal_at(loc, "expected value, found struct `%s`", it->name);
                vp->kind = v->kind == VK_TUPLE ? VP_CTOR : VP_UNIT;
                vp->variant = v;
                vp->adt_ty = variant_type(cx, it->adt, seg, loc);
                return true;
            }
            break;
        }
        case DEF_VARIANT: {
            Variant *v = d.variant;
            if (v->kind == VK_STRUCT) fatal_at(loc, "expected value, found struct variant `%s`", v->name);
            vp->kind = v->kind == VK_TUPLE ? VP_CTOR : VP_UNIT;
            vp->variant = v;
            // generic args may be on the enum segment or the variant segment
            PathSeg *as = seg->args.len ? seg : (got >= 2 ? p->segs.items[got - 2] : NULL);
            vp->adt_ty = variant_type(cx, v->adt, as, loc);
            return true;
        }
        default: break;
        }
        if (!want_value) return false;
        fatal_at(loc, "expected value, found `%s`", ((PathSeg *)p->segs.items[n - 1])->name);
    }
    if (got != n - 1) fatal_at(loc, "unsupported path");
    PathSeg *last = p->segs.items[n - 1];
    // Trait::method
    if (d.kind == DEF_ITEM && d.item->kind == I_TRAIT) {
        TraitDef *tr = d.item->trait;
        FnDecl *f = trait_method(tr, last->name);
        if (!f) fatal_at(loc, "cannot find method `%s` in trait `%s`", last->name, tr->name);
        Pick pk = {.fn = f, .trait = tr, .self_ty = ty_var(0), .deferred = true};
        vp->kind = VP_FN;
        vp->callee = pick_callee(cx, &pk, &last->args, loc);
        int nt;
        Path tp = *p;
        tp.segs.len = got;
        Type **ta = trait_args_from_path(&cx->env, tr, &tp, &nt);
        for (int i = 0; i < nt; i++)
            if (((PathSeg *)tp.segs.items[got - 1])->args.len > i) ty_unify(vp->callee->targs[1 + i], ta[i]);
        return true;
    }
    // Type::name
    Node tn = {0};
    tn.kind = T_PATH;
    tn.loc = loc;
    Path tp = *p;
    tp.segs.len = got;
    tn.path = &tp;
    Type *base = conv(&cx->env, &tn);
    if (!assoc_value(cx, base, last->name, last, vp, loc))
        fatal_at(loc, "no function or associated item named `%s` found for `%s` in the current scope", last->name,
                 ty_str(base));
    (void)is_unit_def;
    return true;
}

static Type *ctor_fn_type(Ctx *cx, Variant *v, Type *adt_ty) {
    Type *ps[64];
    for (int i = 0; i < v->fields.len; i++) ps[i] = field_type(adt_ty, v, i);
    (void)cx;
    return ty_fnptr(ps, v->fields.len, adt_ty);
}

static Type *callee_fnptr_type(Ctx *cx, Callee *c, Loc loc) {
    Sig s = callee_sig(cx, c, loc);
    return ty_fnptr(s.params, s.n, s.ret);
}

static Type *check_path(Ctx *cx, Node *e) {
    VPath vp;
    resolve_vpath(cx, e, e->path, &vp, true);
    Instance *in = cx->in;
    switch (vp.kind) {
    case VP_LOCAL:
        in->local[e->id] = vp.local;
        note_capture(cx, vp.local);
        return vp.local->ty;
    case VP_FN:
        in->callee[e->id] = vp.callee;
        return callee_fnptr_type(cx, vp.callee, e->loc);
    case VP_CONST: {
        in->callee[e->id] = vp.callee;
        in->res[e->id].kind = DEF_ITEM;
        Sig s = callee_sig(cx, vp.callee, e->loc);
        return s.ret;
    }
    case VP_STATIC: {
        in->res[e->id] = (Def){.kind = DEF_ITEM, .item = vp.item};
        Env env = {0};
        env.mod = vp.item->mod;
        return conv(&env, vp.item->ty);
    }
    case VP_UNIT:
        in->variant[e->id] = vp.variant;
        return vp.adt_ty;
    case VP_CGEN: {
        in->cgen[e->id] = vp.adt_ty;
        GenericParam *gp = (GenericParam *)vp.item;
        return gp->const_ty ? conv(&cx->env, gp->const_ty) : T_USIZE;
    }
    case VP_CTOR: {
        in->variant[e->id] = vp.variant;
        Callee *c = xmalloc(sizeof(Callee));
        c->ctor = vp.variant;
        c->ctor_ty = vp.adt_ty;
        in->callee[e->id] = c;
        return ctor_fn_type(cx, vp.variant, vp.adt_ty);
    }
    }
    return NULL;
}

static Type *check_call(Ctx *cx, Node *e, Type *expected) {
    Node *f = e->a;
    Instance *in = cx->in;
    if (f->kind == E_PATH) {
        VPath vp;
        resolve_vpath(cx, f, f->path, &vp, true);
        if (vp.kind == VP_CTOR) {
            Variant *v = vp.variant;
            in->variant[f->id] = v;
            Callee *c = xmalloc(sizeof(Callee));
            c->ctor = v;
            c->ctor_ty = vp.adt_ty;
            in->callee[f->id] = c;
            if (expected) ty_unify(vp.adt_ty, expected);
            if (e->list.len != v->fields.len)
                fatal_at(e->loc, "this %s takes %d argument%s but %d were supplied", v->adt->kind == ADT_ENUM ? "enum variant" : "struct",
                         v->fields.len, v->fields.len == 1 ? "" : "s", e->list.len);
            for (int i = 0; i < e->list.len; i++) check_coerce(cx, e->list.items[i], field_type(vp.adt_ty, v, i));
            rec(cx, f, ctor_fn_type(cx, v, vp.adt_ty));
            return vp.adt_ty;
        }
        if (vp.kind == VP_FN) {
            in->callee[f->id] = vp.callee;
            Sig s = callee_sig(cx, vp.callee, e->loc);
            rec(cx, f, ty_fnptr(s.params, s.n, s.ret));
            if (expected && !has_impl_trait(vp.callee->fn->ret) && !unsize_target(expected)) {
                // let the expected type guide generic arguments (e.g. Vec::new())
                int mark = trail_mark();
                if (!ty_unify(s.ret, expected)) trail_undo(mark);
            }
            check_args(cx, e, &e->list, &s, 0, e->loc);
            return s.ret;
        }
        if (vp.kind == VP_UNIT) fatal_at(e->loc, "`%s` is not a function", vp.variant->name);
    }
    // calling a value: closure, fn pointer, &dyn Fn...
    Type *ft = check(cx, f, NULL);
    solve_obligs(cx, false);
    ft = ty_resolve(ft);
    Type *ret;
    Type *params = closure_fn_sig(ft, &ret);
    if (!params) {
        if (ft->kind == TY_VAR) fatal_at(f->loc, "type annotations needed: cannot call a value of unknown type");
        // Box<dyn Fn>: deref
        bool ov;
        Type *d = deref_once(cx, ft, &ov);
        if (d) params = closure_fn_sig(d, &ret);
        if (!params) fatal_at(f->loc, "expected function, found `%s`", ty_str(ft));
    }
    params = ty_resolve(params);
    Sig s = {.params = params->args, .n = params->nargs, .ret = ret};
    check_args(cx, e, &e->list, &s, 0, e->loc);
    return ret;
}

static Type *check_method(Ctx *cx, Node *e, Type *expected) {
    Type *rt = check(cx, e->a, NULL);
    rt = ty_resolve(rt);
    if (rt->kind == TY_VAR && rt->var_kind == VAR_GENERAL) {
        solve_obligs(cx, false);
        rt = ty_resolve(rt);
    }
    if (rt->kind == TY_VAR && rt->var_kind == VAR_GENERAL)
        fatal_at(e->a->loc, "type annotations needed: the type of this value must be known to call `.%s()`", e->name);
    // calling a closure stored in a field: (self.f)(x) is E_CALL; here it's a method
    Pick pick;
    Adjust adj;
    if (!lookup_method(cx, rt, e->name, e->loc, &pick, &adj)) {
        // int var with a method only on some int types: default to i32 and retry
        if (rt->kind == TY_VAR && rt->var_kind == VAR_INT) {
            ty_unify(rt, T_I32);
            if (lookup_method(cx, rt, e->name, e->loc, &pick, &adj)) goto found;
        }
        if (rt->kind == TY_VAR && rt->var_kind == VAR_FLOAT) {
            ty_unify(rt, T_F64);
            if (lookup_method(cx, rt, e->name, e->loc, &pick, &adj)) goto found;
        }
        fatal_at(e->loc, "no method named `%s` found for `%s` in the current scope", e->name, ty_str(ty_deep(rt)));
    }
found:;
    Callee *c = pick_callee(cx, &pick, &e->list2, e->loc);
    Adjust *a = xmalloc(sizeof *a);
    *a = adj;
    cx->in->adj[e->id] = a;
    cx->in->callee[e->id] = c;
    Sig s = callee_sig(cx, c, e->loc);
    // the receiver after adjustment is the self parameter
    Type *recv = adj.steps[adj.derefs];
    if (adj.unsize) recv = ty_slice(ty_resolve(adj.steps[adj.derefs])->args[0]);
    if (adj.autoref) recv = ty_ref(recv, adj.autoref == 2);
    if (!ty_unify(s.params[0], recv)) {
        // &mut T passed as &T and similar reborrows
        Type *p0 = ty_resolve(s.params[0]), *r0 = ty_resolve(recv);
        if (!(p0->kind == TY_REF && r0->kind == TY_REF && ty_unify(p0->args[0], r0->args[0])))
            fatal_at(e->loc, "mismatched receiver: expected `%s`, found `%s`", ty_str(s.params[0]), ty_str(recv));
    }
    if (expected && !unsize_target(expected)) {
        int mark = trail_mark();
        if (!ty_unify(s.ret, expected)) trail_undo(mark);
    }
    check_args(cx, e, &e->list, &s, 1, e->loc);
    return s.ret;
}

// ---------- fields and indexing ----------

static int find_field(Variant *v, const char *name) {
    for (int i = 0; i < v->fields.len; i++)
        if (((FieldDef *)v->fields.items[i])->name == name) return i;
    return -1;
}

static Type *check_field(Ctx *cx, Node *e) {
    Type *t = check(cx, e->a, NULL);
    t = ty_resolve(t);
    if (t->kind == TY_VAR) {
        solve_obligs(cx, false);
        t = ty_resolve(t);
    }
    Adjust adj = {0};
    for (int step = 0; step < 8; step++) {
        adj.steps[step] = t;
        if (t->kind == TY_TUPLE && (e->flags & NF_TUPLEIDX)) {
            int idx = atoi(e->name);
            if (idx >= t->nargs) fatal_at(e->loc, "no field `%s` on type `%s`", e->name, ty_str(t));
            adj.derefs = step;
            Adjust *a = xmalloc(sizeof *a);
            *a = adj;
            cx->in->adj[e->id] = a;
            cx->in->field_idx[e->id] = idx;
            return t->args[idx];
        }
        if (t->kind == TY_ADT && t->adt->kind == ADT_STRUCT) {
            Variant *v = t->adt->variants.items[0];
            int idx = find_field(v, e->name);
            if (idx >= 0) {
                adj.derefs = step;
                Adjust *a = xmalloc(sizeof *a);
                *a = adj;
                cx->in->adj[e->id] = a;
                cx->in->field_idx[e->id] = idx;
                return field_type(t, v, idx);
            }
        }
        bool ov;
        Type *d = deref_once(cx, t, &ov);
        if (!d) break;
        adj.overloaded[step + 1] = ov;
        t = ty_resolve(d);
    }
    if (t->kind == TY_VAR) fatal_at(e->loc, "type annotations needed: the type must be known to access `.%s`", e->name);
    fatal_at(e->loc, "no field `%s` on type `%s`", e->name, ty_str(ty_resolve(cx->in->ty[e->a->id])));
}

// a[i]: builtin for arrays and slices (also behind references), else the
// Index trait (found by auto-deref).
static Type *check_index(Ctx *cx, Node *e) {
    Type *t = ty_resolve(check(cx, e->a, NULL));
    Type *it = check(cx, e->b, NULL);
    Adjust adj = {0};
    TraitDef *idx = T_("Index");
    for (int step = 0; step < 8; step++) {
        adj.steps[step] = t;
        if (t->kind == TY_ARRAY || t->kind == TY_SLICE) {
            Type *ir = ty_resolve(it);
            Type *rk = NULL;
            if (ir->kind == TY_ADT && ir->adt->lang && strncmp(ir->adt->lang, "Range", 5) == 0) rk = ir;
            if (!rk) {
                unify_or_die(e->b->loc, T_USIZE, it);
                adj.derefs = step;
                Adjust *a = xmalloc(sizeof *a);
                *a = adj;
                cx->in->adj[e->id] = a;
                return t->args[0];
            }
        }
        // Index impl for t?
        if (t->kind == TY_ADT || t->kind == TY_SLICE || t->kind == TY_STR || t->kind == TY_ARRAY) {
            Type *targs[1] = {it};
            int mark = trail_mark();
            in_probe++;
            bool ok = type_implements(idx, t, targs, 1, 0);
            in_probe--;
            trail_undo(mark);
            if (ok) {
                // bind what the impl decides (e.g. `v[1..]`'s integers are usize)
                Type **iargs;
                find_impl(idx, t, targs, 1, &iargs);
                adj.derefs = step;
                Adjust *a = xmalloc(sizeof *a);
                *a = adj;
                a->autoref = 3;  // overloaded index
                cx->in->adj[e->id] = a;
                return project(&cx->env, idx, t, targs, 1, intern0("Output"), e->loc);
            }
        }
        bool ov;
        Type *d = deref_once(cx, t, &ov);
        if (!d) break;
        adj.overloaded[step + 1] = ov;
        t = ty_resolve(d);
    }
    fatal_at(e->loc, "cannot index into a value of type `%s`", ty_str(ty_resolve(cx->in->ty[e->a->id])));
}

// ---------- operators ----------

static const char *op_trait(int op, const char **method) {
    switch (op) {
    case BIN_ADD: *method = "add"; return "Add";
    case BIN_SUB: *method = "sub"; return "Sub";
    case BIN_MUL: *method = "mul"; return "Mul";
    case BIN_DIV: *method = "div"; return "Div";
    case BIN_REM: *method = "rem"; return "Rem";
    case BIN_AND: *method = "bitand"; return "BitAnd";
    case BIN_OR: *method = "bitor"; return "BitOr";
    case BIN_XOR: *method = "bitxor"; return "BitXor";
    case BIN_SHL: *method = "shl"; return "Shl";
    case BIN_SHR: *method = "shr"; return "Shr";
    }
    return NULL;
}

static bool is_prim_num(Type *t) {
    t = ty_resolve(t);
    return t->kind == TY_INT || t->kind == TY_FLOAT || (t->kind == TY_VAR && t->var_kind != VAR_GENERAL);
}

static bool is_prim_scalar(Type *t) {
    t = ty_resolve(t);
    return is_prim_num(t) || t->kind == TY_BOOL || t->kind == TY_CHAR || t->kind == TY_PTR || t->kind == TY_FNPTR;
}

static Type *strip_refs(Type *t, int *n) {
    t = ty_resolve(t);
    *n = 0;
    while (t->kind == TY_REF) {
        t = ty_resolve(t->args[0]);
        (*n)++;
    }
    return t;
}

// flags on binary nodes (in->bm): 0 builtin, 1 overloaded via trait; derefs in pderef
static Type *check_binary(Ctx *cx, Node *e, Type *expected) {
    int op = e->op;
    bool cmp = op >= BIN_EQ;
    Type *lt;
    if (!cmp && expected && is_prim_num(expected) && op != BIN_SHL && op != BIN_SHR) lt = check(cx, e->a, expected);
    else lt = check(cx, e->a, NULL);
    Type *rt;
    Type *lr = ty_resolve(lt);
    // the right side is checked with the left's type as a hint for literals
    int nl;
    Type *lbase = strip_refs(lr, &nl);
    if (is_prim_num(lbase) && op != BIN_SHL && op != BIN_SHR) rt = check(cx, e->b, nl ? NULL : lbase);
    else if (cmp && !is_prim_num(lbase)) rt = check(cx, e->b, NULL);
    else rt = check(cx, e->b, NULL);
    int nr;
    Type *rbase = strip_refs(rt, &nr);
    lbase = strip_refs(lt, &nl);
    Instance *in = cx->in;
    // builtin: both sides primitive (after stripping references)
    if (is_prim_scalar(lbase) && is_prim_scalar(rbase) &&
        !(lbase->kind == TY_VAR && lbase->var_kind == VAR_GENERAL)) {
        in->pderef[e->id] = nl | (nr << 8);
        if (op == BIN_SHL || op == BIN_SHR) {
            if (!ty_is_int(lbase) || !ty_is_int(rbase)) fatal_at(e->loc, "no implementation for `%s << %s`", ty_str(lbase), ty_str(rbase));
            return lbase;
        }
        if (!ty_unify(lbase, rbase))
            fatal_at(e->loc, "mismatched types: cannot apply operator to `%s` and `%s`", ty_str(ty_deep(lt)), ty_str(ty_deep(rt)));
        if (cmp) return T_BOOL;
        Type *b = ty_resolve(lbase);
        if (b->kind == TY_BOOL && (op == BIN_AND || op == BIN_OR || op == BIN_XOR)) return T_BOOL;
        if (!is_prim_num(b)) fatal_at(e->loc, "cannot apply binary operator to `%s`", ty_str(b));
        return lbase;
    }
    // overloaded
    in->bm[e->id] = 1;
    if (cmp) {
        // PartialEq / PartialOrd compare through references: strip equal levels
        int strip = nl < nr ? nl : nr;
        Type *l2 = lt, *r2 = rt;
        for (int i = 0; i < strip; i++) {
            l2 = ty_resolve(l2)->args[0];
            r2 = ty_resolve(r2)->args[0];
        }
        in->pderef[e->id] = strip;
        TraitDef *tr = T_(op == BIN_EQ || op == BIN_NE ? "PartialEq" : "PartialOrd");
        Type *targs[1] = {r2};
        if (ty_resolve(l2)->kind != TY_VAR && !type_implements(tr, l2, targs, 1, 0)) {
            // allow comparing T with &T by stripping
            fatal_at(e->loc, "binary operation `%s` cannot be applied to type `%s`", op == BIN_EQ ? "==" : "comparison",
                     ty_str(ty_deep(l2)));
        }
        rec(cx, e->b, rt);
        return T_BOOL;
    }
    const char *method;
    const char *trn = op_trait(op, &method);
    TraitDef *tr = T_(trn);
    Type *targs[1] = {rt};
    if (!ty_has_vars(lt) && !ty_has_vars(rt) && !type_implements(tr, lt, targs, 1, 0)) {
        // one impl for the left side: the right side coerces to its argument (String + &String)
        Type *v = ty_var(0);
        Type *ta[1] = {v};
        int count = 0;
        int mark = trail_mark();
        in_probe++;
        find_impl_count(tr, lt, ta, 1, &count);
        in_probe--;
        trail_undo(mark);
        if (count == 1) {
            Type **iargs;
            find_impl(tr, lt, ta, 1, &iargs);
            coerce(cx, e->b, rt, v);
            rt = ty_resolve(v);
            targs[0] = rt;
        }
    }
    return project(&cx->env, tr, lt, targs, 1, intern0("Output"), e->loc);
}

// ---------- closures ----------

static Type *check_closure(Ctx *cx, Node *e, Type *expected) {
    FnDecl *fd = e->fn;
    ClosureInfo *cl = xmalloc(sizeof(ClosureInfo));
    cl->node = e;
    cl->is_move = e->flags & NF_MOVE;
    cl->parent = cx->closure;
    cl->nparams = fd->params.len;
    cl->params = xmalloc((cl->nparams + 1) * sizeof(Type *));
    Type *t = xmalloc(sizeof(Type));
    t->kind = TY_CLOSURE;
    t->cl = cl;
    t->parent = cx->in;
    cl->ty = t;
    cx->in->closure[e->id] = cl;
    // expected signature: an Fn bound on the expected var, a fn pointer, dyn Fn
    Type *exp_params = NULL, *exp_ret = NULL;
    if (expected) {
        Type *ex = ty_resolve(expected);
        if (ex->kind == TY_VAR) {
            for (int i = 0; i < cx->obligs.len; i++) {
                Oblig *o = cx->obligs.items[i];
                if (o->kind == OB_FNBOUND && !o->done && ty_resolve(o->self) == ex) {
                    exp_params = ty_resolve(o->params);
                    exp_ret = o->ret;
                }
            }
        } else {
            Type *r;
            Type *ps = closure_fn_sig(ex, &r);
            if (ps) {
                exp_params = ty_resolve(ps);
                exp_ret = r;
            }
        }
    }
    Env env = cx->env;
    Ctx saved = *cx;
    for (int i = 0; i < fd->params.len; i++) {
        Param *pm = fd->params.items[i];
        Type *pt = pm->ty ? conv(&env, pm->ty) : ty_var(0);
        if (exp_params && i < exp_params->nargs) {
            if (!ty_unify(pt, exp_params->args[i]))
                fatal_at(pm->pat->loc, "type mismatch in closure arguments: expected `%s`, found `%s`",
                         ty_str(exp_params->args[i]), ty_str(pt));
        }
        cl->params[i] = pt;
    }
    cl->ret = fd->ret ? conv(&env, fd->ret) : ty_var(0);
    if (exp_ret) ty_unify(cl->ret, exp_ret);
    cx->closure = cl;
    cx->ret_ty = cl->ret;
    cx->nloops = 0;
    for (int i = 0; i < fd->params.len; i++) {
        Param *pm = fd->params.items[i];
        int before = cx->in->locals.len;
        check_pat(cx, pm->pat, cl->params[i], BM_MOVE, NULL);
        for (int k = before; k < cx->in->locals.len; k++) {
            Local *l = cx->in->locals.items[k];
            l->closure = cl;
            push_local(cx, l);
        }
    }
    Type *bt = check_coerce(cx, fd->body, cl->ret);
    (void)bt;
    Scope *sc = cx->scope;
    (void)sc;
    cx->closure = saved.closure;
    cx->ret_ty = saved.ret_ty;
    cx->scope = saved.scope;
    cx->nloops = saved.nloops;
    for (int i = 0; i < saved.nloops; i++) cx->loops[i] = saved.loops[i];
    return t;
}

// ---------- coercion ----------

static void coerce(Ctx *cx, Node *e, Type *actual, Type *expected) {
    Type *a = ty_resolve(actual), *x = ty_resolve(expected);
    int mark = trail_mark();
    in_probe++;
    bool ok = ty_unify(x, a);
    in_probe--;
    if (ok) return;
    trail_undo(mark);
    Coerce *c = xmalloc(sizeof *c);
    c->src = a;
    c->target = x;
    // &mut T -> &T, and deref coercions: &String -> &str, &Vec<T> -> &[T], &Box<T> -> &T
    if ((a->kind == TY_REF) && x->kind == TY_REF && !(x->mut && !a->mut)) {
        Type *t = ty_resolve(a->args[0]);
        c->steps[0] = t;
        for (int i = 0; i < 8; i++) {
            int m = trail_mark();
            if (ty_unify(x->args[0], t)) {
                c->kind = 1;
                c->derefs = i;
                cx->in->coerce[e->id] = c;
                return;
            }
            trail_undo(m);
            // [T; N] -> [T]
            if (t->kind == TY_ARRAY) {
                Type *xi = ty_resolve(x->args[0]);
                if (xi->kind == TY_SLICE && ty_unify(xi->args[0], t->args[0])) {
                    c->kind = 2;
                    c->derefs = i;
                    cx->in->coerce[e->id] = c;
                    return;
                }
            }
            // &T -> &dyn Trait
            Type *xi = ty_resolve(x->args[0]);
            if (xi->kind == TY_DYN && i == 0 && t->kind != TY_DYN) {
                if (!type_implements(xi->dyn->trait, t, xi->dyn->args, xi->dyn->nargs, 0) && !fn_trait_of(xi->dyn->trait))
                    fatal_at(e->loc, "the trait `%s` is not implemented for `%s`", xi->dyn->trait->name, ty_str(t));
                if (fn_trait_of(xi->dyn->trait)) {
                    Type *r;
                    Type *ps = closure_fn_sig(t, &r);
                    if (ps) {
                        ty_unify(ps, xi->dyn->args[0]);
                        ty_unify(r, xi->dyn->fn_ret);
                    }
                }
                c->kind = 3;
                c->derefs = 0;
                cx->in->coerce[e->id] = c;
                return;
            }
            bool ov;
            Type *d = deref_once(cx, t, &ov);
            if (!d) break;
            c->overloaded[i + 1] = ov;
            c->steps[i + 1] = d;
            t = ty_resolve(d);
        }
    }
    // *mut T -> *const T, &T -> *const T
    if ((a->kind == TY_PTR || a->kind == TY_REF) && x->kind == TY_PTR && !x->mut && ty_unify(a->args[0], x->args[0])) {
        c->kind = 5;
        cx->in->coerce[e->id] = c;
        return;
    }
    // Box<T> -> Box<dyn Trait> (and Rc etc. with one pointer field)
    if (a->kind == TY_ADT && x->kind == TY_ADT && a->adt == x->adt && a->nargs == 1 &&
        ty_resolve(x->args[0])->kind == TY_DYN && ty_resolve(a->args[0])->kind != TY_DYN) {
        Type *xi = ty_resolve(x->args[0]), *t = ty_resolve(a->args[0]);
        if (fn_trait_of(xi->dyn->trait)) {
            Type *r;
            Type *ps = closure_fn_sig(t, &r);
            if (!ps) fatal_at(e->loc, "expected a closure, found `%s`", ty_str(t));
            unify_or_die(e->loc, xi->dyn->args[0], ps);
            unify_or_die(e->loc, xi->dyn->fn_ret, r);
        } else if (t->kind != TY_VAR && !type_implements(xi->dyn->trait, t, xi->dyn->args, xi->dyn->nargs, 0))
            fatal_at(e->loc, "the trait `%s` is not implemented for `%s`", xi->dyn->trait->name, ty_str(t));
        c->kind = 3;
        cx->in->coerce[e->id] = c;
        return;
    }
    // non-capturing closure -> fn pointer
    if (a->kind == TY_CLOSURE && x->kind == TY_FNPTR) {
        Type *r;
        Type *ps = closure_fn_sig(a, &r);
        unify_or_die(e->loc, ty_tuple(x->args, x->nargs), ps);
        unify_or_die(e->loc, x->ret, r);
        c->kind = 4;
        cx->in->coerce[e->id] = c;
        return;
    }
    mismatch(e->loc, ty_deep(x), ty_deep(a));
}

static Type *check_coerce(Ctx *cx, Node *e, Type *expected) {
    Type *t = check(cx, e, expected);
    if (expected) coerce(cx, e, t, expected);
    return expected ? expected : t;
}

// ---------- patterns ----------

static Type *lit_type(Ctx *cx, Node *lit, Type *expected) { return check(cx, lit, expected); }

static void bind_local(Ctx *cx, Node *p, Type *t, List *or_binds) {
    if (or_binds) {
        for (int i = 0; i < or_binds->len; i++) {
            Local *l = or_binds->items[i];
            if (l->name == p->name) {
                unify_or_die(p->loc, l->ty, t);
                cx->in->local[p->id] = l;
                return;
            }
        }
    }
    Local *l = new_local(cx, p->name, t, p->flags & NF_MUT, p);
    cx->in->local[p->id] = l;
}

static Type *slice_elem(Type *t) {
    t = ty_resolve(t);
    if (t->kind == TY_ARRAY || t->kind == TY_SLICE) return t->args[0];
    return NULL;
}

static void check_pat(Ctx *cx, Node *p, Type *t, int dm, List *or_binds) {
    Instance *in = cx->in;
    t = ty_resolve(t);
    // a lone identifier that names a unit variant, unit struct or constant
    if (p->kind == P_BIND && !p->a && !(p->flags & (NF_MUT | NF_REF))) {
        Def d;
        Path path = {0};
        PathSeg seg = {.name = p->name};
        list_push(&path.segs, &seg);
        if (lookup_name(cx->env.mod, p->name, 1, &d) &&
            ((d.kind == DEF_VARIANT && d.variant->kind == VK_UNIT) || (d.kind == DEF_ITEM && d.item->kind == I_CONST) ||
             (d.kind == DEF_ITEM && d.item->kind == I_STRUCT && ((Variant *)d.item->adt->variants.items[0])->kind == VK_UNIT))) {
            p->kind = P_PATH;
            p->path = xmalloc(sizeof(Path));
            PathSeg *s2 = xmalloc(sizeof(PathSeg));
            s2->name = p->name;
            list_push(&p->path->segs, s2);
        }
    }
    bool structural = p->kind == P_TUPLE || p->kind == P_TSTRUCT || p->kind == P_STRUCT || p->kind == P_SLICE ||
                      p->kind == P_PATH || p->kind == P_RANGE ||
                      (p->kind == P_LIT && p->a->kind != E_STR && p->a->kind != E_BSTR);
    if (p->kind == P_LIT && p->a->kind == E_STR) {
        // "lit" matches &str, also through more references
        int n = 0;
        while (t->kind == TY_REF && ty_resolve(t->args[0])->kind == TY_REF) {
            t = ty_resolve(t->args[0]);
            n++;
        }
        in->pderef[p->id] = n;
    }
    int derefs = 0;
    if (structural) {
        while (t->kind == TY_REF) {
            dm = (t->mut && dm != BM_REF) ? BM_MUTREF : BM_REF;
            t = ty_resolve(t->args[0]);
            derefs++;
        }
        in->pderef[p->id] = derefs;
    }
    rec(cx, p, t);
    switch (p->kind) {
    case P_WILD: case P_REST: return;
    case P_BIND: {
        Type *bt = t;
        int mode = BM_MOVE;
        if (p->flags & NF_REF) mode = (p->flags & NF_MUT) ? BM_MUTREF : BM_REF;
        else if (dm != BM_MOVE) mode = dm;
        if (mode == BM_REF) bt = ty_ref(t, false);
        else if (mode == BM_MUTREF) bt = ty_ref(t, true);
        in->bm[p->id] = mode;
        if (p->flags & NF_REF) {
            // `ref mut x`: the local itself isn't mutable
            Local *l;
            bind_local(cx, p, bt, or_binds);
            l = in->local[p->id];
            l->mut = false;
        } else bind_local(cx, p, bt, or_binds);
        if (p->a) check_pat(cx, p->a, t, dm, or_binds);
        return;
    }
    case P_LIT: {
        Type *lt = lit_type(cx, p->a, t->kind == TY_VAR && t->var_kind == VAR_GENERAL ? NULL : t);
        unify_or_die(p->loc, t, lt);
        return;
    }
    case P_RANGE: {
        Type *lt = check(cx, p->a, t);
        unify_or_die(p->loc, t, lt);
        if (p->b) unify_or_die(p->loc, t, check(cx, p->b, t));
        return;
    }
    case P_TUPLE: {
        int n = p->list.len, rest = -1;
        for (int i = 0; i < n; i++)
            if (((Node *)p->list.items[i])->kind == P_REST) rest = i;
        if (t->kind == TY_VAR) {
            if (rest >= 0) fatal_at(p->loc, "type annotations needed for this tuple pattern");
            Type *el[64];
            for (int i = 0; i < n; i++) el[i] = ty_var(0);
            unify_or_die(p->loc, t, ty_tuple(el, n));
            t = ty_resolve(t);
        }
        if (t->kind != TY_TUPLE) fatal_at(p->loc, "mismatched types: expected `%s`, found a tuple", ty_str(t));
        int fixed = rest >= 0 ? n - 1 : n;
        if (rest < 0 ? t->nargs != n : t->nargs < fixed)
            fatal_at(p->loc, "mismatched types: expected a tuple with %d elements, found one with %d elements", t->nargs, n);
        for (int i = 0, k = 0; i < n; i++) {
            Node *sp = p->list.items[i];
            if (sp->kind == P_REST) {
                k += t->nargs - fixed;
                continue;
            }
            in->field_idx[sp->id] = k;
            check_pat(cx, sp, t->args[k++], dm, or_binds);
        }
        return;
    }
    case P_PATH: {
        VPath vp;
        Node tmp = *p;
        resolve_vpath(cx, &tmp, p->path, &vp, true);
        if (vp.kind == VP_UNIT) {
            in->variant[p->id] = vp.variant;
            unify_or_die(p->loc, t, vp.adt_ty);
            return;
        }
        if (vp.kind == VP_CONST) {
            in->callee[p->id] = vp.callee;
            Sig s = callee_sig(cx, vp.callee, p->loc);
            unify_or_die(p->loc, t, s.ret);
            return;
        }
        fatal_at(p->loc, "expected unit struct, unit variant or constant");
    }
    case P_TSTRUCT: {
        VPath vp;
        Node tmp = *p;
        resolve_vpath(cx, &tmp, p->path, &vp, true);
        if (vp.kind != VP_CTOR && vp.kind != VP_UNIT) fatal_at(p->loc, "expected tuple struct or tuple variant");
        Variant *v = vp.variant;
        in->variant[p->id] = v;
        unify_or_die(p->loc, t, vp.adt_ty);
        int n = p->list.len, rest = -1;
        for (int i = 0; i < n; i++)
            if (((Node *)p->list.items[i])->kind == P_REST) rest = i;
        int nf = v->fields.len, fixed = rest >= 0 ? n - 1 : n;
        if (rest < 0 ? nf != n : nf < fixed)
            fatal_at(p->loc, "this pattern has %d field%s, but the corresponding tuple variant has %d field%s", n,
                     n == 1 ? "" : "s", nf, nf == 1 ? "" : "s");
        for (int i = 0, k = 0; i < n; i++) {
            Node *sp = p->list.items[i];
            if (sp->kind == P_REST) {
                k += nf - fixed;
                continue;
            }
            in->field_idx[sp->id] = k;
            check_pat(cx, sp, field_type(vp.adt_ty, v, k), dm, or_binds);
            k++;
        }
        return;
    }
    case P_STRUCT: {
        Variant *v = NULL;
        Type *at = NULL;
        // Path { .. }: a struct or a struct variant
        Def d;
        Path *path = p->path;
        PathSeg *s0 = path->segs.items[0];
        if (path->segs.len == 1 && s0->name == S_Self && cx->env.self_ty) {
            at = cx->env.self_ty;
            v = ty_resolve(at)->adt->variants.items[0];
        } else if (path->segs.len == 2 && s0->name == S_Self && cx->env.self_ty) {
            at = cx->env.self_ty;
            AdtDef *a = ty_resolve(at)->adt;
            for (int i = 0; i < a->variants.len; i++)
                if (((Variant *)a->variants.items[i])->name == ((PathSeg *)path->segs.items[1])->name) v = a->variants.items[i];
        } else {
            int got = resolve_path_partial(cx->env.mod, path, 0, &d, p->loc);
            if (got == path->segs.len && d.kind == DEF_VARIANT) {
                v = d.variant;
                at = variant_type(cx, v->adt, NULL, p->loc);
            } else if (got == path->segs.len && d.kind == DEF_ITEM && d.item->kind == I_STRUCT) {
                v = d.item->adt->variants.items[0];
                at = variant_type(cx, d.item->adt, path->segs.items[got - 1], p->loc);
            } else if (got == path->segs.len - 1) {
                Node tn = {0};
                tn.kind = T_PATH;
                Path tp = *path;
                tp.segs.len = got;
                tn.path = &tp;
                tn.loc = p->loc;
                at = conv(&cx->env, &tn);
                Type *ar = ty_resolve(at);
                if (ar->kind == TY_ADT)
                    for (int i = 0; i < ar->adt->variants.len; i++)
                        if (((Variant *)ar->adt->variants.items[i])->name == ((PathSeg *)path->segs.items[got])->name)
                            v = ar->adt->variants.items[i];
            }
        }
        if (!v) fatal_at(p->loc, "cannot find struct or variant for this pattern");
        in->variant[p->id] = v;
        unify_or_die(p->loc, t, at);
        for (int i = 0; i < p->list.len; i++) {
            FieldPat *fp = p->list.items[i];
            int idx = find_field(v, fp->name);
            if (idx < 0) fatal_at(fp->pat->loc, "`%s` does not have a field named `%s`", v->name, fp->name);
            in->field_idx[fp->pat->id] = idx;
            check_pat(cx, fp->pat, field_type(at, v, idx), dm, or_binds);
        }
        return;
    }
    case P_REF: {
        if (t->kind == TY_VAR) {
            Type *inner = ty_var(0);
            unify_or_die(p->loc, t, ty_ref(inner, p->flags & NF_MUT));
            t = ty_resolve(t);
        }
        if (t->kind != TY_REF) fatal_at(p->loc, "mismatched types: expected `%s`, found `&_`", ty_str(t));
        check_pat(cx, p->a, t->args[0], BM_MOVE, or_binds);
        return;
    }
    case P_OR: {
        int before = in->locals.len;
        check_pat(cx, p->list.items[0], t, dm, or_binds);
        List binds = {0};
        for (int i = before; i < in->locals.len; i++) list_push(&binds, in->locals.items[i]);
        if (or_binds)
            for (int i = 0; i < or_binds->len; i++) list_push(&binds, or_binds->items[i]);
        for (int i = 1; i < p->list.len; i++) check_pat(cx, p->list.items[i], t, dm, &binds);
        return;
    }
    case P_SLICE: {
        Type *el = slice_elem(t);
        if (!el) fatal_at(p->loc, "expected an array or slice, found `%s`", ty_str(t));
        int n = p->list.len;
        for (int i = 0; i < n; i++) {
            Node *sp = p->list.items[i];
            if (sp->kind == P_REST) continue;
            if (sp->kind == P_BIND && sp->a && sp->a->kind == P_REST) {
                // rest @ ..: a slice
                Type *st = ty_slice(el);
                Type *bt = dm == BM_MUTREF ? ty_ref(st, true) : ty_ref(st, false);
                in->bm[sp->id] = dm == BM_MOVE ? BM_REF : dm;
                rec(cx, sp, st);
                bind_local(cx, sp, bt, or_binds);
                continue;
            }
            check_pat(cx, sp, el, dm, or_binds);
        }
        return;
    }
    }
    fatal_at(p->loc, "unsupported pattern");
}

// bindings of a checked pattern, into scope
static void scope_bindings(Ctx *cx, int before) {
    for (int i = before; i < cx->in->locals.len; i++) {
        Local *l = cx->in->locals.items[i];
        if (!l->is_param || true) push_local(cx, l);
    }
}

// ---------- statements and blocks ----------

static bool diverges_ty(Type *t) { return ty_resolve(t)->kind == TY_NEVER; }

static Type *check_block_inner(Ctx *cx, Node *b, Type *expected);
static Type *check_block(Ctx *cx, Node *b, Type *expected) { return rec(cx, b, check_block_inner(cx, b, expected)); }
static Type *check_block_inner(Ctx *cx, Node *b, Type *expected) {
    Scope *saved = cx->scope;
    Env saved_env = cx->env;
    if (b->item) cx->env.mod = (Module *)b->item;  // a block with items is a scope of its own
    LoopCtx *lc = NULL;
    if (b->name) {
        lc = xmalloc(sizeof *lc);
        lc->label = b->name;
        lc->break_ty = expected ? expected : ty_var(0);
        lc->is_loop = true;
        lc->is_block = true;
        cx->loops[cx->nloops++] = lc;
    }
    bool diverges = false;
    for (int i = 0; i < b->list.len; i++) {
        Node *s = b->list.items[i];
        switch (s->kind) {
        case S_LET: {
            Type *t = s->b ? conv(&cx->env, s->b) : NULL;
            Type *it;
            if (s->c) {
                it = t ? check_coerce(cx, s->c, t) : check(cx, s->c, NULL);
                if (diverges_ty(it) && !t) it = ty_var(0);
                if (s->list.len) {
                    // let ... else { diverge }
                    Type *et = check_block(cx, s->list.items[0], NULL);
                    if (!diverges_ty(et)) fatal_at(((Node *)s->list.items[0])->loc, "`else` clause of `let...else` does not diverge");
                }
            } else it = t ? t : ty_var(0);
            int before = cx->in->locals.len;
            check_pat(cx, s->a, it, BM_MOVE, NULL);
            rec(cx, s, it);
            scope_bindings(cx, before);
            break;
        }
        case S_SEMI:
        case S_EXPR: {
            Type *t = check(cx, s->a, s->kind == S_EXPR ? T_UNIT : NULL);
            if (diverges_ty(t)) diverges = true;
            if (s->kind == S_EXPR && !diverges_ty(t)) {
                // a block-like expression statement must be ()
                Type *r = ty_resolve(t);
                if (!(r->kind == TY_VAR) && !ty_is_unit(r)) {
                    if (!ty_unify(t, T_UNIT))
                        fatal_at(s->a->loc, "mismatched types: expected `()`, found `%s` (add a `;`?)", ty_str(ty_deep(t)));
                }
            }
            break;
        }
        case S_ITEM: break;
        }
        solve_obligs(cx, false);
    }
    Type *t;
    if (b->a) {
        t = expected ? check_coerce(cx, b->a, expected) : check(cx, b->a, NULL);
    } else {
        t = diverges ? T_NEVERT : T_UNIT;
        if (expected && !diverges && !ty_unify(expected, T_UNIT)) {
            Type *x = ty_resolve(expected);
            if (x->kind != TY_NEVER) mismatch(b->loc, ty_deep(expected), T_UNIT);
        }
    }
    if (lc) {
        cx->nloops--;
        if (lc->has_break) {
            if (!diverges_ty(t)) unify_or_die(b->loc, lc->break_ty, t);
            t = lc->break_ty;
        }
    }
    cx->scope = saved;
    cx->env.mod = saved_env.mod;
    return t;
}

static LoopCtx *find_loop(Ctx *cx, const char *label, Loc loc) {
    for (int i = cx->nloops - 1; i >= 0; i--) {
        if (!label) {
            if (cx->loops[i]->is_block) continue;  // unlabeled break leaves the innermost loop
            return cx->loops[i];
        }
        if (cx->loops[i]->label == label) return cx->loops[i];
    }
    fatal_at(loc, label ? "use of undeclared label `'%s`" : "`break` outside of a loop", label ? label : "");
}

static Type *check_cond(Ctx *cx, Node *c) {
    if (c->kind == E_LET) {
        Type *t = check(cx, c->b, NULL);
        int before = cx->in->locals.len;
        check_pat(cx, c->a, t, BM_MOVE, NULL);
        scope_bindings(cx, before);
        return T_BOOL;
    }
    Type *t = check(cx, c, T_BOOL);
    unify_or_die(c->loc, T_BOOL, t);
    return T_BOOL;
}

static Type *range_type(Ctx *cx, Node *e, Type *expected) {
    const char *name;
    bool incl = e->flags & NF_INCLUSIVE;
    if (e->a && e->b) name = incl ? "RangeInclusive" : "Range";
    else if (e->a) name = "RangeFrom";
    else if (e->b) name = incl ? "RangeToInclusive" : "RangeTo";
    else return lang_ty("RangeFull", NULL);
    Type *el = NULL;
    if (expected) {
        Type *x = ty_resolve(expected);
        if (x->kind == TY_ADT && x->adt->lang && !strcmp(x->adt->lang, name)) el = x->args[0];
    }
    if (e->a) {
        Type *a = check(cx, e->a, el);
        if (!el) el = a;
        else unify_or_die(e->a->loc, el, a);
    }
    if (e->b) {
        Type *b = check(cx, e->b, el);
        if (!el) el = b;
        else unify_or_die(e->b->loc, el, b);
    }
    return lang_ty(name, el);
}

static Type *check_format(Ctx *cx, Node *e) {
    for (int i = 0; i < e->list.len; i++) {
        Node *a = e->list.items[i];
        Type *t = check(cx, a, NULL);
        (void)t;
    }
    for (int i = 0; i < e->list2.len; i++) {
        FmtPiece *pc = e->list2.items[i];
        if (pc->width_arg >= 0) unify_or_die(e->loc, T_USIZE, cx->in->ty[((Node *)e->list.items[pc->width_arg])->id]);
        if (pc->prec_arg >= 0) unify_or_die(e->loc, T_USIZE, cx->in->ty[((Node *)e->list.items[pc->prec_arg])->id]);
    }
    switch (e->op) {
    case FMT_STRING: return lang_ty("String", NULL);
    case FMT_PRINT: case FMT_EPRINT: return T_UNIT;
    case FMT_PANIC: return T_NEVERT;
    case FMT_WRITE: {
        Type *tt = check(cx, e->a, NULL);
        Pick pick;
        Adjust adj;
        if (!lookup_method(cx, tt, intern0("write_fmt_string"), e->loc, &pick, &adj))
            fatal_at(e->a->loc, "cannot write into `%s` (it needs std::fmt::Write or std::io::Write)", ty_str(ty_deep(tt)));
        Callee *c = pick_callee(cx, &pick, NULL, e->loc);
        Adjust *a = xmalloc(sizeof *a);
        *a = adj;
        cx->in->adj[e->id] = a;
        cx->in->callee[e->id] = c;
        Sig s = callee_sig(cx, c, e->loc);
        Type *recv = adj.steps[adj.derefs];
        if (adj.autoref) recv = ty_ref(recv, adj.autoref == 2);
        ty_unify(s.params[0], recv);
        return s.ret;
    }
    }
    return T_UNIT;
}

static Type *check_struct_lit(Ctx *cx, Node *e, Type *expected) {
    Path *path = e->path;
    Variant *v = NULL;
    Type *at = NULL;
    PathSeg *s0 = path->segs.items[0];
    if (s0->name == S_Self && cx->env.self_ty && path->segs.len == 1) {
        at = cx->env.self_ty;
        v = ty_resolve(at)->adt->variants.items[0];
    } else if (s0->name == S_Self && cx->env.self_ty && path->segs.len == 2) {
        at = cx->env.self_ty;
        AdtDef *a = ty_resolve(at)->adt;
        for (int i = 0; i < a->variants.len; i++)
            if (((Variant *)a->variants.items[i])->name == ((PathSeg *)path->segs.items[1])->name) v = a->variants.items[i];
    } else {
        Def d;
        int got = resolve_path_partial(cx->env.mod, path, 0, &d, e->loc);
        if (got == path->segs.len && d.kind == DEF_VARIANT) {
            v = d.variant;
            PathSeg *as = ((PathSeg *)path->segs.items[got - 1])->args.len ? path->segs.items[got - 1]
                        : got >= 2 ? path->segs.items[got - 2] : NULL;
            at = variant_type(cx, v->adt, as, e->loc);
        } else if (got == path->segs.len && d.kind == DEF_ITEM && d.item->kind == I_STRUCT) {
            v = d.item->adt->variants.items[0];
            at = variant_type(cx, d.item->adt, path->segs.items[got - 1], e->loc);
        } else if (got == path->segs.len && d.kind == DEF_ITEM && d.item->kind == I_TYPE) {
            Node tn = {0};
            tn.kind = T_PATH;
            tn.path = path;
            tn.loc = e->loc;
            at = conv(&cx->env, &tn);
            Type *ar = ty_resolve(at);
            if (ar->kind == TY_ADT && ar->adt->kind == ADT_STRUCT) v = ar->adt->variants.items[0];
        } else if (got == path->segs.len - 1) {
            Node tn = {0};
            tn.kind = T_PATH;
            Path tp = *path;
            tp.segs.len = got;
            tn.path = &tp;
            tn.loc = e->loc;
            at = conv(&cx->env, &tn);
            Type *ar = ty_resolve(at);
            if (ar->kind == TY_ADT)
                for (int i = 0; i < ar->adt->variants.len; i++)
                    if (((Variant *)ar->adt->variants.items[i])->name == ((PathSeg *)path->segs.items[got])->name)
                        v = ar->adt->variants.items[i];
        }
    }
    if (!v) fatal_at(e->loc, "cannot find struct, variant or union type `%s` in this scope",
                     ((PathSeg *)path->segs.items[path->segs.len - 1])->name);
    cx->in->variant[e->id] = v;
    if (expected) {
        int mark = trail_mark();
        if (!ty_unify(at, expected)) trail_undo(mark);
    }
    bool *seen = xmalloc(v->fields.len + 1);
    for (int i = 0; i < e->list.len; i++) {
        FieldInit *fi = e->list.items[i];
        int idx = find_field(v, fi->name);
        if (idx < 0) fatal_at(fi->loc, "struct `%s` has no field named `%s`", v->name, fi->name);
        seen[idx] = true;
        cx->in->field_idx[fi->expr->id] = idx;
        check_coerce(cx, fi->expr, field_type(at, v, idx));
    }
    if (e->a) check_coerce(cx, e->a, at);
    else
        for (int i = 0; i < v->fields.len; i++)
            if (!seen[i]) fatal_at(e->loc, "missing field `%s` in initializer of `%s`", ((FieldDef *)v->fields.items[i])->name, v->name);
    return at;
}

static Type *check_cast(Ctx *cx, Node *e) {
    Type *to = conv(&cx->env, e->b);
    Type *tr = ty_resolve(to);
    Type *hint = (tr->kind == TY_INT || tr->kind == TY_FLOAT) ? NULL : NULL;
    Type *from = check(cx, e->a, hint);
    Type *f = ty_resolve(from);
    if (f->kind == TY_VAR && f->var_kind == VAR_INT && tr->kind == TY_INT) {
        // an unsuffixed literal cast: give it the target type when it fits... Rust picks i32
        ty_unify(f, T_I32);
    }
    if (f->kind == TY_VAR && f->var_kind == VAR_FLOAT) ty_unify(f, T_F64);
    return to;
}

static Type *check_try(Ctx *cx, Node *e, Type *expected) {
    Type *t = ty_resolve(check(cx, e->a, NULL));
    if (t->kind == TY_VAR) {
        solve_obligs(cx, false);
        t = ty_resolve(t);
    }
    if (t->kind != TY_ADT || !t->adt->lang || (strcmp(t->adt->lang, "Result") && strcmp(t->adt->lang, "Option")))
        fatal_at(e->loc, "the `?` operator can only be applied to values of type `Result` or `Option`, found `%s`", ty_str(t));
    Type *rt = ty_resolve(cx->ret_ty);
    if (rt->kind == TY_VAR) {
        // closures: return the same family
        if (!strcmp(t->adt->lang, "Option")) unify_or_die(e->loc, rt, lang_ty("Option", NULL));
        else {
            Type *r = lang_ty("Result", NULL);
            ty_unify(r->args[1], t->args[1]);
            unify_or_die(e->loc, rt, r);
        }
        rt = ty_resolve(rt);
    }
    if (rt->kind != TY_ADT || rt->adt != t->adt)
        fatal_at(e->loc, "the `?` operator can only be used in a function that returns `%s`", t->adt->name);
    if (!strcmp(t->adt->lang, "Result")) {
        // Err(e) converts with From unless the types already match
        Type *fe = ty_resolve(rt->args[1]), *te = ty_resolve(t->args[1]);
        if (te->kind == TY_VAR && expected) {
            // `let a: i64 = s.parse()?`: the Ok type may decide the Err type
            int mark = trail_mark();
            if (!ty_unify(t->args[0], expected)) trail_undo(mark);
            solve_obligs(cx, false);
            te = ty_resolve(t->args[1]);
        }
        if (fe->kind == TY_VAR || te->kind == TY_VAR) ty_unify(fe, te);
    }
    return t->args[0];
}

static Type *check_for(Ctx *cx, Node *e) {
    Type *it = check(cx, e->b, NULL);
    solve_obligs(cx, false);
    TraitDef *ii = T_("IntoIterator"), *iter = T_("Iterator");
    Type *into = project(&cx->env, ii, it, NULL, 0, intern0("IntoIter"), e->b->loc);
    Type *item = project(&cx->env, iter, into, NULL, 0, intern0("Item"), e->b->loc);
    cx->in->ty[e->id] = NULL;
    // remember the iterator type for lowering: on the pattern's parent
    Scope *saved = cx->scope;
    int before = cx->in->locals.len;
    check_pat(cx, e->a, item, BM_MOVE, NULL);
    scope_bindings(cx, before);
    LoopCtx lc = {.label = e->name};
    cx->loops[cx->nloops++] = &lc;
    check_block(cx, e->c, T_UNIT);
    cx->nloops--;
    cx->scope = saved;
    // the IntoIter type, kept for lowering
    cx->in->closure[e->id] = (ClosureInfo *)into;
    return T_UNIT;
}

static Type *check_expr(Ctx *cx, Node *e, Type *expected);

static Type *check(Ctx *cx, Node *e, Type *expected) {
    if (++cx->depth > 2000) fatal_at(e->loc, "expression nests too deeply");
    Type *t = check_expr(cx, e, expected);
    cx->depth--;
    return rec(cx, e, t);
}

static Type *int_lit_type(const char *suffix, Loc loc) {
    static const char *names[] = {"i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize"};
    for (int i = 0; i < 12; i++)
        if (!strcmp(suffix, names[i])) return ty_int(i);
    if (!strcmp(suffix, "f32")) return ty_float(32);
    if (!strcmp(suffix, "f64")) return ty_float(64);
    fatal_at(loc, "invalid suffix `%s` for number literal", suffix);
}

static Type *check_expr(Ctx *cx, Node *e, Type *expected) {
    Instance *in = cx->in;
    switch (e->kind) {
    case E_INT: {
        if (e->suffix) return int_lit_type(e->suffix, e->loc);
        if (expected) {
            Type *x = ty_resolve(expected);
            if (x->kind == TY_INT || (x->kind == TY_VAR && x->var_kind == VAR_INT)) return x;
            if (x->kind == TY_FLOAT || (x->kind == TY_VAR && x->var_kind == VAR_FLOAT)) {
                // 1 where a float is expected: an error in Rust; be helpful
                fatal_at(e->loc, "mismatched types: expected `%s`, found integer (write `%llu.0`)", ty_str(x), (unsigned long long)e->ival);
            }
        }
        return ty_var(VAR_INT);
    }
    case E_FLOAT: {
        if (e->suffix) return int_lit_type(e->suffix, e->loc);
        if (expected) {
            Type *x = ty_resolve(expected);
            if (x->kind == TY_FLOAT || (x->kind == TY_VAR && x->var_kind == VAR_FLOAT)) return x;
        }
        return ty_var(VAR_FLOAT);
    }
    case E_STR: return ty_ref(T_STR, false);
    case E_BSTR: return ty_ref(ty_array(T_U8, e->slen), false);
    case E_CHAR: return T_CHAR;
    case E_BOOL: return T_BOOL;
    case E_PATH: return check_path(cx, e);
    case E_TUPLE: {
        int n = e->list.len;
        Type *el[64];
        Type *x = expected ? ty_resolve(expected) : NULL;
        for (int i = 0; i < n; i++)
            el[i] = check_coerce(cx, e->list.items[i], x && x->kind == TY_TUPLE && x->nargs == n ? x->args[i] : NULL);
        return ty_tuple(el, n);
    }
    case E_ARRAY: {
        Type *el = NULL;
        Type *x = expected ? ty_resolve(expected) : NULL;
        if (x && (x->kind == TY_ARRAY || x->kind == TY_SLICE)) el = x->args[0];
        for (int i = 0; i < e->list.len; i++) {
            Node *a = e->list.items[i];
            if (!el) el = check(cx, a, NULL);
            else check_coerce(cx, a, el);
        }
        if (!el) el = ty_var(0);
        return ty_array(el, e->list.len);
    }
    case E_ARRAY_REP: {
        Type *x = expected ? ty_resolve(expected) : NULL;
        Type *el = check(cx, e->a, x && x->kind == TY_ARRAY ? x->args[0] : NULL);
        // [x; N] with N a const generic parameter
        if (e->b->kind == E_PATH && e->b->path->segs.len == 1 && !e->b->path->global) {
            const char *nm = ((PathSeg *)e->b->path->segs.items[0])->name;
            for (int i = cx->env.n - 1; i >= 0; i--)
                if (cx->env.names[i] == nm) {
                    Type *v = ty_resolve(cx->env.types[i]);
                    check(cx, e->b, T_USIZE);
                    if (v->kind == TY_CONST) return ty_array(el, v->len);
                    return ty_array_var(el, v);
                }
        }
        int64_t n = const_eval_int(&cx->env, e->b);
        check(cx, e->b, T_USIZE);
        return ty_array(el, n);
    }
    case E_STRUCT: return check_struct_lit(cx, e, expected);
    case E_CALL: return check_call(cx, e, expected);
    case E_METHOD: return check_method(cx, e, expected);
    case E_FIELD: return check_field(cx, e);
    case E_INDEX: return check_index(cx, e);
    case E_UNARY: {
        Type *t = check(cx, e->a, expected);
        int n;
        Type *b = strip_refs(t, &n);
        if (e->op == UN_NOT && (b->kind == TY_BOOL || ty_is_int(b))) {
            in->pderef[e->id] = n;
            return b;
        }
        if (e->op == UN_NEG && is_prim_num(b)) {
            in->pderef[e->id] = n;
            return b;
        }
        if (b->kind == TY_VAR && b->var_kind == VAR_GENERAL) fatal_at(e->loc, "type annotations needed");
        in->bm[e->id] = 1;
        return project(&cx->env, T_(e->op == UN_NEG ? "Neg" : "Not"), t, NULL, 0, intern0("Output"), e->loc);
    }
    case E_DEREF: {
        Type *t = ty_resolve(check(cx, e->a, NULL));
        if (t->kind == TY_VAR) {
            solve_obligs(cx, false);
            t = ty_resolve(t);
        }
        if (t->kind == TY_REF || t->kind == TY_PTR) return t->args[0];
        bool ov;
        Type *d = deref_once(cx, t, &ov);
        if (!d) fatal_at(e->loc, "type `%s` cannot be dereferenced", ty_str(t));
        in->bm[e->id] = 1;
        return d;
    }
    case E_REF: {
        Type *x = expected ? ty_resolve(expected) : NULL;
        Type *inner_exp = x && x->kind == TY_REF ? x->args[0] : NULL;
        if (inner_exp && ty_is_unsized(inner_exp)) inner_exp = NULL;  // &[..] from an array, &str from String
        Type *t = check(cx, e->a, inner_exp);
        return ty_ref(t, e->flags & NF_MUT);
    }
    case E_BINARY: return check_binary(cx, e, expected);
    case E_AND:
    case E_OR:
        unify_or_die(e->a->loc, T_BOOL, check(cx, e->a, T_BOOL));
        unify_or_die(e->b->loc, T_BOOL, check(cx, e->b, T_BOOL));
        return T_BOOL;
    case E_ASSIGN: {
        if (e->a->kind == E_PATH && e->a->path->segs.len == 1 &&
            ((PathSeg *)e->a->path->segs.items[0])->name == intern0("_")) {
            check(cx, e->b, NULL);
            in->bm[e->id] = 1;
            return T_UNIT;
        }
        Type *lt = check(cx, e->a, NULL);
        check_coerce(cx, e->b, lt);
        return T_UNIT;
    }
    case E_OPASSIGN: {
        Type *lt = check(cx, e->a, NULL);
        int nl;
        Type *lb = strip_refs(lt, &nl);
        Type *rt = check(cx, e->b, is_prim_num(lb) && e->op != BIN_SHL && e->op != BIN_SHR ? lb : NULL);
        int nr;
        Type *rb = strip_refs(rt, &nr);
        if (is_prim_scalar(lb) && is_prim_scalar(rb) && nl == 0) {
            in->pderef[e->id] = nr << 8;
            if (e->op != BIN_SHL && e->op != BIN_SHR) unify_or_die(e->loc, lb, rb);
            return T_UNIT;
        }
        // AddAssign etc.
        in->bm[e->id] = 1;
        return T_UNIT;
    }
    case E_CAST: return check_cast(cx, e);
    case E_BLOCK: return check_block(cx, e, expected);
    case E_IF: {
        Scope *saved = cx->scope;
        check_cond(cx, e->a);
        if (!e->c) {
            Type *t = check_block(cx, e->b, T_UNIT);
            (void)t;
            cx->scope = saved;
            return T_UNIT;
        }
        Type *t1 = check_block(cx, e->b, expected);
        cx->scope = saved;
        Type *t2 = e->c->kind == E_IF ? check(cx, e->c, expected ? expected : (diverges_ty(t1) ? NULL : t1))
                                      : check(cx, e->c, expected ? expected : (diverges_ty(t1) ? NULL : t1));
        if (expected) return expected;
        if (diverges_ty(t1)) return t2;
        if (diverges_ty(t2)) return t1;
        if (!ty_unify(t1, t2)) {
            // `if` and `else` have incompatible types: try coercing else to then
            coerce(cx, e->c, t2, t1);
        }
        return t1;
    }
    case E_LET: fatal_at(e->loc, "`let` expressions are only supported in `if` and `while` conditions");
    case E_WHILE: {
        Scope *saved = cx->scope;
        check_cond(cx, e->a);
        LoopCtx lc = {.label = e->name};
        cx->loops[cx->nloops++] = &lc;
        check_block(cx, e->b, T_UNIT);
        cx->nloops--;
        cx->scope = saved;
        return T_UNIT;
    }
    case E_LOOP: {
        LoopCtx lc = {.label = e->name, .is_loop = true};
        lc.break_ty = expected ? expected : ty_var(0);
        cx->loops[cx->nloops++] = &lc;
        check_block(cx, e->b, T_UNIT);
        cx->nloops--;
        if (!lc.has_break) return T_NEVERT;
        return lc.break_ty;
    }
    case E_FOR: return check_for(cx, e);
    case E_MATCH: {
        Type *st = check(cx, e->a, NULL);
        if (ty_resolve(st)->kind == TY_VAR) solve_obligs(cx, false);
        Type *result = expected;
        bool all_diverge = true;
        for (int i = 0; i < e->list.len; i++) {
            MatchArm *arm = e->list.items[i];
            Scope *saved = cx->scope;
            int before = in->locals.len;
            check_pat(cx, arm->pat, st, BM_MOVE, NULL);
            scope_bindings(cx, before);
            if (arm->guard) check_cond(cx, arm->guard);
            Type *bt;
            if (result) bt = check_coerce(cx, arm->body, result);
            else {
                bt = check(cx, arm->body, NULL);
                if (!diverges_ty(bt)) result = bt;
            }
            if (!diverges_ty(bt)) all_diverge = false;
            cx->scope = saved;
        }
        if (all_diverge && !expected) return T_NEVERT;
        if (all_diverge && e->list.len == 0) return T_NEVERT;
        return result ? result : T_NEVERT;
    }
    case E_BREAK: {
        LoopCtx *lc = find_loop(cx, e->name, e->loc);
        lc->has_break = true;
        if (e->a) {
            if (!lc->is_loop) fatal_at(e->loc, "`break` with value from a `while` or `for` loop");
            check_coerce(cx, e->a, lc->break_ty);
        } else if (lc->is_loop && lc->break_ty) {
            if (!ty_unify(lc->break_ty, T_UNIT)) mismatch(e->loc, lc->break_ty, T_UNIT);
        }
        return T_NEVERT;
    }
    case E_CONTINUE: find_loop(cx, e->name, e->loc); return T_NEVERT;
    case E_RETURN:
        if (e->a) check_coerce(cx, e->a, cx->ret_ty);
        else if (!ty_unify(cx->ret_ty, T_UNIT)) mismatch(e->loc, cx->ret_ty, T_UNIT);
        return T_NEVERT;
    case E_CLOSURE: return check_closure(cx, e, expected);
    case E_RANGE: return range_type(cx, e, expected);
    case E_TRY: return check_try(cx, e, expected);
    case E_FORMAT: return check_format(cx, e);
    }
    fatal_at(e->loc, "unsupported expression");
}

// ---------- instances ----------

static void alloc_tables(Instance *in, int nids) {
    in->nids = nids;
    in->ty = xmalloc((nids + 1) * sizeof(Type *));
    in->callee = xmalloc((nids + 1) * sizeof(Callee *));
    in->adj = xmalloc((nids + 1) * sizeof(Adjust *));
    in->coerce = xmalloc((nids + 1) * sizeof(Coerce *));
    in->res = xmalloc((nids + 1) * sizeof(Def));
    in->local = xmalloc((nids + 1) * sizeof(Local *));
    in->cgen = xmalloc((nids + 1) * sizeof(Type *));
    in->bm = xmalloc((nids + 1) * sizeof(int));
    in->pderef = xmalloc((nids + 1) * sizeof(int));
    in->field_idx = xmalloc((nids + 1) * sizeof(int));
    in->variant = xmalloc((nids + 1) * sizeof(Variant *));
    in->closure = xmalloc((nids + 1) * sizeof(ClosureInfo *));
}

static void finalize_types(Instance *in) {
    for (int i = 0; i < in->nids; i++)
        if (in->ty[i]) ty_default_vars(in->ty[i]);
    for (int i = 0; i < in->locals.len; i++) ty_default_vars(((Local *)in->locals.items[i])->ty);
}

void infer_instance(Instance *in) {
    init_names();
    if (in->kind != INST_FN) return;  // closures are checked with their parent
    FnDecl *fd = in->fn;
    if (in->ty) return;
    if (!fd->body) {
        alloc_tables(in, 1);
        return;
    }
    alloc_tables(in, fd->nids);
    Ctx cx = {0};
    cx.in = in;
    cx.env.ctx = &cx;
    env_for_fn(&cx.env, fd, in->targs, in->ntargs, in->self_ty);
    cx.env.ctx = &cx;
    if (fd->impl && !in->self_ty) {
        // const in an impl: Self from the impl
        cx.env.self_ty = impl_self_type(fd->impl, in->targs);
    }
    // parameters
    if (fd->self_kind != SELF_NONE) {
        Type *st = self_param_type(&cx.env, fd);
        Local *l = new_local(&cx, S_self, st, fd->self_mut, NULL);
        l->is_param = true;
        push_local(&cx, l);
    }
    List param_tys = {0};
    for (int i = 0; i < fd->params.len; i++) {
        Param *pm = fd->params.items[i];
        Type *t = conv(&cx.env, pm->ty);
        list_push(&param_tys, t);
        int before = in->locals.len;
        check_pat(&cx, pm->pat, t, BM_MOVE, NULL);
        for (int k = before; k < in->locals.len; k++) ((Local *)in->locals.items[k])->is_param = true;
        scope_bindings(&cx, before);
    }
    Type *ret = fd->ret ? conv(&cx.env, fd->ret) : T_UNIT;
    cx.ret_ty = ret;
    check_coerce(&cx, fd->body, ret);
    solve_obligs(&cx, false);
    finalize_types(in);
    solve_obligs(&cx, true);
    finalize_types(in);
    solve_obligs(&cx, true);
    for (int i = 0; i < cx.obligs.len; i++) {
        Oblig *o = cx.obligs.items[i];
        if (!o->done && o->kind == OB_PROJ) {
            Type *s = ty_resolve(o->self);
            if (s->kind == TY_VAR) fatal_at(o->loc, "type annotations needed");
        }
    }
    in->ret_ty = ty_deep(ret);
}
