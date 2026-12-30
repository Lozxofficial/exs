// Types, and the types of expressions.
#include "cc.h"

Type *ty_void = &(Type){TY_VOID, 1, 1};
Type *ty_bool = &(Type){TY_BOOL, 1, 1};
Type *ty_char = &(Type){TY_CHAR, 1, 1};
Type *ty_short = &(Type){TY_SHORT, 2, 2};
Type *ty_int = &(Type){TY_INT, 4, 4};
Type *ty_long = &(Type){TY_LONG, 8, 8};
Type *ty_uchar = &(Type){TY_CHAR, 1, 1, true};
Type *ty_ushort = &(Type){TY_SHORT, 2, 2, true};
Type *ty_uint = &(Type){TY_INT, 4, 4, true};
Type *ty_ulong = &(Type){TY_LONG, 8, 8, true};
Type *ty_float = &(Type){TY_FLOAT, 4, 4};
Type *ty_double = &(Type){TY_DOUBLE, 8, 8};
Type *ty_ldouble = &(Type){TY_DOUBLE, 8, 8}; // long double is double on exs
Type *ty_nullptr = &(Type){TY_NULLPTR, 8, 8};

static Type *new_type(TypeKind kind, int size, int align) {
    Type *ty = xcalloc(1, sizeof(Type));
    ty->kind = kind;
    ty->size = size;
    ty->align = align;
    return ty;
}

bool is_integer(Type *ty) {
    TypeKind k = ty->kind;
    return k == TY_BOOL || k == TY_CHAR || k == TY_SHORT || k == TY_INT || k == TY_LONG || k == TY_ENUM;
}

bool is_flonum(Type *ty) { return ty->kind == TY_FLOAT || ty->kind == TY_DOUBLE || ty->kind == TY_LDOUBLE; }
bool is_numeric(Type *ty) { return is_integer(ty) || is_flonum(ty); }
bool is_class(Type *ty) { return ty->kind == TY_STRUCT || ty->kind == TY_UNION; }

bool is_compatible(Type *t1, Type *t2) {
    if (t1 == t2) return true;
    if (t1->origin) return is_compatible(t1->origin, t2);
    if (t2->origin) return is_compatible(t1, t2->origin);
    if (t1->kind != t2->kind) return false;
    switch (t1->kind) {
    case TY_CHAR:
    case TY_SHORT:
    case TY_INT:
    case TY_LONG:
        return t1->is_unsigned == t2->is_unsigned;
    case TY_FLOAT:
    case TY_DOUBLE:
    case TY_LDOUBLE:
    case TY_VOID:
    case TY_BOOL:
        return true;
    case TY_PTR:
    case TY_REF:
        return is_compatible(t1->base, t2->base);
    case TY_FUNC: {
        if (!is_compatible(t1->return_ty, t2->return_ty)) return false;
        if (t1->is_variadic != t2->is_variadic) return false;
        Type *p1 = t1->params, *p2 = t2->params;
        for (; p1 && p2; p1 = p1->next, p2 = p2->next)
            if (!is_compatible(p1, p2)) return false;
        return p1 == NULL && p2 == NULL;
    }
    case TY_ARRAY:
        if (!is_compatible(t1->base, t2->base)) return false;
        return t1->array_len < 0 || t2->array_len < 0 || t1->array_len == t2->array_len;
    default:
        return false;
    }
}

Type *copy_type(Type *ty) {
    Type *ret = xcalloc(1, sizeof(Type));
    *ret = *ty;
    ret->origin = ty;
    if (ty->cls && !ty->cls->complete && (ty->kind == TY_STRUCT || ty->kind == TY_UNION)) {
        Class *c = ty->cls;
        c->copies = realloc(c->copies, sizeof(Type *) * (c->ncopies + 1));
        c->copies[c->ncopies++] = ret;
    }
    return ret;
}

Type *const_of(Type *ty) {
    if (ty->is_const) return ty;
    Type *t = copy_type(ty);
    t->is_const = true;
    return t;
}

// The type without const, for comparisons
Type *unqual(Type *ty) {
    while (ty->is_const && ty->origin && !ty->origin->is_const && ty->kind == ty->origin->kind) return ty->origin;
    if (!ty->is_const) return ty;
    Type *t = copy_type(ty);
    t->is_const = false;
    return t;
}

