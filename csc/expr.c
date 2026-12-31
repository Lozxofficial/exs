// Expressions: operators, conversions, names and members, assignments,
// patterns. Calls, object creation and lambdas are in call.c.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "gen.h"

Decl *decl_current(void);
Type *gen_call(Node *e, Type *expected);
Type *gen_member_call(Node *call, Type *recv, bool recv_is_type, Class *type_cls, bool is_base);
Type *gen_invoke_delegate(Type *dt, NodeVec *args, int line);
Method *find_local_function(const char *name, Ctx **where);
Type *gen_group_to_delegate(Node *e, Type *dtype);

// ---------------- conversions ----------------

static const char *box_class_name(Type *t) {
    return box_type(t)->cls->name;
}

static const char *prim_desc(Type *t) {
    return descriptor(t);
}

// primitive (on the stack) -> its box
static void box(Type *t) {
    if (t->kind == T_ENUM) {
        // new E(value)
        Local *tmp = temp_local(ty_int);
        store_slot(ty_int, tmp->slot);
        op_class(NEW, t);
        op(DUP);
        load_slot(ty_int, tmp->slot);
        invoke_special(t->cls->name, "<init>", "(I)V");
        return;
    }
    Type *b = box_type(t);
    const char *d = prim_desc(t);
    if (t->kind == T_BYTE) d = "I";
    invoke_static(b->cls->name, "valueOf", fmt("(%s)L%s;", d, b->cls->name));
}

// object (on the stack) -> primitive t (checkcast first)
static void unbox(Type *t) {
    if (t->kind == T_ENUM) {
        op_class(CHECKCAST, class_type(jvm_class("System/Enum"), NULL, 0));
        invoke_virtual("System/Enum", "Value", "()I");
        return;
    }
    Type *b = box_type(t);
    op_class(CHECKCAST, b);
    static const struct { int k; const char *m, *d; } u[] = {
        {T_BOOL, "booleanValue", "()Z"}, {T_SBYTE, "byteValue", "()B"}, {T_CHAR, "charValue", "()C"},
        {T_USHORT, "charValue", "()C"}, {T_SHORT, "shortValue", "()S"}, {T_INT, "intValue", "()I"},
        {T_UINT, "intValue", "()I"}, {T_BYTE, "intValue", "()I"}, {T_LONG, "longValue", "()J"},
        {T_ULONG, "longValue", "()J"}, {T_FLOAT, "floatValue", "()F"}, {T_DOUBLE, "doubleValue", "()D"},
        {T_DECIMAL, "doubleValue", "()D"}, {0, 0, 0}};
    for (int i = 0; u[i].m; i++)
        if (u[i].k == t->kind) {
            invoke_virtual(b->cls->name, u[i].m, u[i].d);
            return;
        }
}

void boxed_load(Type *t) {
    unbox(t);
}

// numeric conversion of the value on the stack
static void num_convert(Type *from, Type *to) {
    int f = from->kind, t = to->kind;
    if (f == T_ENUM) f = T_INT;
    if (t == T_ENUM) t = T_INT;
    if (f == t) return;
    bool fl = f == T_LONG || f == T_ULONG, tl = t == T_LONG || t == T_ULONG;
    bool fd = f == T_DOUBLE || f == T_DECIMAL, td = t == T_DOUBLE || t == T_DECIMAL;
    bool ff = f == T_FLOAT, tf = t == T_FLOAT;
    bool fi = !fl && !fd && !ff, ti = !tl && !td && !tf;
    if (fl && tl) return;
    if (fd && td) return;
    if (f == T_UINT && (tl || tf || td)) {
        // uint widens without its sign
        op(I2L);
        push_long(0xFFFFFFFFLL);
        op(LAND);
        if (tf) op(L2F);
        else if (td) op(L2D);
        return;
    }
    if (fi && tl) op(I2L);
    else if (fi && tf) op(I2F);
    else if (fi && td) op(I2D);
    else if (fl && ti) op(L2I);
    else if (fl && tf) op(L2F);
    else if (fl && td) op(L2D);
    else if (ff && ti) op(F2I);
    else if (ff && tl) op(F2L);
    else if (ff && td) op(F2D);
    else if (fd && ti) op(D2I);
    else if (fd && tl) op(D2L);
    else if (fd && tf) op(D2F);
    if (ti) {
        switch (t) {
        case T_SBYTE: op(I2B); break;
        case T_BYTE:
            if (f != T_BYTE) {
                push_int(255);
                op(IAND);
            }
            break;
        case T_SHORT: op(I2S); break;
        case T_CHAR: case T_USHORT: op(I2C); break;
        case T_BOOL: break;
        }
    }
}

static bool needs_wrap(Type *from, Type *to) {
    if (to->kind == T_CLASS) load_members(to->cls);
    return (from->kind == T_ARRAY || is_string(from)) && to->kind == T_CLASS && to->cls != ty_object->cls &&
           (to->cls->flags & C_INTERFACE);
}

static Method *find_conversion_op(Type *from, Type *to, bool explicit_ok) {
    (void)explicit_ok;
    Type *ts[2] = {from, to};
    for (int k = 0; k < 2; k++) {
        if (ts[k]->kind != T_CLASS || !ts[k]->cls->decl) continue;
        Class *c = ts[k]->cls;
        for (int i = 0; i < c->methods.len; i++) {
            Method *m = c->methods.data[i];
            if (strcmp(m->name, "op_Implicit") || m->nparams != 1) continue;
            if (same_type(m->ret, to) && conversion_cost(from, m->params[0], NULL) >= 0) return m;
        }
    }
    return NULL;
}

// Implicit (and, from explicit_convert, explicit) conversion of the value
// on the stack.
void coerce(Type *from, Type *to, Node *e, int line) {
    (void)e;
    if (from == to || to->kind == T_ERROR || from->kind == T_ERROR || to->kind == T_VOID) return;
    if (same_type(from, to)) return;
    if (from->kind == T_NULL) {
        if (is_prim(to) || to->kind == T_ENUM) type_error(line, "cannot convert null to '%s'", type_name(to));
        return;
    }
    if ((is_numeric(from) || from->kind == T_ENUM) && (is_numeric(to) || to->kind == T_ENUM)) {
        num_convert(from, to);
        return;
    }
    if ((is_prim(from) || from->kind == T_ENUM) && is_ref(to)) {
        Type *u = unbox_type(to);
        if (u && is_numeric(from) && u->kind != from->kind) {
            num_convert(from, u);
            box(u);
            return;
        }
        box(from);
        return;
    }
    if (is_ref(from) && (is_prim(to) || to->kind == T_ENUM)) {
        Type *u = unbox_type(from);
        if (u && is_numeric(to) && u->kind != to->kind) {
            unbox(u);
            num_convert(u, to);
            return;
        }
        unbox(to);
        return;
    }
    if (needs_wrap(from, to) && !super_view(from, to->cls)) {
        invoke_static("System/Rt", "AsEnumerable", "(Ljava/lang/Object;)Ljava/lang/Iterable;");
        if (!is_class(to, "java/lang/Iterable")) checkcast(to);
        return;
    }
    if (is_ref(from) && is_ref(to)) {
        Method *m = find_conversion_op(from, to, false);
        if (m && !super_view(from, to->kind == T_CLASS ? to->cls : ty_object->cls)) {
            invoke(m, false);
            return;
        }
        // downcasts (explicit) and erased generics
        Type *ef = erasure(from), *et = erasure(to);
        if (et == ty_object || (et->kind == T_CLASS && et->cls == ty_object->cls)) return;
        if (ef->kind == T_CLASS && et->kind == T_CLASS && is_subclass(ef->cls, et->cls)) return;
        if (ef->kind == T_ARRAY && et->kind == T_ARRAY && same_type(ef, et)) return;
        checkcast(et);
        return;
    }
    if (is_ref(from) || is_ref(to)) {
        Method *m = find_conversion_op(from, to, false);
        if (m) {
            invoke(m, false);
            return;
        }
    }
    if (from->kind == T_BOOL || to->kind == T_BOOL) {
        type_error(line, "cannot convert '%s' to '%s'", type_name(from), type_name(to));
        return;
    }
    type_error(line, "cannot convert '%s' to '%s'", type_name(from), type_name(to));
}

void explicit_convert(Type *from, Type *to, int line) {
    if (from->kind == T_ERROR || to->kind == T_ERROR) return;
    if ((is_prim(from) && from->kind != T_BOOL) || from->kind == T_ENUM) {
        if ((is_prim(to) && to->kind != T_BOOL) || to->kind == T_ENUM) {
            num_convert(from, to);
            return;
        }
    }
    if (is_ref(from) && is_ref(to) && from->kind != T_NULL) {
        Method *m = find_conversion_op(from, to, true);
        if (m) {
            invoke(m, false);
            return;
        }
        Type *et = erasure(to);
        if (et->kind == T_CLASS && et->cls == ty_object->cls) return;
        if (needs_wrap(from, to)) {
            coerce(from, to, NULL, line);
            return;
        }
        checkcast(et);
        return;
    }
    coerce(from, to, NULL, line);
}

// After loading a member whose declared (erased) type is `decl`, give the
// stack value the C# type `cs`.
static bool lib_enum(Type *t) {
    return t->kind == T_ENUM && t->cls->from_lib;
}

static void adapt_load(Type *decl, Type *cs) {
    if (lib_enum(decl)) {
        unbox(cs->kind == T_ENUM ? cs : decl);
        return;
    }
    Type *e = erasure(decl);
    if (e->kind == T_ARRAY && e->elem == ty_object && cs->kind == T_ARRAY && !same_type(erasure(cs), e)) {
        // T[] from generic code: an Object[] to a typed array
        Type *el = cs->elem;
        switch (el->kind) {
        case T_INT: case T_UINT: invoke_static("System/Rt", "ToIntArray", "([Ljava/lang/Object;)[I"); return;
        case T_LONG: case T_ULONG: invoke_static("System/Rt", "ToLongArray", "([Ljava/lang/Object;)[J"); return;
        case T_DOUBLE: case T_DECIMAL: invoke_static("System/Rt", "ToDoubleArray", "([Ljava/lang/Object;)[D"); return;
        case T_CHAR: invoke_static("System/Rt", "ToCharArray", "([Ljava/lang/Object;)[C"); return;
        case T_BOOL: invoke_static("System/Rt", "ToBoolArray", "([Ljava/lang/Object;)[Z"); return;
        }
        if (is_ref(el) && el->kind != T_TVAR) {
            op(DUP);
            op(ARRAYLENGTH);
            op_newarray(el);
            invoke_static("System/Rt", "CopyArray", "([Ljava/lang/Object;[Ljava/lang/Object;)[Ljava/lang/Object;");
            checkcast(cs);
        }
        return;
    }
    if (is_ref(e) && (is_prim(cs) || cs->kind == T_ENUM)) {
        unbox(cs);
        return;
    }
    if (is_ref(e) && is_ref(cs)) {
        Type *ec = erasure(cs);
        if (ec->kind == T_CLASS && ec->cls == ty_object->cls) return;
        if (same_type(e, ec)) return;
        if (e->kind == T_CLASS && ec->kind == T_CLASS && is_subclass(e->cls, ec->cls)) return;
        checkcast(ec);
    }
}

// Before storing a value of C# type cs where the JVM expects `decl`.
static void adapt_store(Type *cs, Type *decl) {
    if (lib_enum(decl)) {
        if (cs->kind == T_ENUM) box(cs);
        return;
    }
    Type *e = erasure(decl);
    if (e->kind == T_ARRAY && e->elem == ty_object && cs->kind == T_ARRAY && !is_ref(erasure(cs->elem))) {
        invoke_static("System/Rt", "BoxArray", "(Ljava/lang/Object;)[Ljava/lang/Object;");
        return;
    }
    if (is_ref(e) && (is_prim(cs) || cs->kind == T_ENUM)) box(cs);
}

void adapt_load_pub(Type *decl, Type *cs) {
    adapt_load(decl, cs);
}
void adapt_store_pub(Type *cs, Type *decl) {
    adapt_store(cs, decl);
}

// ---------------- strings ----------------

