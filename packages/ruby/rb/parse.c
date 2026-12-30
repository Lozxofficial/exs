// The lexer and a recursive descent parser for Ruby, building a Node tree.
//
// Ruby's grammar depends on what came before: whether `foo -1` is a call with
// an argument or a subtraction depends on whether foo is a local variable, and
// `/` may start a regular expression. The lexer is therefore driven by the
// parser one token at a time, and asks it which names are local variables.
#include "node.h"

enum {
    TK_EOF, TK_NL, TK_INT, TK_FLOAT, TK_STR, TK_XSTR, TK_SYM, TK_DSYM, TK_REGEX, TK_WORDS, TK_IDENT, TK_FID,
    TK_CONST, TK_IVAR, TK_CVAR, TK_GVAR, TK_NTHREF, TK_LABEL, TK_KW, TK_OP,
};

typedef struct Tok {
    int t, line;
    bool spc;   // whitespace before it
    bool argst; // where an argument would start: `foo -1`, `foo [1]`, `foo *a`
    bool local; // an identifier that is a local variable
    char op[4];
    ID id;
    long ival;
    double fval;
    Node *node;
    VALUE lit;
} Tok;

typedef struct Lex {
    const char *s;
    long n, pos;
    int line;
    long hd_resume; // where to continue after the current line (heredoc bodies were taken)
    int hd_lines;
    bool prev_value, prev_ends, prev_dot, prev_def, prev_ident_cmd;
    int alias_n; // names still to come after alias/undef
    int paren;
} Lex;

typedef struct P {
    Lex lx;
    Tok tok;
    Tok la;
    bool has_la;
    const char *file;
    Scope *sc;
    int no_do;
    int in_pattern; // a value in a pattern: '|' separates alternatives
    int in_def;
    jmp_buf jb;
    char *err;
    int errlen;
} P;

static const char *kwlist[] = {
    "alias", "and", "begin", "BEGIN", "break", "case", "class", "def", "defined?", "do", "else", "elsif", "end",
    "END", "ensure", "false", "for", "if", "in", "module", "next", "nil", "not", "or", "redo", "rescue", "retry",
    "return", "self", "super", "then", "true", "undef", "unless", "until", "when", "while", "yield", "__FILE__",
    "__LINE__", "__ENCODING__", 0,
};
static ID kw_ids[64];
static int nkw;

static ID K(const char *s) { return intern(s); }

static __attribute__((noreturn)) void perr(P *p, const char *fmt, ...) {
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    snprintf(p->err, p->errlen, "%s:%d: %s", p->file, p->tok.line ? p->tok.line : p->lx.line, msg);
    longjmp(p->jb, 1);
}

// --- nodes ---
static Node *node(P *p, int type) {
    Node *n = xcalloc(1, sizeof *n);
    n->type = type;
    n->line = p->tok.line ? p->tok.line : p->lx.line;
    return n;
}

static Node *node1(P *p, int type, Node *a) {
    Node *n = node(p, type);
    n->a = a;
    return n;
}

static void push(Node *list, Node *x) {
    if (list->n == list->cap) {
        list->cap = list->cap ? list->cap * 2 : 4;
        list->list = xrealloc(list->list, list->cap * sizeof(Node *));
    }
    list->list[list->n++] = x;
}

// --- scopes ---
static void scope_push(P *p, int kind) {
    Scope *s = xcalloc(1, sizeof *s);
    s->kind = kind;
    s->parent = p->sc;
    p->sc = s;
}

static Scope *scope_pop(P *p) {
    Scope *s = p->sc;
    p->sc = s->parent;
    return s;
}

static int scope_add(Scope *s, ID id) {
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->names = xrealloc(s->names, s->cap * sizeof(ID));
    }
    s->names[s->n] = id;
    return s->n++;
}

static bool lookup(P *p, ID id, int *idx, int *depth) {
    int d = 0;
    for (Scope *s = p->sc; s; s = s->parent) {
        for (int i = 0; i < s->n; i++)
            if (s->names[i] == id) {
                if (idx) *idx = i;
                if (depth) *depth = d;
                return true;
            }
        if (s->kind != S_BLOCK && s->kind != S_FOR) return false;
        d++;
    }
    return false;
}

static Scope *decl_scope(P *p) {
    Scope *s = p->sc;
    while (s->kind == S_FOR) s = s->parent;
    return s;
}

static Node *lvar_node(P *p, ID id) {
    int idx, depth;
    if (!lookup(p, id, &idx, &depth)) {
        Scope *s = decl_scope(p);
        scope_add(s, id);
        lookup(p, id, &idx, &depth);
    }
    Node *n = node(p, N_LVAR);
    n->id = id;
    n->idx = idx;
    n->depth = depth;
    return n;
}

static bool is_local_name(P *p, const char *s, long n) {
    // the lexer asks before interning: only intern names that exist
    ID id = intern2(s, n);
    return lookup(p, id, 0, 0);
}

// --- the lexer ---
static inline int ch(P *p, long off) {
    long i = p->lx.pos + off;
    return i < p->lx.n ? (unsigned char)p->lx.s[i] : 0;
}

static inline bool ident_start(int c) { return isalpha(c) || c == '_' || c >= 0x80; }
static inline bool ident_char(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

typedef struct { char *b; long n, cap; } Buf;
static void bput(Buf *b, const char *s, long n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->b = xrealloc(b->b, b->cap);
    }
    memcpy(b->b + b->n, s, n);
    b->n += n;
    b->b[b->n] = 0;
}
static void bputc(Buf *b, int c) {
    char x = c;
    bput(b, &x, 1);
}
static void bput_utf8(Buf *b, unsigned long cp) {
    char u[4];
    int n;
    if (cp < 0x80) u[0] = cp, n = 1;
    else if (cp < 0x800) u[0] = 0xC0 | (cp >> 6), u[1] = 0x80 | (cp & 63), n = 2;
    else if (cp < 0x10000) u[0] = 0xE0 | (cp >> 12), u[1] = 0x80 | ((cp >> 6) & 63), u[2] = 0x80 | (cp & 63), n = 3;
    else
        u[0] = 0xF0 | (cp >> 18), u[1] = 0x80 | ((cp >> 12) & 63), u[2] = 0x80 | ((cp >> 6) & 63),
        u[3] = 0x80 | (cp & 63), n = 4;
    bput(b, u, n);
}

static Node *parse_stmts(P *p, int term);
static void next(P *p);

// skips from just after `#{` to just after the matching `}`; returns the
// position of that `}`
static long skip_interp(P *p, long i) {
    const char *s = p->lx.s;
    long n = p->lx.n;
    int depth = 1;
    while (i < n) {
        char c = s[i];
        if (c == '{') depth++;
        else if (c == '}') {
            if (--depth == 0) return i;
        } else if (c == '"' || c == '\'' || c == '`') {
            char q = c;
            i++;
            while (i < n && s[i] != q) {
                if (s[i] == '\\') i++;
                else if (q != '\'' && s[i] == '#' && i + 1 < n && s[i + 1] == '{') {
                    i = skip_interp(p, i + 2);
                }
                i++;
            }
        } else if (c == '\n') {
        }
        i++;
    }
    perr(p, "unterminated string interpolation");
}

// parses the code between start and end as statements in the current scope
static Node *subparse(P *p, long start, long end, int line) {
    Lex saved = p->lx;
    Tok st = p->tok, sla = p->la;
    bool shla = p->has_la;
    int snd = p->no_do;
    p->lx.n = end;
    p->lx.pos = start;
    p->lx.line = line;
    p->lx.hd_resume = 0;
    p->lx.prev_value = false;
    p->lx.prev_ends = false;
    p->lx.prev_dot = p->lx.prev_def = false;
    p->has_la = false;
    p->no_do = 0;
    next(p);
    Node *n = parse_stmts(p, 0);
    if (p->tok.t != TK_EOF) perr(p, "syntax error in string interpolation");
    int l = p->lx.line;
    p->lx = saved;
    p->lx.line = saved.line > l ? saved.line : saved.line;
    p->tok = st;
    p->la = sla;
    p->has_la = shla;
    p->no_do = snd;
    return n;
}

static int read_escape(P *p, Buf *b) {
    // at the character after a backslash
    int c = ch(p, 0);
    p->lx.pos++;
    switch (c) {
    case 'n': bputc(b, '\n'); break;
    case 't': bputc(b, '\t'); break;
    case 's': bputc(b, ' '); break;
    case 'r': bputc(b, '\r'); break;
    case '0':
        if (ch(p, 0) >= '0' && ch(p, 0) <= '7') {
            int v = 0, k = 0;
            p->lx.pos--;
            while (k < 3 && ch(p, 0) >= '0' && ch(p, 0) <= '7') v = v * 8 + ch(p, 0) - '0', p->lx.pos++, k++;
            bputc(b, v);
        } else bputc(b, 0);
        break;
    case 'e': bputc(b, 27); break;
    case 'a': bputc(b, 7); break;
    case 'b': bputc(b, 8); break;
    case 'f': bputc(b, 12); break;
    case 'v': bputc(b, 11); break;
    case 'x': {
        int v = 0, k = 0;
        while (k < 2 && isxdigit(ch(p, 0))) {
            int d = ch(p, 0);
            v = v * 16 + (isdigit(d) ? d - '0' : (tolower(d) - 'a' + 10));
            p->lx.pos++, k++;
        }
        bputc(b, v);
        break;
    }
    case 'u': {
        if (ch(p, 0) == '{') {
            p->lx.pos++;
            for (;;) {
                while (ch(p, 0) == ' ') p->lx.pos++;
                if (ch(p, 0) == '}' || !ch(p, 0)) break;
                unsigned long v = 0;
                while (isxdigit(ch(p, 0))) {
                    int d = ch(p, 0);
                    v = v * 16 + (isdigit(d) ? d - '0' : (tolower(d) - 'a' + 10));
                    p->lx.pos++;
                }
                bput_utf8(b, v);
            }
            if (ch(p, 0) == '}') p->lx.pos++;
        } else {
            unsigned long v = 0;
            for (int k = 0; k < 4 && isxdigit(ch(p, 0)); k++) {
                int d = ch(p, 0);
                v = v * 16 + (isdigit(d) ? d - '0' : (tolower(d) - 'a' + 10));
                p->lx.pos++;
            }
            bput_utf8(b, v);
        }
        break;
    }
    case '\n': p->lx.line++; break;
    default:
        if (c >= '1' && c <= '7') {
            int v = c - '0', k = 1;
            while (k < 3 && ch(p, 0) >= '0' && ch(p, 0) <= '7') v = v * 8 + ch(p, 0) - '0', p->lx.pos++, k++;
            bputc(b, v);
        } else bputc(b, c);
    }
    return 0;
}

static Node *str_node(P *p, const char *s, long n) {
    Node *x = node(p, N_STR);
    x->lit = str_new(s, n);
    RBASIC(x->lit)->flags |= FL_FROZEN;
    return x;
}

// Reads a string body up to the closing delimiter (0: the end of input).
// mode: 0 = single quoted, 1 = double quoted, 2 = regexp, 3 = words (%w), 4 = %W
static Node *lex_string(P *p, int open, int close, int mode) {
    Node *parts = node(p, N_DSTR);
    Buf b = {0};
    int depth = 0, line = p->lx.line;
    bool interp = mode == 1 || mode == 2 || mode == 4;
    Node *words = (mode == 3 || mode == 4) ? node(p, N_ARRAY) : 0;
    bool inword = false;
    for (;;) {
        if (p->lx.pos >= p->lx.n) {
            if (close) perr(p, "unterminated %s", mode == 2 ? "regexp" : "string");
            break;
        }
        int c = ch(p, 0);
        if (c == close && depth == 0 && close) {
            p->lx.pos++;
            break;
        }
        if (open && c == open && open != close) depth++;
        if (c == close && depth > 0) depth--;
        if (words && isspace(c)) {
            if (c == '\n') p->lx.line++;
            p->lx.pos++;
            if (inword) {
                if (parts->n) {
                    if (b.n) push(parts, str_node(p, b.b, b.n));
                    push(words, parts);
                    parts = node(p, N_DSTR);
                } else push(words, str_node(p, b.b ? b.b : "", b.n));
                b.n = 0;
                inword = false;
            }
            continue;
        }
        inword = true;
        if (c == '\n') p->lx.line++;
        if (c == '\\') {
            p->lx.pos++;
            int e = ch(p, 0);
            if (mode == 0 || mode == 3) {
                if (e == close || e == '\\' || (open && e == open) || (mode == 3 && isspace(e))) {
                    bputc(&b, e);
                    p->lx.pos++;
                } else bputc(&b, '\\');
            } else if (mode == 2) {
                if (e == '/' && close == '/') {
                    bputc(&b, '/');
                    p->lx.pos++;
                } else {
                    bputc(&b, '\\');
                    if (e) {
                        bputc(&b, e);
                        p->lx.pos++;
                        if (e == '\n') p->lx.line++;
                    }
                }
            } else read_escape(p, &b);
            continue;
        }
        if (interp && c == '#' && ch(p, 1) == '{') {
            long start = p->lx.pos + 2;
            long end = skip_interp(p, start);
            if (b.n) push(parts, str_node(p, b.b, b.n));
            b.n = 0;
            int l = p->lx.line;
            for (long i = p->lx.pos; i < end; i++)
                if (p->lx.s[i] == '\n') p->lx.line++;
            Node *e = subparse(p, start, end, l);
            push(parts, e);
            p->lx.pos = end + 1;
            continue;
        }
        if (interp && c == '#' && (ch(p, 1) == '@' || ch(p, 1) == '$') && ident_start(ch(p, 2) == '@' ? ch(p, 3) : ch(p, 2))) {
            long start = p->lx.pos + 1, i = start + 1;
            if (p->lx.s[i] == '@') i++;
            while (i < p->lx.n && ident_char((unsigned char)p->lx.s[i])) i++;
            if (b.n) push(parts, str_node(p, b.b, b.n));
            b.n = 0;
            push(parts, subparse(p, start, i, p->lx.line));
            p->lx.pos = i;
            continue;
        }
        bputc(&b, c);
        p->lx.pos++;
    }
    if (words) {
        if (inword) {
            if (parts->n) {
                if (b.n) push(parts, str_node(p, b.b, b.n));
                push(words, parts);
            } else push(words, str_node(p, b.b ? b.b : "", b.n));
        }
        free(b.b);
        words->line = line;
        return words;
    }
    Node *r;
    if (!parts->n) {
        r = str_node(p, b.b ? b.b : "", b.n);
    } else {
        if (b.n) push(parts, str_node(p, b.b, b.n));
        r = parts;
    }
    r->line = line;
    free(b.b);
    return r;
}

