// The lexer and the parser: Python source to a syntax tree (ast.h).
//
// The lexer turns the whole source into tokens first, with INDENT and DEDENT
// tokens for indentation, and the parser is recursive descent over them.
// A syntax error longjmps back to parse_source, which returns NULL with a
// SyntaxError in *err.
#include <ctype.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ast.h"

// --- an arena for the tree: freed in one go after compiling ---

typedef struct Chunk { struct Chunk *next; size_t used, size; char data[]; } Chunk;
static Chunk *arena;

void *arena_alloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!arena || arena->used + n > arena->size) {
        size_t size = n > 65536 ? n : 65536;
        Chunk *c = xmalloc(sizeof(Chunk) + size);
        c->next = arena;
        c->used = 0;
        c->size = size;
        arena = c;
    }
    void *p = arena->data + arena->used;
    arena->used += n;
    memset(p, 0, n);
    return p;
}

void arena_free_all(void) {
    while (arena) {
        Chunk *n = arena->next;
        free(arena);
        arena = n;
    }
}

void nl_push(NodeList *l, Node *n) {
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 4;
        Node **xs = arena_alloc(cap * sizeof(Node *));
        if (l->n) memcpy(xs, l->xs, l->n * sizeof(Node *));
        l->xs = xs;
        l->cap = cap;
    }
    l->xs[l->n++] = n;
}

// --- tokens ---

enum { T_NAME, T_NUMBER, T_STRING, T_OP, T_NEWLINE, T_INDENT, T_DEDENT, T_EOF };

typedef struct {
    int kind, line, col;
    Obj *v;                 // name (interned str), number, or string value
    const char *op;         // operator (a static string)
    int fstr, bytes, raw;   // a string's prefix
    const char *text;       // an f-string's body, unprocessed
    int textlen;
} Tok;

typedef struct {
    const char *src, *p, *filename;
    int line;
    Tok *toks;
    int ntoks, cap, pos;
    jmp_buf jb;
    Obj *err;
    int fdepth;             // nested f-string parses
    const char *linestart;
} P;

static P *cur;

__attribute__((noreturn)) static void synerr_at(Type *t, int line, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    Obj *e = new_exception(t, new_strz(msg));
    if (e) {
        Obj *inst = e;
        dict_set_str(((InstanceObj *)inst)->dict, "lineno", new_int(line));
        dict_set_str(((InstanceObj *)inst)->dict, "filename", new_strz(cur->filename));
        dict_set_str(((InstanceObj *)inst)->dict, "msg", new_strz(msg));
        // the line's text
        const char *s = cur->src;
        for (int l = 1; l < line && *s; s++)
            if (*s == '\n') l++;
        const char *e2 = strchr(s, '\n');
        dict_set_str(((InstanceObj *)inst)->dict, "text",
                     new_str(s, e2 ? e2 - s : (int64_t)strlen(s)));
    }
    cur->err = e;
    longjmp(cur->jb, 1);
}
#define synerr(...) synerr_at(SyntaxError, cur->line, __VA_ARGS__)

static Tok *addtok(P *p, int kind) {
    if (p->ntoks == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 256;
        p->toks = xrealloc(p->toks, p->cap * sizeof(Tok));
    }
    Tok *t = &p->toks[p->ntoks++];
    memset(t, 0, sizeof *t);
    t->kind = kind;
    t->line = p->line;
    return t;
}

static const char *ops3[] = {"**=", "//=", ">>=", "<<=", "...", NULL};
static const char *ops2[] = {"**", "//", "<<", ">>", "<=", ">=", "==", "!=", "+=", "-=", "*=", "/=",
                             "%=", "&=", "|=", "^=", "@=", "->", ":=", NULL};
static const char *ops1 = "+-*/%@&|^~<>()[]{},:.;=";
static const char *op1s[] = {"+", "-", "*", "/", "%", "@", "&", "|", "^", "~", "<", ">", "(", ")",
                             "[", "]", "{", "}", ",", ":", ".", ";", "="};

static int is_id_start(int c) { return isalpha(c) || c == '_' || c >= 0x80; }
static int is_id(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

// a string literal's escapes, into a str or bytes
static Obj *unescape(const char *s, int64_t n, int raw, int bytes, int line) {
    Buf b = {0};
    for (int64_t i = 0; i < n; i++) {
        char c = s[i];
        if (c != '\\' || raw) {
            if (c == '\\' && raw && i + 1 < n) {  // a raw string keeps the backslash and the quote
                buf_addc(&b, c);
                buf_addc(&b, s[++i]);
                continue;
            }
            if (bytes && (unsigned char)c >= 0x80) {
                buf_free(&b);
                synerr_at(SyntaxError, line, "bytes can only contain ASCII literal characters");
            }
            buf_addc(&b, c);
            continue;
        }
        if (++i >= n) break;
        c = s[i];
        switch (c) {
        case '\n': break;
        case 'n': buf_addc(&b, '\n'); break;
        case 't': buf_addc(&b, '\t'); break;
        case 'r': buf_addc(&b, '\r'); break;
        case 'a': buf_addc(&b, '\a'); break;
        case 'b': buf_addc(&b, '\b'); break;
        case 'f': buf_addc(&b, '\f'); break;
        case 'v': buf_addc(&b, '\v'); break;
        case '\\': buf_addc(&b, '\\'); break;
        case '\'': buf_addc(&b, '\''); break;
        case '"': buf_addc(&b, '"'); break;
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            int v = 0, k = 0;
            while (k < 3 && i < n && s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i++] - '0'), k++;
            i--;
            if (bytes) buf_addc(&b, (char)v);
            else {
                char u[4];
                int un;
                utf8_encode(v, u, &un);
                buf_add(&b, u, un);
            }
            break;
        }
        case 'x': case 'u': case 'U': {
            int digits = c == 'x' ? 2 : c == 'u' ? 4 : 8;
            if (bytes && c != 'x') {
                buf_addc(&b, '\\');
                buf_addc(&b, c);
                break;
            }
            uint32_t v = 0;
            for (int k = 0; k < digits; k++) {
                i++;
                if (i >= n || !isxdigit((unsigned char)s[i])) {
                    buf_free(&b);
                    synerr_at(SyntaxError, line, "(unicode error) truncated \\%cXX escape", c);
                }
                v = v * 16 + (isdigit((unsigned char)s[i]) ? s[i] - '0' : (tolower(s[i]) - 'a' + 10));
            }
            if (bytes) buf_addc(&b, (char)v);
            else {
                char u[4];
                int un;
                utf8_encode(v, u, &un);
                buf_add(&b, u, un);
            }
            break;
        }
        case 'N': {
            // \N{NAME}: only a few names are known
            const char *e = memchr(s + i, '}', n - i);
            if (!e || s[i + 1] != '{') synerr_at(SyntaxError, line, "malformed \\N character escape");
            int len = (int)(e - (s + i + 2));
            static const struct { const char *name; uint32_t c; } names[] = {
                {"BULLET", 0x2022}, {"EM DASH", 0x2014}, {"EN DASH", 0x2013}, {"DEGREE SIGN", 0xb0},
                {"COPYRIGHT SIGN", 0xa9}, {"NO-BREAK SPACE", 0xa0}, {"GREEK SMALL LETTER PI", 0x3c0},
                {"BLACK STAR", 0x2605}, {"CHECK MARK", 0x2713}, {"SNOWMAN", 0x2603},
                {"HORIZONTAL ELLIPSIS", 0x2026}, {"SPACE", 0x20}, {"LATIN SMALL LETTER A", 'a'},
            };
            uint32_t v = 0;
            for (size_t k = 0; k < sizeof names / sizeof *names; k++)
                if ((int)strlen(names[k].name) == len && !strncasecmp(names[k].name, s + i + 2, len))
                    v = names[k].c;
            if (!v) synerr_at(SyntaxError, line, "(unicode error) unknown Unicode character name");
            char u[4];
            int un;
            utf8_encode(v, u, &un);
            buf_add(&b, u, un);
            i = e - s;
            break;
        }
        default:
            buf_addc(&b, '\\');
            buf_addc(&b, c);
        }
    }
    Obj *r = bytes ? new_bytes(b.s ? b.s : "", b.len) : new_str(b.s ? b.s : "", b.len);
    buf_free(&b);
    return r;
}