void gen_to_string(Type *t, int line) {
    (void)line;
    switch (t->kind) {
    case T_BOOL: invoke_static("System/Rt", "Str", "(Z)Ljava/lang/String;"); return;
    case T_CHAR: invoke_static("System/Rt", "Str", "(C)Ljava/lang/String;"); return;
    case T_SBYTE: case T_BYTE: case T_SHORT: case T_USHORT: case T_INT:
        invoke_static("System/Rt", "Str", "(I)Ljava/lang/String;");
        return;
    case T_UINT: invoke_static("System/Rt", "StrU", "(I)Ljava/lang/String;"); return;
    case T_LONG: invoke_static("System/Rt", "Str", "(J)Ljava/lang/String;"); return;
    case T_ULONG: invoke_static("System/Rt", "StrU", "(J)Ljava/lang/String;"); return;
    case T_FLOAT: invoke_static("System/Rt", "Str", "(F)Ljava/lang/String;"); return;
    case T_DOUBLE: case T_DECIMAL: invoke_static("System/Rt", "Str", "(D)Ljava/lang/String;"); return;
    case T_ENUM: invoke_static(t->cls->name, "$name", "(I)Ljava/lang/String;"); return;
    }
    if (is_string(t)) {
        invoke_static("System/Rt", "Str", "(Ljava/lang/String;)Ljava/lang/String;");
        return;
    }
    invoke_static("System/Rt", "Str", "(Ljava/lang/Object;)Ljava/lang/String;");
}

static void sb_new(void) {
    op_class(NEW, class_type(jvm_class("java/lang/StringBuilder"), NULL, 0));
    op(DUP);
    invoke_special("java/lang/StringBuilder", "<init>", "()V");
}

static void sb_append_string(void) {
    invoke_virtual("java/lang/StringBuilder", "append", "(Ljava/lang/String;)Ljava/lang/StringBuilder;");
}

static void sb_finish(void) {
    invoke_virtual("java/lang/StringBuilder", "toString", "()Ljava/lang/String;");
}

static void append_value(Node *e) {
    if (e->kind == E_STRING) {
        if (!e->len) return;
        push_string(e->str, e->len);
        sb_append_string();
        return;
    }
    Type *t = gen_expr(e, NULL);
    if (t->kind == T_CHAR) {
        invoke_virtual("java/lang/StringBuilder", "append", "(C)Ljava/lang/StringBuilder;");
        return;
    }
    if (t->kind == T_INT || t->kind == T_SHORT || t->kind == T_SBYTE || t->kind == T_BYTE) {
        invoke_virtual("java/lang/StringBuilder", "append", "(I)Ljava/lang/StringBuilder;");
        return;
    }
    if (t->kind == T_LONG) {
        invoke_virtual("java/lang/StringBuilder", "append", "(J)Ljava/lang/StringBuilder;");
        return;
    }
    gen_to_string(t, e->line);
    sb_append_string();
}

static Type *gen_interp(Node *e) {
    if (e->args.len == 1 && e->args.data[0]->kind == E_STRING) {
        push_string(e->args.data[0]->str, e->args.data[0]->len);
        return ty_string;
    }
    sb_new();
    for (int i = 0; i < e->args.len; i++) {
        Node *p = e->args.data[i];
        if (p->kind == E_STRING) append_value(p);
        else if (p->str || p->flag) {
            Type *t = gen_expr(p->lhs, NULL);
            coerce(t, ty_object, NULL, p->line);
            if (p->str) push_string(p->str, strlen(p->str));
            else op(ACONST_NULL);
            push_int(p->flag ? p->ival : 0);
            invoke_static("System/Rt", "FormatValue", "(Ljava/lang/Object;Ljava/lang/String;I)Ljava/lang/String;");
            sb_append_string();
        } else append_value(p->lhs);
    }
    sb_finish();
    return ty_string;
}

// ---------------- type_of: dry runs ----------------

static bool in_lambda(void) {
    for (Ctx *c = ctx; c; c = c->outer)
        if (c->is_lambda) return true;
    return false;
}

Type *type_of(Node *e, Type *expected) {
    if (e->ty && !expected && e->kind != E_LAMBDA) return e->ty;
    if (e->kind == E_LAMBDA) {
        Type *t = new_type(T_LAMBDA);
        t->lambda = e;
        return t;
    }
    Code tmp = {0};
    tmp.cw = ctx->code->cw;
    tmp.reachable = true;
    tmp.max_locals = ctx->code->max_locals;
    tmp.stack = ctx->code->stack;
    Code *saved = ctx->code;
    bool saved_dry = dry;
    int saved_locals = ctx->locals.len;
    int saved_errors = dry_errors;
    ctx->code = &tmp;
    dry = true;
    Type *t = gen_expr(e, expected);
    dry = saved_dry;
    ctx->code = saved;
    ctx->locals.len = saved_locals;
    free(tmp.buf);
    free(tmp.lines);
    bool failed = dry_errors != saved_errors;
    if (!saved_dry) dry_errors = saved_errors;
    if (!expected && !in_lambda() && !failed && t->kind != T_LAMBDA) e->ty = t;
    if (failed && saved_dry) return t;
    return t;
}

// ---------------- constants ----------------

bool is_constant(Node *e, Node *out) {
    switch (e->kind) {
    case E_INT: case E_LONG: case E_REAL: case E_FLOAT: case E_CHAR: case E_STRING: case E_BOOL: case E_NULL:
        *out = *e;
        return true;
    case E_UNARY: {
        Node a;
        if (!is_constant(e->lhs, &a)) return false;
        *out = a;
        if (e->op == OP_NEG) {
            if (a.kind == E_REAL || a.kind == E_FLOAT) out->dval = -a.dval;
            else out->ival = -a.ival;
        } else if (e->op == OP_BITNOT) out->ival = ~a.ival;
        else if (e->op == OP_NOT) out->ival = !a.ival;
        return true;
    }
    case E_BINARY: {
        Node a, b;
        if (!is_constant(e->lhs, &a) || !is_constant(e->rhs, &b)) return false;
        if (a.kind == E_STRING || b.kind == E_STRING) {
            if (e->op != OP_ADD || a.kind != E_STRING || b.kind != E_STRING) return false;
            *out = a;
            out->str = fmt("%s%s", a.str, b.str);
            out->len = a.len + b.len;
            return true;
        }
        bool real = a.kind == E_REAL || b.kind == E_REAL || a.kind == E_FLOAT || b.kind == E_FLOAT;
        *out = a;
        if (real) {
            double x = a.kind == E_REAL || a.kind == E_FLOAT ? a.dval : a.ival;
            double y = b.kind == E_REAL || b.kind == E_FLOAT ? b.dval : b.ival;
            out->kind = E_REAL;
            switch (e->op) {
            case OP_ADD: out->dval = x + y; return true;
            case OP_SUB: out->dval = x - y; return true;
            case OP_MUL: out->dval = x * y; return true;
            case OP_DIV: out->dval = x / y; return true;
            }
            return false;
        }
        if (b.kind == E_LONG) out->kind = E_LONG;
        int64_t x = a.ival, y = b.ival;
        switch (e->op) {
        case OP_ADD: out->ival = x + y; break;
        case OP_SUB: out->ival = x - y; break;
        case OP_MUL: out->ival = x * y; break;
        case OP_DIV: if (!y) return false; out->ival = x / y; break;
        case OP_MOD: if (!y) return false; out->ival = x % y; break;
        case OP_AND: out->ival = x & y; break;
        case OP_OR: out->ival = x | y; break;
        case OP_XOR: out->ival = x ^ y; break;
        case OP_SHL: out->ival = x << y; break;
        case OP_SHR: out->ival = x >> y; break;
        default: return false;
        }
        if (out->kind == E_INT) out->ival = (int32_t)out->ival;
        return true;
    }
    case E_CAST: {
        Node a;
        if (!is_constant(e->lhs, &a)) return false;
        *out = a;
        const char *n = e->type->name;
        if (e->type->arrays || e->type->qual) return false;
        if (!strcmp(n, "double") || !strcmp(n, "float") || !strcmp(n, "decimal")) {
            if (a.kind != E_REAL && a.kind != E_FLOAT) out->dval = a.ival;
            out->kind = E_REAL;
        } else if (!strcmp(n, "int") || !strcmp(n, "long") || !strcmp(n, "char") || !strcmp(n, "short") || !strcmp(n, "byte")) {
            if (a.kind == E_REAL || a.kind == E_FLOAT) out->ival = (int64_t)a.dval;
            out->kind = !strcmp(n, "long") ? E_LONG : !strcmp(n, "char") ? E_CHAR : E_INT;
            if (!strcmp(n, "int")) out->ival = (int32_t)out->ival;
        } else return false;
        return true;
    }
    }
    return false;
}

// ---------------- names and members ----------------

enum { R_NONE, R_LOCAL, R_FIELD, R_PROP, R_GROUP, R_TYPE, R_NS, R_ELEM, R_INDEXER, R_STRCHAR, R_VALUE, R_LOCALFN };
enum { RV_NONE, RV_THIS, RV_STACK, RV_BASE };

typedef struct {
    int kind;
    Local *local;
    Field *field;
    Type *type;       // the value's C# type (R_TYPE: the type)
    Type *recv;       // receiver type
    int recv_mode;
    Method *getter, *setter;
    MethodVec group;
    char *name;
    char *ns;
    Type *elem;
    NodeVec *idx;     // indexer arguments
    int words;        // stack words pushed by prepare
    bool prepared;
    int line;
    Class *static_cls; // R_GROUP on a type
    bool ext;          // R_GROUP: static methods taking the receiver first
    Method *localfn;
    Ctx *localfn_ctx;
} Ref;

static bool static_ctx(void) {
    return !ctx->has_this;
}

static Type *this_type(void) {
    Class *c = ctx->cls;
    TypeVec a = {0};
    for (int i = 0; i < c->tparams.len; i++) vpush(a, tvar(c->tparams.data[i], c->tbounds ? c->tbounds[i] : NULL));
    return class_type(c, a.data, a.len);
}

static void load_this(void) {
    load_slot(ty_object, 0);
}

// Members of class type t named `name` (fields, properties, methods).
static bool member_ref(Type *t, const char *name, Ref *r, bool want_static, bool want_inst, int line) {
    Type *view = NULL;
    Field *f = lookup_field(t, name, &view);
    if (f && (f->is_static ? want_static : want_inst)) {
        r->kind = R_FIELD;
        r->field = f;
        r->type = f->is_static ? f->type : member_type(t, f->owner, f->type);
        return true;
    }
    Method *g = property_getter(t, name), *s = property_setter(t, name);
    if ((g && (g->is_static ? want_static : want_inst)) || (s && (s->is_static ? want_static : want_inst))) {
        r->kind = R_PROP;
        r->getter = g && (g->is_static ? want_static : want_inst) ? g : NULL;
        r->setter = s && (s->is_static ? want_static : want_inst) ? s : NULL;
        Method *m = r->getter ? r->getter : r->setter;
        Type *pt = r->getter ? m->ret : m->params[m->nparams - 1];
        r->type = m->is_static ? pt : member_type(t, m->owner, pt);
        return true;
    }
    MethodVec v = {0};
    collect_methods(t, name, want_static, want_inst, &v);
    if (v.len) {
        r->kind = R_GROUP;
        r->group = v;
        r->name = (char *)name;
        return true;
    }
    (void)line;
    return false;
}

static Class *outer_class_of(Class *c) {
    return c->outer;
}

static void classify(Node *e, Ref *r);
static Type *load_ref(Ref *r, Node *e);
static void classify_member(Node *e, Ref *r);

static Type *type_expr_type(Node *e) {
    if (e->kind == E_TYPEEXPR) return resolve_type(e->type);
    return NULL;
}

