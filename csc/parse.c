// The C# parser: tokens to declarations (Decl/Member) and statement and
// expression trees (Node).
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "csc.h"

char *unescape(const char *s, int n, int *outlen, int line);

static Token *tok;
static int pos, ntok;
static const char *src_text;

static Token *peek(int n) {
    int i = pos + n;
    return &tok[i < ntok ? i : ntok - 1];
}
#define T (&tok[pos])

static bool is(const char *s) {
    return (T->kind == TK_PUNCT || T->kind == TK_KEYWORD) && !strcmp(T->text, s);
}
static bool is_at(int n, const char *s) {
    Token *t = peek(n);
    return (t->kind == TK_PUNCT || t->kind == TK_KEYWORD) && !strcmp(t->text, s);
}
// contextual keywords are identifiers
static bool is_id(const char *s) {
    return T->kind == TK_IDENT && !strcmp(T->text, s);
}
static bool is_id_at(int n, const char *s) {
    return peek(n)->kind == TK_IDENT && !strcmp(peek(n)->text, s);
}
static bool accept(const char *s) {
    if (is(s)) {
        pos++;
        return true;
    }
    return false;
}

static void skip_to_sync(void) {
    while (T->kind != TK_EOF && !is(";") && !is("}")) pos++;
    if (is(";")) pos++;
}

static void expect(const char *s) {
    if (!accept(s)) {
        error_at(T->line, "'%s' expected near '%s'", s,
                 T->kind == TK_EOF ? "end of file" : T->text ? T->text : "literal");
        if (nerrors > 30) exit(1);
    }
}

static char *ident(void) {
    if (T->kind == TK_IDENT) return tok[pos++].text;
    error_at(T->line, "identifier expected near '%s'", T->text ? T->text : "literal");
    if (nerrors > 30) exit(1);
    pos++;
    return "?";
}

static Node *new_node(int kind) {
    Node *n = xcalloc(1, sizeof(Node));
    n->kind = kind;
    n->line = T->line;
    return n;
}

DeclVec all_decls;

// ---------------- types ----------------

static bool is_prim_kw(Token *t) {
    static const char *p[] = {"bool", "byte", "sbyte", "char", "short", "ushort", "int", "uint",
                              "long", "ulong", "float", "double", "decimal", "string", "object",
                              "void", 0};
    if (t->kind != TK_KEYWORD) return false;
    for (int i = 0; p[i]; i++)
        if (!strcmp(t->text, p[i])) return true;
    return false;
}

static bool quiet;     // speculative parsing: fail instead of reporting
static bool spec_fail;

static TypeSyn *new_syn(const char *name) {
    TypeSyn *s = xcalloc(1, sizeof(TypeSyn));
    s->name = (char *)name;
    s->line = T->line;
    return s;
}

static TypeSyn *parse_type_q(bool allow_array);

static bool parse_targs(SynVec *out) {
    // at '<'
    pos++;
    if (is(">")) { // typeof(List<>)
        pos++;
        return true;
    }
    for (;;) {
        TypeSyn *a = parse_type_q(true);
        if (!a) return false;
        vpush(*out, a);
        if (accept(",")) continue;
        if (accept(">")) return true;
        return false;
    }
}

// Parses a type; with `quiet` set, returns NULL instead of reporting.
static TypeSyn *parse_type_q(bool allow_array) {
    TypeSyn *s;
    if (is("(")) { // tuple type
        pos++;
        s = new_syn("(tuple)");
        s->tuple = true;
        for (;;) {
            TypeSyn *a = parse_type_q(true);
            if (!a) return NULL;
            vpush(s->args, a);
            if (T->kind == TK_IDENT) pos++;
            if (accept(",")) continue;
            if (accept(")")) break;
            return NULL;
        }
    } else if (is_prim_kw(T)) {
        s = new_syn(T->text);
        pos++;
    } else if (T->kind == TK_IDENT) {
        s = new_syn(T->text);
        if (!strcmp(T->text, "global") && is_at(1, "::")) {
            pos += 2;
            s = new_syn(T->text);
            if (T->kind != TK_IDENT) return NULL;
        }
        pos++;
        if (is("<") && !parse_targs(&s->args)) return NULL;
        while (is(".") && peek(1)->kind == TK_IDENT) {
            pos++;
            TypeSyn *q = new_syn(T->text);
            pos++;
            q->qual = s;
            if (is("<") && !parse_targs(&q->args)) return NULL;
            s = q;
        }
    } else return NULL;
    if (is("?")) {
        // `T?` is nullable unless it starts a conditional expression: decided by callers
        pos++;
        s->nullable = true;
    }
    while (allow_array && is("[") && (is_at(1, "]") || is_at(1, ","))) {
        pos++;
        int rank = 1;
        while (accept(",")) rank++;
        if (!accept("]")) return NULL;
        if (!s->arrays) s->rank = rank;
        s->arrays++;
        if (is("?")) pos++;
    }
    while (is("*")) pos++; // pointers: unsupported, parsed
    return s;
}

static TypeSyn *parse_type(void) {
    int line = T->line;
    TypeSyn *s = parse_type_q(true);
    if (!s) {
        error_at(line, "type expected near '%s'", T->text ? T->text : "literal");
        if (nerrors > 30) exit(1);
        s = new_syn("object");
    }
    return s;
}

// Speculatively parses a type; restores the position when it fails.
static TypeSyn *try_type(void) {
    int save = pos;
    TypeSyn *s = parse_type_q(true);
    if (!s) pos = save;
    return s;
}

// ---------------- attributes, modifiers ----------------

static void skip_attributes(void) {
    while (is("[")) {
        int depth = 0;
        do {
            if (is("[")) depth++;
            else if (is("]")) depth--;
            pos++;
        } while (depth > 0 && T->kind != TK_EOF);
    }
}

static int modifiers(void) {
    int m = 0;
    for (;;) {
        skip_attributes();
        static const struct { const char *s; int m; } mods[] = {
            {"public", M_PUBLIC}, {"private", M_PRIVATE}, {"protected", M_PROTECTED},
            {"internal", M_INTERNAL}, {"static", M_STATIC}, {"abstract", M_ABSTRACT},
            {"virtual", M_VIRTUAL}, {"override", M_OVERRIDE}, {"sealed", M_SEALED},
            {"readonly", M_READONLY}, {"const", M_CONST}, {"new", M_NEW}, {"extern", M_EXTERN},
            {"unsafe", M_UNSAFE}, {"volatile", 0}, {"fixed", 0}, {0, 0}};
        bool found = false;
        for (int i = 0; mods[i].s; i++)
            if (is(mods[i].s) && !(is("new") && (is_at(1, "(") || is_at(1, "[")))) {
                m |= mods[i].m;
                pos++;
                found = true;
                break;
            }
        if (found) continue;
        if ((is_id("partial") || is_id("async") || is_id("required") || is_id("file")) &&
            (peek(1)->kind == TK_KEYWORD || peek(1)->kind == TK_IDENT) && !is_at(1, "(") &&
            !is_at(1, "=")) {
            if (is_id("async")) m |= M_ASYNC;
            if (is_id("partial")) m |= M_PARTIAL;
            pos++;
            continue;
        }
        return m;
    }
}

// ---------------- expressions ----------------

static Node *expr(void);
static Node *assignment(void);
static Node *unary(void);
static Node *block(void);
static Node *statement(void);
static Node *pattern(void);
static Node *embedded_statement(void);
static void parse_params(ParamVec *out, const char *close);
static void parse_constraints(StrVec *names, SynVec *types);

// The token after a generic name's type arguments says whether `<` starts
// type arguments (C# spec 6.2.5).
static bool targs_follow_ok(Token *t) {
    if (t->kind == TK_PUNCT) {
        static const char *ok[] = {"(", ")", "]", "}", ":", ";", ",", ".", "?", "==", "!=",
                                   "|", "^", "&&", "||", "&", "[", "=>", 0};
        for (int i = 0; ok[i]; i++)
            if (!strcmp(t->text, ok[i])) return true;
        return false;
    }
    return t->kind == TK_EOF || (t->kind == TK_KEYWORD && (!strcmp(t->text, "is") || !strcmp(t->text, "as")));
}

