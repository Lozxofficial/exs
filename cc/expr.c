// The C parser, part 2: expressions, builtins, and constant evaluation.
#include "cxx.h"

extern StringArray global_refs;

static Node *conditional(Token **rest, Token *tok);
static Node *logor(Token **rest, Token *tok);
static Node *logand(Token **rest, Token *tok);
static Node *bitor(Token **rest, Token *tok);
static Node *bitxor(Token **rest, Token *tok);
static Node *bitand(Token **rest, Token *tok);
static Node *equality(Token **rest, Token *tok);
static Node *relational(Token **rest, Token *tok);
static Node *shift(Token **rest, Token *tok);
static Node *add(Token **rest, Token *tok);
static Node *mul(Token **rest, Token *tok);
static Node *postfix(Token **rest, Token *tok);
static Node *primary(Token **rest, Token *tok);

// --- constant evaluation ---

int64_t eval(Node *node) { return eval2(node, NULL); }

static int64_t eval_cast(int64_t val, Type *ty) {
    if (!is_integer(ty) && ty->kind != TY_PTR) return val;
    switch (ty->size) {
    case 1:
        if (ty->kind == TY_BOOL) return val != 0;
        return ty->is_unsigned ? (uint8_t)val : (int8_t)val;
    case 2: return ty->is_unsigned ? (uint16_t)val : (int16_t)val;
    case 4: return ty->is_unsigned ? (uint32_t)val : (int32_t)val;
    }
    return val;
}

// Evaluate a constant expression. A pointer constant is a label plus an
// offset: `label` receives the label (for global initializers).
int64_t eval2(Node *node, char ***label) {
    add_type(node);
    if (is_flonum(node->ty)) return (int64_t)eval_double(node);

    switch (node->kind) {
    case ND_ADD: return eval2(node->lhs, label) + eval(node->rhs);
    case ND_SUB: {
        // label - label of the same object is a plain number
        char **l1 = NULL, **l2 = NULL;
        int64_t a = eval2(node->lhs, label ? &l1 : NULL), b = eval2(node->rhs, label ? &l2 : NULL);
        if (l2) {
            if (!l1 || strcmp(*l1, *l2)) error_tok(node->tok, "not a compile-time constant");
            return a - b;
        }
        if (l1) *label = l1;
        return a - b;
    }
    case ND_MUL: return eval(node->lhs) * eval(node->rhs);
    case ND_DIV: {
        int64_t r = eval(node->rhs);
        if (r == 0) error_tok(node->tok, "division by zero");
        char **l = NULL;
        int64_t a = eval2(node->lhs, label ? &l : NULL);
        if (l) error_tok(node->tok, "not a compile-time constant");
        if (node->ty->is_unsigned) return (uint64_t)a / (uint64_t)r;
        return a / r;
    }
    case ND_NEG: return -eval(node->lhs);
    case ND_MOD: {
        int64_t r = eval(node->rhs);
        if (r == 0) error_tok(node->tok, "division by zero");
        if (node->ty->is_unsigned) return (uint64_t)eval(node->lhs) % (uint64_t)r;
        return eval(node->lhs) % r;
    }
    case ND_BITAND: return eval(node->lhs) & eval(node->rhs);
    case ND_BITOR: return eval(node->lhs) | eval(node->rhs);
    case ND_BITXOR: return eval(node->lhs) ^ eval(node->rhs);
    case ND_SHL: return eval_cast((uint64_t)eval(node->lhs) << eval(node->rhs), node->ty);
    case ND_SHR:
        if (node->ty->is_unsigned && node->ty->size == 8) return (uint64_t)eval(node->lhs) >> eval(node->rhs);
        if (node->ty->is_unsigned) return (uint32_t)eval(node->lhs) >> eval(node->rhs);
        return eval(node->lhs) >> eval(node->rhs);
    case ND_EQ:
        if (is_flonum(node->lhs->ty)) return eval_double(node->lhs) == eval_double(node->rhs);
        return eval(node->lhs) == eval(node->rhs);
    case ND_NE:
        if (is_flonum(node->lhs->ty)) return eval_double(node->lhs) != eval_double(node->rhs);
        return eval(node->lhs) != eval(node->rhs);
    case ND_LT:
        if (is_flonum(node->lhs->ty)) return eval_double(node->lhs) < eval_double(node->rhs);
        if (node->lhs->ty->is_unsigned) return (uint64_t)eval(node->lhs) < (uint64_t)eval(node->rhs);
        return eval(node->lhs) < eval(node->rhs);
    case ND_LE:
        if (is_flonum(node->lhs->ty)) return eval_double(node->lhs) <= eval_double(node->rhs);
        if (node->lhs->ty->is_unsigned) return (uint64_t)eval(node->lhs) <= (uint64_t)eval(node->rhs);
        return eval(node->lhs) <= eval(node->rhs);
    case ND_COND: return eval(node->cond) ? eval2(node->then, label) : eval2(node->els, label);
    case ND_COMMA: return eval2(node->rhs, label);
    case ND_NOT: return !eval(node->lhs);
    case ND_BITNOT: return eval_cast(~eval(node->lhs), node->ty);
    case ND_LOGAND: return eval(node->lhs) && eval(node->rhs);
    case ND_LOGOR: return eval(node->lhs) || eval(node->rhs);
    case ND_CAST: {
        if (node->ty->kind == TY_BOOL && is_flonum(node->lhs->ty)) return eval_double(node->lhs) != 0;
        int64_t val = eval2(node->lhs, label);
        if (label && *label) return val; // an address: keep it whole
        return eval_cast(val, node->ty);
    }
    case ND_ADDR: return eval_rval(node->lhs, label);
    case ND_LABEL_VAL:
        if (!label) error_tok(node->tok, "not a compile-time constant");
        *label = &node->unique_label;
        return 0;
    case ND_MEMBER:
        if (!label) error_tok(node->tok, "not a compile-time constant");
        if (node->ty->kind != TY_ARRAY) error_tok(node->tok, "invalid initializer");
        return eval_rval(node->lhs, label) + node->member->offset;
    case ND_VAR:
        if (!label) error_tok(node->tok, "not a compile-time constant");
        if (node->var->ty->kind != TY_ARRAY && node->var->ty->kind != TY_FUNC)
            error_tok(node->tok, "invalid initializer");
        if (node->var->is_local) error_tok(node->tok, "not a compile-time constant");
        *label = &node->var->asm_name;
        return 0;
    case ND_NUM: return node->val;
    default: break;
    }
    error_tok(node->tok, "not a compile-time constant");
}

