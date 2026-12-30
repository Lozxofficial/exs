// Generic environments, AST types to Types, impl selection, associated
// types, and the obligations inference keeps until types are known.
#include <stdlib.h>
#include <string.h>
#include "infer.h"

int in_probe;

static const char *S_Self_;
static const char *SS(void) { return S_Self_ ? S_Self_ : (S_Self_ = intern0("Self")); }

int fn_ngenerics(FnDecl *fd, int *nparent) {
    int np = 0;
    if (fd->trait) np = 1 + fd->trait->generics->params.len;
    else if (fd->impl) np = fd->impl->generics->params.len;
    if (nparent) *nparent = np;
    return np + (fd->generics ? fd->generics->params.len : 0);
}

static void env_add(Env *env, const char *name, Type *t, Generics *g) {
    if (env->n >= 64) fatal("too many generic parameters");
    env->names[env->n] = name;
    env->types[env->n] = t;
    env->gens[env->n] = g;
    env->n++;
}

void env_for_fn(Env *env, FnDecl *fd, Type **targs, int ntargs, Type *self_ty) {
    Ctx *cx = env->ctx;
    memset(env, 0, sizeof *env);
    env->ctx = cx;
    env->mod = fd->mod;
    env->self_ty = self_ty;
    int k = 0;
    if (fd->trait) env->cur_trait = fd->trait;
    if (fd->impl && fd->impl->trait_path) {
        if (!fd->impl->trait) fd->impl->trait = path_trait(fd->impl->mod, fd->impl->trait_path, fd->impl->loc);
        env->cur_trait = fd->impl->trait;
    }
    if (fd->trait) {
        if (!env->self_ty && ntargs > 0) env->self_ty = targs[0];
        k = 1;
        Generics *g = fd->trait->generics;
        for (int i = 0; i < g->params.len; i++, k++)
            env_add(env, ((GenericParam *)g->params.items[i])->name, k < ntargs ? targs[k] : ty_var(0), g);
    } else if (fd->impl) {
        Generics *g = fd->impl->generics;
        for (int i = 0; i < g->params.len; i++, k++)
            env_add(env, ((GenericParam *)g->params.items[i])->name, k < ntargs ? targs[k] : ty_var(0), g);
    }
    if (fd->generics) {
        Generics *g = fd->generics;
        for (int i = 0; i < g->params.len; i++, k++)
            env_add(env, ((GenericParam *)g->params.items[i])->name, k < ntargs ? targs[k] : ty_var(0), g);
    }
}

void env_for_impl(Env *env, ImplDef *im, Type **args) {
    Ctx *cx = env->ctx;
    memset(env, 0, sizeof *env);
    env->ctx = cx;
    env->mod = im->mod;
    if (im->trait) env->cur_trait = im->trait;
    Generics *g = im->generics;
    for (int i = 0; i < g->params.len; i++) env_add(env, ((GenericParam *)g->params.items[i])->name, args[i], g);
}

Type **fresh_impl_args(ImplDef *im) {
    int n = im->generics->params.len;
    Type **a = xmalloc((n + 1) * sizeof(Type *));
    for (int i = 0; i < n; i++) a[i] = ty_var(0);
    return a;
}

static Type *int_marker, *float_marker;

Type *impl_self_type(ImplDef *im, Type **args) {
    if (im->for_int) {
        Type *v = ty_var(VAR_INT);
        return v;
    }
    if (im->for_float) return ty_var(VAR_FLOAT);
    Env env = {0};
    env_for_impl(&env, im, args);
    Type *t = conv(&env, im->self_ty);
    return t;
}

TraitDef *path_trait(Module *m, Path *p, Loc loc) {
    Def d;
    int got = resolve_path_partial(m, p, 0, &d, loc);
    if (got != p->segs.len || d.kind != DEF_ITEM || d.item->kind != I_TRAIT) {
        PathSeg *last = p->segs.items[p->segs.len - 1];
        fatal_at(loc, "cannot find trait `%s` in this scope", last->name);
    }
    return d.item->trait;
}

static int64_t const_eval_path(Env *env, Path *p, Loc loc);

int64_t const_eval_int(Env *env, Node *e) {
    switch (e->kind) {
    case E_INT: return (int64_t)e->ival;
    case E_UNARY:
        if (e->op == UN_NEG) return -const_eval_int(env, e->a);
        return ~const_eval_int(env, e->a);
    case E_BINARY: {
        int64_t a = const_eval_int(env, e->a), b = const_eval_int(env, e->b);
        switch (e->op) {
        case BIN_ADD: return a + b;
        case BIN_SUB: return a - b;
        case BIN_MUL: return a * b;
        case BIN_DIV: return b ? a / b : 0;
        case BIN_REM: return b ? a % b : 0;
        case BIN_SHL: return a << b;
        case BIN_SHR: return a >> b;
        case BIN_AND: return a & b;
        case BIN_OR: return a | b;
        case BIN_XOR: return a ^ b;
        }
        break;
    }
    case E_CAST: return const_eval_int(env, e->a);
    case E_PATH: return const_eval_path(env, e->path, e->loc);
    case E_BLOCK:
        if (e->list.len == 0 && e->a) return const_eval_int(env, e->a);
        break;
    case E_CALL:
        // size_of::<T>()
        if (e->a->kind == E_PATH) {
            PathSeg *last = e->a->path->segs.items[e->a->path->segs.len - 1];
            if (!strcmp(last->name, "size_of") && last->args.len == 1) return ty_layout(conv(env, last->args.items[0])).size;
        }
        break;
    }
    fatal_at(e->loc, "this compiler needs a constant integer expression here");
}

