// The parser: tokens to a syntax tree.
#include "php.h"

typedef struct Parser {
    Token *t;
    int pos, n;
    const char *file;
    char err[300];
    jmp_buf jb;
    Arr *aliases; // use Foo\Bar as Baz: lowercase alias -> name
    Arr *alias_full; // lowercase alias -> the whole name (for Baz::class)
    int anon_classes;
    NodeVec *decls; // hoisted function and class declarations
    int closures;
    Str *ns; // the current namespace (names are otherwise stripped of it)
} Parser;

static Node *parse_expr(Parser *P);
static Node *parse_expr_prec(Parser *P, int prec);
static Node *parse_stmt(Parser *P);
static Node *parse_block_or_stmt(Parser *P);
static FuncDecl *parse_func_rest(Parser *P, Str *name, int flags, bool closure);
static ClassDecl *parse_class_body(Parser *P, Str *name, int flags);

__attribute__((noreturn)) static void perr(Parser *P, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char msg[200];
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    snprintf(P->err, sizeof(P->err), "\nParse error: %s in %s on line %d", msg, P->file,
             P->t[P->pos < P->n ? P->pos : P->n - 1].line);
    longjmp(P->jb, 1);
}

static Token *cur(Parser *P) { return &P->t[P->pos]; }
static Token *peek(Parser *P, int k) {
    int i = P->pos + k;
    return &P->t[i < P->n ? i : P->n - 1];
}
static int ct(Parser *P) { return P->t[P->pos].t; }
static void adv(Parser *P) {
    if (P->pos < P->n - 1) P->pos++;
}

static bool is_kw(Token *t, const char *kw) { return t->t == TK_IDENT && !strcasecmp(t->s->data, kw); }
static bool at_kw(Parser *P, const char *kw) { return is_kw(cur(P), kw); }

static const char *tok_desc(Token *t) {
    static char b[64];
    switch (t->t) {
    case TK_EOF: return "end of file";
    case TK_VAR: snprintf(b, sizeof(b), "variable \"$%.40s\"", t->s->data); return b;
    case TK_IDENT: snprintf(b, sizeof(b), "identifier \"%.40s\"", t->s->data); return b;
    case TK_STR:
    case TK_TMPL: return "string content";
    case TK_INT: return "integer";
    case TK_FLOAT: return "floating-point number";
    default:
        if (t->t < 256) {
            snprintf(b, sizeof(b), "token \"%c\"", t->t);
            return b;
        }
        return "token";
    }
}

static void expect(Parser *P, int t) {
    if (ct(P) != t) {
        if (t < 256) perr(P, "syntax error, unexpected %s, expecting \"%c\"", tok_desc(cur(P)), t);
        perr(P, "syntax error, unexpected %s", tok_desc(cur(P)));
    }
    adv(P);
}

static bool accept(Parser *P, int t) {
    if (ct(P) == t) {
        adv(P);
        return true;
    }
    return false;
}

static void expect_kw(Parser *P, const char *kw) {
    if (!at_kw(P, kw)) perr(P, "syntax error, unexpected %s, expecting \"%s\"", tok_desc(cur(P)), kw);
    adv(P);
}

static void end_stmt(Parser *P) {
    if (ct(P) == ';') {
        adv(P);
        return;
    }
    if (ct(P) == TK_CLOSE || ct(P) == TK_EOF) return; // ?> ends a statement
    perr(P, "syntax error, unexpected %s, expecting \";\"", tok_desc(cur(P)));
}

static Node *node(Parser *P, int kind) {
    Node *n = xcalloc(1, sizeof(Node));
    n->kind = kind;
    n->line = cur(P)->line;
    return n;
}

static Node *node_at(int kind, int line) {
    Node *n = xcalloc(1, sizeof(Node));
    n->kind = kind;
    n->line = line;
    return n;
}

void nv_push(NodeVec *v, Node *n) {
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 4;
        v->v = xrealloc(v->v, sizeof(Node *) * v->cap);
    }
    v->v[v->n++] = n;
}

static Node *lit(Value v, int line) {
    Node *n = node_at(N_LIT, line);
    n->val = v;
    return n;
}

// The fully qualified name PHP gives Name::class.
static Str *qualified_name(Parser *P, Str *raw) {
    if (raw->data[0] == '\\') return str_c(raw->data + 1);
    if (!strchr(raw->data, '\\') && P->alias_full) {
        Str *l = str_lower(raw);
        Value *a = arr_get_str(P->alias_full, l);
        decref(v_str(l));
        if (a) return (a->s->rc++, a->s);
    }
    if (P->ns) return str_fmt("%s\\%s", P->ns->data, raw->data);
    raw->rc++;
    return raw;
}

// Strips a namespace: \Foo\Bar -> Bar, and resolves `use` aliases.
static Str *resolve_name(Parser *P, Str *s) {
    const char *slash = strrchr(s->data, '\\');
    Str *r = slash ? str_c(slash + 1) : (s->rc++, s);
    if (P->aliases && !slash) {
        Str *l = str_lower(r);
        Value *a = arr_get_str(P->aliases, l);
        decref(v_str(l));
        if (a) {
            decref(v_str(r));
            a->s->rc++;
            return a->s;
        }
    }
    return r;
}


static Str *ident(Parser *P) {
    if (ct(P) != TK_IDENT) perr(P, "syntax error, unexpected %s, expecting identifier", tok_desc(cur(P)));
    Str *s = cur(P)->s;
    s->rc++;
    adv(P);
    return s;
}

// Names after -> and :: may be keywords.
static Str *member_name(Parser *P) { return ident(P); }

// --- types (parsed and ignored) -----------------------------------------------------------------


// skips a type; true if it is float or ?float (ints are converted to it)
static bool skip_type(Parser *P) {
    accept(P, '?');
    bool is_float = ct(P) == TK_IDENT && !strcasecmp(cur(P)->s->data, "float");
    int parts = 0;
    for (;;) {
        parts++;
        if (accept(P, '(')) {
            skip_type(P);
            expect(P, ')');
        } else if (ct(P) == TK_IDENT) adv(P);
        else perr(P, "syntax error, unexpected %s, expecting type", tok_desc(cur(P)));
        if (ct(P) == '|' || (ct(P) == '&' && peek(P, 1)->t != TK_VAR && peek(P, 1)->t != TK_ELLIPSIS &&
                             !(peek(P, 1)->t == '&'))) {
            adv(P);
            continue;
        }
        break;
    }
    return is_float && parts == 1;
}

static void skip_attributes(Parser *P) {
    while (ct(P) == TK_ATTR) {
        adv(P);
        int depth = 1;
        while (depth && ct(P) != TK_EOF) {
            if (ct(P) == '[' || ct(P) == TK_ATTR) depth++;
            else if (ct(P) == ']') depth--;
            adv(P);
        }
    }
}

// --- string interpolation -----------------------------------------------------------------------

extern bool lex_all(Lexer *L);
void unescape_dq(Buf *b, const char *s, size_t n, char quote);

