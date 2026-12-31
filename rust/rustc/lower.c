// Lowering: a checked function instance to IR. Values live in stack slots;
// a "place" is where a value is (a slot, memory behind a pointer, or a
// static), plus, for unsized places ([T], str, dyn), the length or vtable.
#include <stdlib.h>
#include <string.h>
#include "infer.h"

Blob *blobs;
int nblobs;
StaticVar *statics;
int nstatics;
static int cap_blobs;

typedef struct BlobFix {
    int blob;
    int64_t off;
    int inst;
} BlobFix;
BlobFix *blob_fixes;
int nblob_fixes;

int add_blob(const void *data, int64_t len, int64_t align) {
    if (nblobs == cap_blobs) {
        cap_blobs = cap_blobs ? cap_blobs * 2 : 64;
        blobs = xrealloc(blobs, cap_blobs * sizeof(Blob));
    }
    Blob *b = &blobs[nblobs];
    b->data = xmalloc(len + 1);
    if (data) memcpy(b->data, data, len);
    b->len = len;
    b->align = align;
    return nblobs++;
}

static void add_blob_fix(int blob, int64_t off, int inst) {
    blob_fixes = xrealloc(blob_fixes, (nblob_fixes + 1) * sizeof(BlobFix));
    blob_fixes[nblob_fixes++] = (BlobFix){blob, off, inst};
}

typedef struct LPlace {
    Opnd o;
    Opnd meta;
    bool has_meta;
    bool fat;  // addr_of result: a 16-byte pointer
} LPlace;

typedef struct LLoop {
    const char *label;
    int brk, cont;
    LPlace result;
    Type *ty;
    bool is_block;
} LLoop;

typedef struct LCtx {
    Instance *in;    // whose tables (the fn instance, also for its closures)
    Instance *self;  // being lowered
    IRFunc *f;
    ClosureInfo *cl;
    int ret_slot;    // holds the result address
    int env_slot;    // closures: holds the environment address
    Type *ret_ty;
    LLoop *loops[64];
    int nloops;
    int line;
    Loc cur_loc;  // the expression being lowered: where std calls panic from
    Env env;
} LCtx;

static LPlace lower(LCtx *lc, Node *e);
static LPlace lower_place(LCtx *lc, Node *e, bool mut);
static void lower_pat(LCtx *lc, Node *p, LPlace v, Type *t, int fail);
static LPlace lower_block(LCtx *lc, Node *b);

// ---------- IR building ----------

static int new_slot(LCtx *lc, int64_t size, int64_t align) {
    IRFunc *f = lc->f;
    if (f->nslots == f->cap_slots) {
        f->cap_slots = f->cap_slots ? f->cap_slots * 2 : 64;
        f->slots = xrealloc(f->slots, f->cap_slots * sizeof(Slot));
    }
    Slot *s = &f->slots[f->nslots];
    memset(s, 0, sizeof *s);
    s->size = size;
    s->align = align < 1 ? 1 : align;
    s->param_off = -1;
    return f->nslots++;
}

static Ins *emit(LCtx *lc, int op) {
    IRFunc *f = lc->f;
    if (f->nins == f->cap_ins) {
        f->cap_ins = f->cap_ins ? f->cap_ins * 2 : 256;
        f->ins = xrealloc(f->ins, f->cap_ins * sizeof(Ins));
    }
    Ins *i = &f->ins[f->nins++];
    memset(i, 0, sizeof *i);
    i->op = op;
    i->line = lc->line;
    return i;
}

static int new_label(LCtx *lc) { return lc->f->nlabels++; }
static void label(LCtx *lc, int l) { emit(lc, IR_LABEL)->label = l; }
static void jmp(LCtx *lc, int l) { emit(lc, IR_JMP)->label = l; }

static Opnd O_slot(int slot, int64_t off) { return (Opnd){.kind = OP_SLOT, .slot = slot, .off = off}; }
static Opnd O_imm(int64_t v) { return (Opnd){.kind = OP_IMM, .imm = v}; }
static Opnd O_off(Opnd o, int64_t off) {
    o.off += off;
    return o;
}

static LPlace P(Opnd o) { return (LPlace){.o = o}; }

static Type *R(Type *t) { return ty_resolve(t); }
static Layout L(Type *t) { return ty_layout(t); }

static LPlace tmp(LCtx *lc, Type *t) {
    Layout l = L(t);
    return P(O_slot(new_slot(lc, l.size, l.align), 0));
}

static LPlace tmp_size(LCtx *lc, int64_t size, int64_t align) { return P(O_slot(new_slot(lc, size, align), 0)); }

static void mov(LCtx *lc, Opnd dst, Opnd src, int64_t size) {
    if (size <= 0) return;
    if (src.kind == OP_NONE) return;
    Ins *i = emit(lc, IR_MOV);
    i->dst = dst;
    i->a = src;
    i->size = size;
}

static void movi(LCtx *lc, Opnd dst, int64_t v, int64_t size) {
    if (size <= 0) return;
    Ins *i = emit(lc, IR_MOV);
    i->dst = dst;
    i->a = O_imm(v);
    i->size = size;
}

// a slot holding the address of o
static Opnd lea(LCtx *lc, Opnd o) {
    int s = new_slot(lc, 8, 8);
    Ins *i = emit(lc, IR_LEA);
    i->dst = O_slot(s, 0);
    i->a = o;
    return O_slot(s, 0);
}

// the place a pointer (held at o) points to
static Opnd deref_ptr(LCtx *lc, Opnd o) {
    if (o.kind != OP_SLOT) {
        int s = new_slot(lc, 8, 8);
        mov(lc, O_slot(s, 0), o, 8);
        o = O_slot(s, 0);
    }
    return (Opnd){.kind = OP_DEREF, .slot = o.slot, .ptr_off = o.off, .off = 0};
}

// a pointer value (thin or fat) at place `ptr` -> the place it points to
static LPlace deref_value(LCtx *lc, LPlace ptr, Type *pointee) {
    LPlace r = P(deref_ptr(lc, ptr.o));
    if (ty_is_unsized(pointee)) {
        r.has_meta = true;
        r.meta = O_off(ptr.o, 8);
    }
    return r;
}

// the address of a place (a fat pointer for unsized places), in a new slot
static LPlace addr_of(LCtx *lc, LPlace p) {
    if (!p.has_meta) return P(lea(lc, p.o));
    LPlace t = tmp_size(lc, 16, 8);
    Ins *i = emit(lc, IR_LEA);
    i->dst = t.o;
    i->a = p.o;
    mov(lc, O_off(t.o, 8), p.meta, 8);
    t.fat = true;
    return t;
}

static int num_flags(Type *t) {
    t = R(t);
    if (t->kind == TY_FLOAT) return IRF_FLOAT;
    if (t->kind == TY_INT && t->ik <= IK_ISIZE) return IRF_SIGNED;
    return 0;
}

static Opnd bin(LCtx *lc, int op, Opnd a, Opnd b, Type *t) {
    int64_t size = L(t).size;
    bool cmp = op >= BIN_EQ;
    int s = new_slot(lc, cmp ? 1 : size, cmp ? 1 : L(t).align);
    Ins *i = emit(lc, IR_BIN);
    i->bop = op;
    i->dst = O_slot(s, 0);
    i->a = a;
    i->b = b;
    i->size = size;
    i->flags = num_flags(t);
    return O_slot(s, 0);
}

static Type *node_ty(LCtx *lc, Node *e) {
    Type *t = lc->in->ty[e->id];
    if (!t) fatal_at(e->loc, "internal error: no type recorded");
    return R(t);
}

static LPlace dummy(LCtx *lc) { return tmp_size(lc, 0, 1); }

// ---------- calls ----------

static Callee *concrete(Callee *c) {
    Callee *r = xmalloc(sizeof *r);
    *r = *c;
    r->targs = xmalloc((c->ntargs + 1) * sizeof(Type *));
    for (int i = 0; i < c->ntargs; i++) r->targs[i] = ty_deep(c->targs[i]);
    if (c->self_ty) r->self_ty = ty_deep(c->self_ty);
    return r;
}

static bool is_dyn_call(Callee *c) {
    return c->deferred && c->self_ty && R(c->self_ty)->kind == TY_DYN;
}

// The instance a callee names, picking the impl for trait methods now.
static Instance *callee_inst(Callee *c0, Loc loc) {
    Callee *c = concrete(c0);
    if (c->deferred && c->trait) {
        // targs: Self, trait args, own
        int nt = c->trait->generics->params.len;
        Type *self = c->targs[0];
        int own = c->ntargs - 1 - nt;
        Callee *r = callee_for_trait_impl(c->trait, c->fn->name, self, c->targs + 1, nt, c->targs + 1 + nt, own, loc);
        if (!r) fatal_at(loc, "the trait `%s` is not implemented for `%s`", c->trait->name, ty_str(self));
        c = concrete(r);
    }
    return instance_get(c, loc);
}

typedef struct Arg {
    Opnd o;
    int64_t size;
} Arg;

// call a Rust function instance; returns the result place
static Module *root_of(Module *m) {
    while (m && m->parent) m = m->parent;
    return m;
}

static int static_index(const char *path) {
    Module *m = std_root;
    const char *p = path;
    for (;;) {
        const char *sep = strstr(p, "::");
        if (!sep) break;
        Def d;
        if (!lookup_name(m, intern(p, sep - p), 0, &d) || d.kind != DEF_MODULE) fatal("prelude: no module in %s", path);
        m = d.mod;
        p = sep + 2;
    }
    Def d;
    if (!lookup_name(m, intern0(p), 1, &d) || d.kind != DEF_ITEM || d.item->kind != I_STATIC) fatal("prelude: no static %s", path);
    return d.item->index;
}

static LPlace lit_str(LCtx *lc, const char *s, int len);

// A call from the user's code into std: remember where it was made, so a
// panic inside std reports the user's line (like #[track_caller]).
static void note_caller(LCtx *lc, int inst) {
    static int s_file = -1, s_line, s_col;
    if (!lc->cur_loc.file || !lc->self || !lc->self->fn) return;
    Instance *callee = instances.items[inst];
    if (!callee->fn || root_of(callee->fn->mod) != std_root) return;
    if (root_of(lc->self->fn->mod) == std_root) return;
    if (s_file < 0) {
        s_file = static_index("panicking::__CALLER_FILE");
        s_line = static_index("panicking::__CALLER_LINE");
        s_col = static_index("panicking::__CALLER_COL");
    }
    const char *path = lc->cur_loc.file->path;
    LPlace f = lit_str(lc, path, strlen(path));
    mov(lc, (Opnd){.kind = OP_STATIC, .slot = s_file}, f.o, 16);
    movi(lc, (Opnd){.kind = OP_STATIC, .slot = s_line}, lc->cur_loc.line, 4);
    movi(lc, (Opnd){.kind = OP_STATIC, .slot = s_col}, lc->cur_loc.col, 4);
}

static LPlace call_inst(LCtx *lc, int inst, Arg *args, int nargs, Type *ret) {
    note_caller(lc, inst);
    LPlace r = tmp(lc, ret);
    Opnd ra = lea(lc, r.o);
    Ins *i = emit(lc, IR_CALL);
    i->fn = inst;
    i->nargs = nargs + 1;
    i->args = xmalloc((nargs + 2) * sizeof(IRArg));
    i->args[0] = (IRArg){.o = ra, .size = 8};
    for (int k = 0; k < nargs; k++) i->args[k + 1] = (IRArg){.o = args[k].o, .size = args[k].size};
    return r;
}

static LPlace call_ptr(LCtx *lc, Opnd fnptr, Arg *args, int nargs, Type *ret) {
    LPlace r = tmp(lc, ret);
    Opnd ra = lea(lc, r.o);
    Ins *i = emit(lc, IR_CALLI);
    i->a = fnptr;
    i->nargs = nargs + 1;
    i->args = xmalloc((nargs + 2) * sizeof(IRArg));
    i->args[0] = (IRArg){.o = ra, .size = 8};
    for (int k = 0; k < nargs; k++) i->args[k + 1] = (IRArg){.o = args[k].o, .size = args[k].size};
    return r;
}