static Obj *lex_number(P *p, Tok *t) {
    const char *s = p->p;
    char buf[512];
    int n = 0, isfloat = 0;
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X' || s[1] == 'o' || s[1] == 'O' || s[1] == 'b' || s[1] == 'B')) {
        base = tolower(s[1]) == 'x' ? 16 : tolower(s[1]) == 'o' ? 8 : 2;
        s += 2;
        while (isalnum((unsigned char)*s) || *s == '_') {
            if (*s != '_') {
                if (n >= (int)sizeof buf - 1) synerr("number too long");
                buf[n++] = *s;
            }
            s++;
        }
    } else {
        while (isdigit((unsigned char)*s) || *s == '_') {
            if (*s != '_' && n < (int)sizeof buf - 1) buf[n++] = *s;
            s++;
        }
        if (*s == '.' && !(s[1] == '.' && s[2] == '.')) {
            isfloat = 1;
            buf[n++] = *s++;
            while (isdigit((unsigned char)*s) || *s == '_') {
                if (*s != '_' && n < (int)sizeof buf - 1) buf[n++] = *s;
                s++;
            }
        }
        if ((*s == 'e' || *s == 'E') && (isdigit((unsigned char)s[1]) ||
                                         ((s[1] == '+' || s[1] == '-') && isdigit((unsigned char)s[2])))) {
            isfloat = 1;
            buf[n++] = *s++;
            if (*s == '+' || *s == '-') buf[n++] = *s++;
            while (isdigit((unsigned char)*s) || *s == '_') {
                if (*s != '_' && n < (int)sizeof buf - 1) buf[n++] = *s;
                s++;
            }
        }
        if (*s == 'j' || *s == 'J') synerr("complex numbers are not supported by exs Python");
    }
    buf[n] = 0;
    if (is_id((unsigned char)*s)) synerr("invalid decimal literal");
    p->p = s;
    (void)t;
    if (isfloat) {
        int ok;
        double d = parse_double(buf, &ok);
        return new_float(d);
    }
    if (base == 10 && n > 1 && buf[0] == '0') {
        for (int i = 0; i < n; i++)
            if (buf[i] != '0')
                synerr("leading zeros in decimal integer literals are not permitted; use an 0o prefix for octal integers");
    }
    Obj *v = int_parse(buf, n, base);
    if (!v) {
        clear_exc();
        synerr("invalid %s literal", base == 16 ? "hexadecimal" : base == 8 ? "octal" : base == 2 ? "binary" : "decimal");
    }
    return v;
}

static void lex(P *p) {
    int indents[128], nind = 1;
    indents[0] = 0;
    int depth = 0;          // open brackets
    int atline = 1;
    char brackets[256];
    p->p = p->src;
    p->line = 1;
    while (1) {
        if (atline && depth == 0) {
            // measure the indentation of a line that has something on it
            int col = 0;
            const char *s = p->p;
            while (*s == ' ' || *s == '\t' || *s == '\f') {
                if (*s == '\t') col = (col / 8 + 1) * 8;
                else if (*s == ' ') col++;
                s++;
            }
            if (*s == '#' || *s == '\n' || *s == '\r' || *s == '\\' ) {
                if (*s == '\\' && (s[1] == '\n' || (s[1] == '\r' && s[2] == '\n'))) {
                    // a line continued: not a blank line
                } else {
                    while (*s && *s != '\n') s++;
                    if (*s == '\n') {
                        s++;
                        p->line++;
                    }
                    p->p = s;
                    continue;
                }
            }
            if (!*s) {
                p->p = s;
                break;
            }
            p->p = s;
            atline = 0;
            if (col > indents[nind - 1]) {
                if (nind == 128) synerr("too many levels of indentation");
                indents[nind++] = col;
                addtok(p, T_INDENT);
            } else {
                while (col < indents[nind - 1]) {
                    nind--;
                    addtok(p, T_DEDENT);
                }
                if (col != indents[nind - 1])
                    synerr_at(IndentationError, p->line, "unindent does not match any outer indentation level");
            }
        }
        const char *s = p->p;
        unsigned char c = *s;
        if (!c) break;
        if (c == ' ' || c == '\t' || c == '\f' || c == '\r') {
            p->p++;
            continue;
        }
        if (c == '#') {
            while (*p->p && *p->p != '\n') p->p++;
            continue;
        }
        if (c == '\\') {
            if (s[1] == '\n') {
                p->p += 2;
                p->line++;
                continue;
            }
            if (s[1] == '\r' && s[2] == '\n') {
                p->p += 3;
                p->line++;
                continue;
            }
            synerr("unexpected character after line continuation character");
        }
        if (c == '\n') {
            if (depth == 0 && p->ntoks && p->toks[p->ntoks - 1].kind != T_NEWLINE)
                addtok(p, T_NEWLINE);
            p->p++;
            p->line++;
            atline = depth == 0;
            continue;
        }
        // string prefixes
        int is_string = 0, raw = 0, bytes = 0, fstr = 0;
        const char *q = s;
        if (c == '"' || c == '\'') is_string = 1;
        else if (is_id_start(c)) {
            int k = 0;
            while (k < 3 && strchr("rRbBfFuU", q[k]) && q[k]) k++;
            if (k && k <= 2 && (q[k] == '"' || q[k] == '\'')) {
                for (int j = 0; j < k; j++) {
                    char pc = tolower(q[j]);
                    if (pc == 'r') raw = 1;
                    else if (pc == 'b') bytes = 1;
                    else if (pc == 'f') fstr = 1;
                }
                if (!(bytes && fstr)) {
                    is_string = 1;
                    q += k;
                }
            }
        }
        if (is_string) {
            char quote = *q;
            int triple = q[1] == quote && q[2] == quote;
            const char *start = q + (triple ? 3 : 1), *e = start;
            int line0 = p->line;
            while (1) {
                if (!*e) synerr_at(SyntaxError, line0, triple ? "unterminated triple-quoted string literal (detected at line %d)"
                                                               : "unterminated string literal (detected at line %d)", p->line);
                if (*e == '\\' && e[1]) {
                    if (e[1] == '\n') p->line++;
                    e += 2;
                    continue;
                }
                if (*e == '\n') {
                    if (!triple) synerr_at(SyntaxError, line0, "unterminated string literal (detected at line %d)", line0);
                    p->line++;
                }
                if (*e == quote && (!triple || (e[1] == quote && e[2] == quote))) break;
                e++;
            }
            Tok *t = addtok(p, T_STRING);
            t->line = line0;
            t->raw = raw;
            t->bytes = bytes;
            t->fstr = fstr;
            if (fstr) {
                t->text = start;
                t->textlen = (int)(e - start);
            } else {
                t->v = unescape(start, e - start, raw, bytes, line0);
            }
            p->p = e + (triple ? 3 : 1);
            continue;
        }
        if (is_id_start(c)) {
            const char *e = s;
            while (is_id((unsigned char)*e)) e++;
            Tok *t = addtok(p, T_NAME);
            char tmp[256];
            int n = (int)(e - s);
            if (n > 255) synerr("name too long");
            memcpy(tmp, s, n);
            tmp[n] = 0;
            t->v = intern(tmp);
            p->p = e;
            continue;
        }
        if (isdigit(c) || (c == '.' && isdigit((unsigned char)s[1]))) {
            Tok *t = addtok(p, T_NUMBER);
            t->v = lex_number(p, t);
            continue;
        }
        const char *op = NULL;
        for (int i = 0; ops3[i]; i++)
            if (!strncmp(s, ops3[i], 3)) op = ops3[i];
        if (!op)
            for (int i = 0; ops2[i]; i++)
                if (!strncmp(s, ops2[i], 2)) op = ops2[i];
        if (!op) {
            const char *f = strchr(ops1, c);
            if (f && c) op = op1s[f - ops1];
        }
        if (!op) {
            if (c == '!') synerr("invalid syntax");
            if (c == '$' || c == '?' || c == '`') synerr("invalid syntax");
            synerr("invalid character '%c' (U+%04X)", c, c);
        }
        Tok *t = addtok(p, T_OP);
        t->op = op;
        if (strchr("([{", op[0]) && !op[1]) {
            if (depth < 255) brackets[depth] = op[0];
            depth++;
        } else if (strchr(")]}", op[0]) && !op[1]) {
            if (depth == 0) synerr("unmatched '%c'", op[0]);
            char want = op[0] == ')' ? '(' : op[0] == ']' ? '[' : '{';
            if (depth <= 255 && brackets[depth - 1] != want)
                synerr("closing parenthesis '%c' does not match opening parenthesis '%c'", op[0], brackets[depth - 1]);
            depth--;
        }
        p->p += strlen(op);
    }
    if (depth) synerr("'%c' was never closed", brackets[depth - 1 < 255 ? depth - 1 : 0]);
    if (p->ntoks && p->toks[p->ntoks - 1].kind != T_NEWLINE && p->toks[p->ntoks - 1].kind != T_DEDENT)
        addtok(p, T_NEWLINE);
    while (nind > 1) {
        nind--;
        addtok(p, T_DEDENT);
    }
    addtok(p, T_EOF);
}

