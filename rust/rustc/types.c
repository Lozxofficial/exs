// Types: construction, inference variables and unification (with an undo
// trail for trying alternatives), printing, and memory layout.
#include <stdlib.h>
#include <string.h>
#include "rustc.h"

static Type *mkty(int kind) {
    Type *t = xmalloc(sizeof(Type));
    t->kind = kind;
    return t;
}

static Type *ints[12], *floats[2];
Type *T_BOOL, *T_CHAR, *T_STR, *T_UNIT, *T_NEVERT, *T_USIZE, *T_ISIZE, *T_I32, *T_U8, *T_F64, *T_I64, *T_U32, *T_U64;

Type *ty_int(int ik) {
    if (!ints[ik]) {
        ints[ik] = mkty(TY_INT);
        ints[ik]->ik = ik;
    }
    return ints[ik];
}

Type *ty_float(int bits) {
    int i = bits == 32 ? 0 : 1;
    if (!floats[i]) {
        floats[i] = mkty(TY_FLOAT);
        floats[i]->ik = bits;
    }
    return floats[i];
}

__attribute__((constructor)) static void init_types(void) {
    T_BOOL = mkty(TY_BOOL);
    T_CHAR = mkty(TY_CHAR);
    T_STR = mkty(TY_STR);
    T_UNIT = mkty(TY_TUPLE);
    T_NEVERT = mkty(TY_NEVER);
    T_USIZE = ty_int(IK_USIZE);
    T_ISIZE = ty_int(IK_ISIZE);
    T_I32 = ty_int(IK_I32);
    T_I64 = ty_int(IK_I64);
    T_U8 = ty_int(IK_U8);
    T_U32 = ty_int(IK_U32);
    T_U64 = ty_int(IK_U64);
    T_F64 = ty_float(64);
}

Type *ty_ref(Type *t, bool mut) {
    Type *r = mkty(TY_REF);
    r->args = xmalloc(sizeof(Type *));
    r->args[0] = t;
    r->nargs = 1;
    r->mut = mut;
    return r;
}

Type *ty_ptr(Type *t, bool mut) {
    Type *r = ty_ref(t, mut);
    r->kind = TY_PTR;
    return r;
}

Type *ty_slice(Type *t) {
    Type *r = ty_ref(t, false);
    r->kind = TY_SLICE;
    return r;
}

Type *ty_array(Type *t, int64_t n) {
    Type *r = ty_ref(t, false);
    r->kind = TY_ARRAY;
    r->len = n;
    return r;
}

// [T; N] with N a const generic parameter: the length is args[1]
Type *ty_array_var(Type *t, Type *n) {
    Type *r = mkty(TY_ARRAY);
    r->args = xmalloc(2 * sizeof(Type *));
    r->args[0] = t;
    r->args[1] = n;
    r->nargs = 2;
    r->len = -1;
    return r;
}

Type *ty_const(int64_t v) {
    Type *r = mkty(TY_CONST);
    r->len = v;
    return r;
}

// an array's length; -1 when not known yet
int64_t ty_array_len(Type *t) {
    if (t->nargs == 2) {
        Type *n = ty_resolve(t->args[1]);
        return n->kind == TY_CONST ? n->len : -1;
    }
    return t->len;
}

Type *ty_tuple(Type **elems, int n) {
    if (n == 0) return T_UNIT;
    Type *r = mkty(TY_TUPLE);
    r->args = xmalloc(n * sizeof(Type *));
    memcpy(r->args, elems, n * sizeof(Type *));
    r->nargs = n;
    return r;
}

Type *ty_adt(AdtDef *adt, Type **args, int n) {
    Type *r = mkty(TY_ADT);
    r->adt = adt;
    if (n) {
        r->args = xmalloc(n * sizeof(Type *));
        memcpy(r->args, args, n * sizeof(Type *));
    }
    r->nargs = n;
    return r;
}

Type *ty_fnptr(Type **params, int n, Type *ret) {
    Type *r = mkty(TY_FNPTR);
    if (n) {
        r->args = xmalloc(n * sizeof(Type *));
        memcpy(r->args, params, n * sizeof(Type *));
    }
    r->nargs = n;
    r->ret = ret;
    return r;
}