static bool try_targs(SynVec *out) {
    int save = pos;
    SynVec v = {0};
    if (is("<") && parse_targs(&v) && targs_follow_ok(T)) {
        *out = v;
        return true;
    }
    pos = save;
    return false;
}

static Node *parse_interp(Token *t);

static void parse_args(NodeVec *out, const char *close) {
    if (accept(close)) return;
    for (;;) {
        // named arguments: name: value
        char *named = NULL;
        if (T->kind == TK_IDENT && is_at(1, ":") && !is_at(1, "::")) {
            named = T->text;
            pos += 2;
        }
        Node *a;
        if (is("ref") || is("out") || is("in")) {
            int mod = is("ref") ? 1 : is("out") ? 2 : 0;
            pos++;
            if (mod == 2 && (is_id("var") || is_prim_kw(T) || T->kind == TK_IDENT)) {
                // out var x / out int x / out x
                int save = pos;
                TypeSyn *ty = NULL;
                if (is_id("var") && peek(1)->kind == TK_IDENT) {
                    pos++;
                    ty = new_syn("var");
                    ty->is_var = true;
                } else ty = try_type();
                if (ty && T->kind == TK_IDENT) {
                    a = new_node(E_OUTVAR);
                    a->type = ty;
                    a->name = ident();
                    goto got;
                }
                if (ty && is_id("_")) {
                    pos++;
                    a = new_node(E_DISCARD);
                    a->type = ty;
                    goto got;
                }
                pos = save;
            }
            Node *inner = expr();
            if (mod) {
                a = new_node(E_ARGMOD);
                a->ival = mod;
                a->lhs = inner;
            } else a = inner;
        } else a = expr();
    got:
        a->str = named ? named : a->str;
        if (named) a->name = a->name; // keep
        if (named) {
            Node *w = new_node(E_ARGMOD);
            w->ival = 0;
            w->lhs = a;
            w->str = named;
            a = w;
        }
        vpush(*out, a);
        if (accept(",")) continue;
        expect(close);
        return;
    }
}

// { a, b, {c, d} } in array initializers; { X = 1, Y = 2 } in object
// initializers; { a, b } or { [k] = v } for collections.
static Node *initializer_list(void) {
    Node *n = new_node(E_ARRAYLIT);
    expect("{");
    while (!is("}") && T->kind != TK_EOF) {
        if (is("{")) vpush(n->args, initializer_list());
        else if (T->kind == TK_IDENT && is_at(1, "=") ) {
            Node *m = new_node(E_INITOBJ);
            m->name = ident();
            pos++;
            m->rhs = is("{") ? initializer_list() : expr();
            vpush(n->args, m);
        } else if (is("[")) { // [key] = value
            pos++;
            Node *m = new_node(E_INITOBJ);
            m->lhs = expr();
            expect("]");
            expect("=");
            m->rhs = is("{") ? initializer_list() : expr();
            vpush(n->args, m);
        } else vpush(n->args, expr());
        if (!accept(",")) break;
    }
    expect("}");
    return n;
}

static bool is_lambda_start(void) {
    // x => ...   (a, b) => ...   (int a, string b) => ...   async x => ...
    int i = 0;
    if (is_id("async") && (peek(1)->kind == TK_IDENT || is_at(1, "("))) i = 1;
    if (peek(i)->kind == TK_IDENT && is_at(i + 1, "=>")) return true;
    if (!is_at(i, "(")) return false;
    int depth = 0;
    for (int k = pos + i; k < ntok; k++) {
        Token *t = &tok[k];
        if (t->kind == TK_PUNCT && !strcmp(t->text, "(")) depth++;
        else if (t->kind == TK_PUNCT && !strcmp(t->text, ")")) {
            if (--depth == 0) return k + 1 < ntok && tok[k + 1].kind == TK_PUNCT && !strcmp(tok[k + 1].text, "=>");
        } else if (t->kind == TK_PUNCT && (!strcmp(t->text, ";") || !strcmp(t->text, "{")))
            return false;
    }
    return false;
}

static Node *lambda(void) {
    Node *n = new_node(E_LAMBDA);
    if (is_id("async")) pos++;
    if (T->kind == TK_IDENT) {
        Param *p = xcalloc(1, sizeof(Param));
        p->name = ident();
        vpush(n->params, p);
    } else {
        expect("(");
        if (!accept(")")) {
            for (;;) {
                Param *p = xcalloc(1, sizeof(Param));
                if (is("ref")) pos++, p->mod = 1;
                else if (is("out")) pos++, p->mod = 2;
                if (T->kind == TK_IDENT && (is_at(1, ",") || is_at(1, ")"))) p->name = ident();
                else {
                    p->type = parse_type();
                    p->name = ident();
                }
                vpush(n->params, p);
                if (accept(",")) continue;
                expect(")");
                break;
            }
        }
    }
    expect("=>");
    if (is("{")) n->body = block();
    else n->lhs = expr();
    return n;
}

static Node *new_expression(void) {
    // after `new`
    if (is("[")) { // new[] { ... }
        pos++;
        expect("]");
        Node *n = new_node(E_NEWARRAY);
        n->init = initializer_list();
        return n;
    }
    if (is("{")) { // anonymous type: unsupported
        error_at(T->line, "anonymous types are not supported");
        Node *n = new_node(E_NULL);
        initializer_list();
        return n;
    }
    if (is("(")) { // target-typed new()
        Node *n = new_node(E_NEW);
        pos++;
        parse_args(&n->args, ")");
        if (is("{")) n->init = initializer_list();
        return n;
    }
    int line = T->line;
    TypeSyn *ty = parse_type_q(false);
    if (!ty) {
        error_at(line, "type expected after new");
        ty = new_syn("object");
    }
    if (is("[")) {
        Node *n = new_node(E_NEWARRAY);
        n->type = ty;
        pos++;
        if (is("]") || is(",")) {
            // new int[] { ... } or new int[,] ...
            int rank = 1;
            while (accept(",")) rank++;
            expect("]");
            ty->arrays = 0;
            while (is("[")) {
                pos++;
                expect("]");
                ty->arrays++;
            }
            n->ival = rank;
        } else {
            for (;;) {
                vpush(n->args, expr());
                if (accept(",")) continue;
                expect("]");
                break;
            }
            while (is("[") && (is_at(1, "]") || is_at(1, ","))) {
                pos++;
                while (accept(","))
                    ;
                expect("]");
                ty->arrays++; // jagged element type
            }
        }
        if (is("{")) n->init = initializer_list();
        return n;
    }
    Node *n = new_node(E_NEW);
    n->type = ty;
    if (accept("(")) parse_args(&n->args, ")");
    if (is("{")) n->init = initializer_list();
    return n;
}