// --- the parser ---

static Tok *peek(void) { return &cur->toks[cur->pos]; }
static Tok *peekn(int n) {
    int i = cur->pos + n;
    return &cur->toks[i < cur->ntoks ? i : cur->ntoks - 1];
}
static Tok *advance(void) {
    Tok *t = &cur->toks[cur->pos];
    if (t->kind != T_EOF) cur->pos++;
    cur->line = t->line;
    return t;
}
static int is_op(const char *op) {
    Tok *t = peek();
    return t->kind == T_OP && !strcmp(t->op, op);
}
static int is_kw(const char *kw) {
    Tok *t = peek();
    return t->kind == T_NAME && !strcmp(S(t->v)->s, kw);
}
static int accept_op(const char *op) {
    if (is_op(op)) {
        advance();
        return 1;
    }
    return 0;
}
static int accept_kw(const char *kw) {
    if (is_kw(kw)) {
        advance();
        return 1;
    }
    return 0;
}

static void syntax_here(void) {
    Tok *t = peek();
    cur->line = t->line;
    if (t->kind == T_INDENT) synerr_at(IndentationError, t->line, "unexpected indent");
    if (t->kind == T_EOF) synerr("unexpected EOF while parsing");
    synerr("invalid syntax");
}
static void expect_op(const char *op) {
    if (!accept_op(op)) {
        Tok *t = peek();
        cur->line = t->line;
        if (!strcmp(op, ":")) synerr("expected ':'");
        if (!strcmp(op, ")") || !strcmp(op, "]") || !strcmp(op, "}")) syntax_here();
        synerr("invalid syntax");
    }
}
static void expect_kw(const char *kw) {
    if (!accept_kw(kw)) syntax_here();
}

static const char *keywords[] = {"False", "None", "True", "and", "as", "assert", "async", "await",
                                 "break", "class", "continue", "def", "del", "elif", "else", "except",
                                 "finally", "for", "from", "global", "if", "import", "in", "is",
                                 "lambda", "nonlocal", "not", "or", "pass", "raise", "return", "try",
                                 "while", "with", "yield", NULL};
static int is_keyword(Obj *name) {
    for (int i = 0; keywords[i]; i++)
        if (!strcmp(S(name)->s, keywords[i])) return 1;
    return 0;
}
static Obj *expect_name(void) {
    Tok *t = peek();
    if (t->kind != T_NAME || is_keyword(t->v)) syntax_here();
    advance();
    return t->v;
}

static Node *node(int kind, int line) {
    Node *n = arena_alloc(sizeof(Node));
    n->kind = kind;
    n->line = line;
    return n;
}

static Node *test(void);
static Node *test_nocond(void);
static Node *or_test(void);
static Node *star_expr_or(void);
static Node *bitor(void);
static NodeList block(void);
static Node *statement(void);
static Node *named_test(void);

static Node *make_const(Obj *v, int line) {
    Node *n = node(E_CONST, line);
    n->v = v;
    return n;
}

// --- f-strings ---

static Node *parse_sub_expr(const char *s, int len, int line);

static void fstring_parts(NodeList *parts, Buf *lit, const char *s, int n, int raw, int line);

// one {expression!conversion:spec}, s just past the '{'; returns the length used
static int fstring_field(NodeList *parts, Buf *lit, const char *s, int n, int raw, int line) {
    int i = 0, depth = 0;
    char q = 0;
    int expr_end = -1, debug = 0;
    for (; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == '\\') i++;
            else if (c == q) q = 0;
            continue;
        }
        if (c == '\'' || c == '"') q = c;
        else if (c == '(' || c == '[' || c == '{') depth++;
        else if ((c == ')' || c == ']' || c == '}') && depth) depth--;
        else if (depth == 0 && (c == '}' || c == ':' || (c == '!' && s[i + 1] != '='))) break;
        else if (depth == 0 && c == '=' && i + 1 < n && s[i + 1] != '=' && !(i > 0 && strchr("=!<>", s[i - 1]))) {
            int k = i + 1;
            while (k < n && isspace((unsigned char)s[k])) k++;
            if (k < n && (s[k] == '}' || s[k] == '!' || s[k] == ':')) {
                debug = 1;
                expr_end = i;
                i = k;
                break;
            }
        }
    }
    if (i >= n) synerr_at(SyntaxError, line, "f-string: expecting '}'");
    if (expr_end < 0) expr_end = i;
    int e0 = 0;
    while (e0 < expr_end && isspace((unsigned char)s[e0])) e0++;
    if (e0 == expr_end) synerr_at(SyntaxError, line, "f-string: valid expression required before '}'");
    Node *e = parse_sub_expr(s, expr_end, line);
    int conv = 0;
    if (debug) {
        buf_add(lit, s, i);   // the text, the '=' and the spaces around it appear as written
    }
    if (s[i] == '!') {
        conv = s[i + 1];
        if (conv != 'r' && conv != 's' && conv != 'a')
            synerr_at(SyntaxError, line, "f-string: invalid conversion character: expected 's', 'r', or 'a'");
        i += 2;
    }
    Node *spec = NULL;
    if (s[i] == ':') {
        i++;
        int j = i, d = 0;
        for (; j < n; j++) {
            if (s[j] == '{') d++;
            else if (s[j] == '}') {
                if (!d) break;
                d--;
            }
        }
        if (j >= n) synerr_at(SyntaxError, line, "f-string: expecting '}'");
        spec = node(E_JOINEDSTR, line);
        Buf sl = {0};
        fstring_parts(&spec->list, &sl, s + i, j - i, raw, line);
        if (sl.len) nl_push(&spec->list, make_const(new_str(sl.s, sl.len), line));
        buf_free(&sl);
        i = j;
    }
    if (s[i] != '}') synerr_at(SyntaxError, line, "f-string: expecting '}'");
    if (debug && !conv && !spec) conv = 'r';
    if (lit->len) {
        nl_push(parts, make_const(new_str(lit->s, lit->len), line));
        lit->len = 0;
    }
    Node *f = node(E_FORMATTED, line);
    f->a = e;
    f->op = conv;
    f->b = spec;
    nl_push(parts, f);
    return i + 1;
}

static void fstring_parts(NodeList *parts, Buf *lit, const char *s, int n, int raw, int line) {
    int i = 0;
    while (i < n) {
        // a run of literal text
        int j = i;
        while (j < n && s[j] != '{' && s[j] != '}') {
            if (s[j] == '\\' && !raw && j + 1 < n) j++;
            j++;
        }
        if (j > i) {
            Obj *t = unescape(s + i, j - i, raw, 0, line);
            buf_add(lit, S(t)->s, S(t)->len);
        }
        i = j;
        if (i >= n) break;
        if (s[i] == '{' && i + 1 < n && s[i + 1] == '{') {
            buf_addc(lit, '{');
            i += 2;
        } else if (s[i] == '}' && i + 1 < n && s[i + 1] == '}') {
            buf_addc(lit, '}');
            i += 2;
        } else if (s[i] == '}') {
            synerr_at(SyntaxError, line, "f-string: single '}' is not allowed");
        } else {
            i++;
            i += fstring_field(parts, lit, s + i, n - i, raw, line);
        }
    }
}

// adjacent string literals: one constant, or a joined f-string
static Node *strings(void) {
    int line = peek()->line;
    NodeList parts = {0};
    Buf lit = {0};
    int bytes = -1, any_f = 0;
    while (peek()->kind == T_STRING) {
        Tok *t = advance();
        if (bytes == -1) bytes = t->bytes;
        else if (bytes != t->bytes) synerr("cannot mix bytes and nonbytes literals");
        if (t->fstr) {
            any_f = 1;
            fstring_parts(&parts, &lit, t->text, t->textlen, t->raw, t->line);
        } else if (t->bytes) {
            buf_add(&lit, (char *)((BytesObj *)t->v)->s, ((BytesObj *)t->v)->len);
        } else {
            buf_add(&lit, S(t->v)->s, S(t->v)->len);
        }
    }
    if (bytes == 1) {
        Node *n = make_const(new_bytes(lit.s ? lit.s : "", lit.len), line);
        buf_free(&lit);
        return n;
    }
    if (!any_f) {
        Node *n = make_const(new_str(lit.s ? lit.s : "", lit.len), line);
        buf_free(&lit);
        return n;
    }
    if (lit.len) nl_push(&parts, make_const(new_str(lit.s, lit.len), line));
    buf_free(&lit);
    Node *n = node(E_JOINEDSTR, line);
    n->list = parts;
    return n;
}

// --- expressions ---

static Node *comprehension_tail(int kind, Node *elt, Node *val, int line);

