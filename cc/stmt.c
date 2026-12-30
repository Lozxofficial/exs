// The C parser, part 4: statements, local declarations, inline assembly,
// and function bodies.
#include "parse.h"

static Node *gotos;
static Node *labels;
static char *brk_label;
static char *cont_label;
static Node *current_switch;

static Node *stmt(Token **rest, Token *tok);

void add_label_ref(Node *node) {
    node->goto_next = gotos;
    gotos = node;
}

// The size of a VLA type, computed at run time into ty->vla_size.
Node *compute_vla_size(Type *ty, Token *tok) {
    Node *node = new_node(ND_NULL_EXPR, tok);
    if (ty->base) node = new_binary(ND_COMMA, node, compute_vla_size(ty->base, tok), tok);
    if (ty->kind != TY_VLA) return node;

    Node *base_sz;
    if (ty->base->kind == TY_VLA) base_sz = new_var_node(ty->base->vla_size, tok);
    else base_sz = new_ulong(ty->base->size, tok);

    ty->vla_size = new_anon_lvar(ty_ulong);
    Node *expr = new_binary(ND_ASSIGN, new_var_node(ty->vla_size, tok),
                            new_binary(ND_MUL, new_cast(ty->vla_len, ty_ulong), base_sz, tok), tok);
    return new_binary(ND_COMMA, node, expr, tok);
}

static Node *new_alloca(Node *sz) {
    add_type(sz);
    Node *node = new_unary(ND_ALLOCA, sz, sz->tok);
    node->ty = pointer_to(ty_void);
    return node;
}

static Node *new_vla_ptr(Obj *var, Token *tok) {
    Node *node = new_node(ND_VLA_PTR, tok);
    node->var = var;
    return node;
}

// declaration = declspec (declarator ("=" initializer)? ("," declarator ("=" initializer)?)*)? ";"
Node *declaration(Token **rest, Token *tok, Type *basety, VarAttr *attr) {
    Node head = {0};
    Node *cur = &head;
    int i = 0;

    while (!equal(tok, ";")) {
        if (i++ > 0) tok = skip(tok, ",");
        VarAttr a = attr ? *attr : (VarAttr){0};
        a.asm_label = NULL;
        VarAttr *saved = decl_attr;
        decl_attr = &a;
        Type *ty = declarator(&tok, tok, basety);
        tok = attributes(tok, &a);
        decl_attr = saved;
        if (ty->kind == TY_VOID) error_tok(tok, "variable declared void");
        if (!ty->name) error_tok(ty->name_pos, "variable name omitted");

        if (a.is_static) {
            // a static local is a global with a unique name
            Obj *var = new_anon_gvar(ty);
            var->is_tls = a.is_tls;
            if (a.align) var->align = a.align;
            push_scope(get_ident(ty->name))->var = var;
            if (equal(tok, "=")) gvar_initializer(&tok, tok->next, var);
            else var->is_tentative = true;
            continue;
        }

        // compute the size of a variably modified type
        cur = cur->next = new_unary(ND_EXPR_STMT, compute_vla_size(ty, tok), tok);

        if (ty->kind == TY_VLA) {
            if (equal(tok, "=")) error_tok(tok, "variable-sized object may not be initialized");
            // `int x[n+2]` becomes `tmp = n + 2, x = alloca(tmp)`
            Obj *var = new_lvar(get_ident(ty->name), ty);
            Token *t = ty->name;
            Node *e = new_binary(ND_ASSIGN, new_vla_ptr(var, t), new_alloca(new_var_node(ty->vla_size, t)), t);
            cur = cur->next = new_unary(ND_EXPR_STMT, e, t);
            continue;
        }

        Obj *var = new_lvar(get_ident(ty->name), ty);
        if (a.align) var->align = a.align;
        if (a.asm_label) var->asm_reg = a.asm_label;
        if (equal(tok, "=")) {
            Node *e = lvar_initializer(&tok, tok->next, var);
            cur = cur->next = new_unary(ND_EXPR_STMT, e, tok);
        }
        if (var->ty->size < 0) error_tok(ty->name, "variable has incomplete type");
        if (var->ty->kind == TY_VOID) error_tok(ty->name, "variable declared void");
    }
    Node *node = new_node(ND_BLOCK, tok);
    node->body = head.next;
    *rest = tok->next;
    return node;
}