static Node *parse_sub_expr(Parser *P, const char *src, size_t n, int line) {
    Lexer L = {0};
    L.src = src;
    L.n = n;
    L.line = line;
    L.in_php = true;
    if (!lex_all(&L)) {
        snprintf(P->err, sizeof(P->err), "\nParse error: %s in %s on line %d", L.err, P->file, line);
        longjmp(P->jb, 1);
    }
    Parser S = *P;
    S.t = L.toks;
    S.n = L.ntoks;
    S.pos = 0;
    if (setjmp(S.jb)) {
        memcpy(P->err, S.err, sizeof(P->err));
        longjmp(P->jb, 1);
    }
    Node *e = parse_expr(&S);
    if (S.t[S.pos].t != TK_EOF) {
        snprintf(P->err, sizeof(P->err), "\nParse error: syntax error in string interpolation in %s on line %d",
                 P->file, line);
        longjmp(P->jb, 1);
    }
    P->closures = S.closures;
    P->anon_classes = S.anon_classes;
    return e;
}

static void add_lit_part(Node *tmpl, Buf *lit_buf, char quote, int line) {
    if (!lit_buf->len) return;
    Buf b = {0};
    unescape_dq(&b, lit_buf->s, lit_buf->len, quote);
    lit_buf->len = 0;
    nv_push(&tmpl->k, lit(v_str(buf_str(&b)), line));
}

static Node *parse_template(Parser *P, Str *raw, char quote, int line) {
    Node *t = node_at(N_INTERP, line);
    const char *s = raw->data;
    size_t n = raw->len;
    Buf lb = {0};
    for (size_t i = 0; i < n;) {
        char c = s[i];
        if (c == '\\' && i + 1 < n) {
            buf_put(&lb, s + i, 2);
            i += 2;
            continue;
        }
        if (c == '{' && i + 1 < n && s[i + 1] == '$') {
            // {$expr}: find the matching brace
            size_t j = i + 1;
            int depth = 1;
            while (j < n && depth) {
                if (s[j] == '{') depth++;
                else if (s[j] == '}') {
                    if (--depth == 0) break;
                } else if (s[j] == '\'' || s[j] == '"') {
                    char q = s[j++];
                    while (j < n && s[j] != q) {
                        if (s[j] == '\\') j++;
                        j++;
                    }
                }
                j++;
            }
            add_lit_part(t, &lb, quote, line);
            nv_push(&t->k, parse_sub_expr(P, s + i + 1, j - i - 1, line));
            i = j + 1;
            continue;
        }
        if (c == '$' && i + 1 < n && s[i + 1] == '{') {
            // ${name} or ${expr}
            size_t j = i + 2;
            while (j < n && s[j] != '}') j++;
            add_lit_part(t, &lb, quote, line);
            Node *v = node_at(N_VAR, line);
            v->s = str_new(s + i + 2, j - i - 2);
            nv_push(&t->k, v);
            i = j + 1;
            continue;
        }
        if (c == '$' && i + 1 < n && (isalpha((uint8_t)s[i + 1]) || s[i + 1] == '_' || (uint8_t)s[i + 1] >= 0x80)) {
            size_t j = i + 1;
            while (j < n && (isalnum((uint8_t)s[j]) || s[j] == '_' || (uint8_t)s[j] >= 0x80)) j++;
            add_lit_part(t, &lb, quote, line);
            Node *v = node_at(N_VAR, line);
            v->s = str_new(s + i + 1, j - i - 1);
            if (j < n && s[j] == '[') {
                // $a[key], $a[0], $a[-1], $a[$k]
                size_t k = j + 1;
                Node *key = NULL;
                if (k < n && s[k] == '$') {
                    size_t e = k + 1;
                    while (e < n && (isalnum((uint8_t)s[e]) || s[e] == '_')) e++;
                    key = node_at(N_VAR, line);
                    key->s = str_new(s + k + 1, e - k - 1);
                    k = e;
                } else {
                    size_t e = k;
                    if (e < n && s[e] == '-') e++;
                    bool digits = e < n && isdigit((uint8_t)s[e]);
                    while (e < n && s[e] != ']') e++;
                    Str *ks = str_new(s + k, e - k);
                    if (digits) {
                        Value kv;
                        key_normalize(v_str(ks), &kv);
                        if (kv.t == T_INT) decref(v_str(ks));
                        key = lit(kv, line);
                    } else
                        key = lit(v_str(ks), line);
                    k = e;
                }
                if (k < n && s[k] == ']') {
                    Node *d = node_at(N_DIM, line);
                    d->a = v;
                    d->b = key;
                    v = d;
                    j = k + 1;
                }
            } else if (j + 2 < n && s[j] == '-' && s[j + 1] == '>' && (isalpha((uint8_t)s[j + 2]) || s[j + 2] == '_')) {
                size_t e = j + 2;
                while (e < n && (isalnum((uint8_t)s[e]) || s[e] == '_')) e++;
                Node *p = node_at(N_PROP, line);
                p->a = v;
                p->s = str_new(s + j + 2, e - j - 2);
                v = p;
                j = e;
            } else if (j + 3 < n && s[j] == '?' && s[j + 1] == '-' && s[j + 2] == '>') {
                size_t e = j + 3;
                while (e < n && (isalnum((uint8_t)s[e]) || s[e] == '_')) e++;
                Node *p = node_at(N_PROP, line);
                p->a = v;
                p->flags = 1;
                p->s = str_new(s + j + 3, e - j - 3);
                v = p;
                j = e;
            }
            nv_push(&t->k, v);
            i = j;
            continue;
        }
        buf_putc(&lb, c);
        i++;
    }
    add_lit_part(t, &lb, quote, line);
    free(lb.s);
    return t;
}

// --- expressions --------------------------------------------------------------------------------

static Node *parse_args(Parser *P, Node *call) {
    expect(P, '(');
    if (ct(P) == TK_ELLIPSIS && peek(P, 1)->t == ')') {
        // first-class callable syntax: f(...)
        adv(P);
        adv(P);
        call->flags |= 0x100;
        return call;
    }
    while (ct(P) != ')') {
        if (ct(P) == TK_ELLIPSIS) {
            Node *s = node(P, N_SPREAD);
            adv(P);
            s->a = parse_expr(P);
            nv_push(&call->k, s);
        } else if (ct(P) == TK_IDENT && peek(P, 1)->t == ':' && peek(P, 2)->t != ':') {
            Node *na = node(P, N_NAMED);
            na->s = ident(P);
            adv(P);
            na->a = parse_expr(P);
            nv_push(&call->k, na);
        } else
            nv_push(&call->k, parse_expr(P));
        if (!accept(P, ',')) break;
    }
    expect(P, ')');
    return call;
}


static Node *parse_array_lit(Parser *P, int close) {
    Node *a = node(P, N_ARRAY);
    while (ct(P) != close) {
        if (ct(P) == ',') { // list() holes: [, $b] = ...
            adv(P);
            nv_push(&a->k, NULL);
            continue;
        }
        Node *it = node(P, N_ITEM);
        if (ct(P) == TK_ELLIPSIS) {
            adv(P);
            it->flags = 2;
            it->b = parse_expr(P);
        } else if (ct(P) == '&') {
            adv(P);
            it->flags = 1;
            it->b = parse_expr(P);
        } else {
            Node *e = parse_expr(P);
            if (accept(P, TK_DARROW)) {
                it->a = e;
                if (accept(P, '&')) it->flags = 1;
                it->b = parse_expr(P);
            } else
                it->b = e;
        }
        nv_push(&a->k, it);
        if (!accept(P, ',')) break;
    }
    expect(P, close);
    return a;
}

