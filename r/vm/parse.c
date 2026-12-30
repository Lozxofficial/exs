// The R parser: source text to language objects.
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include "r.h"

char parse_error_msg[512];

enum {
    TK_EOF, TK_NL, TK_NUM, TK_STR, TK_SYM, TK_OP, TK_LPAREN, TK_RPAREN, TK_LBRACE, TK_RBRACE,
    TK_LBRACKET, TK_LBB, TK_RBRACKET, TK_COMMA, TK_SEMI, TK_FUNCTION, TK_LAMBDA, TK_IF, TK_ELSE,
    TK_FOR, TK_WHILE, TK_REPEAT, TK_BREAK, TK_NEXT, TK_IN, TK_CONST
};

typedef struct {
    int kind;
    int start, end, line;
    Obj *val;     // NUM/STR/CONST: the value; SYM: the symbol; OP: symbol of the operator
} Tok;

typedef struct {
    const char *src;
    const char *file;
    Tok *toks;
    int n, cap, pos;
    int nlstack[512];
    int nldepth;
    jmp_buf jb;
    int incomplete;
} P;

_Noreturn static void perr(P *p, int incomplete, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(parse_error_msg, sizeof parse_error_msg, fmt, ap);
    va_end(ap);
    (void)line;
    p->incomplete = incomplete;
    longjmp(p->jb, 1);
}

static void add_tok(P *p, int kind, int start, int end, int line, Obj *val) {
    if (p->n == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 256;
        p->toks = xrealloc(p->toks, sizeof(Tok) * (size_t)p->cap);
    }
    p->toks[p->n++] = (Tok){kind, start, end, line, val};
}