Type *strip_ref(Type *ty) { return ty->kind == TY_REF ? ty->base : ty; }

Type *pointer_to(Type *base) {
    Type *ty = new_type(TY_PTR, 8, 8);
    ty->base = base;
    ty->is_unsigned = true;
    return ty;
}

Type *ref_to(Type *base, bool rv) {
    Type *ty = new_type(TY_REF, 8, 8);
    ty->base = base;
    ty->is_unsigned = true;
    ty->is_rvref = rv;
    return ty;
}

Type *func_type(Type *return_ty) {
    Type *ty = new_type(TY_FUNC, 1, 1);
    ty->return_ty = return_ty;
    return ty;
}

Type *array_of(Type *base, int len) {
    Type *ty = new_type(TY_ARRAY, base->size * len, base->align);
    ty->base = base;
    ty->array_len = len;
    return ty;
}

Type *vla_of(Type *base, Node *len) {
    Type *ty = new_type(TY_VLA, 8, 8);
    ty->base = base;
    ty->vla_len = len;
    return ty;
}

Type *enum_type(void) {
    Type *ty = new_type(TY_ENUM, 4, 4);
    ty->is_unsigned = true;
    return ty;
}

Type *struct_type(void) { return new_type(TY_STRUCT, 0, 1); }

static void str_type(Str *s, Type *ty) {
    if (ty->is_const && ty->kind != TY_PTR && ty->kind != TY_REF) str_puts(s, "const ");
    switch (ty->kind) {
    case TY_VOID: str_puts(s, "void"); break;
    case TY_BOOL: str_puts(s, cplusplus ? "bool" : "_Bool"); break;
    case TY_CHAR: str_puts(s, ty->is_unsigned ? "unsigned char" : "char"); break;
    case TY_SHORT: str_puts(s, ty->is_unsigned ? "unsigned short" : "short"); break;
    case TY_INT: str_puts(s, ty->is_unsigned ? "unsigned int" : "int"); break;
    case TY_LONG: str_puts(s, ty->is_unsigned ? "unsigned long" : "long"); break;
    case TY_FLOAT: str_puts(s, "float"); break;
    case TY_DOUBLE: str_puts(s, "double"); break;
    case TY_LDOUBLE: str_puts(s, "long double"); break;
    case TY_NULLPTR: str_puts(s, "std::nullptr_t"); break;
    case TY_ENUM:
        str_puts(s, ty->enum_name ? ty->enum_name : "enum");
        break;
    case TY_PTR:
        if (ty->base->kind == TY_FUNC) {
            str_type(s, ty->base->return_ty);
            str_puts(s, "(*)(");
            for (Type *p = ty->base->params; p; p = p->next) {
                str_type(s, p);
                if (p->next) str_puts(s, ",");
            }
            str_puts(s, ")");
            break;
        }
        str_type(s, ty->base);
        str_puts(s, ty->is_const ? "*const" : "*");
        break;
    case TY_REF:
        str_type(s, ty->base);
        str_puts(s, ty->is_rvref ? "&&" : "&");
        break;
    case TY_ARRAY:
    case TY_VLA:
        str_type(s, ty->base);
        str_printf(s, "[%d]", ty->kind == TY_ARRAY ? ty->array_len : 0);
        break;
    case TY_FUNC:
        str_type(s, ty->return_ty);
        str_puts(s, "(");
        for (Type *p = ty->params; p; p = p->next) {
            str_type(s, p);
            if (p->next) str_puts(s, ",");
        }
        str_puts(s, ")");
        break;
    case TY_STRUCT:
    case TY_UNION:
        if (ty->cls) str_puts(s, ty->cls->qname);
        else if (ty->name) str_printf(s, "%s %.*s", ty->kind == TY_UNION ? "union" : "struct", ty->name->len, ty->name->loc);
        else str_printf(s, "struct@%p", (void *)(ty->origin ? ty->origin : ty));
        break;
    }
}

char *type_str(Type *ty) {
    Str s = {0};
    str_type(&s, ty);
    str_add(&s, "", 1);
    return s.buf;
}