static int next_var;
Type *ty_var(int kind) {
    Type *t = mkty(TY_VAR);
    t->var_id = ++next_var;
    t->var_kind = kind;
    return t;
}

Type *ty_resolve(Type *t) {
    while (t && t->kind == TY_VAR && t->ref) t = t->ref;
    return t;
}

// ---------- the trail ----------
static Type **trail;
static int ntrail, captrail;

int trail_mark(void) { return ntrail; }

void trail_undo(int mark) {
    while (ntrail > mark) {
        Type *v = trail[--ntrail];
        v->ref = NULL;
    }
}

static void bind(Type *v, Type *t) {
    if (ntrail == captrail) {
        captrail = captrail ? captrail * 2 : 1024;
        trail = xrealloc(trail, captrail * sizeof(Type *));
    }
    trail[ntrail++] = v;
    v->ref = t;
}

static bool occurs(Type *v, Type *t) {
    t = ty_resolve(t);
    if (t == v) return true;
    for (int i = 0; i < t->nargs; i++)
        if (t->args[i] && occurs(v, t->args[i])) return true;
    if (t->ret && occurs(v, t->ret)) return true;
    return false;
}

bool ty_is_int(Type *t) {
    t = ty_resolve(t);
    return t->kind == TY_INT || (t->kind == TY_VAR && t->var_kind == VAR_INT);
}

bool ty_unify(Type *a, Type *b) {
    a = ty_resolve(a);
    b = ty_resolve(b);
    if (a == b) return true;
    if (a->kind == TY_NEVER || b->kind == TY_NEVER) return true;
    if (a->kind == TY_VAR || b->kind == TY_VAR) {
        if (a->kind != TY_VAR) {
            Type *t = a;
            a = b;
            b = t;
        }
        // a is a var
        if (b->kind == TY_VAR) {
            // keep the more specific kind
            if (a->var_kind != VAR_GENERAL && b->var_kind != VAR_GENERAL && a->var_kind != b->var_kind) return false;
            if (a->var_kind != VAR_GENERAL && b->var_kind == VAR_GENERAL) {
                bind(b, a);
                return true;
            }
            bind(a, b);
            return true;
        }
        if (a->var_kind == VAR_INT && b->kind != TY_INT) return false;
        if (a->var_kind == VAR_FLOAT && b->kind != TY_FLOAT) return false;
        if (occurs(a, b)) return false;
        bind(a, b);
        return true;
    }
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case TY_INT: case TY_FLOAT: return a->ik == b->ik;
    case TY_BOOL: case TY_CHAR: case TY_STR: return true;
    case TY_REF: case TY_PTR:
        if (a->mut != b->mut) return false;
        return ty_unify(a->args[0], b->args[0]);
    case TY_SLICE: return ty_unify(a->args[0], b->args[0]);
    case TY_ARRAY: {
        int64_t la = ty_array_len(a), lb = ty_array_len(b);
        if (la >= 0 && lb >= 0 && la != lb) return false;
        if (a->nargs == 2 && b->nargs == 2) {
            if (!ty_unify(a->args[1], b->args[1])) return false;
        } else if (a->nargs == 2 && lb >= 0) {
            if (!ty_unify(a->args[1], ty_const(lb))) return false;
        } else if (b->nargs == 2 && la >= 0) {
            if (!ty_unify(b->args[1], ty_const(la))) return false;
        }
        return ty_unify(a->args[0], b->args[0]);
    }
    case TY_CONST: return a->len == b->len;
    case TY_TUPLE:
        if (a->nargs != b->nargs) return false;
        for (int i = 0; i < a->nargs; i++)
            if (!ty_unify(a->args[i], b->args[i])) return false;
        return true;
    case TY_ADT:
        if (a->adt != b->adt || a->nargs != b->nargs) return false;
        for (int i = 0; i < a->nargs; i++)
            if (!ty_unify(a->args[i], b->args[i])) return false;
        return true;
    case TY_FNPTR:
        if (a->nargs != b->nargs) return false;
        for (int i = 0; i < a->nargs; i++)
            if (!ty_unify(a->args[i], b->args[i])) return false;
        return ty_unify(a->ret, b->ret);
    case TY_CLOSURE: return a->cl == b->cl && a->parent == b->parent;
    case TY_FNDEF: return a == b;
    case TY_DYN:
        if (a->dyn->trait != b->dyn->trait || a->dyn->nargs != b->dyn->nargs) return false;
        for (int i = 0; i < a->dyn->nargs; i++)
            if (!ty_unify(a->dyn->args[i], b->dyn->args[i])) return false;
        if (a->dyn->fn_ret && b->dyn->fn_ret) return ty_unify(a->dyn->fn_ret, b->dyn->fn_ret);
        return true;
    case TY_NEVER: return true;
    }
    return false;
}

