// The reader: operators, tokens, and an operator precedence parser.
#include "pl.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

Op *ops;
size_t nops, ops_cap;

Op *op_get(uint32_t atom) {
    if (!atoms[atom].ops) return NULL;
    for (size_t i = 0; i < nops; i++)
        if (ops[i].atom == atom) return &ops[i];
    return NULL;
}

void op_add(int prec, int type, uint32_t atom) {
    Op *o = op_get(atom);
    if (!o) {
        if (nops == ops_cap) {
            ops_cap = ops_cap ? ops_cap * 2 : 64;
            ops = realloc(ops, ops_cap * sizeof(Op));
        }
        o = &ops[nops++];
        memset(o, 0, sizeof *o);
        o->atom = atom;
        atoms[atom].ops = 1;
    }
    if (type == OP_FX || type == OP_FY) {
        o->pre = prec;
        o->pre_type = type;
    } else if (type == OP_XF || type == OP_YF) {
        o->post = prec;
        o->post_type = type;
    } else {
        o->in = prec;
        o->in_type = type;
    }
}

void ops_init(void) {
    static const struct {
        int p;
        int t;
        const char *names;
    } d[] = {
        {1200, OP_XFX, ":- -->"},
        {1200, OP_FX, ":- ?-"},
        {1100, OP_XFY, "; |"},
        {1105, OP_XFY, "|"},
        {1050, OP_XFY, "-> *->"},
        {1000, OP_XFY, ","},
        {990, OP_XFX, ":="},
        {900, OP_FY, "\\+"},
        {700, OP_XFX, "= \\= == \\== @< @> @=< @>= =.. is =:= =\\= < > =< >= >:< :< as =@= \\=@="},
        {600, OP_XFY, ":"},
        {500, OP_YFX, "+ - /\\ \\/ xor"},
        {400, OP_YFX, "* / // rem mod div << >> divmod rdiv"},
        {200, OP_XFX, "**"},
        {200, OP_XFY, "^"},
        {200, OP_FY, "- + \\"},
        {100, OP_YFX, "."},
        {1, OP_FX, "$"},
        {1150, OP_FX, "dynamic discontiguous initialization module_transparent multifile public thread_local table"},
    };
    for (size_t i = 0; i < sizeof d / sizeof d[0]; i++) {
        const char *p = d[i].names;
        while (*p) {
            const char *e = strchr(p, ' ');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            op_add(d[i].p, d[i].t, intern(p, n));
            p += n;
            while (*p == ' ') p++;
        }
    }
}

// --- tokens ---
enum { T_ATOM, T_QATOM, T_VAR, T_INT, T_FLT, T_STR, T_BQ, T_PUNCT, T_END, T_EOF };

typedef struct {
    int kind;
    bool layout;   // layout before the token
    bool funct;    // a name followed directly by '('
    Buf text;      // atom/var name, string contents
    term num;      // T_INT / T_FLT value
    int punct;     // ( ) [ ] { } , |
    int line;
} Tok;

typedef struct {
    Stream *s;
    Tok tok, peek;
    bool has_peek;
    // variables of the clause being read
    struct {
        char *name;
        term var;
        int count;
    } *vars;
    size_t nvars, vars_cap;
    int start_line;
} Reader;

static _Noreturn void rerr(Reader *r, const char *msg) {
    // skip to the end of the clause so the next read starts fresh
    int c, prev = 0;
    (void)prev;
    if (r->tok.kind != T_END && r->tok.kind != T_EOF) {
        for (;;) {
            c = s_getc(r->s);
            if (c < 0) break;
            if (c == '.') {
                int d = s_peekc(r->s);
                if (d < 0 || isspace(d) || d == '%') break;
            }
        }
    }
    term a[2] = {ATOM(msg), MKINT(r->s->line)};
    term e[2] = {make_struct(functor_of(intern_z("syntax_error"), 1), a), make_struct(functor_of(intern_z("line"), 1), a + 1)};
    throw_term(make_struct(f_error, e));
}

static bool is_symch(int c) { return c > 0 && strchr("+-*/\\^<>=~:.?@#&$", c) != NULL; }
static bool is_alnum(int c) { return c == '_' || isalnum(c) || c >= 0x80; }

