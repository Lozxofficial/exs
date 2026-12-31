// emat: runs programs written in the MATLAB language (.m scripts and
// functions) on exs. It is an independent implementation written for exs:
// a lexer and parser build a syntax tree that a tree-walking interpreter runs.
//
//   emat                 interactive prompt (>> )
//   emat file.m [args]   run a script, or call a function file with string args
//   emat -e 'code'       run code given on the command line
//
// Values are 2-D arrays: double, logical and char matrices, cell arrays,
// structs (and struct arrays) and function handles. "double quoted" text is a
// char row marked as a string, so "a" + 1 and "a" == "a" work like strings.
// Integer types (int32 ...) are kept as rounded doubles. Not supported:
// complex numbers, N-D arrays, classdef, regular expressions.
//
// "MATLAB" is a trademark of The MathWorks, Inc.; emat is not affiliated with
// or endorsed by it, and contains none of its code.
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define EMAT_VERSION "1.0"

// --- values ---------------------------------------------------------------------------------

enum { C_DBL, C_BOOL, C_CHAR, C_CELL, C_STRUCT, C_FUNC };

typedef struct Value Value;
typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct Symtab Symtab;
typedef struct Func Func;

typedef struct Handle {
    char *name;      // @name, or NULL for an anonymous function
    Func *anon;      // @(params) expr
    Value **cap;     // captured values, one per slot of anon's symbol table (NULL: not captured)
    int ncap;
} Handle;

struct Value {
    int refs;
    unsigned char cls;
    unsigned char isstr; // C_CHAR from "double quotes"
    int r, c;
    union {
        double *d;    // C_DBL, C_BOOL, C_CHAR: column-major numbers (char codes)
        Value **cell; // C_CELL: NULL entries are []
        Handle *fh;   // C_FUNC (always 1x1)
    };
    // C_STRUCT: field names and values f[elem * nf + field] (NULL entries are [])
    int nf;
    char **names;
    Value **f;
    double one; // storage for a scalar's number
};

static int numel(const Value *v) { return v->r * v->c; }
static bool is_num(const Value *v) { return v->cls <= C_CHAR; }
static bool is_empty(const Value *v) { return v->r == 0 || v->c == 0; }
static bool is_scalar(const Value *v) { return v->r == 1 && v->c == 1; }
static bool is_vec(const Value *v) { return v->r == 1 || v->c == 1; }

// --- errors -----------------------------------------------------------------------------------

typedef struct Catch {
    jmp_buf jb;
    struct Catch *prev;
} Catch;
static Catch *catcher;
static char err_msg[1024], err_id[128], err_loc[600];
static int cur_line;
static const char *cur_file = "";

__attribute__((noreturn)) static void throw_error(void) {
    if (!catcher) {
        fflush(stdout);
        fprintf(stderr, "Error: %s\n", err_msg);
        exit(1);
    }
    longjmp(catcher->jb, 1);
}

__attribute__((noreturn, format(printf, 1, 2))) static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err_msg, sizeof(err_msg), fmt, ap);
    va_end(ap);
    err_id[0] = 0;
    snprintf(err_loc, sizeof(err_loc), "%s line %d", cur_file, cur_line);
    throw_error();
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "emat: out of memory\n");
        exit(1);
    }
    return p;
}
static void *xcalloc(size_t n, size_t s) {
    void *p = calloc(n ? n : 1, s ? s : 1);
    if (!p) {
        fprintf(stderr, "emat: out of memory\n");
        exit(1);
    }
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        fprintf(stderr, "emat: out of memory\n");
        exit(1);
    }
    return p;
}
static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    return memcpy(xmalloc(n), s, n);
}

// a growing text buffer
typedef struct {
    char *s;
    int n, cap;
} Buf;
static void buf_add(Buf *b, const char *s, int n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2 + 16;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void buf_str(Buf *b, const char *s) { buf_add(b, s, (int)strlen(s)); }
static void buf_ch(Buf *b, char c) { buf_add(b, &c, 1); }
__attribute__((format(printf, 2, 3))) static void buf_fmt(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof(tmp)) n = sizeof(tmp) - 1;
    buf_add(b, tmp, n);
}

// --- value memory ---------------------------------------------------------------------------

static Value *free_values;

static Value *val_alloc(int cls, int r, int c) {
    if (r < 0) r = 0;
    if (c < 0) c = 0;
    Value *v = free_values;
    if (v) free_values = *(Value **)v;
    else v = xmalloc(sizeof(Value));
    memset(v, 0, sizeof(*v));
    v->refs = 1;
    v->cls = cls;
    v->r = r;
    v->c = c;
    size_t n = (size_t)r * c;
    if (cls <= C_CHAR) v->d = n == 1 ? &v->one : xcalloc(n, sizeof(double));
    else if (cls == C_CELL) v->cell = xcalloc(n, sizeof(Value *));
    return v;
}

static Value *ref(Value *v) {
    if (v) v->refs++;
    return v;
}

static void unref(Value *v);

static void free_handle(Handle *h) {
    free(h->name);
    for (int i = 0; i < h->ncap; i++) unref(h->cap[i]);
    free(h->cap);
    free(h);
}

static void unref(Value *v) {
    if (!v || --v->refs > 0) return;
    int n = numel(v);
    if (v->cls <= C_CHAR) {
        if (v->d != &v->one) free(v->d);
    } else if (v->cls == C_CELL) {
        for (int i = 0; i < n; i++) unref(v->cell[i]);
        free(v->cell);
    } else if (v->cls == C_STRUCT) {
        for (int i = 0; i < n * v->nf; i++) unref(v->f[i]);
        for (int i = 0; i < v->nf; i++) free(v->names[i]);
        free(v->f);
        free(v->names);
    } else if (v->cls == C_FUNC) {
        free_handle(v->fh);
    }
    *(Value **)v = free_values;
    free_values = v;
}

static void set(Value **slot, Value *v) { // takes ownership of v
    Value *old = *slot;
    *slot = v;
    unref(old);
}

static Value *num(double x) {
    Value *v = val_alloc(C_DBL, 1, 1);
    v->one = x;
    return v;
}
static Value *boolean(bool b) {
    Value *v = val_alloc(C_BOOL, 1, 1);
    v->one = b;
    return v;
}
static Value *empty(void) { return val_alloc(C_DBL, 0, 0); }
static Value *mat(int r, int c) { return val_alloc(C_DBL, r, c); }

static Value *str_n(const char *s, int n) {
    Value *v = val_alloc(C_CHAR, n ? 1 : 0, n);
    for (int i = 0; i < n; i++) v->d[i] = (unsigned char)s[i];
    return v;
}
static Value *str(const char *s) { return str_n(s, (int)strlen(s)); }

static Value *new_struct(int r, int c, int nf, char **names) {
    Value *v = val_alloc(C_STRUCT, r, c);
    v->nf = nf;
    v->names = xmalloc(sizeof(char *) * (nf ? nf : 1));
    for (int i = 0; i < nf; i++) v->names[i] = xstrdup(names[i]);
    v->f = xcalloc((size_t)r * c * nf, sizeof(Value *));
    return v;
}

static Value *new_handle(Handle *h) {
    Value *v = val_alloc(C_FUNC, 1, 1);
    v->fh = h;
    return v;
}

// a copy whose elements can be changed (children are shared)
static Value *copy(const Value *v) {
    int n = numel(v);
    Value *w;
    if (v->cls == C_STRUCT) {
        w = new_struct(v->r, v->c, v->nf, v->names);
        for (int i = 0; i < n * v->nf; i++) w->f[i] = ref(v->f[i]);
        return w;
    }
    if (v->cls == C_FUNC) {
        Handle *h = xcalloc(1, sizeof(Handle));
        *h = *v->fh;
        if (h->name) h->name = xstrdup(h->name);
        h->cap = xcalloc(h->ncap, sizeof(Value *));
        for (int i = 0; i < h->ncap; i++) h->cap[i] = ref(v->fh->cap[i]);
        return new_handle(h);
    }
    w = val_alloc(v->cls, v->r, v->c);
    w->isstr = v->isstr;
    if (v->cls == C_CELL)
        for (int i = 0; i < n; i++) w->cell[i] = ref(v->cell[i]);
    else
        memcpy(w->d, v->d, sizeof(double) * n);
    return w;
}

// v, made safe to change: copied if anything else holds it
static Value *own(Value *v) {
    if (v->refs == 1) return v;
    Value *w = copy(v);
    unref(v);
    return w;
}

// the text of a char array (rows one after another), malloc'd
static char *text_of(const Value *v) {
    int n = numel(v);
    char *s = xmalloc(n + 1);
    // row by row
    int k = 0;
    for (int i = 0; i < v->r; i++)
        for (int j = 0; j < v->c; j++) s[k++] = (char)(int)v->d[i + j * v->r];
    s[k] = 0;
    return s;
}

static bool is_text(const Value *v) { return v->cls == C_CHAR && (v->r <= 1); }

// the text of a char row argument, or an error naming what it is for
static char *want_text(const Value *v, const char *what) {
    if (v->cls != C_CHAR && !(v->cls == C_DBL && is_empty(v))) fail("%s must be text", what);
    return text_of(v);
}

static double scalar_of(const Value *v, const char *what) {
    if (!is_num(v) || numel(v) < 1) fail("%s must be a number", what);
    return v->d[0];
}

static const char *class_name(const Value *v) {
    static const char *names[] = {"double", "logical", "char", "cell", "struct", "function_handle"};
    if (v->cls == C_CHAR && v->isstr) return "string";
    return names[v->cls];
}

// truth of a condition: all elements non-zero and not empty
static bool truth(const Value *v) {
    if (!is_num(v)) fail("Conditions must be numbers or logicals, not %s", class_name(v));
    int n = numel(v);
    if (n == 0) return false;
    for (int i = 0; i < n; i++) {
        if (isnan(v->d[i])) fail("NaN can't be converted to logical");
        if (v->d[i] == 0) return false;
    }
    return true;
}

// index of field name in a struct, or -1
static int field_index(const Value *s, const char *name) {
    for (int i = 0; i < s->nf; i++)
        if (!strcmp(s->names[i], name)) return i;
    return -1;
}

// adds a field to a struct (owned) and returns its index
static int add_field(Value *s, const char *name) {
    int k = field_index(s, name);
    if (k >= 0) return k;
    int n = numel(s), nf = s->nf + 1;
    Value **f = xcalloc((size_t)n * nf, sizeof(Value *));
    for (int e = 0; e < n; e++)
        for (int i = 0; i < s->nf; i++) f[e * nf + i] = s->f[e * s->nf + i];
    free(s->f);
    s->f = f;
    s->names = xrealloc(s->names, sizeof(char *) * nf);
    s->names[s->nf] = xstrdup(name);
    s->nf = nf;
    return nf - 1;
}

static Value *get_field(const Value *s, int elem, int k) {
    Value *v = s->f[elem * s->nf + k];
    return v ? ref(v) : empty();
}

// --- lexer ----------------------------------------------------------------------------------

enum {
    TK_EOF, TK_NUM, TK_STR, TK_DSTR, TK_ID, TK_END, TK_KW, TK_OP, TK_COMMA, TK_SEMI, TK_NL, TK_CMD,
};
enum {
    KW_IF = 1, KW_ELSEIF, KW_ELSE, KW_END, KW_FOR, KW_WHILE, KW_SWITCH, KW_CASE, KW_OTHERWISE, KW_BREAK,
    KW_CONTINUE, KW_RETURN, KW_FUNCTION, KW_TRY, KW_CATCH, KW_GLOBAL, KW_PERSISTENT,
};

typedef struct {
    int kind, kw;
    char op[4];
    double num;
    char *text;   // TK_STR, TK_DSTR, TK_ID; TK_CMD: words separated by '\0', ended by an empty word
    int len;      // text length (strings may hold '\0')
    int line;
    int start, end; // source offsets
    bool space;   // whitespace came before it
} Token;

typedef struct {
    const char *src;
    int pos, line;
    char stack[256];
    int depth;
    Token *toks;
    int n, cap;
    bool stmt_start;
} Lexer;

static const struct {
    const char *name;
    int kw;
} keywords[] = {
    {"if", KW_IF}, {"elseif", KW_ELSEIF}, {"else", KW_ELSE}, {"end", KW_END}, {"endif", KW_END},
    {"endfor", KW_END}, {"endwhile", KW_END}, {"endfunction", KW_END}, {"endswitch", KW_END},
    {"end_try_catch", KW_END}, {"for", KW_FOR}, {"parfor", KW_FOR}, {"while", KW_WHILE},
    {"switch", KW_SWITCH}, {"case", KW_CASE}, {"otherwise", KW_OTHERWISE}, {"break", KW_BREAK},
    {"continue", KW_CONTINUE}, {"return", KW_RETURN}, {"function", KW_FUNCTION}, {"try", KW_TRY},
    {"catch", KW_CATCH}, {"global", KW_GLOBAL}, {"persistent", KW_PERSISTENT},
};

static int keyword(const char *s, int n) {
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++)
        if ((int)strlen(keywords[i].name) == n && !memcmp(keywords[i].name, s, n)) return keywords[i].kw;
    return 0;
}

static bool ident_start(int c) { return isalpha(c) || c == '_'; }
static bool ident_char(int c) { return isalnum(c) || c == '_'; }

__attribute__((noreturn, format(printf, 2, 3))) static void lex_fail(Lexer *L, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char m[600];
    vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    snprintf(err_msg, sizeof(err_msg), "%s (line %d)", m, L->line);
    err_id[0] = 0;
    err_loc[0] = 0;
    throw_error();
}

static Token *push_tok(Lexer *L, int kind) {
    if (L->n == L->cap) {
        L->cap = L->cap * 2 + 64;
        L->toks = xrealloc(L->toks, sizeof(Token) * L->cap);
    }
    Token *t = &L->toks[L->n++];
    memset(t, 0, sizeof(*t));
    t->kind = kind;
    t->line = L->line;
    t->start = L->pos;
    return t;
}

static Token *last_tok(Lexer *L) { return L->n ? &L->toks[L->n - 1] : NULL; }

// did the last token end a value (so ' is a transpose, and space before a new value separates elements)?
static bool value_end(Lexer *L) {
    Token *t = last_tok(L);
    if (!t) return false;
    switch (t->kind) {
    case TK_NUM: case TK_STR: case TK_DSTR: case TK_ID: case TK_END: return true;
    case TK_OP:
        return !strcmp(t->op, ")") || !strcmp(t->op, "]") || !strcmp(t->op, "}") || !strcmp(t->op, "'") ||
               !strcmp(t->op, ".'");
    case TK_KW: return t->kw == KW_END && L->depth > 0;
    }
    return false;
}

static bool in_matrix(Lexer *L) { return L->depth > 0 && L->stack[L->depth - 1] != '('; }

// is the line from p on only spaces and then the given text, then only spaces?
static bool line_is(const char *p, const char *what) {
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strlen(what);
    if (strncmp(p, what, n)) return false;
    p += n;
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    return *p == '\n' || *p == 0;
}

static const char *line_start(const char *src, int pos) {
    while (pos > 0 && src[pos - 1] != '\n') pos--;
    return src + pos;
}

// skips spaces, comments and continuations; returns whether anything was skipped
static bool skip_space(Lexer *L) {
    const char *s = L->src;
    bool any = false;
    for (;;) {
        char c = s[L->pos];
        if (c == ' ' || c == '\t' || c == '\r') {
            L->pos++;
            any = true;
        } else if (c == '.' && s[L->pos + 1] == '.' && s[L->pos + 2] == '.') {
            while (s[L->pos] && s[L->pos] != '\n') L->pos++;
            if (s[L->pos] == '\n') L->pos++, L->line++;
            any = true;
        } else if ((c == '%' || c == '#') && (s[L->pos + 1] == '{') && line_is(line_start(s, L->pos), c == '%' ? "%{" : "#{")) {
            // a block comment, up to a line holding only %}
            int nest = 0;
            for (;;) {
                const char *ls = s + L->pos;
                if (line_is(ls, c == '%' ? "%{" : "#{")) nest++;
                else if (line_is(ls, c == '%' ? "%}" : "#}")) nest--;
                while (s[L->pos] && s[L->pos] != '\n') L->pos++;
                if (!s[L->pos]) break;
                L->pos++, L->line++;
                if (nest == 0) break;
            }
            any = true;
            // the block comment swallowed its newline: act as one
            if (L->depth == 0) {
                Token *t = last_tok(L);
                if (t && t->kind != TK_NL && t->kind != TK_SEMI && t->kind != TK_COMMA) push_tok(L, TK_NL);
                L->stmt_start = true;
            }
        } else if (c == '%' || (c == '#' && !in_matrix(L))) {
            while (s[L->pos] && s[L->pos] != '\n') L->pos++;
        } else {
            return any;
        }
    }
}

static void lex_string(Lexer *L, char q) {
    const char *s = L->src;
    Token *t = push_tok(L, q == '\'' ? TK_STR : TK_DSTR);
    L->pos++;
    Buf b = {0};
    for (;;) {
        char c = s[L->pos];
        if (!c || c == '\n') lex_fail(L, "The string is not closed with %c", q);
        if (c == q) {
            if (s[L->pos + 1] == q) {
                buf_ch(&b, q);
                L->pos += 2;
                continue;
            }
            L->pos++;
            break;
        }
        buf_ch(&b, c);
        L->pos++;
    }
    t = last_tok(L);
    t->text = b.s ? b.s : xstrdup("");
    t->len = b.n;
    t->end = L->pos;
}

// command syntax: "format long", "hold on", "disp hello" -> the words as text arguments
static bool lex_command(Lexer *L, int id_start, int id_end) {
    const char *s = L->src;
    int p = id_end;
    if (s[p] != ' ' && s[p] != '\t') return false;
    while (s[p] == ' ' || s[p] == '\t') p++;
    char c = s[p];
    if (!(isalnum((unsigned char)c) || c == '\'' || c == '_' || (c == '-' && isalpha((unsigned char)s[p + 1]))))
        return false;
    // "a b = 1"? "x y(1)"? keep it simple: a word, then not '=' or '('
    int q = p;
    while (ident_char((unsigned char)s[q])) q++;
    while (s[q] == ' ' || s[q] == '\t') q++;
    if (s[q] == '=' && s[q + 1] != '=') return false;
    if (s[q] == '(' && q > p && isalpha((unsigned char)c)) return false;
    Token *t = push_tok(L, TK_CMD);
    t->start = id_start;
    Buf b = {0};
    buf_add(&b, s + id_start, id_end - id_start);
    buf_ch(&b, 0);
    L->pos = p;
    for (;;) {
        while (s[L->pos] == ' ' || s[L->pos] == '\t') L->pos++;
        c = s[L->pos];
        if (!c || c == '\n' || c == ';' || c == ',' || c == '%') break;
        while ((c = s[L->pos]) && c != ' ' && c != '\t' && c != '\n' && c != ';' && c != ',' && c != '%') {
            if (c == '\'') {
                L->pos++;
                while (s[L->pos] && s[L->pos] != '\n') {
                    if (s[L->pos] == '\'') {
                        if (s[L->pos + 1] != '\'') break;
                        L->pos++;
                    }
                    buf_ch(&b, s[L->pos++]);
                }
                if (s[L->pos] == '\'') L->pos++;
            } else {
                buf_ch(&b, c);
                L->pos++;
            }
        }
        buf_ch(&b, 0);
    }
    buf_ch(&b, 0);
    t = last_tok(L);
    t->text = b.s;
    t->len = b.n;
    t->end = L->pos;
    return true;
}

static const char *const ops[] = {".^", ".*", "./", ".\\", ".'", "==", "~=", "!=", "<=", ">=", "&&", "||",
                                  "+", "-", "*", "/", "\\", "^", "'", "<", ">", "&", "|", "~", "!", "=",
                                  ":", "(", ")", "[", "]", "{", "}", ".", "@"};

static void lex(Lexer *L) {
    const char *s = L->src;
    L->stmt_start = true;
    for (;;) {
        bool space = skip_space(L);
        char c = s[L->pos];
        // inside [ ] and { }, a space between two values separates elements
        if (space && in_matrix(L) && value_end(L) && c && c != '\n' && c != ',' && c != ';' && c != ']' &&
            c != '}') {
            char d = s[L->pos + 1];
            bool sep = false;
            if (ident_start((unsigned char)c) || isdigit((unsigned char)c) || c == '\'' || c == '"' || c == '(' ||
                c == '[' || c == '{' || c == '@')
                sep = true;
            else if (c == '.' && isdigit((unsigned char)d))
                sep = true;
            else if ((c == '+' || c == '-') && d != ' ' && d != '\t' && d != '=' && d != c)
                sep = true;
            else if ((c == '~' || c == '!') && d != '=')
                sep = true;
            if (sep) push_tok(L, TK_COMMA);
        }
        if (!c) break;
        if (c == '\n') {
            L->pos++;
            if (L->depth == 0) {
                push_tok(L, TK_NL);
                L->stmt_start = true;
            } else if (in_matrix(L)) {
                push_tok(L, TK_SEMI);
            }
            L->line++;
            continue;
        }
        bool start = L->stmt_start;
        L->stmt_start = false;
        if (c == ';' || c == ',') {
            push_tok(L, c == ';' ? TK_SEMI : TK_COMMA);
            L->pos++;
            if (L->depth == 0) L->stmt_start = true;
            continue;
        }
        if (c == '\'' && !(value_end(L) && !(space && in_matrix(L)))) {
            lex_string(L, '\'');
            continue;
        }
        if (c == '"') {
            lex_string(L, '"');
            continue;
        }
        if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)s[L->pos + 1]))) {
            Token *t = push_tok(L, TK_NUM);
            int p = L->pos;
            char buf[128];
            int k = 0;
            if (c == '0' && (s[p + 1] == 'x' || s[p + 1] == 'X') && isxdigit((unsigned char)s[p + 2])) {
                p += 2;
                double v = 0;
                while (isxdigit((unsigned char)s[p])) {
                    int ch = s[p++];
                    v = v * 16 + (isdigit(ch) ? ch - '0' : (tolower(ch) - 'a' + 10));
                }
                t->num = v;
                L->pos = p;
                t->end = p;
                t->space = space;
                continue;
            }
            while (isdigit((unsigned char)s[p]) && k < 100) buf[k++] = s[p++];
            if (s[p] == '.' && !strchr("*/\\^'", s[p + 1]) && !(s[p + 1] == '.' && s[p + 2] == '.')) {
                buf[k++] = s[p++];
                while (isdigit((unsigned char)s[p]) && k < 100) buf[k++] = s[p++];
            }
            if ((s[p] == 'e' || s[p] == 'E' || s[p] == 'd' || s[p] == 'D') &&
                (isdigit((unsigned char)s[p + 1]) ||
                 ((s[p + 1] == '+' || s[p + 1] == '-') && isdigit((unsigned char)s[p + 2])))) {
                buf[k++] = 'e';
                p++;
                if (s[p] == '+' || s[p] == '-') buf[k++] = s[p++];
                while (isdigit((unsigned char)s[p]) && k < 120) buf[k++] = s[p++];
            }
            buf[k] = 0;
            if ((s[p] == 'i' || s[p] == 'j') && !ident_char((unsigned char)s[p + 1]))
                lex_fail(L, "Complex numbers are not supported");
            t = last_tok(L);
            t->num = strtod(buf, NULL);
            t->space = space;
            L->pos = p;
            t->end = p;
            continue;
        }
        if (ident_start((unsigned char)c)) {
            int p = L->pos;
            while (ident_char((unsigned char)s[p])) p++;
            int kw = keyword(s + L->pos, p - L->pos);
            // after a '.', a keyword is a field name (s.end is rare, but s.case is fine)
            Token *prev = last_tok(L);
            bool after_dot = prev && prev->kind == TK_OP && !strcmp(prev->op, ".");
            if (kw && !after_dot) {
                if (kw == KW_END && L->depth > 0) {
                    Token *t = push_tok(L, TK_END);
                    t->end = p;
                    t->space = space;
                } else {
                    Token *t = push_tok(L, TK_KW);
                    t->kw = kw;
                    t->end = p;
                    t->space = space;
                    // "else x = 1", "try x", "case 1": the rest starts a statement after these
                    if (kw == KW_ELSE || kw == KW_TRY || kw == KW_OTHERWISE) L->stmt_start = true;
                }
                L->pos = p;
                continue;
            }
            if (start && L->depth == 0 && lex_command(L, L->pos, p)) {
                last_tok(L)->space = space;
                continue;
            }
            Token *t = push_tok(L, TK_ID);
            t->text = strndup(s + L->pos, p - L->pos);
            t->len = p - L->pos;
            t->end = p;
            t->space = space;
            L->pos = p;
            continue;
        }
        const char *op = NULL;
        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
            size_t n = strlen(ops[i]);
            if (!strncmp(s + L->pos, ops[i], n)) {
                op = ops[i];
                break;
            }
        }
        if (!op) lex_fail(L, "Unexpected character '%c'", c);
        // ".'" only after a value; otherwise '.' then a string
        if (!strcmp(op, ".'") && !value_end(L)) op = ".";
        Token *t = push_tok(L, TK_OP);
        strcpy(t->op, op);
        t->space = space;
        if (!strcmp(op, "!")) strcpy(t->op, "~");
        if (!strcmp(op, "!=")) strcpy(t->op, "~=");
        L->pos += (int)strlen(op);
        t->end = L->pos;
        if (op[0] == '(' || op[0] == '[' || op[0] == '{') {
            if (L->depth >= (int)sizeof(L->stack)) lex_fail(L, "Brackets are nested too deeply");
            L->stack[L->depth++] = op[0];
        } else if (op[0] == ')' || op[0] == ']' || op[0] == '}') {
            if (L->depth > 0) L->depth--;
        }
    }
    Token *t = push_tok(L, TK_EOF);
    t->end = L->pos;
}

// --- syntax tree ----------------------------------------------------------------------------

enum {
    E_NUM, E_STR, E_IDENT, E_COLON, E_END, E_BIN, E_UN, E_POST, E_ANDAND, E_OROR, E_RANGE, E_MATRIX, E_CELL,
    E_INDEX, E_BRACE, E_FIELD, E_DYNFIELD, E_ANON, E_HANDLE,
};
enum {
    OP_ADD, OP_SUB, OP_MUL, OP_EMUL, OP_DIV, OP_EDIV, OP_LDIV, OP_ELDIV, OP_POW, OP_EPOW, OP_LT, OP_LE, OP_GT,
    OP_GE, OP_EQ, OP_NE, OP_AND, OP_OR, OP_NEG, OP_PLUS, OP_NOT, OP_CTRANS, OP_TRANS,
};

struct Expr {
    int kind, op, line;
    double num;
    char *text; // E_STR text (len bytes), E_IDENT/E_FIELD/E_HANDLE names
    int len;
    bool isstr;
    int slot;   // E_IDENT
    Expr *a, *b, *c;
    Expr **args; // E_INDEX/E_BRACE arguments; E_MATRIX/E_CELL elements row after row
    int nargs;
    int *rowlen, nrows;
    Func *fn;   // E_ANON
};

enum {
    S_EXPR, S_ASSIGN, S_MULTI, S_IF, S_FOR, S_WHILE, S_SWITCH, S_BREAK, S_CONTINUE, S_RETURN, S_TRY, S_GLOBAL,
    S_PERSISTENT, S_CMD,
};

struct Stmt {
    int kind, line;
    bool print;
    Expr *e;          // S_EXPR value, S_ASSIGN/S_MULTI right side, S_FOR range, S_WHILE/S_SWITCH subject
    Expr **lhs;       // S_ASSIGN (1), S_MULTI (NULL entries are ~)
    int nlhs;
    Expr **conds;     // S_IF conditions, S_SWITCH case values
    Stmt **blocks;    // their bodies
    int nconds;
    Stmt *els;        // S_IF else, S_SWITCH otherwise, S_TRY catch body
    Stmt *body;       // S_FOR, S_WHILE, S_TRY
    int slot;         // S_FOR variable, S_TRY catch variable (-1: none)
    int *slots, nslots; // S_GLOBAL, S_PERSISTENT
    char **words;     // S_CMD: the command and its words
    int nwords;
    Stmt *next;
};

struct Symtab {
    char **names;
    int n, cap;
};

struct Func {
    char *name;
    Symtab st;
    int nparams, *params; // slots
    bool varargin;
    int nouts, *outs;
    bool varargout;
    Stmt *body;
    Expr *expr;      // anonymous function body
    int *capfrom;    // anonymous: for each slot, the parent's slot it captures (-1: none)
    char *src;       // anonymous: its source text
    char *file;      // where it was defined (for errors), and its folder for finding other functions
    Value **persist; // persistent variables, by slot
    int npersist;
    Func *next;
};

static Func *functions; // every named function loaded so far

static int sym(Symtab *st, const char *name) {
    for (int i = 0; i < st->n; i++)
        if (!strcmp(st->names[i], name)) return i;
    if (st->n == st->cap) {
        st->cap = st->cap * 2 + 8;
        st->names = xrealloc(st->names, sizeof(char *) * st->cap);
    }
    st->names[st->n] = xstrdup(name);
    return st->n++;
}

static int sym_find(const Symtab *st, const char *name) {
    for (int i = 0; i < st->n; i++)
        if (!strcmp(st->names[i], name)) return i;
    return -1;
}

// --- parser ---------------------------------------------------------------------------------

typedef struct {
    Token *t;
    int p;
    const char *src;
    Symtab *st;
    const char *file;
    Func *funcs; // functions defined in this source, in order
    Func **funcs_tail;
} Parser;

static Token *peek(Parser *P) { return &P->t[P->p]; }
static Token *peek2(Parser *P) { return P->t[P->p].kind == TK_EOF ? &P->t[P->p] : &P->t[P->p + 1]; }
static Token *next(Parser *P) {
    Token *t = &P->t[P->p];
    if (t->kind != TK_EOF) P->p++;
    return t;
}
static bool is_op(Token *t, const char *op) { return t->kind == TK_OP && !strcmp(t->op, op); }
static bool is_kw(Token *t, int kw) { return t->kind == TK_KW && t->kw == kw; }

__attribute__((noreturn, format(printf, 2, 3))) static void parse_fail(Parser *P, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char m[600];
    vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    snprintf(err_msg, sizeof(err_msg), "%s (%s line %d)", m, P->file, peek(P)->line);
    err_id[0] = 0;
    err_loc[0] = 0;
    throw_error();
}

static const char *tok_desc(Token *t) {
    static char b[64];
    switch (t->kind) {
    case TK_EOF: return "end of file";
    case TK_NUM: return "a number";
    case TK_STR: case TK_DSTR: return "text";
    case TK_ID: snprintf(b, sizeof(b), "'%s'", t->text); return b;
    case TK_END: return "'end'";
    case TK_KW:
        for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++)
            if (keywords[i].kw == t->kw) {
                snprintf(b, sizeof(b), "'%s'", keywords[i].name);
                return b;
            }
        return "a keyword";
    case TK_OP: snprintf(b, sizeof(b), "'%s'", t->op); return b;
    case TK_COMMA: return "','";
    case TK_SEMI: return "';'";
    case TK_NL: return "end of line";
    case TK_CMD: return "a command";
    }
    return "?";
}

static void expect_op(Parser *P, const char *op) {
    if (!is_op(peek(P), op)) parse_fail(P, "Expected '%s' but found %s", op, tok_desc(peek(P)));
    next(P);
}

static Expr *new_expr(Parser *P, int kind) {
    Expr *e = xcalloc(1, sizeof(Expr));
    e->kind = kind;
    e->line = peek(P)->line;
    e->slot = -1;
    return e;
}

static Expr *parse_expr(Parser *P);

static void add_arg(Expr *e, Expr *a) {
    e->args = xrealloc(e->args, sizeof(Expr *) * (e->nargs + 1));
    e->args[e->nargs++] = a;
}

static void parse_args(Parser *P, Expr *e, const char *close) {
    if (is_op(peek(P), close)) {
        next(P);
        return;
    }
    for (;;) {
        Token *t = peek(P);
        if (is_op(t, ":") && (peek2(P)->kind == TK_COMMA || is_op(peek2(P), close))) {
            next(P);
            add_arg(e, new_expr(P, E_COLON));
        } else {
            add_arg(e, parse_expr(P));
        }
        if (peek(P)->kind == TK_COMMA) {
            next(P);
            continue;
        }
        expect_op(P, close);
        return;
    }
}

static Expr *parse_matrix(Parser *P, int kind, const char *close) {
    Expr *e = new_expr(P, kind);
    int row = 0; // elements in the current row
    for (;;) {
        Token *t = peek(P);
        if (is_op(t, close)) {
            next(P);
            break;
        }
        if (t->kind == TK_EOF) parse_fail(P, "'%s' is not closed", kind == E_MATRIX ? "[" : "{");
        if (t->kind == TK_COMMA) {
            next(P);
            continue;
        }
        if (t->kind == TK_SEMI || t->kind == TK_NL) {
            next(P);
            if (row) {
                e->rowlen = xrealloc(e->rowlen, sizeof(int) * (e->nrows + 1));
                e->rowlen[e->nrows++] = row;
                row = 0;
            }
            continue;
        }
        add_arg(e, parse_expr(P));
        row++;
    }
    if (row) {
        e->rowlen = xrealloc(e->rowlen, sizeof(int) * (e->nrows + 1));
        e->rowlen[e->nrows++] = row;
    }
    return e;
}

static Func *new_func(Parser *P, const char *name) {
    Func *f = xcalloc(1, sizeof(Func));
    f->name = xstrdup(name);
    f->file = xstrdup(P->file);
    return f;
}

static void add_param(Func *f, int slot) {
    f->params = xrealloc(f->params, sizeof(int) * (f->nparams + 1));
    f->params[f->nparams++] = slot;
}