bool ty_equal(Type *a, Type *b) {
    int m = trail_mark();
    bool ok = ty_unify(a, b) && trail_mark() == m;
    trail_undo(m);
    return ok;
}

bool ty_has_vars(Type *t) {
    t = ty_resolve(t);
    if (!t) return false;
    if (t->kind == TY_VAR) return true;
    for (int i = 0; i < t->nargs; i++)
        if (t->args[i] && ty_has_vars(t->args[i])) return true;
    if (t->ret && ty_has_vars(t->ret)) return true;
    if (t->kind == TY_DYN) {
        for (int i = 0; i < t->dyn->nargs; i++)
            if (ty_has_vars(t->dyn->args[i])) return true;
        if (t->dyn->fn_ret && ty_has_vars(t->dyn->fn_ret)) return true;
    }
    return false;
}

Type *ty_deep(Type *t) {
    t = ty_resolve(t);
    if (!t || !ty_has_vars(t)) return t;
    if (t->kind == TY_VAR) return t;
    Type *r = xmalloc(sizeof(Type));
    *r = *t;
    if (t->nargs) {
        r->args = xmalloc(t->nargs * sizeof(Type *));
        for (int i = 0; i < t->nargs; i++) r->args[i] = ty_deep(t->args[i]);
    }
    if (t->ret) r->ret = ty_deep(t->ret);
    if (t->kind == TY_ARRAY && t->nargs == 2 && r->args[1]->kind == TY_CONST) {
        r->len = r->args[1]->len;
        r->nargs = 1;
    }
    if (t->kind == TY_DYN) {
        DynBound *d = xmalloc(sizeof *d);
        *d = *t->dyn;
        d->args = xmalloc((d->nargs + 1) * sizeof(Type *));
        for (int i = 0; i < d->nargs; i++) d->args[i] = ty_deep(t->dyn->args[i]);
        if (d->fn_ret) d->fn_ret = ty_deep(d->fn_ret);
        r->dyn = d;
    }
    return r;
}

void ty_default_vars(Type *t) {
    t = ty_resolve(t);
    if (!t) return;
    if (t->kind == TY_VAR) {
        if (t->var_kind == VAR_INT) bind(t, T_I32);
        else if (t->var_kind == VAR_FLOAT) bind(t, T_F64);
        return;
    }
    for (int i = 0; i < t->nargs; i++)
        if (t->args[i]) ty_default_vars(t->args[i]);
    if (t->ret) ty_default_vars(t->ret);
    if (t->kind == TY_DYN) {
        for (int i = 0; i < t->dyn->nargs; i++) ty_default_vars(t->dyn->args[i]);
        if (t->dyn->fn_ret) ty_default_vars(t->dyn->fn_ret);
    }
}

bool ty_is_signed(Type *t) {
    t = ty_resolve(t);
    return t->kind == TY_INT && t->ik <= IK_ISIZE;
}

bool ty_is_unit(Type *t) {
    t = ty_resolve(t);
    return t->kind == TY_TUPLE && t->nargs == 0;
}

int int_size(int ik) {
    switch (ik) {
    case IK_I8: case IK_U8: return 1;
    case IK_I16: case IK_U16: return 2;
    case IK_I32: case IK_U32: return 4;
    case IK_I128: case IK_U128: return 16;
    default: return 8;
    }
}

static const char *int_names[] = {"i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize"};