static int ident_start(int c) { return isalpha(c) || c == '.' || c >= 0x80; }
static int ident_char(int c) { return isalnum(c) || c == '.' || c == '_' || c >= 0x80; }

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void lex(P *p) {
    const char *s = p->src;
    int i = 0, line = 1;
    Buf b = {0};
    for (;;) {
        int c = (unsigned char)s[i];
        if (!c) break;
        if (c == '\n') { add_tok(p, TK_NL, i, i + 1, line, NULL); line++; i++; continue; }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f') { i++; continue; }
        if (c == '#') { while (s[i] && s[i] != '\n') i++; continue; }
        int st = i;
        // raw strings r"(...)"
        if ((c == 'r' || c == 'R') && (s[i + 1] == '"' || s[i + 1] == '\'')) {
            char q = s[i + 1];
            int j = i + 2, dashes = 0;
            while (s[j] == '-') dashes++, j++;
            char open = s[j], close = open == '(' ? ')' : open == '[' ? ']' : open == '{' ? '}' : 0;
            if (close) {
                j++;
                int cs = j;
                for (;;) {
                    if (!s[j]) perr(p, 1, line, "unexpected end of input in raw string");
                    if (s[j] == '\n') line++;
                    if (s[j] == close) {
                        int k = j + 1, d = 0;
                        while (d < dashes && s[k] == '-') d++, k++;
                        if (d == dashes && s[k] == q) {
                            Obj *v = mk_strobj(mk_charn(s + cs, j - cs));
                            v->named = 2;
                            add_tok(p, TK_STR, st, k + 1, line, v);
                            i = k + 1;
                            break;
                        }
                    }
                    j++;
                }
                continue;
            }
        }
        if (isdigit(c) || (c == '.' && isdigit((unsigned char)s[i + 1]))) {
            double v;
            int isint = 0;
            if (c == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
                i += 2;
                v = 0;
                while (hexval((unsigned char)s[i]) >= 0) v = v * 16 + hexval((unsigned char)s[i++]);
            } else {
                char *end;
                v = strtod(s + i, &end);
                i = (int)(end - s);
            }
            if (s[i] == 'L') { isint = 1; i++; }
            else if (s[i] == 'i') perr(p, 0, line, "complex numbers are not supported");
            Obj *o;
            if (isint && v == floor(v) && fabs(v) < 2147483648.0) o = mk_int((int)v);
            else o = mk_dbl(v);
            o->named = 2;
            add_tok(p, TK_NUM, st, i, line, o);
            continue;
        }
        if (ident_start(c)) {
            while (ident_char((unsigned char)s[i])) i++;
            int n = i - st;
            char name[256];
            if (n > 255) n = 255;
            memcpy(name, s + st, (size_t)n);
            name[n] = 0;
            static const struct { const char *w; int k; } kw[] = {
                {"function", TK_FUNCTION}, {"if", TK_IF}, {"else", TK_ELSE}, {"for", TK_FOR},
                {"while", TK_WHILE}, {"repeat", TK_REPEAT}, {"break", TK_BREAK}, {"next", TK_NEXT}, {"in", TK_IN}};
            int k = -1;
            for (int j = 0; j < ARRLEN(kw); j++) if (strcmp(kw[j].w, name) == 0) k = kw[j].k;
            if (k >= 0) { add_tok(p, k, st, i, line, NULL); continue; }
            Obj *cv = NULL;
            if (!strcmp(name, "TRUE")) cv = R_True;
            else if (!strcmp(name, "FALSE")) cv = R_False;
            else if (!strcmp(name, "NULL")) cv = R_Nil;
            else if (!strcmp(name, "NA")) { cv = mk_lgl(NA_LGL); }
            else if (!strcmp(name, "NA_integer_")) cv = mk_int(NA_INT);
            else if (!strcmp(name, "NA_real_")) cv = mk_dbl(R_NaReal);
            else if (!strcmp(name, "NA_character_")) cv = mk_strobj(R_NaString);
            else if (!strcmp(name, "Inf")) cv = mk_dbl(INFINITY);
            else if (!strcmp(name, "NaN")) cv = mk_dbl(NAN);
            if (cv) { cv->named = 2; add_tok(p, TK_CONST, st, i, line, cv); continue; }
            add_tok(p, TK_SYM, st, i, line, mk_sym(name));
            continue;
        }
        if (c == '"' || c == '\'' || c == '`') {
            char q = (char)c;
            i++;
            b.n = 0;
            for (;;) {
                int d = (unsigned char)s[i];
                if (!d) perr(p, 1, line, "unexpected INCOMPLETE_STRING");
                if (d == q) { i++; break; }
                if (d == '\n') line++;
                if (d == '\\') {
                    i++;
                    int e = (unsigned char)s[i++];
                    char ch;
                    switch (e) {
                    case 'n': ch = '\n'; break;
                    case 't': ch = '\t'; break;
                    case 'r': ch = '\r'; break;
                    case '0': ch = 0; break;
                    case 'a': ch = 7; break;
                    case 'b': ch = 8; break;
                    case 'f': ch = 12; break;
                    case 'v': ch = 11; break;
                    case '\\': ch = '\\'; break;
                    case '"': ch = '"'; break;
                    case '\'': ch = '\''; break;
                    case '`': ch = '`'; break;
                    case ' ': ch = ' '; break;
                    case '\n': ch = '\n'; line++; break;
                    case 'x': {
                        int v = 0, k = 0;
                        while (k < 2 && hexval((unsigned char)s[i]) >= 0) v = v * 16 + hexval((unsigned char)s[i++]), k++;
                        ch = (char)v;
                        break;
                    }
                    case 'u': case 'U': {
                        int brace = s[i] == '{', v = 0, k = 0, max = e == 'u' ? 4 : 8;
                        if (brace) i++;
                        while (k < max && hexval((unsigned char)s[i]) >= 0) v = v * 16 + hexval((unsigned char)s[i++]), k++;
                        if (brace && s[i] == '}') i++;
                        char u[8];
                        int n = utf8_encode(v, u);
                        buf_add(&b, u, (size_t)n);
                        continue;
                    }
                    default:
                        if (e >= '0' && e <= '7') {
                            int v = e - '0', k = 1;
                            while (k < 3 && s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i++] - '0'), k++;
                            ch = (char)v;
                        } else perr(p, 0, line, "'\\%c' is an unrecognized escape in character string", e);
                    }
                    buf_add(&b, &ch, 1);
                    continue;
                }
                char ch = (char)d;
                buf_add(&b, &ch, 1);
                i++;
            }
            if (q == '`') {
                char *nm = xmalloc(b.n + 1);
                memcpy(nm, b.s, b.n);
                nm[b.n] = 0;
                add_tok(p, TK_SYM, st, i, line, mk_sym(nm));
                free(nm);
            } else {
                Obj *v = mk_strobj(mk_charn(b.s ? b.s : "", (int64_t)b.n));
                v->named = 2;
                add_tok(p, TK_STR, st, i, line, v);
            }
            continue;
        }
        i++;
        int k = TK_OP;
        const char *op = NULL;
        char opbuf[64];
        switch (c) {
        case '(': k = TK_LPAREN; break;
        case ')': k = TK_RPAREN; break;
        case '{': k = TK_LBRACE; break;
        case '}': k = TK_RBRACE; break;
        case '[':
            if (s[i] == '[') { i++; k = TK_LBB; } else k = TK_LBRACKET;
            break;
        case ']': k = TK_RBRACKET; break;
        case ',': k = TK_COMMA; break;
        case ';': k = TK_SEMI; break;
        case '\\': k = TK_LAMBDA; break;
        case '+': op = "+"; break;
        case '*': if (s[i] == '*') { i++; op = "^"; } else op = "*"; break;
        case '/': op = "/"; break;
        case '^': op = "^"; break;
        case '~': op = "~"; break;
        case '?': op = "?"; break;
        case '@': op = "@"; break;
        case '$': op = "$"; break;
        case '-':
            if (s[i] == '>') { i++; if (s[i] == '>') { i++; op = "->>"; } else op = "->"; }
            else op = "-";
            break;
        case '<':
            if (s[i] == '=') { i++; op = "<="; }
            else if (s[i] == '-') { i++; op = "<-"; }
            else if (s[i] == '<' && s[i + 1] == '-') { i += 2; op = "<<-"; }
            else op = "<";
            break;
        case '>': if (s[i] == '=') { i++; op = ">="; } else op = ">"; break;
        case '=': if (s[i] == '=') { i++; op = "=="; } else op = "="; break;
        case '!': if (s[i] == '=') { i++; op = "!="; } else op = "!"; break;
        case '&': if (s[i] == '&') { i++; op = "&&"; } else op = "&"; break;
        case '|':
            if (s[i] == '|') { i++; op = "||"; }
            else if (s[i] == '>') { i++; op = "|>"; }
            else op = "|";
            break;
        case ':':
            if (s[i] == ':') { i++; if (s[i] == ':') { i++; op = ":::"; } else op = "::"; }
            else if (s[i] == '=') { i++; op = ":="; }
            else op = ":";
            break;
        case '%': {
            int j = i;
            while (s[j] && s[j] != '%' && s[j] != '\n') j++;
            if (s[j] != '%') perr(p, 0, line, "unexpected input");
            int n = j - st + 1;
            if (n > 63) n = 63;
            memcpy(opbuf, s + st, (size_t)n);
            opbuf[n] = 0;
            op = opbuf;
            i = j + 1;
            break;
        }
        default: perr(p, 0, line, "unexpected input");
        }
        add_tok(p, k, st, i, line, op ? mk_sym(op) : NULL);
    }
    add_tok(p, TK_EOF, i, i, line, NULL);
    buf_free(&b);
}