static Callee *mk_callee(FnDecl *fd, Type **targs, int n, Type *self) {
    Callee *c = xmalloc(sizeof *c);
    c->fn = fd;
    c->targs = targs;
    c->ntargs = n;
    c->self_ty = self;
    return c;
}

// call a function from the prelude by path, e.g. "fmt::__push_lit"
static LPlace call_lang(LCtx *lc, const char *path, Type **targs, int ntargs, Arg *args, int nargs, Type *ret, Loc loc) {
    FnDecl *fd = lang_fn(path);
    Instance *in = instance_get(mk_callee(fd, targs, ntargs, NULL), loc);
    return call_inst(lc, in->idx, args, nargs, ret);
}

static Arg A(LPlace p, Type *t) { return (Arg){p.o, L(t).size}; }
static Arg A8(Opnd o) { return (Arg){o, 8}; }

static void panic_str(LCtx *lc, const char *msg, Loc loc) {
    int b = add_blob(msg, strlen(msg), 1);
    LPlace s = tmp_size(lc, 16, 8);
    Ins *i = emit(lc, IR_DATA);
    i->dst = s.o;
    i->fn = b;
    movi(lc, O_off(s.o, 8), strlen(msg), 8);
    Arg a[1] = {{s.o, 16}};
    call_lang(lc, "panicking::panic_str", NULL, 0, a, 1, T_NEVERT, loc);
    emit(lc, IR_TRAP);
}

// ---------- locals ----------

static LPlace local_place(LCtx *lc, Local *l, Loc loc) {
    // captured by the closure being lowered?
    if (lc->cl && l->closure != lc->cl) {
        ClosureInfo *cl = lc->cl;
        for (int i = 0; i < cl->captures.len; i++) {
            if (cl->captures.items[i] != l) continue;
            int64_t off = field_offset(cl->ty, 0, i);
            Opnd field = (Opnd){.kind = OP_DEREF, .slot = lc->env_slot, .ptr_off = 0, .off = off};
            LPlace p;
            if (cl->is_move) p = P(field);
            else p = P(deref_ptr(lc, field));
            if (ty_is_unsized(l->ty)) fatal_at(loc, "internal: unsized capture");
            return p;
        }
        fatal_at(loc, "internal error: `%s` is not captured", l->name);
    }
    if (l->slot == 0) {
        Layout ly = L(l->ty);
        l->slot = new_slot(lc, ly.size, ly.align) + 1;
    }
    return P(O_slot(l->slot - 1, 0));
}

// ---------- adjustments ----------

static LPlace overloaded_deref(LCtx *lc, LPlace p, Type *t, bool mut, Loc loc) {
    TraitDef *tr = lang_trait(mut ? "DerefMut" : "Deref");
    Callee *c = callee_for_trait_impl(tr, intern0(mut ? "deref_mut" : "deref"), ty_deep(t), NULL, 0, NULL, 0, loc);
    if (!c && mut) {
        tr = lang_trait("Deref");
        c = callee_for_trait_impl(tr, intern0("deref"), ty_deep(t), NULL, 0, NULL, 0, loc);
    }
    if (!c) fatal_at(loc, "cannot dereference `%s`", ty_str(t));
    Instance *in = instance_get(concrete(c), loc);
    if (!in->ty) infer_instance(in);
    Type *rt = in->ret_ty;  // &Target
    LPlace a = addr_of(lc, p);
    Arg args[1] = {{a.o, a.fat ? 16 : 8}};
    LPlace r = call_inst(lc, in->idx, args, 1, rt);
    return deref_value(lc, r, R(rt)->args[0]);
}

// apply n deref steps recorded in steps/overloaded
static LPlace apply_derefs(LCtx *lc, LPlace p, Type **steps, unsigned char *over, int n, bool mut, Loc loc) {
    for (int k = 1; k <= n; k++) {
        Type *from = R(steps[k - 1]);
        if (over[k]) p = overloaded_deref(lc, p, from, mut, loc);
        else p = deref_value(lc, p, R(from->args[0]));
    }
    return p;
}

// ---------- coercions ----------

static int vtable_for(LCtx *lc, Type *concrete_ty, Type *dyn_ty, Loc loc);

static LPlace apply_coerce(LCtx *lc, Node *e, LPlace v) {
    Coerce *c = lc->in->coerce[e->id];
    if (!c) return v;
    Type *src = R(c->src), *target = R(c->target);
    switch (c->kind) {
    case 1:
    case 2: {
        // v is &T: deref, deref more, reborrow
        LPlace p = deref_value(lc, v, R(src->args[0]));
        Type *steps[9];
        steps[0] = c->steps[0];
        for (int i = 1; i <= c->derefs; i++) steps[i] = c->steps[i];
        p = apply_derefs(lc, p, steps, c->overloaded, c->derefs, target->mut, e->loc);
        if (c->kind == 2) {
            Type *arr = R(c->steps[c->derefs]);
            LPlace r = tmp_size(lc, 16, 8);
            Ins *i = emit(lc, IR_LEA);
            i->dst = r.o;
            i->a = p.o;
            movi(lc, O_off(r.o, 8), ty_array_len(arr), 8);
            return r;
        }
        return addr_of(lc, p);
    }
    case 3: {
        // to dyn: (data pointer, vtable)
        Type *pointee;
        Opnd data;
        if (src->kind == TY_REF || src->kind == TY_PTR) {
            pointee = src->args[0];
            data = v.o;
        } else {
            // Box<T>: the box's pointer field
            pointee = src->args[0];
            data = v.o;
        }
        Type *dyn = target->kind == TY_ADT ? target->args[0] : target->args[0];
        int vt = vtable_for(lc, ty_deep(pointee), R(dyn), e->loc);
        LPlace r = tmp_size(lc, 16, 8);
        mov(lc, r.o, data, 8);
        Ins *i = emit(lc, IR_DATA);
        i->dst = O_off(r.o, 8);
        i->fn = vt;
        return r;
    }
    case 4: {
        // non-capturing closure to fn pointer
        Instance *ci = instance_closure(lc->in, src->cl);
        Instance *shim = xmalloc(sizeof(Instance));
        *shim = *ci;
        shim->key = fmt("fnptr|%s", ci->key);
        // one fn-pointer shim per closure
        static List shims;
        Instance *found = NULL;
        for (int i = 0; i < shims.len; i++)
            if (!strcmp(((Instance *)shims.items[i])->key, shim->key)) found = shims.items[i];
        if (!found) {
            shim->kind = INST_CLOSURE;
            shim->target = shim;  // marks the fn pointer convention
            shim->ir = NULL;
            shim->idx = instances.len;
            list_push(&instances, shim);
            list_push(&inst_queue, shim);
            list_push(&shims, shim);
            found = shim;
        }
        LPlace r = tmp_size(lc, 8, 8);
        Ins *i = emit(lc, IR_FNADDR);
        i->dst = r.o;
        i->fn = found->idx;
        return r;
    }
    case 5: return v;
    }
    return v;
}

static LPlace lower_coerced(LCtx *lc, Node *e) { return apply_coerce(lc, e, lower(lc, e)); }

// a copy of the value of e, coerced, for passing somewhere
static Arg arg_of(LCtx *lc, Node *e, Type *param_ty) {
    LPlace v = lower_coerced(lc, e);
    Type *t = param_ty ? param_ty : node_ty(lc, e);
    if (lc->in->coerce[e->id]) t = lc->in->coerce[e->id]->target;
    return (Arg){v.o, L(t).size};
}

// ---------- dyn ----------

static void trait_methods_flat(TraitDef *tr, List *out, List *owners, int depth) {
    for (int i = 0; i < tr->methods.len; i++) {
        list_push(out, tr->methods.items[i]);
        list_push(owners, tr);
    }
    if (depth > 8) return;
    for (int i = 0; i < tr->supers.len; i++) {
        Path *p = tr->supers.items[i];
        Def d;
        if (resolve_path_partial(tr->mod, p, 0, &d, tr->loc) == p->segs.len && d.kind == DEF_ITEM && d.item->kind == I_TRAIT)
            trait_methods_flat(d.item->trait, out, owners, depth + 1);
    }
}

static int vtable_index(TraitDef *tr, FnDecl *m) {
    List ms = {0}, ow = {0};
    trait_methods_flat(tr, &ms, &ow, 0);
    for (int i = 0; i < ms.len; i++)
        if (ms.items[i] == m) return i;
    for (int i = 0; i < ms.len; i++)
        if (((FnDecl *)ms.items[i])->name == m->name) return i;
    return -1;
}

typedef struct VT {
    const char *key;
    int blob;
} VT;
static List vtables;

static int vtable_for(LCtx *lc, Type *ct, Type *dyn, Loc loc) {
    const char *key = fmt("%s|%s", ty_mangle(ct), ty_mangle(dyn));
    for (int i = 0; i < vtables.len; i++) {
        VT *v = vtables.items[i];
        if (!strcmp(v->key, key)) return v->blob;
    }
    TraitDef *tr = dyn->dyn->trait;
    List ms = {0}, ow = {0};
    if (fn_trait_of(tr)) {
        // dyn Fn: slot 3 calls the closure
        int b = add_blob(NULL, 32, 8);
        Layout l = L(ct);
        memcpy(blobs[b].data + 8, &l.size, 8);
        memcpy(blobs[b].data + 16, &l.align, 8);
        Type *c = R(ct);
        if (c->kind != TY_CLOSURE) fatal_at(loc, "only closures can be used as `dyn Fn` here");
        Instance *ci = instance_closure(c->parent, c->cl);
        add_blob_fix(b, 24, ci->idx);
        VT *v = xmalloc(sizeof *v);
        v->key = key;
        v->blob = b;
        list_push(&vtables, v);
        return b;
    }
    trait_methods_flat(tr, &ms, &ow, 0);
    int b = add_blob(NULL, (3 + ms.len) * 8, 8);
    Layout l = L(ct);
    memcpy(blobs[b].data + 8, &l.size, 8);
    memcpy(blobs[b].data + 16, &l.align, 8);
    VT *v = xmalloc(sizeof *v);
    v->key = key;
    v->blob = b;
    list_push(&vtables, v);
    for (int i = 0; i < ms.len; i++) {
        FnDecl *m = ms.items[i];
        TraitDef *mt = ow.items[i];
        if (m->generics && m->generics->params.len) continue;
        if (m->self_kind == SELF_NONE || m->self_kind == SELF_VALUE) continue;
        Type **targs = mt == tr ? dyn->dyn->args : NULL;
        int nt = mt == tr ? dyn->dyn->nargs : 0;
        Callee *c = callee_for_trait_impl(mt, m->name, ct, targs, nt, NULL, 0, loc);
        if (!c) fatal_at(loc, "the trait `%s` is not implemented for `%s`", mt->name, ty_str(ct));
        Instance *in = instance_get(concrete(c), loc);
        add_blob_fix(b, (3 + i) * 8, in->idx);
    }
    (void)lc;
    return b;
}

// ---------- function calls ----------

static LPlace lower_intrinsic(LCtx *lc, Node *e, Callee *c, List *args, Type *ret);

static Arg recv_arg(LCtx *lc, Node *e, Node *recv) {
    Adjust *adj = lc->in->adj[e->id];
    bool mut = adj->autoref == 2;
    LPlace p;
    if (adj->derefs > 0 || adj->autoref) p = lower_place(lc, recv, mut);
    else p = lower(lc, recv);
    p = apply_derefs(lc, p, adj->steps, adj->overloaded, adj->derefs, mut, e->loc);
    Type *t = R(adj->steps[adj->derefs]);
    if (adj->autoref) {
        if (adj->unsize) {
            LPlace r = tmp_size(lc, 16, 8);
            Ins *i = emit(lc, IR_LEA);
            i->dst = r.o;
            i->a = p.o;
            movi(lc, O_off(r.o, 8), ty_array_len(t), 8);
            return (Arg){r.o, 16};
        }
        LPlace a = addr_of(lc, p);
        return (Arg){a.o, a.fat ? 16 : 8};
    }
    return (Arg){p.o, L(t).size};
}

