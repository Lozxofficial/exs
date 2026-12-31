// The parser: tokens to a syntax tree.

enum {
    N_NUM, N_STR, N_TEMPLATE, N_REGEX, N_IDENT, N_THIS, N_SUPER, N_NULL, N_TRUE, N_FALSE, N_ARRAY, N_OBJECT,
    N_PROP, N_FUNC, N_CLASS, N_UNARY, N_UPDATE, N_BINARY, N_LOGICAL, N_ASSIGN, N_COND, N_CALL, N_NEW, N_MEMBER,
    N_SEQ, N_SPREAD, N_YIELD, N_AWAIT, N_NEWTARGET, N_OPTCHAIN, N_TAGGED, N_BIGINT, N_HOLE,
    N_ARRAY_PAT, N_OBJECT_PAT, N_ASSIGN_PAT, N_REST,
    N_VAR, N_DECL, N_EXPR, N_BLOCK, N_IF, N_FOR, N_FORIN, N_FOROF, N_WHILE, N_DOWHILE, N_RETURN, N_BREAK,
    N_CONTINUE, N_THROW, N_TRY, N_SWITCH, N_CASE, N_LABEL, N_EMPTY, N_PROGRAM, N_DEBUGGER, N_CLASS_DECL,
    N_FUNC_DECL, N_IMPORT_CALL
};

// N_PROP kinds (in op)
enum { PK_INIT, PK_SHORTHAND, PK_METHOD, PK_GET, PK_SET, PK_SPREAD, PK_FIELD, PK_STATIC_BLOCK };
// flags
enum {
    NF_COMPUTED = 1, NF_STATIC = 2, NF_OPTIONAL = 4, NF_PREFIX = 8, NF_DELEGATE = 16, NF_AWAIT = 32,
    NF_PRIVATE = 64, NF_COVER_INIT = 128, NF_PAREN = 256,
};
// declaration kinds (N_VAR op)
enum { D_VAR, D_LET, D_CONST };

typedef struct Node Node;
typedef struct NodeList {
    Node **items;
    uint32_t n, cap;
} NodeList;

struct Scope;
typedef struct FuncInfo {
    NodeList params;
    NodeList body;
    Node *expr_body; // concise arrow body
    uint16_t flags;  // FN_*
    Str *name;
    struct Scope *scope;
    bool simple_params;
    bool is_class_ctor;
    Node *klass; // the class of a constructor or field initializer
    uint32_t start, end;
} FuncInfo;

struct Node {
    uint8_t type;
    int op;
    uint16_t flags;
    uint32_t line, col, start, end;
    Node *a, *b, *c, *d;
    NodeList list;
    Str *str, *str2;
    double num;
    FuncInfo *fn;
    struct Scope *scope;
    struct Scope *scope2;
    Node *next_alloc;
};

typedef struct Parser {
    Lexer L;
    Node *nodes;
    FuncInfo **infos;
    uint32_t ninfos, capinfos;
    bool in_function, in_generator, in_async, in_class_field;
    int in_loop, in_switch;
    bool no_in; // the `in` operator is not allowed (for-in heads)
    bool top_await;
    Str *source;
} Parser;

#define TOK (P->L.tok)
#define perr(...) lex_error_at(&P->L, TOK.line, TOK.col, __VA_ARGS__)

static Node *new_node(Parser *P, int type) {
    Node *n = xcalloc(1, sizeof(Node));
    n->type = type;
    n->line = TOK.line;
    n->col = TOK.col;
    n->start = TOK.start;
    n->next_alloc = P->nodes;
    P->nodes = n;
    return n;
}

static void list_add(NodeList *l, Node *n) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->items = xrealloc(l->items, l->cap * sizeof(Node *));
    }
    l->items[l->n++] = n;
}

static FuncInfo *new_info(Parser *P) {
    FuncInfo *f = xcalloc(1, sizeof(FuncInfo));
    if (P->ninfos == P->capinfos) {
        P->capinfos = P->capinfos ? P->capinfos * 2 : 16;
        P->infos = xrealloc(P->infos, P->capinfos * sizeof(FuncInfo *));
    }
    P->infos[P->ninfos++] = f;
    return f;
}

static void parser_free(Parser *P) {
    for (Node *n = P->nodes, *nx; n; n = nx) {
        nx = n->next_alloc;
        free(n->list.items);
        free(n);
    }
    for (uint32_t i = 0; i < P->ninfos; i++) {
        free(P->infos[i]->params.items);
        free(P->infos[i]->body.items);
        free(P->infos[i]);
    }
    free(P->infos);
}

static void next(Parser *P) { lex_next(&P->L); }

static bool is(Parser *P, int t) { return TOK.type == t; }
static bool is_kw(Parser *P, int k) { return TOK.type == TK_NAME && TOK.kw == k; }

static bool accept(Parser *P, int t) {
    if (TOK.type != t) return false;
    next(P);
    return true;
}

static const char *tok_desc(Parser *P) {
    static char buf[64];
    switch (TOK.type) {
    case TK_EOF: return "end of input";
    case TK_NUM: return "number";
    case TK_STR: return "string";
    case TK_TEMPLATE: return "template string";
    case TK_NAME: case TK_PRIVATE: {
        size_t n;
        char *s = str_utf8(TOK.str, &n);
        snprintf(buf, sizeof(buf), "identifier '%s'", s);
        if (TOK.kw && TOK.kw < KW_CONTEXTUAL) snprintf(buf, sizeof(buf), "token '%s'", s);
        free(s);
        return buf;
    }
    default:
        snprintf(buf, sizeof(buf), "token '%.*s'", (int)(TOK.end - TOK.start), P->L.src + TOK.start);
        return buf;
    }
}

static void expect(Parser *P, int t, const char *what) {
    if (TOK.type != t) perr("Unexpected %s (expected '%s')", tok_desc(P), what);
    next(P);
}

static Token peek(Parser *P) {
    Lexer save = P->L;
    lex_next(&P->L);
    Token t = P->L.tok;
    P->L = save;
    return t;
}

static void semicolon(Parser *P) {
    if (accept(P, TK_SEMI)) return;
    if (is(P, TK_RBRACE) || is(P, TK_EOF) || TOK.nl) return;
    perr("Unexpected %s", tok_desc(P));
}

static bool is_ident_name(Parser *P) { return TOK.type == TK_NAME; }

// a name usable as a binding/reference here
static bool is_binding_ident(Parser *P) {
    if (TOK.type != TK_NAME) return false;
    if (TOK.kw == KW_NONE || TOK.escaped) return true;
    if (TOK.kw == KW_YIELD) return !P->in_generator;
    if (TOK.kw == KW_AWAIT) return !P->in_async;
    return TOK.kw >= KW_CONTEXTUAL;
}