static int starts_expr(void) {
    Tok *t = peek();
    if (t->kind == T_NAME) {
        const char *s = S(t->v)->s;
        if (!is_keyword(t->v)) return 1;
        return !strcmp(s, "None") || !strcmp(s, "True") || !strcmp(s, "False") || !strcmp(s, "not") ||
               !strcmp(s, "lambda") || !strcmp(s, "await") || !strcmp(s, "yield");
    }
    if (t->kind == T_NUMBER || t->kind == T_STRING) return 1;
    if (t->kind == T_OP)
        return (strchr("([{-+~*", t->op[0]) && strcmp(t->op, "**=") && strcmp(t->op, "*=") &&
                strcmp(t->op, "+=") && strcmp(t->op, "-=")) || !strcmp(t->op, "...");
    return 0;
}

static Node *yield_expr(void) {
    int line = peek()->line;
    expect_kw("yield");
    if (accept_kw("from")) {
        Node *n = node(E_YIELDFROM, line);
        n->a = test();
        return n;
    }
    Node *n = node(E_YIELD, line);
    if (starts_expr()) {
        Node *first = star_expr_or();
        if (is_op(",")) {
            Node *t = node(E_TUPLE, line);
            nl_push(&t->list, first);
            while (accept_op(",")) {
                if (!starts_expr()) break;
                nl_push(&t->list, star_expr_or());
            }
            first = t;
        }
        n->a = first;
    }
    return n;
}

static Node *atom(void) {
    Tok *t = peek();
    int line = t->line;
    if (t->kind == T_NUMBER) {
        advance();
        return make_const(t->v, line);
    }
    if (t->kind == T_STRING) return strings();
    if (t->kind == T_NAME) {
        const char *s = S(t->v)->s;
        if (!strcmp(s, "None")) { advance(); return make_const(None, line); }
        if (!strcmp(s, "True")) { advance(); return make_const(True, line); }
        if (!strcmp(s, "False")) { advance(); return make_const(False, line); }
        if (is_keyword(t->v)) syntax_here();
        advance();
        Node *n = node(E_NAME, line);
        n->v = t->v;
        return n;
    }
    if (t->kind != T_OP) syntax_here();
    if (accept_op("...")) return make_const(Ellipsis, line);
    if (accept_op("(")) {
        if (accept_op(")")) return node(E_TUPLE, line);
        if (is_kw("yield")) {
            Node *y = yield_expr();
            expect_op(")");
            return y;
        }
        Node *first = is_op("*") ? star_expr_or() : named_test();
        if (is_kw("for") || is_kw("async")) {
            Node *g = comprehension_tail(E_GENEXP, first, NULL, line);
            expect_op(")");
            return g;
        }
        if (accept_op(")")) {
            if (first->kind == E_STARRED) synerr("cannot use starred expression here");
            // a parenthesized expression: remember the parentheses for (a) = ... checks
            if (first->kind == E_TUPLE) first->op = 1;
            return first;
        }
        Node *tup = node(E_TUPLE, line);
        nl_push(&tup->list, first);
        while (accept_op(",")) {
            if (is_op(")")) break;
            nl_push(&tup->list, is_op("*") ? star_expr_or() : named_test());
        }
        expect_op(")");
        tup->op = 1;
        return tup;
    }
    if (accept_op("[")) {
        Node *l = node(E_LIST, line);
        if (accept_op("]")) return l;
        Node *first = is_op("*") ? star_expr_or() : named_test();
        if (is_kw("for") || is_kw("async")) {
            Node *g = comprehension_tail(E_LISTCOMP, first, NULL, line);
            expect_op("]");
            return g;
        }
        nl_push(&l->list, first);
        while (accept_op(",")) {
            if (is_op("]")) break;
            nl_push(&l->list, is_op("*") ? star_expr_or() : named_test());
        }
        expect_op("]");
        return l;
    }
    if (accept_op("{")) {
        if (accept_op("}")) return node(E_DICT, line);
        // a dict or a set
        if (accept_op("**")) {
            Node *d = node(E_DICT, line);
            nl_push(&d->list, NULL);
            nl_push(&d->list2, bitor());
            goto dict_rest;
        dict_rest:
            while (accept_op(",")) {
                if (is_op("}")) break;
                if (accept_op("**")) {
                    nl_push(&d->list, NULL);
                    nl_push(&d->list2, bitor());
                } else {
                    nl_push(&d->list, test());
                    expect_op(":");
                    nl_push(&d->list2, test());
                }
            }
            expect_op("}");
            return d;
        }
        Node *first = is_op("*") ? star_expr_or() : named_test();
        if (accept_op(":")) {
            Node *v = test();
            if (is_kw("for") || is_kw("async")) {
                Node *g = comprehension_tail(E_DICTCOMP, first, v, line);
                expect_op("}");
                return g;
            }
            Node *d = node(E_DICT, line);
            nl_push(&d->list, first);
            nl_push(&d->list2, v);
            while (accept_op(",")) {
                if (is_op("}")) break;
                if (accept_op("**")) {
                    nl_push(&d->list, NULL);
                    nl_push(&d->list2, bitor());
                } else {
                    nl_push(&d->list, test());
                    expect_op(":");
                    nl_push(&d->list2, test());
                }
            }
            expect_op("}");
            return d;
        }
        if (is_kw("for") || is_kw("async")) {
            Node *g = comprehension_tail(E_SETCOMP, first, NULL, line);
            expect_op("}");
            return g;
        }
        Node *s = node(E_SET, line);
        nl_push(&s->list, first);
        while (accept_op(",")) {
            if (is_op("}")) break;
            nl_push(&s->list, is_op("*") ? star_expr_or() : named_test());
        }
        expect_op("}");
        return s;
    }
    syntax_here();
    return NULL;
}

static Node *slice_item(void) {
    int line = peek()->line;
    Node *a = NULL, *b = NULL, *c = NULL;
    if (!is_op(":")) {
        a = is_op("*") ? star_expr_or() : named_test();
        if (!is_op(":")) return a;
    }
    expect_op(":");
    if (!is_op(":") && !is_op("]") && !is_op(",")) b = test();
    if (accept_op(":"))
        if (!is_op("]") && !is_op(",")) c = test();
    Node *s = node(E_SLICE, line);
    s->a = a;
    s->b = b;
    s->c = c;
    return s;
}

static void call_args(Node *call) {
    // call->list: positional (E_STARRED for *x), call->list2: E_KEYWORD (v NULL for **x)
    while (!is_op(")")) {
        int line = peek()->line;
        if (accept_op("*")) {
            Node *s = node(E_STARRED, line);
            s->a = test();
            nl_push(&call->list, s);
        } else if (accept_op("**")) {
            Node *k = node(E_KEYWORD, line);
            k->a = test();
            nl_push(&call->list2, k);
        } else if (peek()->kind == T_NAME && peekn(1)->kind == T_OP && !strcmp(peekn(1)->op, "=")) {
            Node *k = node(E_KEYWORD, line);
            k->v = expect_name();
            advance();
            k->a = test();
            for (int i = 0; i < call->list2.n; i++)
                if (call->list2.xs[i]->v && str_eq(call->list2.xs[i]->v, k->v))
                    synerr("keyword argument repeated: %s", S(k->v)->s);
            nl_push(&call->list2, k);
        } else {
            Node *a = named_test();
            if (is_kw("for") || is_kw("async")) {
                a = comprehension_tail(E_GENEXP, a, NULL, line);
                if (call->list.n || call->list2.n || !is_op(")"))
                    if (!is_op(")") || call->list.n || call->list2.n)
                        synerr("Generator expression must be parenthesized");
            }
            if (call->list2.n) {
                for (int i = 0; i < call->list2.n; i++)
                    if (!call->list2.xs[i]->v) synerr("positional argument follows keyword argument unpacking");
                synerr("positional argument follows keyword argument");
            }
            nl_push(&call->list, a);
        }
        if (!accept_op(",")) break;
    }
    expect_op(")");
}

static Node *atom_expr(void) {
    int line = peek()->line;
    int await = 0;
    if (is_kw("await")) {
        advance();
        await = 1;
    }
    Node *n = atom();
    while (1) {
        int l = peek()->line;
        if (accept_op("(")) {
            Node *c = node(E_CALL, l);
            c->a = n;
            call_args(c);
            n = c;
        } else if (accept_op("[")) {
            Node *s = node(E_SUBSCR, l);
            s->a = n;
            Node *first = slice_item();
            if (is_op(",")) {
                Node *t = node(E_TUPLE, l);
                nl_push(&t->list, first);
                while (accept_op(",")) {
                    if (is_op("]")) break;
                    nl_push(&t->list, slice_item());
                }
                first = t;
            }
            s->b = first;
            expect_op("]");
            n = s;
        } else if (accept_op(".")) {
            Node *a = node(E_ATTR, l);
            a->a = n;
            a->v = expect_name();
            n = a;
        } else break;
    }
    if (await) {
        Node *a = node(E_AWAIT, line);
        a->a = n;
        n = a;
    }
    return n;
}

