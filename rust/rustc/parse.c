// The parser: tokens to an AST (rustc.h describes the nodes). Macros the
// compiler knows (println!, vec!, assert_eq!...) are expanded here, some by
// parsing a small Rust template with the macro's arguments spliced in.
//
// Node fields by kind:
//   E_INT ival suffix | E_FLOAT fval suffix | E_STR/E_BSTR str slen | E_CHAR ival | E_BOOL ival
//   E_PATH path | E_TUPLE list | E_ARRAY list | E_ARRAY_REP a=value b=count
//   E_STRUCT path list=FieldInit a=base | E_CALL a list | E_METHOD a name list list2=turbofish types
//   E_FIELD a name | E_INDEX a b | E_UNARY op a | E_DEREF a | E_REF a (NF_MUT)
//   E_BINARY op a b | E_AND/E_OR a b | E_ASSIGN a b | E_OPASSIGN op a b | E_CAST a b=type
//   E_BLOCK list=stmts a=tail name=label | E_IF a=cond b=then c=else | E_LET a=pat b=expr
//   E_WHILE a=cond b=body name | E_LOOP b name | E_FOR a=pat b=iter c=body name
//   E_MATCH a list=MatchArm | E_BREAK name a | E_CONTINUE name | E_RETURN a
//   E_CLOSURE fn (NF_MOVE) | E_RANGE a b (NF_INCLUSIVE) | E_TRY a
//   E_FORMAT op=FMT_* list=args list2=FmtPiece a=write target
//   S_LET a=pat b=type c=init list=[else block] | S_EXPR a | S_SEMI a | S_ITEM item
//   P_BIND name (NF_MUT/NF_REF) a=sub | P_LIT a | P_RANGE a b | P_TUPLE list | P_PATH path
//   P_TSTRUCT path list | P_STRUCT path list=FieldPat (flags 1: has ..) | P_REF a | P_OR list | P_SLICE list
//   T_PATH path | T_REF a | T_PTR a | T_TUPLE list | T_ARRAY a b | T_SLICE a | T_FN list a
//   T_IMPL list=Path | T_DYN list=Path
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "rustc.h"

typedef struct Parser {
    Token *t;
    int pos, n;
    SrcFile *file;
    int next_id;
    Node **splice;  // template parsing: $0, $1... stand for these nodes
    int nsplice;
    Module *mod;
    const char *dir;  // where `mod x;` files are
    bool mod_rs;      // this file owns its directory (main.rs, lib.rs, mod.rs)
} Parser;

static const char *K_fn, *K_let, *K_mut, *K_if, *K_else, *K_while, *K_loop, *K_for, *K_in, *K_match,
    *K_return, *K_break, *K_continue, *K_struct, *K_enum, *K_impl, *K_trait, *K_pub, *K_use, *K_mod,
    *K_const, *K_static, *K_type, *K_as, *K_ref, *K_move, *K_true, *K_false, *K_self, *K_Self, *K_super,
    *K_crate, *K_where, *K_unsafe, *K_extern, *K_dyn, *K_underscore, *K_async, *K_macro_rules;

static void init_keywords(void) {
    if (K_fn) return;
#define K(x) K_##x = intern0(#x)
    K(fn); K(let); K(mut); K(if); K(else); K(while); K(loop); K(for); K(in); K(match); K(return);
    K(break); K(continue); K(struct); K(enum); K(impl); K(trait); K(pub); K(use); K(mod); K(const);
    K(static); K(type); K(as); K(ref); K(move); K(true); K(false); K(self); K(Self); K(super); K(crate);
    K(where); K(unsafe); K(extern); K(dyn); K(async); K(macro_rules);
#undef K
    K_underscore = intern0("_");
}

static bool is_keyword(const char *s) {
    return s == K_fn || s == K_let || s == K_mut || s == K_if || s == K_else || s == K_while || s == K_loop ||
           s == K_for || s == K_in || s == K_match || s == K_return || s == K_break || s == K_continue ||
           s == K_struct || s == K_enum || s == K_impl || s == K_trait || s == K_pub || s == K_use ||
           s == K_mod || s == K_const || s == K_static || s == K_type || s == K_as || s == K_ref ||
           s == K_move || s == K_true || s == K_false || s == K_where || s == K_unsafe || s == K_extern ||
           s == K_dyn;
}

static Token *peek(Parser *P) { return &P->t[P->pos]; }
static Token *peekn(Parser *P, int n) { return &P->t[P->pos + n < P->n ? P->pos + n : P->n - 1]; }
static Token *next(Parser *P) {
    Token *t = &P->t[P->pos];
    if (P->pos < P->n - 1) P->pos++;
    return t;
}
static bool is_p(Token *t, const char *s) { return t->kind == TK_PUNCT && strcmp(t->text, s) == 0; }
static bool is_kw(Token *t, const char *kw) { return t->kind == TK_IDENT && t->text == kw; }
static bool at(Parser *P, const char *s) { return is_p(peek(P), s); }
static bool at_kw(Parser *P, const char *kw) { return is_kw(peek(P), kw); }

static const char *tok_desc(Token *t) {
    switch (t->kind) {
    case TK_EOF: return "end of file";
    case TK_IDENT: return fmt("`%s`", t->text);
    case TK_PUNCT: return fmt("`%s`", t->text);
    case TK_STR: return "string literal";
    case TK_INT: return "integer literal";
    case TK_FLOAT: return "float literal";
    case TK_CHAR: return "character literal";
    case TK_LIFETIME: return fmt("`'%s`", t->text);
    default: return "token";
    }
}

static _Noreturn void expected(Parser *P, const char *what) {
    fatal_at(peek(P)->loc, "expected %s, found %s", what, tok_desc(peek(P)));
}

static bool eat(Parser *P, const char *s) {
    if (at(P, s)) {
        next(P);
        return true;
    }
    return false;
}

static bool eat_kw(Parser *P, const char *kw) {
    if (at_kw(P, kw)) {
        next(P);
        return true;
    }
    return false;
}

static void expect(Parser *P, const char *s) {
    if (!eat(P, s)) expected(P, fmt("`%s`", s));
}

// `>` that may be the first half of `>>`, `>=`, `>>=`
static bool at_gt(Parser *P) {
    Token *t = peek(P);
    return t->kind == TK_PUNCT && t->text[0] == '>';
}
static void expect_gt(Parser *P) {
    Token *t = peek(P);
    if (t->kind != TK_PUNCT || t->text[0] != '>') expected(P, "`>`");
    if (t->text[1] == 0) {
        next(P);
        return;
    }
    t->text = intern0(t->text + 1);  // split: leave the rest
    t->loc.col++;
}
// `<` that may be the first half of `<<`
static bool eat_lt(Parser *P) {
    Token *t = peek(P);
    if (is_p(t, "<")) {
        next(P);
        return true;
    }
    if (is_p(t, "<<") || is_p(t, "<=") || is_p(t, "<<=")) {
        t->text = intern0(t->text + 1);
        t->loc.col++;
        return true;
    }
    return false;
}

static const char *expect_ident(Parser *P) {
    Token *t = peek(P);
    if (t->kind != TK_IDENT || (is_keyword(t->text) && t->text != K_self && t->text != K_Self))
        expected(P, "identifier");
    next(P);
    return t->text;
}

static Node *mk(Parser *P, int kind, Loc loc) {
    Node *n = xmalloc(sizeof(Node));
    n->kind = kind;
    n->loc = loc;
    n->id = P->next_id++;
    return n;
}

static Node *parse_expr(Parser *P);
static Node *parse_expr_ns(Parser *P);  // no struct literals
static Node *parse_block(Parser *P);
static Node *parse_type(Parser *P);
static Node *parse_pattern(Parser *P);
static Node *parse_pattern_top(Parser *P);
static Item *parse_item(Parser *P, List *attrs);
static Path *parse_path(Parser *P, bool expr_mode);
static Node *parse_expr_bp(Parser *P, int min_bp, bool no_struct);
static Node *parse_template(Parser *P, const char *src, Node **args, int nargs, Loc loc);
static void parse_attrs(Parser *P, List *attrs, bool *cfg_skip);

// ---------- paths and types ----------

static void parse_generic_args(Parser *P, PathSeg *seg) {
    seg->has_args = true;
    while (!at_gt(P)) {
        if (peek(P)->kind == TK_LIFETIME) {
            next(P);
        } else if (peek(P)->kind == TK_IDENT && is_p(peekn(P, 1), "=") && !is_p(peekn(P, 1), "==")) {
            AssocBind *ab = xmalloc(sizeof *ab);
            ab->name = next(P)->text;
            next(P);
            ab->ty = parse_type(P);
            list_push(&seg->assoc, ab);
        } else if (peek(P)->kind == TK_IDENT && is_p(peekn(P, 1), ":") && !is_p(peekn(P, 1), "::")) {
            // associated type bound: Item: Display (ignored)
            next(P);
            next(P);
            while (!at(P, ",") && !at_gt(P)) next(P);
        } else if (at(P, "{")) {
            next(P);
            Node *e = parse_expr(P);
            expect(P, "}");
            list_push(&seg->args, e);
        } else if (peek(P)->kind == TK_INT) {
            Token *t = next(P);
            Node *e = mk(P, E_INT, t->loc);
            e->ival = t->ival;
            list_push(&seg->args, e);
        } else {
            list_push(&seg->args, parse_type(P));
        }
        if (!eat(P, ",")) break;
    }
    expect_gt(P);
}

// A path. In expressions, generic arguments need `::<`; in types `<` is enough.
static Path *parse_path(Parser *P, bool expr_mode) {
    Path *p = xmalloc(sizeof(Path));
    if (eat(P, "::")) p->global = true;
    for (;;) {
        Token *t = peek(P);
        if (t->kind != TK_IDENT) expected(P, "identifier");
        next(P);
        PathSeg *seg = xmalloc(sizeof(PathSeg));
        seg->name = t->text;
        list_push(&p->segs, seg);
        if (!expr_mode) {
            if (at(P, "<") || at(P, "<<") || (at(P, "::") && is_p(peekn(P, 1), "<"))) {
                eat(P, "::");
                eat_lt(P);
                parse_generic_args(P, seg);
            } else if (at(P, "(") && t->text != K_self) {
                // Fn(A, B) -> C
                next(P);
                seg->fn_sugar = true;
                seg->has_args = true;
                while (!at(P, ")")) {
                    list_push(&seg->args, parse_type(P));
                    if (!eat(P, ",")) break;
                }
                expect(P, ")");
                if (eat(P, "->")) seg->fn_ret = parse_type(P);
            }
        }
        if (at(P, "::")) {
            Token *n2 = peekn(P, 1);
            if (is_p(n2, "<") || is_p(n2, "<<")) {
                next(P);
                eat_lt(P);
                parse_generic_args(P, seg);
                if (!at(P, "::")) break;
                if (peekn(P, 1)->kind != TK_IDENT) break;
                next(P);
                continue;
            }
            if (n2->kind == TK_IDENT) {
                next(P);
                continue;
            }
        }
        break;
    }
    return p;
}

// <T as Trait>::rest  or <T>::rest
static Path *parse_qpath(Parser *P, bool expr_mode) {
    Loc loc = peek(P)->loc;
    if (!eat_lt(P)) expected(P, "`<`");
    Node *qself = parse_type(P);
    Path *trait = NULL;
    if (eat_kw(P, K_as)) trait = parse_path(P, false);
    expect_gt(P);
    expect(P, "::");
    Path *rest = parse_path(P, expr_mode);
    rest->qself = qself;
    rest->qtrait = trait;
    (void)loc;
    return rest;
}

static void parse_bounds(Parser *P, List *out) {
    for (;;) {
        if (peek(P)->kind == TK_LIFETIME) {
            next(P);
        } else if (eat(P, "?")) {
            parse_path(P, false);  // ?Sized
        } else if (at(P, "(")) {
            next(P);
            Path *p = parse_path(P, false);
            expect(P, ")");
            list_push(out, p);
        } else {
            if (at_kw(P, K_for)) {  // for<'a>
                next(P);
                eat_lt(P);
                while (!at_gt(P)) next(P);
                expect_gt(P);
            }
            eat_kw(P, K_dyn);
            if (peek(P)->kind != TK_IDENT && !at(P, "::")) break;
            list_push(out, parse_path(P, false));
        }
        if (!eat(P, "+")) break;
    }
}