// Simple names: locals, members of this class and its outer classes, types,
// namespaces.
static void classify_name(Node *e, Ref *r) {
    r->line = e->line;
    const char *name = e->name;
    Local *l = find_local(name, NULL);
    if (l && !e->targs.len) {
        r->kind = R_LOCAL;
        r->local = l;
        r->type = l->type;
        return;
    }
    Ctx *where;
    Method *lf = find_local_function(name, &where);
    if (lf) {
        r->kind = R_LOCALFN;
        r->localfn = lf;
        r->localfn_ctx = where;
        r->name = (char *)name;
        return;
    }
    if (!e->targs.len) {
        for (Class *c = ctx->cls; c; c = outer_class_of(c)) {
            Type *t = c == ctx->cls ? this_type() : class_type(c, NULL, 0);
            bool inst = c == ctx->cls;
            if (member_ref(t, name, r, true, inst, e->line)) {
                if (r->kind == R_GROUP) {
                    r->recv = t;
                    r->recv_mode = RV_NONE;
                    r->static_cls = c;
                    // instance methods need this
                    if (c == ctx->cls) r->recv_mode = RV_THIS;
                    return;
                }
                bool st = r->kind == R_FIELD ? r->field->is_static : (r->getter ? r->getter : r->setter)->is_static;
                if (!st) {
                    if (static_ctx()) type_error(e->line, "an object reference is required for '%s'", name);
                    r->recv_mode = RV_THIS;
                    r->recv = t;
                } else r->recv_mode = RV_NONE;
                return;
            }
        }
    }
    // generic method group with explicit type arguments
    if (e->targs.len) {
        for (Class *c = ctx->cls; c; c = outer_class_of(c)) {
            Type *t = c == ctx->cls ? this_type() : class_type(c, NULL, 0);
            MethodVec v = {0};
            collect_methods(t, name, true, c == ctx->cls, &v);
            if (v.len) {
                r->kind = R_GROUP;
                r->group = v;
                r->name = (char *)name;
                r->recv = t;
                r->recv_mode = c == ctx->cls ? RV_THIS : RV_NONE;
                r->static_cls = c;
                return;
            }
        }
    }
    // using static
    Decl *d = decl_current();
    if (d && d->usings)
        for (int i = 0; i < d->usings->static_usings.len; i++) {
            TypeSyn s = {0};
            char *full = d->usings->static_usings.data[i];
            char *dot = strrchr(full, '.');
            TypeSyn q = {0};
            if (dot) {
                q.name = xstrndup(full, dot - full);
                // nested qualifiers: build a chain
                TypeSyn *cur = &q;
                char *qq = q.name;
                char *d2 = strrchr(qq, '.');
                if (d2) {
                    cur->name = d2 + 1;
                    cur->qual = xcalloc(1, sizeof(TypeSyn));
                    cur->qual->name = xstrndup(qq, d2 - qq);
                    TypeSyn *c2 = cur->qual;
                    for (char *d3; (d3 = strrchr(c2->name, '.'));) {
                        char *base = c2->name;
                        c2->name = d3 + 1;
                        c2->qual = xcalloc(1, sizeof(TypeSyn));
                        c2->qual->name = xstrndup(base, d3 - base);
                        c2 = c2->qual;
                    }
                }
                s.qual = &q;
                s.name = dot + 1;
            } else s.name = full;
            Type *t = resolve_type_q(&s, true);
            if (t && t->kind == T_CLASS && member_ref(t, name, r, true, false, e->line)) {
                r->recv = t;
                r->recv_mode = RV_NONE;
                r->static_cls = t->cls;
                return;
            }
        }
    // object's members that live in ObjectExt: GetType() means this.GetType()
    if (!strcmp(name, "GetType") && !static_ctx()) {
        Node *self = xcalloc(1, sizeof(Node));
        self->kind = E_THIS;
        self->line = e->line;
        Node *m = xcalloc(1, sizeof(Node));
        m->kind = E_MEMBER;
        m->line = e->line;
        m->lhs = self;
        m->name = (char *)name;
        classify_member(m, r);
        return;
    }
    // a type
    TypeSyn s = {0};
    s.name = (char *)name;
    s.args = e->targs;
    s.line = e->line;
    Type *t = resolve_type_q(&s, true);
    if (t) {
        r->kind = R_TYPE;
        r->type = t;
        return;
    }
    if (namespace_known(name)) {
        r->kind = R_NS;
        r->ns = (char *)name;
        return;
    }
    r->kind = R_NONE;
    type_error(e->line, "the name '%s' does not exist in the current context", name);
}

static Type *gen_expr_inner(Node *e, Type *expected);

// e.name, after its left side was classified
static void classify_member(Node *e, Ref *r) {
    r->line = e->line;
    Ref l = {0};
    Node *lhs = e->lhs;
    Type *tt = type_expr_type(lhs);
    if (tt) {
        l.kind = R_TYPE;
        l.type = tt;
    } else if (lhs->kind == E_NAME || (lhs->kind == E_MEMBER && !lhs->flag)) {
        classify(lhs, &l);
    } else if (lhs->kind == E_BASE) {
        l.kind = R_VALUE;
        load_this();
        l.type = ctx->cls->super;
        r->recv_mode = RV_BASE;
    } else {
        l.kind = R_VALUE;
        l.type = gen_expr(lhs, NULL);
    }
    if (l.kind == R_NONE) {
        r->kind = R_NONE;
        return;
    }
    if (l.kind == R_NS) {
        char *full = fmt("%s.%s", l.ns, e->name);
        TypeSyn q = {0}, s = {0};
        // resolve ns.Name as a type
        char *ns = l.ns;
        char *dot = strrchr(ns, '.');
        q.name = dot ? dot + 1 : ns;
        if (dot) {
            q.qual = xcalloc(1, sizeof(TypeSyn));
            q.qual->name = xstrndup(ns, dot - ns);
            // deeper qualifiers resolved by namespace_known on the joined name
            TypeSyn *c = q.qual;
            for (char *d3; (d3 = strrchr(c->name, '.'));) {
                char *base = c->name;
                c->name = d3 + 1;
                c->qual = xcalloc(1, sizeof(TypeSyn));
                c->qual->name = xstrndup(base, d3 - base);
                c = c->qual;
            }
        }
        s.qual = &q;
        s.name = e->name;
        s.args = e->targs;
        s.line = e->line;
        Type *t = resolve_type_q(&s, true);
        if (t) {
            r->kind = R_TYPE;
            r->type = t;
            return;
        }
        if (namespace_known(full)) {
            r->kind = R_NS;
            r->ns = full;
            return;
        }
        type_error(e->line, "the type or namespace name '%s' does not exist in the namespace '%s'", e->name, l.ns);
        r->kind = R_NONE;
        return;
    }
    if (l.kind == R_TYPE) {
        Type *t = l.type;
        // nested type
        if (t->kind == T_CLASS || t->kind == T_ENUM) {
            Class *n = find_class(fmt("%s$%s", t->cls->name, e->name));
            if (n) {
                r->kind = R_TYPE;
                TypeVec a = {0};
                for (int i = 0; i < e->targs.len; i++) vpush(a, resolve_type(e->targs.data[i]));
                r->type = class_type(n, a.data, a.len);
                return;
            }
        }
        Type *look = t;
        Class *h = NULL;
        if (is_prim(t) || is_string(t) || (t->kind == T_CLASS && t->cls == ty_object->cls)) {
            h = helper_class(t);
            if (h) look = class_type(h, NULL, 0);
        }
        if (t->kind == T_ENUM) {
            Field *f = lookup_field(t, e->name, NULL);
            if (f) {
                r->kind = R_FIELD;
                r->field = f;
                r->type = t;
                r->recv_mode = RV_NONE;
                return;
            }
        }
        if (member_ref(look, e->name, r, true, false, e->line) ||
            (h && member_ref(t, e->name, r, true, false, e->line))) {
            // uint.MaxValue is a uint, though the JVM field is an int
            if (h && is_prim(t) && r->kind == R_FIELD && !strcmp(descriptor(r->field->type), descriptor(t)))
                r->type = t;
            r->recv = look;
            r->recv_mode = RV_NONE;
            r->static_cls = look->kind == T_CLASS || look->kind == T_ENUM ? look->cls : NULL;
            return;
        }
        type_error(e->line, "'%s' does not contain a definition for '%s'", type_name(t), e->name);
        r->kind = R_NONE;
        return;
    }
    // a value: load it
    Type *t;
    if (l.kind == R_VALUE) t = l.type;
    else {
        // materialize the left side (classify may have pushed its receiver)
        t = load_ref(&l, lhs);
    }
    if (r->recv_mode != RV_BASE) r->recv_mode = RV_STACK;
    r->recv = t;
    if (t->kind == T_ERROR) {
        r->kind = R_NONE;
        return;
    }
    if (t->kind == T_ARRAY && (!strcmp(e->name, "Length") || !strcmp(e->name, "LongLength"))) {
        r->kind = R_VALUE;
        op(ARRAYLENGTH);
        r->type = ty_int;
        if (!strcmp(e->name, "LongLength")) {
            op(I2L);
            r->type = ty_long;
        }
        return;
    }
    // Nullable<T> members on boxes
    Type *u = unbox_type(t);
    if (u && !strcmp(e->name, "GetValueOrDefault")) {
        MethodVec v = {0};
        Class *hc = helper_class(u);
        if (hc) collect_methods(class_type(hc, NULL, 0), e->name, true, false, &v);
        if (v.len) {
            r->kind = R_GROUP;
            r->group = v;
            r->name = e->name;
            r->static_cls = hc;
            r->ext = true;
            return;
        }
    }
    if (u && (!strcmp(e->name, "HasValue") || !strcmp(e->name, "Value"))) {
        r->kind = R_VALUE;
        if (!strcmp(e->name, "HasValue")) {
            Label *no = new_label(), *end = new_label();
            jump(IFNULL, no);
            op(ICONST_0 + 1);
            jump(GOTO, end);
            place(no);
            op(ICONST_0);
            place(end);
            r->type = ty_bool;
        } else {
            unbox(u);
            r->type = u;
        }
        return;
    }
    if (t->kind == T_ENUM) {
        // members of a boxed enum (ToString, CompareTo, HasFlag)
        box(t);
        Type *et = new_type(T_CLASS);
        et->cls = t->cls;
        t = et;
        r->recv = t;
    }
    if (t->kind == T_ARRAY && t->rank > 1 && (!strcmp(e->name, "Length") || !strcmp(e->name, "Rank"))) {
        if (!strcmp(e->name, "Rank")) {
            op_pop(t);
            push_int(t->rank);
        } else {
            push_int(t->rank);
            invoke_static("System/ArrayExt", "MdLength", "(Ljava/lang/Object;I)I");
        }
        r->kind = R_VALUE;
        r->type = ty_int;
        return;
    }
    Class *h = helper_class(t);
    if (t->kind == T_CLASS && is_subclass(t->cls, jvm_class("java/lang/Throwable"))) {
        // Exception's members (Message, ToString...) unless the class declares its own
        Class *x = lookup_class_jvm("System/ExceptionExt");
        bool own = false;
        for (Class *k = t->cls; k && !k->from_lib; k = k->super && k->super->kind == T_CLASS ? k->super->cls : NULL) {
            load_members(k);
            for (int i = 0; i < k->methods.len; i++) {
                const char *mn = k->methods.data[i]->name;
                if (!strcmp(mn, e->name) || (!strncmp(mn, "get_", 4) && !strcmp(mn + 4, e->name))) own = true;
            }
        }
        MethodVec v = {0};
        if (x && !own) collect_methods(class_type(x, NULL, 0), e->name, true, false, &v);
        Method *g = x && !own ? find_method_exact(x, fmt("get_%s", e->name), 1) : NULL;
        if (g) {
            invoke(g, false);
            r->kind = R_VALUE;
            r->type = g->ret;
            return;
        }
        if (v.len) {
            r->kind = R_GROUP;
            r->group = v;
            r->name = e->name;
            r->static_cls = x;
            r->ext = true;
            return;
        }
    }
    if (!h || !(is_string(t) || is_prim(t) || t->kind == T_ARRAY))
        if (member_ref(t, e->name, r, false, true, e->line)) return;
    // properties of the helper class: string.Length -> StringExt.get_Length(s)
    if (h) {
        Method *g = find_method_exact(h, fmt("get_%s", e->name), 1);
        if (g && g->is_static) {
            coerce(t, g->params[0], NULL, e->line);
            invoke(g, false);
            r->kind = R_VALUE;
            r->type = g->ret;
            return;
        }
        MethodVec v = {0};
        collect_methods(class_type(h, NULL, 0), e->name, true, false, &v);
        if (v.len) {
            r->kind = R_GROUP;
            r->group = v;
            r->name = e->name;
            r->static_cls = h;
            r->ext = true;
            return;
        }
        if (member_ref(t, e->name, r, false, true, e->line)) return;
    }
    if (!h && !strcmp(e->name, "GetType")) {
        MethodVec v = {0};
        collect_methods(class_type(lookup_class_jvm("System/ObjectExt"), NULL, 0), e->name, true, false, &v);
        if (v.len) {
            r->kind = R_GROUP;
            r->group = v;
            r->name = e->name;
            r->static_cls = v.data[0]->owner;
            r->ext = true;
            return;
        }
    }
    {
        MethodVec v = {0};
        extension_methods(e->name, &v);
        if (v.len) {
            r->kind = R_GROUP;
            r->group = v;
            r->name = e->name;
            r->ext = true;
            return;
        }
    }
    if (member_ref(t, e->name, r, true, false, e->line) && r->kind == R_GROUP) return;
    type_error(e->line, "'%s' does not contain a definition for '%s'", type_name(t), e->name);
    r->kind = R_NONE;
}