static int64_t const_eval_path(Env *env, Path *p, Loc loc) {
    Def d;
    if (resolve_path_partial(env->mod, p, 1, &d, loc) == p->segs.len && d.kind == DEF_ITEM &&
        (d.item->kind == I_CONST || d.item->kind == I_STATIC)) {
        Env e2 = {0};
        e2.mod = d.item->mod;
        return const_eval_int(&e2, d.item->expr);
    }
    // usize::MAX and friends
    if (p->segs.len == 2) {
        const char *a = ((PathSeg *)p->segs.items[0])->name, *b = ((PathSeg *)p->segs.items[1])->name;
        if (!strcmp(b, "MAX") || !strcmp(b, "MIN")) {
            static const char *names[] = {"i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize"};
            for (int i = 0; i < 12; i++)
                if (!strcmp(a, names[i])) {
                    int bits = int_size(i) * 8;
                    bool sgn = i <= IK_ISIZE;
                    if (!strcmp(b, "MAX")) return sgn ? (int64_t)((1ULL << (bits - 1)) - 1) : (bits == 64 ? -1 : (int64_t)((1ULL << bits) - 1));
                    return sgn ? -(int64_t)(1ULL << (bits - 1)) : 0;
                }
        }
    }
    fatal_at(loc, "cannot evaluate this constant");
}

Type **trait_args_from_path(Env *env, TraitDef *tr, Path *p, int *n) {
    PathSeg *last = p->segs.items[p->segs.len - 1];
    int np = tr->generics->params.len;
    Type **a = xmalloc((np + 1) * sizeof(Type *));
    if (last->fn_sugar) {
        // Fn(A, B) -> C: one argument, the tuple (A, B)
        Type *ps[32];
        int k = 0;
        for (int i = 0; i < last->args.len && i < 32; i++) ps[k++] = conv(env, last->args.items[i]);
        a[0] = ty_tuple(ps, k);
        *n = np;
        return a;
    }
    for (int i = 0; i < np; i++) {
        if (i < last->args.len) a[i] = conv(env, last->args.items[i]);
        else {
            // default: Rhs = Self
            a[i] = env->self_ty ? env->self_ty : ty_var(0);
        }
    }
    *n = np;
    return a;
}

static Type *conv_path(Env *env, Node *t);

static Type *dyn_type(Env *env, List *bounds, Loc loc) {
    DynBound *d = NULL;
    for (int i = 0; i < bounds->len; i++) {
        Path *p = bounds->items[i];
        TraitDef *tr = path_trait(env->mod, p, loc);
        if (is_lang_trait(tr, "Send") || is_lang_trait(tr, "Sync")) continue;
        if (d) continue;  // extra auto traits
        d = xmalloc(sizeof *d);
        d->trait = tr;
        d->args = trait_args_from_path(env, tr, p, &d->nargs);
        PathSeg *last = p->segs.items[p->segs.len - 1];
        if (last->fn_sugar) d->fn_ret = last->fn_ret ? conv(env, last->fn_ret) : T_UNIT;
        // dyn Iterator<Item = T>
        for (int k = 0; k < last->assoc.len; k++) {
            AssocBind *ab = last->assoc.items[k];
            if (!strcmp(ab->name, "Item") || !strcmp(ab->name, "Output")) d->fn_ret = conv(env, ab->ty);
        }
    }
    if (!d) fatal_at(loc, "at least one trait is required for an object type");
    Type *r = xmalloc(sizeof(Type));
    r->kind = TY_DYN;
    r->dyn = d;
    return r;
}

static void bound_obligs(Ctx *cx, Env *env, Type *ty, List *bounds, Loc loc);
Type *conv(Env *env, Node *t) {
    switch (t->kind) {
    case T_REF: return ty_ref(conv(env, t->a), t->flags & NF_MUT);
    case T_PTR: return ty_ptr(conv(env, t->a), t->flags & NF_MUT);
    case T_SLICE: return ty_slice(conv(env, t->a));
    case T_ARRAY: {
        Type *el = conv(env, t->a);
        // a const generic parameter as the length: any length
        if (t->b->kind == E_PATH && t->b->path->segs.len == 1) {
            const char *nm = ((PathSeg *)t->b->path->segs.items[0])->name;
            for (int i = 0; i < env->n; i++)
                if (env->names[i] == nm) {
                    Type *n = ty_resolve(env->types[i]);
                    if (n->kind == TY_CONST) return ty_array(el, n->len);
                    if (n->kind == TY_VAR) return ty_array_var(el, n);
                    return ty_array(el, -1);
                }
        }
        return ty_array(el, const_eval_int(env, t->b));
    }
    case T_TUPLE: {
        Type *el[64];
        int n = t->list.len;
        if (n > 64) fatal_at(t->loc, "tuple too long");
        for (int i = 0; i < n; i++) el[i] = conv(env, t->list.items[i]);
        return ty_tuple(el, n);
    }
    case T_NEVER: return T_NEVERT;
    case T_INFER: return ty_var(0);
    case T_FN: {
        Type *ps[64];
        int n = t->list.len;
        for (int i = 0; i < n; i++) ps[i] = conv(env, t->list.items[i]);
        return ty_fnptr(ps, n, t->a ? conv(env, t->a) : T_UNIT);
    }
    case T_DYN: return dyn_type(env, &t->list, t->loc);
    case T_IMPL: {
        // return position: a fresh variable, fixed by the body
        Type *v = ty_var(0);
        // its bounds guide the body: closure parameter types, Iterator<Item = T>
        if (env->ctx) bound_obligs(env->ctx, env, v, &t->list, t->loc);
        return v;
    }
    case T_PATH: return conv_path(env, t);
    }
    fatal_at(t->loc, "unsupported type");
}