static void ty_print(Buf *b, Type *t, bool mangle) {
    t = ty_resolve(t);
    if (!t) {
        buf_adds(b, "?");
        return;
    }
    switch (t->kind) {
    case TY_INT: buf_adds(b, int_names[t->ik]); break;
    case TY_FLOAT: buf_adds(b, t->ik == 32 ? "f32" : "f64"); break;
    case TY_BOOL: buf_adds(b, "bool"); break;
    case TY_CHAR: buf_adds(b, "char"); break;
    case TY_STR: buf_adds(b, "str"); break;
    case TY_NEVER: buf_adds(b, "!"); break;
    case TY_TUPLE:
        buf_addc(b, '(');
        for (int i = 0; i < t->nargs; i++) {
            if (i) buf_adds(b, ", ");
            ty_print(b, t->args[i], mangle);
        }
        if (t->nargs == 1) buf_addc(b, ',');
        buf_addc(b, ')');
        break;
    case TY_CONST: buf_printf(b, "%lld", (long long)t->len); break;
    case TY_ARRAY:
        buf_addc(b, '[');
        ty_print(b, t->args[0], mangle);
        if (ty_array_len(t) < 0 && t->nargs == 2) {
            buf_adds(b, "; ");
            ty_print(b, t->args[1], mangle);
            buf_addc(b, ']');
        } else buf_printf(b, "; %lld]", (long long)ty_array_len(t));
        break;
    case TY_SLICE:
        buf_addc(b, '[');
        ty_print(b, t->args[0], mangle);
        buf_addc(b, ']');
        break;
    case TY_REF:
        buf_adds(b, t->mut ? "&mut " : "&");
        ty_print(b, t->args[0], mangle);
        break;
    case TY_PTR:
        buf_adds(b, t->mut ? "*mut " : "*const ");
        ty_print(b, t->args[0], mangle);
        break;
    case TY_ADT:
        if (mangle) buf_printf(b, "%s@%p", t->adt->name, (void *)t->adt);
        else buf_adds(b, t->adt->name);
        if (t->nargs) {
            buf_addc(b, '<');
            for (int i = 0; i < t->nargs; i++) {
                if (i) buf_adds(b, ", ");
                ty_print(b, t->args[i], mangle);
            }
            buf_addc(b, '>');
        }
        break;
    case TY_FNPTR:
        buf_adds(b, "fn(");
        for (int i = 0; i < t->nargs; i++) {
            if (i) buf_adds(b, ", ");
            ty_print(b, t->args[i], mangle);
        }
        buf_addc(b, ')');
        if (!ty_is_unit(t->ret)) {
            buf_adds(b, " -> ");
            ty_print(b, t->ret, mangle);
        }
        break;
    case TY_CLOSURE:
        if (mangle) buf_printf(b, "{closure@%p@%p}", (void *)t->cl, (void *)t->parent);
        else buf_printf(b, "{closure@%s:%d:%d}", t->cl->node->loc.file ? t->cl->node->loc.file->path : "", t->cl->node->loc.line, t->cl->node->loc.col);
        break;
    case TY_FNDEF:
        if (mangle) buf_printf(b, "{fn@%p}", (void *)t);
        else buf_printf(b, "{fn item %s}", t->fndef->fn->name);
        break;
    case TY_DYN:
        buf_adds(b, "dyn ");
        if (mangle) buf_printf(b, "%s@%p", t->dyn->trait->name, (void *)t->dyn->trait);
        else buf_adds(b, t->dyn->trait->name);
        if (t->dyn->fn_ret) {
            buf_addc(b, '(');
            Type *params = ty_resolve(t->dyn->args[0]);
            for (int i = 0; i < params->nargs; i++) {
                if (i) buf_adds(b, ", ");
                ty_print(b, params->args[i], mangle);
            }
            buf_addc(b, ')');
            if (!ty_is_unit(t->dyn->fn_ret)) {
                buf_adds(b, " -> ");
                ty_print(b, t->dyn->fn_ret, mangle);
            }
        } else if (t->dyn->nargs) {
            buf_addc(b, '<');
            for (int i = 0; i < t->dyn->nargs; i++) {
                if (i) buf_adds(b, ", ");
                ty_print(b, t->dyn->args[i], mangle);
            }
            buf_addc(b, '>');
        }
        break;
    case TY_VAR:
        if (t->var_kind == VAR_INT) buf_adds(b, "{integer}");
        else if (t->var_kind == VAR_FLOAT) buf_adds(b, "{float}");
        else if (mangle) buf_printf(b, "?%d", t->var_id);
        else buf_adds(b, "_");
        break;
    }
}