static void classify_index(Node *e, Ref *r) {
    r->line = e->line;
    Type *t = gen_expr(e->lhs, NULL);
    if (e->args.len == 1 && e->args.data[0]->kind == E_FROMEND) {
        // a[^k] is a[a.Length - k] (Count for collections)
        Local *tmp = temp_local(t);
        op(DUP);
        store_slot(t, tmp->slot);
        Local *alias = add_local("$fromend", t);
        alias->slot = tmp->slot;
        Node *base = xcalloc(1, sizeof(Node));
        base->kind = E_NAME;
        base->name = "$fromend";
        base->line = e->line;
        Node *len = xcalloc(1, sizeof(Node));
        len->kind = E_MEMBER;
        len->line = e->line;
        len->lhs = base;
        len->name = t->kind == T_ARRAY || is_string(t) ? "Length" : "Count";
        Node *idx = xcalloc(1, sizeof(Node));
        idx->kind = E_BINARY;
        idx->op = OP_SUB;
        idx->line = e->line;
        idx->lhs = len;
        idx->rhs = e->args.data[0]->lhs;
        Node *copy = xcalloc(1, sizeof(Node));
        *copy = *e;
        copy->args.data = NULL;
        copy->args.len = copy->args.cap = 0;
        vpush(copy->args, idx);
        e = copy;
    }
    r->recv = t;
    r->recv_mode = RV_STACK;
    r->idx = &e->args;
    if (t->kind == T_ARRAY && t->rank > 1) {
        // a[i, j]: a[i][j], with all but the last index applied now
        if (e->args.len != t->rank) type_error(e->line, "wrong number of indices inside []; expected %d", t->rank);
        Type *cur = t;
        for (int i = 0; i + 1 < e->args.len && i + 1 < t->rank; i++) {
            gen_expr_to(e->args.data[i], ty_int);
            op(AALOAD);
            cur = cur->elem;
        }
        NodeVec *last = xcalloc(1, sizeof(NodeVec));
        vpush(*last, e->args.data[e->args.len - 1]);
        r->idx = last;
        r->recv = cur;
        r->kind = R_ELEM;
        r->type = cur->elem;
        return;
    }
    if (t->kind == T_ARRAY) {
        if (e->args.len != 1) type_error(e->line, "wrong number of indices");
        r->kind = R_ELEM;
        r->type = t->elem;
        return;
    }
    if (is_string(t)) {
        r->kind = R_STRCHAR;
        r->type = ty_char;
        return;
    }
    Method *g = NULL, *s = NULL;
    MethodVec v = {0};
    collect_methods(t, "get_Item", false, true, &v);
    for (int i = 0; i < v.len; i++)
        if (v.data[i]->nparams == e->args.len) {
            // prefer an exact index type match
            if (!g) g = v.data[i];
            Type *at = type_of(e->args.data[0], NULL);
            Type *pt = member_type(t, v.data[i]->owner, v.data[i]->params[0]);
            if (conversion_cost(at, pt, e->args.data[0]) == 0) g = v.data[i];
        }
    v.len = 0;
    collect_methods(t, "set_Item", false, true, &v);
    for (int i = 0; i < v.len; i++)
        if (v.data[i]->nparams == e->args.len + 1) s = v.data[i];
    if (!g && !s) {
        type_error(e->line, "cannot apply indexing to '%s'", type_name(t));
        r->kind = R_NONE;
        return;
    }
    r->kind = R_INDEXER;
    r->getter = g;
    r->setter = s;
    Method *m = g ? g : s;
    r->type = member_type(t, m->owner, g ? g->ret : s->params[s->nparams - 1]);
}

static void classify(Node *e, Ref *r) {
    memset(r, 0, sizeof *r);
    switch (e->kind) {
    case E_NAME: classify_name(e, r); return;
    case E_MEMBER: classify_member(e, r); return;
    case E_INDEX: classify_index(e, r); return;
    }
    r->kind = R_VALUE;
    r->type = gen_expr(e, NULL);
}

// Pushes what a store needs below the value (receiver, index). Returns the
// number of stack words.
static int lv_prepare(Ref *r) {
    r->prepared = true;
    switch (r->kind) {
    case R_LOCAL:
        if (r->local->boxed) {
            load_slot(array_of(r->local->type), r->local->slot);
            op(ICONST_0);
            return r->words = 2;
        }
        return r->words = 0;
    case R_FIELD:
        if (r->field->is_static) {
            if (r->recv_mode == RV_STACK) op_pop(r->recv);
            return r->words = 0;
        }
        if (r->recv_mode == RV_THIS) load_this();
        return r->words = 1;
    case R_PROP: {
        Method *m = r->getter ? r->getter : r->setter;
        if (m->is_static) {
            if (r->recv_mode == RV_STACK) op_pop(r->recv);
            return r->words = 0;
        }
        if (r->recv_mode == RV_THIS || r->recv_mode == RV_BASE) {
            if (r->recv_mode == RV_THIS) load_this();
        }
        return r->words = 1;
    }
    case R_ELEM:
        gen_expr_to(r->idx->data[0], ty_int);
        return r->words = 2;
    case R_STRCHAR:
        gen_expr_to(r->idx->data[0], ty_int);
        return r->words = 2;
    case R_INDEXER: {
        Method *m = r->getter ? r->getter : r->setter;
        int w = 1;
        for (int i = 0; i < r->idx->len; i++) {
            Type *pt = member_type(r->recv, m->owner, m->params[i]);
            gen_expr_to(r->idx->data[i], pt);
            adapt_store(pt, m->params[i]);
            w += slots(pt);
        }
        return r->words = w;
    }
    }
    return r->words = 0;
}

static Type *lv_load(Ref *r) {
    switch (r->kind) {
    case R_LOCAL:
        if (r->local->boxed) op_aload(r->local->type);
        else load_slot(r->local->type, r->local->slot);
        return r->type;
    case R_FIELD:
        if (r->field->is_const && r->field->is_static && r->field->owner->decl) {
            Field *f = r->field;
            if (f->cv_kind == 3) push_string(f->cv_str, strlen(f->cv_str));
            else if (f->cv_kind == 2) {
                if (f->type->kind == T_FLOAT) push_float(f->cv_dbl);
                else push_double(f->cv_dbl);
            } else if (is_wide(f->type)) push_long(f->cv_int);
            else push_int(f->cv_int);
            return r->type;
        }
        get_field(r->field);
        if (!(r->field->is_static && (r->field->owner->flags & C_ENUM))) adapt_load(r->field->type, r->type);
        return r->type;
    case R_PROP:
        if (!r->getter) {
            type_error(r->line, "the property has no getter");
            return ty_error;
        }
        invoke(r->getter, r->recv_mode == RV_BASE);
        adapt_load(r->getter->ret, r->type);
        return r->type;
    case R_ELEM:
        op_aload(r->type);
        return r->type;
    case R_STRCHAR:
        invoke_virtual("java/lang/String", "charAt", "(I)C");
        return ty_char;
    case R_INDEXER:
        if (!r->getter) {
            type_error(r->line, "the indexer has no getter");
            return ty_error;
        }
        invoke(r->getter, false);
        adapt_load(r->getter->ret, r->type);
        return r->type;
    case R_VALUE: return r->type;
    }
    return ty_error;
}

static void lv_store(Ref *r) {
    switch (r->kind) {
    case R_LOCAL:
        if (r->local->is_const) type_error(r->line, "cannot assign to a constant");
        if (r->local->boxed) op_astore(r->local->type);
        else store_slot(r->local->type, r->local->slot);
        return;
    case R_FIELD:
        adapt_store(r->type, r->field->type);
        put_field(r->field);
        return;
    case R_PROP:
        if (!r->setter) {
            // assignment to a getter-only auto property in a constructor: the backing field
            Field *bf = NULL;
            if (r->getter && r->getter->decl && r->getter->decl->field) bf = r->getter->decl->field;
            if (!bf && r->getter && r->getter->owner->decl) {
                Method *g = r->getter;
                Type *dummy;
                bf = lookup_field(class_type(g->owner, NULL, 0), fmt("<%s>k__BackingField", g->name + 4), &dummy);
            }
            if (bf) {
                adapt_store(r->type, bf->type);
                put_field(bf);
                return;
            }
            type_error(r->line, "property cannot be assigned to (it is read only)");
            op_pop(r->type);
            return;
        }
        adapt_store(r->type, r->setter->params[r->setter->nparams - 1]);
        invoke(r->setter, r->recv_mode == RV_BASE);
        return;
    case R_ELEM: op_astore(r->type); return;
    case R_STRCHAR: type_error(r->line, "strings are immutable"); return;
    case R_INDEXER:
        if (!r->setter) {
            type_error(r->line, "the indexer has no setter");
            return;
        }
        adapt_store(r->type, r->setter->params[r->setter->nparams - 1]);
        invoke(r->setter, false);
        return;
    }
    type_error(r->line, "the left-hand side of an assignment must be a variable, property or indexer");
}

// duplicate the prepared words
static void dup_words(int w) {
    if (w == 1) op(DUP);
    else if (w == 2) op(DUP2);
    else if (w > 2) type_error(0, "compound assignment to a multi-index indexer is not supported");
}

// duplicate a value of type t under w words
static void dup_value_under(Type *t, int w) {
    bool wide = is_wide(t);
    if (w == 0) op(wide ? DUP2 : DUP);
    else if (w == 1) op(wide ? DUP2_X1 : DUP_X1);
    else if (w == 2) op(wide ? DUP2_X2 : DUP_X2);
    else type_error(0, "unsupported assignment");
}

static bool is_lvalue_kind(int k) {
    return k == R_LOCAL || k == R_FIELD || k == R_PROP || k == R_ELEM || k == R_INDEXER || k == R_STRCHAR;
}

// struct values are copied when they are read from a variable
static void maybe_copy_struct(Node *src, Type *t) {
    if (!is_struct(t)) return;
    if (src->kind != E_NAME && src->kind != E_MEMBER && src->kind != E_INDEX) return;
    invoke_virtual(t->cls->name, "$copy", fmt("()L%s;", t->cls->name));
}

void gen_expr_to(Node *e, Type *t) {
    Type *s = gen_expr(e, t);
    if (s->kind == T_VOID && t->kind != T_VOID) {
        type_error(e->line, "expression has no value");
        return;
    }
    if (!implicit_ok(s, t, e) && !(s->kind == T_ERROR || t->kind == T_ERROR)) {
        // a user-defined implicit conversion?
        if (!find_conversion_op(s, t, false))
            type_error(e->line, "cannot implicitly convert type '%s' to '%s'", type_name(s), type_name(t));
    }
    coerce(s, t, e, e->line);
    maybe_copy_struct(e, t);
}

// ---------------- operators ----------------

static int arith_op(int op, Type *t) {
    int base;
    switch (op) {
    case OP_ADD: base = IADD; break;
    case OP_SUB: base = ISUB; break;
    case OP_MUL: base = IMUL; break;
    case OP_DIV: base = IDIV; break;
    case OP_MOD: base = IREM; break;
    case OP_AND: base = IAND; break;
    case OP_OR: base = IOR; break;
    case OP_XOR: base = IXOR; break;
    case OP_SHL: base = ISHL; break;
    case OP_SHR: base = ISHR; break;
    case OP_USHR: base = IUSHR; break;
    default: return NOP;
    }
    int k = 0;
    switch (t->kind) {
    case T_LONG: case T_ULONG: k = 1; break;
    case T_FLOAT: k = 2; break;
    case T_DOUBLE: case T_DECIMAL: k = 3; break;
    }
    if (base >= IAND) return base + (k == 1 ? 1 : 0);
    if (base >= ISHL) return base + (k == 1 ? 1 : 0);
    return base + k;
}

static Method *find_operator(const char *name, Type *a, Type *b) {
    Type *ts[2] = {a, b};
    Method *best = NULL;
    int bestc = 1 << 30;
    for (int k = 0; k < 2; k++) {
        Type *t = ts[k];
        if (!t || t->kind != T_CLASS || !t->cls->decl) continue;
        MethodVec v = {0};
        collect_methods(t, name, true, false, &v);
        for (int i = 0; i < v.len; i++) {
            Method *m = v.data[i];
            if (m->nparams != (b ? 2 : 1)) continue;
            int c1 = conversion_cost(a, m->params[0], NULL);
            int c2 = b ? conversion_cost(b, m->params[1], NULL) : 0;
            if (c1 < 0 || c2 < 0) continue;
            if (c1 + c2 < bestc) {
                bestc = c1 + c2;
                best = m;
            }
        }
    }
    return best;
}