static Str *binding_ident(Parser *P) {
    if (!is_binding_ident(P)) perr("Unexpected %s", tok_desc(P));
    Str *s = TOK.str;
    next(P);
    return s;
}

static Node *parse_assign(Parser *P);
static Node *parse_expr(Parser *P);
static Node *parse_statement(Parser *P);
static Node *parse_function(Parser *P, int flags, bool is_decl, bool is_method);
static Node *parse_class(Parser *P, bool is_decl);
static Node *parse_binding_target(Parser *P);
static void parse_function_body(Parser *P, FuncInfo *fi);
static Node *parse_unary(Parser *P);
static Node *parse_template(Parser *P, Node *tag);

// --- patterns ---

static Node *to_pattern(Parser *P, Node *e, bool binding) {
    switch (e->type) {
    case N_IDENT:
        if (e->flags & NF_PAREN && binding) break;
        return e;
    case N_MEMBER:
        if (binding) break;
        if (e->flags & NF_OPTIONAL) break;
        return e;
    case N_OPTCHAIN:
        break;
    case N_ASSIGN_PAT:
    case N_ARRAY_PAT:
    case N_OBJECT_PAT:
        return e;
    case N_ASSIGN:
        if (e->op != TK_ASSIGN || e->flags & NF_PAREN) break;
        e->type = N_ASSIGN_PAT;
        e->a = to_pattern(P, e->a, binding);
        return e;
    case N_ARRAY:
        if (e->flags & NF_PAREN) break;
        e->type = N_ARRAY_PAT;
        for (uint32_t i = 0; i < e->list.n; i++) {
            Node *el = e->list.items[i];
            if (el->type == N_HOLE) continue;
            if (el->type == N_SPREAD) {
                if (i != e->list.n - 1) lex_error_at(&P->L, el->line, el->col, "Rest element must be last element");
                el->type = N_REST;
                el->a = to_pattern(P, el->a, binding);
            } else
                e->list.items[i] = to_pattern(P, el, binding);
        }
        return e;
    case N_OBJECT:
        if (e->flags & NF_PAREN) break;
        e->type = N_OBJECT_PAT;
        for (uint32_t i = 0; i < e->list.n; i++) {
            Node *p = e->list.items[i];
            if (p->op == PK_SPREAD) {
                p->b = to_pattern(P, p->b, binding);
                continue;
            }
            if (p->op != PK_INIT && p->op != PK_SHORTHAND)
                lex_error_at(&P->L, p->line, p->col, "Invalid destructuring assignment target");
            p->b = to_pattern(P, p->b, binding);
            p->flags &= ~NF_COVER_INIT;
        }
        return e;
    }
    lex_error_at(&P->L, e->line, e->col,
                 binding ? "Invalid destructuring target" : "Invalid left-hand side in assignment");
}

static void check_cover_init(Parser *P, Node *e) {
    // `{a = 1}` is only valid as a pattern
    if (e->type == N_OBJECT) {
        for (uint32_t i = 0; i < e->list.n; i++) {
            Node *p = e->list.items[i];
            if (p->flags & NF_COVER_INIT) lex_error_at(&P->L, p->line, p->col, "Invalid shorthand property initializer");
        }
    }
}

static Node *parse_binding_target(Parser *P) {
    if (is(P, TK_LBRACK) || is(P, TK_LBRACE)) {
        Node *e = parse_unary(P); // array/object literal
        return to_pattern(P, e, true);
    }
    Node *n = new_node(P, N_IDENT);
    n->str = binding_ident(P);
    return n;
}

static Node *parse_binding_element(Parser *P) {
    Node *t = parse_binding_target(P);
    if (is(P, TK_ASSIGN)) {
        Node *n = new_node(P, N_ASSIGN_PAT);
        next(P);
        n->a = t;
        n->b = parse_assign(P);
        n->line = t->line;
        n->col = t->col;
        return n;
    }
    return t;
}

// --- expressions ---

static Node *parse_arguments(Parser *P, NodeList *out) {
    expect(P, TK_LPAREN, "(");
    while (!is(P, TK_RPAREN)) {
        if (is(P, TK_ELLIPSIS)) {
            Node *s = new_node(P, N_SPREAD);
            next(P);
            s->a = parse_assign(P);
            list_add(out, s);
        } else
            list_add(out, parse_assign(P));
        if (!accept(P, TK_COMMA)) break;
    }
    expect(P, TK_RPAREN, ")");
    return NULL;
}

static Node *parse_property_key(Parser *P, Node *prop) {
    Node *k;
    if (is(P, TK_LBRACK)) {
        next(P);
        k = parse_assign(P);
        expect(P, TK_RBRACK, "]");
        prop->flags |= NF_COMPUTED;
        return k;
    }
    if (is(P, TK_STR)) {
        k = new_node(P, N_STR);
        k->str = TOK.str;
    } else if (is(P, TK_NUM)) {
        k = new_node(P, N_STR);
        k->str = num_to_str(TOK.num);
    } else if (is(P, TK_BIGINT)) {
        k = new_node(P, N_STR);
        k->str = num_to_str(TOK.num);
    } else if (is(P, TK_NAME)) {
        k = new_node(P, N_STR);
        k->str = TOK.str;
    } else if (is(P, TK_PRIVATE)) {
        k = new_node(P, N_STR);
        k->str = TOK.str;
        prop->flags |= NF_PRIVATE;
    } else
        perr("Unexpected %s", tok_desc(P));
    next(P);
    return k;
}

static bool key_is(Node *k, const char *s) {
    if (k->type != N_STR) return false;
    size_t n = strlen(s);
    if (k->str->len != n) return false;
    for (size_t i = 0; i < n; i++)
        if (k->str->c[i] != (unsigned char)s[i]) return false;
    return true;
}

