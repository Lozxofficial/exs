// The C parser, part 3: initializers of local and global variables.
#include "parse.h"

static void initializer2(Token **rest, Token *tok, Initializer *init);

static Initializer *new_initializer(Type *ty, bool is_flexible) {
    Initializer *init = xcalloc(1, sizeof(Initializer));
    init->ty = ty;

    if (ty->kind == TY_ARRAY) {
        if (is_flexible && ty->size < 0) {
            init->is_flexible = true;
            return init;
        }
        init->children = xcalloc(ty->array_len > 0 ? ty->array_len : 1, sizeof(Initializer *));
        for (int i = 0; i < ty->array_len; i++) init->children[i] = new_initializer(ty->base, false);
        return init;
    }
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        int len = 0;
        for (Member *mem = ty->members; mem; mem = mem->next) len++;
        init->children = xcalloc(len ? len : 1, sizeof(Initializer *));
        for (Member *mem = ty->members; mem; mem = mem->next) {
            if (is_flexible && ty->is_flexible && !mem->next) {
                Initializer *child = xcalloc(1, sizeof(Initializer));
                child->ty = mem->ty;
                child->is_flexible = true;
                init->children[mem->idx] = child;
            } else {
                init->children[mem->idx] = new_initializer(mem->ty, false);
            }
        }
        return init;
    }
    return init;
}

static bool is_end(Token *tok) { return equal(tok, "}") || (equal(tok, ",") && equal(tok->next, "}")); }

static bool consume_end(Token **rest, Token *tok) {
    if (equal(tok, "}")) {
        *rest = tok->next;
        return true;
    }
    if (equal(tok, ",") && equal(tok->next, "}")) {
        *rest = tok->next->next;
        return true;
    }
    return false;
}

static Token *skip_excess_element(Token *tok) {
    if (equal(tok, "{")) {
        tok = skip_excess_element(tok->next);
        while (consume(&tok, tok, ",") && !equal(tok, "}")) tok = skip_excess_element(tok);
        return skip(tok, "}");
    }
    assign(&tok, tok);
    return tok;
}

static void string_initializer(Token **rest, Token *tok, Initializer *init) {
    if (init->is_flexible) *init = *new_initializer(array_of(init->ty->base, tok->ty->array_len), false);
    int len = MIN(init->ty->array_len, tok->ty->array_len);
    switch (init->ty->base->size) {
    case 1: {
        char *str = tok->str;
        for (int i = 0; i < len; i++) init->children[i]->expr = new_num(str[i], tok);
        break;
    }
    case 2: {
        uint16_t *str = (uint16_t *)tok->str;
        for (int i = 0; i < len; i++) init->children[i]->expr = new_num(str[i], tok);
        break;
    }
    case 4: {
        uint32_t *str = (uint32_t *)tok->str;
        for (int i = 0; i < len; i++) init->children[i]->expr = new_num(str[i], tok);
        break;
    }
    default: unreachable();
    }
    *rest = tok->next;
}

static void array_designator(Token **rest, Token *tok, Type *ty, int *begin, int *end) {
    *begin = (int)const_expr(&tok, tok->next);
    if (*begin >= ty->array_len) error_tok(tok, "array designator index exceeds array bounds");
    if (equal(tok, "...")) {
        *end = (int)const_expr(&tok, tok->next);
        if (*end >= ty->array_len) error_tok(tok, "array designator index exceeds array bounds");
        if (*end < *begin) error_tok(tok, "array designator range [%d, %d] is empty", *begin, *end);
    } else {
        *end = *begin;
    }
    *rest = skip(tok, "]");
}

// struct-designator = "." ident
static Member *struct_designator(Token **rest, Token *tok, Type *ty) {
    Token *start = tok;
    tok = skip(tok, ".");
    if (tok->kind != TK_IDENT) error_tok(tok, "expected a field designator");
    for (Member *mem = ty->members; mem; mem = mem->next) {
        if ((mem->ty->kind == TY_STRUCT || mem->ty->kind == TY_UNION) && !mem->name) {
            if (get_struct_member(mem->ty, tok)) {
                *rest = start;
                return mem;
            }
            continue;
        }
        if (mem->name && mem->name->len == tok->len && !strncmp(mem->name->loc, tok->loc, tok->len)) {
            *rest = tok->next;
            return mem;
        }
    }
    error_tok(tok, "struct has no such member");
}