static Node *factor(void);
static Node *power(void) {
    Node *a = atom_expr();
    int line = peek()->line;
    if (accept_op("**")) {
        Node *n = node(E_BINOP, line);
        n->op = OP_POW;
        n->a = a;
        n->b = factor();
        return n;
    }
    return a;
}

static Node *factor(void) {
    int line = peek()->line;
    int op = -1;
    if (is_op("-")) op = U_NEG;
    else if (is_op("+")) op = U_POS;
    else if (is_op("~")) op = U_INVERT;
    if (op >= 0) {
        advance();
        Node *a = factor();
        // fold a negative number
        if (op == U_NEG && a->kind == E_CONST && (IS(a->v, int) || IS(a->v, float))) {
            if (IS(a->v, float)) return make_const(new_float(-((FloatObj *)a->v)->v), line);
            return make_const(int_neg(a->v), line);
        }
        Node *n = node(E_UNARY, line);
        n->op = op;
        n->a = a;
        return n;
    }
    return power();
}

static Node *binary_level(int level);
static const struct { const char *op; int code; int level; } binops[] = {
    {"|", OP_OR, 0}, {"^", OP_XOR, 1}, {"&", OP_AND, 2}, {"<<", OP_LSHIFT, 3}, {">>", OP_RSHIFT, 3},
    {"+", OP_ADD, 4}, {"-", OP_SUB, 4}, {"*", OP_MUL, 5}, {"/", OP_TRUEDIV, 5}, {"//", OP_FLOORDIV, 5},
    {"%", OP_MOD, 5}, {"@", OP_MATMUL, 5},
};
static Node *binary_level(int level) {
    if (level > 5) return factor();
    Node *a = binary_level(level + 1);
    while (1) {
        Tok *t = peek();
        if (t->kind != T_OP) break;
        int found = -1;
        for (size_t i = 0; i < sizeof binops / sizeof *binops; i++)
            if (binops[i].level == level && !strcmp(binops[i].op, t->op)) found = binops[i].code;
        if (found < 0) break;
        advance();
        Node *n = node(E_BINOP, t->line);
        n->op = found;
        n->a = a;
        n->b = binary_level(level + 1);
        a = n;
    }
    return a;
}
static Node *bitor(void) { return binary_level(0); }

static Node *comparison(void) {
    Node *a = bitor();
    Node *cmp = NULL;
    while (1) {
        Tok *t = peek();
        int op = -1;
        if (t->kind == T_OP) {
            if (!strcmp(t->op, "<")) op = CMP_LT;
            else if (!strcmp(t->op, "<=")) op = CMP_LE;
            else if (!strcmp(t->op, "==")) op = CMP_EQ;
            else if (!strcmp(t->op, "!=")) op = CMP_NE;
            else if (!strcmp(t->op, ">")) op = CMP_GT;
            else if (!strcmp(t->op, ">=")) op = CMP_GE;
            if (op >= 0) advance();
        } else if (is_kw("in")) {
            advance();
            op = CMP_IN;
        } else if (is_kw("not") && peekn(1)->kind == T_NAME && !strcmp(S(peekn(1)->v)->s, "in")) {
            advance();
            advance();
            op = CMP_NOTIN;
        } else if (is_kw("is")) {
            advance();
            op = accept_kw("not") ? CMP_ISNOT : CMP_IS;
        }
        if (op < 0) break;
        if (!cmp) {
            cmp = node(E_COMPARE, t->line);
            cmp->a = a;
        }
        Node *o = node(E_CONST, t->line);
        o->op = op;
        nl_push(&cmp->list, o);
        nl_push(&cmp->list2, bitor());
    }
    return cmp ? cmp : a;
}

static Node *not_test(void) {
    int line = peek()->line;
    if (accept_kw("not")) {
        Node *n = node(E_UNARY, line);
        n->op = U_NOT;
        n->a = not_test();
        return n;
    }
    return comparison();
}

static Node *and_test(void) {
    Node *a = not_test();
    if (!is_kw("and")) return a;
    Node *n = node(E_BOOLOP, peek()->line);
    n->op = 0;
    nl_push(&n->list, a);
    while (accept_kw("and")) nl_push(&n->list, not_test());
    return n;
}

static Node *or_test(void) {
    Node *a = and_test();
    if (!is_kw("or")) return a;
    Node *n = node(E_BOOLOP, peek()->line);
    n->op = 1;
    nl_push(&n->list, a);
    while (accept_kw("or")) nl_push(&n->list, and_test());
    return n;
}

static Args *parse_args(const char *end, int lambda);

static Node *lambdef(int nocond) {
    int line = peek()->line;
    expect_kw("lambda");
    Node *n = node(E_LAMBDA, line);
    n->args = parse_args(":", 1);
    expect_op(":");
    n->a = nocond ? test_nocond() : test();
    return n;
}

static Node *test(void) {
    if (is_kw("lambda")) return lambdef(0);
    int line = peek()->line;
    Node *a = or_test();
    if (is_kw("if")) {
        // a conditional expression, unless this "if" belongs to a comprehension
        advance();
        Node *n = node(E_IFEXP, line);
        n->b = a;
        n->a = or_test();
        expect_kw("else");
        n->c = test();
        return n;
    }
    return a;
}

static Node *test_nocond(void) {
    if (is_kw("lambda")) return lambdef(1);
    return or_test();
}

static Node *named_test(void) {
    if (peek()->kind == T_NAME && peekn(1)->kind == T_OP && !strcmp(peekn(1)->op, ":=")) {
        int line = peek()->line;
        Node *n = node(E_NAMEDEXPR, line);
        Node *t = node(E_NAME, line);
        t->v = expect_name();
        advance();
        n->a = t;
        n->b = test();
        return n;
    }
    return test();
}

static Node *star_expr_or(void) {
    int line = peek()->line;
    if (accept_op("*")) {
        Node *n = node(E_STARRED, line);
        n->a = bitor();
        return n;
    }
    return named_test();
}


// for-loop and comprehension targets: a, b, *c (stops before 'in')
static Node *target_list(void) {
    int line = peek()->line;
    Node *first = is_op("*") ? (advance(), ({ Node *s = node(E_STARRED, line); s->a = bitor(); s; })) : bitor();
    if (!is_op(",")) return first;
    Node *t = node(E_TUPLE, line);
    nl_push(&t->list, first);
    while (accept_op(",")) {
        if (is_kw("in") || is_op("=")) break;
        if (accept_op("*")) {
            Node *s = node(E_STARRED, line);
            s->a = bitor();
            nl_push(&t->list, s);
        } else nl_push(&t->list, bitor());
    }
    return t;
}

static Node *comprehension_tail(int kind, Node *elt, Node *val, int line) {
    Node *n = node(kind, line);
    n->a = elt;
    n->b = val;
    while (is_kw("for") || is_kw("async")) {
        if (is_kw("async")) synerr("'async' is not supported by exs Python");
        expect_kw("for");
        Node *c = node(E_COMPREHENSION, peek()->line);
        c->a = target_list();
        expect_kw("in");
        c->b = or_test();
        while (is_kw("if")) {
            advance();
            nl_push(&c->list, test_nocond());
        }
        nl_push(&n->list, c);
    }
    return n;
}

// a, b, *c as an expression (the right side of =, return, for ... in)
static Node *testlist_star(int allow_star) {
    int line = peek()->line;
    Node *first = allow_star && is_op("*") ? star_expr_or() : named_test();
    if (!is_op(",")) return first;
    Node *t = node(E_TUPLE, line);
    nl_push(&t->list, first);
    while (accept_op(",")) {
        if (!starts_expr()) break;
        nl_push(&t->list, allow_star && is_op("*") ? star_expr_or() : named_test());
    }
    return t;
}

// --- statements ---