static Node *class_ref(Parser *P) {
    // after `new` or before `::`: a name, static, or a variable expression
    if (ct(P) == TK_IDENT) {
        Node *n = node(P, N_NAME);
        Str *s = ident(P);
        n->s = resolve_name(P, s);
        decref(v_str(s));
        return n;
    }
    if (ct(P) == TK_VAR) {
        Node *v = node(P, N_VAR);
        v->s = cur(P)->s;
        v->s->rc++;
        adv(P);
        // $this->cls, $a['x'] are allowed after new
        for (;;) {
            if (ct(P) == TK_ARROW) {
                adv(P);
                Node *p = node(P, N_PROP);
                p->a = v;
                p->s = member_name(P);
                v = p;
            } else if (ct(P) == '[') {
                adv(P);
                Node *d = node(P, N_DIM);
                d->a = v;
                d->b = parse_expr(P);
                expect(P, ']');
                v = d;
            } else if (ct(P) == TK_DCOLON && peek(P, 1)->t == TK_VAR) {
                adv(P);
                Node *sp = node(P, N_SPROP);
                sp->a = v;
                sp->s = cur(P)->s;
                sp->s->rc++;
                adv(P);
                v = sp;
            } else
                break;
        }
        return v;
    }
    if (ct(P) == '(') {
        adv(P);
        Node *e = parse_expr(P);
        expect(P, ')');
        return e;
    }
    perr(P, "syntax error, unexpected %s", tok_desc(cur(P)));
}

static Node *parse_new(Parser *P) {
    Node *n = node(P, N_NEW);
    adv(P); // new
    skip_attributes(P);
    if (at_kw(P, "class")) {
        // anonymous class
        adv(P);
        Node *args = node(P, N_NEW);
        if (ct(P) == '(') parse_args(P, args);
        char nm[48];
        snprintf(nm, sizeof(nm), "class@anonymous#%d", ++P->anon_classes);
        ClassDecl *cd = parse_class_body(P, str_c(nm), 0);
        Node *decl = node(P, N_CLASSDECL);
        decl->cls = cd;
        nv_push(P->decls, decl);
        Node *name = node(P, N_NAME);
        name->s = str_c(nm);
        n->a = name;
        n->k = args->k;
        return n;
    }
    n->a = class_ref(P);
    if (ct(P) == '(') parse_args(P, n);
    return n;
}

static Node *parse_closure(Parser *P, bool is_static) {
    int line = cur(P)->line;
    bool arrow = at_kw(P, "fn");
    adv(P);
    Node *n = node_at(N_CLOSURE, line);
    char nm[32];
    snprintf(nm, sizeof(nm), "{closure}");
    FuncDecl *fd = parse_func_rest(P, str_c(nm), (is_static ? F_STATIC : 0) | F_CLOSURE | (arrow ? F_ARROW : 0), true);
    n->fn = fd;
    return n;
}

static Node *parse_match(Parser *P) {
    Node *m = node(P, N_MATCH);
    adv(P);
    expect(P, '(');
    m->a = parse_expr(P);
    expect(P, ')');
    expect(P, '{');
    while (ct(P) != '}') {
        Node *arm = node(P, N_ARM);
        if (at_kw(P, "default") && (peek(P, 1)->t == TK_DARROW || peek(P, 1)->t == ',')) {
            adv(P);
            accept(P, ',');
            arm->flags = 1;
        } else {
            for (;;) {
                nv_push(&arm->k, parse_expr(P));
                if (!accept(P, ',')) break;
                if (ct(P) == TK_DARROW) break;
            }
        }
        expect(P, TK_DARROW);
        arm->b = parse_expr(P);
        nv_push(&m->k, arm);
        if (!accept(P, ',')) break;
    }
    expect(P, '}');
    return m;
}

static int magic_const(Str *s) {
    static const char *names[] = {"__LINE__", "__FILE__", "__DIR__", "__FUNCTION__", "__CLASS__", "__METHOD__",
                                  "__NAMESPACE__", "__TRAIT__", NULL};
    for (int i = 0; names[i]; i++)
        if (!strcasecmp(s->data, names[i])) return i + 1;
    return 0;
}

static Node *parse_primary(Parser *P) {
    Token *t = cur(P);
    int line = t->line;
    switch (t->t) {
    case TK_VAR: {
        Node *n = node(P, N_VAR);
        n->s = t->s;
        t->s->rc++;
        adv(P);
        return n;
    }
    case '$': {
        // $$name or ${expr}
        adv(P);
        Node *n = node_at(N_VARVAR, line);
        if (accept(P, '{')) {
            n->a = parse_expr(P);
            expect(P, '}');
        } else
            n->a = parse_primary(P);
        return n;
    }
    case TK_INT: adv(P); return lit(v_int(t->i), line);
    case TK_FLOAT: adv(P); return lit(v_float(t->d), line);
    case TK_STR: {
        adv(P);
        t->s->rc++;
        Node *n = lit(v_str(t->s), line);
        if (t->op == '`') {
            Node *c = node_at(N_CALL, line);
            Node *nm = node_at(N_NAME, line);
            nm->s = str_c("shell_exec");
            c->a = nm;
            nv_push(&c->k, n);
            return c;
        }
        return n;
    }
    case TK_TMPL: {
        adv(P);
        return parse_template(P, t->s, t->op == 'h' ? 'h' : '"', line);
    }
    case '[': {
        adv(P);
        return parse_array_lit(P, ']');
    }
    case '(': {
        adv(P);
        Node *e = parse_expr(P);
        expect(P, ')');
        return e;
    }
    case '&':
        perr(P, "syntax error, unexpected token \"&\"");
    case TK_ATTR:
        skip_attributes(P);
        return parse_primary(P);
    case TK_IDENT: break;
    default: perr(P, "syntax error, unexpected %s", tok_desc(t));
    }
    // identifiers: keywords, constants, function names, class names
    const char *s = t->s->data;
    if (!strcasecmp(s, "true")) { adv(P); return lit(v_bool(true), line); }
    if (!strcasecmp(s, "false")) { adv(P); return lit(v_bool(false), line); }
    if (!strcasecmp(s, "null")) { adv(P); return lit(v_null(), line); }
    if (!strcasecmp(s, "array") && peek(P, 1)->t == '(') {
        adv(P);
        adv(P);
        return parse_array_lit(P, ')');
    }
    if (!strcasecmp(s, "list") && peek(P, 1)->t == '(') {
        adv(P);
        adv(P);
        Node *a = parse_array_lit(P, ')');
        return a;
    }
    if (!strcasecmp(s, "isset") && peek(P, 1)->t == '(') {
        Node *n = node(P, N_ISSET);
        adv(P);
        adv(P);
        while (ct(P) != ')') {
            nv_push(&n->k, parse_expr(P));
            if (!accept(P, ',')) break;
        }
        expect(P, ')');
        return n;
    }
    if (!strcasecmp(s, "empty") && peek(P, 1)->t == '(') {
        Node *n = node(P, N_EMPTY);
        adv(P);
        adv(P);
        n->a = parse_expr(P);
        expect(P, ')');
        return n;
    }
    if (!strcasecmp(s, "exit") || !strcasecmp(s, "die")) {
        Node *n = node(P, N_EXIT);
        adv(P);
        if (accept(P, '(')) {
            if (ct(P) != ')') n->a = parse_expr(P);
            expect(P, ')');
        }
        return n;
    }
    if (!strcasecmp(s, "function") || !strcasecmp(s, "fn")) return parse_closure(P, false);
    if (!strcasecmp(s, "static") && (is_kw(peek(P, 1), "function") || is_kw(peek(P, 1), "fn"))) {
        adv(P);
        return parse_closure(P, true);
    }
    if (!strcasecmp(s, "new")) return parse_new(P);
    if (!strcasecmp(s, "match") && peek(P, 1)->t == '(') {
        // match (...) { : a match expression unless it is a call
        int depth = 0, i = 1;
        for (;; i++) {
            int tt = peek(P, i)->t;
            if (tt == '(') depth++;
            else if (tt == ')' && --depth == 0) break;
            else if (tt == TK_EOF) break;
        }
        if (peek(P, i + 1)->t == '{') return parse_match(P);
    }
    int mc = magic_const(t->s);
    if (mc == 7) {
        Node *n = node(P, N_LIT);
        n->val = v_str(P->ns ? (P->ns->rc++, P->ns) : str_c(""));
        adv(P);
        return n;
    }
    if (mc) {
        Node *n = node(P, N_MAGIC);
        n->op = mc;
        adv(P);
        return n;
    }
    // a name: function call, constant, or class
    Node *n = node(P, N_NAME);
    Str *raw = ident(P);
    n->s = resolve_name(P, raw);
    if (ct(P) == TK_DCOLON) n->val = v_str(qualified_name(P, raw));
    decref(v_str(raw));
    if (ct(P) == '(') {
        Node *c = node_at(N_CALL, line);
        c->a = n;
        return parse_args(P, c);
    }
    if (ct(P) == TK_DCOLON) return n; // handled by postfix
    Node *k = node_at(N_CONST, line);
    k->s = n->s;
    free(n);
    return k;
}