static int closer(int c) {
    switch (c) {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    case '<': return '>';
    }
    return c;
}

static int regex_flags(P *p) {
    int f = 0;
    for (;;) {
        int c = ch(p, 0);
        if (c == 'i') f |= RE_IGNORECASE;
        else if (c == 'x') f |= RE_EXTENDED;
        else if (c == 'm') f |= RE_MULTILINE;
        else if (c == 'o' || c == 'u' || c == 'n' || c == 'e' || c == 's') {
        } else break;
        p->lx.pos++;
    }
    return f;
}

static void make_regex_tok(P *p, Tok *t, Node *body, int flags) {
    t->t = TK_REGEX;
    if (body->type == N_STR) {
        Node *n = node(p, N_REGEX);
        n->lit = body->lit;
        n->ival = flags;
        t->node = n;
    } else {
        body->type = N_DREGEX;
        body->ival = flags;
        t->node = body;
    }
}

// heredoc: <<~ID, <<-ID, <<ID, with 'ID' for no interpolation
static Node *lex_heredoc(P *p) {
    int kind = 0; // 0 plain, '-' or '~'
    if (ch(p, 0) == '~' || ch(p, 0) == '-') kind = ch(p, 0), p->lx.pos++;
    int q = 0;
    if (ch(p, 0) == '\'' || ch(p, 0) == '"') q = ch(p, 0), p->lx.pos++;
    long ids = p->lx.pos;
    while (ident_char(ch(p, 0))) p->lx.pos++;
    long idn = p->lx.pos - ids;
    const char *id = p->lx.s + ids;
    if (q) {
        if (ch(p, 0) != q) perr(p, "bad heredoc identifier");
        p->lx.pos++;
    }
    // the body starts on the next line (or after an earlier heredoc's body)
    long i = p->lx.hd_resume;
    if (!i) {
        i = p->lx.pos;
        while (i < p->lx.n && p->lx.s[i] != '\n') i++;
        if (i < p->lx.n) i++;
    }
    int body_line = p->lx.line + 1 + p->lx.hd_lines;
    long bstart = i, bend = i;
    int lines = 0;
    bool found = false;
    while (i < p->lx.n) {
        long ls = i;
        while (i < p->lx.n && p->lx.s[i] != '\n') i++;
        long le = i;
        if (i < p->lx.n) i++;
        lines++;
        long a = ls;
        if (kind) while (a < le && (p->lx.s[a] == ' ' || p->lx.s[a] == '\t')) a++;
        long e = le;
        if (e > a && p->lx.s[e - 1] == '\r') e--;
        if (e - a == idn && !memcmp(p->lx.s + a, id, idn)) {
            found = true;
            break;
        }
        bend = i;
    }
    if (!found) perr(p, "can't find string \"%.*s\" anywhere before EOF", (int)idn, id);
    p->lx.hd_resume = i;
    p->lx.hd_lines += lines;
    // build the text, removing common indentation for <<~
    Buf b = {0};
    long minind = 1 << 30;
    if (kind == '~') {
        for (long k = bstart; k < bend;) {
            long ind = 0, j = k;
            while (j < bend && (p->lx.s[j] == ' ' || p->lx.s[j] == '\t')) ind++, j++;
            if (j < bend && p->lx.s[j] != '\n' && ind < minind) minind = ind;
            while (j < bend && p->lx.s[j] != '\n') j++;
            k = j + 1;
        }
        if (minind == 1 << 30) minind = 0;
    } else minind = 0;
    for (long k = bstart; k < bend;) {
        long j = k, ind = 0;
        while (ind < minind && j < bend && (p->lx.s[j] == ' ' || p->lx.s[j] == '\t')) j++, ind++;
        long e = j;
        while (e < bend && p->lx.s[e] != '\n') e++;
        bput(&b, p->lx.s + j, e - j);
        if (e < bend) bputc(&b, '\n');
        k = e + 1;
    }
    if (!b.b) bput(&b, "", 0);
    Node *r;
    if (q == '\'') {
        r = str_node(p, b.b, b.n);
    } else {
        // lex the text as a double quoted string body
        Lex saved = p->lx;
        p->lx.s = b.b;
        p->lx.n = b.n;
        p->lx.pos = 0;
        p->lx.line = body_line;
        p->lx.hd_resume = 0;
        p->lx.hd_lines = 0;
        r = lex_string(p, 0, 0, 1);
        p->lx = saved;
    }
    r->line = body_line - 1;
    return r;
}

static const char *ops3[] = {"**=", "<=>", "===", "...", "<<=", ">>=", "&&=", "||=", 0};
static const char *ops2[] = {"**", "==", "!=", ">=", "<=", "&&", "||", "<<", ">>", "+=", "-=", "*=", "/=", "%=", "|=",
                             "&=", "^=", "=~", "!~", "..", "::", "->", "=>", "&.", 0};

static bool kw_lookup(const char *s, long n, ID *out) {
    for (int i = 0; kwlist[i]; i++)
        if ((long)strlen(kwlist[i]) == n && !memcmp(kwlist[i], s, n)) {
            *out = kw_ids[i];
            return true;
        }
    return false;
}

static bool is_kw(Tok *t, const char *s) { return t->t == TK_KW && !strcmp(id_name(t->id), s); }
static bool is_op(Tok *t, const char *s) { return t->t == TK_OP && !strcmp(t->op, s); }

// a newline that continues the expression: the next line starts with .foo or &.foo
static bool continues_on_next_line(P *p) {
    long i = p->lx.pos;
    for (;;) {
        while (i < p->lx.n && (p->lx.s[i] == ' ' || p->lx.s[i] == '\t' || p->lx.s[i] == '\r')) i++;
        if (i < p->lx.n && p->lx.s[i] == '#') {
            while (i < p->lx.n && p->lx.s[i] != '\n') i++;
            if (i < p->lx.n) i++;
            continue;
        }
        break;
    }
    if (i + 1 < p->lx.n && p->lx.s[i] == '.' && p->lx.s[i + 1] != '.') return true;
    if (i + 1 < p->lx.n && p->lx.s[i] == '&' && p->lx.s[i + 1] == '.') return true;
    return false;
}