static int read_escape(Reader *r, int q) {
    int c = s_getc(r->s);
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'a': return 7;
    case 'b': return 8;
    case 'f': return 12;
    case 'v': return 11;
    case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
        int v = c - '0';
        while ((c = s_peekc(r->s)) >= '0' && c <= '7') v = v * 8 + (s_getc(r->s) - '0');
        if (s_peekc(r->s) == '\\') s_getc(r->s);
        return v;
    }
    case 'x': {
        int v = 0;
        while (isxdigit(c = s_peekc(r->s))) {
            s_getc(r->s);
            v = v * 16 + (isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10));
        }
        if (s_peekc(r->s) == '\\') s_getc(r->s);
        return v;
    }
    case 'e': return 27;
    case 's': return ' ';
    case 'z': return -1;
    case '\n': return -2; // continuation
    case '\\': case '\'': case '"': case '`': return c;
    default:
        (void)q;
        rerr(r, "undefined_char_escape");
    }
}

void utf8_add(Buf *b, int c);

// reads a quoted item up to the closing q
static void read_quoted(Reader *r, int q, Buf *out) {
    for (;;) {
        int c = s_getc(r->s);
        if (c < 0) rerr(r, "end_of_file_in_quoted");
        if (c == q) {
            if (s_peekc(r->s) == q) {
                s_getc(r->s);
                buf_addc(out, q);
                continue;
            }
            return;
        }
        if (c == '\\') {
            int e = read_escape(r, q);
            if (e == -2) continue;
            if (e < 0) continue;
            utf8_add(out, e);
            continue;
        }
        buf_addc(out, c);
    }
}

term big_parse(const char *s, size_t len, int base);

static void read_number(Reader *r, int c, Tok *t) {
    Buf *b = &t->text;
    b->len = 0;
    if (c == '0') {
        int d = s_peekc(r->s);
        if (d == '\'') {
            s_getc(r->s);
            int ch = s_getc(r->s);
            if (ch == '\\') {
                ch = read_escape(r, '\'');
                if (ch < 0) rerr(r, "bad_escape");
            } else if (ch == '\'') {
                if (s_peekc(r->s) == '\'') s_getc(r->s);
            } else if (ch >= 0x80) { // UTF-8
                int n = ch >= 0xf0 ? 3 : ch >= 0xe0 ? 2 : 1, v = ch & (0x3f >> n);
                while (n--) v = (v << 6) | (s_getc(r->s) & 0x3f);
                ch = v;
            }
            t->kind = T_INT;
            t->num = MKINT(ch);
            return;
        }
        int base = d == 'x' ? 16 : d == 'o' ? 8 : d == 'b' ? 2 : 0;
        if (base) {
            s_getc(r->s);
            int e = s_peekc(r->s);
            bool ok = base == 16 ? isxdigit(e) : base == 8 ? (e >= '0' && e <= '7') : (e == '0' || e == '1');
            if (!ok) {
                s_ungetc(r->s, d);
                goto decimal;
            }
            while ((e = s_peekc(r->s)) >= 0 &&
                   (base == 16 ? isxdigit(e) : base == 8 ? (e >= '0' && e <= '7') : (e == '0' || e == '1')))
                buf_addc(b, s_getc(r->s));
            t->kind = T_INT;
            t->num = big_parse(b->s, b->len, base);
            return;
        }
    }
decimal:
    buf_addc(b, c);
    while (isdigit(s_peekc(r->s)) || s_peekc(r->s) == '_') {
        int e = s_getc(r->s);
        if (e == '_') {
            if (!isdigit(s_peekc(r->s))) {
                s_ungetc(r->s, '_');
                break;
            }
            continue;
        }
        buf_addc(b, e);
    }
    // radix notation: 16'ff
    if (s_peekc(r->s) == '\'' && b->len <= 2) {
        int base = atoi(b->s);
        s_getc(r->s);
        int e = s_peekc(r->s);
        if (base >= 2 && base <= 36 && e >= 0 && isalnum(e)) {
            Buf d = {0};
            while ((e = s_peekc(r->s)) >= 0 && isalnum(e)) {
                int v = isdigit(e) ? e - '0' : tolower(e) - 'a' + 10;
                if (v >= base) break;
                buf_addc(&d, s_getc(r->s));
            }
            t->kind = T_INT;
            t->num = big_parse(d.s, d.len, base);
            free(d.s);
            return;
        }
        s_ungetc(r->s, '\'');
    }
    bool flt = false;
    if (s_peekc(r->s) == '.') {
        s_getc(r->s);
        if (isdigit(s_peekc(r->s))) {
            flt = true;
            buf_addc(b, '.');
            while (isdigit(s_peekc(r->s))) buf_addc(b, s_getc(r->s));
        } else
            s_ungetc(r->s, '.');
    }
    int e = s_peekc(r->s);
    if (e == 'e' || e == 'E') {
        s_getc(r->s);
        int f = s_peekc(r->s);
        if (isdigit(f) || f == '+' || f == '-') {
            int sign = 0;
            if (f == '+' || f == '-') {
                sign = s_getc(r->s);
                if (!isdigit(s_peekc(r->s))) {
                    s_ungetc(r->s, sign);
                    s_ungetc(r->s, e);
                    goto done;
                }
            }
            flt = true;
            buf_addc(b, 'e');
            if (sign) buf_addc(b, sign);
            while (isdigit(s_peekc(r->s))) buf_addc(b, s_getc(r->s));
        } else
            s_ungetc(r->s, e);
    }
done:
    if (flt) {
        // 1.0Inf, 1.5NaN
        if (s_peekc(r->s) == 'I' || s_peekc(r->s) == 'N') {
            Buf w = {0};
            while (isalpha(s_peekc(r->s))) buf_addc(&w, s_getc(r->s));
            double v = !strcmp(w.s, "Inf") ? 1.0 / 0.0 : !strcmp(w.s, "NaN") ? 0.0 / 0.0 : 0;
            free(w.s);
            t->kind = T_FLT;
            t->num = make_float(v);
            return;
        }
        t->kind = T_FLT;
        t->num = make_float(text_to_double(b->s));
    } else {
        t->kind = T_INT;
        if (b->len < 18) t->num = make_int(strtoll(b->s, NULL, 10));
        else t->num = big_parse(b->s, b->len, 10);
    }
}