static bool is_lvalue(Node *n) {
    return n->kind == N_VAR || n->kind == N_VARVAR || n->kind == N_DIM || n->kind == N_PROP || n->kind == N_SPROP ||
           n->kind == N_ARRAY;
}

static int assign_op(int t) {
    switch (t) {
    case '=': return '=';
    case TK_PLUS_EQ: return '+';
    case TK_MINUS_EQ: return '-';
    case TK_MUL_EQ: return '*';
    case TK_DIV_EQ: return '/';
    case TK_CONCAT_EQ: return '.';
    case TK_MOD_EQ: return '%';
    case TK_AND_EQ: return '&';
    case TK_OR_EQ: return '|';
    case TK_XOR_EQ: return '^';
    case TK_SHL_EQ: return TK_SHL;
    case TK_SHR_EQ: return TK_SHR;
    case TK_POW_EQ: return TK_POW;
    case TK_COALESCE_EQ: return TK_COALESCE;
    default: return 0;
    }
}

static Node *parse_postfix(Parser *P) {
    Node *e = parse_primary(P);
    for (;;) {
        int t = ct(P);
        int line = cur(P)->line;
        if (t == '[') {
            adv(P);
            Node *d = node_at(N_DIM, line);
            d->a = e;
            if (ct(P) != ']') d->b = parse_expr(P);
            expect(P, ']');
            e = d;
        } else if (t == '{' && (e->kind == N_VAR || e->kind == N_DIM) && 0) {
            // old $s{0} syntax: removed in PHP 8
        } else if (t == TK_ARROW || t == TK_NSARROW) {
            adv(P);
            int nullsafe = t == TK_NSARROW;
            Node *nameexpr = NULL;
            Str *name = NULL;
            if (ct(P) == TK_IDENT) name = member_name(P);
            else if (ct(P) == TK_VAR) {
                nameexpr = node(P, N_VAR);
                nameexpr->s = cur(P)->s;
                nameexpr->s->rc++;
                adv(P);
            } else if (accept(P, '{')) {
                nameexpr = parse_expr(P);
                expect(P, '}');
            } else
                perr(P, "syntax error, unexpected %s", tok_desc(cur(P)));
            if (ct(P) == '(') {
                Node *c = node_at(N_MCALL, line);
                c->a = e;
                c->s = name;
                c->b = nameexpr;
                c->flags = nullsafe;
                parse_args(P, c);
                e = c;
            } else {
                Node *p = node_at(N_PROP, line);
                p->a = e;
                p->s = name;
                p->b = nameexpr;
                p->flags = nullsafe;
                e = p;
            }
        } else if (t == TK_DCOLON) {
            adv(P);
            if (ct(P) == TK_VAR) {
                Node *sp = node_at(N_SPROP, line);
                sp->a = e;
                sp->s = cur(P)->s;
                sp->s->rc++;
                adv(P);
                e = sp;
            } else if (ct(P) == TK_IDENT) {
                Str *name = member_name(P);
                if (ct(P) == '(') {
                    Node *c = node_at(N_SCALL, line);
                    c->a = e;
                    c->s = name;
                    parse_args(P, c);
                    e = c;
                } else {
                    Node *k = node_at(N_CCONST, line);
                    k->a = e;
                    k->s = name;
                    e = k;
                }
            } else if (accept(P, '{')) {
                Node *c = node_at(N_SCALL, line);
                c->a = e;
                c->b = parse_expr(P);
                expect(P, '}');
                parse_args(P, c);
                e = c;
            } else
                perr(P, "syntax error, unexpected %s", tok_desc(cur(P)));
        } else if (t == '(' && e->kind != N_NAME) {
            Node *c = node_at(N_CALL, line);
            c->a = e;
            parse_args(P, c);
            e = c;
        } else if ((t == TK_INC || t == TK_DEC) && is_lvalue(e)) {
            adv(P);
            Node *n = node_at(N_INCDEC, line);
            n->a = e;
            n->op = t == TK_INC ? '+' : '-';
            n->flags = 1; // postfix
            e = n;
        } else
            break;
    }
    if (e->kind == N_NAME) {
        // a bare class name: only valid before ::
        perr(P, "syntax error, unexpected %s", tok_desc(cur(P)));
    }
    // assignment
    int aop = assign_op(ct(P));
    if (aop && is_lvalue(e)) {
        int line = cur(P)->line;
        adv(P);
        if (aop == '=' && ct(P) == '&') {
            adv(P);
            Node *n = node_at(N_ASSIGN_REF, line);
            n->a = e;
            n->b = parse_expr_prec(P, 4);
            return n;
        }
        Node *n = node_at(aop == '=' ? N_ASSIGN : N_ASSIGN_OP, line);
        if (e->kind == N_ARRAY) e->kind = N_LIST;
        n->a = e;
        n->op = aop;
        n->b = parse_expr_prec(P, 4);
        return n;
    }
    return e;
}

static Node *parse_unary(Parser *P);

static Node *parse_pow(Parser *P) {
    Node *e = parse_postfix(P);
    if (ct(P) == TK_POW) {
        int line = cur(P)->line;
        adv(P);
        Node *n = node_at(N_BIN, line);
        n->op = TK_POW;
        n->a = e;
        n->b = parse_unary(P);
        return n;
    }
    return e;
}