static const char *op_method_name(int op) {
    switch (op) {
    case OP_ADD: return "op_Addition";
    case OP_SUB: return "op_Subtraction";
    case OP_MUL: return "op_Multiply";
    case OP_DIV: return "op_Division";
    case OP_MOD: return "op_Modulus";
    case OP_EQ: return "op_Equality";
    case OP_NE: return "op_Inequality";
    case OP_LT: return "op_LessThan";
    case OP_GT: return "op_GreaterThan";
    case OP_LE: return "op_LessThanOrEqual";
    case OP_GE: return "op_GreaterThanOrEqual";
    case OP_AND: return "op_BitwiseAnd";
    case OP_OR: return "op_BitwiseOr";
    case OP_XOR: return "op_ExclusiveOr";
    }
    return "";
}

static Type *call_operator(Method *m, Node *a, Node *b) {
    gen_expr_to(a, m->params[0]);
    if (b) gen_expr_to(b, m->params[1]);
    invoke(m, false);
    return m->ret;
}

static bool is_string_concat(Node *e) {
    if (e->kind != E_BINARY || e->op != OP_ADD) return false;
    Type *a = type_of(e->lhs, NULL), *b = type_of(e->rhs, NULL);
    if (find_operator("op_Addition", a, b)) return false;
    return is_string(a) || is_string(b);
}

static void collect_concat(Node *e, NodeVec *out) {
    if (is_string_concat(e)) {
        collect_concat(e->lhs, out);
        vpush(*out, e->rhs);
    } else vpush(*out, e);
}

// Arithmetic result type for a binary numeric operator.
static Type *binary_numeric_type(int op, Type *a, Type *b) {
    if (op == OP_SHL || op == OP_SHR || op == OP_USHR) {
        Type *p = numeric_promote(a, ty_int);
        return p;
    }
    return numeric_promote(a, b);
}

static Type *nullable_inner(Type *t) {
    Type *u = unbox_type(t);
    return u ? u : t;
}

static Type *gen_binary(Node *e, Type *expected) {
    (void)expected;
    int op_ = e->op;
    if (op_ == OP_LAND || op_ == OP_LOR || (op_ >= OP_EQ && op_ <= OP_GE)) {
        Type *a = type_of(e->lhs, NULL), *b = type_of(e->rhs, NULL);
        Method *m = find_operator(op_method_name(op_), a, b);
        if (m) return call_operator(m, e->lhs, e->rhs);
        Label *f = new_label(), *end = new_label();
        gen_cond(e, f, false);
        op(ICONST_0 + 1);
        jump(GOTO, end);
        place(f);
        op(ICONST_0);
        place(end);
        return ty_bool;
    }
    if (op_ == OP_COALESCE) {
        Type *a = type_of(e->lhs, NULL);
        Type *b = type_of(e->rhs, expected);
        Type *u = unbox_type(a);
        Label *end = new_label();
        if (u && (is_prim(b) || b->kind == T_ENUM)) {
            Label *isnull = new_label();
            gen_expr(e->lhs, NULL);
            op(DUP);
            jump(IFNULL, isnull);
            unbox(u);
            Type *rt = numeric_promote(u, b);
            if (!is_numeric(u) || !is_numeric(b)) rt = u;
            coerce(u, rt, NULL, e->line);
            jump(GOTO, end);
            place(isnull);
            op(POP);
            gen_expr_to(e->rhs, rt);
            place(end);
            return rt;
        }
        Type *rt = a;
        if (a->kind == T_NULL) rt = b;
        else if (!implicit_ok(b, a, e->rhs) && implicit_ok(a, b, NULL)) rt = b;
        if (expected && is_ref(expected) && implicit_ok(a, expected, NULL) && implicit_ok(b, expected, e->rhs)) rt = expected;
        Type *at = gen_expr(e->lhs, NULL);
        coerce(at, rt, NULL, e->line);
        op(DUP);
        jump(IFNONNULL, end);
        op(POP);
        gen_expr_to(e->rhs, rt);
        place(end);
        return rt;
    }
    if (is_string_concat(e)) {
        NodeVec parts = {0};
        collect_concat(e, &parts);
        sb_new();
        for (int i = 0; i < parts.len; i++) append_value(parts.data[i]);
        sb_finish();
        return ty_string;
    }
    Type *a = type_of(e->lhs, NULL), *b = type_of(e->rhs, NULL);
    Method *m = find_operator(op_method_name(op_), a, b);
    if (m) return call_operator(m, e->lhs, e->rhs);
    // delegates: a + b (combination) is not supported
    Type *ua = nullable_inner(a), *ub = nullable_inner(b);
    if (ua->kind == T_BOOL && ub->kind == T_BOOL && (op_ == OP_AND || op_ == OP_OR || op_ == OP_XOR)) {
        gen_expr_to(e->lhs, ty_bool);
        gen_expr_to(e->rhs, ty_bool);
        op(arith_op(op_, ty_int));
        return ty_bool;
    }
    // enums
    if (ua->kind == T_ENUM || ub->kind == T_ENUM) {
        Type *rt = ua->kind == T_ENUM ? ua : ub;
        Type *ta = gen_expr(e->lhs, NULL);
        coerce(ta, ua, NULL, e->line);
        num_convert(ua, ty_int);
        Type *tb = gen_expr(e->rhs, NULL);
        coerce(tb, ub, NULL, e->line);
        num_convert(ub, ty_int);
        op(arith_op(op_, ty_int));
        if (op_ == OP_SUB && ua->kind == T_ENUM && ub->kind == T_ENUM) return ty_int;
        return rt;
    }
    if (!is_numeric(ua) || !is_numeric(ub)) {
        if (a->kind != T_ERROR && b->kind != T_ERROR)
            type_error(e->line, "operator cannot be applied to operands of type '%s' and '%s'", type_name(a), type_name(b));
        gen_discard(e->lhs);
        gen_discard(e->rhs);
        op(ICONST_0);
        return ty_error;
    }
    Type *rt = binary_numeric_type(op_, ua, ub);
    if ((op_ == OP_AND || op_ == OP_OR || op_ == OP_XOR || op_ >= OP_SHL) && !is_integral(rt) && op_ != OP_USHR) {
        if (op_ == OP_SHL || op_ == OP_SHR || op_ == OP_AND || op_ == OP_OR || op_ == OP_XOR)
            if (!is_integral(rt)) type_error(e->line, "operator cannot be applied to floating-point operands");
    }
    Type *ta = gen_expr(e->lhs, NULL);
    coerce(ta, ua, NULL, e->line);
    num_convert(ua, rt);
    Type *tb = gen_expr(e->rhs, NULL);
    coerce(tb, ub, NULL, e->line);
    if (op_ == OP_SHL || op_ == OP_SHR || op_ == OP_USHR) num_convert(ub, ty_int);
    else num_convert(ub, rt);
    if (rt->kind == T_UINT && (op_ == OP_DIV || op_ == OP_MOD)) {
        invoke_static("java/lang/Integer", op_ == OP_DIV ? "divideUnsigned" : "remainderUnsigned", "(II)I");
        return rt;
    }
    if (rt->kind == T_ULONG && (op_ == OP_DIV || op_ == OP_MOD)) {
        invoke_static("java/lang/Long", op_ == OP_DIV ? "divideUnsigned" : "remainderUnsigned", "(JJ)J");
        return rt;
    }
    if ((rt->kind == T_UINT || rt->kind == T_ULONG) && op_ == OP_SHR) op_ = OP_USHR;
    op(arith_op(op_, rt));
    return rt;
}

// conditional jumps
static void cmp_jump(int op_, Type *t, Label *l, bool jump_if) {
    int rel = op_;
    if (!jump_if) {
        switch (op_) {
        case OP_EQ: rel = OP_NE; break;
        case OP_NE: rel = OP_EQ; break;
        case OP_LT: rel = OP_GE; break;
        case OP_LE: rel = OP_GT; break;
        case OP_GT: rel = OP_LE; break;
        case OP_GE: rel = OP_LT; break;
        }
    }
    int k = t->kind;
    bool unsig = k == T_UINT || k == T_ULONG;
    if (k == T_LONG || k == T_ULONG) {
        if (unsig) invoke_static("java/lang/Long", "compareUnsigned", "(JJ)I");
        else op(LCMP);
    } else if (k == T_FLOAT || k == T_DOUBLE || k == T_DECIMAL) {
        // NaN compares false: G for < <=, L for > >=
        bool g = op_ == OP_LT || op_ == OP_LE;
        if (k == T_FLOAT) op(g ? FCMPG : FCMPL);
        else op(g ? DCMPG : DCMPL);
    } else if (unsig) {
        invoke_static("java/lang/Integer", "compareUnsigned", "(II)I");
    } else {
        static const int ic[] = {[OP_EQ] = IF_ICMPEQ, [OP_NE] = IF_ICMPNE, [OP_LT] = IF_ICMPLT,
                                 [OP_LE] = IF_ICMPLE, [OP_GT] = IF_ICMPGT, [OP_GE] = IF_ICMPGE};
        jump(ic[rel], l);
        return;
    }
    static const int zc[] = {[OP_EQ] = IFEQ, [OP_NE] = IFNE, [OP_LT] = IFLT,
                             [OP_LE] = IFLE, [OP_GT] = IFGT, [OP_GE] = IFGE};
    jump(zc[rel], l);
}

static bool is_null_lit(Node *e) {
    return e->kind == E_NULL || (e->kind == E_DEFAULT && !e->type);
}

static bool value_equality(Type *t) {
    return is_string(t) || (t->kind == T_CLASS && (t->cls->flags & (C_RECORD | C_STRUCT))) || unbox_type(t) != NULL;
}