static Node *parse_type(Parser *P) {
    Token *t = peek(P);
    Loc loc = t->loc;
    if (eat(P, "&") || at(P, "&&")) {
        bool dbl = false;
        if (at(P, "&&")) {
            next(P);
            dbl = true;
        }
        if (peek(P)->kind == TK_LIFETIME) next(P);
        Node *n = mk(P, T_REF, loc);
        if (eat_kw(P, K_mut)) n->flags |= NF_MUT;
        n->a = parse_type(P);
        if (dbl) {
            Node *o = mk(P, T_REF, loc);
            o->a = n;
            return o;
        }
        return n;
    }
    if (eat(P, "*")) {
        Node *n = mk(P, T_PTR, loc);
        if (eat_kw(P, K_mut)) n->flags |= NF_MUT;
        else if (!eat_kw(P, K_const)) expected(P, "`const` or `mut`");
        n->a = parse_type(P);
        return n;
    }
    if (eat(P, "(")) {
        Node *n = mk(P, T_TUPLE, loc);
        bool comma = false;
        while (!at(P, ")")) {
            list_push(&n->list, parse_type(P));
            if (!eat(P, ",")) break;
            comma = true;
        }
        expect(P, ")");
        if (n->list.len == 1 && !comma) return n->list.items[0];
        return n;
    }
    if (eat(P, "[")) {
        Node *elem = parse_type(P);
        if (eat(P, ";")) {
            Node *n = mk(P, T_ARRAY, loc);
            n->a = elem;
            n->b = parse_expr(P);
            expect(P, "]");
            return n;
        }
        expect(P, "]");
        Node *n = mk(P, T_SLICE, loc);
        n->a = elem;
        return n;
    }
    if (eat(P, "!")) return mk(P, T_NEVER, loc);
    if (at_kw(P, K_underscore)) {
        next(P);
        return mk(P, T_INFER, loc);
    }
    if (at_kw(P, K_impl) || at_kw(P, K_dyn)) {
        bool impl = at_kw(P, K_impl);
        next(P);
        Node *n = mk(P, impl ? T_IMPL : T_DYN, loc);
        parse_bounds(P, &n->list);
        return n;
    }
    if (at_kw(P, K_unsafe) || at_kw(P, K_extern) || at_kw(P, K_fn)) {
        eat_kw(P, K_unsafe);
        if (eat_kw(P, K_extern) && peek(P)->kind == TK_STR) next(P);
        if (!eat_kw(P, K_fn)) expected(P, "`fn`");
        Node *n = mk(P, T_FN, loc);
        expect(P, "(");
        while (!at(P, ")")) {
            if (peek(P)->kind == TK_IDENT && is_p(peekn(P, 1), ":") && !is_p(peekn(P, 1), "::")) next(P), next(P);
            list_push(&n->list, parse_type(P));
            if (!eat(P, ",")) break;
        }
        expect(P, ")");
        if (eat(P, "->")) n->a = parse_type(P);
        return n;
    }
    if (at(P, "<") || at(P, "<<")) {
        Node *n = mk(P, T_PATH, loc);
        n->path = parse_qpath(P, false);
        return n;
    }
    if (t->kind == TK_IDENT || at(P, "::")) {
        Node *n = mk(P, T_PATH, loc);
        n->path = parse_path(P, false);
        // a bare trait object with `+` bounds is not supported; `Trait + 'a` in a type
        if (at(P, "+") && peekn(P, 1)->kind == TK_LIFETIME) next(P), next(P);
        return n;
    }
    expected(P, "type");
}

static Generics *parse_generics(Parser *P) {
    Generics *g = xmalloc(sizeof(Generics));
    if (!at(P, "<")) return g;
    next(P);
    while (!at_gt(P)) {
        if (peek(P)->kind == TK_LIFETIME) {
            next(P);
            if (eat(P, ":"))
                while (peek(P)->kind == TK_LIFETIME || at(P, "+")) next(P);
        } else {
            GenericParam *gp = xmalloc(sizeof *gp);
            if (eat_kw(P, K_const)) {
                gp->is_const = true;
                gp->name = expect_ident(P);
                expect(P, ":");
                gp->const_ty = parse_type(P);
            } else {
                gp->name = expect_ident(P);
                if (eat(P, ":")) parse_bounds(P, &gp->bounds);
                if (eat(P, "=")) parse_type(P);  // default (ignored)
            }
            list_push(&g->params, gp);
        }
        if (!eat(P, ",")) break;
    }
    expect_gt(P);
    return g;
}

static void parse_where(Parser *P, Generics *g) {
    if (!eat_kw(P, K_where)) return;
    while (!at(P, "{") && !at(P, ";") && !at(P, "=")) {
        if (peek(P)->kind == TK_LIFETIME) {
            next(P);
            expect(P, ":");
            while (peek(P)->kind == TK_LIFETIME || at(P, "+")) next(P);
        } else {
            if (at_kw(P, K_for)) {
                next(P);
                eat_lt(P);
                while (!at_gt(P)) next(P);
                expect_gt(P);
            }
            WherePred *wp = xmalloc(sizeof *wp);
            wp->ty = parse_type(P);
            expect(P, ":");
            parse_bounds(P, &wp->bounds);
            list_push(&g->where, wp);
        }
        if (!eat(P, ",")) break;
    }
}

// ---------- patterns ----------

static Node *parse_lit_expr(Parser *P) {
    Token *t = peek(P);
    Loc loc = t->loc;
    bool neg = false;
    if (at(P, "-")) {
        next(P);
        neg = true;
        t = peek(P);
    }
    Node *n;
    switch (t->kind) {
    case TK_INT:
        n = mk(P, E_INT, loc);
        n->ival = t->ival;
        n->suffix = t->suffix;
        break;
    case TK_FLOAT:
        n = mk(P, E_FLOAT, loc);
        n->fval = t->fval;
        n->suffix = t->suffix;
        break;
    case TK_CHAR:
        n = mk(P, E_CHAR, loc);
        n->ival = t->ival;
        break;
    case TK_STR:
        n = mk(P, E_STR, loc);
        n->str = t->str;
        n->slen = t->slen;
        break;
    case TK_BSTR:
        n = mk(P, E_BSTR, loc);
        n->str = t->str;
        n->slen = t->slen;
        break;
    default:
        if (is_kw(t, K_true) || is_kw(t, K_false)) {
            n = mk(P, E_BOOL, loc);
            n->ival = t->text == K_true;
            break;
        }
        expected(P, "literal");
    }
    next(P);
    if (neg) {
        Node *u = mk(P, E_UNARY, loc);
        u->op = UN_NEG;
        u->a = n;
        return u;
    }
    return n;
}

static bool at_lit(Parser *P) {
    Token *t = peek(P);
    if (is_p(t, "-")) t = peekn(P, 1);
    return t->kind == TK_INT || t->kind == TK_FLOAT || t->kind == TK_CHAR || t->kind == TK_STR ||
           t->kind == TK_BSTR || is_kw(t, K_true) || is_kw(t, K_false);
}

static Node *parse_range_end(Parser *P) {
    if (at_lit(P)) return parse_lit_expr(P);
    Node *n = mk(P, E_PATH, peek(P)->loc);
    n->path = parse_path(P, true);
    return n;
}

static Node *parse_pattern_list(Parser *P, int kind, Loc loc, const char *close) {
    Node *n = mk(P, kind, loc);
    while (!at(P, close)) {
        list_push(&n->list, parse_pattern_top(P));
        if (!eat(P, ",")) break;
    }
    expect(P, close);
    return n;
}

static Node *parse_pattern(Parser *P) {
    Token *t = peek(P);
    Loc loc = t->loc;
    if (at_kw(P, K_underscore)) {
        next(P);
        return mk(P, P_WILD, loc);
    }
    if (at(P, "..")) {
        next(P);
        return mk(P, P_REST, loc);
    }
    if (at(P, "&") || at(P, "&&")) {
        bool dbl = at(P, "&&");
        next(P);
        Node *n = mk(P, P_REF, loc);
        if (eat_kw(P, K_mut)) n->flags |= NF_MUT;
        n->a = parse_pattern(P);
        if (dbl) {
            Node *o = mk(P, P_REF, loc);
            o->a = n;
            return o;
        }
        return n;
    }
    if (at(P, "(")) {
        next(P);
        Node *n = parse_pattern_list(P, P_TUPLE, loc, ")");
        // (p) is just p
        if (n->list.len == 1 && !is_p(&P->t[P->pos - 2], ",")) return n->list.items[0];
        return n;
    }
    if (at(P, "[")) {
        next(P);
        return parse_pattern_list(P, P_SLICE, loc, "]");
    }
    if (at_lit(P)) {
        Node *lit = parse_lit_expr(P);
        if (at(P, "..=") || at(P, "...") || at(P, "..")) {
            bool incl = !at(P, "..");
            next(P);
            Node *n = mk(P, P_RANGE, loc);
            n->a = lit;
            if (incl) n->flags |= NF_INCLUSIVE;
            if (at_lit(P) || peek(P)->kind == TK_IDENT) n->b = parse_range_end(P);
            return n;
        }
        Node *n = mk(P, P_LIT, loc);
        n->a = lit;
        return n;
    }
    if (at_kw(P, K_ref) || at_kw(P, K_mut)) {
        Node *n = mk(P, P_BIND, loc);
        if (eat_kw(P, K_ref)) n->flags |= NF_REF;
        if (eat_kw(P, K_mut)) n->flags |= NF_MUT;
        n->name = expect_ident(P);
        if (eat(P, "@")) n->a = parse_pattern(P);
        return n;
    }
    if (t->kind == TK_IDENT || at(P, "::") || at(P, "<")) {
        Path *path = at(P, "<") ? parse_qpath(P, true) : parse_path(P, true);
        if (at(P, "(")) {
            next(P);
            Node *n = parse_pattern_list(P, P_TSTRUCT, loc, ")");
            n->path = path;
            return n;
        }
        if (at(P, "{")) {
            next(P);
            Node *n = mk(P, P_STRUCT, loc);
            n->path = path;
            while (!at(P, "}")) {
                if (eat(P, "..")) {
                    n->flags |= 1;
                    break;
                }
                FieldPat *fp = xmalloc(sizeof *fp);
                Loc floc = peek(P)->loc;
                bool is_ref = eat_kw(P, K_ref), is_mut = eat_kw(P, K_mut);
                Token *ft = peek(P);
                if (ft->kind == TK_INT) {
                    next(P);
                    fp->name = intern0(fmt("%llu", (unsigned long long)ft->ival));
                } else fp->name = expect_ident(P);
                if (!is_ref && !is_mut && eat(P, ":")) fp->pat = parse_pattern_top(P);
                else {
                    Node *b = mk(P, P_BIND, floc);
                    b->name = fp->name;
                    if (is_ref) b->flags |= NF_REF;
                    if (is_mut) b->flags |= NF_MUT;
                    fp->pat = b;
                }
                list_push(&n->list, fp);
                if (!eat(P, ",")) break;
            }
            expect(P, "}");
            return n;
        }
        if (at(P, "..=") || at(P, "...")) {
            next(P);
            Node *n = mk(P, P_RANGE, loc);
            Node *a = mk(P, E_PATH, loc);
            a->path = path;
            n->a = a;
            n->flags |= NF_INCLUSIVE;
            n->b = parse_range_end(P);
            return n;
        }
        if (path->segs.len == 1 && !path->global && !path->qself && !((PathSeg *)path->segs.items[0])->has_args) {
            const char *name = ((PathSeg *)path->segs.items[0])->name;
            Node *n = mk(P, P_BIND, loc);
            n->name = name;
            if (eat(P, "@")) n->a = parse_pattern(P);
            return n;
        }
        Node *n = mk(P, P_PATH, loc);
        n->path = path;
        return n;
    }
    expected(P, "pattern");
}

static Node *parse_pattern_top(Parser *P) {
    Loc loc = peek(P)->loc;
    eat(P, "|");
    Node *p = parse_pattern(P);
    if (!at(P, "|")) return p;
    Node *n = mk(P, P_OR, loc);
    list_push(&n->list, p);
    while (eat(P, "|")) list_push(&n->list, parse_pattern(P));
    return n;
}

// ---------- format strings ----------

static int find_named(Node *call, List *names, const char *name) {
    for (int i = 0; i < names->len; i++)
        if (names->items[i] == name) return i;
    (void)call;
    return -1;
}