// designation = ("[" const-expr "]" | "." ident)* "="? initializer
static void designation(Token **rest, Token *tok, Initializer *init) {
    if (equal(tok, "[")) {
        if (init->ty->kind != TY_ARRAY) error_tok(tok, "array index in non-array initializer");
        int begin, end;
        array_designator(&tok, tok, init->ty, &begin, &end);
        Token *tok2 = tok;
        for (int i = begin; i <= end; i++) designation(&tok2, tok, init->children[i]);
        array_initializer2(rest, tok2, init, begin + 1);
        return;
    }
    if (equal(tok, ".") && init->ty->kind == TY_STRUCT) {
        Member *mem = struct_designator(&tok, tok, init->ty);
        designation(&tok, tok, init->children[mem->idx]);
        init->expr = NULL;
        struct_initializer2(rest, tok, init, mem->next);
        return;
    }
    if (equal(tok, ".") && init->ty->kind == TY_UNION) {
        Member *mem = struct_designator(&tok, tok, init->ty);
        init->mem = mem;
        designation(rest, tok, init->children[mem->idx]);
        return;
    }
    if (equal(tok, ".")) error_tok(tok, "field name not in struct or union initializer");
    if (equal(tok, "=")) tok = tok->next;
    initializer2(rest, tok, init);
}

// The length of an array whose size comes from its initializer.
static int count_array_init_elements(Token *tok, Type *ty) {
    bool first = true;
    Initializer *dummy = new_initializer(ty->base, true);
    int i = 0, max = 0;
    while (!consume_end(&tok, tok)) {
        if (!first) tok = skip(tok, ",");
        first = false;
        if (equal(tok, "[")) {
            i = (int)const_expr(&tok, tok->next);
            if (equal(tok, "...")) i = (int)const_expr(&tok, tok->next);
            tok = skip(tok, "]");
            designation(&tok, tok, dummy);
        } else {
            initializer2(&tok, tok, dummy);
        }
        i++;
        max = MAX(max, i);
    }
    return max;
}

static bool is_char_array(Type *ty) { return ty->kind == TY_ARRAY && is_integer(ty->base); }

// array-initializer1 = "{" initializer ("," initializer)* ","? "}"
static void array_initializer1(Token **rest, Token *tok, Initializer *init) {
    tok = skip(tok, "{");
    // char s[] = {"abc"}
    if (is_char_array(init->ty) && tok->kind == TK_STR && (equal(tok->next, "}") || (equal(tok->next, ",") && equal(tok->next->next, "}")))) {
        string_initializer(&tok, tok, init);
        consume(&tok, tok, ",");
        *rest = skip(tok, "}");
        return;
    }
    if (init->is_flexible) {
        int len = count_array_init_elements(tok, init->ty);
        *init = *new_initializer(array_of(init->ty->base, len), false);
    }
    bool first = true;
    for (int i = 0; !consume_end(rest, tok); i++) {
        if (!first) tok = skip(tok, ",");
        first = false;
        if (equal(tok, "[")) {
            int begin, end;
            array_designator(&tok, tok, init->ty, &begin, &end);
            Token *tok2 = tok;
            for (int j = begin; j <= end; j++) designation(&tok2, tok, init->children[j]);
            tok = tok2;
            i = end;
            continue;
        }
        if (i < init->ty->array_len) initializer2(&tok, tok, init->children[i]);
        else tok = skip_excess_element(tok);
    }
}

// array-initializer2 = initializer ("," initializer)*
void array_initializer2(Token **rest, Token *tok, Initializer *init, int i) {
    if (init->is_flexible) {
        int len = count_array_init_elements(tok, init->ty);
        *init = *new_initializer(array_of(init->ty->base, len), false);
    }
    for (; i < init->ty->array_len && !is_end(tok); i++) {
        Token *start = tok;
        if (i > 0) tok = skip(tok, ",");
        if (equal(tok, "[") || equal(tok, ".")) {
            *rest = start;
            return;
        }
        initializer2(&tok, tok, init->children[i]);
    }
    *rest = tok;
}