static Node *parse_unary(Parser *P) {
    Token *t = cur(P);
    int line = t->line;
    switch (t->t) {
    case '!': {
        adv(P);
        Node *n = node_at(N_UNARY, line);
        n->op = '!';
        n->a = parse_expr_prec(P, 18); // binds looser than instanceof
        return n;
    }
    case '-':
    case '+':
    case '~': {
        adv(P);
        Node *n = node_at(N_UNARY, line);
        n->op = t->t;
        n->a = parse_unary(P);
        if (t->t == '-' && n->a->kind == N_LIT && (n->a->val.t == T_INT || n->a->val.t == T_FLOAT)) {
            Node *l = n->a;
            if (l->val.t == T_INT) l->val.i = -l->val.i;
            else l->val.d = -l->val.d;
            free(n);
            return l;
        }
        return n;
    }
    case '@': {
        adv(P);
        Node *n = node_at(N_SILENCE, line);
        n->a = parse_unary(P);
        return n;
    }
    case TK_CAST: {
        adv(P);
        Node *n = node_at(N_CAST, line);
        n->op = t->op;
        n->a = parse_unary(P);
        return n;
    }
    case TK_INC:
    case TK_DEC: {
        adv(P);
        Node *n = node_at(N_INCDEC, line);
        n->op = t->t == TK_INC ? '+' : '-';
        n->a = parse_unary(P);
        return n;
    }
    case '&':
        perr(P, "syntax error, unexpected token \"&\"");
    case TK_IDENT:
        if (!strcasecmp(t->s->data, "clone")) {
            adv(P);
            Node *n = node_at(N_CLONE, line);
            n->a = parse_unary(P);
            return n;
        }
        if (!strcasecmp(t->s->data, "print")) {
            adv(P);
            Node *n = node_at(N_PRINT, line);
            n->a = parse_expr_prec(P, 4);
            return n;
        }
        if (!strcasecmp(t->s->data, "throw")) {
            adv(P);
            Node *n = node_at(N_THROW, line);
            n->a = parse_expr_prec(P, 4);
            return n;
        }
        if (!strcasecmp(t->s->data, "yield")) {
            adv(P);
            if (at_kw(P, "from")) {
                adv(P);
                Node *n = node_at(N_YIELD_FROM, line);
                n->a = parse_expr_prec(P, 4);
                return n;
            }
            Node *n = node_at(N_YIELD, line);
            int c = ct(P);
            if (c != ';' && c != ')' && c != ',' && c != ']' && c != TK_CLOSE) {
                Node *v = parse_expr_prec(P, 4);
                if (accept(P, TK_DARROW)) {
                    n->b = v;
                    n->a = parse_expr_prec(P, 4);
                } else
                    n->a = v;
            }
            return n;
        }
        {
            const char *s = t->s->data;
            int inc = !strcasecmp(s, "include") ? 1 : !strcasecmp(s, "include_once") ? 2
                    : !strcasecmp(s, "require") ? 3 : !strcasecmp(s, "require_once") ? 4 : 0;
            if (inc) {
                adv(P);
                Node *n = node_at(N_INCLUDE, line);
                n->op = inc;
                n->a = parse_expr_prec(P, 4);
                return n;
            }
        }
        break;
    default: break;
    }
    return parse_pow(P);
}

// binary operator precedence; 0 = not a binary operator
static int bin_prec(Parser *P, int *kind, int *op, bool *right) {
    Token *t = cur(P);
    *right = false;
    *kind = N_BIN;
    *op = t->t;
    switch (t->t) {
    case TK_IDENT:
        if (!strcasecmp(t->s->data, "or")) { *kind = N_OR; return 1; }
        if (!strcasecmp(t->s->data, "xor")) { *kind = N_XOR; return 2; }
        if (!strcasecmp(t->s->data, "and")) { *kind = N_AND; return 3; }
        if (!strcasecmp(t->s->data, "instanceof")) { *kind = N_INSTANCEOF; return 19; }
        return 0;
    case '?': *kind = N_TERNARY; return 5;
    case TK_COALESCE: *kind = N_COALESCE; *right = true; return 6;
    case TK_OR: *kind = N_OR; return 7;
    case TK_AND: *kind = N_AND; return 8;
    case '|': return 9;
    case '^': return 10;
    case '&': return 11;
    case TK_EQ: case TK_NE: case TK_IDENT_EQ: case TK_NIDENT: case TK_SPACESHIP: return 12;
    case '<': case '>': case TK_LE: case TK_GE: return 13;
    case '.': return 14;
    case TK_SHL: case TK_SHR: return 15;
    case '+': case '-': return 16;
    case '*': case '/': case '%': return 17;
    default: return 0;
    }
}

static Node *parse_expr_prec(Parser *P, int min) {
    Node *left = parse_unary(P);
    for (;;) {
        int kind, op;
        bool right;
        int prec = bin_prec(P, &kind, &op, &right);
        if (!prec || prec < min) break;
        int line = cur(P)->line;
        adv(P);
        if (kind == N_TERNARY) {
            Node *n = node_at(N_TERNARY, line);
            n->a = left;
            if (accept(P, ':')) {
                n->b = NULL;
            } else {
                n->b = parse_expr_prec(P, 4);
                expect(P, ':');
            }
            n->c = parse_expr_prec(P, 6);
            left = n;
            continue;
        }
        if (kind == N_INSTANCEOF) {
            Node *n = node_at(N_INSTANCEOF, line);
            n->a = left;
            n->b = class_ref(P);
            left = n;
            continue;
        }
        Node *rhs = parse_expr_prec(P, right ? prec : prec + 1);
        Node *n = node_at(kind, line);
        n->op = op;
        n->a = left;
        n->b = rhs;
        left = n;
    }
    return left;
}

static Node *parse_expr(Parser *P) { return parse_expr_prec(P, 1); }

// --- declarations -------------------------------------------------------------------------------

static int parse_modifiers(Parser *P) {
    int f = 0;
    for (;;) {
        skip_attributes(P);
        if (at_kw(P, "public")) f |= 0;
        else if (at_kw(P, "private")) f |= F_PRIVATE;
        else if (at_kw(P, "protected")) f |= F_PROTECTED;
        else if (at_kw(P, "static")) f |= F_STATIC;
        else if (at_kw(P, "abstract")) f |= F_ABSTRACT;
        else if (at_kw(P, "final") || at_kw(P, "readonly") || at_kw(P, "var")) f |= 0;
        else break;
        f |= 0x10000; // a modifier was seen
        adv(P);
    }
    return f;
}