static Expr *parse_anon(Parser *P, int start) {
    Expr *e = new_expr(P, E_ANON);
    Func *f = new_func(P, "@");
    Symtab *outer = P->st;
    P->st = &f->st;
    expect_op(P, "(");
    while (!is_op(peek(P), ")")) {
        Token *t = next(P);
        if (t->kind == TK_ID) {
            if (!strcmp(t->text, "varargin")) f->varargin = true;
            add_param(f, sym(&f->st, t->text));
        } else if (is_op(t, "~")) {
            add_param(f, sym(&f->st, "~"));
        } else {
            P->st = outer;
            parse_fail(P, "Expected a parameter name but found %s", tok_desc(t));
        }
        if (peek(P)->kind == TK_COMMA) next(P);
    }
    next(P);
    if (f->varargin) f->nparams--;
    f->expr = parse_expr(P);
    P->st = outer;
    // names in the body that are not parameters are taken from where the function is made
    f->capfrom = xmalloc(sizeof(int) * (f->st.n ? f->st.n : 1));
    for (int i = 0; i < f->st.n; i++) {
        bool param = false;
        for (int k = 0; k < f->nparams + (f->varargin ? 1 : 0); k++)
            if (f->params[k] == i) param = true;
        f->capfrom[i] = param ? -1 : sym(outer, f->st.names[i]);
    }
    int end = P->t[P->p - 1].end;
    f->src = strndup(P->src + start, end - start);
    e->fn = f;
    return e;
}

static Expr *parse_postfix(Parser *P, Expr *e) {
    for (;;) {
        Token *t = peek(P);
        if (is_op(t, "(") && !(t->space && 0)) {
            next(P);
            Expr *x = new_expr(P, E_INDEX);
            x->a = e;
            parse_args(P, x, ")");
            e = x;
        } else if (is_op(t, "{")) {
            next(P);
            Expr *x = new_expr(P, E_BRACE);
            x->a = e;
            parse_args(P, x, "}");
            e = x;
        } else if (is_op(t, ".") && peek2(P)->kind == TK_ID) {
            next(P);
            Expr *x = new_expr(P, E_FIELD);
            x->a = e;
            x->text = xstrdup(next(P)->text);
            e = x;
        } else if (is_op(t, ".") && peek2(P)->kind == TK_KW) {
            // a field named like a keyword
            next(P);
            Token *k = next(P);
            Expr *x = new_expr(P, E_FIELD);
            x->a = e;
            x->text = strndup(P->src + k->start, k->end - k->start);
            e = x;
        } else if (is_op(t, ".") && is_op(peek2(P), "(")) {
            next(P);
            next(P);
            Expr *x = new_expr(P, E_DYNFIELD);
            x->a = e;
            x->b = parse_expr(P);
            expect_op(P, ")");
            e = x;
        } else if (is_op(t, "'") || is_op(t, ".'")) {
            next(P);
            Expr *x = new_expr(P, E_POST);
            x->op = t->op[0] == '.' ? OP_TRANS : OP_CTRANS;
            x->a = e;
            e = x;
        } else {
            return e;
        }
    }
}

static Expr *parse_primary(Parser *P) {
    Token *t = peek(P);
    Expr *e;
    switch (t->kind) {
    case TK_NUM:
        next(P);
        e = new_expr(P, E_NUM);
        e->num = t->num;
        return parse_postfix(P, e);
    case TK_STR:
    case TK_DSTR:
        next(P);
        e = new_expr(P, E_STR);
        e->text = t->text;
        e->len = t->len;
        e->isstr = t->kind == TK_DSTR;
        return parse_postfix(P, e);
    case TK_ID:
        next(P);
        e = new_expr(P, E_IDENT);
        e->text = t->text;
        e->slot = sym(P->st, t->text);
        return parse_postfix(P, e);
    case TK_END:
        next(P);
        return parse_postfix(P, new_expr(P, E_END));
    case TK_OP:
        if (is_op(t, "(")) {
            next(P);
            e = parse_expr(P);
            expect_op(P, ")");
            // (c{:}) is one value; mark with a no-op unary plus? keep as is
            return parse_postfix(P, e);
        }
        if (is_op(t, "[")) {
            next(P);
            return parse_postfix(P, parse_matrix(P, E_MATRIX, "]"));
        }
        if (is_op(t, "{")) {
            next(P);
            return parse_postfix(P, parse_matrix(P, E_CELL, "}"));
        }
        if (is_op(t, "@")) {
            int start = t->start;
            next(P);
            if (is_op(peek(P), "(")) return parse_anon(P, start);
            if (peek(P)->kind != TK_ID) parse_fail(P, "Expected a function name after @");
            e = new_expr(P, E_HANDLE);
            Buf b = {0};
            buf_str(&b, next(P)->text);
            while (is_op(peek(P), ".") && peek2(P)->kind == TK_ID) {
                next(P);
                buf_ch(&b, '.');
                buf_str(&b, next(P)->text);
            }
            e->text = b.s;
            return e;
        }
        break;
    }
    parse_fail(P, "Unexpected %s", tok_desc(t));
}

static Expr *parse_unary(Parser *P);

static Expr *parse_power_operand(Parser *P) {
    Token *t = peek(P);
    if (is_op(t, "-") || is_op(t, "+") || is_op(t, "~")) {
        next(P);
        Expr *e = new_expr(P, E_UN);
        e->op = t->op[0] == '-' ? OP_NEG : t->op[0] == '+' ? OP_PLUS : OP_NOT;
        e->a = parse_power_operand(P);
        return e;
    }
    return parse_primary(P);
}

static Expr *parse_power(Parser *P) {
    Expr *e = parse_primary(P);
    for (;;) {
        Token *t = peek(P);
        if (!is_op(t, "^") && !is_op(t, ".^")) return e;
        next(P);
        Expr *x = new_expr(P, E_BIN);
        x->op = t->op[0] == '.' ? OP_EPOW : OP_POW;
        x->a = e;
        x->b = parse_power_operand(P);
        e = parse_postfix(P, x);
    }
}

static Expr *parse_unary(Parser *P) {
    Token *t = peek(P);
    if (is_op(t, "-") || is_op(t, "+") || is_op(t, "~")) {
        next(P);
        Expr *e = new_expr(P, E_UN);
        e->op = t->op[0] == '-' ? OP_NEG : t->op[0] == '+' ? OP_PLUS : OP_NOT;
        e->a = parse_unary(P);
        return e;
    }
    return parse_power(P);
}

static Expr *bin(Parser *P, int op, Expr *a, Expr *b) {
    Expr *e = new_expr(P, E_BIN);
    e->op = op;
    e->a = a;
    e->b = b;
    return e;
}

static Expr *parse_mul(Parser *P) {
    Expr *e = parse_unary(P);
    for (;;) {
        Token *t = peek(P);
        int op = is_op(t, "*") ? OP_MUL : is_op(t, ".*") ? OP_EMUL : is_op(t, "/") ? OP_DIV : is_op(t, "./") ? OP_EDIV
                 : is_op(t, "\\") ? OP_LDIV : is_op(t, ".\\") ? OP_ELDIV : -1;
        if (op < 0) return e;
        next(P);
        e = bin(P, op, e, parse_unary(P));
    }
}

static Expr *parse_add(Parser *P) {
    Expr *e = parse_mul(P);
    for (;;) {
        Token *t = peek(P);
        int op = is_op(t, "+") ? OP_ADD : is_op(t, "-") ? OP_SUB : -1;
        if (op < 0) return e;
        next(P);
        e = bin(P, op, e, parse_mul(P));
    }
}

static Expr *parse_range(Parser *P) {
    Expr *e = parse_add(P);
    if (!is_op(peek(P), ":")) return e;
    // "x(1, :)" is handled by parse_args; here ':' is between two values
    if (peek2(P)->kind == TK_COMMA || is_op(peek2(P), ")") || is_op(peek2(P), "}")) return e;
    next(P);
    Expr *r = new_expr(P, E_RANGE);
    r->a = e;
    Expr *b = parse_add(P);
    if (is_op(peek(P), ":") && !(peek2(P)->kind == TK_COMMA || is_op(peek2(P), ")"))) {
        next(P);
        r->b = b; // step
        r->c = parse_add(P);
    } else {
        r->c = b;
    }
    return r;
}

static Expr *parse_cmp(Parser *P) {
    Expr *e = parse_range(P);
    for (;;) {
        Token *t = peek(P);
        int op = is_op(t, "<") ? OP_LT : is_op(t, "<=") ? OP_LE : is_op(t, ">") ? OP_GT : is_op(t, ">=") ? OP_GE
                 : is_op(t, "==") ? OP_EQ : is_op(t, "~=") ? OP_NE : -1;
        if (op < 0) return e;
        next(P);
        e = bin(P, op, e, parse_range(P));
    }
}

static Expr *parse_and(Parser *P) {
    Expr *e = parse_cmp(P);
    while (is_op(peek(P), "&")) {
        next(P);
        e = bin(P, OP_AND, e, parse_cmp(P));
    }
    return e;
}

static Expr *parse_or(Parser *P) {
    Expr *e = parse_and(P);
    while (is_op(peek(P), "|")) {
        next(P);
        e = bin(P, OP_OR, e, parse_and(P));
    }
    return e;
}

static Expr *parse_andand(Parser *P) {
    Expr *e = parse_or(P);
    while (is_op(peek(P), "&&")) {
        next(P);
        Expr *x = new_expr(P, E_ANDAND);
        x->a = e;
        x->b = parse_or(P);
        e = x;
    }
    return e;
}

static Expr *parse_expr(Parser *P) {
    Expr *e = parse_andand(P);
    while (is_op(peek(P), "||")) {
        next(P);
        Expr *x = new_expr(P, E_OROR);
        x->a = e;
        x->b = parse_andand(P);
        e = x;
    }
    return e;
}

// --- statements -----------------------------------------------------------------------------

static Stmt *parse_block(Parser *P, const int *stops, bool top);

static Stmt *new_stmt(Parser *P, int kind) {
    Stmt *s = xcalloc(1, sizeof(Stmt));
    s->kind = kind;
    s->line = peek(P)->line;
    s->slot = -1;
    s->print = true;
    return s;
}

static bool is_sep(Token *t) { return t->kind == TK_COMMA || t->kind == TK_SEMI || t->kind == TK_NL; }

// the end of a statement: ';' turns printing off
static void end_stmt(Parser *P, Stmt *s) {
    Token *t = peek(P);
    if (t->kind == TK_SEMI) {
        s->print = false;
        next(P);
    } else if (t->kind == TK_COMMA || t->kind == TK_NL) {
        next(P);
    } else if (t->kind != TK_EOF && t->kind != TK_KW) {
        parse_fail(P, "Unexpected %s", tok_desc(t));
    }
}

static bool is_lvalue(Expr *e) {
    while (e->kind == E_INDEX || e->kind == E_BRACE || e->kind == E_FIELD || e->kind == E_DYNFIELD) e = e->a;
    return e->kind == E_IDENT;
}

// does '[' start "[a, b] = ..."?
static bool multi_assign_ahead(Parser *P) {
    int depth = 0;
    for (int i = P->p; P->t[i].kind != TK_EOF; i++) {
        Token *t = &P->t[i];
        if (t->kind == TK_OP && strchr("([{", t->op[0]) && t->op[1] == 0) depth++;
        else if (t->kind == TK_OP && strchr(")]}", t->op[0]) && t->op[1] == 0) {
            if (--depth == 0) return is_op(&P->t[i + 1], "=");
        } else if (t->kind == TK_NL && depth == 0) return false;
    }
    return false;
}

static void add_block(Stmt *s, Expr *cond, Stmt *body) {
    s->conds = xrealloc(s->conds, sizeof(Expr *) * (s->nconds + 1));
    s->blocks = xrealloc(s->blocks, sizeof(Stmt *) * (s->nconds + 1));
    s->conds[s->nconds] = cond;
    s->blocks[s->nconds++] = body;
}

static void expect_end(Parser *P, const char *what, int line) {
    if (!is_kw(peek(P), KW_END)) {
        snprintf(err_msg, sizeof(err_msg), "This '%s' (%s line %d) has no matching 'end'", what, P->file, line);
        err_id[0] = 0;
        err_loc[0] = 0;
        throw_error();
    }
    next(P);
}

static void parse_function(Parser *P);

static Stmt *parse_stmt(Parser *P) {
    Token *t = peek(P);
    Stmt *s;
    if (t->kind == TK_KW) {
        int line = t->line;
        switch (t->kw) {
        case KW_IF: {
            next(P);
            s = new_stmt(P, S_IF);
            static const int stops[] = {KW_ELSEIF, KW_ELSE, KW_END, 0};
            Expr *c = parse_expr(P);
            add_block(s, c, parse_block(P, stops, false));
            for (;;) {
                if (is_kw(peek(P), KW_ELSEIF)) {
                    next(P);
                    c = parse_expr(P);
                    add_block(s, c, parse_block(P, stops, false));
                } else if (is_kw(peek(P), KW_ELSE)) {
                    next(P);
                    static const int stops2[] = {KW_END, 0};
                    s->els = parse_block(P, stops2, false);
                } else {
                    break;
                }
            }
            expect_end(P, "if", line);
            s->line = line;
            end_stmt(P, s);
            return s;
        }
        case KW_FOR: {
            next(P);
            s = new_stmt(P, S_FOR);
            bool paren = is_op(peek(P), "(");
            if (paren) next(P);
            if (peek(P)->kind != TK_ID) parse_fail(P, "Expected a loop variable after 'for'");
            s->slot = sym(P->st, next(P)->text);
            expect_op(P, "=");
            s->e = parse_expr(P);
            if (paren) expect_op(P, ")");
            static const int stops[] = {KW_END, 0};
            s->body = parse_block(P, stops, false);
            expect_end(P, "for", line);
            s->line = line;
            end_stmt(P, s);
            return s;
        }
        case KW_WHILE: {
            next(P);
            s = new_stmt(P, S_WHILE);
            s->e = parse_expr(P);
            static const int stops[] = {KW_END, 0};
            s->body = parse_block(P, stops, false);
            expect_end(P, "while", line);
            s->line = line;
            end_stmt(P, s);
            return s;
        }
        case KW_SWITCH: {
            next(P);
            s = new_stmt(P, S_SWITCH);
            s->e = parse_expr(P);
            static const int stops[] = {KW_CASE, KW_OTHERWISE, KW_END, 0};
            while (is_sep(peek(P))) next(P);
            for (;;) {
                if (is_kw(peek(P), KW_CASE)) {
                    next(P);
                    Expr *c = parse_expr(P);
                    add_block(s, c, parse_block(P, stops, false));
                } else if (is_kw(peek(P), KW_OTHERWISE)) {
                    next(P);
                    s->els = parse_block(P, stops, false);
                } else {
                    break;
                }
            }
            expect_end(P, "switch", line);
            s->line = line;
            end_stmt(P, s);
            return s;
        }
        case KW_TRY: {
            next(P);
            s = new_stmt(P, S_TRY);
            static const int stops[] = {KW_CATCH, KW_END, 0};
            s->body = parse_block(P, stops, false);
            if (is_kw(peek(P), KW_CATCH)) {
                Token *c = next(P);
                Token *v = peek(P);
                if (v->kind == TK_ID && v->line == c->line &&
                    (is_sep(peek2(P)) || peek2(P)->kind == TK_EOF)) {
                    s->slot = sym(P->st, v->text);
                    next(P);
                } else if (v->kind == TK_CMD && v->line == c->line) {
                    // "catch err" lexed as a command with no words
                    if (v->text[strlen(v->text) + 1] == 0) {
                        s->slot = sym(P->st, v->text);
                        next(P);
                    }
                }
                static const int stops2[] = {KW_END, 0};
                s->els = parse_block(P, stops2, false);
            }
            expect_end(P, "try", line);
            s->line = line;
            end_stmt(P, s);
            return s;
        }
        case KW_BREAK:
        case KW_CONTINUE:
        case KW_RETURN:
            next(P);
            s = new_stmt(P, t->kw == KW_BREAK ? S_BREAK : t->kw == KW_CONTINUE ? S_CONTINUE : S_RETURN);
            s->line = line;
            end_stmt(P, s);
            return s;
        case KW_GLOBAL:
        case KW_PERSISTENT: {
            next(P);
            s = new_stmt(P, t->kw == KW_GLOBAL ? S_GLOBAL : S_PERSISTENT);
            while (peek(P)->kind == TK_ID) {
                s->slots = xrealloc(s->slots, sizeof(int) * (s->nslots + 1));
                s->slots[s->nslots++] = sym(P->st, next(P)->text);
            }
            end_stmt(P, s);
            return s;
        }
        default: parse_fail(P, "Unexpected %s", tok_desc(t));
        }
    }
    if (t->kind == TK_CMD) {
        next(P);
        s = new_stmt(P, S_CMD);
        s->line = t->line;
        for (const char *w = t->text; *w; w += strlen(w) + 1) {
            s->words = xrealloc(s->words, sizeof(char *) * (s->nwords + 1));
            s->words[s->nwords++] = xstrdup(w);
        }
        // "x" alone would not be a command; but "clear x" may name a variable we know
        end_stmt(P, s);
        return s;
    }
    if (is_op(t, "[") && multi_assign_ahead(P)) {
        next(P);
        s = new_stmt(P, S_MULTI);
        while (!is_op(peek(P), "]")) {
            Expr *e = NULL;
            if (is_op(peek(P), "~") && (peek2(P)->kind == TK_COMMA || is_op(peek2(P), "]"))) {
                next(P);
            } else {
                e = parse_postfix(P, parse_primary(P));
                if (!is_lvalue(e)) parse_fail(P, "Only variables can be assigned to");
            }
            s->lhs = xrealloc(s->lhs, sizeof(Expr *) * (s->nlhs + 1));
            s->lhs[s->nlhs++] = e;
            if (peek(P)->kind == TK_COMMA) next(P);
        }
        next(P);
        expect_op(P, "=");
        s->e = parse_expr(P);
        end_stmt(P, s);
        return s;
    }
    Expr *e = parse_expr(P);
    if (is_op(peek(P), "=")) {
        if (!is_lvalue(e)) parse_fail(P, "The left side of '=' must be a variable");
        next(P);
        s = new_stmt(P, S_ASSIGN);
        s->line = t->line;
        s->lhs = xmalloc(sizeof(Expr *));
        s->lhs[0] = e;
        s->nlhs = 1;
        s->e = parse_expr(P);
        end_stmt(P, s);
        return s;
    }
    s = new_stmt(P, S_EXPR);
    s->line = t->line;
    s->e = e;
    end_stmt(P, s);
    return s;
}

static Stmt *parse_block(Parser *P, const int *stops, bool top) {
    Stmt *head = NULL, **tail = &head;
    for (;;) {
        Token *t = peek(P);
        if (is_sep(t)) {
            next(P);
            continue;
        }
        if (t->kind == TK_EOF) return head;
        if (t->kind == TK_KW) {
            for (const int *k = stops; *k; k++)
                if (t->kw == *k) return head;
            if (t->kw == KW_FUNCTION) {
                if (!top) return head;
                parse_function(P);
                continue;
            }
            if (t->kw == KW_END || t->kw == KW_ELSE || t->kw == KW_ELSEIF || t->kw == KW_CASE ||
                t->kw == KW_OTHERWISE || t->kw == KW_CATCH)
                parse_fail(P, "Unexpected %s", tok_desc(t));
        }
        Stmt *s = parse_stmt(P);
        *tail = s;
        tail = &s->next;
    }
}

static void parse_function(Parser *P) {
    int line = peek(P)->line;
    next(P); // function
    char *outs[64];
    int nouts = 0;
    if (is_op(peek(P), "[")) {
        next(P);
        while (!is_op(peek(P), "]")) {
            Token *t = next(P);
            if (t->kind == TK_ID) {
                if (nouts < 64) outs[nouts++] = t->text;
            } else if (t->kind != TK_COMMA) {
                parse_fail(P, "Expected an output name but found %s", tok_desc(t));
            }
        }
        next(P);
        expect_op(P, "=");
    } else if (peek(P)->kind == TK_ID && is_op(peek2(P), "=")) {
        outs[nouts++] = next(P)->text;
        next(P);
    }
    Token *nt = peek(P);
    if (nt->kind != TK_ID && nt->kind != TK_CMD) parse_fail(P, "Expected a function name");
    next(P);
    Func *f = new_func(P, nt->text);
    Symtab *outer = P->st;
    P->st = &f->st;
    for (int i = 0; i < nouts; i++) {
        f->outs = xrealloc(f->outs, sizeof(int) * (f->nouts + 1));
        f->outs[f->nouts++] = sym(&f->st, outs[i]);
        if (!strcmp(outs[i], "varargout") && i == nouts - 1) f->varargout = true;
    }
    if (f->varargout) f->nouts--;
    if (is_op(peek(P), "(")) {
        next(P);
        while (!is_op(peek(P), ")")) {
            Token *t = next(P);
            if (t->kind == TK_ID) {
                if (!strcmp(t->text, "varargin")) f->varargin = true;
                add_param(f, sym(&f->st, t->text));
            } else if (is_op(t, "~")) {
                add_param(f, sym(&f->st, "~"));
            } else if (t->kind != TK_COMMA) {
                parse_fail(P, "Expected a parameter name but found %s", tok_desc(t));
            }
        }
        next(P);
    }
    if (f->varargin) f->nparams--;
    static const int stops[] = {KW_END, 0};
    f->body = parse_block(P, stops, false);
    if (is_kw(peek(P), KW_END)) next(P);
    else if (peek(P)->kind != TK_EOF && !is_kw(peek(P), KW_FUNCTION)) {
        snprintf(err_msg, sizeof(err_msg), "Function '%s' (%s line %d) is not ended", f->name, P->file, line);
        err_loc[0] = 0;
        throw_error();
    }
    P->st = outer;
    *P->funcs_tail = f;
    P->funcs_tail = &f->next;
}

// parses source text; script statements use symbol table st
static Stmt *parse_source(const char *src, const char *file, Symtab *st, Func **funcs) {
    Lexer L = {0};
    L.src = src;
    L.line = 1;
    lex(&L);
    Parser P = {0};
    P.t = L.toks;
    P.src = src;
    P.st = st;
    P.file = file;
    P.funcs_tail = &P.funcs;
    static const int stops[] = {0};
    Stmt *body = parse_block(&P, stops, true);
    if (peek(&P)->kind != TK_EOF) parse_fail(&P, "Unexpected %s", tok_desc(peek(&P)));
    *funcs = P.funcs;
    return body;
}

// parses one expression (for str2func, input and str2num)
static Expr *parse_expr_text(const char *src, Symtab *st) {
    Lexer L = {0};
    L.src = src;
    L.line = 1;
    lex(&L);
    Parser P = {0};
    P.t = L.toks;
    P.src = src;
    P.st = st;
    P.file = "input";
    P.funcs_tail = &P.funcs;
    while (is_sep(peek(&P))) next(&P);
    Expr *e = parse_expr(&P);
    while (is_sep(peek(&P))) next(&P);
    if (peek(&P)->kind != TK_EOF) parse_fail(&P, "Unexpected %s", tok_desc(peek(&P)));
    return e;
}

// --- arrays: shapes, elements, indexing -----------------------------------------------------

// gives v (owned) new dimensions, keeping elements at their (row, column) and filling the rest
static void resize(Value *v, int r, int c) {
    if (r == v->r && c == v->c) return;
    size_t n = (size_t)r * c;
    if (v->cls <= C_CHAR) {
        double *d = n == 1 ? &v->one : xcalloc(n, sizeof(double));
        double keep = v->d == &v->one ? v->one : 0;
        for (int j = 0; j < v->c && j < c; j++)
            for (int i = 0; i < v->r && i < r; i++) {
                double x = v->d == &v->one ? keep : v->d[i + j * v->r];
                if (d == &v->one) v->one = x;
                else d[i + j * r] = x;
            }
        if (v->d != &v->one) free(v->d);
        v->d = d;
    } else if (v->cls == C_CELL) {
        Value **d = xcalloc(n, sizeof(Value *));
        for (int j = 0; j < v->c; j++)
            for (int i = 0; i < v->r; i++) {
                Value *x = v->cell[i + j * v->r];
                if (i < r && j < c) d[i + j * r] = x;
                else unref(x);
            }
        free(v->cell);
        v->cell = d;
    } else if (v->cls == C_STRUCT) {
        int nf = v->nf;
        Value **f = xcalloc(n * nf, sizeof(Value *));
        for (int j = 0; j < v->c; j++)
            for (int i = 0; i < v->r; i++)
                for (int k = 0; k < nf; k++) {
                    Value *x = v->f[(i + j * v->r) * nf + k];
                    if (i < r && j < c) f[(i + j * r) * nf + k] = x;
                    else unref(x);
                }
        free(v->f);
        v->f = f;
    } else {
        fail("Function handles can't be resized");
    }
    v->r = r;
    v->c = c;
}

// copies element si of src into element di of dst (same class; struct fields matched by name)
static void elem_copy(Value *dst, int di, const Value *src, int si) {
    if (dst->cls <= C_CHAR) {
        dst->d[di] = src->d[si];
    } else if (dst->cls == C_CELL) {
        set(&dst->cell[di], ref(src->cell[si]));
    } else if (dst->cls == C_STRUCT) {
        for (int k = 0; k < dst->nf; k++) {
            int sk = dst == src ? k : field_index(src, dst->names[k]);
            set(&dst->f[di * dst->nf + k], sk >= 0 ? ref(src->f[si * src->nf + sk]) : NULL);
        }
    }
}

// an empty value of the same kind as v (a struct keeps its fields)
static Value *like(const Value *v, int r, int c) {
    if (v->cls == C_STRUCT) return new_struct(r, c, v->nf, v->names);
    if (v->cls == C_FUNC) fail("Function handles can't be put in arrays; use a cell array");
    Value *w = val_alloc(v->cls, r, c);
    w->isstr = v->isstr;
    return w;
}

typedef struct {
    int *at; // 0-based positions
    int n;
    bool colon;
    int r, c; // shape of the index value
    bool logical;
} Idx;

static void idx_free(Idx *x) { free(x->at); }

// turns an index value (NULL: ':') into positions within extent
static void make_idx(const Value *v, int extent, Idx *x) {
    memset(x, 0, sizeof(*x));
    if (!v) {
        x->colon = true;
        x->n = extent;
        x->at = xmalloc(sizeof(int) * (extent ? extent : 1));
        for (int i = 0; i < extent; i++) x->at[i] = i;
        x->r = extent;
        x->c = 1;
        return;
    }
    if (v->cls == C_CHAR && is_text(v) && numel(v) == 1 && v->d[0] == ':') { // x(':')
        make_idx(NULL, extent, x);
        return;
    }
    if (!is_num(v)) fail("Indices must be numbers or logicals, not %s", class_name(v));
    int n = numel(v);
    x->r = v->r;
    x->c = v->c;
    if (v->cls == C_BOOL) {
        x->logical = true;
        x->at = xmalloc(sizeof(int) * (n ? n : 1));
        for (int i = 0; i < n; i++)
            if (v->d[i] != 0) x->at[x->n++] = i;
        return;
    }
    x->n = n;
    x->at = xmalloc(sizeof(int) * (n ? n : 1));
    for (int i = 0; i < n; i++) {
        double d = v->d[i];
        if (d != floor(d) || d < 1) {
            idx_free(x);
            if (d != floor(d)) fail("Array indices must be positive integers or logical values (not %g)", d);
            fail("Array indices must be positive integers or logical values (not %g)", d);
        }
        if (d > 2147483647.0) fail("Index %g is too large", d);
        x->at[i] = (int)d - 1;
    }
}

static int idx_max(const Idx *x) {
    int m = -1;
    for (int i = 0; i < x->n; i++)
        if (x->at[i] > m) m = x->at[i];
    return m;
}

// v(idx...) as a new value
static Value *index_get(const Value *v, int nidx, Value **idx) {
    if (nidx == 0) return ref((Value *)v);
    if (v->cls == C_FUNC) fail("Function handles can't be indexed");
    if (nidx == 1) {
        int n = numel(v);
        Idx x;
        make_idx(idx[0], n, &x);
        int m = idx_max(&x);
        if (m >= n) {
            idx_free(&x);
            fail("Index exceeds the number of array elements. Index must not exceed %d", n);
        }
        int r, c;
        if (x.colon) r = x.n, c = 1;
        else if (x.logical) {
            if (v->r == 1 && x.r <= 1) r = 1, c = x.n;
            else r = x.n, c = 1;
        } else if (is_vec(v) && !is_scalar(v) && (x.r == 1 || x.c == 1)) {
            if (v->r == 1) r = 1, c = x.n;
            else r = x.n, c = 1;
        } else {
            r = x.r, c = x.c;
        }
        Value *w = like(v, r, c);
        if (v->cls <= C_CHAR) {
            for (int i = 0; i < x.n; i++) w->d[i] = v->d[x.at[i]];
        } else {
            for (int i = 0; i < x.n; i++) elem_copy(w, i, v, x.at[i]);
        }
        idx_free(&x);
        return w;
    }
    for (int k = 2; k < nidx; k++) {
        Idx x;
        make_idx(idx[k], 1, &x);
        bool ok = idx_max(&x) <= 0;
        idx_free(&x);
        if (!ok) fail("Index in position %d exceeds array bounds (must not exceed 1)", k + 1);
    }
    Idx ri, ci;
    make_idx(idx[0], v->r, &ri);
    make_idx(idx[1], v->c, &ci);
    if (idx_max(&ri) >= v->r || idx_max(&ci) >= v->c) {
        bool rows = idx_max(&ri) >= v->r;
        int lim = rows ? v->r : v->c;
        idx_free(&ri);
        idx_free(&ci);
        fail("Index in position %d exceeds array bounds (must not exceed %d)", rows ? 1 : 2, lim);
    }
    Value *w = like(v, ri.n, ci.n);
    for (int j = 0; j < ci.n; j++)
        for (int i = 0; i < ri.n; i++) {
            int si = ri.at[i] + ci.at[j] * v->r, di = i + j * ri.n;
            if (v->cls <= C_CHAR) w->d[di] = v->d[si];
            else elem_copy(w, di, v, si);
        }
    idx_free(&ri);
    idx_free(&ci);
    return w;
}

static Value *to_class(Value *v, int cls) { // owned in, owned out (numeric classes only)
    v = own(v);
    v->cls = cls;
    if (cls != C_CHAR) v->isstr = 0;
    return v;
}

// deletes elements: v(idx) = []
static void index_delete(Value **loc, int nidx, Value **idx) {
    Value *v = *loc;
    if (nidx == 1) {
        int n = numel(v);
        Idx x;
        make_idx(idx[0], n, &x);
        if (idx_max(&x) >= n) {
            idx_free(&x);
            fail("Index exceeds the number of array elements (%d)", n);
        }
        char *del = xcalloc(n, 1);
        for (int i = 0; i < x.n; i++) del[x.at[i]] = 1;
        int keep = 0;
        for (int i = 0; i < n; i++) keep += !del[i];
        Value *w = x.colon ? like(v, 0, 0) : (v->c == 1 && v->r != 1) ? like(v, keep, 1) : like(v, 1, keep);
        for (int i = 0, k = 0; i < n; i++)
            if (!del[i]) elem_copy(w, k++, v, i);
        free(del);
        idx_free(&x);
        set(loc, w);
        return;
    }
    Idx ri, ci;
    make_idx(idx[0], v->r, &ri);
    make_idx(idx[1], v->c, &ci);
    bool all_rows = ri.colon || ri.n >= v->r, all_cols = ci.colon || ci.n >= v->c;
    if (all_rows) {
        // check that the rows really are all of them
        char *seen = xcalloc(v->r + 1, 1);
        int distinct = 0;
        for (int i = 0; i < ri.n; i++)
            if (ri.at[i] < v->r && !seen[ri.at[i]]) seen[ri.at[i]] = 1, distinct++;
        free(seen);
        all_rows = distinct == v->r;
    }
    if (!all_rows && !all_cols) {
        idx_free(&ri);
        idx_free(&ci);
        fail("A null assignment can have only one non-colon index");
    }
    Idx *x = all_rows ? &ci : &ri;
    int ext = all_rows ? v->c : v->r;
    if (idx_max(x) >= ext) {
        idx_free(&ri);
        idx_free(&ci);
        fail("Index exceeds matrix dimensions");
    }
    char *del = xcalloc(ext, 1);
    for (int i = 0; i < x->n; i++) del[x->at[i]] = 1;
    int keep = 0;
    for (int i = 0; i < ext; i++) keep += !del[i];
    Value *w = all_rows ? like(v, v->r, keep) : like(v, keep, v->c);
    for (int j = 0, dj = 0; j < v->c; j++) {
        if (all_rows && del[j]) continue;
        for (int i = 0, di = 0; i < v->r; i++) {
            if (!all_rows && del[i]) continue;
            elem_copy(w, di + dj * w->r, v, i + j * v->r);
            di++;
        }
        dj++;
    }
    free(del);
    idx_free(&ri);
    idx_free(&ci);
    set(loc, w);
}

// makes *loc ready to take elements of class cls by index assignment
static void prepare_target(Value **loc, const Value *rhs, bool brace) {
    Value *v = *loc;
    if (brace) {
        if (!v || (is_num(v) && is_empty(v))) set(loc, val_alloc(C_CELL, 0, 0));
        else if (v->cls != C_CELL) fail("Brace indexing is only for cell arrays, not %s", class_name(v));
        return;
    }
    if (!v) {
        *loc = like(rhs->cls == C_FUNC ? (fail("Function handles can't be put in arrays; use a cell array"), rhs)
                                       : rhs, 0, 0);
        return;
    }
    if (is_num(v) && is_num(rhs)) {
        if (v->cls == C_BOOL && rhs->cls != C_BOOL) *loc = to_class(v, C_DBL);
        else if (v->cls == C_DBL && is_empty(v) && rhs->cls == C_CHAR) {
            *loc = to_class(v, C_CHAR);
            (*loc)->isstr = rhs->isstr;
        }
        return;
    }
    if (is_num(v) && is_empty(v) && (rhs->cls == C_CELL || rhs->cls == C_STRUCT)) {
        Value *w = like(rhs, v->r, v->c);
        set(loc, w);
        return;
    }
    if (v->cls == rhs->cls && v->cls != C_FUNC) return;
    if (v->cls == C_CELL) fail("Conversion to cell from %s is not possible; use {} or put the value in a cell", class_name(rhs));
    fail("Conversion to %s from %s is not possible", class_name(v), class_name(rhs));
}