static Type *prim_type(int pk) {
    if (pk >= 100 && pk < 112) return ty_int(pk - 100);
    if (pk == 200) return ty_float(32);
    if (pk == 201) return ty_float(64);
    if (pk == TY_BOOL) return T_BOOL;
    if (pk == TY_CHAR) return T_CHAR;
    if (pk == TY_STR) return T_STR;
    return NULL;
}

static Type *adt_with_args(Env *env, AdtDef *a, PathSeg *seg, Loc loc) {
    int np = a->generics->params.len;
    Type **args = xmalloc((np + 1) * sizeof(Type *));
    int given = seg ? seg->args.len : 0;
    if (given > np) fatal_at(loc, "struct takes %d generic arguments but %d were supplied", np, given);
    for (int i = 0; i < np; i++) args[i] = i < given ? conv(env, seg->args.items[i]) : ty_var(0);
    return ty_adt(a, args, np);
}

// Finds the trait an associated type name belongs to, for a type with no
// trait given (T::Item): the bounds of a generic parameter, or any trait
// with an impl for the type.
static TraitDef *assoc_trait_for(Env *env, const char *pname, Type *base, const char *name, Loc loc) {
    if (pname == SS() && env->cur_trait) {
        TraitDef *tr = env->cur_trait;
        for (int q = 0; q < tr->assoc.len; q++)
            if (((AssocTy *)tr->assoc.items[q])->name == name) return tr;
    }
    if (pname) {
        for (int i = 0; i < env->n; i++) {
            if (env->names[i] != pname || !env->gens[i]) continue;
            Generics *g = env->gens[i];
            for (int k = 0; k < g->params.len; k++) {
                GenericParam *gp = g->params.items[k];
                if (gp->name != pname) continue;
                for (int b = 0; b < gp->bounds.len; b++) {
                    TraitDef *tr = path_trait(env->mod, gp->bounds.items[b], loc);
                    for (int q = 0; q < tr->assoc.len; q++)
                        if (((AssocTy *)tr->assoc.items[q])->name == name) return tr;
                    if (fn_trait_of(tr) && !strcmp(name, "Output")) return tr;
                }
            }
            for (int k = 0; k < g->where.len; k++) {
                WherePred *wp = g->where.items[k];
                if (wp->ty->kind != T_PATH || wp->ty->path->segs.len != 1 ||
                    ((PathSeg *)wp->ty->path->segs.items[0])->name != pname)
                    continue;
                for (int b = 0; b < wp->bounds.len; b++) {
                    TraitDef *tr = path_trait(env->mod, wp->bounds.items[b], loc);
                    for (int q = 0; q < tr->assoc.len; q++)
                        if (((AssocTy *)tr->assoc.items[q])->name == name) return tr;
                }
            }
        }
    }
    base = ty_resolve(base);
    if (base->kind == TY_DYN) {
        TraitDef *tr = base->dyn->trait;
        for (int q = 0; q < tr->assoc.len; q++)
            if (((AssocTy *)tr->assoc.items[q])->name == name) return tr;
    }
    // trait's own Self::Name inside the trait
    if (pname == SS() && env->ctx && env->ctx->in && env->ctx->in->fn && env->ctx->in->fn->trait) {
        TraitDef *tr = env->ctx->in->fn->trait;
        for (int q = 0; q < tr->assoc.len; q++)
            if (((AssocTy *)tr->assoc.items[q])->name == name) return tr;
    }
    if (base->kind != TY_VAR) {
        for (int i = 0; i < all_traits.len; i++) {
            TraitDef *tr = all_traits.items[i];
            bool has = false;
            for (int q = 0; q < tr->assoc.len; q++)
                if (((AssocTy *)tr->assoc.items[q])->name == name) has = true;
            if (!has) continue;
            if (type_implements(tr, base, NULL, 0, 0)) return tr;
        }
    }
    fatal_at(loc, "ambiguous associated type `%s` of `%s`", name, ty_str(base));
}