// a call to a dyn method: args[0] is the receiver (data pointer + vtable)
static LPlace dyn_call(LCtx *lc, Callee *c, Arg *args, int nargs, Type *ret, Loc loc) {
    TraitDef *tr = R(c->self_ty)->dyn->trait;
    int idx = vtable_index(tr, c->fn);
    if (idx < 0) fatal_at(loc, "method `%s` is not in the vtable of `dyn %s`", c->fn->name, tr->name);
    Opnd recv = args[0].o;
    if (recv.kind != OP_SLOT) {
        int s = new_slot(lc, 16, 8);
        mov(lc, O_slot(s, 0), recv, 16);
        recv = O_slot(s, 0);
    }
    Opnd vt = deref_ptr(lc, O_off(recv, 8));
    Opnd fp = O_slot(new_slot(lc, 8, 8), 0);
    mov(lc, fp, O_off(vt, (3 + idx) * 8), 8);
    Arg *a2 = xmalloc((nargs + 1) * sizeof(Arg));
    a2[0] = (Arg){recv, 8};  // the data pointer is the self reference
    for (int i = 1; i < nargs; i++) a2[i] = args[i];
    return call_ptr(lc, fp, a2, nargs, ret);
}

static LPlace do_call(LCtx *lc, Node *e, Callee *c, Arg *args, int nargs, Type *ret) {
    FnDecl *fd = c->fn;
    if (is_dyn_call(c)) return dyn_call(lc, c, args, nargs, ret, e->loc);
    if (fd->is_extern) {
        // C function: scalar arguments
        LPlace r = tmp(lc, ret);
        Ins *i = emit(lc, IR_CCALL);
        i->sym = fd->link_name ? fd->link_name : fd->name;
        i->nargs = nargs;
        i->args = xmalloc((nargs + 1) * sizeof(IRArg));
        Env env = {0};
        env.mod = fd->mod;
        for (int k = 0; k < nargs; k++) {
            Type *pt = R(conv(&env, ((Param *)fd->params.items[k])->ty));
            if (L(pt).size > 8) fatal_at(e->loc, "only scalar arguments can be passed to C functions");
            i->args[k] = (IRArg){.o = args[k].o, .size = L(pt).size, .cls = pt->kind == TY_FLOAT ? CLS_FLOAT : CLS_INT,
                                 .sign = pt->kind == TY_INT && pt->ik <= IK_ISIZE};
        }
        Type *rt = R(ret);
        i->ret_size = L(rt).size;
        i->ret_cls = rt->kind == TY_FLOAT ? CLS_FLOAT : (L(rt).size == 0 || rt->kind == TY_NEVER) ? CLS_VOID : CLS_INT;
        i->dst = r.o;
        return r;
    }
    Instance *in = callee_inst(c, e->loc);
    return call_inst(lc, in->idx, args, nargs, ret);
}

static LPlace lower_call(LCtx *lc, Node *e) {
    Node *f = e->a;
    Instance *tin = lc->in;
    Type *ret = node_ty(lc, e);
    Callee *c = f->kind == E_PATH ? tin->callee[f->id] : NULL;
    if (c && c->ctor) {
        // tuple struct / variant constructor
        Type *at = ty_deep(c->ctor_ty);
        Variant *v = c->ctor;
        LPlace r = tmp(lc, at);
        if (v->adt->kind == ADT_ENUM) movi(lc, r.o, v->discr_val, enum_tag_size(at));
        for (int i = 0; i < e->list.len; i++) {
            Node *a = e->list.items[i];
            LPlace val = lower_coerced(lc, a);
            mov(lc, O_off(r.o, field_offset(at, v->index, i)), val.o, L(field_type(at, v, i)).size);
        }
        return r;
    }
    if (c && !tin->local[f->id]) {
        if (c->fn->is_intrinsic) return lower_intrinsic(lc, e, c, &e->list, ret);
        Arg *args = xmalloc((e->list.len + 1) * sizeof(Arg));
        for (int i = 0; i < e->list.len; i++) {
            Node *a = e->list.items[i];
            args[i] = arg_of(lc, a, NULL);
        }
        return do_call(lc, e, c, args, e->list.len, ret);
    }
    // calling a value
    Type *ft = node_ty(lc, f);
    LPlace fp = lower_place(lc, f, false);
    Type *t = ft;
    while (t->kind == TY_REF) {
        fp = deref_value(lc, fp, R(t->args[0]));
        t = R(t->args[0]);
    }
    if (t->kind == TY_ADT) {
        // Box<dyn Fn>
        fp = overloaded_deref(lc, fp, t, false, e->loc);
        t = R(t->args[0]);
    }
    int n = e->list.len;
    Arg *args = xmalloc((n + 2) * sizeof(Arg));
    for (int i = 0; i < n; i++) args[i + 1] = arg_of(lc, e->list.items[i], NULL);
    if (t->kind == TY_CLOSURE) {
        Instance *ci = instance_closure(t->parent, t->cl);
        args[0] = A8(lea(lc, fp.o));
        return call_inst(lc, ci->idx, args, n + 1, ret);
    }
    if (t->kind == TY_FNPTR) {
        Opnd p = fp.o;
        return call_ptr(lc, p, args + 1, n, ret);
    }
    if (t->kind == TY_DYN) {
        // fp has meta = vtable; data = fp.o
        Opnd data = lea(lc, fp.o);
        Opnd vt = deref_ptr(lc, fp.meta);
        Opnd fn = O_slot(new_slot(lc, 8, 8), 0);
        mov(lc, fn, O_off(vt, 24), 8);
        args[0] = A8(data);
        return call_ptr(lc, fn, args, n + 1, ret);
    }
    fatal_at(e->loc, "cannot call a value of type `%s`", ty_str(t));
}

static LPlace lower_method(LCtx *lc, Node *e) {
    Callee *c = lc->in->callee[e->id];
    Type *ret = node_ty(lc, e);
    int n = e->list.len;
    Arg *args = xmalloc((n + 2) * sizeof(Arg));
    args[0] = recv_arg(lc, e, e->a);
    for (int i = 0; i < n; i++) args[i + 1] = arg_of(lc, e->list.items[i], NULL);
    if (c->fn->is_intrinsic) fatal_at(e->loc, "intrinsic method");
    return do_call(lc, e, c, args, n + 1, ret);
}

// ---------- intrinsics ----------

static Type *targ(Callee *c, int i) { return ty_deep(c->targs[c->ntargs - 1 - i]); }  // own generics from the end

static LPlace lower_intrinsic(LCtx *lc, Node *e, Callee *c0, List *args, Type *ret) {
    Callee *c = concrete(c0);
    const char *n = c->fn->name;
    Loc loc = e->loc;
    LPlace r = tmp(lc, ret);
    int ng = c->fn->generics ? c->fn->generics->params.len : 0;
    Type *T0 = ng > 0 ? ty_deep(c->targs[c->ntargs - ng]) : NULL;
    Type *T1 = ng > 1 ? ty_deep(c->targs[c->ntargs - ng + 1]) : NULL;
    (void)targ;
#define ARG(i) lower_coerced(lc, (Node *)args->items[i])
    if (!strcmp(n, "size_of")) {
        movi(lc, r.o, L(T0).size, 8);
    } else if (!strcmp(n, "align_of")) {
        movi(lc, r.o, L(T0).align, 8);
    } else if (!strcmp(n, "size_of_val")) {
        // &T: sized types, slices (len * elem) and str
        LPlace p = ARG(0);
        Type *t = R(T0);
        if (t->kind == TY_SLICE) {
            Opnd sz = bin(lc, BIN_MUL, O_off(p.o, 8), O_imm(L(t->args[0]).size), T_USIZE);
            mov(lc, r.o, sz, 8);
        } else if (t->kind == TY_STR) mov(lc, r.o, O_off(p.o, 8), 8);
        else movi(lc, r.o, L(t).size, 8);
    } else if (!strcmp(n, "type_name")) {
        const char *s = ty_str(T0);
        int b = add_blob(s, strlen(s), 1);
        Ins *i = emit(lc, IR_DATA);
        i->dst = r.o;
        i->fn = b;
        movi(lc, O_off(r.o, 8), strlen(s), 8);
    } else if (!strcmp(n, "ptr_read")) {
        LPlace p = ARG(0);
        mov(lc, r.o, deref_ptr(lc, p.o), L(T0).size);
    } else if (!strcmp(n, "ptr_write")) {
        LPlace p = ARG(0);
        LPlace v = ARG(1);
        mov(lc, deref_ptr(lc, p.o), v.o, L(T0).size);
    } else if (!strcmp(n, "ptr_offset")) {
        // (p: *T, n: isize) -> *T
        LPlace p = ARG(0);
        LPlace k = ARG(1);
        Opnd scaled = bin(lc, BIN_MUL, k.o, O_imm(L(T0).size), T_ISIZE);
        Opnd sum = bin(lc, BIN_ADD, p.o, scaled, T_ISIZE);
        mov(lc, r.o, sum, 8);
    } else if (!strcmp(n, "transmute")) {
        LPlace v = ARG(0);
        int64_t s1 = L(T0).size, s2 = L(T1).size;
        mov(lc, r.o, v.o, s1 < s2 ? s1 : s2);
    } else if (!strcmp(n, "make_slice") || !strcmp(n, "make_slice_mut") || !strcmp(n, "make_str")) {
        // (ptr, len) -> fat pointer
        LPlace p = ARG(0);
        LPlace k = ARG(1);
        mov(lc, r.o, p.o, 8);
        mov(lc, O_off(r.o, 8), k.o, 8);
    } else if (!strcmp(n, "fat_ptr") || !strcmp(n, "fat_len")) {
        LPlace p = ARG(0);
        mov(lc, r.o, O_off(p.o, n[4] == 'p' ? 0 : 8), 8);
    } else if (!strcmp(n, "discriminant")) {
        // (&T) -> i64
        LPlace p = ARG(0);
        Type *t = R(T0);
        Opnd v = deref_ptr(lc, p.o);
        if (t->kind == TY_ADT && t->adt->kind == ADT_ENUM) {
            Ins *i = emit(lc, IR_CAST);
            i->dst = r.o;
            i->a = v;
            int64_t ts = enum_tag_size(t);
            i->size = ts;
            i->flags = t->adt->repr_int && t->adt->repr_int - 1 <= IK_ISIZE ? IRF_SIGNED : 0;
            if (ts >= 4 && !t->adt->repr_int) i->flags = IRF_SIGNED;
            i->size2 = 8;
            i->flags2 = IRF_SIGNED;
        } else movi(lc, r.o, 0, 8);
    } else if (!strcmp(n, "is_signed")) {
        movi(lc, r.o, R(T0)->kind == TY_INT && R(T0)->ik <= IK_ISIZE, 1);
    } else if (!strcmp(n, "int_bits")) {
        movi(lc, r.o, L(T0).size * 8, 4);
    } else if (!strcmp(n, "abort")) {
        emit(lc, IR_TRAP);
    } else if (!strcmp(n, "unreachable")) {
        emit(lc, IR_TRAP);
    } else if (!strcmp(n, "needs_drop")) {
        movi(lc, r.o, 0, 1);
    } else if (!strcmp(n, "forget") || !strcmp(n, "drop")) {
        if (args->len) ARG(0);
    } else if (!strcmp(n, "f64_to_bits") || !strcmp(n, "f64_from_bits") || !strcmp(n, "f32_to_bits") || !strcmp(n, "f32_from_bits")) {
        LPlace v = ARG(0);
        mov(lc, r.o, v.o, L(ret).size);
    } else if (!strcmp(n, "volatile_nop")) {
    } else {
        fatal_at(loc, "unknown intrinsic `%s`", n);
    }
#undef ARG
    return r;
}