// grows *loc (owned, unshared) so that position(s) exist; returns false if linear growth is impossible
static void grow_for(Value **loc, int nidx, Idx *ri, Idx *ci) {
    Value *v = *loc;
    if (nidx == 1) {
        int m = idx_max(ri) + 1;
        if (m <= numel(v)) return;
        if (is_empty(v) && v->r <= 1 && v->c <= 1) resize(v, 1, m);
        else if (v->r == 0) resize(v, 1, m);
        else if (v->r == 1) resize(v, 1, m);
        else if (v->c == 1) resize(v, m, 1);
        else fail("A matrix can't grow through a linear index (A(I) = X with I beyond numel(A))");
        return;
    }
    int r = idx_max(ri) + 1, c = idx_max(ci) + 1;
    if (r < v->r) r = v->r;
    if (c < v->c) c = v->c;
    resize(v, r, c);
}

// *loc(idx...) = rhs   (or *loc{idx...} = rhs)
static void index_set(Value **loc, int nidx, Value **idx, Value *rhs, bool brace) {
    if (nidx == 0) fail("An index is needed: x() = ... is not valid");
    if (!brace && *loc && rhs->cls == C_DBL && rhs->r == 0 && rhs->c == 0) {
        index_delete(loc, nidx, idx);
        return;
    }
    prepare_target(loc, rhs, brace);
    if (!brace && (*loc)->cls == C_STRUCT && rhs->cls == C_STRUCT) {
        if ((*loc)->refs > 1) *loc = own(*loc);
        for (int k = 0; k < rhs->nf; k++) add_field(*loc, rhs->names[k]);
    }
    if ((*loc)->refs > 1) *loc = own(*loc);
    Value *v = *loc;
    Idx ri, ci;
    if (nidx == 1) {
        make_idx(idx[0], numel(v), &ri);
        if (ri.colon && numel(v) == 0) { // x(:) = ... on nothing
            idx_free(&ri);
            make_idx(NULL, brace ? 1 : numel(rhs), &ri);
        }
        memset(&ci, 0, sizeof(ci));
    } else {
        for (int k = 2; k < nidx; k++) {
            Idx x;
            make_idx(idx[k], 1, &x);
            bool ok = idx_max(&x) <= 0;
            idx_free(&x);
            if (!ok) fail("Only 2-D arrays are supported");
        }
        int er = v->r, ec = v->c;
        // A(:, j) = column on an empty A: the colon takes the size of the right side
        if (idx[0] == NULL && er == 0) er = brace ? 1 : (is_vec(rhs) && idx[1] != NULL ? numel(rhs) : rhs->r);
        if (idx[1] == NULL && ec == 0) ec = brace ? 1 : (is_vec(rhs) && idx[0] != NULL ? numel(rhs) : rhs->c);
        make_idx(idx[0], er, &ri);
        make_idx(idx[1], ec, &ci);
    }
    int count = nidx == 1 ? ri.n : ri.n * ci.n;
    if (brace) {
        if (count != 1) {
            idx_free(&ri);
            idx_free(&ci);
            fail("Brace assignment must name exactly one cell (it names %d)", count);
        }
    } else if (numel(rhs) != count && numel(rhs) != 1) {
        idx_free(&ri);
        idx_free(&ci);
        fail("Unable to assign %d elements to %d positions: the sizes must match", numel(rhs), count);
    }
    grow_for(loc, nidx, &ri, &ci);
    v = *loc;
    bool one = numel(rhs) == 1;
    for (int k = 0; k < count; k++) {
        int di = nidx == 1 ? ri.at[k] : ri.at[k % ri.n] + ci.at[k / ri.n] * v->r;
        if (brace) set(&v->cell[di], ref(rhs));
        else if (v->cls <= C_CHAR) v->d[di] = rhs->d[one ? 0 : k];
        else elem_copy(v, di, rhs, one ? 0 : k);
    }
    idx_free(&ri);
    if (nidx > 1) idx_free(&ci);
}

// the single position named by idx in *loc, growing it (for s(2).x = ..., c{3}(2) = ...)
static int locate(Value **loc, int nidx, Value **idx, int cls) {
    if (!*loc || (is_num(*loc) && is_empty(*loc))) {
        set(loc, cls == C_STRUCT ? new_struct(0, 0, 0, NULL) : val_alloc(cls, 0, 0));
    }
    if ((*loc)->cls != cls) fail(cls == C_CELL ? "Brace indexing is only for cell arrays, not %s" :
                                 "Field assignment needs a struct, not %s", class_name(*loc));
    if ((*loc)->refs > 1) *loc = own(*loc);
    Idx ri, ci;
    if (nidx == 1) {
        make_idx(idx[0], numel(*loc), &ri);
        memset(&ci, 0, sizeof(ci));
    } else {
        make_idx(idx[0], (*loc)->r, &ri);
        make_idx(nidx > 1 ? idx[1] : NULL, (*loc)->c, &ci);
    }
    int count = nidx == 1 ? ri.n : ri.n * ci.n;
    if (count != 1) {
        idx_free(&ri);
        idx_free(&ci);
        fail("This assignment must name exactly one element (it names %d)", count);
    }
    grow_for(loc, nidx, &ri, &ci);
    int at = nidx == 1 ? ri.at[0] : ri.at[0] + ci.at[0] * (*loc)->r;
    idx_free(&ri);
    if (nidx > 1) idx_free(&ci);
    return at;
}

// --- concatenation --------------------------------------------------------------------------

static Value *concat(Value **vs, int n, bool horiz) {
    // leave out empties, unless everything is empty
    int keep = 0, cls = -1;
    bool any_char = false, all_bool = true, any_str = false, any_cell = false, any_struct = false;
    for (int i = 0; i < n; i++) {
        Value *v = vs[i];
        if (v->cls == C_CHAR) any_char = true, any_str |= v->isstr;
        if (v->cls != C_BOOL) all_bool = false;
        if (v->cls == C_CELL) any_cell = true;
        if (v->cls == C_STRUCT) any_struct = true;
    }
    if (any_cell) cls = C_CELL;
    else if (any_struct) cls = C_STRUCT;
    else if (any_char) cls = C_CHAR;
    else if (all_bool && n) cls = C_BOOL;
    else cls = C_DBL;
    Value **use = xmalloc(sizeof(Value *) * (n ? n : 1));
    for (int i = 0; i < n; i++) {
        Value *v = vs[i];
        if (v->cls == C_FUNC) {
            if (n == 1) {
                free(use);
                return ref(v);
            }
            fail("Function handles can't be concatenated; use a cell array");
        }
        if (is_empty(v) && !(v->cls == C_CELL && cls == C_CELL && 0)) continue;
        if (cls == C_CELL && v->cls != C_CELL) {
            Value *c = val_alloc(C_CELL, 1, 1);
            c->cell[0] = ref(v);
            use[keep++] = c;
            continue;
        }
        if (cls == C_STRUCT && v->cls != C_STRUCT) fail("Structs can only be concatenated with structs");
        use[keep++] = ref(v);
    }
    if (keep == 0) {
        free(use);
        Value *w = val_alloc(cls == C_STRUCT ? C_DBL : cls, 0, 0);
        if (cls == C_CHAR) w->isstr = any_str;
        if (cls == C_STRUCT) {
            for (int i = 0; i < n; i++)
                if (vs[i]->cls == C_STRUCT) {
                    unref(w);
                    return new_struct(0, 0, vs[i]->nf, vs[i]->names);
                }
        }
        return w;
    }
    if (keep == 1 && use[0]->cls == cls) {
        Value *w = use[0];
        free(use);
        if (cls == C_CHAR && any_str && !w->isstr) {
            w = own(w);
            w->isstr = 1;
        }
        return w;
    }
    int R = 0, C = 0;
    for (int i = 0; i < keep; i++) {
        Value *v = use[i];
        if (horiz) {
            if (i && v->r != R) fail("Dimensions of arrays being concatenated are not consistent (%d rows and %d rows)", R, v->r);
            R = v->r;
            C += v->c;
        } else {
            if (i && v->c != C) fail("Dimensions of arrays being concatenated are not consistent (%d columns and %d columns)", C, v->c);
            C = v->c;
            R += v->r;
        }
    }
    Value *w;
    if (cls == C_STRUCT) {
        w = new_struct(R, C, use[0]->nf, use[0]->names);
        for (int i = 1; i < keep; i++)
            for (int k = 0; k < use[i]->nf; k++) add_field(w, use[i]->names[k]);
    } else {
        w = val_alloc(cls, R, C);
        w->isstr = any_str;
    }
    int off = 0;
    for (int i = 0; i < keep; i++) {
        Value *v = use[i];
        for (int j = 0; j < v->c; j++)
            for (int k = 0; k < v->r; k++) {
                int di = horiz ? k + (off + j) * R : (off + k) + j * R;
                if (cls <= C_CHAR) w->d[di] = v->d[k + j * v->r];
                else elem_copy(w, di, v, k + j * v->r);
            }
        off += horiz ? v->c : v->r;
        unref(v);
    }
    free(use);
    return w;
}

static Value *transpose(const Value *v) {
    if (v->cls == C_FUNC) return ref((Value *)v);
    Value *w = like(v, v->c, v->r);
    for (int j = 0; j < v->c; j++)
        for (int i = 0; i < v->r; i++) {
            if (v->cls <= C_CHAR) w->d[j + i * v->c] = v->d[i + j * v->r];
            else elem_copy(w, j + i * v->c, v, i + j * v->r);
        }
    return w;
}

// --- arithmetic -----------------------------------------------------------------------------

static Value *num2str_value(const Value *v);

static void need_numeric(const Value *v, const char *op) {
    if (!is_num(v)) fail("Operator '%s' is not defined for %s values", op, class_name(v));
}

static const char *op_name(int op) {
    static const char *n[] = {"+", "-", "*", ".*", "/", "./", "\\", ".\\", "^", ".^", "<", "<=", ">", ">=",
                              "==", "~=", "&", "|", "-", "+", "~", "'", ".'"};
    return n[op];
}

static double elem_op(int op, double a, double b) {
    switch (op) {
    case OP_ADD: return a + b;
    case OP_SUB: return a - b;
    case OP_MUL: case OP_EMUL: return a * b;
    case OP_DIV: case OP_EDIV: return a / b;
    case OP_LDIV: case OP_ELDIV: return b / a;
    case OP_POW: case OP_EPOW: return pow(a, b);
    case OP_LT: return a < b;
    case OP_LE: return a <= b;
    case OP_GT: return a > b;
    case OP_GE: return a >= b;
    case OP_EQ: return a == b;
    case OP_NE: return a != b;
    case OP_AND: return a != 0 && b != 0;
    case OP_OR: return a != 0 || b != 0;
    }
    return 0;
}

// elementwise a op b with implicit expansion of singleton dimensions
static Value *elementwise(int op, const Value *a, const Value *b) {
    need_numeric(a, op_name(op));
    need_numeric(b, op_name(op));
    if ((op == OP_AND || op == OP_OR) ) {
        for (int i = 0; i < numel(a); i++) if (isnan(a->d[i])) fail("NaN can't be converted to logical");
        for (int i = 0; i < numel(b); i++) if (isnan(b->d[i])) fail("NaN can't be converted to logical");
    }
    int r, c;
    if (a->r == b->r) r = a->r;
    else if (a->r == 1) r = b->r;
    else if (b->r == 1) r = a->r;
    else fail("Arrays have incompatible sizes for this operation (%dx%d and %dx%d)", a->r, a->c, b->r, b->c);
    if (a->c == b->c) c = a->c;
    else if (a->c == 1) c = b->c;
    else if (b->c == 1) c = a->c;
    else fail("Arrays have incompatible sizes for this operation (%dx%d and %dx%d)", a->r, a->c, b->r, b->c);
    bool logical = op >= OP_LT && op <= OP_OR;
    Value *w = val_alloc(logical ? C_BOOL : C_DBL, r, c);
    int na = numel(a), nb = numel(b), n = r * c;
    if (na == n && nb == n) {
        for (int i = 0; i < n; i++) w->d[i] = elem_op(op, a->d[i], b->d[i]);
    } else if (nb == 1) {
        double y = b->d[0];
        for (int i = 0; i < n; i++) w->d[i] = elem_op(op, a->d[i], y);
    } else if (na == 1) {
        double x = a->d[0];
        for (int i = 0; i < n; i++) w->d[i] = elem_op(op, x, b->d[i]);
    } else {
        for (int j = 0; j < c; j++)
            for (int i = 0; i < r; i++) {
                double x = a->d[(a->r == 1 ? 0 : i) + (a->c == 1 ? 0 : j) * a->r];
                double y = b->d[(b->r == 1 ? 0 : i) + (b->c == 1 ? 0 : j) * b->r];
                w->d[i + j * r] = elem_op(op, x, y);
            }
    }
    return w;
}

static Value *matmul(const Value *a, const Value *b) {
    need_numeric(a, "*");
    need_numeric(b, "*");
    if (is_scalar(a) || is_scalar(b)) return elementwise(OP_EMUL, a, b);
    if (a->c != b->r)
        fail("Incorrect dimensions for matrix multiplication (%dx%d * %dx%d); use .* for elementwise", a->r, a->c,
             b->r, b->c);
    Value *w = mat(a->r, b->c);
    for (int j = 0; j < b->c; j++)
        for (int k = 0; k < a->c; k++) {
            double y = b->d[k + j * b->r];
            if (y == 0) continue;
            for (int i = 0; i < a->r; i++) w->d[i + j * a->r] += a->d[i + k * a->r] * y;
        }
    return w;
}

static bool warned_singular;

// solves A x = B (A square) by Gaussian elimination with partial pivoting
static Value *solve(const Value *A, const Value *B) {
    int n = A->r, m = B->c;
    double *a = xmalloc(sizeof(double) * n * n), *b = xmalloc(sizeof(double) * n * (m ? m : 1));
    memcpy(a, A->d, sizeof(double) * n * n);
    memcpy(b, B->d, sizeof(double) * n * m);
    bool singular = false;
    for (int k = 0; k < n; k++) {
        int p = k;
        for (int i = k + 1; i < n; i++)
            if (fabs(a[i + k * n]) > fabs(a[p + k * n])) p = i;
        if (fabs(a[p + k * n]) < 1e-300) {
            singular = true;
            continue;
        }
        if (p != k) {
            for (int j = 0; j < n; j++) {
                double t = a[k + j * n];
                a[k + j * n] = a[p + j * n];
                a[p + j * n] = t;
            }
            for (int j = 0; j < m; j++) {
                double t = b[k + j * n];
                b[k + j * n] = b[p + j * n];
                b[p + j * n] = t;
            }
        }
        for (int i = k + 1; i < n; i++) {
            double f = a[i + k * n] / a[k + k * n];
            if (f == 0) continue;
            for (int j = k; j < n; j++) a[i + j * n] -= f * a[k + j * n];
            for (int j = 0; j < m; j++) b[i + j * n] -= f * b[k + j * n];
        }
    }
    double maxd = 0, mind = INFINITY;
    for (int k = 0; k < n; k++) {
        double d = fabs(a[k + k * n]);
        if (d > maxd) maxd = d;
        if (d < mind) mind = d;
    }
    if (singular || (maxd > 0 && mind / maxd < 1e-15)) {
        if (!warned_singular) fprintf(stderr, "Warning: Matrix is singular to working precision.\n");
        warned_singular = true;
    }
    Value *x = mat(n, m);
    for (int j = 0; j < m; j++)
        for (int i = n - 1; i >= 0; i--) {
            double s = b[i + j * n];
            for (int k = i + 1; k < n; k++) s -= a[i + k * n] * x->d[k + j * n];
            x->d[i + j * n] = s / a[i + i * n];
        }
    free(a);
    free(b);
    return x;
}

static Value *mldivide(const Value *a, const Value *b) {
    need_numeric(a, "\\");
    need_numeric(b, "\\");
    if (is_scalar(a)) return elementwise(OP_ELDIV, a, b);
    if (a->r != b->r) fail("Matrix dimensions must agree for A\\B (%dx%d and %dx%d)", a->r, a->c, b->r, b->c);
    if (a->r == a->c) return solve(a, b);
    // least squares: (A'A) x = A'b
    Value *at = transpose(a), *ata = matmul(at, a), *atb = matmul(at, b);
    Value *x = solve(ata, atb);
    unref(at);
    unref(ata);
    unref(atb);
    return x;
}

static Value *mrdivide(const Value *a, const Value *b) {
    need_numeric(a, "/");
    need_numeric(b, "/");
    if (is_scalar(b)) return elementwise(OP_EDIV, a, b);
    Value *at = transpose(a), *bt = transpose(b), *x = mldivide(bt, at), *w = transpose(x);
    unref(at);
    unref(bt);
    unref(x);
    return w;
}

static Value *eye_n(int n) {
    Value *w = mat(n, n);
    for (int i = 0; i < n; i++) w->d[i + i * n] = 1;
    return w;
}

static Value *inverse(const Value *a) {
    if (!is_num(a) || a->r != a->c) fail("inv needs a square matrix");
    Value *I = eye_n(a->r), *x = solve(a, I);
    unref(I);
    return x;
}

static Value *mpower(const Value *a, const Value *b) {
    need_numeric(a, "^");
    need_numeric(b, "^");
    if (is_scalar(a) && is_scalar(b)) return elementwise(OP_EPOW, a, b);
    if (!is_scalar(b) || a->r != a->c)
        fail("A^p needs a square matrix and a scalar power; use .^ for elementwise powers");
    double p = b->d[0];
    if (p != floor(p)) fail("Matrix powers must be whole numbers here");
    Value *base = p < 0 ? inverse(a) : ref((Value *)a);
    long k = (long)fabs(p);
    Value *res = eye_n(a->r);
    while (k) {
        if (k & 1) {
            Value *t = matmul(res, base);
            unref(res);
            res = t;
        }
        k >>= 1;
        if (k) {
            Value *t = matmul(base, base);
            unref(base);
            base = t;
        }
    }
    unref(base);
    return res;
}

// text equality for "strings"
static bool same_text(const Value *a, const Value *b) {
    if (numel(a) != numel(b)) return false;
    for (int i = 0; i < numel(a); i++)
        if (a->d[i] != b->d[i]) return false;
    return true;
}

static Value *binary(int op, const Value *a, const Value *b) {
    // "strings": + joins, == and ~= compare whole texts
    bool sa = a->cls == C_CHAR && a->isstr, sb = b->cls == C_CHAR && b->isstr;
    if ((sa || sb) && (op == OP_ADD || op == OP_EQ || op == OP_NE)) {
        Value *x = a->cls == C_CHAR ? ref((Value *)a) : num2str_value(a);
        Value *y = b->cls == C_CHAR ? ref((Value *)b) : num2str_value(b);
        Value *w;
        if (op == OP_ADD) {
            Value *two[2] = {x, y};
            Value *xr = x, *yr = y;
            if (x->r > 1 || y->r > 1) fail("Only text rows can be joined with +");
            w = concat(two, 2, true);
            (void)xr, (void)yr;
            w = own(w);
            w->isstr = 1;
            if (is_empty(w)) w->r = 1, w->c = 0;
        } else {
            w = boolean(same_text(x, y) == (op == OP_EQ));
        }
        unref(x);
        unref(y);
        return w;
    }
    switch (op) {
    case OP_MUL: return matmul(a, b);
    case OP_DIV: return mrdivide(a, b);
    case OP_LDIV: return mldivide(a, b);
    case OP_POW: return mpower(a, b);
    }
    return elementwise(op, a, b);
}

static Value *unary(int op, const Value *a) {
    if (op == OP_CTRANS || op == OP_TRANS) return transpose(a);
    need_numeric(a, op_name(op));
    Value *w = val_alloc(op == OP_NOT ? C_BOOL : C_DBL, a->r, a->c);
    int n = numel(a);
    for (int i = 0; i < n; i++) {
        double x = a->d[i];
        if (op == OP_NOT && isnan(x)) fail("NaN can't be converted to logical");
        w->d[i] = op == OP_NEG ? -x : op == OP_NOT ? (x == 0) : x;
    }
    return w;
}

static int range_count(double a, double s, double b) {
    if (isnan(a) || isnan(s) || isnan(b) || s == 0 || (s > 0 && a > b) || (s < 0 && a < b)) return 0;
    double n = floor((b - a) / s * (1 + 1e-15) + 1e-10);
    if (n > 2e9) fail("The range %g:%g:%g is too long", a, s, b);
    return (int)n + 1;
}

static Value *range(double a, double s, double b) {
    int n = range_count(a, s, b);
    Value *w = mat(1, n);
    for (int i = 0; i < n; i++) w->d[i] = a + i * s;
    // the last element lands exactly on b when it should
    if (n > 1 && fabs(w->d[n - 1] - b) < fabs(s) * 1e-10) w->d[n - 1] = b;
    return w;
}

// --- display --------------------------------------------------------------------------------

static bool format_long;

static void fmt_num(char *b, size_t n, double x) {
    if (isnan(x)) snprintf(b, n, "NaN");
    else if (isinf(x)) snprintf(b, n, x < 0 ? "-Inf" : "Inf");
    else if (x == floor(x) && fabs(x) < 1e15) snprintf(b, n, "%.0f", x == 0 ? 0.0 : x);
    else if (format_long) snprintf(b, n, "%.15g", x);
    else if (fabs(x) >= 1e-4 && fabs(x) < 1e5) snprintf(b, n, "%.4f", x);
    else snprintf(b, n, "%.4e", x);
}

static void describe(Buf *b, const Value *v, bool in_cell);

static void dims(Buf *b, const Value *v) { buf_fmt(b, "%dx%d", v->r, v->c); }

static void quote_text(Buf *b, const Value *v) {
    char q = v->isstr ? '"' : '\'';
    char *s = text_of(v);
    buf_ch(b, q);
    buf_str(b, s);
    buf_ch(b, q);
    free(s);
}

static const char *anon_src(const Value *v) { return v->fh->anon ? v->fh->anon->src : NULL; }

static void handle_text(Buf *b, const Value *v) {
    if (v->fh->anon) buf_str(b, anon_src(v));
    else buf_fmt(b, "@%s", v->fh->name);
}

// a one-line description of a value (cells and struct fields show these)
static void describe(Buf *b, const Value *v, bool in_cell) {
    char t[64];
    if (v->cls == C_CHAR && v->r <= 1) {
        quote_text(b, v);
        return;
    }
    if (v->cls == C_FUNC) {
        handle_text(b, v);
        return;
    }
    if (is_num(v) && is_empty(v) && v->r == 0 && v->c == 0) {
        buf_str(b, "[]");
        return;
    }
    if (is_num(v) && v->r == 1 && v->c <= 10 && v->cls != C_CHAR) {
        if (v->c > 1 || in_cell) buf_ch(b, '[');
        for (int i = 0; i < v->c; i++) {
            fmt_num(t, sizeof(t), v->d[i]);
            if (i) buf_ch(b, ' ');
            buf_str(b, t);
        }
        if (v->c > 1 || in_cell) buf_ch(b, ']');
        return;
    }
    if (v->cls == C_CELL) {
        buf_ch(b, '{');
        dims(b, v);
        buf_str(b, " cell}");
        return;
    }
    buf_ch(b, '[');
    dims(b, v);
    buf_fmt(b, " %s]", class_name(v));
}

// rows of a numeric matrix, each line indented
static void matrix_lines(Buf *b, const Value *v) {
    int n = numel(v);
    bool ints = true, small = true;
    double maxabs = 0;
    for (int i = 0; i < n; i++) {
        double x = v->d[i];
        if (isnan(x) || isinf(x)) continue;
        if (x != floor(x)) ints = false;
        if (fabs(x) > maxabs) maxabs = fabs(x);
        if (x != 0 && fabs(x) < 1e-4) small = false;
    }
    if (maxabs >= 1e5) small = false;
    char **cells = xmalloc(sizeof(char *) * (n ? n : 1));
    int w = 1;
    for (int i = 0; i < n; i++) {
        char t[64];
        double x = v->d[i];
        if (ints || isnan(x) || isinf(x) || x == 0) fmt_num(t, sizeof(t), x);
        else if (format_long) snprintf(t, sizeof(t), small ? "%.15f" : "%.15e", x);
        else snprintf(t, sizeof(t), small ? "%.4f" : "%.4e", x);
        if (ints && maxabs >= 1e15) snprintf(t, sizeof(t), "%.4e", x);
        cells[i] = xstrdup(t);
        int l = (int)strlen(t);
        if (l > w) w = l;
    }
    int colw = w + 3, per = 80 / colw;
    if (per < 1) per = 1;
    for (int c0 = 0; c0 < v->c; c0 += per) {
        int c1 = c0 + per < v->c ? c0 + per : v->c;
        if (v->c > per) {
            if (c1 - c0 == 1) buf_fmt(b, "  Column %d\n\n", c0 + 1);
            else buf_fmt(b, "  Columns %d through %d\n\n", c0 + 1, c1);
        }
        for (int i = 0; i < v->r; i++) {
            for (int j = c0; j < c1; j++) buf_fmt(b, "%*s", colw, cells[i + j * v->r]);
            buf_ch(b, '\n');
        }
        if (v->c > per && c1 < v->c) buf_ch(b, '\n');
    }
    for (int i = 0; i < n; i++) free(cells[i]);
    free(cells);
}

static void cell_lines(Buf *b, const Value *v) {
    for (int i = 0; i < v->r; i++) {
        buf_str(b, "   ");
        for (int j = 0; j < v->c; j++) {
            Value *x = v->cell[i + j * v->r];
            Buf t = {0};
            buf_ch(&t, '{');
            if (x) describe(&t, x, true);
            else buf_str(&t, "[]");
            buf_ch(&t, '}');
            buf_fmt(b, " %-12s", t.s);
            free(t.s);
        }
        // no trailing spaces
        while (b->n && b->s[b->n - 1] == ' ') b->s[--b->n] = 0;
        buf_ch(b, '\n');
    }
}

static void struct_lines(Buf *b, const Value *v, int indent) {
    int w = 0;
    for (int k = 0; k < v->nf; k++)
        if ((int)strlen(v->names[k]) > w) w = (int)strlen(v->names[k]);
    for (int k = 0; k < v->nf; k++) {
        buf_fmt(b, "%*s%*s: ", indent, "", w, v->names[k]);
        Value *x = v->f[k];
        if (!x) buf_str(b, "[]");
        else if (x->cls == C_STRUCT) {
            buf_ch(b, '[');
            dims(b, x);
            buf_str(b, " struct]");
        } else describe(b, x, false);
        buf_ch(b, '\n');
    }
}

// the text that disp shows
static void disp_text(Buf *b, const Value *v) {
    if (v->cls == C_CHAR) {
        for (int i = 0; i < v->r; i++) {
            for (int j = 0; j < v->c; j++) buf_ch(b, (char)(int)v->d[i + j * v->r]);
            buf_ch(b, '\n');
        }
        return;
    }
    if (v->cls == C_FUNC) {
        handle_text(b, v);
        buf_ch(b, '\n');
        return;
    }
    if (is_empty(v)) return;
    if (is_num(v)) {
        if (is_scalar(v)) {
            char t[64];
            fmt_num(t, sizeof(t), v->d[0]);
            buf_fmt(b, "%s\n", t);
        } else {
            matrix_lines(b, v);
        }
    } else if (v->cls == C_CELL) {
        cell_lines(b, v);
    } else if (v->cls == C_STRUCT) {
        if (is_scalar(v)) struct_lines(b, v, 4);
        else {
            buf_fmt(b, "  %dx%d struct array with fields:\n", v->r, v->c);
            for (int k = 0; k < v->nf; k++) buf_fmt(b, "    %s\n", v->names[k]);
        }
    }
}

// "name = value", as a statement without ';' shows it
static void display(const char *name, const Value *v) {
    Buf b = {0};
    if (v->cls == C_CHAR && v->r <= 1) {
        buf_fmt(&b, "%s = ", name);
        quote_text(&b, v);
        buf_ch(&b, '\n');
    } else if (v->cls == C_FUNC) {
        buf_fmt(&b, "%s = ", name);
        handle_text(&b, v);
        buf_ch(&b, '\n');
    } else if (is_empty(v)) {
        if (v->cls == C_CELL) buf_fmt(&b, "%s = {}", name);
        else if (v->cls == C_STRUCT) buf_fmt(&b, "%s = %dx%d struct array with no elements", name, v->r, v->c);
        else if (v->cls == C_CHAR) buf_fmt(&b, "%s = ''", name);
        else buf_fmt(&b, "%s = []", name);
        if (!(v->r == 0 && v->c == 0) && v->cls != C_STRUCT) buf_fmt(&b, "(%dx%d)", v->r, v->c);
        buf_ch(&b, '\n');
    } else if (is_num(v) && is_scalar(v)) {
        char t[64];
        fmt_num(t, sizeof(t), v->d[0]);
        buf_fmt(&b, "%s = %s\n", name, t);
    } else if (is_num(v) && v->cls != C_CHAR) {
        buf_fmt(&b, "%s =\n", name);
        matrix_lines(&b, v);
        buf_ch(&b, '\n');
    } else if (v->cls == C_CHAR) {
        buf_fmt(&b, "%s =\n", name);
        for (int i = 0; i < v->r; i++) {
            buf_str(&b, "    '");
            for (int j = 0; j < v->c; j++) buf_ch(&b, (char)(int)v->d[i + j * v->r]);
            buf_str(&b, "'\n");
        }
        buf_ch(&b, '\n');
    } else if (v->cls == C_CELL) {
        buf_fmt(&b, "%s =\n  %dx%d cell array\n", name, v->r, v->c);
        cell_lines(&b, v);
        buf_ch(&b, '\n');
    } else if (v->cls == C_STRUCT) {
        if (is_scalar(v)) {
            buf_fmt(&b, "%s =\n  struct with fields:\n", name);
            struct_lines(&b, v, 4);
        } else {
            buf_fmt(&b, "%s =\n  %dx%d struct array with fields:\n", name, v->r, v->c);
            for (int k = 0; k < v->nf; k++) buf_fmt(&b, "    %s\n", v->names[k]);
        }
        buf_ch(&b, '\n');
    }
    if (b.s) fputs(b.s, stdout);
    free(b.s);
}

// --- interpreter ----------------------------------------------------------------------------

typedef int (*BuiltinFn)(int nin, Value **in, int nout, Value **out);
static BuiltinFn find_builtin(const char *name);

typedef struct Frame {
    Symtab *st;
    Value **slots;
    int n;
    Value ***alias; // global and persistent variables live elsewhere
    int nalias;
    Func *fn;
    int nargin, nargout;
} Frame;

static Frame top_frame, *F = &top_frame;
static int depth;
#define MAX_DEPTH 256
#define MAXOUT 64

static Value **var_loc(int slot) {
    if (slot < F->nalias && F->alias[slot]) return F->alias[slot];
    if (slot >= F->n) {
        int n = F->st->n > slot ? F->st->n + 16 : slot + 16;
        F->slots = xrealloc(F->slots, sizeof(Value *) * n);
        for (int i = F->n; i < n; i++) F->slots[i] = NULL;
        F->n = n;
    }
    return &F->slots[slot];
}

static Value *var_get(int slot) {
    if (slot < F->nalias && F->alias[slot]) return *F->alias[slot];
    return slot < F->n ? F->slots[slot] : NULL;
}

static void var_set(int slot, Value *v) { set(var_loc(slot), v); }

static void set_ans(Value *v) { var_set(sym(F->st, "ans"), v); }

// what 'end' means inside an index
static struct {
    const Value *v;
    int k, n;
} ends[64];
static int nends;

static void push_end(const Value *v, int k, int n) {
    if (nends >= 64) fail("Indexing is nested too deeply");
    ends[nends].v = v;
    ends[nends].k = k;
    ends[nends].n = n;
    nends++;
}

static double end_value(void) {
    if (!nends) fail("'end' can only be used inside an index");
    const Value *v = ends[nends - 1].v;
    int k = ends[nends - 1].k, n = ends[nends - 1].n;
    if (!v) return 0;
    if (n == 1) return numel(v);
    if (k == 0) return v->r;
    if (k == 1) return n == 2 ? v->c : v->c;
    return 1;
}

typedef struct {
    Value **v;
    int n, cap;
} List;

static void list_push(List *l, Value *v) {
    if (l->n == l->cap) {
        l->cap = l->cap * 2 + 8;
        l->v = xrealloc(l->v, sizeof(Value *) * l->cap);
    }
    l->v[l->n++] = v;
}

static void list_free(List *l) {
    for (int i = 0; i < l->n; i++) unref(l->v[i]);
    free(l->v);
}

static Value *eval(Expr *e);
static int eval_n(Expr *e, int nout, Value **out);
static void eval_into(Expr *e, List *out);
static int call_named(const char *name, int nin, Value **in, int nout, Value **out);
static int call_value(Value *f, int nin, Value **in, int nout, Value **out);

typedef enum { ST_NORMAL, ST_BREAK, ST_CONTINUE, ST_RETURN } Status;
static Status exec_block(Stmt *s);