static Type *conv_path(Env *env, Node *t) {
    Path *p = t->path;
    Loc loc = t->loc;
    int n = p->segs.len;
    PathSeg *s0 = p->segs.items[0];
    if (p->qself) {
        Type *base = conv(env, p->qself);
        const char *name = ((PathSeg *)p->segs.items[n - 1])->name;
        TraitDef *tr;
        Type **targs = NULL;
        int nt = 0;
        if (p->qtrait) {
            tr = path_trait(env->mod, p->qtrait, loc);
            targs = trait_args_from_path(env, tr, p->qtrait, &nt);
        } else tr = assoc_trait_for(env, NULL, base, name, loc);
        return project(env, tr, base, targs, nt, name, loc);
    }
    // generic parameters and Self
    if (!p->global) {
        Type *base = NULL;
        if (s0->name == SS()) {
            if (!env->self_ty) fatal_at(loc, "`Self` is only available in impls, traits, and type definitions");
            base = env->self_ty;
        } else
            for (int i = env->n - 1; i >= 0; i--)
                if (env->names[i] == s0->name) {
                    base = env->types[i];
                    break;
                }
        if (base) {
            if (n == 1) return base;
            if (n == 2) {
                const char *name = ((PathSeg *)p->segs.items[1])->name;
                // inside a trait, Self::Name of a supertrait: <Self as Super<Args>>::Name
                if (s0->name == SS() && env->cur_trait) {
                    TraitDef *ct = env->cur_trait;
                    bool own = false;
                    for (int q = 0; q < ct->assoc.len; q++)
                        if (((AssocTy *)ct->assoc.items[q])->name == name) own = true;
                    for (int b = 0; !own && b < ct->supers.len; b++) {
                        Path *sp = ct->supers.items[b];
                        TraitDef *st = path_trait(ct->mod, sp, loc);
                        for (int q = 0; q < st->assoc.len; q++)
                            if (((AssocTy *)st->assoc.items[q])->name == name) {
                                int nt;
                                Type **ta = trait_args_from_path(env, st, sp, &nt);
                                return project(env, st, base, ta, nt, name, loc);
                            }
                    }
                }
                TraitDef *tr = assoc_trait_for(env, s0->name, base, name, loc);
                // inside the trait itself: Self::Output is <Self as Trait<Params>>::Output
                if (tr == env->cur_trait && tr->generics && tr->generics->params.len) {
                    int ng = tr->generics->params.len;
                    Type **ta = xmalloc(sizeof(Type *) * ng);
                    for (int k = 0; k < ng; k++) {
                        const char *pn = ((GenericParam *)tr->generics->params.items[k])->name;
                        ta[k] = NULL;
                        for (int i = env->n - 1; i >= 0; i--)
                            if (env->names[i] == pn) {
                                ta[k] = env->types[i];
                                break;
                            }
                    }
                    return project(env, tr, base, ta, ng, name, loc);
                }
                return project(env, tr, base, NULL, 0, name, loc);
            }
            fatal_at(loc, "unsupported type path");
        }
    }
    Def d;
    int got = resolve_path_partial(env->mod, p, 0, &d, loc);
    if (got == 0) fatal_at(loc, "cannot find type `%s` in this scope", ((PathSeg *)p->segs.items[n - 1])->name);
    PathSeg *seg = p->segs.items[got - 1];
    Type *base = NULL;
    if (d.kind == DEF_PRIM) base = prim_type(d.prim);
    else if (d.kind == DEF_ITEM) {
        Item *it = d.item;
        if (it->kind == I_STRUCT || it->kind == I_ENUM) base = adt_with_args(env, it->adt, seg, loc);
        else if (it->kind == I_TYPE) {
            Env e2 = {0};
            e2.ctx = env->ctx;
            e2.mod = it->mod;
            e2.self_ty = env->self_ty;
            Generics *g = it->generics;
            for (int i = 0; i < g->params.len; i++) {
                Type *a = i < seg->args.len ? conv(env, seg->args.items[i]) : ty_var(0);
                env_add(&e2, ((GenericParam *)g->params.items[i])->name, a, g);
            }
            base = conv(&e2, it->ty);
        } else if (it->kind == I_TRAIT) {
            // a bare trait used as a type: dyn Trait
            List l = {0};
            Path *tp = xmalloc(sizeof(Path));
            *tp = *p;
            tp->segs.len = got;
            list_push(&l, tp);
            base = dyn_type(env, &l, loc);
        }
    } else if (d.kind == DEF_VARIANT) {
        fatal_at(loc, "expected type, found variant `%s`", d.variant->name);
    } else if (d.kind == DEF_MODULE) {
        fatal_at(loc, "expected type, found module `%s`", d.mod->name);
    }
    if (!base) fatal_at(loc, "expected a type");
    if (got == n) return base;
    if (got == n - 1) {
        const char *name = ((PathSeg *)p->segs.items[n - 1])->name;
        TraitDef *tr = assoc_trait_for(env, NULL, base, name, loc);
        return project(env, tr, base, NULL, 0, name, loc);
    }
    fatal_at(loc, "unsupported type path");
}

Type *field_type(Type *adt_ty, Variant *v, int field) {
    adt_ty = ty_resolve(adt_ty);
    FieldDef *fd = v->fields.items[field];
    AdtDef *a = adt_ty->adt;
    Env env = {0};
    env.mod = a->mod;
    env.self_ty = adt_ty;
    Generics *g = a->generics;
    for (int i = 0; i < g->params.len; i++)
        env_add(&env, ((GenericParam *)g->params.items[i])->name, i < adt_ty->nargs ? adt_ty->args[i] : ty_var(0), g);
    return conv(&env, fd->ty);
}

// ---------- impls ----------

bool is_lang_trait(TraitDef *tr, const char *name) { return tr && tr->lang && !strcmp(tr->lang, name); }

TraitDef *fn_trait_of(TraitDef *tr) {
    if (is_lang_trait(tr, "Fn") || is_lang_trait(tr, "FnMut") || is_lang_trait(tr, "FnOnce")) return tr;
    return NULL;
}

FnDecl *impl_method(ImplDef *im, const char *name) {
    for (int i = 0; i < im->methods.len; i++) {
        FnDecl *f = im->methods.items[i];
        if (f->name == name) return f;
    }
    return NULL;
}

FnDecl *trait_method(TraitDef *tr, const char *name) {
    for (int i = 0; i < tr->methods.len; i++) {
        FnDecl *f = tr->methods.items[i];
        if (f->name == name) return f;
    }
    return NULL;
}

static bool supertrait_of(TraitDef *sub, TraitDef *sup, int depth) {
    if (sub == sup) return true;
    if (depth > 10) return false;
    for (int i = 0; i < sub->supers.len; i++) {
        Path *p = sub->supers.items[i];
        Def d;
        if (resolve_path_partial(sub->mod, p, 0, &d, sub->loc) == p->segs.len && d.kind == DEF_ITEM &&
            d.item->kind == I_TRAIT && supertrait_of(d.item->trait, sup, depth + 1))
            return true;
    }
    return false;
}