static Type *base_of(Type *t) {
    while (t->origin && t->kind == t->origin->kind && !t->cls && (t->kind == TY_STRUCT || t->kind == TY_UNION)) t = t->origin;
    return t;
}

// Exact sameness for overloading and templates (const counts).
bool same_type(Type *a, Type *b) {
    if (a == b) return true;
    if (a->kind != b->kind || a->is_const != b->is_const) return false;
    switch (a->kind) {
    case TY_CHAR:
    case TY_SHORT:
    case TY_INT:
    case TY_LONG:
        return a->is_unsigned == b->is_unsigned;
    case TY_PTR:
        return same_type(a->base, b->base);
    case TY_REF:
        return a->is_rvref == b->is_rvref && same_type(a->base, b->base);
    case TY_ARRAY:
        return a->array_len == b->array_len && same_type(a->base, b->base);
    case TY_STRUCT:
    case TY_UNION:
        if (a->cls || b->cls) return a->cls == b->cls;
        return base_of(a) == base_of(b);
    case TY_ENUM: {
        Type *x = a, *y = b;
        while (x->origin) x = x->origin;
        while (y->origin) y = y->origin;
        return x == y || (a->enum_name && b->enum_name && !strcmp(a->enum_name, b->enum_name));
    }
    case TY_FUNC: {
        if (!same_type(a->return_ty, b->return_ty) || a->is_variadic != b->is_variadic) return false;
        Type *p = a->params, *q = b->params;
        for (; p && q; p = p->next, q = q->next)
            if (!same_type(p, q)) return false;
        return !p && !q;
    }
    default:
        return true;
    }
}

static Type *get_common_type(Type *ty1, Type *ty2) {
    if (ty1->base && ty1->kind != TY_REF) return pointer_to(ty1->base);
    if (ty1->kind == TY_FUNC) return pointer_to(ty1);
    if (ty2->kind == TY_FUNC) return pointer_to(ty2);
    if (ty1->kind == TY_LDOUBLE || ty2->kind == TY_LDOUBLE) return ty_ldouble;
    if (ty1->kind == TY_DOUBLE || ty2->kind == TY_DOUBLE) return ty_double;
    if (ty1->kind == TY_FLOAT || ty2->kind == TY_FLOAT) return ty_float;
    if (ty1->size < 4) ty1 = ty_int;
    if (ty2->size < 4) ty2 = ty_int;
    if (ty1->size != ty2->size) return (ty1->size < ty2->size) ? ty2 : ty1;
    if (ty2->is_unsigned) return ty2;
    if (ty1->kind == TY_ENUM) return ty1->is_unsigned ? ty_uint : ty_int;
    return ty1;
}

Type *common_type(Type *ty1, Type *ty2) { return get_common_type(ty1, ty2); }

// The usual arithmetic conversions.
static void usual_arith_conv(Node **lhs, Node **rhs) {
    Type *ty = get_common_type((*lhs)->ty, (*rhs)->ty);
    *lhs = new_cast(*lhs, ty);
    *rhs = new_cast(*rhs, ty);
}