// struct-initializer1 = "{" initializer ("," initializer)* ","? "}"
static void struct_initializer1(Token **rest, Token *tok, Initializer *init) {
    tok = skip(tok, "{");
    Member *mem = init->ty->members;
    bool first = true;
    while (!consume_end(rest, tok)) {
        if (!first) tok = skip(tok, ",");
        first = false;
        if (equal(tok, ".")) {
            mem = struct_designator(&tok, tok, init->ty);
            designation(&tok, tok, init->children[mem->idx]);
            mem = mem->next;
            continue;
        }
        if (mem) {
            initializer2(&tok, tok, init->children[mem->idx]);
            mem = mem->next;
        } else {
            tok = skip_excess_element(tok);
        }
    }
}

// struct-initializer2 = initializer ("," initializer)*
void struct_initializer2(Token **rest, Token *tok, Initializer *init, Member *mem) {
    bool first = true;
    for (; mem && !is_end(tok); mem = mem->next) {
        Token *start = tok;
        if (!first) tok = skip(tok, ",");
        first = false;
        if (equal(tok, "[") || equal(tok, ".")) {
            *rest = start;
            return;
        }
        initializer2(&tok, tok, init->children[mem->idx]);
    }
    *rest = tok;
}

static void union_initializer(Token **rest, Token *tok, Initializer *init) {
    if (equal(tok, "{") && equal(tok->next, ".")) {
        Member *mem = struct_designator(&tok, tok->next, init->ty);
        init->mem = mem;
        designation(&tok, tok, init->children[mem->idx]);
        consume(&tok, tok, ",");
        *rest = skip(tok, "}");
        return;
    }
    if (!equal(tok, "{")) {
        // a union initialized from an expression of the same type
        Token *t2;
        Node *e = assign(&t2, tok);
        add_type(e);
        if (e->ty->kind == TY_UNION) {
            init->expr = e;
            *rest = t2;
            return;
        }
    }
    init->mem = init->ty->members;
    if (!init->mem) {
        *rest = skip(skip(tok, "{"), "}");
        return;
    }
    if (equal(tok, "{")) {
        if (equal(tok->next, "}")) {
            *rest = tok->next->next;
            return;
        }
        initializer2(&tok, tok->next, init->children[0]);
        // extra elements go to the following members of a struct inside, if any
        consume(&tok, tok, ",");
        *rest = skip(tok, "}");
    } else {
        initializer2(rest, tok, init->children[0]);
    }
}

// initializer = string-initializer | array-initializer | struct-initializer | union-initializer | assign
static void initializer2(Token **rest, Token *tok, Initializer *init) {
    if (init->ty->kind == TY_ARRAY && tok->kind == TK_STR && is_char_array(init->ty)) {
        string_initializer(rest, tok, init);
        return;
    }
    if (init->ty->kind == TY_ARRAY) {
        if (equal(tok, "{")) array_initializer1(rest, tok, init);
        else array_initializer2(rest, tok, init, 0);
        return;
    }
    if (init->ty->kind == TY_STRUCT) {
        if (equal(tok, "{")) {
            struct_initializer1(rest, tok, init);
            return;
        }
        // a struct initialized from another struct
        Node *expr = assign(rest, tok);
        add_type(expr);
        if (expr->ty->kind == TY_STRUCT) {
            init->expr = expr;
            return;
        }
        struct_initializer2(rest, tok, init, init->ty->members);
        return;
    }
    if (init->ty->kind == TY_UNION) {
        union_initializer(rest, tok, init);
        return;
    }
    if (equal(tok, "{")) {
        // braces around a scalar: `int x = {3};`
        if (equal(tok->next, "}")) {
            init->expr = new_num(0, tok);
            *rest = tok->next->next;
            return;
        }
        initializer2(&tok, tok->next, init);
        consume(&tok, tok, ",");
        *rest = skip(tok, "}");
        return;
    }
    init->expr = assign(rest, tok);
}