// Do the bounds of an impl's generic parameters hold for these arguments?
// The parts of a bound that type_implements does not check: the return
// type of Fn(A) -> B, and associated type bindings (Iterator<Item = T>).
static bool bound_bindings_hold(Env *env, Path *bp, TraitDef *tr, Type *a, Type **targs, int nt) {
    PathSeg *last = bp->segs.items[bp->segs.len - 1];
    if (last->fn_sugar) {
        Type *ret;
        Type *ps = closure_fn_sig(a, &ret);
        if (ps) {
            if (!ty_unify(ps, targs[0])) return false;
            if (!ty_unify(ret, last->fn_ret ? conv(env, last->fn_ret) : T_UNIT)) return false;
        }
        return true;
    }
    for (int k = 0; k < last->assoc.len; k++) {
        AssocBind *ab = last->assoc.items[k];
        int mark = trail_mark();
        in_probe++;
        Type *r = project(NULL, tr, a, targs, nt, ab->name, bp->segs.len ? (Loc){0} : (Loc){0});
        in_probe--;
        (void)mark;
        if (!ty_unify(r, conv(env, ab->ty))) return false;
    }
    return true;
}

static bool impl_bounds_hold(ImplDef *im, Type **args, int depth) {
    Generics *g = im->generics;
    Env env = {0};
    env_for_impl(&env, im, args);
    for (int i = 0; i < g->params.len; i++) {
        GenericParam *gp = g->params.items[i];
        Type *a = ty_resolve(args[i]);
        if (a->kind == TY_VAR && a->var_kind == VAR_GENERAL) continue;
        for (int b = 0; b < gp->bounds.len; b++) {
            Path *bp = gp->bounds.items[b];
            TraitDef *tr = path_trait(im->mod, bp, im->loc);
            if (is_lang_trait(tr, "Sized") || is_lang_trait(tr, "Send") || is_lang_trait(tr, "Sync")) continue;
            int nt;
            Type **targs = trait_args_from_path(&env, tr, bp, &nt);
            if (!type_implements(tr, a, targs, nt, depth + 1)) return false;
            if (!bound_bindings_hold(&env, bp, tr, a, targs, nt)) return false;
        }
    }
    for (int i = 0; i < g->where.len; i++) {
        WherePred *wp = g->where.items[i];
        Type *a = ty_resolve(conv(&env, wp->ty));
        if (a->kind == TY_VAR) continue;
        for (int b = 0; b < wp->bounds.len; b++) {
            Path *bp = wp->bounds.items[b];
            TraitDef *tr = path_trait(im->mod, bp, im->loc);
            if (is_lang_trait(tr, "Sized") || is_lang_trait(tr, "Send") || is_lang_trait(tr, "Sync")) continue;
            int nt;
            Type **targs = trait_args_from_path(&env, tr, bp, &nt);
            if (!type_implements(tr, a, targs, nt, depth + 1)) return false;
            if (!bound_bindings_hold(&env, bp, tr, a, targs, nt)) return false;
        }
    }
    return true;
}

static void collect_trait_impls(void) {
    static bool done;
    if (done) return;
    done = true;
    for (int i = 0; i < all_impls.len; i++) {
        ImplDef *im = all_impls.items[i];
        if (im->self_ty->kind == T_PATH && im->self_ty->path->segs.len == 1 && !im->self_ty->path->global) {
            const char *nm = ((PathSeg *)im->self_ty->path->segs.items[0])->name;
            if (!strcmp(nm, "__Int")) im->for_int = true;
            if (!strcmp(nm, "__Float")) im->for_float = true;
        }
        if (!im->trait_path) continue;
        im->trait = path_trait(im->mod, im->trait_path, im->loc);
        list_push(&im->trait->impls, im);
    }
}

static bool impl_matches(ImplDef *im, Type *self_ty, Type **trait_args, int ntargs, Type ***args_out, int depth) {
    Type **args = fresh_impl_args(im);
    Type *st = impl_self_type(im, args);
    if (!ty_unify(st, self_ty)) return false;
    if (trait_args && ntargs) {
        Env env = {0};
        env_for_impl(&env, im, args);
        env.self_ty = self_ty;
        int nt;
        Type **ia = trait_args_from_path(&env, im->trait, im->trait_path, &nt);
        for (int k = 0; k < ntargs && k < nt; k++)
            if (trait_args[k] && !ty_unify(ia[k], trait_args[k])) return false;
    }
    if (!impl_bounds_hold(im, args, depth)) return false;
    if (args_out) *args_out = args;
    return true;
}

// The impl of trait tr for self_ty (and trait arguments). With several
// candidates the choice is left until types are better known (NULL).
static ImplDef *find_impl_depth(TraitDef *tr, Type *self_ty, Type **trait_args, int ntargs, Type ***impl_args_out, int depth, int *count) {
    collect_trait_impls();
    if (depth > 8) return NULL;
    ImplDef *found = NULL;
    Type **found_args = NULL;
    int nfound = 0;
    int mark = trail_mark();
    for (int i = 0; i < tr->impls.len; i++) {
        ImplDef *im = tr->impls.items[i];
        if (im->negative) continue;
        int m = trail_mark();
        Type **args;
        if (impl_matches(im, self_ty, trait_args, ntargs, &args, depth)) {
            nfound++;
            if (!found) {
                found = im;
                found_args = args;
            }
        }
        trail_undo(m);
    }
    trail_undo(mark);
    if (count) *count = nfound;
    if (nfound != 1) {
        if (nfound > 1 && !ty_has_vars(self_ty)) {
            // trait arguments not given count as unknown
            bool tvars = tr->generics && ntargs < tr->generics->params.len;
            for (int k = 0; k < ntargs; k++)
                if (trait_args[k] && ty_has_vars(trait_args[k])) tvars = true;
            if (!tvars) {
                // fully known: the first impl that matches wins (specialization-like)
                nfound = 1;
            }
        }
        if (nfound != 1) return NULL;
    }
    // redo the match for real, keeping its bindings
    Type **args;
    if (!impl_matches(found, self_ty, trait_args, ntargs, &args, depth)) return NULL;
    (void)found_args;
    if (impl_args_out) *impl_args_out = args;
    return found;
}