// function arguments: cs-lists (c{:}, s.f) spread into several
static void eval_args(Expr *call, List *args) {
    for (int i = 0; i < call->nargs; i++) {
        Expr *a = call->args[i];
        if (a->kind == E_COLON) list_push(args, str(":"));
        else eval_into(a, args);
    }
}

// index values for v(args): NULL for ':'
static Value **eval_index(Expr *call, const Value *v) {
    int n = call->nargs;
    Value **idx = xcalloc(n ? n : 1, sizeof(Value *));
    for (int i = 0; i < n; i++) {
        Expr *a = call->args[i];
        if (a->kind == E_COLON) continue;
        push_end(v, i, n);
        idx[i] = eval(a);
        nends--;
    }
    return idx;
}

static void free_index(Value **idx, int n) {
    for (int i = 0; i < n; i++) unref(idx[i]);
    free(idx);
}

static char *field_name(Expr *e) {
    if (e->kind == E_FIELD) return xstrdup(e->text);
    Value *v = eval(e->b);
    if (!is_text(v)) fail("Dynamic field names must be text");
    char *s = text_of(v);
    unref(v);
    return s;
}

// the values of s.name: one per element of s
static void field_values(Value *s, const char *name, List *out) {
    if (s->cls != C_STRUCT) fail("Dot indexing is only for structs, not %s (field '%s')", class_name(s), name);
    int k = field_index(s, name);
    if (k < 0) fail("Unrecognized field name \"%s\"", name);
    for (int i = 0; i < numel(s); i++) list_push(out, get_field(s, i, k));
}

static bool is_call(Expr *e) {
    if (e->kind == E_IDENT) return var_get(e->slot) == NULL;
    if (e->kind == E_INDEX && e->a->kind == E_IDENT) {
        Value *v = var_get(e->a->slot);
        return !v || v->cls == C_FUNC;
    }
    return false;
}

static void eval_into(Expr *e, List *out) {
    if (e->kind == E_BRACE) {
        Value *v = eval(e->a);
        if (v->cls != C_CELL) {
            unref(v);
            fail("Brace indexing is only for cell arrays");
        }
        Value **idx = eval_index(e, v);
        Value *sub = index_get(v, e->nargs, idx);
        free_index(idx, e->nargs);
        for (int i = 0; i < numel(sub); i++) list_push(out, sub->cell[i] ? ref(sub->cell[i]) : empty());
        unref(sub);
        unref(v);
        return;
    }
    if (e->kind == E_FIELD || e->kind == E_DYNFIELD) {
        List base = {0};
        eval_into(e->a, &base);
        char *name = field_name(e);
        for (int i = 0; i < base.n; i++) field_values(base.v[i], name, out);
        free(name);
        list_free(&base);
        return;
    }
    if (is_call(e)) {
        Value *o[MAXOUT];
        int n = eval_n(e, 1, o);
        for (int i = 0; i < n; i++) list_push(out, o[i]);
        return;
    }
    list_push(out, eval(e));
}

static Value *make_handle(Expr *e) {
    Handle *h = xcalloc(1, sizeof(Handle));
    if (e->kind == E_HANDLE) {
        h->name = xstrdup(e->text);
        return new_handle(h);
    }
    Func *f = e->fn;
    h->anon = f;
    h->ncap = f->st.n;
    h->cap = xcalloc(h->ncap ? h->ncap : 1, sizeof(Value *));
    for (int i = 0; i < f->st.n; i++)
        if (f->capfrom[i] >= 0) h->cap[i] = ref(var_get(f->capfrom[i]));
    return new_handle(h);
}

static Value *eval_matrix(Expr *e) {
    Value **rows = xmalloc(sizeof(Value *) * (e->nrows ? e->nrows : 1));
    int k = 0;
    for (int r = 0; r < e->nrows; r++) {
        List items = {0};
        for (int i = 0; i < e->rowlen[r]; i++) {
            Expr *a = e->args[k++];
            if (e->kind == E_CELL) {
                List vals = {0};
                eval_into(a, &vals);
                for (int j = 0; j < vals.n; j++) {
                    Value *c = val_alloc(C_CELL, 1, 1);
                    c->cell[0] = ref(vals.v[j]);
                    list_push(&items, c);
                }
                list_free(&vals);
            } else {
                eval_into(a, &items);
            }
        }
        rows[r] = items.n ? concat(items.v, items.n, true) : val_alloc(e->kind == E_CELL ? C_CELL : C_DBL, 0, 0);
        list_free(&items);
    }
    Value *w;
    if (e->nrows == 0) w = val_alloc(e->kind == E_CELL ? C_CELL : C_DBL, 0, 0);
    else w = concat(rows, e->nrows, false);
    for (int r = 0; r < e->nrows; r++) unref(rows[r]);
    free(rows);
    return w;
}

static Value *eval(Expr *e) {
    switch (e->kind) {
    case E_NUM: return num(e->num);
    case E_STR: {
        Value *v = str_n(e->text, e->len);
        v->isstr = e->isstr;
        if (e->isstr && e->len == 0) v->r = 1;
        return v;
    }
    case E_IDENT: {
        Value *v = var_get(e->slot);
        if (v) return ref(v);
        break;
    }
    case E_END: return num(end_value());
    case E_COLON: return str(":");
    case E_BIN: {
        Value *a = eval(e->a), *b = eval(e->b);
        Value *w = binary(e->op, a, b);
        unref(a);
        unref(b);
        return w;
    }
    case E_UN:
    case E_POST: {
        Value *a = eval(e->a);
        Value *w = unary(e->op, a);
        unref(a);
        return w;
    }
    case E_ANDAND:
    case E_OROR: {
        Value *a = eval(e->a);
        bool x = truth(a);
        unref(a);
        if (e->kind == E_ANDAND ? !x : x) return boolean(x);
        Value *b = eval(e->b);
        bool y = truth(b);
        unref(b);
        return boolean(y);
    }
    case E_RANGE: {
        Value *a = eval(e->a), *c = eval(e->c), *s = e->b ? eval(e->b) : NULL;
        double x = scalar_of(a, "The start of a range"), z = scalar_of(c, "The end of a range");
        double st = s ? scalar_of(s, "The step of a range") : 1;
        bool ch = a->cls == C_CHAR && c->cls == C_CHAR;
        unref(a);
        unref(c);
        unref(s);
        Value *w = range(x, st, z);
        if (ch) w->cls = C_CHAR;
        return w;
    }
    case E_MATRIX:
    case E_CELL: return eval_matrix(e);
    case E_ANON:
    case E_HANDLE: return make_handle(e);
    default: break;
    }
    List l = {0};
    if (e->kind == E_INDEX || e->kind == E_IDENT) {
        Value *o[MAXOUT];
        int n = eval_n(e, 1, o);
        for (int i = 0; i < n; i++) list_push(&l, o[i]);
    } else {
        eval_into(e, &l);
    }
    if (l.n == 0) {
        free(l.v);
        if (e->kind == E_IDENT || (e->kind == E_INDEX && e->a->kind == E_IDENT && !var_get(e->a->slot)))
            fail("%s does not return a value here", e->kind == E_IDENT ? e->text : e->a->text);
        fail("This expression produced no value");
    }
    Value *w = l.v[0];
    for (int i = 1; i < l.n; i++) unref(l.v[i]);
    free(l.v);
    return w;
}

// evaluates e wanting nout values (a function call can give several)
static int eval_n(Expr *e, int nout, Value **out) {
    if (e->kind == E_IDENT) {
        Value *v = var_get(e->slot);
        if (v) {
            out[0] = ref(v);
            return 1;
        }
        return call_named(e->text, 0, NULL, nout, out);
    }
    if (e->kind == E_INDEX) {
        Value *base = NULL;
        const char *fname = NULL;
        if (e->a->kind == E_IDENT) {
            base = var_get(e->a->slot);
            if (!base) fname = e->a->text;
            else ref(base);
        } else {
            base = eval(e->a);
        }
        if (fname || base->cls == C_FUNC) {
            List args = {0};
            eval_args(e, &args);
            int n = fname ? call_named(fname, args.n, args.v, nout, out) : call_value(base, args.n, args.v, nout, out);
            list_free(&args);
            unref(base);
            return n;
        }
        Value **idx = eval_index(e, base);
        out[0] = index_get(base, e->nargs, idx);
        free_index(idx, e->nargs);
        unref(base);
        return 1;
    }
    if (e->kind == E_BRACE || e->kind == E_FIELD || e->kind == E_DYNFIELD) {
        List l = {0};
        eval_into(e, &l);
        int n = 0;
        for (int i = 0; i < l.n; i++) {
            if (n < (nout > 1 ? nout : 1) && n < MAXOUT) out[n++] = l.v[i];
            else unref(l.v[i]);
        }
        free(l.v);
        return n;
    }
    out[0] = eval(e);
    return 1;
}

// --- calls ----------------------------------------------------------------------------------

static Func *find_func(const char *name) {
    for (Func *f = functions; f; f = f->next)
        if (!strcmp(f->name, name)) return f;
    return NULL;
}

static char *script_dir;     // folder of the main script: other .m files are looked for there
static void run_script_in_frame(Stmt *body, Symtab *st);

static char *read_file(const char *path, long *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) buf_add(&b, tmp, (int)n);
    fclose(f);
    if (len) *len = b.n;
    return b.s ? b.s : xstrdup("");
}

typedef struct ScriptFile {
    char *name;
    Stmt *body;
    Symtab st;
    struct ScriptFile *next;
} ScriptFile;
static ScriptFile *scripts;

// loads name.m from the script's folder or the current one; returns whether it defined something
static bool load_m_file(const char *name) {
    if (strlen(name) > 200) return false;
    const char *dirs[2] = {script_dir, "."};
    for (int i = 0; i < 2; i++) {
        if (!dirs[i]) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s.m", dirs[i], name);
        long len;
        char *src = read_file(path, &len);
        if (!src) continue;
        ScriptFile *sf = xcalloc(1, sizeof(ScriptFile));
        Func *funcs = NULL;
        sf->body = parse_source(src, xstrdup(path), &sf->st, &funcs);
        if (funcs) {
            // the file's first function goes by the file's name
            free(funcs->name);
            funcs->name = xstrdup(name);
            Func **t = &functions;
            while (*t) t = &(*t)->next;
            *t = funcs;
            free(sf);
        } else {
            sf->name = xstrdup(name);
            sf->next = scripts;
            scripts = sf;
        }
        return true;
    }
    return false;
}

static int call_user(Func *f, int nin, Value **in, int nout, Value **out) {
    if (nin > f->nparams && !f->varargin)
        fail("Too many input arguments: %s takes %d, but %d were given", f->name, f->nparams, nin);
    if (nout > f->nouts && !f->varargout)
        fail("Too many output arguments: %s gives %d, but %d were asked for", f->name, f->nouts, nout);
    if (depth >= MAX_DEPTH) fail("Maximum recursion limit of %d reached", MAX_DEPTH);
    Frame fr = {0};
    fr.st = &f->st;
    fr.n = f->st.n + 4;
    fr.slots = xcalloc(fr.n, sizeof(Value *));
    fr.fn = f;
    fr.nargin = nin;
    fr.nargout = nout;
    for (int i = 0; i < nin && i < f->nparams; i++) fr.slots[f->params[i]] = ref(in[i]);
    if (f->varargin) {
        int extra = nin > f->nparams ? nin - f->nparams : 0;
        Value *c = val_alloc(C_CELL, 1, extra);
        for (int i = 0; i < extra; i++) c->cell[i] = ref(in[f->nparams + i]);
        fr.slots[f->params[f->nparams]] = c;
    }
    int k = sym_find(&f->st, "nargin");
    if (k >= 0) fr.slots[k] = num(nin);
    k = sym_find(&f->st, "nargout");
    if (k >= 0) fr.slots[k] = num(nout);
    Frame *saved = F;
    const char *saved_file = cur_file;
    int saved_line = cur_line;
    F = &fr;
    cur_file = f->file;
    depth++;
    exec_block(f->body);
    depth--;
    F = saved;
    cur_file = saved_file;
    cur_line = saved_line;
    int n = 0;
    int want = nout > 1 ? nout : 1;
    for (int i = 0; i < want && i < f->nouts; i++) {
        Value *v = fr.slots[f->outs[i]];
        if (!v) {
            if (i == 0 && nout <= 1) break;
            for (int j = 0; j < n; j++) unref(out[j]);
            fail("Output argument \"%s\" (and maybe others) was not set by %s", f->st.names[f->outs[i]], f->name);
        }
        out[n++] = ref(v);
    }
    if (f->varargout && n < want && n == f->nouts) {
        Value *c = fr.slots[f->outs[f->nouts]];
        if (c && c->cls == C_CELL)
            for (int i = 0; i < numel(c) && n < want && n < MAXOUT; i++)
                out[n++] = c->cell[i] ? ref(c->cell[i]) : empty();
        if (n < nout) fail("%s did not give %d outputs in varargout", f->name, nout);
    }
    for (int i = 0; i < fr.n; i++) unref(fr.slots[i]);
    free(fr.slots);
    free(fr.alias);
    return n;
}

static int call_anon(Handle *h, int nin, Value **in, int nout, Value **out) {
    Func *f = h->anon;
    if (nin > f->nparams && !f->varargin)
        fail("Too many input arguments: %s takes %d, but %d were given", f->src, f->nparams, nin);
    if (depth >= MAX_DEPTH) fail("Maximum recursion limit of %d reached", MAX_DEPTH);
    Frame fr = {0};
    fr.st = &f->st;
    fr.n = f->st.n + 4;
    fr.slots = xcalloc(fr.n, sizeof(Value *));
    for (int i = 0; i < h->ncap; i++) fr.slots[i] = ref(h->cap[i]);
    for (int i = 0; i < nin && i < f->nparams; i++) set(&fr.slots[f->params[i]], ref(in[i]));
    if (f->varargin) {
        int extra = nin > f->nparams ? nin - f->nparams : 0;
        Value *c = val_alloc(C_CELL, 1, extra);
        for (int i = 0; i < extra; i++) c->cell[i] = ref(in[f->nparams + i]);
        set(&fr.slots[f->params[f->nparams]], c);
    }
    Frame *saved = F;
    F = &fr;
    depth++;
    int n = eval_n(f->expr, nout, out);
    depth--;
    F = saved;
    for (int i = 0; i < fr.n; i++) unref(fr.slots[i]);
    free(fr.slots);
    return n;
}

static int call_value(Value *f, int nin, Value **in, int nout, Value **out) {
    if (f->cls == C_FUNC) {
        if (f->fh->anon) return call_anon(f->fh, nin, in, nout, out);
        return call_named(f->fh->name, nin, in, nout, out);
    }
    if (f->cls == C_CHAR && is_text(f)) {
        char *name = text_of(f);
        int n = call_named(name, nin, in, nout, out);
        free(name);
        return n;
    }
    fail("Expected a function handle or a function name, not %s", class_name(f));
}

static int call_named(const char *name, int nin, Value **in, int nout, Value **out) {
    Func *f = find_func(name);
    if (f) return call_user(f, nin, in, nout, out);
    BuiltinFn b = find_builtin(name);
    if (b) {
        int n = b(nin, in, nout, out);
        if (nout > 1 && n < nout) {
            for (int i = 0; i < n; i++) unref(out[i]);
            fail("Too many output arguments: %s gives %d here", name, n);
        }
        return n;
    }
    for (ScriptFile *s = scripts; s; s = s->next)
        if (!strcmp(s->name, name)) {
            if (nin) fail("%s is a script and takes no arguments", name);
            run_script_in_frame(s->body, &s->st);
            return 0;
        }
    if (load_m_file(name)) return call_named(name, nin, in, nout, out);
    fail("Undefined function or variable '%s'", name);
}

// runs a script file in the current workspace: variables are shared by name
static void run_script_in_frame(Stmt *body, Symtab *st) {
    Frame fr = {0};
    fr.st = st;
    fr.n = st->n + 4;
    fr.slots = xcalloc(fr.n, sizeof(Value *));
    Frame *outer = F;
    for (int i = 0; i < st->n; i++) {
        int k = sym_find(outer->st, st->names[i]);
        if (k >= 0) {
            F = outer;
            Value *v = var_get(k);
            fr.slots[i] = ref(v);
        }
    }
    F = &fr;
    exec_block(body);
    F = outer;
    for (int i = 0; i < st->n && i < fr.n; i++) {
        if (fr.slots[i]) var_set(sym(outer->st, st->names[i]), ref(fr.slots[i]));
    }
    for (int i = 0; i < fr.n; i++) unref(fr.slots[i]);
    free(fr.slots);
}

// --- assignment -----------------------------------------------------------------------------

// puts rhs at the place that path names below *loc
static void assign_path(Value **loc, Expr **path, int np, Value *rhs) {
    if (np == 0) {
        set(loc, ref(rhs));
        return;
    }
    Expr *node = path[0];
    if (node->kind == E_FIELD || node->kind == E_DYNFIELD) {
        char *name = field_name(node);
        if (!*loc || (is_num(*loc) && is_empty(*loc))) set(loc, new_struct(1, 1, 0, NULL));
        if ((*loc)->cls != C_STRUCT) {
            free(name);
            fail("Field assignment needs a struct, not %s", class_name(*loc));
        }
        if (numel(*loc) != 1) {
            free(name);
            fail("This is a struct array: name one element, as in s(i).%s = ...", node->kind == E_FIELD ? node->text : "f");
        }
        if ((*loc)->refs > 1) *loc = own(*loc);
        int k = add_field(*loc, name);
        free(name);
        assign_path(&(*loc)->f[k], path + 1, np - 1, rhs);
        return;
    }
    // E_INDEX or E_BRACE
    bool brace = node->kind == E_BRACE;
    Value *base = *loc ? *loc : NULL;
    Value *tmp = base ? NULL : empty();
    Value **idx = eval_index(node, base ? base : tmp);
    unref(tmp);
    if (np == 1) {
        index_set(loc, node->nargs, idx, rhs, brace);
    } else if (brace) {
        int at = locate(loc, node->nargs, idx, C_CELL);
        assign_path(&(*loc)->cell[at], path + 1, np - 1, rhs);
    } else if (path[1]->kind == E_FIELD || path[1]->kind == E_DYNFIELD) {
        char *name = field_name(path[1]);
        int at = locate(loc, node->nargs, idx, C_STRUCT);
        int k = add_field(*loc, name);
        free(name);
        assign_path(&(*loc)->f[at * (*loc)->nf + k], path + 2, np - 2, rhs);
    } else {
        free_index(idx, node->nargs);
        fail("()-indexing must come last in an assignment target");
    }
    free_index(idx, node->nargs);
}

static Expr *lvalue_root(Expr *e, Expr **path, int *np) {
    int n = 0;
    Expr *chain[64];
    while (e->kind != E_IDENT) {
        if (n >= 64) fail("The assignment target is nested too deeply");
        chain[n++] = e;
        e = e->a;
    }
    for (int i = 0; i < n; i++) path[i] = chain[n - 1 - i];
    *np = n;
    return e;
}

static void assign(Expr *lhs, Value *rhs) {
    Expr *path[64];
    int np;
    Expr *root = lvalue_root(lhs, path, &np);
    if (np == 0 && rhs->cls == C_CELL && 0) return;
    assign_path(var_loc(root->slot), path, np, rhs);
}

// --- statements -----------------------------------------------------------------------------

static Value *error_struct(void) {
    char *names[] = {"message", "identifier", "stack"};
    Value *s = new_struct(1, 1, 3, names);
    s->f[0] = str(err_msg);
    s->f[1] = str(err_id);
    char *sn[] = {"file", "line"};
    Value *st = new_struct(1, 1, 2, sn);
    st->f[0] = str(cur_file);
    st->f[1] = num(cur_line);
    s->f[2] = st;
    return s;
}

static bool switch_match(const Value *v, const Value *c) {
    if (c->cls == C_CELL) {
        for (int i = 0; i < numel(c); i++)
            if (c->cell[i] && switch_match(v, c->cell[i])) return true;
        return false;
    }
    if (v->cls == C_CHAR || c->cls == C_CHAR) {
        if (v->cls != C_CHAR || c->cls != C_CHAR) return false;
        return same_text(v, c);
    }
    if (!is_num(v) || !is_num(c)) return false;
    if (is_empty(v) || is_empty(c)) return false;
    if (!is_scalar(v)) fail("A switch value must be a scalar or text");
    for (int i = 0; i < numel(c); i++)
        if (c->d[i] == v->d[0]) return true;
    return false;
}

// global variables, by name
static Symtab globals;
static Value ***global_boxes;

static void alias_slot(int slot, Value **box) {
    if (slot >= F->nalias) {
        int n = slot + 8;
        F->alias = xrealloc(F->alias, sizeof(Value **) * n);
        for (int i = F->nalias; i < n; i++) F->alias[i] = NULL;
        F->nalias = n;
    }
    F->alias[slot] = box;
}

static void show_assigned(Expr *lhs) {
    Expr *path[64];
    int np;
    Expr *root = lvalue_root(lhs, path, &np);
    Value *v = var_get(root->slot);
    if (v) display(root->text, v);
}

static void run_command(Stmt *s) {
    int nin = s->nwords - 1;
    Value **args = xmalloc(sizeof(Value *) * (nin ? nin : 1));
    for (int i = 0; i < nin; i++) args[i] = str(s->words[i + 1]);
    Value *o[MAXOUT];
    int n = call_named(s->words[0], nin, args, 0, o);
    for (int i = 0; i < nin; i++) unref(args[i]);
    free(args);
    if (n > 0) {
        if (s->print) display("ans", o[0]);
        set_ans(o[0]);
        for (int i = 1; i < n; i++) unref(o[i]);
    }
}

static Status exec_stmt(Stmt *s) {
    cur_line = s->line;
    switch (s->kind) {
    case S_EXPR: {
        Expr *e = s->e;
        if (e->kind == E_IDENT && var_get(e->slot)) {
            if (s->print) display(e->text, var_get(e->slot));
            return ST_NORMAL;
        }
        Value *o[MAXOUT];
        int n;
        if (is_call(e)) n = eval_n(e, 0, o);
        else if (e->kind == E_BRACE || e->kind == E_FIELD || e->kind == E_DYNFIELD) n = eval_n(e, MAXOUT, o);
        else {
            o[0] = eval(e);
            n = 1;
        }
        for (int i = 0; i < n; i++) {
            if (s->print) display("ans", o[i]);
            if (i == n - 1) set_ans(o[i]);
            else unref(o[i]);
        }
        return ST_NORMAL;
    }
    case S_ASSIGN: {
        Value *rhs = eval(s->e);
        assign(s->lhs[0], rhs);
        unref(rhs);
        if (s->print) show_assigned(s->lhs[0]);
        return ST_NORMAL;
    }
    case S_MULTI: {
        Value *o[MAXOUT];
        int want = s->nlhs;
        if (want > MAXOUT) fail("Too many outputs");
        int n = eval_n(s->e, want, o);
        int need = want;
        while (need > 0 && !s->lhs[need - 1]) need--;
        if (n < need) {
            for (int i = 0; i < n; i++) unref(o[i]);
            fail("Too many output arguments: the right side gives %d values, %d are assigned", n, need);
        }
        for (int i = 0; i < n && i < want; i++) {
            if (s->lhs[i]) assign(s->lhs[i], o[i]);
            unref(o[i]);
        }
        for (int i = want; i < n; i++) unref(o[i]);
        if (s->print)
            for (int i = 0; i < want; i++)
                if (s->lhs[i]) show_assigned(s->lhs[i]);
        return ST_NORMAL;
    }
    case S_IF:
        for (int i = 0; i < s->nconds; i++) {
            Value *c = eval(s->conds[i]);
            cur_line = s->line;
            bool t = truth(c);
            unref(c);
            if (t) return exec_block(s->blocks[i]);
        }
        return s->els ? exec_block(s->els) : ST_NORMAL;
    case S_FOR: {
        Expr *e = s->e;
        if (e->kind == E_RANGE) { // a:b:c without making the vector
            Value *a = eval(e->a), *c = eval(e->c), *st = e->b ? eval(e->b) : NULL;
            double x = scalar_of(a, "The start of a range"), z = scalar_of(c, "The end of a range");
            double step = st ? scalar_of(st, "The step of a range") : 1;
            unref(a);
            unref(c);
            unref(st);
            int n = range_count(x, step, z);
            for (int i = 0; i < n; i++) {
                double val = x + i * step;
                if (i == n - 1 && n > 1 && fabs(val - z) < fabs(step) * 1e-10) val = z;
                Value **loc = var_loc(s->slot);
                if (*loc && (*loc)->refs == 1 && (*loc)->cls == C_DBL && is_scalar(*loc)) (*loc)->d[0] = val;
                else set(loc, num(val));
                Status r = exec_block(s->body);
                if (r == ST_BREAK) break;
                if (r == ST_RETURN) return r;
            }
            return ST_NORMAL;
        }
        Value *v = eval(e);
        int cols = is_empty(v) ? 0 : v->c;
        for (int j = 0; j < cols; j++) {
            Value *col;
            if (v->cls == C_FUNC) col = ref(v);
            else {
                Value *jj = num(j + 1);
                Value *idx[2] = {NULL, jj};
                col = index_get(v, 2, idx);
                unref(jj);
            }
            var_set(s->slot, col);
            Status r = exec_block(s->body);
            if (r == ST_BREAK) break;
            if (r == ST_RETURN) {
                unref(v);
                return r;
            }
        }
        unref(v);
        return ST_NORMAL;
    }
    case S_WHILE:
        for (;;) {
            Value *c = eval(s->e);
            cur_line = s->line;
            bool t = truth(c);
            unref(c);
            if (!t) break;
            Status r = exec_block(s->body);
            if (r == ST_BREAK) break;
            if (r == ST_RETURN) return r;
        }
        return ST_NORMAL;
    case S_SWITCH: {
        Value *v = eval(s->e);
        for (int i = 0; i < s->nconds; i++) {
            Value *c = eval(s->conds[i]);
            bool m = switch_match(v, c);
            unref(c);
            if (m) {
                unref(v);
                return exec_block(s->blocks[i]);
            }
        }
        unref(v);
        return s->els ? exec_block(s->els) : ST_NORMAL;
    }
    case S_BREAK: return ST_BREAK;
    case S_CONTINUE: return ST_CONTINUE;
    case S_RETURN: return ST_RETURN;
    case S_TRY: {
        Catch c;
        c.prev = catcher;
        catcher = &c;
        Frame *volatile saved = F;
        volatile int saved_depth = depth, saved_ends = nends;
        const char *volatile saved_file = cur_file;
        if (setjmp(c.jb) == 0) {
            Status r = exec_block(s->body);
            catcher = c.prev;
            return r;
        }
        catcher = c.prev;
        F = saved;
        depth = saved_depth;
        nends = saved_ends;
        cur_file = saved_file;
        if (s->slot >= 0) var_set(s->slot, error_struct());
        return s->els ? exec_block(s->els) : ST_NORMAL;
    }
    case S_GLOBAL:
        for (int i = 0; i < s->nslots; i++) {
            const char *name = F->st->names[s->slots[i]];
            int g = sym_find(&globals, name);
            if (g < 0) {
                g = sym(&globals, name);
                global_boxes = xrealloc(global_boxes, sizeof(Value **) * globals.n);
                global_boxes[g] = xcalloc(1, sizeof(Value *));
                *global_boxes[g] = empty();
            }
            alias_slot(s->slots[i], global_boxes[g]);
        }
        return ST_NORMAL;
    case S_PERSISTENT: {
        Func *f = F->fn;
        if (!f) fail("persistent is only allowed inside a function");
        for (int i = 0; i < s->nslots; i++) {
            int slot = s->slots[i];
            if (slot >= f->npersist) {
                int n = slot + 8;
                f->persist = xrealloc(f->persist, sizeof(Value *) * n);
                for (int k = f->npersist; k < n; k++) f->persist[k] = NULL;
                f->npersist = n;
            }
            Value **box = (Value **)&f->persist[slot];
            if (!*box) {
                // a box that lives as long as the function
                Value **b = xcalloc(1, sizeof(Value *));
                *b = empty();
                f->persist[slot] = (Value *)b;
                box = (Value **)&f->persist[slot];
            }
            alias_slot(slot, (Value **)*box);
        }
        return ST_NORMAL;
    }
    case S_CMD: run_command(s); return ST_NORMAL;
    }
    return ST_NORMAL;
}

static Status exec_block(Stmt *s) {
    for (; s; s = s->next) {
        Status r = exec_stmt(s);
        if (r != ST_NORMAL) return r;
    }
    return ST_NORMAL;
}

// runs source text in the current workspace (eval, the prompt)
static void run_text(const char *src, const char *name) {
    Func *funcs = NULL;
    Stmt *body = parse_source(src, name, F->st, &funcs);
    if (funcs) {
        Func **t = &functions;
        while (*t) t = &(*t)->next;
        *t = funcs;
    }
    exec_block(body);
}

// --- built-in functions: helpers ------------------------------------------------------------

#define BI(name) static int bi_##name(int nin, Value **in, int nout, Value **out)

static const char *cur_builtin = "";

static void nargs(int nin, int lo, int hi) {
    if (nin < lo) fail("Not enough input arguments for %s", cur_builtin);
    if (hi >= 0 && nin > hi) fail("Too many input arguments for %s", cur_builtin);
}

static int int_arg(const Value *v, const char *what) {
    double d = scalar_of(v, what);
    if (d != floor(d) || isnan(d)) fail("%s must be a whole number", what);
    if (d > 2147483647.0) fail("%s is too large", what);
    return (int)d;
}

// sizes as zeros(n), zeros(r, c), zeros([r c]); text options at the end are skipped
static void size_args(int nin, Value **in, int *r, int *c) {
    while (nin > 0 && in[nin - 1]->cls == C_CHAR) nin--;
    if (nin >= 2 && in[nin - 2]->cls == C_CHAR) nin -= 2; // 'like', x
    *r = *c = 1;
    if (nin == 1) {
        Value *v = in[0];
        if (!is_num(v)) fail("Sizes must be numbers");
        if (numel(v) == 1) *r = *c = (int)v->d[0];
        else if (numel(v) >= 2) {
            *r = (int)v->d[0];
            *c = (int)v->d[1];
            for (int i = 2; i < numel(v); i++)
                if (v->d[i] != 1) fail("Only 2-D arrays are supported");
        } else *r = *c = 0;
    } else if (nin >= 2) {
        *r = int_arg(in[0], "A size");
        *c = int_arg(in[1], "A size");
        for (int i = 2; i < nin; i++)
            if (scalar_of(in[i], "A size") != 1) fail("Only 2-D arrays are supported");
    }
    if (*r < 0) *r = 0;
    if (*c < 0) *c = 0;
    if ((double)*r * *c > 2e8) fail("That array would be too large (%d x %d)", *r, *c);
}

static bool text_is(const Value *v, const char *s) {
    if (v->cls != C_CHAR || numel(v) != (int)strlen(s)) return false;
    for (int i = 0; s[i]; i++)
        if (tolower((int)v->d[i]) != tolower((unsigned char)s[i])) return false;
    return true;
}

static Value *filled(int cls, int r, int c, double x) {
    Value *v = val_alloc(cls, r, c);
    for (int i = 0; i < r * c; i++) v->d[i] = x;
    return v;
}

// the dimension a reduction works along: 1 rows, 2 columns, 0 everything
static int red_dim(const Value *v, int nin, Value **in, int k) {
    if (nin > k && !is_empty(in[k])) {
        if (text_is(in[k], "all")) return 0;
        if (in[k]->cls == C_CHAR) return v->r != 1 ? 1 : 2;
        int d = int_arg(in[k], "The dimension");
        if (d < 1) fail("The dimension must be positive");
        return d > 2 ? 3 : d;
    }
    return v->r != 1 ? 1 : 2;
}

// applies fn to each column (dim 1) or row (dim 2) of v
static Value *reduce(const Value *v, int dim, double (*fn)(double *x, int n), int cls) {
    if (!is_num(v)) fail("%s needs numbers, not %s", cur_builtin, class_name(v));
    int r = v->r, c = v->c;
    if (dim == 0) r = numel(v), c = 1, dim = 1;
    if (v->r == 0 && v->c == 0 && dim == 1) c = 1; // sum([]) is 0
    if (dim == 3) {
        Value *w = val_alloc(cls, v->r, v->c);
        for (int i = 0; i < numel(v); i++) {
            double x = v->d[i];
            w->d[i] = fn(&x, 1);
        }
        return w;
    }
    int outer = dim == 1 ? c : r, inner = dim == 1 ? r : c;
    Value *w = dim == 1 ? val_alloc(cls, 1, outer) : val_alloc(cls, outer, 1);
    double *buf = xmalloc(sizeof(double) * (inner ? inner : 1));
    for (int o = 0; o < outer; o++) {
        for (int i = 0; i < inner; i++) buf[i] = dim == 1 ? v->d[i + o * r] : v->d[o + i * r];
        w->d[o] = fn(buf, inner);
    }
    free(buf);
    return w;
}