static bool is_label(Token *tok) { return tok->kind == TK_IDENT && equal(tok->next, ":") && !equal(tok->next->next, ":"); }

// A declaration inside a block (or a for-init). Returns NULL if `tok` doesn't start one.
static Node *block_declaration(Token **rest, Token *tok) {
    if (!is_typename(tok) || is_label(tok)) return NULL;
    // `T(x)` where T is a typedef: still a declaration in C
    VarAttr attr = {0};
    Type *basety = declspec(&tok, tok, &attr);
    if (!basety) {
        *rest = tok;
        return new_node(ND_BLOCK, tok);
    }
    if (attr.is_typedef) {
        parse_typedef(rest, tok, basety);
        return new_node(ND_BLOCK, tok);
    }
    if (is_function(tok)) {
        *rest = function(tok, basety, &attr);
        return new_node(ND_BLOCK, tok);
    }
    if (attr.is_extern) {
        *rest = global_variable(tok, basety, &attr);
        return new_node(ND_BLOCK, tok);
    }
    Node *node = declaration(rest, tok, basety, &attr);
    add_type(node);
    return node;
}

// compound-stmt = (typedef | declaration | stmt)* "}"
Node *compound_stmt(Token **rest, Token *tok) {
    Node *node = new_node(ND_BLOCK, tok);
    Node head = {0};
    Node *cur = &head;

    enter_scope();
    while (!equal(tok, "}")) {
        if (equal(tok, "_Static_assert") || equal(tok, "static_assert")) {
            tok = static_assertion(tok);
            continue;
        }
        Node *d = block_declaration(&tok, tok);
        if (d) {
            cur = cur->next = d;
            continue;
        }
        cur = cur->next = stmt(&tok, tok);
        add_type(cur);
    }
    leave_scope();
    node->body = head.next;
    *rest = tok->next;
    return node;
}

// expr-stmt = expr? ";"
static Node *expr_stmt(Token **rest, Token *tok) {
    if (equal(tok, ";")) {
        *rest = tok->next;
        return new_node(ND_BLOCK, tok);
    }
    Node *node = new_node(ND_EXPR_STMT, tok);
    node->lhs = expr(&tok, tok);
    *rest = skip(tok, ";");
    return node;
}

// asm-stmt = "asm" ("volatile" | "inline" | "goto")* "(" string (":" operands (":" operands (":" clobbers)?)?)? ")" ";"
static AsmOperand *asm_operands(Token **rest, Token *tok, int *n, bool output) {
    AsmOperand *ops = NULL;
    int cap = 0;
    *n = 0;
    while (!equal(tok, ":") && !equal(tok, ")")) {
        if (*n) tok = skip(tok, ",");
        if (equal(tok, "[")) error_tok(tok, "named asm operands are not supported");
        if (tok->kind != TK_STR) error_tok(tok, "expected a constraint string");
        char *c = tok->str;
        tok = skip(tok->next, "(");
        Node *e = expr(&tok, tok);
        tok = skip(tok, ")");
        add_type(e);
        if (*n == cap) ops = realloc(ops, sizeof(AsmOperand) * (cap = cap ? cap * 2 : 8));
        AsmOperand *op = &ops[(*n)++];
        memset(op, 0, sizeof(*op));
        if (output) {
            if (*c == '+') op->is_rw = true;
            else if (*c != '=') error_tok(tok, "output constraint must start with '=' or '+'");
            c++;
        }
        while (*c == '&' || *c == '%') c++;
        op->constraint = c;
        op->expr = e;
        op->tmp = new_anon_lvar(array_of(ty_long, 2));
    }
    *rest = tok;
    return ops;
}

static Node *asm_stmt(Token **rest, Token *tok) {
    Node *node = new_node(ND_ASM, tok);
    tok = tok->next;
    while (equal(tok, "volatile") || equal(tok, "__volatile__") || equal(tok, "__volatile") ||
           equal(tok, "inline") || equal(tok, "goto"))
        tok = tok->next;
    tok = skip(tok, "(");
    if (tok->kind != TK_STR) error_tok(tok, "expected a string literal");
    AsmStmt *as = xcalloc(1, sizeof(AsmStmt));
    as->templ = tok->str;
    tok = tok->next;
    bool basic = equal(tok, ")");
    if (consume(&tok, tok, ":")) {
        as->outs = asm_operands(&tok, tok, &as->nouts, true);
        if (consume(&tok, tok, ":")) {
            as->ins = asm_operands(&tok, tok, &as->nins, false);
            if (consume(&tok, tok, ":")) {
                while (tok->kind == TK_STR) {
                    strarray_push(&as->clobbers, tok->str);
                    tok = tok->next;
                    if (!consume(&tok, tok, ",")) break;
                }
                if (consume(&tok, tok, ":")) {
                    // asm goto labels
                    while (tok->kind == TK_IDENT) {
                        tok = tok->next;
                        if (!consume(&tok, tok, ",")) break;
                    }
                }
            }
        }
    }
    *rest = skip(skip(tok, ")"), ";");
    if (basic) as->nouts = -1; // a basic asm: no operand substitution, '%' is literal
    node->asm_stmt = as;
    return node;
}