static void lex(P *p, Tok *t) {
    memset(t, 0, sizeof *t);
    Lex *L = &p->lx;
    bool spc = false;
again:
    while (L->pos < L->n) {
        int c = ch(p, 0);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            L->pos++;
            spc = true;
        } else if (c == '\\' && ch(p, 1) == '\n') {
            L->pos += 2;
            L->line++;
            spc = true;
        } else if (c == '\\' && ch(p, 1) == '\r' && ch(p, 2) == '\n') {
            L->pos += 3;
            L->line++;
            spc = true;
        } else if (c == '#') {
            while (L->pos < L->n && ch(p, 0) != '\n') L->pos++;
        } else break;
    }
    t->spc = spc;
    t->line = L->line;
    if (L->pos >= L->n) {
        t->t = TK_EOF;
        if (L->prev_ends) {
            t->t = TK_NL;
            L->prev_ends = false;
        }
        L->prev_value = false;
        return;
    }
    int c = ch(p, 0);
    if (c == '\n') {
        L->pos++;
        L->line++;
        if (L->hd_resume) {
            L->pos = L->hd_resume;
            L->line += L->hd_lines;
            L->hd_resume = 0;
            L->hd_lines = 0;
        }
        // =begin ... =end and __END__ at the start of a line
        for (;;) {
            if (L->n - L->pos >= 6 && !memcmp(L->s + L->pos, "=begin", 6) &&
                (L->pos + 6 >= L->n || isspace((unsigned char)L->s[L->pos + 6]))) {
                while (L->pos < L->n) {
                    while (L->pos < L->n && ch(p, 0) != '\n') L->pos++;
                    if (L->pos < L->n) L->pos++, L->line++;
                    if (L->n - L->pos >= 4 && !memcmp(L->s + L->pos, "=end", 4)) {
                        while (L->pos < L->n && ch(p, 0) != '\n') L->pos++;
                        break;
                    }
                }
                continue;
            }
            if (L->n - L->pos >= 7 && !memcmp(L->s + L->pos, "__END__", 7) &&
                (L->pos + 7 == L->n || L->s[L->pos + 7] == '\n' || L->s[L->pos + 7] == '\r'))
                L->n = L->pos;
            break;
        }
        if (!L->prev_ends || L->paren > 0 || continues_on_next_line(p)) {
            spc = true;
            goto again;
        }
        t->t = TK_NL;
        L->prev_ends = false;
        L->prev_value = false;
        L->prev_dot = L->prev_def = false;
        return;
    }
    bool prev_value = L->prev_value;
    bool dot = L->prev_dot, def = L->prev_def || L->alias_n > 0;
    if (L->alias_n) L->alias_n--;
    // an argument start after a command name: `puts -1`, `foo [1]`, `p *a`
    bool argst = !prev_value || (L->prev_ident_cmd && spc && !isspace(ch(p, 1)));
    t->argst = argst;
    L->prev_dot = L->prev_def = false;
    L->prev_ident_cmd = false;
    bool value = false, ends = false;

    if (isdigit(c) || ((c == '-' || c == '+') && argst && isdigit(ch(p, 1)) && !dot)) {
        bool neg = false;
        if (c == '-' || c == '+') neg = c == '-', L->pos++;
        Buf b = {0};
        int base = 10;
        bool isf = false;
        if (ch(p, 0) == '0' && (tolower(ch(p, 1)) == 'x' || tolower(ch(p, 1)) == 'b' || tolower(ch(p, 1)) == 'o' ||
                                tolower(ch(p, 1)) == 'd')) {
            int k = tolower(ch(p, 1));
            base = k == 'x' ? 16 : k == 'b' ? 2 : k == 'o' ? 8 : 10;
            L->pos += 2;
        } else if (ch(p, 0) == '0' && isdigit(ch(p, 1))) {
            base = 8;
            L->pos++;
        }
        for (;;) {
            int d = ch(p, 0);
            if (d == '_' && isalnum(ch(p, 1))) {
                L->pos++;
                continue;
            }
            if (base == 16 ? isxdigit(d) : isdigit(d)) {
                bputc(&b, d);
                L->pos++;
                continue;
            }
            if (base == 10 && d == '.' && isdigit(ch(p, 1)) && !isf) {
                isf = true;
                bputc(&b, d);
                L->pos++;
                continue;
            }
            if (base == 10 && (d == 'e' || d == 'E') &&
                (isdigit(ch(p, 1)) || ((ch(p, 1) == '-' || ch(p, 1) == '+') && isdigit(ch(p, 2))))) {
                isf = true;
                bputc(&b, d);
                L->pos++;
                if (ch(p, 0) == '-' || ch(p, 0) == '+') bputc(&b, ch(p, 0)), L->pos++;
                continue;
            }
            break;
        }
        if (ch(p, 0) == 'r' && !ident_char(ch(p, 1))) L->pos++; // rational suffix: approximated
        if (isf) {
            t->t = TK_FLOAT;
            t->fval = strtod(b.b, 0) * (neg ? -1 : 1);
        } else {
            t->t = TK_INT;
            errno = 0;
            char *end;
            unsigned long long v = strtoull(b.b ? b.b : "0", &end, base);
            if (errno || v > (unsigned long long)FIX_MAX + 1) {
                VALUE big = big_parse(b.b, b.n, base);
                if (neg) big = big_sub(INT2FIX(0), big);
                t->lit = big;
            } else {
                long long sv = neg ? -(long long)v : (long long)v;
                t->lit = LONG2NUM(sv);
            }
        }
        free(b.b);
        value = ends = true;
        goto done;
    }
    if (ident_start(c)) {
        long s = L->pos;
        while (ident_char(ch(p, 0))) L->pos++;
        if ((ch(p, 0) == '?' || ch(p, 0) == '!') && ch(p, 1) != '=' ) L->pos++;
        else if ((ch(p, 0) == '?' || ch(p, 0) == '!') && ch(p, 1) == '=' && ch(p, 2) == '=') L->pos++;
        long n = L->pos - s;
        const char *name = L->s + s;
        // labels: `name: value`
        if (ch(p, 0) == ':' && ch(p, 1) != ':' && !dot && (prev_value == false || L->paren >= 0)) {
            int last = name[n - 1];
            if (last != '?' || true) {
                // `a ? b :c` is rare; treat ident: as a label
                if (!(L->prev_value && !spc && false)) {
                    L->pos++;
                    t->t = TK_LABEL;
                    t->id = intern2(name, n);
                    value = false;
                    goto done;
                }
            }
        }
        ID kid;
        if (!dot && !def && kw_lookup(name, n, &kid)) {
            t->t = TK_KW;
            t->id = kid;
            const char *k = id_name(kid);
            value = ends = !strcmp(k, "end") || !strcmp(k, "self") || !strcmp(k, "nil") || !strcmp(k, "true") ||
                           !strcmp(k, "false") || !strcmp(k, "__FILE__") || !strcmp(k, "__LINE__") ||
                           !strcmp(k, "__ENCODING__");
            if (!strcmp(k, "return") || !strcmp(k, "break") || !strcmp(k, "next") || !strcmp(k, "redo") ||
                !strcmp(k, "retry") || !strcmp(k, "yield") || !strcmp(k, "super"))
                ends = true;
            if (!strcmp(k, "yield") || !strcmp(k, "super")) L->prev_ident_cmd = true, value = true;
            if (!strcmp(k, "def")) L->prev_def = true;
            if (!strcmp(k, "alias")) L->alias_n = 2;
            if (!strcmp(k, "undef")) L->alias_n = 1;
            goto done;
        }
        // setter names after def: def name=(v)
        if (def && ch(p, 0) == '=' && ch(p, 1) != '=' && ch(p, 1) != '~' && ch(p, 1) != '>' &&
            (ch(p, 1) == '(' || isspace(ch(p, 1)) )) {
            L->pos++;
            n++;
        }
        t->id = intern2(name, n);
        int last = name[n - 1];
        if (isupper((unsigned char)name[0])) t->t = TK_CONST;
        else if (last == '?' || last == '!' || last == '=') t->t = TK_FID;
        else t->t = TK_IDENT;
        t->local = t->t == TK_IDENT && !dot && is_local_name(p, name, n);
        value = ends = true;
        if (!t->local) L->prev_ident_cmd = true;
        if (def && ch(p, 0) == '.') L->prev_def = false;
        goto done;
    }
    switch (c) {
    case '@': {
        long s = L->pos;
        L->pos++;
        bool cv = false;
        if (ch(p, 0) == '@') L->pos++, cv = true;
        while (ident_char(ch(p, 0))) L->pos++;
        t->t = cv ? TK_CVAR : TK_IVAR;
        t->id = intern2(L->s + s, L->pos - s);
        value = ends = true;
        goto done;
    }
    case '$': {
        long s = L->pos;
        L->pos++;
        if (isdigit(ch(p, 0))) {
            long v = 0;
            while (isdigit(ch(p, 0))) v = v * 10 + ch(p, 0) - '0', L->pos++;
            t->t = TK_NTHREF;
            t->ival = v;
        } else {
            if (ident_start(ch(p, 0))) while (ident_char(ch(p, 0))) L->pos++;
            else if (ch(p, 0) == '-') L->pos += 2;
            else L->pos++;
            t->t = TK_GVAR;
            t->id = intern2(L->s + s, L->pos - s);
        }
        value = ends = true;
        goto done;
    }
    case '"':
        L->pos++;
        t->t = TK_STR;
        t->node = lex_string(p, '"', '"', 1);
        goto string_done;
    case '\'':
        L->pos++;
        t->t = TK_STR;
        t->node = lex_string(p, '\'', '\'', 0);
        goto string_done;
    case '`':
        L->pos++;
        t->t = TK_XSTR;
        t->node = lex_string(p, '`', '`', 1);
        goto string_done;
    string_done:
        // "label": value
        if (ch(p, 0) == ':' && ch(p, 1) != ':' && t->node->type == N_STR && t->t == TK_STR &&
            (isspace(ch(p, 1)) || !ch(p, 1))) {
            L->pos++;
            t->t = TK_LABEL;
            t->id = intern2(RSTR(t->node->lit)->ptr, RSTR(t->node->lit)->len);
            goto done;
        }
        value = ends = true;
        goto done;
    case ':':
        if (ch(p, 1) == ':') break;
        if (ch(p, 1) == '"' || ch(p, 1) == '\'') {
            int q = ch(p, 1);
            L->pos += 2;
            Node *s = lex_string(p, q, q, q == '"');
            if (s->type == N_STR) {
                t->t = TK_SYM;
                t->id = intern2(RSTR(s->lit)->ptr, RSTR(s->lit)->len);
            } else {
                s->type = N_DSYM;
                t->t = TK_DSYM;
                t->node = s;
            }
            value = ends = true;
            goto done;
        }
        if (ident_start(ch(p, 1)) || ch(p, 1) == '@' || ch(p, 1) == '$') {
            long s = L->pos + 1;
            L->pos++;
            if (ch(p, 0) == '@') L->pos++;
            if (ch(p, 0) == '@') L->pos++;
            if (ch(p, 0) == '$') L->pos++;
            while (ident_char(ch(p, 0))) L->pos++;
            if ((ch(p, 0) == '?' || ch(p, 0) == '!') && ch(p, 1) != '=') L->pos++;
            else if (ch(p, 0) == '=' && ch(p, 1) != '=' && ch(p, 1) != '~' && ch(p, 1) != '>') L->pos++;
            t->t = TK_SYM;
            t->id = intern2(L->s + s, L->pos - s);
            value = ends = true;
            goto done;
        }
        {
            static const char *symops[] = {"[]=", "[]", "<=>", "===", "==", "=~", "!=", "!~", "**", "+@", "-@", "<<",
                                           ">>", "<=", ">=", "+", "-", "*", "/", "%", "<", ">", "!", "&", "|", "^",
                                           "~", 0};
            if (!(prev_value && !spc)) {
                for (int i = 0; symops[i]; i++) {
                    long k = strlen(symops[i]);
                    if (L->n - L->pos - 1 >= k && !memcmp(L->s + L->pos + 1, symops[i], k)) {
                        L->pos += 1 + k;
                        t->t = TK_SYM;
                        t->id = intern(symops[i]);
                        value = ends = true;
                        goto done;
                    }
                }
            }
        }
        break;
    case '/':
        if (argst && !(prev_value && !L->prev_ident_cmd && false)) {
            if (!prev_value || (spc && ch(p, 1) != ' ' && ch(p, 1) != '=')) {
                L->pos++;
                Node *body = lex_string(p, '/', '/', 2);
                make_regex_tok(p, t, body, regex_flags(p));
                value = ends = true;
                goto done;
            }
        }
        break;
    case '%':
        if (argst && (!prev_value || (spc && ch(p, 1) != ' ' && ch(p, 1) != '='))) {
            int k = ch(p, 1), open;
            long adv = 2;
            if (isalpha(k)) open = ch(p, 2), adv = 3;
            else open = k, k = 'Q';
            if (open && !isalnum(open) && !isspace(open)) {
                int close = closer(open);
                L->pos += adv;
                if (k == 'w' || k == 'W') {
                    t->t = TK_WORDS;
                    t->node = lex_string(p, open, close, k == 'w' ? 3 : 4);
                } else if (k == 'i' || k == 'I') {
                    t->t = TK_WORDS;
                    t->node = lex_string(p, open, close, 3);
                    t->node->flags = 1; // symbols
                } else if (k == 'q') {
                    t->t = TK_STR;
                    t->node = lex_string(p, open, close, 0);
                } else if (k == 'Q') {
                    t->t = TK_STR;
                    t->node = lex_string(p, open, close, 1);
                } else if (k == 'r') {
                    Node *body = lex_string(p, open, close, 2);
                    make_regex_tok(p, t, body, regex_flags(p));
                } else if (k == 's') {
                    Node *s = lex_string(p, open, close, 0);
                    t->t = TK_SYM;
                    t->id = intern2(RSTR(s->lit)->ptr, RSTR(s->lit)->len);
                } else if (k == 'x') {
                    t->t = TK_XSTR;
                    t->node = lex_string(p, open, close, 1);
                } else perr(p, "unknown type of %%string");
                value = ends = true;
                goto done;
            }
        }
        break;
    case '?':
        // character literal ?a
        if (argst && ch(p, 1) && !isspace(ch(p, 1)) && (!ident_char(ch(p, 2)) || ch(p, 1) == '\\')) {
            L->pos++;
            Buf b = {0};
            if (ch(p, 0) == '\\') {
                L->pos++;
                read_escape(p, &b);
            } else {
                int n = 1;
                unsigned char u = ch(p, 0);
                if (u >= 0xF0) n = 4;
                else if (u >= 0xE0) n = 3;
                else if (u >= 0xC0) n = 2;
                bput(&b, L->s + L->pos, n);
                L->pos += n;
            }
            t->t = TK_STR;
            t->node = str_node(p, b.b, b.n);
            free(b.b);
            value = ends = true;
            goto done;
        }
        break;
    case '<':
        if (ch(p, 1) == '<' && argst && (ch(p, 2) == '~' || ch(p, 2) == '-' || isupper(ch(p, 2)) || ch(p, 2) == '_' ||
                                         ch(p, 2) == '"' || ch(p, 2) == '\'')) {
            int k = ch(p, 2);
            int a = (k == '~' || k == '-') ? ch(p, 3) : k;
            if (ident_start(a) || a == '"' || a == '\'') {
                L->pos += 2;
                t->t = TK_STR;
                t->node = lex_heredoc(p);
                value = ends = true;
                goto done;
            }
        }
        break;
    }
    // operators
    t->t = TK_OP;
    if (def && strchr("+-!~", c) && L->pos + 1 < L->n && L->s[L->pos + 1] == '@') {
        t->op[0] = c;
        t->op[1] = '@';
        t->op[2] = 0;
        L->pos += 2;
        goto opdone;
    }
    for (int i = 0; ops3[i]; i++)
        if (L->n - L->pos >= 3 && !memcmp(L->s + L->pos, ops3[i], 3)) {
            memcpy(t->op, ops3[i], 3);
            L->pos += 3;
            goto opdone;
        }
    for (int i = 0; ops2[i]; i++)
        if (L->n - L->pos >= 2 && !memcmp(L->s + L->pos, ops2[i], 2)) {
            memcpy(t->op, ops2[i], 2);
            L->pos += 2;
            goto opdone;
        }
    if (!strchr("+-*/%=<>!&|^~?:,.;()[]{}", c)) perr(p, "unexpected character '%c'", c);
    t->op[0] = c;
    L->pos++;
opdone:
    if (!strcmp(t->op, ";")) {
        t->t = TK_NL;
        L->prev_value = L->prev_ends = false;
        return;
    }
    if (!strcmp(t->op, ")") || !strcmp(t->op, "]") || !strcmp(t->op, "}")) value = ends = true;
    if (!strcmp(t->op, "(") || !strcmp(t->op, "[") || !strcmp(t->op, "{")) L->paren += 0;
    if (!strcmp(t->op, ".") || !strcmp(t->op, "&.") || !strcmp(t->op, "::")) L->prev_dot = true;
    if (def && !strcmp(t->op, ".")) L->prev_def = true, L->prev_dot = true;
    else if (def) value = ends = true; // an operator method name
done:
    L->prev_value = value;
    L->prev_ends = ends;
}

static void next(P *p) {
    if (p->has_la) {
        p->tok = p->la;
        p->has_la = false;
    } else lex(p, &p->tok);
    // a name declared after this token was lexed (x = 1; x -1) is still local
    if (p->tok.t == TK_IDENT && !p->tok.local) p->tok.local = lookup(p, p->tok.id, 0, 0);
}

static Tok *peek(P *p) {
    if (!p->has_la) {
        lex(p, &p->la);
        p->has_la = true;
    }
    return &p->la;
}

static bool accept_op(P *p, const char *op) {
    if (is_op(&p->tok, op)) {
        next(p);
        return true;
    }
    return false;
}

static bool accept_kw(P *p, const char *kw) {
    if (is_kw(&p->tok, kw)) {
        next(p);
        return true;
    }
    return false;
}

static const char *tok_desc(Tok *t) {
    static char buf[64];
    switch (t->t) {
    case TK_EOF: return "end-of-input";
    case TK_NL: return "end of line";
    case TK_OP: snprintf(buf, sizeof buf, "'%s'", t->op); return buf;
    case TK_KW: snprintf(buf, sizeof buf, "'%s'", id_name(t->id)); return buf;
    case TK_IDENT: case TK_FID: case TK_CONST: case TK_IVAR: case TK_GVAR: case TK_CVAR:
        snprintf(buf, sizeof buf, "'%s'", id_name(t->id));
        return buf;
    case TK_INT: return "integer literal";
    case TK_FLOAT: return "float literal";
    case TK_STR: return "string literal";
    case TK_LABEL: snprintf(buf, sizeof buf, "label '%s:'", id_name(t->id)); return buf;
    }
    return "token";
}