int64_t eval_rval(Node *node, char ***label) {
    switch (node->kind) {
    case ND_VAR:
        if (node->var->is_local) error_tok(node->tok, "not a compile-time constant");
        if (!label) error_tok(node->tok, "not a compile-time constant");
        *label = &node->var->asm_name;
        return 0;
    case ND_DEREF: return eval2(node->lhs, label);
    case ND_MEMBER: return eval_rval(node->lhs, label) + node->member->offset;
    default: break;
    }
    error_tok(node->tok, "invalid initializer");
}

bool is_const_expr(Node *node) {
    add_type(node);
    switch (node->kind) {
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_BITAND: case ND_BITOR:
    case ND_BITXOR: case ND_SHL: case ND_SHR: case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
    case ND_MOD:
        return is_const_expr(node->lhs) && is_const_expr(node->rhs);
    case ND_LOGAND:
        return is_const_expr(node->lhs) && (!eval(node->lhs) || is_const_expr(node->rhs));
    case ND_LOGOR:
        return is_const_expr(node->lhs) && (eval(node->lhs) || is_const_expr(node->rhs));
    case ND_COND:
        if (!is_const_expr(node->cond)) return false;
        return is_const_expr(eval(node->cond) ? node->then : node->els);
    case ND_COMMA: return is_const_expr(node->lhs) && is_const_expr(node->rhs);
    case ND_NEG: case ND_NOT: case ND_BITNOT: return is_const_expr(node->lhs);
    case ND_CAST:
        if (node->ty->kind == TY_VOID) return false;
        if (!is_numeric(node->ty) && node->ty->kind != TY_PTR) return false;
        return is_const_expr(node->lhs);
    case ND_NUM: return true;
    default: return false;
    }
}

double eval_double(Node *node) {
    add_type(node);
    if (is_integer(node->ty)) {
        if (node->ty->is_unsigned) return (unsigned long)eval(node);
        return eval(node);
    }
    switch (node->kind) {
    case ND_ADD: return eval_double(node->lhs) + eval_double(node->rhs);
    case ND_SUB: return eval_double(node->lhs) - eval_double(node->rhs);
    case ND_MUL: return eval_double(node->lhs) * eval_double(node->rhs);
    case ND_DIV: return eval_double(node->lhs) / eval_double(node->rhs);
    case ND_NEG: return -eval_double(node->lhs);
    case ND_COND: return eval_double(node->cond) ? eval_double(node->then) : eval_double(node->els);
    case ND_COMMA: return eval_double(node->rhs);
    case ND_CAST:
        if (is_flonum(node->lhs->ty)) {
            if (node->ty->kind == TY_FLOAT) return (float)eval_double(node->lhs);
            return eval_double(node->lhs);
        }
        return node->lhs->ty->is_unsigned ? (double)(uint64_t)eval(node->lhs) : (double)eval(node->lhs);
    case ND_NUM: return node->fval;
    default: break;
    }
    error_tok(node->tok, "not a compile-time constant");
}

int64_t const_expr(Token **rest, Token *tok) {
    Node *node = conditional(rest, tok);
    return eval(node);
}


Node *cxx_scalar(Node *n);

// A binary operator: overloaded operators first in C++.
static Node *bin(NodeKind kind, const char *op, Node *lhs, Node *rhs, Token *tok) {
    if (cplusplus) {
        Node *n = cxx_binary(op, lhs, rhs, tok);
        if (n) return n;
        lhs = cxx_scalar(lhs);
        rhs = cxx_scalar(rhs);
    }
    if (!strcmp(op, "+")) return new_add(lhs, rhs, tok);
    if (!strcmp(op, "-")) return new_sub(lhs, rhs, tok);
    if (!strcmp(op, ">")) return new_binary(ND_LT, rhs, lhs, tok);
    if (!strcmp(op, ">=")) return new_binary(ND_LE, rhs, lhs, tok);
    return new_binary(kind, lhs, rhs, tok);
}

// --- expressions ---

// expr = assign ("," expr)?
Node *expr(Token **rest, Token *tok) {
    Node *node = assign(&tok, tok);
    if (equal(tok, ",")) return new_binary(ND_COMMA, node, expr(rest, tok->next), tok);
    *rest = tok;
    return node;
}

// `A op= B` becomes `tmp = &A, *tmp = *tmp op B`.
Node *to_assign(Node *binary) {
    add_type(binary->lhs);
    add_type(binary->rhs);
    Token *tok = binary->tok;

    // `A.x op= C` (x may be a bit-field): `tmp = &A, (*tmp).x = (*tmp).x op C`
    if (binary->lhs->kind == ND_MEMBER) {
        Obj *var = new_anon_lvar(pointer_to(binary->lhs->lhs->ty));
        Node *expr1 = new_binary(ND_ASSIGN, new_var_node(var, tok), new_unary(ND_ADDR, binary->lhs->lhs, tok), tok);
        Node *expr2 = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(var, tok), tok), tok);
        expr2->member = binary->lhs->member;
        Node *expr3 = new_unary(ND_MEMBER, new_unary(ND_DEREF, new_var_node(var, tok), tok), tok);
        expr3->member = binary->lhs->member;
        Node *expr4 = new_binary(ND_ASSIGN, expr2, new_binary(binary->kind, expr3, binary->rhs, tok), tok);
        return new_binary(ND_COMMA, expr1, expr4, tok);
    }

    Obj *var = new_anon_lvar(pointer_to(binary->lhs->ty));
    Node *expr1 = new_binary(ND_ASSIGN, new_var_node(var, tok), new_unary(ND_ADDR, binary->lhs, tok), tok);
    Node *expr2 = new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_var_node(var, tok), tok),
                             new_binary(binary->kind, new_unary(ND_DEREF, new_var_node(var, tok), tok), binary->rhs, tok),
                             tok);
    return new_binary(ND_COMMA, expr1, expr2, tok);
}

// assign = conditional (assign-op assign)?
static const char *assign_ops[] = {"=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>="};

Node *cxx_braced_value(Type *ty, Token **rest, Token *tok);