static Node *primary(void) {
    Token *t = T;
    Node *n;
    switch (t->kind) {
    case TK_INT:
        n = new_node(t->is_long ? E_LONG : E_INT);
        n->ival = t->ival;
        if (t->is_unsigned && !t->is_long && (uint64_t)t->ival > 0x7FFFFFFF) n->kind = E_LONG;
        if (t->is_unsigned && !t->is_long) n->flag = true; // uint
        pos++;
        return n;
    case TK_REAL:
        n = new_node(t->is_float ? E_FLOAT : E_REAL);
        n->dval = t->dval;
        pos++;
        return n;
    case TK_CHAR:
        n = new_node(E_CHAR);
        n->ival = t->ival;
        pos++;
        return n;
    case TK_STRING:
        n = new_node(E_STRING);
        n->str = t->str;
        n->len = t->len;
        pos++;
        return n;
    case TK_INTERP:
        pos++;
        return parse_interp(t);
    case TK_IDENT:
        if (is_lambda_start()) return lambda();
        n = new_node(E_NAME);
        n->name = t->text;
        if (!strcmp(t->text, "nameof") && is_at(1, "(")) {
            pos += 2;
            Node *e = expr();
            expect(")");
            n = new_node(E_NAMEOF);
            n->lhs = e;
            return n;
        }
        if (!strcmp(t->text, "_") ) {
            pos++;
            n->kind = E_DISCARD;
            return n;
        }
        if (!strcmp(t->text, "global") && is_at(1, "::")) {
            pos += 2;
            n->name = ident();
            return n;
        }
        pos++;
        try_targs(&n->targs);
        return n;
    case TK_KEYWORD:
        if (is("true") || is("false")) {
            n = new_node(E_BOOL);
            n->ival = is("true");
            pos++;
            return n;
        }
        if (accept("null")) return new_node(E_NULL);
        if (accept("this")) return new_node(E_THIS);
        if (accept("base")) return new_node(E_BASE);
        if (accept("new")) return new_expression();
        if (is("typeof")) {
            pos++;
            n = new_node(E_TYPEOF);
            expect("(");
            n->type = parse_type();
            expect(")");
            return n;
        }
        if (is("sizeof")) {
            pos++;
            n = new_node(E_TYPEOF);
            expect("(");
            n->type = parse_type();
            expect(")");
            n->kind = E_INT;
            const char *s = n->type->name;
            n->ival = !strcmp(s, "long") || !strcmp(s, "ulong") || !strcmp(s, "double") ? 8
                      : !strcmp(s, "int") || !strcmp(s, "uint") || !strcmp(s, "float") ? 4
                      : !strcmp(s, "short") || !strcmp(s, "ushort") || !strcmp(s, "char") ? 2
                      : !strcmp(s, "decimal") ? 16 : 1;
            return n;
        }
        if (is("default")) {
            pos++;
            n = new_node(E_DEFAULT);
            if (accept("(")) {
                n->type = parse_type();
                expect(")");
            }
            return n;
        }
        if (is("checked") || is("unchecked")) {
            pos++;
            if (is("{")) {
                error_at(T->line, "checked block in expression");
            }
            expect("(");
            n = expr();
            expect(")");
            return n;
        }
        if (is("delegate")) { // anonymous method
            pos++;
            n = new_node(E_LAMBDA);
            if (accept("(")) parse_params(&n->params, ")");
            n->body = block();
            return n;
        }
        if (is("throw")) {
            pos++;
            n = new_node(E_THROWX);
            n->lhs = expr();
            return n;
        }
        if (is_prim_kw(t)) {
            n = new_node(E_TYPEEXPR);
            n->type = new_syn(t->text);
            pos++;
            return n;
        }
        break;
    case TK_PUNCT:
        if (is("(")) {
            if (is_lambda_start()) return lambda();
            // cast?
            int save = pos;
            pos++;
            TypeSyn *ty = parse_type_q(true);
            if (ty && accept(")")) {
                Token *nx = T;
                bool cast = false;
                if (!ty->qual && is_prim_kw(&tok[save + 1]) && !ty->args.len) cast = true;
                if (nx->kind == TK_IDENT || nx->kind == TK_INT || nx->kind == TK_REAL ||
                    nx->kind == TK_CHAR || nx->kind == TK_STRING || nx->kind == TK_INTERP)
                    cast = true;
                if (nx->kind == TK_KEYWORD && strcmp(nx->text, "as") && strcmp(nx->text, "is"))
                    cast = true;
                if (nx->kind == TK_PUNCT && (!strcmp(nx->text, "(") || !strcmp(nx->text, "!") ||
                                             !strcmp(nx->text, "~")))
                    cast = true;
                if (nx->kind == TK_PUNCT && (!strcmp(nx->text, "-") || !strcmp(nx->text, "+")) &&
                    is_prim_kw(&tok[save + 1]))
                    cast = true;
                if (ty->tuple) cast = false;
                if (cast) {
                    n = new_node(E_CAST);
                    n->type = ty;
                    n->lhs = unary();
                    return n;
                }
            }
            pos = save + 1;
            n = expr();
            if (is(",")) { // tuple
                Node *tu = new_node(E_TUPLE);
                vpush(tu->args, n);
                while (accept(",")) vpush(tu->args, expr());
                expect(")");
                return tu;
            }
            expect(")");
            return n;
        }
        if (is("[")) { // collection expression [a, b]
            n = new_node(E_ARRAYLIT);
            n->flag = true;
            pos++;
            if (!accept("]")) {
                for (;;) {
                    vpush(n->args, expr());
                    if (accept(",")) continue;
                    expect("]");
                    break;
                }
            }
            return n;
        }
        break;
    }
    error_at(t->line, "expression expected near '%s'",
             t->kind == TK_EOF ? "end of file" : t->text ? t->text : "literal");
    if (nerrors > 30) exit(1);
    pos++;
    return new_node(E_NULL);
}

static Node *postfix(Node *n) {
    for (;;) {
        if (is(".") || is("?.")) {
            bool cond = is("?.");
            pos++;
            Node *m = new_node(E_MEMBER);
            m->lhs = n;
            m->flag = cond;
            m->name = ident();
            try_targs(&m->targs);
            n = m;
            continue;
        }
        if (is("::")) {
            pos++;
            ident();
            continue;
        }
        if (is("(")) {
            pos++;
            Node *c = new_node(E_CALL);
            c->lhs = n;
            parse_args(&c->args, ")");
            n = c;
            continue;
        }
        if (is("[") || (is("?") && is_at(1, "[") )) {
            bool cond = is("?");
            if (cond) {
                // a ? [x] : y would be a conditional with a collection expression; assume ?[
                pos++;
            }
            pos++;
            Node *c = new_node(E_INDEX);
            c->lhs = n;
            c->flag = cond;
            parse_args(&c->args, "]");
            n = c;
            continue;
        }
        if (is("++") || is("--")) {
            Node *c = new_node(is("++") ? E_POSTINC : E_POSTDEC);
            pos++;
            c->lhs = n;
            n = c;
            continue;
        }
        if (is("!") && !is_at(1, "=") ) { // null-forgiving
            Token *nx = peek(1);
            if (nx->kind == TK_PUNCT && (!strcmp(nx->text, ".") || !strcmp(nx->text, ")") ||
                                         !strcmp(nx->text, ";") || !strcmp(nx->text, ",") ||
                                         !strcmp(nx->text, "[") || !strcmp(nx->text, "?."))) {
                pos++;
                continue;
            }
        }
        if (is("->")) {
            error_at(T->line, "pointers are not supported");
            pos++;
            continue;
        }
        return n;
    }
}

static Node *unary(void) {
    static const struct { const char *s; int op; } ops[] = {
        {"-", OP_NEG}, {"+", OP_PLUS}, {"!", OP_NOT}, {"~", OP_BITNOT}, {0, 0}};
    for (int i = 0; ops[i].s; i++)
        if (is(ops[i].s)) {
            Node *n = new_node(E_UNARY);
            pos++;
            n->op = ops[i].op;
            n->lhs = unary();
            // fold -literal so int.MinValue literals work
            if (n->op == OP_NEG && (n->lhs->kind == E_INT || n->lhs->kind == E_LONG)) {
                n->lhs->ival = -n->lhs->ival;
                if (n->lhs->kind == E_LONG && n->lhs->ival == -2147483648LL && !n->lhs->flag)
                    n->lhs->kind = E_INT;
                n->lhs->flag = false;
                return n->lhs;
            }
            if (n->op == OP_NEG && (n->lhs->kind == E_REAL || n->lhs->kind == E_FLOAT)) {
                n->lhs->dval = -n->lhs->dval;
                return n->lhs;
            }
            return n;
        }
    if (is("++") || is("--")) {
        Node *n = new_node(is("++") ? E_PREINC : E_PREDEC);
        pos++;
        n->lhs = unary();
        return n;
    }
    if (is_id("await")) {
        pos++;
        return unary();
    }
    if (is("^")) {
        error_at(T->line, "index-from-end (^) is not supported");
        pos++;
        return unary();
    }
    Node *n = postfix(primary());
    return n;
}