static double f_sum(double *x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += x[i];
    return s;
}
static double f_prod(double *x, int n) {
    double s = 1;
    for (int i = 0; i < n; i++) s *= x[i];
    return s;
}
static double f_mean(double *x, int n) { return n ? f_sum(x, n) / n : NAN; }
static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    if (isnan(x)) return isnan(y) ? 0 : 1;
    if (isnan(y)) return -1;
    return x < y ? -1 : x > y;
}
static double f_median(double *x, int n) {
    if (!n) return NAN;
    qsort(x, n, sizeof(double), cmp_double);
    for (int i = 0; i < n; i++)
        if (isnan(x[i])) return NAN;
    return n % 2 ? x[n / 2] : (x[n / 2 - 1] + x[n / 2]) / 2;
}
static double f_mode(double *x, int n) {
    if (!n) return NAN;
    qsort(x, n, sizeof(double), cmp_double);
    double best = x[0];
    int bestn = 0;
    for (int i = 0; i < n;) {
        int j = i;
        while (j < n && x[j] == x[i]) j++;
        if (j - i > bestn) bestn = j - i, best = x[i];
        i = j;
    }
    return best;
}
static double f_var(double *x, int n) {
    if (n == 1) return 0;
    double m = f_mean(x, n), s = 0;
    for (int i = 0; i < n; i++) s += (x[i] - m) * (x[i] - m);
    return n ? s / (n - 1) : NAN;
}
static double f_std(double *x, int n) { return sqrt(f_var(x, n)); }
static double f_any(double *x, int n) {
    for (int i = 0; i < n; i++)
        if (x[i] != 0 && !isnan(x[i])) return 1;
    return 0;
}
static double f_all(double *x, int n) {
    for (int i = 0; i < n; i++)
        if (x[i] == 0) return 0;
    return 1;
}
static double f_nnz(double *x, int n) {
    double k = 0;
    for (int i = 0; i < n; i++) k += x[i] != 0;
    return k;
}

#define REDUCER(name, fn, cls)                                                                                         \
    BI(name) {                                                                                                         \
        nargs(nin, 1, 3);                                                                                              \
        out[0] = reduce(in[0], red_dim(in[0], nin, in, 1), fn, cls);                                                   \
        return 1;                                                                                                      \
    }
REDUCER(sum, f_sum, C_DBL)
REDUCER(prod, f_prod, C_DBL)
REDUCER(mean, f_mean, C_DBL)
REDUCER(median, f_median, C_DBL)
REDUCER(mode, f_mode, C_DBL)
REDUCER(any, f_any, C_BOOL)
REDUCER(all, f_all, C_BOOL)

BI(var) {
    nargs(nin, 1, 3);
    out[0] = reduce(in[0], red_dim(in[0], nin, in, 2), f_var, C_DBL);
    return 1;
}
BI(std) {
    nargs(nin, 1, 3);
    out[0] = reduce(in[0], red_dim(in[0], nin, in, 2), f_std, C_DBL);
    return 1;
}
BI(nnz) {
    nargs(nin, 1, 1);
    out[0] = reduce(in[0], 0, f_nnz, C_DBL);
    return 1;
}

static Value *cumulative(const Value *v, int dim, bool prod) {
    if (!is_num(v)) fail("%s needs numbers", cur_builtin);
    Value *w = mat(v->r, v->c);
    if (dim == 0) dim = 1;
    for (int j = 0; j < v->c; j++)
        for (int i = 0; i < v->r; i++) {
            double x = v->d[i + j * v->r];
            int pi_ = dim == 1 ? i - 1 : i, pj = dim == 1 ? j : j - 1;
            double prev = (pi_ >= 0 && pj >= 0) ? w->d[pi_ + pj * v->r] : (prod ? 1 : 0);
            w->d[i + j * v->r] = prod ? prev * x : prev + x;
        }
    return w;
}
BI(cumsum) {
    nargs(nin, 1, 2);
    out[0] = cumulative(in[0], red_dim(in[0], nin, in, 1), false);
    return 1;
}
BI(cumprod) {
    nargs(nin, 1, 2);
    out[0] = cumulative(in[0], red_dim(in[0], nin, in, 1), true);
    return 1;
}

// max and min: max(x), max(x, [], dim), max(a, b); [m, i] = max(x)
static int minmax(int nin, Value **in, int nout, Value **out, bool want_max) {
    nargs(nin, 1, 3);
    if (nin >= 2 && !is_empty(in[1])) {
        Value *a = in[0], *b = in[1];
        need_numeric(a, cur_builtin);
        need_numeric(b, cur_builtin);
        Value *gt = elementwise(want_max ? OP_GT : OP_LT, a, b);
        Value *w = mat(gt->r, gt->c);
        for (int j = 0; j < gt->c; j++)
            for (int i = 0; i < gt->r; i++) {
                double x = a->d[(a->r == 1 ? 0 : i) + (a->c == 1 ? 0 : j) * a->r];
                double y = b->d[(b->r == 1 ? 0 : i) + (b->c == 1 ? 0 : j) * b->r];
                double m = isnan(x) ? y : isnan(y) ? x : (want_max ? (x >= y ? x : y) : (x <= y ? x : y));
                w->d[i + j * gt->r] = m;
            }
        unref(gt);
        out[0] = w;
        return 1;
    }
    Value *v = in[0];
    need_numeric(v, cur_builtin);
    int dim = red_dim(v, nin, in, 2);
    int r = v->r, c = v->c;
    if (dim == 0) r = numel(v), c = 1, dim = 1;
    if (is_empty(v)) {
        out[0] = empty();
        if (nout > 1) out[1] = empty();
        return nout > 1 ? 2 : 1;
    }
    int outer = dim == 1 ? c : r, inner = dim == 1 ? r : c;
    Value *m = dim == 1 ? mat(1, outer) : mat(outer, 1);
    Value *ix = dim == 1 ? mat(1, outer) : mat(outer, 1);
    for (int o = 0; o < outer; o++) {
        double best = NAN;
        int bi = 0;
        for (int i = 0; i < inner; i++) {
            double x = dim == 1 ? v->d[i + o * r] : v->d[o + i * r];
            if (isnan(x)) continue;
            if (isnan(best) || (want_max ? x > best : x < best)) best = x, bi = i;
        }
        m->d[o] = best;
        ix->d[o] = bi + 1;
    }
    out[0] = m;
    if (nout > 1) {
        out[1] = ix;
        return 2;
    }
    unref(ix);
    return 1;
}
BI(max) { return minmax(nin, in, nout, out, true); }
BI(min) { return minmax(nin, in, nout, out, false); }

// --- elementwise math -----------------------------------------------------------------------

static double lgamma_pos(double x);
static double gamma_fn(double x) {
    if (x == floor(x) && x <= 0) return NAN;
    if (x == floor(x) && x <= 171) {
        double r = 1;
        for (int i = 2; i < x; i++) r *= i;
        return r;
    }
    if (x < 0.5) return M_PI / (sin(M_PI * x) * gamma_fn(1 - x));
    return exp(lgamma_pos(x));
}
static double lgamma_pos(double x) { // Lanczos approximation
    static const double g[] = {0.99999999999980993, 676.5203681218851, -1259.1392167224028, 771.32342877765313,
                               -176.61502916214059, 12.507343278686905, -0.13857109526572012,
                               9.9843695780195716e-6, 1.5056327351493116e-7};
    x -= 1;
    double a = g[0], t = x + 7.5;
    for (int i = 1; i < 9; i++) a += g[i] / (x + i);
    return 0.5 * log(2 * M_PI) + (x + 0.5) * log(t) - t + log(a);
}
static double d_sign(double x) { return x > 0 ? 1 : x < 0 ? -1 : x; }
static double d_fix(double x) { return trunc(x); }
static double d_round(double x) { return round(x); }
static double d_sqrt(double x) { return x < 0 ? NAN : sqrt(x); }
static double d_log(double x) { return x < 0 ? NAN : log(x); }
static double d_factorial(double x) {
    if (x < 0 || x != floor(x)) return NAN;
    return round(gamma_fn(x + 1));
}
static double d_isprime(double x) {
    if (x < 2 || x != floor(x)) return 0;
    if (x < 4) return 1;
    if (fmod(x, 2) == 0) return 0;
    for (double k = 3; k * k <= x; k += 2)
        if (fmod(x, k) == 0) return 0;
    return 1;
}
static double d_isnan(double x) { return isnan(x); }
static double d_isinf(double x) { return isinf(x); }
static double d_isfinite(double x) { return !isnan(x) && !isinf(x); }
static double d_sec(double x) { return 1 / cos(x); }
static double d_csc(double x) { return 1 / sin(x); }
static double d_cot(double x) { return 1 / tan(x); }
static double d_deg2rad(double x) { return x * M_PI / 180; }
static double d_rad2deg(double x) { return x * 180 / M_PI; }
static double d_identity(double x) { return x; }
static double d_zero(double x) { return 0; }
static double d_abs(double x) { return fabs(x); }
static double d_floor(double x) { return floor(x); }
static double d_ceil(double x) { return ceil(x); }
static double d_exp(double x) { return exp(x); }
static double d_log2(double x) { return x < 0 ? NAN : log2(x); }
static double d_log10(double x) { return x < 0 ? NAN : log10(x); }
static double d_log1p(double x) { return log1p(x); }
static double d_expm1(double x) { return expm1(x); }
static double d_sin(double x) { return sin(x); }
static double d_cos(double x) { return cos(x); }
static double d_tan(double x) { return tan(x); }
static double d_asin(double x) { return asin(x); }
static double d_acos(double x) { return acos(x); }
static double d_atan(double x) { return atan(x); }
static double d_sinh(double x) { return sinh(x); }
static double d_cosh(double x) { return cosh(x); }
static double d_tanh(double x) { return tanh(x); }
static double d_cbrt(double x) { return cbrt(x); }
static double d_sind(double x) { return sin(x * M_PI / 180); }
static double d_cosd(double x) { return cos(x * M_PI / 180); }
static double d_tand(double x) { return tan(x * M_PI / 180); }

static const struct {
    const char *name;
    double (*fn)(double);
    int cls;
} math1[] = {
    {"abs", d_abs, C_DBL}, {"sqrt", d_sqrt, C_DBL}, {"exp", d_exp, C_DBL}, {"log", d_log, C_DBL},
    {"log2", d_log2, C_DBL}, {"log10", d_log10, C_DBL}, {"log1p", d_log1p, C_DBL}, {"expm1", d_expm1, C_DBL},
    {"sin", d_sin, C_DBL}, {"cos", d_cos, C_DBL}, {"tan", d_tan, C_DBL}, {"asin", d_asin, C_DBL},
    {"acos", d_acos, C_DBL}, {"atan", d_atan, C_DBL}, {"sinh", d_sinh, C_DBL}, {"cosh", d_cosh, C_DBL},
    {"tanh", d_tanh, C_DBL}, {"sec", d_sec, C_DBL}, {"csc", d_csc, C_DBL}, {"cot", d_cot, C_DBL},
    {"sind", d_sind, C_DBL}, {"cosd", d_cosd, C_DBL}, {"tand", d_tand, C_DBL}, {"floor", d_floor, C_DBL},
    {"ceil", d_ceil, C_DBL}, {"fix", d_fix, C_DBL}, {"sign", d_sign, C_DBL}, {"gamma", gamma_fn, C_DBL},
    {"factorial", d_factorial, C_DBL}, {"isnan", d_isnan, C_BOOL}, {"isinf", d_isinf, C_BOOL},
    {"isfinite", d_isfinite, C_BOOL}, {"isprime", d_isprime, C_BOOL}, {"real", d_identity, C_DBL},
    {"conj", d_identity, C_DBL}, {"imag", d_zero, C_DBL}, {"deg2rad", d_deg2rad, C_DBL},
    {"rad2deg", d_rad2deg, C_DBL}, {"nthroot_", d_cbrt, C_DBL}, {"double", d_identity, C_DBL},
    {"single", d_identity, C_DBL},
};

static Value *map1(const Value *v, double (*fn)(double), int cls) {
    if (!is_num(v)) fail("%s needs numbers, not %s", cur_builtin, class_name(v));
    Value *w = val_alloc(cls, v->r, v->c);
    for (int i = 0; i < numel(v); i++) w->d[i] = fn(v->d[i]);
    return w;
}

static int math1_index;
BI(math1) {
    nargs(nin, 1, 1);
    out[0] = map1(in[0], math1[math1_index].fn, math1[math1_index].cls);
    return 1;
}

BI(round) {
    nargs(nin, 1, 2);
    if (nin == 1) {
        out[0] = map1(in[0], d_round, C_DBL);
        return 1;
    }
    int n = int_arg(in[1], "The number of digits");
    double p = pow(10, n);
    Value *w = map1(in[0], d_identity, C_DBL);
    for (int i = 0; i < numel(w); i++) w->d[i] = round(w->d[i] * p) / p;
    out[0] = w;
    return 1;
}

// elementwise functions of two arguments, with expansion
static Value *map2(const Value *a, const Value *b, double (*fn)(double, double), int cls) {
    need_numeric(a, cur_builtin);
    need_numeric(b, cur_builtin);
    Value *shape = elementwise(OP_ADD, a, b); // checks sizes
    Value *w = val_alloc(cls, shape->r, shape->c);
    for (int j = 0; j < w->c; j++)
        for (int i = 0; i < w->r; i++) {
            double x = a->d[(a->r == 1 ? 0 : i) + (a->c == 1 ? 0 : j) * a->r];
            double y = b->d[(b->r == 1 ? 0 : i) + (b->c == 1 ? 0 : j) * b->r];
            w->d[i + j * w->r] = fn(x, y);
        }
    unref(shape);
    return w;
}
static double d_mod(double a, double b) {
    if (b == 0) return a;
    double m = a - floor(a / b) * b;
    if (m != 0 && fabs(m - b) < fabs(b) * 1e-15) m = 0;
    return m;
}
static double d_rem(double a, double b) { return b == 0 ? a : a - trunc(a / b) * b; }
static double d_atan2(double a, double b) { return atan2(a, b); }
static double d_hypot(double a, double b) { return hypot(a, b); }
static double d_pow(double a, double b) { return pow(a, b); }
static double d_nthroot(double a, double n) {
    if (a < 0 && fmod(n, 2) == 1) return -pow(-a, 1 / n);
    return pow(a, 1 / n);
}
static double d_gcd(double a, double b) {
    a = fabs(a), b = fabs(b);
    while (b) {
        double t = fmod(a, b);
        a = b;
        b = t;
    }
    return a;
}
static double d_lcm(double a, double b) {
    double g = d_gcd(a, b);
    return g ? fabs(a * b) / g : 0;
}
static double d_bitand(double a, double b) { return (double)((uint64_t)a & (uint64_t)b); }
static double d_bitor(double a, double b) { return (double)((uint64_t)a | (uint64_t)b); }
static double d_bitxor(double a, double b) { return (double)((uint64_t)a ^ (uint64_t)b); }
static double d_bitshift(double a, double n) {
    return n >= 0 ? (double)((uint64_t)a << (int)n) : (double)((uint64_t)a >> (int)-n);
}
static double d_nchoosek(double n, double k) {
    if (k < 0 || k > n) return 0;
    double r = 1;
    if (k > n - k) k = n - k;
    for (int i = 1; i <= k; i++) r = r * (n - k + i) / i;
    return round(r);
}
static double d_plus(double a, double b) { return a + b; }
static double d_minus(double a, double b) { return a - b; }
static double d_times(double a, double b) { return a * b; }
static double d_rdivide(double a, double b) { return a / b; }
static double d_idivide(double a, double b) { return trunc(a / b); }

static const struct {
    const char *name;
    double (*fn)(double, double);
} math2[] = {
    {"mod", d_mod}, {"rem", d_rem}, {"atan2", d_atan2}, {"hypot", d_hypot}, {"power", d_pow},
    {"nthroot", d_nthroot}, {"gcd", d_gcd}, {"lcm", d_lcm}, {"bitand", d_bitand}, {"bitor", d_bitor},
    {"bitxor", d_bitxor}, {"bitshift", d_bitshift}, {"plus", d_plus}, {"minus", d_minus}, {"times", d_times},
    {"rdivide", d_rdivide}, {"idivide", d_idivide},
};
static int math2_index;
BI(math2) {
    nargs(nin, 2, 2);
    out[0] = map2(in[0], in[1], math2[math2_index].fn, C_DBL);
    return 1;
}
BI(nchoosek) {
    nargs(nin, 2, 2);
    if (!is_scalar(in[0])) fail("nchoosek of a vector is not supported; give n and k as numbers");
    out[0] = map2(in[0], in[1], d_nchoosek, C_DBL);
    return 1;
}

BI(mtimes) { nargs(nin, 2, 2); out[0] = matmul(in[0], in[1]); return 1; }
BI(mrdivide) { nargs(nin, 2, 2); out[0] = mrdivide(in[0], in[1]); return 1; }
BI(mldivide) { nargs(nin, 2, 2); out[0] = mldivide(in[0], in[1]); return 1; }
BI(mpower) { nargs(nin, 2, 2); out[0] = mpower(in[0], in[1]); return 1; }
BI(transpose) { nargs(nin, 1, 1); out[0] = transpose(in[0]); return 1; }
BI(uminus) { nargs(nin, 1, 1); out[0] = unary(OP_NEG, in[0]); return 1; }
BI(not) { nargs(nin, 1, 1); out[0] = unary(OP_NOT, in[0]); return 1; }
#define CMPFN(name, op)                                                                                                \
    BI(name) {                                                                                                         \
        nargs(nin, 2, 2);                                                                                              \
        out[0] = binary(op, in[0], in[1]);                                                                             \
        return 1;                                                                                                      \
    }
CMPFN(eq, OP_EQ)
CMPFN(ne, OP_NE)
CMPFN(lt, OP_LT)
CMPFN(le, OP_LE)
CMPFN(gt, OP_GT)
CMPFN(ge, OP_GE)
CMPFN(and, OP_AND)
CMPFN(or, OP_OR)
BI(xor) {
    nargs(nin, 2, 2);
    Value *a = elementwise(OP_NE, in[0], in[1]);
    Value *x = map1(in[0], d_identity, C_DBL), *y = map1(in[1], d_identity, C_DBL);
    for (int i = 0; i < numel(x); i++) x->d[i] = x->d[i] != 0;
    for (int i = 0; i < numel(y); i++) y->d[i] = y->d[i] != 0;
    unref(a);
    out[0] = elementwise(OP_NE, x, y);
    unref(x);
    unref(y);
    return 1;
}

// --- making arrays --------------------------------------------------------------------------

BI(zeros) { int r, c; size_args(nin, in, &r, &c); out[0] = mat(r, c); return 1; }
BI(ones) { int r, c; size_args(nin, in, &r, &c); out[0] = filled(C_DBL, r, c, 1); return 1; }
BI(nan) { int r, c; size_args(nin, in, &r, &c); out[0] = filled(C_DBL, r, c, NAN); return 1; }
BI(inf) { int r, c; size_args(nin, in, &r, &c); out[0] = filled(C_DBL, r, c, INFINITY); return 1; }
BI(pi) { int r, c; size_args(nin, in, &r, &c); out[0] = filled(C_DBL, r, c, M_PI); return 1; }
BI(e) { int r, c; size_args(nin, in, &r, &c); out[0] = filled(C_DBL, r, c, M_E); return 1; }
BI(true) { int r, c; size_args(nin, in, &r, &c); out[0] = filled(C_BOOL, r, c, 1); return 1; }
BI(false) { int r, c; size_args(nin, in, &r, &c); out[0] = filled(C_BOOL, r, c, 0); return 1; }
BI(eps) {
    if (nin == 1 && is_num(in[0]) && !is_empty(in[0])) {
        double x = fabs(in[0]->d[0]);
        int e;
        frexp(x, &e);
        out[0] = num(x == 0 ? 4.9406564584124654e-324 : ldexp(1, e - 53));
        return 1;
    }
    int r, c;
    size_args(nin, in, &r, &c);
    out[0] = filled(C_DBL, r, c, 2.220446049250313e-16);
    return 1;
}
BI(realmax) { out[0] = num(1.7976931348623157e308); return 1; }
BI(realmin) { out[0] = num(2.2250738585072014e-308); return 1; }
BI(flintmax) { out[0] = num(9007199254740992.0); return 1; }

static double int_lo(const char *t) {
    if (!strcmp(t, "int8")) return -128;
    if (!strcmp(t, "int16")) return -32768;
    if (!strcmp(t, "int32")) return -2147483648.0;
    if (!strcmp(t, "int64")) return -9223372036854775808.0;
    return 0;
}
static double int_hi(const char *t) {
    if (!strcmp(t, "int8")) return 127;
    if (!strcmp(t, "uint8")) return 255;
    if (!strcmp(t, "int16")) return 32767;
    if (!strcmp(t, "uint16")) return 65535;
    if (!strcmp(t, "int32")) return 2147483647.0;
    if (!strcmp(t, "uint32")) return 4294967295.0;
    if (!strcmp(t, "int64")) return 9223372036854775807.0;
    return 18446744073709551615.0;
}
BI(intmax) {
    char *t = nin ? want_text(in[0], "The type") : xstrdup("int32");
    out[0] = num(int_hi(t));
    free(t);
    return 1;
}
BI(intmin) {
    char *t = nin ? want_text(in[0], "The type") : xstrdup("int32");
    out[0] = num(int_lo(t));
    free(t);
    return 1;
}

// int8(x) ... uint64(x): rounded and saturated (kept as doubles)
static int int_index;
static const char *int_types[] = {"int8", "uint8", "int16", "uint16", "int32", "uint32", "int64", "uint64"};
BI(inttype) {
    nargs(nin, 1, 1);
    const char *t = int_types[int_index];
    Value *w = map1(in[0], d_identity, C_DBL);
    double lo = int_lo(t), hi = int_hi(t);
    for (int i = 0; i < numel(w); i++) {
        double x = round(w->d[i]);
        if (isnan(x)) x = 0;
        w->d[i] = x < lo ? lo : x > hi ? hi : x;
    }
    out[0] = w;
    return 1;
}

BI(eye) {
    int r, c;
    size_args(nin, in, &r, &c);
    Value *w = mat(r, c);
    for (int i = 0; i < r && i < c; i++) w->d[i + i * r] = 1;
    out[0] = w;
    return 1;
}

static uint64_t rng_state = 0x853c49e6748fea9bULL;
static double rand01(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return ((rng_state >> 11) + 0.5) * (1.0 / 9007199254740992.0);
}
static double randn1(void) {
    double u = rand01(), v = rand01();
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}
BI(rng) {
    if (nin >= 1 && is_num(in[0]) && !is_empty(in[0])) {
        rng_state = 0x9E3779B97F4A7C15ULL ^ ((uint64_t)in[0]->d[0] * 0x2545F4914F6CDD1DULL + 1);
        for (int i = 0; i < 8; i++) rand01();
    } else if (nin >= 1 && text_is(in[0], "shuffle")) {
        rng_state ^= (uint64_t)time(NULL) * 0x2545F4914F6CDD1DULL;
        if (!rng_state) rng_state = 1;
    }
    return 0;
}
BI(rand) {
    int r, c;
    size_args(nin, in, &r, &c);
    Value *w = mat(r, c);
    for (int i = 0; i < r * c; i++) w->d[i] = rand01();
    out[0] = w;
    return 1;
}
BI(randn) {
    int r, c;
    size_args(nin, in, &r, &c);
    Value *w = mat(r, c);
    for (int i = 0; i < r * c; i++) w->d[i] = randn1();
    out[0] = w;
    return 1;
}
BI(randi) {
    nargs(nin, 1, 3);
    double lo = 1, hi;
    if (numel(in[0]) >= 2) lo = in[0]->d[0], hi = in[0]->d[1];
    else hi = scalar_of(in[0], "The largest value");
    int r, c;
    size_args(nin - 1, in + 1, &r, &c);
    Value *w = mat(r, c);
    for (int i = 0; i < r * c; i++) w->d[i] = lo + floor(rand01() * (hi - lo + 1));
    out[0] = w;
    return 1;
}
BI(randperm) {
    nargs(nin, 1, 2);
    int n = int_arg(in[0], "n"), k = nin > 1 ? int_arg(in[1], "k") : n;
    Value *w = mat(1, n);
    for (int i = 0; i < n; i++) w->d[i] = i + 1;
    for (int i = n - 1; i > 0; i--) {
        int j = (int)(rand01() * (i + 1));
        double t = w->d[i];
        w->d[i] = w->d[j];
        w->d[j] = t;
    }
    resize(w, 1, k < n ? k : n);
    out[0] = w;
    return 1;
}

BI(linspace) {
    nargs(nin, 2, 3);
    double a = scalar_of(in[0], "The start"), b = scalar_of(in[1], "The end");
    int n = nin > 2 ? (int)floor(scalar_of(in[2], "The count")) : 100;
    if (n < 1) n = 1;
    Value *w = mat(1, n);
    for (int i = 0; i < n; i++) w->d[i] = n == 1 ? b : a + (b - a) * i / (n - 1);
    out[0] = w;
    return 1;
}
BI(colon) {
    nargs(nin, 2, 3);
    double a = scalar_of(in[0], "The start"), s = nin == 3 ? scalar_of(in[1], "The step") : 1;
    double b = scalar_of(in[nin - 1], "The end");
    out[0] = range(a, s, b);
    return 1;
}

BI(repmat) {
    nargs(nin, 2, 3);
    int rr, cc;
    size_args(nin - 1, in + 1, &rr, &cc);
    Value *v = in[0];
    Value *w = like(v, v->r * rr, v->c * cc);
    for (int bj = 0; bj < cc; bj++)
        for (int bi = 0; bi < rr; bi++)
            for (int j = 0; j < v->c; j++)
                for (int i = 0; i < v->r; i++) {
                    int di = (bi * v->r + i) + (bj * v->c + j) * w->r;
                    if (v->cls <= C_CHAR) w->d[di] = v->d[i + j * v->r];
                    else elem_copy(w, di, v, i + j * v->r);
                }
    out[0] = w;
    return 1;
}

BI(reshape) {
    nargs(nin, 2, 3);
    Value *v = in[0];
    int n = numel(v), r, c;
    if (nin == 3) {
        bool er = is_empty(in[1]), ec = is_empty(in[2]);
        r = er ? -1 : int_arg(in[1], "A size");
        c = ec ? -1 : int_arg(in[2], "A size");
        if (er && c > 0) r = n / c;
        if (ec && r > 0) c = n / r;
    } else {
        size_args(1, in + 1, &r, &c);
    }
    if (r * c != n) fail("reshape: %d elements can't become %dx%d", n, r, c);
    Value *w = copy(v);
    w->r = r;
    w->c = c;
    out[0] = w;
    return 1;
}

BI(magic) {
    nargs(nin, 1, 1);
    int n = int_arg(in[0], "n");
    if (n < 1) {
        out[0] = empty();
        return 1;
    }
    Value *w = mat(n, n);
#define M(i, j) w->d[(i) + (j) * n]
    if (n == 2) {
        M(0, 0) = 4, M(0, 1) = 3, M(1, 0) = 1, M(1, 1) = 2;
    } else if (n % 2 == 1) {
        int i = 0, j = n / 2;
        for (int k = 1; k <= n * n; k++) {
            M(i, j) = k;
            int ni = (i - 1 + n) % n, nj = (j + 1) % n;
            if (M(ni, nj)) ni = (i + 1) % n, nj = j;
            i = ni, j = nj;
        }
    } else if (n % 4 == 0) {
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++) {
                int k = i * n + j + 1;
                bool keep = ((i % 4 == 0 || i % 4 == 3) && (j % 4 == 0 || j % 4 == 3)) ||
                            ((i % 4 == 1 || i % 4 == 2) && (j % 4 == 1 || j % 4 == 2));
                M(i, j) = keep ? n * n + 1 - k : k;
            }
    } else { // singly even: LUX-like quadrant method
        int h = n / 2, sub = h * h, k = (n - 2) / 4;
        Value *q = mat(h, h);
        int i = 0, j = h / 2;
        for (int x = 1; x <= sub; x++) {
            q->d[i + j * h] = x;
            int ni = (i - 1 + h) % h, nj = (j + 1) % h;
            if (q->d[ni + nj * h]) ni = (i + 1) % h, nj = j;
            i = ni, j = nj;
        }
        for (int a = 0; a < h; a++)
            for (int b = 0; b < h; b++) {
                double v = q->d[a + b * h];
                M(a, b) = v;
                M(a + h, b + h) = v + sub;
                M(a, b + h) = v + 2 * sub;
                M(a + h, b) = v + 3 * sub;
            }
        for (int a = 0; a < h; a++) {
            for (int b = 0; b < n; b++) {
                bool swap = (b < k && !(a == h / 2)) || (a == h / 2 && b >= 1 && b <= k) || (b > n - k);
                if (swap) {
                    double t = M(a, b);
                    M(a, b) = M(a + h, b);
                    M(a + h, b) = t;
                }
            }
        }
        unref(q);
    }
#undef M
    out[0] = w;
    return 1;
}

BI(diag) {
    nargs(nin, 1, 2);
    Value *v = in[0];
    int k = nin > 1 ? int_arg(in[1], "k") : 0;
    need_numeric(v, "diag");
    if (is_vec(v)) {
        int n = numel(v), m = n + abs(k);
        Value *w = mat(m, m);
        for (int i = 0; i < n; i++) {
            int r = k >= 0 ? i : i - k, c = k >= 0 ? i + k : i;
            w->d[r + c * m] = v->d[i];
        }
        out[0] = w;
        return 1;
    }
    List l = {0};
    for (int i = 0; i < v->r; i++) {
        int c = i + k;
        if (c >= 0 && c < v->c) list_push(&l, num(v->d[i + c * v->r]));
    }
    Value *w = mat(l.n, 1);
    for (int i = 0; i < l.n; i++) w->d[i] = l.v[i]->d[0];
    list_free(&l);
    out[0] = w;
    return 1;
}

BI(meshgrid) {
    nargs(nin, 1, 2);
    Value *x = in[0], *y = nin > 1 ? in[1] : in[0];
    int nx = numel(x), ny = numel(y);
    Value *X = mat(ny, nx), *Y = mat(ny, nx);
    for (int j = 0; j < nx; j++)
        for (int i = 0; i < ny; i++) X->d[i + j * ny] = x->d[j], Y->d[i + j * ny] = y->d[i];
    out[0] = X;
    if (nout > 1) {
        out[1] = Y;
        return 2;
    }
    unref(Y);
    return 1;
}

BI(cat) {
    nargs(nin, 1, -1);
    int d = int_arg(in[0], "The dimension");
    if (d != 1 && d != 2) fail("Only 2-D arrays are supported");
    out[0] = concat(in + 1, nin - 1, d == 2);
    return 1;
}
BI(horzcat) { out[0] = concat(in, nin, true); return 1; }
BI(vertcat) { out[0] = concat(in, nin, false); return 1; }

BI(triu) {
    nargs(nin, 1, 2);
    int k = nin > 1 ? int_arg(in[1], "k") : 0;
    Value *w = copy(in[0]);
    need_numeric(w, "triu");
    for (int j = 0; j < w->c; j++)
        for (int i = 0; i < w->r; i++)
            if (j - i < k) w->d[i + j * w->r] = 0;
    out[0] = w;
    return 1;
}
BI(tril) {
    nargs(nin, 1, 2);
    int k = nin > 1 ? int_arg(in[1], "k") : 0;
    Value *w = copy(in[0]);
    need_numeric(w, "tril");
    for (int j = 0; j < w->c; j++)
        for (int i = 0; i < w->r; i++)
            if (j - i > k) w->d[i + j * w->r] = 0;
    out[0] = w;
    return 1;
}

static Value *flip(const Value *v, bool lr) {
    Value *w = like(v, v->r, v->c);
    for (int j = 0; j < v->c; j++)
        for (int i = 0; i < v->r; i++) {
            int si = lr ? i + (v->c - 1 - j) * v->r : (v->r - 1 - i) + j * v->r;
            if (v->cls <= C_CHAR) w->d[i + j * v->r] = v->d[si];
            else elem_copy(w, i + j * v->r, v, si);
        }
    return w;
}
BI(fliplr) { nargs(nin, 1, 1); out[0] = flip(in[0], true); return 1; }
BI(flipud) { nargs(nin, 1, 1); out[0] = flip(in[0], false); return 1; }
BI(flip) {
    nargs(nin, 1, 2);
    int d = red_dim(in[0], nin, in, 1);
    out[0] = flip(in[0], d == 2);
    return 1;
}
BI(rot90) {
    nargs(nin, 1, 2);
    int k = nin > 1 ? int_arg(in[1], "k") : 1;
    k = ((k % 4) + 4) % 4;
    Value *w = ref(in[0]);
    for (int t = 0; t < k; t++) {
        Value *tr = transpose(w);
        Value *f = flip(tr, false);
        unref(tr);
        unref(w);
        w = f;
    }
    out[0] = w;
    return 1;
}
BI(circshift) {
    nargs(nin, 2, 3);
    Value *v = in[0];
    int k = int_arg(in[1], "The shift");
    int dim = nin > 2 ? int_arg(in[2], "The dimension") : (v->r == 1 ? 2 : 1);
    Value *w = like(v, v->r, v->c);
    for (int j = 0; j < v->c; j++)
        for (int i = 0; i < v->r; i++) {
            int ni = i, nj = j;
            if (dim == 1) ni = ((i + k) % v->r + v->r) % v->r;
            else nj = ((j + k) % v->c + v->c) % v->c;
            if (v->cls <= C_CHAR) w->d[ni + nj * v->r] = v->d[i + j * v->r];
            else elem_copy(w, ni + nj * v->r, v, i + j * v->r);
        }
    out[0] = w;
    return 1;
}

BI(diff) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    need_numeric(v, "diff");
    if (is_vec(v)) {
        int n = numel(v);
        Value *w = v->r == 1 ? mat(1, n > 0 ? n - 1 : 0) : mat(n > 0 ? n - 1 : 0, 1);
        for (int i = 0; i + 1 < n; i++) w->d[i] = v->d[i + 1] - v->d[i];
        out[0] = w;
        return 1;
    }
    Value *w = mat(v->r > 0 ? v->r - 1 : 0, v->c);
    for (int j = 0; j < v->c; j++)
        for (int i = 0; i + 1 < v->r; i++) w->d[i + j * w->r] = v->d[i + 1 + j * v->r] - v->d[i + j * v->r];
    out[0] = w;
    return 1;
}

// --- sizes and types ------------------------------------------------------------------------