void gen_cond(Node *e, Label *l, bool jump_if) {
    if (e->kind == E_UNARY && e->op == OP_NOT) {
        Type *t = type_of(e->lhs, NULL);
        if (t->kind == T_BOOL || t->kind == T_ERROR || unbox_type(t)) {
            gen_cond(e->lhs, l, !jump_if);
            return;
        }
    }
    if (e->kind == E_BOOL) {
        if (!!e->ival == jump_if) jump(GOTO, l);
        return;
    }
    if (e->kind == E_BINARY && (e->op == OP_LAND || e->op == OP_LOR)) {
        Type *a = type_of(e->lhs, NULL), *b = type_of(e->rhs, NULL);
        if (find_operator(e->op == OP_LAND ? "op_BitwiseAnd" : "op_BitwiseOr", a, b)) goto value;
        bool is_and = e->op == OP_LAND;
        if (is_and == jump_if) {
            Label *skip = new_label();
            gen_cond(e->lhs, skip, !jump_if);
            gen_cond(e->rhs, l, jump_if);
            place(skip);
        } else {
            gen_cond(e->lhs, l, jump_if);
            gen_cond(e->rhs, l, jump_if);
        }
        return;
    }
    if (e->kind == E_IS) {
        Type *t = gen_expr(e->lhs, NULL);
        Local *v = temp_local(t);
        store_slot(t, v->slot);
        if (jump_if) {
            Label *fail = new_label();
            gen_pattern(e->rhs, t, v, fail);
            jump(GOTO, l);
            place(fail);
        } else gen_pattern(e->rhs, t, v, l);
        return;
    }
    if (e->kind == E_BINARY && e->op >= OP_EQ && e->op <= OP_GE) {
        Type *a = type_of(e->lhs, NULL), *b = type_of(e->rhs, NULL);
        Method *m = find_operator(op_method_name(e->op), a, b);
        if (m) {
            call_operator(m, e->lhs, e->rhs);
            jump(jump_if ? IFNE : IFEQ, l);
            return;
        }
        bool eq = e->op == OP_EQ || e->op == OP_NE;
        if (eq && (is_null_lit(e->rhs) || is_null_lit(e->lhs)) && (is_ref(a) || is_ref(b))) {
            Node *x = is_null_lit(e->rhs) ? e->lhs : e->rhs;
            gen_expr(x, NULL);
            bool want_null = (e->op == OP_EQ) == jump_if;
            jump(want_null ? IFNULL : IFNONNULL, l);
            return;
        }
        Type *ua = nullable_inner(a), *ub = nullable_inner(b);
        if (eq && is_ref(a) && is_ref(b) && (a->kind != T_TVAR || b->kind != T_TVAR)) {
            if (value_equality(a) || value_equality(b)) {
                gen_expr(e->lhs, NULL);
                gen_expr(e->rhs, NULL);
                invoke_static("java/util/Objects", "equals", "(Ljava/lang/Object;Ljava/lang/Object;)Z");
                jump((e->op == OP_EQ) == jump_if ? IFNE : IFEQ, l);
                return;
            }
            gen_expr(e->lhs, NULL);
            gen_expr(e->rhs, NULL);
            jump((e->op == OP_EQ) == jump_if ? IF_ACMPEQ : IF_ACMPNE, l);
            return;
        }
        if (eq && (unbox_type(a) || unbox_type(b)) && (a != ua || b != ub)) {
            // nullable == value: compare boxes
            Type *ta = gen_expr(e->lhs, NULL);
            if (is_prim(ta) || ta->kind == T_ENUM) {
                Type *target = unbox_type(b) ? unbox_type(b) : ta;
                if (is_numeric(ta) && is_numeric(target)) num_convert(ta, target);
                box(is_numeric(ta) && is_numeric(target) ? target : ta);
            }
            Type *tb = gen_expr(e->rhs, NULL);
            if (is_prim(tb) || tb->kind == T_ENUM) {
                Type *target = unbox_type(a) ? unbox_type(a) : tb;
                if (is_numeric(tb) && is_numeric(target)) num_convert(tb, target);
                box(is_numeric(tb) && is_numeric(target) ? target : tb);
            }
            invoke_static("java/util/Objects", "equals", "(Ljava/lang/Object;Ljava/lang/Object;)Z");
            jump((e->op == OP_EQ) == jump_if ? IFNE : IFEQ, l);
            return;
        }
        if ((ua->kind == T_BOOL && ub->kind == T_BOOL) || (ua->kind == T_ENUM && ub->kind == T_ENUM) ||
            (ua->kind == T_ENUM && ub->kind == T_INT) || (ua->kind == T_INT && ub->kind == T_ENUM)) {
            Type *ta = gen_expr(e->lhs, NULL);
            coerce(ta, ua, NULL, e->line);
            Type *tb = gen_expr(e->rhs, NULL);
            coerce(tb, ub, NULL, e->line);
            cmp_jump(e->op, ty_int, l, jump_if);
            return;
        }
        if (!is_numeric(ua) || !is_numeric(ub)) {
            if (a->kind != T_ERROR && b->kind != T_ERROR)
                type_error(e->line, "operator cannot be applied to operands of type '%s' and '%s'", type_name(a), type_name(b));
            return;
        }
        Type *ct = numeric_promote(ua, ub);
        Type *ta = gen_expr(e->lhs, NULL);
        coerce(ta, ua, NULL, e->line);
        num_convert(ua, ct);
        Type *tb = gen_expr(e->rhs, NULL);
        coerce(tb, ub, NULL, e->line);
        num_convert(ub, ct);
        cmp_jump(e->op, ct, l, jump_if);
        return;
    }
value:;
    Type *t = gen_expr(e, ty_bool);
    if (unbox_type(t) && unbox_type(t)->kind == T_BOOL) {
        // bool? in a condition: null is false
        Label *isnull = new_label(), *end = new_label();
        op(DUP);
        jump(IFNULL, isnull);
        unbox(ty_bool);
        jump(GOTO, end);
        place(isnull);
        op(POP);
        op(ICONST_0);
        place(end);
        t = ty_bool;
    }
    if (t->kind != T_BOOL && t->kind != T_ERROR) type_error(e->line, "cannot implicitly convert type '%s' to 'bool'", type_name(t));
    jump(jump_if ? IFNE : IFEQ, l);
}

static Type *gen_unary(Node *e, Type *expected) {
    (void)expected;
    Type *t = type_of(e->lhs, NULL);
    const char *on = e->op == OP_NEG ? "op_UnaryNegation" : e->op == OP_NOT ? "op_LogicalNot" : e->op == OP_BITNOT ? "op_OnesComplement" : "op_UnaryPlus";
    Method *m = find_operator(on, t, NULL);
    if (m) return call_operator(m, e->lhs, NULL);
    if (e->op == OP_NOT) {
        Label *f = new_label(), *end = new_label();
        gen_cond(e->lhs, f, true);
        op(ICONST_0 + 1);
        jump(GOTO, end);
        place(f);
        op(ICONST_0);
        place(end);
        return ty_bool;
    }
    t = gen_expr(e->lhs, NULL);
    Type *u = nullable_inner(t);
    if (u != t) {
        unbox(u);
        t = u;
    }
    if (t->kind == T_ENUM && e->op == OP_BITNOT) {
        push_int(-1);
        op(IXOR);
        return t;
    }
    if (!is_numeric(t)) {
        type_error(e->line, "operator cannot be applied to operand of type '%s'", type_name(t));
        return ty_error;
    }
    Type *rt = numeric_promote(t, ty_int);
    num_convert(t, rt);
    if (e->op == OP_NEG) {
        if (rt->kind == T_UINT) rt = ty_long, op(I2L);
        op(INEG + (rt->kind == T_LONG || rt->kind == T_ULONG ? 1 : rt->kind == T_FLOAT ? 2 : rt->kind == T_DOUBLE || rt->kind == T_DECIMAL ? 3 : 0));
    } else if (e->op == OP_BITNOT) {
        if (rt->kind == T_LONG || rt->kind == T_ULONG) {
            push_long(-1);
            op(LXOR);
        } else {
            push_int(-1);
            op(IXOR);
        }
    }
    return rt;
}

// ++ and --
static Type *gen_incdec(Node *e, bool want) {
    bool inc = e->kind == E_PREINC || e->kind == E_POSTINC;
    bool post = e->kind == E_POSTINC || e->kind == E_POSTDEC;
    Ref r;
    classify(e->lhs, &r);
    if (!is_lvalue_kind(r.kind)) {
        type_error(e->line, "the operand of an increment or decrement operator must be a variable, property or indexer");
        return ty_error;
    }
    Type *t = r.type;
    Method *opm = find_operator(inc ? "op_Increment" : "op_Decrement", t, NULL);
    if (r.kind == R_LOCAL && !r.local->boxed && (t->kind == T_INT) && !opm) {
        if (want && post) load_slot(t, r.local->slot);
        emit_u1(IINC);
        emit_u1(r.local->slot);
        emit_u1(inc ? 1 : 0xFF);
        if (want && !post) load_slot(t, r.local->slot);
        return want ? t : ty_void;
    }
    int w = lv_prepare(&r);
    dup_words(w);
    lv_load(&r);
    if (want && post) dup_value_under(t, w);
    if (opm) {
        invoke(opm, false);
    } else {
        Type *u = nullable_inner(t);
        if (u != t) unbox(u);
        Type *ct = u->kind == T_ENUM ? ty_int : numeric_promote(u, ty_int);
        if (!is_numeric(u) && u->kind != T_ENUM) type_error(e->line, "operator ++/-- cannot be applied to '%s'", type_name(t));
        num_convert(u, ct);
        switch (ct->kind) {
        case T_LONG: case T_ULONG: push_long(1); break;
        case T_FLOAT: push_float(1); break;
        case T_DOUBLE: case T_DECIMAL: push_double(1); break;
        default: op(ICONST_0 + 1);
        }
        op(arith_op(inc ? OP_ADD : OP_SUB, ct));
        num_convert(ct, u);
        if (u != t) box(u);
    }
    if (want && !post) dup_value_under(t, w);
    lv_store(&r);
    return want ? t : ty_void;
}

static Type *gen_assign(Node *e, bool want) {
    if (e->lhs->kind == E_DISCARD) {
        gen_discard(e->rhs);
        return ty_void;
    }
    if (e->lhs->kind == E_TUPLE) {
        type_error(e->line, "tuple deconstruction is not supported");
        return ty_error;
    }
    Ref r;
    classify(e->lhs, &r);
    if (r.kind == R_NONE) {
        gen_discard(e->rhs);
        return ty_error;
    }
    if (!is_lvalue_kind(r.kind)) {
        type_error(e->line, "the left-hand side of an assignment must be a variable, property or indexer");
        gen_discard(e->rhs);
        return ty_error;
    }
    Type *t = r.type;
    if (r.kind == R_FIELD && r.field->readonly && !(ctx->m && ctx->m->is_ctor) &&
        !(ctx->m && !strcmp(ctx->m->jname, "<clinit>")))
        type_error(e->line, "a readonly field cannot be assigned to (except in a constructor)");
    int w = lv_prepare(&r);
    if (e->op == 0) {
        if (e->rhs->kind == E_ARRAYLIT) gen_array_literal(e->rhs, t);
        else gen_expr_to(e->rhs, t);
        if (want) dup_value_under(t, w);
        lv_store(&r);
        return want ? t : ty_void;
    }
    if (e->op == OP_COALESCE) {
        dup_words(w);
        lv_load(&r);
        Label *have = new_label(), *end = new_label();
        op(DUP);
        jump(IFNONNULL, have);
        op(POP);
        gen_expr_to(e->rhs, t);
        if (want) dup_value_under(t, w);
        lv_store(&r);
        jump(GOTO, end);
        place(have);
        // stack: prepared words, value
        if (want) {
            if (w == 1) {
                op(SWAP);
                op(POP);
            } else if (w == 2) {
                op(DUP_X2);
                op(POP);
                op(POP2);
            }
        } else {
            op(POP);
            for (int i = 0; i < w; i++) op(POP);
        }
        place(end);
        return want ? t : ty_void;
    }
    // compound: lv op= rhs
    Type *rt = type_of(e->rhs, NULL);
    if (t->kind == T_CLASS && (is_delegate(t) || sam_method(t->cls)) && (e->op == OP_ADD || e->op == OP_SUB)) {
        dup_words(w);
        lv_load(&r);
        gen_expr_to(e->rhs, t);
        gen_delegate_combine(t, e->op == OP_SUB);
        if (want) dup_value_under(t, w);
        lv_store(&r);
        return want ? t : ty_void;
    }
    Method *opm = find_operator(op_method_name(e->op), t, rt);
    dup_words(w);
    lv_load(&r);
    if (opm) {
        Type *rr = gen_expr(e->rhs, NULL);
        coerce(rr, opm->params[1], NULL, e->line);
        invoke(opm, false);
        coerce(opm->ret, t, NULL, e->line);
    } else if (is_string(t) && e->op == OP_ADD) {
        // s += x
        Local *tmp = temp_local(ty_string);
        store_slot(ty_string, tmp->slot);
        sb_new();
        load_slot(ty_string, tmp->slot);
        gen_to_string(ty_string, e->line);
        sb_append_string();
        append_value(e->rhs);
        sb_finish();
    } else {
        Type *u = nullable_inner(t);
        if (u != t) unbox(u);
        Type *ru = nullable_inner(rt);
        Type *ct;
        if (u->kind == T_BOOL) ct = ty_bool;
        else if (u->kind == T_ENUM) ct = ty_int;
        else if (!is_numeric(u) || (!is_numeric(ru) && ru->kind != T_ENUM)) {
            type_error(e->line, "operator cannot be applied to operands of type '%s' and '%s'", type_name(t), type_name(rt));
            return ty_error;
        } else ct = binary_numeric_type(e->op, u, ru);
        num_convert(u, ct);
        Type *got = gen_expr(e->rhs, NULL);
        coerce(got, ru, NULL, e->line);
        if (e->op == OP_SHL || e->op == OP_SHR) num_convert(ru, ty_int);
        else num_convert(ru, ct->kind == T_BOOL ? ty_bool : ct);
        int o = e->op;
        if ((ct->kind == T_UINT || ct->kind == T_ULONG) && o == OP_SHR) o = OP_USHR;
        op(arith_op(o, ct->kind == T_BOOL ? ty_int : ct));
        num_convert(ct, u); // compound assignment narrows implicitly
        if (u != t) box(u);
    }
    if (want) dup_value_under(t, w);
    lv_store(&r);
    return want ? t : ty_void;
}

// ---------------- patterns ----------------

static void bind_pattern_var(const char *name, Type *t) {
    // value of type t on the stack
    Local *l = new_var(name, t);
    store_local(l);
}