// ---------- expressions ----------

static LPlace lit_str(LCtx *lc, const char *s, int len) {
    int b = add_blob(s, len, 1);
    LPlace r = tmp_size(lc, 16, 8);
    Ins *i = emit(lc, IR_DATA);
    i->dst = r.o;
    i->fn = b;
    movi(lc, O_off(r.o, 8), len, 8);
    return r;
}

static LPlace lower_path(LCtx *lc, Node *e) {
    Instance *in = lc->in;
    if (in->local[e->id]) return local_place(lc, in->local[e->id], e->loc);
    Type *t = node_ty(lc, e);
    if (in->cgen[e->id]) {
        Type *v = ty_resolve(in->cgen[e->id]);
        if (v->kind != TY_CONST) fatal_at(e->loc, "the value of const parameter is not known here");
        LPlace r = tmp(lc, t);
        movi(lc, r.o, v->len, L(t).size);
        return r;
    }
    if (in->variant[e->id] && !(in->callee[e->id] && in->callee[e->id]->ctor)) {
        Variant *v = in->variant[e->id];
        LPlace r = tmp(lc, t);
        if (v->adt->kind == ADT_ENUM) movi(lc, r.o, v->discr_val, enum_tag_size(t));
        return r;
    }
    Callee *c = in->callee[e->id];
    if (c && c->ctor) fatal_at(e->loc, "using a constructor as a function value is not supported; use a closure: |x| %s(x)", c->ctor->name);
    if (c && in->res[e->id].kind == DEF_ITEM) {
        // a constant: compute it
        Instance *ci = callee_inst(c, e->loc);
        return call_inst(lc, ci->idx, NULL, 0, t);
    }
    if (c) {
        // a function used as a value
        Instance *fi = callee_inst(c, e->loc);
        LPlace r = tmp_size(lc, 8, 8);
        Ins *i = emit(lc, IR_FNADDR);
        i->dst = r.o;
        i->fn = fi->idx;
        return r;
    }
    if (in->res[e->id].kind == DEF_ITEM && in->res[e->id].item->kind == I_STATIC) {
        Item *it = in->res[e->id].item;
        return P((Opnd){.kind = OP_STATIC, .slot = it->index});
    }
    fatal_at(e->loc, "internal error: unresolved path");
}

// places: expressions that name memory (variables, fields, derefs, indexing)
static LPlace lower_place_inner(LCtx *lc, Node *e, bool mut);
static LPlace lower_place(LCtx *lc, Node *e, bool mut) {
    Loc saved_loc = lc->cur_loc;
    if (e->loc.line) lc->cur_loc = e->loc;
    LPlace r = lower_place_inner(lc, e, mut);
    lc->cur_loc = saved_loc;
    return r;
}

static LPlace lower_place_inner(LCtx *lc, Node *e, bool mut) {
    Instance *in = lc->in;
    switch (e->kind) {
    case E_PATH: return lower_path(lc, e);
    case E_FIELD: {
        Adjust *adj = in->adj[e->id];
        LPlace p = lower_place(lc, e->a, mut);
        p = apply_derefs(lc, p, adj->steps, adj->overloaded, adj->derefs, mut, e->loc);
        Type *t = R(adj->steps[adj->derefs]);
        int idx = in->field_idx[e->id];
        p.o = O_off(p.o, field_offset(t, 0, idx));
        p.has_meta = false;
        return p;
    }
    case E_DEREF: {
        Type *t = node_ty(lc, e->a);
        if (in->bm[e->id]) {
            LPlace p = lower_place(lc, e->a, mut);
            return overloaded_deref(lc, p, t, mut, e->loc);
        }
        LPlace v = lower(lc, e->a);
        return deref_value(lc, v, R(t->args[0]));
    }
    case E_INDEX: {
        Adjust *adj = in->adj[e->id];
        LPlace base = lower_place(lc, e->a, mut);
        base = apply_derefs(lc, base, adj->steps, adj->overloaded, adj->derefs, mut, e->loc);
        Type *bt = R(adj->steps[adj->derefs]);
        if (adj->autoref == 3) {
            // Index / IndexMut
            Type *it = node_ty(lc, e->b);
            TraitDef *tr = lang_trait(mut ? "IndexMut" : "Index");
            Type *ta[1] = {ty_deep(it)};
            Callee *c = callee_for_trait_impl(tr, intern0(mut ? "index_mut" : "index"), ty_deep(bt), ta, 1, NULL, 0, e->loc);
            if (!c && mut) {
                tr = lang_trait("Index");
                c = callee_for_trait_impl(tr, intern0("index"), ty_deep(bt), ta, 1, NULL, 0, e->loc);
            }
            if (!c) fatal_at(e->loc, "cannot index `%s` by `%s`", ty_str(bt), ty_str(it));
            Instance *ci = instance_get(concrete(c), e->loc);
            if (!ci->ty) infer_instance(ci);
            LPlace a = addr_of(lc, base);
            LPlace iv = lower(lc, e->b);
            Arg args[2] = {{a.o, a.fat ? 16 : 8}, {iv.o, L(it).size}};
            Type *rt = ci->ret_ty;
            LPlace r = call_inst(lc, ci->idx, args, 2, rt);
            return deref_value(lc, r, R(R(rt)->args[0]));
        }
        // builtin: arrays and slices
        LPlace iv = lower(lc, e->b);
        Type *el = bt->args[0];
        int64_t es = L(el).size;
        Opnd len;
        Opnd ptr;
        if (bt->kind == TY_ARRAY) {
            len = O_imm(ty_array_len(bt));
            ptr = lea(lc, base.o);
        } else {
            len = base.meta;
            ptr = lea(lc, base.o);
        }
        // bounds check
        Opnd ok = bin(lc, BIN_LT, iv.o, len, T_USIZE);
        int good = new_label(lc);
        Ins *j = emit(lc, IR_JNZ);
        j->a = ok;
        j->label = good;
        {
            Arg a[2] = {{iv.o, 8}, {len, 8}};
            if (len.kind == OP_IMM) {
                Opnd l2 = O_slot(new_slot(lc, 8, 8), 0);
                movi(lc, l2, ty_array_len(bt), 8);
                a[1].o = l2;
            }
            // rustc reports a built-in index at the start of the expression
            Node *l = e;
            while ((l->kind == E_INDEX || l->kind == E_FIELD || l->kind == E_METHOD || l->kind == E_TRY) && l->a) l = l->a;
            Loc saved = lc->cur_loc;
            if (l->loc.line) lc->cur_loc = l->loc;
            call_lang(lc, "panicking::panic_bounds", NULL, 0, a, 2, T_NEVERT, e->loc);
            lc->cur_loc = saved;
            emit(lc, IR_TRAP);
        }
        label(lc, good);
        Opnd off = bin(lc, BIN_MUL, iv.o, O_imm(es), T_USIZE);
        Opnd addr = bin(lc, BIN_ADD, ptr, off, T_USIZE);
        return P(deref_ptr(lc, addr));
    }
    default: {
        // a temporary
        return lower(lc, e);
    }
    }
}

static LPlace lower_unit(LCtx *lc) { return dummy(lc); }

static Opnd cast_val(LCtx *lc, Opnd v, Type *from, Type *to) {
    from = R(from);
    to = R(to);
    int64_t fs = L(from).size, ts = L(to).size;
    int ff = num_flags(from), tf = num_flags(to);
    if (from->kind == TY_ADT && from->adt->kind == ADT_ENUM) {
        fs = enum_tag_size(from);
        ff = (from->adt->repr_int && from->adt->repr_int - 1 <= IK_ISIZE) ? IRF_SIGNED : 0;
        for (int i = 0; i < from->adt->variants.len; i++)
            if (((Variant *)from->adt->variants.items[i])->discr_val < 0) ff = IRF_SIGNED;
    }
    if (from->kind == TY_REF || from->kind == TY_PTR || from->kind == TY_FNPTR) fs = 8;
    if (to->kind == TY_PTR) ts = 8;
    int s = new_slot(lc, ts, ts > 8 ? 8 : ts);
    Ins *i = emit(lc, IR_CAST);
    i->dst = O_slot(s, 0);
    i->a = v;
    i->size = fs;
    i->flags = ff;
    i->size2 = ts;
    i->flags2 = tf;
    return O_slot(s, 0);
}

static LPlace lower_binary(LCtx *lc, Node *e) {
    Instance *in = lc->in;
    Type *rt = node_ty(lc, e);
    if (in->bm[e->id]) {
        // overloaded
        Type *lt = node_ty(lc, e->a), *rtt = node_ty(lc, e->b);
        if (e->op >= BIN_EQ) {
            int strip = in->pderef[e->id];
            LPlace a = lower_place(lc, e->a, false), b = lower_place(lc, e->b, false);
            for (int i = 0; i < strip; i++) {
                a = deref_value(lc, a, R(lt->args[0]));
                lt = R(lt->args[0]);
                b = deref_value(lc, b, R(rtt->args[0]));
                rtt = R(rtt->args[0]);
            }
            bool eq = e->op == BIN_EQ || e->op == BIN_NE;
            TraitDef *tr = lang_trait(eq ? "PartialEq" : "PartialOrd");
            const char *m = e->op == BIN_EQ ? "eq" : e->op == BIN_NE ? "ne" : e->op == BIN_LT ? "lt"
                          : e->op == BIN_LE ? "le" : e->op == BIN_GT ? "gt" : "ge";
            Type *ta[1] = {ty_deep(rtt)};
            Callee *c = callee_for_trait_impl(tr, intern0(m), ty_deep(lt), ta, 1, NULL, 0, e->loc);
            if (!c) fatal_at(e->loc, "no implementation of `%s` for `%s`", tr->name, ty_str(lt));
            Instance *ci = instance_get(concrete(c), e->loc);
            LPlace pa = addr_of(lc, a), pb = addr_of(lc, b);
            Arg args[2] = {{pa.o, pa.fat ? 16 : 8}, {pb.o, pb.fat ? 16 : 8}};
            return call_inst(lc, ci->idx, args, 2, T_BOOL);
        }
        const char *method;
        const char *trn = NULL;
        switch (e->op) {
        case BIN_ADD: trn = "Add"; method = "add"; break;
        case BIN_SUB: trn = "Sub"; method = "sub"; break;
        case BIN_MUL: trn = "Mul"; method = "mul"; break;
        case BIN_DIV: trn = "Div"; method = "div"; break;
        case BIN_REM: trn = "Rem"; method = "rem"; break;
        case BIN_AND: trn = "BitAnd"; method = "bitand"; break;
        case BIN_OR: trn = "BitOr"; method = "bitor"; break;
        case BIN_XOR: trn = "BitXor"; method = "bitxor"; break;
        case BIN_SHL: trn = "Shl"; method = "shl"; break;
        default: trn = "Shr"; method = "shr"; break;
        }
        TraitDef *tr = lang_trait(trn);
        if (in->coerce[e->b->id] && in->coerce[e->b->id]->kind && in->coerce[e->b->id]->target)
            rtt = R(in->coerce[e->b->id]->target);  // String + &String: the right side was coerced
        Type *ta[1] = {ty_deep(rtt)};
        Callee *c = callee_for_trait_impl(tr, intern0(method), ty_deep(lt), ta, 1, NULL, 0, e->loc);
        if (!c) {
            // primitives behind references, known only after inference (&u32 % 3)
            int nl = 0, nr = 0;
            Type *lb = R(lt), *rb = R(rtt);
            while (lb->kind == TY_REF) lb = R(lb->args[0]), nl++;
            while (rb->kind == TY_REF) rb = R(rb->args[0]), nr++;
            bool prim = (lb->kind == TY_INT || lb->kind == TY_FLOAT || lb->kind == TY_BOOL) &&
                        (rb->kind == TY_INT || rb->kind == TY_FLOAT || rb->kind == TY_BOOL);
            if (!prim) fatal_at(e->loc, "cannot apply `%s` to `%s` and `%s`", trn, ty_str(lt), ty_str(rtt));
            in->pderef[e->id] = nl | (nr << 8);
            goto builtin;
        }
        Instance *ci = instance_get(concrete(c), e->loc);
        LPlace a = lower(lc, e->a), b = lower_coerced(lc, e->b);
        Arg args[2] = {A(a, lt), A(b, rtt)};
        return call_inst(lc, ci->idx, args, 2, rt);
    }
builtin:;
    int nl = in->pderef[e->id] & 0xff, nr = in->pderef[e->id] >> 8;
    LPlace a = lower(lc, e->a), b = lower(lc, e->b);
    Type *lt = node_ty(lc, e->a), *btt = node_ty(lc, e->b);
    for (int i = 0; i < nl; i++) {
        a = deref_value(lc, a, R(lt->args[0]));
        lt = R(lt->args[0]);
    }
    for (int i = 0; i < nr; i++) {
        b = deref_value(lc, b, R(btt->args[0]));
        btt = R(btt->args[0]);
    }
    int op = e->op;
    Opnd bo = b.o;
    if ((op == BIN_SHL || op == BIN_SHR) && L(btt).size != L(lt).size) bo = cast_val(lc, b.o, btt, lt);
    if ((op == BIN_DIV || op == BIN_REM) && R(lt)->kind == TY_INT) {
        Opnd z = bin(lc, BIN_EQ, bo, O_imm(0), lt);
        int ok = new_label(lc);
        Ins *j = emit(lc, IR_JZ);
        j->a = z;
        j->label = ok;
        panic_str(lc, op == BIN_DIV ? "attempt to divide by zero" : "attempt to calculate the remainder with a divisor of zero", e->loc);
        label(lc, ok);
    }
    return P(bin(lc, op, a.o, bo, lt));
}