// Parses the format string into pieces; implicit named arguments ({x}) are
// added to args as paths.
static void parse_format_string(Parser *P, Node *n, Token *ft, List *names, int npos) {
    const char *s = ft->str;
    int len = ft->slen, i = 0, next_pos = 0;
    Buf lit = {0};
    for (;;) {
        if (i >= len || (s[i] == '{' && s[i + 1] != '{') || (s[i] == '}' && s[i + 1] != '}')) {
            if (lit.len) {
                FmtPiece *pc = xmalloc(sizeof *pc);
                pc->arg = -1;
                pc->width = pc->prec = pc->width_arg = pc->prec_arg = -1;
                pc->lit = lit.s;
                pc->litlen = lit.len;
                list_push(&n->list2, pc);
                lit = (Buf){0};
            }
            if (i >= len) break;
        }
        if (s[i] == '{' && s[i + 1] == '{') {
            buf_addc(&lit, '{');
            i += 2;
            continue;
        }
        if (s[i] == '}' && s[i + 1] == '}') {
            buf_addc(&lit, '}');
            i += 2;
            continue;
        }
        if (s[i] == '}') fatal_at(ft->loc, "invalid format string: unmatched `}` found");
        if (s[i] != '{') {
            buf_addc(&lit, s[i++]);
            continue;
        }
        i++;
        FmtPiece *pc = xmalloc(sizeof *pc);
        pc->width = pc->prec = pc->width_arg = pc->prec_arg = -1;
        pc->fill = ' ';
        // argument
        int start = i;
        while (i < len && s[i] != ':' && s[i] != '}') i++;
        while (start < i && s[start] == ' ') start++;
        int end = i;
        while (end > start && s[end - 1] == ' ') end--;
        // resolve an argument reference: number, name, or next positional
        #define ARGREF(st, en, outv) do { \
            if ((en) == (st)) outv = next_pos++; \
            else if (s[st] >= '0' && s[st] <= '9') outv = atoi(s + (st)); \
            else { \
                const char *nm = intern(s + (st), (en) - (st)); \
                int k = find_named(n, names, nm); \
                if (k < 0) { \
                    Node *pe = mk(P, E_PATH, ft->loc); \
                    pe->path = xmalloc(sizeof(Path)); \
                    PathSeg *sg = xmalloc(sizeof(PathSeg)); \
                    sg->name = nm; \
                    list_push(&pe->path->segs, sg); \
                    list_push(&n->list, pe); \
                    list_push(names, (void *)nm); \
                    k = names->len - 1; \
                } \
                outv = k; \
            } } while (0)
        int argi;
        bool implicit = end == start;
        if (!implicit) ARGREF(start, end, argi);
        if (i < len && s[i] == ':') {
            i++;
            // [[fill]align][sign]['#']['0'][width]['.' precision][type]
            int c0 = s[i], c1 = i + 1 < len ? s[i + 1] : 0;
            if ((c1 == '<' || c1 == '>' || c1 == '^') && c0 != '}') {
                pc->fill = c0;
                pc->align = c1;
                i += 2;
            } else if (c0 == '<' || c0 == '>' || c0 == '^') {
                pc->align = c0;
                i++;
            }
            if (s[i] == '+') pc->flags |= 1, i++;
            else if (s[i] == '-') pc->flags |= 8, i++;
            if (s[i] == '#') pc->flags |= 2, i++;
            if (s[i] == '0' && !(s[i + 1] == '$')) pc->flags |= 4, i++;
            // width
            int ws = i;
            while (i < len && ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '_')) i++;
            if (i < len && s[i] == '$') {
                ARGREF(ws, i, pc->width_arg);
                i++;
            } else {
                // only digits make a width; letters were the type
                int k = ws;
                while (k < i && s[k] >= '0' && s[k] <= '9') k++;
                if (k > ws) pc->width = atoi(s + ws);
                i = k;
            }
            if (s[i] == '.') {
                i++;
                if (s[i] == '*') {
                    pc->prec_arg = next_pos++;
                    i++;
                } else {
                    int ps = i;
                    while (i < len && ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '_')) i++;
                    if (i < len && s[i] == '$') {
                        ARGREF(ps, i, pc->prec_arg);
                        i++;
                    } else {
                        int k = ps;
                        while (k < i && s[k] >= '0' && s[k] <= '9') k++;
                        pc->prec = atoi(s + ps);
                        i = k;
                    }
                }
            }
            if (s[i] == '?') pc->trait = '?', i++;
            else if (s[i] == 'x' && s[i + 1] == '?') pc->trait = '?', i += 2;
            else if (s[i] == 'x' || s[i] == 'X' || s[i] == 'b' || s[i] == 'o' || s[i] == 'e' || s[i] == 'E')
                pc->trait = s[i++];
            while (i < len && s[i] == ' ') i++;
        }
        if (implicit) argi = next_pos++;
        if (i >= len || s[i] != '}') fatal_at(ft->loc, "invalid format string: expected `}`");
        i++;
        pc->arg = argi;
        list_push(&n->list2, pc);
        #undef ARGREF
    }
    int nargs = n->list.len;
    for (int k = 0; k < n->list2.len; k++) {
        FmtPiece *pc = n->list2.items[k];
        if (pc->arg >= 0 && (pc->arg >= nargs || pc->width_arg >= nargs || pc->prec_arg >= nargs))
            fatal_at(ft->loc, "invalid reference to positional argument in format string (there %s %d argument%s)",
                     npos == 1 ? "is" : "are", npos, npos == 1 ? "" : "s");
    }
}

// format args after the format string: [, expr | name = expr]*
static Node *parse_format_call(Parser *P, int mode, Loc loc, const char *close, Node *target) {
    Node *n = mk(P, E_FORMAT, loc);
    n->op = mode;
    n->a = target;
    Token *ft = peek(P);
    if (ft->kind != TK_STR) fatal_at(ft->loc, "format argument must be a string literal");
    next(P);
    List names = {0};
    int npos = 0;
    while (eat(P, ",")) {
        if (at(P, close)) break;
        if (peek(P)->kind == TK_IDENT && is_p(peekn(P, 1), "=") ) {
            const char *nm = next(P)->text;
            next(P);
            list_push(&n->list, parse_expr(P));
            while (names.len < n->list.len - 1) list_push(&names, NULL);
            list_push(&names, (void *)nm);
        } else {
            list_push(&n->list, parse_expr(P));
            list_push(&names, NULL);
            npos++;
        }
    }
    parse_format_string(P, n, ft, &names, npos);
    return n;
}

static const char *src_text(Parser *P, int from, int to) {
    // the source text of tokens [from, to)
    if (to <= from) return "";
    Token *a = &P->t[from], *b = &P->t[to - 1];
    const char *text = P->file->text;
    // find byte offsets from line/col
    const char *pa = text, *pb = text;
    for (int l = 1; l < a->loc.line;) if (*pa++ == '\n') l++;
    pa += a->loc.col - 1;
    for (int l = 1; l < b->loc.line;) if (*pb++ == '\n') l++;
    pb += b->loc.col - 1;
    // extend b to its end: skip its token text
    const char *e = pb;
    if (b->kind == TK_STR) {
        e++;
        while (*e && *e != '"') e += *e == '\\' ? 2 : 1;
        e++;
    } else if (b->kind == TK_IDENT || b->kind == TK_INT || b->kind == TK_FLOAT) {
        while (*e && (strchr("_.", *e) || (*e >= '0' && *e <= '9') || (*e >= 'a' && *e <= 'z') || (*e >= 'A' && *e <= 'Z'))) e++;
    } else if (b->kind == TK_PUNCT) e += strlen(b->text);
    else e++;
    if (e < pa) return "";
    return xstrndup(pa, e - pa);
}

static Node *mk_str(Parser *P, const char *s, Loc loc) {
    Node *n = mk(P, E_STR, loc);
    n->str = s;
    n->slen = strlen(s);
    return n;
}

static Node *panic_with(Parser *P, const char *msg, Loc loc) {
    Node *n = mk(P, E_FORMAT, loc);
    n->op = FMT_PANIC;
    FmtPiece *pc = xmalloc(sizeof *pc);
    pc->arg = -1;
    pc->width = pc->prec = pc->width_arg = pc->prec_arg = -1;
    pc->lit = msg;
    pc->litlen = strlen(msg);
    list_push(&n->list2, pc);
    return n;
}

// A macro call: name! ( ... )
static Node *parse_macro(Parser *P, const char *name, Loc loc) {
    const char *open = peek(P)->text;
    const char *close = strcmp(open, "(") == 0 ? ")" : strcmp(open, "[") == 0 ? "]" : "}";
    if (!eat(P, "(") && !eat(P, "[") && !eat(P, "{")) expected(P, "`(`");
    Node *n = NULL;
    if (!strcmp(name, "println") || !strcmp(name, "print") || !strcmp(name, "eprintln") ||
        !strcmp(name, "eprint") || !strcmp(name, "format") || !strcmp(name, "panic") ||
        !strcmp(name, "unreachable") || !strcmp(name, "todo") || !strcmp(name, "unimplemented")) {
        bool nl = !strcmp(name, "println") || !strcmp(name, "eprintln");
        int m = !strcmp(name, "format") ? FMT_STRING : name[0] == 'e' ? FMT_EPRINT
              : (!strcmp(name, "println") || !strcmp(name, "print")) ? FMT_PRINT : FMT_PANIC;
        if (at(P, close)) {
            const char *msg = !strcmp(name, "unreachable") ? "internal error: entered unreachable code"
                            : !strcmp(name, "todo") ? "not yet implemented"
                            : !strcmp(name, "unimplemented") ? "not implemented"
                            : !strcmp(name, "panic") ? "explicit panic" : "";
            if (m == FMT_PANIC) n = panic_with(P, msg, loc);
            else {
                n = mk(P, E_FORMAT, loc);
                n->op = m;
            }
        } else {
            n = parse_format_call(P, m, loc, close, NULL);
            if (m == FMT_PANIC && strcmp(name, "panic")) {
                const char *pre = !strcmp(name, "unreachable") ? "internal error: entered unreachable code: "
                                : !strcmp(name, "todo") ? "not yet implemented: " : "not implemented: ";
                FmtPiece *pc = xmalloc(sizeof *pc);
                pc->arg = -1;
                pc->width = pc->prec = pc->width_arg = pc->prec_arg = -1;
                pc->lit = pre;
                pc->litlen = strlen(pre);
                List l = {0};
                list_push(&l, pc);
                for (int i = 0; i < n->list2.len; i++) list_push(&l, n->list2.items[i]);
                n->list2 = l;
            }
        }
        if (nl) n->flags |= NF_NEWLINE;
        eat(P, ",");
    } else if (!strcmp(name, "write") || !strcmp(name, "writeln")) {
        Node *target = parse_expr(P);
        if (at(P, close)) {
            n = mk(P, E_FORMAT, loc);
            n->op = FMT_WRITE;
            n->a = target;
        } else {
            expect(P, ",");
            n = parse_format_call(P, FMT_WRITE, loc, close, target);
        }
        if (name[5] == 'l') n->flags |= NF_NEWLINE;
        eat(P, ",");
    } else if (!strcmp(name, "vec")) {
        if (at(P, close)) {
            n = parse_template(P, "Vec::new()", NULL, 0, loc);
        } else {
            Node *first = parse_expr(P);
            if (eat(P, ";")) {
                Node *cnt = parse_expr(P);
                Node *args[2] = {first, cnt};
                n = parse_template(P, "::std::vec::from_elem($0, $1)", args, 2, loc);
            } else {
                List elems = {0};
                list_push(&elems, first);
                while (eat(P, ",")) {
                    if (at(P, close)) break;
                    list_push(&elems, parse_expr(P));
                }
                // { let mut v = Vec::with_capacity(n); v.push(a); ...; v }
                Buf b = {0};
                buf_printf(&b, "{ let mut __v = ::std::vec::Vec::with_capacity(%d); ", elems.len);
                for (int i = 0; i < elems.len; i++) buf_printf(&b, "__v.push($%d); ", i);
                buf_adds(&b, "__v }");
                n = parse_template(P, b.s, (Node **)elems.items, elems.len, loc);
            }
        }
    } else if (!strcmp(name, "assert") || !strcmp(name, "debug_assert")) {
        int from = P->pos;
        Node *cond = parse_expr(P);
        const char *text = src_text(P, from, P->pos);
        Node *msg;
        if (eat(P, ",") && !at(P, close)) msg = parse_format_call(P, FMT_PANIC, loc, close, NULL);
        else msg = panic_with(P, fmt("assertion failed: %s", text), loc);
        eat(P, ",");
        Node *args[2] = {cond, msg};
        n = parse_template(P, "if !($0) { $1; }", args, 2, loc);
    } else if (!strcmp(name, "assert_eq") || !strcmp(name, "assert_ne") || !strcmp(name, "debug_assert_eq") ||
               !strcmp(name, "debug_assert_ne")) {
        bool eq = strstr(name, "_eq") != NULL;
        Node *a = parse_expr(P);
        expect(P, ",");
        Node *b = parse_expr(P);
        Node *msg = NULL;
        if (eat(P, ",") && !at(P, close)) msg = parse_format_call(P, FMT_STRING, loc, close, NULL);
        eat(P, ",");
        Node *args[3] = {a, b, msg};
        const char *tmpl = eq ? (msg ? "match (&$0, &$1) { (left_val, right_val) => { if !(*left_val == *right_val) { panic!(\"assertion `left == right` failed: {}\\n  left: {:?}\\n right: {:?}\", $2, left_val, right_val); } } }"
                                     : "match (&$0, &$1) { (left_val, right_val) => { if !(*left_val == *right_val) { panic!(\"assertion `left == right` failed\\n  left: {:?}\\n right: {:?}\", left_val, right_val); } } }")
                              : (msg ? "match (&$0, &$1) { (left_val, right_val) => { if *left_val == *right_val { panic!(\"assertion `left != right` failed: {}\\n  left: {:?}\\n right: {:?}\", $2, left_val, right_val); } } }"
                                     : "match (&$0, &$1) { (left_val, right_val) => { if *left_val == *right_val { panic!(\"assertion `left != right` failed\\n  left: {:?}\\n right: {:?}\", left_val, right_val); } } }");
        n = parse_template(P, tmpl, args, 3, loc);
    } else if (!strcmp(name, "matches")) {
        Node *e = parse_expr(P);
        expect(P, ",");
        Node *pat = parse_pattern_top(P);
        Node *guard = NULL;
        if (eat_kw(P, K_if)) guard = parse_expr(P);
        eat(P, ",");
        n = mk(P, E_MATCH, loc);
        n->a = e;
        MatchArm *a1 = xmalloc(sizeof *a1), *a2 = xmalloc(sizeof *a2);
        a1->pat = pat;
        a1->guard = guard;
        a1->body = mk(P, E_BOOL, loc);
        a1->body->ival = 1;
        a2->pat = mk(P, P_WILD, loc);
        a2->body = mk(P, E_BOOL, loc);
        list_push(&n->list, a1);
        list_push(&n->list, a2);
    } else if (!strcmp(name, "dbg")) {
        int from = P->pos;
        Node *e = parse_expr(P);
        const char *text = src_text(P, from, P->pos);
        eat(P, ",");
        Node *args[1] = {e};
        char *t = fmt("match $0 { tmp => { eprintln!(\"[%s:%d:%d] %s = {:#?}\", &tmp); tmp } }", P->file->path,
                      loc.line, loc.col, text);
        // escape quotes in the text
        Buf b = {0};
        for (char *q = t; *q; q++) {
            if (q > t + 30 && *q == '"' && q[-1] != '(' && q[1] != ',' && q[1] != ')') buf_addc(&b, '\\');
            buf_addc(&b, *q);
        }
        n = parse_template(P, b.s, args, 1, loc);
    } else if (!strcmp(name, "stringify")) {
        int from = P->pos, depth = 0;
        while (!(depth == 0 && at(P, close))) {
            if (at(P, "(") || at(P, "[") || at(P, "{")) depth++;
            if (at(P, ")") || at(P, "]") || at(P, "}")) depth--;
            next(P);
        }
        n = mk_str(P, src_text(P, from, P->pos), loc);
    } else if (!strcmp(name, "concat")) {
        Buf b = {0};
        buf_add(&b, "", 0);
        while (!at(P, close)) {
            Node *l = parse_lit_expr(P);
            if (l->kind == E_STR) buf_add(&b, l->str, l->slen);
            else if (l->kind == E_INT) buf_printf(&b, "%llu", (unsigned long long)l->ival);
            else if (l->kind == E_BOOL) buf_adds(&b, l->ival ? "true" : "false");
            else if (l->kind == E_CHAR) buf_addc(&b, (char)l->ival);
            if (!eat(P, ",")) break;
        }
        n = mk(P, E_STR, loc);
        n->str = b.s;
        n->slen = b.len;
    } else if (!strcmp(name, "include_str")) {
        Token *t = next(P);
        if (t->kind != TK_STR) fatal_at(t->loc, "include_str! needs a string literal");
        const char *path = t->str[0] == '/' ? t->str : fmt("%s/%s", P->dir, t->str);
        FILE *f = fopen(path, "rb");
        if (!f) fatal_at(t->loc, "couldn't read %s", path);
        Buf b = {0};
        char tmp[4096];
        size_t k;
        buf_add(&b, "", 0);
        while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, k);
        fclose(f);
        n = mk(P, E_STR, loc);
        n->str = b.s;
        n->slen = b.len;
    } else if (!strcmp(name, "line")) {
        n = mk(P, E_INT, loc);
        n->ival = loc.line;
        n->suffix = intern0("u32");
    } else if (!strcmp(name, "column")) {
        n = mk(P, E_INT, loc);
        n->ival = loc.col;
        n->suffix = intern0("u32");
    } else if (!strcmp(name, "file")) {
        n = mk_str(P, P->file->path, loc);
    } else {
        fatal_at(loc, "cannot find macro `%s` in this scope (this compiler knows println!, print!, eprintln!, eprint!, "
                      "format!, write!, writeln!, panic!, assert!, assert_eq!, assert_ne!, vec!, matches!, dbg!, "
                      "unreachable!, todo!, unimplemented!)", name);
    }
    expect(P, close);
    return n;
}