static void expect_op(P *p, const char *op) {
    if (!accept_op(p, op)) perr(p, "syntax error, unexpected %s, expecting '%s'", tok_desc(&p->tok), op);
}

static void expect_kw(P *p, const char *kw) {
    if (!accept_kw(p, kw)) perr(p, "syntax error, unexpected %s, expecting '%s'", tok_desc(&p->tok), kw);
}

static void skip_nl(P *p) {
    while (p->tok.t == TK_NL) next(p);
}

static void skip_terms(P *p) {
    while (p->tok.t == TK_NL) next(p);
}

// --- expressions ---
static Node *parse_stmt(P *p);
static Node *parse_expr(P *p);
static Node *parse_top_pattern(P *p);
static Node *parse_arg(P *p);
static Node *parse_ternary(P *p);
static Node *parse_unary(P *p);
static Node *parse_primary(P *p);
static Node *parse_postfix(P *p, Node *n);
static Node *parse_block(P *p, bool brace);
static void parse_call_args(P *p, Node *call, bool parens);

static bool can_start_arg(P *p) {
    Tok *t = &p->tok;
    if (!t->spc) {
        // `foo"x"` and friends are unusual; `foo[1]` and `foo::X` are not arguments
        if (t->t == TK_STR || t->t == TK_SYM) return false;
    }
    switch (t->t) {
    case TK_INT: case TK_FLOAT: case TK_STR: case TK_XSTR: case TK_SYM: case TK_DSYM: case TK_REGEX: case TK_WORDS:
    case TK_IDENT: case TK_FID: case TK_CONST: case TK_IVAR: case TK_CVAR: case TK_GVAR: case TK_NTHREF:
    case TK_LABEL:
        return t->spc;
    case TK_KW: {
        const char *k = id_name(t->id);
        return t->spc && (!strcmp(k, "nil") || !strcmp(k, "true") || !strcmp(k, "false") || !strcmp(k, "self") ||
                          !strcmp(k, "not") || !strcmp(k, "defined?") || !strcmp(k, "__FILE__") ||
                          !strcmp(k, "__LINE__") || !strcmp(k, "case") || !strcmp(k, "if") && false ||
                          !strcmp(k, "super") || !strcmp(k, "yield") || !strcmp(k, "begin") || !strcmp(k, "def") ||
                          !strcmp(k, "lambda"));
    }
    case TK_OP:
        if (!t->spc) return false;
        if (is_op(t, "->")) return true;
        if (is_op(t, "!") || is_op(t, "~")) return true;
        if (is_op(t, "(")) return true;
        if (t->argst && (is_op(t, "[") || is_op(t, "-") || is_op(t, "+") || is_op(t, "*") || is_op(t, "**") ||
                         is_op(t, "&") || is_op(t, "::") || is_op(t, ":") || is_op(t, "..") || is_op(t, "...")))
            return true;
        return false;
    }
    return false;
}

static bool is_assignable(Node *n) {
    switch (n->type) {
    case N_LVAR: case N_IVAR: case N_CVAR: case N_GVAR: case N_CONST: return true;
    case N_CALL:
        if (n->flags & NF_VCALL) return true;
        if (n->a && !n->b && !strcmp(id_name(n->id), "[]")) return true;
        if (n->a && !n->b && n->n == 0 && !(n->flags & NF_PARENS)) {
            const char *s = id_name(n->id);
            return ident_start((unsigned char)s[0]) && s[strlen(s) - 1] != '?' && s[strlen(s) - 1] != '!';
        }
        return false;
    }
    return false;
}

// a target for assignment: declares local variables
static Node *to_target(P *p, Node *n) {
    if (n->type == N_CALL && (n->flags & NF_VCALL)) {
        Node *v = lvar_node(p, n->id);
        v->line = n->line;
        return v;
    }
    if (n->type == N_LVAR) {
        int idx, depth;
        lookup(p, n->id, &idx, &depth);
        n->idx = idx;
        n->depth = depth;
        return n;
    }
    if (n->type == N_CALL) n->flags |= NF_ATTRASGN;
    return n;
}

static Node *parse_rhs(P *p) {
    Node *v = parse_arg(p);
    if (is_kw(&p->tok, "rescue")) {
        int line = p->tok.line;
        next(p);
        Node *r = node(p, N_RESBODY);
        r->b = parse_arg(p);
        Node *bg = node(p, N_BEGIN);
        bg->a = v;
        push(bg, r);
        bg->line = line;
        return bg;
    }
    return v;
}

static ID op_id(const char *op) { return intern(op); }

static Node *parse_arg(P *p) {
    Node *lhs = parse_ternary(p);
    Tok *t = &p->tok;
    if (t->t != TK_OP) return lhs;
    if (is_op(t, "=")) {
        if (!is_assignable(lhs)) perr(p, "syntax error, unexpected '='");
        next(p);
        skip_nl(p);
        Node *target = to_target(p, lhs);
        Node *n = node(p, N_ASGN);
        n->line = lhs->line;
        n->a = target;
        // a = 1, 2 is a = [1, 2]; only on its own line
        n->b = parse_rhs(p);
        if (is_op(&p->tok, "=") && false) perr(p, "x");
        return n;
    }
    size_t l = strlen(t->op);
    if (l >= 2 && t->op[l - 1] == '=' && strcmp(t->op, "==") && strcmp(t->op, "!=") && strcmp(t->op, ">=") &&
        strcmp(t->op, "<=") && strcmp(t->op, "===") && strcmp(t->op, "=~") && strcmp(t->op, "<=>")) {
        if (!is_assignable(lhs)) perr(p, "syntax error, unexpected '%s'", t->op);
        char op[4] = {0};
        memcpy(op, t->op, l - 1);
        next(p);
        skip_nl(p);
        Node *n = node(p, N_OPASGN);
        n->line = lhs->line;
        n->a = to_target(p, lhs);
        n->id = op_id(op);
        n->b = parse_rhs(p);
        return n;
    }
    return lhs;
}

static Node *parse_range(P *p);

static Node *parse_ternary(P *p) {
    Node *c = parse_range(p);
    if (is_op(&p->tok, "?")) {
        next(p);
        skip_nl(p);
        Node *n = node(p, N_IF);
        n->line = c->line;
        n->a = c;
        n->b = parse_ternary(p);
        skip_nl(p);
        if (p->tok.t == TK_LABEL) {
            // `x ? a :b` lexed as a label `a:`
            perr(p, "syntax error in ternary operator");
        }
        if (p->tok.t == TK_SYM && !p->tok.spc) perr(p, "syntax error in ternary operator");
        expect_op(p, ":");
        skip_nl(p);
        n->c = parse_ternary(p);
        return n;
    }
    return c;
}

static Node *parse_binop(P *p, int level);

static Node *call_node(P *p, Node *recv, const char *op, Node *arg) {
    Node *n = node(p, N_CALL);
    n->a = recv;
    n->id = intern(op);
    n->line = recv ? recv->line : p->tok.line;
    if (arg) push(n, arg);
    return n;
}

static bool expr_start(P *p) {
    Tok *t = &p->tok;
    if (t->t == TK_NL || t->t == TK_EOF) return false;
    if (t->t == TK_KW) {
        const char *k = id_name(t->id);
        return !strcmp(k, "nil") || !strcmp(k, "true") || !strcmp(k, "false") || !strcmp(k, "self") ||
               !strcmp(k, "not") || !strcmp(k, "defined?") || !strcmp(k, "begin") || !strcmp(k, "case") ||
               !strcmp(k, "if") || !strcmp(k, "unless") || !strcmp(k, "while") || !strcmp(k, "yield") ||
               !strcmp(k, "super") || !strcmp(k, "__FILE__") || !strcmp(k, "__LINE__");
    }
    if (t->t == TK_OP)
        return is_op(t, "(") || is_op(t, "[") || is_op(t, "-") || is_op(t, "!") || is_op(t, "::") ||
               is_op(t, "->") || is_op(t, "{") || is_op(t, "~");
    return true;
}

static Node *parse_range(P *p) {
    Node *a = parse_binop(p, 0);
    if (is_op(&p->tok, "..") || is_op(&p->tok, "...")) {
        bool excl = is_op(&p->tok, "...");
        next(p);
        Node *n = node(p, N_RANGE);
        n->line = a->line;
        n->a = a;
        n->flags = excl ? NF_EXCL : 0;
        if (expr_start(p) && !is_kw(&p->tok, "then") && !is_op(&p->tok, ")") && !is_op(&p->tok, "]"))
            n->b = parse_binop(p, 0);
        return n;
    }
    return a;
}

// binary operators from lowest to highest precedence
static const char *levels[][6] = {
    {"||", 0},
    {"&&", 0},
    {"<=>", "==", "===", "!=", "=~", "!~"},
    {"<", "<=", ">", ">=", 0},
    {"|", "^", 0},
    {"&", 0},
    {"<<", ">>", 0},
    {"+", "-", 0},
    {"*", "/", "%", 0},
};
#define NLEVELS 9

static Node *parse_binop(P *p, int level) {
    if (level == NLEVELS) return parse_unary(p);
    Node *a = parse_binop(p, level + 1);
    for (;;) {
        Tok *t = &p->tok;
        if (t->t != TK_OP) return a;
        const char *op = 0;
        for (int i = 0; i < 6 && levels[level][i]; i++)
            if (!strcmp(t->op, levels[level][i])) op = levels[level][i];
        if (!op) return a;
        if (p->in_pattern && !strcmp(op, "|")) return a;
        next(p);
        skip_nl(p);
        Node *b = parse_binop(p, level + 1);
        if (!strcmp(op, "||")) {
            Node *n = node(p, N_OR);
            n->a = a, n->b = b, n->line = a->line;
            a = n;
        } else if (!strcmp(op, "&&")) {
            Node *n = node(p, N_AND);
            n->a = a, n->b = b, n->line = a->line;
            a = n;
        } else if (!strcmp(op, "!=")) {
            a = call_node(p, a, "!=", b);
        } else if (!strcmp(op, "!~")) {
            a = node1(p, N_NOT, call_node(p, a, "=~", b));
        } else {
            a = call_node(p, a, op, b);
        }
        if (level == 2) {
            // non-associative, but a == b == c is a syntax error we don't need to catch
        }
    }
}

static Node *parse_pow(P *p) {
    Node *a = parse_postfix(p, parse_primary(p));
    if (is_op(&p->tok, "**")) {
        next(p);
        skip_nl(p);
        Node *b;
        if (is_op(&p->tok, "-")) {
            next(p);
            b = call_node(p, parse_pow(p), "-@", 0);
        } else b = parse_pow(p);
        // -2 ** 2 is -(2 ** 2)
        if ((a->type == N_INT || a->type == N_FLOAT) && a->flags == 1) {
            Node *pos = node(p, a->type);
            pos->lit = a->type == N_INT ? int_minus(INT2FIX(0), a->lit) : flo_new(-FLOATV(a->lit));
            return call_node(p, call_node(p, pos, "**", b), "-@", 0);
        }
        return call_node(p, a, "**", b);
    }
    return a;
}

static Node *parse_unary(P *p) {
    Tok *t = &p->tok;
    if (is_op(t, "!")) {
        next(p);
        return node1(p, N_NOT, parse_unary(p));
    }
    if (is_op(t, "-")) {
        next(p);
        Node *x = parse_unary(p);
        return call_node(p, x, "-@", 0);
    }
    if (is_op(t, "+")) {
        next(p);
        return call_node(p, parse_unary(p), "+@", 0);
    }
    if (is_op(t, "~")) {
        next(p);
        return call_node(p, parse_unary(p), "~", 0);
    }
    if (is_op(t, "&") || (is_op(t, "*") && false)) perr(p, "syntax error, unexpected '%s'", t->op);
    if (is_kw(t, "not")) {
        next(p);
        return node1(p, N_NOT, parse_unary(p));
    }
    if (is_kw(t, "defined?")) {
        next(p);
        Node *n = node(p, N_DEFINED);
        if (is_op(&p->tok, "(") ) {
            next(p);
            skip_nl(p);
            n->a = parse_expr(p);
            skip_nl(p);
            expect_op(p, ")");
        } else n->a = parse_unary(p);
        return n;
    }
    return parse_pow(p);
}