// --- parser ---
static int nl_ignored(P *p) { return p->nldepth > 0 && p->nlstack[p->nldepth - 1]; }

static Tok *peek(P *p) {
    if (nl_ignored(p)) while (p->toks[p->pos].kind == TK_NL) p->pos++;
    return &p->toks[p->pos];
}
static Tok *next(P *p) { Tok *t = peek(p); p->pos++; return t; }
static void skip_nl(P *p) { while (p->toks[p->pos].kind == TK_NL) p->pos++; }
static void push_nl(P *p, int ignore) {
    if (p->nldepth >= 511) perr(p, 0, 0, "contextstack overflow");
    p->nlstack[p->nldepth++] = ignore;
}
static void pop_nl(P *p) { p->nldepth--; }

static const char *tokname(Tok *t) {
    switch (t->kind) {
    case TK_EOF: return "end of input";
    case TK_NL: return "end of line";
    case TK_NUM: return "numeric constant";
    case TK_STR: return "string constant";
    case TK_SYM: return "symbol";
    case TK_ELSE: return "'else'";
    case TK_IN: return "'in'";
    case TK_RPAREN: return "')'";
    case TK_RBRACE: return "'}'";
    case TK_RBRACKET: return "']'";
    case TK_COMMA: return "','";
    case TK_OP: return t->val->sym.name;
    default: return "input";
    }
}