static FuncDecl *parse_func_rest(Parser *P, Str *name, int flags, bool closure) {
    FuncDecl *fd = xcalloc(1, sizeof(FuncDecl));
    fd->name = name;
    fd->line = cur(P)->line;
    if (accept(P, '&')) flags |= F_BYREF_RET;
    if (!closure && !name) fd->name = ident(P);
    expect(P, '(');
    int cap = 0;
    while (ct(P) != ')') {
        skip_attributes(P);
        int pm = parse_modifiers(P);
        bool tf = false;
        if (ct(P) != TK_VAR && ct(P) != '&' && ct(P) != TK_ELLIPSIS) tf = skip_type(P);
        Param pr = {0};
        pr.to_float = tf;
        if (pm & 0x10000) pr.promote = pm | 1;
        if (accept(P, '&')) pr.byref = true;
        if (accept(P, TK_ELLIPSIS)) {
            pr.variadic = true;
            flags |= F_VARIADIC;
        }
        if (ct(P) != TK_VAR) perr(P, "syntax error, unexpected %s, expecting variable", tok_desc(cur(P)));
        pr.name = cur(P)->s;
        pr.name->rc++;
        adv(P);
        Node *def = NULL;
        if (accept(P, '=')) {
            def = parse_expr(P);
            pr.has_default = true;
        }
        if (fd->nparams == cap) {
            cap = cap ? cap * 2 : 4;
            fd->params = xrealloc(fd->params, sizeof(Param) * cap);
            fd->defaults = xrealloc(fd->defaults, sizeof(Node *) * cap);
        }
        fd->params[fd->nparams] = pr;
        fd->defaults[fd->nparams++] = def;
        if (!accept(P, ',')) break;
    }
    expect(P, ')');
    if (closure && !(flags & F_ARROW) && at_kw(P, "use")) {
        adv(P);
        expect(P, '(');
        int ucap = 0;
        while (ct(P) != ')') {
            bool br = accept(P, '&');
            if (ct(P) != TK_VAR) perr(P, "syntax error, unexpected %s, expecting variable", tok_desc(cur(P)));
            if (fd->nuses == ucap) {
                ucap = ucap ? ucap * 2 : 4;
                fd->uses = xrealloc(fd->uses, sizeof(Str *) * ucap);
                fd->use_byref = xrealloc(fd->use_byref, sizeof(bool) * ucap);
            }
            fd->uses[fd->nuses] = cur(P)->s;
            cur(P)->s->rc++;
            fd->use_byref[fd->nuses++] = br;
            adv(P);
            if (!accept(P, ',')) break;
        }
        expect(P, ')');
    }
    if (accept(P, ':') && skip_type(P)) flags |= F_RET_FLOAT;
    fd->flags = flags;
    if (flags & F_ARROW) {
        expect(P, TK_DARROW);
        fd->body = parse_expr_prec(P, 4);
        return fd;
    }
    if ((flags & F_ABSTRACT) || ct(P) == ';') {
        expect(P, ';');
        fd->body = NULL;
        fd->flags |= F_ABSTRACT;
        return fd;
    }
    expect(P, '{');
    Node *b = node(P, N_BLOCK);
    while (ct(P) != '}') {
        if (ct(P) == TK_EOF) perr(P, "syntax error, unexpected end of file");
        nv_push(&b->k, parse_stmt(P));
    }
    adv(P);
    fd->body = b;
    return fd;
}

static void add_member(ClassDecl *cd, MemberDecl m) {
    if (cd->nm == cd->capm) {
        cd->capm = cd->capm ? cd->capm * 2 : 8;
        cd->m = xrealloc(cd->m, sizeof(MemberDecl) * cd->capm);
    }
    cd->m[cd->nm++] = m;
}

static Str **name_list(Parser *P, int *count) {
    Str **v = NULL;
    int n = 0;
    for (;;) {
        Str *s = ident(P);
        v = xrealloc(v, sizeof(Str *) * (n + 1));
        v[n++] = resolve_name(P, s);
        decref(v_str(s));
        if (!accept(P, ',')) break;
    }
    *count = n;
    return v;
}

static ClassDecl *parse_class_body(Parser *P, Str *name, int flags) {
    ClassDecl *cd = xcalloc(1, sizeof(ClassDecl));
    cd->name = name;
    cd->flags = flags;
    cd->line = cur(P)->line;
    if ((flags & C_ENUM) && accept(P, ':')) {
        skip_type(P);
        cd->backed = true;
    }
    if (at_kw(P, "extends")) {
        adv(P);
        if (flags & C_INTERFACE) {
            cd->ifaces = name_list(P, &cd->nifaces);
        } else {
            Str *s = ident(P);
            cd->parent = resolve_name(P, s);
            decref(v_str(s));
        }
    }
    if (at_kw(P, "implements")) {
        adv(P);
        cd->ifaces = name_list(P, &cd->nifaces);
    }
    expect(P, '{');
    while (!accept(P, '}')) {
        if (ct(P) == TK_EOF) perr(P, "syntax error, unexpected end of file");
        skip_attributes(P);
        if (at_kw(P, "use")) {
            adv(P);
            int n;
            Str **ts = name_list(P, &n);
            cd->traits = xrealloc(cd->traits, sizeof(Str *) * (cd->ntraits + n));
            memcpy(cd->traits + cd->ntraits, ts, sizeof(Str *) * n);
            cd->ntraits += n;
            free(ts);
            if (accept(P, '{')) { // conflict resolution: skipped
                int depth = 1;
                while (depth && ct(P) != TK_EOF) {
                    if (ct(P) == '{') depth++;
                    if (ct(P) == '}') depth--;
                    adv(P);
                }
            } else
                end_stmt(P);
            continue;
        }
        if (at_kw(P, "case") && (flags & C_ENUM)) {
            adv(P);
            MemberDecl m = {.kind = 3};
            m.name = member_name(P);
            if (accept(P, '=')) m.expr = parse_expr(P);
            end_stmt(P);
            add_member(cd, m);
            continue;
        }
        int mods = parse_modifiers(P);
        if (at_kw(P, "const")) {
            adv(P);
            // optional type
            if (ct(P) == TK_IDENT && peek(P, 1)->t == TK_IDENT) adv(P);
            for (;;) {
                MemberDecl m = {.kind = 0, .flags = mods};
                m.name = member_name(P);
                expect(P, '=');
                m.expr = parse_expr(P);
                add_member(cd, m);
                if (!accept(P, ',')) break;
            }
            end_stmt(P);
            continue;
        }
        if (at_kw(P, "function")) {
            adv(P);
            bool byref = accept(P, '&');
            Str *mname = member_name(P);
            MemberDecl m = {.kind = 2, .flags = mods};
            m.name = mname;
            int ff = (mods & (F_STATIC | F_ABSTRACT | F_PRIVATE | F_PROTECTED)) | (byref ? F_BYREF_RET : 0);
            if (flags & C_INTERFACE) ff |= F_ABSTRACT;
            m.fn = parse_func_rest(P, mname, ff, true);
            m.fn->flags &= ~F_CLOSURE;
            add_member(cd, m);
            continue;
        }
        // properties: [type] $a [= expr], $b ...
        if (ct(P) != TK_VAR && skip_type(P)) mods |= 0x40000;
        for (;;) {
            if (ct(P) != TK_VAR) perr(P, "syntax error, unexpected %s, expecting variable", tok_desc(cur(P)));
            MemberDecl m = {.kind = 1, .flags = mods};
            m.name = cur(P)->s;
            m.name->rc++;
            adv(P);
            if (accept(P, '=')) m.expr = parse_expr(P);
            add_member(cd, m);
            if (!accept(P, ',')) break;
        }
        if (ct(P) == '{') perr(P, "property hooks are not supported");
        end_stmt(P);
    }
    return cd;
}

// --- statements ---------------------------------------------------------------------------------

static Node *parse_block(Parser *P) {
    Node *b = node(P, N_BLOCK);
    expect(P, '{');
    while (ct(P) != '}') {
        if (ct(P) == TK_EOF) perr(P, "syntax error, unexpected end of file");
        nv_push(&b->k, parse_stmt(P));
    }
    adv(P);
    return b;
}

// statements up to one of the given end keywords (alternative syntax)
static Node *parse_until(Parser *P, const char **ends) {
    Node *b = node(P, N_BLOCK);
    for (;;) {
        if (ct(P) == TK_EOF) perr(P, "syntax error, unexpected end of file");
        for (int i = 0; ends[i]; i++)
            if (at_kw(P, ends[i])) return b;
        nv_push(&b->k, parse_stmt(P));
    }
}

static Node *parse_block_or_stmt(Parser *P) {
    if (ct(P) == '{') return parse_block(P);
    return parse_stmt(P);
}

static Node *parse_cond(Parser *P) {
    expect(P, '(');
    Node *e = parse_expr(P);
    expect(P, ')');
    return e;
}