// ---------- expressions ----------

static Node *parse_block_expr_tail(Parser *P, Node *blk);

static bool block_like(Node *e) {
    return e->kind == E_BLOCK || e->kind == E_IF || e->kind == E_WHILE || e->kind == E_LOOP || e->kind == E_FOR ||
           e->kind == E_MATCH;
}

static Node *parse_closure(Parser *P, Loc loc, bool is_move) {
    Node *n = mk(P, E_CLOSURE, loc);
    if (is_move) n->flags |= NF_MOVE;
    FnDecl *fd = xmalloc(sizeof(FnDecl));
    fd->loc = loc;
    fd->name = intern0("{closure}");
    fd->closure = n;
    if (!eat(P, "||")) {
        expect(P, "|");
        while (!at(P, "|")) {
            Param *pm = xmalloc(sizeof *pm);
            pm->pat = parse_pattern(P);
            if (eat(P, ":")) pm->ty = parse_type(P);
            list_push(&fd->params, pm);
            if (!eat(P, ",")) break;
        }
        expect(P, "|");
    }
    if (eat(P, "->")) {
        fd->ret = parse_type(P);
        fd->body = parse_block(P);
    } else {
        fd->body = parse_expr(P);
    }
    n->fn = fd;
    return n;
}

static Node *parse_if(Parser *P, Loc loc) {
    Node *n = mk(P, E_IF, loc);
    if (at_kw(P, K_let)) {
        Loc lloc = next(P)->loc;
        Node *l = mk(P, E_LET, lloc);
        l->a = parse_pattern_top(P);
        expect(P, "=");
        l->b = parse_expr_bp(P, 7, true);  // above && and ||
        n->a = l;
    } else n->a = parse_expr_ns(P);
    n->b = parse_block(P);
    if (eat_kw(P, K_else)) {
        Loc eloc = peek(P)->loc;
        if (eat_kw(P, K_if)) n->c = parse_if(P, eloc);
        else n->c = parse_block(P);
    }
    return n;
}

static Node *parse_primary(Parser *P, bool no_struct);
static Node *parse_postfix(Parser *P, Node *e, bool no_struct);
static Node *parse_match(Parser *P, Loc loc) {
    Node *n = mk(P, E_MATCH, loc);
    n->a = parse_expr_ns(P);
    expect(P, "{");
    while (!at(P, "}")) {
        List attrs = {0};
        bool skip = false;
        parse_attrs(P, &attrs, &skip);
        MatchArm *arm = xmalloc(sizeof *arm);
        arm->pat = parse_pattern_top(P);
        if (eat_kw(P, K_if)) arm->guard = parse_expr(P);
        expect(P, "=>");
        // a block-like body ends the arm: `{ .. } (a, b) => ..` is two arms
        if (at(P, "{") || at_kw(P, K_if) || at_kw(P, K_match) || at_kw(P, K_loop) || at_kw(P, K_while) ||
            at_kw(P, K_for) || (at_kw(P, K_unsafe) && is_p(peekn(P, 1), "{"))) {
            arm->body = parse_primary(P, false);
            if (at(P, ".") || at(P, "?"))
                arm->body = parse_postfix(P, arm->body, false);  // `{ .. }.method()`
        } else
            arm->body = parse_expr(P);
        bool comma = eat(P, ",");
        if (!comma && !at(P, "}") && !block_like(arm->body)) expected(P, "`,` or `}`");
        if (!skip) list_push(&n->list, arm);
    }
    expect(P, "}");
    return n;
}

static Node *parse_labeled(Parser *P, const char *label, Loc loc) {
    Node *n;
    if (eat_kw(P, K_loop)) {
        n = mk(P, E_LOOP, loc);
        n->b = parse_block(P);
    } else if (eat_kw(P, K_while)) {
        n = mk(P, E_WHILE, loc);
        if (at_kw(P, K_let)) {
            Loc lloc = next(P)->loc;
            Node *l = mk(P, E_LET, lloc);
            l->a = parse_pattern_top(P);
            expect(P, "=");
            l->b = parse_expr_bp(P, 7, true);
            n->a = l;
        } else n->a = parse_expr_ns(P);
        n->b = parse_block(P);
    } else if (eat_kw(P, K_for)) {
        n = mk(P, E_FOR, loc);
        n->a = parse_pattern_top(P);
        if (!eat_kw(P, K_in)) expected(P, "`in`");
        n->b = parse_expr_ns(P);
        n->c = parse_block(P);
    } else if (at(P, "{")) {
        n = parse_block(P);
    } else expected(P, "loop");
    n->name = label;
    return n;
}

static Node *parse_primary(Parser *P, bool no_struct) {
    Token *t = peek(P);
    Loc loc = t->loc;
    if (P->splice && is_p(t, "$") && peekn(P, 1)->kind == TK_INT) {
        next(P);
        int i = next(P)->ival;
        if (i >= P->nsplice) fatal_at(loc, "bad template");
        return P->splice[i];
    }
    switch (t->kind) {
    case TK_INT: case TK_FLOAT: case TK_CHAR: case TK_STR: case TK_BSTR: return parse_lit_expr(P);
    case TK_LIFETIME: {
        next(P);
        expect(P, ":");
        return parse_labeled(P, t->text, loc);
    }
    default: break;
    }
    if (is_kw(t, K_true) || is_kw(t, K_false)) return parse_lit_expr(P);
    if (at(P, "(")) {
        next(P);
        Node *n = mk(P, E_TUPLE, loc);
        bool comma = false;
        while (!at(P, ")")) {
            list_push(&n->list, parse_expr(P));
            if (!eat(P, ",")) break;
            comma = true;
        }
        expect(P, ")");
        if (n->list.len == 1 && !comma) {
            Node *inner = n->list.items[0];
            return inner;
        }
        return n;
    }
    if (at(P, "[")) {
        next(P);
        if (eat(P, "]")) return mk(P, E_ARRAY, loc);
        Node *first = parse_expr(P);
        if (eat(P, ";")) {
            Node *n = mk(P, E_ARRAY_REP, loc);
            n->a = first;
            n->b = parse_expr(P);
            expect(P, "]");
            return n;
        }
        Node *n = mk(P, E_ARRAY, loc);
        list_push(&n->list, first);
        while (eat(P, ",")) {
            if (at(P, "]")) break;
            list_push(&n->list, parse_expr(P));
        }
        expect(P, "]");
        return n;
    }
    if (at(P, "{")) return parse_block(P);
    if (at(P, "|") || at(P, "||")) return parse_closure(P, loc, false);
    if (t->kind == TK_IDENT) {
        const char *k = t->text;
        if (k == K_move && (is_p(peekn(P, 1), "|") || is_p(peekn(P, 1), "||"))) {
            next(P);
            return parse_closure(P, loc, true);
        }
        if (k == K_async) fatal_at(loc, "async is not supported");
        if (k == K_if) {
            next(P);
            return parse_if(P, loc);
        }
        if (k == K_match) {
            next(P);
            return parse_match(P, loc);
        }
        if (k == K_loop || k == K_while || k == K_for) return parse_labeled(P, NULL, loc);
        if (k == K_unsafe) {
            next(P);
            Node *b = parse_block(P);
            b->flags |= NF_UNSAFE;
            return b;
        }
        if (k == K_const && is_p(peekn(P, 1), "{")) {
            next(P);
            return parse_block(P);
        }
        if (k == K_return) {
            next(P);
            Node *n = mk(P, E_RETURN, loc);
            if (!at(P, ";") && !at(P, "}") && !at(P, ")") && !at(P, ",") && !at(P, "]")) n->a = parse_expr_bp(P, 0, no_struct);
            return n;
        }
        if (k == K_break) {
            next(P);
            Node *n = mk(P, E_BREAK, loc);
            if (peek(P)->kind == TK_LIFETIME) n->name = next(P)->text;
            if (!at(P, ";") && !at(P, "}") && !at(P, ")") && !at(P, ",") && !(no_struct && at(P, "{")))
                n->a = parse_expr_bp(P, 0, no_struct);
            return n;
        }
        if (k == K_continue) {
            next(P);
            Node *n = mk(P, E_CONTINUE, loc);
            if (peek(P)->kind == TK_LIFETIME) n->name = next(P)->text;
            return n;
        }
    }
    if (t->kind == TK_IDENT || at(P, "::") || at(P, "<") || at(P, "<<")) {
        Path *path = (at(P, "<") || at(P, "<<")) ? parse_qpath(P, true) : parse_path(P, true);
        // macro call
        if (at(P, "!") && path->segs.len == 1 && (is_p(peekn(P, 1), "(") || is_p(peekn(P, 1), "[") || is_p(peekn(P, 1), "{"))) {
            next(P);
            return parse_macro(P, ((PathSeg *)path->segs.items[0])->name, loc);
        }
        if (at(P, "{") && !no_struct) {
            // struct literal: Path { field: expr, ... }
            // (heuristic as in rustc: a `{` after a path in expression position)
            Token *a1 = peekn(P, 1), *a2 = peekn(P, 2);
            bool is_struct = is_p(a1, "}") || is_p(a1, "..") ||
                             (a1->kind == TK_IDENT && (is_p(a2, ":") || is_p(a2, ",") || is_p(a2, "}"))) ||
                             (a1->kind == TK_INT && is_p(a2, ":"));
            if (is_struct) {
                next(P);
                Node *n = mk(P, E_STRUCT, loc);
                n->path = path;
                while (!at(P, "}")) {
                    if (eat(P, "..")) {
                        n->a = parse_expr(P);
                        break;
                    }
                    FieldInit *fi = xmalloc(sizeof *fi);
                    Token *ft = next(P);
                    fi->loc = ft->loc;
                    if (ft->kind == TK_INT) fi->name = intern0(fmt("%llu", (unsigned long long)ft->ival));
                    else if (ft->kind == TK_IDENT) fi->name = ft->text;
                    else fatal_at(ft->loc, "expected field name");
                    if (eat(P, ":")) fi->expr = parse_expr(P);
                    else {
                        Node *pe = mk(P, E_PATH, ft->loc);
                        pe->path = xmalloc(sizeof(Path));
                        PathSeg *sg = xmalloc(sizeof(PathSeg));
                        sg->name = fi->name;
                        list_push(&pe->path->segs, sg);
                        fi->expr = pe;
                    }
                    list_push(&n->list, fi);
                    if (!eat(P, ",")) break;
                }
                expect(P, "}");
                return n;
            }
        }
        Node *n = mk(P, E_PATH, loc);
        n->path = path;
        return n;
    }
    expected(P, "expression");
}