static LPlace lower_if(LCtx *lc, Node *e) {
    Type *t = node_ty(lc, e);
    LPlace r = tmp(lc, t);
    int els = new_label(lc), end = new_label(lc);
    Node *c = e->a;
    if (c->kind == E_LET) {
        Type *st = node_ty(lc, c->b);
        LPlace v = lower_place(lc, c->b, false);
        lower_pat(lc, c->a, v, st, els);
    } else {
        LPlace cv = lower(lc, c);
        Ins *j = emit(lc, IR_JZ);
        j->a = cv.o;
        j->label = els;
    }
    LPlace tv = lower_block(lc, e->b);
    if (R(lc->in->ty[e->b->id])->kind != TY_NEVER) mov(lc, r.o, tv.o, L(t).size);
    jmp(lc, end);
    label(lc, els);
    if (e->c) {
        LPlace ev = lower(lc, e->c);
        ev = apply_coerce(lc, e->c, ev);
        if (R(lc->in->ty[e->c->id])->kind != TY_NEVER) mov(lc, r.o, ev.o, L(t).size);
    }
    label(lc, end);
    return r;
}

static LPlace lower_match(LCtx *lc, Node *e) {
    Type *t = node_ty(lc, e);
    Type *st = node_ty(lc, e->a);
    LPlace v = lower_place(lc, e->a, false);
    LPlace r = tmp(lc, t);
    int end = new_label(lc);
    for (int i = 0; i < e->list.len; i++) {
        MatchArm *arm = e->list.items[i];
        int next = new_label(lc);
        lower_pat(lc, arm->pat, v, st, next);
        if (arm->guard) {
            if (arm->guard->kind == E_LET) {
                Type *gt = node_ty(lc, arm->guard->b);
                LPlace gv = lower_place(lc, arm->guard->b, false);
                lower_pat(lc, arm->guard->a, gv, gt, next);
            } else {
                LPlace g = lower(lc, arm->guard);
                Ins *j = emit(lc, IR_JZ);
                j->a = g.o;
                j->label = next;
            }
        }
        LPlace bv = lower(lc, arm->body);
        bv = apply_coerce(lc, arm->body, bv);
        if (R(lc->in->ty[arm->body->id])->kind != TY_NEVER) mov(lc, r.o, bv.o, L(t).size);
        jmp(lc, end);
        label(lc, next);
    }
    emit(lc, IR_TRAP);  // no arm matched (non-exhaustive)
    label(lc, end);
    return r;
}

static LLoop *find_lloop(LCtx *lc, const char *name) {
    for (int i = lc->nloops - 1; i >= 0; i--) {
        if (!name && lc->loops[i]->is_block) continue;
        if (!name || lc->loops[i]->label == name) return lc->loops[i];
    }
    fatal("internal error: no loop");
}

static Variant *variant_named(AdtDef *a, const char *name) {
    for (int i = 0; i < a->variants.len; i++)
        if (!strcmp(((Variant *)a->variants.items[i])->name, name)) return a->variants.items[i];
    fatal("prelude: %s has no variant %s", a->name, name);
}

static LPlace lower_for(LCtx *lc, Node *e) {
    Type *it = node_ty(lc, e->b);
    Type *into = ty_deep((Type *)lc->in->closure[e->id]);
    TraitDef *ii = lang_trait("IntoIterator"), *itr = lang_trait("Iterator");
    Callee *c1 = callee_for_trait_impl(ii, intern0("into_iter"), ty_deep(it), NULL, 0, NULL, 0, e->loc);
    if (!c1) fatal_at(e->loc, "`%s` is not an iterator", ty_str(it));
    Instance *i1 = instance_get(concrete(c1), e->loc);
    LPlace v = lower(lc, e->b);
    Arg a1[1] = {A(v, it)};
    LPlace iter = call_inst(lc, i1->idx, a1, 1, into);
    // keep the iterator in its own slot
    Callee *c2 = callee_for_trait_impl(itr, intern0("next"), into, NULL, 0, NULL, 0, e->loc);
    if (!c2) fatal_at(e->loc, "`%s` is not an iterator", ty_str(into));
    Instance *i2 = instance_get(concrete(c2), e->loc);
    if (!i2->ty) infer_instance(i2);
    Type *opt = i2->ret_ty;
    AdtDef *oa = R(opt)->adt;
    Variant *some = variant_named(oa, "Some");
    LLoop lp = {.label = e->name, .brk = new_label(lc), .cont = new_label(lc)};
    lc->loops[lc->nloops++] = &lp;
    label(lc, lp.cont);
    Opnd ia = lea(lc, iter.o);
    Arg a2[1] = {A8(ia)};
    LPlace nx = call_inst(lc, i2->idx, a2, 1, opt);
    Opnd is_some = bin(lc, BIN_EQ, nx.o, O_imm(some->discr_val), ty_int(enum_tag_size(opt) == 1 ? IK_U8 : enum_tag_size(opt) == 4 ? IK_U32 : IK_U64));
    Ins *j = emit(lc, IR_JZ);
    j->a = is_some;
    j->label = lp.brk;
    Type *item = field_type(R(opt), some, 0);
    LPlace payload = P(O_off(nx.o, field_offset(R(opt), some->index, 0)));
    lower_pat(lc, e->a, payload, item, lp.brk);
    lower_block(lc, e->c);
    jmp(lc, lp.cont);
    label(lc, lp.brk);
    lc->nloops--;
    return lower_unit(lc);
}

static LPlace lower_try(LCtx *lc, Node *e) {
    Type *t = node_ty(lc, e->a);
    LPlace v = lower_place(lc, e->a, false);
    AdtDef *a = R(t)->adt;
    bool is_result = !strcmp(a->lang, "Result");
    Variant *okv = variant_named(a, is_result ? "Ok" : "Some");
    Variant *errv = is_result ? variant_named(a, "Err") : variant_named(a, "None");
    int64_t ts = enum_tag_size(t);
    Opnd isok = bin(lc, BIN_EQ, v.o, O_imm(okv->discr_val), ty_int(ts == 1 ? IK_U8 : ts == 4 ? IK_U32 : IK_U64));
    int ok = new_label(lc);
    Ins *j = emit(lc, IR_JNZ);
    j->a = isok;
    j->label = ok;
    // early return
    Type *rt = R(lc->ret_ty);
    Opnd retp = deref_ptr(lc, O_slot(lc->ret_slot, 0));
    movi(lc, retp, errv->discr_val, enum_tag_size(rt));
    if (is_result) {
        Type *e1 = field_type(R(t), errv, 0), *e2 = field_type(rt, errv, 0);
        LPlace ev = P(O_off(v.o, field_offset(R(t), errv->index, 0)));
        if (!ty_equal(e1, e2)) {
            TraitDef *from = lang_trait("From");
            Type *ta[1] = {ty_deep(e1)};
            Callee *c = callee_for_trait_impl(from, intern0("from"), ty_deep(e2), ta, 1, NULL, 0, e->loc);
            if (!c) fatal_at(e->loc, "`?` couldn't convert the error to `%s` (no From<%s>)", ty_str(e2), ty_str(e1));
            Instance *ci = instance_get(concrete(c), e->loc);
            Arg args[1] = {A(ev, e1)};
            ev = call_inst(lc, ci->idx, args, 1, e2);
        }
        mov(lc, O_off(retp, field_offset(rt, errv->index, 0)), ev.o, L(e2).size);
    }
    emit(lc, IR_RET);
    label(lc, ok);
    return P(O_off(v.o, field_offset(R(t), okv->index, 0)));
}

static LPlace lower_closure(LCtx *lc, Node *e) {
    ClosureInfo *cl = lc->in->closure[e->id];
    Type *ct = cl->ty;
    LPlace r = tmp(lc, ct);
    for (int i = 0; i < cl->captures.len; i++) {
        Local *l = cl->captures.items[i];
        LPlace p = local_place(lc, l, e->loc);
        int64_t off = field_offset(ct, 0, i);
        if (cl->is_move) mov(lc, O_off(r.o, off), p.o, L(l->ty).size);
        else {
            Opnd a = lea(lc, p.o);
            mov(lc, O_off(r.o, off), a, 8);
        }
    }
    instance_closure(lc->in, cl);
    return r;
}