static Type *copy_struct_type(Type *ty) {
    ty = copy_type(ty);
    Member head = {0};
    Member *cur = &head;
    for (Member *mem = ty->members; mem; mem = mem->next) {
        Member *m = xcalloc(1, sizeof(Member));
        *m = *mem;
        cur = cur->next = m;
    }
    ty->members = head.next;
    return ty;
}

Initializer *initializer(Token **rest, Token *tok, Type *ty, Type **new_ty) {
    Initializer *init = new_initializer(ty, true);
    initializer2(rest, tok, init);
    if ((ty->kind == TY_STRUCT || ty->kind == TY_UNION) && ty->is_flexible) {
        ty = copy_struct_type(ty);
        Member *mem = ty->members;
        while (mem->next) mem = mem->next;
        mem->ty = init->children[mem->idx]->ty;
        ty->size += mem->ty->size;
        *new_ty = ty;
        return init;
    }
    *new_ty = init->ty;
    return init;
}

static Node *init_desg_expr(InitDesg *desg, Token *tok) {
    if (desg->var) return new_var_node(desg->var, tok);
    if (desg->member) {
        Node *node = new_unary(ND_MEMBER, init_desg_expr(desg->next, tok), tok);
        node->member = desg->member;
        return node;
    }
    Node *lhs = init_desg_expr(desg->next, tok);
    Node *rhs = new_num(desg->idx, tok);
    return new_unary(ND_DEREF, new_add(lhs, rhs, tok), tok);
}

static bool has_expr(Initializer *init, Type *ty) {
    if (!init) return false;
    if (init->expr) return true;
    if (ty->kind == TY_ARRAY) {
        for (int i = 0; i < ty->array_len; i++)
            if (has_expr(init->children[i], ty->base)) return true;
        return false;
    }
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        for (Member *m = ty->members; m; m = m->next)
            if (has_expr(init->children[m->idx], m->ty)) return true;
    }
    return false;
}

static Node *create_lvar_init(Initializer *init, Type *ty, InitDesg *desg, Token *tok) {
    if (ty->kind == TY_ARRAY) {
        Node *node = new_node(ND_NULL_EXPR, tok);
        for (int i = 0; i < ty->array_len; i++) {
            if (!has_expr(init->children[i], ty->base)) continue;
            InitDesg desg2 = {desg, i, NULL, NULL};
            Node *rhs = create_lvar_init(init->children[i], ty->base, &desg2, tok);
            node = new_binary(ND_COMMA, node, rhs, tok);
        }
        return node;
    }
    if (ty->kind == TY_STRUCT && !init->expr) {
        Node *node = new_node(ND_NULL_EXPR, tok);
        for (Member *mem = ty->members; mem; mem = mem->next) {
            if (!has_expr(init->children[mem->idx], mem->ty)) continue;
            InitDesg desg2 = {desg, 0, mem, NULL};
            Node *rhs = create_lvar_init(init->children[mem->idx], mem->ty, &desg2, tok);
            node = new_binary(ND_COMMA, node, rhs, tok);
        }
        return node;
    }
    if (ty->kind == TY_UNION && !init->expr) {
        if (!init->mem) return new_node(ND_NULL_EXPR, tok);
        Member *mem = init->mem;
        InitDesg desg2 = {desg, 0, mem, NULL};
        return create_lvar_init(init->children[mem->idx], mem->ty, &desg2, tok);
    }
    if (!init->expr) return new_node(ND_NULL_EXPR, tok);
    Node *lhs = init_desg_expr(desg, tok);
    return new_binary(ND_ASSIGN, lhs, init->expr, tok);
}

// A local variable's initializer, as assignments after zeroing the variable.
Node *lvar_initializer(Token **rest, Token *tok, Obj *var) {
    Initializer *init = initializer(rest, tok, var->ty, &var->ty);
    InitDesg desg = {NULL, 0, NULL, var};
    Node *rhs = create_lvar_init(init, var->ty, &desg, tok);
    bool aggregate = var->ty->kind == TY_ARRAY || ((var->ty->kind == TY_STRUCT || var->ty->kind == TY_UNION) && !init->expr);
    if (!aggregate) return rhs;
    Node *lhs = new_node(ND_MEMZERO, tok);
    lhs->var = var;
    return new_binary(ND_COMMA, lhs, rhs, tok);
}