void add_type(Node *node) {
    if (!node || node->ty) return;
    add_type(node->lhs);
    add_type(node->rhs);
    add_type(node->cond);
    add_type(node->then);
    add_type(node->els);
    add_type(node->init);
    add_type(node->inc);
    for (Node *n = node->body; n; n = n->next) add_type(n);
    for (Node *n = node->args; n; n = n->next) add_type(n);

    switch (node->kind) {
    case ND_NUM:
        node->ty = ty_int;
        return;
    case ND_ADD:
    case ND_SUB:
    case ND_MUL:
    case ND_DIV:
    case ND_MOD:
    case ND_BITAND:
    case ND_BITOR:
    case ND_BITXOR:
        usual_arith_conv(&node->lhs, &node->rhs);
        node->ty = node->lhs->ty;
        return;
    case ND_NEG: {
        Type *ty = get_common_type(ty_int, node->lhs->ty);
        node->lhs = new_cast(node->lhs, ty);
        node->ty = ty;
        return;
    }
    case ND_ASSIGN:
        if (node->lhs->ty->kind == TY_ARRAY) error_tok(node->lhs->tok, "not an lvalue");
        if (node->lhs->ty->kind != TY_STRUCT && node->lhs->ty->kind != TY_UNION)
            node->rhs = new_cast(node->rhs, node->lhs->ty);
        node->ty = node->lhs->ty;
        return;
    case ND_EQ:
    case ND_NE:
    case ND_LT:
    case ND_LE:
        usual_arith_conv(&node->lhs, &node->rhs);
        node->ty = cplusplus ? ty_bool : ty_int;
        return;
    case ND_FUNCALL:
        node->ty = node->func_ty->return_ty;
        return;
    case ND_NOT:
    case ND_LOGOR:
    case ND_LOGAND:
        node->ty = cplusplus ? ty_bool : ty_int;
        return;
    case ND_BITNOT:
    case ND_SHL:
    case ND_SHR: {
        Type *ty = node->lhs->ty;
        if (ty->size < 4 || ty->kind == TY_BOOL || ty->kind == TY_ENUM) {
            node->lhs = new_cast(node->lhs, ty->kind == TY_ENUM && ty->size == 4 ? ty_int : ty_int);
            ty = ty_int;
        }
        node->ty = ty;
        return;
    }
    case ND_VAR:
    case ND_VLA_PTR:
        node->ty = node->var->ty;
        return;
    case ND_COND:
        if (node->then->ty->kind == TY_VOID || node->els->ty->kind == TY_VOID) {
            node->ty = ty_void;
        } else if (is_class(node->then->ty)) {
            node->ty = node->then->ty;
        } else if (node->then->ty->kind == TY_NULLPTR && node->els->ty->kind == TY_PTR) {
            node->ty = node->els->ty;
            node->then = new_cast(node->then, node->ty);
        } else if (node->els->ty->kind == TY_NULLPTR && node->then->ty->kind == TY_PTR) {
            node->ty = node->then->ty;
            node->els = new_cast(node->els, node->ty);
        } else {
            usual_arith_conv(&node->then, &node->els);
            node->ty = node->then->ty;
        }
        return;
    case ND_COMMA:
        node->ty = node->rhs->ty;
        return;
    case ND_MEMBER:
        node->ty = node->member->ty;
        return;
    case ND_ADDR: {
        node->ty = pointer_to(node->lhs->ty);
        return;
    }
    case ND_DEREF:
        if (!node->lhs->ty->base) error_tok(node->tok, "invalid pointer dereference");
        if (node->lhs->ty->base->kind == TY_VOID) error_tok(node->tok, "dereferencing a void pointer");
        node->ty = node->lhs->ty->base;
        return;
    case ND_STMT_EXPR:
        if (node->body) {
            Node *stmt = node->body;
            while (stmt->next) stmt = stmt->next;
            if (stmt->kind == ND_EXPR_STMT) {
                node->ty = stmt->lhs->ty;
                return;
            }
        }
        node->ty = ty_void;
        return;
    case ND_LABEL_VAL:
        node->ty = pointer_to(ty_void);
        return;
    case ND_CAS:
        add_type(node->cas_addr);
        add_type(node->cas_old);
        add_type(node->cas_new);
        node->ty = ty_bool;
        if (node->cas_addr->ty->kind != TY_PTR) error_tok(node->cas_addr->tok, "pointer expected");
        if (node->cas_old->ty->kind != TY_PTR) error_tok(node->cas_old->tok, "pointer expected");
        return;
    case ND_EXCH:
        if (node->lhs->ty->kind != TY_PTR) error_tok(node->cas_addr->tok, "pointer expected");
        node->ty = node->lhs->ty->base;
        return;
    case ND_CLEANUP_EXPR:
        node->ty = node->lhs->ty;
        add_type(node->cleanup);
        return;
    default:
        return;
    }
}

// Type every node of a tree (C++ builds some subtrees without typing them).
void add_type_all(Node *node) {
    if (!node) return;
    add_type_all(node->lhs);
    add_type_all(node->rhs);
    add_type_all(node->cond);
    add_type_all(node->then);
    add_type_all(node->els);
    add_type_all(node->init);
    add_type_all(node->inc);
    add_type_all(node->cleanup);
    for (Node *n = node->body; n; n = n->next) add_type_all(n);
    for (Node *n = node->args; n; n = n->next) add_type_all(n);
    add_type(node);
}