static Node *parse_if(Parser *P) {
    Node *n = node(P, N_IF);
    adv(P);
    n->a = parse_cond(P);
    if (accept(P, ':')) {
        static const char *ends[] = {"elseif", "else", "endif", NULL};
        n->b = parse_until(P, ends);
        Node *tail = n;
        for (;;) {
            if (at_kw(P, "elseif")) {
                Node *e = node(P, N_IF);
                adv(P);
                e->a = parse_cond(P);
                expect(P, ':');
                e->b = parse_until(P, ends);
                tail->c = e;
                tail = e;
            } else if (at_kw(P, "else") && !is_kw(peek(P, 1), "if")) {
                adv(P);
                expect(P, ':');
                static const char *ends2[] = {"endif", NULL};
                tail->c = parse_until(P, ends2);
            } else
                break;
        }
        expect_kw(P, "endif");
        end_stmt(P);
        return n;
    }
    n->b = parse_block_or_stmt(P);
    if (at_kw(P, "elseif")) {
        n->c = parse_if(P);
    } else if (at_kw(P, "else")) {
        adv(P);
        if (at_kw(P, "if")) n->c = parse_if(P);
        else n->c = parse_block_or_stmt(P);
    }
    return n;
}

static Node *parse_loop_body(Parser *P, const char *endkw) {
    if (accept(P, ':')) {
        const char *ends[] = {endkw, NULL};
        Node *b = parse_until(P, ends);
        adv(P);
        end_stmt(P);
        return b;
    }
    return parse_block_or_stmt(P);
}

static void parse_expr_list(Parser *P, NodeVec *v, int end) {
    while (ct(P) != end) {
        nv_push(v, parse_expr(P));
        if (!accept(P, ',')) break;
    }
    expect(P, end);
}