static Node *parse_object_literal(Parser *P) {
    Node *o = new_node(P, N_OBJECT);
    next(P);
    while (!is(P, TK_RBRACE)) {
        Node *p = new_node(P, N_PROP);
        if (is(P, TK_ELLIPSIS)) {
            next(P);
            p->op = PK_SPREAD;
            p->b = parse_assign(P);
        } else {
            int fnflags = 0;
            bool is_get = false, is_set = false;
            if (is_kw(P, KW_ASYNC)) {
                Token t = peek(P);
                if (!t.nl && t.type != TK_COMMA && t.type != TK_COLON && t.type != TK_LPAREN && t.type != TK_RBRACE &&
                    t.type != TK_ASSIGN) {
                    next(P);
                    fnflags |= FN_ASYNC;
                }
            }
            if (is(P, TK_STAR)) {
                next(P);
                fnflags |= FN_GENERATOR;
            }
            if (!fnflags && (is_kw(P, KW_GET) || is_kw(P, KW_SET))) {
                Token t = peek(P);
                if (t.type != TK_COMMA && t.type != TK_COLON && t.type != TK_LPAREN && t.type != TK_RBRACE &&
                    t.type != TK_ASSIGN) {
                    is_get = TOK.kw == KW_GET;
                    is_set = !is_get;
                    next(P);
                }
            }
            bool was_name = is(P, TK_NAME) && is_binding_ident(P);
            Token nametok = TOK;
            p->a = parse_property_key(P, p);
            if (is_get || is_set) {
                p->op = is_get ? PK_GET : PK_SET;
                p->b = parse_function(P, FN_METHOD | (is_get ? FN_GETTER : 0), false, true);
            } else if (fnflags || is(P, TK_LPAREN)) {
                p->op = PK_METHOD;
                p->b = parse_function(P, FN_METHOD | fnflags, false, true);
            } else if (accept(P, TK_COLON)) {
                p->op = PK_INIT;
                p->b = parse_assign(P);
            } else if (was_name && !(p->flags & NF_COMPUTED)) {
                p->op = PK_SHORTHAND;
                Node *id = new_node(P, N_IDENT);
                id->str = nametok.str;
                id->line = nametok.line;
                id->col = nametok.col;
                if (is(P, TK_ASSIGN)) { // only valid in a pattern
                    Node *as = new_node(P, N_ASSIGN);
                    next(P);
                    as->op = TK_ASSIGN;
                    as->a = id;
                    as->b = parse_assign(P);
                    p->b = as;
                    p->flags |= NF_COVER_INIT;
                } else
                    p->b = id;
            } else
                perr("Unexpected %s", tok_desc(P));
            if (p->b && p->b->type == N_FUNC && p->a->type == N_STR && !p->b->fn->name) p->b->fn->name = p->a->str;
        }
        list_add(&o->list, p);
        if (!accept(P, TK_COMMA)) break;
    }
    o->end = TOK.end;
    expect(P, TK_RBRACE, "}");
    return o;
}

static Node *parse_array_literal(Parser *P) {
    Node *a = new_node(P, N_ARRAY);
    next(P);
    while (!is(P, TK_RBRACK)) {
        if (is(P, TK_COMMA)) {
            list_add(&a->list, new_node(P, N_HOLE));
            next(P);
            continue;
        }
        if (is(P, TK_ELLIPSIS)) {
            Node *s = new_node(P, N_SPREAD);
            next(P);
            s->a = parse_assign(P);
            list_add(&a->list, s);
        } else
            list_add(&a->list, parse_assign(P));
        if (!is(P, TK_RBRACK)) expect(P, TK_COMMA, ",");
    }
    expect(P, TK_RBRACK, "]");
    return a;
}

static Node *make_arrow(Parser *P, NodeList *params, int flags, uint32_t start, uint32_t line, uint32_t col) {
    Node *f = new_node(P, N_FUNC);
    f->line = line;
    f->col = col;
    f->start = start;
    FuncInfo *fi = new_info(P);
    f->fn = fi;
    fi->flags = FN_ARROW | flags;
    fi->start = start;
    fi->simple_params = true;
    for (uint32_t i = 0; i < params->n; i++) {
        Node *p = params->items[i];
        if (p->type == N_SPREAD) {
            if (i != params->n - 1) lex_error_at(&P->L, p->line, p->col, "Rest parameter must be last formal parameter");
            p->type = N_REST;
            p->a = to_pattern(P, p->a, true);
            fi->simple_params = false;
        } else {
            p = to_pattern(P, p, true);
            if (p->type != N_IDENT) fi->simple_params = false;
        }
        list_add(&fi->params, p);
    }
    expect(P, TK_ARROW, "=>");
    bool sg = P->in_generator, sa = P->in_async, sf = P->in_function;
    int sl = P->in_loop, ss = P->in_switch;
    P->in_generator = false;
    P->in_async = flags & FN_ASYNC;
    P->in_function = true;
    P->in_loop = P->in_switch = 0;
    if (is(P, TK_LBRACE)) {
        parse_function_body(P, fi);
    } else {
        bool ni = P->no_in;
        P->no_in = false;
        fi->expr_body = parse_assign(P);
        P->no_in = ni;
    }
    P->in_generator = sg;
    P->in_async = sa;
    P->in_function = sf;
    P->in_loop = sl;
    P->in_switch = ss;
    fi->end = P->L.prev_end;
    f->end = fi->end;
    return f;
}

static Node *parse_paren(Parser *P, int asyncflag, uint32_t start, uint32_t line, uint32_t col) {
    // ( expr ) or arrow parameters
    next(P);
    NodeList items = {0};
    bool trailing_comma = false;
    while (!is(P, TK_RPAREN)) {
        if (is(P, TK_ELLIPSIS)) {
            Node *s = new_node(P, N_SPREAD);
            next(P);
            s->a = parse_binding_target(P);
            list_add(&items, s);
            break;
        }
        list_add(&items, parse_assign(P));
        if (!accept(P, TK_COMMA)) break;
        if (is(P, TK_RPAREN)) trailing_comma = true;
    }
    expect(P, TK_RPAREN, ")");
    if (is(P, TK_ARROW) && !TOK.nl) {
        Node *f = make_arrow(P, &items, asyncflag, start, line, col);
        free(items.items);
        return f;
    }
    if (!items.n || trailing_comma) perr("Unexpected %s", tok_desc(P));
    for (uint32_t i = 0; i < items.n; i++) {
        if (items.items[i]->type == N_SPREAD) perr("Unexpected token '...'");
        check_cover_init(P, items.items[i]);
    }
    Node *e;
    if (items.n == 1) {
        e = items.items[0];
        free(items.items);
    } else {
        e = new_node(P, N_SEQ);
        e->list = items;
        e->line = items.items[0]->line;
        e->col = items.items[0]->col;
    }
    e->flags |= NF_PAREN;
    return e;
}