static Node *switch_expression(Node *subject) {
    // subject switch { pattern [when cond] => expr, ... }
    Node *n = new_node(E_SWITCH);
    n->lhs = subject;
    expect("{");
    while (!is("}") && T->kind != TK_EOF) {
        Node *arm = new_node(E_COND);
        arm->lhs = pattern();
        if (is_id("when")) {
            pos++;
            arm->cond = expr();
        }
        expect("=>");
        arm->rhs = expr();
        vpush(n->args, arm);
        if (!accept(",")) break;
    }
    expect("}");
    return n;
}

static Node *switch_postfix(void) {
    Node *n = unary();
    for (;;) {
        if (is("switch")) {
            pos++;
            n = switch_expression(n);
        } else if (is_id("with") && is_at(1, "{")) {
            Node *w = new_node(E_WITH);
            pos++;
            w->lhs = n;
            w->init = initializer_list();
            n = w;
        } else break;
    }
    return n;
}

static Node *binop(int op, Node *l, Node *r) {
    Node *n = new_node(E_BINARY);
    n->op = op;
    n->lhs = l;
    n->rhs = r;
    return n;
}

static Node *range_expr(void) {
    Node *n = switch_postfix();
    if (is("..")) {
        error_at(T->line, "ranges are not supported");
        pos++;
        if (!is("]") && !is(")")) switch_postfix();
    }
    return n;
}

static Node *multiplicative(void) {
    Node *n = range_expr();
    for (;;) {
        if (accept("*")) n = binop(OP_MUL, n, range_expr());
        else if (accept("/")) n = binop(OP_DIV, n, range_expr());
        else if (accept("%")) n = binop(OP_MOD, n, range_expr());
        else return n;
    }
}

static Node *additive(void) {
    Node *n = multiplicative();
    for (;;) {
        if (accept("+")) n = binop(OP_ADD, n, multiplicative());
        else if (accept("-")) n = binop(OP_SUB, n, multiplicative());
        else return n;
    }
}

static bool at_shift_right(void) {
    // `>` `>` adjacent, not `>>=`
    return is(">") && is_at(1, ">") && peek(1)->pos == T->pos + 1 && !(is_at(2, "=") && peek(2)->pos == T->pos + 2) &&
           !(is_at(2, ">=") && peek(2)->pos == T->pos + 2) && !(is_at(1, ">=") );
}

static Node *shift(void) {
    Node *n = additive();
    for (;;) {
        if (accept("<<")) n = binop(OP_SHL, n, additive());
        else if (at_shift_right()) {
            pos += 2;
            if (is(">") && T->pos == peek(-1)->pos + 1) { // >>>
                pos++;
                n = binop(OP_USHR, n, additive());
            } else n = binop(OP_SHR, n, additive());
        } else return n;
    }
}

// ---- patterns ----

static Node *primary_pattern(void) {
    Node *n;
    if (is_id("not")) {
        pos++;
        n = new_node(P_NOT);
        n->lhs = primary_pattern();
        return n;
    }
    if (is("(")) {
        int save = pos;
        pos++;
        Node *p = pattern();
        if (accept(")")) return p;
        pos = save;
    }
    if (is("<") || is("<=") || is(">") || is(">=")) {
        n = new_node(P_REL);
        n->op = is("<") ? OP_LT : is("<=") ? OP_LE : is(">") ? OP_GT : OP_GE;
        pos++;
        n->lhs = shift();
        return n;
    }
    if (is_id("var")) {
        pos++;
        n = new_node(P_VAR);
        if (is_id("_")) pos++;
        else n->name = ident();
        return n;
    }
    if (is_id("_") && !is_at(1, ".")) {
        pos++;
        return new_node(P_ANY);
    }
    if (is("{")) {
        n = new_node(P_PROP);
        goto props;
    }
    // a type pattern (Type, Type name, Type { ... }) or a constant
    {
        int save = pos;
        bool old = quiet;
        quiet = true;
        TypeSyn *ty = (T->kind == TK_IDENT || is_prim_kw(T)) ? parse_type_q(true) : NULL;
        quiet = old;
        if (ty && !ty->nullable) {
            if (T->kind == TK_IDENT && !is_id("and") && !is_id("or") && !is_id("when")) {
                n = new_node(P_TYPE);
                n->type = ty;
                n->name = ident();
                return n;
            }
            if (is("{")) {
                n = new_node(P_PROP);
                n->type = ty;
                goto props;
            }
            // `Type` alone: a type pattern if it can't be a constant
            if (is_prim_kw(&tok[save]) || is("=>") || is(")") || is(":") || is(",") ||
                is_id("when") || is_id("and") || is_id("or") || is("}") || is("]") || is(";") ||
                is("&&") || is("||") || is("?")) {
                // could still be an enum constant like Color.Red: decided in gen
                n = new_node(P_TYPE);
                n->type = ty;
                n->flag = true; // maybe a constant
                pos = pos;
                Node *c = new_node(P_CONST);
                int end = pos;
                pos = save;
                c->lhs = shift();
                if (pos != end) { // not the same extent: treat as constant
                    return c;
                }
                n->lhs = c->lhs;
                return n;
            }
        }
        pos = save;
    }
    n = new_node(P_CONST);
    n->lhs = shift();
    return n;
props:
    expect("{");
    while (!is("}") && T->kind != TK_EOF) {
        Node *m = new_node(E_INITOBJ);
        m->name = ident();
        while (accept(".")) m->name = fmt("%s.%s", m->name, ident());
        expect(":");
        m->rhs = pattern();
        vpush(n->args, m);
        if (!accept(",")) break;
    }
    expect("}");
    if (T->kind == TK_IDENT && !is_id("and") && !is_id("or") && !is_id("when")) n->name = ident();
    return n;
}

static Node *pattern_and(void) {
    Node *n = primary_pattern();
    while (is_id("and")) {
        pos++;
        Node *a = new_node(P_AND);
        a->lhs = n;
        a->rhs = primary_pattern();
        n = a;
    }
    return n;
}

static Node *pattern(void) {
    Node *n = pattern_and();
    while (is_id("or")) {
        pos++;
        Node *a = new_node(P_OR);
        a->lhs = n;
        a->rhs = pattern_and();
        n = a;
    }
    return n;
}

static Node *relational(void) {
    Node *n = shift();
    for (;;) {
        if (is("<") || is("<=") || (is(">") && !at_shift_right()) || is(">=")) {
            int op = is("<") ? OP_LT : is("<=") ? OP_LE : is(">") ? OP_GT : OP_GE;
            pos++;
            n = binop(op, n, shift());
        } else if (is("is")) {
            pos++;
            Node *m = new_node(E_IS);
            m->lhs = n;
            m->rhs = pattern();
            n = m;
        } else if (is("as")) {
            pos++;
            Node *m = new_node(E_AS);
            m->lhs = n;
            m->type = parse_type_q(true);
            if (!m->type) error_at(m->line, "type expected after as");
            n = m;
        } else return n;
    }
}

static Node *equality(void) {
    Node *n = relational();
    for (;;) {
        if (accept("==")) n = binop(OP_EQ, n, relational());
        else if (accept("!=")) n = binop(OP_NE, n, relational());
        else return n;
    }
}

static Node *bit_and(void) {
    Node *n = equality();
    while (is("&") ) {
        pos++;
        n = binop(OP_AND, n, equality());
    }
    return n;
}
static Node *bit_xor(void) {
    Node *n = bit_and();
    while (accept("^")) n = binop(OP_XOR, n, bit_and());
    return n;
}
static Node *bit_or(void) {
    Node *n = bit_xor();
    while (accept("|")) n = binop(OP_OR, n, bit_xor());
    return n;
}
static Node *logand(void) {
    Node *n = bit_or();
    while (accept("&&")) n = binop(OP_LAND, n, bit_or());
    return n;
}
static Node *logor(void) {
    Node *n = logand();
    while (accept("||")) n = binop(OP_LOR, n, logand());
    return n;
}
static Node *coalesce(void) {
    Node *n = logor();
    if (accept("??")) n = binop(OP_COALESCE, n, coalesce());
    return n;
}