static void skip_layout(Reader *r, bool *layout) {
    for (;;) {
        int c = s_peekc(r->s);
        if (c < 0) return;
        if (isspace(c)) {
            s_getc(r->s);
            *layout = true;
            continue;
        }
        if (c == '%') {
            while ((c = s_getc(r->s)) >= 0 && c != '\n')
                ;
            *layout = true;
            continue;
        }
        if (c == '/') {
            s_getc(r->s);
            if (s_peekc(r->s) == '*') {
                s_getc(r->s);
                int prev = 0;
                while ((c = s_getc(r->s)) >= 0) {
                    if (prev == '*' && c == '/') break;
                    prev = c;
                }
                *layout = true;
                continue;
            }
            s_ungetc(r->s, '/');
        }
        return;
    }
}

static void next_raw(Reader *r, Tok *t) {
    t->layout = false;
    t->funct = false;
    t->text.len = 0;
    if (t->text.s) t->text.s[0] = 0;
    skip_layout(r, &t->layout);
    t->line = r->s->line;
    int c = s_getc(r->s);
    if (c < 0) {
        t->kind = T_EOF;
        return;
    }
    if (isdigit(c)) {
        read_number(r, c, t);
        return;
    }
    if (c == '_' || isupper(c)) {
        buf_addc(&t->text, c);
        while (is_alnum(s_peekc(r->s))) buf_addc(&t->text, s_getc(r->s));
        t->kind = T_VAR;
        return;
    }
    if (isalpha(c) || c >= 0x80) {
        buf_addc(&t->text, c);
        while (is_alnum(s_peekc(r->s))) buf_addc(&t->text, s_getc(r->s));
        t->kind = T_ATOM;
        goto name;
    }
    switch (c) {
    case '(': case ')': case '[': case ']': case '{': case '}': case ',': case '|':
        if (c == '|' && s_peekc(r->s) == '|') {
            s_getc(r->s);
            buf_adds(&t->text, "||");
            t->kind = T_ATOM;
            goto name;
        }
        t->kind = T_PUNCT;
        t->punct = c;
        return;
    case '!':
    case ';':
        buf_addc(&t->text, c);
        t->kind = T_ATOM;
        goto name;
    case '\'':
        read_quoted(r, '\'', &t->text);
        t->kind = T_QATOM;
        goto name;
    case '"':
        read_quoted(r, '"', &t->text);
        t->kind = T_STR;
        return;
    case '`':
        read_quoted(r, '`', &t->text);
        t->kind = T_BQ;
        return;
    }
    if (c == '.') {
        int d = s_peekc(r->s);
        if (d < 0 || isspace(d) || d == '%') {
            t->kind = T_END;
            return;
        }
    }
    if (is_symch(c)) {
        buf_addc(&t->text, c);
        while (is_symch(s_peekc(r->s))) buf_addc(&t->text, s_getc(r->s));
        t->kind = T_ATOM;
        goto name;
    }
    rerr(r, "illegal_character");
name:
    if (s_peekc(r->s) == '(') t->funct = true;
}