static Args *parse_args(const char *end, int lambda) {
    Args *a = arena_alloc(sizeof(Args));
    int seen_star = 0, seen_default = 0;
    while (!is_op(end)) {
        int line = peek()->line;
        if (accept_op("/")) {
            if (seen_star || a->posonly) synerr("/ must be ahead of *");
            a->posonly = a->args.n;
            if (!a->posonly) synerr("at least one argument must precede /");
        } else if (accept_op("**")) {
            a->kwarg = expect_name();
            if (!lambda && accept_op(":")) test();
            accept_op(",");
            if (!is_op(end)) synerr("arguments cannot follow var-keyword argument");
            break;
        } else if (accept_op("*")) {
            if (seen_star) synerr("* argument may appear only once");
            seen_star = 1;
            if (!is_op(",") && !is_op(end)) {
                a->vararg = expect_name();
                if (!lambda && accept_op(":")) test();
            } else if (is_op(end) || (is_op(",") && peekn(1)->kind == T_OP && !strcmp(peekn(1)->op, end)))
                synerr("named arguments must follow bare *");
        } else {
            Node *arg = node(P_ARG, line);
            arg->v = expect_name();
            if (!lambda && accept_op(":")) arg->b = test();
            if (accept_op("=")) {
                arg->a = test();
                if (!seen_star) seen_default = 1;
            } else if (seen_default && !seen_star)
                synerr("non-default argument follows default argument");
            if (seen_star) nl_push(&a->kwonly, arg);
            else nl_push(&a->args, arg);
        }
        if (!accept_op(",")) break;
    }
    // no argument named twice
    Obj *names[512];
    int nn = 0;
    for (int i = 0; i < a->args.n && nn < 500; i++) names[nn++] = a->args.xs[i]->v;
    for (int i = 0; i < a->kwonly.n && nn < 500; i++) names[nn++] = a->kwonly.xs[i]->v;
    if (a->vararg) names[nn++] = a->vararg;
    if (a->kwarg) names[nn++] = a->kwarg;
    for (int i = 0; i < nn; i++)
        for (int j = i + 1; j < nn; j++)
            if (str_eq(names[i], names[j])) synerr("duplicate argument '%s' in function definition", S(names[i])->s);
    return a;
}

static void check_target(Node *t, int del) {
    switch (t->kind) {
    case E_NAME:
        if (!del && (str_eqz(t->v, "__debug__"))) synerr("cannot assign to __debug__");
        return;
    case E_ATTR: case E_SUBSCR: return;
    case E_TUPLE: case E_LIST: {
        int stars = 0;
        for (int i = 0; i < t->list.n; i++) {
            if (t->list.xs[i]->kind == E_STARRED) {
                if (del) synerr("cannot delete starred");
                stars++;
                check_target(t->list.xs[i]->a, del);
            } else check_target(t->list.xs[i], del);
        }
        if (stars > 1) synerr("multiple starred expressions in assignment");
        return;
    }
    case E_STARRED:
        synerr("starred assignment target must be in a list or tuple");
        return;
    case E_CONST:
        synerr(t->v == None || t->v == True || t->v == False ? "cannot assign to %s" : "cannot assign to literal",
               t->v == None ? "None" : t->v == True ? "True" : "False");
        return;
    case E_CALL: synerr("cannot assign to function call here. Maybe you meant '==' instead of '='?");
    case E_COMPARE: synerr("cannot assign to comparison");
    case E_BINOP: case E_UNARY: synerr("cannot assign to expression here. Maybe you meant '==' instead of '='?");
    case E_LAMBDA: synerr("cannot assign to lambda");
    case E_IFEXP: synerr("cannot assign to conditional expression");
    case E_BOOLOP: synerr("cannot assign to expression");
    case E_JOINEDSTR: synerr("cannot assign to f-string expression");
    case E_LISTCOMP: case E_SETCOMP: case E_DICTCOMP: case E_GENEXP:
        synerr("cannot assign to comprehension");
    case E_DICT: case E_SET: synerr("cannot assign to literal");
    case E_YIELD: case E_YIELDFROM: synerr("assignment to yield expression not possible");
    case E_NAMEDEXPR: synerr("cannot assign to named expression");
    default: synerr("cannot assign to expression");
    }
}

static Obj *dotted_name(void) {
    Obj *n = expect_name();
    if (!is_op(".")) return n;
    Buf b = {0};
    buf_addobj(&b, n);
    while (accept_op(".")) {
        buf_addc(&b, '.');
        buf_addobj(&b, expect_name());
    }
    Obj *s = buf_str(&b);
    return intern_str(s);
}

static void end_simple(void) {
    if (accept_op(";")) return;
    if (peek()->kind == T_NEWLINE) return;
    syntax_here();
}

static Node *small_stmt(void) {
    Tok *t = peek();
    int line = t->line;
    if (t->kind == T_NAME) {
        const char *k = S(t->v)->s;
        if (!strcmp(k, "pass")) { advance(); return node(S_PASS, line); }
        if (!strcmp(k, "break")) { advance(); return node(S_BREAK, line); }
        if (!strcmp(k, "continue")) { advance(); return node(S_CONTINUE, line); }
        if (!strcmp(k, "return")) {
            advance();
            Node *n = node(S_RETURN, line);
            if (starts_expr()) n->a = testlist_star(1);
            return n;
        }
        if (!strcmp(k, "raise")) {
            advance();
            Node *n = node(S_RAISE, line);
            if (starts_expr()) {
                n->a = test();
                if (accept_kw("from")) n->b = test();
            }
            return n;
        }
        if (!strcmp(k, "global") || !strcmp(k, "nonlocal")) {
            advance();
            Node *n = node(k[0] == 'g' ? S_GLOBAL : S_NONLOCAL, line);
            do {
                Node *nm = node(E_NAME, line);
                nm->v = expect_name();
                nl_push(&n->list, nm);
            } while (accept_op(","));
            return n;
        }
        if (!strcmp(k, "del")) {
            advance();
            Node *n = node(S_DEL, line);
            do {
                if (!starts_expr()) break;
                Node *x = bitor();
                check_target(x, 1);
                nl_push(&n->list, x);
            } while (accept_op(","));
            return n;
        }
        if (!strcmp(k, "assert")) {
            advance();
            Node *n = node(S_ASSERT, line);
            n->a = test();
            if (accept_op(",")) n->b = test();
            return n;
        }
        if (!strcmp(k, "import")) {
            advance();
            Node *n = node(S_IMPORT, line);
            do {
                Node *a = node(P_ALIAS, line);
                a->v = dotted_name();
                if (accept_kw("as")) a->v2 = expect_name();
                nl_push(&n->list, a);
            } while (accept_op(","));
            return n;
        }
        if (!strcmp(k, "from")) {
            advance();
            Node *n = node(S_IMPORTFROM, line);
            int level = 0;
            while (1) {
                if (accept_op(".")) level++;
                else if (accept_op("...")) level += 3;
                else break;
            }
            if (!is_kw("import")) n->v = dotted_name();
            n->op = level;
            expect_kw("import");
            if (accept_op("*")) {
                n->v2 = intern("*");
                return n;
            }
            int paren = accept_op("(");
            do {
                if (paren && is_op(")")) break;
                Node *a = node(P_ALIAS, line);
                a->v = expect_name();
                if (accept_kw("as")) a->v2 = expect_name();
                nl_push(&n->list, a);
            } while (accept_op(","));
            if (paren) expect_op(")");
            return n;
        }
    }
    // an expression, an assignment or an augmented assignment
    Node *first = is_kw("yield") ? yield_expr() : testlist_star(1);
    Tok *o = peek();
    if (o->kind == T_OP && !strcmp(o->op, "=")) {
        Node *n = node(S_ASSIGN, line);
        nl_push(&n->list, first);
        Node *value = NULL;
        while (accept_op("=")) {
            Node *v = is_kw("yield") ? yield_expr() : testlist_star(1);
            if (value) nl_push(&n->list, value);
            value = v;
        }
        for (int i = 0; i < n->list.n; i++) {
            Node *tg = n->list.xs[i];
            if (tg->kind == E_NAMEDEXPR) synerr("cannot assign to named expression here. Maybe you meant '==' instead of '='?");
            check_target(tg, 0);
        }
        n->a = value;
        return n;
    }
    if (o->kind == T_OP && !strcmp(o->op, ":") ) {
        // an annotated assignment
        advance();
        if (first->kind != E_NAME && first->kind != E_ATTR && first->kind != E_SUBSCR)
            synerr(first->kind == E_TUPLE ? "only single target (not tuple) can be annotated" : "illegal target for annotation");
        Node *n = node(S_ANNASSIGN, line);
        n->a = first;
        n->b = test();
        if (accept_op("=")) n->c = is_kw("yield") ? yield_expr() : testlist_star(1);
        return n;
    }
    if (o->kind == T_OP && strlen(o->op) >= 2 && o->op[strlen(o->op) - 1] == '=' &&
        strcmp(o->op, "==") && strcmp(o->op, "<=") && strcmp(o->op, ">=") && strcmp(o->op, "!=")) {
        static const struct { const char *op; int code; } aug[] = {
            {"+=", OP_ADD}, {"-=", OP_SUB}, {"*=", OP_MUL}, {"/=", OP_TRUEDIV}, {"//=", OP_FLOORDIV},
            {"%=", OP_MOD}, {"**=", OP_POW}, {"<<=", OP_LSHIFT}, {">>=", OP_RSHIFT}, {"&=", OP_AND},
            {"^=", OP_XOR}, {"|=", OP_OR}, {"@=", OP_MATMUL},
        };
        for (size_t i = 0; i < sizeof aug / sizeof *aug; i++)
            if (!strcmp(aug[i].op, o->op)) {
                advance();
                if (first->kind != E_NAME && first->kind != E_ATTR && first->kind != E_SUBSCR)
                    synerr("'%s' is an illegal expression for augmented assignment",
                           first->kind == E_TUPLE ? "tuple" : first->kind == E_LIST ? "list" : "expression");
                Node *n = node(S_AUGASSIGN, line);
                n->a = first;
                n->op = aug[i].code;
                n->b = is_kw("yield") ? yield_expr() : testlist_star(1);
                return n;
            }
    }
    if (first->kind == E_STARRED) synerr("can't use starred expression here");
    Node *n = node(S_EXPR, line);
    n->a = first;
    return n;
}