static Node *parse_primary(Parser *P) {
    Node *n;
    switch (TOK.type) {
    case TK_NUM:
        n = new_node(P, N_NUM);
        n->num = TOK.num;
        next(P);
        return n;
    case TK_BIGINT:
        n = new_node(P, N_BIGINT);
        n->num = TOK.num;
        next(P);
        return n;
    case TK_STR:
        n = new_node(P, N_STR);
        n->str = TOK.str;
        next(P);
        return n;
    case TK_TEMPLATE:
        return parse_template(P, NULL);
    case TK_REGEX:
        n = new_node(P, N_REGEX);
        n->str = TOK.str;
        n->str2 = TOK.raw;
        next(P);
        return n;
    case TK_LPAREN:
        return parse_paren(P, 0, TOK.start, TOK.line, TOK.col);
    case TK_LBRACK:
        return parse_array_literal(P);
    case TK_LBRACE:
        return parse_object_literal(P);
    case TK_PRIVATE: { // #x in obj
        n = new_node(P, N_STR);
        n->str = TOK.str;
        next(P);
        if (!is_kw(P, KW_IN)) perr("Unexpected private name");
        return n;
    }
    case TK_NAME:
        break;
    default:
        perr("Unexpected %s", tok_desc(P));
    }
    uint32_t start = TOK.start, line = TOK.line, col = TOK.col;
    switch (TOK.escaped ? KW_NONE : TOK.kw) {
    case KW_THIS: n = new_node(P, N_THIS); next(P); return n;
    case KW_NULL: n = new_node(P, N_NULL); next(P); return n;
    case KW_TRUE: n = new_node(P, N_TRUE); next(P); return n;
    case KW_FALSE: n = new_node(P, N_FALSE); next(P); return n;
    case KW_FUNCTION: return parse_function(P, 0, false, false);
    case KW_CLASS: return parse_class(P, false);
    case KW_SUPER:
        n = new_node(P, N_SUPER);
        next(P);
        if (!is(P, TK_LPAREN) && !is(P, TK_DOT) && !is(P, TK_LBRACK)) perr("'super' keyword unexpected here");
        return n;
    case KW_NEW: break; // handled by the caller
    case KW_ASYNC: {
        Token t = peek(P);
        if (t.type == TK_NAME && t.kw == KW_FUNCTION && !t.nl) {
            next(P);
            Node *f = parse_function(P, FN_ASYNC, false, false);
            f->start = start;
            f->fn->start = start;
            return f;
        }
        if (t.type == TK_NAME && !t.nl && t.kw != KW_IN && t.kw != KW_INSTANCEOF && t.kw != KW_OF) { // async x => ...
            next(P);
            NodeList ps = {0};
            Node *id = new_node(P, N_IDENT);
            id->str = binding_ident(P);
            list_add(&ps, id);
            if (!is(P, TK_ARROW)) perr("Unexpected %s", tok_desc(P));
            Node *f = make_arrow(P, &ps, FN_ASYNC, start, line, col);
            free(ps.items);
            return f;
        }
        if (t.type == TK_LPAREN && !t.nl) { // async (...) => or a call of a function named async
            next(P);
            Lexer save = P->L;
            // try as arrow parameters
            NodeList args = {0};
            parse_arguments(P, &args);
            if (is(P, TK_ARROW) && !TOK.nl) {
                P->L = save;
                free(args.items);
                return parse_paren(P, FN_ASYNC, start, line, col);
            }
            n = new_node(P, N_CALL);
            Node *callee = new_node(P, N_IDENT);
            callee->str = kw_atoms[KW_ASYNC];
            callee->line = line;
            callee->col = col;
            n->a = callee;
            n->list = args;
            n->line = line;
            n->col = col;
            return n;
        }
        break;
    }
    case KW_IMPORT: {
        n = new_node(P, N_IMPORT_CALL);
        next(P);
        if (!is(P, TK_LPAREN)) perr("Cannot use import statement outside a module");
        next(P);
        n->a = parse_assign(P);
        expect(P, TK_RPAREN, ")");
        return n;
    }
    }
    if (!is_binding_ident(P)) {
        if (TOK.kw == KW_AWAIT || TOK.kw == KW_YIELD) {
            n = new_node(P, N_IDENT);
            n->str = TOK.str;
            next(P);
            return n;
        }
        perr("Unexpected %s", tok_desc(P));
    }
    n = new_node(P, N_IDENT);
    n->str = TOK.str;
    next(P);
    if (is(P, TK_ARROW) && !TOK.nl) {
        NodeList ps = {0};
        list_add(&ps, n);
        Node *f = make_arrow(P, &ps, 0, start, line, col);
        free(ps.items);
        return f;
    }
    return n;
}

static Node *parse_template(Parser *P, Node *tag) {
    Node *t = new_node(P, tag ? N_TAGGED : N_TEMPLATE);
    t->a = tag;
    if (tag) {
        t->line = tag->line;
        t->col = tag->col;
    }
    for (;;) {
        if (!is(P, TK_TEMPLATE)) perr("Unexpected %s", tok_desc(P));
        if (TOK.bad_escape && !tag) perr("Invalid escape sequence in template");
        Node *s = new_node(P, N_STR);
        s->str = TOK.bad_escape ? NULL : TOK.str;
        s->str2 = TOK.raw;
        list_add(&t->list, s);
        if (TOK.tail) {
            next(P);
            break;
        }
        next(P);
        Node *e = parse_expr(P);
        list_add(&t->list, e);
        if (!is(P, TK_RBRACE)) perr("Unexpected %s in template", tok_desc(P));
        // continue the template after the }
        P->L.pos = TOK.end;
        P->L.tok.start = TOK.end;
        lex_template_part(&P->L);
        P->L.tok.end = P->L.pos;
    }
    return t;
}

static Node *parse_member_rest(Parser *P, Node *e, bool allow_call, bool *in_chain) {
    for (;;) {
        if (is(P, TK_DOT)) {
            next(P);
            Node *m = new_node(P, N_MEMBER);
            m->a = e;
            m->line = e->line;
            m->col = e->col;
            if (is(P, TK_PRIVATE)) {
                m->str = TOK.str;
                next(P);
            } else {
                if (!is_ident_name(P)) perr("Unexpected %s", tok_desc(P));
                m->str = TOK.str;
                next(P);
            }
            e = m;
        } else if (is(P, TK_OPTCHAIN)) {
            next(P);
            *in_chain = true;
            if (is(P, TK_LPAREN)) {
                if (!allow_call) perr("Invalid optional chain from new expression");
                Node *c = new_node(P, N_CALL);
                c->a = e;
                c->flags |= NF_OPTIONAL;
                c->line = e->line;
                c->col = e->col;
                parse_arguments(P, &c->list);
                e = c;
            } else if (is(P, TK_LBRACK)) {
                next(P);
                Node *m = new_node(P, N_MEMBER);
                m->a = e;
                m->flags |= NF_COMPUTED | NF_OPTIONAL;
                m->b = parse_expr(P);
                expect(P, TK_RBRACK, "]");
                m->line = e->line;
                m->col = e->col;
                e = m;
            } else {
                Node *m = new_node(P, N_MEMBER);
                m->a = e;
                m->flags |= NF_OPTIONAL;
                if (!is_ident_name(P) && !is(P, TK_PRIVATE)) perr("Unexpected %s", tok_desc(P));
                m->str = TOK.str;
                next(P);
                m->line = e->line;
                m->col = e->col;
                e = m;
            }
        } else if (is(P, TK_LBRACK)) {
            next(P);
            Node *m = new_node(P, N_MEMBER);
            m->a = e;
            m->flags |= NF_COMPUTED;
            bool ni = P->no_in;
            P->no_in = false;
            m->b = parse_expr(P);
            P->no_in = ni;
            expect(P, TK_RBRACK, "]");
            m->line = e->line;
            m->col = e->col;
            e = m;
        } else if (is(P, TK_TEMPLATE)) {
            if (*in_chain) perr("Invalid tagged template on optional chain");
            e = parse_template(P, e);
        } else if (allow_call && is(P, TK_LPAREN)) {
            e->end = P->L.prev_end;
            Node *c = new_node(P, N_CALL);
            c->a = e;
            c->line = e->line;
            c->col = e->col;
            parse_arguments(P, &c->list);
            e = c;
        } else
            break;
    }
    return e;
}