Node *assign(Token **rest, Token *tok) {
    Node *node = conditional(&tok, tok);
    if (cplusplus) {
        for (size_t i = 0; i < sizeof(assign_ops) / sizeof(*assign_ops); i++) {
            if (!equal(tok, assign_ops[i])) continue;
            add_type(node);
            Token *op = tok;
            Node *rhs;
            if (equal(tok->next, "{")) rhs = cxx_braced_value(node->ty, rest, tok->next);
            else rhs = assign(rest, tok->next);
            if (i == 0) return cxx_assign(node, rhs, op);
            Node *r = cxx_binary(assign_ops[i], node, rhs, op);
            if (r) return r;
            rhs = cxx_scalar(rhs);
            static const NodeKind kinds[] = {0, ND_ADD, ND_SUB, ND_MUL, ND_DIV, ND_MOD, ND_BITAND, ND_BITOR, ND_BITXOR, ND_SHL, ND_SHR};
            if (i == 1) return to_assign(new_add(node, rhs, op));
            if (i == 2) return to_assign(new_sub(node, rhs, op));
            return to_assign(new_binary(kinds[i], node, rhs, op));
        }
    }

    if (equal(tok, "=")) return new_binary(ND_ASSIGN, node, assign(rest, tok->next), tok);
    if (equal(tok, "+=")) return to_assign(new_add(node, assign(rest, tok->next), tok));
    if (equal(tok, "-=")) return to_assign(new_sub(node, assign(rest, tok->next), tok));
    if (equal(tok, "*=")) return to_assign(new_binary(ND_MUL, node, assign(rest, tok->next), tok));
    if (equal(tok, "/=")) return to_assign(new_binary(ND_DIV, node, assign(rest, tok->next), tok));
    if (equal(tok, "%=")) return to_assign(new_binary(ND_MOD, node, assign(rest, tok->next), tok));
    if (equal(tok, "&=")) return to_assign(new_binary(ND_BITAND, node, assign(rest, tok->next), tok));
    if (equal(tok, "|=")) return to_assign(new_binary(ND_BITOR, node, assign(rest, tok->next), tok));
    if (equal(tok, "^=")) return to_assign(new_binary(ND_BITXOR, node, assign(rest, tok->next), tok));
    if (equal(tok, "<<=")) return to_assign(new_binary(ND_SHL, node, assign(rest, tok->next), tok));
    if (equal(tok, ">>=")) return to_assign(new_binary(ND_SHR, node, assign(rest, tok->next), tok));
    *rest = tok;
    return node;
}

// conditional = logor ("?" expr? ":" conditional)?
static Node *conditional(Token **rest, Token *tok) {
    Node *cond = logor(&tok, tok);
    if (!equal(tok, "?")) {
        *rest = tok;
        return cond;
    }
    if (equal(tok->next, ":")) {
        // `a ?: b` evaluates a once
        add_type(cond);
        Obj *var = new_anon_lvar(cond->ty);
        Node *lhs = new_binary(ND_ASSIGN, new_var_node(var, tok), cond, tok);
        Node *rhs = new_node(ND_COND, tok);
        rhs->cond = new_var_node(var, tok);
        rhs->then = new_var_node(var, tok);
        rhs->els = conditional(rest, tok->next->next);
        return new_binary(ND_COMMA, lhs, rhs, tok);
    }
    Node *node = new_node(ND_COND, tok);
    node->cond = cplusplus ? to_bool(cond) : cond;
    node->then = expr(&tok, tok->next);
    tok = skip(tok, ":");
    node->els = conditional(rest, tok);
    add_type(node->then);
    add_type(node->els);
    // a null pointer constant on one side takes the other side's pointer type
    if (node->then->ty->base && is_integer(node->els->ty)) node->els = new_cast(node->els, node->then->ty);
    else if (node->els->ty->base && is_integer(node->then->ty)) node->then = new_cast(node->then, node->els->ty);
    return node;
}