// the String-building calls behind format!, println!, write!...
static LPlace lower_format(LCtx *lc, Node *e) {
    Loc loc = e->loc;
    Type *str_ty = lang_ty("String", NULL);
    LPlace s = call_lang(lc, "fmt::__new_string", NULL, 0, NULL, 0, str_ty, loc);
    Opnd sa = lea(lc, s.o);
    // evaluate the arguments once, in order
    int na = e->list.len;
    LPlace *vals = xmalloc((na + 1) * sizeof(LPlace));
    for (int i = 0; i < na; i++) vals[i] = lower_place(lc, e->list.items[i], false);
    for (int i = 0; i < e->list2.len; i++) {
        FmtPiece *pc = e->list2.items[i];
        if (pc->arg < 0) {
            LPlace lit = lit_str(lc, pc->lit, pc->litlen);
            Arg a[2] = {A8(sa), {lit.o, 16}};
            call_lang(lc, "fmt::__push_lit", NULL, 0, a, 2, T_UNIT, loc);
            continue;
        }
        Node *an = e->list.items[pc->arg];
        Type *at = ty_deep(node_ty(lc, an));
        const char *fn;
        switch (pc->trait) {
        case '?': fn = "fmt::__fmt_debug"; break;
        case 'x': fn = "fmt::__fmt_lower_hex"; break;
        case 'X': fn = "fmt::__fmt_upper_hex"; break;
        case 'b': fn = "fmt::__fmt_binary"; break;
        case 'o': fn = "fmt::__fmt_octal"; break;
        case 'e': fn = "fmt::__fmt_lower_exp"; break;
        case 'E': fn = "fmt::__fmt_upper_exp"; break;
        default: fn = "fmt::__fmt_display"; break;
        }
        LPlace ap = addr_of(lc, vals[pc->arg]);
        // spec: fill (char), align (u8), flags (u32), width (usize), prec (usize)
        Opnd fill = O_slot(new_slot(lc, 4, 4), 0);
        movi(lc, fill, (uint8_t)pc->fill, 4);
        Opnd align = O_slot(new_slot(lc, 1, 1), 0);
        movi(lc, align, pc->align == '<' ? 1 : pc->align == '>' ? 2 : pc->align == '^' ? 3 : 0, 1);
        Opnd flags = O_slot(new_slot(lc, 4, 4), 0);
        int fl = pc->flags;
        if (pc->width >= 0 || pc->width_arg >= 0) fl |= 16;
        if (pc->prec >= 0 || pc->prec_arg >= 0) fl |= 32;
        movi(lc, flags, fl, 4);
        Opnd width = O_slot(new_slot(lc, 8, 8), 0);
        if (pc->width_arg >= 0) mov(lc, width, vals[pc->width_arg].o, 8);
        else movi(lc, width, pc->width < 0 ? 0 : pc->width, 8);
        Opnd prec = O_slot(new_slot(lc, 8, 8), 0);
        if (pc->prec_arg >= 0) mov(lc, prec, vals[pc->prec_arg].o, 8);
        else movi(lc, prec, pc->prec < 0 ? 0 : pc->prec, 8);
        Arg a[7] = {A8(sa), {ap.o, ap.fat ? 16 : 8}, {fill, 4}, {align, 1}, {flags, 4}, {width, 8}, {prec, 8}};
        Type *targs[1] = {at};
        call_lang(lc, fn, targs, 1, a, 7, T_UNIT, loc);
    }
    switch (e->op) {
    case FMT_STRING: return s;
    case FMT_PRINT:
    case FMT_EPRINT: {
        Opnd nl = O_slot(new_slot(lc, 1, 1), 0);
        movi(lc, nl, (e->flags & NF_NEWLINE) ? 1 : 0, 1);
        Opnd err = O_slot(new_slot(lc, 1, 1), 0);
        movi(lc, err, e->op == FMT_EPRINT, 1);
        Arg a[3] = {A8(sa), {nl, 1}, {err, 1}};
        call_lang(lc, "fmt::__print", NULL, 0, a, 3, T_UNIT, loc);
        return lower_unit(lc);
    }
    case FMT_PANIC: {
        LPlace file = lit_str(lc, loc.file ? loc.file->path : "main.rs", strlen(loc.file ? loc.file->path : "main.rs"));
        Opnd line = O_slot(new_slot(lc, 4, 4), 0);
        movi(lc, line, loc.line, 4);
        Opnd col = O_slot(new_slot(lc, 4, 4), 0);
        movi(lc, col, loc.col, 4);
        Arg a[4] = {A(s, str_ty), {file.o, 16}, {line, 4}, {col, 4}};
        call_lang(lc, "panicking::panic_fmt", NULL, 0, a, 4, T_NEVERT, loc);
        emit(lc, IR_TRAP);
        return lower_unit(lc);
    }
    case FMT_WRITE: {
        if (e->flags & NF_NEWLINE) {
            LPlace lit = lit_str(lc, "\n", 1);
            Arg a[2] = {A8(sa), {lit.o, 16}};
            call_lang(lc, "fmt::__push_lit", NULL, 0, a, 2, T_UNIT, loc);
        }
        Adjust *adj = lc->in->adj[e->id];
        Callee *c = lc->in->callee[e->id];
        // receiver: like a method call on the target
        bool mut = adj->autoref == 2;
        LPlace p = adj->derefs > 0 || adj->autoref ? lower_place(lc, e->a, mut) : lower(lc, e->a);
        p = apply_derefs(lc, p, adj->steps, adj->overloaded, adj->derefs, mut, loc);
        Arg recv;
        if (adj->autoref) recv = A8(lea(lc, p.o));
        else recv = (Arg){p.o, L(adj->steps[adj->derefs]).size};
        Arg a[2] = {recv, A8(sa)};
        return do_call(lc, e, c, a, 2, node_ty(lc, e));
    }
    }
    return s;
}

static LPlace lower_struct(LCtx *lc, Node *e) {
    Type *t = node_ty(lc, e);
    Variant *v = lc->in->variant[e->id];
    LPlace r = tmp(lc, t);
    if (e->a) {
        LPlace base = lower(lc, e->a);
        mov(lc, r.o, base.o, L(t).size);
    }
    if (v->adt->kind == ADT_ENUM) movi(lc, r.o, v->discr_val, enum_tag_size(t));
    for (int i = 0; i < e->list.len; i++) {
        FieldInit *fi = e->list.items[i];
        int idx = lc->in->field_idx[fi->expr->id];
        LPlace val = lower_coerced(lc, fi->expr);
        mov(lc, O_off(r.o, field_offset(t, v->index, idx)), val.o, L(field_type(t, v, idx)).size);
    }
    return r;
}

static LPlace lower_expr(LCtx *lc, Node *e);

static LPlace lower(LCtx *lc, Node *e) {
    int saved = lc->line;
    Loc saved_loc = lc->cur_loc;
    if (e->loc.line) lc->line = e->loc.line, lc->cur_loc = e->loc;
    LPlace r = lower_expr(lc, e);
    lc->line = saved;
    lc->cur_loc = saved_loc;
    return r;
}