static Node *parse_new(Parser *P) {
    Node *n = new_node(P, N_NEW);
    next(P); // new
    if (is(P, TK_DOT)) {
        next(P);
        if (!is_kw(P, KW_TARGET)) perr("Unexpected %s", tok_desc(P));
        next(P);
        n->type = N_NEWTARGET;
        return n;
    }
    Node *callee;
    if (is_kw(P, KW_NEW)) callee = parse_new(P);
    else callee = parse_primary(P);
    bool chain = false;
    callee = parse_member_rest(P, callee, false, &chain);
    n->a = callee;
    if (is(P, TK_LPAREN)) parse_arguments(P, &n->list);
    return n;
}

static Node *parse_lhs(Parser *P) {
    Node *e;
    if (is_kw(P, KW_NEW)) e = parse_new(P);
    else e = parse_primary(P);
    bool chain = false;
    e = parse_member_rest(P, e, true, &chain);
    if (chain) {
        Node *c = new_node(P, N_OPTCHAIN);
        c->a = e;
        c->line = e->line;
        c->col = e->col;
        e = c;
    }
    return e;
}

static Node *parse_postfix(Parser *P) {
    Node *e = parse_lhs(P);
    if ((is(P, TK_INC) || is(P, TK_DEC)) && !TOK.nl) {
        Node *u = new_node(P, N_UPDATE);
        u->op = TOK.type;
        u->line = e->line;
        u->col = e->col;
        if (e->type != N_IDENT && e->type != N_MEMBER) perr("Invalid left-hand side expression in postfix operation");
        u->a = e;
        next(P);
        return u;
    }
    return e;
}

static Node *parse_unary(Parser *P) {
    int t = TOK.type;
    if (t == TK_BANG || t == TK_TILDE || t == TK_PLUS || t == TK_MINUS ||
        (t == TK_NAME && !TOK.escaped && (TOK.kw == KW_TYPEOF || TOK.kw == KW_VOID || TOK.kw == KW_DELETE))) {
        Node *u = new_node(P, N_UNARY);
        u->op = t == TK_NAME ? -TOK.kw : t;
        next(P);
        u->a = parse_unary(P);
        if (is(P, TK_POW)) perr("Unary operator used immediately before exponentiation expression");
        return u;
    }
    if (t == TK_INC || t == TK_DEC) {
        Node *u = new_node(P, N_UPDATE);
        u->op = t;
        u->flags |= NF_PREFIX;
        next(P);
        u->a = parse_unary(P);
        if (u->a->type != N_IDENT && u->a->type != N_MEMBER) perr("Invalid left-hand side expression in prefix operation");
        return u;
    }
    if (t == TK_NAME && TOK.kw == KW_AWAIT && !TOK.escaped && (P->in_async || !P->in_function)) {
        Node *u = new_node(P, N_AWAIT);
        if (!P->in_function) P->top_await = true;
        next(P);
        u->a = parse_unary(P);
        return u;
    }
    return parse_postfix(P);
}

static int binary_prec(Parser *P, int *op) {
    int t = TOK.type;
    *op = t;
    switch (t) {
    case TK_NULLISH: return 1;
    case TK_OR: return 2;
    case TK_AND: return 3;
    case TK_PIPE: return 4;
    case TK_CARET: return 5;
    case TK_AMP: return 6;
    case TK_EQ: case TK_NE: case TK_SEQ: case TK_SNE: return 7;
    case TK_LT: case TK_GT: case TK_LE: case TK_GE: return 8;
    case TK_SHL: case TK_SAR: case TK_SHR: return 9;
    case TK_PLUS: case TK_MINUS: return 10;
    case TK_STAR: case TK_SLASH: case TK_PERCENT: return 11;
    case TK_POW: return 12;
    case TK_NAME:
        if (TOK.escaped) return 0;
        if (TOK.kw == KW_INSTANCEOF) {
            *op = -KW_INSTANCEOF;
            return 8;
        }
        if (TOK.kw == KW_IN && !P->no_in) {
            *op = -KW_IN;
            return 8;
        }
        return 0;
    }
    return 0;
}

static Node *parse_binary(Parser *P, int minprec) {
    Node *left = parse_unary(P);
    for (;;) {
        int op, prec = binary_prec(P, &op);
        if (!prec || prec < minprec) break;
        Node *n = new_node(P, op == TK_AND || op == TK_OR || op == TK_NULLISH ? N_LOGICAL : N_BINARY);
        n->op = op;
        n->line = TOK.line;
        n->col = TOK.col;
        next(P);
        // ** is right-associative
        Node *right = parse_binary(P, op == TK_POW ? prec : prec + 1);
        // "??" can't mix with && || without parentheses
        if (op == TK_NULLISH && right->type == N_LOGICAL && right->op != TK_NULLISH && !(right->flags & NF_PAREN))
            perr("Unexpected token '?\?'");
        if ((op == TK_AND || op == TK_OR) && left->type == N_LOGICAL && left->op == TK_NULLISH && !(left->flags & NF_PAREN))
            perr("Unexpected token");
        n->a = left;
        n->b = right;
        left = n;
    }
    return left;
}

static Node *parse_conditional(Parser *P) {
    Node *c = parse_binary(P, 1);
    if (!is(P, TK_QUESTION)) return c;
    Node *n = new_node(P, N_COND);
    n->line = c->line;
    n->col = c->col;
    next(P);
    n->a = c;
    bool ni = P->no_in;
    P->no_in = false;
    n->b = parse_assign(P);
    P->no_in = ni;
    expect(P, TK_COLON, ":");
    n->c = parse_assign(P);
    return n;
}