static void simple_stmts(NodeList *out) {
    while (1) {
        nl_push(out, small_stmt());
        if (peek()->kind == T_NEWLINE) {
            advance();
            return;
        }
        end_simple();
        if (peek()->kind == T_NEWLINE) {
            advance();
            return;
        }
    }
}

static NodeList block(void) {
    NodeList body = {0};
    expect_op(":");
    if (peek()->kind != T_NEWLINE) {
        simple_stmts(&body);
        return body;
    }
    advance();
    if (peek()->kind != T_INDENT) {
        cur->line = peek()->line;
        synerr_at(IndentationError, peek()->line, "expected an indented block");
    }
    advance();
    while (peek()->kind != T_DEDENT && peek()->kind != T_EOF) {
        Node *s = statement();
        if (s) nl_push(&body, s);
        else simple_stmts(&body);
    }
    if (peek()->kind == T_DEDENT) advance();
    return body;
}

static Node *funcdef(NodeList decorators, int line) {
    expect_kw("def");
    Node *n = node(S_FUNCDEF, line);
    n->v = expect_name();
    expect_op("(");
    n->args = parse_args(")", 0);
    expect_op(")");
    if (accept_op("->")) n->c = test();
    n->body = block();
    n->list = decorators;
    return n;
}

static Node *classdef(NodeList decorators, int line) {
    expect_kw("class");
    Node *n = node(S_CLASSDEF, line);
    n->v = expect_name();
    if (accept_op("(")) {
        Node c = {0};
        call_args(&c);
        n->list2 = c.list;     // bases
        n->orelse = c.list2;   // keywords
    }
    n->body = block();
    n->list = decorators;
    return n;
}

// --- match statements ---

static Node *pattern(void);

static Node *value_pattern_expr(void) {
    // literals, -numbers, dotted names
    int line = peek()->line;
    if (peek()->kind == T_NUMBER || is_op("-")) {
        Node *e = bitor();
        return e;
    }
    if (peek()->kind == T_STRING) return strings();
    if (is_kw("None")) { advance(); return make_const(None, line); }
    if (is_kw("True")) { advance(); return make_const(True, line); }
    if (is_kw("False")) { advance(); return make_const(False, line); }
    syntax_here();
    return NULL;
}

static Node *closed_pattern(void) {
    Tok *t = peek();
    int line = t->line;
    if (t->kind == T_NUMBER || t->kind == T_STRING || is_op("-") || is_kw("None") || is_kw("True") || is_kw("False")) {
        Node *p = node(PAT_VALUE, line);
        p->a = value_pattern_expr();
        return p;
    }
    if (accept_op("*")) {
        Node *p = node(PAT_STAR, line);
        Obj *nm = expect_name();
        if (!str_eqz(nm, "_")) p->v = nm;
        return p;
    }
    if (is_op("(") || is_op("[")) {
        int paren = is_op("(");
        advance();
        const char *close = paren ? ")" : "]";
        Node *p = node(PAT_SEQUENCE, line);
        if (accept_op(close)) return p;
        Node *first = pattern();
        if (paren && accept_op(")")) return first;   // a group
        nl_push(&p->list, first);
        while (accept_op(",")) {
            if (is_op(close)) break;
            nl_push(&p->list, pattern());
        }
        expect_op(close);
        return p;
    }
    if (accept_op("{")) {
        Node *p = node(PAT_MAPPING, line);
        while (!is_op("}")) {
            if (accept_op("**")) {
                p->v = expect_name();
            } else {
                Node *k;
                if (peek()->kind == T_NAME && !is_kw("None") && !is_kw("True") && !is_kw("False")) {
                    k = node(E_NAME, line);
                    k->v = expect_name();
                    while (accept_op(".")) {
                        Node *a = node(E_ATTR, line);
                        a->a = k;
                        a->v = expect_name();
                        k = a;
                    }
                } else k = value_pattern_expr();
                expect_op(":");
                nl_push(&p->list, k);
                nl_push(&p->list2, pattern());
            }
            if (!accept_op(",")) break;
        }
        expect_op("}");
        return p;
    }
    if (t->kind == T_NAME) {
        Obj *nm = expect_name();
        Node *e = NULL;
        if (is_op(".") || is_op("(")) {
            e = node(E_NAME, line);
            e->v = nm;
            while (accept_op(".")) {
                Node *a = node(E_ATTR, line);
                a->a = e;
                a->v = expect_name();
                e = a;
            }
        }
        if (accept_op("(")) {
            Node *p = node(PAT_CLASS, line);
            p->a = e;
            while (!is_op(")")) {
                if (peek()->kind == T_NAME && peekn(1)->kind == T_OP && !strcmp(peekn(1)->op, "=")) {
                    Node *k = node(E_CONST, line);
                    k->v = expect_name();
                    advance();
                    nl_push(&p->list2, k);
                    nl_push(&p->final, pattern());
                } else {
                    if (p->list2.n) synerr("positional patterns follow keyword patterns");
                    nl_push(&p->list, pattern());
                }
                if (!accept_op(",")) break;
            }
            expect_op(")");
            return p;
        }
        if (e) {
            Node *p = node(PAT_VALUE, line);
            p->a = e;
            return p;
        }
        if (str_eqz(nm, "_")) return node(PAT_WILDCARD, line);
        Node *p = node(PAT_CAPTURE, line);
        p->v = nm;
        return p;
    }
    syntax_here();
    return NULL;
}

static Node *or_pattern(void) {
    Node *a = closed_pattern();
    if (!is_op("|")) return a;
    Node *p = node(PAT_OR, a->line);
    nl_push(&p->list, a);
    while (accept_op("|")) nl_push(&p->list, closed_pattern());
    return p;
}

static Node *pattern(void) {
    Node *a = or_pattern();
    if (accept_kw("as")) {
        Node *p = node(PAT_AS, a->line);
        p->a = a;
        p->v = expect_name();
        return p;
    }
    return a;
}

static Node *match_stmt(int line) {
    advance();  // match
    Node *n = node(S_MATCH, line);
    n->a = testlist_star(1);
    expect_op(":");
    if (peek()->kind != T_NEWLINE) syntax_here();
    advance();
    if (peek()->kind != T_INDENT) synerr_at(IndentationError, peek()->line, "expected an indented block");
    advance();
    while (is_kw("case")) {
        int cl = peek()->line;
        advance();
        Node *c = node(P_MATCHCASE, cl);
        Node *p = pattern();
        if (is_op(",")) {
            Node *seq = node(PAT_SEQUENCE, cl);
            nl_push(&seq->list, p);
            while (accept_op(",")) {
                if (is_op(":") || is_kw("if")) break;
                nl_push(&seq->list, pattern());
            }
            p = seq;
        }
        c->a = p;
        if (accept_kw("if")) c->b = named_test();
        c->body = block();
        nl_push(&n->list, c);
    }
    if (peek()->kind != T_DEDENT) syntax_here();
    advance();
    if (!n->list.n) syntax_here();
    return n;
}