_Noreturn static void unexpected(P *p, Tok *t) {
    if (t->kind == TK_EOF) perr(p, 1, t->line, "unexpected end of input");
    if (t->kind == TK_OP) perr(p, 0, t->line, "unexpected '%s'", t->val->sym.name);
    perr(p, 0, t->line, "unexpected %s", tokname(t));
}

static void expect(P *p, int kind) {
    Tok *t = next(p);
    if (t->kind != kind) unexpected(p, t);
}

static Obj *expr(P *p, int minbp);

static int binop_bp(Tok *t, int *right_assoc) {
    *right_assoc = 0;
    if (t->kind != TK_OP) return -1;
    const char *o = t->val->sym.name;
    if (!strcmp(o, "?")) return 1;
    if (!strcmp(o, "=")) { *right_assoc = 1; return 2; }
    if (!strcmp(o, "<-") || !strcmp(o, "<<-") || !strcmp(o, ":=")) { *right_assoc = 1; return 3; }
    if (!strcmp(o, "->") || !strcmp(o, "->>")) return 4;
    if (!strcmp(o, "~")) return 5;
    if (!strcmp(o, "||") || !strcmp(o, "|")) return 6;
    if (!strcmp(o, "&&") || !strcmp(o, "&")) return 7;
    if (!strcmp(o, "==") || !strcmp(o, "!=") || !strcmp(o, "<") || !strcmp(o, ">") ||
        !strcmp(o, "<=") || !strcmp(o, ">=")) return 9;
    if (!strcmp(o, "+") || !strcmp(o, "-")) return 10;
    if (!strcmp(o, "*") || !strcmp(o, "/")) return 11;
    if (o[0] == '%' || !strcmp(o, "|>")) return 12;
    if (!strcmp(o, ":")) return 13;
    if (!strcmp(o, "^")) { *right_assoc = 1; return 15; }
    if (!strcmp(o, "$") || !strcmp(o, "@")) return 16;
    if (!strcmp(o, "::") || !strcmp(o, ":::")) return 17;
    return -1;
}