static LPlace lower_expr(LCtx *lc, Node *e) {
    Instance *in = lc->in;
    switch (e->kind) {
    case E_INT: {
        Type *t = node_ty(lc, e);
        LPlace r = tmp(lc, t);
        if (t->kind == TY_FLOAT) {
            double d = (double)e->ival;
            if (t->ik == 32) {
                float f = d;
                uint32_t bits;
                memcpy(&bits, &f, 4);
                movi(lc, r.o, bits, 4);
            } else {
                int64_t bits;
                memcpy(&bits, &d, 8);
                movi(lc, r.o, bits, 8);
            }
            return r;
        }
        if (L(t).size > 8) fatal_at(e->loc, "128-bit integers are not supported");
        movi(lc, r.o, (int64_t)e->ival, L(t).size);
        return r;
    }
    case E_FLOAT: {
        Type *t = node_ty(lc, e);
        LPlace r = tmp(lc, t);
        if (t->ik == 32) {
            float f = e->fval;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            movi(lc, r.o, bits, 4);
        } else {
            int64_t bits;
            memcpy(&bits, &e->fval, 8);
            movi(lc, r.o, bits, 8);
        }
        return r;
    }
    case E_BOOL: {
        LPlace r = tmp_size(lc, 1, 1);
        movi(lc, r.o, e->ival, 1);
        return r;
    }
    case E_CHAR: {
        LPlace r = tmp_size(lc, 4, 4);
        movi(lc, r.o, e->ival, 4);
        return r;
    }
    case E_STR: return lit_str(lc, e->str, e->slen);
    case E_BSTR: {
        int b = add_blob(e->str, e->slen, 1);
        LPlace r = tmp_size(lc, 8, 8);
        Ins *i = emit(lc, IR_DATA);
        i->dst = r.o;
        i->fn = b;
        return r;
    }
    case E_PATH: return lower_path(lc, e);
    case E_TUPLE: {
        Type *t = node_ty(lc, e);
        LPlace r = tmp(lc, t);
        for (int i = 0; i < e->list.len; i++) {
            LPlace v = lower_coerced(lc, e->list.items[i]);
            mov(lc, O_off(r.o, field_offset(t, 0, i)), v.o, L(t->args[i]).size);
        }
        return r;
    }
    case E_ARRAY: {
        Type *t = node_ty(lc, e);
        LPlace r = tmp(lc, t);
        int64_t es = L(t->args[0]).size;
        for (int i = 0; i < e->list.len; i++) {
            LPlace v = lower_coerced(lc, e->list.items[i]);
            mov(lc, O_off(r.o, i * es), v.o, es);
        }
        return r;
    }
    case E_ARRAY_REP: {
        Type *t = node_ty(lc, e);
        LPlace r = tmp(lc, t);
        int64_t es = L(t->args[0]).size;
        LPlace v = lower(lc, e->a);
        if (ty_array_len(t) <= 16) {
            for (int64_t i = 0; i < ty_array_len(t); i++) mov(lc, O_off(r.o, i * es), v.o, es);
            return r;
        }
        // a loop: p = &r; for n times: *p = v; p += es
        Opnd p = lea(lc, r.o);
        Opnd n = O_slot(new_slot(lc, 8, 8), 0);
        movi(lc, n, ty_array_len(t), 8);
        int top = new_label(lc), end = new_label(lc);
        label(lc, top);
        Opnd z = bin(lc, BIN_EQ, n, O_imm(0), T_USIZE);
        Ins *j = emit(lc, IR_JNZ);
        j->a = z;
        j->label = end;
        mov(lc, deref_ptr(lc, p), v.o, es);
        Ins *add = emit(lc, IR_BIN);
        add->bop = BIN_ADD;
        add->dst = p;
        add->a = p;
        add->b = O_imm(es);
        add->size = 8;
        Ins *sub = emit(lc, IR_BIN);
        sub->bop = BIN_SUB;
        sub->dst = n;
        sub->a = n;
        sub->b = O_imm(1);
        sub->size = 8;
        jmp(lc, top);
        label(lc, end);
        return r;
    }
    case E_STRUCT: return lower_struct(lc, e);
    case E_CALL: return lower_call(lc, e);
    case E_METHOD: return lower_method(lc, e);
    case E_FIELD:
    case E_INDEX:
    case E_DEREF: return lower_place(lc, e, false);
    case E_UNARY: {
        Type *t = node_ty(lc, e);
        if (in->bm[e->id]) {
            Type *at = node_ty(lc, e->a);
            TraitDef *tr = lang_trait(e->op == UN_NEG ? "Neg" : "Not");
            Callee *c = callee_for_trait_impl(tr, intern0(e->op == UN_NEG ? "neg" : "not"), ty_deep(at), NULL, 0, NULL, 0, e->loc);
            if (!c) fatal_at(e->loc, "cannot apply unary operator to `%s`", ty_str(at));
            Instance *ci = instance_get(concrete(c), e->loc);
            LPlace v = lower(lc, e->a);
            Arg a[1] = {A(v, at)};
            return call_inst(lc, ci->idx, a, 1, t);
        }
        LPlace v = lower(lc, e->a);
        Type *at = node_ty(lc, e->a);
        for (int i = 0; i < in->pderef[e->id]; i++) {
            v = deref_value(lc, v, R(at->args[0]));
            at = R(at->args[0]);
        }
        int s = new_slot(lc, L(t).size, L(t).align);
        Ins *i = emit(lc, IR_UN);
        i->bop = e->op;
        i->dst = O_slot(s, 0);
        i->a = v.o;
        i->size = L(t).size;
        i->flags = num_flags(t) | (R(t)->kind == TY_BOOL ? 0x100 : 0);
        return P(O_slot(s, 0));
    }
    case E_REF: {
        LPlace p = lower_place(lc, e->a, e->flags & NF_MUT);
        Type *inner = node_ty(lc, e->a);
        (void)inner;
        return addr_of(lc, p);
    }
    case E_BINARY: return lower_binary(lc, e);
    case E_AND:
    case E_OR: {
        LPlace r = tmp_size(lc, 1, 1);
        int end = new_label(lc);
        LPlace a = lower(lc, e->a);
        mov(lc, r.o, a.o, 1);
        Ins *j = emit(lc, e->kind == E_AND ? IR_JZ : IR_JNZ);
        j->a = r.o;
        j->label = end;
        LPlace b = lower(lc, e->b);
        mov(lc, r.o, b.o, 1);
        label(lc, end);
        return r;
    }
    case E_ASSIGN: {
        if (in->bm[e->id]) {  // _ = x
            lower(lc, e->b);
            return lower_unit(lc);
        }
        LPlace v = lower_coerced(lc, e->b);
        Type *t = node_ty(lc, e->a);
        LPlace p = lower_place(lc, e->a, true);
        mov(lc, p.o, v.o, L(t).size);
        return lower_unit(lc);
    }
    case E_OPASSIGN: {
        Type *t = node_ty(lc, e->a);
        if (in->bm[e->id]) {
            static const char *tn[] = {NULL, "AddAssign", "SubAssign", "MulAssign", "DivAssign", "RemAssign", "BitAndAssign", "BitOrAssign", "BitXorAssign", "ShlAssign", "ShrAssign"};
            static const char *mn[] = {NULL, "add_assign", "sub_assign", "mul_assign", "div_assign", "rem_assign", "bitand_assign", "bitor_assign", "bitxor_assign", "shl_assign", "shr_assign"};
            Type *rt = node_ty(lc, e->b);
            TraitDef *tr = lang_trait(tn[e->op]);
            Type *ta[1] = {ty_deep(rt)};
            Callee *c = callee_for_trait_impl(tr, intern0(mn[e->op]), ty_deep(t), ta, 1, NULL, 0, e->loc);
            LPlace v = lower(lc, e->b);
            LPlace p = lower_place(lc, e->a, true);
            if (c) {
                Instance *ci = instance_get(concrete(c), e->loc);
                Arg a[2] = {A8(lea(lc, p.o)), A(v, rt)};
                call_inst(lc, ci->idx, a, 2, T_UNIT);
                return lower_unit(lc);
            }
            // a = a op b through the binary operator trait
            static const char *bn[] = {NULL, "Add", "Sub", "Mul", "Div", "Rem", "BitAnd", "BitOr", "BitXor", "Shl", "Shr"};
            static const char *bm[] = {NULL, "add", "sub", "mul", "div", "rem", "bitand", "bitor", "bitxor", "shl", "shr"};
            tr = lang_trait(bn[e->op]);
            c = callee_for_trait_impl(tr, intern0(bm[e->op]), ty_deep(t), ta, 1, NULL, 0, e->loc);
            if (!c) fatal_at(e->loc, "cannot apply `%s` to `%s`", tn[e->op], ty_str(t));
            Instance *ci = instance_get(concrete(c), e->loc);
            LPlace cur = tmp(lc, t);
            mov(lc, cur.o, p.o, L(t).size);
            Arg a[2] = {A(cur, t), A(v, rt)};
            LPlace r = call_inst(lc, ci->idx, a, 2, t);
            mov(lc, p.o, r.o, L(t).size);
            return lower_unit(lc);
        }
        LPlace v = lower(lc, e->b);
        Type *bt = node_ty(lc, e->b);
        for (int i = 0; i < (in->pderef[e->id] >> 8); i++) {
            v = deref_value(lc, v, R(bt->args[0]));
            bt = R(bt->args[0]);
        }
        LPlace p = lower_place(lc, e->a, true);
        Opnd bo = v.o;
        if ((e->op == BIN_SHL || e->op == BIN_SHR) && L(bt).size != L(t).size) bo = cast_val(lc, v.o, bt, t);
        if ((e->op == BIN_DIV || e->op == BIN_REM) && R(t)->kind == TY_INT) {
            Opnd z = bin(lc, BIN_EQ, bo, O_imm(0), t);
            int ok = new_label(lc);
            Ins *j = emit(lc, IR_JZ);
            j->a = z;
            j->label = ok;
            panic_str(lc, e->op == BIN_DIV ? "attempt to divide by zero" : "attempt to calculate the remainder with a divisor of zero", e->loc);
            label(lc, ok);
        }
        Opnd r = bin(lc, e->op, p.o, bo, t);
        mov(lc, p.o, r, L(t).size);
        return lower_unit(lc);
    }
    case E_CAST: {
        Type *to = node_ty(lc, e);
        Type *from = node_ty(lc, e->a);
        LPlace v = lower(lc, e->a);
        if (ty_is_fat_ptr(from) && R(to)->kind == TY_PTR && !ty_is_fat_ptr(to)) {
            LPlace r = tmp_size(lc, 8, 8);
            mov(lc, r.o, v.o, 8);
            return r;
        }
        if (ty_is_fat_ptr(from) || ty_is_fat_ptr(to)) {
            LPlace r = tmp(lc, to);
            mov(lc, r.o, v.o, L(to).size);
            return r;
        }
        return P(cast_val(lc, v.o, from, to));
    }
    case E_BLOCK: return lower_block(lc, e);
    case E_IF: return lower_if(lc, e);
    case E_WHILE: {
        LLoop lp = {.label = e->name, .brk = new_label(lc), .cont = new_label(lc)};
        lc->loops[lc->nloops++] = &lp;
        label(lc, lp.cont);
        if (e->a->kind == E_LET) {
            Type *st = node_ty(lc, e->a->b);
            LPlace v = lower_place(lc, e->a->b, false);
            lower_pat(lc, e->a->a, v, st, lp.brk);
        } else {
            LPlace c = lower(lc, e->a);
            Ins *j = emit(lc, IR_JZ);
            j->a = c.o;
            j->label = lp.brk;
        }
        lower_block(lc, e->b);
        jmp(lc, lp.cont);
        label(lc, lp.brk);
        lc->nloops--;
        return lower_unit(lc);
    }
    case E_LOOP: {
        Type *t = node_ty(lc, e);
        LLoop lp = {.label = e->name, .brk = new_label(lc), .cont = new_label(lc), .ty = t};
        lp.result = tmp(lc, t);
        lc->loops[lc->nloops++] = &lp;
        label(lc, lp.cont);
        lower_block(lc, e->b);
        jmp(lc, lp.cont);
        label(lc, lp.brk);
        lc->nloops--;
        return lp.result;
    }
    case E_FOR: return lower_for(lc, e);
    case E_MATCH: return lower_match(lc, e);
    case E_BREAK: {
        LLoop *lp = find_lloop(lc, e->name);
        if (e->a) {
            LPlace v = lower_coerced(lc, e->a);
            if (lp->ty) mov(lc, lp->result.o, v.o, L(lp->ty).size);
        }
        jmp(lc, lp->brk);
        return lower_unit(lc);
    }
    case E_CONTINUE: {
        LLoop *lp = find_lloop(lc, e->name);
        jmp(lc, lp->cont);
        return lower_unit(lc);
    }
    case E_RETURN: {
        if (e->a) {
            LPlace v = lower_coerced(lc, e->a);
            Opnd retp = deref_ptr(lc, O_slot(lc->ret_slot, 0));
            mov(lc, retp, v.o, L(lc->ret_ty).size);
        }
        emit(lc, IR_RET);
        return lower_unit(lc);
    }
    case E_CLOSURE: return lower_closure(lc, e);
    case E_RANGE: {
        Type *t = node_ty(lc, e);
        LPlace r = tmp(lc, t);
        if (e->a) {
            LPlace a = lower(lc, e->a);
            mov(lc, O_off(r.o, field_offset(t, 0, 0)), a.o, L(node_ty(lc, e->a)).size);
        }
        if (e->b) {
            LPlace b = lower(lc, e->b);
            int fi = e->a ? 1 : 0;
            mov(lc, O_off(r.o, field_offset(t, 0, fi)), b.o, L(node_ty(lc, e->b)).size);
        }
        if ((e->flags & NF_INCLUSIVE) && e->a && e->b) {
            // RangeInclusive { start, end, exhausted: false }
            movi(lc, O_off(r.o, field_offset(t, 0, 2)), 0, 1);
        }
        return r;
    }
    case E_TRY: return lower_try(lc, e);
    case E_FORMAT: return lower_format(lc, e);
    }
    fatal_at(e->loc, "internal error: cannot lower this expression");
}

// ---------- patterns ----------

static Opnd tag_cmp(LCtx *lc, Opnd v, Type *t, int64_t discr) {
    int64_t ts = enum_tag_size(t);
    Type *tt = ty_int(ts == 1 ? IK_U8 : ts == 2 ? IK_U16 : ts == 4 ? IK_U32 : IK_U64);
    return bin(lc, BIN_EQ, v, O_imm(discr), tt);
}

static void jz(LCtx *lc, Opnd c, int l) {
    Ins *j = emit(lc, IR_JZ);
    j->a = c;
    j->label = l;
}

static void lower_pat(LCtx *lc, Node *p, LPlace v, Type *t, int fail) {
    Instance *in = lc->in;
    int nd = in->pderef[p->id];
    t = R(t);
    if (p->kind == P_LIT && p->a->kind == E_STR) {
        for (int i = 0; i < nd; i++) {
            v = deref_value(lc, v, R(t->args[0]));
            t = R(t->args[0]);
        }
        nd = 0;
    }
    for (int i = 0; i < nd; i++) {
        v = deref_value(lc, v, R(t->args[0]));
        t = R(t->args[0]);
    }
    switch (p->kind) {
    case P_WILD: case P_REST: return;
    case P_BIND: {
        if (p->a) lower_pat(lc, p->a, v, t, fail);
        Local *l = in->local[p->id];
        LPlace lp = local_place(lc, l, p->loc);
        int mode = in->bm[p->id];
        if (p->a && p->a->kind == P_REST) return;  // handled by the slice pattern
        if (mode == BM_MOVE) mov(lc, lp.o, v.o, L(l->ty).size);
        else {
            LPlace a = addr_of(lc, v);
            mov(lc, lp.o, a.o, a.fat ? 16 : 8);
        }
        return;
    }
    case P_LIT: {
        Node *lit = p->a;
        if (lit->kind == E_STR) {
            LPlace s = lit_str(lc, lit->str, lit->slen);
            // v is a &str
            Arg a[2] = {{v.o, 16}, {s.o, 16}};
            LPlace r = call_lang(lc, "str::__str_eq", NULL, 0, a, 2, T_BOOL, p->loc);
            jz(lc, r.o, fail);
            return;
        }
        LPlace lv = lower(lc, lit);
        jz(lc, bin(lc, BIN_EQ, v.o, lv.o, t), fail);
        return;
    }
    case P_RANGE: {
        LPlace lo = lower(lc, p->a);
        jz(lc, bin(lc, BIN_GE, v.o, lo.o, t), fail);
        if (p->b) {
            LPlace hi = lower(lc, p->b);
            jz(lc, bin(lc, (p->flags & NF_INCLUSIVE) ? BIN_LE : BIN_LT, v.o, hi.o, t), fail);
        }
        return;
    }
    case P_TUPLE: {
        for (int i = 0; i < p->list.len; i++) {
            Node *sp = p->list.items[i];
            if (sp->kind == P_REST) continue;
            int k = in->field_idx[sp->id];
            lower_pat(lc, sp, P(O_off(v.o, field_offset(t, 0, k))), t->args[k], fail);
        }
        return;
    }
    case P_PATH: {
        if (in->variant[p->id]) {
            Variant *var = in->variant[p->id];
            if (var->adt->kind == ADT_ENUM) jz(lc, tag_cmp(lc, v.o, t, var->discr_val), fail);
            return;
        }
        Callee *c = in->callee[p->id];
        if (c) {
            Instance *ci = callee_inst(c, p->loc);
            LPlace cv = call_inst(lc, ci->idx, NULL, 0, t);
            if (t->kind == TY_INT || t->kind == TY_CHAR || t->kind == TY_BOOL || t->kind == TY_FLOAT) {
                jz(lc, bin(lc, BIN_EQ, v.o, cv.o, t), fail);
                return;
            }
            TraitDef *tr = lang_trait("PartialEq");
            Type *ta[1] = {ty_deep(t)};
            Callee *eq = callee_for_trait_impl(tr, intern0("eq"), ty_deep(t), ta, 1, NULL, 0, p->loc);
            if (!eq) fatal_at(p->loc, "constant in pattern needs PartialEq");
            Instance *ei = instance_get(concrete(eq), p->loc);
            Arg a[2] = {A8(lea(lc, v.o)), A8(lea(lc, cv.o))};
            LPlace r = call_inst(lc, ei->idx, a, 2, T_BOOL);
            jz(lc, r.o, fail);
        }
        return;
    }
    case P_TSTRUCT:
    case P_STRUCT: {
        Variant *var = in->variant[p->id];
        if (var->adt->kind == ADT_ENUM) jz(lc, tag_cmp(lc, v.o, t, var->discr_val), fail);
        for (int i = 0; i < p->list.len; i++) {
            Node *sp = p->kind == P_TSTRUCT ? p->list.items[i] : ((FieldPat *)p->list.items[i])->pat;
            if (sp->kind == P_REST) continue;
            int k = in->field_idx[sp->id];
            lower_pat(lc, sp, P(O_off(v.o, field_offset(t, var->index, k))), field_type(t, var, k), fail);
        }
        return;
    }
    case P_REF: {
        LPlace inner = deref_value(lc, v, R(t->args[0]));
        lower_pat(lc, p->a, inner, R(t->args[0]), fail);
        return;
    }
    case P_OR: {
        int ok = new_label(lc);
        for (int i = 0; i < p->list.len; i++) {
            bool last = i == p->list.len - 1;
            int next = last ? fail : new_label(lc);
            lower_pat(lc, p->list.items[i], v, t, next);
            jmp(lc, ok);
            if (!last) label(lc, next);
        }
        label(lc, ok);
        return;
    }
    case P_SLICE: {
        Type *el = t->args[0];
        int64_t es = L(el).size;
        int n = p->list.len, rest = -1;
        for (int i = 0; i < n; i++) {
            Node *sp = p->list.items[i];
            if (sp->kind == P_REST || (sp->kind == P_BIND && sp->a && sp->a->kind == P_REST)) rest = i;
        }
        int fixed = rest >= 0 ? n - 1 : n;
        Opnd len, base;
        if (t->kind == TY_ARRAY) {
            int s = new_slot(lc, 8, 8);
            movi(lc, O_slot(s, 0), ty_array_len(t), 8);
            len = O_slot(s, 0);
            base = lea(lc, v.o);
        } else {
            len = v.meta;
            base = lea(lc, v.o);
        }
        if (t->kind != TY_ARRAY) jz(lc, bin(lc, rest >= 0 ? BIN_GE : BIN_EQ, len, O_imm(fixed), T_USIZE), fail);
        for (int i = 0; i < n; i++) {
            Node *sp = p->list.items[i];
            if (i == rest) {
                if (sp->kind == P_BIND) {
                    // rest @ .. : a slice of the middle
                    Opnd start = bin(lc, BIN_ADD, base, O_imm(i * es), T_USIZE);
                    Opnd cnt = bin(lc, BIN_SUB, len, O_imm(fixed), T_USIZE);
                    Local *l = in->local[sp->id];
                    LPlace lp = local_place(lc, l, sp->loc);
                    mov(lc, lp.o, start, 8);
                    mov(lc, O_off(lp.o, 8), cnt, 8);
                }
                continue;
            }
            Opnd addr;
            if (rest >= 0 && i > rest) {
                // from the end: len - (n - i)
                Opnd idx = bin(lc, BIN_SUB, len, O_imm(n - i), T_USIZE);
                Opnd off = bin(lc, BIN_MUL, idx, O_imm(es), T_USIZE);
                addr = bin(lc, BIN_ADD, base, off, T_USIZE);
            } else addr = bin(lc, BIN_ADD, base, O_imm(i * es), T_USIZE);
            lower_pat(lc, sp, P(deref_ptr(lc, addr)), el, fail);
        }
        return;
    }
    }
    fatal_at(p->loc, "internal error: cannot lower this pattern");
}