static Node *parse_yield(Parser *P) {
    Node *y = new_node(P, N_YIELD);
    next(P);
    if (is(P, TK_STAR) && !TOK.nl) {
        next(P);
        y->flags |= NF_DELEGATE;
        y->a = parse_assign(P);
        return y;
    }
    if (TOK.nl || is(P, TK_RPAREN) || is(P, TK_RBRACK) || is(P, TK_RBRACE) || is(P, TK_COMMA) || is(P, TK_SEMI) ||
        is(P, TK_COLON) || is(P, TK_EOF) || (is_kw(P, KW_IN)))
        return y;
    y->a = parse_assign(P);
    return y;
}

static Node *parse_assign(Parser *P) {
    if (is_kw(P, KW_YIELD) && P->in_generator && !TOK.escaped) return parse_yield(P);
    Node *left = parse_conditional(P);
    int t = TOK.type;
    if (t == TK_ASSIGN || (t >= TK_PLUS_ASSIGN && t <= TK_NULLISH_ASSIGN)) {
        Node *n = new_node(P, N_ASSIGN);
        n->op = t;
        n->line = left->line;
        n->col = left->col;
        if (t == TK_ASSIGN) left = to_pattern(P, left, false);
        else if (left->type != N_IDENT && left->type != N_MEMBER)
            perr("Invalid left-hand side in assignment");
        next(P);
        n->a = left;
        n->b = parse_assign(P);
        if (left->type == N_IDENT && n->b->type == N_FUNC && !n->b->fn->name) n->b->fn->name = left->str;
        if (left->type == N_IDENT && n->b->type == N_CLASS && !n->b->str) n->b->str2 = left->str;
        return n;
    }
    check_cover_init(P, left);
    return left;
}

static Node *parse_expr(Parser *P) {
    Node *e = parse_assign(P);
    if (!is(P, TK_COMMA)) return e;
    Node *s = new_node(P, N_SEQ);
    s->line = e->line;
    s->col = e->col;
    list_add(&s->list, e);
    while (accept(P, TK_COMMA)) list_add(&s->list, parse_assign(P));
    return s;
}

// --- functions and classes ---

static void parse_params(Parser *P, FuncInfo *fi) {
    expect(P, TK_LPAREN, "(");
    fi->simple_params = true;
    while (!is(P, TK_RPAREN)) {
        if (is(P, TK_ELLIPSIS)) {
            Node *r = new_node(P, N_REST);
            next(P);
            r->a = parse_binding_target(P);
            list_add(&fi->params, r);
            fi->simple_params = false;
            break;
        }
        Node *p = parse_binding_element(P);
        if (p->type != N_IDENT) fi->simple_params = false;
        list_add(&fi->params, p);
        if (!accept(P, TK_COMMA)) break;
    }
    expect(P, TK_RPAREN, ")");
}

static void parse_function_body(Parser *P, FuncInfo *fi) {
    expect(P, TK_LBRACE, "{");
    while (!is(P, TK_RBRACE)) {
        if (is(P, TK_EOF)) perr("Unexpected end of input");
        list_add(&fi->body, parse_statement(P));
    }
    fi->end = TOK.end;
    next(P);
}

static Node *parse_function(Parser *P, int flags, bool is_decl, bool is_method) {
    Node *f = new_node(P, is_decl ? N_FUNC_DECL : N_FUNC);
    FuncInfo *fi = new_info(P);
    f->fn = fi;
    fi->start = TOK.start;
    if (!is_method) {
        next(P); // function
        if (accept(P, TK_STAR)) flags |= FN_GENERATOR;
        if (is(P, TK_NAME) && !is(P, TK_LPAREN)) {
            // the name of a generator/async function expression follows the outer rules
            fi->name = binding_ident(P);
        } else if (is_decl)
            perr("Function statements require a function name");
    }
    fi->flags = flags;
    bool sg = P->in_generator, sa = P->in_async, sf = P->in_function, scf = P->in_class_field;
    int sl = P->in_loop, ss = P->in_switch;
    bool ni = P->no_in;
    P->in_generator = flags & FN_GENERATOR;
    P->in_async = flags & FN_ASYNC;
    P->in_function = true;
    P->in_class_field = false;
    P->in_loop = P->in_switch = 0;
    P->no_in = false;
    parse_params(P, fi);
    parse_function_body(P, fi);
    P->in_generator = sg;
    P->in_async = sa;
    P->in_function = sf;
    P->in_class_field = scf;
    P->in_loop = sl;
    P->in_switch = ss;
    P->no_in = ni;
    f->end = fi->end;
    return f;
}