const char *ty_str(Type *t) {
    Buf b = {0};
    buf_add(&b, "", 0);
    ty_print(&b, t, false);
    return b.s;
}

const char *ty_mangle(Type *t) {
    Buf b = {0};
    buf_add(&b, "", 0);
    ty_print(&b, t, true);
    return b.s;
}

bool ty_is_copy(Type *t) {
    t = ty_resolve(t);
    switch (t->kind) {
    case TY_INT: case TY_FLOAT: case TY_BOOL: case TY_CHAR: case TY_NEVER: case TY_PTR: case TY_FNPTR: case TY_FNDEF:
        return true;
    case TY_REF: return !t->mut;
    case TY_TUPLE:
        for (int i = 0; i < t->nargs; i++)
            if (!ty_is_copy(t->args[i])) return false;
        return true;
    case TY_ARRAY: return ty_is_copy(t->args[0]);
    case TY_ADT: return t->adt->is_copy;
    case TY_CLOSURE: return false;
    default: return false;
    }
}

// ---------- layout ----------

bool ty_is_unsized(Type *t) {
    t = ty_resolve(t);
    return t->kind == TY_STR || t->kind == TY_SLICE || t->kind == TY_DYN;
}

bool ty_is_fat_ptr(Type *t) {
    t = ty_resolve(t);
    if (t->kind != TY_REF && t->kind != TY_PTR) return false;
    return ty_is_unsized(t->args[0]);
}

static int64_t align_up(int64_t x, int64_t a) { return (x + a - 1) / a * a; }

// The layout of a struct-like list of field types.
static Layout fields_layout(Type **fts, int n, int64_t *offs) {
    int64_t off = 0, al = 1;
    for (int i = 0; i < n; i++) {
        Layout l = ty_layout(fts[i]);
        off = align_up(off, l.align);
        if (offs) offs[i] = off;
        off += l.size;
        if (l.align > al) al = l.align;
    }
    return (Layout){align_up(off, al), al};
}

static Type **variant_field_types(Type *t, Variant *v) {
    Type **fts = xmalloc((v->fields.len + 1) * sizeof(Type *));
    for (int i = 0; i < v->fields.len; i++) fts[i] = field_type(t, v, i);
    return fts;
}

int64_t enum_tag_size(Type *t);
Layout ty_layout(Type *t) {
    t = ty_resolve(t);
    switch (t->kind) {
    case TY_INT: {
        int s = int_size(t->ik);
        return (Layout){s, s > 8 ? 8 : s};
    }
    case TY_FLOAT: return (Layout){t->ik / 8, t->ik / 8};
    case TY_BOOL: return (Layout){1, 1};
    case TY_CHAR: return (Layout){4, 4};
    case TY_NEVER: return (Layout){0, 1};
    case TY_REF: case TY_PTR: return ty_is_fat_ptr(t) ? (Layout){16, 8} : (Layout){8, 8};
    case TY_FNPTR: return (Layout){8, 8};
    case TY_FNDEF: case TY_CONST: return (Layout){0, 1};
    case TY_TUPLE: return fields_layout(t->args, t->nargs, NULL);
    case TY_ARRAY: {
        Layout l = ty_layout(t->args[0]);
        int64_t n = ty_array_len(t);
        if (n < 0) fatal("internal: layout of an array of unknown length");
        return (Layout){l.size * n, l.align};
    }
    case TY_ADT: {
        AdtDef *a = t->adt;
        if (a->kind == ADT_STRUCT) {
            Variant *v = a->variants.items[0];
            return fields_layout(variant_field_types(t, v), v->fields.len, NULL);
        }
        // enum: tag, then the payload
        int64_t maxs = 0, maxa = 1;
        for (int i = 0; i < a->variants.len; i++) {
            Variant *v = a->variants.items[i];
            Layout l = fields_layout(variant_field_types(t, v), v->fields.len, NULL);
            if (l.size > maxs) maxs = l.size;
            if (l.align > maxa) maxa = l.align;
        }
        int64_t tag = enum_tag_size(t);
        int64_t al = maxa > tag ? maxa : tag;
        int64_t poff = align_up(tag, maxa);
        return (Layout){align_up(poff + maxs, al), al};
    }
    case TY_CLOSURE: {
        ClosureInfo *cl = t->cl;
        int n = cl->captures.len;
        Type **fts = xmalloc((n + 1) * sizeof(Type *));
        for (int i = 0; i < n; i++) {
            Local *l = cl->captures.items[i];
            fts[i] = cl->is_move ? l->ty : ty_ref(l->ty, true);
        }
        return fields_layout(fts, n, NULL);
    }
    case TY_STR: case TY_SLICE: case TY_DYN: return (Layout){0, 1};
    case TY_VAR: return (Layout){8, 8};
    }
    return (Layout){0, 1};
}