static Node *parse_postfix(Parser *P, Node *e, bool no_struct) {
    (void)no_struct;
    for (;;) {
        Token *t = peek(P);
        Loc loc = t->loc;
        if (at(P, "?")) {
            next(P);
            Node *n = mk(P, E_TRY, loc);
            n->a = e;
            e = n;
        } else if (at(P, "(")) {
            next(P);
            Node *n = mk(P, E_CALL, loc);
            n->a = e;
            while (!at(P, ")")) {
                list_push(&n->list, parse_expr(P));
                if (!eat(P, ",")) break;
            }
            expect(P, ")");
            e = n;
        } else if (at(P, "[")) {
            next(P);
            Node *n = mk(P, E_INDEX, loc);
            n->a = e;
            n->b = parse_expr(P);
            expect(P, "]");
            e = n;
        } else if (at(P, ".")) {
            next(P);
            Token *f = peek(P);
            if (f->kind == TK_INT) {
                next(P);
                Node *n = mk(P, E_FIELD, f->loc);
                n->a = e;
                n->name = intern0(fmt("%llu", (unsigned long long)f->ival));
                n->flags |= NF_TUPLEIDX;
                e = n;
                continue;
            }
            if (f->kind == TK_FLOAT) fatal_at(f->loc, "unexpected float in field access");
            if (is_kw(f, intern0("await"))) fatal_at(f->loc, "async is not supported");
            const char *name = expect_ident(P);
            if (at(P, "::") || at(P, "(")) {
                Node *n = mk(P, E_METHOD, f->loc);
                n->a = e;
                n->name = name;
                if (eat(P, "::")) {
                    if (!eat_lt(P)) expected(P, "`<`");
                    PathSeg tmp = {0};
                    parse_generic_args(P, &tmp);
                    n->list2 = tmp.args;
                }
                expect(P, "(");
                while (!at(P, ")")) {
                    list_push(&n->list, parse_expr(P));
                    if (!eat(P, ",")) break;
                }
                expect(P, ")");
                e = n;
            } else {
                Node *n = mk(P, E_FIELD, f->loc);
                n->a = e;
                n->name = name;
                e = n;
            }
        } else break;
    }
    return e;
}

static Node *parse_unary(Parser *P, bool no_struct) {
    Token *t = peek(P);
    Loc loc = t->loc;
    if (at(P, "-") || at(P, "!")) {
        next(P);
        Node *n = mk(P, E_UNARY, loc);
        n->op = t->text[0] == '-' ? UN_NEG : UN_NOT;
        n->a = parse_unary(P, no_struct);
        return n;
    }
    if (at(P, "*")) {
        next(P);
        Node *n = mk(P, E_DEREF, loc);
        n->a = parse_unary(P, no_struct);
        return n;
    }
    if (at(P, "&") || at(P, "&&")) {
        bool dbl = at(P, "&&");
        next(P);
        Node *n = mk(P, E_REF, loc);
        if (at_kw(P, intern0("raw")) && (is_kw(peekn(P, 1), K_const) || is_kw(peekn(P, 1), K_mut))) {
            next(P);
            next(P);
        }
        if (eat_kw(P, K_mut)) n->flags |= NF_MUT;
        n->a = parse_unary(P, no_struct);
        if (dbl) {
            Node *o = mk(P, E_REF, loc);
            o->a = n;
            return o;
        }
        return n;
    }
    Node *e = parse_primary(P, no_struct);
    return parse_postfix(P, e, no_struct);
}

typedef struct {
    const char *op;
    int lbp, rbp;
    int kind;
    int bop;
} BinOp;

static const BinOp binops[] = {
    {"||", 3, 4, E_OR, 0}, {"&&", 5, 6, E_AND, 0},
    {"==", 7, 8, E_BINARY, BIN_EQ}, {"!=", 7, 8, E_BINARY, BIN_NE}, {"<", 7, 8, E_BINARY, BIN_LT},
    {">", 7, 8, E_BINARY, BIN_GT}, {"<=", 7, 8, E_BINARY, BIN_LE}, {">=", 7, 8, E_BINARY, BIN_GE},
    {"|", 9, 10, E_BINARY, BIN_OR}, {"^", 11, 12, E_BINARY, BIN_XOR}, {"&", 13, 14, E_BINARY, BIN_AND},
    {"<<", 15, 16, E_BINARY, BIN_SHL}, {">>", 15, 16, E_BINARY, BIN_SHR},
    {"+", 17, 18, E_BINARY, BIN_ADD}, {"-", 17, 18, E_BINARY, BIN_SUB},
    {"*", 19, 20, E_BINARY, BIN_MUL}, {"/", 19, 20, E_BINARY, BIN_DIV}, {"%", 19, 20, E_BINARY, BIN_REM},
    {NULL, 0, 0, 0, 0},
};

static const struct {
    const char *op;
    int bop;
} assignops[] = {
    {"+=", BIN_ADD}, {"-=", BIN_SUB}, {"*=", BIN_MUL}, {"/=", BIN_DIV}, {"%=", BIN_REM}, {"&=", BIN_AND},
    {"|=", BIN_OR}, {"^=", BIN_XOR}, {"<<=", BIN_SHL}, {">>=", BIN_SHR}, {NULL, 0},
};

static bool at_expr_start(Parser *P) {
    Token *t = peek(P);
    if (t->kind == TK_EOF) return false;
    if (t->kind == TK_PUNCT)
        return is_p(t, "(") || is_p(t, "[") || is_p(t, "-") || is_p(t, "!") || is_p(t, "*") || is_p(t, "&") ||
               is_p(t, "&&") || is_p(t, "|") || is_p(t, "::") || is_p(t, "<");
    if (t->kind == TK_IDENT && (t->text == K_as || t->text == K_else || t->text == K_in)) return false;
    return true;
}

// Pratt parser. Binding powers: 1 = assignment (right), 2 = range, 3.. binary, 21 = as
static Node *parse_expr_bp(Parser *P, int min_bp, bool no_struct) {
    Loc loc = peek(P)->loc;
    Node *lhs;
    // prefix range: ..b, ..=b, ..
    if (at(P, "..") || at(P, "..=")) {
        bool incl = at(P, "..=");
        next(P);
        Node *n = mk(P, E_RANGE, loc);
        if (incl) n->flags |= NF_INCLUSIVE;
        if (at_expr_start(P) && !(no_struct && at(P, "{"))) n->b = parse_expr_bp(P, 3, no_struct);
        lhs = n;
    } else {
        lhs = parse_unary(P, no_struct);
    }
    for (;;) {
        Token *t = peek(P);
        if (t->kind == TK_IDENT && t->text == K_as) {
            if (21 < min_bp) break;
            next(P);
            Node *n = mk(P, E_CAST, t->loc);
            n->a = lhs;
            n->b = parse_type(P);
            lhs = n;
            continue;
        }
        if (t->kind != TK_PUNCT) break;
        if (is_p(t, "=")) {
            if (1 < min_bp) break;
            next(P);
            Node *n = mk(P, E_ASSIGN, t->loc);
            n->a = lhs;
            n->b = parse_expr_bp(P, 1, no_struct);
            lhs = n;
            continue;
        }
        int ai;
        for (ai = 0; assignops[ai].op; ai++)
            if (is_p(t, assignops[ai].op)) break;
        if (assignops[ai].op) {
            if (1 < min_bp) break;
            next(P);
            Node *n = mk(P, E_OPASSIGN, t->loc);
            n->op = assignops[ai].bop;
            n->a = lhs;
            n->b = parse_expr_bp(P, 1, no_struct);
            lhs = n;
            continue;
        }
        if (is_p(t, "..") || is_p(t, "..=")) {
            if (2 < min_bp) break;
            bool incl = is_p(t, "..=");
            next(P);
            Node *n = mk(P, E_RANGE, t->loc);
            n->a = lhs;
            if (incl) n->flags |= NF_INCLUSIVE;
            if (at_expr_start(P) && !(no_struct && at(P, "{"))) n->b = parse_expr_bp(P, 3, no_struct);
            lhs = n;
            continue;
        }
        int bi;
        for (bi = 0; binops[bi].op; bi++)
            if (is_p(t, binops[bi].op)) break;
        if (!binops[bi].op) break;
        if (binops[bi].lbp < min_bp) break;
        next(P);
        Node *rhs = parse_expr_bp(P, binops[bi].rbp, no_struct);
        Node *n = mk(P, binops[bi].kind, t->loc);
        n->op = binops[bi].bop;
        n->a = lhs;
        n->b = rhs;
        lhs = n;
        // comparisons don't chain
        if (binops[bi].lbp == 7 && peek(P)->kind == TK_PUNCT) {
            for (int k = 2; k <= 7; k++)
                if (is_p(peek(P), binops[k].op)) fatal_at(peek(P)->loc, "comparison operators cannot be chained");
        }
    }
    return lhs;
}

static Node *parse_expr(Parser *P) { return parse_expr_bp(P, 0, false); }
static Node *parse_expr_ns(Parser *P) { return parse_expr_bp(P, 0, true); }

// ---------- statements and blocks ----------

static bool at_item_start(Parser *P) {
    Token *t = peek(P);
    if (is_p(t, "#")) return true;
    if (t->kind != TK_IDENT) return false;
    const char *k = t->text;
    if (k == K_fn || k == K_struct || k == K_enum || k == K_trait || k == K_impl || k == K_mod || k == K_use ||
        k == K_static || k == K_pub || k == K_extern || k == K_type || k == K_macro_rules)
        return k != K_type || peekn(P, 1)->kind == TK_IDENT;
    if (k == K_const) return !is_p(peekn(P, 1), "{") && (peekn(P, 1)->kind == TK_IDENT);
    if (k == K_unsafe) {
        Token *n = peekn(P, 1);
        return is_kw(n, K_fn) || is_kw(n, K_impl) || is_kw(n, K_trait) || is_kw(n, K_extern);
    }
    return false;
}

static Node *parse_block(Parser *P) {
    Loc loc = peek(P)->loc;
    expect(P, "{");
    Node *blk = mk(P, E_BLOCK, loc);
    return parse_block_expr_tail(P, blk);
}