static Node *parse_class(Parser *P, bool is_decl) {
    Node *c = new_node(P, is_decl ? N_CLASS_DECL : N_CLASS);
    uint32_t start = TOK.start;
    next(P); // class
    if (is_binding_ident(P) && !is_kw(P, KW_EXTENDS)) c->str = binding_ident(P);
    else if (is_decl)
        perr("Class statements require a class name");
    if (is_kw(P, KW_EXTENDS)) {
        next(P);
        c->a = parse_lhs(P);
    }
    expect(P, TK_LBRACE, "{");
    while (!is(P, TK_RBRACE)) {
        if (accept(P, TK_SEMI)) continue;
        Node *m = new_node(P, N_PROP);
        int fnflags = 0;
        bool is_get = false, is_set = false;
        if (is_kw(P, KW_STATIC)) {
            Token t = peek(P);
            if (t.type != TK_LPAREN && t.type != TK_ASSIGN && t.type != TK_SEMI && t.type != TK_RBRACE) {
                next(P);
                m->flags |= NF_STATIC;
                if (is(P, TK_LBRACE)) { // static block
                    m->op = PK_STATIC_BLOCK;
                    Node *f = new_node(P, N_FUNC);
                    FuncInfo *fi = new_info(P);
                    f->fn = fi;
                    fi->flags = FN_METHOD;
                    fi->start = TOK.start;
                    bool sf = P->in_function, sg = P->in_generator, sa = P->in_async;
                    P->in_function = true;
                    P->in_generator = P->in_async = false;
                    parse_function_body(P, fi);
                    P->in_function = sf;
                    P->in_generator = sg;
                    P->in_async = sa;
                    m->b = f;
                    list_add(&c->list, m);
                    continue;
                }
            }
        }
        if (is_kw(P, KW_ASYNC)) {
            Token t = peek(P);
            if (!t.nl && t.type != TK_LPAREN && t.type != TK_ASSIGN && t.type != TK_SEMI && t.type != TK_RBRACE) {
                next(P);
                fnflags |= FN_ASYNC;
            }
        }
        if (accept(P, TK_STAR)) fnflags |= FN_GENERATOR;
        if (!fnflags && (is_kw(P, KW_GET) || is_kw(P, KW_SET))) {
            Token t = peek(P);
            if (t.type != TK_LPAREN && t.type != TK_ASSIGN && t.type != TK_SEMI && t.type != TK_RBRACE) {
                is_get = TOK.kw == KW_GET;
                is_set = !is_get;
                next(P);
            }
        }
        m->a = parse_property_key(P, m);
        if (is(P, TK_LPAREN)) {
            bool ctor = !(m->flags & (NF_STATIC | NF_COMPUTED)) && key_is(m->a, "constructor");
            if (ctor) {
                if (fnflags || is_get || is_set) perr("Class constructor may not be special method");
                Node *f = parse_function(P, FN_METHOD | FN_CTOR | FN_CLASS | (c->a ? FN_DERIVED : 0), false, true);
                f->fn->is_class_ctor = true;
                f->fn->klass = c;
                c->c = f;
                continue;
            }
            m->op = is_get ? PK_GET : is_set ? PK_SET : PK_METHOD;
            m->b = parse_function(P, FN_METHOD | fnflags | (is_get ? FN_GETTER : 0), false, true);
            if (m->a->type == N_STR) m->b->fn->name = m->a->str;
        } else {
            if (fnflags || is_get || is_set) perr("Unexpected %s", tok_desc(P));
            m->op = PK_FIELD;
            if (accept(P, TK_ASSIGN)) {
                bool sf = P->in_function, scf = P->in_class_field, sg = P->in_generator, sa = P->in_async;
                P->in_function = true;
                P->in_class_field = true;
                P->in_generator = P->in_async = false;
                m->b = parse_assign(P);
                P->in_function = sf;
                P->in_class_field = scf;
                P->in_generator = sg;
                P->in_async = sa;
                if (m->b->type == N_FUNC && !m->b->fn->name && m->a->type == N_STR) m->b->fn->name = m->a->str;
            }
            semicolon(P);
        }
        list_add(&c->list, m);
    }
    c->end = TOK.end;
    next(P);
    c->start = start;
    return c;
}

// --- statements ---

static Node *parse_var(Parser *P, int kind, bool in_for) {
    Node *v = new_node(P, N_VAR);
    v->op = kind;
    next(P); // var/let/const
    for (;;) {
        Node *d = new_node(P, N_DECL);
        d->a = parse_binding_target(P);
        if (accept(P, TK_ASSIGN)) {
            d->b = parse_assign(P);
            if (d->a->type == N_IDENT && d->b->type == N_FUNC && !d->b->fn->name) d->b->fn->name = d->a->str;
            if (d->a->type == N_IDENT && d->b->type == N_CLASS && !d->b->str) d->b->str2 = d->a->str;
        } else if (!in_for && (kind == D_CONST || d->a->type != N_IDENT))
            perr(kind == D_CONST ? "Missing initializer in const declaration" : "Missing initializer in destructuring declaration");
        list_add(&v->list, d);
        if (!accept(P, TK_COMMA)) break;
    }
    return v;
}

static bool is_let_decl(Parser *P) {
    if (!is_kw(P, KW_LET) || TOK.escaped) return false;
    Token t = peek(P);
    return t.type == TK_LBRACK || t.type == TK_LBRACE || (t.type == TK_NAME && (t.kw == KW_NONE || t.kw >= KW_CONTEXTUAL || t.escaped));
}

static Node *parse_block(Parser *P) {
    Node *b = new_node(P, N_BLOCK);
    expect(P, TK_LBRACE, "{");
    while (!is(P, TK_RBRACE)) {
        if (is(P, TK_EOF)) perr("Unexpected end of input");
        list_add(&b->list, parse_statement(P));
    }
    next(P);
    return b;
}

static Node *parse_for(Parser *P) {
    Node *f = new_node(P, N_FOR);
    next(P);
    bool is_await = false;
    if (is_kw(P, KW_AWAIT)) {
        if (!P->in_async && P->in_function) perr("for await is only valid in async functions");
        if (!P->in_function) P->top_await = true;
        next(P);
        is_await = true;
    }
    expect(P, TK_LPAREN, "(");
    Node *init = NULL;
    P->no_in = true;
    if (is(P, TK_SEMI)) {
    } else if (is_kw(P, KW_VAR)) init = parse_var(P, D_VAR, true);
    else if (is_kw(P, KW_CONST)) init = parse_var(P, D_CONST, true);
    else if (is_let_decl(P)) init = parse_var(P, D_LET, true);
    else init = parse_expr(P);
    P->no_in = false;
    if (init && (is_kw(P, KW_OF) || is_kw(P, KW_IN))) {
        bool of = is_kw(P, KW_OF);
        if (init->type == N_VAR) {
            if (init->list.n != 1) perr("Invalid left-hand side in for-%s loop", of ? "of" : "in");
            if (init->list.items[0]->b && (of || init->op != D_VAR))
                perr("for-%s loop variable declaration may not have an initializer.", of ? "of" : "in");
        } else
            init = to_pattern(P, init, false);
        f->type = of ? N_FOROF : N_FORIN;
        if (is_await) f->flags |= NF_AWAIT;
        next(P);
        f->a = init;
        f->b = of ? parse_assign(P) : parse_expr(P);
        expect(P, TK_RPAREN, ")");
    } else {
        if (is_await) perr("Unexpected %s", tok_desc(P));
        if (init && init->type == N_VAR)
            for (uint32_t i = 0; i < init->list.n; i++) {
                Node *d = init->list.items[i];
                if (!d->b && (init->op == D_CONST || d->a->type != N_IDENT))
                    lex_error_at(&P->L, d->line, d->col, "Missing initializer in declaration");
            }
        if (init && init->type != N_VAR) check_cover_init(P, init);
        f->a = init;
        expect(P, TK_SEMI, ";");
        if (!is(P, TK_SEMI)) f->b = parse_expr(P);
        expect(P, TK_SEMI, ";");
        if (!is(P, TK_RPAREN)) f->c = parse_expr(P);
        expect(P, TK_RPAREN, ")");
    }
    P->in_loop++;
    f->d = parse_statement(P);
    P->in_loop--;
    return f;
}