static uint64_t read_buf(char *buf, int sz) {
    switch (sz) {
    case 1: return *(uint8_t *)buf;
    case 2: return *(uint16_t *)buf;
    case 4: return *(uint32_t *)buf;
    case 8: return *(uint64_t *)buf;
    }
    unreachable();
}

static void write_buf(char *buf, uint64_t val, int sz) {
    switch (sz) {
    case 1: *(uint8_t *)buf = (uint8_t)val; return;
    case 2: *(uint16_t *)buf = (uint16_t)val; return;
    case 4: *(uint32_t *)buf = (uint32_t)val; return;
    case 8: *(uint64_t *)buf = val; return;
    }
    unreachable();
}

static Relocation *write_gvar_data(Relocation *cur, Initializer *init, Type *ty, char *buf, int offset) {
    if (ty->kind == TY_ARRAY) {
        int sz = ty->base->size;
        for (int i = 0; i < ty->array_len; i++)
            cur = write_gvar_data(cur, init->children[i], ty->base, buf, offset + sz * i);
        return cur;
    }
    if (ty->kind == TY_STRUCT && !init->expr) {
        for (Member *mem = ty->members; mem; mem = mem->next) {
            if (mem->is_bitfield) {
                Node *expr = init->children[mem->idx]->expr;
                if (!expr || mem->bit_width == 0) continue;
                char *loc = buf + offset + mem->offset;
                uint64_t oldval = read_buf(loc, mem->ty->size);
                uint64_t newval = eval(expr);
                uint64_t mask = mem->bit_width >= 64 ? ~0ULL : (1ULL << mem->bit_width) - 1;
                uint64_t combined = (oldval & ~(mask << mem->bit_offset)) | ((newval & mask) << mem->bit_offset);
                write_buf(loc, combined, mem->ty->size);
            } else {
                cur = write_gvar_data(cur, init->children[mem->idx], mem->ty, buf, offset + mem->offset);
            }
        }
        return cur;
    }
    if (ty->kind == TY_UNION && !init->expr) {
        if (!init->mem) return cur;
        return write_gvar_data(cur, init->children[init->mem->idx], init->mem->ty, buf, offset);
    }
    if (!init->expr) return cur;
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        // a compound literal or a const variable of the same type
        Node *e = init->expr;
        while (e->kind == ND_COMMA) e = e->rhs;
        if (e->kind == ND_VAR && !e->var->is_local && e->var->init_data) {
            memcpy(buf + offset, e->var->init_data, ty->size);
            for (Relocation *r = e->var->rel; r; r = r->next) {
                Relocation *rel = xcalloc(1, sizeof(Relocation));
                *rel = *r;
                rel->next = NULL;
                rel->offset += offset;
                cur = cur->next = rel;
            }
            return cur;
        }
        error_tok(init->expr->tok, "initializer element is not a compile-time constant");
    }
    if (ty->kind == TY_FLOAT) {
        *(float *)(buf + offset) = (float)eval_double(init->expr);
        return cur;
    }
    if (ty->kind == TY_DOUBLE || ty->kind == TY_LDOUBLE) {
        *(double *)(buf + offset) = eval_double(init->expr);
        return cur;
    }
    char **label = NULL;
    uint64_t val = eval2(init->expr, &label);
    if (!label) {
        write_buf(buf + offset, val, ty->size);
        return cur;
    }
    Relocation *rel = xcalloc(1, sizeof(Relocation));
    rel->offset = offset;
    rel->label = label;
    rel->addend = (long)val;
    cur->next = rel;
    return cur->next;
}

// A global variable's initializer, evaluated to bytes and relocations.
void gvar_initializer(Token **rest, Token *tok, Obj *var) {
    Initializer *init = initializer(rest, tok, var->ty, &var->ty);
    Relocation head = {0};
    char *buf = xcalloc(1, var->ty->size > 0 ? var->ty->size : 1);
    write_gvar_data(&head, init, var->ty, buf, 0);
    var->init_data = buf;
    var->rel = head.next;
}