static Node *parse_block_expr_tail(Parser *P, Node *blk) {
    while (!at(P, "}")) {
        Loc loc = peek(P)->loc;
        if (eat(P, ";")) continue;
        if (at_item_start(P)) {
            List attrs = {0};
            bool skip = false;
            parse_attrs(P, &attrs, &skip);
            if (!at_item_start(P) || at(P, "#")) {
                // attributes on a statement/expression: parse it and keep going
                if (skip) {
                    // #[cfg(...)] on a statement: drop it
                    Node *e = parse_expr(P);
                    (void)e;
                    eat(P, ";");
                    continue;
                }
                goto stmt;
            }
            Item *it = parse_item(P, &attrs);
            if (skip || !it) continue;
            Node *s = mk(P, S_ITEM, loc);
            s->item = it;
            list_push(&blk->list, s);
            continue;
        }
    stmt:
        if (at_kw(P, K_let)) {
            next(P);
            Node *s = mk(P, S_LET, loc);
            s->a = parse_pattern_top(P);
            if (eat(P, ":")) s->b = parse_type(P);
            if (eat(P, "=")) {
                s->c = parse_expr(P);
                if (eat_kw(P, K_else)) list_push(&s->list, parse_block(P));
            }
            expect(P, ";");
            list_push(&blk->list, s);
            continue;
        }
        Node *e;
        // an expression statement that starts block-like ends at its `}`:
        // `if c { } (a, b)` is two statements
        if (at(P, "{") || at_kw(P, K_if) || at_kw(P, K_match) || at_kw(P, K_loop) || at_kw(P, K_while) ||
            at_kw(P, K_for) || (at_kw(P, K_unsafe) && is_p(peekn(P, 1), "{")) ||
            (peek(P)->kind == TK_LIFETIME && is_p(peekn(P, 1), ":"))) {
            e = parse_primary(P, false);
            if (at(P, ".") || at(P, "?")) {
                e = parse_postfix(P, e, false);
                if (!at(P, ";") && !at(P, "}")) fatal_at(peek(P)->loc, "this expression form is not supported here; wrap it in parentheses");
            }
        } else
            e = parse_expr(P);
        if (eat(P, ";")) {
            Node *s = mk(P, S_SEMI, loc);
            s->a = e;
            list_push(&blk->list, s);
            continue;
        }
        if (at(P, "}")) {
            blk->a = e;
            break;
        }
        if (block_like(e)) {
            Node *s = mk(P, S_EXPR, loc);
            s->a = e;
            list_push(&blk->list, s);
            continue;
        }
        expected(P, "`;` or `}`");
    }
    expect(P, "}");
    return blk;
}

// ---------- items ----------

// #[...] and #![...]: derives are collected; #[cfg(test)] and other cfgs
// we don't build for mark the item to be skipped.
static void parse_attrs(Parser *P, List *attrs, bool *cfg_skip) {
    while (at(P, "#")) {
        next(P);
        eat(P, "!");
        expect(P, "[");
        int from = P->pos;
        int depth = 1;
        const char *name = peek(P)->text;
        if (name == intern0("derive") && is_p(peekn(P, 1), "(")) {
            next(P);
            next(P);
            while (!at(P, ")")) {
                Path *p = parse_path(P, false);
                PathSeg *last = p->segs.items[p->segs.len - 1];
                list_push(attrs, (void *)intern0(fmt("derive:%s", last->name)));
                if (!eat(P, ",")) break;
            }
            expect(P, ")");
            expect(P, "]");
            continue;
        }
        if (name == intern0("cfg") && is_p(peekn(P, 1), "(")) {
            // cfg(test), cfg(feature = ...), cfg(windows)... are off; cfg(unix), cfg(not(test)) on
            const char *what = peekn(P, 2)->text;
            if (what == intern0("not")) {
                // cfg(not(x)): on unless x is unix/target_os
                const char *inner = peekn(P, 4)->text;
                if (inner == intern0("unix") || inner == intern0("target_os")) *cfg_skip = true;
            } else if (what != intern0("unix") && what != intern0("all") && what != intern0("any")) {
                *cfg_skip = true;
            }
        }
        if (name == intern0("lang") && is_p(peekn(P, 1), "=") && peekn(P, 2)->kind == TK_STR) {
            list_push(attrs, (void *)intern0(fmt("lang:%s", peekn(P, 2)->str)));
        }
        if (name == intern0("intrinsic")) list_push(attrs, (void *)intern0("intrinsic"));
        if (name == intern0("test")) list_push(attrs, (void *)intern0("test"));
        if (name == intern0("default") && is_p(peekn(P, 1), "]")) list_push(attrs, (void *)intern0("default"));
        if (name == intern0("repr") && is_p(peekn(P, 1), "(")) {
            list_push(attrs, (void *)intern0(fmt("repr:%s", peekn(P, 2)->text)));
        }
        if (name == intern0("link_name") && is_p(peekn(P, 1), "=") && peekn(P, 2)->kind == TK_STR)
            list_push(attrs, (void *)intern0(fmt("link_name:%s", peekn(P, 2)->str)));
        (void)from;
        while (depth > 0) {
            Token *t = next(P);
            if (t->kind == TK_EOF) fatal_at(t->loc, "unterminated attribute");
            if (is_p(t, "[")) depth++;
            if (is_p(t, "]")) depth--;
        }
    }
}

static bool has_attr(List *attrs, const char *a) {
    a = intern0(a);
    for (int i = 0; i < attrs->len; i++)
        if (attrs->items[i] == a) return true;
    return false;
}

static const char *attr_value(List *attrs, const char *prefix) {
    int n = strlen(prefix);
    for (int i = 0; i < attrs->len; i++)
        if (strncmp(attrs->items[i], prefix, n) == 0) return (const char *)attrs->items[i] + n;
    return NULL;
}

static void skip_vis(Parser *P, bool *is_pub) {
    if (eat_kw(P, K_pub)) {
        if (is_pub) *is_pub = true;
        if (at(P, "(")) {
            next(P);
            while (!at(P, ")")) next(P);
            next(P);
        }
    }
}

static int impl_param_count;
static void rewrite_impl_param(FnDecl *fd, Node *t) {
    if (!t) return;
    if (t->kind == T_IMPL) {
        GenericParam *gp = xmalloc(sizeof *gp);
        gp->name = intern0(fmt("impl#%d", ++impl_param_count));
        gp->bounds = t->list;
        list_push(&fd->generics->params, gp);
        t->kind = T_PATH;
        t->path = xmalloc(sizeof(Path));
        PathSeg *sg = xmalloc(sizeof(PathSeg));
        sg->name = gp->name;
        list_push(&t->path->segs, sg);
        return;
    }
    rewrite_impl_param(fd, t->a);
    if (t->kind == T_TUPLE)
        for (int i = 0; i < t->list.len; i++) rewrite_impl_param(fd, t->list.items[i]);
}

static FnDecl *parse_fn(Parser *P, bool in_trait) {
    Loc loc = peek(P)->loc;
    FnDecl *fd = xmalloc(sizeof(FnDecl));
    fd->loc = loc;
    fd->name = expect_ident(P);
    fd->generics = parse_generics(P);
    int saved = P->next_id;
    P->next_id = 0;
    expect(P, "(");
    // self parameter
    {
        int save = P->pos;
        bool amp = eat(P, "&");
        if (amp && peek(P)->kind == TK_LIFETIME) next(P);
        bool mut = eat_kw(P, K_mut);
        if (at_kw(P, K_self) && !is_p(peekn(P, 1), "::")) {
            next(P);
            if (amp) fd->self_kind = mut ? SELF_MUTREF : SELF_REF;
            else {
                fd->self_kind = SELF_VALUE;
                fd->self_mut = mut;
            }
            if (!amp && eat(P, ":")) {
                fd->self_kind = SELF_TYPED;
                fd->self_ty = parse_type(P);
                Node *st = fd->self_ty;
                bool is_self = false;
                if (st->kind == T_REF && st->a->kind == T_PATH && st->a->path->segs.len == 1 &&
                    ((PathSeg *)st->a->path->segs.items[0])->name == K_Self) {
                    fd->self_kind = (st->flags & NF_MUT) ? SELF_MUTREF : SELF_REF;
                    is_self = true;
                }
                if (st->kind == T_PATH && st->path->segs.len == 1 && ((PathSeg *)st->path->segs.items[0])->name == K_Self) {
                    fd->self_kind = SELF_VALUE;
                    is_self = true;
                }
                (void)is_self;
            }
            if (!eat(P, ",")) goto params_done;
        } else P->pos = save;
    }
    while (!at(P, ")")) {
        List attrs = {0};
        bool skip = false;
        parse_attrs(P, &attrs, &skip);
        Param *pm = xmalloc(sizeof *pm);
        if (in_trait && peek(P)->kind == TK_IDENT && !is_p(peekn(P, 1), ":")) {
            // anonymous parameter in a trait (old style): just a type
            pm->pat = mk(P, P_WILD, peek(P)->loc);
            pm->ty = parse_type(P);
        } else {
            pm->pat = parse_pattern_top(P);
            expect(P, ":");
            pm->ty = parse_type(P);
        }
        list_push(&fd->params, pm);
        if (!eat(P, ",")) break;
    }
params_done:
    expect(P, ")");
    // `impl Trait` parameters are anonymous generic parameters
    for (int i = 0; i < fd->params.len; i++) rewrite_impl_param(fd, ((Param *)fd->params.items[i])->ty);
    if (eat(P, "->")) fd->ret = parse_type(P);
    parse_where(P, fd->generics);
    if (at(P, "{")) fd->body = parse_block(P);
    else expect(P, ";");
    fd->nids = P->next_id;
    P->next_id = saved;
    return fd;
}

static void parse_fields(Parser *P, Variant *v, bool tuple) {
    const char *close = tuple ? ")" : "}";
    int i = 0;
    while (!at(P, close)) {
        List attrs = {0};
        bool skip = false;
        parse_attrs(P, &attrs, &skip);
        FieldDef *fd = xmalloc(sizeof *fd);
        skip_vis(P, &fd->is_pub);
        if (tuple) fd->name = intern0(fmt("%d", i));
        else {
            fd->name = expect_ident(P);
            expect(P, ":");
        }
        fd->ty = parse_type(P);
        list_push(&v->fields, fd);
        i++;
        if (!eat(P, ",")) break;
    }
    expect(P, close);
}

static UseTree *parse_use_tree(Parser *P) {
    UseTree *u = xmalloc(sizeof *u);
    u->prefix = xmalloc(sizeof(Path));
    if (eat(P, "::")) u->prefix->global = true;
    for (;;) {
        if (at(P, "*")) {
            next(P);
            u->glob = true;
            return u;
        }
        if (at(P, "{")) {
            next(P);
            u->has_children = true;
            while (!at(P, "}")) {
                list_push(&u->children, parse_use_tree(P));
                if (!eat(P, ",")) break;
            }
            expect(P, "}");
            return u;
        }
        Token *t = peek(P);
        if (t->kind != TK_IDENT) expected(P, "identifier");
        next(P);
        PathSeg *seg = xmalloc(sizeof *seg);
        seg->name = t->text;
        list_push(&u->prefix->segs, seg);
        if (!eat(P, "::")) break;
    }
    if (eat_kw(P, K_as)) {
        if (at_kw(P, K_underscore)) {
            next(P);
            u->alias = K_underscore;
        } else u->alias = expect_ident(P);
    }
    return u;
}

static void parse_items(Parser *P, Module *m, const char *close);

static char *read_file(const char *path, int *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[8192];
    size_t k;
    buf_add(&b, "", 0);
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, k);
    fclose(f);
    *len = b.len;
    return b.s;
}

Module *parse_file(const char *path, const char *name, Module *parent, bool mod_rs);

static void skip_balanced(Parser *P) {
    const char *open = peek(P)->text;
    const char *close = !strcmp(open, "(") ? ")" : !strcmp(open, "[") ? "]" : "}";
    next(P);
    int depth = 1;
    while (depth > 0) {
        Token *t = next(P);
        if (t->kind == TK_EOF) fatal_at(t->loc, "unbalanced delimiters");
        if (is_p(t, open)) depth++;
        if (is_p(t, close)) depth--;
    }
}