static Node *parse_stmt(Parser *P) {
    Token *t = cur(P);
    int line = t->line;
    switch (t->t) {
    case '{': return parse_block(P);
    case ';': adv(P); return node_at(N_NOP, line);
    case TK_HTML: {
        adv(P);
        Node *n = node_at(N_HTML, line);
        t->s->rc++;
        n->s = t->s;
        return n;
    }
    case TK_CLOSE: adv(P); return node_at(N_NOP, line);
    case TK_OPEN_ECHO: {
        adv(P);
        Node *n = node_at(N_ECHO, line);
        while (ct(P) != TK_CLOSE && ct(P) != TK_EOF && ct(P) != ';') {
            nv_push(&n->k, parse_expr(P));
            if (!accept(P, ',')) break;
        }
        accept(P, ';');
        return n;
    }
    case TK_ATTR:
        skip_attributes(P);
        return parse_stmt(P);
    case TK_IDENT: break;
    default: goto expr_stmt;
    }
    const char *kw = t->s->data;
    // a label (goto is not supported)
    if (!strcasecmp(kw, "echo")) {
        adv(P);
        Node *n = node_at(N_ECHO, line);
        for (;;) {
            nv_push(&n->k, parse_expr(P));
            if (!accept(P, ',')) break;
        }
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "if")) return parse_if(P);
    if (!strcasecmp(kw, "while")) {
        Node *n = node_at(N_WHILE, line);
        adv(P);
        n->a = parse_cond(P);
        n->b = parse_loop_body(P, "endwhile");
        return n;
    }
    if (!strcasecmp(kw, "do")) {
        Node *n = node_at(N_DOWHILE, line);
        adv(P);
        n->a = parse_block_or_stmt(P);
        expect_kw(P, "while");
        n->b = parse_cond(P);
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "for")) {
        Node *n = node_at(N_FOR, line);
        adv(P);
        expect(P, '(');
        parse_expr_list(P, &n->k, ';');
        parse_expr_list(P, &n->k2, ';');
        parse_expr_list(P, &n->k3, ')');
        n->a = parse_loop_body(P, "endfor");
        return n;
    }
    if (!strcasecmp(kw, "foreach")) {
        Node *n = node_at(N_FOREACH, line);
        adv(P);
        expect(P, '(');
        n->a = parse_expr(P);
        expect_kw(P, "as");
        bool byref = accept(P, '&');
        Node *first = parse_expr_prec(P, 5);
        if (accept(P, TK_DARROW)) {
            n->b = first;
            byref = accept(P, '&');
            n->c = parse_expr_prec(P, 5);
        } else
            n->c = first;
        if (n->c->kind == N_ARRAY) n->c->kind = N_LIST;
        n->flags = byref;
        expect(P, ')');
        n->d = parse_loop_body(P, "endforeach");
        return n;
    }
    if (!strcasecmp(kw, "switch")) {
        Node *n = node_at(N_SWITCH, line);
        adv(P);
        n->a = parse_cond(P);
        bool alt = false;
        if (accept(P, ':')) alt = true;
        else expect(P, '{');
        for (;;) {
            if (alt && at_kw(P, "endswitch")) {
                adv(P);
                end_stmt(P);
                break;
            }
            if (!alt && accept(P, '}')) break;
            Node *c = node(P, N_CASE);
            if (at_kw(P, "case")) {
                adv(P);
                c->a = parse_expr(P);
            } else if (at_kw(P, "default")) {
                adv(P);
                c->flags = 1;
            } else
                perr(P, "syntax error, unexpected %s, expecting \"case\"", tok_desc(cur(P)));
            if (!accept(P, ':')) expect(P, ';');
            while (!at_kw(P, "case") && !at_kw(P, "default") && ct(P) != '}' && !at_kw(P, "endswitch")) {
                if (ct(P) == TK_EOF) perr(P, "syntax error, unexpected end of file");
                nv_push(&c->k, parse_stmt(P));
            }
            nv_push(&n->k, c);
        }
        return n;
    }
    if (!strcasecmp(kw, "break") || !strcasecmp(kw, "continue")) {
        Node *n = node_at(!strcasecmp(kw, "break") ? N_BREAK : N_CONTINUE, line);
        adv(P);
        n->op = 1;
        if (ct(P) == TK_INT) {
            n->op = (int)cur(P)->i;
            adv(P);
        }
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "return")) {
        Node *n = node_at(N_RETURN, line);
        adv(P);
        if (ct(P) != ';' && ct(P) != TK_CLOSE && ct(P) != TK_EOF) n->a = parse_expr(P);
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "function") && (peek(P, 1)->t == TK_IDENT || (peek(P, 1)->t == '&' && peek(P, 2)->t == TK_IDENT))) {
        adv(P);
        bool byref = accept(P, '&');
        Str *name = ident(P);
        Node *n = node_at(N_FUNCDECL, line);
        n->fn = parse_func_rest(P, name, byref ? F_BYREF_RET : 0, true);
        n->fn->flags &= ~F_CLOSURE;
        nv_push(P->decls, n);
        return node_at(N_NOP, line);
    }
    {
        int cflags = 0;
        int save = P->pos;
        for (;;) {
            if (at_kw(P, "abstract")) cflags |= C_ABSTRACT;
            else if (at_kw(P, "final")) cflags |= C_FINAL;
            else if (at_kw(P, "readonly")) cflags |= 0;
            else break;
            adv(P);
        }
        if ((at_kw(P, "class") || at_kw(P, "interface") || at_kw(P, "trait") || at_kw(P, "enum")) &&
            peek(P, 1)->t == TK_IDENT) {
            if (at_kw(P, "interface")) cflags |= C_INTERFACE;
            if (at_kw(P, "trait")) cflags |= C_TRAIT;
            if (at_kw(P, "enum")) cflags |= C_ENUM;
            adv(P);
            Str *name = ident(P);
            Node *n = node_at(N_CLASSDECL, line);
            n->cls = parse_class_body(P, name, cflags);
            nv_push(P->decls, n);
            return node_at(N_NOP, line);
        }
        P->pos = save;
    }
    if (!strcasecmp(kw, "try")) {
        Node *n = node_at(N_TRY, line);
        adv(P);
        n->a = parse_block(P);
        while (at_kw(P, "catch")) {
            Node *c = node(P, N_CATCH);
            adv(P);
            expect(P, '(');
            for (;;) {
                Str *s = ident(P);
                Node *nm = node(P, N_NAME);
                nm->s = resolve_name(P, s);
                decref(v_str(s));
                nv_push(&c->k, nm);
                if (!accept(P, '|')) break;
            }
            if (ct(P) == TK_VAR) {
                c->s = cur(P)->s;
                c->s->rc++;
                adv(P);
            }
            expect(P, ')');
            c->b = parse_block(P);
            nv_push(&n->k, c);
        }
        if (at_kw(P, "finally")) {
            adv(P);
            n->c = parse_block(P);
        }
        if (!n->k.n && !n->c) perr(P, "Cannot use try without catch or finally");
        return n;
    }
    if (!strcasecmp(kw, "throw")) goto expr_stmt;
    if (!strcasecmp(kw, "global")) {
        Node *n = node_at(N_GLOBAL, line);
        adv(P);
        for (;;) {
            if (ct(P) != TK_VAR) perr(P, "syntax error, unexpected %s, expecting variable", tok_desc(cur(P)));
            Node *v = node(P, N_VAR);
            v->s = cur(P)->s;
            v->s->rc++;
            adv(P);
            nv_push(&n->k, v);
            if (!accept(P, ',')) break;
        }
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "static") && peek(P, 1)->t == TK_VAR) {
        Node *n = node_at(N_STATIC, line);
        adv(P);
        for (;;) {
            Node *v = node(P, N_VAR);
            if (ct(P) != TK_VAR) perr(P, "syntax error, unexpected %s, expecting variable", tok_desc(cur(P)));
            v->s = cur(P)->s;
            v->s->rc++;
            adv(P);
            if (accept(P, '=')) v->a = parse_expr(P);
            nv_push(&n->k, v);
            if (!accept(P, ',')) break;
        }
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "unset") && peek(P, 1)->t == '(') {
        Node *n = node_at(N_UNSET, line);
        adv(P);
        adv(P);
        parse_expr_list(P, &n->k, ')');
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "const")) {
        Node *n = node_at(N_CONSTDECL, line);
        adv(P);
        for (;;) {
            Node *c = node(P, N_CONST);
            c->s = ident(P);
            expect(P, '=');
            c->a = parse_expr(P);
            nv_push(&n->k, c);
            if (!accept(P, ',')) break;
        }
        end_stmt(P);
        return n;
    }
    if (!strcasecmp(kw, "namespace")) {
        adv(P);
        if (ct(P) == TK_IDENT) {
            P->ns = cur(P)->s;
            P->ns->rc++;
            adv(P);
        } else
            P->ns = NULL;
        if (ct(P) == '{') {
            Node *b = parse_block(P);
            return b;
        }
        end_stmt(P);
        return node_at(N_NOP, line);
    }
    if (!strcasecmp(kw, "use")) {
        adv(P);
        if (at_kw(P, "function") || at_kw(P, "const")) adv(P);
        for (;;) {
            Str *full = ident(P);
            if (ct(P) == '{') { // group use: use A\{B, C as D}
                adv(P);
                while (ct(P) != '}') {
                    Str *s = ident(P);
                    {
                        const char *sl = strrchr(s->data, '\\');
                        Str *whole = str_fmt("%s%s", full->data[0] == '\\' ? full->data + 1 : full->data, s->data);
                        if (!P->alias_full) P->alias_full = arr_new(8);
                        Str *key = at_kw(P, "as") ? str_lower(peek(P, 1)->s) : str_lower(sl ? str_c(sl + 1) : s);
                        arr_set_str(P->alias_full, key, v_str(whole));
                    }
                    if (at_kw(P, "as")) {
                        adv(P);
                        Str *alias = ident(P);
                        if (!P->aliases) P->aliases = arr_new(8);
                        const char *sl = strrchr(s->data, '\\');
                        arr_set_str(P->aliases, str_lower(alias), v_str(str_c(sl ? sl + 1 : s->data)));
                    }
                    if (!accept(P, ',')) break;
                }
                expect(P, '}');
            } else if (at_kw(P, "as")) {
                adv(P);
                Str *alias = ident(P);
                if (!P->alias_full) P->alias_full = arr_new(8);
                arr_set_str(P->alias_full, str_lower(alias), v_str(str_c(full->data[0] == '\\' ? full->data + 1 : full->data)));
                if (!P->aliases) P->aliases = arr_new(8);
                const char *sl = strrchr(full->data, '\\');
                Str *la = str_lower(alias);
                arr_set_str(P->aliases, la, v_str(str_c(sl ? sl + 1 : full->data)));
            } else {
                const char *sl = strrchr(full->data, '\\');
                if (!P->alias_full) P->alias_full = arr_new(8);
                Str *base = str_c(sl ? sl + 1 : full->data);
                arr_set_str(P->alias_full, str_lower(base), v_str(str_c(full->data[0] == '\\' ? full->data + 1 : full->data)));
                decref(v_str(base));
            }
            if (!accept(P, ',')) break;
        }
        end_stmt(P);
        return node_at(N_NOP, line);
    }
    if (!strcasecmp(kw, "declare")) {
        adv(P);
        expect(P, '(');
        while (ct(P) != ')' && ct(P) != TK_EOF) adv(P);
        expect(P, ')');
        if (ct(P) == '{') return parse_block(P);
        end_stmt(P);
        return node_at(N_NOP, line);
    }
    if (!strcasecmp(kw, "goto")) perr(P, "goto is not supported");
expr_stmt : {
    Node *n = node_at(N_EXPR, line);
    n->a = parse_expr(P);
    end_stmt(P);
    return n;
}
}

// Parses a whole file. Function and class declarations are hoisted to the front.
Node *parse_program(const char *src, size_t len, const char *file, char **err) {
    Lexer L = {0};
    L.src = src;
    L.n = len;
    L.line = 1;
    // a #! line
    if (len > 2 && src[0] == '#' && src[1] == '!') {
        while (L.pos < len && src[L.pos] != '\n') L.pos++;
        if (L.pos < len) L.pos++;
        L.line = 2;
    }
    if (!lex_all(&L)) {
        char *m = xmalloc(400);
        snprintf(m, 400, "\nParse error: %s in %s", L.err, file);
        *err = m;
        return NULL;
    }
    Parser *P = xcalloc(1, sizeof(Parser));
    P->t = L.toks;
    P->n = L.ntoks;
    P->file = file;
    Node *prog = node_at(N_BLOCK, 1);
    NodeVec decls = {0};
    P->decls = &decls;
    if (setjmp(P->jb)) {
        *err = strdup(P->err);
        return NULL;
    }
    NodeVec body = {0};
    while (ct(P) != TK_EOF) nv_push(&body, parse_stmt(P));
    for (int i = 0; i < decls.n; i++) nv_push(&prog->k, decls.v[i]);
    for (int i = 0; i < body.n; i++) nv_push(&prog->k, body.v[i]);
    free(body.v);
    free(decls.v);
    free(P);
    return prog;
}