// call arguments: plain, *splat, **dsplat, label: v, k => v, &block
static void parse_call_args(P *p, Node *call, bool parens) {
    Node *hash = 0;
    int save_no_do = p->no_do;
    if (parens) p->no_do = 0;
    else p->no_do++;
    for (;;) {
        if (parens) skip_nl(p);
        if (parens && is_op(&p->tok, ")")) break;
        Tok *t = &p->tok;
        if (is_op(t, "*") && (parens || t->argst || true)) {
            next(p);
            push(call, node1(p, N_SPLAT, parse_arg(p)));
        } else if (is_op(t, "**")) {
            next(p);
            if (!hash) hash = node(p, N_HASH), hash->flags = NF_BRACELESS;
            push(hash, node1(p, N_DSPLAT, parse_arg(p)));
            push(hash, 0);
        } else if (is_op(t, "&")) {
            next(p);
            Node *bp = node(p, N_BLOCKPASS);
            if (!is_op(&p->tok, ")") && !is_op(&p->tok, ",")) bp->a = parse_arg(p);
            call->b = bp;
        } else if (t->t == TK_LABEL) {
            ID k = t->id;
            next(p);
            skip_nl(p);
            if (!hash) hash = node(p, N_HASH), hash->flags = NF_BRACELESS;
            Node *key = node(p, N_SYM);
            key->id = k;
            push(hash, key);
            if (is_op(&p->tok, ",") || is_op(&p->tok, ")") || p->tok.t == TK_NL) {
                // shorthand: foo(x:) means foo(x: x)
                Node *v;
                int idx, depth;
                if (lookup(p, k, &idx, &depth)) {
                    v = node(p, N_LVAR);
                    v->id = k, v->idx = idx, v->depth = depth;
                } else {
                    v = node(p, N_CALL);
                    v->id = k;
                    v->flags = NF_FCALL | NF_VCALL;
                }
                push(hash, v);
            } else push(hash, parse_arg(p));
        } else {
            Node *a = parse_arg(p);
            if (is_op(&p->tok, "=>")) {
                next(p);
                skip_nl(p);
                if (!hash) hash = node(p, N_HASH), hash->flags = NF_BRACELESS;
                push(hash, a);
                push(hash, parse_arg(p));
            } else {
                if (hash) perr(p, "syntax error: positional argument after keyword arguments");
                push(call, a);
            }
        }
        if (is_op(&p->tok, ",")) {
            next(p);
            skip_nl(p);
            continue;
        }
        break;
    }
    if (hash) push(call, hash);
    if (parens) {
        skip_nl(p);
        expect_op(p, ")");
    }
    p->no_do = save_no_do;
}

// attaches a block { } or do end to a call node, if one follows
static Node *maybe_block(P *p, Node *call) {
    if (is_op(&p->tok, "{")) {
        if (call->b) perr(p, "both block arg and actual block given");
        call->b = parse_block(p, true);
    } else if (is_kw(&p->tok, "do") && p->no_do == 0) {
        if (call->b) perr(p, "both block arg and actual block given");
        call->b = parse_block(p, false);
    }
    return call;
}

// method call on name (with receiver recv, or none): args in parens, command args, a block
static Node *parse_call_rest(P *p, Node *recv, ID name, int flags, int line) {
    Node *n = node(p, N_CALL);
    n->a = recv;
    n->id = name;
    n->flags = flags;
    n->line = line;
    if (is_op(&p->tok, "(") && !p->tok.spc) {
        next(p);
        n->flags |= NF_PARENS;
        parse_call_args(p, n, true);
    } else if (can_start_arg(p)) {
        parse_call_args(p, n, false);
    } else if (!recv && !(flags & NF_SAFE)) {
        n->flags |= NF_VCALL;
    }
    maybe_block(p, n);
    if (n->b && n->b->type == N_ITER) n->flags &= ~NF_VCALL;
    return n;
}

static Node *parse_postfix(P *p, Node *n) {
    for (;;) {
        Tok *t = &p->tok;
        if (is_op(t, ".") || is_op(t, "&.")) {
            int flags = is_op(t, "&.") ? NF_SAFE : 0;
            next(p);
            skip_nl(p);
            t = &p->tok;
            int line = t->line;
            if (is_op(t, "(")) {
                // recv.(args) is recv.call(args)
                n = parse_call_rest(p, n, intern("call"), flags, line);
                continue;
            }
            ID name;
            if (t->t == TK_IDENT || t->t == TK_FID || t->t == TK_CONST || t->t == TK_KW) name = t->id;
            else if (t->t == TK_LABEL) {
                // obj.meth key: v  -- the lexer took "meth:" as a label; rare. Treat as error.
                perr(p, "syntax error, unexpected label");
            } else if (t->t == TK_OP && (strchr("+-*/%<>=!~^&|[", t->op[0]))) name = intern(t->op);
            else perr(p, "syntax error, unexpected %s after '.'", tok_desc(t));
            next(p);
            if (!strcmp(id_name(name), "[") ) {
                expect_op(p, "]");
                name = intern("[]");
            }
            n = parse_call_rest(p, n, name, flags, line);
            continue;
        }
        if (is_op(t, "::")) {
            next(p);
            t = &p->tok;
            if (t->t == TK_CONST && !(is_op(peek(p), "(") && !peek(p)->spc)) {
                Node *c = node(p, N_CONST);
                c->id = t->id;
                c->a = n;
                next(p);
                n = c;
                continue;
            }
            if (t->t == TK_IDENT || t->t == TK_FID || t->t == TK_CONST) {
                ID name = t->id;
                int line = t->line;
                next(p);
                n = parse_call_rest(p, n, name, 0, line);
                continue;
            }
            perr(p, "syntax error after '::'");
        }
        if (is_op(t, "[") && (!t->spc || !t->argst)) {
            if (n->type == N_CALL && (n->flags & NF_VCALL) && t->spc) return n;
            int line = t->line;
            next(p);
            Node *c = node(p, N_CALL);
            c->a = n;
            c->id = intern("[]");
            c->line = line;
            int snd = p->no_do;
            p->no_do = 0;
            skip_nl(p);
            if (!is_op(&p->tok, "]")) {
                for (;;) {
                    skip_nl(p);
                    if (is_op(&p->tok, "*")) {
                        next(p);
                        push(c, node1(p, N_SPLAT, parse_arg(p)));
                    } else push(c, parse_arg(p));
                    skip_nl(p);
                    if (!accept_op(p, ",")) break;
                }
            }
            skip_nl(p);
            expect_op(p, "]");
            p->no_do = snd;
            n = c;
            continue;
        }
        return n;
    }
}

static Node *parse_params(P *p, Node *iter, const char *close, bool block);

static Node *parse_block(P *p, bool brace) {
    int line = p->tok.line;
    next(p); // { or do
    Node *it = node(p, N_ITER);
    it->line = line;
    scope_push(p, S_BLOCK);
    int snd = p->no_do;
    p->no_do = 0;
    skip_nl(p);
    it->list = 0;
    Node *params = node(p, N_BLOCK);
    if (is_op(&p->tok, "||")) {
        next(p);
    } else if (is_op(&p->tok, "|")) {
        next(p);
        params = parse_params(p, it, "|", true);
        expect_op(p, "|");
    }
    p->sc->params = params;
    it->c = params;
    Node *body;
    if (brace) {
        body = parse_stmts(p, 0);
        skip_nl(p);
        expect_op(p, "}");
    } else {
        body = parse_stmts(p, 0);
        if (is_kw(&p->tok, "rescue") || is_kw(&p->tok, "ensure")) {
            extern Node *parse_begin_tail(P *p, Node *body);
            body = parse_begin_tail(p, body);
        }
        expect_kw(p, "end");
    }
    it->b = body;
    it->scope = scope_pop(p);
    p->no_do = snd;
    // implicit parameters: it, _1, _2...
    if (it->scope->implicit && params->n == 0) {
        int count = it->scope->implicit;
        if (count == 1) {
            Node *pa = node(p, N_PARAM);
            pa->id = intern("it");
            pa->ival = P_REQ;
            lookup_in:
            for (int i = 0; i < it->scope->n; i++)
                if (it->scope->names[i] == pa->id) pa->idx = i;
            push(params, pa);
            (void)&&lookup_in;
        } else {
            for (int k = 1; k < count; k++) {
                char nm[4] = {'_', (char)('0' + k), 0};
                Node *pa = node(p, N_PARAM);
                pa->id = intern(nm);
                pa->ival = P_REQ;
                pa->idx = -1;
                for (int i = 0; i < it->scope->n; i++)
                    if (it->scope->names[i] == pa->id) pa->idx = i;
                if (pa->idx < 0) pa->idx = scope_add(it->scope, pa->id);
                push(params, pa);
            }
            if (count == 2) params->flags = 1; // a single _1: no auto-splat
        }
    }
    return it;
}

// parameters of a def, block or lambda. For blocks, destructuring (a, b) is allowed.
static Node *parse_param_pattern(P *p) {
    // after '(' : names, nested patterns, *rest
    Node *m = node(p, N_MLHS);
    for (;;) {
        skip_nl(p);
        if (is_op(&p->tok, "(")) {
            next(p);
            push(m, parse_param_pattern(p));
        } else if (is_op(&p->tok, "*")) {
            next(p);
            Node *s = node(p, N_SPLAT);
            if (p->tok.t == TK_IDENT) {
                s->a = lvar_node(p, p->tok.id);
                next(p);
            }
            push(m, s);
        } else if (p->tok.t == TK_IDENT) {
            int idx, depth;
            ID id = p->tok.id;
            if (lookup(p, id, &idx, &depth) && depth == 0) {
            } else scope_add(p->sc, id);
            push(m, lvar_node(p, id));
            next(p);
        } else perr(p, "syntax error in block parameters");
        if (!accept_op(p, ",")) break;
    }
    expect_op(p, ")");
    return m;
}

static Node *parse_params(P *p, Node *owner, const char *close, bool block) {
    Node *list = node(p, N_BLOCK);
    bool seen_rest = false;
    (void)owner;
    for (;;) {
        skip_nl(p);
        Tok *t = &p->tok;
        if (is_op(t, close) || (block && is_op(t, ";"))) break;
        Node *pa = node(p, N_PARAM);
        pa->idx = -1;
        if (is_op(t, "*")) {
            next(p);
            pa->ival = P_REST;
            if (p->tok.t == TK_IDENT) {
                pa->id = p->tok.id;
                next(p);
            } else pa->id = intern("*");
            seen_rest = true;
        } else if (is_op(t, "**")) {
            next(p);
            if (is_kw(&p->tok, "nil")) {
                next(p);
                pa->ival = P_NOKW;
                pa->id = intern("**nil");
            } else {
                pa->ival = P_KWREST;
                if (p->tok.t == TK_IDENT) {
                    pa->id = p->tok.id;
                    next(p);
                } else pa->id = intern("**");
            }
        } else if (is_op(t, "&")) {
            next(p);
            pa->ival = P_BLOCK;
            if (p->tok.t == TK_IDENT) {
                pa->id = p->tok.id;
                next(p);
            } else pa->id = intern("&");
        } else if (is_op(t, "...")) {
            next(p);
            pa->ival = P_REST;
            pa->id = intern("*");
            Node *k = node(p, N_PARAM);
            k->ival = P_BLOCK;
            k->id = intern("&");
            k->idx = scope_add(p->sc, k->id);
            pa->idx = scope_add(p->sc, pa->id);
            push(list, pa);
            push(list, k);
            seen_rest = true;
            break;
        } else if (block && is_op(t, "(")) {
            next(p);
            pa->ival = seen_rest ? P_POST : P_REQ;
            char nm[16];
            snprintf(nm, sizeof nm, "(%d)", list->n);
            pa->id = intern(nm);
            pa->idx = scope_add(p->sc, pa->id);
            pa->a = parse_param_pattern(p);
            push(list, pa);
            if (!accept_op(p, ",")) break;
            if (block && is_op(&p->tok, close)) list->flags = 2; // |a,| auto-splats
            continue;
        } else if (t->t == TK_LABEL) {
            pa->id = t->id;
            pa->ival = P_KW;
            next(p);
            if (!is_op(&p->tok, ",") && !is_op(&p->tok, close) && p->tok.t != TK_NL) pa->a = parse_ternary(p);
        } else if (t->t == TK_IDENT) {
            pa->id = t->id;
            next(p);
            if (is_op(&p->tok, "=")) {
                next(p);
                pa->ival = P_OPT;
                pa->idx = scope_add(p->sc, pa->id);
                pa->a = parse_ternary(p);
            } else pa->ival = seen_rest ? P_POST : P_REQ;
        } else perr(p, "syntax error, unexpected %s in parameter list", tok_desc(t));
        if (pa->idx < 0) pa->idx = scope_add(p->sc, pa->id);
        push(list, pa);
        if (!accept_op(p, ",")) break;
        if (block && is_op(&p->tok, close)) list->flags = 2;
    }
    // block-local variables: |a; b, c|
    if (block && is_op(&p->tok, ";")) {
    }
    if (block && p->tok.t == TK_NL && !strcmp(close, "|")) {
        next(p);
        while (p->tok.t == TK_IDENT) {
            scope_add(p->sc, p->tok.id);
            next(p);
            if (!accept_op(p, ",")) break;
        }
    }
    return list;
}

Node *parse_begin_tail(P *p, Node *body) {
    Node *b = node(p, N_BEGIN);
    b->a = body;
    while (is_kw(&p->tok, "rescue")) {
        Node *r = node(p, N_RESBODY);
        next(p);
        r->d = node(p, N_BLOCK); // exception classes
        while (p->tok.t != TK_NL && !is_kw(&p->tok, "then") && !is_op(&p->tok, "=>")) {
            if (is_op(&p->tok, "*")) {
                next(p);
                push(r->d, node1(p, N_SPLAT, parse_ternary(p)));
            } else push(r->d, parse_ternary(p));
            if (!accept_op(p, ",")) break;
            skip_nl(p);
        }
        if (accept_op(p, "=>")) r->a = to_target(p, parse_postfix(p, parse_primary(p)));
        accept_kw(p, "then");
        r->b = parse_stmts(p, 0);
        push(b, r);
    }
    if (is_kw(&p->tok, "else")) {
        next(p);
        b->b = parse_stmts(p, 0);
    }
    if (is_kw(&p->tok, "ensure")) {
        next(p);
        b->c = parse_stmts(p, 0);
    }
    return b;
}