static Node *logor(Token **rest, Token *tok) {
    Node *node = logand(&tok, tok);
    while (equal(tok, "||")) {
        Token *start = tok;
        node = bin(ND_LOGOR, "||", node, logand(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *logand(Token **rest, Token *tok) {
    Node *node = bitor(&tok, tok);
    while (equal(tok, "&&")) {
        Token *start = tok;
        node = bin(ND_LOGAND, "&&", node, bitor(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *bitor(Token **rest, Token *tok) {
    Node *node = bitxor(&tok, tok);
    while (equal(tok, "|")) {
        Token *start = tok;
        node = bin(ND_BITOR, "|", node, bitxor(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *bitxor(Token **rest, Token *tok) {
    Node *node = bitand(&tok, tok);
    while (equal(tok, "^")) {
        Token *start = tok;
        node = bin(ND_BITXOR, "^", node, bitand(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *bitand(Token **rest, Token *tok) {
    Node *node = equality(&tok, tok);
    while (equal(tok, "&")) {
        Token *start = tok;
        node = bin(ND_BITAND, "&", node, equality(&tok, tok->next), start);
    }
    *rest = tok;
    return node;
}

static Node *equality(Token **rest, Token *tok) {
    Node *node = relational(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (equal(tok, "==")) {
            node = bin(ND_EQ, "==", node, relational(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, "!=")) {
            node = bin(ND_NE, "!=", node, relational(&tok, tok->next), start);
            continue;
        }
        *rest = tok;
        return node;
    }
}

static Node *relational(Token **rest, Token *tok) {
    Node *node = shift(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (equal(tok, "<")) {
            node = bin(ND_LT, "<", node, shift(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, "<=")) {
            node = bin(ND_LE, "<=", node, shift(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, ">")) {
            node = bin(ND_LT, ">", node, shift(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, ">=")) {
            node = bin(ND_LE, ">=", node, shift(&tok, tok->next), start);
            continue;
        }
        *rest = tok;
        return node;
    }
}

static Node *shift(Token **rest, Token *tok) {
    Node *node = add(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (equal(tok, "<<")) {
            node = bin(ND_SHL, "<<", node, add(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, ">>")) {
            node = bin(ND_SHR, ">>", node, add(&tok, tok->next), start);
            continue;
        }
        *rest = tok;
        return node;
    }
}

static int elem_size(Type *ty) { return ty->kind == TY_VOID || ty->kind == TY_FUNC ? 1 : ty->size; }

// `+` and pointer arithmetic: p + n means p + n * sizeof(*p).
Node *new_add(Node *lhs, Node *rhs, Token *tok) {
    add_type(lhs);
    add_type(rhs);
    if (is_numeric(lhs->ty) && is_numeric(rhs->ty)) return new_binary(ND_ADD, lhs, rhs, tok);
    if (lhs->ty->base && rhs->ty->base) error_tok(tok, "invalid operands");
    if (!lhs->ty->base && rhs->ty->base) {
        Node *tmp = lhs;
        lhs = rhs;
        rhs = tmp;
    }
    if (!lhs->ty->base) error_tok(tok, "invalid operands");
    if (lhs->ty->base->kind == TY_VLA) {
        rhs = new_binary(ND_MUL, new_cast(rhs, ty_long), new_var_node(lhs->ty->base->vla_size, tok), tok);
        return new_binary(ND_ADD, lhs, rhs, tok);
    }
    rhs = new_binary(ND_MUL, new_cast(rhs, ty_long), new_long(elem_size(lhs->ty->base), tok), tok);
    return new_binary(ND_ADD, lhs, rhs, tok);
}

Node *new_sub(Node *lhs, Node *rhs, Token *tok) {
    add_type(lhs);
    add_type(rhs);
    if (is_numeric(lhs->ty) && is_numeric(rhs->ty)) return new_binary(ND_SUB, lhs, rhs, tok);
    if (lhs->ty->base && lhs->ty->base->kind == TY_VLA && is_integer(rhs->ty)) {
        rhs = new_binary(ND_MUL, new_cast(rhs, ty_long), new_var_node(lhs->ty->base->vla_size, tok), tok);
        add_type(rhs);
        Node *node = new_binary(ND_SUB, lhs, rhs, tok);
        node->ty = lhs->ty;
        return node;
    }
    if (lhs->ty->base && is_integer(rhs->ty)) {
        rhs = new_binary(ND_MUL, new_cast(rhs, ty_long), new_long(elem_size(lhs->ty->base), tok), tok);
        add_type(rhs);
        Node *node = new_binary(ND_SUB, lhs, rhs, tok);
        node->ty = lhs->ty->kind == TY_ARRAY ? pointer_to(lhs->ty->base) : lhs->ty;
        return node;
    }
    if (lhs->ty->base && rhs->ty->base) {
        Node *node = new_binary(ND_SUB, new_cast(lhs, ty_long), new_cast(rhs, ty_long), tok);
        node->ty = ty_long;
        if (lhs->ty->base->kind == TY_VLA)
            return new_binary(ND_DIV, node, new_var_node(lhs->ty->base->vla_size, tok), tok);
        return new_binary(ND_DIV, node, new_long(elem_size(lhs->ty->base), tok), tok);
    }
    error_tok(tok, "invalid operands");
}

static Node *add(Token **rest, Token *tok) {
    Node *node = mul(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (equal(tok, "+")) {
            node = bin(ND_ADD, "+", node, mul(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, "-")) {
            node = bin(ND_SUB, "-", node, mul(&tok, tok->next), start);
            continue;
        }
        *rest = tok;
        return node;
    }
}

static Node *mul(Token **rest, Token *tok) {
    Node *node = cast(&tok, tok);
    for (;;) {
        Token *start = tok;
        if (equal(tok, "*")) {
            node = bin(ND_MUL, "*", node, cast(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, "/")) {
            node = bin(ND_DIV, "/", node, cast(&tok, tok->next), start);
            continue;
        }
        if (equal(tok, "%")) {
            node = bin(ND_MOD, "%", node, cast(&tok, tok->next), start);
            continue;
        }
        *rest = tok;
        return node;
    }
}

static Node *compound_literal(Token **rest, Token *tok, Type *ty, Token *start) {
    if (!current_fn || scope == file_scope) {
        Obj *var = new_anon_gvar(ty);
        gvar_initializer(rest, tok, var);
        return new_var_node(var, start);
    }
    Obj *var = new_anon_lvar(ty);
    Node *lhs = lvar_initializer(rest, tok, var);
    Node *rhs = new_var_node(var, tok);
    return new_binary(ND_COMMA, lhs, rhs, start);
}

// cast = "(" type-name ")" cast | unary
static bool is_cast(Token *tok) {
    if (!equal(tok, "(") || !is_typename(tok->next)) return false;
    if (!cplusplus) return true;
    Token *t;
    typename(&t, tok->next);
    return equal(t, ")");
}

Node *cast(Token **rest, Token *tok) {
    if (is_cast(tok)) {
        Token *start = tok;
        Type *ty = typename(&tok, tok->next);
        tok = skip(tok, ")");
        // compound literal
        if (equal(tok, "{")) {
            Node *node = compound_literal(&tok, tok, ty, start);
            node = postfix_tail(&tok, tok, node);
            *rest = tok;
            return node;
        }
        if (cplusplus) {
            extern Node *cxx_cast(Type * ty, Node * e, Token * tok);
            return cxx_cast(ty, cast(rest, tok), start);
        }
        Node *node = new_cast(cast(rest, tok), ty);
        node->tok = start;
        return node;
    }
    return unary(rest, tok);
}

// unary = ("+" | "-" | "*" | "&" | "!" | "~") cast | ("++" | "--") unary | "&&" ident | postfix
Node *unary(Token **rest, Token *tok) {
    if (cplusplus) {
        static const char *ops[] = {"+", "-", "!", "~", "*", "++", "--", "&"};
        for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); i++) {
            if (!equal(tok, ops[i])) continue;
            Token *t;
            Node *e = (i >= 5 && i <= 6) ? unary(&t, tok->next) : cast(&t, tok->next);
            Node *r = cxx_unary(ops[i], e, tok);
            *rest = t;
            if (r) return r;
            e = cxx_scalar(e);
            switch (i) {
            case 0: return new_cast(e, common_type(ty_int, e->ty));
            case 1: return new_unary(ND_NEG, e, tok);
            case 2: return new_unary(ND_NOT, e, tok);
            case 3: return new_unary(ND_BITNOT, e, tok);
            case 4:
                add_type(e);
                if (e->ty->kind == TY_FUNC) return e;
                return new_unary(ND_DEREF, e, tok);
            case 5: return to_assign(new_add(e, new_num(1, tok), tok));
            case 6: return to_assign(new_sub(e, new_num(1, tok), tok));
            case 7:
                add_type(e);
                if (e->kind == ND_OVERLOAD) {
                    Obj *f = e->ovl;
                    mark_referenced(f);
                    return new_unary(ND_ADDR, new_var_node(f, tok), tok);
                }
                return new_unary(ND_ADDR, e, tok);
            }
        }
    }
    if (equal(tok, "+")) {
        Node *n = cast(rest, tok->next);
        add_type(n);
        if (is_integer(n->ty) && n->ty->size < 4) return new_cast(n, ty_int);
        return n;
    }
    if (equal(tok, "-")) return new_unary(ND_NEG, cast(rest, tok->next), tok);
    if (equal(tok, "&")) {
        Node *lhs = cast(rest, tok->next);
        add_type(lhs);
        if (lhs->kind == ND_MEMBER && lhs->member->is_bitfield) error_tok(tok, "cannot take address of bitfield");
        return new_unary(ND_ADDR, lhs, tok);
    }
    if (equal(tok, "*")) {
        // [C18 6.5.3.2p4] *func is func
        Node *node = cast(rest, tok->next);
        add_type(node);
        if (node->ty->kind == TY_FUNC) return node;
        return new_unary(ND_DEREF, node, tok);
    }
    if (equal(tok, "!")) return new_unary(ND_NOT, cast(rest, tok->next), tok);
    if (equal(tok, "~")) return new_unary(ND_BITNOT, cast(rest, tok->next), tok);
    if (equal(tok, "++")) return to_assign(new_add(unary(rest, tok->next), new_num(1, tok), tok));
    if (equal(tok, "--")) return to_assign(new_sub(unary(rest, tok->next), new_num(1, tok), tok));
    if (equal(tok, "&&")) {
        Node *node = new_node(ND_LABEL_VAL, tok);
        node->label = get_ident(tok->next);
        add_label_ref(node);
        *rest = tok->next->next;
        return node;
    }
    if (equal(tok, "__extension__")) return cast(rest, tok->next);
    return postfix(rest, tok);
}

// --- struct members ---

Member *get_struct_member(Type *ty, Token *tok) {
    for (Member *mem = ty->members; mem; mem = mem->next) {
        // anonymous struct member
        if ((mem->ty->kind == TY_STRUCT || mem->ty->kind == TY_UNION) && !mem->name) {
            if (get_struct_member(mem->ty, tok)) return mem;
            continue;
        }
        if (mem->name && mem->name->len == tok->len && !strncmp(mem->name->loc, tok->loc, tok->len)) return mem;
    }
    return NULL;
}

// Members of anonymous structs and unions are reached through them.
Node *struct_ref(Node *node, Token *tok) {
    add_type(node);
    if (node->ty->kind != TY_STRUCT && node->ty->kind != TY_UNION) error_tok(node->tok, "not a struct nor a union");
    Type *ty = node->ty;
    for (;;) {
        Member *mem = get_struct_member(ty, tok);
        if (!mem) error_tok(tok, "no such member");
        node = new_unary(ND_MEMBER, node, tok);
        node->member = mem;
        if (mem->name) break;
        ty = mem->ty;
    }
    return node;
}

// `x++` is `(typeof x)((x += 1) - 1)`
static Node *new_inc_dec(Node *node, Token *tok, int addend) {
    add_type(node);
    return new_cast(new_add(to_assign(new_add(node, new_num(addend, tok), tok)), new_num(-addend, tok), tok), node->ty);
}

Node *postfix_tail(Token **rest, Token *tok, Node *node) {
    for (;;) {
        if (cplusplus) {
            bool handled;
            Node *n = cxx_postfix(&tok, tok, node, &handled);
            if (handled) {
                node = n;
                continue;
            }
        }
        if (equal(tok, "(")) {
            node = funcall(&tok, tok->next, node);
            continue;
        }
        if (equal(tok, "[")) {
            // x[y] is short for *(x+y)
            Token *start = tok;
            Node *idx = expr(&tok, tok->next);
            tok = skip(tok, "]");
            node = new_unary(ND_DEREF, new_add(node, idx, start), start);
            continue;
        }
        if (equal(tok, ".")) {
            node = struct_ref(node, tok->next);
            tok = tok->next->next;
            continue;
        }
        if (equal(tok, "->")) {
            node = new_unary(ND_DEREF, node, tok);
            node = struct_ref(node, tok->next);
            tok = tok->next->next;
            continue;
        }
        if (equal(tok, "++")) {
            node = new_inc_dec(node, tok, 1);
            tok = tok->next;
            continue;
        }
        if (equal(tok, "--")) {
            node = new_inc_dec(node, tok, -1);
            tok = tok->next;
            continue;
        }
        *rest = tok;
        return node;
    }
}

static Node *postfix(Token **rest, Token *tok) {
    Node *node = primary(&tok, tok);
    return postfix_tail(rest, tok, node);
}

// --- calls ---

static Type *promote_vararg(Type *ty) {
    if (ty->kind == TY_FLOAT) return ty_double;
    if (is_integer(ty) && ty->size < 4) return ty_int;
    if (ty->kind == TY_ARRAY || ty->kind == TY_VLA) return pointer_to(ty->base);
    if (ty->kind == TY_FUNC) return pointer_to(ty);
    return NULL;
}

Node *pass_arg(Node *arg, Type *param_ty) {
    add_type(arg);
    if (param_ty) {
        if (param_ty->kind != TY_STRUCT && param_ty->kind != TY_UNION) return new_cast(arg, param_ty);
        return arg;
    }
    Type *t = promote_vararg(arg->ty);
    return t ? new_cast(arg, t) : arg;
}

Node *make_call(Node *fn, Node *args, Token *tok) {
    add_type(fn);
    Type *ty = fn->ty->kind == TY_FUNC ? fn->ty : fn->ty->base;
    Node *node = new_unary(ND_FUNCALL, fn, tok);
    node->func_ty = ty;
    node->ty = ty->return_ty;
    node->args = args;
    if (node->ty->kind == TY_STRUCT || node->ty->kind == TY_UNION) node->ret_buffer = new_anon_lvar(node->ty);
    return node;
}

// funcall = (assign ("," assign)*)? ")"
Node *funcall(Token **rest, Token *tok, Node *fn) {
    add_type(fn);
    if (fn->ty->kind != TY_FUNC && (fn->ty->kind != TY_PTR || fn->ty->base->kind != TY_FUNC))
        error_tok(fn->tok, "not a function");
    Type *ty = fn->ty->kind == TY_FUNC ? fn->ty : fn->ty->base;
    Type *param_ty = ty->params;

    Node head = {0};
    Node *cur = &head;
    while (!equal(tok, ")")) {
        if (cur != &head) tok = skip(tok, ",");
        Node *arg = assign(&tok, tok);
        if (!param_ty && !ty->is_variadic) error_tok(tok, "too many arguments");
        cur = cur->next = pass_arg(arg, param_ty);
        if (param_ty) param_ty = param_ty->next;
    }
    if (param_ty) error_tok(tok, "too few arguments");
    *rest = skip(tok, ")");
    return make_call(fn, head.next, tok);
}

// --- _Generic ---

static Node *generic_selection(Token **rest, Token *tok) {
    Token *start = tok;
    tok = skip(tok, "(");
    Node *ctrl = assign(&tok, tok);
    add_type(ctrl);
    Type *t1 = ctrl->ty;
    if (t1->kind == TY_FUNC) t1 = pointer_to(t1);
    else if (t1->kind == TY_ARRAY) t1 = pointer_to(t1->base);

    Node *ret = NULL;
    while (!consume(rest, tok, ")")) {
        tok = skip(tok, ",");
        if (equal(tok, "default")) {
            tok = skip(tok->next, ":");
            Node *node = assign(&tok, tok);
            if (!ret) ret = node;
            continue;
        }
        Type *t2 = typename(&tok, tok);
        tok = skip(tok, ":");
        Node *node = assign(&tok, tok);
        if (is_compatible(t1, t2)) ret = node;
    }
    if (!ret) error_tok(start, "controlling expression type not compatible with any generic association type");
    return ret;
}

// --- builtins ---

static Node *builtin_node(int code, Type *ty, Node *args, Token *tok) {
    Node *node = new_node(ND_BUILTIN, tok);
    node->builtin = code;
    node->args = args;
    for (Node *a = args; a; a = a->next) add_type(a);
    node->ty = ty;
    return node;
}

// Read "(" assign ("," assign)* ")".
static Node *builtin_args(Token **rest, Token *tok, int *n) {
    tok = skip(tok, "(");
    Node head = {0};
    Node *cur = &head;
    *n = 0;
    while (!equal(tok, ")")) {
        if (cur != &head) tok = skip(tok, ",");
        cur = cur->next = assign(&tok, tok);
        add_type(cur);
        (*n)++;
    }
    *rest = tok->next;
    return head.next;
}

static Node *num_double(double v, Type *ty, Token *tok) {
    Node *node = new_node(ND_NUM, tok);
    node->fval = v;
    node->ty = ty;
    return node;
}

static struct {
    char *name;
    int code;
    int kind; // 0: result is the type of the first argument, 1: int, 2: bool, 3: void
} atomics[] = {
    {"__atomic_load_n", BI_ATOMIC_LOAD, 0},
    {"__atomic_store_n", BI_ATOMIC_STORE, 3},
    {"__atomic_exchange_n", BI_ATOMIC_XCHG, 0},
    {"__atomic_compare_exchange_n", BI_ATOMIC_CAS, 2},
    {"__atomic_fetch_add", BI_FETCH_ADD, 0},
    {"__atomic_fetch_sub", BI_FETCH_SUB, 0},
    {"__atomic_fetch_and", BI_FETCH_AND, 0},
    {"__atomic_fetch_or", BI_FETCH_OR, 0},
    {"__atomic_fetch_xor", BI_FETCH_XOR, 0},
    {"__atomic_add_fetch", BI_ADD_FETCH, 0},
    {"__atomic_sub_fetch", BI_SUB_FETCH, 0},
    {"__atomic_and_fetch", BI_AND_FETCH, 0},
    {"__atomic_or_fetch", BI_OR_FETCH, 0},
    {"__atomic_xor_fetch", BI_XOR_FETCH, 0},
    {"__sync_fetch_and_add", BI_FETCH_ADD, 0},
    {"__sync_fetch_and_sub", BI_FETCH_SUB, 0},
    {"__sync_fetch_and_and", BI_FETCH_AND, 0},
    {"__sync_fetch_and_or", BI_FETCH_OR, 0},
    {"__sync_fetch_and_xor", BI_FETCH_XOR, 0},
    {"__sync_add_and_fetch", BI_ADD_FETCH, 0},
    {"__sync_sub_and_fetch", BI_SUB_FETCH, 0},
    {"__sync_and_and_fetch", BI_AND_FETCH, 0},
    {"__sync_or_and_fetch", BI_OR_FETCH, 0},
    {"__sync_xor_and_fetch", BI_XOR_FETCH, 0},
    {"__sync_val_compare_and_swap", BI_SYNC_VAL_CAS, 0},
    {"__sync_bool_compare_and_swap", BI_SYNC_BOOL_CAS, 2},
    {"__sync_lock_test_and_set", BI_ATOMIC_XCHG, 0},
    {"__sync_lock_release", BI_LOCK_RELEASE, 3},
    {"__sync_synchronize", BI_FENCE, 3},
    {"__atomic_thread_fence", BI_FENCE, 3},
    {"__atomic_signal_fence", BI_FENCE, 3},
};

// Builtins with a fixed meaning. Returns NULL for names that aren't builtins.
static Node *builtin(Token **rest, Token *tok) {
    if (tok->kind != TK_IDENT && tok->kind != TK_KEYWORD) return NULL;
    if (tok->len < 8 || (strncmp(tok->loc, "__builtin_", 10) && strncmp(tok->loc, "__atomic_", 9) &&
                         strncmp(tok->loc, "__sync_", 7) && !equal(tok, "alloca")))
        return NULL;
    if (!equal(tok->next, "(")) return NULL;
    Token *start = tok;
    int n;

    for (size_t i = 0; i < sizeof(atomics) / sizeof(*atomics); i++) {
        if (!equal(tok, atomics[i].name)) continue;
        Node *args = builtin_args(rest, tok->next, &n);
        Type *ty;
        if (atomics[i].kind == 3) ty = ty_void;
        else if (atomics[i].kind == 2) ty = ty_bool;
        else {
            if (!args || !args->ty->base) error_tok(start, "pointer expected");
            ty = args->ty->base;
        }
        // cast value arguments to the pointee type
        if (args && args->ty->base) {
            Type *vt = args->ty->base;
            int k = 0;
            for (Node **pp = &args->next; *pp; pp = &(*pp)->next, k++) {
                bool is_ptr_arg = atomics[i].code == BI_ATOMIC_CAS && k == 0;
                bool is_order = (atomics[i].code == BI_ATOMIC_CAS && k >= 2) ||
                                (atomics[i].code != BI_ATOMIC_CAS && atomics[i].code != BI_SYNC_VAL_CAS &&
                                 atomics[i].code != BI_SYNC_BOOL_CAS && k >= 1) ||
                                ((atomics[i].code == BI_SYNC_VAL_CAS || atomics[i].code == BI_SYNC_BOOL_CAS) && k >= 2);
                if (atomics[i].code == BI_ATOMIC_LOAD) is_order = true;
                if (is_ptr_arg || is_order) continue;
                Node *nx = (*pp)->next;
                *pp = new_cast(*pp, vt);
                (*pp)->next = nx;
            }
        }
        return builtin_node(atomics[i].code, ty, args, start);
    }

    if (equal(tok, "__builtin_va_start")) {
        Node *args = builtin_args(rest, tok->next, &n);
        Node *node = new_unary(ND_VA_START, args, start);
        node->ty = ty_void;
        return node;
    }
    if (equal(tok, "__builtin_va_end")) {
        Node *args = builtin_args(rest, tok->next, &n);
        return new_cast(args, ty_void);
    }
    if (equal(tok, "__builtin_va_copy")) {
        Node *args = builtin_args(rest, tok->next, &n);
        Node *node = new_binary(ND_VA_COPY, args, args->next, start);
        args->next = NULL;
        node->ty = ty_void;
        return node;
    }
    if (equal(tok, "__builtin_va_arg")) {
        tok = skip(tok->next, "(");
        Node *ap = assign(&tok, tok);
        tok = skip(tok, ",");
        Type *ty = typename(&tok, tok);
        *rest = skip(tok, ")");
        add_type(ap);
        Node *node = new_unary(ND_VA_ARG, ap, start);
        node->ty = pointer_to(ty);
        if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) node->var = new_anon_lvar(ty);
        return new_unary(ND_DEREF, node, start);
    }
    if (equal(tok, "__builtin_offsetof")) {
        tok = skip(tok->next, "(");
        Type *ty = typename(&tok, tok);
        tok = skip(tok, ",");
        int64_t off = 0;
        for (;;) {
            if (ty->kind != TY_STRUCT && ty->kind != TY_UNION) error_tok(tok, "not a struct or union");
            for (;;) {
                Member *m = get_struct_member(ty, tok);
                if (!m) error_tok(tok, "no such member");
                off += m->offset;
                ty = m->ty;
                if (m->name) break;
            }
            tok = tok->next;
            while (equal(tok, "[")) {
                int64_t idx = const_expr(&tok, tok->next);
                tok = skip(tok, "]");
                off += idx * ty->base->size;
                ty = ty->base;
            }
            if (!consume(&tok, tok, ".")) break;
        }
        *rest = skip(tok, ")");
        return new_ulong(off, start);
    }
    if (equal(tok, "__builtin_types_compatible_p")) {
        tok = skip(tok->next, "(");
        Type *t1 = typename(&tok, tok);
        tok = skip(tok, ",");
        Type *t2 = typename(&tok, tok);
        *rest = skip(tok, ")");
        return new_num(is_compatible(unqual(t1), unqual(t2)), start);
    }
    if (equal(tok, "__builtin_choose_expr")) {
        tok = skip(tok->next, "(");
        int64_t c = const_expr(&tok, tok);
        tok = skip(tok, ",");
        Node *a = assign(&tok, tok);
        tok = skip(tok, ",");
        Node *b = assign(&tok, tok);
        *rest = skip(tok, ")");
        return c ? a : b;
    }
    if (equal(tok, "__builtin_constant_p")) {
        Node *args = builtin_args(rest, tok->next, &n);
        return new_num(is_const_expr(args), start);
    }
    if (equal(tok, "__builtin_expect") || equal(tok, "__builtin_expect_with_probability") ||
        equal(tok, "__builtin_assume_aligned")) {
        Node *args = builtin_args(rest, tok->next, &n);
        return args;
    }
    if (equal(tok, "__builtin_unreachable") || equal(tok, "__builtin_trap")) {
        builtin_args(rest, tok->next, &n);
        Node *node = new_node(ND_TRAP, start);
        node->ty = ty_void;
        return node;
    }
    if (equal(tok, "__builtin_alloca") || equal(tok, "alloca")) {
        if (!current_fn) return NULL;
        Node *args = builtin_args(rest, tok->next, &n);
        Node *node = new_unary(ND_ALLOCA, new_cast(args, ty_ulong), start);
        node->ty = pointer_to(ty_void);
        return node;
    }
    if (equal(tok, "__builtin_frame_address")) {
        Node *args = builtin_args(rest, tok->next, &n);
        return builtin_node(BI_FRAME_ADDRESS, pointer_to(ty_void), args, start);
    }
    if (equal(tok, "__builtin_return_address")) {
        Node *args = builtin_args(rest, tok->next, &n);
        return builtin_node(BI_RETURN_ADDRESS, pointer_to(ty_void), args, start);
    }
    // floating-point constants
    if (equal(tok, "__builtin_huge_val") || equal(tok, "__builtin_inf") || equal(tok, "__builtin_huge_vall") ||
        equal(tok, "__builtin_infl")) {
        builtin_args(rest, tok->next, &n);
        return num_double(__builtin_inf(), ty_double, start);
    }
    if (equal(tok, "__builtin_huge_valf") || equal(tok, "__builtin_inff")) {
        builtin_args(rest, tok->next, &n);
        return num_double(__builtin_inf(), ty_float, start);
    }
    if (equal(tok, "__builtin_nan") || equal(tok, "__builtin_nanl") || equal(tok, "__builtin_nans")) {
        builtin_args(rest, tok->next, &n);
        return num_double(__builtin_nan(""), ty_double, start);
    }
    if (equal(tok, "__builtin_nanf")) {
        builtin_args(rest, tok->next, &n);
        return num_double(__builtin_nan(""), ty_float, start);
    }

    static struct {
        char *name;
        int code;
        Type **ty;   // result type, or NULL for the argument's type
        Type **arg;  // argument conversion, or NULL
    } simple[] = {
        {"__builtin_bswap16", BI_BSWAP16, &ty_ushort, &ty_ushort},
        {"__builtin_bswap32", BI_BSWAP32, &ty_uint, &ty_uint},
        {"__builtin_bswap64", BI_BSWAP64, &ty_ulong, &ty_ulong},
        {"__builtin_clz", BI_CLZ, &ty_int, &ty_uint},
        {"__builtin_clzl", BI_CLZL, &ty_int, &ty_ulong},
        {"__builtin_clzll", BI_CLZL, &ty_int, &ty_ulong},
        {"__builtin_ctz", BI_CTZ, &ty_int, &ty_uint},
        {"__builtin_ctzl", BI_CTZL, &ty_int, &ty_ulong},
        {"__builtin_ctzll", BI_CTZL, &ty_int, &ty_ulong},
        {"__builtin_popcount", BI_POPCOUNT, &ty_int, &ty_uint},
        {"__builtin_popcountl", BI_POPCOUNTL, &ty_int, &ty_ulong},
        {"__builtin_popcountll", BI_POPCOUNTL, &ty_int, &ty_ulong},
        {"__builtin_ffs", BI_FFS, &ty_int, &ty_uint},
        {"__builtin_ffsl", BI_FFSL, &ty_int, &ty_ulong},
        {"__builtin_ffsll", BI_FFSL, &ty_int, &ty_ulong},
        {"__builtin_isnan", BI_ISNAN, &ty_int, NULL},
        {"__builtin_isinf", BI_ISINF, &ty_int, NULL},
        {"__builtin_isinf_sign", BI_ISINF_SIGN, &ty_int, NULL},
        {"__builtin_isfinite", BI_ISFINITE, &ty_int, NULL},
        {"__builtin_signbit", BI_SIGNBIT, &ty_int, NULL},
        {"__builtin_signbitf", BI_SIGNBIT, &ty_int, &ty_float},
        {"__builtin_signbitl", BI_SIGNBIT, &ty_int, &ty_double},
        {"__builtin_sqrt", BI_SQRT, &ty_double, &ty_double},
        {"__builtin_sqrtl", BI_SQRT, &ty_double, &ty_double},
        {"__builtin_sqrtf", BI_SQRT, &ty_float, &ty_float},
        {"__builtin_fabs", BI_FABS, &ty_double, &ty_double},
        {"__builtin_fabsl", BI_FABS, &ty_double, &ty_double},
        {"__builtin_fabsf", BI_FABS, &ty_float, &ty_float},
    };
    for (size_t i = 0; i < sizeof(simple) / sizeof(*simple); i++) {
        if (!equal(tok, simple[i].name)) continue;
        Node *args = builtin_args(rest, tok->next, &n);
        if (n != 1) error_tok(start, "one argument expected");
        if (simple[i].arg) args = new_cast(args, *simple[i].arg);
        else if (!is_flonum(args->ty)) args = new_cast(args, ty_double);
        return builtin_node(simple[i].code, simple[i].ty ? *simple[i].ty : args->ty, args, start);
    }
    // __builtin_X otherwise calls the library function X (memcpy, strlen, abort, ...)
    return NULL;
}

// --- primary ---

static Node *string_node(Token *tok) {
    Obj *var = new_string_literal(tok->str, tok->ty);
    return new_var_node(var, tok);
}

static Node *primary(Token **rest, Token *tok) {
    Token *start = tok;

    if (equal(tok, "(") && equal(tok->next, "{")) {
        // GNU statement expression
        Node *node = new_node(ND_STMT_EXPR, tok);
        node->body = compound_stmt(&tok, tok->next->next)->body;
        *rest = skip(tok, ")");
        return node;
    }
    if (equal(tok, "(")) {
        Node *node = expr(&tok, tok->next);
        *rest = skip(tok, ")");
        return node;
    }
    if (equal(tok, "sizeof") && equal(tok->next, "(") && is_typename(tok->next->next)) {
        Type *ty = typename(&tok, tok->next->next);
        tok = skip(tok, ")");
        if (equal(tok, "{")) {
            // sizeof (T){...}
            Node *n = compound_literal(&tok, tok, ty, start);
            *rest = tok;
            add_type(n);
            return new_ulong(n->ty->size, start);
        }
        *rest = tok;
        if (ty->kind == TY_VLA) {
            if (ty->vla_size) return new_var_node(ty->vla_size, tok);
            Node *lhs = compute_vla_size(ty, tok);
            Node *rhs = new_var_node(ty->vla_size, tok);
            return new_binary(ND_COMMA, lhs, rhs, tok);
        }
        return new_ulong(ty->kind == TY_VOID ? 1 : ty->size, start);
    }
    if (equal(tok, "sizeof")) {
        Node *node = unary(rest, tok->next);
        add_type(node);
        if (node->ty->kind == TY_VLA) return new_var_node(node->ty->vla_size, tok);
        return new_ulong(node->ty->kind == TY_VOID ? 1 : node->ty->size, tok);
    }
    if ((equal(tok, "_Alignof") || equal(tok, "__alignof__") || equal(tok, "alignof")) && equal(tok->next, "(") &&
        is_typename(tok->next->next)) {
        Type *ty = typename(&tok, tok->next->next);
        *rest = skip(tok, ")");
        return new_ulong(ty->align, tok);
    }
    if (equal(tok, "_Alignof") || equal(tok, "__alignof__")) {
        Node *node = unary(rest, tok->next);
        add_type(node);
        return new_ulong(node->ty->align, tok);
    }
    if (equal(tok, "_Generic")) return generic_selection(rest, tok->next);

    Node *b = builtin(rest, tok);
    if (b) return b;
    if (cplusplus) {
        Node *n = cxx_primary(rest, tok);
        if (n) return n;
    }

    if (tok->kind == TK_IDENT || equal(tok, "__builtin_va_arg") || equal(tok, "__builtin_offsetof")) {
        if (equal(tok, "__func__") || equal(tok, "__FUNCTION__") || equal(tok, "__PRETTY_FUNCTION__")) {
            char *name = current_fn ? current_fn->name : "";
            *rest = tok->next;
            Obj *var = new_string_literal(name, array_of(ty_char, (int)strlen(name) + 1));
            return new_var_node(var, tok);
        }
        VarScope *sc = find_var(tok);
        *rest = tok->next;
        if (sc) {
            if (sc->var) {
                if (sc->var->is_function) mark_referenced(sc->var);
                return new_var_node(sc->var, tok);
            }
            if (sc->enum_ty) {
                if (sc->enum_ty->size == 8) return new_long(sc->enum_val, tok);
                return new_num(sc->enum_val, tok);
            }
        }
        if (equal(tok->next, "(")) {
            // __builtin_memcpy etc. call the library function
            Token *name = tok;
            if (tok->len > 10 && !strncmp(tok->loc, "__builtin_", 10)) {
                name = copy_tok(tok);
                name->loc += 10;
                name->len -= 10;
                VarScope *s2 = find_var(name);
                if (s2 && s2->var && s2->var->is_function) {
                    mark_referenced(s2->var);
                    return new_var_node(s2->var, tok);
                }
            }
            Obj *fn = implicit_function(name);
            mark_referenced(fn);
            return new_var_node(fn, tok);
        }
        error_tok(tok, "undefined variable '%.*s'", tok->len, tok->loc);
    }

    if (tok->kind == TK_STR) {
        *rest = tok->next;
        return string_node(tok);
    }
    if (tok->kind == TK_NUM) {
        Node *node;
        if (is_flonum(tok->ty)) {
            node = new_node(ND_NUM, tok);
            node->fval = tok->fval;
        } else {
            node = new_num(tok->val, tok);
        }
        node->ty = tok->ty;
        *rest = tok->next;
        return node;
    }
    if (equal(tok, "true") || equal(tok, "false")) {
        *rest = tok->next;
        return new_typed_num(equal(tok, "true"), ty_bool, tok);
    }
    error_tok(tok, "expected an expression");
}

// A constant, or the address of a global plus a constant (for C++ static initialization).
bool is_const_expr_or_addr(Node *node) {
    add_type(node);
    if (is_const_expr(node)) return true;
    switch (node->kind) {
    case ND_ADDR:
        return node->lhs->kind == ND_VAR && !node->lhs->var->is_local;
    case ND_VAR:
        return !node->var->is_local && (node->var->ty->kind == TY_ARRAY || node->var->ty->kind == TY_FUNC);
    case ND_CAST:
        return is_const_expr_or_addr(node->lhs);
    case ND_ADD:
    case ND_SUB:
        return is_const_expr_or_addr(node->lhs) && is_const_expr(node->rhs);
    default:
        return false;
    }
}