// ---------- blocks ----------

static LPlace lower_block(LCtx *lc, Node *b) {
    LLoop *lp = NULL;
    if (b->name) {
        lp = xmalloc(sizeof *lp);
        lp->label = b->name;
        lp->brk = new_label(lc);
        lp->is_block = true;
        lp->ty = node_ty(lc, b);
        lp->result = tmp(lc, lp->ty);
        lc->loops[lc->nloops++] = lp;
    }
    for (int i = 0; i < b->list.len; i++) {
        Node *s = b->list.items[i];
        switch (s->kind) {
        case S_LET: {
            Type *t = lc->in->ty[s->id];
            if (!s->c) {
                // declared, assigned later: give the bindings their slots
                if (s->a->kind == P_BIND) local_place(lc, lc->in->local[s->a->id], s->loc);
                break;
            }
            LPlace v = lower_coerced(lc, s->c);
            if (s->list.len) {
                int els = new_label(lc), ok = new_label(lc);
                lower_pat(lc, s->a, v, t, els);
                jmp(lc, ok);
                label(lc, els);
                lower_block(lc, s->list.items[0]);
                emit(lc, IR_TRAP);
                label(lc, ok);
            } else {
                int fail = new_label(lc);
                lower_pat(lc, s->a, v, t, fail);
                int ok = new_label(lc);
                jmp(lc, ok);
                label(lc, fail);
                emit(lc, IR_TRAP);
                label(lc, ok);
            }
            break;
        }
        case S_SEMI:
        case S_EXPR: lower(lc, s->a); break;
        default: break;
        }
    }
    LPlace r;
    if (b->a) r = lower_coerced(lc, b->a);
    else r = lower_unit(lc);
    if (lp) {
        if (b->a && R(lc->in->ty[b->a->id])->kind != TY_NEVER) mov(lc, lp->result.o, r.o, L(lp->ty).size);
        label(lc, lp->brk);
        lc->nloops--;
        return lp->result;
    }
    return r;
}

// ---------- functions ----------

static IRFunc *new_func(const char *name) {
    IRFunc *f = xmalloc(sizeof(IRFunc));
    f->name = name;
    return f;
}

static int param_slot(LCtx *lc, int64_t *off, int64_t size, int64_t align) {
    int s = new_slot(lc, size, align);
    lc->f->slots[s].param_off = *off;
    *off += (size + 7) / 8 * 8;
    return s;
}

static void bind_params(LCtx *lc, FnDecl *fd, Type **ptys, int n, int64_t *off, Loc loc) {
    for (int i = 0; i < n; i++) {
        Param *pm = fd->params.items[i];
        Type *t = ptys[i];
        Layout l = L(t);
        int s = param_slot(lc, off, l.size, l.align);
        Node *pat = pm->pat;
        if (pat->kind == P_BIND && !pat->a && lc->in->bm[pat->id] == BM_MOVE) {
            Local *loc_ = lc->in->local[pat->id];
            loc_->slot = s + 1;
        } else {
            int fail = new_label(lc);
            lower_pat(lc, pat, P(O_slot(s, 0)), t, fail);
            int ok = new_label(lc);
            jmp(lc, ok);
            label(lc, fail);
            emit(lc, IR_TRAP);
            label(lc, ok);
        }
    }
    (void)loc;
}

static void lower_fn_body(LCtx *lc, Node *body) {
    LPlace v = lower_coerced(lc, body);
    Type *bt = lc->in->ty[body->id];
    if (R(bt)->kind != TY_NEVER) {
        Opnd retp = deref_ptr(lc, O_slot(lc->ret_slot, 0));
        mov(lc, retp, v.o, L(lc->ret_ty).size);
    }
    emit(lc, IR_RET);
}

void lower_instance(Instance *in) {
    if (in->lowered) return;
    in->lowered = true;
    LCtx lc = {0};
    lc.self = in;
    if (in->kind == INST_CLOSURE) {
        Instance *parent = in->parent;
        ClosureInfo *cl = in->cl;
        bool fnptr_abi = in->target == in;
        lc.in = parent;
        lc.cl = cl;
        lc.f = new_func(fmt("%s::{closure}", parent->fn->name));
        lc.ret_ty = ty_deep(cl->ret);
        int64_t off = 0;
        lc.ret_slot = param_slot(&lc, &off, 8, 8);
        if (!fnptr_abi) lc.env_slot = param_slot(&lc, &off, 8, 8);
        else {
            lc.env_slot = new_slot(&lc, 8, 8);
            movi(&lc, O_slot(lc.env_slot, 0), 0, 8);
        }
        Type **ptys = xmalloc((cl->nparams + 1) * sizeof(Type *));
        for (int i = 0; i < cl->nparams; i++) ptys[i] = ty_deep(cl->params[i]);
        bind_params(&lc, in->fn, ptys, cl->nparams, &off, in->fn->loc);
        lc.f->param_area = off;
        lower_fn_body(&lc, in->fn->body);
        in->ir = lc.f;
        return;
    }
    FnDecl *fd = in->fn;
    if (!in->ty) infer_instance(in);
    lc.in = in;
    lc.f = new_func(fd->name);
    lc.f->inst_idx = in->idx;
    if (!fd->body) {
        if (fd->is_intrinsic) fatal_at(fd->loc, "intrinsic `%s` used as a value", fd->name);
        fatal_at(fd->loc, "function `%s` has no body", fd->name);
    }
    lc.ret_ty = in->ret_ty;
    int64_t off = 0;
    lc.ret_slot = param_slot(&lc, &off, 8, 8);
    // self
    Env env = {0};
    env_for_fn(&env, fd, in->targs, in->ntargs, in->self_ty);
    int pi = 0;
    if (fd->self_kind != SELF_NONE) {
        Local *l = in->locals.items[0];
        Layout ly = L(l->ty);
        int s = param_slot(&lc, &off, ly.size, ly.align);
        l->slot = s + 1;
        pi = 1;
    }
    (void)pi;
    Type **ptys = xmalloc((fd->params.len + 1) * sizeof(Type *));
    for (int i = 0; i < fd->params.len; i++) {
        Param *pm = fd->params.items[i];
        ptys[i] = ty_deep(in->ty[pm->pat->id] ? in->ty[pm->pat->id] : conv(&env, pm->ty));
        // the pattern's recorded type is after match-ergonomics derefs; use the declared type
        ptys[i] = ty_deep(conv(&env, pm->ty));
    }
    bind_params(&lc, fd, ptys, fd->params.len, &off, fd->loc);
    lc.f->param_area = off;
    lower_fn_body(&lc, fd->body);
    in->ir = lc.f;
}

// The entry: statics, then main.
IRFunc *lower_entry(Instance *main_inst, Loc loc);
IRFunc *lower_entry(Instance *main_inst, Loc loc) {
    LCtx lc = {0};
    lc.f = new_func("__rust_entry");
    Instance dummy_in = {0};
    lc.in = &dummy_in;
    lc.self = &dummy_in;
    // statics
    nstatics = all_statics.len;
    statics = xmalloc((nstatics + 1) * sizeof(StaticVar));
    int64_t soff = 0;
    for (int i = 0; i < all_statics.len; i++) {
        Item *it = all_statics.items[i];
        Env env = {0};
        env.mod = it->mod;
        Type *t = conv(&env, it->ty);
        Layout l = L(t);
        soff = (soff + l.align - 1) / l.align * l.align;
        statics[i] = (StaticVar){l.size, l.align, soff, it->name};
        soff += l.size;
    }
    for (int i = 0; i < all_statics.len; i++) {
        Item *it = all_statics.items[i];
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
        Instance *si = instance_get(mk_callee(it->init_fn, NULL, 0, NULL), it->loc);
        if (!si->ty) infer_instance(si);
        LPlace v = call_inst(&lc, si->idx, NULL, 0, si->ret_ty);
        mov(&lc, (Opnd){.kind = OP_STATIC, .slot = i}, v.o, statics[i].size);
    }
    if (!main_inst->ty) infer_instance(main_inst);
    Type *rt = R(main_inst->ret_ty);
    LPlace r = call_inst(&lc, main_inst->idx, NULL, 0, rt);
    if (rt->kind == TY_ADT && rt->adt->lang && !strcmp(rt->adt->lang, "Result")) {
        Variant *errv = variant_named(rt->adt, "Err");
        int ok = new_label(&lc);
        jz(&lc, tag_cmp(&lc, r.o, rt, errv->discr_val), ok);
        Type *et = field_type(rt, errv, 0);
        LPlace ev = P(O_off(r.o, field_offset(rt, errv->index, 0)));
        Arg a[1] = {A8(lea(&lc, ev.o))};
        Type *targs[1] = {ty_deep(et)};
        call_lang(&lc, "process::__main_error", targs, 1, a, 1, T_NEVERT, loc);
        label(&lc, ok);
    }
    emit(&lc, IR_RET);
    return lc.f;
}
