// The C parser, part 4: statements, local declarations, inline assembly,
// and function bodies.
#include "cxx.h"

static Node *gotos;
static Node *labels;
static char *brk_label;
static char *cont_label;
static Node *current_switch;
static int brk_depth, cont_depth; // C++: the cleanup depth a break or continue unwinds to
extern int fn_cleanup_base;
extern int range_for_body_depth;
Node *cxx_range_for_end(Node *node, Node *body);
Node *cxx_braced_value(Type *ty, Token **rest, Token *tok);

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
        if (cplusplus && has_auto(basety) && (equal(tok, "[") || ((equal(tok, "&") || equal(tok, "&&")) && equal(tok->next, "[")))) {
            extern Node *cxx_structured_binding(Token * *rest, Token * tok, Type * basety);
            cur = cur->next = cxx_structured_binding(&tok, tok, basety);
            continue;
        }
        VarAttr a = attr ? *attr : (VarAttr){0};
        a.asm_label = NULL;
        VarAttr *saved = decl_attr;
        decl_attr = &a;
        Type *ty = declarator(&tok, tok, basety);
        tok = attributes(tok, &a);
        decl_attr = saved;
        if (ty->kind == TY_VOID && !(cplusplus && has_auto(ty))) error_tok(tok, "variable declared void");
        if (!ty->name) error_tok(ty->name_pos, "variable name omitted");

        if (a.is_static && cplusplus) {
            Obj *var = new_anon_gvar(ty);
            var->is_tls = a.is_tls;
            push_scope(get_ident(ty->name))->var = var;
            Type *bt = ty;
            while (bt->kind == TY_ARRAY) bt = bt->base;
            bool dynamic = bt->cls && (class_needs_ctor(bt->cls) || bt->cls->has_user_ctor);
            if (!dynamic && equal(tok, "=") && !equal(tok->next, "{") && ty->kind != TY_ARRAY && !bt->cls) {
                Token *r;
                Node *e = assign(&r, tok->next);
                add_type(e);
                if (!is_const_expr(e) && !is_const_expr_or_addr(e)) dynamic = true;
            }
            if (!dynamic) {
                if (equal(tok, "=")) gvar_initializer(&tok, tok->next, var);
                else var->is_tentative = true;
                continue;
            }
            // initialized the first time control passes: if (!guard) { guard = 1; init }
            extern Node *cxx_object_init(Obj * var, Token * *rest, Token * tok);
            Obj *guard = new_anon_gvar(ty_bool);
            guard->is_tentative = true;
            var->is_tentative = true;
            int m = temps_mark();
            Node *init = full_expr(cxx_object_init(var, &tok, tok), m);
            Node *ifn = new_node(ND_IF, tok);
            ifn->cond = new_unary(ND_NOT, new_var_node(guard, tok), tok);
            Node *set = new_unary(ND_EXPR_STMT, new_binary(ND_ASSIGN, new_var_node(guard, tok), new_num(1, tok), tok), tok);
            if (init) set->next = new_unary(ND_EXPR_STMT, init, tok);
            extern Node *cxx_atexit_destroy(Obj * var, Token * tok);
            Node *ax = cxx_atexit_destroy(var, tok);
            if (ax) {
                Node *x = set;
                while (x->next) x = x->next;
                x->next = new_unary(ND_EXPR_STMT, ax, tok);
            }
            Node *blk = new_node(ND_BLOCK, tok);
            blk->body = set;
            ifn->then = blk;
            cur = cur->next = ifn;
            continue;
        }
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

        if (cplusplus && !a.asm_label) {
            Node *n = cxx_local_decl(&tok, tok, ty, &a, NULL);
            if (n) cur = cur->next = n;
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
// C++: does a statement starting with a type name use it as an expression, `T(x).f()`?
static bool cxx_expression_start(Token *tok) {
    if (equal(tok, "::")) tok = tok->next;
    if (tok->kind != TK_IDENT) return false;
    Token *t = tok;
    for (;;) {
        t = t->next;
        if (equal(t, "<")) t = skip_balanced(t);
        if (equal(t, "::") && t->next->kind == TK_IDENT) {
            t = t->next;
            continue;
        }
        break;
    }
    if (equal(t, "{")) return true;
    if (equal(t, "(")) return !(equal(t->next, "*") || equal(t->next, "&"));
    return false;
}

static Node *block_declaration(Token **rest, Token *tok) {
    if (!is_typename(tok) || is_label(tok)) return NULL;
    if (cplusplus && cxx_expression_start(tok)) return NULL;
    if (cplusplus && (equal(tok, "using") || equal(tok, "namespace"))) return NULL;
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
    if (cplusplus && consume(rest, tok, ";")) return new_node(ND_BLOCK, tok);
    bool binding = cplusplus && has_auto(basety) && (equal(tok, "[") || equal(tok->next, "["));
    if (!binding && is_function(tok)) {
        if (cplusplus) {
            extern Token *cxx_local_function(Token * tok, Type * basety, VarAttr * attr);
            *rest = cxx_local_function(tok, basety, &attr);
            return new_node(ND_BLOCK, tok);
        }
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
    if (cplusplus) cleanup_push();
    while (!equal(tok, "}")) {
        if (equal(tok, "_Static_assert") || equal(tok, "static_assert")) {
            tok = static_assertion(tok);
            continue;
        }
        if (cplusplus && equal(tok, "using")) {
            extern Token *cxx_using_in_block(Token * tok);
            tok = cxx_using_in_block(tok);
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
    if (cplusplus) cleanup_pop(node);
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
    int mark = temps_mark();
    node->lhs = expr(&tok, tok);
    if (cplusplus) {
        if (node->lhs->kind == ND_OVERLOAD) error_tok(tok, "a function name is not a statement");
        node->lhs = full_expr(node->lhs, mark);
    }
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

static Node *cond_expr(Token **rest, Token *tok) {
    int mark = temps_mark();
    Node *e = expr(rest, tok);
    if (!cplusplus) return e;
    return full_expr(to_bool(e), mark);
}

// C++: `if (init; cond)` and `if (T x = e)`: the declaration goes in a block around the statement.
static Node *cxx_cond_decl(Token **rest, Token *tok, Node **decl) {
    *decl = NULL;
    Node *d = NULL;
    Token *t = tok;
    // an init-statement ends with `;` before the closing parenthesis
    int depth = 0;
    bool has_semi = false;
    for (; t->kind != TK_EOF; t = t->next) {
        if (equal(t, "(") || equal(t, "[") || equal(t, "{")) depth++;
        else if (equal(t, ")") || equal(t, "]") || equal(t, "}")) {
            if (depth == 0) break;
            depth--;
        } else if (depth == 0 && equal(t, ";")) {
            has_semi = true;
            break;
        }
    }
    if (has_semi) {
        d = block_declaration(&tok, tok);
        if (!d) d = expr_stmt(&tok, tok);
    }
    if (is_typename(tok) && !cxx_expression_start(tok)) {
        // a declaration whose value is the condition
        VarAttr attr = {0};
        Type *basety = declspec(&tok, tok, &attr);
        Type *ty = declarator(&tok, tok, basety);
        Node *init = cxx_local_decl(&tok, tok, ty, &attr, NULL);
        VarScope *vs = find_var(ty->name);
        Node *c = deref_ref_node(new_var_node(vs->var, ty->name));
        Node *blk = new_node(ND_BLOCK, tok);
        blk->body = d;
        if (init) {
            if (d) {
                Node *x = d;
                while (x->next) x = x->next;
                x->next = init;
            } else blk->body = init;
        }
        *decl = blk;
        *rest = tok;
        return to_bool(c);
    }
    if (d) {
        Node *blk = new_node(ND_BLOCK, tok);
        blk->body = d;
        *decl = blk;
    }
    return cond_expr(rest, tok);
}

static Node *wrap_decl(Node *decl, Node *node) {
    if (!decl) return node;
    Node *x = decl->body;
    if (!x) decl->body = node;
    else {
        while (x->next) x = x->next;
        x->next = node;
    }
    return decl;
}

static bool is_range_for(Token *tok) {
    int depth = 0;
    for (; tok->kind != TK_EOF; tok = tok->next) {
        if (equal(tok, "(") || equal(tok, "[") || equal(tok, "{")) depth++;
        else if (equal(tok, ")") || equal(tok, "]") || equal(tok, "}")) {
            if (depth == 0) return false;
            depth--;
        } else if (depth == 0 && equal(tok, ";")) return false;
        else if (depth == 0 && equal(tok, "?")) return false;
        else if (depth == 0 && equal(tok, ":")) return true;
    }
    return false;
}

static Node *stmt(Token **rest, Token *tok) {
    if (cplusplus && equal(tok, "return")) {
        Node *node = new_node(ND_RETURN, tok);
        if (consume(rest, tok->next, ";")) return cxx_return(node, NULL, tok);
        Node *exp;
        if (equal(tok->next, "{")) exp = cxx_braced_value(current_fn->ty->return_ty, &tok, tok->next);
        else exp = expr(&tok, tok->next);
        *rest = skip(tok, ";");
        return cxx_return(node, exp, tok);
    }
    if (cplusplus && equal(tok, "try")) return cxx_try(rest, tok);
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
        tok = tok->next;
        if (equal(tok, "constexpr")) tok = tok->next;
        tok = skip(tok, "(");
        Node *decl = NULL;
        if (cplusplus) {
            enter_scope();
            cleanup_push();
            node->cond = cxx_cond_decl(&tok, tok, &decl);
        } else {
            node->cond = expr(&tok, tok);
        }
        tok = skip(tok, ")");
        node->then = stmt(&tok, tok);
        if (equal(tok, "else")) node->els = stmt(&tok, tok->next);
        *rest = tok;
        if (cplusplus) {
            leave_scope();
            Node *blk = wrap_decl(decl ? decl : new_node(ND_BLOCK, node->tok), node);
            return cleanup_pop(blk);
        }
        return node;
    }

    if (equal(tok, "switch")) {
        Node *node = new_node(ND_SWITCH, tok);
        tok = skip(tok->next, "(");
        node->cond = expr(&tok, tok);
        tok = skip(tok, ")");
        add_type(node->cond);
        if (cplusplus) {
            node->cond = cxx_scalar(node->cond);
            add_type(node->cond);
        }
        int sbd = brk_depth;
        brk_depth = cplusplus ? cleanup_depth() : 0;
        if (is_integer(node->cond->ty) && node->cond->ty->size < 4) node->cond = new_cast(node->cond, ty_int);

        Node *sw = current_switch;
        current_switch = node;
        char *brk = brk_label;
        brk_label = node->brk_label = new_unique_name();
        node->then = stmt(rest, tok);
        current_switch = sw;
        brk_label = brk;
        brk_depth = sbd;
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
        if (cplusplus) cleanup_push();
        char *brk = brk_label;
        char *cont = cont_label;
        int sbd = brk_depth, scd = cont_depth;
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();

        if (cplusplus && is_range_for(tok)) {
            cxx_range_for(&tok, tok, node);
            brk_depth = cont_depth = range_for_body_depth;
            Node *body = stmt(rest, tok);
            cxx_range_for_end(node, body);
        } else {
            Node *d = block_declaration(&tok, tok);
            if (d) node->init = d;
            else node->init = expr_stmt(&tok, tok);
            if (!equal(tok, ";")) node->cond = cond_expr(&tok, tok);
            tok = skip(tok, ";");
            if (!equal(tok, ")")) {
                int mark = temps_mark();
                node->inc = expr(&tok, tok);
                if (cplusplus) node->inc = full_expr(node->inc, mark);
            }
            tok = skip(tok, ")");
            if (cplusplus) brk_depth = cont_depth = cleanup_depth();
            node->then = stmt(rest, tok);
        }

        leave_scope();
        brk_label = brk;
        cont_label = cont;
        brk_depth = sbd;
        cont_depth = scd;
        if (cplusplus) {
            Node *blk = new_node(ND_BLOCK, node->tok);
            blk->body = node;
            return cleanup_pop(blk);
        }
        return node;
    }

    if (equal(tok, "while")) {
        Node *node = new_node(ND_FOR, tok);
        tok = skip(tok->next, "(");
        node->cond = cond_expr(&tok, tok);
        tok = skip(tok, ")");
        char *brk = brk_label;
        char *cont = cont_label;
        int sbd = brk_depth, scd = cont_depth;
        if (cplusplus) brk_depth = cont_depth = cleanup_depth();
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();
        node->then = stmt(rest, tok);
        brk_label = brk;
        cont_label = cont;
        brk_depth = sbd;
        cont_depth = scd;
        return node;
    }

    if (equal(tok, "do")) {
        Node *node = new_node(ND_DO, tok);
        char *brk = brk_label;
        char *cont = cont_label;
        int sbd = brk_depth, scd = cont_depth;
        if (cplusplus) brk_depth = cont_depth = cleanup_depth();
        brk_label = node->brk_label = new_unique_name();
        cont_label = node->cont_label = new_unique_name();
        node->then = stmt(&tok, tok->next);
        brk_label = brk;
        cont_label = cont;
        brk_depth = sbd;
        cont_depth = scd;
        tok = skip(tok, "while");
        tok = skip(tok, "(");
        node->cond = cond_expr(&tok, tok);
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
        if (cplusplus) return cleanup_jump(node, brk_depth);
        return node;
    }
    if (equal(tok, "continue")) {
        if (!cont_label) error_tok(tok, "stray continue");
        Node *node = new_node(ND_GOTO, tok);
        node->unique_label = cont_label;
        *rest = skip(tok->next, ";");
        if (cplusplus) return cleanup_jump(node, cont_depth);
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
    if (cplusplus && cxx_indirect_param(param)) {
        // a class that is not trivially copyable arrives by address (the caller owns the copy)
        Type *r = ref_to(param, false);
        r->name = param->name;
        param = r;
    }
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

    if (cplusplus) {
        extern Node *ctor_prologue2(Obj * fn, Token * init, Token * *rest);
        int saved_base = fn_cleanup_base;
        fn_cleanup_base = cleanup_depth();
        cleanup_push();
        for (Obj *v = fn->params; v; v = v->next)
            if (v->ty->cls && v->ty->kind != TY_REF) cleanup_register(v);
        Node *pro = NULL;
        if (fn->is_ctor) pro = ctor_prologue2(fn, equal(tok, ":") ? tok : NULL, &tok);
        bool fn_try = consume(&tok, tok, "try");
        tok = skip(tok, "{");
        Node *body = compound_stmt(rest, tok);
        if (fn_try)
            while (equal(*rest, "catch")) {
                Token *t = skip_balanced((*rest)->next);
                *rest = skip_balanced(t);
            }
        Node *blk = new_node(ND_BLOCK, tok);
        Node head = {0}, *cur = &head;
        if (pro) cur = cur->next = pro;
        cur = cur->next = body;
        if (fn->is_dtor) cur = cur->next = dtor_epilogue(fn);
        blk->body = head.next;
        cleanup_pop(blk);
        fn->body = blk;
        add_type_all(blk);
        fn_cleanup_base = saved_base;
        if (fn->ty->return_ty == ty_auto) fn->ty->return_ty = ty_void;
    } else {
        tok = skip(tok, "{");
        fn->body = compound_stmt(rest, tok);
    }
    fn->locals = locals;
    leave_scope();
    resolve_goto_labels();
    current_fn = NULL;
}

// Parse a function body in the middle of another one (lambdas, templates whose return type is deduced).
Obj *parse_body_nested(Obj *fn, Token *tok, Token **rest, Scope *sc, Class *cls) {
    Obj *s_fn = current_fn, *s_locals = locals;
    Scope *s_scope = scope;
    Class *s_class = current_class;
    Node *s_gotos = gotos, *s_labels = labels, *s_switch = current_switch;
    char *s_brk = brk_label, *s_cont = cont_label;
    int s_bd = brk_depth, s_cd = cont_depth;
    int s_mark = temps_mark();
    gotos = labels = current_switch = NULL;
    brk_label = cont_label = NULL;
    scope = sc;
    current_class = cls;
    fn->is_definition = true;
    parse_function_body(fn, tok, rest);
    current_fn = s_fn;
    locals = s_locals;
    scope = s_scope;
    current_class = s_class;
    gotos = s_gotos;
    labels = s_labels;
    current_switch = s_switch;
    brk_label = s_brk;
    cont_label = s_cont;
    brk_depth = s_bd;
    cont_depth = s_cd;
    (void)s_mark;
    return fn;
}