// argument list after '(' or '[' up to the closing token
static Obj *parse_args(P *p, Obj *fn, int close) {
    int cap = 8, n = 0;
    Obj **args = xmalloc(sizeof(Obj *) * (size_t)cap);
    Obj **tags = xmalloc(sizeof(Obj *) * (size_t)cap);
    Tok *t = peek(p);
    if (t->kind == close) {
        next(p);
    } else {
        for (;;) {
            if (n + 1 >= cap) {
                cap *= 2;
                args = xrealloc(args, sizeof(Obj *) * (size_t)cap);
                tags = xrealloc(tags, sizeof(Obj *) * (size_t)cap);
            }
            t = peek(p);
            Obj *tag = NULL, *val = R_Missing;
            Tok *t2 = &p->toks[p->pos + 1];
            // skip newlines when looking for '='
            int q = p->pos + 1;
            while (p->toks[q].kind == TK_NL) q++;
            t2 = &p->toks[q];
            if ((t->kind == TK_SYM || t->kind == TK_STR || (t->kind == TK_CONST && t->val == R_Nil)) &&
                t2->kind == TK_OP && !strcmp(t2->val->sym.name, "=")) {
                if (t->kind == TK_SYM) tag = t->val;
                else if (t->kind == TK_STR) tag = mk_sym(CS(OBJS(t->val)[0]));
                else tag = mk_sym("NULL");
                next(p);
                next(p);
                t = peek(p);
            }
            if (t->kind != TK_COMMA && t->kind != close) val = expr(p, 2);
            args[n] = val;
            tags[n] = tag;
            n++;
            t = next(p);
            if (t->kind == close) break;
            if (t->kind != TK_COMMA) unexpected(p, t);
        }
        // f(a, ) keeps a trailing empty argument only for [ ]
        if (n == 1 && args[0] == R_Missing && !tags[0] && close == TK_RPAREN) n = 0;
    }
    Obj *call = mk_lang(fn, n);
    for (int i = 0; i < n; i++) {
        OBJS(call)[i + 1] = args[i];
        call->v.tags[i + 1] = tags[i];
    }
    free(args);
    free(tags);
    return call;
}

static Obj *parse_function(P *p, int start) {
    expect(p, TK_LPAREN);
    push_nl(p, 1);
    int n = 0, cap = 8;
    Obj **names = xmalloc(sizeof(Obj *) * (size_t)cap);
    Obj **defs = xmalloc(sizeof(Obj *) * (size_t)cap);
    Tok *t = peek(p);
    if (t->kind != TK_RPAREN) {
        for (;;) {
            t = next(p);
            if (t->kind != TK_SYM) unexpected(p, t);
            if (n == cap) {
                cap *= 2;
                names = xrealloc(names, sizeof(Obj *) * (size_t)cap);
                defs = xrealloc(defs, sizeof(Obj *) * (size_t)cap);
            }
            for (int i = 0; i < n; i++)
                if (names[i] == t->val) perr(p, 0, t->line, "repeated formal argument '%s'", t->val->sym.name);
            names[n] = t->val;
            defs[n] = R_Missing;
            Tok *e = peek(p);
            if (e->kind == TK_OP && !strcmp(e->val->sym.name, "=")) {
                next(p);
                defs[n] = expr(p, 3);
            }
            n++;
            t = next(p);
            if (t->kind == TK_RPAREN) break;
            if (t->kind != TK_COMMA) unexpected(p, t);
        }
    } else next(p);
    pop_nl(p);
    Obj *formals = mk_list(n);
    Obj *fn = alloc_vec(T_STR, n);
    for (int i = 0; i < n; i++) {
        OBJS(formals)[i] = defs[i];
        OBJS(fn)[i] = mk_char(names[i]->sym.name);
    }
    setattr(formals, S_names, fn);
    free(names);
    free(defs);
    // the body may start on the next line
    while (p->toks[p->pos].kind == TK_NL) p->pos++;
    Obj *body = expr(p, 2);
    int end = p->toks[p->pos - 1].end;
    Obj *call = mk_lang(S_function, 3);
    OBJS(call)[1] = formals;
    OBJS(call)[2] = body;
    OBJS(call)[3] = mk_strobj(mk_charn(p->src + start, end - start));
    return call;
}