static Node *stmt(Token **rest, Token *tok) {
    if (equal(tok, "return")) {
        Node *node = new_node(ND_RETURN, tok);
        if (consume(rest, tok->next, ";")) return node;
        Node *exp = expr(&tok, tok->next);
        *rest = skip(tok, ";");
        add_type(exp);
        Type *ty = current_fn->ty->return_ty;
        if (ty->kind != TY_STRUCT && ty->kind != TY_UNION && ty->kind != TY_VOID) exp = new_cast(exp, ty);
        node->lhs = exp;
        return node;
    }

    if (equal(tok, "if")) {
        Node *node = new_node(ND_IF, tok);
        tok = skip(tok->next, "(");
        node->cond = expr(&tok, tok);
        tok = skip(tok, ")");
        node->then = stmt(&tok, tok);
        if (equal(tok, "else")) node->els = stmt(&tok, tok->next);
        *rest = tok;
        return node;
    }

    if (equal(tok, "switch")) {
        Node *node = new_node(ND_SWITCH, tok);
        tok = skip(tok->next, "(");
        node->cond = expr(&tok, tok);
        tok = skip(tok, ")");
        add_type(node->cond);
        if (is_integer(node->cond->ty) && node->cond->ty->size < 4) node->cond = new_cast(node->cond, ty_int);

        Node *sw = current_switch;
        current_switch = node;
        char *brk = brk_label;
        brk_label = node->brk_label = new_unique_name();
        node->then = stmt(rest, tok);
        current_switch = sw;
        brk_label = brk;
        return node;
    }

    if (equal(tok, "case")) {
        if (!current_switch) error_tok(tok, "stray case");
        Node *node = new_node(ND_CASE, tok);
        int64_t begin = const_expr(&tok, tok->next);
        int64_t end;
        if (equal(tok, "...")) {
            end = const_expr(&tok, tok->next);
            if (end < begin) error_tok(tok, "empty case range specified");
        } else {
            end = begin;
        }
        tok = skip(tok, ":");
        node->label = new_unique_name();
        if (equal(tok, "}")) {
            node->lhs = new_node(ND_BLOCK, tok);
            *rest = tok;
        } else {
            node->lhs = stmt(rest, tok);
        }
        node->begin = begin;
        node->end = end;
        node->case_next = current_switch->case_next;
        current_switch->case_next = node;
        return node;
    }

    if (equal(tok, "default")) {
        if (!current_switch) error_tok(tok, "stray default");
        Node *node = new_node(ND_CASE, tok);
        tok = skip(tok->next, ":");
        node->label = new_unique_name();
        if (equal(tok, "}")) {
            node->lhs = new_node(ND_BLOCK, tok);
            *rest = tok;
        } else {
            node->lhs = stmt(rest, tok);
        }
        current_switch->default_case = node;
        return node;
    }

    if (equal(tok, "for")) {
        Node *node = new_node(ND_FOR, tok);
        tok = skip(tok->next, "(");
        enter_scope();
        char *brk = brk_label;
        char *cont = cont_label;
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();

        Node *d = block_declaration(&tok, tok);
        if (d) node->init = d;
        else node->init = expr_stmt(&tok, tok);
        if (!equal(tok, ";")) node->cond = expr(&tok, tok);
        tok = skip(tok, ";");
        if (!equal(tok, ")")) node->inc = expr(&tok, tok);
        tok = skip(tok, ")");
        node->then = stmt(rest, tok);

        leave_scope();
        brk_label = brk;
        cont_label = cont;
        return node;
    }

    if (equal(tok, "while")) {
        Node *node = new_node(ND_FOR, tok);
        tok = skip(tok->next, "(");
        node->cond = expr(&tok, tok);
        tok = skip(tok, ")");
        char *brk = brk_label;
        char *cont = cont_label;
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();
        node->then = stmt(rest, tok);
        brk_label = brk;
        cont_label = cont;
        return node;
    }

    if (equal(tok, "do")) {
        Node *node = new_node(ND_DO, tok);
        char *brk = brk_label;
        char *cont = cont_label;
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();
        node->then = stmt(&tok, tok->next);
        brk_label = brk;
        cont_label = cont;
        tok = skip(tok, "while");
        tok = skip(tok, "(");
        node->cond = expr(&tok, tok);
        tok = skip(tok, ")");
        *rest = skip(tok, ";");
        return node;
    }

    if ((equal(tok, "asm") || equal(tok, "__asm__") || equal(tok, "__asm"))) return asm_stmt(rest, tok);

    if (equal(tok, "goto") && equal(tok->next, "*")) {
        // goto *ptr
        Node *node = new_node(ND_GOTO_EXPR, tok);
        node->lhs = expr(&tok, tok->next->next);
        *rest = skip(tok, ";");
        return node;
    }
    if (equal(tok, "goto")) {
        Node *node = new_node(ND_GOTO, tok);
        node->label = get_ident(tok->next);
        node->goto_next = gotos;
        gotos = node;
        *rest = skip(tok->next->next, ";");
        return node;
    }
    if (equal(tok, "break")) {
        if (!brk_label) error_tok(tok, "stray break");
        Node *node = new_node(ND_GOTO, tok);
        node->unique_label = brk_label;
        *rest = skip(tok->next, ";");
        return node;
    }
    if (equal(tok, "continue")) {
        if (!cont_label) error_tok(tok, "stray continue");
        Node *node = new_node(ND_GOTO, tok);
        node->unique_label = cont_label;
        *rest = skip(tok->next, ";");
        return node;
    }

    if (is_label(tok)) {
        Node *node = new_node(ND_LABEL, tok);
        node->label = xstrndup(tok->loc, tok->len);
        node->unique_label = new_unique_name();
        tok = attributes(tok->next->next, NULL);
        if (equal(tok, "}")) {
            node->lhs = new_node(ND_BLOCK, tok);
            *rest = tok;
        } else {
            Node *d = block_declaration(rest, tok);
            node->lhs = d ? d : stmt(rest, tok);
        }
        node->goto_next = labels;
        labels = node;
        return node;
    }

    if (equal(tok, "{")) return compound_stmt(rest, tok->next);

    if (equal(tok, "__attribute__")) {
        // statement attributes such as fallthrough
        tok = attributes(tok, NULL);
        if (consume(rest, tok, ";")) return new_node(ND_BLOCK, tok);
        return stmt(rest, tok);
    }
    return expr_stmt(rest, tok);
}