BI(size) {
    nargs(nin, 1, 2);
    Value *v = in[0];
    if (nin == 2) {
        int d = int_arg(in[1], "The dimension");
        out[0] = num(d == 1 ? v->r : d == 2 ? v->c : 1);
        return 1;
    }
    if (nout <= 1) {
        Value *w = mat(1, 2);
        w->d[0] = v->r;
        w->d[1] = v->c;
        out[0] = w;
        return 1;
    }
    out[0] = num(v->r);
    out[1] = num(v->c);
    for (int i = 2; i < nout; i++) out[i] = num(1);
    return nout;
}
BI(numel) { nargs(nin, 1, -1); out[0] = num(numel(in[0])); return 1; }
BI(length) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    out[0] = num(is_empty(v) ? 0 : v->r > v->c ? v->r : v->c);
    return 1;
}
BI(ndims) { nargs(nin, 1, 1); out[0] = num(2); return 1; }
BI(isempty) { nargs(nin, 1, 1); out[0] = boolean(is_empty(in[0])); return 1; }
BI(isscalar) { nargs(nin, 1, 1); out[0] = boolean(is_scalar(in[0])); return 1; }
BI(isvector) { nargs(nin, 1, 1); out[0] = boolean(is_vec(in[0]) && !is_empty(in[0])); return 1; }
BI(isrow) { nargs(nin, 1, 1); out[0] = boolean(in[0]->r == 1); return 1; }
BI(iscolumn) { nargs(nin, 1, 1); out[0] = boolean(in[0]->c == 1); return 1; }
BI(ismatrix) { nargs(nin, 1, 1); out[0] = boolean(true); return 1; }
BI(issquare) { nargs(nin, 1, 1); out[0] = boolean(in[0]->r == in[0]->c); return 1; }

BI(class) { nargs(nin, 1, 1); out[0] = str(class_name(in[0])); return 1; }
BI(isnumeric) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_DBL); return 1; }
BI(isfloat) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_DBL); return 1; }
BI(isinteger) { nargs(nin, 1, 1); out[0] = boolean(false); return 1; }
BI(isreal) { nargs(nin, 1, 1); out[0] = boolean(true); return 1; }
BI(ischar) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_CHAR && !in[0]->isstr); return 1; }
BI(isstring) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_CHAR && in[0]->isstr); return 1; }
BI(istext) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_CHAR); return 1; }
BI(iscell) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_CELL); return 1; }
BI(isstruct) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_STRUCT); return 1; }
BI(islogical) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_BOOL); return 1; }
BI(is_function_handle) { nargs(nin, 1, 1); out[0] = boolean(in[0]->cls == C_FUNC); return 1; }
static bool cellstr_ok(const Value *v) {
    if (v->cls != C_CELL) return false;
    for (int i = 0; i < numel(v); i++)
        if (!v->cell[i] || v->cell[i]->cls != C_CHAR || v->cell[i]->r > 1) {
            if (v->cell[i] && v->cell[i]->cls == C_CHAR) continue;
            if (!v->cell[i]) return false;
            return false;
        }
    return true;
}
BI(iscellstr) { nargs(nin, 1, 1); out[0] = boolean(cellstr_ok(in[0])); return 1; }
BI(isa) {
    nargs(nin, 2, 2);
    char *t = want_text(in[1], "The class name");
    const char *c = class_name(in[0]);
    bool r = !strcmp(t, c) || (!strcmp(t, "numeric") && in[0]->cls == C_DBL) ||
             (!strcmp(t, "float") && in[0]->cls == C_DBL) || (!strcmp(t, "char") && in[0]->cls == C_CHAR);
    free(t);
    out[0] = boolean(r);
    return 1;
}
BI(logical) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    need_numeric(v, "logical");
    Value *w = val_alloc(C_BOOL, v->r, v->c);
    for (int i = 0; i < numel(v); i++) {
        if (isnan(v->d[i])) fail("NaN can't be converted to logical");
        w->d[i] = v->d[i] != 0;
    }
    out[0] = w;
    return 1;
}

BI(isequal) {
    nargs(nin, 2, -1);
    extern bool values_equal(const Value *a, const Value *b);
    bool eq = true;
    for (int i = 1; i < nin && eq; i++) eq = values_equal(in[0], in[i]);
    out[0] = boolean(eq);
    return 1;
}

bool values_equal(const Value *a, const Value *b) {
    if (a->r != b->r || a->c != b->c) return false;
    if (is_num(a) && is_num(b)) {
        for (int i = 0; i < numel(a); i++)
            if (a->d[i] != b->d[i]) return false;
        return true;
    }
    if (a->cls != b->cls) return false;
    if (a->cls == C_CELL) {
        for (int i = 0; i < numel(a); i++) {
            Value *x = a->cell[i] ? ref(a->cell[i]) : empty(), *y = b->cell[i] ? ref(b->cell[i]) : empty();
            bool e = values_equal(x, y);
            unref(x);
            unref(y);
            if (!e) return false;
        }
        return true;
    }
    if (a->cls == C_STRUCT) {
        if (a->nf != b->nf) return false;
        for (int k = 0; k < a->nf; k++) {
            int bk = field_index(b, a->names[k]);
            if (bk < 0) return false;
            for (int i = 0; i < numel(a); i++) {
                Value *x = get_field(a, i, k), *y = get_field(b, i, bk);
                bool e = values_equal(x, y);
                unref(x);
                unref(y);
                if (!e) return false;
            }
        }
        return true;
    }
    if (a->cls == C_FUNC) return a->fh == b->fh;
    return false;
}

// --- finding and sorting --------------------------------------------------------------------

BI(find) {
    nargs(nin, 1, 3);
    Value *v = in[0];
    need_numeric(v, "find");
    int limit = nin > 1 ? int_arg(in[1], "n") : -1;
    bool last = nin > 2 && text_is(in[2], "last");
    int n = numel(v), k = 0;
    int *at = xmalloc(sizeof(int) * (n ? n : 1));
    if (last) {
        for (int i = n - 1; i >= 0 && (limit < 0 || k < limit); i--)
            if (v->d[i] != 0) at[k++] = i;
        for (int i = 0; i < k / 2; i++) {
            int t = at[i];
            at[i] = at[k - 1 - i];
            at[k - 1 - i] = t;
        }
    } else {
        for (int i = 0; i < n && (limit < 0 || k < limit); i++)
            if (v->d[i] != 0) at[k++] = i;
    }
    bool row = v->r == 1 && v->c != 1;
    if (nout >= 2) {
        Value *r = row ? mat(1, k) : mat(k, 1), *c = row ? mat(1, k) : mat(k, 1);
        for (int i = 0; i < k; i++) r->d[i] = at[i] % (v->r ? v->r : 1) + 1, c->d[i] = at[i] / (v->r ? v->r : 1) + 1;
        out[0] = r;
        out[1] = c;
        int m = 2;
        if (nout >= 3) {
            Value *x = row ? mat(1, k) : mat(k, 1);
            for (int i = 0; i < k; i++) x->d[i] = v->d[at[i]];
            out[m++] = x;
        }
        free(at);
        return m;
    }
    Value *w = row ? mat(1, k) : mat(k, 1);
    if (is_empty(v) || (k == 0 && v->r == 0 && v->c == 0)) {
        unref(w);
        w = mat(0, 0);
        if (row) w->r = 1;
    }
    for (int i = 0; i < k; i++) w->d[i] = at[i] + 1;
    free(at);
    out[0] = w;
    return 1;
}

typedef struct {
    double x;
    const char *s; // for text sorting
    int i;
} SortItem;
static bool sort_desc;
static int sort_cmp(const void *a, const void *b) {
    const SortItem *p = a, *q = b;
    int c;
    if (p->s || q->s) c = strcmp(p->s ? p->s : "", q->s ? q->s : "");
    else c = cmp_double(&p->x, &q->x);
    if (sort_desc && !(p->s == NULL && (isnan(p->x) || isnan(q->x)))) c = -c;
    return c ? c : p->i - q->i; // stable
}

static char **cell_texts(const Value *c, const char *what) {
    char **t = xmalloc(sizeof(char *) * (numel(c) ? numel(c) : 1));
    for (int i = 0; i < numel(c); i++) {
        Value *x = c->cell[i];
        if (x && x->cls != C_CHAR && !(is_num(x) && is_empty(x))) fail("%s must hold only text", what);
        t[i] = x ? text_of(x) : xstrdup("");
    }
    return t;
}
static void free_texts(char **t, int n) {
    for (int i = 0; i < n; i++) free(t[i]);
    free(t);
}

BI(sort) {
    nargs(nin, 1, 3);
    Value *v = in[0];
    sort_desc = false;
    int dimarg = 0;
    for (int i = 1; i < nin; i++) {
        if (text_is(in[i], "descend")) sort_desc = true;
        else if (text_is(in[i], "ascend")) sort_desc = false;
        else dimarg = int_arg(in[i], "The dimension");
    }
    if (v->cls == C_CELL) {
        int n = numel(v);
        char **t = cell_texts(v, "sort: the cell array");
        SortItem *it = xmalloc(sizeof(SortItem) * (n ? n : 1));
        for (int i = 0; i < n; i++) it[i].s = t[i], it[i].i = i, it[i].x = 0;
        qsort(it, n, sizeof(SortItem), sort_cmp);
        Value *w = like(v, v->r, v->c), *ix = mat(v->r, v->c);
        for (int i = 0; i < n; i++) {
            elem_copy(w, i, v, it[i].i);
            ix->d[i] = it[i].i + 1;
        }
        free(it);
        free_texts(t, n);
        out[0] = w;
        if (nout > 1) {
            out[1] = ix;
            return 2;
        }
        unref(ix);
        return 1;
    }
    need_numeric(v, "sort");
    int dim = dimarg ? dimarg : (v->r != 1 ? 1 : 2);
    Value *w = like(v, v->r, v->c), *ix = mat(v->r, v->c);
    int outer = dim == 1 ? v->c : v->r, inner = dim == 1 ? v->r : v->c;
    SortItem *it = xmalloc(sizeof(SortItem) * (inner ? inner : 1));
    for (int o = 0; o < outer; o++) {
        for (int i = 0; i < inner; i++) {
            int at = dim == 1 ? i + o * v->r : o + i * v->r;
            it[i].x = v->d[at];
            it[i].s = NULL;
            it[i].i = i;
        }
        qsort(it, inner, sizeof(SortItem), sort_cmp);
        for (int i = 0; i < inner; i++) {
            int at = dim == 1 ? i + o * v->r : o + i * v->r;
            w->d[at] = it[i].x;
            ix->d[at] = it[i].i + 1;
        }
    }
    free(it);
    out[0] = w;
    if (nout > 1) {
        out[1] = ix;
        return 2;
    }
    unref(ix);
    return 1;
}

BI(sortrows) {
    nargs(nin, 1, 2);
    Value *v = in[0];
    need_numeric(v, "sortrows");
    int ncols = nin > 1 ? numel(in[1]) : v->c;
    int *cols = xmalloc(sizeof(int) * (ncols ? ncols : 1));
    for (int k = 0; k < ncols; k++) cols[k] = nin > 1 ? (int)in[1]->d[k] : k + 1;
    int *order = xmalloc(sizeof(int) * (v->r ? v->r : 1));
    for (int i = 0; i < v->r; i++) order[i] = i;
    // insertion sort keeps equal rows in order
    for (int i = 1; i < v->r; i++) {
        int x = order[i], j = i - 1;
        for (; j >= 0; j--) {
            int c = 0;
            for (int k = 0; k < ncols && !c; k++) {
                int col = abs(cols[k]) - 1;
                double a = v->d[order[j] + col * v->r], b = v->d[x + col * v->r];
                c = a < b ? -1 : a > b;
                if (cols[k] < 0) c = -c;
            }
            if (c <= 0) break;
            order[j + 1] = order[j];
        }
        order[j + 1] = x;
    }
    Value *w = like(v, v->r, v->c), *ix = mat(v->r, 1);
    for (int i = 0; i < v->r; i++) {
        for (int j = 0; j < v->c; j++) w->d[i + j * v->r] = v->d[order[i] + j * v->r];
        ix->d[i] = order[i] + 1;
    }
    free(order);
    free(cols);
    out[0] = w;
    if (nout > 1) {
        out[1] = ix;
        return 2;
    }
    unref(ix);
    return 1;
}

BI(unique) {
    nargs(nin, 1, 2);
    Value *v = in[0];
    bool stable = nin > 1 && text_is(in[1], "stable");
    int n = numel(v);
    SortItem *it = xmalloc(sizeof(SortItem) * (n ? n : 1));
    char **t = NULL;
    if (v->cls == C_CELL) {
        t = cell_texts(v, "unique: the cell array");
        for (int i = 0; i < n; i++) it[i].s = t[i], it[i].x = 0, it[i].i = i;
    } else {
        need_numeric(v, "unique");
        for (int i = 0; i < n; i++) it[i].s = NULL, it[i].x = v->d[i], it[i].i = i;
    }
    sort_desc = false;
    qsort(it, n, sizeof(SortItem), sort_cmp);
    // groups of equal values; first occurrence of each
    int *first = xmalloc(sizeof(int) * (n ? n : 1)), *group = xmalloc(sizeof(int) * (n ? n : 1));
    int ng = 0;
    for (int i = 0; i < n; i++) {
        bool same = i > 0 && (t ? !strcmp(it[i].s, it[i - 1].s) : it[i].x == it[i - 1].x);
        if (!same) first[ng++] = it[i].i;
        group[it[i].i] = ng - 1;
    }
    int *order = xmalloc(sizeof(int) * (ng ? ng : 1)); // output position -> group
    for (int g = 0; g < ng; g++) order[g] = g;
    if (stable) { // groups by first appearance
        for (int a = 1; a < ng; a++) {
            int x = order[a], b = a - 1;
            while (b >= 0 && first[order[b]] > first[x]) order[b + 1] = order[b], b--;
            order[b + 1] = x;
        }
    }
    int *pos_of = xmalloc(sizeof(int) * (ng ? ng : 1));
    for (int k = 0; k < ng; k++) pos_of[order[k]] = k;
    bool row = v->r == 1;
    Value *w = row ? like(v, 1, ng) : like(v, ng, ng ? 1 : 0);
    if (v->cls != C_CELL && !row && ng == 0) {
        unref(w);
        w = like(v, 0, v->c == 0 ? 0 : 1);
    }
    for (int k = 0; k < ng; k++) elem_copy(w, k, v, first[order[k]]);
    Value *ia = mat(ng, 1), *ic = mat(n, 1);
    for (int k = 0; k < ng; k++) ia->d[k] = first[order[k]] + 1;
    for (int i = 0; i < n; i++) ic->d[i] = pos_of[group[i]] + 1;
    free(it);
    free(first);
    free(group);
    free(order);
    free(pos_of);
    if (t) free_texts(t, n);
    out[0] = w;
    int m = 1;
    if (nout > 1) out[m++] = ia;
    else unref(ia);
    if (nout > 2) out[m++] = ic;
    else unref(ic);
    return m;
}

BI(ismember) {
    nargs(nin, 2, 2);
    Value *a = in[0], *s = in[1];
    if (a->cls == C_CHAR && s->cls == C_CELL) { // a text in a cell of texts
        char *x = text_of(a);
        char **t = cell_texts(s, "ismember: the set");
        int at = 0;
        for (int i = 0; i < numel(s) && !at; i++)
            if (!strcmp(t[i], x)) at = i + 1;
        free(x);
        free_texts(t, numel(s));
        out[0] = boolean(at > 0);
        if (nout > 1) {
            out[1] = num(at);
            return 2;
        }
        return 1;
    }
    if (a->cls == C_CELL) {
        char **ta = cell_texts(a, "ismember: the values"), **ts = cell_texts(s, "ismember: the set");
        Value *w = val_alloc(C_BOOL, a->r, a->c), *loc = mat(a->r, a->c);
        for (int i = 0; i < numel(a); i++)
            for (int j = 0; j < numel(s); j++)
                if (!strcmp(ta[i], ts[j])) {
                    w->d[i] = 1;
                    loc->d[i] = j + 1;
                    break;
                }
        free_texts(ta, numel(a));
        free_texts(ts, numel(s));
        out[0] = w;
        if (nout > 1) {
            out[1] = loc;
            return 2;
        }
        unref(loc);
        return 1;
    }
    need_numeric(a, "ismember");
    need_numeric(s, "ismember");
    Value *w = val_alloc(C_BOOL, a->r, a->c), *loc = mat(a->r, a->c);
    for (int i = 0; i < numel(a); i++)
        for (int j = 0; j < numel(s); j++)
            if (a->d[i] == s->d[j]) {
                w->d[i] = 1;
                loc->d[i] = j + 1;
                break;
            }
    out[0] = w;
    if (nout > 1) {
        out[1] = loc;
        return 2;
    }
    unref(loc);
    return 1;
}

static Value *set_op(const Value *a, const Value *b, int op) { // 0 union, 1 intersect, 2 setdiff
    need_numeric(a, cur_builtin);
    need_numeric(b, cur_builtin);
    int na = numel(a), nb = numel(b);
    double *all = xmalloc(sizeof(double) * (na + nb + 1));
    int n = 0;
    for (int i = 0; i < na; i++) {
        bool inb = false;
        for (int j = 0; j < nb; j++)
            if (a->d[i] == b->d[j]) inb = true;
        if (op == 0 || (op == 1 && inb) || (op == 2 && !inb)) all[n++] = a->d[i];
    }
    if (op == 0)
        for (int j = 0; j < nb; j++) all[n++] = b->d[j];
    qsort(all, n, sizeof(double), cmp_double);
    int k = 0;
    for (int i = 0; i < n; i++)
        if (i == 0 || all[i] != all[k - 1]) all[k++] = all[i];
    bool col = (a->c == 1 && a->r > 1) && (op != 0 || (b->c == 1 && b->r > 1));
    Value *w = col ? mat(k, 1) : mat(1, k);
    memcpy(w->d, all, sizeof(double) * k);
    free(all);
    return w;
}
BI(union) { nargs(nin, 2, 2); out[0] = set_op(in[0], in[1], 0); return 1; }
BI(intersect) { nargs(nin, 2, 2); out[0] = set_op(in[0], in[1], 1); return 1; }
BI(setdiff) { nargs(nin, 2, 2); out[0] = set_op(in[0], in[1], 2); return 1; }

BI(histc) {
    nargs(nin, 2, 2);
    Value *x = in[0], *edges = in[1];
    int ne = numel(edges);
    Value *w = edges->r == 1 ? mat(1, ne) : mat(ne, 1);
    for (int i = 0; i < numel(x); i++)
        for (int k = ne - 1; k >= 0; k--) {
            if (k == ne - 1 ? x->d[i] == edges->d[k] : (x->d[i] >= edges->d[k] && x->d[i] < edges->d[k + 1])) {
                w->d[k]++;
                break;
            }
        }
    out[0] = w;
    return 1;
}

BI(accumarray) {
    nargs(nin, 2, 2);
    Value *subs = in[0], *vals = in[1];
    int n = numel(subs), m = 0;
    for (int i = 0; i < n; i++)
        if ((int)subs->d[i] > m) m = (int)subs->d[i];
    Value *w = mat(m, 1);
    for (int i = 0; i < n; i++) {
        int k = (int)subs->d[i] - 1;
        if (k < 0) fail("accumarray: subscripts must be positive");
        w->d[k] += numel(vals) == 1 ? vals->d[0] : vals->d[i];
    }
    out[0] = w;
    return 1;
}

BI(sub2ind) {
    nargs(nin, 3, 3);
    Value *sz = in[0], *r = in[1], *c = in[2];
    int R = (int)sz->d[0];
    Value *w = mat(r->r, r->c);
    for (int i = 0; i < numel(r); i++) w->d[i] = r->d[i] + (c->d[numel(c) == 1 ? 0 : i] - 1) * R;
    out[0] = w;
    return 1;
}
BI(ind2sub) {
    nargs(nin, 2, 2);
    Value *sz = in[0], *ix = in[1];
    int R = (int)sz->d[0];
    Value *r = mat(ix->r, ix->c), *c = mat(ix->r, ix->c);
    for (int i = 0; i < numel(ix); i++) {
        int k = (int)ix->d[i] - 1;
        r->d[i] = k % R + 1;
        c->d[i] = k / R + 1;
    }
    out[0] = r;
    if (nout > 1) {
        out[1] = c;
        return 2;
    }
    unref(c);
    return 1;
}

// --- linear algebra -------------------------------------------------------------------------

BI(inv) { nargs(nin, 1, 1); out[0] = inverse(in[0]); return 1; }
BI(det) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    if (!is_num(v) || v->r != v->c) fail("det needs a square matrix");
    int n = v->r;
    double *a = xmalloc(sizeof(double) * (n * n + 1)), d = 1;
    memcpy(a, v->d, sizeof(double) * n * n);
    for (int k = 0; k < n; k++) {
        int p = k;
        for (int i = k + 1; i < n; i++)
            if (fabs(a[i + k * n]) > fabs(a[p + k * n])) p = i;
        if (a[p + k * n] == 0) {
            d = 0;
            break;
        }
        if (p != k) {
            for (int j = 0; j < n; j++) {
                double t = a[k + j * n];
                a[k + j * n] = a[p + j * n];
                a[p + j * n] = t;
            }
            d = -d;
        }
        d *= a[k + k * n];
        for (int i = k + 1; i < n; i++) {
            double f = a[i + k * n] / a[k + k * n];
            for (int j = k; j < n; j++) a[i + j * n] -= f * a[k + j * n];
        }
    }
    free(a);
    out[0] = num(d);
    return 1;
}
BI(trace) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    need_numeric(v, "trace");
    double s = 0;
    for (int i = 0; i < v->r && i < v->c; i++) s += v->d[i + i * v->r];
    out[0] = num(s);
    return 1;
}
BI(rank) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    need_numeric(v, "rank");
    int R = v->r, C = v->c, rank = 0;
    double *a = xmalloc(sizeof(double) * (R * C + 1));
    memcpy(a, v->d, sizeof(double) * R * C);
    double tol = 1e-10;
    for (int col = 0, row = 0; col < C && row < R; col++) {
        int p = row;
        for (int i = row + 1; i < R; i++)
            if (fabs(a[i + col * R]) > fabs(a[p + col * R])) p = i;
        if (fabs(a[p + col * R]) < tol) continue;
        for (int j = 0; j < C; j++) {
            double t = a[row + j * R];
            a[row + j * R] = a[p + j * R];
            a[p + j * R] = t;
        }
        for (int i = row + 1; i < R; i++) {
            double f = a[i + col * R] / a[row + col * R];
            for (int j = col; j < C; j++) a[i + j * R] -= f * a[row + j * R];
        }
        row++;
        rank++;
    }
    free(a);
    out[0] = num(rank);
    return 1;
}
BI(dot) {
    nargs(nin, 2, 2);
    Value *a = in[0], *b = in[1];
    if (numel(a) != numel(b)) fail("dot: the vectors must be the same length");
    double s = 0;
    for (int i = 0; i < numel(a); i++) s += a->d[i] * b->d[i];
    out[0] = num(s);
    return 1;
}
BI(cross) {
    nargs(nin, 2, 2);
    Value *a = in[0], *b = in[1];
    if (numel(a) != 3 || numel(b) != 3) fail("cross needs two 3-element vectors");
    Value *w = mat(a->r, a->c);
    w->d[0] = a->d[1] * b->d[2] - a->d[2] * b->d[1];
    w->d[1] = a->d[2] * b->d[0] - a->d[0] * b->d[2];
    w->d[2] = a->d[0] * b->d[1] - a->d[1] * b->d[0];
    out[0] = w;
    return 1;
}
BI(kron) {
    nargs(nin, 2, 2);
    Value *a = in[0], *b = in[1];
    Value *w = mat(a->r * b->r, a->c * b->c);
    for (int i = 0; i < a->r; i++)
        for (int j = 0; j < a->c; j++)
            for (int k = 0; k < b->r; k++)
                for (int l = 0; l < b->c; l++)
                    w->d[(i * b->r + k) + (j * b->c + l) * w->r] = a->d[i + j * a->r] * b->d[k + l * b->r];
    out[0] = w;
    return 1;
}
BI(norm) {
    nargs(nin, 1, 2);
    Value *v = in[0];
    need_numeric(v, "norm");
    double p = 2;
    bool fro = nin > 1 && text_is(in[1], "fro");
    if (nin > 1 && !fro) p = text_is(in[1], "inf") ? INFINITY : scalar_of(in[1], "p");
    if (is_vec(v) || fro) {
        double s = 0;
        int n = numel(v);
        if (isinf(p) && !fro) {
            for (int i = 0; i < n; i++) s = fabs(v->d[i]) > s ? fabs(v->d[i]) : s;
        } else if (p == 1 && !fro) {
            for (int i = 0; i < n; i++) s += fabs(v->d[i]);
        } else if (p == 2 || fro) {
            for (int i = 0; i < n; i++) s += v->d[i] * v->d[i];
            s = sqrt(s);
        } else {
            for (int i = 0; i < n; i++) s += pow(fabs(v->d[i]), p);
            s = pow(s, 1 / p);
        }
        out[0] = num(s);
        return 1;
    }
    if (p == 1 || isinf(p)) {
        double best = 0;
        int outer = p == 1 ? v->c : v->r, inner = p == 1 ? v->r : v->c;
        for (int o = 0; o < outer; o++) {
            double s = 0;
            for (int i = 0; i < inner; i++) s += fabs(p == 1 ? v->d[i + o * v->r] : v->d[o + i * v->r]);
            if (s > best) best = s;
        }
        out[0] = num(best);
        return 1;
    }
    // 2-norm: the square root of the largest eigenvalue of A'A, by power iteration
    Value *at = transpose(v), *ata = matmul(at, v);
    int n = ata->r;
    double *x = xmalloc(sizeof(double) * n), *y = xmalloc(sizeof(double) * n), lambda = 0;
    for (int i = 0; i < n; i++) x[i] = 1.0 / (i + 1);
    for (int it = 0; it < 500; it++) {
        double s = 0;
        for (int i = 0; i < n; i++) {
            y[i] = 0;
            for (int k = 0; k < n; k++) y[i] += ata->d[i + k * n] * x[k];
            s += y[i] * y[i];
        }
        s = sqrt(s);
        if (s == 0) break;
        for (int i = 0; i < n; i++) x[i] = y[i] / s;
        if (fabs(s - lambda) < 1e-15 * s) {
            lambda = s;
            break;
        }
        lambda = s;
    }
    free(x);
    free(y);
    unref(at);
    unref(ata);
    out[0] = num(sqrt(lambda));
    return 1;
}

BI(polyval) {
    nargs(nin, 2, 2);
    Value *p = in[0], *x = in[1];
    Value *w = mat(x->r, x->c);
    for (int i = 0; i < numel(x); i++) {
        double s = 0;
        for (int k = 0; k < numel(p); k++) s = s * x->d[i] + p->d[k];
        w->d[i] = s;
    }
    out[0] = w;
    return 1;
}
BI(polyfit) {
    nargs(nin, 3, 3);
    Value *x = in[0], *y = in[1];
    int n = int_arg(in[2], "The degree"), m = numel(x);
    Value *A = mat(m, n + 1), *b = mat(m, 1);
    for (int i = 0; i < m; i++) {
        for (int k = 0; k <= n; k++) A->d[i + k * m] = pow(x->d[i], n - k);
        b->d[i] = y->d[i];
    }
    Value *c = mldivide(A, b), *w = transpose(c);
    unref(A);
    unref(b);
    unref(c);
    out[0] = w;
    return 1;
}
BI(trapz) {
    nargs(nin, 1, 2);
    Value *x = nin == 2 ? in[0] : NULL, *y = in[nin - 1];
    double s = 0;
    for (int i = 0; i + 1 < numel(y); i++) {
        double h = x ? x->d[i + 1] - x->d[i] : 1;
        s += h * (y->d[i] + y->d[i + 1]) / 2;
    }
    out[0] = num(s);
    return 1;
}
BI(interp1) {
    nargs(nin, 3, 4);
    Value *x = in[0], *y = in[1], *xi = in[2];
    int n = numel(x);
    Value *w = mat(xi->r, xi->c);
    for (int i = 0; i < numel(xi); i++) {
        double t = xi->d[i], r = NAN;
        for (int k = 0; k + 1 < n; k++)
            if (t >= x->d[k] && t <= x->d[k + 1]) {
                double f = (t - x->d[k]) / (x->d[k + 1] - x->d[k]);
                r = y->d[k] + f * (y->d[k + 1] - y->d[k]);
                break;
            }
        w->d[i] = r;
    }
    out[0] = w;
    return 1;
}
BI(primes) {
    nargs(nin, 1, 1);
    int n = (int)scalar_of(in[0], "n");
    List l = {0};
    for (int k = 2; k <= n; k++)
        if (d_isprime(k)) list_push(&l, num(k));
    Value *w = mat(1, l.n);
    for (int i = 0; i < l.n; i++) w->d[i] = l.v[i]->d[0];
    list_free(&l);
    out[0] = w;
    return 1;
}
BI(factor) {
    nargs(nin, 1, 1);
    double n = scalar_of(in[0], "n");
    List l = {0};
    for (double k = 2; k * k <= n; k++)
        while (fmod(n, k) == 0) list_push(&l, num(k)), n /= k;
    if (n > 1) list_push(&l, num(n));
    Value *w = mat(1, l.n);
    for (int i = 0; i < l.n; i++) w->d[i] = l.v[i]->d[0];
    list_free(&l);
    out[0] = w;
    return 1;
}

// --- formatted text -------------------------------------------------------------------------

typedef struct {
    bool is_text;
    double x;
    const double *s; // characters (as numbers)
    int n;
} Atom;

// what the escapes in a format turn into
static void unescape(Buf *b, const char *s) {
    for (; *s; s++) {
        if (*s != '\\' || !s[1]) {
            buf_ch(b, *s);
            continue;
        }
        s++;
        switch (*s) {
        case 'n': buf_ch(b, '\n'); break;
        case 't': buf_ch(b, '\t'); break;
        case 'r': buf_ch(b, '\r'); break;
        case 'a': buf_ch(b, '\a'); break;
        case 'b': buf_ch(b, '\b'); break;
        case 'f': buf_ch(b, '\f'); break;
        case 'v': buf_ch(b, '\v'); break;
        case '\\': buf_ch(b, '\\'); break;
        case 'x': {
            int v = 0, k = 0;
            while (k < 2 && isxdigit((unsigned char)s[1])) {
                s++;
                v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : tolower(*s) - 'a' + 10);
                k++;
            }
            buf_ch(b, (char)v);
            break;
        }
        default:
            if (*s >= '0' && *s <= '7') {
                int v = *s - '0', k = 1;
                while (k < 3 && s[1] >= '0' && s[1] <= '7') v = v * 8 + (*++s - '0'), k++;
                buf_ch(b, (char)v);
            } else {
                buf_ch(b, '\\');
                buf_ch(b, *s);
            }
        }
    }
}

static void shortest(char *t, size_t n, double x) {
    if (x == floor(x) && fabs(x) < 1e15) snprintf(t, n, "%.0f", x);
    else snprintf(t, n, "%.15g", x);
}