static void advance(Reader *r) {
    if (r->has_peek) {
        Buf keep = r->tok.text;
        r->tok = r->peek;
        r->peek.text = keep;
        r->has_peek = false;
    } else
        next_raw(r, &r->tok);
}
static Tok *peek(Reader *r) {
    if (!r->has_peek) {
        next_raw(r, &r->peek);
        r->has_peek = true;
    }
    return &r->peek;
}

static term var_named(Reader *r, const char *name) {
    if (!strcmp(name, "_")) return new_var();
    for (size_t i = 0; i < r->nvars; i++)
        if (!strcmp(r->vars[i].name, name)) {
            r->vars[i].count++;
            return r->vars[i].var;
        }
    if (r->nvars == r->vars_cap) {
        r->vars_cap = r->vars_cap ? r->vars_cap * 2 : 16;
        r->vars = realloc(r->vars, r->vars_cap * sizeof(*r->vars));
    }
    r->vars[r->nvars].name = strdup(name);
    r->vars[r->nvars].var = new_var();
    r->vars[r->nvars].count = 1;
    return r->vars[r->nvars++].var;
}

static term parse(Reader *r, int maxp);

static bool is_term_start(Reader *r, Tok *t) {
    (void)r;
    switch (t->kind) {
    case T_EOF:
    case T_END: return false;
    case T_PUNCT: return t->punct == '(' || t->punct == '[' || t->punct == '{';
    case T_ATOM: {
        // an infix operator right after a prefix operator makes the prefix one an atom
        Op *o = op_get(intern(t->text.s, t->text.len));
        if (o && (o->in || o->post) && !o->pre && !t->funct) return false;
        return true;
    }
    default: return true;
    }
}

static term make_text(Reader *r, Tok *t, int mode) {
    (void)r;
    switch (mode) {
    case 0: return list_from_codes(t->text.s ? t->text.s : "", t->text.len, false);
    case 1: return list_from_codes(t->text.s ? t->text.s : "", t->text.len, true);
    case 2: return MK(TAG_ATM, intern(t->text.s ? t->text.s : "", t->text.len));
    default: return make_string(t->text.s ? t->text.s : "", t->text.len);
    }
}

static term parse_args(Reader *r, uint32_t name) {
    term args[256];
    term *big = NULL;
    size_t n = 0, cap = 256;
    term *a = args;
    advance(r); // the '('
    for (;;) {
        advance(r);
        term t = parse(r, 999);
        if (n == cap) {
            cap *= 2;
            if (!big) {
                big = malloc(cap * sizeof(term));
                memcpy(big, args, n * sizeof(term));
            } else
                big = realloc(big, cap * sizeof(term));
            a = big;
        }
        a[n++] = t;
        Tok *p = peek(r);
        if (p->kind == T_PUNCT && p->punct == ',') {
            advance(r);
            continue;
        }
        if (p->kind == T_PUNCT && p->punct == ')') {
            advance(r);
            break;
        }
        advance(r);
        rerr(r, "expected , or ) in arguments");
    }
    term res = make_struct(functor_of(name, (uint32_t)n), a);
    free(big);
    return res;
}