static Node *parse_body_with_rescue(P *p) {
    Node *body = parse_stmts(p, 0);
    if (is_kw(&p->tok, "rescue") || is_kw(&p->tok, "ensure") || is_kw(&p->tok, "else"))
        return parse_begin_tail(p, body);
    return body;
}

static Node *parse_then_stmts(P *p) {
    skip_nl(p);
    accept_kw(p, "then");
    return parse_stmts(p, 0);
}

static Node *parse_if(P *p, bool unless) {
    int line = p->tok.line;
    next(p);
    Node *n = node(p, N_IF);
    n->line = line;
    int snd = p->no_do;
    p->no_do = 0;
    n->a = parse_expr(p);
    p->no_do = snd;
    if (unless) n->a = node1(p, N_NOT, n->a);
    n->b = parse_then_stmts(p);
    Node *cur = n;
    while (is_kw(&p->tok, "elsif")) {
        next(p);
        Node *e = node(p, N_IF);
        e->a = parse_expr(p);
        e->b = parse_then_stmts(p);
        cur->c = e;
        cur = e;
    }
    if (accept_kw(p, "else")) cur->c = parse_stmts(p, 0);
    expect_kw(p, "end");
    return n;
}

static Node *parse_cpath(P *p) {
    Node *c;
    if (is_op(&p->tok, "::")) {
        next(p);
        c = node(p, N_CONST);
        c->flags = NF_TOP;
    } else c = node(p, N_CONST);
    if (p->tok.t != TK_CONST) perr(p, "class/module name must be CONSTANT");
    c->id = p->tok.id;
    next(p);
    while (is_op(&p->tok, "::")) {
        next(p);
        Node *d = node(p, N_CONST);
        d->a = c;
        if (p->tok.t != TK_CONST) perr(p, "class/module name must be CONSTANT");
        d->id = p->tok.id;
        next(p);
        c = d;
    }
    return c;
}

static Node *parse_def(P *p) {
    int line = p->tok.line;
    next(p);
    Node *n = node(p, N_DEF);
    n->line = line;
    Tok *t = &p->tok;
    // def self.name / def obj.name
    if ((is_kw(t, "self") || t->t == TK_CONST || t->t == TK_IDENT) && is_op(peek(p), ".") ) {
        if (is_kw(t, "self") || !strcmp(id_name(t->id), "self")) n->a = node(p, N_SELF);
        else if (t->t == TK_CONST) {
            n->a = node(p, N_CONST);
            n->a->id = t->id;
        } else {
            n->a = lvar_node(p, t->id);
        }
        p->lx.prev_def = true;
        next(p); // the name; the lexer saw '.' after def and lexes the name as after def
        next(p);
        t = &p->tok;
    }
    if (t->t == TK_IDENT || t->t == TK_FID || t->t == TK_CONST || t->t == TK_KW) n->id = t->id;
    else if (t->t == TK_LABEL) {
        // def foo:  (impossible)
        perr(p, "syntax error in def");
    } else if (t->t == TK_OP) {
        char nm[8] = {0};
        strcpy(nm, t->op);
        if (!strcmp(nm, "[")) {
            next(p);
            if (!is_op(&p->tok, "]")) perr(p, "syntax error in def []");
            strcpy(nm, "[]");
            if (is_op(peek(p), "=") && !peek(p)->spc) {
                next(p);
                strcpy(nm, "[]=");
            }
        } else if ((!strcmp(nm, "+") || !strcmp(nm, "-") || !strcmp(nm, "!") || !strcmp(nm, "~")) && is_op(peek(p), "@") && !peek(p)->spc) {
            next(p);
            strcat(nm, "@");
        }
        else if ((!strcmp(nm, "+") || !strcmp(nm, "-")) && p->lx.pos < p->lx.n && p->lx.s[p->lx.pos] == '@') {
            p->lx.pos++;
            strcat(nm, "@");
        }
        n->id = intern(nm);
    } else if (t->t == TK_IVAR) perr(p, "syntax error in def");
    else perr(p, "syntax error, unexpected %s in def", tok_desc(t));
    next(p);
    scope_push(p, S_DEF);
    p->in_def++;
    Node *params;
    if (is_op(&p->tok, "(")) {
        next(p);
        params = parse_params(p, n, ")", false);
        skip_nl(p);
        expect_op(p, ")");
    } else if (p->tok.t != TK_NL && !is_op(&p->tok, "=")) {
        params = parse_params(p, n, "\n", false);
    } else params = node(p, N_BLOCK);
    p->sc->params = params;
    n->c = params;
    if (is_op(&p->tok, "=")) {
        // endless def
        next(p);
        skip_nl(p);
        n->b = parse_stmt(p);
    } else {
        n->b = parse_body_with_rescue(p);
        expect_kw(p, "end");
    }
    p->in_def--;
    n->scope = scope_pop(p);
    return n;
}

static Node *parse_lambda(P *p) {
    int line = p->tok.line;
    next(p); // ->
    Node *it = node(p, N_ITER);
    it->line = line;
    it->flags = NF_LAMBDA;
    scope_push(p, S_BLOCK);
    Node *params = node(p, N_BLOCK);
    if (is_op(&p->tok, "(")) {
        next(p);
        params = parse_params(p, it, ")", true);
        expect_op(p, ")");
    } else if (p->tok.t == TK_IDENT || is_op(&p->tok, "*") || is_op(&p->tok, "&")) {
        params = parse_params(p, it, "{", true);
    }
    p->sc->params = params;
    it->c = params;
    int snd = p->no_do;
    p->no_do = 0;
    if (accept_op(p, "{")) {
        it->b = parse_stmts(p, 0);
        expect_op(p, "}");
    } else if (accept_kw(p, "do")) {
        it->b = parse_body_with_rescue(p);
        expect_kw(p, "end");
    } else perr(p, "syntax error in lambda");
    p->no_do = snd;
    it->scope = scope_pop(p);
    if (it->scope->implicit && params->n == 0) {
        Node *pa = node(p, N_PARAM);
        pa->id = it->scope->implicit == 1 ? intern("it") : intern("_1");
        pa->ival = P_REQ;
        for (int i = 0; i < it->scope->n; i++)
            if (it->scope->names[i] == pa->id) pa->idx = i;
        push(params, pa);
    }
    return it;
}

// pattern matching (case/in): a useful subset
static Node *parse_pattern(P *p);

static Node *parse_pattern_primary(P *p) {
    Tok *t = &p->tok;
    if (is_op(t, "[")) {
        next(p);
        Node *a = node(p, N_PAT_ARRAY);
        skip_nl(p);
        while (!is_op(&p->tok, "]")) {
            if (is_op(&p->tok, "*")) {
                next(p);
                Node *s = node(p, N_SPLAT);
                if (p->tok.t == TK_IDENT) {
                    s->a = lvar_node(p, p->tok.id);
                    next(p);
                }
                push(a, s);
            } else push(a, parse_pattern(p));
            skip_nl(p);
            if (!accept_op(p, ",")) break;
            skip_nl(p);
        }
        expect_op(p, "]");
        return a;
    }
    if (is_op(t, "{")) {
        next(p);
        Node *h = node(p, N_PAT_HASH);
        skip_nl(p);
        while (!is_op(&p->tok, "}")) {
            if (is_op(&p->tok, "**")) {
                next(p);
                Node *s = node(p, N_DSPLAT);
                if (p->tok.t == TK_IDENT) s->a = lvar_node(p, p->tok.id);
                else if (is_kw(&p->tok, "nil")) s->ival = 1;
                next(p);
                push(h, s);
                push(h, 0);
            } else {
                if (p->tok.t != TK_LABEL) perr(p, "syntax error in hash pattern");
                ID k = p->tok.id;
                next(p);
                Node *key = node(p, N_SYM);
                key->id = k;
                push(h, key);
                if (is_op(&p->tok, ",") || is_op(&p->tok, "}") || p->tok.t == TK_NL) {
                    Node *b = node(p, N_PAT_BIND);
                    b->a = lvar_node(p, k);
                    push(h, b);
                } else push(h, parse_pattern(p));
            }
            skip_nl(p);
            if (!accept_op(p, ",")) break;
            skip_nl(p);
        }
        expect_op(p, "}");
        return h;
    }
    if (is_op(t, "^")) {
        next(p);
        Node *pin = node(p, N_PAT_PIN);
        if (accept_op(p, "(")) {
            pin->a = parse_expr(p);
            expect_op(p, ")");
        } else pin->a = parse_primary(p);
        return pin;
    }
    if (t->t == TK_IDENT && !is_op(peek(p), "(")) {
        Node *b = node(p, N_PAT_BIND);
        if (!strcmp(id_name(t->id), "_")) b->a = 0, b->ival = 1;
        b->a = lvar_node(p, t->id);
        next(p);
        return b;
    }
    if (is_kw(t, "nil")) {
        next(p);
        Node *v = node(p, N_PAT_VAL);
        v->a = node(p, N_NIL);
        return v;
    }
    // a value: literal, constant, range
    Node *v = node(p, N_PAT_VAL);
    p->in_pattern++;
    v->a = parse_range(p);
    p->in_pattern--;
    if (v->a->type == N_CONST && is_op(&p->tok, "(") && !p->tok.spc) {
        // Const(pattern...)
        next(p);
        Node *inner;
        if (p->tok.t == TK_LABEL) {
            inner = node(p, N_PAT_HASH);
            while (!is_op(&p->tok, ")")) {
                ID k = p->tok.id;
                if (p->tok.t != TK_LABEL) perr(p, "syntax error in pattern");
                next(p);
                Node *key = node(p, N_SYM);
                key->id = k;
                push(inner, key);
                if (is_op(&p->tok, ",") || is_op(&p->tok, ")")) {
                    Node *b = node(p, N_PAT_BIND);
                    b->a = lvar_node(p, k);
                    push(inner, b);
                } else push(inner, parse_pattern(p));
                if (!accept_op(p, ",")) break;
            }
        } else {
            inner = node(p, N_PAT_ARRAY);
            while (!is_op(&p->tok, ")")) {
                push(inner, parse_pattern(p));
                if (!accept_op(p, ",")) break;
            }
        }
        expect_op(p, ")");
        v->b = inner;
    }
    return v;
}

static Node *parse_pattern(P *p) {
    Node *a = parse_pattern_primary(p);
    while (is_op(&p->tok, "|")) {
        next(p);
        Node *o = node(p, N_PAT_ALT);
        o->a = a;
        o->b = parse_pattern_primary(p);
        a = o;
    }
    if (is_op(&p->tok, "=>")) {
        next(p);
        Node *b = node(p, N_PAT_BIND);
        b->a = lvar_node(p, p->tok.id);
        b->b = a;
        next(p);
        a = b;
    }
    return a;
}

static Node *parse_top_pattern(P *p) {
    Node *first = parse_pattern(p);
    if (is_op(&p->tok, ",")) {
        Node *a = node(p, N_PAT_ARRAY);
        push(a, first);
        while (accept_op(p, ",")) {
            if (is_op(&p->tok, "*")) {
                next(p);
                Node *s = node(p, N_SPLAT);
                if (p->tok.t == TK_IDENT) {
                    s->a = lvar_node(p, p->tok.id);
                    next(p);
                }
                push(a, s);
            } else push(a, parse_pattern(p));
        }
        return a;
    }
    if (p->tok.t == TK_LABEL && first == 0) return first;
    return first;
}

static Node *parse_case(P *p) {
    int line = p->tok.line;
    next(p);
    Node *n = node(p, N_CASE);
    n->line = line;
    if (p->tok.t != TK_NL) n->a = parse_expr(p);
    skip_nl(p);
    if (is_kw(&p->tok, "in")) {
        n->type = N_CASE_IN;
        while (accept_kw(p, "in")) {
            Node *w = node(p, N_IN);
            if (p->tok.t == TK_LABEL) {
                // a hash pattern without braces
                Node *h = node(p, N_PAT_HASH);
                while (p->tok.t == TK_LABEL) {
                    ID k = p->tok.id;
                    next(p);
                    Node *key = node(p, N_SYM);
                    key->id = k;
                    push(h, key);
                    if (is_op(&p->tok, ",") || p->tok.t == TK_NL || is_kw(&p->tok, "then") || is_kw(&p->tok, "if")) {
                        Node *b = node(p, N_PAT_BIND);
                        b->a = lvar_node(p, k);
                        push(h, b);
                    } else push(h, parse_pattern(p));
                    if (!accept_op(p, ",")) break;
                }
                w->a = h;
            } else w->a = parse_top_pattern(p);
            if (accept_kw(p, "if")) w->c = parse_expr(p);
            else if (accept_kw(p, "unless")) w->c = node1(p, N_NOT, parse_expr(p));
            w->b = parse_then_stmts(p);
            push(n, w);
        }
        if (accept_kw(p, "else")) n->c = parse_stmts(p, 0);
        expect_kw(p, "end");
        return n;
    }
    while (accept_kw(p, "when")) {
        Node *w = node(p, N_WHEN);
        w->a = node(p, N_BLOCK);
        for (;;) {
            skip_nl(p);
            if (is_op(&p->tok, "*")) {
                next(p);
                push(w->a, node1(p, N_SPLAT, parse_ternary(p)));
            } else push(w->a, parse_ternary(p));
            if (!accept_op(p, ",")) break;
        }
        w->b = parse_then_stmts(p);
        push(n, w);
    }
    if (accept_kw(p, "else")) n->c = parse_stmts(p, 0);
    expect_kw(p, "end");
    return n;
}