static Item *parse_item(Parser *P, List *attrs) {
    Loc loc = peek(P)->loc;
    Item *it = xmalloc(sizeof(Item));
    it->loc = loc;
    it->attrs = *attrs;
    skip_vis(P, &it->is_pub);
    bool is_unsafe = eat_kw(P, K_unsafe);
    (void)is_unsafe;
    if (at_kw(P, K_macro_rules)) {
        fatal_at(loc, "macro_rules! is not supported by this compiler yet");
    }
    if (at_kw(P, K_async)) fatal_at(loc, "async is not supported");
    if (at_kw(P, K_const) && is_kw(peekn(P, 1), K_fn)) next(P);
    if (at_kw(P, K_extern)) {
        next(P);
        if (peek(P)->kind == TK_STR) next(P);
        if (at(P, "{")) {
            // extern "C" { fn ...; }
            next(P);
            it->kind = I_EXTERN;
            it->mod = P->mod;
            Module *dummy = xmalloc(sizeof(Module));
            while (!at(P, "}")) {
                List a2 = {0};
                bool skip = false;
                parse_attrs(P, &a2, &skip);
                skip_vis(P, NULL);
                if (eat_kw(P, K_static)) fatal_at(peek(P)->loc, "extern statics are not supported");
                if (!eat_kw(P, K_fn)) expected(P, "`fn`");
                Item *fi = xmalloc(sizeof(Item));
                fi->kind = I_FN;
                fi->is_pub = true;
                fi->fn = parse_fn(P, false);
                fi->fn->is_extern = true;
                fi->fn->link_name = attr_value(&a2, "link_name:");
                fi->name = fi->fn->name;
                fi->loc = fi->fn->loc;
                fi->mod = P->mod;
                fi->fn->mod = P->mod;
                list_push(&P->mod->items, fi);
            }
            expect(P, "}");
            (void)dummy;
            return NULL;
        }
        if (eat_kw(P, K_crate)) {
            expect_ident(P);
            if (eat_kw(P, K_as)) expect_ident(P);
            expect(P, ";");
            return NULL;
        }
    }
    if (eat_kw(P, K_fn)) {
        it->kind = I_FN;
        it->fn = parse_fn(P, false);
        it->fn->is_pub = it->is_pub;
        it->name = it->fn->name;
        it->fn->is_intrinsic = has_attr(attrs, "intrinsic");
        it->fn->is_test = has_attr(attrs, "test");
        it->fn->mod = P->mod;
        return it;
    }
    if (eat_kw(P, K_struct) || at_kw(P, intern0("union"))) {
        if (at_kw(P, intern0("union"))) fatal_at(loc, "unions are not supported");
        it->kind = I_STRUCT;
        AdtDef *a = xmalloc(sizeof(AdtDef));
        a->kind = ADT_STRUCT;
        a->loc = loc;
        a->name = it->name = expect_ident(P);
        int g0 = P->pos;
        a->generics = parse_generics(P);
        a->gen_src = src_text(P, g0, P->pos);
        a->mod = P->mod;
        Variant *v = xmalloc(sizeof(Variant));
        v->name = a->name;
        v->adt = a;
        int w0 = P->pos;
        parse_where(P, a->generics);
        a->where_src = P->pos > w0 ? src_text(P, w0 + 1, P->pos) : "";
        if (eat(P, ";")) v->kind = VK_UNIT;
        else if (at(P, "(")) {
            next(P);
            v->kind = VK_TUPLE;
            parse_fields(P, v, true);
            parse_where(P, a->generics);
            expect(P, ";");
        } else {
            expect(P, "{");
            v->kind = VK_STRUCT;
            parse_fields(P, v, false);
        }
        list_push(&a->variants, v);
        it->adt = a;
        goto derives;
    }
    if (eat_kw(P, K_enum)) {
        it->kind = I_ENUM;
        AdtDef *a = xmalloc(sizeof(AdtDef));
        a->kind = ADT_ENUM;
        a->loc = loc;
        a->name = it->name = expect_ident(P);
        int g0 = P->pos;
        a->generics = parse_generics(P);
        a->gen_src = src_text(P, g0, P->pos);
        a->mod = P->mod;
        int w0 = P->pos;
        parse_where(P, a->generics);
        a->where_src = P->pos > w0 ? src_text(P, w0 + 1, P->pos) : "";
        expect(P, "{");
        int64_t discr = 0;
        while (!at(P, "}")) {
            List a2 = {0};
            bool skip = false;
            parse_attrs(P, &a2, &skip);
            Variant *v = xmalloc(sizeof(Variant));
            v->name = expect_ident(P);
            v->adt = a;
            v->index = a->variants.len;
            if (at(P, "(")) {
                next(P);
                v->kind = VK_TUPLE;
                parse_fields(P, v, true);
            } else if (at(P, "{")) {
                next(P);
                v->kind = VK_STRUCT;
                parse_fields(P, v, false);
            } else v->kind = VK_UNIT;
            if (eat(P, "=")) {
                v->discr = parse_expr(P);
                Node *d = v->discr;
                bool neg = false;
                if (d->kind == E_UNARY && d->op == UN_NEG) neg = true, d = d->a;
                if (d->kind != E_INT) fatal_at(d->loc, "enum discriminants must be integer literals here");
                discr = neg ? -(int64_t)d->ival : (int64_t)d->ival;
            }
            v->discr_val = discr++;
            if (has_attr(&a2, "default")) a->default_variant = v->index + 1;
            list_push(&a->variants, v);
            if (!eat(P, ",")) break;
        }
        expect(P, "}");
        it->adt = a;
    derives:
        for (int i = 0; i < attrs->len; i++) {
            const char *s = attrs->items[i];
            if (!strncmp(s, "derive:", 7)) list_push(&it->adt->derives, (void *)intern0(s + 7));
            if (!strcmp(s, "derive:Copy")) it->adt->is_copy = true;
            if (!strncmp(s, "lang:", 5)) it->adt->lang = intern0(s + 5);
            if (!strncmp(s, "repr:", 5)) {
                static const char *names[] = {"i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize"};
                for (int k = 0; k < 12; k++)
                    if (!strcmp(s + 5, names[k])) it->adt->repr_int = k + 1;
            }
        }
        return it;
    }
    if (eat_kw(P, K_trait)) {
        it->kind = I_TRAIT;
        TraitDef *tr = xmalloc(sizeof(TraitDef));
        tr->loc = loc;
        tr->name = it->name = expect_ident(P);
        tr->generics = parse_generics(P);
        tr->mod = P->mod;
        tr->lang = attr_value(attrs, "lang:");
        if (tr->lang) tr->lang = intern0(tr->lang);
        if (eat(P, ":")) parse_bounds(P, &tr->supers);
        parse_where(P, tr->generics);
        expect(P, "{");
        while (!at(P, "}")) {
            List a2 = {0};
            bool skip = false;
            parse_attrs(P, &a2, &skip);
            skip_vis(P, NULL);
            eat_kw(P, K_unsafe);
            if (eat_kw(P, K_fn)) {
                FnDecl *fd = parse_fn(P, true);
                fd->trait = tr;
                fd->mod = P->mod;
                fd->index = tr->methods.len;
                fd->is_pub = true;
                fd->is_intrinsic = has_attr(&a2, "intrinsic");
                list_push(&tr->methods, fd);
            } else if (eat_kw(P, K_type)) {
                AssocTy *at_ = xmalloc(sizeof *at_);
                at_->name = expect_ident(P);
                if (eat(P, ":")) parse_bounds(P, &at_->bounds);
                if (eat(P, "=")) at_->def = parse_type(P);
                expect(P, ";");
                list_push(&tr->assoc, at_);
            } else if (eat_kw(P, K_const)) {
                Item *ci = xmalloc(sizeof(Item));
                ci->kind = I_CONST;
                ci->loc = peek(P)->loc;
                ci->name = expect_ident(P);
                expect(P, ":");
                ci->ty = parse_type(P);
                int saved = P->next_id;
                P->next_id = 0;
                if (eat(P, "=")) ci->expr = parse_expr(P);
                ci->nids = P->next_id;
                P->next_id = saved;
                expect(P, ";");
                ci->mod = P->mod;
                list_push(&tr->consts, ci);
            } else expected(P, "`fn`, `type` or `const`");
        }
        expect(P, "}");
        it->trait = tr;
        return it;
    }
    if (eat_kw(P, K_impl)) {
        it->kind = I_IMPL;
        ImplDef *im = xmalloc(sizeof(ImplDef));
        im->loc = loc;
        // impl<T> - but not impl <T as X>::... (never valid anyway)
        im->generics = parse_generics(P);
        im->mod = P->mod;
        if (eat(P, "!")) im->negative = true;
        Node *first = parse_type(P);
        if (eat_kw(P, K_for)) {
            if (first->kind != T_PATH) fatal_at(first->loc, "expected a trait");
            im->trait_path = first->path;
            im->self_ty = parse_type(P);
        } else im->self_ty = first;
        parse_where(P, im->generics);
        expect(P, "{");
        while (!at(P, "}")) {
            List a2 = {0};
            bool skip = false;
            parse_attrs(P, &a2, &skip);
            bool pub = false;
            skip_vis(P, &pub);
            eat_kw(P, intern0("default"));
            eat_kw(P, K_unsafe);
            if (at_kw(P, K_const) && is_kw(peekn(P, 1), K_fn)) next(P);
            if (eat_kw(P, K_fn)) {
                FnDecl *fd = parse_fn(P, false);
                fd->impl = im;
                fd->mod = P->mod;
                fd->is_pub = pub;
                fd->index = im->methods.len;
                fd->is_intrinsic = has_attr(&a2, "intrinsic");
                if (!skip) list_push(&im->methods, fd);
            } else if (eat_kw(P, K_type)) {
                AssocTy *at_ = xmalloc(sizeof *at_);
                at_->name = expect_ident(P);
                parse_generics(P);
                expect(P, "=");
                at_->def = parse_type(P);
                expect(P, ";");
                list_push(&im->assoc, at_);
            } else if (eat_kw(P, K_const)) {
                Item *ci = xmalloc(sizeof(Item));
                ci->kind = I_CONST;
                ci->loc = peek(P)->loc;
                ci->name = expect_ident(P);
                expect(P, ":");
                ci->ty = parse_type(P);
                expect(P, "=");
                int saved = P->next_id;
                P->next_id = 0;
                ci->expr = parse_expr(P);
                ci->nids = P->next_id;
                P->next_id = saved;
                expect(P, ";");
                ci->mod = P->mod;
                list_push(&im->consts, ci);
            } else expected(P, "`fn`, `type` or `const`");
        }
        expect(P, "}");
        it->impl = im;
        return it;
    }
    if (eat_kw(P, K_mod)) {
        it->kind = I_MOD;
        it->name = expect_ident(P);
        if (eat(P, ";")) {
            // file module
            const char *base = P->mod_rs ? P->dir : fmt("%s/%s", P->dir, P->mod->name);
            const char *p1 = fmt("%s/%s.rs", base, it->name);
            const char *p2 = fmt("%s/%s/mod.rs", base, it->name);
            if (access(p1, R_OK) == 0) it->mod = parse_file(p1, it->name, P->mod, false);
            else if (access(p2, R_OK) == 0) it->mod = parse_file(p2, it->name, P->mod, true);
            else fatal_at(loc, "file not found for module `%s` (looked for %s and %s)", it->name, p1, p2);
            return it;
        }
        Module *m = xmalloc(sizeof(Module));
        m->name = it->name;
        m->parent = P->mod;
        Module *saved = P->mod;
        const char *saved_dir = P->dir;
        bool saved_rs = P->mod_rs;
        P->dir = P->mod_rs ? P->dir : fmt("%s/%s", P->dir, saved->name);
        P->mod = m;
        P->mod_rs = false;
        expect(P, "{");
        parse_items(P, m, "}");
        expect(P, "}");
        P->mod = saved;
        P->dir = saved_dir;
        P->mod_rs = saved_rs;
        it->mod = m;
        return it;
    }
    if (eat_kw(P, K_use)) {
        it->kind = I_USE;
        it->use = parse_use_tree(P);
        expect(P, ";");
        return it;
    }
    if (at_kw(P, K_const) || at_kw(P, K_static)) {
        it->kind = at_kw(P, K_const) ? I_CONST : I_STATIC;
        next(P);
        if (eat_kw(P, K_mut)) it->is_mut = true;
        if (at_kw(P, K_underscore)) {
            next(P);
            it->name = K_underscore;
        } else it->name = expect_ident(P);
        expect(P, ":");
        it->ty = parse_type(P);
        expect(P, "=");
        int saved = P->next_id;
        P->next_id = 0;
        it->expr = parse_expr(P);
        it->nids = P->next_id;
        P->next_id = saved;
        expect(P, ";");
        return it;
    }
    if (eat_kw(P, K_type)) {
        it->kind = I_TYPE;
        it->name = expect_ident(P);
        it->generics = parse_generics(P);
        expect(P, "=");
        it->ty = parse_type(P);
        expect(P, ";");
        return it;
    }
    expected(P, "item");
}

static void parse_items(Parser *P, Module *m, const char *close);

// ---------- #[derive] ----------
// A derive becomes impl source text, parsed like the user's own code.

static void derive_head(Buf *b, AdtDef *a, const char *trait, const char *bound) {
    // impl<generics> trait for Name<params> where params: bound, original preds
    Generics *g = a->generics;
    const char *gs = a->gen_src && *a->gen_src ? a->gen_src : "";
    buf_printf(b, "impl%s %s for %s", gs, trait, a->name);
    if (g->params.len) {
        buf_adds(b, "<");
        for (int i = 0; i < g->params.len; i++)
            buf_printf(b, "%s%s", i ? ", " : "", ((GenericParam *)g->params.items[i])->name);
        buf_adds(b, ">");
    }
    bool any = false;
    for (int i = 0; i < g->params.len; i++) {
        GenericParam *gp = g->params.items[i];
        if (gp->is_const || !bound) continue;
        buf_printf(b, "%s%s: %s", any ? ", " : " where ", gp->name, bound);
        any = true;
    }
    if (a->where_src && *a->where_src) buf_printf(b, "%s%s", any ? ", " : " where ", a->where_src);
    buf_adds(b, " {\n");
}