// MATLAB-style sprintf: the format repeats while values remain
static void format_values(Buf *out, const char *fmt_raw, Value **args, int nargs_) {
    Buf fb = {0};
    unescape(&fb, fmt_raw);
    const char *fmt = fb.s ? fb.s : "";
    int flen = fb.n;
    List atoms_l = {0};
    (void)atoms_l;
    int na = 0, cap = 16;
    Atom *atoms = xmalloc(sizeof(Atom) * cap);
    for (int i = 0; i < nargs_; i++) {
        Value *v = args[i];
        if (v->cls == C_CELL || v->cls == C_STRUCT || v->cls == C_FUNC)
            fail("%s can't format %s values", cur_builtin, class_name(v));
        if (v->cls == C_CHAR) {
            if (na == cap) atoms = xrealloc(atoms, sizeof(Atom) * (cap *= 2));
            atoms[na++] = (Atom){true, 0, v->d, numel(v)};
        } else {
            for (int k = 0; k < numel(v); k++) {
                if (na == cap) atoms = xrealloc(atoms, sizeof(Atom) * (cap *= 2));
                atoms[na++] = (Atom){false, v->d[k], NULL, 0};
            }
        }
    }
    int ai = 0;
    bool any_conv = false;
    for (int pass = 0;; pass++) {
        bool used = false;
        for (int p = 0; p < flen;) {
            char c = fmt[p];
            if (c != '%') {
                buf_ch(out, c);
                p++;
                continue;
            }
            if (fmt[p + 1] == '%') {
                buf_ch(out, '%');
                p += 2;
                continue;
            }
            // a conversion
            int q = p + 1;
            char spec[64];
            int sk = 0;
            spec[sk++] = '%';
            while (q < flen && strchr("-+ 0#", fmt[q]) && sk < 20) spec[sk++] = fmt[q++];
            int width = -1, prec = -1;
            bool star_w = false, star_p = false;
            if (fmt[q] == '*') star_w = true, q++;
            else {
                if (isdigit((unsigned char)fmt[q])) width = 0;
                while (isdigit((unsigned char)fmt[q])) width = width * 10 + (fmt[q++] - '0');
            }
            if (fmt[q] == '.') {
                q++;
                if (fmt[q] == '*') star_p = true, q++;
                else {
                    prec = 0;
                    while (isdigit((unsigned char)fmt[q])) prec = prec * 10 + (fmt[q++] - '0');
                }
            }
            while (fmt[q] == 'l' || fmt[q] == 'h' || fmt[q] == 'L') q++;
            char conv = fmt[q];
            if (!conv) { // a lone % at the end
                buf_ch(out, '%');
                p = q;
                continue;
            }
            if (!strchr("diucsfeEgGxXob", conv)) {
                // not a conversion: copy as text
                buf_add(out, fmt + p, q + 1 - p);
                p = q + 1;
                continue;
            }
            any_conv = true;
            int needed = 1 + star_w + star_p;
            if (ai + needed > na) {
                if (na == 0 && pass == 0) { // no values at all: conversions print nothing
                    p = q + 1;
                    continue;
                }
                goto done;
            }
            if (star_w) width = (int)atoms[ai++].x;
            if (star_p) prec = (int)atoms[ai++].x;
            Atom *a = &atoms[ai];
            used = true;
            char t[512];
            if (width >= 0) sk += snprintf(spec + sk, sizeof(spec) - sk, "%d", width > 400 ? 400 : width);
            if (prec >= 0) sk += snprintf(spec + sk, sizeof(spec) - sk, ".%d", prec > 300 ? 300 : prec);
            spec[sk] = 0;
            if (conv == 's') {
                if (a->is_text) {
                    char *s = xmalloc(a->n + 1);
                    for (int k = 0; k < a->n; k++) s[k] = (char)(int)a->s[k];
                    s[a->n] = 0;
                    strcat(spec, "s");
                    Buf tmp = {0};
                    // width can be wider than t: format through a big enough buffer
                    int need = snprintf(NULL, 0, spec, s);
                    char *o = xmalloc(need + 1);
                    snprintf(o, need + 1, spec, s);
                    buf_add(out, o, need);
                    free(o);
                    free(s);
                    free(tmp.s);
                    ai++;
                } else {
                    char num_text[64];
                    if (a->x == floor(a->x) && a->x >= 0 && a->x < 0x110000 && 0) snprintf(num_text, 64, "%c", (int)a->x);
                    else shortest(num_text, sizeof(num_text), a->x);
                    strcat(spec, "s");
                    snprintf(t, sizeof(t), spec, num_text);
                    buf_str(out, t);
                    ai++;
                }
            } else {
                double x;
                if (a->is_text) { // text given to a number conversion: one character at a time
                    if (a->n == 0) {
                        ai++;
                        p = q + 1;
                        continue;
                    }
                    x = a->s[0];
                    a->s++;
                    if (--a->n == 0) ai++;
                } else {
                    x = a->x;
                    ai++;
                }
                if (conv == 'c') {
                    strcat(spec, "c");
                    snprintf(t, sizeof(t), spec, (int)x);
                } else if (strchr("diuxXob", conv) && (x != floor(x) || isinf(x) || isnan(x))) {
                    // not a whole number: shown as %e (or %f) like the original
                    if (isnan(x) || isinf(x)) {
                        strcat(spec, "s");
                        snprintf(t, sizeof(t), spec, isnan(x) ? "NaN" : x < 0 ? "-Inf" : "Inf");
                    } else {
                        strcat(spec, "e");
                        snprintf(t, sizeof(t), spec, x);
                    }
                } else if (strchr("diu", conv)) {
                    strcat(spec, "lld");
                    snprintf(t, sizeof(t), spec, (long long)x);
                } else if (strchr("xXob", conv)) {
                    size_t l = strlen(spec);
                    spec[l] = 'l', spec[l + 1] = 'l', spec[l + 2] = conv, spec[l + 3] = 0;
                    snprintf(t, sizeof(t), spec, (unsigned long long)(long long)x);
                } else if (isnan(x) || isinf(x)) {
                    // %f of NaN/Inf: keep the width
                    char *dot = strchr(spec, '.');
                    if (dot) *dot = 0;
                    strcat(spec, "s");
                    snprintf(t, sizeof(t), spec, isnan(x) ? "NaN" : x < 0 ? "-Inf" : "Inf");
                } else {
                    size_t l = strlen(spec);
                    spec[l] = conv, spec[l + 1] = 0;
                    snprintf(t, sizeof(t), spec, x);
                }
                buf_str(out, t);
            }
            p = q + 1;
        }
        if (ai >= na || !used || !any_conv) break;
    }
done:
    free(atoms);
    free(fb.s);
}

static Value *text_value(Buf *b) {
    Value *v = str_n(b->s ? b->s : "", b->n);
    free(b->s);
    return v;
}

BI(sprintf) {
    nargs(nin, 1, -1);
    char *fmt = want_text(in[0], "The format");
    Buf b = {0};
    format_values(&b, fmt, in + 1, nin - 1);
    free(fmt);
    Value *v = text_value(&b);
    v->isstr = in[0]->isstr;
    out[0] = v;
    return 1;
}

static FILE *files[64];
static FILE *file_of(int fid) {
    if (fid == 1) return stdout;
    if (fid == 2) return stderr;
    if (fid == 0) return stdin;
    if (fid < 0 || fid >= 64 || !files[fid]) fail("Invalid file identifier %d", fid);
    return files[fid];
}

BI(fprintf) {
    nargs(nin, 1, -1);
    FILE *f = stdout;
    if (in[0]->cls != C_CHAR) {
        f = file_of(int_arg(in[0], "The file identifier"));
        in++, nin--;
        if (!nin) fail("fprintf needs a format");
    }
    char *fmt = want_text(in[0], "The format");
    Buf b = {0};
    format_values(&b, fmt, in + 1, nin - 1);
    free(fmt);
    if (b.n) fwrite(b.s, 1, b.n, f);
    if (f == stdout) fflush(stdout);
    int n = b.n;
    free(b.s);
    if (nout > 0) {
        out[0] = num(n);
        return 1;
    }
    return 0;
}

BI(disp) {
    nargs(nin, 1, 1);
    Buf b = {0};
    disp_text(&b, in[0]);
    if (b.s) fputs(b.s, stdout);
    free(b.s);
    fflush(stdout);
    return 0;
}

// num2str: a number as text (matrices become rows of text)
static Value *num2str_fmt(const Value *v, const char *fmt) {
    if (v->cls == C_CHAR) return ref((Value *)v);
    if (!is_num(v)) fail("num2str needs numbers, not %s", class_name(v));
    if (is_empty(v)) return str("");
    int n = numel(v);
    bool ints = true;
    double maxabs = 0;
    for (int i = 0; i < n; i++) {
        double x = v->d[i];
        if (isnan(x) || isinf(x)) continue;
        if (x != floor(x)) ints = false;
        if (fabs(x) > maxabs) maxabs = fabs(x);
    }
    char f[32];
    if (fmt) snprintf(f, sizeof(f), "%s", fmt);
    else if (ints) snprintf(f, sizeof(f), "%%.0f");
    else {
        int digits = maxabs > 0 ? (int)floor(log10(maxabs)) : 0;
        if (digits < 0) digits = 0;
        digits += 5;
        if (digits > 16) digits = 16;
        snprintf(f, sizeof(f), "%%.%dg", digits);
    }
    char **cells = xmalloc(sizeof(char *) * n);
    int w = 0;
    for (int i = 0; i < n; i++) {
        char t[128];
        double x = v->d[i];
        if (isnan(x)) snprintf(t, sizeof(t), "NaN");
        else if (isinf(x)) snprintf(t, sizeof(t), x < 0 ? "-Inf" : "Inf");
        else snprintf(t, sizeof(t), f, x == 0 ? 0.0 : x);
        cells[i] = xstrdup(t);
        if ((int)strlen(t) > w) w = (int)strlen(t);
    }
    if (n == 1) {
        Value *s = str(cells[0]);
        free(cells[0]);
        free(cells);
        return s;
    }
    // rows: columns right-aligned, two spaces apart
    Value **rows = xmalloc(sizeof(Value *) * v->r);
    int maxlen = 0;
    for (int i = 0; i < v->r; i++) {
        Buf b = {0};
        for (int j = 0; j < v->c; j++) {
            if (j) buf_str(&b, "  ");
            buf_fmt(&b, "%*s", w, cells[i + j * v->r]);
        }
        rows[i] = text_value(&b);
        if (rows[i]->c > maxlen) maxlen = rows[i]->c;
    }
    Value *res = val_alloc(C_CHAR, v->r, maxlen);
    for (int i = 0; i < v->r; i++) {
        int off = maxlen - rows[i]->c;
        for (int j = 0; j < maxlen; j++) res->d[i + j * v->r] = j < off ? ' ' : rows[i]->d[j - off];
        unref(rows[i]);
    }
    free(rows);
    for (int i = 0; i < n; i++) free(cells[i]);
    free(cells);
    // trim common leading spaces
    int lead = maxlen;
    for (int i = 0; i < v->r; i++) {
        int k = 0;
        while (k < maxlen && res->d[i + k * v->r] == ' ') k++;
        if (k < lead) lead = k;
    }
    if (lead > 0) {
        Value *t = val_alloc(C_CHAR, v->r, maxlen - lead);
        for (int i = 0; i < v->r; i++)
            for (int j = lead; j < maxlen; j++) t->d[i + (j - lead) * v->r] = res->d[i + j * v->r];
        unref(res);
        res = t;
    }
    return res;
}
static Value *num2str_value(const Value *v) { return num2str_fmt(v, NULL); }

BI(num2str) {
    nargs(nin, 1, 2);
    if (nin == 2) {
        if (in[1]->cls == C_CHAR) {
            char *f = text_of(in[1]);
            Buf fb = {0};
            unescape(&fb, f);
            Value *r = num2str_fmt(in[0], fb.s);
            free(fb.s);
            free(f);
            out[0] = r;
            return 1;
        }
        char f[32];
        snprintf(f, sizeof(f), "%%.%dg", int_arg(in[1], "The precision"));
        out[0] = num2str_fmt(in[0], f);
        return 1;
    }
    out[0] = num2str_value(in[0]);
    return 1;
}
BI(int2str) {
    nargs(nin, 1, 1);
    Value *r = map1(in[0], d_round, C_DBL);
    out[0] = num2str_value(r);
    unref(r);
    return 1;
}
BI(mat2str) {
    nargs(nin, 1, 2);
    Value *v = in[0];
    int prec = nin > 1 ? int_arg(in[1], "The precision") : 15;
    Buf b = {0};
    if (v->cls == C_CHAR) {
        if (v->r <= 1) {
            buf_ch(&b, '\'');
            char *s = text_of(v);
            for (char *p = s; *p; p++) {
                if (*p == '\'') buf_ch(&b, '\'');
                buf_ch(&b, *p);
            }
            free(s);
            buf_ch(&b, '\'');
            out[0] = text_value(&b);
            return 1;
        }
    }
    need_numeric(v, "mat2str");
    bool brackets = !is_scalar(v);
    if (brackets) buf_ch(&b, '[');
    for (int i = 0; i < v->r; i++) {
        if (i) buf_ch(&b, ';');
        for (int j = 0; j < v->c; j++) {
            if (j) buf_ch(&b, ' ');
            double x = v->d[i + j * v->r];
            if (v->cls == C_BOOL) buf_str(&b, x ? "true" : "false");
            else if (isnan(x)) buf_str(&b, "NaN");
            else if (isinf(x)) buf_str(&b, x < 0 ? "-Inf" : "Inf");
            else buf_fmt(&b, "%.*g", prec, x);
        }
    }
    if (brackets) buf_ch(&b, ']');
    out[0] = text_value(&b);
    return 1;
}

BI(str2num) {
    nargs(nin, 1, 1);
    char *s = want_text(in[0], "The text");
    Buf b = {0};
    buf_ch(&b, '[');
    buf_str(&b, s);
    buf_ch(&b, ']');
    free(s);
    Catch c;
    c.prev = catcher;
    catcher = &c;
    Frame *volatile saved = F;
    volatile int sd = depth, se = nends;
    Value *volatile r = NULL;
    if (setjmp(c.jb) == 0) {
        Symtab st = {0};
        Expr *e = parse_expr_text(b.s, &st);
        Frame fr = {0};
        fr.st = &st;
        F = &fr;
        r = eval(e);
        F = saved;
    }
    catcher = c.prev;
    F = saved;
    depth = sd;
    nends = se;
    free(b.s);
    bool ok = r != NULL;
    out[0] = ok ? r : empty();
    if (nout > 1) {
        out[1] = boolean(ok);
        return 2;
    }
    return 1;
}

static double parse_double(const char *s) {
    while (isspace((unsigned char)*s)) s++;
    if (!*s) return NAN;
    char *end;
    // allow thousands separators like 1,000
    char tmp[256];
    int k = 0;
    for (const char *p = s; *p && k < 255; p++)
        if (*p != ',') tmp[k++] = *p;
    tmp[k] = 0;
    if (!strcasecmp(tmp, "inf") || !strcasecmp(tmp, "+inf")) return INFINITY;
    if (!strcasecmp(tmp, "-inf")) return -INFINITY;
    if (!strcasecmp(tmp, "nan")) return NAN;
    double x = strtod(tmp, &end);
    while (isspace((unsigned char)*end)) end++;
    return *end || end == tmp ? NAN : x;
}
BI(str2double) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    if (v->cls == C_CELL) {
        Value *w = mat(v->r, v->c);
        for (int i = 0; i < numel(v); i++) {
            Value *x = v->cell[i];
            if (x && x->cls == C_CHAR) {
                char *s = text_of(x);
                w->d[i] = parse_double(s);
                free(s);
            } else {
                w->d[i] = NAN;
            }
        }
        out[0] = w;
        return 1;
    }
    if (v->cls != C_CHAR) {
        out[0] = num(NAN);
        return 1;
    }
    char *s = text_of(v);
    out[0] = num(parse_double(s));
    free(s);
    return 1;
}

// --- text -----------------------------------------------------------------------------------

static Value *map_chars(const Value *v, int (*fn)(int)) {
    if (v->cls == C_CELL) {
        Value *w = like(v, v->r, v->c);
        for (int i = 0; i < numel(v); i++)
            w->cell[i] = v->cell[i] ? map_chars(v->cell[i], fn) : NULL;
        return w;
    }
    if (v->cls != C_CHAR) return ref((Value *)v);
    Value *w = copy(v);
    for (int i = 0; i < numel(w); i++) w->d[i] = fn((int)w->d[i]);
    return w;
}
BI(upper) { nargs(nin, 1, 1); out[0] = map_chars(in[0], toupper); return 1; }
BI(lower) { nargs(nin, 1, 1); out[0] = map_chars(in[0], tolower); return 1; }

static Value *trim_text(const Value *v, bool left, bool right) {
    if (v->cls == C_CELL) {
        Value *w = like(v, v->r, v->c);
        for (int i = 0; i < numel(v); i++) w->cell[i] = v->cell[i] ? trim_text(v->cell[i], left, right) : NULL;
        return w;
    }
    if (v->cls != C_CHAR) fail("%s needs text", cur_builtin);
    char *s = text_of(v);
    char *a = s, *e = s + strlen(s);
    if (left)
        while (*a && (isspace((unsigned char)*a) || *a == 0)) a++;
    if (right)
        while (e > a && (isspace((unsigned char)e[-1]))) e--;
    Value *w = str_n(a, (int)(e - a));
    w->isstr = v->isstr;
    if (v->isstr && w->r == 0) w->r = 1;
    free(s);
    return w;
}
BI(strtrim) { nargs(nin, 1, 1); out[0] = trim_text(in[0], true, true); return 1; }
BI(deblank) { nargs(nin, 1, 1); out[0] = trim_text(in[0], false, true); return 1; }

// compares texts; cells give arrays of answers
static Value *compare_texts(const Value *a, const Value *b, int n, bool nocase) {
    if (a->cls == C_CELL || b->cls == C_CELL) {
        const Value *c = a->cls == C_CELL ? a : b, *o = a->cls == C_CELL ? b : a;
        Value *w = val_alloc(C_BOOL, c->r, c->c);
        for (int i = 0; i < numel(c); i++) {
            Value *x = c->cell[i] ? ref(c->cell[i]) : empty();
            Value *y = o->cls == C_CELL ? (numel(o) == numel(c) ? (o->cell[i] ? ref(o->cell[i]) : empty()) : empty()) : ref((Value *)o);
            Value *r = compare_texts(x, y, n, nocase);
            w->d[i] = r->d[0];
            unref(r);
            unref(x);
            unref(y);
        }
        return w;
    }
    if (a->cls != C_CHAR || b->cls != C_CHAR) return boolean(false);
    int la = numel(a), lb = numel(b);
    if (n < 0) {
        if (la != lb || a->r != b->r) return boolean(false);
        n = la;
    } else if (la < n || lb < n) {
        return boolean(false);
    }
    for (int i = 0; i < n; i++) {
        int x = (int)a->d[i], y = (int)b->d[i];
        if (nocase) x = tolower(x), y = tolower(y);
        if (x != y) return boolean(false);
    }
    return boolean(true);
}
BI(strcmp) { nargs(nin, 2, 2); out[0] = compare_texts(in[0], in[1], -1, false); return 1; }
BI(strcmpi) { nargs(nin, 2, 2); out[0] = compare_texts(in[0], in[1], -1, true); return 1; }
BI(strncmp) { nargs(nin, 3, 3); out[0] = compare_texts(in[0], in[1], int_arg(in[2], "n"), false); return 1; }
BI(strncmpi) { nargs(nin, 3, 3); out[0] = compare_texts(in[0], in[1], int_arg(in[2], "n"), true); return 1; }

static char *replace_all(const char *s, const char *from, const char *to) {
    Buf b = {0};
    size_t fl = strlen(from);
    if (!fl) return xstrdup(s);
    while (*s) {
        if (!strncmp(s, from, fl)) {
            buf_str(&b, to);
            s += fl;
        } else {
            buf_ch(&b, *s++);
        }
    }
    return b.s ? b.s : xstrdup("");
}
BI(strrep) {
    nargs(nin, 3, 3);
    Value *v = in[0];
    char *from = want_text(in[1], "The text to replace"), *to = want_text(in[2], "The replacement");
    if (v->cls == C_CELL) {
        Value *w = like(v, v->r, v->c);
        for (int i = 0; i < numel(v); i++) {
            char *s = v->cell[i] ? text_of(v->cell[i]) : xstrdup("");
            char *r = replace_all(s, from, to);
            w->cell[i] = str(r);
            free(s);
            free(r);
        }
        out[0] = w;
    } else {
        char *s = want_text(v, "The text");
        char *r = replace_all(s, from, to);
        Value *w = str(r);
        w->isstr = v->isstr;
        if (w->isstr && w->r == 0) w->r = 1;
        out[0] = w;
        free(s);
        free(r);
    }
    free(from);
    free(to);
    return 1;
}

BI(strfind) {
    nargs(nin, 2, 2);
    char *s = want_text(in[0], "The text"), *p = want_text(in[1], "The pattern");
    List l = {0};
    size_t pl = strlen(p);
    if (pl)
        for (const char *q = s; *q; q++)
            if (!strncmp(q, p, pl)) list_push(&l, num((double)(q - s + 1)));
    Value *w = l.n ? mat(1, l.n) : mat(1, 0);
    if (!l.n) w->r = 1, w->c = 0;
    for (int i = 0; i < l.n; i++) w->d[i] = l.v[i]->d[0];
    list_free(&l);
    free(s);
    free(p);
    if (!numel(w)) {
        unref(w);
        w = empty();
    }
    out[0] = w;
    return 1;
}

static Value *text_test(const Value *v, const Value *pat, int mode) { // 0 contains, 1 startsWith, 2 endsWith
    if (v->cls == C_CELL) {
        Value *w = val_alloc(C_BOOL, v->r, v->c);
        for (int i = 0; i < numel(v); i++) {
            Value *x = v->cell[i] ? ref(v->cell[i]) : str("");
            Value *r = text_test(x, pat, mode);
            w->d[i] = r->d[0];
            unref(r);
            unref(x);
        }
        return w;
    }
    char *s = want_text(v, "The text");
    bool hit = false;
    int np = pat->cls == C_CELL ? numel(pat) : 1;
    for (int k = 0; k < np && !hit; k++) {
        const Value *pv = pat->cls == C_CELL ? pat->cell[k] : pat;
        if (!pv) continue;
        char *p = want_text(pv, "The pattern");
        size_t sl = strlen(s), pl = strlen(p);
        if (mode == 0) hit = strstr(s, p) != NULL;
        else if (mode == 1) hit = sl >= pl && !strncmp(s, p, pl);
        else hit = sl >= pl && !strcmp(s + sl - pl, p);
        free(p);
    }
    free(s);
    return boolean(hit);
}
BI(contains) { nargs(nin, 2, 2); out[0] = text_test(in[0], in[1], 0); return 1; }
BI(startsWith) { nargs(nin, 2, 2); out[0] = text_test(in[0], in[1], 1); return 1; }
BI(endsWith) { nargs(nin, 2, 2); out[0] = text_test(in[0], in[1], 2); return 1; }

BI(strsplit) {
    nargs(nin, 1, 2);
    char *s = want_text(in[0], "The text");
    char *delims[32];
    int nd = 0;
    bool ws = nin < 2;
    if (nin == 2) {
        if (in[1]->cls == C_CELL) {
            for (int i = 0; i < numel(in[1]) && nd < 32; i++) {
                Buf b = {0};
                char *t = in[1]->cell[i] ? text_of(in[1]->cell[i]) : xstrdup("");
                unescape(&b, t);
                free(t);
                delims[nd++] = b.s ? b.s : xstrdup("");
            }
        } else {
            Buf b = {0};
            char *t = text_of(in[1]);
            unescape(&b, t);
            free(t);
            delims[nd++] = b.s ? b.s : xstrdup("");
        }
    }
    List parts = {0};
    const char *p = s, *start = s;
    while (*p) {
        int matched = 0;
        if (ws) {
            if (isspace((unsigned char)*p)) {
                matched = 1;
                while (isspace((unsigned char)p[matched])) matched++;
            }
        } else {
            for (int k = 0; k < nd; k++) {
                size_t l = strlen(delims[k]);
                if (l && !strncmp(p, delims[k], l) && (int)l > matched) matched = (int)l;
            }
        }
        if (matched) {
            list_push(&parts, str_n(start, (int)(p - start)));
            p += matched;
            start = p;
        } else {
            p++;
        }
    }
    list_push(&parts, str_n(start, (int)(p - start)));
    Value *w = val_alloc(C_CELL, 1, parts.n);
    for (int i = 0; i < parts.n; i++) w->cell[i] = parts.v[i];
    free(parts.v);
    for (int k = 0; k < nd; k++) free(delims[k]);
    free(s);
    out[0] = w;
    return 1;
}

BI(strjoin) {
    nargs(nin, 1, 2);
    Value *c = in[0];
    if (c->cls != C_CELL) fail("strjoin needs a cell array of text");
    char *d = nin > 1 ? want_text(in[1], "The delimiter") : xstrdup(" ");
    Buf db = {0};
    unescape(&db, d);
    free(d);
    Buf b = {0};
    for (int i = 0; i < numel(c); i++) {
        if (i && db.s) buf_str(&b, db.s);
        char *t = c->cell[i] ? text_of(c->cell[i]) : xstrdup("");
        buf_str(&b, t);
        free(t);
    }
    free(db.s);
    out[0] = text_value(&b);
    return 1;
}

BI(strcat) {
    nargs(nin, 1, -1);
    bool any_cell = false;
    for (int i = 0; i < nin; i++) any_cell |= in[i]->cls == C_CELL;
    if (any_cell) {
        int n = 1;
        for (int i = 0; i < nin; i++)
            if (in[i]->cls == C_CELL) n = numel(in[i]);
        Value *w = val_alloc(C_CELL, 1, n);
        for (int k = 0; k < n; k++) {
            Buf b = {0};
            for (int i = 0; i < nin; i++) {
                Value *x = in[i]->cls == C_CELL ? in[i]->cell[k] : in[i];
                if (!x) continue;
                char *t = text_of(x);
                buf_str(&b, t);
                free(t);
            }
            w->cell[k] = text_value(&b);
        }
        out[0] = w;
        return 1;
    }
    Buf b = {0};
    bool isstr = false;
    for (int i = 0; i < nin; i++) {
        Value *x = in[i];
        if (x->cls == C_CHAR) {
            char *t = text_of(x);
            int l = (int)strlen(t);
            if (!x->isstr)
                while (l > 0 && isspace((unsigned char)t[l - 1])) l--; // trailing blanks of char arrays go
            buf_add(&b, t, l);
            isstr |= x->isstr;
            free(t);
        } else if (is_num(x)) {
            for (int k = 0; k < numel(x); k++) buf_ch(&b, (char)(int)x->d[k]);
        } else {
            fail("strcat needs text");
        }
    }
    Value *w = text_value(&b);
    w->isstr = isstr;
    out[0] = w;
    return 1;
}

BI(blanks) {
    nargs(nin, 1, 1);
    int n = int_arg(in[0], "n");
    Value *w = filled(C_CHAR, 1, n < 0 ? 0 : n, ' ');
    out[0] = w;
    return 1;
}
BI(newline) { out[0] = str("\n"); return 1; }

BI(char) {
    nargs(nin, 1, -1);
    if (nin == 1 && is_num(in[0])) {
        Value *w = copy(in[0]);
        w->cls = C_CHAR;
        w->isstr = 0;
        out[0] = w;
        return 1;
    }
    // texts (or a cell of texts) become rows padded with spaces
    List rows = {0};
    for (int i = 0; i < nin; i++) {
        Value *v = in[i];
        if (v->cls == C_CELL) {
            for (int k = 0; k < numel(v); k++) list_push(&rows, v->cell[k] ? ref(v->cell[k]) : str(""));
        } else {
            list_push(&rows, ref(v));
        }
    }
    int w = 0;
    for (int i = 0; i < rows.n; i++)
        if (numel(rows.v[i]) > w) w = numel(rows.v[i]);
    Value *res = filled(C_CHAR, rows.n, w, ' ');
    for (int i = 0; i < rows.n; i++) {
        char *t = text_of(rows.v[i]);
        for (int j = 0; t[j]; j++) res->d[i + j * rows.n] = (unsigned char)t[j];
        free(t);
    }
    list_free(&rows);
    out[0] = res;
    return 1;
}

BI(string) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    if (v->cls == C_CHAR) {
        Value *w = copy(v);
        w->isstr = 1;
        if (w->r == 0) w->r = 1;
        out[0] = w;
        return 1;
    }
    if (v->cls == C_CELL) {
        Value *w = like(v, v->r, v->c);
        for (int i = 0; i < numel(v); i++) {
            Value *t = v->cell[i] ? copy(v->cell[i]) : str("");
            t->isstr = 1;
            w->cell[i] = t;
        }
        out[0] = w;
        return 1;
    }
    Value *w;
    if (v->cls == C_BOOL && is_scalar(v)) w = str(v->d[0] ? "true" : "false");
    else if (is_num(v) && is_scalar(v)) {
        char t[64];
        shortest(t, sizeof(t), v->d[0]);
        if (v->d[0] != floor(v->d[0])) snprintf(t, sizeof(t), "%.5g", v->d[0]);
        w = str(t);
    } else w = num2str_value(v);
    w = own(w);
    w->isstr = 1;
    if (w->r == 0) w->r = 1;
    out[0] = w;
    return 1;
}
BI(strlength) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    if (v->cls == C_CELL) {
        Value *w = mat(v->r, v->c);
        for (int i = 0; i < numel(v); i++) w->d[i] = v->cell[i] ? numel(v->cell[i]) : 0;
        out[0] = w;
        return 1;
    }
    out[0] = num(numel(v));
    return 1;
}
BI(cellstr) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    if (v->cls == C_CELL) {
        out[0] = ref(v);
        return 1;
    }
    if (v->cls != C_CHAR) fail("cellstr needs text");
    Value *w = val_alloc(C_CELL, v->r, 1);
    for (int i = 0; i < v->r; i++) {
        Value *ix = num(i + 1);
        Value *idx[2] = {ix, NULL};
        Value *row = index_get(v, 2, idx);
        unref(ix);
        Value *t = trim_text(row, false, true);
        unref(row);
        w->cell[i] = t;
    }
    out[0] = w;
    return 1;
}

static int char_class(int c, const char *k) {
    if (!strcmp(k, "digit")) return isdigit(c) != 0;
    if (!strcmp(k, "alpha")) return isalpha(c) != 0;
    if (!strcmp(k, "alphanum")) return isalnum(c) != 0;
    if (!strcmp(k, "wspace")) return isspace(c) != 0;
    if (!strcmp(k, "upper")) return isupper(c) != 0;
    if (!strcmp(k, "lower")) return islower(c) != 0;
    if (!strcmp(k, "punct")) return ispunct(c) != 0;
    fail("isstrprop doesn't know '%s'", k);
}
BI(isstrprop) {
    nargs(nin, 2, 2);
    char *k = want_text(in[1], "The category");
    Value *v = in[0];
    Value *w = val_alloc(C_BOOL, v->r, v->c);
    for (int i = 0; i < numel(v); i++) w->d[i] = is_num(v) ? char_class((int)v->d[i], k) : 0;
    free(k);
    out[0] = w;
    return 1;
}
BI(isspace) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    Value *w = val_alloc(C_BOOL, v->r, v->c);
    for (int i = 0; i < numel(v); i++) w->d[i] = v->cls == C_CHAR && isspace((int)v->d[i]);
    out[0] = w;
    return 1;
}
BI(isletter) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    Value *w = val_alloc(C_BOOL, v->r, v->c);
    for (int i = 0; i < numel(v); i++) w->d[i] = v->cls == C_CHAR && isalpha((int)v->d[i]);
    out[0] = w;
    return 1;
}

static Value *to_base(double x, int base, int digits) {
    if (x < 0 || x != floor(x)) fail("%s needs non-negative whole numbers", cur_builtin);
    char t[80];
    int k = 0;
    unsigned long long v = (unsigned long long)x;
    do {
        int d = (int)(v % base);
        t[k++] = d < 10 ? '0' + d : 'A' + d - 10;
        v /= base;
    } while (v && k < 70);
    while (k < digits && k < 70) t[k++] = '0';
    char r[80];
    for (int i = 0; i < k; i++) r[i] = t[k - 1 - i];
    r[k] = 0;
    return str(r);
}
BI(dec2bin) {
    nargs(nin, 1, 2);
    out[0] = to_base(scalar_of(in[0], "The number"), 2, nin > 1 ? int_arg(in[1], "The digits") : 0);
    return 1;
}
BI(dec2hex) {
    nargs(nin, 1, 2);
    out[0] = to_base(scalar_of(in[0], "The number"), 16, nin > 1 ? int_arg(in[1], "The digits") : 0);
    return 1;
}
static double from_base(const Value *v, int base) {
    char *s = want_text(v, "The text");
    double x = 0;
    for (char *p = s; *p; p++) {
        int c = tolower((unsigned char)*p), d;
        if (isdigit(c)) d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c == ' ') continue;
        else d = 99;
        if (d >= base) {
            char bad = *p;
            free(s);
            fail("'%c' is not a base-%d digit", bad, base);
        }
        x = x * base + d;
    }
    free(s);
    return x;
}
BI(bin2dec) { nargs(nin, 1, 1); out[0] = num(from_base(in[0], 2)); return 1; }
BI(hex2dec) { nargs(nin, 1, 1); out[0] = num(from_base(in[0], 16)); return 1; }

// --- cells and structs ----------------------------------------------------------------------

BI(cell) {
    int r, c;
    size_args(nin, in, &r, &c);
    out[0] = val_alloc(C_CELL, r, c);
    return 1;
}

BI(struct) {
    if (nin % 2) fail("struct needs field names and values in pairs");
    int n = 1, sr = 1, sc = 1;
    for (int i = 1; i < nin; i += 2)
        if (in[i]->cls == C_CELL && numel(in[i]) != 1) n = numel(in[i]), sr = in[i]->r, sc = in[i]->c;
    char **names = xmalloc(sizeof(char *) * (nin / 2 + 1));
    for (int i = 0; i < nin; i += 2) names[i / 2] = want_text(in[i], "A field name");
    Value *s = new_struct(n == 1 ? 1 : sr, n == 1 ? 1 : sc, 0, NULL);
    for (int i = 0; i < nin / 2; i++) add_field(s, names[i]);
    for (int e = 0; e < n; e++)
        for (int i = 0; i < nin / 2; i++) {
            Value *v = in[2 * i + 1];
            int k = field_index(s, names[i]);
            Value *x;
            if (v->cls == C_CELL) x = numel(v) == 1 ? (v->cell[0] ? ref(v->cell[0]) : empty()) : (v->cell[e] ? ref(v->cell[e]) : empty());
            else x = ref(v);
            set(&s->f[e * s->nf + k], x);
        }
    for (int i = 0; i < nin / 2; i++) free(names[i]);
    free(names);
    out[0] = s;
    return 1;
}