static Obj *prefix(P *p) {
    Tok *t = next(p);
    switch (t->kind) {
    case TK_NUM: case TK_STR: case TK_CONST: return t->val;
    case TK_SYM: return t->val;
    case TK_LPAREN: {
        push_nl(p, 1);
        Obj *e = expr(p, 0);
        expect(p, TK_RPAREN);
        pop_nl(p);
        return lang2(S_paren, e);
    }
    case TK_LBRACE: {
        push_nl(p, 0);
        int cap = 8, n = 0;
        Obj **items = xmalloc(sizeof(Obj *) * (size_t)cap);
        for (;;) {
            Tok *u = peek(p);
            while (u->kind == TK_NL || u->kind == TK_SEMI) { p->pos++; u = peek(p); }
            if (u->kind == TK_RBRACE) { next(p); break; }
            if (u->kind == TK_EOF) perr(p, 1, u->line, "unexpected end of input");
            Obj *e = expr(p, 0);
            if (n == cap) { cap *= 2; items = xrealloc(items, sizeof(Obj *) * (size_t)cap); }
            items[n++] = e;
            u = peek(p);
            if (u->kind != TK_NL && u->kind != TK_SEMI && u->kind != TK_RBRACE) unexpected(p, u);
        }
        pop_nl(p);
        Obj *c = mk_lang(S_brace, n);
        for (int i = 0; i < n; i++) OBJS(c)[i + 1] = items[i];
        free(items);
        return c;
    }
    case TK_OP: {
        const char *o = t->val->sym.name;
        int bp;
        if (!strcmp(o, "-") || !strcmp(o, "+")) bp = 14;
        else if (!strcmp(o, "!")) bp = 8;
        else if (!strcmp(o, "~")) bp = 5;
        else if (!strcmp(o, "?")) bp = 1;
        else unexpected(p, t);
        Obj *e = expr(p, bp);
        return lang2(t->val, e);
    }
    case TK_FUNCTION: return parse_function(p, t->start);
    case TK_LAMBDA: return parse_function(p, t->start);
    case TK_IF: {
        expect(p, TK_LPAREN);
        push_nl(p, 1);
        Obj *cond = expr(p, 0);
        expect(p, TK_RPAREN);
        pop_nl(p);
        skip_nl(p);
        Obj *yes = expr(p, 2);
        // else: on the same line, or on a later one inside braces or parentheses
        int save = p->pos;
        if (p->nldepth > 0) skip_nl(p);
        if (p->toks[p->pos].kind == TK_ELSE) {
            p->pos++;
            skip_nl(p);
            Obj *no = expr(p, 2);
            Obj *c = mk_lang(S_if, 3);
            OBJS(c)[1] = cond; OBJS(c)[2] = yes; OBJS(c)[3] = no;
            return c;
        }
        p->pos = save;
        return lang3(S_if, cond, yes);
    }
    case TK_FOR: {
        expect(p, TK_LPAREN);
        push_nl(p, 1);
        Tok *v = next(p);
        if (v->kind != TK_SYM) unexpected(p, v);
        expect(p, TK_IN);
        Obj *seq = expr(p, 0);
        expect(p, TK_RPAREN);
        pop_nl(p);
        skip_nl(p);
        Obj *body = expr(p, 2);
        Obj *c = mk_lang(S_for, 3);
        OBJS(c)[1] = v->val; OBJS(c)[2] = seq; OBJS(c)[3] = body;
        return c;
    }
    case TK_WHILE: {
        expect(p, TK_LPAREN);
        push_nl(p, 1);
        Obj *cond = expr(p, 0);
        expect(p, TK_RPAREN);
        pop_nl(p);
        skip_nl(p);
        Obj *body = expr(p, 2);
        return lang3(S_while, cond, body);
    }
    case TK_REPEAT: {
        skip_nl(p);
        Obj *body = expr(p, 2);
        return lang2(S_repeat, body);
    }
    case TK_BREAK: return mk_lang(S_break, 0);
    case TK_NEXT: return mk_lang(S_next, 0);
    default: unexpected(p, t);
    }
}