static Node *parse_mlhs_item(P *p);

static Node *parse_array_lit(P *p) {
    Node *a = node(p, N_ARRAY);
    next(p);
    int snd = p->no_do;
    p->no_do = 0;
    for (;;) {
        skip_nl(p);
        if (is_op(&p->tok, "]")) break;
        if (is_op(&p->tok, "*")) {
            next(p);
            push(a, node1(p, N_SPLAT, parse_arg(p)));
        } else if (p->tok.t == TK_LABEL) {
            // [a: 1] is [{a: 1}]
            Node *h = node(p, N_HASH);
            while (p->tok.t == TK_LABEL) {
                Node *k = node(p, N_SYM);
                k->id = p->tok.id;
                next(p);
                push(h, k);
                push(h, parse_arg(p));
                if (!is_op(&p->tok, ",") || peek(p)->t != TK_LABEL) break;
                next(p);
            }
            push(a, h);
        } else {
            Node *e = parse_arg(p);
            if (is_op(&p->tok, "=>")) {
                Node *h = node(p, N_HASH);
                next(p);
                push(h, e);
                push(h, parse_arg(p));
                push(a, h);
            } else push(a, e);
        }
        skip_nl(p);
        if (!accept_op(p, ",")) break;
    }
    skip_nl(p);
    expect_op(p, "]");
    p->no_do = snd;
    return a;
}

static Node *parse_hash_lit(P *p) {
    Node *h = node(p, N_HASH);
    next(p);
    int snd = p->no_do;
    p->no_do = 0;
    for (;;) {
        skip_nl(p);
        if (is_op(&p->tok, "}")) break;
        if (p->tok.t == TK_LABEL) {
            ID k = p->tok.id;
            Node *key = node(p, N_SYM);
            key->id = k;
            next(p);
            skip_nl(p);
            push(h, key);
            if (is_op(&p->tok, ",") || is_op(&p->tok, "}")) {
                int idx, depth;
                Node *v;
                if (lookup(p, k, &idx, &depth)) {
                    v = node(p, N_LVAR);
                    v->id = k, v->idx = idx, v->depth = depth;
                } else {
                    v = node(p, N_CALL);
                    v->id = k;
                    v->flags = NF_FCALL | NF_VCALL;
                }
                push(h, v);
            } else push(h, parse_arg(p));
        } else if (is_op(&p->tok, "**")) {
            next(p);
            push(h, node1(p, N_DSPLAT, parse_arg(p)));
            push(h, 0);
        } else if (p->tok.t == TK_DSYM && false) {
        } else {
            Node *k = parse_arg(p);
            skip_nl(p);
            expect_op(p, "=>");
            skip_nl(p);
            push(h, k);
            push(h, parse_arg(p));
        }
        skip_nl(p);
        if (!accept_op(p, ",")) break;
    }
    skip_nl(p);
    expect_op(p, "}");
    p->no_do = snd;
    return h;
}

static Node *ident_ref(P *p, Tok *t) {
    // a local variable, an implicit block parameter, or a method call
    if (t->t == TK_IDENT) {
        int idx, depth;
        if (lookup(p, t->id, &idx, &depth) && !(is_op(peek(p), "(") && !peek(p)->spc)) {
            Node *n = node(p, N_LVAR);
            n->id = t->id, n->idx = idx, n->depth = depth;
            next(p);
            return n;
        }
        const char *s = id_name(t->id);
        Scope *bs = p->sc;
        while (bs && bs->kind == S_FOR) bs = bs->parent;
        if (bs && bs->kind == S_BLOCK && (!bs->params || bs->params->n == 0)) {
            int k = 0;
            if (!strcmp(s, "it")) k = 1;
            else if (s[0] == '_' && s[1] >= '1' && s[1] <= '9' && !s[2]) k = s[1] - '0' + 1;
            if (k && !(is_op(peek(p), "(") && !peek(p)->spc)) {
                if (k > bs->implicit) bs->implicit = k;
                if (k > 2) {
                    for (int j = 1; j < k; j++) {
                        char nm[4] = {'_', (char)('0' + j), 0};
                        bool have = false;
                        for (int i = 0; i < bs->n; i++) have |= bs->names[i] == intern(nm);
                        if (!have) scope_add(bs, intern(nm));
                    }
                }
                bool have = false;
                for (int i = 0; i < bs->n; i++) have |= bs->names[i] == t->id;
                if (!have) scope_add(bs, t->id);
                int idx2, depth2;
                lookup(p, t->id, &idx2, &depth2);
                Node *n = node(p, N_LVAR);
                n->id = t->id, n->idx = idx2, n->depth = depth2;
                next(p);
                return n;
            }
        }
    }
    ID name = t->id;
    int line = t->line;
    next(p);
    return parse_call_rest(p, 0, name, NF_FCALL, line);
}

static Node *parse_args_noparen(P *p, int type) {
    // return/break/next/yield values
    Node *n = node(p, type);
    if (type == N_YIELD) {
        Node *call = node(p, N_CALL);
        if (is_op(&p->tok, "(") && !p->tok.spc) {
            next(p);
            parse_call_args(p, call, true);
        } else if (can_start_arg(p) || (is_op(&p->tok, "[") ) ) {
            parse_call_args(p, call, false);
        }
        n->list = call->list, n->n = call->n, n->cap = call->cap;
        return n;
    }
    if (p->tok.t == TK_NL || p->tok.t == TK_EOF || is_kw(&p->tok, "if") || is_kw(&p->tok, "unless") ||
        is_kw(&p->tok, "end") || is_op(&p->tok, "}") || is_kw(&p->tok, "while") || is_kw(&p->tok, "until") ||
        is_op(&p->tok, ")") || is_op(&p->tok, ":") || is_kw(&p->tok, "and") || is_kw(&p->tok, "or"))
        return n;
    Node *first;
    if (is_op(&p->tok, "*")) {
        next(p);
        first = node1(p, N_SPLAT, parse_arg(p));
        Node *a = node(p, N_ARRAY);
        push(a, first);
        n->a = a;
        return n;
    }
    first = parse_arg(p);
    if (is_op(&p->tok, ",")) {
        Node *a = node(p, N_ARRAY);
        push(a, first);
        while (accept_op(p, ",")) {
            skip_nl(p);
            push(a, parse_arg(p));
        }
        n->a = a;
    } else n->a = first;
    return n;
}

static Node *parse_primary(P *p) {
    Tok *t = &p->tok;
    Node *n;
    switch (t->t) {
    case TK_INT:
        n = node(p, N_INT);
        n->lit = t->lit;
        n->flags = t->spc || true ? (int)(INTEGER_P(t->lit) && RTEST(int_cmp(t->lit, INT2FIX(0))) &&
                                         FIX2LONG(int_cmp(t->lit, INT2FIX(0))) < 0)
                                  : 0;
        next(p);
        return n;
    case TK_FLOAT:
        n = node(p, N_FLOAT);
        n->lit = flo_new(t->fval);
        n->flags = t->fval < 0;
        next(p);
        return n;
    case TK_STR: {
        n = t->node;
        next(p);
        // "a" "b" concatenation
        while (p->tok.t == TK_STR && p->tok.spc) {
            Node *m = p->tok.node;
            Node *d = node(p, N_DSTR);
            if (n->type == N_DSTR) d = n;
            else push(d, n);
            if (m->type == N_DSTR)
                for (int i = 0; i < m->n; i++) push(d, m->list[i]);
            else push(d, m);
            n = d;
            next(p);
        }
        return n;
    }
    case TK_XSTR:
        n = node(p, N_XSTR);
        n->a = t->node;
        next(p);
        return n;
    case TK_SYM:
        n = node(p, N_SYM);
        n->id = t->id;
        next(p);
        return n;
    case TK_DSYM:
    case TK_REGEX:
        n = t->node;
        n->line = t->line;
        next(p);
        return n;
    case TK_WORDS: {
        n = t->node;
        if (n->flags == 1) {
            for (int i = 0; i < n->n; i++) {
                Node *s = n->list[i];
                Node *y = node(p, N_SYM);
                y->id = intern2(RSTR(s->lit)->ptr, RSTR(s->lit)->len);
                n->list[i] = y;
            }
        }
        n->flags = 0;
        next(p);
        return n;
    }
    case TK_IDENT:
    case TK_FID:
        return ident_ref(p, t);
    case TK_CONST: {
        ID id = t->id;
        int line = t->line;
        Tok *nx = peek(p);
        if ((is_op(nx, "(") && !nx->spc) || (nx->t == TK_STR && nx->spc && false)) {
            next(p);
            return parse_call_rest(p, 0, id, NF_FCALL, line);
        }
        next(p);
        // `Integer "3"`-style command calls with a constant name
        if (p->tok.spc && (p->tok.t == TK_STR || p->tok.t == TK_INT) && p->no_do >= 0 && false) {
            return parse_call_rest(p, 0, id, NF_FCALL, line);
        }
        n = node(p, N_CONST);
        n->id = id;
        n->line = line;
        return n;
    }
    case TK_IVAR:
        n = node(p, N_IVAR);
        n->id = t->id;
        next(p);
        return n;
    case TK_CVAR:
        n = node(p, N_CVAR);
        n->id = t->id;
        next(p);
        return n;
    case TK_GVAR:
        n = node(p, N_GVAR);
        n->id = t->id;
        next(p);
        return n;
    case TK_NTHREF:
        n = node(p, N_NTHREF);
        n->ival = t->ival;
        next(p);
        return n;
    case TK_LABEL:
        perr(p, "syntax error, unexpected label '%s:'", id_name(t->id));
    case TK_OP:
        if (is_op(t, "(")) {
            int line = t->line;
            next(p);
            int snd = p->no_do;
            p->no_do = 0;
            skip_nl(p);
            if (is_op(&p->tok, ")")) {
                next(p);
                p->no_do = snd;
                n = node(p, N_NIL);
                return n;
            }
            n = parse_stmts(p, 0);
            skip_nl(p);
            expect_op(p, ")");
            p->no_do = snd;
            if (n->type == N_BLOCK && n->n == 1) n = n->list[0];
            n->line = line;
            return n;
        }
        if (is_op(t, "[")) return parse_array_lit(p);
        if (is_op(t, "{")) return parse_hash_lit(p);
        if (is_op(t, "->")) return parse_lambda(p);
        if (is_op(t, "::")) {
            next(p);
            if (p->tok.t != TK_CONST) perr(p, "syntax error after '::'");
            n = node(p, N_CONST);
            n->id = p->tok.id;
            n->flags = NF_TOP;
            next(p);
            return n;
        }
        if (is_op(t, "..") || is_op(t, "...")) {
            // beginless range
            bool excl = is_op(t, "...");
            next(p);
            n = node(p, N_RANGE);
            n->a = node(p, N_NIL);
            n->b = parse_binop(p, 0);
            n->flags = excl ? NF_EXCL : 0;
            return n;
        }
        if (is_op(t, "-") ) {
            next(p);
            return call_node(p, parse_unary(p), "-@", 0);
        }
        if (is_op(t, "!")) {
            next(p);
            return node1(p, N_NOT, parse_unary(p));
        }
        if (is_op(t, "*") || is_op(t, "&")) perr(p, "syntax error, unexpected '%s'", t->op);
        perr(p, "syntax error, unexpected %s", tok_desc(t));
    case TK_KW: {
        const char *k = id_name(t->id);
        int line = t->line;
        if (!strcmp(k, "nil")) { next(p); return node(p, N_NIL); }
        if (!strcmp(k, "true")) { next(p); return node(p, N_TRUE); }
        if (!strcmp(k, "false")) { next(p); return node(p, N_FALSE); }
        if (!strcmp(k, "self")) { next(p); return node(p, N_SELF); }
        if (!strcmp(k, "__FILE__")) {
            next(p);
            return str_node(p, p->file, strlen(p->file));
        }
        if (!strcmp(k, "__LINE__")) {
            next(p);
            n = node(p, N_INT);
            n->lit = INT2FIX(line);
            return n;
        }
        if (!strcmp(k, "__ENCODING__")) {
            next(p);
            return str_node(p, "UTF-8", 5);
        }
        if (!strcmp(k, "if")) return parse_if(p, false);
        if (!strcmp(k, "unless")) return parse_if(p, true);
        if (!strcmp(k, "while") || !strcmp(k, "until")) {
            next(p);
            n = node(p, N_WHILE);
            n->line = line;
            n->flags = !strcmp(k, "until") ? NF_UNTIL : 0;
            int snd = p->no_do;
            p->no_do = 1;
            n->a = parse_expr(p);
            p->no_do = 0;
            skip_nl(p);
            accept_kw(p, "do");
            n->b = parse_stmts(p, 0);
            expect_kw(p, "end");
            p->no_do = snd;
            return n;
        }
        if (!strcmp(k, "case")) return parse_case(p);
        if (!strcmp(k, "for")) {
            next(p);
            n = node(p, N_FOR);
            n->line = line;
            // the loop variables are declared in the enclosing scope
            Node *vars = node(p, N_MLHS);
            for (;;) {
                if (p->tok.t != TK_IDENT && p->tok.t != TK_IVAR && p->tok.t != TK_GVAR)
                    perr(p, "syntax error in for");
                Node *v = parse_mlhs_item(p);
                push(vars, v);
                if (!accept_op(p, ",")) break;
            }
            expect_kw(p, "in");
            int snd = p->no_do;
            p->no_do = 1;
            n->b = parse_expr(p);
            p->no_do = 0;
            skip_nl(p);
            accept_kw(p, "do");
            Node *it = node(p, N_ITER);
            it->flags = NF_FOR;
            scope_push(p, S_FOR);
            Node *params = node(p, N_BLOCK);
            Node *pa = node(p, N_PARAM);
            pa->id = intern("(for)");
            pa->ival = P_REQ;
            pa->idx = scope_add(p->sc, pa->id);
            push(params, pa);
            p->sc->params = params;
            it->c = params;
            it->b = parse_stmts(p, 0);
            expect_kw(p, "end");
            it->scope = scope_pop(p);
            p->no_do = snd;
            n->a = vars->n == 1 ? vars->list[0] : vars;
            n->c = it;
            return n;
        }
        if (!strcmp(k, "begin")) {
            next(p);
            Node *body = parse_stmts(p, 0);
            Node *b = parse_begin_tail(p, body);
            b->line = line;
            b->flags = 1; // explicit begin (for do-while)
            expect_kw(p, "end");
            return b;
        }
        if (!strcmp(k, "def")) return parse_def(p);
        if (!strcmp(k, "class")) {
            next(p);
            if (accept_op(p, "<<")) {
                n = node(p, N_SCLASS);
                n->line = line;
                n->a = parse_expr(p);
                scope_push(p, S_CLASS);
                n->c = parse_stmts(p, 0);
                n->scope = scope_pop(p);
                expect_kw(p, "end");
                return n;
            }
            n = node(p, N_CLASS);
            n->line = line;
            n->a = parse_cpath(p);
            if (accept_op(p, "<")) n->b = parse_expr(p);
            scope_push(p, S_CLASS);
            n->c = parse_body_with_rescue(p);
            n->scope = scope_pop(p);
            expect_kw(p, "end");
            return n;
        }
        if (!strcmp(k, "module")) {
            next(p);
            n = node(p, N_MODULE);
            n->line = line;
            n->a = parse_cpath(p);
            scope_push(p, S_CLASS);
            n->c = parse_stmts(p, 0);
            n->scope = scope_pop(p);
            expect_kw(p, "end");
            return n;
        }
        if (!strcmp(k, "return")) {
            next(p);
            return parse_args_noparen(p, N_RETURN);
        }
        if (!strcmp(k, "break")) {
            next(p);
            return parse_args_noparen(p, N_BREAK);
        }
        if (!strcmp(k, "next")) {
            next(p);
            return parse_args_noparen(p, N_NEXT);
        }
        if (!strcmp(k, "redo")) {
            next(p);
            return node(p, N_REDO);
        }
        if (!strcmp(k, "retry")) {
            next(p);
            return node(p, N_RETRY);
        }
        if (!strcmp(k, "yield")) {
            next(p);
            n = parse_args_noparen(p, N_YIELD);
            n->line = line;
            return n;
        }
        if (!strcmp(k, "super")) {
            next(p);
            n = node(p, N_SUPER);
            n->line = line;
            if (is_op(&p->tok, "(") && !p->tok.spc) {
                next(p);
                parse_call_args(p, n, true);
            } else if (can_start_arg(p)) {
                parse_call_args(p, n, false);
            } else n->flags = NF_ZSUPER;
            maybe_block(p, n);
            return n;
        }
        if (!strcmp(k, "defined?")) return parse_unary(p);
        if (!strcmp(k, "not")) {
            next(p);
            return node1(p, N_NOT, parse_expr(p));
        }
        if (!strcmp(k, "alias")) {
            next(p);
            n = node(p, N_ALIAS);
            p->lx.prev_dot = true;
            for (int i = 0; i < 2; i++) {
                ID id;
                if (p->tok.t == TK_SYM || p->tok.t == TK_IDENT || p->tok.t == TK_FID || p->tok.t == TK_CONST ||
                    p->tok.t == TK_GVAR || p->tok.t == TK_KW)
                    id = p->tok.id;
                else if (p->tok.t == TK_OP) id = intern(p->tok.op);
                else perr(p, "syntax error in alias");
                if (i == 0) n->id = id;
                else n->ival = id;
                p->lx.prev_dot = true;
                next(p);
            }
            return n;
        }
        if (!strcmp(k, "undef")) {
            next(p);
            n = node(p, N_UNDEF);
            for (;;) {
                Node *s = node(p, N_SYM);
                s->id = p->tok.id;
                push(n, s);
                next(p);
                if (!accept_op(p, ",")) break;
            }
            return n;
        }
        if (!strcmp(k, "BEGIN") || !strcmp(k, "END")) {
            next(p);
            expect_op(p, "{");
            Node *body = parse_stmts(p, 0);
            expect_op(p, "}");
            if (!strcmp(k, "BEGIN")) return body;
            // END { } runs at exit
            Node *call = node(p, N_CALL);
            call->id = intern("at_exit");
            call->flags = NF_FCALL;
            Node *it = node(p, N_ITER);
            it->b = body;
            it->c = node(p, N_BLOCK);
            scope_push(p, S_BLOCK);
            it->scope = scope_pop(p);
            call->b = it;
            return call;
        }
        if (!strcmp(k, "then") || !strcmp(k, "do"))
            perr(p, "syntax error, unexpected '%s'", k);
        perr(p, "syntax error, unexpected '%s'", k);
    }
    case TK_NL:
        perr(p, "syntax error, unexpected end of line");
    case TK_EOF:
        perr(p, "syntax error, unexpected end-of-input");
    }
    perr(p, "syntax error");
}