// pattern for variant v binding fields as <pfx>0, <pfx>1...
static void derive_pat(Buf *b, AdtDef *a, Variant *v, const char *pfx) {
    if (a->kind == ADT_ENUM) buf_printf(b, "%s::%s", a->name, v->name);
    else buf_printf(b, "%s", a->name);
    if (v->kind == VK_UNIT) return;
    buf_adds(b, v->kind == VK_TUPLE ? "(" : " { ");
    for (int i = 0; i < v->fields.len; i++) {
        FieldDef *f = v->fields.items[i];
        if (v->kind == VK_TUPLE) buf_printf(b, "%s%s%d", i ? ", " : "", pfx, i);
        else buf_printf(b, "%s%s: %s%d", i ? ", " : "", f->name, pfx, i);
    }
    buf_adds(b, v->kind == VK_TUPLE ? ")" : " }");
}

static void derive_one(Buf *b, AdtDef *a, const char *d) {
    bool is_copy = false;
    for (int i = 0; i < a->derives.len; i++)
        if (!strcmp(a->derives.items[i], "Copy")) is_copy = true;
    const char *S = "::std";
    if (!strcmp(d, "Copy") || !strcmp(d, "Eq")) {
        derive_head(b, a, fmt("%s::%s", S, !strcmp(d, "Copy") ? "marker::Copy" : "cmp::Eq"), fmt("%s::%s", S, !strcmp(d, "Copy") ? "marker::Copy" : "cmp::Eq"));
        buf_adds(b, "}\n");
        return;
    }
    if (!strcmp(d, "Clone")) {
        derive_head(b, a, "::std::clone::Clone", "::std::clone::Clone");
        buf_adds(b, "fn clone(&self) -> Self {\n");
        if (is_copy) buf_adds(b, "*self\n");
        else {
            buf_adds(b, "match self {\n");
            for (int k = 0; k < a->variants.len; k++) {
                Variant *v = a->variants.items[k];
                derive_pat(b, a, v, "__a");
                buf_adds(b, " => ");
                if (a->kind == ADT_ENUM) buf_printf(b, "%s::%s", a->name, v->name);
                else buf_printf(b, "%s", a->name);
                if (v->kind != VK_UNIT) {
                    buf_adds(b, v->kind == VK_TUPLE ? "(" : " { ");
                    for (int i = 0; i < v->fields.len; i++) {
                        FieldDef *f = v->fields.items[i];
                        if (v->kind == VK_STRUCT) buf_printf(b, "%s: ", f->name);
                        buf_printf(b, "::std::clone::Clone::clone(__a%d), ", i);
                    }
                    buf_adds(b, v->kind == VK_TUPLE ? ")" : " }");
                }
                buf_adds(b, ",\n");
            }
            buf_adds(b, "}\n");
        }
        buf_adds(b, "}\n}\n");
        return;
    }
    if (!strcmp(d, "Debug")) {
        derive_head(b, a, "::std::fmt::Debug", "::std::fmt::Debug");
        buf_adds(b, "fn fmt(&self, f: &mut ::std::fmt::Formatter) -> ::std::fmt::Result {\nmatch self {\n");
        for (int k = 0; k < a->variants.len; k++) {
            Variant *v = a->variants.items[k];
            derive_pat(b, a, v, "__a");
            buf_adds(b, " => ");
            if (v->kind == VK_UNIT) buf_printf(b, "f.write_str(\"%s\")", v->name);
            else if (v->kind == VK_TUPLE) {
                buf_printf(b, "f.debug_tuple(\"%s\")", v->name);
                for (int i = 0; i < v->fields.len; i++) buf_printf(b, ".field(__a%d)", i);
                buf_adds(b, ".finish()");
            } else {
                buf_printf(b, "f.debug_struct(\"%s\")", v->name);
                for (int i = 0; i < v->fields.len; i++)
                    buf_printf(b, ".field(\"%s\", __a%d)", ((FieldDef *)v->fields.items[i])->name, i);
                buf_adds(b, ".finish()");
            }
            buf_adds(b, ",\n");
        }
        buf_adds(b, "}\n}\n}\n");
        return;
    }
    if (!strcmp(d, "PartialEq")) {
        derive_head(b, a, "::std::cmp::PartialEq", "::std::cmp::PartialEq");
        buf_adds(b, "fn eq(&self, other: &Self) -> bool {\n");
        if (a->kind == ADT_ENUM)
            buf_adds(b, "if ::std::intrinsics::discriminant(self) != ::std::intrinsics::discriminant(other) { return false; }\n");
        buf_adds(b, "match (self, other) {\n");
        for (int k = 0; k < a->variants.len; k++) {
            Variant *v = a->variants.items[k];
            if (v->kind == VK_UNIT) continue;
            buf_adds(b, "(");
            derive_pat(b, a, v, "__a");
            buf_adds(b, ", ");
            derive_pat(b, a, v, "__b");
            buf_adds(b, ") => true");
            for (int i = 0; i < v->fields.len; i++) buf_printf(b, " && ::std::cmp::PartialEq::eq(__a%d, __b%d)", i, i);
            buf_adds(b, ",\n");
        }
        buf_adds(b, "_ => true,\n}\n}\n}\n");
        return;
    }
    if (!strcmp(d, "PartialOrd") || !strcmp(d, "Ord")) {
        bool ord = !strcmp(d, "Ord");
        derive_head(b, a, ord ? "::std::cmp::Ord" : "::std::cmp::PartialOrd", ord ? "::std::cmp::Ord" : "::std::cmp::PartialOrd");
        const char *m = ord ? "cmp" : "partial_cmp";
        const char *eq = ord ? "::std::cmp::Ordering::Equal" : "::std::option::Option::Some(::std::cmp::Ordering::Equal)";
        buf_printf(b, "fn %s(&self, other: &Self) -> %s {\n", m, ord ? "::std::cmp::Ordering" : "::std::option::Option<::std::cmp::Ordering>");
        if (a->kind == ADT_ENUM) {
            for (int w = 0; w < 2; w++) {
                buf_adds(b, w ? "let __j = match other {" : "let __i = match self {");
                for (int k = 0; k < a->variants.len; k++) {
                    Variant *v = a->variants.items[k];
                    buf_printf(b, " %s::%s%s => %d,", a->name, v->name, v->kind == VK_TUPLE ? "(..)" : v->kind == VK_STRUCT ? " { .. }" : "", k);
                }
                buf_adds(b, " };\n");
            }
            buf_printf(b, "if __i != __j { return ::std::cmp::%s::%s(&__i, &__j); }\n", ord ? "Ord" : "PartialOrd", m);
        }
        buf_adds(b, "match (self, other) {\n");
        for (int k = 0; k < a->variants.len; k++) {
            Variant *v = a->variants.items[k];
            if (v->kind == VK_UNIT) continue;
            buf_adds(b, "(");
            derive_pat(b, a, v, "__a");
            buf_adds(b, ", ");
            derive_pat(b, a, v, "__b");
            buf_adds(b, ") => {\n");
            for (int i = 0; i < v->fields.len; i++)
                buf_printf(b, "match ::std::cmp::%s::%s(__a%d, __b%d) { %s => {} __c => return __c, }\n", ord ? "Ord" : "PartialOrd", m, i, i, eq);
            buf_printf(b, "%s\n}\n", eq);
        }
        buf_printf(b, "_ => %s,\n}\n}\n}\n", eq);
        return;
    }
    if (!strcmp(d, "Hash")) {
        derive_head(b, a, "::std::hash::Hash", "::std::hash::Hash");
        buf_adds(b, "fn hash<__H: ::std::hash::Hasher>(&self, state: &mut __H) {\n");
        if (a->kind == ADT_ENUM) buf_adds(b, "::std::hash::Hash::hash(&::std::intrinsics::discriminant(self), state);\n");
        buf_adds(b, "match self {\n");
        for (int k = 0; k < a->variants.len; k++) {
            Variant *v = a->variants.items[k];
            derive_pat(b, a, v, "__a");
            buf_adds(b, " => {");
            for (int i = 0; i < v->fields.len; i++) buf_printf(b, " ::std::hash::Hash::hash(__a%d, state);", i);
            buf_adds(b, " }\n");
        }
        buf_adds(b, "}\n}\n}\n");
        return;
    }
    if (!strcmp(d, "Default")) {
        derive_head(b, a, "::std::default::Default", "::std::default::Default");
        buf_adds(b, "fn default() -> Self {\n");
        Variant *v = a->variants.items[a->kind == ADT_ENUM ? (a->default_variant ? a->default_variant - 1 : 0) : 0];
        if (a->kind == ADT_ENUM) buf_printf(b, "%s::%s", a->name, v->name);
        else buf_printf(b, "%s", a->name);
        if (v->kind != VK_UNIT) {
            buf_adds(b, v->kind == VK_TUPLE ? "(" : " { ");
            for (int i = 0; i < v->fields.len; i++) {
                FieldDef *f = v->fields.items[i];
                if (v->kind == VK_STRUCT) buf_printf(b, "%s: ", f->name);
                buf_adds(b, "::std::default::Default::default(), ");
            }
            buf_adds(b, v->kind == VK_TUPLE ? ")" : " }");
        }
        buf_adds(b, "\n}\n}\n");
        return;
    }
    fatal_at(a->loc, "cannot derive `%s`", d);
}

static void derive_items(Parser *P, Module *m, AdtDef *a) {
    Buf b = {0};
    for (int i = 0; i < a->derives.len; i++) derive_one(&b, a, a->derives.items[i]);
    buf_addc(&b, 0);
    if (getenv("EXS_RUSTC_SHOW_DERIVES")) fprintf(stderr, "%s", b.s);
    SrcFile *f = xmalloc(sizeof *f);
    f->path = a->loc.file ? a->loc.file->path : "<derive>";
    f->text = b.s;
    f->len = strlen(b.s);
    Parser Q = *P;
    Q.file = f;
    Q.t = lex(f, &Q.n);
    if (!getenv("EXS_RUSTC_SHOW_DERIVES"))
        for (int i = 0; i < Q.n; i++) Q.t[i].loc = a->loc;
    Q.pos = 0;
    Q.splice = NULL;
    Q.nsplice = 0;
    parse_items(&Q, m, NULL);
    P->next_id = Q.next_id;
}

static void parse_items(Parser *P, Module *m, const char *close) {
    while (!(close ? at(P, close) : peek(P)->kind == TK_EOF)) {
        if (peek(P)->kind == TK_EOF) expected(P, close ? fmt("`%s`", close) : "item");
        if (at(P, ";")) {
            next(P);
            continue;
        }
        List attrs = {0};
        bool skip = false;
        parse_attrs(P, &attrs, &skip);
        if (close == NULL && peek(P)->kind == TK_EOF) break;
        if (close && at(P, close)) break;
        // macro invocation at item level: name! { ... } (skipped if unknown)
        if (peek(P)->kind == TK_IDENT && is_p(peekn(P, 1), "!") && !at_kw(P, K_macro_rules)) {
            Token *t = next(P);
            next(P);
            fatal_at(t->loc, "macro `%s!` is not supported at item level", t->text);
        }
        Item *it = parse_item(P, &attrs);
        if (!it || skip) continue;
        if (it->kind != I_MOD) it->mod = m;
        if (it->fn) it->fn->mod = m;
        if (it->adt) it->adt->mod = m;
        if (it->trait) it->trait->mod = m;
        if (it->impl) it->impl->mod = m;
        list_push(&m->items, it);
        if (it->adt && it->adt->derives.len) derive_items(P, m, it->adt);
    }
}

Module *parse_file(const char *path, const char *name, Module *parent, bool mod_rs) {
    init_keywords();
    int len;
    char *text = read_file(path, &len);
    if (!text) fatal("couldn't read %s", path);
    SrcFile *f = xmalloc(sizeof *f);
    f->path = xstrdup(path);
    f->text = text;
    f->len = len;
    Parser P = {0};
    P.file = f;
    P.t = lex(f, &P.n);
    Module *m = xmalloc(sizeof(Module));
    m->name = intern0(name);
    m->parent = parent;
    P.mod = m;
    const char *slash = strrchr(path, '/');
    P.dir = slash ? xstrndup(path, slash - path) : ".";
    P.mod_rs = mod_rs;
    m->path = P.dir;
    parse_items(&P, m, NULL);
    return m;
}

// Parses an expression from a template, with $N standing for args[N].
static Node *parse_template(Parser *P, const char *src, Node **args, int nargs, Loc loc) {
    SrcFile *f = xmalloc(sizeof *f);
    f->path = loc.file ? loc.file->path : "<macro>";
    f->text = xstrdup(src);
    f->len = strlen(src);
    Parser Q = *P;
    Q.file = f;
    Q.t = lex(f, &Q.n);
    for (int i = 0; i < Q.n; i++) Q.t[i].loc = loc;
    Q.pos = 0;
    Q.splice = args;
    Q.nsplice = nargs;
    Node *e = parse_expr(&Q);
    P->next_id = Q.next_id;
    return e;
}