static void gen_const_compare(Node *c, Type *t, Local *v, Label *fail) {
    Node *x = c;
    if (x->kind == E_NULL) {
        load_slot(t, v->slot);
        if (!is_ref(t)) {
            jump(GOTO, fail);
            op(POP);
            return;
        }
        jump(IFNONNULL, fail);
        return;
    }
    Type *ct = type_of(x, NULL);
    if (is_string(t) || is_string(ct)) {
        load_slot(t, v->slot);
        gen_expr(x, NULL);
        invoke_static("java/util/Objects", "equals", "(Ljava/lang/Object;Ljava/lang/Object;)Z");
        jump(IFEQ, fail);
        return;
    }
    if (is_ref(t) && (is_prim(ct) || ct->kind == T_ENUM)) {
        // object matched against a constant: type check then compare
        Type *b = box_type(ct);
        load_slot(t, v->slot);
        op_class(INSTANCEOF, b);
        jump(IFEQ, fail);
        load_slot(t, v->slot);
        unbox(ct);
        gen_expr(x, NULL);
        cmp_jump(OP_EQ, ct->kind == T_ENUM ? ty_int : ct, fail, false);
        return;
    }
    Type *ut = nullable_inner(t);
    if (ut != t) {
        load_slot(t, v->slot);
        jump(IFNULL, fail);
    }
    Type *cmpt = (is_numeric(ut) && is_numeric(ct)) ? numeric_promote(ut, ct) : ut->kind == T_ENUM ? ty_int : ut;
    load_slot(t, v->slot);
    if (ut != t) unbox(ut);
    num_convert(ut, cmpt);
    Type *g = gen_expr(x, NULL);
    if (is_numeric(g) || g->kind == T_ENUM) num_convert(g, cmpt);
    if (is_ref(cmpt)) {
        jump(IF_ACMPNE, fail);
        return;
    }
    cmp_jump(OP_EQ, cmpt, fail, false);
}

void gen_pattern(Node *p, Type *t, Local *v, Label *fail) {
    switch (p->kind) {
    case P_ANY: return;
    case P_VAR:
        if (p->name) {
            load_slot(t, v->slot);
            bind_pattern_var(p->name, t);
        }
        return;
    case P_CONST: gen_const_compare(p->lhs, t, v, fail); return;
    case P_NOT: {
        Label *ok = new_label();
        gen_pattern(p->lhs, t, v, ok);
        jump(GOTO, fail);
        place(ok);
        return;
    }
    case P_AND:
        gen_pattern(p->lhs, t, v, fail);
        gen_pattern(p->rhs, t, v, fail);
        return;
    case P_OR: {
        Label *next = new_label(), *ok = new_label();
        gen_pattern(p->lhs, t, v, next);
        jump(GOTO, ok);
        place(next);
        gen_pattern(p->rhs, t, v, fail);
        place(ok);
        return;
    }
    case P_REL: {
        Type *ct = type_of(p->lhs, NULL);
        Type *ut = nullable_inner(t);
        if (is_ref(t) && ut == t) {
            Type *b = box_type(ct);
            load_slot(t, v->slot);
            op_class(INSTANCEOF, b);
            jump(IFEQ, fail);
            ut = ct;
        } else if (ut != t) {
            load_slot(t, v->slot);
            jump(IFNULL, fail);
        }
        Type *cmpt = numeric_promote(ut, ct);
        load_slot(t, v->slot);
        if (is_ref(t)) unbox(ut);
        num_convert(ut, cmpt);
        Type *g = gen_expr(p->lhs, NULL);
        num_convert(g, cmpt);
        cmp_jump(p->op, cmpt, fail, false);
        return;
    }
    case P_TYPE: {
        Type *pt = resolve_type_q(p->type, true);
        if (!pt && p->lhs) { // a constant such as Color.Red
            gen_const_compare(p->lhs, t, v, fail);
            return;
        }
        if (!pt) {
            pt = resolve_type(p->type);
            return;
        }
        if (p->flag && p->lhs && pt->kind != T_CLASS && pt->kind != T_ENUM && !is_prim(pt) && pt->kind != T_ARRAY) {
            gen_const_compare(p->lhs, t, v, fail);
            return;
        }
        if (is_ref(t)) {
            Type *check = (is_prim(pt) || pt->kind == T_ENUM) ? box_type(pt) : erasure(pt);
            load_slot(t, v->slot);
            op_class(INSTANCEOF, check);
            jump(IFEQ, fail);
            if (p->name) {
                load_slot(t, v->slot);
                if (is_prim(pt) || pt->kind == T_ENUM) unbox(pt);
                else checkcast(pt);
                bind_pattern_var(p->name, pt);
            }
        } else {
            // a value type: matches when the types are the same
            if (!same_type(nullable_inner(t), pt) && !implicit_ok(t, pt, NULL)) jump(GOTO, fail);
            else if (p->name) {
                load_slot(t, v->slot);
                coerce(t, pt, NULL, p->line);
                bind_pattern_var(p->name, pt);
            }
        }
        return;
    }
    case P_PROP: {
        Type *pt = t;
        Local *obj = v;
        if (p->type) {
            pt = resolve_type(p->type);
            if (is_ref(t)) {
                load_slot(t, v->slot);
                op_class(INSTANCEOF, erasure(pt));
                jump(IFEQ, fail);
                load_slot(t, v->slot);
                checkcast(pt);
                obj = temp_local(pt);
                store_slot(pt, obj->slot);
            }
        } else if (is_ref(t)) {
            load_slot(t, v->slot);
            jump(IFNULL, fail);
        }
        for (int i = 0; i < p->args.len; i++) {
            Node *m = p->args.data[i];
            // obj.Name
            Node acc = {0};
            acc.kind = E_MEMBER;
            acc.line = m->line;
            Node base = {0};
            base.kind = E_NAME;
            base.line = m->line;
            base.name = "$pat";
            Local *alias = add_local("$pat", pt);
            alias->slot = obj->slot;
            alias->boxed = false;
            acc.lhs = &base;
            acc.name = m->name;
            Type *mt = gen_expr(&acc, NULL);
            Local *mv = temp_local(mt);
            store_slot(mt, mv->slot);
            gen_pattern(m->rhs, mt, mv, fail);
        }
        if (p->name) {
            load_slot(pt, obj->slot);
            bind_pattern_var(p->name, pt);
        }
        return;
    }
    }
    type_error(p->line, "unsupported pattern");
}

// ---------------- the expression switch ----------------

Type *element_type(Type *t);

static Type *gen_switch_expr(Node *e, Type *expected) {
    Type *t = gen_expr(e->lhs, NULL);
    Local *v = temp_local(t);
    store_slot(t, v->slot);
    // the result type: the expected type, or the arms' best common type
    Type *rt = expected;
    if (!rt || rt->kind == T_VOID) {
        rt = NULL;
        for (int i = 0; i < e->args.len; i++) {
            Node *arm = e->args.data[i];
            if (arm->rhs->kind == E_THROWX) continue;
            // types of arm values need pattern variables: declare them in a dry run
            int saved = ctx->locals.len;
            Code tmp = {0};
            tmp.cw = ctx->code->cw;
            tmp.reachable = true;
            tmp.max_locals = ctx->code->max_locals;
            Code *sc = ctx->code;
            bool sd = dry;
            ctx->code = &tmp;
            dry = true;
            Label *f = new_label();
            gen_pattern(arm->lhs, t, v, f);
            Type *at = gen_expr(arm->rhs, NULL);
            dry = sd;
            ctx->code = sc;
            ctx->locals.len = saved;
            if (!rt || rt->kind == T_NULL) rt = at;
            else if (at->kind != T_NULL && !implicit_ok(at, rt, arm->rhs) && implicit_ok(rt, at, NULL)) rt = at;
        }
        if (!rt) rt = ty_object;
    }
    Label *end = new_label();
    for (int i = 0; i < e->args.len; i++) {
        Node *arm = e->args.data[i];
        push_scope();
        Label *next = new_label();
        gen_pattern(arm->lhs, t, v, next);
        if (arm->cond) gen_cond(arm->cond, next, false);
        gen_expr_to(arm->rhs, rt);
        jump(GOTO, end);
        pop_scope();
        place(next);
    }
    load_slot(t, v->slot);
    coerce(t, ty_object, NULL, e->line);
    invoke_static("System/Rt", "SwitchFail", "(Ljava/lang/Object;)Ljava/lang/RuntimeException;");
    op(ATHROW);
    place(end);
    return rt;
}

// ---------------- the conditional operator ----------------

static Type *gen_conditional(Node *e, Type *expected) {
    Type *a = e->lhs->kind == E_THROWX ? NULL : type_of(e->lhs, NULL);
    Type *b = e->rhs->kind == E_THROWX ? NULL : type_of(e->rhs, NULL);
    Type *rt;
    if (!a) rt = b;
    else if (!b) rt = a;
    else if (same_type(a, b)) rt = a;
    else if (a->kind == T_NULL) rt = is_ref(b) ? b : box_type(b);
    else if (b->kind == T_NULL) rt = is_ref(a) ? a : box_type(a);
    else if (implicit_ok(a, b, e->lhs) && !implicit_ok(b, a, e->rhs)) rt = b;
    else if (implicit_ok(b, a, e->rhs) && !implicit_ok(a, b, e->lhs)) rt = a;
    else if (is_numeric(a) && is_numeric(b)) rt = numeric_promote(a, b);
    else rt = expected ? expected : a;
    if (expected && expected->kind != T_VOID && a && b && implicit_ok(a, expected, e->lhs) && implicit_ok(b, expected, e->rhs) &&
        (!implicit_ok(a, b, e->lhs) && !implicit_ok(b, a, e->rhs)))
        rt = expected;
    if (!rt) rt = expected ? expected : ty_object;
    Label *f = new_label(), *end = new_label();
    gen_cond(e->cond, f, false);
    gen_expr_to(e->lhs, rt);
    jump(GOTO, end);
    place(f);
    gen_expr_to(e->rhs, rt);
    place(end);
    return rt;
}

// ---------------- the main switch ----------------

static Type *load_ref(Ref *r, Node *e) {
    switch (r->kind) {
    case R_NONE: return ty_error;
    case R_TYPE: type_error(e->line, "'%s' is a type, which is not valid in the given context", type_name(r->type)); return ty_error;
    case R_NS: type_error(e->line, "'%s' is a namespace, which is not valid in the given context", r->ns); return ty_error;
    case R_GROUP:
    case R_LOCALFN: {
        if (r->recv_mode == RV_STACK) op_pop(r->recv);
        Type *g = new_type(T_GROUP);
        g->group = e;
        return g;
    }
    case R_VALUE: return r->type;
    }
    if (r->kind == R_FIELD && r->field->is_const && r->field->is_static && r->field->owner->decl) {
        if (r->recv_mode == RV_STACK) op_pop(r->recv);
        return lv_load(r);
    }
    lv_prepare(r);
    return lv_load(r);
}

static Type *gen_conditional_access(Node *e) {
    // lhs?.member: null when lhs is null
    Type *t = gen_expr(e->lhs, NULL);
    Label *isnull = new_label(), *end = new_label();
    op(DUP);
    jump(IFNULL, isnull);
    // re-run the member access with the value on the stack
    Local *tmp = temp_local(t);
    store_slot(t, tmp->slot);
    Local *alias = add_local("$cond", t);
    alias->slot = tmp->slot;
    Node base = {0};
    base.kind = E_NAME;
    base.name = "$cond";
    base.line = e->line;
    Node copy = *e;
    copy.flag = false;
    copy.lhs = &base;
    copy.ty = NULL;
    Type *rt = gen_expr(&copy, NULL);
    if (rt->kind == T_VOID) {
        jump(GOTO, end);
        place(isnull);
        op(POP);
        place(end);
        return ty_void;
    }
    if (is_prim(rt) || rt->kind == T_ENUM) {
        box(rt);
        rt = box_type(rt);
    }
    jump(GOTO, end);
    place(isnull);
    // the null is on the stack already
    place(end);
    return rt;
}

Type *default_value(Type *t) {
    switch (t->kind) {
    case T_LONG: case T_ULONG: push_long(0); break;
    case T_FLOAT: push_float(0); break;
    case T_DOUBLE: case T_DECIMAL: push_double(0); break;
    case T_CLASS:
        if (is_struct(t)) {
            op_class(NEW, t);
            op(DUP);
            invoke_special(t->cls->name, "<init>", "()V");
            break;
        }
        op(ACONST_NULL);
        break;
    case T_ARRAY: case T_TVAR: case T_NULL: op(ACONST_NULL); break;
    case T_VOID: case T_ERROR: break;
    default: op(ICONST_0);
    }
    return t;
}