// parse a primary term starting at r->tok; sets *prec to its priority
static term primary(Reader *r, int maxp, int *prec) {
    Tok *t = &r->tok;
    *prec = 0;
    switch (t->kind) {
    case T_INT:
    case T_FLT: return t->num;
    case T_VAR: return var_named(r, t->text.s);
    case T_STR: return make_text(r, t, flag_double_quotes);
    case T_BQ: return make_text(r, t, 0);
    case T_PUNCT:
        switch (t->punct) {
        case '(': {
            advance(r);
            term x = parse(r, 1200);
            advance(r);
            if (r->tok.kind != T_PUNCT || r->tok.punct != ')') rerr(r, "expected )");
            return x;
        }
        case '[': {
            Tok *p = peek(r);
            if (p->kind == T_PUNCT && p->punct == ']') {
                advance(r);
                if (s_peekc(r->s) == '(' && !r->has_peek) return parse_args(r, (uint32_t)VAL(a_nil));
                return a_nil;
            }
            term items[64];
            term *big = NULL, *it = items;
            size_t n = 0, cap = 64;
            term tail = a_nil;
            for (;;) {
                advance(r);
                term x = parse(r, 999);
                if (n == cap) {
                    cap *= 2;
                    if (!big) {
                        big = malloc(cap * sizeof(term));
                        memcpy(big, items, n * sizeof(term));
                    } else
                        big = realloc(big, cap * sizeof(term));
                    it = big;
                }
                it[n++] = x;
                advance(r);
                if (r->tok.kind == T_PUNCT && r->tok.punct == ',') continue;
                if (r->tok.kind == T_PUNCT && r->tok.punct == '|') {
                    advance(r);
                    tail = parse(r, 999);
                    advance(r);
                }
                if (r->tok.kind != T_PUNCT || r->tok.punct != ']') rerr(r, "expected ] or , in list");
                break;
            }
            term l = make_list(it, n, tail);
            free(big);
            return l;
        }
        case '{': {
            Tok *p = peek(r);
            if (p->kind == T_PUNCT && p->punct == '}') {
                advance(r);
                if (s_peekc(r->s) == '(' && !r->has_peek) {
                    r->tok.funct = true;
                    return parse_args(r, (uint32_t)VAL(a_curly));
                }
                return a_curly;
            }
            advance(r);
            term x = parse(r, 1200);
            advance(r);
            if (r->tok.kind != T_PUNCT || r->tok.punct != '}') rerr(r, "expected }");
            return make_struct(f_curly, &x);
        }
        case ',': rerr(r, "unexpected comma");
        case '|': {
            return a_bar;
        }
        default: rerr(r, "unexpected punctuation");
        }
    case T_ATOM:
    case T_QATOM: {
        uint32_t name = intern(t->text.s, t->text.len);
        if (t->funct) return parse_args(r, name);
        // negative numbers
        if (t->kind == T_ATOM && !strcmp(t->text.s, "-")) {
            Tok *p = peek(r);
            if ((p->kind == T_INT || p->kind == T_FLT) && !p->layout) {
                advance(r);
                term v = r->tok.num;
                if (TAG(v) == TAG_INT) return make_int(-INTVAL(v));
                if (is_float(v)) return make_float(-get_float(v));
                return eval_to_term(make_struct(f_minus1, &v));
            }
        }
        Op *o = t->kind == T_ATOM ? op_get(name) : op_get(name);
        if (o && o->pre) {
            Tok *p = peek(r);
            bool operand = is_term_start(r, p);
            // an infix operator follows: this is an atom (e.g. "- = x"), unless it's also a term start like "-(-)"
            if (p->kind == T_ATOM && !p->funct) {
                Op *po = op_get(intern(p->text.s, p->text.len));
                if (po && (po->in || po->post)) {
                    // "- - 1" and "\+ \+ a": prefix op followed by a prefix op is an operand
                    Tok save = *p;
                    (void)save;
                    if (!po->pre) operand = false;
                    else {
                        // peek two ahead is awkward; treat as operand if prefix-capable
                        operand = true;
                    }
                }
            }
            if (operand) {
                int p_ = o->pre;
                if (p_ > maxp) p_ = 999;
                int argmax = o->pre_type == OP_FY ? p_ : p_ - 1;
                advance(r);
                term x = parse(r, argmax);
                *prec = p_;
                return make_struct(functor_of(name, 1), &x);
            }
            *prec = o->pre > maxp ? 0 : o->pre;
            return MK(TAG_ATM, name);
        }
        if (o) *prec = (o->in > o->post ? o->in : o->post) > maxp ? 0 : (o->in > o->post ? o->in : o->post);
        if (*prec > maxp) *prec = 0;
        return MK(TAG_ATM, name);
    }
    case T_END: rerr(r, "unexpected end of clause");
    case T_EOF: rerr(r, "unexpected end of file");
    }
    rerr(r, "syntax error");
}