// Match gotos (and &&label) with labels.
static void resolve_goto_labels(void) {
    for (Node *x = gotos; x; x = x->goto_next) {
        for (Node *y = labels; y; y = y->goto_next) {
            if (!strcmp(x->label, y->label)) {
                x->unique_label = y->unique_label;
                break;
            }
        }
        if (!x->unique_label) error_tok(x->tok->next, "use of undeclared label");
    }
    gotos = labels = NULL;
}

static void create_param_lvars(Type *param) {
    if (!param) return;
    create_param_lvars(param->next);
    if (param->name) new_lvar(get_ident(param->name), param);
    else new_anon_lvar(param);
}

void parse_function_body(Obj *fn, Token *tok, Token **rest) {
    Type *ty = fn->ty;
    current_fn = fn;
    locals = NULL;
    enter_scope();
    create_param_lvars(ty->params);
    // a big struct comes back through a hidden pointer, passed like a first argument
    Type *rt = ty->return_ty;
    if ((rt->kind == TY_STRUCT || rt->kind == TY_UNION) && rt->size > 16) new_anon_lvar(pointer_to(rt));
    fn->params = locals;
    if (ty->is_variadic) fn->va_area = new_lvar("__va_area__", array_of(ty_char, 176));
    fn->alloca_bottom = new_lvar("__alloca_size__", pointer_to(ty_char));

    tok = skip(tok, "{");
    fn->body = compound_stmt(rest, tok);
    fn->locals = locals;
    leave_scope();
    resolve_goto_labels();
    current_fn = NULL;
}