static Node *conditional(void) {
    Node *n = coalesce();
    if (is("?")) {
        pos++;
        Node *c = new_node(E_COND);
        c->cond = n;
        c->lhs = assignment();
        expect(":");
        c->rhs = assignment();
        return c;
    }
    return n;
}

static Node *assignment(void) {
    if (is_lambda_start()) return lambda();
    Node *n = conditional();
    static const struct { const char *s; int op; } ops[] = {
        {"=", 0}, {"+=", OP_ADD}, {"-=", OP_SUB}, {"*=", OP_MUL}, {"/=", OP_DIV},
        {"%=", OP_MOD}, {"&=", OP_AND}, {"|=", OP_OR}, {"^=", OP_XOR}, {"<<=", OP_SHL},
        {"?" "?=", OP_COALESCE}, {0, 0}};
    for (int i = 0; ops[i].s; i++)
        if (is(ops[i].s)) {
            Node *a = new_node(E_ASSIGN);
            pos++;
            a->op = ops[i].op;
            a->lhs = n;
            if (a->op == 0 && is("ref")) pos++;
            a->rhs = is("{") ? initializer_list() : assignment();
            return a;
        }
    // >>= is lexed as > >=
    if (is(">") && is_at(1, ">=") && peek(1)->pos == T->pos + 1) {
        Node *a = new_node(E_ASSIGN);
        pos += 2;
        a->op = OP_SHR;
        a->lhs = n;
        a->rhs = assignment();
        return a;
    }
    return n;
}

static Node *expr(void) {
    return assignment();
}

// $"...{expr,align:format}..." -> E_INTERP with string and hole parts
static Node *parse_interp(Token *t) {
    Node *n = new_node(E_INTERP);
    n->line = t->line;
    const char *s = t->str, *end = s + t->len;
    VEC(char) lit = {0};
    while (s < end) {
        if (*s == '{' && s[1] == '{') {
            vpush(lit, '{');
            s += 2;
            continue;
        }
        if (*s == '}' && s[1] == '}') {
            vpush(lit, '}');
            s += 2;
            continue;
        }
        if (*s == '{') {
            if (lit.len) {
                Node *p = new_node(E_STRING);
                if (t->verbatim) {
                    p->str = xstrndup(lit.data, lit.len);
                    p->len = lit.len;
                } else p->str = unescape(lit.data, lit.len, &p->len, t->line);
                vpush(n->args, p);
                lit.len = 0;
            }
            // find the end of the hole: depth, strings
            const char *h = ++s;
            int depth = 0;
            const char *colon = NULL, *comma = NULL;
            while (s < end) {
                if (*s == '"' || *s == '\'') {
                    char q = *s++;
                    while (s < end && *s != q) {
                        if (*s == '\\') s++;
                        s++;
                    }
                    s++;
                    continue;
                }
                if (*s == '(' || *s == '[' || *s == '{') depth++;
                else if (*s == ')' || *s == ']') depth--;
                else if (*s == '}') {
                    if (depth == 0) break;
                    depth--;
                } else if (*s == ':' && depth == 0 && !colon) {
                    // `?:` inside a hole needs parentheses in C#
                    if (s[1] != ':') colon = s;
                } else if (*s == ',' && depth == 0 && !colon && !comma) comma = s;
                s++;
            }
            const char *eend = comma ? comma : colon ? colon : s;
            Node *hole = new_node(E_HOLE);
            char *code = xstrndup(h, eend - h);
            int sub_n;
            Token *sub = lex(code, &sub_n);
            for (int i = 0; i < sub_n; i++) sub[i].line = t->line;
            Token *st = tok;
            int sp = pos, sn = ntok;
            tok = sub, pos = 0, ntok = sub_n;
            hole->lhs = expr();
            if (T->kind != TK_EOF) error_at(t->line, "bad interpolation hole '%s'", code);
            tok = st, pos = sp, ntok = sn;
            if (comma) {
                const char *ae = colon ? colon : s;
                hole->flag = true;
                hole->ival = strtol(xstrndup(comma + 1, ae - comma - 1), 0, 10);
            }
            if (colon) hole->str = xstrndup(colon + 1, s - colon - 1);
            vpush(n->args, hole);
            if (s < end) s++;
            continue;
        }
        if (*s == '\\' && !t->verbatim && s + 1 < end) {
            vpush(lit, *s++);
            vpush(lit, *s++);
            continue;
        }
        if (t->verbatim && *s == '"' && s[1] == '"') {
            vpush(lit, '"');
            s += 2;
            continue;
        }
        vpush(lit, *s++);
    }
    if (lit.len || !n->args.len) {
        Node *p = new_node(E_STRING);
        if (t->verbatim) {
            p->str = xstrndup(lit.data ? lit.data : "", lit.len);
            p->len = lit.len;
        } else p->str = unescape(lit.data ? lit.data : "", lit.len, &p->len, t->line);
        vpush(n->args, p);
    }
    return n;
}

// ---------------- statements ----------------

static Node *block(void) {
    Node *n = new_node(S_BLOCK);
    expect("{");
    while (!is("}") && T->kind != TK_EOF) {
        int before = pos;
        vpush(n->args, statement());
        if (pos == before) pos++;
    }
    expect("}");
    return n;
}

static Node *local_function(TypeSyn *ret, int mods);

// Is this a local declaration: Type name [= , ;] ?
static Node *try_declaration(bool allow_fn) {
    int save = pos;
    int mods = 0;
    while (is("const") || is_id("static") || is("static") || is_id("async") || is("unsafe")) {
        if (is("const")) mods |= M_CONST;
        if (is("static") || is_id("static")) mods |= M_STATIC;
        pos++;
    }
    if (is("ref") ) pos++;
    TypeSyn *ty = NULL;
    if (is_id("var") && peek(1)->kind == TK_IDENT) {
        ty = new_syn("var");
        ty->is_var = true;
        pos++;
    } else if (is_id("var") && is_at(1, "(")) { // var (a, b) = ...
        error_at(T->line, "deconstruction is not supported");
        pos = save;
        return NULL;
    } else {
        bool old = quiet;
        quiet = true;
        ty = parse_type_q(true);
        quiet = old;
    }
    if (ty && T->kind == TK_IDENT) {
        Token *nx = peek(1);
        if (nx->kind == TK_PUNCT && (!strcmp(nx->text, "=") || !strcmp(nx->text, ";") ||
                                     !strcmp(nx->text, ","))) {
            Node *n = new_node(S_VAR);
            n->type = ty;
            n->flag = (mods & M_CONST) != 0;
            for (;;) {
                Node *v = new_node(E_NAME);
                v->name = ident();
                if (accept("=")) {
                    if (is("ref")) pos++;
                    v->rhs = is("{") ? initializer_list() : expr();
                }
                vpush(n->args, v);
                if (!accept(",")) break;
            }
            return n;
        }
        if (allow_fn && nx->kind == TK_PUNCT && (!strcmp(nx->text, "(") || !strcmp(nx->text, "<"))) {
            // a local function, if the parameter list is followed by { or =>
            int s2 = pos;
            pos++;
            if (is("<")) {
                SynVec tmp = {0};
                if (!parse_targs(&tmp)) {
                    pos = save;
                    return NULL;
                }
            }
            if (is("(")) {
                int depth = 0;
                do {
                    if (is("(")) depth++;
                    else if (is(")")) depth--;
                    pos++;
                } while (depth > 0 && T->kind != TK_EOF);
                bool fn = is("{") || is("=>") || is_id("where");
                pos = s2;
                if (fn) return local_function(ty, mods);
            }
        }
    }
    pos = save;
    return NULL;
}