static Type *gen_expr_inner(Node *e, Type *expected) {
    if (!dry && ctx->code->reachable) line_number(e->line);
    switch (e->kind) {
    case E_INT:
        if (expected && (expected->kind == T_LONG || expected->kind == T_ULONG)) {
            push_long(e->ival);
            return expected;
        }
        if (expected && (expected->kind == T_DOUBLE || expected->kind == T_DECIMAL) ) {
            push_double((double)e->ival);
            return expected;
        }
        push_int(e->ival);
        return e->flag ? ty_uint : ty_int;
    case E_LONG: push_long(e->ival); return e->flag ? ty_ulong : ty_long;
    case E_REAL: push_double(e->dval); return e->flag ? ty_decimal : ty_double;
    case E_FLOAT: push_float(e->dval); return ty_float;
    case E_CHAR: push_int(e->ival); return ty_char;
    case E_STRING: push_string(e->str, e->len); return ty_string;
    case E_BOOL: op(ICONST_0 + !!e->ival); return ty_bool;
    case E_NULL: op(ACONST_NULL); return ty_null;
    case E_INTERP: return gen_interp(e);
    case E_THIS:
        if (static_ctx()) type_error(e->line, "keyword 'this' is not valid in a static member");
        load_this();
        return this_type();
    case E_BASE:
        load_this();
        return ctx->cls->super;
    case E_NAME:
    case E_MEMBER:
    case E_INDEX: {
        if ((e->kind == E_MEMBER || e->kind == E_INDEX) && e->flag) return gen_conditional_access(e);
        Ref r;
        classify(e, &r);
        if (r.kind == R_GROUP || r.kind == R_LOCALFN) {
            if (expected && (is_delegate(expected) || (expected->kind == T_CLASS && sam_method(expected->cls)))) {
                if (r.recv_mode == RV_STACK) op_pop(r.recv);
                return gen_group_to_delegate(e, expected);
            }
        }
        return load_ref(&r, e);
    }
    case E_CALL: return gen_call(e, expected);
    case E_NEW: {
        Type *t = e->type ? resolve_type(e->type) : expected;
        if (!t) {
            type_error(e->line, "target-typed new() needs a known type");
            return ty_error;
        }
        return gen_new_object(t, &e->args, e->init, e->line);
    }
    case E_WITH: {
        Type *t = gen_expr(e->lhs, NULL);
        if (t->kind != T_CLASS || !(t->cls->flags & C_RECORD || is_struct(t))) {
            type_error(e->line, "'with' needs a record or struct");
            return ty_error;
        }
        invoke_virtual(t->cls->name, "$copy", fmt("()L%s;", t->cls->name));
        gen_object_init(t, e->init);
        return t;
    }
    case E_NEWARRAY: {
        Type *et = NULL;
        if (e->type) et = resolve_type(e->type);
        if (!e->args.len) {
            // new T[] { ... } or new[] { ... }
            Type *at;
            if (et) at = array_of(et);
            else {
                // infer from the elements
                Type *best = NULL;
                for (int i = 0; i < e->init->args.len; i++) {
                    Type *x = type_of(e->init->args.data[i], NULL);
                    if (!best || best->kind == T_NULL) best = x;
                    else if (x->kind != T_NULL && !implicit_ok(x, best, e->init->args.data[i]) && implicit_ok(best, x, NULL)) best = x;
                }
                at = array_of(best ? best : ty_object);
            }
            if (et && e->ival > 1) at = md_array_of(et, e->ival);
            gen_array_literal(e->init, at);
            return at;
        }
        if (e->args.len > 1) {
            Type *at = md_array_of(et, e->args.len);
            for (int i = 0; i < e->args.len; i++) gen_expr_to(e->args.data[i], ty_int);
            op_class(MULTIANEWARRAY, at);
            emit_u1(e->args.len);
            stack_adj(1 - e->args.len);
            if (e->init) {
                op(POP);
                gen_array_literal(e->init, at);
            }
            return at;
        }
        gen_expr_to(e->args.data[0], ty_int);
        op_newarray(et);
        Type *at = array_of(et);
        if (is_struct(et)) {
            // fill with default values
            op(DUP);
            invoke_static(et->cls->name, "$fill", fmt("([L%s;)V", et->cls->name));
        }
        if (e->init) {
            // new int[3] { 1, 2, 3 }: size given and elements
            op(POP);
            gen_array_literal(e->init, at);
        }
        return at;
    }
    case E_ARRAYLIT: {
        if (!expected) {
            type_error(e->line, "a collection expression needs a target type");
            return ty_error;
        }
        if (expected->kind == T_ARRAY) {
            gen_array_literal(e, expected);
            return expected;
        }
        if (is_class(expected, "java/lang/Iterable") || is_class(expected, "System/Collections/Generic/IList") ||
            is_class(expected, "System/Collections/Generic/IReadOnlyList") || is_class(expected, "System/Collections/Generic/ICollection")) {
            Class *lc = jvm_class("System/Collections/Generic/List");
            Type **a = xmalloc(sizeof(Type *));
            a[0] = expected->nargs ? expected->args[0] : ty_object;
            Type *lt = class_type(lc, a, 1);
            NodeVec none = {0};
            gen_new_object(lt, &none, e, e->line);
            return lt;
        }
        NodeVec none = {0};
        return gen_new_object(expected, &none, e, e->line);
    }
    case E_UNARY: return gen_unary(e, expected);
    case E_PREINC: case E_PREDEC: case E_POSTINC: case E_POSTDEC: return gen_incdec(e, true);
    case E_BINARY: return gen_binary(e, expected);
    case E_ASSIGN: return gen_assign(e, true);
    case E_COND: return gen_conditional(e, expected);
    case E_CAST: {
        Type *t = resolve_type(e->type);
        Type *s = gen_expr(e->lhs, t);
        if (s->kind == T_LAMBDA || s->kind == T_GROUP) return t;
        explicit_convert(s, t, e->line);
        return t;
    }
    case E_IS: {
        Label *f = new_label(), *end = new_label();
        gen_cond(e, f, false);
        op(ICONST_0 + 1);
        jump(GOTO, end);
        place(f);
        op(ICONST_0);
        place(end);
        return ty_bool;
    }
    case E_AS: {
        Type *t = e->type ? resolve_type(e->type) : ty_error;
        if (is_prim(t)) {
            type_error(e->line, "the as operator must be used with a reference or nullable type");
            return ty_error;
        }
        Type *s = gen_expr(e->lhs, NULL);
        coerce(s, ty_object, NULL, e->line);
        Label *ok = new_label();
        op(DUP);
        op_class(INSTANCEOF, erasure(t));
        jump(IFNE, ok);
        op(POP);
        op(ACONST_NULL);
        place(ok);
        checkcast(t);
        return t;
    }
    case E_LAMBDA: {
        if (expected && (is_delegate(expected) || (expected->kind == T_CLASS && sam_method(expected->cls))))
            return gen_lambda(e, expected);
        // natural type: Func<...>/Action<...> when the parameters are typed
        bool typed = true;
        for (int i = 0; i < e->params.len; i++)
            if (!e->params.data[i]->type) typed = false;
        if (typed) {
            TypeVec ps = {0};
            for (int i = 0; i < e->params.len; i++) vpush(ps, resolve_type(e->params.data[i]->type));
            // the body's type, through a Func with an unknown result
            Type *probe;
            int n = ps.len;
            Class *fc = jvm_class(fmt("System/Func$%d", n + 1));
            Type **a = xcalloc(n + 1, sizeof(Type *));
            for (int i = 0; i < n; i++) a[i] = ps.data[i];
            a[n] = ty_object;
            Type *rt = NULL;
            probe = class_type(fc, a, n + 1);
            if (lambda_fits(e, probe, &rt) && rt && rt->kind != T_VOID) {
                a[n] = rt;
                return gen_lambda(e, class_type(fc, a, n + 1));
            }
            Class *ac = jvm_class(n ? fmt("System/Action$%d", n) : "System/Action");
            return gen_lambda(e, class_type(ac, a, n));
        }
        if (!dry) type_error(e->line, "cannot infer the type of the lambda expression");
        Type *t = new_type(T_LAMBDA);
        t->lambda = e;
        return t;
    }
    case E_DEFAULT: {
        Type *t = e->type ? resolve_type(e->type) : expected;
        if (!t) {
            op(ACONST_NULL);
            return ty_null;
        }
        return default_value(t);
    }
    case E_TYPEOF: {
        Type *t = resolve_type(e->type);
        Type *b = is_prim(t) || t->kind == T_ENUM ? box_type(t) : erasure(t);
        op2(LDC_W, dry ? 1 : cp_class(ctx->code->cw, internal_name(b)));
        return class_type(jvm_class("java/lang/Class"), NULL, 0);
    }
    case E_NAMEOF: {
        Node *x = e->lhs;
        const char *n = x->kind == E_NAME || x->kind == E_MEMBER ? x->name : "?";
        push_string(n, strlen(n));
        return ty_string;
    }
    case E_SWITCH: return gen_switch_expr(e, expected);
    case E_THROWX: {
        Type *t = gen_expr(e->lhs, NULL);
        coerce(t, erasure(t), NULL, e->line);
        op(ATHROW);
        if (expected) {
            // the stack after athrow is empty and unreachable: pretend a value
            stack_adj(slots(expected));
            return expected;
        }
        return ty_null;
    }
    case E_TYPEEXPR: type_error(e->line, "'%s' is a type, which is not valid in the given context", e->type->name); return ty_error;
    case E_TUPLE: type_error(e->line, "tuples are not supported"); return ty_error;
    case E_OUTVAR: type_error(e->line, "out variable declaration outside an argument list"); return ty_error;
    case E_ARGMOD: return gen_expr(e->lhs, expected);
    case E_DISCARD: type_error(e->line, "'_' is not a value"); return ty_error;
    case E_FROMEND: type_error(e->line, "'^' is only supported as an index"); return ty_error;
    case E_INITOBJ: type_error(e->line, "unexpected initializer"); return ty_error;
    }
    type_error(e->line, "unsupported expression");
    return ty_error;
}

Type *gen_expr(Node *e, Type *expected) {
    return gen_expr_inner(e, expected);
}

// Evaluates an expression statement, leaving nothing on the stack.
void gen_discard(Node *e) {
    switch (e->kind) {
    case E_ASSIGN: gen_assign(e, false); return;
    case E_PREINC: case E_PREDEC: case E_POSTINC: case E_POSTDEC: gen_incdec(e, false); return;
    }
    Type *t = gen_expr(e, NULL);
    if (t->kind == T_LAMBDA || t->kind == T_GROUP) return;
    op_pop(t);
}

// The target of a call: a method group (receiver emitted as needed) or a
// delegate value (emitted; its type is returned).
Type *call_target_expr(Node *fn, Target *tg) {
    if (fn->kind != E_NAME && fn->kind != E_MEMBER) {
        Type *t = gen_expr(fn, NULL);
        if (t->kind == T_ERROR) return t;
        if (!(t->kind == T_CLASS && (is_delegate(t) || sam_method(t->cls)))) {
            type_error(fn->line, "'%s' is not invocable", type_name(t));
            op_pop(t);
            return ty_error;
        }
        return t;
    }
    Ref r;
    classify(fn, &r);
    if (r.kind == R_NONE) return ty_error;
    if (r.kind == R_GROUP) {
        tg->group = r.group;
        tg->recv = r.recv;
        tg->ext = r.ext;
        tg->mode = r.recv_mode == RV_THIS ? 1 : r.recv_mode == RV_STACK ? 2 : r.recv_mode == RV_BASE ? 3 : 0;
        if (r.ext) tg->mode = 2;
        return NULL;
    }
    if (fn->kind == E_MEMBER && (r.kind == R_PROP || r.kind == R_FIELD) && r.recv_mode == RV_STACK && r.type &&
        !(r.type->kind == T_CLASS && (is_delegate(r.type) || sam_method(r.type->cls)))) {
        // list.Count(): a property that is not invocable, so an extension method
        MethodVec v = {0};
        extension_methods(fn->name, &v);
        if (v.len) {
            tg->group = v;
            tg->recv = r.recv;
            tg->ext = true;
            tg->mode = 2;
            return NULL;
        }
    }
    Type *t = load_ref(&r, fn);
    if (t->kind == T_ERROR) return t;
    if (!(t->kind == T_CLASS && (is_delegate(t) || sam_method(t->cls)))) {
        type_error(fn->line, "'%s' is not a method or delegate", fn->name);
        op_pop(t);
        return ty_error;
    }
    return t;
}