BI(fieldnames) {
    nargs(nin, 1, 1);
    Value *s = in[0];
    if (s->cls != C_STRUCT) fail("fieldnames needs a struct");
    Value *w = val_alloc(C_CELL, s->nf, 1);
    for (int k = 0; k < s->nf; k++) w->cell[k] = str(s->names[k]);
    out[0] = w;
    return 1;
}
BI(numfields) {
    nargs(nin, 1, 1);
    out[0] = num(in[0]->cls == C_STRUCT ? in[0]->nf : 0);
    return 1;
}
BI(isfield) {
    nargs(nin, 2, 2);
    Value *s = in[0], *f = in[1];
    if (f->cls == C_CELL) {
        Value *w = val_alloc(C_BOOL, f->r, f->c);
        for (int i = 0; i < numel(f); i++) {
            char *t = f->cell[i] ? text_of(f->cell[i]) : xstrdup("");
            w->d[i] = s->cls == C_STRUCT && field_index(s, t) >= 0;
            free(t);
        }
        out[0] = w;
        return 1;
    }
    char *t = want_text(f, "The field name");
    out[0] = boolean(s->cls == C_STRUCT && field_index(s, t) >= 0);
    free(t);
    return 1;
}
BI(rmfield) {
    nargs(nin, 2, 2);
    Value *s = in[0];
    if (s->cls != C_STRUCT) fail("rmfield needs a struct");
    List names = {0};
    if (in[1]->cls == C_CELL)
        for (int i = 0; i < numel(in[1]); i++) list_push(&names, ref(in[1]->cell[i]));
    else list_push(&names, ref(in[1]));
    char **keep = xmalloc(sizeof(char *) * (s->nf + 1));
    int nk = 0;
    for (int k = 0; k < s->nf; k++) {
        bool drop = false;
        for (int i = 0; i < names.n; i++) {
            char *t = text_of(names.v[i]);
            if (!strcmp(t, s->names[k])) drop = true;
            free(t);
        }
        if (!drop) keep[nk++] = s->names[k];
    }
    for (int i = 0; i < names.n; i++) {
        char *t = text_of(names.v[i]);
        bool found = field_index(s, t) >= 0;
        if (!found) {
            fail("rmfield: there is no field '%s'", t);
        }
        free(t);
    }
    list_free(&names);
    Value *w = new_struct(s->r, s->c, nk, keep);
    for (int e = 0; e < numel(s); e++) elem_copy(w, e, s, e);
    free(keep);
    out[0] = w;
    return 1;
}
BI(getfield) {
    nargs(nin, 2, 2);
    char *t = want_text(in[1], "The field name");
    List l = {0};
    field_values(in[0], t, &l);
    free(t);
    out[0] = l.n ? ref(l.v[0]) : empty();
    list_free(&l);
    return 1;
}
BI(setfield) {
    nargs(nin, 3, 3);
    char *t = want_text(in[1], "The field name");
    Value *s = is_num(in[0]) && is_empty(in[0]) ? new_struct(1, 1, 0, NULL) : copy(in[0]);
    if (s->cls != C_STRUCT) fail("setfield needs a struct");
    int k = add_field(s, t);
    free(t);
    set(&s->f[k], ref(in[2]));
    out[0] = s;
    return 1;
}

BI(num2cell) {
    nargs(nin, 1, 1);
    Value *v = in[0];
    Value *w = val_alloc(C_CELL, v->r, v->c);
    for (int i = 0; i < numel(v); i++) {
        Value *one = num(i + 1);
        Value *idx[1] = {one};
        w->cell[i] = index_get(v, 1, idx);
        unref(one);
    }
    out[0] = w;
    return 1;
}
BI(cell2mat) {
    nargs(nin, 1, 1);
    Value *c = in[0];
    if (c->cls != C_CELL) fail("cell2mat needs a cell array");
    if (is_empty(c)) {
        out[0] = empty();
        return 1;
    }
    Value **rows = xmalloc(sizeof(Value *) * c->r);
    for (int i = 0; i < c->r; i++) {
        Value **items = xmalloc(sizeof(Value *) * c->c);
        for (int j = 0; j < c->c; j++) items[j] = c->cell[i + j * c->r] ? c->cell[i + j * c->r] : empty();
        rows[i] = concat(items, c->c, true);
        for (int j = 0; j < c->c; j++)
            if (!c->cell[i + j * c->r]) unref(items[j]);
        free(items);
    }
    out[0] = concat(rows, c->r, false);
    for (int i = 0; i < c->r; i++) unref(rows[i]);
    free(rows);
    return 1;
}
BI(deal) {
    nargs(nin, 1, -1);
    int want = nout > 1 ? nout : 1;
    if (nin != 1 && nin != want) fail("deal: give one value or one per output");
    for (int i = 0; i < want; i++) out[i] = ref(in[nin == 1 ? 0 : i]);
    return want;
}

// cellfun and arrayfun
static int apply_fun(int nin, Value **in, int nout, Value **out, bool cells) {
    nargs(nin, 2, -1);
    Value *f = in[0];
    bool uniform = true;
    int nargs_ = nin - 1;
    Value *errh = NULL;
    for (int i = 1; i < nin; i++) {
        if (text_is(in[i], "UniformOutput") && i + 1 < nin) {
            uniform = truth(in[i + 1]);
            if (nargs_ > i - 1) nargs_ = i - 1;
        } else if (text_is(in[i], "ErrorHandler") && i + 1 < nin) {
            errh = in[i + 1];
            if (nargs_ > i - 1) nargs_ = i - 1;
        }
    }
    (void)errh;
    if (nargs_ < 1) fail("%s needs an array to work on", cur_builtin);
    Value **arrs = in + 1;
    int n = numel(arrs[0]), R = arrs[0]->r, C = arrs[0]->c;
    for (int k = 0; k < nargs_; k++) {
        if (cells && arrs[k]->cls != C_CELL) fail("cellfun needs cell arrays");
        if (numel(arrs[k]) != n) fail("%s: all arrays must be the same size", cur_builtin);
    }
    // old names: cellfun('isempty', c), cellfun('length', c)
    Value *fn = f;
    if (f->cls == C_CHAR) fn = f;
    int nres = nout > 1 ? nout : 1;
    Value **res = xcalloc(nres, sizeof(Value *));
    for (int r = 0; r < nres; r++) res[r] = uniform ? mat(R, C) : val_alloc(C_CELL, R, C);
    bool all_bool[MAXOUT];
    for (int r = 0; r < nres && r < MAXOUT; r++) all_bool[r] = true;
    Value **args = xmalloc(sizeof(Value *) * nargs_);
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < nargs_; k++) {
            if (cells) args[k] = arrs[k]->cell[i] ? ref(arrs[k]->cell[i]) : empty();
            else {
                Value *one = num(i + 1);
                Value *idx[1] = {one};
                args[k] = index_get(arrs[k], 1, idx);
                unref(one);
            }
        }
        Value *o[MAXOUT];
        int got = call_value(fn, nargs_, args, nout, o);
        for (int k = 0; k < nargs_; k++) unref(args[k]);
        if (got < nres && (nout > 0 || uniform)) fail("%s: the function gave no value", cur_builtin);
        for (int r = 0; r < nres && r < got; r++) {
            if (uniform) {
                if (!is_num(o[r]) || numel(o[r]) != 1) {
                    fail("%s: the function gave a non-scalar value; use 'UniformOutput', false", cur_builtin);
                }
                res[r]->d[i] = o[r]->d[0];
                if (o[r]->cls != C_BOOL) all_bool[r] = false;
                unref(o[r]);
            } else {
                res[r]->cell[i] = o[r];
            }
        }
        for (int r = nres; r < got; r++) unref(o[r]);
    }
    free(args);
    for (int r = 0; r < nres; r++) {
        if (uniform && all_bool[r] && n > 0) res[r]->cls = C_BOOL;
        out[r] = res[r];
    }
    free(res);
    return nout == 0 && n > 0 ? 1 : nres;
}
BI(cellfun) { return apply_fun(nin, in, nout, out, true); }
BI(arrayfun) { return apply_fun(nin, in, nout, out, false); }
BI(structfun) {
    nargs(nin, 2, -1);
    Value *s = in[1];
    if (s->cls != C_STRUCT || !is_scalar(s)) fail("structfun needs a scalar struct");
    Value *c = val_alloc(C_CELL, s->nf, 1);
    for (int k = 0; k < s->nf; k++) c->cell[k] = get_field(s, 0, k);
    Value **args = xmalloc(sizeof(Value *) * nin);
    args[0] = in[0];
    args[1] = c;
    for (int i = 2; i < nin; i++) args[i] = in[i];
    int n = apply_fun(nin, args, nout, out, true);
    free(args);
    unref(c);
    return n;
}

// --- functions and evaluation ---------------------------------------------------------------

BI(feval) {
    nargs(nin, 1, -1);
    return call_value(in[0], nin - 1, in + 1, nout, out);
}

BI(func2str) {
    nargs(nin, 1, 1);
    if (in[0]->cls != C_FUNC) fail("func2str needs a function handle");
    Buf b = {0};
    if (in[0]->fh->anon) buf_str(&b, anon_src(in[0]));
    else buf_str(&b, in[0]->fh->name);
    out[0] = text_value(&b);
    return 1;
}
BI(str2func) {
    nargs(nin, 1, 1);
    char *s = want_text(in[0], "The function text");
    if (s[0] == '@') {
        Symtab *st = xcalloc(1, sizeof(Symtab));
        Expr *e = parse_expr_text(s, st);
        free(s);
        Frame fr = {0}, *saved = F;
        fr.st = st;
        F = &fr;
        out[0] = eval(e);
        F = saved;
        free(fr.slots);
        return 1;
    }
    Handle *h = xcalloc(1, sizeof(Handle));
    h->name = s;
    out[0] = new_handle(h);
    return 1;
}

// runs (or with nout, evaluates) code; on an error runs the catch code instead
static int eval_code(const char *code, int nout, Value **out) {
    int line = cur_line;
    int n = 0;
    if (nout > 0) { // x = eval('1 + 2')
        Expr *e = parse_expr_text(code, F->st);
        n = eval_n(e, nout, out);
    } else {
        run_text(code, "eval");
    }
    cur_line = line;
    return n;
}

BI(eval) {
    nargs(nin, 1, 2);
    char *s = want_text(in[0], "The code");
    if (nin == 1) {
        int n = eval_code(s, nout, out);
        free(s);
        return n;
    }
    char *c = want_text(in[1], "The catch code");
    Catch ct;
    ct.prev = catcher;
    catcher = &ct;
    Frame *volatile saved = F;
    volatile int sd = depth, se = nends, line = cur_line;
    volatile int n = 0;
    if (setjmp(ct.jb) == 0) {
        n = eval_code(s, nout, out);
        catcher = ct.prev;
    } else {
        catcher = ct.prev;
        F = saved;
        depth = sd;
        nends = se;
        cur_line = line;
        n = eval_code(c, nout, out);
    }
    free(s);
    free(c);
    return n;
}

static void throw_with(const char *id, const char *msg) {
    snprintf(err_msg, sizeof(err_msg), "%s", msg);
    snprintf(err_id, sizeof(err_id), "%s", id ? id : "");
    snprintf(err_loc, sizeof(err_loc), "%s line %d", cur_file, cur_line);
    throw_error();
}

BI(error) {
    nargs(nin, 1, -1);
    if (in[0]->cls == C_STRUCT) { // error(errStruct) / rethrow
        int km = field_index(in[0], "message"), ki = field_index(in[0], "identifier");
        char *m = km >= 0 ? text_of(in[0]->f[km] ? in[0]->f[km] : empty()) : xstrdup("");
        char *id = ki >= 0 && in[0]->f[ki] ? text_of(in[0]->f[ki]) : xstrdup("");
        throw_with(id, m);
    }
    char *first = want_text(in[0], "The message");
    const char *id = NULL;
    int at = 0;
    // error('pkg:id', 'message %d', ...)
    if (nin >= 2 && strchr(first, ':') && !strchr(first, ' ') && in[1]->cls == C_CHAR) id = first, at = 1;
    Buf b = {0};
    if (nin - at == 1 && !id) {
        buf_str(&b, first);
    } else {
        char *fmt = want_text(in[at], "The message");
        format_values(&b, fmt, in + at + 1, nin - at - 1);
        free(fmt);
    }
    throw_with(id, b.s ? b.s : "");
    return 0;
}
BI(rethrow) { return bi_error(nin, in, nout, out); }
BI(assert) {
    nargs(nin, 1, -1);
    if (truth(in[0])) return 0;
    if (nin == 1) fail("Assertion failed.");
    return bi_error(nin - 1, in + 1, nout, out);
}
BI(MException) {
    nargs(nin, 2, -1);
    char *id = want_text(in[0], "The identifier"), *fmt = want_text(in[1], "The message");
    Buf b = {0};
    format_values(&b, fmt, in + 2, nin - 2);
    char *names[] = {"identifier", "message", "stack"};
    Value *s = new_struct(1, 1, 3, names);
    s->f[0] = str(id);
    s->f[1] = text_value(&b);
    s->f[2] = new_struct(0, 1, 0, NULL);
    free(id);
    free(fmt);
    out[0] = s;
    return 1;
}
BI(throw) { return bi_error(nin, in, nout, out); }

static bool warnings_off;
BI(warning) {
    if (nin == 0) return 0;
    if (text_is(in[0], "off")) {
        if (nin == 1) warnings_off = true;
        return 0;
    }
    if (text_is(in[0], "on")) {
        if (nin == 1) warnings_off = false;
        return 0;
    }
    char *first = want_text(in[0], "The message");
    int at = 0;
    if (nin >= 2 && strchr(first, ':') && !strchr(first, ' ') && in[1]->cls == C_CHAR) at = 1;
    Buf b = {0};
    if (nin - at == 1 && !at) buf_str(&b, first);
    else {
        char *fmt = want_text(in[at], "The message");
        format_values(&b, fmt, in + at + 1, nin - at - 1);
        free(fmt);
    }
    free(first);
    fflush(stdout);
    if (!warnings_off) fprintf(stderr, "Warning: %s\n", b.s ? b.s : "");
    free(b.s);
    return 0;
}

BI(nargin) {
    if (nin == 0) {
        if (!F->fn) fail("nargin is only valid inside a function");
        out[0] = num(F->nargin);
        return 1;
    }
    char *name = want_text(in[0], "The function name");
    Func *f = find_func(name);
    if (!f && load_m_file(name)) f = find_func(name);
    free(name);
    if (!f) fail("nargin: no such function");
    out[0] = num(f->varargin ? -(f->nparams + 1) : f->nparams);
    return 1;
}
BI(nargout) {
    if (!F->fn) fail("nargout is only valid inside a function");
    out[0] = num(F->nargout);
    return 1;
}

BI(exist) {
    nargs(nin, 1, 2);
    char *name = want_text(in[0], "The name");
    char *kind = nin > 1 ? want_text(in[1], "The kind") : xstrdup("");
    int r = 0;
    int k = sym_find(F->st, name);
    if ((!*kind || !strcmp(kind, "var")) && k >= 0 && var_get(k)) r = 1;
    else if (!*kind || !strcmp(kind, "file") || !strcmp(kind, "builtin")) {
        if (strcmp(kind, "builtin") && access(name, F_OK) == 0) r = 2;
        else if (strcmp(kind, "file")) {
            if (find_builtin(name)) r = 5;
        }
        if (!r && strcmp(kind, "builtin")) {
            char path[512];
            snprintf(path, sizeof(path), "%s/%s.m", script_dir ? script_dir : ".", name);
            if (access(path, F_OK) == 0 || find_func(name)) r = 2;
        }
        if (!r && !*kind && find_func(name)) r = 2;
    } else if (!strcmp(kind, "dir")) {
        r = access(name, F_OK) == 0 ? 7 : 0;
    }
    free(name);
    free(kind);
    out[0] = num(r);
    return 1;
}

BI(isvarname) {
    nargs(nin, 1, 1);
    char *s = in[0]->cls == C_CHAR ? text_of(in[0]) : xstrdup("");
    bool ok = ident_start((unsigned char)s[0]) && s[0] != '_' && !keyword(s, (int)strlen(s));
    for (char *p = s; *p && ok; p++) ok = ident_char((unsigned char)*p);
    free(s);
    out[0] = boolean(ok);
    return 1;
}

// --- workspace commands ---------------------------------------------------------------------

BI(clear) {
    if (nin == 0 || text_is(in[0], "all") || text_is(in[0], "variables")) {
        for (int i = 0; i < F->n; i++) set(&F->slots[i], NULL);
        for (int i = 0; i < F->nalias; i++) F->alias[i] = NULL;
        return 0;
    }
    for (int i = 0; i < nin; i++) {
        char *name = want_text(in[i], "A variable name");
        int k = sym_find(F->st, name);
        if (k >= 0) {
            if (k < F->nalias) F->alias[k] = NULL;
            if (k < F->n) set(&F->slots[k], NULL);
        }
        free(name);
    }
    return 0;
}
BI(who) {
    printf("Your variables are:\n\n");
    for (int i = 0; i < F->st->n; i++)
        if (var_get(i)) printf("%s  ", F->st->names[i]);
    printf("\n\n");
    return 0;
}
BI(whos) {
    printf("  %-12s %-10s %-10s\n\n", "Name", "Size", "Class");
    for (int i = 0; i < F->st->n; i++) {
        Value *v = var_get(i);
        if (!v) continue;
        char sz[32];
        snprintf(sz, sizeof(sz), "%dx%d", v->r, v->c);
        printf("  %-12s %-10s %-10s\n", F->st->names[i], sz, class_name(v));
    }
    printf("\n");
    return 0;
}
BI(format) {
    if (nin == 0 || text_is(in[0], "short")) format_long = false;
    else if (text_is(in[0], "long")) format_long = true;
    return 0;
}
BI(clc) {
    if (isatty(1)) printf("\033[H\033[2J");
    fflush(stdout);
    return 0;
}
BI(nothing) { return 0; } // close, figure, hold, more, drawnow, beep ...

static struct timespec tic_time;
static double now_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
BI(tic) {
    clock_gettime(CLOCK_MONOTONIC, &tic_time);
    if (nout > 0) {
        out[0] = num(tic_time.tv_sec * 1e6 + tic_time.tv_nsec / 1e3);
        return 1;
    }
    return 0;
}
BI(toc) {
    double start = tic_time.tv_sec + tic_time.tv_nsec / 1e9;
    if (nin > 0) start = scalar_of(in[0], "The tic value") / 1e6;
    double el = now_seconds() - start;
    if (nout > 0) {
        out[0] = num(el);
        return 1;
    }
    printf("Elapsed time is %.6f seconds.\n", el);
    return 0;
}
BI(pause) {
    if (nin > 0 && is_num(in[0])) {
        double s = scalar_of(in[0], "The time");
        if (s > 0 && !isinf(s)) {
            struct timespec t = {(time_t)s, (long)((s - floor(s)) * 1e9)};
            nanosleep(&t, NULL);
        }
    }
    return 0;
}
BI(clock) {
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    Value *w = mat(1, 6);
    if (tm) {
        w->d[0] = tm->tm_year + 1900, w->d[1] = tm->tm_mon + 1, w->d[2] = tm->tm_mday;
        w->d[3] = tm->tm_hour, w->d[4] = tm->tm_min, w->d[5] = tm->tm_sec;
    }
    out[0] = w;
    return 1;
}
BI(cputime) { out[0] = num(now_seconds()); return 1; }
BI(exit) {
    fflush(stdout);
    exit(nin ? int_arg(in[0], "The exit code") : 0);
}
BI(version) { out[0] = str(EMAT_VERSION " (emat on exs)"); return 1; }
BI(computer) { out[0] = str("exs"); return 1; }
BI(ispc) { out[0] = boolean(false); return 1; }
BI(isunix) { out[0] = boolean(true); return 1; }
BI(ismac) { out[0] = boolean(false); return 1; }

BI(input) {
    nargs(nin, 0, 2);
    if (nin > 0) {
        char *p = want_text(in[0], "The prompt");
        Buf b = {0};
        unescape(&b, p);
        if (b.s) fputs(b.s, stdout);
        free(b.s);
        free(p);
    }
    fflush(stdout);
    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, stdin);
    if (n < 0) {
        free(line);
        out[0] = nin > 1 ? str("") : empty();
        return 1;
    }
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    if (nin > 1) {
        out[0] = str(line);
        free(line);
        return 1;
    }
    const char *p = line;
    while (isspace((unsigned char)*p)) p++;
    if (!*p) {
        free(line);
        out[0] = empty();
        return 1;
    }
    Expr *e = parse_expr_text(line, F->st);
    free(line);
    out[0] = eval(e);
    return 1;
}

// --- files ----------------------------------------------------------------------------------

BI(fopen) {
    nargs(nin, 1, 3);
    char *name = want_text(in[0], "The file name");
    char *mode = nin > 1 ? want_text(in[1], "The mode") : xstrdup("r");
    char m[8];
    snprintf(m, sizeof(m), "%s", mode);
    char *t = strchr(m, 't');
    if (t) memmove(t, t + 1, strlen(t));
    FILE *f = fopen(name, m);
    int fid = -1;
    if (f) {
        for (int i = 3; i < 64; i++)
            if (!files[i]) {
                files[i] = f;
                fid = i;
                break;
            }
        if (fid < 0) fclose(f);
    }
    out[0] = num(fid);
    int n = 1;
    if (nout > 1) out[n++] = str(f ? "" : strerror(errno));
    free(name);
    free(mode);
    return n;
}
BI(fclose) {
    nargs(nin, 1, 1);
    if (text_is(in[0], "all")) {
        for (int i = 3; i < 64; i++)
            if (files[i]) fclose(files[i]), files[i] = NULL;
        out[0] = num(0);
        return 1;
    }
    int fid = int_arg(in[0], "The file identifier");
    FILE *f = file_of(fid);
    if (fid > 2) {
        fclose(f);
        files[fid] = NULL;
    }
    out[0] = num(0);
    return nout > 0 ? 1 : (unref(out[0]), 0);
}
static Value *read_line(int fid, bool keep_newline) {
    FILE *f = file_of(fid);
    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, f);
    if (n < 0) {
        free(line);
        return num(-1);
    }
    if (!keep_newline)
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
    Value *v = str_n(line, (int)n);
    if (n == 0) v->r = 1;
    free(line);
    return v;
}
BI(fgetl) { nargs(nin, 1, 1); out[0] = read_line(int_arg(in[0], "The file identifier"), false); return 1; }
BI(fgets) { nargs(nin, 1, 2); out[0] = read_line(int_arg(in[0], "The file identifier"), true); return 1; }
BI(feof) {
    nargs(nin, 1, 1);
    FILE *f = file_of(int_arg(in[0], "The file identifier"));
    int c = fgetc(f);
    if (c != EOF) ungetc(c, f);
    out[0] = boolean(c == EOF);
    return 1;
}
BI(fileread) {
    nargs(nin, 1, 1);
    char *name = want_text(in[0], "The file name");
    long len;
    char *s = read_file(name, &len);
    if (!s) {
        fail("Could not open file '%s'", name);
    }
    free(name);
    out[0] = str_n(s, (int)len);
    if (len == 0) out[0]->r = 1;
    free(s);
    return 1;
}
BI(fflush) { fflush(nin ? file_of(int_arg(in[0], "The file identifier")) : stdout); return 0; }
BI(fwrite_text) { // fwrite(fid, text)
    nargs(nin, 2, 3);
    FILE *f = file_of(int_arg(in[0], "The file identifier"));
    Value *v = in[1];
    int n = numel(v);
    for (int i = 0; i < n; i++) fputc((int)v->d[i], f);
    out[0] = num(n);
    return nout > 0 ? 1 : (unref(out[0]), 0);
}
BI(delete) {
    for (int i = 0; i < nin; i++) {
        char *name = want_text(in[i], "The file name");
        unlink(name);
        free(name);
    }
    return 0;
}
BI(pwd) {
    char buf[1024];
    out[0] = str(getcwd(buf, sizeof(buf)) ? buf : ".");
    return 1;
}
BI(cd) {
    if (nin == 0) return bi_pwd(nin, in, nout, out);
    char *d = want_text(in[0], "The folder");
    if (chdir(d) != 0) fail("Cannot change to folder '%s'", d);
    free(d);
    return 0;
}
BI(help) {
    printf("emat %s runs programs in the MATLAB language.\n"
           "Type expressions and statements at the >> prompt; 'exit' leaves.\n"
           "Run a file with: emat file.m\n",
           EMAT_VERSION);
    return 0;
}

// --- the table of built-in functions ----------------------------------------------------------

#define E(n) {#n, bi_##n}
static const struct {
    const char *name;
    BuiltinFn fn;
} builtins[] = {
    E(sum), E(prod), E(mean), E(median), E(mode), E(any), E(all), E(var), E(std), E(nnz), E(cumsum), E(cumprod),
    E(max), E(min), E(round), E(nchoosek), E(mtimes), E(mrdivide), E(mldivide), E(mpower), E(transpose),
    {"ctranspose", bi_transpose}, E(uminus), E(not), E(eq), E(ne), E(lt), E(le), E(gt), E(ge), E(and), E(or),
    E(xor), E(zeros), E(ones), E(nan), {"NaN", bi_nan}, E(inf), {"Inf", bi_inf}, E(pi), E(e), E(true), E(false),
    E(eps), E(realmax), E(realmin), E(flintmax), E(intmax), E(intmin), E(eye), E(rng), E(rand), E(randn),
    E(randi), E(randperm), E(linspace), E(colon), E(repmat), E(reshape), E(magic), E(diag), E(meshgrid), E(cat),
    E(horzcat), E(vertcat), E(triu), E(tril), E(fliplr), E(flipud), E(flip), E(rot90), E(circshift), E(diff),
    E(size), E(numel), E(length), E(ndims), E(isempty), E(isscalar), E(isvector), E(isrow), E(iscolumn),
    E(ismatrix), E(issquare), E(class), E(isnumeric), E(isfloat), E(isinteger), E(isreal), E(ischar),
    E(isstring), E(istext), E(iscell), E(isstruct), E(islogical), E(is_function_handle), E(iscellstr), E(isa),
    E(logical), E(isequal), {"isequaln", bi_isequal}, E(find), E(sort), E(sortrows), E(unique), E(ismember),
    E(union), E(intersect), E(setdiff), E(histc), E(accumarray), E(sub2ind), E(ind2sub), E(inv), E(det),
    E(trace), E(rank), E(dot), E(cross), E(kron), E(norm), E(polyval), E(polyfit), E(trapz), E(interp1),
    E(primes), E(factor), E(sprintf), E(fprintf), E(disp), {"display", bi_disp}, E(num2str), E(int2str),
    E(mat2str), E(str2num), E(str2double), E(upper), E(lower), E(strtrim), E(deblank), E(strcmp), E(strcmpi),
    E(strncmp), E(strncmpi), E(strrep), {"replace", bi_strrep}, E(strfind), E(contains), E(startsWith),
    E(endsWith), E(strsplit), {"split", bi_strsplit}, E(strjoin), {"join", bi_strjoin}, E(strcat), E(blanks),
    E(newline), E(char), E(string), E(strlength), E(cellstr), E(isstrprop), E(isspace), E(isletter),
    E(dec2bin), E(dec2hex), E(bin2dec), E(hex2dec), E(cell), E(struct), E(fieldnames), E(numfields),
    E(isfield), E(rmfield), E(getfield), E(setfield), E(num2cell), E(cell2mat), E(deal), E(cellfun),
    E(arrayfun), E(structfun), E(feval), E(func2str), E(str2func), E(eval), E(error), E(rethrow), E(assert),
    E(MException), E(throw), E(warning), E(nargin), E(nargout), E(exist), E(isvarname), E(clear),
    {"clearvars", bi_clear}, E(who), E(whos), E(format), E(clc), {"close", bi_nothing}, {"figure", bi_nothing},
    {"hold", bi_nothing}, {"more", bi_nothing}, {"drawnow", bi_nothing}, {"beep", bi_nothing},
    {"clf", bi_nothing}, E(tic), E(toc), E(pause), E(clock), E(cputime), E(exit), {"quit", bi_exit},
    E(version), E(computer), E(ispc), E(isunix), E(ismac), E(input), E(fopen), E(fclose), E(fgetl), E(fgets),
    E(feof), E(fileread), E(fflush), {"fwrite", bi_fwrite_text}, E(delete), E(pwd), E(cd), E(help),
};
#undef E

#define HASH_SIZE 1024
static short hash_table[HASH_SIZE]; // index + 1 into the combined list
typedef struct {
    const char *name;
    BuiltinFn fn;
    int kind, index; // 0 plain, 1 math1, 2 math2, 3 int types
} BEntry;
static BEntry *bentries;
static int nbentries;

static unsigned hash_name(const char *s) {
    unsigned h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h;
}

static void add_bentry(const char *name, BuiltinFn fn, int kind, int index) {
    bentries = xrealloc(bentries, sizeof(BEntry) * (nbentries + 1));
    bentries[nbentries] = (BEntry){name, fn, kind, index};
    unsigned h = hash_name(name) & (HASH_SIZE - 1);
    while (hash_table[h]) h = (h + 1) & (HASH_SIZE - 1);
    hash_table[h] = (short)(nbentries + 1);
    nbentries++;
}

static void init_builtins(void) {
    for (size_t i = 0; i < sizeof(math1) / sizeof(math1[0]); i++) add_bentry(math1[i].name, bi_math1, 1, (int)i);
    for (size_t i = 0; i < sizeof(math2) / sizeof(math2[0]); i++) add_bentry(math2[i].name, bi_math2, 2, (int)i);
    for (int i = 0; i < 8; i++) add_bentry(int_types[i], bi_inttype, 3, i);
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++)
        add_bentry(builtins[i].name, builtins[i].fn, 0, 0);
}

static BuiltinFn find_builtin(const char *name) {
    unsigned h = hash_name(name) & (HASH_SIZE - 1);
    while (hash_table[h]) {
        BEntry *b = &bentries[hash_table[h] - 1];
        if (!strcmp(b->name, name)) {
            cur_builtin = b->name;
            if (b->kind == 1) math1_index = b->index;
            else if (b->kind == 2) math2_index = b->index;
            else if (b->kind == 3) int_index = b->index;
            return b->fn;
        }
        h = (h + 1) & (HASH_SIZE - 1);
    }
    return NULL;
}

// --- main -----------------------------------------------------------------------------------

static void report_error(void) {
    fflush(stdout);
    if (err_loc[0]) fprintf(stderr, "Error: %s\n  (%s)\n", err_msg, err_loc);
    else fprintf(stderr, "Error: %s\n", err_msg);
}

// does this text still need more lines (an open block, bracket or continuation)?
static bool incomplete(const char *src) {
    Catch c;
    c.prev = catcher;
    catcher = &c;
    volatile bool more = false;
    if (setjmp(c.jb) == 0) {
        Symtab st = {0};
        Func *funcs = NULL;
        parse_source(src, "input", &st, &funcs);
    } else {
        more = strstr(err_msg, "has no matching 'end'") ||
               (!strstr(err_msg, "is not closed with") &&
                (strstr(err_msg, "is not closed") || strstr(err_msg, "is not ended")));
    }
    catcher = c.prev;
    size_t n = strlen(src);
    while (n > 0 && (src[n - 1] == '\n' || src[n - 1] == ' ')) n--;
    if (n >= 3 && !strncmp(src + n - 3, "...", 3)) more = true;
    return more;
}

static void repl(void) {
    bool tty = isatty(0);
    if (tty) printf("emat %s: the MATLAB language on exs. Type help for help, exit to leave.\n\n", EMAT_VERSION);
    cur_file = "prompt";
    Buf code = {0};
    for (;;) {
        if (tty) {
            fputs(code.n ? "   " : ">> ", stdout);
            fflush(stdout);
        }
        char *line = NULL;
        size_t cap = 0;
        ssize_t n = getline(&line, &cap, stdin);
        if (n < 0) {
            free(line);
            if (!tty) putchar('\n');
            break;
        }
        buf_add(&code, line, (int)n);
        if (n == 0 || line[n - 1] != '\n') buf_ch(&code, '\n');
        free(line);
        if (incomplete(code.s)) continue;
        Catch c;
        c.prev = catcher;
        catcher = &c;
        if (setjmp(c.jb) == 0) {
            run_text(code.s, "prompt");
        } else {
            F = &top_frame;
            depth = 0;
            nends = 0;
            report_error();
        }
        catcher = c.prev;
        fflush(stdout);
        code.n = 0;
        code.s[0] = 0;
    }
    free(code.s);
}

static int run_file(const char *path, int argc, char **argv) {
    long len;
    char *src = read_file(path, &len);
    if (!src) {
        fprintf(stderr, "emat: can't open %s: %s\n", path, strerror(errno));
        return 2;
    }
    char *dir = xstrdup(path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    else strcpy(dir, ".");
    script_dir = dir;
    cur_file = path;
    Catch c;
    c.prev = NULL;
    catcher = &c;
    if (setjmp(c.jb) != 0) {
        report_error();
        fflush(stdout);
        return 1;
    }
    Func *funcs = NULL;
    Stmt *body = parse_source(src, path, top_frame.st, &funcs);
    if (funcs) {
        Func **t = &functions;
        while (*t) t = &(*t)->next;
        *t = funcs;
    }
    if (!body && funcs) { // a function file: call its first function with the arguments as text
        Value **args = xmalloc(sizeof(Value *) * (argc ? argc : 1));
        for (int i = 0; i < argc; i++) args[i] = str(argv[i]);
        Value *o[MAXOUT];
        int n = call_user(funcs, argc, args, 0, o);
        if (n > 0) display("ans", o[0]);
        for (int i = 0; i < n; i++) unref(o[i]);
        for (int i = 0; i < argc; i++) unref(args[i]);
        free(args);
    } else {
        if (argc) { // a script sees its arguments as the cell 'args'
            Value *a = val_alloc(C_CELL, 1, argc);
            for (int i = 0; i < argc; i++) a->cell[i] = str(argv[i]);
            var_set(sym(top_frame.st, "args"), a);
        }
        exec_block(body);
    }
    fflush(stdout);
    catcher = NULL;
    return 0;
}

static void usage(void) {
    printf("usage: emat [file.m [args...]]   run a script or function file\n"
           "       emat -e 'code'            run code\n"
           "       emat                      interactive prompt\n");
}

int main(int argc, char **argv) {
    static Symtab top_st;
    top_frame.st = &top_st;
    init_builtins();
    if (argc >= 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
        usage();
        return 0;
    }
    if (argc >= 2 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--version"))) {
        printf("emat %s\n", EMAT_VERSION);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "-e")) {
        cur_file = "-e";
        Catch c;
        c.prev = NULL;
        catcher = &c;
        if (setjmp(c.jb) != 0) {
            report_error();
            return 1;
        }
        Buf b = {0};
        for (int i = 2; i < argc; i++) {
            if (i > 2) buf_ch(&b, ' ');
            buf_str(&b, argv[i]);
        }
        run_text(b.s, "-e");
        fflush(stdout);
        return 0;
    }
    if (argc >= 2) return run_file(argv[1], argc - 2, argv + 2);
    repl();
    return 0;
}