static Node *local_function(TypeSyn *ret, int mods) {
    Node *n = new_node(S_LOCALFN);
    Member *m = xcalloc(1, sizeof(Member));
    m->kind = K_METHOD;
    m->mods = mods | M_PRIVATE;
    m->type = ret;
    m->line = T->line;
    m->name = ident();
    if (is("<")) {
        pos++;
        for (;;) {
            vpush(m->tparams, ident());
            if (accept(",")) continue;
            expect(">");
            break;
        }
    }
    expect("(");
    parse_params(&m->params, ")");
    parse_constraints(&m->cons_names, &m->cons_types);
    if (accept("=>")) {
        m->body = expr();
        m->expr_body = true;
        expect(";");
    } else m->body = block();
    n->fn = m;
    n->name = m->name;
    return n;
}

static Node *expression_statement(void) {
    Node *n = new_node(S_EXPR);
    n->lhs = expr();
    expect(";");
    return n;
}

static Node *switch_statement(void) {
    Node *n = new_node(S_SWITCH);
    pos++;
    expect("(");
    n->lhs = expr();
    expect(")");
    expect("{");
    while (!is("}") && T->kind != TK_EOF) {
        // a section: labels then statements
        Node *sec = new_node(S_BLOCK);
        while (is("case") || is("default")) {
            if (accept("default")) {
                expect(":");
                Node *l = new_node(P_ANY);
                l->flag = true; // default
                vpush(sec->list2, l);
                continue;
            }
            pos++;
            Node *p = pattern();
            Node *l = new_node(E_COND);
            l->lhs = p;
            if (is_id("when")) {
                pos++;
                l->cond = expr();
            }
            expect(":");
            vpush(sec->list2, l);
        }
        if (!sec->list2.len) {
            error_at(T->line, "case expected");
            pos++;
            continue;
        }
        while (!is("case") && !is("default") && !is("}") && T->kind != TK_EOF) {
            if (is("default") && is_at(1, "(")) break;
            int before = pos;
            vpush(sec->args, statement());
            if (pos == before) pos++;
        }
        vpush(n->args, sec);
    }
    expect("}");
    return n;
}

static Node *embedded_statement(void) {
    return statement();
}

static Node *statement(void) {
    Node *n;
    skip_attributes();
    if (is("{")) return block();
    if (accept(";")) return new_node(S_EMPTY);
    if (T->kind == TK_IDENT && is_at(1, ":") && !is_at(1, "::")) {
        n = new_node(S_LABEL);
        n->name = ident();
        pos++;
        n->lhs = statement();
        return n;
    }
    if (is("if")) {
        n = new_node(S_IF);
        pos++;
        expect("(");
        n->cond = expr();
        expect(")");
        n->body = embedded_statement();
        if (accept("else")) n->els = embedded_statement();
        return n;
    }
    if (is("while")) {
        n = new_node(S_WHILE);
        pos++;
        expect("(");
        n->cond = expr();
        expect(")");
        n->body = embedded_statement();
        return n;
    }
    if (is("do")) {
        n = new_node(S_DO);
        pos++;
        n->body = embedded_statement();
        expect("while");
        expect("(");
        n->cond = expr();
        expect(")");
        expect(";");
        return n;
    }
    if (is("for")) {
        n = new_node(S_FOR);
        pos++;
        expect("(");
        if (!is(";")) {
            Node *d = try_declaration(false);
            if (d) n->init = d;
            else {
                Node *b = new_node(S_BLOCK);
                for (;;) {
                    Node *e = new_node(S_EXPR);
                    e->lhs = expr();
                    vpush(b->args, e);
                    if (!accept(",")) break;
                }
                n->init = b;
            }
        }
        expect(";");
        if (!is(";")) n->cond = expr();
        expect(";");
        if (!is(")")) {
            for (;;) {
                vpush(n->list2, expr());
                if (!accept(",")) break;
            }
        }
        expect(")");
        n->body = embedded_statement();
        return n;
    }
    if (is("foreach") || (is_id("await") && is_at(1, "foreach"))) {
        if (is_id("await")) pos++;
        n = new_node(S_FOREACH);
        pos++;
        expect("(");
        if (is_id("var") && peek(1)->kind == TK_IDENT) {
            pos++;
            n->type = new_syn("var");
            n->type->is_var = true;
        } else if (is_id("var") && is_at(1, "(")) {
            error_at(T->line, "deconstruction in foreach is not supported");
            n->type = new_syn("var");
            n->type->is_var = true;
            pos++;
            while (!is("in") && T->kind != TK_EOF) pos++;
            n->name = "_";
            goto in;
        } else n->type = parse_type();
        n->name = ident();
    in:
        expect("in");
        n->lhs = expr();
        expect(")");
        n->body = embedded_statement();
        return n;
    }
    if (is("switch")) return switch_statement();
    if (is("break")) {
        pos++;
        expect(";");
        return new_node(S_BREAK);
    }
    if (is("continue")) {
        pos++;
        expect(";");
        return new_node(S_CONTINUE);
    }
    if (is("goto")) {
        n = new_node(S_GOTO);
        pos++;
        if (accept("case")) {
            n->lhs = expr();
        } else if (accept("default")) {
            n->flag = true;
        } else n->name = ident();
        expect(";");
        return n;
    }
    if (is("return")) {
        n = new_node(S_RETURN);
        pos++;
        if (!is(";")) n->lhs = expr();
        expect(";");
        return n;
    }
    if (is_id("yield") && (is_at(1, "return") || is_at(1, "break"))) {
        pos++;
        if (accept("break")) {
            expect(";");
            return new_node(S_YIELDBREAK);
        }
        pos++;
        n = new_node(S_YIELD);
        n->lhs = expr();
        expect(";");
        return n;
    }
    if (is("throw")) {
        n = new_node(S_THROW);
        pos++;
        if (!is(";")) n->lhs = expr();
        expect(";");
        return n;
    }
    if (is("try")) {
        n = new_node(S_TRY);
        pos++;
        n->body = block();
        while (is("catch")) {
            Node *c = new_node(S_BLOCK);
            pos++;
            if (accept("(")) {
                c->type = parse_type();
                if (T->kind == TK_IDENT) c->name = ident();
                expect(")");
            }
            if (is_id("when")) {
                pos++;
                expect("(");
                c->cond = expr();
                expect(")");
            }
            c->body = block();
            vpush(n->list2, c);
        }
        if (accept("finally")) n->els = block();
        return n;
    }
    if (is("checked") || is("unchecked")) {
        if (is_at(1, "{")) {
            pos++;
            return block();
        }
    }
    if (is("lock")) {
        pos++;
        expect("(");
        expr();
        expect(")");
        return embedded_statement();
    }
    if (is("using") && is_at(1, "(")) {
        n = new_node(S_USING);
        pos++;
        expect("(");
        Node *d = try_declaration(false);
        if (d) n->init = d;
        else n->lhs = expr();
        expect(")");
        n->body = embedded_statement();
        return n;
    }
    if ((is("using") || (is_id("await") && is_at(1, "using")))) {
        // using var x = ...;  (disposed at the end of the block)
        if (is_id("await")) pos++;
        pos++;
        n = new_node(S_USING);
        n->init = try_declaration(false);
        if (!n->init) error_at(n->line, "declaration expected after using");
        expect(";");
        n->flag = true;
        return n;
    }
    if (T->kind == TK_IDENT || T->kind == TK_KEYWORD) {
        if (!is("new") && !is("this") && !is("base") && !is("null") && !is("true") &&
            !is("false") && !is("typeof") && !is("default") && !is("checked")) {
            Node *d = try_declaration(true);
            if (d) {
                if (d->kind == S_VAR) expect(";");
                return d;
            }
        }
    }
    return expression_statement();
}

// ---------------- declarations ----------------