static term parse(Reader *r, int maxp) {
    int lp;
    term left = primary(r, maxp, &lp);
    for (;;) {
        Tok *p = peek(r);
        uint32_t name;
        if (p->kind == T_ATOM) name = intern(p->text.s, p->text.len);
        else if (p->kind == T_QATOM) name = intern(p->text.s, p->text.len);
        else if (p->kind == T_PUNCT && p->punct == ',') name = (uint32_t)VAL(a_comma);
        else if (p->kind == T_PUNCT && p->punct == '|') name = (uint32_t)VAL(a_bar);
        else break;
        Op *o = op_get(name);
        if (!o) break;
        if (o->in) {
            int pr = o->in;
            // like SWI, f(a:-b) and [a:-b]: operators above 999 in arguments, except , and |
            if (pr > maxp && maxp == 999 && name != VAL(a_comma) && name != VAL(a_bar)) pr = 999;
            int la = o->in_type == OP_YFX ? pr : pr - 1, ra = o->in_type == OP_XFY ? pr : pr - 1;
            if (pr <= maxp && lp <= la) {
                advance(r);
                advance(r);
                term rt = parse(r, ra);
                if (name == VAL(a_bar)) name = (uint32_t)VAL(a_semi);
                term args[2] = {left, rt};
                left = make_struct(functor_of(name, 2), args);
                lp = pr;
                continue;
            }
        }
        if (o->post) {
            int pr = o->post, la = o->post_type == OP_YF ? pr : pr - 1;
            if (pr <= maxp && lp <= la) {
                advance(r);
                left = make_struct(functor_of(name, 1), &left);
                lp = pr;
                continue;
            }
        }
        break;
    }
    return left;
}

static Reader *new_reader(Stream *s) {
    Reader *r = calloc(1, sizeof(Reader));
    r->s = s;
    return r;
}
static void free_reader(Reader *r) {
    for (size_t i = 0; i < r->nvars; i++) free(r->vars[i].name);
    free(r->vars);
    free(r->tok.text.s);
    free(r->peek.text.s);
    free(r);
}

static Reader *active_reader;

term read_term(Stream *s, ReadInfo *ri) {
    Reader *r = new_reader(s);
    Reader *outer = active_reader;
    active_reader = r;
    // free the reader even when parsing throws: keep it until the next read
    static Reader *last;
    if (last) free_reader(last);
    last = r;
    advance(r);
    term t;
    if (ri) ri->line = r->tok.line;
    if (r->tok.kind == T_EOF) t = a_end_of_file;
    else {
        t = parse(r, 1200);
        advance(r);
        if (r->tok.kind != T_END) rerr(r, "operator expected");
    }
    if (ri) {
        term vn = a_nil, sg = a_nil, vs = a_nil;
        for (size_t i = r->nvars; i-- > 0;) {
            term eq[2] = {ATOM(r->vars[i].name), r->vars[i].var};
            term e = make_struct(f_eq, eq);
            term c[2] = {e, vn};
            vn = make_struct(f_dot, c);
            term c3[2] = {r->vars[i].var, vs};
            vs = make_struct(f_dot, c3);
            if (r->vars[i].count == 1 && r->vars[i].name[0] != '_') {
                term c2[2] = {e, sg};
                sg = make_struct(f_dot, c2);
            }
        }
        ri->varnames = vn;
        ri->singletons = sg;
        ri->variables = vs;
    }
    active_reader = outer;
    return t;
}

// reads one term from text, which may lack the final '.'
term parse_atom_text(const char *s, size_t n, ReadInfo *ri) {
    Buf b = {0};
    buf_add(&b, s, n);
    buf_adds(&b, " .");
    Stream *st = mem_in(b.s, b.len);
    free(b.s);
    term t;
    t = read_term(st, ri);
    stream_close(st);
    return t;
}