void find_impl_count(TraitDef *tr, Type *self_ty, Type **trait_args, int ntargs, int *count) {
    find_impl_depth(tr, self_ty, trait_args, ntargs, NULL, 0, count);
}

ImplDef *find_impl(TraitDef *tr, Type *self_ty, Type **trait_args, int ntargs, Type ***impl_args_out) {
    return find_impl_depth(tr, self_ty, trait_args, ntargs, impl_args_out, 0, NULL);
}

bool type_implements(TraitDef *tr, Type *self_ty, Type **targs, int ntargs, int depth) {
    self_ty = ty_resolve(self_ty);
    if (is_lang_trait(tr, "Sized") || is_lang_trait(tr, "Send") || is_lang_trait(tr, "Sync")) return true;
    if (self_ty->kind == TY_VAR && self_ty->var_kind == VAR_GENERAL) return true;
    if (fn_trait_of(tr)) {
        Type *t = self_ty;
        while (t->kind == TY_REF) t = ty_resolve(t->args[0]);
        return t->kind == TY_CLOSURE || t->kind == TY_FNPTR || (t->kind == TY_DYN && fn_trait_of(t->dyn->trait));
    }
    if (self_ty->kind == TY_DYN && supertrait_of(self_ty->dyn->trait, tr, 0)) return true;
    if (is_lang_trait(tr, "Copy") && self_ty->kind != TY_ADT) return ty_is_copy(self_ty);
    int mark = trail_mark();
    int count = 0;
    in_probe++;
    find_impl_depth(tr, self_ty, targs, ntargs, NULL, depth, &count);
    in_probe--;
    trail_undo(mark);
    return count > 0;
}

// The type of <self as tr>::name.
static int proj_final;
Type *project(Env *env, TraitDef *tr, Type *self, Type **targs, int ntargs, const char *name, Loc loc) {
    if (ntargs) {
        // callers pass arrays on their stack; obligations keep them
        Type **c = xmalloc(sizeof(Type *) * ntargs);
        memcpy(c, targs, sizeof(Type *) * ntargs);
        targs = c;
    }
    self = ty_resolve(self);
    if (self->kind == TY_VAR && self->var_kind == VAR_GENERAL) {
        if (!env || !env->ctx) {
            if (in_probe) return ty_var(0);
            fatal_at(loc, "type annotations needed: cannot find `%s` of an unknown type", name);
        }
        Oblig *o = xmalloc(sizeof *o);
        o->kind = OB_PROJ;
        o->trait = tr;
        o->self = self;
        o->targs = targs;
        o->ntargs = ntargs;
        o->name = name;
        o->result = ty_var(0);
        o->loc = loc;
        add_oblig(env->ctx, o);
        return o->result;
    }
    // Fn traits: Output is the return type
    if (fn_trait_of(tr) && !strcmp(name, "Output")) {
        Type *ret;
        if (closure_fn_sig(self, &ret)) return ret;
    }
    if (self->kind == TY_DYN && self->dyn->fn_ret && (!strcmp(name, "Item") || !strcmp(name, "Output")))
        return self->dyn->fn_ret;
    // operators on primitives behind references (&u32 % 3), seen once the types are known
    if (tr->lang && !strcmp(name, "Output") && ntargs <= 1) {
        static const char *ops[] = {"Add", "Sub", "Mul", "Div", "Rem", "BitAnd", "BitOr", "BitXor", "Shl", "Shr", NULL};
        bool op = false;
        for (int k = 0; ops[k]; k++)
            if (!strcmp(tr->lang, ops[k])) op = true;
        Type *lb = self;
        int nl = 0;
        while (lb->kind == TY_REF) lb = ty_resolve(lb->args[0]), nl++;
        Type *rb = ntargs ? ty_resolve(targs[0]) : NULL;
        int nr = 0;
        while (rb && rb->kind == TY_REF) rb = ty_resolve(rb->args[0]), nr++;
        if (op && (nl || nr) && rb && (lb->kind == TY_INT || lb->kind == TY_FLOAT || lb->kind == TY_BOOL) &&
            (rb->kind == TY_INT || rb->kind == TY_FLOAT || rb->kind == TY_BOOL ||
             (rb->kind == TY_VAR && rb->var_kind != VAR_GENERAL))) {
            if (strcmp(tr->lang, "Shl") && strcmp(tr->lang, "Shr")) ty_unify(lb, rb);
            return lb;
        }
    }
    // trait arguments not given: Self::Output inside `trait Index<Idx>` etc.
    int ng = tr->generics ? tr->generics->params.len : 0;
    if (ntargs < ng) {
        Type **t2 = xmalloc(sizeof(Type *) * ng);
        for (int k = 0; k < ng; k++) t2[k] = k < ntargs && targs[k] ? targs[k] : ty_var(0);
        targs = t2;
        ntargs = ng;
    }
    Type **iargs;
    ImplDef *im = find_impl(tr, self, targs, ntargs, &iargs);
    if (!im) {
        bool vars = ty_has_vars(self);
        for (int k = 0; k < ntargs; k++)
            if (targs[k] && ty_has_vars(targs[k])) vars = true;
        if (env && env->ctx && vars && !proj_final) {
            Oblig *o = xmalloc(sizeof *o);
            o->kind = OB_PROJ;
            o->trait = tr;
            o->self = self;
            o->targs = targs;
            o->ntargs = ntargs;
            o->name = name;
            o->result = ty_var(0);
            o->loc = loc;
            add_oblig(env->ctx, o);
            return o->result;
        }
        if (in_probe) return ty_var(0);
        fatal_at(loc, "the trait `%s` is not implemented for `%s`", tr->name, ty_str(self));
    }
    for (int i = 0; i < im->assoc.len; i++) {
        AssocTy *a = im->assoc.items[i];
        if (a->name == name) {
            Env e2 = {0};
            e2.ctx = env ? env->ctx : NULL;
            env_for_impl(&e2, im, iargs);
            e2.self_ty = self;
            return conv(&e2, a->def);
        }
    }
    for (int i = 0; i < tr->assoc.len; i++) {
        AssocTy *a = tr->assoc.items[i];
        if (a->name == name && a->def) {
            Env e2 = {0};
            e2.mod = tr->mod;
            e2.self_ty = self;
            return conv(&e2, a->def);
        }
    }
    fatal_at(loc, "no associated type `%s` in the impl of `%s` for `%s`", name, tr->name, ty_str(self));
}