static Obj *expr(P *p, int minbp) {
    Obj *lhs = prefix(p);
    for (;;) {
        Tok *t = &p->toks[p->pos];
        if (t->kind == TK_NL && nl_ignored(p)) { t = peek(p); }
        if (t->kind == TK_LPAREN) {
            if (16 < minbp) break;
            p->pos++;
            push_nl(p, 1);
            lhs = parse_args(p, lhs, TK_RPAREN);
            pop_nl(p);
            continue;
        }
        if (t->kind == TK_LBRACKET || t->kind == TK_LBB) {
            if (16 < minbp) break;
            p->pos++;
            push_nl(p, 1);
            Obj *call = parse_args(p, t->kind == TK_LBB ? S_bracket2 : S_bracket, TK_RBRACKET);
            if (t->kind == TK_LBB) expect(p, TK_RBRACKET);
            pop_nl(p);
            // x[...]: insert x as the first argument
            int n = (int)LEN(call) - 1;
            Obj *c = mk_lang(OBJS(call)[0], n + 1);
            OBJS(c)[1] = lhs;
            for (int i = 0; i < n; i++) { OBJS(c)[i + 2] = OBJS(call)[i + 1]; c->v.tags[i + 2] = call->v.tags[i + 1]; }
            lhs = c;
            continue;
        }
        int ra;
        int bp = binop_bp(t, &ra);
        if (bp < 0 || bp < minbp || (bp == minbp && !ra)) break;
        if (bp == 2 && minbp > 2) break;
        p->pos++;
        Obj *op = t->val;
        const char *o = op->sym.name;
        if (!strcmp(o, "$") || !strcmp(o, "@")) {
            Tok *r = next(p);
            Obj *name;
            if (r->kind == TK_SYM) name = r->val;
            else if (r->kind == TK_STR) name = mk_sym(CS(OBJS(r->val)[0]));
            else if (r->kind == TK_LPAREN) { push_nl(p, 1); name = expr(p, 0); expect(p, TK_RPAREN); pop_nl(p); }
            else unexpected(p, r);
            lhs = lang3(op, lhs, name);
            continue;
        }
        skip_nl(p);
        Obj *rhs = expr(p, ra ? bp : bp + 1);
        if (!strcmp(o, "->")) lhs = lang3(S_assign, rhs, lhs);
        else if (!strcmp(o, "->>")) lhs = lang3(S_assign2, rhs, lhs);
        else if (!strcmp(o, "|>")) {
            if (rhs->type != T_LANG) perr(p, 0, t->line, "The pipe operator requires a function call as RHS");
            int n = (int)LEN(rhs) - 1;
            Obj *c = mk_lang(OBJS(rhs)[0], n + 1);
            OBJS(c)[1] = lhs;
            for (int i = 0; i < n; i++) { OBJS(c)[i + 2] = OBJS(rhs)[i + 1]; c->v.tags[i + 2] = rhs->v.tags[i + 1]; }
            lhs = c;
        } else if (!strcmp(o, "=")) lhs = lang3(S_eqassign, lhs, rhs);
        else lhs = lang3(op, lhs, rhs);
        if (bp == 9) { // comparisons do not chain
            int ra2;
            Tok *u = peek(p);
            if (binop_bp(u, &ra2) == 9) unexpected(p, u);
        }
    }
    return lhs;
}

Obj *parse_text(const char *src, const char *filename, int *incomplete) {
    P p = {0};
    p.src = src;
    p.file = filename;
    parse_error_msg[0] = 0;
    if (incomplete) *incomplete = 0;
    int ph = protect_height();
    if (setjmp(p.jb)) {
        protect_reset(ph);
        if (incomplete) *incomplete = p.incomplete;
        free(p.toks);
        return NULL;
    }
    lex(&p);
    Obj *list = mk_list(0);
    protect(list);
    for (;;) {
        Tok *t = &p.toks[p.pos];
        while (t->kind == TK_NL || t->kind == TK_SEMI) t = &p.toks[++p.pos];
        if (t->kind == TK_EOF) break;
        Obj *e = expr(&p, 0);
        int64_t n = LEN(list);
        vec_reserve(list, n + 1);
        list->v.len = n + 1;
        OBJS(list)[n] = e;
        t = &p.toks[p.pos];
        if (t->kind != TK_NL && t->kind != TK_SEMI && t->kind != TK_EOF) unexpected(&p, t);
    }
    unprotect(1);
    free(p.toks);
    return list;
}