static void parse_params(ParamVec *out, const char *close) {
    if (accept(close)) return;
    for (;;) {
        skip_attributes();
        Param *p = xcalloc(1, sizeof(Param));
        for (;;) {
            if (accept("ref")) p->mod = 1;
            else if (accept("out")) p->mod = 2;
            else if (accept("params")) p->mod = 3;
            else if (accept("this")) p->mod = 4;
            else if (accept("in")) p->mod = 5;
            else if (is_id("scoped") && peek(1)->kind != TK_PUNCT) pos++;
            else break;
        }
        p->type = parse_type();
        p->name = ident();
        if (accept("=")) p->def = expr();
        vpush(*out, p);
        if (accept(",")) continue;
        expect(close);
        return;
    }
}

static void parse_tparams(StrVec *out) {
    if (!accept("<")) return;
    for (;;) {
        skip_attributes();
        if (is("in") || is("out")) pos++;
        vpush(*out, ident());
        if (accept(",")) continue;
        expect(">");
        return;
    }
}

static void parse_constraints(StrVec *names, SynVec *types) {
    while (is_id("where")) {
        pos++;
        char *n = ident();
        expect(":");
        bool first = true;
        for (;;) {
            if (is("class") || is("struct") || is_id("notnull") || is_id("unmanaged") || is_id("default")) {
                pos++;
                if (is("?")) pos++;
            } else if (is("new")) {
                pos++;
                expect("(");
                expect(")");
            } else {
                TypeSyn *t = parse_type();
                if (first && names) {
                    vpush(*names, n);
                    vpush(*types, t);
                    first = false;
                }
            }
            if (!accept(",")) break;
        }
    }
}

static void skip_constraints(void) {
    while (is_id("where")) {
        pos++;
        while (!is("{") && !is(";") && !is("=>") && !is_id("where") && T->kind != TK_EOF) {
            if (is("(")) { // new()
                pos++;
                expect(")");
                continue;
            }
            pos++;
        }
    }
}

static Node *expr_body_or_block(bool *expr_body) {
    if (accept("=>")) {
        *expr_body = true;
        Node *e = expr();
        expect(";");
        return e;
    }
    *expr_body = false;
    if (is("{")) return block();
    expect(";");
    return NULL;
}

static void parse_accessors(Member *m) {
    expect("{");
    while (!is("}") && T->kind != TK_EOF) {
        modifiers();
        bool init = false;
        bool get = is_id("get");
        if (is_id("init")) init = true;
        if (!get && !is_id("set") && !init) {
            error_at(T->line, "get or set expected");
            pos++;
            continue;
        }
        pos++;
        Node *body = NULL;
        bool eb = false;
        if (is("{") || is("=>")) body = expr_body_or_block(&eb);
        else expect(";");
        if (get) {
            m->has_get = true;
            m->get = body;
            m->get_expr = eb;
        } else {
            m->has_set = true;
            m->set = body;
            m->set_expr = eb;
            m->init_only = init;
        }
    }
    expect("}");
    m->auto_prop = (m->has_get && !m->get) && (!m->has_set || !m->set);
}

static Decl *type_declaration(int mods, const char *ns, Decl *outer, Usings *us);

static void class_body(Decl *d, Usings *us) {
    expect("{");
    while (!is("}") && T->kind != TK_EOF) {
        int line = T->line;
        int mods = modifiers();
        if (is("class") || is("struct") || is("interface") || is("enum") || is("delegate") ||
            (is_id("record") && (peek(1)->kind == TK_IDENT || is_at(1, "class") || is_at(1, "struct")))) {
            Decl *n = type_declaration(mods, d->ns, d, us);
            if (n) vpush(d->nested, n);
            continue;
        }
        Member *m = xcalloc(1, sizeof(Member));
        m->mods = mods;
        m->line = line;
        m->owner = d;
        if (is("~")) { // finalizer: ignored
            pos++;
            ident();
            expect("(");
            expect(")");
            bool eb;
            expr_body_or_block(&eb);
            continue;
        }
        if (is_id("event")) pos++; // treat events as fields/properties
        if (is("event")) {
            pos++;
        }
        // constructor
        if (T->kind == TK_IDENT && !strcmp(T->text, d->name) && is_at(1, "(")) {
            pos++;
            m->kind = (mods & M_STATIC) ? K_SCTOR : K_CTOR;
            m->name = d->name;
            expect("(");
            parse_params(&m->params, ")");
            if (accept(":")) {
                if (accept("base")) m->ctor_call = 1;
                else if (accept("this")) m->ctor_call = 2;
                else error_at(T->line, "base or this expected");
                expect("(");
                parse_args(&m->ctor_args, ")");
            }
            m->body = expr_body_or_block(&m->expr_body);
            vpush(d->members, m);
            continue;
        }
        if (is("implicit") || is("explicit")) {
            pos++;
            expect("operator");
            m->kind = K_CONVERSION;
            m->type = parse_type();
            m->name = "op_Implicit";
            expect("(");
            parse_params(&m->params, ")");
            m->body = expr_body_or_block(&m->expr_body);
            vpush(d->members, m);
            continue;
        }
        if (d->kind == D_ENUM) {
            error_at(line, "unexpected token in enum");
            pos++;
            continue;
        }
        m->type = parse_type();
        if (is("operator")) {
            pos++;
            m->kind = K_OPERATOR;
            Token *t = T;
            pos++;
            static const char *names[][2] = {
                {"+", "op_Addition"}, {"-", "op_Subtraction"}, {"*", "op_Multiply"},
                {"/", "op_Division"}, {"%", "op_Modulus"}, {"==", "op_Equality"},
                {"!=", "op_Inequality"}, {"<", "op_LessThan"}, {">", "op_GreaterThan"},
                {"<=", "op_LessThanOrEqual"}, {">=", "op_GreaterThanOrEqual"},
                {"!", "op_LogicalNot"}, {"++", "op_Increment"}, {"--", "op_Decrement"},
                {"&", "op_BitwiseAnd"}, {"|", "op_BitwiseOr"}, {"^", "op_ExclusiveOr"},
                {"~", "op_OnesComplement"}, {"true", "op_True"}, {"false", "op_False"},
                {"<<", "op_LeftShift"}, {0, 0}};
            m->name = NULL;
            for (int i = 0; names[i][0]; i++)
                if (t->text && !strcmp(t->text, names[i][0])) m->name = (char *)names[i][1];
            if (!m->name) {
                error_at(line, "unsupported operator");
                m->name = "op_Unknown";
            }
            expect("(");
            parse_params(&m->params, ")");
            if (m->params.len == 1 && !strcmp(m->name, "op_Subtraction")) m->name = "op_UnaryNegation";
            if (m->params.len == 1 && !strcmp(m->name, "op_Addition")) m->name = "op_UnaryPlus";
            m->body = expr_body_or_block(&m->expr_body);
            vpush(d->members, m);
            continue;
        }
        if (is("this")) { // indexer
            pos++;
            m->kind = K_INDEXER;
            m->name = "Item";
            expect("[");
            parse_params(&m->params, "]");
            if (is("=>")) {
                pos++;
                m->has_get = true;
                m->get = expr();
                m->get_expr = true;
                expect(";");
            } else parse_accessors(m);
            vpush(d->members, m);
            continue;
        }
        // explicit interface implementation: IFoo.Bar -> Bar
        m->name = ident();
        while (is(".") && peek(1)->kind == TK_IDENT) {
            pos++;
            m->name = ident();
        }
        if (is("<") || is("(")) {
            m->kind = K_METHOD;
            parse_tparams(&m->tparams);
            expect("(");
            parse_params(&m->params, ")");
            parse_constraints(&m->cons_names, &m->cons_types);
            m->body = expr_body_or_block(&m->expr_body);
            vpush(d->members, m);
            continue;
        }
        if (is("{")) {
            m->kind = K_PROPERTY;
            parse_accessors(m);
            if (accept("=")) {
                m->init = is("{") ? initializer_list() : expr();
                expect(";");
            }
            vpush(d->members, m);
            continue;
        }
        if (is("=>")) {
            pos++;
            m->kind = K_PROPERTY;
            m->has_get = true;
            m->get = expr();
            m->get_expr = true;
            expect(";");
            vpush(d->members, m);
            continue;
        }
        // fields: Type a = 1, b;
        for (;;) {
            m->kind = (mods & M_CONST) ? K_CONST : K_FIELD;
            if (accept("=")) m->init = is("{") ? initializer_list() : expr();
            vpush(d->members, m);
            if (!accept(",")) break;
            Member *m2 = xcalloc(1, sizeof(Member));
            *m2 = *m;
            m2->init = NULL;
            m2->name = ident();
            m = m2;
        }
        expect(";");
    }
    expect("}");
    accept(";");
}