// The parameter tuple and return type of something callable.
Type *closure_fn_sig(Type *t, Type **ret) {
    t = ty_resolve(t);
    while (t->kind == TY_REF) t = ty_resolve(t->args[0]);
    if (t->kind == TY_CLOSURE) {
        ClosureInfo *cl = t->cl;
        *ret = cl->ret;
        return ty_tuple(cl->params, cl->nparams);
    }
    if (t->kind == TY_FNPTR) {
        *ret = t->ret;
        return ty_tuple(t->args, t->nargs);
    }
    if (t->kind == TY_DYN && t->dyn->fn_ret && fn_trait_of(t->dyn->trait)) {
        *ret = t->dyn->fn_ret;
        return t->dyn->args[0];
    }
    return NULL;
}

void add_oblig(Ctx *cx, Oblig *o) { list_push(&cx->obligs, o); }

bool solve_obligs(Ctx *cx, bool final_) {
    bool any = false, progress = true;
    // final: first solve what is known, then force the rest
    bool final = false;
    while (progress || (final_ && !final)) {
        if (!progress) {
            final = true;
            if (getenv("EXS_RUSTC_OBLIGS"))
                for (int i = 0; i < cx->obligs.len; i++) {
                    Oblig *o = cx->obligs.items[i];
                    if (o->done) continue;
                    fprintf(stderr, "pending %d line %d: %s %s", o->kind, o->loc.line, o->trait ? o->trait->name : "-", ty_str(o->self));
                    for (int k = 0; k < o->ntargs; k++) fprintf(stderr, " [%s]", ty_str(o->targs[k]));
                    if (o->kind == OB_FNBOUND) fprintf(stderr, " params %s ret %s", ty_str(o->params), ty_str(o->ret));
                    fprintf(stderr, " %s -> %s\n", o->name ? o->name : "", o->result ? ty_str(o->result) : "");
                }
        }
        progress = false;
        for (int i = 0; i < cx->obligs.len; i++) {
            Oblig *o = cx->obligs.items[i];
            if (o->done) continue;
            Type *s = ty_resolve(o->self);
            if (s->kind == TY_VAR && !(o->kind == OB_PROJ && s->var_kind != VAR_GENERAL && !final)) continue;
            if (o->kind == OB_PROJ) {
                bool tv = ty_has_vars(s);
                for (int k = 0; k < o->ntargs; k++)
                    if (o->targs[k] && ty_has_vars(o->targs[k])) tv = true;
                if (tv && !final) {
                    // try: might be unique already
                    int count = 0;
                    int mark = trail_mark();
                    in_probe++;
                    find_impl_depth(o->trait, s, o->targs, o->ntargs, NULL, 0, &count);
                    in_probe--;
                    trail_undo(mark);
                    if (count != 1 && !(fn_trait_of(o->trait))) continue;
                }
                proj_final += final;
                Type *r = project(&cx->env, o->trait, s, o->targs, o->ntargs, o->name, o->loc);
                proj_final -= final;
                if (!ty_unify(o->result, r))
                    fatal_at(o->loc, "type mismatch resolving `<%s as %s>::%s`: expected `%s`, found `%s`", ty_str(s),
                             o->trait->name, o->name, ty_str(o->result), ty_str(r));
                o->done = true;
                progress = any = true;
            } else if (o->kind == OB_TRAIT) {
                if (final) {
                    o->done = true;
                    continue;
                }
                int count = 0;
                int mark = trail_mark();
                in_probe++;
                find_impl_depth(o->trait, s, o->targs, o->ntargs, NULL, 0, &count);
                in_probe--;
                trail_undo(mark);
                if (count == 0) o->done = true;
                if (count != 1) continue;
                Type **iargs;
                in_probe++;
                find_impl(o->trait, s, o->targs, o->ntargs, &iargs);
                in_probe--;
                o->done = true;
                progress = any = true;
            } else if (o->kind == OB_FNBOUND) {
                Type *ret;
                Type *params = closure_fn_sig(s, &ret);
                if (!params) {
                    o->done = true;
                    continue;
                }
                if (!ty_unify(params, o->params))
                    fatal_at(o->loc, "type mismatch in closure arguments: expected `%s`, found `%s`", ty_str(o->params), ty_str(params));
                if (!ty_unify(ret, o->ret))
                    fatal_at(o->loc, "expected closure to return `%s`, but it returns `%s`", ty_str(o->ret), ty_str(ret));
                o->done = true;
                progress = any = true;
            }
        }
    }
    return any;
}