static Node *parse_statement(Parser *P) {
    Node *n;
    switch (TOK.type) {
    case TK_LBRACE:
        return parse_block(P);
    case TK_SEMI:
        n = new_node(P, N_EMPTY);
        next(P);
        return n;
    case TK_NAME:
        if (TOK.escaped) break;
        switch (TOK.kw) {
        case KW_VAR:
            n = parse_var(P, D_VAR, false);
            semicolon(P);
            return n;
        case KW_CONST:
            n = parse_var(P, D_CONST, false);
            semicolon(P);
            return n;
        case KW_LET:
            if (!is_let_decl(P)) break;
            n = parse_var(P, D_LET, false);
            semicolon(P);
            return n;
        case KW_FUNCTION:
            return parse_function(P, 0, true, false);
        case KW_ASYNC: {
            Token t = peek(P);
            if (t.type == TK_NAME && t.kw == KW_FUNCTION && !t.nl) {
                uint32_t st = TOK.start;
                next(P);
                n = parse_function(P, FN_ASYNC, true, false);
                n->fn->start = st;
                return n;
            }
            break;
        }
        case KW_CLASS:
            return parse_class(P, true);
        case KW_IF:
            n = new_node(P, N_IF);
            next(P);
            expect(P, TK_LPAREN, "(");
            n->a = parse_expr(P);
            expect(P, TK_RPAREN, ")");
            n->b = parse_statement(P);
            if (is_kw(P, KW_ELSE)) {
                next(P);
                n->c = parse_statement(P);
            }
            return n;
        case KW_FOR:
            return parse_for(P);
        case KW_WHILE:
            n = new_node(P, N_WHILE);
            next(P);
            expect(P, TK_LPAREN, "(");
            n->a = parse_expr(P);
            expect(P, TK_RPAREN, ")");
            P->in_loop++;
            n->b = parse_statement(P);
            P->in_loop--;
            return n;
        case KW_DO:
            n = new_node(P, N_DOWHILE);
            next(P);
            P->in_loop++;
            n->b = parse_statement(P);
            P->in_loop--;
            if (!is_kw(P, KW_WHILE)) perr("Unexpected %s", tok_desc(P));
            next(P);
            expect(P, TK_LPAREN, "(");
            n->a = parse_expr(P);
            expect(P, TK_RPAREN, ")");
            accept(P, TK_SEMI);
            return n;
        case KW_RETURN:
            if (!P->in_function) perr("Illegal return statement");
            n = new_node(P, N_RETURN);
            next(P);
            if (!is(P, TK_SEMI) && !is(P, TK_RBRACE) && !is(P, TK_EOF) && !TOK.nl) n->a = parse_expr(P);
            semicolon(P);
            return n;
        case KW_BREAK:
        case KW_CONTINUE: {
            bool brk = TOK.kw == KW_BREAK;
            n = new_node(P, brk ? N_BREAK : N_CONTINUE);
            next(P);
            if (is(P, TK_NAME) && !TOK.nl && is_binding_ident(P)) {
                n->str = TOK.str;
                next(P);
            } else if (brk ? !P->in_loop && !P->in_switch : !P->in_loop)
                lex_error_at(&P->L, n->line, n->col, brk ? "Illegal break statement" : "Illegal continue statement: no surrounding iteration statement");
            semicolon(P);
            return n;
        }
        case KW_THROW:
            n = new_node(P, N_THROW);
            next(P);
            if (TOK.nl) perr("Illegal newline after throw");
            n->a = parse_expr(P);
            semicolon(P);
            return n;
        case KW_TRY:
            n = new_node(P, N_TRY);
            next(P);
            n->a = parse_block(P);
            if (is_kw(P, KW_CATCH)) {
                next(P);
                if (accept(P, TK_LPAREN)) {
                    n->b = parse_binding_target(P);
                    expect(P, TK_RPAREN, ")");
                }
                n->c = parse_block(P);
            }
            if (is_kw(P, KW_FINALLY)) {
                next(P);
                n->d = parse_block(P);
            }
            if (!n->c && !n->d) perr("Missing catch or finally after try");
            return n;
        case KW_SWITCH:
            n = new_node(P, N_SWITCH);
            next(P);
            expect(P, TK_LPAREN, "(");
            n->a = parse_expr(P);
            expect(P, TK_RPAREN, ")");
            expect(P, TK_LBRACE, "{");
            P->in_switch++;
            {
                bool seen_default = false;
                while (!is(P, TK_RBRACE)) {
                    Node *c = new_node(P, N_CASE);
                    if (is_kw(P, KW_CASE)) {
                        next(P);
                        c->a = parse_expr(P);
                    } else if (is_kw(P, KW_DEFAULT)) {
                        if (seen_default) perr("More than one default clause in switch statement");
                        seen_default = true;
                        next(P);
                    } else
                        perr("Unexpected %s", tok_desc(P));
                    expect(P, TK_COLON, ":");
                    while (!is(P, TK_RBRACE) && !is_kw(P, KW_CASE) && !is_kw(P, KW_DEFAULT)) {
                        if (is(P, TK_EOF)) perr("Unexpected end of input");
                        list_add(&c->list, parse_statement(P));
                    }
                    list_add(&n->list, c);
                }
            }
            P->in_switch--;
            next(P);
            return n;
        case KW_DEBUGGER:
            n = new_node(P, N_DEBUGGER);
            next(P);
            semicolon(P);
            return n;
        case KW_IMPORT: {
            Token t = peek(P);
            if (t.type == TK_LPAREN) break;
            perr("Cannot use import statement outside a module");
        }
        case KW_EXPORT:
            perr("Unexpected token 'export'");
        case KW_WITH:
            perr("with statements are not supported");
        default:
            break;
        }
        // label?
        if (is_binding_ident(P)) {
            Token t = peek(P);
            if (t.type == TK_COLON) {
                n = new_node(P, N_LABEL);
                n->str = TOK.str;
                next(P);
                next(P);
                if (is_kw(P, KW_FUNCTION)) n->a = parse_function(P, 0, true, false);
                else {
                    bool loop = is_kw(P, KW_FOR) || is_kw(P, KW_WHILE) || is_kw(P, KW_DO);
                    if (!loop) P->in_switch++; // a labelled block can be broken out of
                    n->a = parse_statement(P);
                    if (!loop) P->in_switch--;
                }
                return n;
            }
        }
        break;
    }
    n = new_node(P, N_EXPR);
    n->a = parse_expr(P);
    semicolon(P);
    return n;
}

static Node *parse_program(Parser *P, FuncInfo **out) {
    Node *prog = new_node(P, N_PROGRAM);
    FuncInfo *fi = new_info(P);
    prog->fn = fi;
    fi->simple_params = true;
    next(P);
    while (!is(P, TK_EOF)) list_add(&fi->body, parse_statement(P));
    fi->end = P->L.len;
    *out = fi;
    return prog;
}