static Decl *type_declaration(int mods, const char *ns, Decl *outer, Usings *us) {
    Decl *d = xcalloc(1, sizeof(Decl));
    d->mods = mods;
    d->ns = (char *)ns;
    d->outer = outer;
    d->usings = us;
    d->line = T->line;
    d->file = cur_file;
    if (is_id("record")) {
        pos++;
        d->kind = D_RECORD;
        if (accept("struct")) d->kind = D_RECORD; // record struct: treated as a record class
        else accept("class");
    } else if (accept("class")) d->kind = D_CLASS;
    else if (accept("struct")) d->kind = D_STRUCT;
    else if (accept("interface")) d->kind = D_INTERFACE;
    else if (accept("enum")) d->kind = D_ENUM;
    else if (accept("delegate")) {
        d->kind = D_DELEGATE;
        d->ret = parse_type();
        d->name = ident();
        parse_tparams(&d->tparams);
        expect("(");
        parse_params(&d->params, ")");
        skip_constraints();
        expect(";");
        return d;
    }
    d->name = ident();
    parse_tparams(&d->tparams);
    if (d->kind == D_RECORD && is("(")) {
        pos++;
        parse_params(&d->params, ")");
    }
    if (accept(":")) {
        for (;;) {
            TypeSyn *b = parse_type();
            vpush(d->bases, b);
            if (is("(")) { // record base arguments: Base(args)
                Node *tmp = new_node(E_CALL);
                pos++;
                parse_args(&tmp->args, ")");
                d->base_args = tmp;
            }
            if (!accept(",")) break;
        }
    }
    parse_constraints(&d->cons_names, &d->cons_types);
    if (d->kind == D_ENUM) {
        expect("{");
        int64_t next = 0;
        (void)next;
        while (!is("}") && T->kind != TK_EOF) {
            skip_attributes();
            Member *m = xcalloc(1, sizeof(Member));
            m->kind = K_ENUMVAL;
            m->line = T->line;
            m->name = ident();
            m->owner = d;
            if (accept("=")) m->init = expr();
            vpush(d->members, m);
            if (!accept(",")) break;
        }
        expect("}");
        accept(";");
        return d;
    }
    if (d->kind == D_RECORD && accept(";")) return d;
    class_body(d, us);
    return d;
}

static void namespace_body(const char *ns, Usings *us, DeclVec *out, bool file_scoped, Node *top);

static void using_directive(Usings *us) {
    // at "using"
    pos++;
    if (accept("static")) {
        TypeSyn *t = parse_type();
        char *s = t->name;
        for (TypeSyn *q = t->qual; q; q = q->qual) s = fmt("%s.%s", q->name, s);
        vpush(us->static_usings, s);
        expect(";");
        return;
    }
    if (T->kind == TK_IDENT && is_at(1, "=")) {
        char *name = ident();
        pos++;
        TypeSyn *t = parse_type();
        vpush(us->alias_names, name);
        vpush(us->alias_types, t);
        expect(";");
        return;
    }
    char *s = ident();
    while (accept(".")) s = fmt("%s.%s", s, ident());
    vpush(us->usings, s);
    expect(";");
}

static Usings *copy_usings(Usings *u) {
    Usings *n = xcalloc(1, sizeof(Usings));
    for (int i = 0; i < u->usings.len; i++) vpush(n->usings, u->usings.data[i]);
    for (int i = 0; i < u->alias_names.len; i++) {
        vpush(n->alias_names, u->alias_names.data[i]);
        vpush(n->alias_types, u->alias_types.data[i]);
    }
    for (int i = 0; i < u->static_usings.len; i++) vpush(n->static_usings, u->static_usings.data[i]);
    return n;
}

static Node *top_statements; // top-level statements of the program
static Usings *top_usings;

static void namespace_body(const char *ns, Usings *us, DeclVec *out, bool file_scoped, Node *top) {
    while (T->kind != TK_EOF && !(is("}") && !file_scoped)) {
        if (is_id("global") && is_at(1, "using")) pos++;
        if (is("using") && !is_at(1, "(") && !(is_at(1, "var"))) {
            using_directive(us);
            continue;
        }
        if (is_id("extern") || (is("extern") && is_id_at(1, "alias"))) {
            skip_to_sync();
            continue;
        }
        if (is("namespace")) {
            pos++;
            char *name = ident();
            while (accept(".")) name = fmt("%s.%s", name, ident());
            char *full = ns[0] ? fmt("%s.%s", ns, name) : name;
            Usings *inner = copy_usings(us);
            vpush(inner->usings, full);
            if (accept(";")) {
                namespace_body(full, inner, out, true, top);
                return;
            }
            expect("{");
            namespace_body(full, inner, out, false, top);
            expect("}");
            continue;
        }
        int save = pos;
        int mods = modifiers();
        if (is("class") || is("struct") || is("interface") || is("enum") || is("delegate") ||
            (is_id("record") && (peek(1)->kind == TK_IDENT || is_at(1, "class") || is_at(1, "struct")))) {
            Decl *d = type_declaration(mods, ns, NULL, us);
            if (d) vpush(*out, d);
            continue;
        }
        pos = save;
        if (!top) {
            error_at(T->line, "type declaration expected");
            skip_to_sync();
            continue;
        }
        // a top-level statement
        int before = pos;
        vpush(top->args, statement());
        top_usings = us;
        if (pos == before) pos++;
    }
}

void parse_file(const char *file, const char *src, DeclVec *out) {
    cur_file = file;
    src_text = src;
    tok = lex(src, &ntok);
    pos = 0;
    Usings *us = xcalloc(1, sizeof(Usings));
    // implicit global usings (like the .NET SDK's ImplicitUsings)
    vpush(us->usings, "System");
    vpush(us->usings, "System.Collections.Generic");
    vpush(us->usings, "System.Linq");
    vpush(us->usings, "System.Text");
    vpush(us->usings, "System.IO");
    if (!top_statements) {
        top_statements = xcalloc(1, sizeof(Node));
        top_statements->kind = S_BLOCK;
    }
    namespace_body("", us, out, true, top_statements);
    if (T->kind != TK_EOF) error_at(T->line, "unexpected '%s'", T->text);
    if (top_statements->args.len && top_usings) {
        // class Program { static void Main(string[] args) { ... } }
        bool exists = false;
        for (int i = 0; i < out->len; i++)
            if (out->data[i]->name && !strcmp(out->data[i]->name, "Program") && !out->data[i]->ns[0])
                exists = true;
        Decl *d = xcalloc(1, sizeof(Decl));
        d->kind = D_CLASS;
        d->mods = M_STATIC | M_PARTIAL;
        d->name = exists ? "$Program" : "Program";
        d->ns = "";
        d->usings = top_usings;
        d->file = file;
        d->line = top_statements->args.data[0]->line;
        Member *m = xcalloc(1, sizeof(Member));
        m->kind = K_METHOD;
        m->mods = M_STATIC | M_PRIVATE;
        m->name = "Main";
        m->line = d->line;
        m->type = xcalloc(1, sizeof(TypeSyn));
        m->type->name = "void";
        Param *p = xcalloc(1, sizeof(Param));
        p->name = "args";
        p->type = xcalloc(1, sizeof(TypeSyn));
        p->type->name = "string";
        p->type->arrays = 1;
        p->type->rank = 1;
        vpush(m->params, p);
        m->body = top_statements;
        m->owner = d;
        vpush(d->members, m);
        vpush(*out, d);
        top_statements = NULL;
        top_usings = NULL;
    }
}