// Obligations from the bounds of a function's generics: F: Fn(A) -> B gives
// closures their parameter types; I: Iterator<Item = T> ties I::Item to T.
static void bound_obligs(Ctx *cx, Env *env, Type *ty, List *bounds, Loc loc) {
    for (int b = 0; b < bounds->len; b++) {
        Path *bp = bounds->items[b];
        PathSeg *last = bp->segs.items[bp->segs.len - 1];
        if (last->fn_sugar) {
            Oblig *o = xmalloc(sizeof *o);
            o->kind = OB_FNBOUND;
            o->self = ty;
            Type *ps[32];
            int k = 0;
            for (int i = 0; i < last->args.len && i < 32; i++) ps[k++] = conv(env, last->args.items[i]);
            o->params = ty_tuple(ps, k);
            o->ret = last->fn_ret ? conv(env, last->fn_ret) : T_UNIT;
            o->loc = loc;
            add_oblig(cx, o);
            continue;
        }
        if (last->assoc.len) {
            TraitDef *tr = path_trait(env->mod, bp, loc);
            int nt;
            Type **targs = trait_args_from_path(env, tr, bp, &nt);
            for (int k = 0; k < last->assoc.len; k++) {
                AssocBind *ab = last->assoc.items[k];
                Oblig *o = xmalloc(sizeof *o);
                o->kind = OB_PROJ;
                o->trait = tr;
                o->self = ty;
                o->targs = targs;
                o->ntargs = nt;
                o->name = ab->name;
                o->result = conv(env, ab->ty);
                o->loc = loc;
                add_oblig(cx, o);
            }
        } else {
            // B: FromIterator<T>: once B is known, its impl decides T
            TraitDef *tr = path_trait(env->mod, bp, loc);
            if (!tr->generics || !tr->generics->params.len) continue;
            int nt;
            Type **targs = trait_args_from_path(env, tr, bp, &nt);
            Oblig *o = xmalloc(sizeof *o);
            o->kind = OB_TRAIT;
            o->trait = tr;
            o->self = ty;
            o->targs = targs;
            o->ntargs = nt;
            o->loc = loc;
            add_oblig(cx, o);
        }
    }
}

static void generics_obligs(Ctx *cx, Env *env, Generics *g, Loc loc) {
    if (!g) return;
    for (int i = 0; i < g->params.len; i++) {
        GenericParam *gp = g->params.items[i];
        if (!gp->bounds.len) continue;
        Type *ty = NULL;
        for (int k = 0; k < env->n; k++)
            if (env->names[k] == gp->name) ty = env->types[k];
        if (ty) bound_obligs(cx, env, ty, &gp->bounds, loc);
    }
    for (int i = 0; i < g->where.len; i++) {
        WherePred *wp = g->where.items[i];
        bound_obligs(cx, env, conv(env, wp->ty), &wp->bounds, loc);
    }
}

void sig_obligations(Ctx *cx, FnDecl *fd, Type **targs, int ntargs, Type *self_ty, Loc loc) {
    Env env = {0};
    env.ctx = cx;
    env_for_fn(&env, fd, targs, ntargs, self_ty);
    generics_obligs(cx, &env, fd->generics, loc);
    if (fd->impl) generics_obligs(cx, &env, fd->impl->generics, loc);
}

// The function to call for trait method `method` on self_ty, once known.
Callee *callee_for_trait_impl(TraitDef *tr, const char *method, Type *self_ty, Type **trait_args, int ntrait_args,
                              Type **method_args, int nmethod_args, Loc loc) {
    Type **iargs;
    ImplDef *im = find_impl(tr, self_ty, trait_args, ntrait_args, &iargs);
    if (!im) return NULL;
    Callee *c = xmalloc(sizeof *c);
    c->self_ty = self_ty;
    FnDecl *f = impl_method(im, method);
    if (f) {
        int ni = im->generics->params.len;
        c->fn = f;
        c->ntargs = ni + nmethod_args;
        c->targs = xmalloc((c->ntargs + 1) * sizeof(Type *));
        for (int i = 0; i < ni; i++) c->targs[i] = iargs[i];
        for (int i = 0; i < nmethod_args; i++) c->targs[ni + i] = method_args[i];
        return c;
    }
    f = trait_method(tr, method);
    if (!f) return NULL;
    if (!f->body) fatal_at(loc, "the impl of `%s` for `%s` has no method `%s`", tr->name, ty_str(self_ty), method);
    // default method: Self, trait args, then the method's own
    Env env = {0};
    env_for_impl(&env, im, iargs);
    env.self_ty = self_ty;
    int nt;
    Type **ta = trait_args_from_path(&env, tr, im->trait_path, &nt);
    c->fn = f;
    c->ntargs = 1 + nt + nmethod_args;
    c->targs = xmalloc((c->ntargs + 1) * sizeof(Type *));
    c->targs[0] = self_ty;
    for (int i = 0; i < nt; i++) c->targs[1 + i] = ta[i];
    for (int i = 0; i < nmethod_args; i++) c->targs[1 + nt + i] = method_args[i];
    return c;
}

Type *lang_ty(const char *name, Type *arg) {
    AdtDef *a = lang_adt(name);
    int np = a->generics->params.len;
    Type *args[8];
    for (int i = 0; i < np; i++) args[i] = i == 0 && arg ? arg : ty_var(0);
    return ty_adt(a, args, np);
}

__attribute__((unused)) static void unused_markers(void) { (void)int_marker; (void)float_marker; }