static int is_match_stmt(void) {
    // "match" is a keyword only where a match statement can start
    if (!is_kw("match")) return 0;
    Tok *n = peekn(1);
    if (n->kind == T_NEWLINE || n->kind == T_EOF) return 0;
    if (n->kind == T_OP && (strchr("=.:,)]};", n->op[0]) || (strlen(n->op) >= 2 && n->op[strlen(n->op) - 1] == '=' &&
                                                                strcmp(n->op, "==") ) ))
        if (strcmp(n->op, "(") && strcmp(n->op, "[") && strcmp(n->op, "{") && strcmp(n->op, "-") && strcmp(n->op, "*"))
            return 0;
    // look for the ':' that ends the line
    int depth = 0;
    for (int i = cur->pos + 1; i < cur->ntoks; i++) {
        Tok *t = &cur->toks[i];
        if (t->kind == T_NEWLINE || t->kind == T_EOF) return 0;
        if (t->kind == T_OP) {
            if (strchr("([{", t->op[0]) && !t->op[1]) depth++;
            else if (strchr(")]}", t->op[0]) && !t->op[1]) depth--;
            else if (!depth && !strcmp(t->op, ":")) return cur->toks[i + 1].kind == T_NEWLINE;
            else if (!depth && !strcmp(t->op, "=")) return 0;
        }
    }
    return 0;
}

// a compound statement, or NULL for simple statements (left to the caller)
static Node *statement(void) {
    Tok *t = peek();
    int line = t->line;
    if (t->kind == T_INDENT) synerr_at(IndentationError, t->line, "unexpected indent");
    if (t->kind == T_OP && !strcmp(t->op, "@")) {
        NodeList decs = {0};
        while (accept_op("@")) {
            nl_push(&decs, named_test());
            if (peek()->kind != T_NEWLINE) syntax_here();
            advance();
        }
        if (is_kw("async")) synerr("'async' is not supported by exs Python");
        if (is_kw("def")) return funcdef(decs, peek()->line);
        if (is_kw("class")) return classdef(decs, peek()->line);
        syntax_here();
    }
    if (t->kind != T_NAME) return NULL;
    const char *k = S(t->v)->s;
    NodeList none = {0};
    if (!strcmp(k, "def")) return funcdef(none, line);
    if (!strcmp(k, "class")) return classdef(none, line);
    if (!strcmp(k, "async") && peekn(1)->kind == T_NAME)
        synerr("'async' is not supported by exs Python");
    if (!strcmp(k, "if")) {
        advance();
        Node *n = node(S_IF, line);
        n->a = named_test();
        n->body = block();
        Node *last = n;
        while (is_kw("elif")) {
            int l = peek()->line;
            advance();
            Node *e = node(S_IF, l);
            e->a = named_test();
            e->body = block();
            nl_push(&last->orelse, e);
            last = e;
        }
        if (accept_kw("else")) last->orelse = block();
        return n;
    }
    if (!strcmp(k, "while")) {
        advance();
        Node *n = node(S_WHILE, line);
        n->a = named_test();
        n->body = block();
        if (accept_kw("else")) n->orelse = block();
        return n;
    }
    if (!strcmp(k, "for")) {
        advance();
        Node *n = node(S_FOR, line);
        n->a = target_list();
        check_target(n->a, 0);
        expect_kw("in");
        n->b = testlist_star(1);
        n->body = block();
        if (accept_kw("else")) n->orelse = block();
        return n;
    }
    if (!strcmp(k, "try")) {
        advance();
        Node *n = node(S_TRY, line);
        n->body = block();
        int star = 0;
        while (is_kw("except")) {
            int l = peek()->line;
            advance();
            if (accept_op("*")) star = 1;
            Node *h = node(P_HANDLER, l);
            if (!is_op(":")) {
                h->a = test();
                if (is_op(",")) {
                    Node *tup = node(E_TUPLE, l);
                    nl_push(&tup->list, h->a);
                    while (accept_op(",")) nl_push(&tup->list, test());
                    h->a = tup;
                    synerr("multiple exception types must be parenthesized");
                }
                if (accept_kw("as")) h->v = expect_name();
            } else if (n->list.n && !n->list.xs[n->list.n - 1]->a) {
                synerr("default 'except:' must be last");
            }
            h->body = block();
            nl_push(&n->list, h);
        }
        (void)star;
        if (accept_kw("else")) {
            if (!n->list.n) synerr("expected 'except' or 'finally' block");
            n->orelse = block();
        }
        if (accept_kw("finally")) n->final = block();
        if (!n->list.n && !n->final.n) synerr("expected 'except' or 'finally' block");
        for (int i = 0; i + 1 < n->list.n; i++)
            if (!n->list.xs[i]->a) synerr_at(SyntaxError, n->list.xs[i]->line, "default 'except:' must be last");
        return n;
    }
    if (!strcmp(k, "with")) {
        advance();
        Node *n = node(S_WITH, line);
        int paren = 0;
        // with (a as b, c as d):
        if (is_op("(")) {
            int depth = 0, i = cur->pos;
            for (; i < cur->ntoks; i++) {
                Tok *x = &cur->toks[i];
                if (x->kind == T_OP && strchr("([{", x->op[0]) && !x->op[1]) depth++;
                else if (x->kind == T_OP && strchr(")]}", x->op[0]) && !x->op[1]) {
                    if (--depth == 0) break;
                }
            }
            if (i + 1 < cur->ntoks && cur->toks[i + 1].kind == T_OP && !strcmp(cur->toks[i + 1].op, ":")) {
                // parenthesized items only if there's an 'as' or ',' at depth 1
                int d = 0, has = 0;
                for (int j = cur->pos; j <= i; j++) {
                    Tok *x = &cur->toks[j];
                    if (x->kind == T_OP && strchr("([{", x->op[0]) && !x->op[1]) d++;
                    else if (x->kind == T_OP && strchr(")]}", x->op[0]) && !x->op[1]) d--;
                    else if (d == 1 && ((x->kind == T_NAME && !strcmp(S(x->v)->s, "as")) ||
                                        (x->kind == T_OP && !strcmp(x->op, ",")))) has = 1;
                }
                if (has) {
                    advance();
                    paren = 1;
                }
            }
        }
        do {
            if (paren && is_op(")")) break;
            Node *w = node(P_WITHITEM, peek()->line);
            w->a = test();
            if (accept_kw("as")) {
                w->b = target_list();
                check_target(w->b, 0);
            }
            nl_push(&n->list, w);
        } while (accept_op(","));
        if (paren) expect_op(")");
        n->body = block();
        return n;
    }
    if (is_match_stmt()) return match_stmt(line);
    if (!strcmp(k, "else") || !strcmp(k, "elif") || !strcmp(k, "except") || !strcmp(k, "finally"))
        synerr("invalid syntax");
    return NULL;
}

// --- entry points ---

static Node *parse_sub_expr(const char *s, int len, int line) {
    // an f-string's expression: lexed on its own, in parentheses so it may span lines
    char *src = xmalloc(len + 3);
    src[0] = '(';
    memcpy(src + 1, s, len);
    src[len + 1] = ')';
    src[len + 2] = 0;
    P sub = {0};
    sub.src = src;
    sub.filename = cur->filename;
    sub.fdepth = cur->fdepth + 1;
    if (sub.fdepth > 8) synerr_at(SyntaxError, line, "f-string: expressions nested too deeply");
    P *outer = cur;
    cur = &sub;
    Node *e = NULL;
    if (setjmp(sub.jb)) {
        Obj *err = sub.err;
        free(sub.toks);
        free(src);
        cur = outer;
        outer->err = err;
        if (err) {
            // move the error to the f-string's line
            dict_set_str(((InstanceObj *)err)->dict, "lineno", new_int(line));
        }
        longjmp(outer->jb, 1);
    }
    lex(&sub);
    for (int i = 0; i < sub.ntoks; i++) sub.toks[i].line = line;
    e = testlist_star(0);
    if (e->kind == E_TUPLE && e->op == 1) e->op = 0;
    if (peek()->kind != T_NEWLINE && peek()->kind != T_EOF) synerr_at(SyntaxError, line, "f-string: invalid syntax");
    free(sub.toks);
    free(src);
    cur = outer;
    return e;
}

Node *parse_source(const char *src, const char *filename, int mode, Obj **err) {
    P p = {0};
    p.src = src;
    p.filename = filename;
    P *outer = cur;
    cur = &p;
    *err = NULL;
    if (setjmp(p.jb)) {
        *err = p.err;
        free(p.toks);
        cur = outer;
        return NULL;
    }
    lex(&p);
    Node *mod = node(S_PASS, 1);
    if (mode == MODE_EVAL) {
        while (peek()->kind == T_NEWLINE) advance();
        Node *e = testlist_star(1);
        while (peek()->kind == T_NEWLINE) advance();
        if (peek()->kind != T_EOF) syntax_here();
        Node *s = node(S_EXPR, e->line);
        s->a = e;
        nl_push(&mod->body, s);
    } else {
        while (peek()->kind != T_EOF) {
            if (peek()->kind == T_NEWLINE) {
                advance();
                continue;
            }
            Node *s = statement();
            if (s) nl_push(&mod->body, s);
            else simple_stmts(&mod->body);
        }
    }
    free(p.toks);
    cur = outer;
    return mod;
}