int64_t enum_tag_size(Type *t);
int64_t enum_tag_size(Type *t) {
    t = ty_resolve(t);
    AdtDef *a = t->adt;
    if (a->repr_int) return int_size(a->repr_int - 1);
    int64_t maxs = 0, maxa = 1;
    for (int i = 0; i < a->variants.len; i++) {
        Variant *v = a->variants.items[i];
        Layout l = fields_layout(variant_field_types(t, v), v->fields.len, NULL);
        if (l.size > maxs) maxs = l.size;
        if (l.align > maxa) maxa = l.align;
    }
    int64_t lo = 0, hi = 0;
    for (int i = 0; i < a->variants.len; i++) {
        Variant *v = a->variants.items[i];
        if (v->discr_val < lo) lo = v->discr_val;
        if (v->discr_val > hi) hi = v->discr_val;
    }
    int64_t need = (lo >= 0 && hi < 256) ? 1 : (lo >= -2147483648LL && hi < 2147483648LL) ? 4 : 8;
    int64_t tag = maxs == 0 ? 1 : (maxa >= 8 ? 8 : maxa);
    if (tag < need) tag = need;
    if (tag == 2 && need > 2) tag = 4;
    return tag;
}

int64_t enum_payload_offset(Type *t) {
    t = ty_resolve(t);
    AdtDef *a = t->adt;
    int64_t maxa = 1;
    for (int i = 0; i < a->variants.len; i++) {
        Variant *v = a->variants.items[i];
        Layout l = fields_layout(variant_field_types(t, v), v->fields.len, NULL);
        if (l.align > maxa) maxa = l.align;
    }
    return align_up(enum_tag_size(t), maxa);
}

int64_t field_offset(Type *t, int variant, int field) {
    t = ty_resolve(t);
    if (t->kind == TY_TUPLE) {
        int64_t *offs = xmalloc((t->nargs + 1) * sizeof(int64_t));
        fields_layout(t->args, t->nargs, offs);
        return offs[field];
    }
    if (t->kind == TY_CLOSURE) {
        ClosureInfo *cl = t->cl;
        int n = cl->captures.len;
        Type **fts = xmalloc((n + 1) * sizeof(Type *));
        for (int i = 0; i < n; i++) {
            Local *l = cl->captures.items[i];
            fts[i] = cl->is_move ? l->ty : ty_ref(l->ty, true);
        }
        int64_t *offs = xmalloc((n + 1) * sizeof(int64_t));
        fields_layout(fts, n, offs);
        return offs[field];
    }
    if (t->kind == TY_ADT) {
        Variant *v = t->adt->variants.items[variant];
        int64_t *offs = xmalloc((v->fields.len + 1) * sizeof(int64_t));
        fields_layout(variant_field_types(t, v), v->fields.len, offs);
        int64_t base = t->adt->kind == ADT_ENUM ? enum_payload_offset(t) : 0;
        return base + offs[field];
    }
    fatal("field_offset on %s", ty_str(t));
}