// multiple assignment: a, b = ... ; a, (b, c) = ... ; *a, b = ...
static Node *parse_mlhs_item(P *p) {
    if (is_op(&p->tok, "(")) {
        next(p);
        Node *m = node(p, N_MLHS);
        for (;;) {
            push(m, parse_mlhs_item(p));
            if (!accept_op(p, ",")) break;
        }
        expect_op(p, ")");
        return m;
    }
    if (is_op(&p->tok, "*")) {
        next(p);
        Node *s = node(p, N_SPLAT);
        if (!is_op(&p->tok, ",") && !is_op(&p->tok, "=") && !is_op(&p->tok, ")")) s->a = parse_mlhs_item(p);
        return s;
    }
    Node *e = parse_postfix(p, parse_primary(p));
    if (!is_assignable(e)) perr(p, "syntax error, can't assign to this");
    return to_target(p, e);
}

static Node *parse_masgn(P *p, Node *first) {
    Node *m = node(p, N_MASGN);
    m->line = first ? first->line : p->tok.line;
    Node *lhs = node(p, N_MLHS);
    if (first) push(lhs, first->type == N_SPLAT ? first : to_target(p, first));
    while (accept_op(p, ",")) {
        if (is_op(&p->tok, "=")) break; // a, = list
        push(lhs, parse_mlhs_item(p));
    }
    m->a = lhs;
    expect_op(p, "=");
    skip_nl(p);
    // the right side: one value or a list
    Node *first_r;
    if (is_op(&p->tok, "*")) {
        next(p);
        first_r = node1(p, N_SPLAT, parse_arg(p));
    } else first_r = parse_rhs(p);
    if (is_op(&p->tok, ",") || first_r->type == N_SPLAT) {
        Node *a = node(p, N_ARRAY);
        push(a, first_r);
        while (accept_op(p, ",")) {
            skip_nl(p);
            if (is_op(&p->tok, "*")) {
                next(p);
                push(a, node1(p, N_SPLAT, parse_arg(p)));
            } else push(a, parse_arg(p));
        }
        m->b = a;
    } else {
        m->b = first_r;
        m->flags = 1; // a single value: splatted with to_ary
    }
    return m;
}

static Node *parse_expr(P *p) {
    // not / and / or
    Node *a;
    if (is_kw(&p->tok, "not")) {
        next(p);
        a = node1(p, N_NOT, parse_expr(p));
    } else if (is_op(&p->tok, "*") && p->tok.argst) {
        // *a, b = ...
        next(p);
        Node *s = node(p, N_SPLAT);
        s->a = parse_mlhs_item(p);
        a = parse_masgn(p, s);
    } else if (is_op(&p->tok, "(") && false) {
        a = 0;
    } else {
        a = parse_arg(p);
        if ((is_op(&p->tok, "=>") || is_kw(&p->tok, "in")) && p->no_do == 0) {
            // one-line pattern matching: expr => pattern, expr in pattern
            bool test = is_kw(&p->tok, "in");
            int line = p->tok.line;
            next(p);
            Node *c = node(p, N_CASE_IN);
            c->line = line;
            c->a = a;
            Node *w = node(p, N_IN);
            w->a = parse_top_pattern(p);
            if (test) {
                w->b = node(p, N_TRUE);
                c->c = node(p, N_FALSE);
            } else w->b = node(p, N_NIL);
            push(c, w);
            a = c;
        }
        if (is_op(&p->tok, ",") && is_assignable(a) && p->no_do == 0) a = parse_masgn(p, a);
        else if (is_op(&p->tok, ",") && is_assignable(a) && p->no_do > 0 && false) a = parse_masgn(p, a);
    }
    for (;;) {
        if (is_kw(&p->tok, "and")) {
            next(p);
            skip_nl(p);
            Node *n = node(p, N_AND);
            n->a = a;
            n->b = is_kw(&p->tok, "not") ? (next(p), node1(p, N_NOT, parse_arg(p))) : parse_arg(p);
            a = n;
        } else if (is_kw(&p->tok, "or")) {
            next(p);
            skip_nl(p);
            Node *n = node(p, N_OR);
            n->a = a;
            n->b = is_kw(&p->tok, "not") ? (next(p), node1(p, N_NOT, parse_arg(p))) : parse_arg(p);
            a = n;
        } else return a;
    }
}

static Node *parse_stmt(P *p) {
    Node *n = parse_expr(p);
    for (;;) {
        Tok *t = &p->tok;
        if (t->t != TK_KW) return n;
        const char *k = id_name(t->id);
        int line = t->line;
        if (!strcmp(k, "if") || !strcmp(k, "unless")) {
            next(p);
            Node *c = parse_expr(p);
            Node *i = node(p, N_IF);
            i->line = line;
            i->a = !strcmp(k, "unless") ? node1(p, N_NOT, c) : c;
            i->b = n;
            n = i;
        } else if (!strcmp(k, "while") || !strcmp(k, "until")) {
            next(p);
            Node *c = parse_expr(p);
            Node *w = node(p, N_WHILE);
            w->line = line;
            w->a = c;
            w->b = n;
            w->flags = (!strcmp(k, "until") ? NF_UNTIL : 0) | (n->type == N_BEGIN && n->flags == 1 ? NF_DOWHILE : 0);
            n = w;
        } else if (!strcmp(k, "rescue")) {
            next(p);
            Node *r = node(p, N_RESBODY);
            r->b = parse_expr(p);
            Node *b = node(p, N_BEGIN);
            b->a = n;
            push(b, r);
            n = b;
        } else return n;
    }
}

static bool at_terminator(P *p) {
    Tok *t = &p->tok;
    if (t->t == TK_EOF) return true;
    if (t->t == TK_OP && (is_op(t, "}") || is_op(t, ")") || is_op(t, "]"))) return true;
    if (t->t == TK_KW) {
        const char *k = id_name(t->id);
        return !strcmp(k, "end") || !strcmp(k, "else") || !strcmp(k, "elsif") || !strcmp(k, "when") ||
               !strcmp(k, "rescue") || !strcmp(k, "ensure") || !strcmp(k, "in") || !strcmp(k, "then");
    }
    return false;
}

static Node *parse_stmts(P *p, int term) {
    (void)term;
    Node *b = node(p, N_BLOCK);
    for (;;) {
        skip_terms(p);
        if (at_terminator(p)) break;
        Node *s = parse_stmt(p);
        push(b, s);
        if (p->tok.t == TK_NL) continue;
        if (at_terminator(p)) break;
        perr(p, "syntax error, unexpected %s, expecting end-of-input", tok_desc(&p->tok));
    }
    return b;
}

Node *parse_program(const char *src, long len, const char *file, int line, Scope **top, char *err, int errlen) {
    if (!nkw)
        for (; kwlist[nkw]; nkw++) kw_ids[nkw] = K(kwlist[nkw]);
    P *p = xcalloc(1, sizeof *p);
    p->lx.s = src;
    p->lx.n = len;
    p->lx.line = line;
    p->file = file;
    p->err = err;
    p->errlen = errlen;
    if (len >= 2 && src[0] == '#' && src[1] == '!') {
        // the #! line is a comment
    }
    if (setjmp(p->jb)) {
        free(p);
        return 0;
    }
    if (*top) p->sc = *top;
    else scope_push(p, S_TOP);
    next(p);
    Node *n = parse_stmts(p, 0);
    if (p->tok.t != TK_EOF) perr(p, "syntax error, unexpected %s, expecting end-of-input", tok_desc(&p->tok));
    *top = p->sc;
    free(p);
    return n;
}
