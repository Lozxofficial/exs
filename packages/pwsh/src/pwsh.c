// pwsh: PowerShell for exs, written from scratch.
//
// Runs PowerShell scripts and an interactive prompt: objects flow through
// pipelines (not text), cmdlets like Get-ChildItem, Where-Object,
// Sort-Object and ConvertTo-Json work on their properties, and what reaches
// the screen is formatted as a table or a list the way PowerShell does it.
//
//   pwsh                      interactive prompt (PS /path>)
//   pwsh script.ps1 [args]    run a script
//   pwsh -c 'command'         run a command (also -Command)
//   pwsh < script.ps1         read a script from standard input
//
// The language: variables and scopes ($x, $script:x, $env:PATH), strings
// with "$expansion $(sub expressions)" and here-strings, arrays, hashtables,
// [pscustomobject], casts, the operators (-eq -like -match -replace -split
// -join -f -contains -in -is -as .. and the rest), if/elseif/else, switch
// (-regex/-wildcard), while, do, for, foreach, break/continue, functions
// with param() blocks, pipeline input (begin/process/end, ValueFromPipeline),
// script blocks, try/catch/finally/throw, trap-free error handling with
// -ErrorAction and $ErrorActionPreference, and classes with properties,
// constructors, methods, static members and inheritance.
//
// It is one file so that it builds like every other package program.
// Values are never freed: scripts are short-lived, and the kernel takes the
// memory back at exit.

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#if __has_include(<exs.h>)
#include <exs.h>
#define HAVE_EXS 1
#endif

#define PS_VERSION "7.4.0"
#define PS_EDITION "Core"

// --- memory and text -------------------------------------------------------------------------

// pwsh keeps what it allocates until it exits (values are shared freely between
// variables, pipelines and objects), so nothing is freed. Each block is also
// remembered here, which tells the static analyzer that it is still reachable.
static void *volatile g_last_block;

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    g_last_block = p;
    if (!p) {
        fputs("pwsh: out of memory\n", stderr);
        exit(1);
    }
    return p;
}
static void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    g_last_block = p;
    if (!p) {
        fputs("pwsh: out of memory\n", stderr);
        exit(1);
    }
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    g_last_block = p;
    if (!p) {
        fputs("pwsh: out of memory\n", stderr);
        exit(1);
    }
    return p;
}
static char *xstrndup(const char *s, size_t n) {
    char *d = xmalloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}
static char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static bool ieq(const char *a, const char *b) {
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b)) a++, b++;
    return lower((unsigned char)*a) == lower((unsigned char)*b);
}
static bool ieqn(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return false;
        if (!a[i]) return true;
    }
    return true;
}
static int icmp(const char *a, const char *b) {
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b)) a++, b++;
    return lower((unsigned char)*a) - lower((unsigned char)*b);
}
// Is the parameter name the user typed (pfx) a prefix of name?
static bool icontains(const char *hay, const char *needle) {
    int n = strlen(needle);
    if (!n) return true;
    for (; *hay; hay++)
        if (ieqn(hay, needle, n)) return true;
    return false;
}

static bool iprefix(const char *pfx, const char *name) {
    size_t n = strlen(pfx);
    return n && n <= strlen(name) && ieqn(pfx, name, n);
}

// A growing text buffer.
typedef struct {
    char *s;
    int len, cap;
} SB;
static void sb_grow(SB *b, int n) {
    if (!b->s || b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2 + 16;
        b->s = xrealloc(b->s, b->cap);
    }
}
static void sb_putn(SB *b, const char *s, int n) {
    sb_grow(b, n);
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}
static void sb_puts(SB *b, const char *s) { sb_putn(b, s, strlen(s)); }
static void sb_putc(SB *b, char c) { sb_putn(b, &c, 1); }
static void sb_printf(SB *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[256];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < (int)sizeof(tmp)) {
        sb_putn(b, tmp, n);
        return;
    }
    sb_grow(b, n);
    va_start(ap, fmt);
    vsnprintf(b->s + b->len, n + 1, fmt, ap);
    va_end(ap);
    b->len += n;
}
static void sb_pad(SB *b, int n) {
    while (n-- > 0) sb_putc(b, ' ');
}
static char *sb_take(SB *b) {
    if (!b->s) return xstrdup("");
    return b->s;
}

// Width on screen of UTF-8 text (code points; no wide characters).
static int text_width(const char *s, int n) {
    int w = 0;
    for (int i = 0; i < n; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) w++;
    return w;
}

// --- values ----------------------------------------------------------------------------------

typedef enum {
    V_NULL,
    V_VOID, // "no output": what an assignment or a [void] cast leaves behind
    V_BOOL,
    V_INT,
    V_DBL,
    V_STR,
    V_ARR,
    V_HASH,
    V_OBJ,
    V_SB,   // script block
    V_TYPE, // type literal: [int], [Math], a class
    V_DATE, // [datetime]: seconds since 1970 (local time) in d
    V_REF,  // [ref]
} VT;

typedef struct Str Str;
typedef struct Arr Arr;
typedef struct Hash Hash;
typedef struct Obj Obj;
typedef struct Block Block;
typedef struct TypeInfo TypeInfo;
typedef struct Ref Ref;

typedef struct V {
    uint8_t t;
    union {
        bool b;
        int64_t i;
        double d;
        Str *s;
        Arr *a;
        Hash *h;
        Obj *o;
        Block *sb;
        TypeInfo *ty;
        Ref *r;
    };
} V;

struct Str {
    int len;
    char s[];
};
struct Arr {
    int n, cap;
    V *v;
    uint8_t kind; // 0 = object[], 1 = ArrayList / List[T]
    const char *elem; // element type of a typed array or list ("int", "string") or 0
};
// Hashtables keep insertion order and compare string keys without case.
struct Hash {
    int n, cap;
    V *k, *v;
    int *idx; // open addressing: index+1 into k/v, 0 = empty
    int icap;
    bool ordered;
    bool cs; // compare keys with case (unused by default)
};
typedef struct Class Class;
struct Obj {
    Str *type;     // full type name, e.g. System.IO.FileInfo
    Hash *props;   // note properties, in order
    Hash *methods; // script methods (name -> script block), or 0
    Str *tostr;    // what ToString() gives, if not the default
    Class *cls;    // the class of an instance of a PowerShell class
    void *native;  // native state (StringBuilder text, Stopwatch start...)
    int flags;     // ErrorRecord: 1 = ends the script (throw, -ErrorAction Stop)
    int nkind;
};
struct Ref {
    V v;
};

static const V vnull = {.t = V_NULL};
static const V vvoid = {.t = V_VOID};
static V vbool(bool b) { return (V){.t = V_BOOL, .b = b}; }
static V vint(int64_t i) { return (V){.t = V_INT, .i = i}; }
static V vdbl(double d) { return (V){.t = V_DBL, .d = d}; }
static V vdate(double d) { return (V){.t = V_DATE, .d = d}; }

static Str *str_new(const char *s, int n) {
    Str *x = xmalloc(sizeof(Str) + n + 1);
    x->len = n;
    memcpy(x->s, s, n);
    x->s[n] = 0;
    return x;
}
static Str *str_c(const char *s) { return str_new(s, strlen(s)); }
static V vstrn(const char *s, int n) { return (V){.t = V_STR, .s = str_new(s, n)}; }
static V vstr(const char *s) { return vstrn(s, strlen(s)); }
static V vstr_sb(SB *b) { return vstrn(b->s ? b->s : "", b->len); }
static V vstrf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[512];
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    return vstr(tmp);
}

static Arr *arr_new(int cap) {
    Arr *a = xcalloc(1, sizeof(Arr));
    a->cap = cap > 0 ? cap : 4;
    a->v = xmalloc(sizeof(V) * a->cap);
    return a;
}
static void arr_push(Arr *a, V v) {
    if (a->n == a->cap) {
        a->cap = a->cap * 2 + 4;
        a->v = xrealloc(a->v, sizeof(V) * a->cap);
    }
    a->v[a->n++] = v;
}
static void arr_insert(Arr *a, int at, V v) {
    arr_push(a, v);
    memmove(a->v + at + 1, a->v + at, sizeof(V) * (a->n - 1 - at));
    a->v[at] = v;
}
static void arr_remove_at(Arr *a, int at) {
    memmove(a->v + at, a->v + at + 1, sizeof(V) * (a->n - at - 1));
    a->n--;
}
static V varr(Arr *a) { return (V){.t = V_ARR, .a = a}; }
static V varr_empty(void) { return varr(arr_new(0)); }

static uint32_t hash_text(const char *s, int n, bool ci) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (uint8_t)(ci ? lower((unsigned char)s[i]) : s[i])) * 16777619u;
    return h;
}

static Hash *hash_new(void) {
    Hash *h = xcalloc(1, sizeof(Hash));
    return h;
}
static V vhash(Hash *h) { return (V){.t = V_HASH, .h = h}; }

// forward declarations used across the file
static Str *to_str(V v);
static bool key_eq(V a, V b);
static uint32_t key_hash(V k);
static double to_dbl(V v);

static void hash_reindex(Hash *h) {
    h->icap = h->cap * 2;
    h->idx = xrealloc(h->idx, sizeof(int) * h->icap);
    memset(h->idx, 0, sizeof(int) * h->icap);
    for (int i = 0; i < h->n; i++) {
        uint32_t x = key_hash(h->k[i]) & (h->icap - 1);
        while (h->idx[x]) x = (x + 1) & (h->icap - 1);
        h->idx[x] = i + 1;
    }
}
static int hash_find(Hash *h, V k) {
    if (!h->n) return -1;
    if (h->n <= 8 || !h->idx) {
        for (int i = 0; i < h->n; i++)
            if (key_eq(h->k[i], k)) return i;
        return -1;
    }
    uint32_t x = key_hash(k) & (h->icap - 1);
    while (h->idx[x]) {
        int i = h->idx[x] - 1;
        if (key_eq(h->k[i], k)) return i;
        x = (x + 1) & (h->icap - 1);
    }
    return -1;
}
static void hash_set(Hash *h, V k, V v) {
    int i = hash_find(h, k);
    if (i >= 0) {
        h->v[i] = v;
        return;
    }
    if (h->n == h->cap) {
        h->cap = h->cap ? h->cap * 2 : 8;
        h->k = xrealloc(h->k, sizeof(V) * h->cap);
        h->v = xrealloc(h->v, sizeof(V) * h->cap);
        h->k[h->n] = k;
        h->v[h->n] = v;
        h->n++;
        if (h->n > 8) hash_reindex(h);
        return;
    }
    h->k[h->n] = k;
    h->v[h->n] = v;
    h->n++;
    if (h->n > 8) {
        if (!h->idx) {
            hash_reindex(h);
        } else {
            uint32_t x = key_hash(k) & (h->icap - 1);
            while (h->idx[x]) x = (x + 1) & (h->icap - 1);
            h->idx[x] = h->n;
        }
    }
}
static bool hash_get(Hash *h, V k, V *out) {
    int i = hash_find(h, k);
    if (i < 0) return false;
    if (out) *out = h->v[i];
    return true;
}
static bool hash_remove(Hash *h, V k) {
    int i = hash_find(h, k);
    if (i < 0) return false;
    memmove(h->k + i, h->k + i + 1, sizeof(V) * (h->n - i - 1));
    memmove(h->v + i, h->v + i + 1, sizeof(V) * (h->n - i - 1));
    h->n--;
    if (h->idx) hash_reindex(h);
    return true;
}
static void hash_sets(Hash *h, const char *k, V v) { hash_set(h, vstr(k), v); }
static bool hash_gets(Hash *h, const char *k, V *out) {
    // look up a string key without allocating
    int n = strlen(k);
    if (n > 200) return hash_get(h, vstr(k), out);
    union {
        Str s;
        char raw[sizeof(Str) + 208];
    } u;
    u.s.len = n;
    memcpy(u.s.s, k, n + 1);
    return hash_get(h, (V){.t = V_STR, .s = &u.s}, out);
}
static Hash *hash_copy(Hash *h) {
    Hash *c = hash_new();
    c->ordered = h->ordered;
    for (int i = 0; i < h->n; i++) hash_set(c, h->k[i], h->v[i]);
    return c;
}

static Obj *obj_new(const char *type) {
    Obj *o = xcalloc(1, sizeof(Obj));
    o->type = str_c(type ? type : "System.Management.Automation.PSCustomObject");
    o->props = hash_new();
    return o;
}
static V vobj(Obj *o) { return (V){.t = V_OBJ, .o = o}; }
static void obj_set(Obj *o, const char *k, V v) { hash_sets(o->props, k, v); }
static bool obj_get(Obj *o, const char *k, V *out) {
    *out = vnull;
    return hash_gets(o->props, k, out);
}
static bool is_pscustom(Obj *o) { return !strcmp(o->type->s, "System.Management.Automation.PSCustomObject"); }

static bool is_num(V v) { return v.t == V_INT || v.t == V_DBL; }
static bool is_nullish(V v) { return v.t == V_NULL || v.t == V_VOID; }

// --- syntax tree -----------------------------------------------------------------------------

typedef enum {
    N_CONST,   // v
    N_XSTR,    // expandable string: kids are the parts
    N_VAR,     // name (with any scope prefix); flags & 1: splat (@name)
    N_ARRAY,   // a, b, c: kids
    N_SUBEXPR, // $( statements ): a is a block
    N_ARREXPR, // @( statements ): a is a block
    N_PAREN,   // ( statement ): a
    N_HASHLIT, // kids: key, value, key, value...
    N_SBLIT,   // { script block }: sb
    N_TYPELIT, // [type]: name
    N_CAST,    // [type] a: name
    N_UNARY,   // op a
    N_BINARY,  // a op b
    N_MEMBER,  // a.b (b: N_CONST name or an expression); flags & 1: static (::)
    N_INVOKE,  // a.b(kids); flags & 1: static
    N_INDEX,   // a[b]
    N_INCDEC,  // op ('+' or '-'), flags & 1: postfix; a
    N_ASSIGN,  // a op= b
    N_PIPELINE, // kids: elements
    N_CHAIN,   // a && b, a || b (op '&' or '|')
    N_COMMAND, // see below
    N_ARG,     // command argument; flags: ARG_*; name (parameter), a (value)
    N_BLOCK,   // statement list: kids
    N_IF,      // kids: cond, body, cond, body...; d: else
    N_WHILE,   // a cond, b body
    N_DO,      // b body, a cond; flags & 1: until
    N_FOR,     // a init, b cond, c iter, d body
    N_FOREACH, // name (variable), a collection, b body
    N_SWITCH,  // a subject; kids: pattern, body, ...; d: default; flags: SW_*
    N_FUNCDEF, // name, sb
    N_TRY,     // a body; kids: (N_ARRAY of type names or N_CONST null), catch body...; d: finally
    N_THROW,   // a (or 0)
    N_RETURN,  // a (or 0)
    N_BREAK,   // name: label or 0
    N_CONTINUE,
    N_EXIT,    // a (or 0)
    N_CLASSDEF, // cls
    N_ENUMDEF,  // name, kids: N_CONST name / value pairs
    N_NOP,
} NT;

enum { ARG_VALUE = 0, ARG_PARAM = 1, ARG_SPLAT = 2, ARG_HASVAL = 4 };
enum { SW_REGEX = 1, SW_WILDCARD = 2, SW_EXACT = 4, SW_CS = 8, SW_FILE = 16 };

typedef struct Source {
    const char *name; // file name, or "" for the command line
    const char *text;
    int len;
} Source;

typedef struct Node Node;
struct Node {
    uint8_t type;
    int op;
    int flags;
    int pos; // offset in the source, for error messages
    Node *a, *b, *c, *d;
    Node **kids;
    int nkids, capkids;
    V v;
    Str *name;
    Str *label; // loop label (:outer while ...)
    Block *sb;
    Class *cls;
    // N_COMMAND: a is the command name (N_CONST bareword or an expression),
    // kids are N_ARG; op is 0, '&', '.' or 'E' (an expression with a redirection).
    Node *out_file;  // > file (N_CONST null for > $null)
    bool out_append; // >> file
    int err_mode;    // 0 as usual, 1: 2>$null, 2: 2>&1, 3: 2> file
    Node *err_file;
    Source *src;
};

typedef struct Param {
    Str *name;
    Str *type; // [type] or 0
    Node *def;
    bool mandatory, from_pipe, from_pipe_prop, is_switch;
    int position;
    Str **aliases;
    int naliases;
    Node *validate_set; // N_ARRAY of allowed values
    Node *validate_range;
} Param;

struct Block {
    Param *params;
    int nparams;
    bool has_params;
    Node *begin, *process, *end; // N_BLOCKs (end is the body when there are no named blocks)
    Str *name;                   // function name
    bool is_filter;
    bool advanced; // [CmdletBinding()] or [Parameter()]
    Source *src;
    Str *text; // source text inside { ... }
    Node *base_args; // constructor: arguments of : base(...)
};

// A PowerShell class (or enum).
typedef struct Member {
    Str *name;
    Str *type;
    Node *init;
    bool is_static, hidden;
    V static_val;
} Member;
typedef struct Method {
    Str *name;
    Str *ret;
    Block *body;
    bool is_static, is_ctor;
} Method;
struct Class {
    Str *name;
    Str *base_name;
    Class *base;
    Member *props;
    int nprops;
    Method *methods;
    int nmethods;
    bool is_enum;
    Hash *enum_vals; // name -> value, for enums
};

static Source *g_parse_src; // the source being parsed: every node remembers it for error messages

static Node *node(int type, int pos) {
    Node *n = xcalloc(1, sizeof(Node));
    n->type = type;
    n->pos = pos;
    n->src = g_parse_src;
    return n;
}
static void kid(Node *n, Node *k) {
    if (n->nkids == n->capkids) {
        n->capkids = n->capkids * 2 + 4;
        n->kids = xrealloc(n->kids, sizeof(Node *) * n->capkids);
    }
    n->kids[n->nkids++] = k;
}

// --- parser ----------------------------------------------------------------------------------

typedef struct {
    Source *src;
    const char *s;
    int pos, len;
    int no_comma; // > 0 inside method arguments, where a comma separates arguments
    jmp_buf *fail;
    char err[300];
    int err_pos;
    bool incomplete; // the text ended early (the prompt asks for more lines)
} P;

static int ch(P *p, int off) {
    int i = p->pos + off;
    return i < p->len && i >= 0 ? (unsigned char)p->s[i] : 0;
}

static void line_col(Source *src, int pos, int *line, int *col) {
    *line = 1;
    *col = 1;
    for (int i = 0; i < pos && i < src->len; i++) {
        if (src->text[i] == '\n') (*line)++, *col = 1;
        else (*col)++;
    }
}

__attribute__((noreturn)) static void perr(P *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err, sizeof(p->err), fmt, ap);
    va_end(ap);
    p->err_pos = p->pos;
    if (p->pos >= p->len) p->incomplete = true;
    longjmp(*p->fail, 1);
}

// Spaces, tabs, comments and line continuations (a backtick at the end of a line).
static void skip_ws(P *p) {
    for (;;) {
        int c = ch(p, 0);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
            p->pos++;
        } else if (c == '`' && (ch(p, 1) == '\n' || (ch(p, 1) == '\r' && ch(p, 2) == '\n'))) {
            p->pos += ch(p, 1) == '\r' ? 3 : 2;
        } else if (c == '<' && ch(p, 1) == '#') {
            p->pos += 2;
            while (p->pos < p->len && !(ch(p, 0) == '#' && ch(p, 1) == '>')) p->pos++;
            if (p->pos >= p->len) perr(p, "Missing the end of a block comment ('#>').");
            p->pos += 2;
        } else if (c == '#') {
            while (p->pos < p->len && ch(p, 0) != '\n') p->pos++;
        } else {
            break;
        }
    }
}
static void skip_wsnl(P *p) {
    for (;;) {
        skip_ws(p);
        if (ch(p, 0) == '\n') p->pos++;
        else break;
    }
}
// ... and statement separators
static void skip_sep(P *p) {
    for (;;) {
        skip_ws(p);
        if (ch(p, 0) == '\n' || ch(p, 0) == ';') p->pos++;
        else break;
    }
}
static void expect(P *p, char c) {
    if (ch(p, 0) != c) {
        if (!ch(p, 0)) perr(p, "Missing '%c'.", c);
        perr(p, "Missing '%c' (found '%c').", c, ch(p, 0));
    }
    p->pos++;
}
// Case-insensitive keyword at the current position, followed by a non-name character.
static bool at_kw(P *p, const char *kw) {
    int n = strlen(kw);
    if (p->pos + n > p->len || !ieqn(p->s + p->pos, kw, n)) return false;
    int c = ch(p, n);
    return !(isalnum(c) || c == '_' || c == '-');
}
static bool eat_kw(P *p, const char *kw) {
    if (!at_kw(p, kw)) return false;
    p->pos += strlen(kw);
    return true;
}

static Node *parse_statement(P *p);
static Node *parse_statements(P *p, int end);
static Node *parse_expr(P *p);
static Node *parse_pipeline(P *p, Node *first);
static Block *parse_block_body(P *p, int end, bool allow_param);
static Node *parse_unary(P *p);
static Node *parse_chain(P *p, Node *first);
static Node *parse_postfix(P *p);

static Node *const_node(V v, int pos) {
    Node *n = node(N_CONST, pos);
    n->v = v;
    return n;
}

// --- numbers ---

// Parses a number literal at s; returns its length, or 0 if s holds no number.
static int scan_number(const char *s, int len, V *out) {
    int i = 0;
    bool neg = false;
    if (i < len && (s[i] == '-' || s[i] == '+')) neg = s[i] == '-', i++;
    int start = i;
    if (i + 1 < len && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
        i += 2;
        int hs = i;
        uint64_t v = 0;
        while (i < len && isxdigit((unsigned char)s[i])) {
            int c = lower(s[i]);
            v = v * 16 + (c <= '9' ? c - '0' : c - 'a' + 10);
            i++;
        }
        if (i == hs) return 0;
        int64_t r = (int64_t)v;
        if (i < len && lower(s[i]) == 'l') i++;
        else if (v <= 0xFFFFFFFFu && (v & 0x80000000u)) r = (int32_t)(uint32_t)v;
        *out = vint(neg ? -r : r);
        return i;
    }
    if (i + 2 < len && s[i] == '0' && (s[i + 1] == 'b' || s[i + 1] == 'B') && (s[i + 2] == '0' || s[i + 2] == '1')) {
        i += 2;
        int64_t v = 0;
        while (i < len && (s[i] == '0' || s[i] == '1')) v = v * 2 + (s[i++] - '0');
        *out = vint(neg ? -v : v);
        return i;
    }
    bool is_real = false;
    while (i < len && isdigit((unsigned char)s[i])) i++;
    if (i < len && s[i] == '.' && i + 1 < len && isdigit((unsigned char)s[i + 1])) {
        is_real = true;
        i++;
        while (i < len && isdigit((unsigned char)s[i])) i++;
    }
    if (i == start || (i == start + 1 && s[start] == '.')) return 0;
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        int j = i + 1;
        if (j < len && (s[j] == '+' || s[j] == '-')) j++;
        if (j < len && isdigit((unsigned char)s[j])) {
            is_real = true;
            i = j;
            while (i < len && isdigit((unsigned char)s[i])) i++;
        }
    }
    char tmp[64];
    int n = i - start < 63 ? i - start : 63;
    memcpy(tmp, s + start, n);
    tmp[n] = 0;
    bool as_dbl = false;
    double mult = 1;
    if (i < len && (s[i] == 'd' || s[i] == 'D') && !(i + 1 < len && isalnum((unsigned char)s[i + 1]))) as_dbl = true, i++;
    else if (i < len && (s[i] == 'l' || s[i] == 'L') && !(i + 1 < len && isalnum((unsigned char)s[i + 1]))) i++;
    if (i + 1 < len && isalpha((unsigned char)s[i]) && lower(s[i + 1]) == 'b' && !(i + 2 < len && isalnum((unsigned char)s[i + 2]))) {
        int c = lower(s[i]);
        double m = c == 'k' ? 1024.0 : c == 'm' ? 1048576.0 : c == 'g' ? 1073741824.0 : c == 't' ? 1099511627776.0
                 : c == 'p' ? 1125899906842624.0 : 0;
        if (m) mult = m, i += 2;
    }
    if (is_real || as_dbl) {
        double d = strtod(tmp, 0) * mult;
        if (mult != 1 && d == floor(d) && fabs(d) < 9e18) *out = vint((int64_t)(neg ? -d : d));
        else *out = vdbl(neg ? -d : d);
    } else {
        errno = 0;
        unsigned long long u = strtoull(tmp, 0, 10);
        if (errno || u > (unsigned long long)INT64_MAX / (unsigned long long)mult) {
            double d = strtod(tmp, 0) * mult;
            *out = vdbl(neg ? -d : d);
        } else {
            int64_t v = (int64_t)u * (int64_t)mult;
            *out = vint(neg ? -v : v);
        }
    }
    return i;
}

// --- variables ---

static const char *scope_prefixes[] = {"global", "script", "local", "private", "env", "variable", "using", 0};

static Str *scan_var_name(P *p) {
    // after '$'
    int c = ch(p, 0);
    if (c == '{') {
        p->pos++;
        SB b = {0};
        while (p->pos < p->len && ch(p, 0) != '}') {
            if (ch(p, 0) == '`' && ch(p, 1)) p->pos++;
            sb_putc(&b, ch(p, 0));
            p->pos++;
        }
        expect(p, '}');
        return str_new(b.s ? b.s : "", b.len);
    }
    if (c == '$' || c == '?' || c == '^') {
        p->pos++;
        char t[2] = {(char)c, 0};
        return str_c(t);
    }
    int st = p->pos;
    while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
    if (ch(p, 0) == ':' && ch(p, 1) != ':') {
        int n = p->pos - st;
        for (int i = 0; scope_prefixes[i]; i++) {
            if ((int)strlen(scope_prefixes[i]) == n && ieqn(p->s + st, scope_prefixes[i], n)) {
                p->pos++;
                while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
                break;
            }
        }
    }
    return str_new(p->s + st, p->pos - st);
}

static bool var_start(P *p, int off) {
    int c = ch(p, off);
    return isalnum(c) || c == '_' || c == '{' || c == '$' || c == '?' || c == '^';
}

// --- strings ---

static int hexval(int c) { return isdigit(c) ? c - '0' : lower(c) - 'a' + 10; }
static void put_utf8(SB *b, uint32_t cp) {
    if (cp < 0x80) sb_putc(b, cp);
    else if (cp < 0x800) sb_putc(b, 0xC0 | cp >> 6), sb_putc(b, 0x80 | (cp & 63));
    else if (cp < 0x10000) sb_putc(b, 0xE0 | cp >> 12), sb_putc(b, 0x80 | ((cp >> 6) & 63)), sb_putc(b, 0x80 | (cp & 63));
    else
        sb_putc(b, 0xF0 | cp >> 18), sb_putc(b, 0x80 | ((cp >> 12) & 63)), sb_putc(b, 0x80 | ((cp >> 6) & 63)),
            sb_putc(b, 0x80 | (cp & 63));
}
// A backtick escape (p after the backtick).
static void put_escape(P *p, SB *b) {
    int c = ch(p, 0);
    p->pos++;
    switch (c) {
    case '0': sb_putn(b, "\0", 1); break;
    case 'a': sb_putc(b, 7); break;
    case 'b': sb_putc(b, 8); break;
    case 'e': sb_putc(b, 27); break;
    case 'f': sb_putc(b, 12); break;
    case 'n': sb_putc(b, '\n'); break;
    case 'r': sb_putc(b, '\r'); break;
    case 't': sb_putc(b, '\t'); break;
    case 'v': sb_putc(b, 11); break;
    case 'u':
        if (ch(p, 0) == '{') {
            p->pos++;
            uint32_t cp = 0;
            while (isxdigit(ch(p, 0))) cp = cp * 16 + hexval(ch(p, 0)), p->pos++;
            expect(p, '}');
            put_utf8(b, cp);
            break;
        }
        sb_putc(b, 'u');
        break;
    case '\n': break; // continuation
    case 0: break;
    default: sb_putc(b, c);
    }
}

static void flush_part(Node *x, SB *b, int pos) {
    if (b->len) {
        kid(x, const_node(vstr_sb(b), pos));
        b->len = 0;
        b->s[0] = 0;
    }
}
static Node *finish_xstr(Node *x, SB *b, int pos) {
    flush_part(x, b, pos);
    if (x->nkids == 0) return const_node(vstr(""), pos);
    if (x->nkids == 1 && x->kids[0]->type == N_CONST && x->kids[0]->v.t == V_STR) return x->kids[0];
    return x;
}

// "$" inside an expandable string: adds a variable or $( ) part; returns false if
// the $ is just a dollar sign.
static bool string_dollar(P *p, Node *x, SB *b) {
    int pos = p->pos;
    if (ch(p, 1) == '(') {
        flush_part(x, b, pos);
        p->pos += 2;
        Node *e = node(N_SUBEXPR, pos);
        e->a = parse_statements(p, ')');
        expect(p, ')');
        kid(x, e);
        return true;
    }
    if (var_start(p, 1)) {
        flush_part(x, b, pos);
        p->pos++;
        Node *v = node(N_VAR, pos);
        v->name = scan_var_name(p);
        kid(x, v);
        return true;
    }
    return false;
}

// Double-quoted string; p at the opening quote.
static Node *parse_dq_string(P *p) {
    int pos = p->pos;
    p->pos++;
    Node *x = node(N_XSTR, pos);
    SB b = {0};
    sb_grow(&b, 16);
    for (;;) {
        if (p->pos >= p->len) perr(p, "The string is missing the terminator: \".");
        int c = ch(p, 0);
        if (c == '"') {
            if (ch(p, 1) == '"') {
                sb_putc(&b, '"');
                p->pos += 2;
                continue;
            }
            p->pos++;
            break;
        }
        if (c == '`') {
            p->pos++;
            put_escape(p, &b);
            continue;
        }
        if (c == '$' && string_dollar(p, x, &b)) continue;
        sb_putc(&b, c);
        p->pos++;
    }
    return finish_xstr(x, &b, pos);
}

static Node *parse_sq_string(P *p) {
    int pos = p->pos;
    p->pos++;
    SB b = {0};
    for (;;) {
        if (p->pos >= p->len) perr(p, "The string is missing the terminator: '.");
        int c = ch(p, 0);
        if (c == '\'') {
            if (ch(p, 1) == '\'') {
                sb_putc(&b, '\'');
                p->pos += 2;
                continue;
            }
            p->pos++;
            break;
        }
        sb_putc(&b, c);
        p->pos++;
    }
    return const_node(vstr_sb(&b), pos);
}

// @" ... "@ and @' ... '@: p at '@'.
static Node *parse_here_string(P *p) {
    int pos = p->pos;
    int q = ch(p, 1);
    p->pos += 2;
    while (ch(p, 0) == ' ' || ch(p, 0) == '\t' || ch(p, 0) == '\r') p->pos++;
    if (ch(p, 0) != '\n') perr(p, "No characters are allowed after a here-string header but before the end of the line.");
    p->pos++;
    Node *x = node(N_XSTR, pos);
    SB b = {0};
    sb_grow(&b, 16);
    // the closing "@ may also come right at the start (an empty here-string)
    if (ch(p, 0) == q && ch(p, 1) == '@') {
        p->pos += 2;
        return const_node(vstr(""), pos);
    }
    for (;;) {
        if (p->pos >= p->len) perr(p, "The string is missing the terminator: %c@.", q);
        int c = ch(p, 0);
        if (c == '\n' || (c == '\r' && ch(p, 1) == '\n')) {
            int k = c == '\r' ? 2 : 1;
            if (ch(p, k) == q && ch(p, k + 1) == '@') {
                p->pos += k + 2;
                break;
            }
        }
        if (q == '"' && c == '`') {
            p->pos++;
            put_escape(p, &b);
            continue;
        }
        if (q == '"' && c == '$' && string_dollar(p, x, &b)) continue;
        sb_putc(&b, c);
        p->pos++;
    }
    if (q == '\'') return const_node(vstr_sb(&b), pos);
    return finish_xstr(x, &b, pos);
}

// --- types ---

// [type name] with nested generics: p after '['. Returns the name; p after ']'.
static Str *scan_type_name(P *p) {
    int st = p->pos, depth = 0;
    while (p->pos < p->len) {
        int c = ch(p, 0);
        if (c == '[') depth++;
        else if (c == ']') {
            if (!depth) break;
            depth--;
        } else if (c == '\n')
            perr(p, "Missing ] at end of type token.");
        p->pos++;
    }
    int en = p->pos;
    expect(p, ']');
    while (st < en && isspace((unsigned char)p->s[st])) st++;
    while (en > st && isspace((unsigned char)p->s[en - 1])) en--;
    return str_new(p->s + st, en - st);
}

static bool type_like(Str *t) {
    if (!t->len) return false;
    for (int i = 0; i < t->len; i++) {
        int c = t->s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '[' || c == ']' || c == ',' || c == ' ' || c == '`')) return false;
    }
    return isalpha((unsigned char)t->s[0]) || t->s[0] == '_';
}

// --- expressions ---

static Node *parse_block(P *p); // { statements } -> N_BLOCK

static Node *parse_hash_literal(P *p) {
    int pos = p->pos;
    p->pos += 2; // @{
    Node *h = node(N_HASHLIT, pos);
    int save_nc = p->no_comma;
    p->no_comma = 0;
    for (;;) {
        skip_sep(p);
        if (ch(p, 0) == '}') {
            p->pos++;
            break;
        }
        if (p->pos >= p->len) perr(p, "Missing closing '}' in hash literal.");
        Node *key;
        int c = ch(p, 0);
        if (c == '"') key = parse_dq_string(p);
        else if (c == '\'') key = parse_sq_string(p);
        else if (c == '$' || c == '(') key = parse_postfix(p);
        else {
            V nv;
            int n = scan_number(p->s + p->pos, p->len - p->pos, &nv);
            if (n && !(isalpha(ch(p, n)) || ch(p, n) == '_')) {
                key = const_node(nv, p->pos);
                p->pos += n;
            } else {
                int st = p->pos;
                while (p->pos < p->len && !isspace(ch(p, 0)) && ch(p, 0) != '=' && ch(p, 0) != '}' && ch(p, 0) != ';')
                    p->pos++;
                if (p->pos == st) perr(p, "Missing key before '=' in hash literal.");
                key = const_node(vstrn(p->s + st, p->pos - st), st);
            }
        }
        skip_ws(p);
        if (ch(p, 0) != '=') perr(p, "Missing '=' operator after key in hash literal.");
        p->pos++;
        skip_wsnl(p);
        Node *val = parse_statement(p);
        if (!val) perr(p, "Missing statement after '=' in hash literal.");
        kid(h, key);
        kid(h, val);
        skip_ws(p);
        if (ch(p, 0) != '}' && ch(p, 0) != ';' && ch(p, 0) != '\n') perr(p, "The hash literal was incomplete.");
    }
    p->no_comma = save_nc;
    return h;
}

static Node *parse_primary(P *p) {
    skip_ws(p);
    int pos = p->pos;
    int c = ch(p, 0);
    if (c == '$') {
        if (ch(p, 1) == '(') {
            p->pos += 2;
            Node *n = node(N_SUBEXPR, pos);
            int save_nc = p->no_comma;
            p->no_comma = 0;
            n->a = parse_statements(p, ')');
            p->no_comma = save_nc;
            expect(p, ')');
            return n;
        }
        if (!var_start(p, 1)) {
            p->pos++;
            return const_node(vstr("$"), pos);
        }
        p->pos++;
        Node *n = node(N_VAR, pos);
        n->name = scan_var_name(p);
        return n;
    }
    if (c == '@') {
        int d = ch(p, 1);
        if (d == '(') {
            p->pos += 2;
            Node *n = node(N_ARREXPR, pos);
            int save_nc = p->no_comma;
            p->no_comma = 0;
            n->a = parse_statements(p, ')');
            p->no_comma = save_nc;
            expect(p, ')');
            return n;
        }
        if (d == '{') return parse_hash_literal(p);
        if (d == '"' || d == '\'') return parse_here_string(p);
        if (isalpha(d) || d == '_') {
            p->pos++;
            Node *n = node(N_VAR, pos);
            n->name = scan_var_name(p);
            n->flags |= 1;
            return n;
        }
        perr(p, "Unrecognized token in source text.");
    }
    if (c == '(') {
        p->pos++;
        skip_wsnl(p);
        Node *n = node(N_PAREN, pos);
        int save_nc = p->no_comma;
        p->no_comma = 0;
        n->a = parse_statement(p);
        if (!n->a) perr(p, "An expression was expected after '('.");
        p->no_comma = save_nc;
        skip_wsnl(p);
        expect(p, ')');
        return n;
    }
    if (c == '{') {
        p->pos++;
        Node *n = node(N_SBLIT, pos);
        int save_nc = p->no_comma;
        p->no_comma = 0;
        n->sb = parse_block_body(p, '}', true);
        p->no_comma = save_nc;
        expect(p, '}');
        n->sb->text = str_new(p->s + pos + 1, p->pos - pos - 2);
        return n;
    }
    if (c == '"') return parse_dq_string(p);
    if (c == '\'') return parse_sq_string(p);
    if (c == '[') {
        p->pos++;
        Str *t = scan_type_name(p);
        Node *n = node(N_TYPELIT, pos);
        n->name = t;
        return n;
    }
    V nv;
    int n = scan_number(p->s + p->pos, p->len - p->pos, &nv);
    if (n && c != '-' && c != '+') {
        if (isalpha(ch(p, n)) || ch(p, n) == '_')
            perr(p, "Unexpected token '%.*s' in expression or statement.", n + 1, p->s + p->pos);
        p->pos += n;
        return const_node(nv, pos);
    }
    if (!c || c == '\n' || c == ';' || c == ')' || c == '}') perr(p, "You must provide a value expression.");
    if (isalpha(c) || c == '_') {
        int st = p->pos;
        int k = 0;
        while (isalnum(ch(p, k)) || ch(p, k) == '_' || ch(p, k) == '-') k++;
        perr(p, "Unexpected token '%.*s' in expression or statement.", k, p->s + st);
    }
    perr(p, "Unexpected token '%c' in expression or statement.", c);
}

// Method call arguments: p after '('.
static void parse_call_args(P *p, Node *call) {
    p->no_comma++;
    skip_wsnl(p);
    if (ch(p, 0) != ')') {
        for (;;) {
            skip_wsnl(p);
            kid(call, parse_expr(p));
            skip_wsnl(p);
            if (ch(p, 0) == ',') {
                p->pos++;
                continue;
            }
            break;
        }
    }
    p->no_comma--;
    skip_wsnl(p);
    expect(p, ')');
}

static Node *parse_postfix_ops(P *p, Node *e) {
    for (;;) {
        int c = ch(p, 0);
        int pos = p->pos;
        bool qdot = c == '?' && ch(p, 1) == '.';
        if ((c == '.' && ch(p, 1) != '.') || qdot || (c == ':' && ch(p, 1) == ':')) {
            bool stat = c == ':';
            p->pos += (stat || qdot) ? 2 : 1;
            Node *name;
            int d = ch(p, 0);
            if (isalpha(d) || d == '_') {
                int st = p->pos;
                while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
                name = const_node(vstrn(p->s + st, p->pos - st), st);
            } else if (d == '$') {
                p->pos++;
                name = node(N_VAR, p->pos);
                name->name = scan_var_name(p);
            } else if (d == '"') {
                name = parse_dq_string(p);
            } else if (d == '\'') {
                name = parse_sq_string(p);
            } else if (d == '(') {
                p->pos++;
                name = parse_expr(p);
                expect(p, ')');
            } else {
                p->pos = pos;
                return e;
            }
            if (ch(p, 0) == '(') {
                p->pos++;
                Node *call = node(N_INVOKE, pos);
                call->a = e;
                call->b = name;
                call->flags = stat;
                parse_call_args(p, call);
                e = call;
            } else {
                Node *m = node(N_MEMBER, pos);
                m->a = e;
                m->b = name;
                m->flags = stat;
                e = m;
            }
            continue;
        }
        if (c == '[' || (c == '?' && ch(p, 1) == '[')) {
            p->pos += c == '?' ? 2 : 1;
            Node *ix = node(N_INDEX, pos);
            ix->a = e;
            int save = p->no_comma;
            p->no_comma = 0;
            skip_wsnl(p);
            ix->b = parse_expr(p);
            skip_wsnl(p);
            p->no_comma = save;
            expect(p, ']');
            e = ix;
            continue;
        }
        if ((c == '+' && ch(p, 1) == '+') || (c == '-' && ch(p, 1) == '-')) {
            if (e->type == N_VAR || e->type == N_MEMBER || e->type == N_INDEX) {
                p->pos += 2;
                Node *n = node(N_INCDEC, pos);
                n->op = c;
                n->flags = 1;
                n->a = e;
                e = n;
                continue;
            }
        }
        return e;
    }
}

static Node *parse_postfix(P *p) {
    Node *e = parse_primary(p);
    return parse_postfix_ops(p, e);
}

// Does an operand start here (to tell a cast from a type literal)?
static bool operand_start(P *p) {
    int c = ch(p, 0);
    if (c == '$' || c == '(' || c == '@' || c == '"' || c == '\'' || c == '[' || c == '{' || c == '!') return true;
    if (isdigit(c)) return true;
    if (c == '.' && isdigit(ch(p, 1))) return true;
    if ((c == '-' || c == '+') && (isdigit(ch(p, 1)) || ch(p, 1) == '$' || ch(p, 1) == '(')) return true;
    if (c == '-' && (at_kw(p, "-not") || at_kw(p, "-split") || at_kw(p, "-join") || at_kw(p, "-bnot"))) return true;
    return false;
}

static Node *parse_cast_level(P *p) {
    skip_ws(p);
    int pos = p->pos;
    if (ch(p, 0) == '[') {
        int save = p->pos;
        p->pos++;
        Str *t = scan_type_name(p);
        if (type_like(t) && ch(p, 0) != ':' && ch(p, 0) != '.') {
            int after = p->pos;
            skip_ws(p);
            if (operand_start(p)) {
                Node *n = node(N_CAST, pos);
                n->name = t;
                if (ch(p, 0) == '-' || ch(p, 0) == '!' || ch(p, 0) == '+') n->a = parse_unary(p);
                else n->a = parse_cast_level(p);
                return n;
            }
            p->pos = after;
        }
        p->pos = save;
    }
    if (ch(p, 0) == '-' && (at_kw(p, "-split") || at_kw(p, "-join"))) {
        bool split = ieqn(p->s + p->pos, "-split", 6);
        p->pos += split ? 6 : 5;
        skip_ws(p);
        Node *n = node(N_UNARY, pos);
        n->op = split ? 'S' : 'J';
        n->a = parse_cast_level(p);
        return n;
    }
    if ((ch(p, 0) == '-' || ch(p, 0) == '+') && (isdigit(ch(p, 1)) || (ch(p, 1) == '.' && isdigit(ch(p, 2))))) {
        V nv;
        int n = scan_number(p->s + p->pos, p->len - p->pos, &nv);
        if (n) {
            p->pos += n;
            return parse_postfix_ops(p, const_node(nv, pos));
        }
    }
    return parse_postfix(p);
}

static Node *parse_comma(P *p) {
    Node *e = parse_cast_level(p);
    if (p->no_comma) return e;
    skip_ws(p);
    if (ch(p, 0) != ',') return e;
    Node *a = node(N_ARRAY, e->pos);
    kid(a, e);
    while (ch(p, 0) == ',') {
        p->pos++;
        skip_wsnl(p);
        kid(a, parse_cast_level(p));
        skip_ws(p);
    }
    return a;
}

static Node *parse_unary(P *p) {
    skip_ws(p);
    int pos = p->pos;
    int c = ch(p, 0);
    if (c == '!' || at_kw(p, "-not") || at_kw(p, "-bnot")) {
        int op = c == '!' ? '!' : ieqn(p->s + p->pos, "-not", 4) ? '!' : '~';
        p->pos += c == '!' ? 1 : (op == '!' ? 4 : 5);
        skip_wsnl(p);
        Node *n = node(N_UNARY, pos);
        n->op = op;
        n->a = parse_unary(p);
        return n;
    }
    if ((c == '+' || c == '-') && ch(p, 1) == c) {
        p->pos += 2;
        Node *n = node(N_INCDEC, pos);
        n->op = c;
        n->a = parse_unary(p);
        return n;
    }
    if ((c == '-' || c == '+') && !isdigit(ch(p, 1)) && !(ch(p, 1) == '.' && isdigit(ch(p, 2))) && !isalpha(ch(p, 1))) {
        p->pos++;
        skip_ws(p);
        Node *n = node(N_UNARY, pos);
        n->op = c;
        n->a = parse_unary(p);
        return n;
    }
    if (c == ',' && !p->no_comma) {
        p->pos++;
        skip_wsnl(p);
        Node *a = node(N_ARRAY, pos);
        kid(a, parse_unary(p));
        return a;
    }
    return parse_comma(p);
}

static Node *parse_range(P *p) {
    Node *e = parse_unary(p);
    for (;;) {
        skip_ws(p);
        if (ch(p, 0) == '.' && ch(p, 1) == '.') {
            int pos = p->pos;
            p->pos += 2;
            skip_wsnl(p);
            Node *n = node(N_BINARY, pos);
            n->op = 'R';
            n->a = e;
            n->b = parse_unary(p);
            e = n;
        } else {
            return e;
        }
    }
}

static Node *parse_format(P *p) {
    Node *e = parse_range(p);
    for (;;) {
        skip_ws(p);
        if (at_kw(p, "-f")) {
            int pos = p->pos;
            p->pos += 2;
            skip_wsnl(p);
            Node *n = node(N_BINARY, pos);
            n->op = 'F';
            n->a = e;
            n->b = parse_range(p);
            e = n;
        } else {
            return e;
        }
    }
}

static Node *parse_mul(P *p) {
    Node *e = parse_format(p);
    for (;;) {
        skip_ws(p);
        int c = ch(p, 0);
        if ((c == '*' || c == '/' || c == '%') && ch(p, 1) != '=' && !(c == '*' && ch(p, 1) == '>')) {
            int pos = p->pos;
            p->pos++;
            skip_wsnl(p);
            Node *n = node(N_BINARY, pos);
            n->op = c;
            n->a = e;
            n->b = parse_format(p);
            e = n;
        } else {
            return e;
        }
    }
}

static Node *parse_add(P *p) {
    Node *e = parse_mul(p);
    for (;;) {
        skip_ws(p);
        int c = ch(p, 0);
        if ((c == '+' || c == '-') && ch(p, 1) != '=' && ch(p, 1) != c && !(c == '-' && isalpha(ch(p, 1)))) {
            int pos = p->pos;
            p->pos++;
            skip_wsnl(p);
            Node *n = node(N_BINARY, pos);
            n->op = c;
            n->a = e;
            n->b = parse_mul(p);
            e = n;
        } else {
            return e;
        }
    }
}

// Comparison and bitwise operators: the op code (+1000 in the node) is an index
// into cmp_ops, with case flags in the high bits.
enum { OPF_CS = 0x100, OPF_CI = 0x200 };
static const char *cmp_ops[] = {"eq", "ne", "gt", "ge", "lt", "le", "like", "notlike", "match", "notmatch",
                                "contains", "notcontains", "in", "notin", "replace", "split", "join", "is",
                                "isnot", "as", "band", "bor", "bxor", "shl", "shr", 0};
enum {
    OP_EQ, OP_NE, OP_GT, OP_GE, OP_LT, OP_LE, OP_LIKE, OP_NOTLIKE, OP_MATCH, OP_NOTMATCH, OP_CONTAINS,
    OP_NOTCONTAINS, OP_IN, OP_NOTIN, OP_REPLACE, OP_SPLIT, OP_JOIN, OP_IS, OP_ISNOT, OP_AS, OP_BAND, OP_BOR,
    OP_BXOR, OP_SHL, OP_SHR
};

// Reads "-op" in s; returns the op code with case flags (and its length), or -1.
static int match_cmp_op(const char *w, int n, int *len) {
    if (n > 1 && (lower(w[0]) == 'c' || lower(w[0]) == 'i')) {
        for (int i = 0; i < OP_IS; i++) {
            if ((int)strlen(cmp_ops[i]) == n - 1 && ieqn(w + 1, cmp_ops[i], n - 1)) {
                *len = n + 1;
                return i | (lower(w[0]) == 'c' ? OPF_CS : OPF_CI);
            }
        }
    }
    for (int i = 0; cmp_ops[i]; i++) {
        if ((int)strlen(cmp_ops[i]) == n && ieqn(w, cmp_ops[i], n)) {
            *len = n + 1;
            return i;
        }
    }
    return -1;
}
static int scan_cmp_op(P *p, int *len) {
    if (ch(p, 0) != '-') return -1;
    int n = 0;
    while (isalpha(ch(p, 1 + n))) n++;
    if (!n) return -1;
    return match_cmp_op(p->s + p->pos + 1, n, len);
}

static Node *parse_compare(P *p) {
    Node *e = parse_add(p);
    for (;;) {
        skip_ws(p);
        int len, op = scan_cmp_op(p, &len);
        if (op < 0) return e;
        int pos = p->pos;
        p->pos += len;
        skip_wsnl(p);
        Node *n = node(N_BINARY, pos);
        n->op = 1000 + op;
        n->a = e;
        n->b = parse_add(p);
        e = n;
    }
}

// a ?? b (PowerShell 7): b when a is $null
static Node *parse_coalesce(P *p) {
    Node *e = parse_compare(p);
    for (;;) {
        skip_ws(p);
        if (!(ch(p, 0) == '?' && ch(p, 1) == '?' && ch(p, 2) != '=')) return e;
        int pos = p->pos;
        p->pos += 2;
        skip_wsnl(p);
        Node *n = node(N_BINARY, pos);
        n->op = 'Q';
        n->a = e;
        n->b = parse_compare(p);
        e = n;
    }
}

static Node *parse_logical(P *p) {
    Node *e = parse_coalesce(p);
    for (;;) {
        skip_ws(p);
        int op = 0, len = 0;
        if (at_kw(p, "-and")) op = '&', len = 4;
        else if (at_kw(p, "-or")) op = '|', len = 3;
        else if (at_kw(p, "-xor")) op = '^', len = 4;
        if (!op) return e;
        int pos = p->pos;
        p->pos += len;
        skip_wsnl(p);
        Node *n = node(N_BINARY, pos);
        n->op = op;
        n->a = e;
        n->b = parse_coalesce(p);
        e = n;
    }
}

static Node *parse_expr(P *p) {
    skip_ws(p);
    Node *e = parse_logical(p);
    // cond ? a : b (PowerShell 7)
    int save = p->pos;
    skip_ws(p);
    if (ch(p, 0) == '?' && p->pos > 0 && isspace((unsigned char)p->s[p->pos - 1]) && (ch(p, 1) == ' ' || ch(p, 1) == '\t' || ch(p, 1) == '\n')) {
        int pos = p->pos;
        p->pos++;
        skip_wsnl(p);
        Node *n = node(N_BINARY, pos);
        n->op = 'T';
        n->a = e;
        n->b = parse_expr(p);
        skip_wsnl(p);
        if (ch(p, 0) != ':') perr(p, "Missing ':' in the ternary expression.");
        p->pos++;
        skip_wsnl(p);
        n->c = parse_expr(p);
        return n;
    }
    p->pos = save;
    return e;
}

// --- commands ---

static bool is_cmd_end(P *p) {
    int c = ch(p, 0);
    return !c || c == '\n' || c == ';' || c == '|' || c == ')' || c == '}' || (c == '&' && ch(p, 1) == '&');
}
static bool bare_stop(int c) {
    return !c || isspace(c) || c == '|' || c == ';' || c == '(' || c == ')' || c == '{' || c == '}' || c == ',' ||
           c == '&' || c == '>' || c == '<' || c == '"' || c == '\'';
}

// A bareword argument (may hold $variables and backtick escapes).
static Node *parse_bareword(P *p) {
    int pos = p->pos;
    Node *x = node(N_XSTR, pos);
    SB b = {0};
    sb_grow(&b, 16);
    while (!bare_stop(ch(p, 0))) {
        int c = ch(p, 0);
        if (c == '`') {
            p->pos++;
            put_escape(p, &b);
            continue;
        }
        if (c == '$' && (var_start(p, 1) || ch(p, 1) == '(')) {
            string_dollar(p, x, &b);
            continue;
        }
        sb_putc(&b, c);
        p->pos++;
    }
    return finish_xstr(x, &b, pos);
}

static Node *glue_rest(P *p, Node *v, int pos) {
    // "$dir/file" or "'a'b": one string of the parts
    Node *x = node(N_XSTR, pos);
    kid(x, v);
    Node *rest = parse_bareword(p);
    if (rest->type == N_XSTR)
        for (int i = 0; i < rest->nkids; i++) kid(x, rest->kids[i]);
    else
        kid(x, rest);
    return x;
}

static Node *parse_arg_value(P *p) {
    int c = ch(p, 0);
    int pos = p->pos;
    Node *v;
    if (c == '$' && ch(p, 1) != '(' && var_start(p, 1)) {
        v = parse_postfix(p);
        if (!bare_stop(ch(p, 0))) v = glue_rest(p, v, pos);
    } else if (c == '$' && ch(p, 1) == '(') {
        v = parse_postfix(p);
        if (!bare_stop(ch(p, 0))) v = glue_rest(p, v, pos);
    } else if (c == '@' && (ch(p, 1) == '(' || ch(p, 1) == '{' || ch(p, 1) == '"' || ch(p, 1) == '\'')) {
        v = parse_postfix(p);
    } else if (c == '@' && (isalpha(ch(p, 1)) || ch(p, 1) == '_')) {
        v = parse_primary(p); // splat
    } else if (c == '(' || c == '{') {
        v = parse_postfix(p);
    } else if (c == '"' || c == '\'') {
        v = c == '\'' ? parse_sq_string(p) : parse_dq_string(p);
        if (!bare_stop(ch(p, 0))) v = glue_rest(p, v, pos);
    } else {
        V nv;
        int n = scan_number(p->s + p->pos, p->len - p->pos, &nv);
        if (n && bare_stop(ch(p, n))) {
            p->pos += n;
            v = const_node(nv, pos);
        } else {
            v = parse_bareword(p);
            if (p->pos == pos) perr(p, "Unexpected token '%c'.", ch(p, 0));
        }
    }
    return v;
}

static bool at_redirect(P *p) {
    int c = ch(p, 0);
    if (c == '>') return true;
    if ((isdigit(c) || c == '*') && ch(p, 1) == '>') return true;
    return false;
}

static void parse_redirect(P *p, Node *cmd) {
    int stream = 1;
    if (isdigit(ch(p, 0))) stream = ch(p, 0) - '0', p->pos++;
    else if (ch(p, 0) == '*') stream = 0, p->pos++;
    p->pos++; // >
    bool append = false;
    if (ch(p, 0) == '>') append = true, p->pos++;
    if (ch(p, 0) == '&' && isdigit(ch(p, 1))) {
        int to = ch(p, 1) - '0';
        p->pos += 2;
        if ((stream == 2 || stream == 0) && to == 1) cmd->err_mode = 2;
        return;
    }
    skip_ws(p);
    Node *target = parse_arg_value(p);
    bool is_null = target->type == N_VAR && ieq(target->name->s, "null");
    if (stream == 1 || stream == 0) {
        cmd->out_file = is_null ? const_node(vnull, target->pos) : target;
        cmd->out_append = append;
    }
    if (stream == 2 || stream == 0) {
        if (is_null) cmd->err_mode = 1;
        else cmd->err_mode = 3, cmd->err_file = target;
    }
}

static Node *parse_command(P *p) {
    skip_ws(p);
    int pos = p->pos;
    Node *cmd = node(N_COMMAND, pos);
    int c = ch(p, 0);
    if (c == '&' || (c == '.' && (ch(p, 1) == ' ' || ch(p, 1) == '\t' || ch(p, 1) == '$' || ch(p, 1) == '{' ||
                                  ch(p, 1) == '"' || ch(p, 1) == '\''))) {
        cmd->op = c;
        p->pos++;
        skip_ws(p);
        cmd->a = parse_arg_value(p);
    } else if (c == '"' || c == '\'') {
        cmd->a = parse_arg_value(p);
    } else {
        int st = p->pos;
        while (!bare_stop(ch(p, 0))) {
            if (ch(p, 0) == '`') p->pos++;
            p->pos++;
        }
        if (p->pos == st) {
            if (!ch(p, 0)) perr(p, "An empty pipe element is not allowed.");
            perr(p, "Unexpected token '%c' in expression or statement.", ch(p, 0));
        }
        cmd->a = const_node(vstrn(p->s + st, p->pos - st), st);
    }
    for (;;) {
        skip_ws(p);
        if (is_cmd_end(p)) break;
        if (ch(p, 0) == '&') perr(p, "The ampersand (&) character is not allowed. Background jobs are not supported.");
        if (at_redirect(p)) {
            parse_redirect(p, cmd);
            continue;
        }
        if (ch(p, 0) == '<') perr(p, "The '<' operator is reserved for future use.");
        int apos = p->pos;
        if (ch(p, 0) == '-' && (isalpha(ch(p, 1)) || ch(p, 1) == '_' || ch(p, 1) == '?')) {
            int st = ++p->pos;
            while (isalnum(ch(p, 0)) || ch(p, 0) == '_' || ch(p, 0) == '-' || ch(p, 0) == '?') p->pos++;
            Node *arg = node(N_ARG, apos);
            arg->flags = ARG_PARAM;
            arg->name = str_new(p->s + st, p->pos - st);
            if (ch(p, 0) == ':') {
                p->pos++;
                skip_ws(p);
                arg->flags |= ARG_HASVAL;
                arg->a = parse_arg_value(p);
            } else if (!bare_stop(ch(p, 0))) {
                // like -foo=bar or -o.txt for a native program: one word
                p->pos = apos;
                arg->flags = ARG_VALUE;
                arg->a = parse_bareword(p);
            }
            kid(cmd, arg);
            continue;
        }
        Node *arg = node(N_ARG, apos);
        Node *v = parse_arg_value(p);
        if (v->type == N_VAR && (v->flags & 1)) arg->flags = ARG_SPLAT;
        skip_ws(p);
        if (ch(p, 0) == ',') {
            Node *arr = node(N_ARRAY, apos);
            kid(arr, v);
            while (ch(p, 0) == ',') {
                p->pos++;
                skip_wsnl(p);
                kid(arr, parse_arg_value(p));
                skip_ws(p);
            }
            v = arr;
        }
        arg->a = v;
        kid(cmd, arg);
    }
    return cmd;
}

static bool expr_start(P *p) {
    int c = ch(p, 0);
    if (c == '$' || c == '@' || c == '(' || c == '"' || c == '\'' || c == '[' || c == '!' || c == ',' || c == '{')
        return true;
    if (isdigit(c)) {
        V nv;
        int n = scan_number(p->s + p->pos, p->len - p->pos, &nv);
        return n > 0 && (bare_stop(ch(p, n)) || ch(p, n) == '.' || strchr("+-*/%=", ch(p, n)));
    }
    if (c == '.' && isdigit(ch(p, 1))) return true;
    if (c == '-' || c == '+') return true;
    return false;
}

static Node *parse_pipeline(P *p, Node *first) {
    Node *pl = node(N_PIPELINE, first ? first->pos : p->pos);
    if (first) {
        kid(pl, first);
    } else {
        skip_ws(p);
        if (expr_start(p)) kid(pl, parse_expr(p));
        else kid(pl, parse_command(p));
    }
    for (;;) {
        skip_ws(p);
        Node *last = pl->kids[pl->nkids - 1];
        if (at_redirect(p)) {
            if (last->type != N_COMMAND) {
                // "text" > file: wrap the expression as a command element
                Node *w = node(N_COMMAND, last->pos);
                w->op = 'E';
                w->a = last;
                pl->kids[pl->nkids - 1] = w;
                last = w;
            }
            parse_redirect(p, last);
            continue;
        }
        if (ch(p, 0) == '|' && ch(p, 1) != '|') {
            p->pos++;
            skip_wsnl(p);
            kid(pl, parse_command(p));
            continue;
        }
        break;
    }
    if (pl->nkids == 1 && pl->kids[0]->type != N_COMMAND) return pl->kids[0];
    return pl;
}

static Node *parse_chain(P *p, Node *first) {
    Node *e = parse_pipeline(p, first);
    for (;;) {
        skip_ws(p);
        if ((ch(p, 0) == '&' && ch(p, 1) == '&') || (ch(p, 0) == '|' && ch(p, 1) == '|')) {
            int pos = p->pos;
            int op = ch(p, 0);
            p->pos += 2;
            skip_wsnl(p);
            Node *n = node(N_CHAIN, pos);
            n->op = op;
            n->a = e;
            n->b = parse_pipeline(p, 0);
            e = n;
        } else {
            return e;
        }
    }
}

// --- statements ---

static Node *parse_block(P *p) {
    skip_wsnl(p);
    if (ch(p, 0) != '{') perr(p, "Missing statement block.");
    p->pos++;
    int save_nc = p->no_comma;
    p->no_comma = 0;
    Node *b = parse_statements(p, '}');
    p->no_comma = save_nc;
    expect(p, '}');
    return b;
}

static Node *parse_paren_pipeline(P *p) {
    skip_ws(p);
    expect(p, '(');
    skip_wsnl(p);
    Node *e = parse_statement(p);
    if (!e) perr(p, "Missing condition.");
    skip_wsnl(p);
    expect(p, ')');
    return e;
}

static int assign_op(P *p, int *len) {
    int c = ch(p, 0);
    if (c == '=' && ch(p, 1) != '=') {
        *len = 1;
        return '=';
    }
    if ((c == '+' || c == '-' || c == '*' || c == '/' || c == '%') && ch(p, 1) == '=') {
        *len = 2;
        return c;
    }
    if (c == '?' && ch(p, 1) == '?' && ch(p, 2) == '=') {
        *len = 3;
        return '?';
    }
    return 0;
}

static bool is_lvalue(Node *e) {
    if (e->type == N_VAR || e->type == N_MEMBER || e->type == N_INDEX) return true;
    if (e->type == N_CAST && e->a && e->a->type == N_VAR) return true;
    if (e->type == N_ARRAY) {
        for (int i = 0; i < e->nkids; i++)
            if (!is_lvalue(e->kids[i])) return false;
        return true;
    }
    return false;
}

// Arguments of [Parameter(...)]: p after '('.
static void parse_attribute_args(P *p, Param *prm) {
    for (;;) {
        skip_wsnl(p);
        if (ch(p, 0) == ')') {
            p->pos++;
            return;
        }
        if (!ch(p, 0)) perr(p, "Missing ')' in attribute.");
        int st = p->pos;
        while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
        Str *name = str_new(p->s + st, p->pos - st);
        skip_ws(p);
        Node *val = 0;
        if (!name->len) {
            p->no_comma++;
            val = parse_expr(p);
            p->no_comma--;
        } else if (ch(p, 0) == '=') {
            p->pos++;
            p->no_comma++;
            val = parse_expr(p);
            p->no_comma--;
        }
        if (prm && name->len) {
            bool on = !val || (val->type == N_VAR && ieq(val->name->s, "true")) ||
                      (val->type == N_CONST && val->v.t == V_INT && val->v.i);
            if (ieq(name->s, "Mandatory")) prm->mandatory = on;
            else if (ieq(name->s, "ValueFromPipeline")) prm->from_pipe = on;
            else if (ieq(name->s, "ValueFromPipelineByPropertyName")) prm->from_pipe_prop = on;
            else if (ieq(name->s, "Position") && val && val->type == N_CONST) prm->position = (int)val->v.i;
        }
        skip_wsnl(p);
        if (ch(p, 0) == ',') p->pos++;
    }
}

static void skip_balanced(P *p) {
    // p after '(': skips to after the matching ')'
    int depth = 1;
    while (p->pos < p->len && depth) {
        int c = ch(p, 0);
        if (c == '\'') {
            parse_sq_string(p);
            continue;
        }
        if (c == '"') {
            parse_dq_string(p);
            continue;
        }
        if (c == '(') depth++;
        else if (c == ')') depth--;
        p->pos++;
    }
}

// [attribute(...)] and [type] before a parameter.
static void parse_param_attrs(P *p, Param *prm, bool *advanced) {
    for (;;) {
        skip_wsnl(p);
        if (ch(p, 0) != '[') return;
        int save = p->pos;
        p->pos++;
        int st = p->pos;
        while (isalnum(ch(p, 0)) || ch(p, 0) == '_' || ch(p, 0) == '.') p->pos++;
        Str *name = str_new(p->s + st, p->pos - st);
        if (ch(p, 0) == '(') {
            p->pos++;
            if (ieq(name->s, "Parameter") || ieq(name->s, "CmdletBinding")) {
                if (advanced) *advanced = true;
                parse_attribute_args(p, ieq(name->s, "Parameter") ? prm : 0);
            } else if (prm && (ieq(name->s, "ValidateSet") || ieq(name->s, "ValidateRange") || ieq(name->s, "Alias"))) {
                Node *list = node(N_ARRAY, p->pos);
                p->no_comma++;
                for (;;) {
                    skip_wsnl(p);
                    if (ch(p, 0) == ')') {
                        p->pos++;
                        break;
                    }
                    if (!ch(p, 0)) perr(p, "Missing ')' in attribute.");
                    kid(list, parse_expr(p));
                    skip_wsnl(p);
                    if (ch(p, 0) == ',') p->pos++;
                }
                p->no_comma--;
                if (ieq(name->s, "ValidateSet")) prm->validate_set = list;
                else if (ieq(name->s, "ValidateRange")) prm->validate_range = list;
                else {
                    for (int i = 0; i < list->nkids; i++) {
                        if (list->kids[i]->type != N_CONST) continue;
                        prm->aliases = xrealloc(prm->aliases, sizeof(Str *) * (prm->naliases + 1));
                        prm->aliases[prm->naliases++] = to_str(list->kids[i]->v);
                    }
                }
            } else {
                skip_balanced(p);
            }
            skip_ws(p);
            expect(p, ']');
            continue;
        }
        // a type
        p->pos = save + 1;
        Str *t = scan_type_name(p);
        if (prm) {
            if (ieq(t->s, "switch") || ieq(t->s, "System.Management.Automation.SwitchParameter")) prm->is_switch = true;
            else prm->type = t;
        }
    }
}

static void parse_param_list(P *p, Block *b, int end) {
    // p after '(' of param( or function f(
    b->has_params = true;
    int position = 0;
    for (;;) {
        skip_wsnl(p);
        if (ch(p, 0) == end) {
            p->pos++;
            return;
        }
        Param prm = {0};
        prm.position = -1;
        parse_param_attrs(p, &prm, &b->advanced);
        skip_wsnl(p);
        if (ch(p, 0) == end) {
            p->pos++;
            return;
        }
        if (ch(p, 0) != '$') perr(p, "Missing ')' in function parameter list.");
        p->pos++;
        prm.name = scan_var_name(p);
        skip_ws(p);
        if (ch(p, 0) == '=') {
            p->pos++;
            p->no_comma++;
            skip_wsnl(p);
            prm.def = parse_statement(p);
            p->no_comma--;
        }
        if (prm.position < 0 && !prm.is_switch) prm.position = 1000 + position++;
        b->params = xrealloc(b->params, sizeof(Param) * (b->nparams + 1));
        b->params[b->nparams++] = prm;
        skip_wsnl(p);
        if (ch(p, 0) == ',') p->pos++;
    }
}

// The body of a script block or script: [CmdletBinding()] param(...) and
// statements or named begin/process/end blocks.
static Block *parse_block_body(P *p, int end, bool allow_param) {
    Block *b = xcalloc(1, sizeof(Block));
    b->src = p->src;
    skip_sep(p);
    if (allow_param) {
        int save = p->pos;
        while (ch(p, 0) == '[') {
            int s2 = p->pos;
            p->pos++;
            while (isalnum(ch(p, 0)) || ch(p, 0) == '.') p->pos++;
            bool attr = ch(p, 0) == '(';
            p->pos = s2;
            if (!attr) break;
            parse_param_attrs(p, 0, &b->advanced);
            skip_sep(p);
        }
        if (at_kw(p, "param")) {
            int s3 = p->pos;
            p->pos += 5;
            skip_wsnl(p);
            if (ch(p, 0) == '(') {
                p->pos++;
                parse_param_list(p, b, ')');
            } else {
                p->pos = s3;
            }
        } else if (p->pos != save) {
            p->pos = save;
            b->advanced = false;
        }
    }
    skip_sep(p);
    if (at_kw(p, "begin") || at_kw(p, "process") || at_kw(p, "end") || at_kw(p, "dynamicparam")) {
        int s2 = p->pos;
        while (isalpha(ch(p, 0))) p->pos++;
        skip_wsnl(p);
        if (ch(p, 0) == '{') {
            p->pos = s2;
            for (;;) {
                skip_sep(p);
                if (ch(p, 0) == end || !ch(p, 0)) break;
                Node **slot = 0;
                if (eat_kw(p, "begin")) slot = &b->begin;
                else if (eat_kw(p, "process")) slot = &b->process;
                else if (eat_kw(p, "end")) slot = &b->end;
                else if (eat_kw(p, "dynamicparam")) slot = 0;
                else perr(p, "Unexpected token: a script block with named blocks holds only begin, process and end.");
                Node *blk = parse_block(p);
                if (slot) *slot = blk;
            }
            if (end && !ch(p, 0)) perr(p, "Missing closing '}'.");
            return b;
        }
        p->pos = s2;
    }
    b->end = parse_statements(p, end);
    return b;
}

static Node *parse_function(P *p, bool filter) {
    int pos = p->pos;
    skip_ws(p);
    int st = p->pos;
    while (!bare_stop(ch(p, 0))) p->pos++;
    if (p->pos == st) perr(p, "Missing name after function keyword.");
    Node *n = node(N_FUNCDEF, pos);
    n->name = str_new(p->s + st, p->pos - st);
    skip_wsnl(p);
    Block *pre = 0;
    if (ch(p, 0) == '(') {
        p->pos++;
        pre = xcalloc(1, sizeof(Block));
        parse_param_list(p, pre, ')');
        skip_wsnl(p);
    }
    if (ch(p, 0) != '{') perr(p, "Missing function body in function declaration.");
    int bs = p->pos;
    p->pos++;
    Block *b = parse_block_body(p, '}', true);
    expect(p, '}');
    b->text = str_new(p->s + bs + 1, p->pos - bs - 2);
    if (pre) {
        b->params = pre->params;
        b->nparams = pre->nparams;
        b->has_params = true;
    }
    b->name = n->name;
    b->is_filter = filter;
    if (filter && !b->process) {
        b->process = b->end;
        b->end = 0;
    }
    n->sb = b;
    return n;
}

static Node *parse_switch(P *p) {
    int pos = p->pos;
    Node *n = node(N_SWITCH, pos);
    for (;;) {
        skip_ws(p);
        if (at_kw(p, "-regex")) n->flags |= SW_REGEX, p->pos += 6;
        else if (at_kw(p, "-wildcard")) n->flags |= SW_WILDCARD, p->pos += 9;
        else if (at_kw(p, "-exact")) n->flags |= SW_EXACT, p->pos += 6;
        else if (at_kw(p, "-casesensitive")) n->flags |= SW_CS, p->pos += 14;
        else if (at_kw(p, "-file")) {
            n->flags |= SW_FILE;
            p->pos += 5;
            skip_ws(p);
            n->a = parse_arg_value(p);
        } else break;
    }
    skip_ws(p);
    if (!(n->flags & SW_FILE)) n->a = parse_paren_pipeline(p);
    skip_wsnl(p);
    expect(p, '{');
    for (;;) {
        skip_sep(p);
        if (ch(p, 0) == '}') {
            p->pos++;
            break;
        }
        if (!ch(p, 0)) perr(p, "Missing closing '}' in switch statement.");
        Node *pat;
        if (at_kw(p, "default")) {
            p->pos += 7;
            n->d = parse_block(p);
            continue;
        }
        int c = ch(p, 0);
        if (c == '{') pat = parse_primary(p);
        else if (c == '$' || c == '(' || c == '"' || c == '\'' || c == '@' || c == '[' || c == '-') {
            V nv;
            int k = c == '-' ? scan_number(p->s + p->pos, p->len - p->pos, &nv) : 0;
            if (k) {
                pat = const_node(nv, p->pos);
                p->pos += k;
            } else {
                pat = parse_postfix(p);
            }
        } else {
            V nv;
            int k = scan_number(p->s + p->pos, p->len - p->pos, &nv);
            if (k && (isspace(ch(p, k)) || ch(p, k) == '{')) {
                pat = const_node(nv, p->pos);
                p->pos += k;
            } else {
                int st = p->pos;
                while (ch(p, 0) && !isspace(ch(p, 0)) && ch(p, 0) != '{') p->pos++;
                pat = const_node(vstrn(p->s + st, p->pos - st), st);
            }
        }
        kid(n, pat);
        kid(n, parse_block(p));
    }
    return n;
}

static Node *parse_try(P *p) {
    int pos = p->pos;
    Node *n = node(N_TRY, pos);
    n->a = parse_block(p);
    for (;;) {
        int save = p->pos;
        skip_wsnl(p);
        if (eat_kw(p, "catch")) {
            skip_ws(p);
            Node *types = 0;
            while (ch(p, 0) == '[') {
                p->pos++;
                Str *t = scan_type_name(p);
                if (!types) types = node(N_ARRAY, p->pos);
                kid(types, const_node((V){.t = V_STR, .s = t}, p->pos));
                skip_ws(p);
                if (ch(p, 0) == ',') {
                    p->pos++;
                    skip_wsnl(p);
                }
            }
            kid(n, types ? types : const_node(vnull, p->pos));
            kid(n, parse_block(p));
            continue;
        }
        if (eat_kw(p, "finally")) {
            n->d = parse_block(p);
            break;
        }
        p->pos = save;
        break;
    }
    if (!n->nkids && !n->d) perr(p, "The Try statement is missing its Catch or Finally block.");
    return n;
}

static Block *parse_method_body(P *p, Block *params) {
    skip_wsnl(p);
    if (ch(p, 0) != '{') perr(p, "Missing function body in method declaration.");
    int bs = p->pos;
    p->pos++;
    Block *body = parse_block_body(p, '}', false);
    expect(p, '}');
    body->text = str_new(p->s + bs + 1, p->pos - bs - 2);
    body->params = params->params;
    body->nparams = params->nparams;
    body->has_params = true;
    return body;
}

static Node *parse_class(P *p) {
    int pos = p->pos;
    skip_ws(p);
    int st = p->pos;
    while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
    if (st == p->pos) perr(p, "Missing name after class keyword.");
    Class *c = xcalloc(1, sizeof(Class));
    c->name = str_new(p->s + st, p->pos - st);
    skip_wsnl(p);
    if (ch(p, 0) == ':') {
        p->pos++;
        skip_ws(p);
        int b = p->pos;
        while (isalnum(ch(p, 0)) || ch(p, 0) == '_' || ch(p, 0) == '.') p->pos++;
        c->base_name = str_new(p->s + b, p->pos - b);
        skip_ws(p);
        while (ch(p, 0) == ',') { // interfaces are ignored
            p->pos++;
            skip_ws(p);
            while (isalnum(ch(p, 0)) || ch(p, 0) == '_' || ch(p, 0) == '.') p->pos++;
            skip_ws(p);
        }
    }
    skip_wsnl(p);
    expect(p, '{');
    for (;;) {
        skip_sep(p);
        if (ch(p, 0) == '}') {
            p->pos++;
            break;
        }
        if (!ch(p, 0)) perr(p, "Missing closing '}' in class definition.");
        bool is_static = false, hidden = false;
        Str *type = 0;
        for (;;) {
            skip_wsnl(p);
            if (eat_kw(p, "static")) is_static = true;
            else if (eat_kw(p, "hidden")) hidden = true;
            else if (ch(p, 0) == '[') {
                p->pos++;
                Str *t = scan_type_name(p);
                if (!strchr(t->s, '(')) type = t; // attributes like [ValidateNotNull()] are skipped
            } else break;
        }
        skip_ws(p);
        if (ch(p, 0) == '$') {
            p->pos++;
            Member m = {0};
            m.name = scan_var_name(p);
            m.type = type;
            m.is_static = is_static;
            m.hidden = hidden;
            skip_ws(p);
            if (ch(p, 0) == '=') {
                p->pos++;
                skip_wsnl(p);
                m.init = parse_statement(p);
            }
            c->props = xrealloc(c->props, sizeof(Member) * (c->nprops + 1));
            c->props[c->nprops++] = m;
            continue;
        }
        int ns = p->pos;
        while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
        if (ns == p->pos) perr(p, "Unexpected token in class definition.");
        Method m = {0};
        m.name = str_new(p->s + ns, p->pos - ns);
        m.ret = type;
        m.is_static = is_static;
        m.is_ctor = ieq(m.name->s, c->name->s);
        skip_ws(p);
        expect(p, '(');
        Block params = {0};
        parse_param_list(p, &params, ')');
        skip_wsnl(p);
        Node *base_args = 0;
        if (ch(p, 0) == ':') { // : base(args)
            p->pos++;
            skip_ws(p);
            eat_kw(p, "base");
            skip_ws(p);
            if (ch(p, 0) == '(') {
                base_args = node(N_INVOKE, p->pos);
                p->pos++;
                parse_call_args(p, base_args);
            }
        }
        m.body = parse_method_body(p, &params);
        m.body->base_args = base_args;
        m.body->name = m.name;
        c->methods = xrealloc(c->methods, sizeof(Method) * (c->nmethods + 1));
        c->methods[c->nmethods++] = m;
    }
    Node *n = node(N_CLASSDEF, pos);
    n->cls = c;
    return n;
}

static Node *parse_enum(P *p) {
    int pos = p->pos;
    skip_ws(p);
    int st = p->pos;
    while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
    Node *n = node(N_ENUMDEF, pos);
    n->name = str_new(p->s + st, p->pos - st);
    skip_wsnl(p);
    if (ch(p, 0) == ':') {
        p->pos++;
        skip_ws(p);
        while (isalnum(ch(p, 0)) || ch(p, 0) == '.') p->pos++;
        skip_wsnl(p);
    }
    expect(p, '{');
    for (;;) {
        skip_sep(p);
        if (ch(p, 0) == '}') {
            p->pos++;
            break;
        }
        if (!ch(p, 0)) perr(p, "Missing closing '}' in enum definition.");
        int ns = p->pos;
        while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
        if (ns == p->pos) perr(p, "Unexpected token in enum definition.");
        kid(n, const_node(vstrn(p->s + ns, p->pos - ns), ns));
        skip_ws(p);
        if (ch(p, 0) == '=') {
            p->pos++;
            skip_ws(p);
            kid(n, parse_expr(p));
        } else {
            kid(n, 0);
        }
    }
    return n;
}

static Node *parse_statement(P *p) {
    skip_ws(p);
    // attributes before a class or enum ([Flags()] enum E { ... }) are accepted and ignored
    if (ch(p, 0) == '[') {
        int save = p->pos;
        while (ch(p, 0) == '[') {
            int depth = 0;
            while (p->pos < p->len) {
                char c = ch(p, 0);
                p->pos++;
                if (c == '[') depth++;
                else if (c == ']' && --depth == 0) break;
                else if (c == '\n') break;
            }
            skip_wsnl(p);
        }
        if (!(at_kw(p, "enum") || at_kw(p, "class"))) p->pos = save;
    }
    int pos = p->pos;
    Str *label = 0;
    if (ch(p, 0) == ':' && isalpha(ch(p, 1))) {
        p->pos++;
        int st = p->pos;
        while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
        label = str_new(p->s + st, p->pos - st);
        skip_wsnl(p);
        pos = p->pos;
    }
    Node *n = 0;
    if (eat_kw(p, "if")) {
        n = node(N_IF, pos);
        kid(n, parse_paren_pipeline(p));
        kid(n, parse_block(p));
        for (;;) {
            int save = p->pos;
            skip_wsnl(p);
            if (eat_kw(p, "elseif")) {
                kid(n, parse_paren_pipeline(p));
                kid(n, parse_block(p));
            } else if (eat_kw(p, "else")) {
                skip_wsnl(p);
                n->d = parse_block(p);
                break;
            } else {
                p->pos = save;
                break;
            }
        }
    } else if (eat_kw(p, "while")) {
        n = node(N_WHILE, pos);
        n->a = parse_paren_pipeline(p);
        n->b = parse_block(p);
    } else if (eat_kw(p, "do")) {
        n = node(N_DO, pos);
        n->b = parse_block(p);
        skip_wsnl(p);
        if (eat_kw(p, "until")) n->flags = 1;
        else if (!eat_kw(p, "while")) perr(p, "Missing while or until keyword in do loop.");
        n->a = parse_paren_pipeline(p);
    } else if (eat_kw(p, "for")) {
        n = node(N_FOR, pos);
        skip_ws(p);
        expect(p, '(');
        skip_wsnl(p);
        if (ch(p, 0) != ';') n->a = parse_statement(p);
        skip_wsnl(p);
        if (ch(p, 0) == ';') p->pos++;
        skip_wsnl(p);
        if (ch(p, 0) != ';' && ch(p, 0) != ')') n->b = parse_statement(p);
        skip_wsnl(p);
        if (ch(p, 0) == ';') p->pos++;
        skip_wsnl(p);
        if (ch(p, 0) != ')') n->c = parse_statement(p);
        skip_wsnl(p);
        expect(p, ')');
        n->d = parse_block(p);
    } else if (at_kw(p, "foreach") && ({
                   int k = 7;
                   while (ch(p, k) == ' ' || ch(p, k) == '\t') k++;
                   ch(p, k) == '(';
               })) {
        p->pos += 7;
        skip_ws(p);
        n = node(N_FOREACH, pos);
        p->pos++;
        skip_wsnl(p);
        while (ch(p, 0) == '[') { // [string]$x
            p->pos++;
            scan_type_name(p);
            skip_ws(p);
        }
        if (ch(p, 0) != '$') perr(p, "Missing variable name after foreach.");
        p->pos++;
        n->name = scan_var_name(p);
        skip_wsnl(p);
        if (!eat_kw(p, "in")) perr(p, "Missing 'in' after variable in foreach loop.");
        skip_wsnl(p);
        n->a = parse_chain(p, 0);
        skip_wsnl(p);
        expect(p, ')');
        n->b = parse_block(p);
    } else if (eat_kw(p, "switch")) {
        n = parse_switch(p);
    } else if (eat_kw(p, "function") || eat_kw(p, "workflow")) {
        n = parse_function(p, false);
    } else if (eat_kw(p, "filter")) {
        n = parse_function(p, true);
    } else if (eat_kw(p, "try")) {
        n = parse_try(p);
    } else if (eat_kw(p, "trap")) {
        skip_ws(p);
        if (ch(p, 0) == '[') {
            p->pos++;
            scan_type_name(p);
        }
        parse_block(p); // trap handlers are not supported: errors go on to the caller
        n = node(N_NOP, pos);
    } else if (eat_kw(p, "throw")) {
        n = node(N_THROW, pos);
        skip_ws(p);
        if (!is_cmd_end(p)) n->a = parse_chain(p, 0);
    } else if (eat_kw(p, "return")) {
        n = node(N_RETURN, pos);
        skip_ws(p);
        if (!is_cmd_end(p)) n->a = parse_statement(p);
    } else if (eat_kw(p, "exit")) {
        n = node(N_EXIT, pos);
        skip_ws(p);
        if (!is_cmd_end(p)) n->a = parse_expr(p);
    } else if (at_kw(p, "break") || at_kw(p, "continue")) {
        bool brk = at_kw(p, "break");
        p->pos += brk ? 5 : 8;
        n = node(brk ? N_BREAK : N_CONTINUE, pos);
        skip_ws(p);
        if (isalpha(ch(p, 0))) {
            int st = p->pos;
            while (isalnum(ch(p, 0)) || ch(p, 0) == '_') p->pos++;
            n->name = str_new(p->s + st, p->pos - st);
        }
    } else if (eat_kw(p, "class")) {
        n = parse_class(p);
    } else if (eat_kw(p, "enum")) {
        n = parse_enum(p);
    } else {
        skip_ws(p);
        if (expr_start(p)) {
            Node *e = parse_expr(p);
            skip_ws(p);
            int len, op = assign_op(p, &len);
            if (op && is_lvalue(e)) {
                p->pos += len;
                skip_wsnl(p);
                n = node(N_ASSIGN, pos);
                n->op = op;
                n->a = e;
                n->b = parse_statement(p);
                if (!n->b) perr(p, "You must provide a value expression following the '=' operator.");
            } else {
                n = parse_chain(p, e);
            }
        } else {
            n = parse_chain(p, 0);
        }
    }
    if (label && n) n->label = label;
    return n;
}

static Node *parse_statements(P *p, int end) {
    Node *b = node(N_BLOCK, p->pos);
    for (;;) {
        skip_sep(p);
        if (p->pos >= p->len) {
            if (end) perr(p, "Missing closing '%c' in statement block or type definition.", end);
            break;
        }
        if (ch(p, 0) == end) break;
        if (ch(p, 0) == ')' || ch(p, 0) == '}') perr(p, "Unexpected token '%c' in expression or statement.", ch(p, 0));
        Node *s = parse_statement(p);
        if (s) kid(b, s);
        skip_ws(p);
        int c = ch(p, 0);
        if (c && c != '\n' && c != ';' && c != end)
            perr(p, "Unexpected token '%.*s' in expression or statement.", (int)strcspn(p->s + p->pos, " \n;"),
                 p->s + p->pos);
    }
    return b;
}

// Parses a whole script. Returns its block, or 0 with the error in *p.
static Block *parse_script(P *p, Source *src) {
    jmp_buf jb;
    memset(p, 0, sizeof(*p));
    p->src = src;
    p->s = src->text;
    p->len = src->len;
    p->fail = &jb;
    g_parse_src = src;
    if (setjmp(jb)) {
        p->fail = 0;
        return 0;
    }
    Block *b = parse_block_body(p, 0, true);
    p->fail = 0;
    b->text = str_new(src->text, src->len);
    return b;
}

// --- conversions -----------------------------------------------------------------------------

static V invoke_tostring(V v); // a class's ToString() override, if any (null if none)
static Str *g_ofs_str(void);   // $OFS

static void fmt_double(char *buf, size_t n, double d) {
    if (isnan(d)) {
        snprintf(buf, n, "NaN");
        return;
    }
    if (isinf(d)) {
        snprintf(buf, n, d > 0 ? "Infinity" : "-Infinity");
        return;
    }
    if (d == 0) {
        snprintf(buf, n, "0");
        return;
    }
    snprintf(buf, n, "%.15g", d);
    // .NET writes exponents as E+20 / E-05
    char *e = strchr(buf, 'e');
    if (e) *e = 'E';
}

static const char *date_names_day[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *date_names_month[] = {"January", "February", "March",     "April",   "May",      "June",
                                         "July",    "August",   "September", "October", "November", "December"};

typedef struct {
    int year, month, day, hour, min, sec, ms, wday, yday;
} DT;
// Calendar fields of a [datetime] (seconds since 1970, no time zone).
static DT dt_split(double t) {
    DT r;
    double fl = floor(t);
    r.ms = (int)((t - fl) * 1000 + 0.5);
    if (r.ms >= 1000) r.ms = 999;
    int64_t s = (int64_t)fl;
    int64_t days = s >= 0 ? s / 86400 : (s - 86399) / 86400;
    int64_t rem = s - days * 86400;
    r.hour = rem / 3600;
    r.min = rem % 3600 / 60;
    r.sec = rem % 60;
    r.wday = (int)(((days % 7) + 11) % 7); // 1970-01-01 was a Thursday
    // civil from days (Howard Hinnant)
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    r.day = doy - (153 * mp + 2) / 5 + 1;
    r.month = mp < 10 ? mp + 3 : mp - 9;
    r.year = y + (r.month <= 2);
    static const int cum[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    bool leap = (r.year % 4 == 0 && r.year % 100) || r.year % 400 == 0;
    r.yday = cum[r.month - 1] + r.day + (leap && r.month > 2);
    return r;
}
static double dt_make(int y, int m, int d, int hh, int mm, double ss) {
    // days from civil
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return days * 86400.0 + hh * 3600 + mm * 60 + ss;
}
static int days_in_month(int y, int m) {
    static const int dm[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0)) return 29;
    return dm[(m - 1 + 1200) % 12];
}
static double now_local(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec;
    struct tm tmv;
    double off = 0;
    if (localtime_r(&t, &tmv)) {
        // seconds east of UTC, worked out without tm_gmtoff
        struct tm g;
        gmtime_r(&t, &g);
        off = dt_make(tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec) -
              dt_make(g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec);
    }
    return ts.tv_sec + off + ts.tv_nsec / 1e9;
}

static void date_format(SB *b, double t, const char *fmt);

static Str *type_name_of(V v);

static Str *to_str(V v) {
    char buf[64];
    switch (v.t) {
    case V_NULL:
    case V_VOID: return str_c("");
    case V_BOOL: return str_c(v.b ? "True" : "False");
    case V_INT: snprintf(buf, sizeof buf, "%lld", (long long)v.i); return str_c(buf);
    case V_DBL: fmt_double(buf, sizeof buf, v.d); return str_c(buf);
    case V_STR: return v.s;
    case V_ARR: {
        SB b = {0};
        Str *ofs = g_ofs_str();
        for (int i = 0; i < v.a->n; i++) {
            if (i) sb_putn(&b, ofs->s, ofs->len);
            Str *s = to_str(v.a->v[i]);
            sb_putn(&b, s->s, s->len);
        }
        return str_new(b.s ? b.s : "", b.len);
    }
    case V_HASH:
        return str_c(v.h->ordered ? "System.Collections.Specialized.OrderedDictionary" : "System.Collections.Hashtable");
    case V_OBJ: {
        Obj *o = v.o;
        if (o->tostr) return o->tostr;
        if (o->cls) {
            V r = invoke_tostring(v);
            if (r.t == V_STR) return r.s;
            return o->type;
        }
        if (is_pscustom(o)) {
            SB b = {0};
            sb_puts(&b, "@{");
            for (int i = 0; i < o->props->n; i++) {
                if (i) sb_puts(&b, "; ");
                Str *k = to_str(o->props->k[i]);
                sb_putn(&b, k->s, k->len);
                sb_putc(&b, '=');
                Str *s = to_str(o->props->v[i]);
                sb_putn(&b, s->s, s->len);
            }
            sb_putc(&b, '}');
            return str_new(b.s, b.len);
        }
        return o->type;
    }
    case V_SB: return v.sb->text ? v.sb->text : str_c("");
    case V_TYPE: return type_name_of(v);
    case V_DATE: {
        SB b = {0};
        date_format(&b, v.d, "MM/dd/yyyy HH:mm:ss");
        return str_new(b.s, b.len);
    }
    case V_REF: return str_c("System.Management.Automation.PSReference");
    }
    return str_c("");
}
static const char *cstr(V v) { return to_str(v)->s; }

static bool to_bool(V v) {
    switch (v.t) {
    case V_NULL:
    case V_VOID: return false;
    case V_BOOL: return v.b;
    case V_INT: return v.i != 0;
    case V_DBL: return v.d != 0;
    case V_STR: return v.s->len > 0;
    case V_ARR:
        if (v.a->n == 0) return false;
        if (v.a->n == 1) return to_bool(v.a->v[0]);
        return true;
    case V_REF: return to_bool(v.r->v);
    default: return true;
    }
}

// Parses text as a number the way PowerShell converts strings: spaces around
// it are fine, "" is 0, hex and multipliers (1kb) work.
static bool parse_num(const char *s, int len, V *out) {
    while (len && isspace((unsigned char)*s)) s++, len--;
    while (len && isspace((unsigned char)s[len - 1])) len--;
    if (!len) {
        *out = vint(0);
        return true;
    }
    int n = scan_number(s, len, out);
    if (n == len) return true;
    // also .5 and 1,000-free forms like "1." handled by strtod
    char tmp[128];
    if (len < (int)sizeof(tmp)) {
        memcpy(tmp, s, len);
        tmp[len] = 0;
        char *end;
        double d = strtod(tmp, &end);
        if (end == tmp + len && end != tmp) {
            *out = vdbl(d);
            return true;
        }
        if (ieq(tmp, "Infinity")) {
            *out = vdbl(INFINITY);
            return true;
        }
        if (ieq(tmp, "-Infinity")) {
            *out = vdbl(-INFINITY);
            return true;
        }
        if (ieq(tmp, "NaN")) {
            *out = vdbl(NAN);
            return true;
        }
    }
    return false;
}

// Number value of v; false if it has none.
static bool to_num(V v, V *out) {
    switch (v.t) {
    case V_NULL:
    case V_VOID: *out = vint(0); return true;
    case V_BOOL: *out = vint(v.b); return true;
    case V_INT:
    case V_DBL: *out = v; return true;
    case V_STR: return parse_num(v.s->s, v.s->len, out);
    case V_DATE: *out = vdbl(v.d); return true;
    case V_ARR:
        if (v.a->n == 1) return to_num(v.a->v[0], out);
        if (v.a->n == 0) {
            *out = vint(0);
            return true;
        }
        return false;
    case V_OBJ:
        if (v.o->cls && v.o->cls->is_enum) { // enum value
            V x;
            if (obj_get(v.o, "value__", &x)) {
                *out = x;
                return true;
            }
        }
        return false;
    case V_REF: return to_num(v.r->v, out);
    default: return false;
    }
}
static double to_dbl(V v) {
    V n;
    if (!to_num(v, &n)) return NAN;
    return n.t == V_INT ? (double)n.i : n.d;
}
// Round half to even, like [int] casts.
static double round_even(double d) {
    double r = floor(d);
    double diff = d - r;
    if (diff > 0.5) r += 1;
    else if (diff == 0.5 && fmod(r, 2) != 0) r += 1;
    return r;
}
static int64_t to_int(V v) {
    V n;
    if (!to_num(v, &n)) return 0;
    if (n.t == V_INT) return n.i;
    if (isnan(n.d)) return 0;
    return (int64_t)round_even(n.d);
}

static uint32_t key_hash(V k) {
    switch (k.t) {
    case V_STR: return hash_text(k.s->s, k.s->len, true);
    case V_INT: return (uint32_t)(k.i ^ (k.i >> 32)) * 2654435761u;
    case V_DBL:
        if (k.d == floor(k.d) && fabs(k.d) < 9e18) {
            int64_t i = (int64_t)k.d;
            return (uint32_t)(i ^ (i >> 32)) * 2654435761u;
        }
        return (uint32_t)(k.d * 1000003);
    case V_BOOL: return k.b;
    case V_NULL: return 0;
    default: return (uint32_t)((uintptr_t)k.o >> 4);
    }
}
// Hashtable key equality: like .NET Equals, but strings without case.
static bool key_eq(V a, V b) {
    if (a.t == V_STR && b.t == V_STR) return a.s->len == b.s->len && ieq(a.s->s, b.s->s);
    if (is_num(a) && is_num(b)) return to_dbl(a) == to_dbl(b);
    if (a.t != b.t) return false;
    switch (a.t) {
    case V_NULL: return true;
    case V_BOOL: return a.b == b.b;
    case V_DATE: return a.d == b.d;
    default: return a.o == b.o;
    }
}

static bool to_date(V v, double *out);

// -eq: the right side is converted to the left side's type.
static bool ps_eq(V a, V b, bool cs) {
    if (a.t == V_REF) a = a.r->v;
    if (b.t == V_VOID) b = vnull;
    switch (a.t) {
    case V_NULL:
    case V_VOID: return is_nullish(b);
    case V_BOOL: return !is_nullish(b) && a.b == to_bool(b);
    case V_INT:
    case V_DBL: {
        if (is_nullish(b)) return false;
        V n;
        if (b.t == V_STR || b.t == V_BOOL || is_num(b)) {
            if (!to_num(b, &n)) return false;
            if (a.t == V_INT && n.t == V_INT) return a.i == n.i;
            return to_dbl(a) == to_dbl(n);
        }
        if (b.t == V_OBJ && to_num(b, &n)) return to_dbl(a) == to_dbl(n);
        return false;
    }
    case V_STR: {
        if (is_nullish(b)) return false;
        Str *s = to_str(b);
        if (s->len != a.s->len) return false;
        return cs ? !strcmp(a.s->s, s->s) : ieq(a.s->s, s->s);
    }
    case V_DATE: {
        double d;
        return to_date(b, &d) && d == a.d;
    }
    case V_TYPE: return b.t == V_TYPE && ieq(to_str(a)->s, to_str(b)->s);
    case V_OBJ:
        if (a.o->cls && a.o->cls->is_enum) {
            V x;
            obj_get(a.o, "value__", &x);
            if (b.t == V_STR) return ieq(a.o->tostr->s, b.s->s);
            return ps_eq(x, b, cs);
        }
        return b.t == V_OBJ && a.o == b.o;
    default: return a.t == b.t && a.o == b.o;
    }
}

// Ordering for -lt/-gt and Sort-Object; *ok is false when the values cannot be compared.
static int ps_cmp(V a, V b, bool cs, bool *ok) {
    if (ok) *ok = true;
    if (a.t == V_REF) a = a.r->v;
    if (is_nullish(a) && is_nullish(b)) return 0;
    if (is_nullish(a)) return -1;
    if (is_nullish(b)) return 1;
    if (is_num(a) || a.t == V_BOOL) {
        V n;
        if (to_num(b, &n)) {
            if (a.t == V_INT && n.t == V_INT) return a.i < n.i ? -1 : a.i > n.i;
            double x = to_dbl(a), y = to_dbl(n);
            return x < y ? -1 : x > y;
        }
        if (ok) *ok = b.t == V_STR;
    }
    if (a.t == V_DATE) {
        double d;
        if (to_date(b, &d)) return a.d < d ? -1 : a.d > d;
    }
    if (a.t == V_OBJ && a.o->cls && a.o->cls->is_enum) {
        V x;
        obj_get(a.o, "value__", &x);
        return ps_cmp(x, b, cs, ok);
    }
    Str *x = to_str(a), *y = to_str(b);
    if (cs) {
        // culture order puts lower case first: compare without case, then lower before upper
        int r = icmp(x->s, y->s);
        if (r) return r < 0 ? -1 : 1;
        r = -strcmp(x->s, y->s);
        return r < 0 ? -1 : r > 0;
    }
    int r = icmp(x->s, y->s);
    return r < 0 ? -1 : r > 0;
}

// --- regular expressions (.NET syntax, backtracking) ---------------------------------------

enum { R_CHAR, R_ANY, R_CLASS, R_BOL, R_EOL, R_WORDB, R_NWORDB, R_GROUP, R_ALT, R_REPEAT, R_BACKREF, R_LOOK,
       R_STRSTART, R_STREND, R_STRENDNL };

typedef struct RNode RNode;
struct RNode {
    int type;
    RNode *next;
    int c;
    uint8_t set[32];
    RNode *body;
    RNode **alts;
    int nalts;
    int min, max;
    bool greedy;
    int group;
    bool neg, behind;
    int blen; // lookbehind: fixed length of the body, or -1
};

typedef struct Regex {
    RNode *prog;
    int ngroups;     // capture groups, not counting group 0
    char **names;    // names[i]: name of group i, or 0
    bool icase, multiline, singleline, ignore_ws;
    char *src;
    bool src_icase;
} Regex;

typedef struct {
    Regex *re;
    const char *s;
    int len;
    int *caps; // 2 * (ngroups + 1)
    long steps;
    const char *err;
} RCtx;

typedef struct {
    const char *p;
    Regex *re;
    int unnamed_seen, named_next;
    const char *err;
} RParse;

static void set_add(uint8_t *set, int c) { set[c >> 3] |= 1 << (c & 7); }
static bool set_has(const uint8_t *set, int c) { return set[c >> 3] & (1 << (c & 7)); }
static bool is_word(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

static RNode *rnode(int type) {
    RNode *n = xcalloc(1, sizeof(RNode));
    n->type = type;
    n->min = n->max = 1;
    n->greedy = true;
    n->blen = -1;
    return n;
}

static void add_class_escape(uint8_t *set, int e) {
    for (int c = 0; c < 256; c++) {
        bool in = false;
        switch (lower(e)) {
        case 'd': in = isdigit(c); break;
        case 'w': in = is_word(c); break;
        case 's': in = c == ' ' || (c >= 9 && c <= 13); break;
        }
        if (e >= 'A' && e <= 'Z') in = !in;
        if (in) set_add(set, c);
    }
}

// The character a simple escape stands for, or -1.
static int simple_escape(RParse *rp) {
    int e = (unsigned char)*rp->p++;
    switch (e) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    case 'a': return 7;
    case 'e': return 27;
    case '0': return 0;
    case 'x': {
        int v = 0;
        for (int i = 0; i < 2 && isxdigit((unsigned char)*rp->p); i++) v = v * 16 + hexval(*rp->p++);
        return v;
    }
    case 'u': {
        int v = 0;
        for (int i = 0; i < 4 && isxdigit((unsigned char)*rp->p); i++) v = v * 16 + hexval(*rp->p++);
        return v & 0xFF;
    }
    default: return e;
    }
}

static RNode *re_parse_alt(RParse *rp);

static RNode *re_parse_class(RParse *rp) {
    // p after '['
    RNode *n = rnode(R_CLASS);
    if (*rp->p == '^') n->neg = true, rp->p++;
    bool first = true;
    while (*rp->p && (*rp->p != ']' || first)) {
        first = false;
        int c;
        if (*rp->p == '\\') {
            rp->p++;
            int e = *rp->p;
            if (strchr("dwsDWS", e) && e) {
                rp->p++;
                add_class_escape(n->set, e);
                continue;
            }
            c = simple_escape(rp);
        } else if (*rp->p == '[' && rp->p[1] == ':') { // [:alpha:] (POSIX, rare)
            const char *e = strstr(rp->p, ":]");
            if (e) {
                rp->p = e + 2;
                continue;
            }
            c = *rp->p++;
        } else {
            c = (unsigned char)*rp->p++;
        }
        if (*rp->p == '-' && rp->p[1] && rp->p[1] != ']') {
            rp->p++;
            int hi;
            if (*rp->p == '\\') {
                rp->p++;
                hi = simple_escape(rp);
            } else {
                hi = (unsigned char)*rp->p++;
            }
            for (int x = c; x <= hi && x < 256; x++) set_add(n->set, x);
        } else if (*rp->p == '-' && rp->p[1] == '[') { // subtraction [a-z-[aeiou]]
            rp->p += 2;
            RNode *sub = re_parse_class(rp);
            set_add(n->set, c);
            for (int x = 0; x < 256; x++)
                if (set_has(sub->set, x) != sub->neg) n->set[x >> 3] &= ~(1 << (x & 7));
            continue;
        } else {
            set_add(n->set, c);
        }
    }
    if (*rp->p != ']') {
        rp->err = "Unterminated [] set.";
        return n;
    }
    rp->p++;
    if (rp->re->icase) {
        for (int x = 'a'; x <= 'z'; x++) {
            if (set_has(n->set, x) || set_has(n->set, x - 32)) set_add(n->set, x), set_add(n->set, x - 32);
        }
    }
    return n;
}

static int fixed_len(RNode *n) {
    int total = 0;
    for (; n; n = n->next) {
        switch (n->type) {
        case R_CHAR:
        case R_ANY:
        case R_CLASS: total++; break;
        case R_GROUP: {
            int k = fixed_len(n->body);
            if (k < 0) return -1;
            total += k;
            break;
        }
        case R_REPEAT: {
            if (n->min != n->max) return -1;
            int k = fixed_len(n->body);
            if (k < 0) return -1;
            total += k * n->min;
            break;
        }
        case R_ALT: {
            int k = -2;
            for (int i = 0; i < n->nalts; i++) {
                int m = fixed_len(n->alts[i]);
                if (m < 0 || (k != -2 && m != k)) return -1;
                k = m;
            }
            total += k < 0 ? 0 : k;
            break;
        }
        case R_BACKREF: return -1;
        default: break;
        }
    }
    return total;
}

static RNode *re_parse_atom(RParse *rp) {
    int c = (unsigned char)*rp->p;
    if (rp->re->ignore_ws) {
        while (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '#') {
            if (c == '#') {
                while (*rp->p && *rp->p != '\n') rp->p++;
            } else {
                rp->p++;
            }
            c = (unsigned char)*rp->p;
        }
        if (!c || c == '|' || c == ')') return 0;
    }
    if (c == '(') {
        rp->p++;
        RNode *g = rnode(R_GROUP);
        g->group = -1;
        if (*rp->p == '?') {
            rp->p++;
            if (*rp->p == ':') {
                rp->p++;
            } else if (*rp->p == '=' || *rp->p == '!') {
                g->type = R_LOOK;
                g->neg = *rp->p == '!';
                rp->p++;
            } else if (*rp->p == '<' && (rp->p[1] == '=' || rp->p[1] == '!')) {
                g->type = R_LOOK;
                g->behind = true;
                g->neg = rp->p[1] == '!';
                rp->p += 2;
            } else if (*rp->p == '<' || *rp->p == '\'' || (*rp->p == 'P' && rp->p[1] == '<')) {
                if (*rp->p == 'P') rp->p++;
                char close = *rp->p == '<' ? '>' : '\'';
                rp->p++;
                const char *st = rp->p;
                while (*rp->p && *rp->p != close) rp->p++;
                char *name = xstrndup(st, rp->p - st);
                if (*rp->p) rp->p++;
                g->group = rp->named_next++;
                rp->re->names[g->group] = name;
            } else if (*rp->p == '#') { // comment
                while (*rp->p && *rp->p != ')') rp->p++;
                if (*rp->p) rp->p++;
                return rnode(R_GROUP); // empty
            } else if (*rp->p == '>') { // atomic group: treated as a plain group
                rp->p++;
            } else {
                // inline options (?imnsx-imnsx) or (?i:...)
                bool on = true;
                while (*rp->p && *rp->p != ')' && *rp->p != ':') {
                    int o = *rp->p++;
                    if (o == '-') on = false;
                    else if (o == 'i') rp->re->icase = on;
                    else if (o == 'm') rp->re->multiline = on;
                    else if (o == 's') rp->re->singleline = on;
                    else if (o == 'x') rp->re->ignore_ws = on;
                }
                if (*rp->p == ')') {
                    rp->p++;
                    return rnode(R_GROUP); // options only
                }
                if (*rp->p) rp->p++;
            }
        } else {
            g->group = ++rp->unnamed_seen;
        }
        g->body = re_parse_alt(rp);
        if (*rp->p != ')') {
            rp->err = "Not enough )'s.";
            return g;
        }
        rp->p++;
        if (g->type == R_LOOK && g->behind) {
            g->blen = fixed_len(g->body);
        }
        return g;
    }
    rp->p++;
    switch (c) {
    case '.': {
        RNode *n = rnode(R_ANY);
        return n;
    }
    case '[': return re_parse_class(rp);
    case '^': return rnode(R_BOL);
    case '$': return rnode(R_EOL);
    case '\\': {
        int e = (unsigned char)*rp->p;
        if (!e) {
            rp->err = "Illegal \\ at end of pattern.";
            return rnode(R_GROUP);
        }
        if (strchr("dwsDWS", e)) {
            rp->p++;
            RNode *n = rnode(R_CLASS);
            add_class_escape(n->set, e);
            return n;
        }
        if (e == 'b') return rp->p++, rnode(R_WORDB);
        if (e == 'B') return rp->p++, rnode(R_NWORDB);
        if (e == 'A' || e == 'G') return rp->p++, rnode(R_STRSTART);
        if (e == 'z') return rp->p++, rnode(R_STREND);
        if (e == 'Z') return rp->p++, rnode(R_STRENDNL);
        if (e >= '1' && e <= '9') {
            RNode *n = rnode(R_BACKREF);
            int v = 0;
            while (isdigit((unsigned char)*rp->p)) v = v * 10 + (*rp->p++ - '0');
            n->group = v;
            return n;
        }
        if (e == 'k' && (rp->p[1] == '<' || rp->p[1] == '\'')) {
            rp->p += 2;
            const char *st = rp->p;
            while (*rp->p && *rp->p != '>' && *rp->p != '\'') rp->p++;
            RNode *n = rnode(R_BACKREF);
            n->group = -1;
            for (int i = 1; i <= rp->re->ngroups; i++)
                if (rp->re->names[i] && (int)strlen(rp->re->names[i]) == rp->p - st &&
                    !strncmp(rp->re->names[i], st, rp->p - st))
                    n->group = i;
            if (*rp->p) rp->p++;
            return n;
        }
        if (e == 'p' || e == 'P') { // \p{L} etc.: letters / digits approximations
            rp->p++;
            RNode *n = rnode(R_CLASS);
            const char *st = rp->p;
            if (*rp->p == '{') {
                while (*rp->p && *rp->p != '}') rp->p++;
                if (*rp->p) rp->p++;
            }
            bool letter = st[1] == 'L', digit = st[1] == 'N';
            for (int x = 0; x < 256; x++) {
                bool in = letter ? (isalpha(x) || x >= 0x80) : digit ? isdigit(x) : (ispunct(x) != 0);
                if (e == 'P') in = !in;
                if (in) set_add(n->set, x);
            }
            return n;
        }
        RNode *n = rnode(R_CHAR);
        n->c = simple_escape(rp);
        return n;
    }
    default: {
        RNode *n = rnode(R_CHAR);
        n->c = c;
        return n;
    }
    }
}

static RNode *re_parse_seq(RParse *rp) {
    RNode *head = 0, *tail = 0;
    while (*rp->p && *rp->p != '|' && *rp->p != ')' && !rp->err) {
        RNode *a = re_parse_atom(rp);
        if (!a) continue;
        // quantifier
        for (;;) {
            if (rp->re->ignore_ws)
                while (*rp->p == ' ' || *rp->p == '\t' || *rp->p == '\n') rp->p++;
            int q = *rp->p;
            int mn, mx;
            if (q == '*') mn = 0, mx = INT_MAX, rp->p++;
            else if (q == '+') mn = 1, mx = INT_MAX, rp->p++;
            else if (q == '?') mn = 0, mx = 1, rp->p++;
            else if (q == '{' && isdigit((unsigned char)rp->p[1])) {
                const char *save = rp->p;
                rp->p++;
                mn = 0;
                while (isdigit((unsigned char)*rp->p)) mn = mn * 10 + (*rp->p++ - '0');
                mx = mn;
                if (*rp->p == ',') {
                    rp->p++;
                    if (isdigit((unsigned char)*rp->p)) {
                        mx = 0;
                        while (isdigit((unsigned char)*rp->p)) mx = mx * 10 + (*rp->p++ - '0');
                    } else {
                        mx = INT_MAX;
                    }
                }
                if (*rp->p != '}') {
                    rp->p = save;
                    break;
                }
                rp->p++;
            } else break;
            RNode *r = rnode(R_REPEAT);
            r->body = a;
            r->min = mn;
            r->max = mx;
            if (*rp->p == '?') r->greedy = false, rp->p++;
            else if (*rp->p == '+') rp->p++;
            a = r;
        }
        if (!head) head = tail = a;
        else tail->next = a, tail = a;
    }
    return head;
}

static RNode *re_parse_alt(RParse *rp) {
    RNode *first = re_parse_seq(rp);
    if (*rp->p != '|') return first;
    RNode *alt = rnode(R_ALT);
    alt->alts = xmalloc(sizeof(RNode *) * 2);
    alt->alts[alt->nalts++] = first;
    int cap = 2;
    while (*rp->p == '|') {
        rp->p++;
        if (alt->nalts == cap) alt->alts = xrealloc(alt->alts, sizeof(RNode *) * (cap *= 2));
        alt->alts[alt->nalts++] = re_parse_seq(rp);
    }
    return alt;
}

// Counts capture groups so named groups can be numbered after the unnamed ones (as .NET does).
static void re_count_groups(const char *p, int *unnamed, int *named) {
    *unnamed = *named = 0;
    bool in_class = false;
    for (; *p; p++) {
        if (*p == '\\') {
            if (p[1]) p++;
            continue;
        }
        if (in_class) {
            if (*p == ']') in_class = false;
            continue;
        }
        if (*p == '[') {
            in_class = true;
            if (p[1] == ']') p++;
            continue;
        }
        if (*p != '(') continue;
        if (p[1] != '?') (*unnamed)++;
        else if ((p[2] == '<' && p[3] != '=' && p[3] != '!') || p[2] == '\'' || (p[2] == 'P' && p[3] == '<')) (*named)++;
    }
}

static Regex *re_compile(const char *pat, bool icase, const char **err) {
    Regex *re = xcalloc(1, sizeof(Regex));
    re->icase = icase;
    re->src = xstrdup(pat);
    re->src_icase = icase;
    int un, nm;
    re_count_groups(pat, &un, &nm);
    re->ngroups = un + nm;
    re->names = xcalloc(re->ngroups + 2, sizeof(char *));
    RParse rp = {.p = pat, .re = re, .unnamed_seen = 0, .named_next = un + 1};
    re->prog = re_parse_alt(&rp);
    if (!rp.err && *rp.p == ')') rp.err = "Too many )'s.";
    if (rp.err) {
        *err = rp.err;
        return 0;
    }
    // icase character nodes compare in lower case
    return re;
}

typedef struct RCont RCont;
struct RCont {
    int (*fn)(RCtx *, RCont *, int);
    RNode *node;
    int count, start;
    RCont *next;
};

static int re_m(RCtx *x, RNode *n, int i, RCont *k);

static int cont(RCtx *x, RCont *k, int i) {
    if (!k) return i;
    return k->fn(x, k, i);
}

static bool char_eq(RCtx *x, int a, int b) {
    if (a == b) return true;
    return x->re->icase && lower(a) == lower(b);
}

static bool single_match(RCtx *x, RNode *n, int i) {
    if (i >= x->len) return false;
    int c = (unsigned char)x->s[i];
    switch (n->type) {
    case R_CHAR: return char_eq(x, c, n->c);
    case R_ANY: return x->re->singleline || c != '\n';
    case R_CLASS: return set_has(n->set, c) != n->neg;
    }
    return false;
}

static int k_group(RCtx *x, RCont *k, int i) {
    int g = k->node->group;
    int os = x->caps[2 * g], oe = x->caps[2 * g + 1];
    x->caps[2 * g] = k->start;
    x->caps[2 * g + 1] = i;
    int r = re_m(x, k->node->next, i, k->next);
    if (r < 0) x->caps[2 * g] = os, x->caps[2 * g + 1] = oe;
    return r;
}
static int k_next(RCtx *x, RCont *k, int i) { return re_m(x, k->node->next, i, k->next); }
static int rep(RCtx *x, RNode *n, int i, int count, RCont *k, int last);
static int k_rep(RCtx *x, RCont *k, int i) { return rep(x, k->node, i, k->count, k->next, k->start); }
static int k_done(RCtx *x, RCont *k, int i) {
    (void)x, (void)k;
    return i;
}
static int k_behind(RCtx *x, RCont *k, int i) { return i == k->start ? i : -1; }

static int rep(RCtx *x, RNode *n, int i, int count, RCont *k, int last) {
    if (++x->steps > 5000000) {
        x->err = "The regular expression took too long.";
        return -1;
    }
    RCont c = {k_rep, n, count + 1, i, k};
    if (count < n->min) return re_m(x, n->body, i, &c);
    if (n->greedy) {
        if (count < n->max && i != last) {
            int r = re_m(x, n->body, i, &c);
            if (r >= 0) return r;
        }
        return re_m(x, n->next, i, k);
    }
    int r = re_m(x, n->next, i, k);
    if (r >= 0) return r;
    if (count < n->max && i != last) return re_m(x, n->body, i, &c);
    return -1;
}

static int re_m(RCtx *x, RNode *n, int i, RCont *k) {
    while (n) {
        if (x->err) return -1;
        switch (n->type) {
        case R_CHAR:
        case R_ANY:
        case R_CLASS:
            if (!single_match(x, n, i)) return -1;
            i++;
            n = n->next;
            continue;
        case R_BOL:
            if (!(i == 0 || (x->re->multiline && x->s[i - 1] == '\n'))) return -1;
            n = n->next;
            continue;
        case R_EOL:
            if (!(i == x->len || (i == x->len - 1 && x->s[i] == '\n') || (x->re->multiline && x->s[i] == '\n')))
                return -1;
            n = n->next;
            continue;
        case R_STRSTART:
            if (i) return -1;
            n = n->next;
            continue;
        case R_STREND:
            if (i != x->len) return -1;
            n = n->next;
            continue;
        case R_STRENDNL:
            if (!(i == x->len || (i == x->len - 1 && x->s[i] == '\n'))) return -1;
            n = n->next;
            continue;
        case R_WORDB:
        case R_NWORDB: {
            bool a = i > 0 && is_word((unsigned char)x->s[i - 1]);
            bool b = i < x->len && is_word((unsigned char)x->s[i]);
            if ((a != b) != (n->type == R_WORDB)) return -1;
            n = n->next;
            continue;
        }
        case R_BACKREF: {
            int g = n->group;
            if (g < 0 || g > x->re->ngroups || x->caps[2 * g] < 0) return -1;
            int len = x->caps[2 * g + 1] - x->caps[2 * g];
            if (i + len > x->len) return -1;
            for (int j = 0; j < len; j++)
                if (!char_eq(x, (unsigned char)x->s[i + j], (unsigned char)x->s[x->caps[2 * g] + j])) return -1;
            i += len;
            n = n->next;
            continue;
        }
        case R_GROUP: {
            if (n->group < 0) {
                if (!n->body) {
                    n = n->next;
                    continue;
                }
                RCont c = {k_next, n, 0, i, k};
                return re_m(x, n->body, i, &c);
            }
            RCont c = {k_group, n, 0, i, k};
            return re_m(x, n->body, i, &c);
        }
        case R_ALT:
            for (int a = 0; a < n->nalts; a++) {
                RCont c = {k_next, n, 0, i, k};
                int r = re_m(x, n->alts[a], i, &c);
                if (r >= 0) return r;
                if (x->err) return -1;
            }
            return -1;
        case R_LOOK: {
            int r;
            if (n->behind) {
                if (n->blen >= 0) {
                    RCont c = {k_behind, n, 0, i, 0};
                    r = i - n->blen >= 0 ? re_m(x, n->body, i - n->blen, &c) : -1;
                } else {
                    r = -1;
                    for (int st = i; st >= 0 && r < 0; st--) {
                        RCont c = {k_behind, n, 0, i, 0};
                        r = re_m(x, n->body, st, &c);
                    }
                }
            } else {
                RCont c = {k_done, n, 0, i, 0};
                r = re_m(x, n->body, i, &c);
            }
            if ((r >= 0) == n->neg) return -1;
            n = n->next;
            continue;
        }
        case R_REPEAT: {
            RNode *b = n->body;
            if (b && !b->next && (b->type == R_CHAR || b->type == R_ANY || b->type == R_CLASS)) {
                // a single character repeated: count matches, then back off
                int mx = n->max, cnt = 0;
                while (cnt < mx && single_match(x, b, i + cnt)) cnt++;
                if (cnt < n->min) return -1;
                if (n->greedy) {
                    for (int j = cnt; j >= n->min; j--) {
                        if (++x->steps > 5000000) {
                            x->err = "The regular expression took too long.";
                            return -1;
                        }
                        int r = re_m(x, n->next, i + j, k);
                        if (r >= 0) return r;
                        if (x->err) return -1;
                    }
                } else {
                    for (int j = n->min; j <= cnt; j++) {
                        int r = re_m(x, n->next, i + j, k);
                        if (r >= 0) return r;
                        if (x->err) return -1;
                    }
                }
                return -1;
            }
            return rep(x, n, i, 0, k, -1);
        }
        }
        return -1;
    }
    return cont(x, k, i);
}

// Finds the first match at or after start. caps gets 2*(ngroups+1) ints.
static bool re_search(Regex *re, const char *s, int len, int start, int *caps, const char **err) {
    RCtx x = {re, s, len, caps, 0, 0};
    for (int st = start; st <= len; st++) {
        for (int g = 0; g <= re->ngroups; g++) caps[2 * g] = caps[2 * g + 1] = -1;
        int e = re_m(&x, re->prog, st, 0);
        if (x.err) {
            if (err) *err = x.err;
            return false;
        }
        if (e >= 0) {
            caps[0] = st;
            caps[1] = e;
            return true;
        }
    }
    return false;
}

#define RE_CACHE 64
static Regex *re_cache[RE_CACHE];
static int re_cache_next;

static void throw_msg(const char *type, const char *fmt, ...);

// Compiles (or reuses) a pattern; throws on a bad pattern.
static Regex *regex_get(const char *pat, bool icase) {
    for (int i = 0; i < RE_CACHE; i++)
        if (re_cache[i] && re_cache[i]->src_icase == icase && !strcmp(re_cache[i]->src, pat)) return re_cache[i];
    const char *err = 0;
    Regex *re = re_compile(pat, icase, &err);
    if (!re) throw_msg("System.ArgumentException", "Invalid regular expression pattern: %s %s", pat, err);
    re_cache[re_cache_next] = re;
    re_cache_next = (re_cache_next + 1) % RE_CACHE;
    return re;
}

// --- wildcards (-like) ---

static bool wild_match(const char *p, const char *s, bool cs) {
    while (*p) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return true;
            for (const char *t = s; ; t++) {
                if (wild_match(p, t, cs)) return true;
                if (!*t) return false;
            }
        }
        if (!*s) return false;
        if (*p == '?') {
            p++, s++;
            continue;
        }
        if (*p == '[') {
            const char *q = p + 1;
            bool found = false;
            int c = cs ? (unsigned char)*s : lower((unsigned char)*s);
            while (*q && *q != ']') {
                int lo = cs ? (unsigned char)*q : lower((unsigned char)*q);
                int hi = lo;
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    hi = cs ? (unsigned char)q[2] : lower((unsigned char)q[2]);
                    q += 2;
                }
                if (c >= lo && c <= hi) found = true;
                q++;
            }
            if (!*q) { // no closing ]: a literal [
                if (*s != '[') return false;
                p++, s++;
                continue;
            }
            if (!found) return false;
            p = q + 1;
            s++;
            continue;
        }
        if (*p == '`' && p[1]) p++;
        if (cs ? *p != *s : lower((unsigned char)*p) != lower((unsigned char)*s)) return false;
        p++, s++;
    }
    return !*s;
}
static bool has_wildcard(const char *s) { return strpbrk(s, "*?[") != 0; }

// --- interpreter state -----------------------------------------------------------------------

typedef struct Scope Scope;
struct Scope {
    Hash *vars;
    Scope *parent;
};

typedef struct Sink Sink;
struct Sink {
    void (*put)(Sink *, V);
};

typedef struct {
    Sink base;
    Arr *a;
} CollectSink;

enum { CTL_NONE, CTL_BREAK, CTL_CONTINUE, CTL_RETURN, CTL_EXIT };
enum { EA_CONTINUE, EA_SILENT, EA_STOP, EA_IGNORE };

static Scope *g_global, *g_scope, *g_script;
static Hash *g_funcs;   // name -> V_SB
static Hash *g_aliases; // name -> V_STR
static Hash *g_classes; // name -> V_TYPE
static Sink *g_out;     // where statements send their output
static Sink *g_host;    // the console formatter (Out-Default)
static int g_ctl;       // pending break/continue/return/exit
static Str *g_ctl_label;
static int g_exit_code;
static bool g_last_ok = true;
static int64_t g_last_exit = 0;
static bool g_interactive;
static Node *g_cur;    // the statement or command being run (for error positions)
static int g_ea = -1;  // -ErrorAction of the running cmdlet, or -1
static int g_err_mode; // 2>$null (1) or 2>&1 (2) of the running command
static Sink *g_err_out; // where 2>&1 sends error records
static Arr *g_errors;  // $Error
static int g_depth;    // call depth (to stop runaway recursion)
static bool g_in_method; // running a class method (return sets g_method_ret)
static V g_method_ret;

typedef struct Catch Catch;
struct Catch {
    jmp_buf jb;
    Catch *prev;
};
static Catch *g_catch;
static int g_try_depth; // try blocks running (errors then go to their catch)
static const char *g_cmd_name; // cmdlet whose error is reported ("Get-Item: ...")
static V g_exc; // the ErrorRecord being thrown

static void exec_block(Node *b);
static V eval(Node *n);
static void emit(V v);
static V get_var(const char *name);
static void set_var(const char *name, V v);
static V capture_node(Node *n);
static V collapse(Arr *a);
static bool is_type_match(V v, V type);
static V make_type(const char *name, bool must);

// --- errors ---

// Parent of an exception type, for catch [Base] (without the "System." prefix).
static const char *exc_parents[][2] = {
    {"Management.Automation.RuntimeException", "SystemException"},
    {"Management.Automation.ItemNotFoundException", "Management.Automation.SessionStateException"},
    {"Management.Automation.SessionStateException", "Management.Automation.RuntimeException"},
    {"Management.Automation.CommandNotFoundException", "Management.Automation.RuntimeException"},
    {"Management.Automation.ParameterBindingException", "Management.Automation.RuntimeException"},
    {"Management.Automation.MethodInvocationException", "Management.Automation.RuntimeException"},
    {"Management.Automation.PropertyNotFoundException", "Management.Automation.RuntimeException"},
    {"Management.Automation.ParseException", "Management.Automation.RuntimeException"},
    {"Management.Automation.PSInvalidCastException", "InvalidCastException"},
    {"Management.Automation.ActionPreferenceStopException", "Management.Automation.RuntimeException"},
    {"Management.Automation.ValidationMetadataException", "Management.Automation.RuntimeException"},
    {"DivideByZeroException", "ArithmeticException"},
    {"OverflowException", "ArithmeticException"},
    {"ArithmeticException", "SystemException"},
    {"IO.FileNotFoundException", "IO.IOException"},
    {"IO.DirectoryNotFoundException", "IO.IOException"},
    {"IO.IOException", "SystemException"},
    {"UnauthorizedAccessException", "SystemException"},
    {"ArgumentNullException", "ArgumentException"},
    {"ArgumentOutOfRangeException", "ArgumentException"},
    {"ArgumentException", "SystemException"},
    {"InvalidOperationException", "SystemException"},
    {"InvalidCastException", "SystemException"},
    {"FormatException", "SystemException"},
    {"IndexOutOfRangeException", "SystemException"},
    {"NullReferenceException", "SystemException"},
    {"NotSupportedException", "SystemException"},
    {"NotImplementedException", "SystemException"},
    {"Collections.Generic.KeyNotFoundException", "SystemException"},
    {"TimeoutException", "SystemException"},
    {"SystemException", "Exception"},
    {"ApplicationException", "Exception"},
    {0, 0}};

static const char *strip_system(const char *t) { return ieqn(t, "System.", 7) ? t + 7 : t; }

static bool exc_is(const char *type, const char *want) {
    want = strip_system(want);
    const char *t = strip_system(type);
    for (int guard = 0; t && guard < 20; guard++) {
        if (ieq(t, want)) return true;
        // a short name matches too: [FileNotFoundException]
        const char *dot = strrchr(t, '.');
        if (dot && ieq(dot + 1, want)) return true;
        const char *parent = 0;
        for (int i = 0; exc_parents[i][0]; i++)
            if (ieq(exc_parents[i][0], t)) parent = exc_parents[i][1];
        if (!parent && !ieq(t, "Exception")) parent = "Exception";
        t = parent;
    }
    return false;
}

static V make_exception(const char *type, const char *msg) {
    Obj *e = obj_new(type);
    obj_set(e, "Message", vstr(msg));
    obj_set(e, "InnerException", vnull);
    obj_set(e, "HResult", vint(-2146233087));
    e->tostr = str_c(msg);
    return vobj(e);
}

static int src_line(Node *n) {
    if (!n || !n->src) return 0;
    int line, col;
    line_col(n->src, n->pos, &line, &col);
    return line;
}
static Str *src_line_text(Node *n) {
    if (!n || !n->src) return str_c("");
    const char *t = n->src->text;
    int st = n->pos, en = n->pos;
    while (st > 0 && t[st - 1] != '\n') st--;
    while (en < n->src->len && t[en] != '\n') en++;
    if (en > st && t[en - 1] == '\r') en--;
    return str_new(t + st, en - st);
}

static V make_error_rec(V exc, const char *id, V target) {
    Obj *r = obj_new("System.Management.Automation.ErrorRecord");
    obj_set(r, "Exception", exc);
    obj_set(r, "TargetObject", target);
    obj_set(r, "FullyQualifiedErrorId", vstr(id ? id : "RuntimeException"));
    Obj *ci = obj_new("System.Management.Automation.ErrorCategoryInfo");
    const char *cat = "NotSpecified";
    const char *et = exc.o->type->s;
    V em;
    const char *ms = obj_get(exc.o, "Message", &em) ? cstr(em) : "";
    if (strstr(et, "InvalidCast") || strstr(et, "ParameterBinding") || strstr(et, "ArgumentTransformation")) cat = "InvalidArgument";
    else if (strstr(et, "ItemNotFound") || strstr(et, "CommandNotFound")) cat = "ObjectNotFound";
    else if (strstr(et, "ParseException")) cat = "ParserError";
    else if (!strncmp(ms, "You cannot call a method on a null-valued", 41) || !strncmp(ms, "Cannot index into a null array", 30) ||
             !strncmp(ms, "Method invocation failed because", 32) || (!strncmp(ms, "The variable '", 14) && strstr(ms, "has not been set")) ||
             !strncmp(ms, "The property '", 14))
        cat = "InvalidOperation";
    obj_set(ci, "Category", vstr(cat));
    obj_set(ci, "Reason", vstr(strrchr(exc.o->type->s, '.') ? strrchr(exc.o->type->s, '.') + 1 : exc.o->type->s));
    ci->tostr = str_c(cat);
    obj_set(r, "CategoryInfo", vobj(ci));
    Obj *ii = obj_new("System.Management.Automation.InvocationInfo");
    obj_set(ii, "MyCommand", g_cmd_name ? vstr(g_cmd_name) : vnull);
    obj_set(ii, "ScriptLineNumber", vint(src_line(g_cur)));
    obj_set(ii, "Line", (V){.t = V_STR, .s = src_line_text(g_cur)});
    obj_set(ii, "ScriptName", vstr(g_cur && g_cur->src ? g_cur->src->name : ""));
    int line = 0, col = 0;
    if (g_cur && g_cur->src) line_col(g_cur->src, g_cur->pos, &line, &col);
    obj_set(ii, "OffsetInLine", vint(col));
    obj_set(ii, "PositionMessage",
            vstrf("At %s:%d char:%d", g_cur && g_cur->src && g_cur->src->name[0] ? g_cur->src->name : "line", line, col));
    obj_set(r, "InvocationInfo", vobj(ii));
    obj_set(r, "ScriptStackTrace", vstrf("at <ScriptBlock>, %s: line %d",
                                          g_cur && g_cur->src && g_cur->src->name[0] ? g_cur->src->name : "<No file>", line));
    r->tostr = exc.o->tostr ? exc.o->tostr : to_str(exc);
    r->nkind = line; // remembered for the error view
    r->native = g_cur;
    return vobj(r);
}

__attribute__((noreturn)) static void throw_rec(V rec) {
    g_exc = rec;
    g_last_ok = false;
    if (!g_catch) {
        fputs("pwsh: internal error: no handler\n", stderr);
        exit(1);
    }
    longjmp(g_catch->jb, 1);
}

__attribute__((noreturn)) static void throw_msg(const char *type, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    const char *short_type = strrchr(type, '.') ? strrchr(type, '.') + 1 : type;
    throw_rec(make_error_rec(make_exception(type, buf), short_type, vnull));
}
#define rt_error(...) throw_msg("System.Management.Automation.RuntimeException", __VA_ARGS__)
// A failed conversion: a RuntimeException around the PSInvalidCastException, as PowerShell throws it.
__attribute__((noreturn)) static void throw_cast(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    V inner = make_exception("System.Management.Automation.PSInvalidCastException", buf);
    V exc = make_exception("System.Management.Automation.RuntimeException", buf);
    obj_set(exc.o, "InnerException", inner);
    V rec = make_error_rec(exc, "InvalidCastFromStringToInteger", vnull);
    V ci;
    if (obj_get(rec.o, "CategoryInfo", &ci)) {
        obj_set(ci.o, "Category", vstr("InvalidArgument"));
        ci.o->tostr = str_c("InvalidArgument");
    }
    throw_rec(rec);
}

static int ea_pref(void) {
    if (g_ea >= 0) return g_ea;
    V p = get_var("ErrorActionPreference");
    const char *s = cstr(p);
    if (iprefix("SilentlyContinue", s) && strlen(s) > 1) return EA_SILENT;
    if (ieq(s, "Stop")) return EA_STOP;
    if (ieq(s, "Ignore")) return EA_IGNORE;
    return EA_CONTINUE;
}

static void show_error(V rec, const char *cmd);

// A non-terminating error (Write-Error, a cmdlet that cannot find a file...).
static void write_error_rec(V rec) {
    g_last_ok = false;
    int ea = ea_pref();
    if (ea == EA_STOP) {
        rec.o->flags |= 1;
        throw_rec(rec);
    }
    if (ea != EA_IGNORE) arr_insert(g_errors, 0, rec);
    if (ea == EA_SILENT || ea == EA_IGNORE) return;
    if (g_err_mode == 1) return;
    if (g_err_mode == 2 && g_err_out) {
        g_err_out->put(g_err_out, rec);
        return;
    }
    show_error(rec, g_cmd_name);
}
static void write_error(const char *type, const char *id, V target, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    write_error_rec(make_error_rec(make_exception(type, buf), id, target));
}

// --- scopes and variables ---

static Scope *scope_new(Scope *parent) {
    Scope *s = xcalloc(1, sizeof(Scope));
    s->vars = hash_new();
    s->parent = parent;
    return s;
}

static Str *g_ofs;
static Str *g_ofs_str(void) {
    V v;
    for (Scope *s = g_scope; s; s = s->parent)
        if (hash_gets(s->vars, "OFS", &v)) return to_str(v);
    return g_ofs ? g_ofs : (g_ofs = str_c(" "));
}

static V pwd_value(void);

// Splits "script:x" into a scope and a name.
static Scope *var_scope(const char **name, bool *is_env) {
    *is_env = false;
    const char *n = *name;
    const char *colon = strchr(n, ':');
    if (!colon) return 0;
    int k = colon - n;
    *name = colon + 1;
    if (k == 6 && ieqn(n, "global", 6)) return g_global;
    if (k == 6 && ieqn(n, "script", 6)) return g_script;
    if ((k == 5 && ieqn(n, "local", 5)) || (k == 7 && ieqn(n, "private", 7))) return g_scope;
    if (k == 3 && ieqn(n, "env", 3)) {
        *is_env = true;
        return 0;
    }
    if (k == 8 && ieqn(n, "variable", 8)) return 0;
    if (k == 5 && ieqn(n, "using", 5)) return 0;
    *name = n;
    return 0;
}

static bool lookup_var(const char *name, V *out) {
    bool env;
    Scope *sc = var_scope(&name, &env);
    if (env) {
        const char *e = getenv(name);
        if (!e) return false;
        *out = vstr(e);
        return true;
    }
    if (sc) return hash_gets(sc->vars, name, out);
    for (Scope *s = g_scope; s; s = s->parent)
        if (hash_gets(s->vars, name, out)) return true;
    return false;
}

static V get_var(const char *name) {
    switch (lower(name[0])) {
    case 't':
        if (ieq(name, "true")) return vbool(true);
        break;
    case 'f':
        if (ieq(name, "false")) return vbool(false);
        break;
    case 'n':
        if (ieq(name, "null")) return vnull;
        break;
    case '?':
        if (!name[1]) return vbool(g_last_ok);
        break;
    case 'p':
        if (ieq(name, "PWD")) return pwd_value();
        if (ieq(name, "PSItem")) name = "_";
        break;
    case 'l':
        if (ieq(name, "LASTEXITCODE")) {
            V v;
            if (lookup_var(name, &v)) return v;
            return vint(g_last_exit);
        }
        break;
    case 'e':
        if (ieq(name, "Error")) return varr(g_errors);
        break;
    }
    V v;
    if (lookup_var(name, &v)) return v;
    return vnull;
}

static void set_var(const char *name, V v) {
    if (v.t == V_VOID) v = vnull;
    bool env;
    Scope *sc = var_scope(&name, &env);
    if (env) {
        if (is_nullish(v) || (v.t == V_STR && !v.s->len)) unsetenv(name);
        else setenv(name, cstr(v), 1);
        return;
    }
    if (!sc) sc = g_scope ? g_scope : g_global;
    if (!sc) return;
    if (ieq(name, "true") || ieq(name, "false") || ieq(name, "null")) {
        if (ieq(name, "null")) return; // $null = ... discards
        rt_error("Cannot overwrite variable %s because it is read-only or constant.", name);
    }
    if (ieq(name, "PSItem")) name = "_";
    hash_sets(sc->vars, name, v);
}

// Sets a variable in the nearest scope that has it, else locally ($x++ in a child scope).

// --- output sinks ---

static void collect_put(Sink *s, V v) { arr_push(((CollectSink *)s)->a, v); }
static CollectSink *collector(void) {
    CollectSink *c = xcalloc(1, sizeof(CollectSink));
    c->base.put = collect_put;
    c->a = arr_new(4);
    return c;
}
static void null_put(Sink *s, V v) { (void)s, (void)v; }
static Sink g_null_sink = {null_put};

// Sends a value down the pipeline, one item per element of an array.
static void emit_to(Sink *out, V v) {
    if (v.t == V_VOID) return;
    if (v.t == V_ARR) {
        Arr *a = v.a;
        for (int i = 0; i < a->n; i++) {
            out->put(out, a->v[i]);
            if (g_ctl) return;
        }
        return;
    }
    out->put(out, v);
}
static void emit(V v) { emit_to(g_out, v); }

// 0 items -> $null, 1 -> the item, more -> an array.
static V collapse(Arr *a) {
    if (a->n == 0) return vnull;
    if (a->n == 1) return a->v[0];
    return varr(a);
}

// Runs statements and returns what they wrote to the pipeline.
static Arr *capture_block(Node *b) {
    CollectSink *c = collector();
    Sink *save = g_out;
    g_out = &c->base;
    exec_block(b);
    g_out = save;
    return c->a;
}

static void exec_stmt(Node *s);
static bool is_expr_node(Node *n) { return n->type < N_PIPELINE; }

// The value of a statement used as a value: an expression as is, anything
// else by what it writes to the pipeline.
static V capture_node(Node *n) {
    if (!n) return vnull;
    if (is_expr_node(n) && n->type != N_ASSIGN) {
        V v = eval(n);
        return v.t == V_VOID ? vnull : v;
    }
    if (n->type == N_ASSIGN) {
        V v = eval(n);
        return v;
    }
    CollectSink *c = collector();
    Sink *save = g_out;
    g_out = &c->base;
    exec_stmt(n);
    g_out = save;
    return collapse(c->a);
}

// --- arithmetic and operators ----------------------------------------------------------------

static V num_result(double d) {
    if (d == floor(d) && fabs(d) < 9.2e18 && 0) return vint((int64_t)d);
    return vdbl(d);
}

__attribute__((noreturn)) static void cant_convert(V v, const char *type) {
    Str *s = to_str(v);
    throw_cast("Cannot convert value \"%s\" to type \"%s\". Error: \"The input string '%s' was not in a correct format.\"",
              s->s, type, s->s);
}

static V num_of(V v, const char *for_type) {
    V n;
    if (!to_num(v, &n)) cant_convert(v, for_type ? for_type : "System.Int32");
    return n;
}

static V arith(int op, V a, V b) {
    V x = num_of(a, "System.Int32"), y = num_of(b, a.t == V_DBL ? "System.Double" : "System.Int32");
    if (x.t == V_INT && y.t == V_INT) {
        int64_t r;
        switch (op) {
        case '+':
            if (!__builtin_add_overflow(x.i, y.i, &r)) return vint(r);
            return vdbl((double)x.i + (double)y.i);
        case '-':
            if (!__builtin_sub_overflow(x.i, y.i, &r)) return vint(r);
            return vdbl((double)x.i - (double)y.i);
        case '*':
            if (!__builtin_mul_overflow(x.i, y.i, &r)) return vint(r);
            return vdbl((double)x.i * (double)y.i);
        case '/':
            if (y.i == 0) throw_msg("System.DivideByZeroException", "Attempted to divide by zero.");
            if (x.i % y.i == 0) return vint(x.i / y.i);
            return vdbl((double)x.i / (double)y.i);
        case '%':
            if (y.i == 0) throw_msg("System.DivideByZeroException", "Attempted to divide by zero.");
            return vint(x.i % y.i);
        }
    }
    double p = to_dbl(x), q = to_dbl(y);
    switch (op) {
    case '+': return num_result(p + q);
    case '-': return num_result(p - q);
    case '*': return num_result(p * q);
    case '/':
        if (q == 0 && x.t == V_INT) throw_msg("System.DivideByZeroException", "Attempted to divide by zero.");
        return num_result(p / q);
    case '%': return num_result(fmod(p, q));
    }
    return vnull;
}

static bool to_date(V v, double *out);
static V timespan_new(double seconds);
static bool timespan_secs(V v, double *out);

static V op_add(V a, V b) {
    if (a.t == V_VOID) a = vnull;
    if (b.t == V_VOID) b = vnull;
    switch (a.t) {
    case V_NULL:
        if (b.t == V_NULL) return vnull;
        return b;
    case V_STR: {
        Str *y = to_str(b);
        SB s = {0};
        sb_grow(&s, a.s->len + y->len);
        sb_putn(&s, a.s->s, a.s->len);
        sb_putn(&s, y->s, y->len);
        return (V){.t = V_STR, .s = str_new(s.s, s.len)};
    }
    case V_ARR: {
        Arr *r = arr_new(a.a->n + 4);
        r->kind = 0;
        for (int i = 0; i < a.a->n; i++) arr_push(r, a.a->v[i]);
        if (b.t == V_ARR)
            for (int i = 0; i < b.a->n; i++) arr_push(r, b.a->v[i]);
        else
            arr_push(r, b);
        return varr(r);
    }
    case V_HASH: {
        if (b.t != V_HASH) rt_error("A hash table can only be added to another hash table.");
        Hash *h = hash_copy(a.h);
        for (int i = 0; i < b.h->n; i++) {
            if (hash_find(h, b.h->k[i]) >= 0)
                rt_error("Item has already been added. Key in dictionary: '%s'  Key being added: '%s'", cstr(b.h->k[i]),
                         cstr(b.h->k[i]));
            hash_set(h, b.h->k[i], b.h->v[i]);
        }
        return vhash(h);
    }
    case V_DATE: {
        double secs;
        if (timespan_secs(b, &secs)) return vdate(a.d + secs);
        rt_error("Method invocation failed because [System.DateTime] does not contain a method named 'op_Addition'.");
    }
    case V_OBJ: {
        double s1, s2;
        if (timespan_secs(a, &s1) && timespan_secs(b, &s2)) return timespan_new(s1 + s2);
        rt_error("Method invocation failed because [%s] does not contain a method named 'op_Addition'.", a.o->type->s);
    }
    default: break;
    }
    if (b.t == V_NULL) return a;
    if (a.t == V_BOOL) a = vint(a.b);
    return arith('+', a, b);
}

static V op_sub(V a, V b) {
    if (a.t == V_DATE) {
        double secs;
        if (b.t == V_DATE) return timespan_new(a.d - b.d);
        if (timespan_secs(b, &secs)) return vdate(a.d - secs);
    }
    if (a.t == V_OBJ) {
        double s1, s2;
        if (timespan_secs(a, &s1) && timespan_secs(b, &s2)) return timespan_new(s1 - s2);
    }
    if (a.t == V_ARR || a.t == V_HASH)
        rt_error("Method invocation failed because [%s] does not contain a method named 'op_Subtraction'.",
                 a.t == V_ARR ? "System.Object[]" : "System.Collections.Hashtable");
    if (is_nullish(b)) b = vint(0);
    return arith('-', a, b);
}

static V op_mul(V a, V b) {
    if (a.t == V_STR) {
        int64_t n = to_int(num_of(b, "System.Int32"));
        if (n < 0) n = 0;
        SB s = {0};
        sb_grow(&s, a.s->len * n);
        for (int64_t i = 0; i < n; i++) sb_putn(&s, a.s->s, a.s->len);
        return vstr_sb(&s);
    }
    if (a.t == V_ARR) {
        int64_t n = to_int(num_of(b, "System.Int32"));
        Arr *r = arr_new(a.a->n * (n > 0 ? n : 0) + 1);
        for (int64_t i = 0; i < n; i++)
            for (int j = 0; j < a.a->n; j++) arr_push(r, a.a->v[j]);
        return varr(r);
    }
    return arith('*', a, b);
}

static V fmt_composite(const char *fmt, V args);
static V do_split(V a, V b, bool cs, Node *bnode);
static V do_replace(V a, V b, bool cs);
static void set_matches(Regex *re, const char *s, int *caps);
static V cast_to(V type, V v, bool throw_on_fail, bool *ok);

static V range(V a, V b) {
    // 'a'..'e' gives characters
    if (a.t == V_STR && b.t == V_STR && a.s->len == 1 && b.s->len == 1) {
        int x = (unsigned char)a.s->s[0], y = (unsigned char)b.s->s[0];
        Arr *r = arr_new(abs(y - x) + 1);
        for (int c = x;; c += x <= y ? 1 : -1) {
            char t[2] = {(char)c, 0};
            arr_push(r, vstr(t));
            if (c == y) break;
        }
        return varr(r);
    }
    int64_t x = to_int(num_of(a, "System.Int32")), y = to_int(num_of(b, "System.Int32"));
    int64_t n = (x <= y ? y - x : x - y) + 1;
    if (n > 50000000) rt_error("The range operator cannot produce more than 50000000 numbers.");
    Arr *r = arr_new(n);
    if (x <= y)
        for (int64_t i = x; i <= y; i++) r->v[r->n++] = vint(i);
    else
        for (int64_t i = x; i >= y; i--) r->v[r->n++] = vint(i);
    return varr(r);
}

static V contains_op(V coll, V item, bool cs) {
    if (coll.t == V_ARR) {
        for (int i = 0; i < coll.a->n; i++)
            if (ps_eq(coll.a->v[i], item, cs)) return vbool(true);
        return vbool(false);
    }
    return vbool(ps_eq(coll, item, cs));
}

static bool cmp_scalar(int op, V a, V b, bool cs) {
    bool ok;
    switch (op) {
    case OP_EQ: return ps_eq(a, b, cs);
    case OP_NE: return !ps_eq(a, b, cs);
    case OP_GT: return !is_nullish(a) && ps_cmp(a, b, cs, &ok) > 0;
    case OP_GE: return ps_cmp(a, b, cs, &ok) >= 0 && !(is_nullish(a) && !is_nullish(b));
    case OP_LT: return ps_cmp(a, b, cs, &ok) < 0;
    case OP_LE: return ps_cmp(a, b, cs, &ok) <= 0;
    case OP_LIKE: return wild_match(cstr(b), cstr(a), cs);
    case OP_NOTLIKE: return !wild_match(cstr(b), cstr(a), cs);
    case OP_MATCH:
    case OP_NOTMATCH: {
        Regex *re = regex_get(cstr(b), !cs);
        Str *s = to_str(a);
        int caps[2 * (re->ngroups + 1)];
        const char *err = 0;
        bool m = re_search(re, s->s, s->len, 0, caps, &err);
        if (err) rt_error("%s", err);
        return op == OP_MATCH ? m : !m;
    }
    }
    return false;
}

static V binop(int op, V a, V b, Node *n) {
    if (a.t == V_REF) a = a.r->v;
    switch (op) {
    case '+': return op_add(a, b);
    case '-': return op_sub(a, b);
    case '*': return op_mul(a, b);
    case '/':
    case '%':
        if (a.t == V_ARR || a.t == V_HASH || a.t == V_STR) {
            V n2;
            if (a.t == V_STR && to_num(a, &n2)) return arith(op, n2, b);
            rt_error("Method invocation failed because [%s] does not contain a method named '%s'.",
                     a.t == V_STR ? "System.String" : "System.Object[]", op == '/' ? "op_Division" : "op_Modulus");
        }
        return arith(op, a, b);
    case 'R': return range(a, b);
    case 'F': return fmt_composite(cstr(a), b);
    case '^': return vbool(to_bool(a) != to_bool(b));
    }
    int cop = (op - 1000) & 0xFF;
    bool cs = ((op - 1000) & OPF_CS) != 0;
    switch (cop) {
    case OP_EQ:
    case OP_NE:
    case OP_GT:
    case OP_GE:
    case OP_LT:
    case OP_LE:
    case OP_LIKE:
    case OP_NOTLIKE:
    case OP_MATCH:
    case OP_NOTMATCH:
        if (a.t == V_ARR) { // a filter: the elements that compare true
            Arr *r = arr_new(4);
            for (int i = 0; i < a.a->n; i++)
                if (cmp_scalar(cop, a.a->v[i], b, cs)) arr_push(r, a.a->v[i]);
            return varr(r);
        }
        if (cop == OP_MATCH || cop == OP_NOTMATCH) {
            Regex *re = regex_get(cstr(b), !cs);
            Str *s = to_str(a);
            int caps[2 * (re->ngroups + 1)];
            const char *err = 0;
            bool m = re_search(re, s->s, s->len, 0, caps, &err);
            if (err) rt_error("%s", err);
            if (m) set_matches(re, s->s, caps);
            return vbool(cop == OP_MATCH ? m : !m);
        }
        return vbool(cmp_scalar(cop, a, b, cs));
    case OP_CONTAINS: return contains_op(a, b, cs);
    case OP_NOTCONTAINS: return vbool(!to_bool(contains_op(a, b, cs)));
    case OP_IN: return contains_op(b, a, cs);
    case OP_NOTIN: return vbool(!to_bool(contains_op(b, a, cs)));
    case OP_REPLACE: return do_replace(a, b, cs);
    case OP_SPLIT: return do_split(a, b, cs, n ? n->b : 0);
    case OP_JOIN: {
        Str *sep = to_str(b);
        if (a.t != V_ARR) return (V){.t = V_STR, .s = to_str(a)};
        SB s = {0};
        for (int i = 0; i < a.a->n; i++) {
            if (i) sb_putn(&s, sep->s, sep->len);
            Str *x = to_str(a.a->v[i]);
            sb_putn(&s, x->s, x->len);
        }
        return vstr_sb(&s);
    }
    case OP_IS:
    case OP_ISNOT: {
        bool r = is_type_match(a, b);
        return vbool(cop == OP_IS ? r : !r);
    }
    case OP_AS: {
        bool ok;
        V t = b.t == V_TYPE ? b : make_type(cstr(b), true);
        V r = cast_to(t, a, false, &ok);
        return ok ? r : vnull;
    }
    case OP_BAND: return vint(to_int(num_of(a, 0)) & to_int(num_of(b, 0)));
    case OP_BOR: return vint(to_int(num_of(a, 0)) | to_int(num_of(b, 0)));
    case OP_BXOR: return vint(to_int(num_of(a, 0)) ^ to_int(num_of(b, 0)));
    case OP_SHL: return vint(to_int(num_of(a, 0)) << (to_int(num_of(b, 0)) & 63));
    case OP_SHR: return vint(to_int(num_of(a, 0)) >> (to_int(num_of(b, 0)) & 63));
    }
    rt_error("Unknown operator.");
}

// $matches after a successful -match.
static void set_matches(Regex *re, const char *s, int *caps) {
    Hash *h = hash_new();
    for (int g = 0; g <= re->ngroups; g++) {
        if (caps[2 * g] < 0) continue;
        V val = vstrn(s + caps[2 * g], caps[2 * g + 1] - caps[2 * g]);
        if (re->names[g]) hash_set(h, vstr(re->names[g]), val);
        else hash_set(h, vint(g), val);
    }
    // PowerShell lists the highest group first
    Hash *r = hash_new();
    for (int i = h->n - 1; i >= 0; i--) hash_set(r, h->k[i], h->v[i]);
    set_var("Matches", vhash(r));
}

static V call_block_value(Block *b, V *args, int nargs, V *under);

// Builds the replacement text for one match.
static void expand_replacement(SB *out, const char *rep, const char *s, int *caps, Regex *re) {
    for (const char *p = rep; *p; p++) {
        if (*p != '$' || !p[1]) {
            sb_putc(out, *p);
            continue;
        }
        p++;
        if (*p == '$') {
            sb_putc(out, '$');
        } else if (*p == '&' || *p == '0') {
            sb_putn(out, s + caps[0], caps[1] - caps[0]);
        } else if (isdigit((unsigned char)*p)) {
            int g = 0;
            const char *q = p;
            while (isdigit((unsigned char)*q) && g * 10 + (*q - '0') <= re->ngroups) g = g * 10 + (*q++ - '0');
            if (q == p) {
                sb_putc(out, '$');
                sb_putc(out, *p);
                continue;
            }
            if (caps[2 * g] >= 0) sb_putn(out, s + caps[2 * g], caps[2 * g + 1] - caps[2 * g]);
            p = q - 1;
        } else if (*p == '{') {
            const char *e = strchr(p, '}');
            if (!e) {
                sb_puts(out, "${");
                continue;
            }
            char name[64];
            snprintf(name, sizeof name, "%.*s", (int)(e - p - 1), p + 1);
            int g = -1;
            if (isdigit((unsigned char)name[0])) g = atoi(name);
            for (int i = 1; i <= re->ngroups; i++)
                if (re->names[i] && !strcmp(re->names[i], name)) g = i;
            if (g >= 0 && g <= re->ngroups && caps[2 * g] >= 0) sb_putn(out, s + caps[2 * g], caps[2 * g + 1] - caps[2 * g]);
            p = e;
        } else if (*p == '_') {
            sb_puts(out, s);
        } else {
            sb_putc(out, '$');
            sb_putc(out, *p);
        }
    }
}

static V match_object(Regex *re, const char *s, int *caps);

static V regex_replace(Str *s, Regex *re, V rep, int max) {
    SB out = {0};
    int pos = 0, count = 0;
    int caps[2 * (re->ngroups + 1)];
    const char *err = 0;
    Str *reps = rep.t == V_SB ? 0 : to_str(rep);
    while (pos <= s->len && (max < 0 || count < max) && re_search(re, s->s, s->len, pos, caps, &err)) {
        sb_putn(&out, s->s + pos, caps[0] - pos);
        if (reps) {
            expand_replacement(&out, reps->s, s->s, caps, re);
        } else {
            V m = match_object(re, s->s, caps);
            V r = call_block_value(rep.sb, 0, 0, &m);
            Str *x = to_str(r);
            sb_putn(&out, x->s, x->len);
        }
        count++;
        if (caps[1] == caps[0]) {
            if (caps[0] < s->len) sb_putc(&out, s->s[caps[0]]);
            pos = caps[0] + 1;
        } else {
            pos = caps[1];
        }
    }
    if (err) rt_error("%s", err);
    if (pos < s->len) sb_putn(&out, s->s + pos, s->len - pos);
    return vstr_sb(&out);
}

static V do_replace(V a, V b, bool cs) {
    V pat, rep = vstr("");
    if (b.t == V_ARR) {
        if (b.a->n < 1 || b.a->n > 2) rt_error("The -replace operator allows only two elements to follow it, not %d.", b.a->n);
        pat = b.a->v[0];
        if (b.a->n > 1) rep = b.a->v[1];
    } else {
        pat = b;
    }
    Regex *re = regex_get(cstr(pat), !cs);
    if (a.t == V_ARR) {
        Arr *r = arr_new(a.a->n);
        for (int i = 0; i < a.a->n; i++) arr_push(r, regex_replace(to_str(a.a->v[i]), re, rep, -1));
        return varr(r);
    }
    return regex_replace(to_str(a), re, rep, -1);
}

static void split_one(Arr *out, Str *s, V pat, int max, bool cs, bool simple) {
    if (pat.t == V_SB) { // split where the script block returns true
        int st = 0;
        for (int i = 0; i < s->len; i++) {
            V c = vstrn(s->s + i, 1);
            if (to_bool(call_block_value(pat.sb, 0, 0, &c)) && (max <= 0 || out->n < max - 1)) {
                arr_push(out, vstrn(s->s + st, i - st));
                st = i + 1;
            }
        }
        arr_push(out, vstrn(s->s + st, s->len - st));
        return;
    }
    Str *p = to_str(pat);
    if (simple) {
        int st = 0;
        if (!p->len) {
            arr_push(out, (V){.t = V_STR, .s = s});
            return;
        }
        for (int i = 0; i + p->len <= s->len;) {
            bool m = cs ? !strncmp(s->s + i, p->s, p->len) : ieqn(s->s + i, p->s, p->len);
            if (m && (max <= 0 || out->n < max - 1)) {
                arr_push(out, vstrn(s->s + st, i - st));
                i += p->len;
                st = i;
            } else {
                i++;
            }
        }
        arr_push(out, vstrn(s->s + st, s->len - st));
        return;
    }
    Regex *re = regex_get(p->s, !cs);
    int caps[2 * (re->ngroups + 1)];
    const char *err = 0;
    int st = 0, pos = 0;
    while (pos <= s->len && (max <= 0 || out->n < max - 1) && re_search(re, s->s, s->len, pos, caps, &err)) {
        if (caps[1] == caps[0]) { // an empty match splits between characters
            if (caps[0] >= s->len) break;
            if (caps[0] == st) {
                pos = caps[0] + 1;
                if (caps[0] == 0) continue;
            }
        }
        arr_push(out, vstrn(s->s + st, caps[0] - st));
        for (int g = 1; g <= re->ngroups; g++) // captured separators are kept, like Regex.Split
            if (caps[2 * g] >= 0) arr_push(out, vstrn(s->s + caps[2 * g], caps[2 * g + 1] - caps[2 * g]));
        st = caps[1];
        pos = caps[1] > caps[0] ? caps[1] : caps[0] + 1;
    }
    if (err) rt_error("%s", err);
    arr_push(out, vstrn(s->s + st, s->len - st));
}

static V do_split(V a, V b, bool cs, Node *bnode) {
    (void)bnode;
    V pat = b;
    int max = 0;
    bool simple = false;
    if (b.t == V_ARR) {
        if (b.a->n < 1) rt_error("The -split operator needs a delimiter.");
        pat = b.a->v[0];
        if (b.a->n > 1) max = (int)to_int(b.a->v[1]);
        if (b.a->n > 2) {
            Str *opts = to_str(b.a->v[2]);
            if (icontains(opts->s, "SimpleMatch")) simple = true;
            if (icontains(opts->s, "IgnoreCase")) cs = false;
        }
    }
    Arr *out = arr_new(8);
    if (a.t == V_ARR) {
        for (int i = 0; i < a.a->n; i++) split_one(out, to_str(a.a->v[i]), pat, max, cs, simple);
    } else {
        split_one(out, to_str(a), pat, max, cs, simple);
    }
    return varr(out);
}

// --- evaluating expressions ------------------------------------------------------------------

static V get_member(V obj, V name, bool stat);
static V call_method(V obj, Str *name, V *args, int nargs, bool stat);
static V index_get(V obj, V idx);
static void index_set(V obj, V idx, V val);
static void member_set(V obj, Str *name, V val, bool stat);

static Str *member_name(Node *n) {
    if (n->type == N_CONST) return to_str(n->v);
    return to_str(eval(n));
}

static V expand_string(Node *n) {
    SB b = {0};
    sb_grow(&b, 32);
    for (int i = 0; i < n->nkids; i++) {
        Node *k = n->kids[i];
        V v;
        if (k->type == N_SUBEXPR) v = collapse(capture_block(k->a));
        else v = eval(k);
        Str *s = to_str(v);
        sb_putn(&b, s->s, s->len);
    }
    return vstr_sb(&b);
}

static void assign_to(Node *lhs, V v);

static V hash_literal(Node *n) {
    Hash *h = hash_new();
    for (int i = 0; i + 1 < n->nkids; i += 2) {
        V k = eval(n->kids[i]);
        V v = capture_node(n->kids[i + 1]);
        if (hash_find(h, k) >= 0)
            rt_error("Duplicate keys '%s' are not allowed in hash literals.", cstr(k));
        hash_set(h, k, v);
    }
    return vhash(h);
}

static V incdec(Node *n) {
    Node *t = n->a;
    if (!is_lvalue(t) || t->type == N_ARRAY) rt_error("The operand of ++/-- must be a variable or a property.");
    V old = eval(t);
    if (is_nullish(old)) old = vint(0);
    V nv = n->op == '+' ? op_add(old, vint(1)) : op_sub(old, vint(1));
    assign_to(t, nv);
    return (n->flags & 1) ? old : nv;
}

static V eval_unary(Node *n) {
    V a = eval(n->a);
    switch (n->op) {
    case '!': return vbool(!to_bool(a));
    case '-': {
        V x = num_of(a, "System.Int32");
        if (x.t == V_INT) return x.i == INT64_MIN ? vdbl(-(double)x.i) : vint(-x.i);
        return vdbl(-x.d);
    }
    case '+': return num_of(a, "System.Int32");
    case '~': return vint(~to_int(num_of(a, 0)));
    case 'S': { // -split "a b c": on runs of white space, without empty items
        Arr *out = arr_new(8);
        V src = a;
        int nsrc = src.t == V_ARR ? src.a->n : 1;
        for (int k = 0; k < nsrc; k++) {
            Str *s = to_str(src.t == V_ARR ? src.a->v[k] : src);
            int i = 0;
            while (i < s->len) {
                while (i < s->len && isspace((unsigned char)s->s[i])) i++;
                int st = i;
                while (i < s->len && !isspace((unsigned char)s->s[i])) i++;
                if (i > st) arr_push(out, vstrn(s->s + st, i - st));
            }
        }
        return varr(out);
    }
    case 'J': {
        if (a.t != V_ARR) return (V){.t = V_STR, .s = to_str(a)};
        SB b = {0};
        for (int i = 0; i < a.a->n; i++) {
            Str *s = to_str(a.a->v[i]);
            sb_putn(&b, s->s, s->len);
        }
        return vstr_sb(&b);
    }
    }
    return vnull;
}

static V eval(Node *n) {
    switch (n->type) {
    case N_CONST: return n->v;
    case N_XSTR: return expand_string(n);
    case N_VAR:
        if (n->flags & 1) return get_var(n->name->s);
        return get_var(n->name->s);
    case N_ARRAY: {
        Arr *a = arr_new(n->nkids);
        for (int i = 0; i < n->nkids; i++) {
            V v = eval(n->kids[i]);
            arr_push(a, v.t == V_VOID ? vnull : v);
        }
        return varr(a);
    }
    case N_SUBEXPR: return collapse(capture_block(n->a));
    case N_ARREXPR: {
        // @(...) of a single expression keeps an array as it is
        if (n->a->nkids == 1 && is_expr_node(n->a->kids[0]) && n->a->kids[0]->type != N_ASSIGN &&
            n->a->kids[0]->type != N_INCDEC) {
            V v = eval(n->a->kids[0]);
            if (v.t == V_ARR) {
                Arr *c = arr_new(v.a->n);
                for (int i = 0; i < v.a->n; i++) arr_push(c, v.a->v[i]);
                return varr(c);
            }
            Arr *c = arr_new(1);
            if (v.t != V_VOID) arr_push(c, v);
            return varr(c);
        }
        Arr *a = capture_block(n->a);
        return varr(a);
    }
    case N_PAREN:
        if (n->a->type == N_ASSIGN) {
            return eval(n->a);
        }
        if (is_expr_node(n->a)) {
            V v = eval(n->a);
            return v.t == V_VOID ? vnull : v;
        }
        return capture_node(n->a);
    case N_HASHLIT: return hash_literal(n);
    case N_SBLIT: return (V){.t = V_SB, .sb = n->sb};
    case N_TYPELIT: return make_type(n->name->s, true);
    case N_CAST: {
        V t = make_type(n->name->s, true);
        if (ieq(n->name->s, "ordered") || ieq(n->name->s, "System.Collections.Specialized.OrderedDictionary")) {
            if (n->a->type != N_HASHLIT) rt_error("The ordered attribute can be specified only on a hash literal node.");
            V h = hash_literal(n->a);
            h.h->ordered = true;
            return h;
        }
        V v = eval(n->a);
        bool ok;
        // [int][char]'A': a char converts to its code
        if (n->a->type == N_CAST && (ieq(n->a->name->s, "char") || ieq(n->a->name->s, "System.Char")) && v.t == V_STR &&
            v.s->len && !ieq(n->name->s, "string") && !ieq(n->name->s, "char")) {
            const unsigned char *s = (const unsigned char *)v.s->s;
            int cp = s[0];
            if (cp >= 0xF0 && v.s->len >= 4) cp = ((cp & 7) << 18) | ((s[1] & 63) << 12) | ((s[2] & 63) << 6) | (s[3] & 63);
            else if (cp >= 0xE0 && v.s->len >= 3) cp = ((cp & 15) << 12) | ((s[1] & 63) << 6) | (s[2] & 63);
            else if (cp >= 0xC0 && v.s->len >= 2) cp = ((cp & 31) << 6) | (s[1] & 63);
            v = vint(cp);
        }
        return cast_to(t, v, true, &ok);
    }
    case N_UNARY: return eval_unary(n);
    case N_BINARY: {
        if (n->op == '&') return vbool(to_bool(eval(n->a)) && to_bool(eval(n->b)));
        if (n->op == '|') return vbool(to_bool(eval(n->a)) || to_bool(eval(n->b)));
        if (n->op == 'Q') {
            V a = eval(n->a);
            return is_nullish(a) ? eval(n->b) : a;
        }
        if (n->op == 'T') return to_bool(eval(n->a)) ? eval(n->b) : eval(n->c);
        V a = eval(n->a);
        V b = eval(n->b);
        Node *left = n;
        while ((left->type == N_BINARY || left->type == N_INDEX || left->type == N_MEMBER) && left->a && left->a->pos < left->pos) left = left->a;
        g_cur = left;
        return binop(n->op, a, b, n);
    }
    case N_MEMBER: {
        V o = eval(n->a);
        return get_member(o, (V){.t = V_STR, .s = member_name(n->b)}, n->flags & 1);
    }
    case N_INVOKE: {
        V o = eval(n->a);
        Str *name = member_name(n->b);
        V args[n->nkids + 1];
        for (int i = 0; i < n->nkids; i++) {
            args[i] = eval(n->kids[i]);
            if (args[i].t == V_VOID) args[i] = vnull;
        }
        g_cur = n;
        V r = call_method(o, name, args, n->nkids, n->flags & 1);
        // [ref]$var arguments write their new value back ([int]::TryParse("5", [ref]$n))
        for (int i = 0; i < n->nkids; i++) {
            Node *k = n->kids[i];
            if (k->type == N_CAST && ieq(k->name->s, "ref") && k->a->type == N_VAR && args[i].t == V_REF)
                set_var(k->a->name->s, args[i].r->v);
        }
        return r;
    }
    case N_INDEX: {
        V o = eval(n->a);
        V i = eval(n->b);
        return index_get(o, i);
    }
    case N_INCDEC: return incdec(n);
    case N_ASSIGN: {
        V v = capture_node(n->b);
        if (v.t == V_VOID) v = vnull;
        if (n->op != '=') {
            if (n->op == '?') {
                V old = eval(n->a);
                if (!is_nullish(old)) return old;
            } else {
                V old = eval(n->a);
                v = binop(n->op, old, v, n);
            }
        }
        assign_to(n->a, v);
        return v;
    }
    default: return capture_node(n);
    }
}

static void assign_to(Node *lhs, V v) {
    switch (lhs->type) {
    case N_VAR: set_var(lhs->name->s, v); return;
    case N_CAST: {
        bool ok;
        V t = make_type(lhs->name->s, true);
        set_var(lhs->a->name->s, cast_to(t, v, true, &ok));
        return;
    }
    case N_MEMBER: {
        V o = eval(lhs->a);
        member_set(o, member_name(lhs->b), v, lhs->flags & 1);
        return;
    }
    case N_INDEX: {
        V o = eval(lhs->a);
        V i = eval(lhs->b);
        index_set(o, i, v);
        return;
    }
    case N_ARRAY: {
        // $a, $b = 1, 2, 3: the last variable gets the rest
        Arr *src = v.t == V_ARR ? v.a : 0;
        int n = lhs->nkids;
        for (int i = 0; i < n; i++) {
            V x = vnull;
            if (src) {
                if (i < n - 1) x = i < src->n ? src->v[i] : vnull;
                else if (src->n - i == 1) x = src->v[i];
                else if (src->n > i) {
                    Arr *rest = arr_new(src->n - i);
                    for (int j = i; j < src->n; j++) arr_push(rest, src->v[j]);
                    x = varr(rest);
                }
            } else if (i == 0) {
                x = v;
            }
            assign_to(lhs->kids[i], x);
        }
        return;
    }
    default: rt_error("The assignment expression is not valid.");
    }
}

// --- statements ------------------------------------------------------------------------------

static void run_pipeline(Node *pl, Sink *out);
static void define_function(Str *name, Block *b);
static void define_class(Class *c);
static void define_enum(Node *n);

// Is a pending break/continue for this loop?
static bool ctl_mine(Node *loop) {
    if (!g_ctl_label) return true;
    return loop->label && ieq(loop->label->s, g_ctl_label->s);
}

// After a loop body: true to leave the loop.
static bool loop_ctl(Node *loop) {
    if (g_ctl == CTL_BREAK && ctl_mine(loop)) {
        g_ctl = CTL_NONE;
        g_ctl_label = 0;
        return true;
    }
    if (g_ctl == CTL_CONTINUE && ctl_mine(loop)) {
        g_ctl = CTL_NONE;
        g_ctl_label = 0;
        return false;
    }
    return g_ctl != CTL_NONE;
}

static bool cond_true(Node *n) {
    V v = capture_node(n);
    return to_bool(v);
}

static void exec_foreach(Node *n) {
    V coll = capture_node(n->a);
    // a collection that is not an array is iterated once (unless it is $null)
    Arr *items;
    if (coll.t == V_ARR) items = coll.a;
    else if (is_nullish(coll)) return;
    else {
        items = arr_new(1);
        arr_push(items, coll);
    }
    for (int i = 0; i < items->n; i++) {
        set_var(n->name->s, items->v[i]);
        exec_block(n->b);
        if (loop_ctl(n)) break;
    }
}

static bool switch_match(Node *n, Node *pat, V item) {
    bool cs = n->flags & SW_CS;
    if (pat->type == N_SBLIT) {
        V r = call_block_value(pat->sb, 0, 0, &item);
        return to_bool(r);
    }
    V p = eval(pat);
    if (n->flags & SW_REGEX) {
        Regex *re = regex_get(cstr(p), !cs);
        Str *s = to_str(item);
        int caps[2 * (re->ngroups + 1)];
        if (re_search(re, s->s, s->len, 0, caps, 0)) {
            set_matches(re, s->s, caps);
            return true;
        }
        return false;
    }
    if (n->flags & SW_WILDCARD) return wild_match(cstr(p), cstr(item), cs);
    if (item.t == V_STR || p.t == V_STR) {
        Str *a = to_str(item), *b = to_str(p);
        return cs ? !strcmp(a->s, b->s) : ieq(a->s, b->s);
    }
    return ps_eq(item, p, cs);
}

static V read_file_lines(const char *path, bool *ok);

static void exec_switch(Node *n) {
    V subj;
    if (n->flags & SW_FILE) {
        bool ok;
        subj = read_file_lines(cstr(eval(n->a)), &ok);
        if (!ok) rt_error("Could not find file '%s'.", cstr(eval(n->a)));
    } else {
        subj = capture_node(n->a);
    }
    Arr *items;
    if (subj.t == V_ARR) items = subj.a;
    else {
        items = arr_new(1);
        arr_push(items, subj);
    }
    V save_under = get_var("_");
    for (int i = 0; i < items->n; i++) {
        V item = items->v[i];
        set_var("_", item);
        bool matched = false;
        for (int k = 0; k + 1 < n->nkids; k += 2) {
            set_var("_", item);
            if (switch_match(n, n->kids[k], item)) {
                matched = true;
                set_var("_", item);
                exec_block(n->kids[k + 1]);
                if (g_ctl) break;
            }
        }
        if (!matched && n->d && !g_ctl) {
            set_var("_", item);
            exec_block(n->d);
        }
        if (g_ctl == CTL_BREAK && (!g_ctl_label || (n->label && ieq(n->label->s, g_ctl_label->s)))) {
            g_ctl = CTL_NONE;
            g_ctl_label = 0;
            break;
        }
        if (g_ctl == CTL_CONTINUE && !g_ctl_label) {
            g_ctl = CTL_NONE;
            continue;
        }
        if (g_ctl) break;
    }
    set_var("_", save_under);
}

static bool catch_matches(Node *types, V rec) {
    if (types->type != N_ARRAY) return true; // catch-all
    V exc;
    if (!obj_get(rec.o, "Exception", &exc) || exc.t != V_OBJ) return false;
    for (int i = 0; i < types->nkids; i++) {
        const char *want = types->kids[i]->v.s->s;
        if (exc_is(exc.o->type->s, want)) return true;
        V inner;
        if (obj_get(exc.o, "InnerException", &inner) && inner.t == V_OBJ && exc_is(inner.o->type->s, want)) return true;
        // a class derived from an exception type
        if (exc.o->cls) {
            for (Class *c = exc.o->cls; c; c = c->base) {
                if (ieq(c->name->s, want)) return true;
                if (!c->base && c->base_name && exc_is(c->base_name->s, want)) return true;
            }
        }
    }
    return false;
}

static void exec_try(Node *n) {
    Catch c;
    c.prev = g_catch;
    Scope *save_scope = g_scope;
    Sink *save_out = g_out;
    int save_ea = g_ea, save_err = g_err_mode;
    int save_depth = g_depth;
    Node *save_cur = g_cur;
    const char *save_cmd = g_cmd_name;
    g_catch = &c;
    volatile bool threw = false;
    int save_try = g_try_depth;
    if (!setjmp(c.jb)) {
        g_try_depth++;
        exec_block(n->a);
        g_try_depth = save_try;
        g_catch = c.prev;
    } else {
        g_try_depth = save_try;
        g_catch = c.prev;
        threw = true;
        g_scope = save_scope;
        g_out = save_out;
        g_ea = save_ea;
        g_err_mode = save_err;
        g_depth = save_depth;
        g_cur = save_cur;
        g_cmd_name = save_cmd;
    }
    if (threw) {
        V rec = g_exc;
        bool handled = false;
        for (int i = 0; i + 1 < n->nkids; i += 2) {
            if (catch_matches(n->kids[i], rec)) {
                handled = true;
                V save_under = get_var("_");
                set_var("_", rec);
                if (n->d) {
                    // the finally block runs even if the catch block throws
                    Catch c2;
                    c2.prev = g_catch;
                    g_catch = &c2;
                    if (!setjmp(c2.jb)) {
                        exec_block(n->kids[i + 1]);
                        g_catch = c2.prev;
                    } else {
                        g_catch = c2.prev;
                        g_scope = save_scope;
                        g_out = save_out;
                        g_depth = save_depth;
                        V rec2 = g_exc;
                        int save_ctl = g_ctl;
                        g_ctl = CTL_NONE;
                        exec_block(n->d);
                        if (!g_ctl) g_ctl = save_ctl;
                        throw_rec(rec2);
                    }
                } else {
                    exec_block(n->kids[i + 1]);
                }
                set_var("_", save_under);
                break;
            }
        }
        if (!handled) {
            if (n->d) {
                int save_ctl = g_ctl;
                g_ctl = CTL_NONE;
                exec_block(n->d);
                if (!g_ctl) g_ctl = save_ctl;
            }
            throw_rec(rec);
        }
    }
    if (n->d) {
        int save_ctl = g_ctl;
        Str *save_label = g_ctl_label;
        g_ctl = CTL_NONE;
        exec_block(n->d);
        if (!g_ctl) g_ctl = save_ctl, g_ctl_label = save_label;
    }
}

static void set_category(V rec, const char *cat) {
    V ci;
    if (obj_get(rec.o, "CategoryInfo", &ci)) {
        obj_set(ci.o, "Category", vstr(cat));
        ci.o->tostr = str_c(cat);
    }
}

static void exec_throw(Node *n) {
    if (!n->a) {
        V cur = get_var("_");
        if (cur.t == V_OBJ && !strcmp(cur.o->type->s, "System.Management.Automation.ErrorRecord")) {
            cur.o->flags |= 1;
            throw_rec(cur);
        }
        throw_msg("System.Management.Automation.RuntimeException", "ScriptHalted");
    }
    V v = capture_node(n->a);
    if (v.t == V_OBJ && !strcmp(v.o->type->s, "System.Management.Automation.ErrorRecord")) {
        v.o->flags |= 1;
        throw_rec(v);
    }
    if (v.t == V_OBJ && (strstr(v.o->type->s, "Exception") || (v.o->cls && v.o->cls->base_name))) {
        V msg;
        if (!obj_get(v.o, "Message", &msg)) msg = vstr(v.o->type->s);
        if (!v.o->tostr) v.o->tostr = to_str(msg);
        V rec = make_error_rec(v, cstr(msg), vnull);
        set_category(rec, "OperationStopped");
        rec.o->flags |= 1;
        throw_rec(rec);
    }
    Str *msg = to_str(v);
    V exc = make_exception("System.Management.Automation.RuntimeException", msg->s);
    V rec = make_error_rec(exc, msg->s, v);
    set_category(rec, "OperationStopped");
    rec.o->flags |= 1;
    throw_rec(rec);
}

static void exec_stmt(Node *s) {
    g_cur = s;
    switch (s->type) {
    case N_PIPELINE: run_pipeline(s, g_out); return;
    case N_CHAIN: {
        exec_stmt(s->a);
        if (g_ctl) return;
        bool ok = g_last_ok;
        if ((s->op == '&' && ok) || (s->op == '|' && !ok)) exec_stmt(s->b);
        return;
    }
    case N_ASSIGN: eval(s); return;
    case N_INCDEC: incdec(s); return;
    case N_BLOCK: exec_block(s); return;
    case N_IF:
        for (int i = 0; i + 1 < s->nkids; i += 2) {
            if (cond_true(s->kids[i])) {
                exec_block(s->kids[i + 1]);
                return;
            }
            if (g_ctl) return;
        }
        if (s->d) exec_block(s->d);
        return;
    case N_WHILE:
        while (cond_true(s->a)) {
            if (g_ctl) return;
            exec_block(s->b);
            if (loop_ctl(s)) break;
        }
        return;
    case N_DO:
        for (;;) {
            exec_block(s->b);
            if (loop_ctl(s)) break;
            bool c = cond_true(s->a);
            if ((s->flags & 1) ? c : !c) break;
        }
        return;
    case N_FOR:
        if (s->a) {
            Sink *save = g_out;
            if (s->a->type == N_ASSIGN || s->a->type == N_INCDEC) exec_stmt(s->a);
            else g_out = save, exec_stmt(s->a);
        }
        for (;;) {
            if (s->b && !cond_true(s->b)) break;
            if (g_ctl) return;
            exec_block(s->d);
            if (loop_ctl(s)) break;
            if (s->c) {
                if (s->c->type == N_ASSIGN || s->c->type == N_INCDEC) exec_stmt(s->c);
                else capture_node(s->c);
            }
        }
        return;
    case N_FOREACH: exec_foreach(s); return;
    case N_SWITCH: exec_switch(s); return;
    case N_FUNCDEF: define_function(s->name, s->sb); return;
    case N_TRY: exec_try(s); return;
    case N_THROW: exec_throw(s); return;
    case N_RETURN:
        if (g_in_method) { // a class method returns exactly this value
            g_method_ret = s->a ? capture_node(s->a) : vvoid;
        } else if (s->a) {
            emit(capture_node(s->a));
        }
        g_ctl = CTL_RETURN;
        return;
    case N_BREAK:
    case N_CONTINUE:
        g_ctl = s->type == N_BREAK ? CTL_BREAK : CTL_CONTINUE;
        g_ctl_label = s->name;
        return;
    case N_EXIT:
        g_exit_code = s->a ? (int)to_int(eval(s->a)) : 0;
        g_ctl = CTL_EXIT;
        return;
    case N_CLASSDEF: return; // defined before the script runs
    case N_ENUMDEF: return;
    case N_NOP: return;
    default: {
        V v = eval(s);
        if (s->type == N_CAST && v.t == V_VOID) return;
        emit(v);
        if (s->type != N_INVOKE) g_last_ok = true;
        return;
    }
    }
}

// Classes, enums and functions are defined before the statements run (like PowerShell does for types).
static void predefine(Node *b) {
    if (!b) return;
    for (int i = 0; i < b->nkids; i++) {
        Node *s = b->kids[i];
        if (s->type == N_ENUMDEF) define_enum(s);
    }
    for (int i = 0; i < b->nkids; i++) {
        Node *s = b->kids[i];
        if (s->type == N_CLASSDEF) define_class(s->cls);
    }
}

static void show_error(V rec, const char *cmd);

// A runtime error outside any try ends only its statement: it is shown and the next one runs.
// throw, -ErrorAction Stop and $ErrorActionPreference = 'Stop' end the script instead.
static void exec_block(Node *b) {
    if (!b) return;
    for (int i = 0; i < b->nkids && !g_ctl; i++) {
        if (g_try_depth) {
            exec_stmt(b->kids[i]);
            continue;
        }
        Catch c;
        c.prev = g_catch;
        Scope *save_scope = g_scope;
        Sink *save_out = g_out;
        int save_ea = g_ea, save_err = g_err_mode, save_depth = g_depth;
        const char *save_cmd = g_cmd_name;
        bool save_im = g_in_method;
        g_catch = &c;
        if (!setjmp(c.jb)) {
            exec_stmt(b->kids[i]);
            g_catch = c.prev;
            continue;
        }
        g_catch = c.prev;
        V rec = g_exc;
        V exc;
        bool fatal = (rec.o->flags & 1) || !obj_get(rec.o, "Exception", &exc) || exc.t != V_OBJ ||
                     strstr(exc.o->type->s, "PipelineStopped") || strstr(exc.o->type->s, "ParseException");
        g_scope = save_scope;
        g_out = save_out;
        g_ea = save_ea;
        g_err_mode = save_err;
        g_depth = save_depth;
        g_cmd_name = save_cmd;
        g_in_method = save_im;
        if (!fatal && ea_pref() == EA_STOP) fatal = true;
        if (fatal) {
            rec.o->flags |= 1;
            throw_rec(rec);
        }
        arr_insert(g_errors, 0, rec);
        g_last_ok = false;
        show_error(rec, 0);
    }
}

// --- commands and pipelines ------------------------------------------------------------------

typedef struct {
    int kind; // 0: a value, 1: -Name
    Str *name;
    V v;
    bool has_val;
} RawArg;

typedef struct {
    Str *name; // canonical parameter name
    V v;
} NamedArg;

typedef struct Cmd Cmd;
typedef struct Builtin {
    const char *name;
    const char *aliases;  // space separated
    const char *switches; // switch parameters: "Recurse Force|f"
    const char *params;   // parameters that take a value: "Path|LiteralPath Filter"
    void (*fn)(Cmd *, int phase, V in);
} Builtin;
enum { PH_BEGIN, PH_PROCESS, PH_END };
enum { CK_BUILTIN, CK_FUNC, CK_EXTERNAL, CK_EXPR };

struct Cmd {
    Sink in; // feeds process()
    Sink *out;
    int kind;
    const Builtin *bi;
    Block *sb;
    Scope *scope, *caller_scope;
    bool dot, is_script;
    Str *script_path;
    Node *node, *expr;
    RawArg *raw;
    int nraw;
    V *pos; // builtin: positional arguments
    int npos;
    NamedArg *named; // builtin: named arguments
    int nnamed;
    Arr *input; // collected pipeline input
    bool got_input;
    void *st;    // builtin state
    V sv[4];     // builtin scratch values
    int64_t n1, n2, n3;
    Str *name; // the command as typed
    char *path;
    int ea; // -ErrorAction, or -1
    int err_mode;
    Sink *err_out;
    const char *err_path;
    Hash *bound;
    Arr *args_rest;
    bool stopped; // Select-Object -First has all it needs
    V this_obj;   // class methods: $this
    bool has_this;
    Class *cls; // class methods: the class (for static members)
};

static const Builtin builtins[];
static int nbuiltins;
static const Builtin *find_builtin(const char *name);

static volatile sig_atomic_t g_sigint;
static void check_interrupt(void) {
    if (g_sigint) {
        g_sigint = 0;
        throw_msg("System.Management.Automation.PipelineStoppedException", "The pipeline has been stopped.");
    }
}

// --- binding arguments ---

// Looks name up in a spec like "Path|LiteralPath Filter": the canonical name
// for an exact match (of a name or an alias), else for a unique prefix.
static const char *spec_lookup(const char *spec, const char *name, bool *ambiguous) {
    static char found[64];
    if (!spec) return 0;
    const char *prefix_hit = 0;
    int prefix_count = 0;
    char canon[64];
    const char *p = spec;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != ' ') e++;
        // the token p..e: canonical|alias|alias
        const char *bar = memchr(p, '|', e - p);
        int cl = (bar ? bar : e) - p;
        snprintf(canon, sizeof canon, "%.*s", cl, p);
        const char *q = p;
        bool first = true;
        while (q < e) {
            const char *qe = memchr(q, '|', e - q);
            if (!qe) qe = e;
            int len = qe - q;
            if ((int)strlen(name) == len && ieqn(name, q, len)) {
                snprintf(found, sizeof found, "%s", canon);
                return found;
            }
            if (first && (int)strlen(name) < len && ieqn(name, q, strlen(name))) {
                if (!prefix_hit || strcmp(prefix_hit, canon)) prefix_count++;
                static char hit[64];
                snprintf(hit, sizeof hit, "%s", canon);
                prefix_hit = hit;
            }
            first = false;
            q = qe + 1;
        }
        p = e;
    }
    if (prefix_count == 1) {
        snprintf(found, sizeof found, "%s", prefix_hit);
        return found;
    }
    if (prefix_count > 1 && ambiguous) *ambiguous = true;
    return 0;
}

static const char *common_switches = "Verbose|vb Debug|db WhatIf|wi Confirm|cf";
static const char *common_params =
    "ErrorAction|ea ErrorVariable|ev OutVariable|ov WarningAction|wa WarningVariable|wv InformationAction|infa "
    "InformationVariable|iv OutBuffer|ob PipelineVariable|pv ProgressAction|proga";

static int parse_ea(V v) {
    const char *s = cstr(v);
    if (ieq(s, "Stop") || ieq(s, "1")) return EA_STOP;
    if (ieq(s, "SilentlyContinue") || ieq(s, "0")) return EA_SILENT;
    if (ieq(s, "Ignore") || ieq(s, "4")) return EA_IGNORE;
    if (ieq(s, "Continue") || ieq(s, "2")) return EA_CONTINUE;
    return EA_CONTINUE;
}

__attribute__((noreturn)) static void bind_error(Cmd *c, const char *fmt, ...) {
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_cmd_name = c->name ? c->name->s : 0;
    throw_rec(make_error_rec(make_exception("System.Management.Automation.ParameterBindingException", buf),
                             "NamedParameterNotFound", vnull));
}

static void add_named(Cmd *c, const char *name, V v) {
    c->named = xrealloc(c->named, sizeof(NamedArg) * (c->nnamed + 1));
    c->named[c->nnamed].name = str_c(name);
    c->named[c->nnamed].v = v;
    c->nnamed++;
}

static void bind_builtin(Cmd *c) {
    const Builtin *bi = c->bi;
    c->pos = xmalloc(sizeof(V) * (c->nraw + 1));
    for (int i = 0; i < c->nraw; i++) {
        RawArg *r = &c->raw[i];
        if (r->kind == 0) {
            c->pos[c->npos++] = r->v;
            continue;
        }
        const char *n = r->name->s;
        bool amb = false;
        const char *sw = spec_lookup(bi->switches, n, &amb);
        const char *pa = sw ? 0 : spec_lookup(bi->params, n, &amb);
        if (!sw && !pa && !amb) {
            const char *csw = spec_lookup(common_switches, n, 0);
            const char *cpa = csw ? 0 : spec_lookup(common_params, n, 0);
            if (csw) {
                continue;
            }
            if (cpa) {
                V v = r->has_val ? r->v : (i + 1 < c->nraw && c->raw[i + 1].kind == 0 ? c->raw[++i].v : vnull);
                if (ieq(cpa, "ErrorAction")) c->ea = parse_ea(v);
                else if (ieq(cpa, "ErrorVariable")) add_named(c, "ErrorVariable", v);
                else if (ieq(cpa, "OutVariable")) add_named(c, "OutVariable", v);
                continue;
            }
        }
        if (amb) bind_error(c, "Parameter cannot be processed because the parameter name '%s' is ambiguous.", n);
        if (!sw && !pa) bind_error(c, "A parameter cannot be found that matches parameter name '%s'.", n);
        if (sw) {
            add_named(c, sw, r->has_val ? vbool(to_bool(r->v)) : vbool(true));
        } else {
            V v;
            if (r->has_val) v = r->v;
            else if (i + 1 < c->nraw && c->raw[i + 1].kind == 0) v = c->raw[++i].v;
            else bind_error(c, "Missing an argument for parameter '%s'. Specify a parameter of type 'System.Object' and try again.", pa);
            add_named(c, pa, v);
        }
    }
}

// Builtin argument access.
static V *barg(Cmd *c, const char *name) {
    for (int i = c->nnamed - 1; i >= 0; i--)
        if (ieq(c->named[i].name->s, name)) return &c->named[i].v;
    return 0;
}
static bool bsw(Cmd *c, const char *name) {
    V *v = barg(c, name);
    return v && to_bool(*v);
}
// A named argument, or else the i-th positional one.
static V *barg_pos(Cmd *c, const char *name, int i) {
    V *v = barg(c, name);
    if (v) return v;
    if (i >= 0 && i < c->npos) return &c->pos[i];
    return 0;
}

static V convert_param(Param *p, V v);

// Binds the arguments of a function or script to its parameters, in its scope.
static void bind_function(Cmd *c) {
    Block *b = c->sb;
    int np = b->nparams;
    bool bound[np + 1];
    memset(bound, 0, sizeof bound);
    Hash *psb = hash_new();
    Arr *rest = arr_new(4);
    V *posv = xmalloc(sizeof(V) * (c->nraw + 1));
    int npos = 0;
    for (int i = 0; i < c->nraw; i++) {
        RawArg *r = &c->raw[i];
        if (r->kind == 0) {
            posv[npos++] = r->v;
            continue;
        }
        const char *n = r->name->s;
        int hit = -1, nprefix = 0, prefix_hit = -1;
        for (int k = 0; k < np && hit < 0; k++) {
            Param *p = &b->params[k];
            if (ieq(p->name->s, n)) hit = k;
            for (int a = 0; a < p->naliases && hit < 0; a++)
                if (ieq(p->aliases[a]->s, n)) hit = k;
            if (hit < 0 && iprefix(n, p->name->s)) nprefix++, prefix_hit = k;
        }
        if (hit < 0 && nprefix == 1) hit = prefix_hit;
        if (hit < 0) {
            const char *cpa = spec_lookup(common_params, n, 0);
            const char *csw = spec_lookup(common_switches, n, 0);
            if ((cpa || csw) && (b->advanced || cpa)) {
                V v = vbool(true);
                if (cpa) v = r->has_val ? r->v : (i + 1 < c->nraw && c->raw[i + 1].kind == 0 ? c->raw[++i].v : vnull);
                if (cpa && ieq(cpa, "ErrorAction")) c->ea = parse_ea(v);
                if (csw && ieq(csw, "Verbose")) hash_sets(c->scope->vars, "VerbosePreference", vstr("Continue"));
                continue;
            }
            if (nprefix > 1) bind_error(c, "Parameter cannot be processed because the parameter name '%s' is ambiguous.", n);
            if (b->advanced) bind_error(c, "A parameter cannot be found that matches parameter name '%s'.", n);
            // a simple function gets unknown -names in $args
            V word = vstrf("-%s", n);
            arr_push(rest, word);
            if (r->has_val) arr_push(rest, r->v);
            continue;
        }
        Param *p = &b->params[hit];
        V v;
        if (p->is_switch) v = r->has_val ? vbool(to_bool(r->v)) : vbool(true);
        else if (r->has_val) v = r->v;
        else if (i + 1 < c->nraw && c->raw[i + 1].kind == 0) v = c->raw[++i].v;
        else bind_error(c, "Missing an argument for parameter '%s'. Specify a parameter of type '%s' and try again.",
                        p->name->s, p->type ? p->type->s : "System.Object");
        v = convert_param(p, v);
        hash_set(c->scope->vars, (V){.t = V_STR, .s = p->name}, v);
        hash_set(psb, (V){.t = V_STR, .s = p->name}, v);
        bound[hit] = true;
    }
    // positional arguments, in order of position
    int order[np + 1];
    int no = 0;
    for (int k = 0; k < np; k++)
        if (!b->params[k].is_switch && b->params[k].position >= 0) order[no++] = k;
    for (int x = 1; x < no; x++) // sort by position
        for (int y = x; y > 0 && b->params[order[y]].position < b->params[order[y - 1]].position; y--) {
            int t = order[y];
            order[y] = order[y - 1];
            order[y - 1] = t;
        }
    int pi = 0;
    for (int k = 0; k < no && pi < npos; k++) {
        int idx = order[k];
        if (bound[idx]) continue;
        if (b->params[idx].from_pipe && c->got_input && 0) continue;
        V v = convert_param(&b->params[idx], posv[pi++]);
        hash_set(c->scope->vars, (V){.t = V_STR, .s = b->params[idx].name}, v);
        hash_set(psb, (V){.t = V_STR, .s = b->params[idx].name}, v);
        bound[idx] = true;
    }
    for (; pi < npos; pi++) {
        if (b->advanced && b->nparams)
            bind_error(c, "A positional parameter cannot be found that accepts argument '%s'.", cstr(posv[pi]));
        arr_push(rest, posv[pi]);
    }
    // defaults (evaluated in the function's scope, in order)
    Scope *save = g_scope;
    g_scope = c->scope;
    for (int k = 0; k < np; k++) {
        if (bound[k]) continue;
        Param *p = &b->params[k];
        V v = vnull;
        if (p->is_switch) v = vbool(false);
        if (p->def) v = convert_param(p, capture_node(p->def));
        else if (p->type && !p->is_switch) {
            // typed parameters start at their type's default
            const char *t = p->type->s;
            if (ieq(t, "int") || ieq(t, "long") || ieq(t, "double") || ieq(t, "int32") || ieq(t, "int64"))
                v = ieq(t, "double") ? vdbl(0) : vint(0);
            else if (ieq(t, "string")) v = vstr("");
            else if (ieq(t, "bool")) v = vbool(false);
        }
        hash_set(c->scope->vars, (V){.t = V_STR, .s = p->name}, v);
    }
    g_scope = save;
    c->bound = psb;
    c->args_rest = rest;
    hash_sets(c->scope->vars, "PSBoundParameters", vhash(psb));
    hash_sets(c->scope->vars, "args", varr(rest));
}

// Mandatory parameters must be bound once pipeline input had its chance.
static void check_mandatory(Cmd *c, bool pipe_pending) {
    Block *b = c->sb;
    for (int k = 0; k < b->nparams; k++) {
        Param *p = &b->params[k];
        if (!p->mandatory) continue;
        if (hash_find(c->bound, (V){.t = V_STR, .s = p->name}) >= 0) continue;
        if (pipe_pending && (p->from_pipe || p->from_pipe_prop)) continue;
        bind_error(c, "Cannot process command because of one or more missing mandatory parameters: %s.", p->name->s);
    }
}

// --- running commands ---

static Block *load_script(const char *path, bool *ok);
static void run_external(Cmd *c);
static V cmdinfo_for(const char *name);

static void run_function_block(Cmd *c, Node *blk) {
    if (!blk) return;
    Scope *save = g_scope;
    Sink *save_out = g_out;
    int save_ea = g_ea;
    Scope *save_script = g_script;
    bool save_in_method = g_in_method;
    const char *save_cmd = g_cmd_name;
    g_cmd_name = 0;
    g_in_method = c->cls != 0;
    if (g_depth > 900) rt_error("The script failed due to call depth overflow.");
    g_depth++;
    g_scope = c->scope;
    g_out = c->out;
    if (c->is_script) g_script = c->scope;
    if (c->ea >= 0) g_ea = -1;
    exec_block(blk);
    g_depth--;
    g_scope = save;
    g_out = save_out;
    g_ea = save_ea;
    g_script = save_script;
    g_in_method = save_in_method;
    g_cmd_name = save_cmd;
    if (g_ctl == CTL_RETURN) g_ctl = CTL_NONE;
}

static void cmd_put(Sink *s, V v);

static void cmd_begin(Cmd *c) {
    switch (c->kind) {
    case CK_BUILTIN: {
        bind_builtin(c);
        int save_ea = g_ea;
        if (c->ea >= 0) g_ea = c->ea;
        const char *save_name = g_cmd_name;
        g_cmd_name = c->bi->name;
        Sink *save_out = g_out;
        g_out = c->out;
        c->bi->fn(c, PH_BEGIN, vnull);
        g_out = save_out;
        g_ea = save_ea;
        g_cmd_name = save_name;
        break;
    }
    case CK_FUNC: {
        c->caller_scope = g_scope;
        c->scope = c->dot ? g_scope : scope_new(g_scope);
        if (c->has_this) hash_sets(c->scope->vars, "this", c->this_obj);
        if (c->is_script) {
            const char *path = c->script_path->s;
            char dir[PATH_MAX];
            snprintf(dir, sizeof dir, "%s", path);
            char *sl = strrchr(dir, '/');
            if (sl) *sl = 0;
            if (!dir[0] || !sl) snprintf(dir, sizeof dir, "%s", "."), (void)0;
            char full[PATH_MAX];
            if (!realpath(dir, full)) snprintf(full, sizeof full, "%s", dir);
            hash_sets(c->scope->vars, "PSScriptRoot", vstr(full));
            char fp[PATH_MAX];
            if (!realpath(path, fp)) snprintf(fp, sizeof fp, "%s", path);
            hash_sets(c->scope->vars, "PSCommandPath", vstr(fp));
        }
        Obj *mi = obj_new("System.Management.Automation.InvocationInfo");
        obj_set(mi, "MyCommand", vstr(c->sb->name ? c->sb->name->s : c->is_script ? c->script_path->s : ""));
        obj_set(mi, "InvocationName", c->name ? (V){.t = V_STR, .s = c->name} : vstr(""));
        obj_set(mi, "ScriptName", vstr(c->is_script ? c->script_path->s : ""));
        hash_sets(c->scope->vars, "MyInvocation", vobj(mi));
        Scope *save = g_scope;
        g_scope = c->scope;
        bind_function(c);
        g_scope = save;
        if (c->ea >= 0) {
            static const char *names[] = {"Continue", "SilentlyContinue", "Stop", "Ignore"};
            hash_sets(c->scope->vars, "ErrorActionPreference", vstr(names[c->ea]));
        }
        bool pipe_param = false;
        for (int k = 0; k < c->sb->nparams; k++)
            if (c->sb->params[k].from_pipe || c->sb->params[k].from_pipe_prop) pipe_param = true;
        check_mandatory(c, pipe_param && c->node && c->node->nkids >= 0 && c->in.put && c->n3);
        // classes and enums inside the function
        predefine(c->sb->begin);
        predefine(c->sb->end);
        run_function_block(c, c->sb->begin);
        break;
    }
    default: break;
    }
}

static void cmd_process(Cmd *c, V v) {
    c->got_input = true;
    switch (c->kind) {
    case CK_BUILTIN: {
        int save_ea = g_ea;
        if (c->ea >= 0) g_ea = c->ea;
        const char *save_name = g_cmd_name;
        g_cmd_name = c->bi->name;
        Sink *save_out = g_out;
        g_out = c->out;
        c->bi->fn(c, PH_PROCESS, v);
        g_out = save_out;
        g_ea = save_ea;
        g_cmd_name = save_name;
        break;
    }
    case CK_FUNC:
        if (c->sb->process) {
            hash_sets(c->scope->vars, "_", v);
            for (int k = 0; k < c->sb->nparams; k++) {
                Param *p = &c->sb->params[k];
                if (hash_find(c->bound, (V){.t = V_STR, .s = p->name}) >= 0 && !p->from_pipe && !p->from_pipe_prop)
                    continue;
                if (p->from_pipe) {
                    hash_set(c->scope->vars, (V){.t = V_STR, .s = p->name}, convert_param(p, v));
                } else if (p->from_pipe_prop) {
                    V pv = get_member(v, (V){.t = V_STR, .s = p->name}, false);
                    for (int a = 0; is_nullish(pv) && a < p->naliases; a++)
                        pv = get_member(v, (V){.t = V_STR, .s = p->aliases[a]}, false);
                    if (!is_nullish(pv)) hash_set(c->scope->vars, (V){.t = V_STR, .s = p->name}, convert_param(p, pv));
                }
            }
            run_function_block(c, c->sb->process);
        } else {
            if (!c->input) c->input = arr_new(8);
            arr_push(c->input, v);
        }
        break;
    case CK_EXTERNAL:
        if (!c->input) c->input = arr_new(8);
        arr_push(c->input, v);
        break;
    default: break;
    }
}

static void cmd_end(Cmd *c) {
    switch (c->kind) {
    case CK_BUILTIN: {
        int save_ea = g_ea;
        if (c->ea >= 0) g_ea = c->ea;
        const char *save_name = g_cmd_name;
        g_cmd_name = c->bi->name;
        Sink *save_out = g_out;
        g_out = c->out;
        c->bi->fn(c, PH_END, vnull);
        g_out = save_out;
        g_ea = save_ea;
        g_cmd_name = save_name;
        break;
    }
    case CK_FUNC:
        // a process block runs once when the command gets no pipeline input
        if (c->sb->process && !c->got_input && !c->n3) {
            check_mandatory(c, false);
            hash_sets(c->scope->vars, "_", vnull);
            run_function_block(c, c->sb->process);
            if (g_ctl && g_ctl != CTL_RETURN) break;
        }
        hash_sets(c->scope->vars, "input", varr(c->input ? c->input : arr_new(0)));
        if (!c->sb->process && c->input && c->input->n) {
            // a function without a process block still binds pipeline input to its parameter
            for (int k = 0; k < c->sb->nparams; k++) {
                Param *p = &c->sb->params[k];
                if (p->from_pipe && hash_find(c->bound, (V){.t = V_STR, .s = p->name}) < 0)
                    hash_set(c->scope->vars, (V){.t = V_STR, .s = p->name},
                             convert_param(p, c->input->n == 1 ? c->input->v[0] : varr(c->input)));
            }
        }
        if (c->sb->is_filter) break;
        run_function_block(c, c->sb->end);
        break;
    case CK_EXTERNAL: run_external(c); break;
    case CK_EXPR: {
        Sink *save = g_out;
        g_out = c->out;
        V v = eval(c->expr);
        emit(v);
        g_out = save;
        break;
    }
    }
}

static void cmd_put(Sink *s, V v) {
    Cmd *c = (Cmd *)s;
    if (c->stopped) return;
    check_interrupt();
    int save_mode = g_err_mode;
    Sink *save_eo = g_err_out;
    if (c->err_mode) g_err_mode = c->err_mode, g_err_out = c->err_out;
    cmd_process(c, v);
    g_err_mode = save_mode;
    g_err_out = save_eo;
}

static bool is_executable(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// Finds a program in $PATH.
static char *find_in_path(const char *name) {
    if (strchr(name, '/')) return is_executable(name) ? xstrdup(name) : 0;
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/bin:/usr/bin";
    char buf[PATH_MAX];
    while (*path) {
        const char *e = strchr(path, ':');
        int n = e ? e - path : (int)strlen(path);
        snprintf(buf, sizeof buf, "%.*s/%s", n, path, name);
        if (is_executable(buf)) return xstrdup(buf);
        if (!e) break;
        path = e + 1;
    }
    return 0;
}

static Str *resolve_alias(Str *name) {
    V a;
    for (int i = 0; i < 8 && hash_get(g_aliases, (V){.t = V_STR, .s = name}, &a); i++) name = to_str(a);
    return name;
}

static void raw_push(Cmd *c, int kind, Str *name, V v, bool has_val) {
    c->raw = xrealloc(c->raw, sizeof(RawArg) * (c->nraw + 1));
    c->raw[c->nraw++] = (RawArg){kind, name, v, has_val};
}

static void eval_args(Cmd *c, Node *cmd) {
    for (int i = 0; i < cmd->nkids; i++) {
        Node *a = cmd->kids[i];
        if (a->flags & ARG_PARAM) {
            V v = vnull;
            bool hv = (a->flags & ARG_HASVAL) != 0;
            if (hv) v = eval(a->a);
            raw_push(c, 1, a->name, v.t == V_VOID ? vnull : v, hv);
        } else if (a->flags & ARG_SPLAT) {
            V s = get_var(a->a->name->s);
            if (s.t == V_HASH) {
                for (int k = 0; k < s.h->n; k++) raw_push(c, 1, to_str(s.h->k[k]), s.h->v[k], true);
            } else if (s.t == V_ARR) {
                for (int k = 0; k < s.a->n; k++) raw_push(c, 0, 0, s.a->v[k], false);
            } else if (!is_nullish(s)) {
                raw_push(c, 0, 0, s, false);
            }
        } else {
            V v = eval(a->a);
            raw_push(c, 0, 0, v.t == V_VOID ? vnull : v, false);
        }
    }
}

static Cmd *cmd_new(void) {
    Cmd *c = xcalloc(1, sizeof(Cmd));
    c->in.put = cmd_put;
    c->ea = -1;
    return c;
}

__attribute__((noreturn)) static void not_found(const char *name) {
    V exc = make_exception("System.Management.Automation.CommandNotFoundException", "");
    char msg[600];
    snprintf(msg, sizeof msg,
             "The term '%s' is not recognized as a name of a cmdlet, function, script file, or executable program.\n"
             "Check the spelling of the name, or if a path was included, verify that the path is correct and try again.",
             name);
    obj_set(exc.o, "Message", vstr(msg));
    exc.o->tostr = str_c(msg);
    g_cmd_name = 0;
    throw_rec(make_error_rec(exc, "CommandNotFoundException", vstr(name)));
}

// Sets up the command a name stands for.
static void resolve_command(Cmd *c, V target, bool call_op) {
    if (target.t == V_SB) {
        c->kind = CK_FUNC;
        c->sb = target.sb;
        c->name = str_c("<ScriptBlock>");
        return;
    }
    if (target.t == V_OBJ && !strcmp(target.o->type->s, "System.Management.Automation.CommandInfo")) {
        V n;
        obj_get(target.o, "Name", &n);
        target = n;
    }
    Str *name = to_str(target);
    c->name = name;
    if (!call_op || !strchr(name->s, '/')) {
        Str *real = resolve_alias(name);
        V f;
        const char *nm = real->s;
        const char *bs = strrchr(nm, '\\'); // Microsoft.PowerShell.Utility\Write-Output
        if (bs && !strchr(nm, '/')) nm = bs + 1;
        if (hash_gets(g_funcs, nm, &f)) {
            c->kind = CK_FUNC;
            c->sb = f.sb;
            return;
        }
        const Builtin *bi = find_builtin(nm);
        if (bi) {
            c->kind = CK_BUILTIN;
            c->bi = bi;
            return;
        }
        name = real;
    }
    const char *n = name->s;
    int len = name->len;
    if (len > 4 && ieq(n + len - 4, ".ps1")) {
        char *path = find_in_path(n);
        if (!path && strchr(n, '/') == 0) {
            // a script in the current directory needs ./ in PowerShell
            if (is_executable(n)) not_found(n);
        }
        if (!path) not_found(n);
        bool ok;
        Block *b = load_script(path, &ok);
        if (!ok) throw_rec(g_exc);
        c->kind = CK_FUNC;
        c->sb = b;
        c->is_script = true;
        c->script_path = str_c(path);
        return;
    }
    char *path = find_in_path(n);
    if (!path && !strchr(n, '/')) {
        // "foo" may be foo.ps1 on the PATH
        char tmp[PATH_MAX];
        snprintf(tmp, sizeof tmp, "%s.ps1", n);
        char *p2 = find_in_path(tmp);
        if (p2) {
            bool ok;
            Block *b = load_script(p2, &ok);
            if (!ok) throw_rec(g_exc);
            c->kind = CK_FUNC;
            c->sb = b;
            c->is_script = true;
            c->script_path = str_c(p2);
            return;
        }
    }
    if (!path) not_found(n);
    c->kind = CK_EXTERNAL;
    c->path = path;
}

static Cmd *make_cmd(Node *n) {
    Cmd *c = cmd_new();
    c->node = n;
    if (n->type != N_COMMAND) {
        c->kind = CK_EXPR;
        c->expr = n;
        return c;
    }
    if (n->op == 'E') {
        c->kind = CK_EXPR;
        c->expr = n->a;
        return c;
    }
    g_cur = n;
    V target = eval(n->a);
    resolve_command(c, target, n->op == '&' || n->op == '.');
    c->dot = n->op == '.';
    eval_args(c, n);
    c->err_mode = n->err_mode;
    if (n->err_mode == 3) c->err_path = cstr(eval(n->err_file));
    return c;
}

static void write_text_file(const char *path, Arr *items, bool append);

static void file_put(Sink *s, V v) { collect_put(s, v); }

static void run_pipeline(Node *pl, Sink *out) {
    int n = pl->nkids;
    Cmd *cmds[n];
    g_last_ok = true;
    for (int i = 0; i < n; i++) {
        cmds[i] = make_cmd(pl->kids[i]);
        cmds[i]->n3 = i > 0; // gets pipeline input
    }
    CollectSink *file_sink = 0;
    const char *file_path = 0;
    bool file_append = false;
    for (int i = 0; i < n; i++) {
        Cmd *c = cmds[i];
        c->out = i + 1 < n ? &cmds[i + 1]->in : out;
        Node *cn = pl->kids[i];
        if (cn->type == N_COMMAND && cn->out_file) {
            if (cn->out_file->type == N_CONST && cn->out_file->v.t == V_NULL) {
                c->out = &g_null_sink;
            } else {
                file_sink = collector();
                file_sink->base.put = file_put;
                file_path = xstrdup(cstr(eval(cn->out_file)));
                file_append = cn->out_append;
                c->out = &file_sink->base;
            }
        }
        if (c->err_mode == 2) c->err_out = c->out;
    }
    for (int i = 0; i < n; i++) {
        int save_mode = g_err_mode;
        Sink *save_eo = g_err_out;
        if (cmds[i]->err_mode) g_err_mode = cmds[i]->err_mode, g_err_out = cmds[i]->err_out;
        g_cur = pl->kids[i];
        cmd_begin(cmds[i]);
        g_err_mode = save_mode;
        g_err_out = save_eo;
        if (g_ctl) return;
    }
    for (int i = 0; i < n; i++) {
        int save_mode = g_err_mode;
        Sink *save_eo = g_err_out;
        if (cmds[i]->err_mode) g_err_mode = cmds[i]->err_mode, g_err_out = cmds[i]->err_out;
        g_cur = pl->kids[i];
        cmd_end(cmds[i]);
        g_err_mode = save_mode;
        g_err_out = save_eo;
        if (g_ctl) break;
    }
    if (file_sink) write_text_file(file_path, file_sink->a, file_append);
}

// Runs a script block or function with arguments, sending its output to out.
static void invoke_block(Block *b, RawArg *raw, int nraw, Sink *out, bool dot, V *this_obj, Class *cls) {
    Cmd *c = cmd_new();
    c->kind = CK_FUNC;
    c->sb = b;
    c->raw = raw;
    c->nraw = nraw;
    c->dot = dot;
    c->out = out;
    c->name = b->name ? b->name : str_c("<ScriptBlock>");
    if (this_obj) c->this_obj = *this_obj, c->has_this = true;
    c->cls = cls;
    cmd_begin(c);
    if (g_ctl && g_ctl != CTL_RETURN) return;
    cmd_end(c);
}

static Arr *invoke_block_args(Block *b, V *args, int nargs, V *this_obj, Class *cls) {
    RawArg raw[nargs + 1];
    for (int i = 0; i < nargs; i++) raw[i] = (RawArg){0, 0, args[i], false};
    CollectSink *col = collector();
    RawArg *heap = xmalloc(sizeof(RawArg) * (nargs + 1));
    memcpy(heap, raw, sizeof(RawArg) * nargs);
    invoke_block(b, heap, nargs, &col->base, false, this_obj, cls);
    return col->a;
}

// Runs a script block in the current scope with $_ (and $args) set; returns its output.
static V call_block_value(Block *b, V *args, int nargs, V *under) {
    V save_under = vnull, save_args = vnull;
    bool had_under = under && hash_gets(g_scope->vars, "_", &save_under);
    bool had_args = nargs && hash_gets(g_scope->vars, "args", &save_args);
    if (under) hash_sets(g_scope->vars, "_", *under);
    if (nargs) {
        Arr *a = arr_new(nargs);
        for (int i = 0; i < nargs; i++) arr_push(a, args[i]);
        hash_sets(g_scope->vars, "args", varr(a));
    }
    // a script block with a param() block binds its arguments in a child scope
    Arr *r;
    const char *save_cmd = g_cmd_name;
    g_cmd_name = 0;
    if (b->has_params && b->nparams) {
        V vals[nargs + 1];
        for (int i = 0; i < nargs; i++) vals[i] = args[i];
        int k = nargs;
        if (!nargs && under) vals[k++] = *under;
        r = invoke_block_args(b, vals, k, 0, 0);
    } else {
        r = capture_block(b->end ? b->end : b->process);
        if (g_ctl == CTL_RETURN) g_ctl = CTL_NONE;
    }
    g_cmd_name = save_cmd;
    if (under) {
        if (had_under) hash_sets(g_scope->vars, "_", save_under);
        else hash_remove(g_scope->vars, vstr("_"));
    }
    if (nargs) {
        if (had_args) hash_sets(g_scope->vars, "args", save_args);
        else hash_remove(g_scope->vars, vstr("args"));
    }
    return collapse(r);
}

// --- native programs ---

static void host_flush(void);
static Str *format_for_native(V v);

static void run_external(Cmd *c) {
    int argc = 1;
    char **argv = xmalloc(sizeof(char *) * (c->nraw * 4 + 2));
    const char *base = strrchr(c->path, '/');
    argv[0] = xstrdup(c->name && !strchr(c->name->s, '/') ? c->name->s : (base ? base + 1 : c->path));
    for (int i = 0; i < c->nraw; i++) {
        RawArg *r = &c->raw[i];
        if (r->kind == 1) {
            if (r->has_val) argv[argc++] = xstrdup(cstr(vstrf("-%s:%s", r->name->s, cstr(r->v))));
            else argv[argc++] = xstrdup(cstr(vstrf("-%s", r->name->s)));
            continue;
        }
        if (r->v.t == V_ARR) {
            argv = xrealloc(argv, sizeof(char *) * (argc + r->v.a->n + c->nraw * 4 + 2));
            for (int k = 0; k < r->v.a->n; k++) argv[argc++] = xstrdup(cstr(r->v.a->v[k]));
        } else {
            argv[argc++] = xstrdup(cstr(r->v));
        }
    }
    argv[argc] = 0;
    bool to_host = c->out == g_host;
    if (to_host) host_flush();
    fflush(stdout);
    fflush(stderr);
    int in_pipe[2] = {-1, -1}, out_pipe[2] = {-1, -1};
    if (c->input && pipe(in_pipe) < 0) rt_error("pipe: %s", strerror(errno));
    if (!to_host && pipe(out_pipe) < 0) rt_error("pipe: %s", strerror(errno));
    pid_t pid = fork();
    if (pid < 0) rt_error("Cannot run %s: %s", c->path, strerror(errno));
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        if (c->input) {
            dup2(in_pipe[0], 0);
            close(in_pipe[0]);
            close(in_pipe[1]);
        }
        if (!to_host) {
            dup2(out_pipe[1], 1);
            close(out_pipe[0]);
            close(out_pipe[1]);
        }
        int mode = c->err_mode ? c->err_mode : g_err_mode;
        if (mode == 1) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) dup2(fd, 2), close(fd);
        } else if (mode == 2) {
            dup2(1, 2);
        } else if (mode == 3 && c->err_path) {
            int fd = open(c->err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) dup2(fd, 2), close(fd);
        }
        execv(c->path, argv);
        fprintf(stderr, "pwsh: %s: %s\n", c->path, strerror(errno));
        _exit(127);
    }
    pid_t writer = -1;
    if (c->input) {
        close(in_pipe[0]);
        // a separate process writes the input, so a full output pipe cannot block us
        writer = fork();
        if (writer == 0) {
            if (!to_host) close(out_pipe[0]);
            SB b = {0};
            for (int i = 0; i < c->input->n; i++) {
                Str *s = format_for_native(c->input->v[i]);
                sb_putn(&b, s->s, s->len);
                sb_putc(&b, '\n');
            }
            int off = 0;
            while (off < b.len) {
                ssize_t w = write(in_pipe[1], b.s + off, b.len - off);
                if (w <= 0) break;
                off += w;
            }
            _exit(0);
        }
        close(in_pipe[1]);
    }
    if (!to_host) {
        close(out_pipe[1]);
        SB line = {0};
        char buf[4096];
        for (;;) {
            ssize_t r = read(out_pipe[0], buf, sizeof buf);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            for (ssize_t i = 0; i < r; i++) {
                if (buf[i] == '\n') {
                    if (line.len && line.s[line.len - 1] == '\r') line.len--;
                    c->out->put(c->out, vstrn(line.s ? line.s : "", line.len));
                    line.len = 0;
                } else {
                    sb_putc(&line, buf[i]);
                }
            }
        }
        if (line.len) c->out->put(c->out, vstrn(line.s, line.len));
        close(out_pipe[0]);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (writer > 0)
        while (waitpid(writer, 0, 0) < 0 && errno == EINTR) {
        }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    g_last_exit = code;
    hash_sets(g_global->vars, "LASTEXITCODE", vint(code));
    g_last_ok = code == 0;
}

// --- functions and scripts ---

static void define_function(Str *name, Block *b) {
    const char *n = name->s;
    if (ieqn(n, "global:", 7) || ieqn(n, "script:", 7)) n += 7;
    else if (ieqn(n, "function:", 9)) n += 9;
    hash_sets(g_funcs, n, (V){.t = V_SB, .sb = b});
}

static Hash *g_script_cache;

static Block *parse_source(Source *src, bool *ok);

static char *read_file(const char *path, int *len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        close(fd);
        errno = EISDIR;
        return 0;
    }
    SB b = {0};
    char buf[8192];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        sb_putn(&b, buf, r);
    }
    close(fd);
    *len = b.len;
    if (!b.s) b.s = xstrdup("");
    // skip a UTF-8 byte order mark
    if (b.len >= 3 && (unsigned char)b.s[0] == 0xEF && (unsigned char)b.s[1] == 0xBB && (unsigned char)b.s[2] == 0xBF) {
        memmove(b.s, b.s + 3, b.len - 2);
        *len -= 3;
    }
    return b.s;
}

static Block *load_script(const char *path, bool *ok) {
    *ok = true;
    char full[PATH_MAX];
    if (!realpath(path, full)) snprintf(full, sizeof full, "%s", path);
    struct stat st;
    V cached;
    if (stat(full, &st) == 0 && g_script_cache && hash_gets(g_script_cache, full, &cached)) {
        V mt;
        if (hash_gets(g_script_cache, cstr(vstrf("%s\1mtime", full)), &mt) && mt.i == (int64_t)st.st_mtime)
            return cached.sb;
    }
    int len;
    char *text = read_file(path, &len);
    if (!text) {
        *ok = false;
        g_exc = make_error_rec(make_exception("System.IO.FileNotFoundException", strerror(errno)), "FileNotFound", vnull);
        return 0;
    }
    Source *src = xcalloc(1, sizeof(Source));
    src->name = xstrdup(full);
    src->text = text;
    src->len = len;
    Block *b = parse_source(src, ok);
    if (!*ok) return 0;
    if (!g_script_cache) g_script_cache = hash_new();
    hash_sets(g_script_cache, full, (V){.t = V_SB, .sb = b});
    hash_sets(g_script_cache, cstr(vstrf("%s\1mtime", full)), vint((int64_t)st.st_mtime));
    return b;
}

// --- types -----------------------------------------------------------------------------------

enum {
    TK_OBJECT, TK_INT, TK_LONG, TK_DOUBLE, TK_DECIMAL, TK_FLOAT, TK_BYTE, TK_SBYTE, TK_SHORT, TK_USHORT, TK_UINT,
    TK_ULONG, TK_BIGINT, TK_STRING, TK_CHAR, TK_BOOL, TK_ARRAY, TK_SYSARRAY, TK_HASHTABLE, TK_ORDERED, TK_PSOBJECT,
    TK_PSCUSTOM, TK_DATETIME, TK_TIMESPAN, TK_SCRIPTBLOCK, TK_REGEX, TK_MATH, TK_CONVERT, TK_ENV, TK_FILE, TK_PATH,
    TK_DIRECTORY, TK_ARRAYLIST, TK_LIST, TK_DICT, TK_HASHSET, TK_QUEUE, TK_STACK, TK_SBUILDER, TK_STOPWATCH,
    TK_RANDOM, TK_GUID, TK_VOID, TK_TYPE, TK_SWITCH, TK_REF, TK_CONSOLE, TK_ENCODING, TK_EXCEPTION, TK_CLASS,
    TK_ENUM, TK_FILEINFO, TK_DIRINFO, TK_ERRORRECORD, TK_VERSION, TK_ENUMSTATIC, TK_THREAD, TK_VALUETYPE,
    TK_MATCH, TK_OTHER
};

struct TypeInfo {
    int kind;
    Str *full;  // System.Int32
    Str *name;  // Int32
    Class *cls; // TK_CLASS / TK_ENUM
    TypeInfo *elem; // array element type (or generic argument)
    bool is_array;
};

static const struct {
    const char *names; // without "System."
    int kind;
    const char *full;
} type_table[] = {
    {"int|int32", TK_INT, "System.Int32"},
    {"long|int64", TK_LONG, "System.Int64"},
    {"double", TK_DOUBLE, "System.Double"},
    {"decimal", TK_DECIMAL, "System.Decimal"},
    {"float|single", TK_FLOAT, "System.Single"},
    {"byte", TK_BYTE, "System.Byte"},
    {"sbyte", TK_SBYTE, "System.SByte"},
    {"short|int16", TK_SHORT, "System.Int16"},
    {"ushort|uint16", TK_USHORT, "System.UInt16"},
    {"uint|uint32", TK_UINT, "System.UInt32"},
    {"ulong|uint64", TK_ULONG, "System.UInt64"},
    {"bigint|numerics.biginteger", TK_BIGINT, "System.Numerics.BigInteger"},
    {"string", TK_STRING, "System.String"},
    {"char", TK_CHAR, "System.Char"},
    {"bool|boolean", TK_BOOL, "System.Boolean"},
    {"array", TK_SYSARRAY, "System.Array"},
    {"object", TK_OBJECT, "System.Object"},
    {"valuetype", TK_VALUETYPE, "System.ValueType"},
    {"hashtable|collections.hashtable", TK_HASHTABLE, "System.Collections.Hashtable"},
    {"ordered|collections.specialized.ordereddictionary", TK_ORDERED, "System.Collections.Specialized.OrderedDictionary"},
    {"psobject|management.automation.psobject", TK_PSOBJECT, "System.Management.Automation.PSObject"},
    {"pscustomobject|management.automation.pscustomobject", TK_PSCUSTOM, "System.Management.Automation.PSCustomObject"},
    {"datetime", TK_DATETIME, "System.DateTime"},
    {"timespan", TK_TIMESPAN, "System.TimeSpan"},
    {"scriptblock|management.automation.scriptblock", TK_SCRIPTBLOCK, "System.Management.Automation.ScriptBlock"},
    {"regex|text.regularexpressions.regex", TK_REGEX, "System.Text.RegularExpressions.Regex"},
    {"text.regularexpressions.match", TK_MATCH, "System.Text.RegularExpressions.Match"},
    {"math", TK_MATH, "System.Math"},
    {"convert", TK_CONVERT, "System.Convert"},
    {"environment", TK_ENV, "System.Environment"},
    {"io.file", TK_FILE, "System.IO.File"},
    {"io.path", TK_PATH, "System.IO.Path"},
    {"io.directory", TK_DIRECTORY, "System.IO.Directory"},
    {"collections.arraylist", TK_ARRAYLIST, "System.Collections.ArrayList"},
    {"collections.generic.list", TK_LIST, "System.Collections.Generic.List"},
    {"collections.generic.dictionary", TK_DICT, "System.Collections.Generic.Dictionary"},
    {"collections.generic.sorteddictionary", TK_DICT, "System.Collections.Generic.SortedDictionary"},
    {"collections.generic.hashset", TK_HASHSET, "System.Collections.Generic.HashSet"},
    {"collections.generic.queue|collections.queue", TK_QUEUE, "System.Collections.Generic.Queue"},
    {"collections.generic.stack|collections.stack", TK_STACK, "System.Collections.Generic.Stack"},
    {"text.stringbuilder", TK_SBUILDER, "System.Text.StringBuilder"},
    {"diagnostics.stopwatch", TK_STOPWATCH, "System.Diagnostics.Stopwatch"},
    {"random", TK_RANDOM, "System.Random"},
    {"guid", TK_GUID, "System.Guid"},
    {"void", TK_VOID, "System.Void"},
    {"type|runtimetype", TK_TYPE, "System.RuntimeType"},
    {"switch|management.automation.switchparameter", TK_SWITCH, "System.Management.Automation.SwitchParameter"},
    {"ref|management.automation.psreference", TK_REF, "System.Management.Automation.PSReference"},
    {"console", TK_CONSOLE, "System.Console"},
    {"text.encoding", TK_ENCODING, "System.Text.Encoding"},
    {"io.fileinfo", TK_FILEINFO, "System.IO.FileInfo"},
    {"io.directoryinfo", TK_DIRINFO, "System.IO.DirectoryInfo"},
    {"management.automation.errorrecord", TK_ERRORRECORD, "System.Management.Automation.ErrorRecord"},
    {"version", TK_VERSION, "System.Version"},
    {"enum", TK_ENUMSTATIC, "System.Enum"},
    {"threading.thread", TK_THREAD, "System.Threading.Thread"},
    {0, 0, 0},
};

static Hash *g_types; // cache: lower-case name -> V_TYPE

static TypeInfo *type_new(int kind, const char *full) {
    TypeInfo *t = xcalloc(1, sizeof(TypeInfo));
    t->kind = kind;
    t->full = str_c(full);
    const char *dot = strrchr(full, '.');
    t->name = str_c(dot ? dot + 1 : full);
    return t;
}

static V vtype(TypeInfo *t) { return (V){.t = V_TYPE, .ty = t}; }

// Resolves a type name like int, System.String, string[], List[int] or a class.
static V make_type(const char *name, bool must) {
    char key[256];
    snprintf(key, sizeof key, "%s", name);
    for (char *k = key; *k; k++) *k = lower(*k);
    V cached;
    if (g_types && hash_gets(g_types, key, &cached)) return cached;
    TypeInfo *t = 0;
    int len = strlen(name);
    if (len > 2 && name[len - 1] == ']' && name[len - 2] == '[') {
        char base[256];
        snprintf(base, sizeof base, "%.*s", len - 2, name);
        V e = make_type(base, must);
        if (e.t != V_TYPE) return e;
        t = type_new(TK_ARRAY, cstr(vstrf("%s[]", e.ty->full->s)));
        t->elem = e.ty;
        t->is_array = true;
    } else {
        const char *n = strip_system(name);
        char base[256];
        snprintf(base, sizeof base, "%s", n);
        char *gen = strchr(base, '[');
        TypeInfo *garg = 0;
        if (gen) { // generic: List[string]
            char arg[200];
            snprintf(arg, sizeof arg, "%s", gen + 1);
            int al = strlen(arg);
            if (al && arg[al - 1] == ']') arg[al - 1] = 0;
            char *comma = strchr(arg, ',');
            if (comma && ieqn(base, "collections.generic.dictionary", 30)) *comma = 0;
            *gen = 0;
            while (*arg && arg[strlen(arg) - 1] == ' ') arg[strlen(arg) - 1] = 0;
            V g = make_type(arg[0] == '[' ? arg + 1 : arg, false);
            if (g.t == V_TYPE) garg = g.ty;
        }
        // a class or enum defined by the script
        V cls;
        if (g_classes && hash_gets(g_classes, base, &cls)) {
            hash_sets(g_types, key, cls);
            return cls;
        }
        for (int i = 0; type_table[i].names && !t; i++) {
            const char *p = type_table[i].names;
            while (*p) {
                const char *e = strchr(p, '|');
                int l = e ? e - p : (int)strlen(p);
                if ((int)strlen(base) == l && ieqn(base, p, l)) {
                    char full[300];
                    if (gen && garg) snprintf(full, sizeof full, "%s[%s]", type_table[i].full, garg->full->s);
                    else snprintf(full, sizeof full, "%s", type_table[i].full);
                    t = type_new(type_table[i].kind, full);
                    t->elem = garg;
                    break;
                }
                if (!e) break;
                p = e + 1;
            }
        }
        if (!t) {
            int bl = strlen(base);
            if (bl >= 9 && ieq(base + bl - 9, "Exception")) {
                char full[300];
                snprintf(full, sizeof full, "System.%s", base);
                // keep the casing of well-known names
                for (int i = 0; exc_parents[i][0]; i++)
                    if (ieq(exc_parents[i][0], base)) snprintf(full, sizeof full, "System.%s", exc_parents[i][0]);
                if (ieq(base, "Exception")) snprintf(full, sizeof full, "System.Exception");
                t = type_new(TK_EXCEPTION, full);
            }
        }
    }
    if (!t) {
        if (must)
            throw_msg("System.Management.Automation.RuntimeException", "Unable to find type [%s].", name);
        return vnull;
    }
    V v = vtype(t);
    if (!g_types) g_types = hash_new();
    hash_sets(g_types, key, v);
    return v;
}

static Str *type_name_of(V v) { return v.ty->full; }

// The type of a value (GetType()).
static V type_of(V v) {
    switch (v.t) {
    case V_BOOL: return make_type("bool", true);
    case V_INT: return make_type(v.i >= INT32_MIN && v.i <= INT32_MAX ? "int" : "long", true);
    case V_DBL: return make_type("double", true);
    case V_STR: return make_type("string", true);
    case V_ARR:
        if (v.a->kind == 1) return make_type(v.a->elem ? cstr(vstrf("collections.generic.list[%s]", v.a->elem)) : "collections.arraylist", true);
        if (v.a->elem) return make_type(cstr(vstrf("%s[]", v.a->elem)), true);
        return make_type("object[]", true);
    case V_HASH: return make_type(v.h->ordered ? "ordered" : "hashtable", true);
    case V_SB: return make_type("scriptblock", true);
    case V_TYPE: return make_type("type", true);
    case V_DATE: return make_type("datetime", true);
    case V_REF: return make_type("ref", true);
    case V_OBJ: {
        if (v.o->cls) return make_type(v.o->cls->name->s, true);
        V t = make_type(v.o->type->s, false);
        if (t.t == V_TYPE) return t;
        TypeInfo *ti = type_new(TK_OTHER, v.o->type->s);
        return vtype(ti);
    }
    default: return vnull;
    }
}

static bool class_is(Class *c, Class *want) {
    for (; c; c = c->base)
        if (c == want) return true;
    return false;
}

static bool is_type_match(V v, V type) {
    if (type.t != V_TYPE) type = make_type(cstr(type), true);
    TypeInfo *t = type.ty;
    if (v.t == V_REF) v = v.r->v;
    switch (t->kind) {
    case TK_OBJECT:
    case TK_PSOBJECT: return !is_nullish(v);
    case TK_VALUETYPE: return v.t == V_INT || v.t == V_DBL || v.t == V_BOOL || v.t == V_DATE;
    case TK_INT: return v.t == V_INT && v.i >= INT32_MIN && v.i <= INT32_MAX;
    case TK_LONG: return v.t == V_INT;
    case TK_DOUBLE:
    case TK_DECIMAL:
    case TK_FLOAT: return v.t == V_DBL;
    case TK_STRING: return v.t == V_STR;
    case TK_CHAR: return false;
    case TK_BOOL:
    case TK_SWITCH: return v.t == V_BOOL;
    case TK_ARRAY:
    case TK_SYSARRAY: return v.t == V_ARR && v.a->kind == 0;
    case TK_ARRAYLIST:
    case TK_LIST: return v.t == V_ARR && v.a->kind == 1;
    case TK_HASHTABLE: return v.t == V_HASH;
    case TK_ORDERED: return v.t == V_HASH && v.h->ordered;
    case TK_DICT: return v.t == V_HASH;
    case TK_PSCUSTOM: return v.t == V_OBJ && (is_pscustom(v.o) || !v.o->cls);
    case TK_DATETIME: return v.t == V_DATE;
    case TK_SCRIPTBLOCK: return v.t == V_SB;
    case TK_TYPE: return v.t == V_TYPE;
    case TK_REF: return v.t == V_REF;
    case TK_CLASS:
    case TK_ENUM: return v.t == V_OBJ && v.o->cls && class_is(v.o->cls, t->cls);
    case TK_EXCEPTION:
        if (v.t != V_OBJ) return false;
        if (v.o->cls) {
            for (Class *c = v.o->cls; c; c = c->base)
                if (!c->base && c->base_name && exc_is(c->base_name->s, t->full->s)) return true;
            return false;
        }
        return exc_is(v.o->type->s, t->full->s);
    default:
        if (v.t != V_OBJ) return false;
        return ieq(strip_system(v.o->type->s), strip_system(t->full->s));
    }
}

// --- dates and time spans ---

static const char *month_abbr[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static bool parse_date(const char *s, double *out) {
    int nums[8], nn = 0, digits[8];
    int month_name = 0;
    bool pm = false, am = false, saw_t = false;
    double frac = 0;
    const char *p = s;
    while (*p && nn < 8) {
        if (isdigit((unsigned char)*p)) {
            int v = 0, d = 0;
            while (isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0'), d++;
            if (*p == '.' && nn >= 5 && isdigit((unsigned char)p[1])) { // fractions of a second
                p++;
                double f = 0.1;
                while (isdigit((unsigned char)*p)) frac += (*p++ - '0') * f, f /= 10;
            }
            digits[nn] = d;
            nums[nn++] = v;
        } else if (isalpha((unsigned char)*p)) {
            const char *st = p;
            while (isalpha((unsigned char)*p)) p++;
            int l = p - st;
            if (l == 1 && (*st == 'T' || *st == 't')) saw_t = true;
            else if ((l == 2 && ieqn(st, "PM", 2))) pm = true;
            else if ((l == 2 && ieqn(st, "AM", 2))) am = true;
            else if (l == 1 && (*st == 'Z' || *st == 'z')) {
            } else {
                for (int m = 0; m < 12; m++)
                    if (l >= 3 && ieqn(st, month_abbr[m], 3)) month_name = m + 1;
                if (!month_name && l >= 3) {
                    bool day = false;
                    for (int d = 0; d < 7; d++)
                        if (ieqn(st, date_names_day[d], 3)) day = true;
                    if (!day) return false;
                }
            }
        } else {
            p++;
        }
    }
    (void)saw_t;
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0, k = 0;
    if (month_name) {
        // 29 December 2026, December 29, 2026
        mo = month_name;
        if (nn < 2) return false;
        if (digits[0] == 4) y = nums[0], d = nums[1];
        else if (digits[1] == 4) d = nums[0], y = nums[1];
        else return false;
        k = 2;
    } else if (nn >= 3 && digits[0] == 4) {
        y = nums[0], mo = nums[1], d = nums[2];
        k = 3;
    } else if (nn >= 3) {
        mo = nums[0], d = nums[1], y = nums[2];
        if (digits[2] <= 2) y += 2000;
        k = 3;
    } else if (nn >= 2) { // just a time: today
        DT now = dt_split(now_local());
        y = now.year, mo = now.month, d = now.day;
        k = 0;
    } else {
        return false;
    }
    if (k < nn) h = nums[k++];
    if (k < nn) mi = nums[k++];
    if (k < nn) sec = nums[k++];
    if (pm && h < 12) h += 12;
    if (am && h == 12) h = 0;
    if (mo < 1 || mo > 12 || d < 1 || d > days_in_month(y, mo) || h > 23 || mi > 59 || sec > 59) return false;
    *out = dt_make(y, mo, d, h, mi, sec) + frac;
    return true;
}

static bool to_date(V v, double *out) {
    if (v.t == V_DATE) {
        *out = v.d;
        return true;
    }
    if (v.t == V_STR) return parse_date(v.s->s, out);
    return false;
}

static V timespan_new(double secs) {
    Obj *o = obj_new("System.TimeSpan");
    double a = fabs(secs);
    int64_t ms_total = (int64_t)floor(a * 1000 + 0.5);
    int sign = secs < 0 ? -1 : 1;
    obj_set(o, "Days", vint(sign * (ms_total / 86400000)));
    obj_set(o, "Hours", vint(sign * (ms_total / 3600000 % 24)));
    obj_set(o, "Minutes", vint(sign * (ms_total / 60000 % 60)));
    obj_set(o, "Seconds", vint(sign * (ms_total / 1000 % 60)));
    obj_set(o, "Milliseconds", vint(sign * (ms_total % 1000)));
    obj_set(o, "Ticks", vint((int64_t)(secs * 1e7)));
    obj_set(o, "TotalDays", vdbl(secs / 86400));
    obj_set(o, "TotalHours", vdbl(secs / 3600));
    obj_set(o, "TotalMinutes", vdbl(secs / 60));
    obj_set(o, "TotalSeconds", vdbl(secs));
    obj_set(o, "TotalMilliseconds", vdbl(secs * 1000));
    char buf[64];
    int64_t days = ms_total / 86400000;
    int64_t frac_ticks = (int64_t)floor((a - floor(a)) * 1e7 + 0.5);
    int64_t whole = (int64_t)floor(a);
    int n = snprintf(buf, sizeof buf, "%s", secs < 0 ? "-" : "");
    if (days) n += snprintf(buf + n, sizeof buf - n, "%lld.", (long long)days);
    n += snprintf(buf + n, sizeof buf - n, "%02lld:%02lld:%02lld", (long long)(whole / 3600 % 24),
                  (long long)(whole / 60 % 60), (long long)(whole % 60));
    if (frac_ticks) snprintf(buf + n, sizeof buf - n, ".%07lld", (long long)frac_ticks);
    o->tostr = str_c(buf);
    return vobj(o);
}
static bool timespan_secs(V v, double *out) {
    if (v.t != V_OBJ || strcmp(v.o->type->s, "System.TimeSpan")) return false;
    V s;
    obj_get(v.o, "TotalSeconds", &s);
    *out = to_dbl(s);
    return true;
}
static bool parse_timespan(const char *s, double *out) {
    // [-][d.]hh:mm[:ss[.fff]]
    bool neg = *s == '-';
    if (neg) s++;
    int nums[5], n = 0;
    double frac = 0;
    const char *p = s;
    int days = 0;
    const char *dot = strchr(s, '.'), *colon = strchr(s, ':');
    if (dot && colon && dot < colon) {
        days = atoi(s);
        p = dot + 1;
    }
    while (*p && n < 4) {
        if (!isdigit((unsigned char)*p)) return false;
        int v = 0;
        while (isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0');
        nums[n++] = v;
        if (*p == ':') p++;
        else if (*p == '.') {
            p++;
            double f = 0.1;
            while (isdigit((unsigned char)*p)) frac += (*p++ - '0') * f, f /= 10;
            break;
        } else if (*p) return false;
    }
    if (n == 1 && !colon) {
        days = nums[0];
        nums[0] = 0;
    }
    double secs = days * 86400.0 + (n > 0 ? nums[0] * 3600 : 0) + (n > 1 ? nums[1] * 60 : 0) + (n > 2 ? nums[2] : 0) + frac;
    *out = neg ? -secs : secs;
    return true;
}

// --- casts ---

static V make_instance(Class *c, V *args, int nargs);
static V enum_value(Class *c, V v, bool *ok);
static V version_new(const char *s, bool *ok);
static V regex_obj(const char *pat, bool icase);

static bool int_range(TypeInfo *t, double d) {
    switch (t->kind) {
    case TK_INT: return d >= INT32_MIN && d <= INT32_MAX;
    case TK_BYTE: return d >= 0 && d <= 255;
    case TK_SBYTE: return d >= -128 && d <= 127;
    case TK_SHORT: return d >= -32768 && d <= 32767;
    case TK_USHORT: return d >= 0 && d <= 65535;
    case TK_UINT: return d >= 0 && d <= 4294967295.0;
    case TK_ULONG: return d >= 0 && d < 1.8446744073709552e19;
    default: return d >= -9.2233720368547758e18 && d < 9.2233720368547758e18;
    }
}

static V cast_fail(bool throw_on_fail, bool *ok, V v, TypeInfo *t) {
    *ok = false;
    if (!throw_on_fail) return vnull;
    Str *s = to_str(v);
    if (v.t == V_STR)
        throw_cast("Cannot convert value \"%s\" to type \"%s\". Error: \"The input string '%s' was not in a correct format.\"",
                  s->s, t->full->s, s->s);
    Str *from = is_nullish(v) ? str_c("null") : type_of(v).ty->full;
    throw_cast("Cannot convert the \"%s\" value of type \"%s\" to type \"%s\".", s->s, from->s, t->full->s);
}

static V cast_to(V type, V v, bool throw_on_fail, bool *ok) {
    *ok = true;
    if (type.t != V_TYPE) type = make_type(cstr(type), true);
    TypeInfo *t = type.ty;
    if (v.t == V_VOID) v = vnull;
    if (v.t == V_REF && t->kind != TK_REF) v = v.r->v;
    switch (t->kind) {
    case TK_OBJECT:
    case TK_PSOBJECT: return v;
    case TK_VOID: return vvoid;
    case TK_INT:
    case TK_LONG:
    case TK_BYTE:
    case TK_SBYTE:
    case TK_SHORT:
    case TK_USHORT:
    case TK_UINT:
    case TK_ULONG:
    case TK_BIGINT: {
        V n;
        if (v.t == V_STR && v.s->len == 1 && 0) {
        }
        if (v.t == V_ARR || v.t == V_HASH || v.t == V_SB || (v.t == V_OBJ && !(v.o->cls && v.o->cls->is_enum)) ||
            !to_num(v, &n))
            return cast_fail(throw_on_fail, ok, v, t);
        if (n.t == V_DBL) {
            if (isnan(n.d) || !int_range(t, round_even(n.d))) {
                if (!throw_on_fail) return *ok = false, vnull;
                throw_cast("Cannot convert value \"%s\" to type \"%s\". Error: \"Value was either too large or too small for %s.\"",
                          cstr(v), t->full->s, t->name->s);
            }
            if (t->kind == TK_BIGINT) return vdbl(round_even(n.d));
            return vint((int64_t)round_even(n.d));
        }
        if (!int_range(t, (double)n.i)) {
            if (!throw_on_fail) return *ok = false, vnull;
            throw_cast("Cannot convert value \"%s\" to type \"%s\". Error: \"Value was either too large or too small for %s.\"",
                      cstr(v), t->full->s, t->name->s);
        }
        return n;
    }
    case TK_DOUBLE:
    case TK_DECIMAL:
    case TK_FLOAT: {
        V n;
        if (v.t == V_ARR || v.t == V_HASH || v.t == V_SB || !to_num(v, &n)) return cast_fail(throw_on_fail, ok, v, t);
        double d = to_dbl(n);
        if (t->kind == TK_FLOAT) d = (float)d;
        return vdbl(d);
    }
    case TK_STRING:
        if (v.t == V_NULL) return vstr("");
        return (V){.t = V_STR, .s = to_str(v)};
    case TK_CHAR: {
        if (v.t == V_STR && v.s->len == 1) return v;
        if (v.t == V_STR) {
            // one UTF-8 character
            int l = v.s->len;
            unsigned char c0 = v.s->s[0];
            int need = c0 < 0x80 ? 1 : c0 < 0xE0 ? 2 : c0 < 0xF0 ? 3 : 4;
            if (l == need) return v;
            return cast_fail(throw_on_fail, ok, v, t);
        }
        V n;
        if (is_num(v) && to_num(v, &n)) {
            int64_t cp = to_int(n);
            if (cp < 0 || cp > 0x10FFFF) return cast_fail(throw_on_fail, ok, v, t);
            SB b = {0};
            put_utf8(&b, (uint32_t)cp);
            return vstr_sb(&b);
        }
        return cast_fail(throw_on_fail, ok, v, t);
    }
    case TK_BOOL:
    case TK_SWITCH: return vbool(to_bool(v));
    case TK_SYSARRAY:
    case TK_ARRAY: {
        if (is_nullish(v)) return vnull;
        Arr *src;
        if (v.t == V_ARR) src = v.a;
        else if (t->elem && t->elem->kind == TK_CHAR && v.t == V_STR) { // [char[]]"abc"
            src = arr_new(v.s->len);
            for (int i = 0; i < v.s->len;) {
                unsigned char c0 = v.s->s[i];
                int need = c0 < 0x80 ? 1 : c0 < 0xE0 ? 2 : c0 < 0xF0 ? 3 : 4;
                arr_push(src, vstrn(v.s->s + i, need));
                i += need;
            }
        } else {
            src = arr_new(1);
            arr_push(src, v);
        }
        Arr *r = arr_new(src->n);
        if (t->elem && t->elem->kind != TK_OBJECT) r->elem = t->elem->name->s;
        for (int i = 0; i < src->n; i++) {
            V x = src->v[i];
            if (t->elem && t->elem->kind != TK_OBJECT) x = cast_to(vtype(t->elem), x, throw_on_fail, ok);
            if (!*ok) return vnull;
            arr_push(r, x);
        }
        if (r->elem && t->elem) r->elem = t->elem->kind == TK_INT ? "int" : t->elem->kind == TK_STRING ? "string" : t->elem->name->s;
        return varr(r);
    }
    case TK_ARRAYLIST:
    case TK_LIST: {
        Arr *r = arr_new(4);
        r->kind = 1;
        if (t->elem) r->elem = t->elem->kind == TK_INT ? "int" : t->elem->kind == TK_STRING ? "string" : t->elem->name->s;
        if (v.t == V_ARR)
            for (int i = 0; i < v.a->n; i++) arr_push(r, t->elem ? cast_to(vtype(t->elem), v.a->v[i], throw_on_fail, ok) : v.a->v[i]);
        else if (!is_nullish(v))
            arr_push(r, v);
        return varr(r);
    }
    case TK_HASHTABLE:
    case TK_DICT:
        if (v.t == V_HASH) {
            if (v.h->ordered && t->kind == TK_HASHTABLE) {
                Hash *h = hash_copy(v.h);
                h->ordered = false;
                return vhash(h);
            }
            return v;
        }
        if (v.t == V_OBJ && is_pscustom(v.o)) return vhash(hash_copy(v.o->props));
        return cast_fail(throw_on_fail, ok, v, t);
    case TK_ORDERED:
        if (v.t == V_HASH) {
            Hash *h = hash_copy(v.h);
            h->ordered = true;
            return vhash(h);
        }
        return cast_fail(throw_on_fail, ok, v, t);
    case TK_PSCUSTOM:
        if (v.t == V_HASH) {
            Obj *o = obj_new(0);
            for (int i = 0; i < v.h->n; i++) hash_set(o->props, (V){.t = V_STR, .s = to_str(v.h->k[i])}, v.h->v[i]);
            return vobj(o);
        }
        return v;
    case TK_DATETIME: {
        double d;
        if (to_date(v, &d)) return vdate(d);
        if (v.t == V_INT) return vdate((double)v.i / 1e7 - 62135596800.0); // ticks
        return cast_fail(throw_on_fail, ok, v, t);
    }
    case TK_TIMESPAN: {
        double s;
        if (timespan_secs(v, &s)) return v;
        if (v.t == V_STR && parse_timespan(v.s->s, &s)) return timespan_new(s);
        if (v.t == V_INT) return timespan_new(v.i / 1e7);
        return cast_fail(throw_on_fail, ok, v, t);
    }
    case TK_SCRIPTBLOCK:
        if (v.t == V_SB) return v;
        return cast_fail(throw_on_fail, ok, v, t);
    case TK_REGEX: return regex_obj(cstr(v), false);
    case TK_TYPE:
        if (v.t == V_TYPE) return v;
        if (v.t == V_STR) {
            V r = make_type(v.s->s, throw_on_fail);
            if (r.t != V_TYPE) *ok = false;
            return r;
        }
        return cast_fail(throw_on_fail, ok, v, t);
    case TK_REF: {
        Ref *r = xcalloc(1, sizeof(Ref));
        r->v = v;
        return (V){.t = V_REF, .r = r};
    }
    case TK_GUID: return (V){.t = V_STR, .s = to_str(v)};
    case TK_VERSION: {
        bool k;
        V r = version_new(cstr(v), &k);
        if (!k) return cast_fail(throw_on_fail, ok, v, t);
        return r;
    }
    case TK_CLASS: {
        if (v.t == V_OBJ && v.o->cls && class_is(v.o->cls, t->cls)) return v;
        if (v.t == V_HASH) {
            V inst = make_instance(t->cls, 0, 0);
            for (int i = 0; i < v.h->n; i++) member_set(inst, to_str(v.h->k[i]), v.h->v[i], false);
            return inst;
        }
        if (is_nullish(v)) return vnull;
        return make_instance(t->cls, &v, 1);
    }
    case TK_ENUM: {
        bool k;
        V r = enum_value(t->cls, v, &k);
        if (!k) return cast_fail(throw_on_fail, ok, v, t);
        return r;
    }
    case TK_EXCEPTION: return make_exception(t->full->s, cstr(v));
    case TK_HASHSET:
    case TK_QUEUE:
    case TK_STACK:
    case TK_SBUILDER:
    default:
        if (v.t == V_OBJ && ieq(strip_system(v.o->type->s), strip_system(t->full->s))) return v;
        return cast_fail(throw_on_fail, ok, v, t);
    }
}

static V convert_param(Param *p, V v) {
    if (!p->type) return v;
    if (ieq(p->type->s, "object") || ieq(p->type->s, "psobject")) return v;
    bool ok;
    V r = cast_to(make_type(p->type->s, true), v, false, &ok);
    if (!ok)
        throw_msg("System.Management.Automation.ParameterBindingException",
                  "Cannot process argument transformation on parameter '%s'. Cannot convert value \"%s\" to type \"%s\".",
                  p->name->s, cstr(v), make_type(p->type->s, true).ty->full->s);
    if (p->validate_set) {
        V x = r;
        Arr *vals = r.t == V_ARR ? r.a : 0;
        int n = vals ? vals->n : 1;
        for (int i = 0; i < n; i++) {
            if (vals) x = vals->v[i];
            bool found = false;
            for (int k = 0; k < p->validate_set->nkids && !found; k++) found = ps_eq(eval(p->validate_set->kids[k]), x, false);
            if (!found) {
                SB b = {0};
                for (int k = 0; k < p->validate_set->nkids; k++) {
                    if (k) sb_puts(&b, ",");
                    sb_puts(&b, cstr(eval(p->validate_set->kids[k])));
                }
                throw_msg("System.Management.Automation.ParameterBindingException",
                          "Cannot validate argument on parameter '%s'. The argument \"%s\" does not belong to the set \"%s\" "
                          "specified by the ValidateSet attribute. Supply an argument that is in the set and then try the command again.",
                          p->name->s, cstr(x), b.s);
            }
        }
    }
    if (p->validate_range && p->validate_range->nkids == 2) {
        double lo = to_dbl(eval(p->validate_range->kids[0])), hi = to_dbl(eval(p->validate_range->kids[1]));
        double d = to_dbl(r);
        if (d < lo || d > hi)
            throw_msg("System.Management.Automation.ParameterBindingException",
                      "Cannot validate argument on parameter '%s'. The %s argument is %s the minimum allowed range of %s. "
                      "Supply an argument that is %s %s and then try the command again.",
                      p->name->s, cstr(r), d < lo ? "less than" : "greater than", cstr(eval(p->validate_range->kids[d < lo ? 0 : 1])),
                      d < lo ? "greater than or equal to" : "less than or equal to", cstr(eval(p->validate_range->kids[d < lo ? 0 : 1])));
    }
    return r;
}
// a convert_param without a Param
static V convert_param_type(Str *type, V v) {
    Param p = {0};
    p.type = type;
    p.name = str_c("value");
    return convert_param(&p, v);
}

// --- classes and enums ---

static Class *class_of(const char *name) {
    V t;
    if (hash_gets(g_classes, name, &t) && t.ty->cls) return t.ty->cls;
    return 0;
}

static void define_enum(Node *n) {
    Class *c = xcalloc(1, sizeof(Class));
    c->name = n->name;
    c->is_enum = true;
    c->enum_vals = hash_new();
    int64_t next = 0;
    for (int i = 0; i + 1 < n->nkids; i += 2) {
        if (n->kids[i + 1]) next = to_int(eval(n->kids[i + 1]));
        hash_set(c->enum_vals, n->kids[i]->v, vint(next));
        next++;
    }
    TypeInfo *t = type_new(TK_ENUM, n->name->s);
    t->cls = c;
    hash_sets(g_classes, n->name->s, vtype(t));
    if (g_types) {
        char key[256];
        snprintf(key, sizeof key, "%s", n->name->s);
        for (char *k = key; *k; k++) *k = lower(*k);
        hash_remove(g_types, vstr(key));
    }
}

static V enum_value(Class *c, V v, bool *ok) {
    *ok = true;
    if (v.t == V_OBJ && v.o->cls == c) return v;
    Hash *h = c->enum_vals;
    int64_t val = 0;
    Str *name = 0;
    if (v.t == V_STR) {
        // "A, B" combines flags
        char *dup = xstrdup(v.s->s);
        bool any = false;
        for (char *tok = strtok(dup, ", "); tok; tok = strtok(0, ", ")) {
            bool found = false;
            for (int i = 0; i < h->n; i++)
                if (ieq(h->k[i].s->s, tok)) val |= h->v[i].i, found = true;
            if (!found) {
                *ok = false;
                return vnull;
            }
            any = true;
        }
        if (!any) {
            *ok = false;
            return vnull;
        }
    } else {
        V n;
        if (!to_num(v, &n)) {
            *ok = false;
            return vnull;
        }
        val = to_int(n);
    }
    name = 0;
    for (int i = 0; i < h->n; i++)
        if (h->v[i].i == val) name = h->k[i].s;
    Obj *o = obj_new(c->name->s);
    o->cls = c;
    obj_set(o, "value__", vint(val));
    o->tostr = name ? name : to_str(vint(val));
    return vobj(o);
}

static void define_class(Class *c) {
    if (c->base_name) c->base = class_of(c->base_name->s);
    TypeInfo *t = type_new(TK_CLASS, c->name->s);
    t->cls = c;
    hash_sets(g_classes, c->name->s, vtype(t));
    if (g_types) {
        char key[256];
        snprintf(key, sizeof key, "%s", c->name->s);
        for (char *k = key; *k; k++) *k = lower(*k);
        hash_remove(g_types, vstr(key));
    }
    for (int i = 0; i < c->nprops; i++) {
        Member *m = &c->props[i];
        if (!m->is_static) continue;
        V v = m->init ? capture_node(m->init) : vnull;
        if (m->type) v = convert_param_type(m->type, v);
        m->static_val = v;
    }
}

static Method *find_method(Class *c, const char *name, int nargs, bool want_static, Class **owner) {
    for (; c; c = c->base) {
        for (int i = 0; i < c->nmethods; i++) {
            Method *m = &c->methods[i];
            if (m->is_ctor || m->is_static != want_static || !ieq(m->name->s, name)) continue;
            if (m->body->nparams != nargs) continue;
            if (owner) *owner = c;
            return m;
        }
    }
    return 0;
}


// Runs a class method (or constructor) body; returns what it returns.
static V run_method(Class *c, Method *m, V *self, V *args, int nargs) {
    RawArg *raw = xmalloc(sizeof(RawArg) * (nargs + 1));
    for (int i = 0; i < nargs; i++) raw[i] = (RawArg){0, 0, args[i], false};
    Cmd *cmd = cmd_new();
    cmd->kind = CK_FUNC;
    cmd->sb = m->body;
    cmd->raw = raw;
    cmd->nraw = nargs;
    cmd->name = m->name;
    cmd->cls = c;
    if (self) cmd->this_obj = *self, cmd->has_this = true;
    CollectSink *col = collector();
    cmd->out = &col->base;
    bool save_in = g_in_method;
    V save_ret = g_method_ret;
    g_in_method = true;
    g_method_ret = vvoid;
    cmd_begin(cmd);
    if (m->is_ctor && self) {
        // : base(args), or the base class's default constructor
        Class *base = c->base;
        V bargs[16];
        int nb = 0;
        if (m->body->base_args) {
            Scope *save = g_scope;
            g_scope = cmd->scope;
            for (int i = 0; i < m->body->base_args->nkids && i < 16; i++) bargs[nb++] = eval(m->body->base_args->kids[i]);
            g_scope = save;
        }
        if (base) {
            for (Class *b = base; b; b = 0) {
                Method *ctor = 0;
                for (int i = 0; i < b->nmethods; i++)
                    if (b->methods[i].is_ctor && b->methods[i].body->nparams == nb) ctor = &b->methods[i];
                if (ctor) run_method(b, ctor, self, bargs, nb);
            }
        } else if (c->base_name && nb > 0) { // a .NET base such as System.Exception
            obj_set(self->o, "Message", bargs[0]);
            self->o->tostr = to_str(bargs[0]);
        }
    }
    g_in_method = true;
    cmd_end(cmd);
    V r = g_method_ret;
    g_in_method = save_in;
    g_method_ret = save_ret;
    if (m->ret && !ieq(m->ret->s, "void")) {
        if (r.t == V_VOID) r = vnull;
        return convert_param_type(m->ret, r);
    }
    return vvoid;
}

static V make_instance(Class *c, V *args, int nargs) {
    if (c->is_enum) rt_error("Cannot create an instance of the enum %s.", c->name->s);
    Obj *o = obj_new(c->name->s);
    o->cls = c;
    V self = vobj(o);
    // properties of the base classes first
    Class *chain[32];
    int n = 0;
    for (Class *k = c; k && n < 32; k = k->base) chain[n++] = k;
    for (int j = n - 1; j >= 0; j--) {
        Class *k = chain[j];
        for (int i = 0; i < k->nprops; i++) {
            Member *m = &k->props[i];
            if (m->is_static) continue;
            V v = vnull;
            if (m->init) {
                Scope *save = g_scope;
                g_scope = scope_new(g_scope);
                hash_sets(g_scope->vars, "this", self);
                v = capture_node(m->init);
                g_scope = save;
            }
            if (m->type) {
                const char *t = m->type->s;
                if (!m->init) {
                    if (ieq(t, "int") || ieq(t, "long") || ieq(t, "int32") || ieq(t, "int64") || ieq(t, "byte")) v = vint(0);
                    else if (ieq(t, "double") || ieq(t, "decimal") || ieq(t, "float") || ieq(t, "single")) v = vdbl(0);
                    else if (ieq(t, "bool") || ieq(t, "boolean")) v = vbool(false);
                    else if (ieq(t, "datetime")) v = vdate(dt_make(1, 1, 1, 0, 0, 0));
                } else {
                    v = convert_param_type(m->type, v);
                }
            }
            hash_set(o->props, (V){.t = V_STR, .s = m->name}, v);
        }
    }
    Method *ctor = 0;
    bool any_ctor = false;
    for (int i = 0; i < c->nmethods; i++) {
        if (!c->methods[i].is_ctor) continue;
        any_ctor = true;
        if (c->methods[i].body->nparams == nargs) ctor = &c->methods[i];
    }
    if (ctor) {
        run_method(c, ctor, &self, args, nargs);
    } else if (nargs || (any_ctor && !ctor)) {
        if (nargs || any_ctor)
            throw_msg("System.Management.Automation.MethodException",
                      "Cannot find an overload for \"new\" and the argument count: \"%d\".", nargs);
    } else if (c->base) {
        for (Class *b = c->base; b; b = b->base) {
            for (int i = 0; i < b->nmethods; i++)
                if (b->methods[i].is_ctor && b->methods[i].body->nparams == 0) {
                    run_method(b, &b->methods[i], &self, 0, 0);
                    b = 0;
                    break;
                }
            if (!b) break;
        }
    }
    return self;
}

static V invoke_tostring(V v) {
    Class *owner;
    Method *m = find_method(v.o->cls, "ToString", 0, false, &owner);
    if (!m) return vnull;
    V r = run_method(owner, m, &v, 0, 0);
    return r.t == V_VOID ? vnull : (V){.t = V_STR, .s = to_str(r)};
}

// --- native objects ---

enum { NK_NONE, NK_SBUILDER, NK_STOPWATCH, NK_RANDOM, NK_REGEX, NK_HASHSET, NK_QUEUE, NK_STACK, NK_ENCODING };

static V native_new(int kind, const char *type) {
    Obj *o = obj_new(type);
    o->nkind = kind;
    switch (kind) {
    case NK_SBUILDER: o->native = xcalloc(1, sizeof(SB)); break;
    case NK_STOPWATCH: o->native = xcalloc(3, sizeof(double)); break; // start, elapsed, running
    case NK_RANDOM: o->native = xcalloc(1, sizeof(uint64_t)); *(uint64_t *)o->native = (uint64_t)time(0) * 2654435761u ^ getpid(); break;
    case NK_HASHSET: o->native = hash_new(); break;
    case NK_QUEUE:
    case NK_STACK: o->native = arr_new(4); break;
    }
    return vobj(o);
}

static uint64_t g_rng_state;
static uint64_t rng_next(uint64_t *s) {
    // xorshift64*
    if (!*s) *s = 0x9E3779B97F4A7C15ull;
    *s ^= *s >> 12;
    *s ^= *s << 25;
    *s ^= *s >> 27;
    return *s * 2685821657736338717ull;
}
static double rng_double(uint64_t *s) { return (rng_next(s) >> 11) * (1.0 / 9007199254740992.0); }

static V regex_obj(const char *pat, bool icase) {
    Obj *o = obj_new("System.Text.RegularExpressions.Regex");
    o->nkind = NK_REGEX;
    o->tostr = str_c(pat);
    o->native = (void *)(uintptr_t)icase;
    return vobj(o);
}

static V version_new(const char *s, bool *ok) {
    int parts[4] = {-1, -1, -1, -1}, n = 0;
    const char *p = s;
    while (*p && n < 4) {
        if (!isdigit((unsigned char)*p)) {
            *ok = false;
            return vnull;
        }
        parts[n++] = atoi(p);
        while (isdigit((unsigned char)*p)) p++;
        if (*p == '.') p++;
        else if (*p) {
            *ok = false;
            return vnull;
        }
    }
    if (n < 2) {
        *ok = false;
        return vnull;
    }
    *ok = true;
    Obj *o = obj_new("System.Version");
    obj_set(o, "Major", vint(parts[0]));
    obj_set(o, "Minor", vint(parts[1]));
    obj_set(o, "Build", vint(parts[2]));
    obj_set(o, "Revision", vint(parts[3]));
    o->tostr = str_c(s);
    return vobj(o);
}

// A Match object for regex results.
static V match_object(Regex *re, const char *s, int *caps) {
    Obj *m = obj_new("System.Text.RegularExpressions.Match");
    bool ok = caps[0] >= 0;
    Arr *groups = arr_new(re->ngroups + 1);
    for (int g = 0; g <= re->ngroups; g++) {
        Obj *go = obj_new("System.Text.RegularExpressions.Group");
        bool gs = caps[2 * g] >= 0;
        V val = gs ? vstrn(s + caps[2 * g], caps[2 * g + 1] - caps[2 * g]) : vstr("");
        obj_set(go, "Groups", vnull);
        obj_set(go, "Success", vbool(gs));
        obj_set(go, "Name", re->names[g] ? vstr(re->names[g]) : vstrf("%d", g));
        obj_set(go, "Captures", vnull);
        obj_set(go, "Index", vint(gs ? caps[2 * g] : 0));
        obj_set(go, "Length", vint(gs ? caps[2 * g + 1] - caps[2 * g] : 0));
        obj_set(go, "Value", val);
        go->tostr = to_str(val);
        hash_remove(go->props, vstr("Groups"));
        hash_remove(go->props, vstr("Captures"));
        arr_push(groups, vobj(go));
    }
    V val = ok ? vstrn(s + caps[0], caps[1] - caps[0]) : vstr("");
    obj_set(m, "Groups", varr(groups));
    obj_set(m, "Success", vbool(ok));
    obj_set(m, "Name", vstr("0"));
    obj_set(m, "Captures", varr(arr_new(0)));
    obj_set(m, "Index", vint(ok ? caps[0] : 0));
    obj_set(m, "Length", vint(ok ? caps[1] - caps[0] : 0));
    obj_set(m, "Value", val);
    m->tostr = to_str(val);
    return vobj(m);
}

static V regex_matches(Regex *re, Str *s, bool all) {
    Arr *out = arr_new(4);
    int caps[2 * (re->ngroups + 1)];
    int pos = 0;
    const char *err = 0;
    while (pos <= s->len && re_search(re, s->s, s->len, pos, caps, &err)) {
        arr_push(out, match_object(re, s->s, caps));
        if (!all) break;
        pos = caps[1] > caps[0] ? caps[1] : caps[0] + 1;
    }
    if (err) rt_error("%s", err);
    if (!all) {
        if (out->n) return out->v[0];
        for (int g = 0; g <= re->ngroups; g++) caps[2 * g] = caps[2 * g + 1] = -1;
        return match_object(re, s->s, caps);
    }
    return varr(out);
}

static Regex *regex_with_opts(const char *pat, V *opts, bool default_icase) {
    bool icase = default_icase;
    char prefix[8] = "";
    if (opts) {
        const char *o = cstr(*opts);
        if (strstr(o, "IgnoreCase") || strstr(o, "ignorecase")) icase = true;
        if (strstr(o, "Multiline")) strcat(prefix, "m");
        if (strstr(o, "Singleline")) strcat(prefix, "s");
        if (strstr(o, "IgnorePatternWhitespace")) strcat(prefix, "x");
        if (is_num(*opts)) {
            int64_t f = to_int(*opts);
            if (f & 1) icase = true;
            if (f & 2) strcat(prefix, "m");
            if (f & 16) strcat(prefix, "s");
            if (f & 32) strcat(prefix, "x");
        }
    }
    if (prefix[0]) return regex_get(cstr(vstrf("(?%s)%s", prefix, pat)), icase);
    return regex_get(pat, icase);
}

// --- members ---------------------------------------------------------------------------------

static V date_member(double t, const char *n, bool *found);
static V file_item(const char *path, bool *ok);

static bool is_errrec(V v) { return v.t == V_OBJ && !strcmp(v.o->type->s, "System.Management.Automation.ErrorRecord"); }

static V psobject_view(V obj) {
    Obj *w = obj_new("System.Management.Automation.PSObject");
    Arr *props = arr_new(4);
    Hash *h = obj.t == V_OBJ ? obj.o->props : (Hash *)0;
    if (h) {
        for (int i = 0; i < h->n; i++) {
            Obj *p = obj_new("System.Management.Automation.PSNoteProperty");
            V val = h->v[i];
            obj_set(p, "Value", val);
            obj_set(p, "MemberType", vstr("NoteProperty"));
            obj_set(p, "IsSettable", vbool(true));
            obj_set(p, "IsGettable", vbool(true));
            obj_set(p, "TypeNameOfValue", is_nullish(val) ? vstr("System.Object") : (V){.t = V_STR, .s = type_of(val).ty->full});
            obj_set(p, "Name", h->k[i]);
            p->tostr = to_str(vstrf("%s %s=%s", strip_system(is_nullish(val) ? "System.Object" : type_of(val).ty->full->s),
                                    cstr(h->k[i]), cstr(val)));
            arr_push(props, vobj(p));
        }
    }
    obj_set(w, "Properties", varr(props));
    Arr *names = arr_new(2);
    if (obj.t == V_OBJ) arr_push(names, (V){.t = V_STR, .s = obj.o->type});
    arr_push(names, vstr("System.Object"));
    obj_set(w, "TypeNames", varr(names));
    obj_set(w, "BaseObject", obj);
    obj_set(w, "ImmediateBaseObject", obj);
    return vobj(w);
}

static V static_member(TypeInfo *t, const char *n);

static V get_member(V obj, V namev, bool stat) {
    Str *nm = to_str(namev);
    const char *n = nm->s;
    if (stat) {
        if (obj.t != V_TYPE) rt_error("Unable to find static member '%s': the left side is not a type.", n);
        return static_member(obj.ty, n);
    }
    if (obj.t == V_REF) {
        if (ieq(n, "Value")) return obj.r->v;
        obj = obj.r->v;
    }
    switch (obj.t) {
    case V_NULL:
    case V_VOID:
        if (ieq(n, "Count") || ieq(n, "Length")) return vint(0);
        return vnull;
    case V_STR:
        if (ieq(n, "Length")) {
            // characters, not bytes
            int c = 0;
            for (int i = 0; i < obj.s->len; i++)
                if (((unsigned char)obj.s->s[i] & 0xC0) != 0x80) c++;
            return vint(c);
        }
        if (ieq(n, "Count")) return vint(1);
        return vnull;
    case V_ARR: {
        Arr *a = obj.a;
        if (ieq(n, "Count") || ieq(n, "Length") || ieq(n, "LongLength")) return vint(a->n);
        if (ieq(n, "Rank")) return vint(1);
        if (ieq(n, "IsFixedSize")) return vbool(a->kind == 0);
        if (ieq(n, "IsReadOnly")) return vbool(false);
        if (ieq(n, "SyncRoot")) return obj;
        // member enumeration: the property of each element
        Arr *r = arr_new(a->n);
        for (int i = 0; i < a->n; i++) {
            V x = get_member(a->v[i], namev, false);
            if (x.t == V_ARR)
                for (int k = 0; k < x.a->n; k++) arr_push(r, x.a->v[k]);
            else if (!is_nullish(x) || a->v[i].t == V_OBJ || a->v[i].t == V_HASH)
                if (!is_nullish(x)) arr_push(r, x);
        }
        if (r->n == 0) return vnull;
        if (r->n == 1) return r->v[0];
        return varr(r);
    }
    case V_HASH: {
        Hash *h = obj.h;
        V v;
        if (hash_get(h, namev, &v)) return v;
        if (ieq(n, "Count")) return vint(h->n);
        if (ieq(n, "Keys")) {
            Arr *r = arr_new(h->n);
            for (int i = 0; i < h->n; i++) arr_push(r, h->k[i]);
            return varr(r);
        }
        if (ieq(n, "Values")) {
            Arr *r = arr_new(h->n);
            for (int i = 0; i < h->n; i++) arr_push(r, h->v[i]);
            return varr(r);
        }
        if (ieq(n, "IsReadOnly") || ieq(n, "IsFixedSize") || ieq(n, "IsSynchronized")) return vbool(false);
        if (ieq(n, "PSObject")) return psobject_view(obj);
        return vnull;
    }
    case V_OBJ: {
        Obj *o = obj.o;
        V v;
        if (hash_get(o->props, namev, &v)) return v;
        if (o->methods && hash_get(o->methods, namev, &v) && v.t == V_OBJ) { // ScriptProperty
            V getter;
            if (obj_get(v.o, "Getter", &getter) && getter.t == V_SB) {
                V self = obj;
                Arr *r = invoke_block_args(getter.sb, 0, 0, &self, 0);
                return collapse(r);
            }
        }
        if (ieq(n, "PSObject")) return psobject_view(obj);
        if (ieq(n, "PSTypeNames")) {
            Arr *names = arr_new(2);
            arr_push(names, (V){.t = V_STR, .s = o->type});
            arr_push(names, vstr("System.Object"));
            return varr(names);
        }
        if (o->cls) {
            // static members are visible through instances too
            for (Class *c = o->cls; c; c = c->base)
                for (int i = 0; i < c->nprops; i++)
                    if (c->props[i].is_static && ieq(c->props[i].name->s, n)) return c->props[i].static_val;
            if (o->cls->is_enum && ieq(n, "value__")) return vnull;
        }
        switch (o->nkind) {
        case NK_SBUILDER:
            if (ieq(n, "Length")) return vint(((SB *)o->native)->len);
            break;
        case NK_STOPWATCH: {
            double *sw = o->native;
            double el = sw[1] + (sw[2] ? now_local() - sw[0] : 0);
            if (ieq(n, "Elapsed")) return timespan_new(el);
            if (ieq(n, "ElapsedMilliseconds")) return vint((int64_t)(el * 1000));
            if (ieq(n, "ElapsedTicks")) return vint((int64_t)(el * 1e7));
            if (ieq(n, "IsRunning")) return vbool(sw[2] != 0);
            break;
        }
        case NK_HASHSET:
            if (ieq(n, "Count")) return vint(((Hash *)o->native)->n);
            break;
        case NK_QUEUE:
        case NK_STACK:
            if (ieq(n, "Count")) return vint(((Arr *)o->native)->n);
            break;
        case NK_REGEX:
            if (ieq(n, "Options")) return vstr(o->native ? "IgnoreCase" : "None");
            break;
        }
        if (ieq(n, "Count") || ieq(n, "Length")) return vint(1);
        if (ieq(n, "Message") && is_errrec(obj)) return vnull;
        return vnull;
    }
    case V_DATE: {
        bool found;
        V r = date_member(obj.d, n, &found);
        if (found) return r;
        if (ieq(n, "Count") || ieq(n, "Length")) return vint(1);
        return vnull;
    }
    case V_TYPE: {
        TypeInfo *t = obj.ty;
        if (ieq(n, "Name")) return (V){.t = V_STR, .s = t->name};
        if (ieq(n, "FullName")) return (V){.t = V_STR, .s = t->full};
        if (ieq(n, "Namespace")) {
            const char *dot = strrchr(t->full->s, '.');
            return dot ? vstrn(t->full->s, dot - t->full->s) : vnull;
        }
        if (ieq(n, "IsArray")) return vbool(t->is_array || t->kind == TK_ARRAY);
        if (ieq(n, "IsEnum")) return vbool(t->kind == TK_ENUM);
        if (ieq(n, "IsClass")) return vbool(t->kind == TK_CLASS || t->kind == TK_STRING || t->kind == TK_OTHER);
        if (ieq(n, "IsValueType"))
            return vbool(t->kind == TK_INT || t->kind == TK_LONG || t->kind == TK_DOUBLE || t->kind == TK_BOOL ||
                         t->kind == TK_DATETIME || t->kind == TK_ENUM);
        if (ieq(n, "BaseType")) {
            if (t->cls && t->cls->base) return make_type(t->cls->base->name->s, true);
            if (t->cls && t->cls->base_name) return make_type(t->cls->base_name->s, false);
            if (t->kind == TK_INT || t->kind == TK_LONG || t->kind == TK_DOUBLE || t->kind == TK_BOOL) return make_type("valuetype", true);
            if (t->kind == TK_ARRAY) return make_type("array", true);
            return make_type("object", true);
        }
        return vnull;
    }
    case V_SB:
        if (ieq(n, "Ast") || ieq(n, "Text")) return (V){.t = V_STR, .s = to_str(obj)};
        return vnull;
    case V_INT:
    case V_DBL:
    case V_BOOL:
        if (ieq(n, "Count") || ieq(n, "Length")) return vint(1);
        return vnull;
    default: return vnull;
    }
}

static void member_set(V obj, Str *name, V val, bool stat) {
    if (val.t == V_VOID) val = vnull;
    if (stat) {
        if (obj.t == V_TYPE && obj.ty->cls) {
            for (Class *c = obj.ty->cls; c; c = c->base)
                for (int i = 0; i < c->nprops; i++)
                    if (c->props[i].is_static && ieq(c->props[i].name->s, name->s)) {
                        V v = val;
                        if (c->props[i].type) v = convert_param_type(c->props[i].type, v);
                        c->props[i].static_val = v;
                        return;
                    }
        }
        rt_error("The property '%s' cannot be found on this object. Verify that the property exists and can be set.", name->s);
    }
    if (obj.t == V_REF && ieq(name->s, "Value")) {
        obj.r->v = val;
        return;
    }
    if (obj.t == V_HASH) {
        hash_set(obj.h, (V){.t = V_STR, .s = name}, val);
        return;
    }
    if (obj.t == V_OBJ) {
        Obj *o = obj.o;
        int i = hash_find(o->props, (V){.t = V_STR, .s = name});
        if (i >= 0) {
            if (o->cls) {
                for (Class *c = o->cls; c; c = c->base)
                    for (int k = 0; k < c->nprops; k++)
                        if (!c->props[k].is_static && ieq(c->props[k].name->s, name->s) && c->props[k].type)
                            val = convert_param_type(c->props[k].type, val);
            }
            o->props->v[i] = val;
            return;
        }
        if (o->cls) {
            for (Class *c = o->cls; c; c = c->base)
                for (int k = 0; k < c->nprops; k++)
                    if (c->props[k].is_static && ieq(c->props[k].name->s, name->s)) {
                        c->props[k].static_val = val;
                        return;
                    }
        }
        if (o->methods) {
            V sp;
            if (hash_get(o->methods, (V){.t = V_STR, .s = name}, &sp) && sp.t == V_OBJ) {
                V setter;
                if (obj_get(sp.o, "Setter", &setter) && setter.t == V_SB) {
                    V self = obj;
                    invoke_block_args(setter.sb, &val, 1, &self, 0);
                    return;
                }
            }
        }
        if (is_pscustom(o) || strstr(o->type->s, "Exception")) {
            hash_set(o->props, (V){.t = V_STR, .s = name}, val);
            return;
        }
    }
    if (is_nullish(obj)) rt_error("The property '%s' cannot be found on this object. Verify that the property exists and can be set.", name->s);
    rt_error("The property '%s' cannot be found on this object. Verify that the property exists and can be set.", name->s);
}

// --- indexing ---

static V index_one(V obj, V idx) {
    if (idx.t == V_REF) idx = idx.r->v;
    switch (obj.t) {
    case V_ARR: {
        if (idx.t == V_STR) {
            V n;
            if (!parse_num(idx.s->s, idx.s->len, &n)) {
                // a collection of named things: $m.Groups['year']
                for (int i = 0; i < obj.a->n; i++) {
                    V x = obj.a->v[i];
                    if (x.t == V_OBJ) {
                        V name;
                        if (obj_get(x.o, "Name", &name) && ieq(cstr(name), idx.s->s)) return x;
                    }
                }
                return vnull;
            }
        }
        int64_t i = to_int(idx);
        if (i < 0) i += obj.a->n;
        if (i < 0 || i >= obj.a->n) return vnull;
        return obj.a->v[i];
    }
    case V_STR: {
        int64_t i = to_int(idx);
        // index by character, not byte
        int nchars = 0;
        for (int k = 0; k < obj.s->len; k++)
            if (((unsigned char)obj.s->s[k] & 0xC0) != 0x80) nchars++;
        if (i < 0) i += nchars;
        if (i < 0 || i >= nchars) return vnull;
        int c = -1;
        for (int k = 0; k < obj.s->len; k++) {
            if (((unsigned char)obj.s->s[k] & 0xC0) != 0x80) c++;
            if (c == i) {
                int e = k + 1;
                while (e < obj.s->len && ((unsigned char)obj.s->s[e] & 0xC0) == 0x80) e++;
                return vstrn(obj.s->s + k, e - k);
            }
        }
        return vnull;
    }
    case V_HASH: {
        V v;
        if (hash_get(obj.h, idx, &v)) return v;
        return vnull;
    }
    case V_OBJ: {
        if (idx.t == V_STR) {
            V v;
            if (hash_get(obj.o->props, idx, &v)) return v;
        }
        int64_t i = to_int(idx);
        if (i == 0 || i == -1) return obj;
        return vnull;
    }
    case V_NULL:
    case V_VOID: rt_error("Cannot index into a null array.");
    default: {
        int64_t i = to_int(idx);
        if (i == 0 || i == -1) return obj;
        return vnull;
    }
    }
}

static V index_get(V obj, V idx) {
    if (obj.t == V_REF) obj = obj.r->v;
    if (idx.t == V_ARR && obj.t != V_HASH) {
        Arr *r = arr_new(idx.a->n);
        for (int i = 0; i < idx.a->n; i++) {
            V x = index_one(obj, idx.a->v[i]);
            if (!is_nullish(x) || obj.t == V_ARR) arr_push(r, x);
        }
        return varr(r);
    }
    if (idx.t == V_ARR && obj.t == V_HASH) {
        Arr *r = arr_new(idx.a->n);
        for (int i = 0; i < idx.a->n; i++) arr_push(r, index_one(obj, idx.a->v[i]));
        return varr(r);
    }
    return index_one(obj, idx);
}

static void index_set(V obj, V idx, V val) {
    if (val.t == V_VOID) val = vnull;
    switch (obj.t) {
    case V_ARR: {
        int64_t i = to_int(idx);
        if (i < 0) i += obj.a->n;
        if (i < 0 || i >= obj.a->n) throw_msg("System.IndexOutOfRangeException", "Index was outside the bounds of the array.");
        if (obj.a->elem) val = convert_param_type(str_c(obj.a->elem), val);
        obj.a->v[i] = val;
        return;
    }
    case V_HASH: hash_set(obj.h, idx, val); return;
    case V_OBJ:
        if (idx.t == V_STR) {
            member_set(obj, idx.s, val, false);
            return;
        }
        break;
    case V_NULL:
    case V_VOID: rt_error("Cannot index into a null array.");
    default: break;
    }
    rt_error("Unable to index into an object of type %s.", type_of(obj).ty->full->s);
}

// --- methods ---------------------------------------------------------------------------------

static V fmt_value(V v, const char *fmt); // ToString("N2") and friends
static void date_format(SB *b, double t, const char *fmt);
static V hash_enumerator(Hash *h);
static void sort_values(V *items, int n, V props, bool desc, bool cs);

#define MN(x) ieq(n, x)

__attribute__((noreturn)) static void no_method(V obj, const char *n) {
    if (is_nullish(obj)) throw_msg("System.Management.Automation.RuntimeException", "You cannot call a method on a null-valued expression.");
    throw_msg("System.Management.Automation.RuntimeException",
              "Method invocation failed because [%s] does not contain a method named '%s'.", type_of(obj).ty->full->s, n);
}
__attribute__((noreturn)) static void bad_args(const char *n, int nargs) {
    throw_msg("System.Management.Automation.MethodException",
              "Cannot find an overload for \"%s\" and the argument count: \"%d\".", n, nargs);
}
__attribute__((noreturn)) static void method_exc(const char *n, int nargs, const char *msg) {
    throw_msg("System.Management.Automation.MethodInvocationException", "Exception calling \"%s\" with \"%d\" argument(s): \"%s\"",
              n, nargs, msg);
}

static int char_count(Str *s) {
    int c = 0;
    for (int i = 0; i < s->len; i++)
        if (((unsigned char)s->s[i] & 0xC0) != 0x80) c++;
    return c;
}
// Byte offset of the i-th character (or len).
static int char_off(Str *s, int i) {
    int c = 0;
    for (int k = 0; k < s->len; k++) {
        if (((unsigned char)s->s[k] & 0xC0) != 0x80) {
            if (c == i) return k;
            c++;
        }
    }
    return s->len;
}
static int off_char(Str *s, int off) {
    int c = 0;
    for (int k = 0; k < off && k < s->len; k++)
        if (((unsigned char)s->s[k] & 0xC0) != 0x80) c++;
    return c;
}

static bool cmp_ignore_case(V *args, int nargs, int at) {
    if (nargs <= at) return false;
    const char *c = cstr(args[at]);
    return strstr(c, "IgnoreCase") != 0 || (args[at].t == V_BOOL && args[at].b) || ieq(c, "1") || ieq(c, "3") || ieq(c, "5");
}

static bool in_trim_set(Str *set, int c) {
    if (!set) return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0;
    return memchr(set->s, c, set->len) != 0;
}

static Str *trim_chars(V *args, int nargs) {
    if (!nargs) return 0;
    if (args[0].t == V_ARR) {
        SB b = {0};
        for (int i = 0; i < args[0].a->n; i++) sb_puts(&b, cstr(args[0].a->v[i]));
        return str_new(b.s ? b.s : "", b.len);
    }
    return to_str(args[0]);
}

static int str_find(Str *s, Str *t, int from, bool ic) {
    for (int i = from; i + t->len <= s->len; i++)
        if (ic ? ieqn(s->s + i, t->s, t->len) : !memcmp(s->s + i, t->s, t->len)) return i;
    return -1;
}

static V string_method(Str *s, const char *n, V *args, int nargs) {
    if (MN("ToUpper") || MN("ToUpperInvariant")) {
        Str *r = str_new(s->s, s->len);
        for (int i = 0; i < r->len; i++) r->s[i] = upper((unsigned char)r->s[i]);
        return (V){.t = V_STR, .s = r};
    }
    if (MN("ToLower") || MN("ToLowerInvariant")) {
        Str *r = str_new(s->s, s->len);
        for (int i = 0; i < r->len; i++) r->s[i] = lower((unsigned char)r->s[i]);
        return (V){.t = V_STR, .s = r};
    }
    if (MN("Trim") || MN("TrimStart") || MN("TrimEnd")) {
        Str *set = trim_chars(args, nargs);
        int st = 0, en = s->len;
        if (!MN("TrimEnd"))
            while (st < en && in_trim_set(set, (unsigned char)s->s[st])) st++;
        if (!MN("TrimStart"))
            while (en > st && in_trim_set(set, (unsigned char)s->s[en - 1])) en--;
        return vstrn(s->s + st, en - st);
    }
    if (MN("Contains")) {
        if (nargs < 1) bad_args(n, nargs);
        return vbool(str_find(s, to_str(args[0]), 0, cmp_ignore_case(args, nargs, 1)) >= 0);
    }
    if (MN("StartsWith") || MN("EndsWith")) {
        if (nargs < 1) bad_args(n, nargs);
        Str *t = to_str(args[0]);
        bool ic = cmp_ignore_case(args, nargs, 1);
        if (t->len > s->len) return vbool(false);
        const char *at = MN("StartsWith") ? s->s : s->s + s->len - t->len;
        return vbool(ic ? ieqn(at, t->s, t->len) : !memcmp(at, t->s, t->len));
    }
    if (MN("IndexOf") || MN("LastIndexOf")) {
        if (nargs < 1) bad_args(n, nargs);
        Str *t = to_str(args[0]);
        bool ic = false;
        int start = 0;
        if (nargs > 1) {
            if (is_num(args[1])) start = char_off(s, (int)to_int(args[1]));
            else ic = cmp_ignore_case(args, nargs, 1);
        }
        if (nargs > 2 && !is_num(args[2])) ic = cmp_ignore_case(args, nargs, 2);
        if (MN("IndexOf")) {
            int r = str_find(s, t, start, ic);
            return vint(r < 0 ? -1 : off_char(s, r));
        }
        int last = -1;
        for (int i = 0; (i = str_find(s, t, i, ic)) >= 0; i++) last = i;
        return vint(last < 0 ? -1 : off_char(s, last));
    }
    if (MN("IndexOfAny") || MN("LastIndexOfAny")) {
        Str *set = trim_chars(args, nargs);
        if (!set) bad_args(n, nargs);
        int r = -1;
        for (int i = 0; i < s->len; i++)
            if (memchr(set->s, s->s[i], set->len)) {
                r = i;
                if (MN("IndexOfAny")) break;
            }
        return vint(r < 0 ? -1 : off_char(s, r));
    }
    if (MN("Substring")) {
        if (nargs < 1) bad_args(n, nargs);
        int nc = char_count(s);
        int64_t st = to_int(args[0]);
        int64_t len = nargs > 1 ? to_int(args[1]) : nc - st;
        if (st < 0 || st > nc || len < 0 || st + len > nc)
            method_exc(n, nargs, st > nc || st < 0 ? "startIndex cannot be larger than length of string. (Parameter 'startIndex')"
                                                  : "Index and length must refer to a location within the string. (Parameter 'length')");
        int a = char_off(s, st), b = char_off(s, st + len);
        return vstrn(s->s + a, b - a);
    }
    if (MN("Replace")) {
        if (nargs < 2) bad_args(n, nargs);
        Str *from = to_str(args[0]), *to = to_str(args[1]);
        bool ic = cmp_ignore_case(args, nargs, 2);
        if (!from->len) method_exc(n, nargs, "The value cannot be an empty string. (Parameter 'oldValue')");
        SB b = {0};
        int i = 0;
        for (;;) {
            int j = str_find(s, from, i, ic);
            if (j < 0) break;
            sb_putn(&b, s->s + i, j - i);
            sb_putn(&b, to->s, to->len);
            i = j + from->len;
        }
        sb_putn(&b, s->s + i, s->len - i);
        return vstr_sb(&b);
    }
    if (MN("Split")) {
        // .NET Split: on a string, any of several strings/characters, or white space
        Arr *seps = arr_new(2);
        int max = INT_MAX;
        bool remove_empty = false;
        for (int i = 0; i < nargs; i++) {
            V a = args[i];
            if (i > 0 && is_num(a)) max = (int)to_int(a);
            else if (i > 0 && (strstr(cstr(a), "RemoveEmptyEntries") || strstr(cstr(a), "TrimEntries")))
                remove_empty = strstr(cstr(a), "RemoveEmptyEntries") != 0;
            else if (a.t == V_ARR)
                for (int k = 0; k < a.a->n; k++) arr_push(seps, a.a->v[k]);
            else
                arr_push(seps, a);
        }
        Arr *out = arr_new(8);
        int st = 0;
        for (int i = 0; i <= s->len && out->n < max - 1;) {
            int mlen = 0;
            if (i < s->len) {
                if (!seps->n) {
                    if (isspace((unsigned char)s->s[i])) mlen = 1;
                } else {
                    for (int k = 0; k < seps->n; k++) {
                        Str *t = to_str(seps->v[k]);
                        if (t->len && i + t->len <= s->len && !memcmp(s->s + i, t->s, t->len)) {
                            mlen = t->len;
                            break;
                        }
                    }
                }
            }
            if (mlen) {
                if (!(remove_empty && i == st)) arr_push(out, vstrn(s->s + st, i - st));
                i += mlen;
                st = i;
            } else {
                i++;
            }
        }
        if (!(remove_empty && st == s->len)) arr_push(out, vstrn(s->s + st, s->len - st));
        return varr(out);
    }
    if (MN("PadLeft") || MN("PadRight")) {
        if (nargs < 1) bad_args(n, nargs);
        int w = (int)to_int(args[0]);
        char c = nargs > 1 ? cstr(args[1])[0] : ' ';
        int have = char_count(s);
        if (have >= w) return (V){.t = V_STR, .s = s};
        SB b = {0};
        if (MN("PadRight")) sb_putn(&b, s->s, s->len);
        for (int i = have; i < w; i++) sb_putc(&b, c);
        if (MN("PadLeft")) sb_putn(&b, s->s, s->len);
        return vstr_sb(&b);
    }
    if (MN("Insert")) {
        if (nargs < 2) bad_args(n, nargs);
        int at = char_off(s, (int)to_int(args[0]));
        Str *t = to_str(args[1]);
        SB b = {0};
        sb_putn(&b, s->s, at);
        sb_putn(&b, t->s, t->len);
        sb_putn(&b, s->s + at, s->len - at);
        return vstr_sb(&b);
    }
    if (MN("Remove")) {
        if (nargs < 1) bad_args(n, nargs);
        int nc = char_count(s);
        int64_t st = to_int(args[0]);
        int64_t cnt = nargs > 1 ? to_int(args[1]) : nc - st;
        if (st < 0 || st + cnt > nc) method_exc(n, nargs, "Index and count must refer to a location within the string.");
        int a = char_off(s, st), b2 = char_off(s, st + cnt);
        SB b = {0};
        sb_putn(&b, s->s, a);
        sb_putn(&b, s->s + b2, s->len - b2);
        return vstr_sb(&b);
    }
    if (MN("ToCharArray")) {
        Arr *r = arr_new(s->len);
        r->elem = "char";
        for (int i = 0; i < s->len;) {
            int e = i + 1;
            while (e < s->len && ((unsigned char)s->s[e] & 0xC0) == 0x80) e++;
            arr_push(r, vstrn(s->s + i, e - i));
            i = e;
        }
        return varr(r);
    }
    if (MN("Equals")) {
        if (nargs < 1) bad_args(n, nargs);
        if (args[0].t != V_STR) return vbool(false);
        return vbool(cmp_ignore_case(args, nargs, 1) ? ieq(s->s, args[0].s->s) : !strcmp(s->s, args[0].s->s));
    }
    if (MN("CompareTo")) {
        int r = strcmp(s->s, cstr(args[0]));
        return vint(r < 0 ? -1 : r > 0);
    }
    if (MN("get_Chars") || MN("Chars")) return index_get((V){.t = V_STR, .s = s}, args[0]);
    if (MN("ToString") || MN("Normalize") || MN("Clone")) return (V){.t = V_STR, .s = s};
    if (MN("GetHashCode")) return vint((int32_t)hash_text(s->s, s->len, false));
    if (MN("IsNormalized")) return vbool(true);
    if (MN("Format")) return fmt_composite(s->s, nargs == 1 ? args[0] : ({ Arr *a = arr_new(nargs); for (int i = 0; i < nargs; i++) arr_push(a, args[i]); varr(a); }));
    return (V){.t = V_NULL};
}

static Arr *as_list(V v) {
    if (v.t == V_ARR) return v.a;
    Arr *a = arr_new(1);
    if (!is_nullish(v)) arr_push(a, v);
    return a;
}

static V array_method(V obj, const char *n, V *args, int nargs, bool *found) {
    Arr *a = obj.a;
    *found = true;
    if (MN("Contains")) {
        for (int i = 0; i < a->n; i++)
            if (ps_eq(a->v[i], nargs ? args[0] : vnull, true)) return vbool(true);
        return vbool(false);
    }
    if (MN("IndexOf") || MN("LastIndexOf")) {
        int r = -1;
        for (int i = 0; i < a->n; i++)
            if (ps_eq(a->v[i], args[0], true)) {
                r = i;
                if (MN("IndexOf")) break;
            }
        return vint(r);
    }
    if (MN("Add")) {
        if (a->kind == 0) method_exc(n, nargs, "Collection was of a fixed size.");
        V x = args[0];
        if (a->elem) x = convert_param_type(str_c(a->elem), x);
        arr_push(a, x);
        return a->elem ? vvoid : vint(a->n - 1);
    }
    if (MN("AddRange")) {
        Arr *src = as_list(args[0]);
        for (int i = 0; i < src->n; i++) arr_push(a, src->v[i]);
        return vvoid;
    }
    if (MN("Remove")) {
        if (a->kind == 0) method_exc(n, nargs, "Collection was of a fixed size.");
        for (int i = 0; i < a->n; i++)
            if (ps_eq(a->v[i], args[0], true)) {
                arr_remove_at(a, i);
                return a->elem ? vbool(true) : vvoid;
            }
        return a->elem ? vbool(false) : vvoid;
    }
    if (MN("RemoveAt")) {
        int64_t i = to_int(args[0]);
        if (i < 0 || i >= a->n) method_exc(n, nargs, "Index was out of range. Must be non-negative and less than the size of the collection.");
        arr_remove_at(a, i);
        return vvoid;
    }
    if (MN("RemoveRange")) {
        int64_t i = to_int(args[0]), c = to_int(args[1]);
        for (int64_t k = 0; k < c && i < a->n; k++) arr_remove_at(a, i);
        return vvoid;
    }
    if (MN("RemoveAll")) {
        int removed = 0;
        for (int i = 0; i < a->n;) {
            V x = a->v[i];
            if (args[0].t == V_SB ? to_bool(call_block_value(args[0].sb, &x, 1, &x)) : ps_eq(x, args[0], true)) {
                arr_remove_at(a, i);
                removed++;
            } else {
                i++;
            }
        }
        return vint(removed);
    }
    if (MN("Insert")) {
        int64_t i = to_int(args[0]);
        if (i < 0 || i > a->n) method_exc(n, nargs, "Index must be within the bounds of the List.");
        arr_insert(a, (int)i, args[1]);
        return vvoid;
    }
    if (MN("Clear")) {
        if (a->kind == 0) {
            for (int i = 0; i < a->n; i++) a->v[i] = vnull;
        } else {
            a->n = 0;
        }
        return vvoid;
    }
    if (MN("Reverse")) {
        for (int i = 0, j = a->n - 1; i < j; i++, j--) {
            V t = a->v[i];
            a->v[i] = a->v[j];
            a->v[j] = t;
        }
        return vvoid;
    }
    if (MN("Sort")) {
        sort_values(a->v, a->n, vnull, false, true);
        return vvoid;
    }
    if (MN("ToArray") || MN("Clone")) {
        Arr *r = arr_new(a->n);
        for (int i = 0; i < a->n; i++) arr_push(r, a->v[i]);
        if (MN("Clone")) r->kind = a->kind, r->elem = a->elem;
        return varr(r);
    }
    if (MN("GetRange")) {
        int64_t i = to_int(args[0]), c = to_int(args[1]);
        Arr *r = arr_new(c);
        r->kind = 1;
        for (int64_t k = i; k < i + c && k < a->n; k++) arr_push(r, a->v[k]);
        return varr(r);
    }
    if (MN("Find") || MN("FindAll") || MN("FindIndex") || MN("Exists") || MN("TrueForAll") || MN("FindLast")) {
        if (nargs < 1 || args[0].t != V_SB) bad_args(n, nargs);
        Arr *r = arr_new(4);
        for (int i = 0; i < a->n; i++) {
            V x = a->v[i];
            bool m = to_bool(call_block_value(args[0].sb, &x, 1, &x));
            if (MN("TrueForAll")) {
                if (!m) return vbool(false);
                continue;
            }
            if (!m) continue;
            if (MN("Find")) return x;
            if (MN("FindIndex")) return vint(i);
            if (MN("Exists")) return vbool(true);
            arr_push(r, x);
        }
        if (MN("TrueForAll")) return vbool(true);
        if (MN("Find")) return vnull;
        if (MN("FindIndex")) return vint(-1);
        if (MN("Exists")) return vbool(false);
        if (MN("FindLast")) return r->n ? r->v[r->n - 1] : vnull;
        r->kind = 1;
        return varr(r);
    }
    if (MN("Where")) {
        if (nargs < 1 || args[0].t != V_SB) bad_args(n, nargs);
        const char *mode = nargs > 1 ? cstr(args[1]) : "Default";
        int64_t count = nargs > 2 ? to_int(args[2]) : 0;
        Arr *r = arr_new(4), *rest = arr_new(4);
        bool split = ieq(mode, "Split");
        for (int i = 0; i < a->n; i++) {
            V x = a->v[i];
            bool m = to_bool(call_block_value(args[0].sb, 0, 0, &x));
            if (ieq(mode, "SkipUntil")) {
                if (m) mode = "Default_all";
                if (!ieq(mode, "Default_all")) continue;
                arr_push(r, x);
                continue;
            }
            if (ieq(mode, "Default_all")) {
                arr_push(r, x);
                continue;
            }
            if (ieq(mode, "Until")) {
                if (m) break;
                arr_push(r, x);
                continue;
            }
            if (m) {
                if (!count || r->n < count) arr_push(r, x);
                else if (split) arr_push(rest, x);
                if (ieq(mode, "First") && r->n >= (count ? count : 1)) break;
            } else if (split) {
                arr_push(rest, x);
            }
        }
        if (ieq(mode, "Last")) {
            int keep = count ? (int)count : 1;
            if (r->n > keep) {
                memmove(r->v, r->v + r->n - keep, sizeof(V) * keep);
                r->n = keep;
            }
        }
        if (split) {
            Arr *both = arr_new(2);
            arr_push(both, varr(r));
            arr_push(both, varr(rest));
            return varr(both);
        }
        r->kind = 1;
        return varr(r);
    }
    if (MN("ForEach")) {
        if (nargs < 1) bad_args(n, nargs);
        Arr *r = arr_new(a->n);
        r->kind = 1;
        for (int i = 0; i < a->n; i++) {
            V x = a->v[i];
            V res;
            if (args[0].t == V_SB) res = call_block_value(args[0].sb, args + 1, nargs - 1, &x);
            else if (args[0].t == V_TYPE) {
                bool ok;
                res = cast_to(args[0], x, true, &ok);
            } else if (nargs > 1) res = call_method(x, to_str(args[0]), args + 1, nargs - 1, false);
            else res = get_member(x, args[0], false);
            if (res.t == V_ARR)
                for (int k = 0; k < res.a->n; k++) arr_push(r, res.a->v[k]);
            else if (res.t != V_VOID && !(is_nullish(res) && args[0].t == V_SB))
                arr_push(r, res);
        }
        return varr(r);
    }
    if (MN("GetEnumerator")) return obj;
    if (MN("CopyTo")) {
        if (nargs >= 1 && args[0].t == V_ARR) {
            int at = nargs > 1 ? (int)to_int(args[1]) : 0;
            for (int i = 0; i < a->n && at + i < args[0].a->n; i++) args[0].a->v[at + i] = a->v[i];
        }
        return vvoid;
    }
    if (MN("Get") || MN("get_Item") || MN("Item")) return index_get(obj, args[0]);
    if (MN("Set") || MN("set_Item")) {
        index_set(obj, args[0], args[1]);
        return vvoid;
    }
    if (MN("Equals")) return vbool(args[0].t == V_ARR && args[0].a == a);
    *found = false;
    return vnull;
}

static V hash_method(V obj, const char *n, V *args, int nargs, bool *found) {
    Hash *h = obj.h;
    *found = true;
    if (MN("ContainsKey") || MN("Contains")) return vbool(hash_find(h, args[0]) >= 0);
    if (MN("ContainsValue")) {
        for (int i = 0; i < h->n; i++)
            if (ps_eq(h->v[i], args[0], false)) return vbool(true);
        return vbool(false);
    }
    if (MN("Add")) {
        if (nargs < 2) bad_args(n, nargs);
        if (hash_find(h, args[0]) >= 0)
            method_exc(n, nargs, cstr(vstrf("Item has already been added. Key in dictionary: '%s'  Key being added: '%s'",
                                            cstr(args[0]), cstr(args[0]))));
        hash_set(h, args[0], args[1]);
        return vvoid;
    }
    if (MN("Remove")) {
        bool r = hash_remove(h, args[0]);
        return nargs == 1 && 0 ? vbool(r) : vvoid;
    }
    if (MN("Clear")) {
        h->n = 0;
        if (h->idx) hash_reindex(h);
        return vvoid;
    }
    if (MN("Clone")) return vhash(hash_copy(h));
    if (MN("GetEnumerator")) return hash_enumerator(h);
    if (MN("TryGetValue")) {
        V v;
        bool ok = hash_get(h, args[0], &v);
        if (nargs > 1 && args[1].t == V_REF) args[1].r->v = ok ? v : vnull;
        return vbool(ok);
    }
    if (MN("get_Item") || MN("Item")) return index_get(obj, args[0]);
    if (MN("set_Item")) {
        hash_set(h, args[0], args[1]);
        return vvoid;
    }
    if (MN("Keys")) return get_member(obj, vstr("Keys"), false);
    *found = false;
    return vnull;
}

static V hash_enumerator(Hash *h) {
    Arr *r = arr_new(h->n);
    for (int i = 0; i < h->n; i++) {
        Obj *e = obj_new("System.Collections.DictionaryEntry");
        obj_set(e, "Key", h->k[i]);
        obj_set(e, "Value", h->v[i]);
        obj_set(e, "Name", h->k[i]);
        arr_push(r, vobj(e));
    }
    return varr(r);
}

static V date_member(double t, const char *n, bool *found) {
    DT d = dt_split(t);
    *found = true;
    if (MN("Year")) return vint(d.year);
    if (MN("Month")) return vint(d.month);
    if (MN("Day")) return vint(d.day);
    if (MN("Hour")) return vint(d.hour);
    if (MN("Minute")) return vint(d.min);
    if (MN("Second")) return vint(d.sec);
    if (MN("Millisecond")) return vint(d.ms);
    if (MN("DayOfWeek")) return vstr(date_names_day[d.wday]);
    if (MN("DayOfYear")) return vint(d.yday);
    if (MN("Date")) return vdate(dt_make(d.year, d.month, d.day, 0, 0, 0));
    if (MN("TimeOfDay")) return timespan_new(d.hour * 3600 + d.min * 60 + d.sec + d.ms / 1000.0);
    if (MN("Ticks")) return vint((int64_t)((t + 62135596800.0) * 1e7));
    if (MN("Kind")) return vstr("Local");
    if (MN("DateTime")) {
        SB b = {0};
        date_format(&b, t, "dddd, MMMM d, yyyy h:mm:ss tt");
        return vstr_sb(&b);
    }
    *found = false;
    return vnull;
}

static double add_months(double t, int months) {
    DT d = dt_split(t);
    int m = d.month - 1 + months;
    int y = d.year + (m >= 0 ? m / 12 : (m - 11) / 12);
    m = ((m % 12) + 12) % 12 + 1;
    int day = d.day > days_in_month(y, m) ? days_in_month(y, m) : d.day;
    return dt_make(y, m, day, d.hour, d.min, d.sec) + d.ms / 1000.0;
}

static V date_method(double t, const char *n, V *args, int nargs, bool *found) {
    *found = true;
    double x = nargs ? to_dbl(args[0]) : 0;
    if (MN("AddDays")) return vdate(t + x * 86400);
    if (MN("AddHours")) return vdate(t + x * 3600);
    if (MN("AddMinutes")) return vdate(t + x * 60);
    if (MN("AddSeconds")) return vdate(t + x);
    if (MN("AddMilliseconds")) return vdate(t + x / 1000);
    if (MN("AddTicks")) return vdate(t + x / 1e7);
    if (MN("AddMonths")) return vdate(add_months(t, (int)x));
    if (MN("AddYears")) return vdate(add_months(t, (int)x * 12));
    if (MN("Add")) {
        double s;
        if (nargs && timespan_secs(args[0], &s)) return vdate(t + s);
        bad_args(n, nargs);
    }
    if (MN("Subtract")) {
        double s;
        if (nargs && args[0].t == V_DATE) return timespan_new(t - args[0].d);
        if (nargs && timespan_secs(args[0], &s)) return vdate(t - s);
        bad_args(n, nargs);
    }
    if (MN("ToString")) {
        SB b = {0};
        date_format(&b, t, nargs ? cstr(args[0]) : "MM/dd/yyyy HH:mm:ss");
        return vstr_sb(&b);
    }
    const char *f = MN("ToShortDateString") ? "M/d/yyyy" : MN("ToLongDateString") ? "dddd, MMMM d, yyyy"
                  : MN("ToShortTimeString") ? "h:mm tt" : MN("ToLongTimeString") ? "h:mm:ss tt" : 0;
    if (f) {
        SB b = {0};
        date_format(&b, t, f);
        return vstr_sb(&b);
    }
    if (MN("ToUniversalTime") || MN("ToLocalTime")) return vdate(t);
    if (MN("CompareTo")) {
        double o;
        if (!nargs || !to_date(args[0], &o)) bad_args(n, nargs);
        return vint(t < o ? -1 : t > o);
    }
    if (MN("Equals")) {
        double o;
        return vbool(nargs && to_date(args[0], &o) && o == t);
    }
    if (MN("ToFileTime")) return vint((int64_t)((t + 11644473600.0) * 1e7));
    *found = false;
    return vnull;
}

static V obj_native_method(V obj, const char *n, V *args, int nargs, bool *found) {
    Obj *o = obj.o;
    *found = true;
    switch (o->nkind) {
    case NK_SBUILDER: {
        SB *b = o->native;
        if (MN("Append")) {
            if (nargs >= 2 && is_num(args[1]) && args[0].t == V_STR && args[0].s->len == 1) { // Append(char, count)
                for (int64_t i = 0; i < to_int(args[1]); i++) sb_putn(b, args[0].s->s, 1);
            } else if (nargs) {
                Str *s = to_str(args[0]);
                sb_putn(b, s->s, s->len);
            }
            return obj;
        }
        if (MN("AppendLine")) {
            if (nargs) {
                Str *s = to_str(args[0]);
                sb_putn(b, s->s, s->len);
            }
            sb_putc(b, '\n');
            return obj;
        }
        if (MN("AppendFormat")) {
            Arr *a = arr_new(nargs);
            for (int i = 1; i < nargs; i++) arr_push(a, args[i]);
            Str *s = to_str(fmt_composite(cstr(args[0]), varr(a)));
            sb_putn(b, s->s, s->len);
            return obj;
        }
        if (MN("Insert")) {
            int at = (int)to_int(args[0]);
            Str *s = to_str(args[1]);
            if (at < 0 || at > b->len) method_exc(n, nargs, "Index was out of range.");
            sb_grow(b, s->len);
            memmove(b->s + at + s->len, b->s + at, b->len - at + 1);
            memcpy(b->s + at, s->s, s->len);
            b->len += s->len;
            return obj;
        }
        if (MN("Remove")) {
            int at = (int)to_int(args[0]), cnt = (int)to_int(args[1]);
            if (at < 0 || at + cnt > b->len) method_exc(n, nargs, "Index was out of range.");
            memmove(b->s + at, b->s + at + cnt, b->len - at - cnt + 1);
            b->len -= cnt;
            return obj;
        }
        if (MN("Replace")) {
            Str *cur = str_new(b->s ? b->s : "", b->len);
            V r = string_method(cur, "Replace", args, nargs);
            b->len = 0;
            sb_putn(b, r.s->s, r.s->len);
            return obj;
        }
        if (MN("Clear")) {
            b->len = 0;
            if (b->s) b->s[0] = 0;
            return obj;
        }
        if (MN("ToString")) return vstrn(b->s ? b->s : "", b->len);
        break;
    }
    case NK_STOPWATCH: {
        double *sw = o->native;
        if (MN("Start")) {
            if (!sw[2]) sw[0] = now_local(), sw[2] = 1;
            return vvoid;
        }
        if (MN("Stop")) {
            if (sw[2]) sw[1] += now_local() - sw[0], sw[2] = 0;
            return vvoid;
        }
        if (MN("Reset")) {
            sw[1] = sw[2] = 0;
            return vvoid;
        }
        if (MN("Restart")) {
            sw[1] = 0;
            sw[0] = now_local();
            sw[2] = 1;
            return vvoid;
        }
        break;
    }
    case NK_RANDOM: {
        uint64_t *st = o->native;
        if (MN("Next")) {
            int64_t lo = 0, hi = INT32_MAX;
            if (nargs == 1) hi = to_int(args[0]);
            if (nargs >= 2) lo = to_int(args[0]), hi = to_int(args[1]);
            if (hi <= lo) return vint(lo);
            return vint(lo + (int64_t)(rng_next(st) % (uint64_t)(hi - lo)));
        }
        if (MN("NextDouble")) return vdbl(rng_double(st));
        break;
    }
    case NK_REGEX: {
        bool icase = o->native != 0;
        Regex *re = regex_get(o->tostr->s, icase);
        if (MN("IsMatch")) {
            Str *s = to_str(args[0]);
            int caps[2 * (re->ngroups + 1)];
            return vbool(re_search(re, s->s, s->len, 0, caps, 0));
        }
        if (MN("Match")) return regex_matches(re, to_str(args[0]), false);
        if (MN("Matches")) return regex_matches(re, to_str(args[0]), true);
        if (MN("Replace")) return regex_replace(to_str(args[0]), re, args[1], nargs > 2 ? (int)to_int(args[2]) : -1);
        if (MN("Split")) {
            Arr *out = arr_new(4);
            split_one(out, to_str(args[0]), (V){.t = V_STR, .s = o->tostr}, nargs > 1 ? (int)to_int(args[1]) : 0, !icase, false);
            return varr(out);
        }
        if (MN("GetGroupNames")) {
            Arr *r = arr_new(re->ngroups + 1);
            for (int g = 0; g <= re->ngroups; g++) arr_push(r, re->names[g] ? vstr(re->names[g]) : vstrf("%d", g));
            return varr(r);
        }
        break;
    }
    case NK_HASHSET: {
        Hash *h = o->native;
        if (MN("Add")) {
            if (hash_find(h, args[0]) >= 0) return vbool(false);
            hash_set(h, args[0], vbool(true));
            return vbool(true);
        }
        if (MN("Contains")) return vbool(hash_find(h, args[0]) >= 0);
        if (MN("Remove")) return vbool(hash_remove(h, args[0]));
        if (MN("Clear")) {
            h->n = 0;
            if (h->idx) hash_reindex(h);
            return vvoid;
        }
        if (MN("UnionWith") || MN("IntersectWith") || MN("ExceptWith")) {
            Arr *other = as_list(args[0]);
            if (MN("UnionWith"))
                for (int i = 0; i < other->n; i++) hash_set(h, other->v[i], vbool(true));
            else {
                Hash *o2 = hash_new();
                for (int i = 0; i < other->n; i++) hash_set(o2, other->v[i], vbool(true));
                for (int i = 0; i < h->n;) {
                    bool in = hash_find(o2, h->k[i]) >= 0;
                    if (MN("IntersectWith") ? !in : in) hash_remove(h, h->k[i]);
                    else i++;
                }
            }
            return vvoid;
        }
        if (MN("ToArray") || MN("GetEnumerator")) {
            Arr *r = arr_new(h->n);
            for (int i = 0; i < h->n; i++) arr_push(r, h->k[i]);
            return varr(r);
        }
        break;
    }
    case NK_QUEUE:
    case NK_STACK: {
        Arr *a = o->native;
        if (MN("Enqueue") || MN("Push")) {
            arr_push(a, args[0]);
            return vvoid;
        }
        if (MN("Dequeue") || MN("Pop") || MN("Peek")) {
            if (!a->n) method_exc(n, nargs, o->nkind == NK_QUEUE ? "Queue empty." : "Stack empty.");
            V v = o->nkind == NK_QUEUE ? a->v[0] : a->v[a->n - 1];
            if (!MN("Peek")) {
                if (o->nkind == NK_QUEUE) arr_remove_at(a, 0);
                else a->n--;
            }
            return v;
        }
        if (MN("Contains")) return contains_op(varr(a), args[0], false);
        if (MN("Clear")) {
            a->n = 0;
            return vvoid;
        }
        if (MN("ToArray") || MN("GetEnumerator")) {
            Arr *r = arr_new(a->n);
            for (int i = 0; i < a->n; i++) arr_push(r, o->nkind == NK_QUEUE ? a->v[i] : a->v[a->n - 1 - i]);
            return varr(r);
        }
        break;
    }
    case NK_ENCODING: {
        V wn;
        bool utf16 = obj_get(o, "WebName", &wn) && !strcmp(cstr(wn), "utf-16");
        if (MN("GetBytes")) {
            Str *s = to_str(args[0]);
            Arr *r = arr_new(s->len);
            r->elem = "byte";
            if (!utf16) {
                for (int i = 0; i < s->len; i++) arr_push(r, vint((unsigned char)s->s[i]));
            } else {
                for (int i = 0; i < s->len; i++) arr_push(r, vint((unsigned char)s->s[i])), arr_push(r, vint(0));
            }
            return varr(r);
        }
        if (MN("GetString")) {
            Arr *a = as_list(args[0]);
            SB b = {0};
            for (int i = 0; i < a->n; i += utf16 ? 2 : 1) sb_putc(&b, (char)to_int(a->v[i]));
            return vstr_sb(&b);
        }
        break;
    }
    }
    *found = false;
    return vnull;
}

static V call_script_method(V obj, Str *name, V *args, int nargs, bool *found) {
    *found = false;
    Obj *o = obj.o;
    if (o->cls) {
        Class *owner;
        Method *m = find_method(o->cls, name->s, nargs, false, &owner);
        if (m) {
            *found = true;
            return run_method(owner, m, &obj, args, nargs);
        }
        for (Class *c = o->cls; c; c = c->base)
            for (int i = 0; i < c->nmethods; i++)
                if (!c->methods[i].is_ctor && ieq(c->methods[i].name->s, name->s)) bad_args(name->s, nargs);
    }
    if (o->methods) {
        V sb;
        if (hash_get(o->methods, (V){.t = V_STR, .s = name}, &sb) && sb.t == V_SB) {
            *found = true;
            Arr *r = invoke_block_args(sb.sb, args, nargs, &obj, 0);
            return collapse(r);
        }
    }
    return vnull;
}

static V call_method(V obj, Str *name, V *args, int nargs, bool stat) {
    const char *n = name->s;
    if (stat) {
        if (obj.t != V_TYPE) rt_error("Unable to find static method '%s': the left side is not a type.", n);
        V static_call(TypeInfo * t, const char *n, V *args, int nargs);
        return static_call(obj.ty, n, args, nargs);
    }
    if (obj.t == V_REF) obj = obj.r->v;
    // methods every object has
    if (MN("GetType") && nargs == 0) {
        if (is_nullish(obj)) no_method(obj, n);
        return type_of(obj);
    }
    switch (obj.t) {
    case V_NULL:
    case V_VOID: no_method(obj, n);
    case V_STR: {
        V r = string_method(obj.s, n, args, nargs);
        if (r.t != V_NULL) return r;
        break;
    }
    case V_INT:
    case V_DBL:
    case V_BOOL:
        if (MN("ToString")) {
            if (nargs && obj.t != V_BOOL) return fmt_value(obj, cstr(args[0]));
            return (V){.t = V_STR, .s = to_str(obj)};
        }
        if (MN("CompareTo")) {
            bool ok;
            return vint(ps_cmp(obj, args[0], false, &ok));
        }
        if (MN("Equals")) return vbool(nargs && is_num(args[0]) == is_num(obj) && ps_eq(obj, args[0], true));
        if (MN("GetHashCode")) return vint(obj.t == V_INT ? (int32_t)obj.i : (int32_t)key_hash(obj));
        if (MN("GetTypeCode")) return vstr(type_of(obj).ty->name->s);
        break;
    case V_ARR: {
        bool found;
        V r = array_method(obj, n, args, nargs, &found);
        if (found) return r;
        if (MN("ToString")) return vstr(obj.a->kind ? "System.Collections.ArrayList" : "System.Object[]");
        // member enumeration: call the method on each element
        Arr *out = arr_new(obj.a->n);
        for (int i = 0; i < obj.a->n; i++) {
            V x = call_method(obj.a->v[i], name, args, nargs, false);
            if (x.t != V_VOID) arr_push(out, x);
        }
        return collapse(out);
    }
    case V_HASH: {
        bool found;
        V r = hash_method(obj, n, args, nargs, &found);
        if (found) return r;
        if (MN("ToString")) return (V){.t = V_STR, .s = to_str(obj)};
        break;
    }
    case V_DATE: {
        bool found;
        V r = date_method(obj.d, n, args, nargs, &found);
        if (found) return r;
        break;
    }
    case V_SB:
        if (MN("Invoke") || MN("InvokeReturnAsIs")) {
            Arr *r = invoke_block_args(obj.sb, args, nargs, 0, 0);
            if (MN("InvokeReturnAsIs")) return collapse(r);
            return varr(r);
        }
        if (MN("GetNewClosure")) return obj;
        if (MN("ToString")) return (V){.t = V_STR, .s = to_str(obj)};
        break;
    case V_TYPE:
        if (MN("ToString")) return (V){.t = V_STR, .s = obj.ty->full};
        if (MN("IsAssignableFrom") || MN("IsSubclassOf")) return vbool(false);
        if (MN("GetMethods") || MN("GetProperties")) return varr_empty();
        break;
    case V_OBJ: {
        bool found;
        V r = call_script_method(obj, name, args, nargs, &found);
        if (found) return r;
        r = obj_native_method(obj, n, args, nargs, &found);
        if (found) return r;
        double secs;
        if (timespan_secs(obj, &secs)) {
            if (MN("Add")) return timespan_new(secs + ({ double o2 = 0; timespan_secs(args[0], &o2); o2; }));
            if (MN("Subtract")) return timespan_new(secs - ({ double o2 = 0; timespan_secs(args[0], &o2); o2; }));
            if (MN("Negate")) return timespan_new(-secs);
            if (MN("Duration")) return timespan_new(fabs(secs));
            if (MN("ToString") && nargs) {
                // custom TimeSpan formats like "hh\:mm\:ss"
                SB b = {0};
                const char *f = cstr(args[0]);
                double a = fabs(secs);
                int64_t whole = (int64_t)a;
                for (const char *p = f; *p; p++) {
                    if (*p == '\\' && p[1]) {
                        sb_putc(&b, *++p);
                        continue;
                    }
                    int cnt = 1;
                    while (p[cnt] == *p) cnt++;
                    char buf[32];
                    if (*p == 'h') snprintf(buf, sizeof buf, cnt > 1 ? "%02lld" : "%lld", (long long)(whole / 3600 % 24));
                    else if (*p == 'm') snprintf(buf, sizeof buf, cnt > 1 ? "%02lld" : "%lld", (long long)(whole / 60 % 60));
                    else if (*p == 's') snprintf(buf, sizeof buf, cnt > 1 ? "%02lld" : "%lld", (long long)(whole % 60));
                    else if (*p == 'd') snprintf(buf, sizeof buf, "%0*lld", cnt, (long long)(whole / 86400));
                    else if (*p == 'f') snprintf(buf, sizeof buf, "%0*lld", cnt, (long long)((a - whole) * pow(10, cnt)));
                    else if (*p == 'c' && cnt == 1) snprintf(buf, sizeof buf, "%s", cstr(obj));
                    else {
                        sb_putc(&b, *p);
                        continue;
                    }
                    sb_puts(&b, buf);
                    p += cnt - 1;
                }
                return vstr_sb(&b);
            }
        }
        if (obj.o->cls && obj.o->cls->is_enum) {
            if (MN("HasFlag")) {
                V x;
                obj_get(obj.o, "value__", &x);
                int64_t f = to_int(args[0]);
                return vbool((x.i & f) == f);
            }
        }
        if (MN("ToString")) {
            if (nargs && obj.o->cls && obj.o->cls->is_enum) {
                V x;
                obj_get(obj.o, "value__", &x);
                if (ieq(cstr(args[0]), "D")) return (V){.t = V_STR, .s = to_str(x)};
            }
            return (V){.t = V_STR, .s = to_str(obj)};
        }
        if (MN("Equals")) return vbool(nargs && ps_eq(obj, args[0], false));
        if (MN("GetHashCode")) return vint((int32_t)((uintptr_t)obj.o >> 4));
        if (MN("Clone") || MN("Copy") || MN("psobject.Copy")) {
            Obj *c = obj_new(obj.o->type->s);
            *c = *obj.o;
            c->props = hash_copy(obj.o->props);
            return vobj(c);
        }
        if (MN("CompareTo")) {
            bool ok;
            return vint(ps_cmp(obj, args[0], false, &ok));
        }
        // a Match: NextMatch() is not kept; Result("$1") expands a replacement
        if (MN("Result")) return vstr(cstr(args[0]));
        break;
    }
    default: break;
    }
    if (MN("ToString")) return (V){.t = V_STR, .s = to_str(obj)};
    if (MN("Equals")) return vbool(nargs && ps_eq(obj, args[0], false));
    no_method(obj, n);
}

// --- files -----------------------------------------------------------------------------------

static char g_cwd[PATH_MAX];

static const char *cwd(void) {
    if (!getcwd(g_cwd, sizeof g_cwd)) snprintf(g_cwd, sizeof g_cwd, "/");
    return g_cwd;
}

static V pwd_value(void) {
    Obj *o = obj_new("System.Management.Automation.PathInfo");
    obj_set(o, "Path", vstr(cwd()));
    obj_set(o, "Drive", vstr("/"));
    obj_set(o, "Provider", vstr("Microsoft.PowerShell.Core\\FileSystem"));
    obj_set(o, "ProviderPath", vstr(cwd()));
    o->tostr = str_c(cwd());
    return vobj(o);
}

// ~ and relative paths to an absolute, normalized path (no symlinks resolved).
static char *full_path(const char *p) {
    char buf[PATH_MAX * 2];
    if (p[0] == '~' && (p[1] == '/' || !p[1])) {
        const char *home = getenv("HOME");
        snprintf(buf, sizeof buf, "%s%s", home && *home ? home : "/", p + 1);
    } else if (p[0] == '/') {
        snprintf(buf, sizeof buf, "%s", p);
    } else {
        snprintf(buf, sizeof buf, "%s/%s", cwd(), p);
    }
    // normalize . and ..
    char *parts[256];
    int n = 0;
    char *save;
    for (char *t = strtok_r(buf, "/", &save); t && n < 256; t = strtok_r(0, "/", &save)) {
        if (!strcmp(t, ".") || !*t) continue;
        if (!strcmp(t, "..")) {
            if (n) n--;
            continue;
        }
        parts[n++] = t;
    }
    SB b = {0};
    for (int i = 0; i < n; i++) {
        sb_putc(&b, '/');
        sb_puts(&b, parts[i]);
    }
    if (!b.len) sb_putc(&b, '/');
    return b.s;
}

static void mode_string(char *m, struct stat *st) {
    // Mode as PowerShell shows it: d (directory), a (archive), r (read-only), h, s, l (link)
    snprintf(m, 7, "%c%c%c%c%c%c", S_ISDIR(st->st_mode) ? 'd' : '-', S_ISDIR(st->st_mode) ? '-' : 'a',
             (st->st_mode & 0200) ? '-' : 'r', '-', '-', S_ISLNK(st->st_mode) ? 'l' : '-');
}
static void unix_mode(char *m, struct stat *st) {
    const char *rwx = "rwxrwxrwx";
    m[0] = S_ISDIR(st->st_mode) ? 'd' : S_ISLNK(st->st_mode) ? 'l' : '-';
    for (int i = 0; i < 9; i++) m[i + 1] = (st->st_mode & (0400 >> i)) ? rwx[i] : '-';
    m[10] = 0;
}

static double local_of(time_t t) {
    struct tm tmv;
    if (!localtime_r(&t, &tmv)) return (double)t;
    return dt_make(tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

// A FileInfo / DirectoryInfo object for a path.
static V file_item(const char *path, bool *ok) {
    struct stat st;
    char *full = full_path(path);
    if (lstat(full, &st) != 0 && stat(full, &st) != 0) {
        *ok = false;
        return vnull;
    }
    *ok = true;
    bool dir = S_ISDIR(st.st_mode);
    Obj *o = obj_new(dir ? "System.IO.DirectoryInfo" : "System.IO.FileInfo");
    const char *name = strrchr(full, '/');
    name = name && name[1] ? name + 1 : full;
    char mode[8], um[12];
    mode_string(mode, &st);
    unix_mode(um, &st);
    char parent[PATH_MAX];
    snprintf(parent, sizeof parent, "%s", full);
    char *sl = strrchr(parent, '/');
    if (sl == parent) parent[1] = 0;
    else if (sl) *sl = 0;
    const char *dot = strrchr(name, '.');
    bool has_ext = dot && dot != name;
    obj_set(o, "PSPath", vstrf("Microsoft.PowerShell.Core\\FileSystem::%s", full));
    obj_set(o, "PSParentPath", vstrf("Microsoft.PowerShell.Core\\FileSystem::%s", parent));
    obj_set(o, "PSChildName", vstr(name));
    obj_set(o, "PSIsContainer", vbool(dir));
    obj_set(o, "Mode", vstr(mode));
    obj_set(o, "UnixMode", vstr(um));
    obj_set(o, "Name", vstr(name));
    obj_set(o, "FullName", vstr(full));
    if (dir) {
        obj_set(o, "Parent", vstr(parent));
        obj_set(o, "Root", vstr("/"));
    } else {
        obj_set(o, "Length", vint((int64_t)st.st_size));
        obj_set(o, "DirectoryName", vstr(parent));
        obj_set(o, "Directory", vstr(parent));
        obj_set(o, "IsReadOnly", vbool(!(st.st_mode & 0200)));
    }
    obj_set(o, "Extension", has_ext ? vstr(dot) : vstr(""));
    obj_set(o, "BaseName", dir || !has_ext ? vstr(name) : vstrn(name, dot - name));
    obj_set(o, "Exists", vbool(true));
    obj_set(o, "CreationTime", vdate(local_of(st.st_ctime)));
    obj_set(o, "LastWriteTime", vdate(local_of(st.st_mtime)));
    obj_set(o, "LastAccessTime", vdate(local_of(st.st_atime)));
    obj_set(o, "Attributes", vstr(dir ? "Directory" : "Archive"));
    obj_set(o, "LinkType", vnull);
    o->tostr = str_c(full);
    return vobj(o);
}

static V read_file_lines(const char *path, bool *ok) {
    int len;
    char *t = read_file(full_path(path), &len);
    if (!t) {
        *ok = false;
        return vnull;
    }
    *ok = true;
    Arr *a = arr_new(16);
    int st = 0;
    for (int i = 0; i < len; i++) {
        if (t[i] == '\n') {
            int e = i;
            if (e > st && t[e - 1] == '\r') e--;
            arr_push(a, vstrn(t + st, e - st));
            st = i + 1;
        }
    }
    if (st < len) arr_push(a, vstrn(t + st, len - st));
    return varr(a);
}

static bool write_all(const char *path, const char *data, int len, bool append) {
    int fd = open(full_path(path), O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0644);
    if (fd < 0) return false;
    int off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) {
            close(fd);
            return false;
        }
        off += w;
    }
    close(fd);
    return true;
}

static bool rm_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return false;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char sub[PATH_MAX];
                snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
                rm_tree(sub);
            }
            closedir(d);
        }
        return rmdir(path) == 0;
    }
    return unlink(path) == 0;
}

static bool copy_file(const char *from, const char *to) {
    int len;
    char *t = read_file(from, &len);
    if (!t) return false;
    struct stat st;
    stat(from, &st);
    int fd = open(to, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (fd < 0) return false;
    int off = 0;
    while (off < len) {
        ssize_t w = write(fd, t + off, len - off);
        if (w <= 0) break;
        off += w;
    }
    close(fd);
    return off == len;
}

static bool copy_tree(const char *from, const char *to) {
    struct stat st;
    if (stat(from, &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return copy_file(from, to);
    mkdir(to, 0755);
    DIR *d = opendir(from);
    if (!d) return false;
    struct dirent *e;
    bool ok = true;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char a[PATH_MAX], b[PATH_MAX];
        snprintf(a, sizeof a, "%s/%s", from, e->d_name);
        snprintf(b, sizeof b, "%s/%s", to, e->d_name);
        ok &= copy_tree(a, b);
    }
    closedir(d);
    return ok;
}

static bool mkdir_p(const char *path) {
    char buf[PATH_MAX];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    return mkdir(buf, 0755) == 0 || errno == EEXIST;
}

static V new_guid(void) {
    if (!g_rng_state) g_rng_state = (uint64_t)now_local() * 1000003 ^ getpid();
    uint8_t b[16];
    for (int i = 0; i < 16; i++) b[i] = rng_next(&g_rng_state) >> 24;
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    char s[40];
    snprintf(s, sizeof s, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3],
             b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    Obj *o = obj_new("System.Guid");
    obj_set(o, "Guid", vstr(s));
    o->tostr = str_c(s);
    return vobj(o);
}

// --- static members --------------------------------------------------------------------------

static V encoding_obj(const char *name) {
    V v = native_new(NK_ENCODING, "System.Text.UTF8Encoding");
    v.o->tostr = str_c(name);
    obj_set(v.o, "EncodingName", vstr(name));
    obj_set(v.o, "WebName", vstr(strstr(name, "UTF-8") ? "utf-8" : strstr(name, "Unicode") ? "utf-16" : strstr(name, "ASCII") ? "us-ascii" : "utf-8"));
    return v;
}

static V static_member(TypeInfo *t, const char *n) {
    switch (t->kind) {
    case TK_CLASS:
        for (Class *c = t->cls; c; c = c->base)
            for (int i = 0; i < c->nprops; i++)
                if (c->props[i].is_static && ieq(c->props[i].name->s, n)) return c->props[i].static_val;
        return vnull;
    case TK_ENUM: {
        bool ok;
        V r = enum_value(t->cls, vstr(n), &ok);
        if (!ok) rt_error("Unable to find static member '%s' in enum [%s].", n, t->full->s);
        return r;
    }
    case TK_MATH:
        if (MN("PI")) return vdbl(M_PI);
        if (MN("E")) return vdbl(M_E);
        if (MN("Tau")) return vdbl(2 * M_PI);
        break;
    case TK_INT: if (MN("MaxValue")) return vint(INT32_MAX); if (MN("MinValue")) return vint(INT32_MIN); break;
    case TK_LONG: if (MN("MaxValue")) return vint(INT64_MAX); if (MN("MinValue")) return vint(INT64_MIN); break;
    case TK_BYTE: if (MN("MaxValue")) return vint(255); if (MN("MinValue")) return vint(0); break;
    case TK_SHORT: if (MN("MaxValue")) return vint(32767); if (MN("MinValue")) return vint(-32768); break;
    case TK_UINT: if (MN("MaxValue")) return vint(4294967295LL); if (MN("MinValue")) return vint(0); break;
    case TK_DOUBLE:
    case TK_FLOAT:
    case TK_DECIMAL:
        if (MN("MaxValue")) return vdbl(t->kind == TK_FLOAT ? 3.40282347e38 : 1.7976931348623157e308);
        if (MN("MinValue")) return vdbl(t->kind == TK_FLOAT ? -3.40282347e38 : -1.7976931348623157e308);
        if (MN("NaN")) return vdbl(NAN);
        if (MN("PositiveInfinity")) return vdbl(INFINITY);
        if (MN("NegativeInfinity")) return vdbl(-INFINITY);
        if (MN("Epsilon")) return vdbl(4.9406564584124654e-324);
        break;
    case TK_STRING:
        if (MN("Empty")) return vstr("");
        break;
    case TK_BOOL:
        if (MN("TrueString")) return vstr("True");
        if (MN("FalseString")) return vstr("False");
        break;
    case TK_DATETIME:
        if (MN("Now")) return vdate(now_local());
        if (MN("Today")) {
            DT d = dt_split(now_local());
            return vdate(dt_make(d.year, d.month, d.day, 0, 0, 0));
        }
        if (MN("UtcNow")) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            return vdate(ts.tv_sec + ts.tv_nsec / 1e9);
        }
        if (MN("MinValue")) return vdate(dt_make(1, 1, 1, 0, 0, 0));
        if (MN("MaxValue")) return vdate(dt_make(9999, 12, 31, 23, 59, 59.9999999));
        break;
    case TK_TIMESPAN:
        if (MN("Zero")) return timespan_new(0);
        if (MN("MaxValue")) return timespan_new(922337203685.4775807);
        break;
    case TK_ENV:
        if (MN("NewLine")) return vstr("\n");
        if (MN("MachineName")) {
            char h[256] = "exs";
            gethostname(h, sizeof h);
            return vstr(h);
        }
        if (MN("UserName")) {
            const char *u = getenv("USER");
            return vstr(u ? u : "root");
        }
        if (MN("CurrentDirectory")) return vstr(cwd());
        if (MN("ProcessorCount")) return vint(1);
        if (MN("Is64BitOperatingSystem") || MN("Is64BitProcess")) return vbool(true);
        if (MN("ProcessId")) return vint(getpid());
        if (MN("TickCount") || MN("TickCount64")) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return vint((int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
        }
        if (MN("OSVersion")) {
            Obj *o = obj_new("System.OperatingSystem");
            obj_set(o, "Platform", vstr("Unix"));
            obj_set(o, "VersionString", vstr("exs"));
            o->tostr = str_c("Unix exs");
            return vobj(o);
        }
        if (MN("Version")) {
            bool ok;
            return version_new("8.0.0", &ok);
        }
        if (MN("CommandLine")) return vstr("pwsh");
        break;
    case TK_PATH:
        if (MN("DirectorySeparatorChar") || MN("AltDirectorySeparatorChar")) return vstr("/");
        if (MN("PathSeparator")) return vstr(":");
        break;
    case TK_ENCODING:
        if (MN("UTF8") || MN("Default")) return encoding_obj("Unicode (UTF-8)");
        if (MN("ASCII")) return encoding_obj("US-ASCII");
        if (MN("Unicode")) return encoding_obj("Unicode");
        break;
    case TK_GUID:
        if (MN("Empty")) return vstr("00000000-0000-0000-0000-000000000000");
        break;
    case TK_CONSOLE: {
        struct winsize ws;
        bool tty = ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col;
        if (MN("WindowWidth") || MN("BufferWidth")) return vint(tty ? ws.ws_col : 120);
        if (MN("WindowHeight") || MN("BufferHeight")) return vint(tty ? ws.ws_row : 50);
        if (MN("ForegroundColor")) return vstr("Gray");
        if (MN("BackgroundColor")) return vstr("Black");
        if (MN("KeyAvailable")) return vbool(false);
        if (MN("Title")) return vstr("pwsh");
        if (MN("IsOutputRedirected")) return vbool(!isatty(1));
        if (MN("IsInputRedirected")) return vbool(!isatty(0));
        break;
    }
    default: break;
    }
    return vnull;
}

static Arr *args_arr(V *args, int nargs) {
    Arr *a = arr_new(nargs);
    for (int i = 0; i < nargs; i++) arr_push(a, args[i]);
    return a;
}

// [Math]::Round with digits and midpoint mode (to even by default).
static double math_round(double x, int digits, bool away) {
    double m = pow(10, digits);
    double y = x * m;
    double r = away ? (y < 0 ? -floor(-y + 0.5) : floor(y + 0.5)) : round_even(y);
    return r / m;
}

static V parse_number_static(TypeInfo *t, V s, bool *ok) {
    V n;
    Str *str = to_str(s);
    *ok = parse_num(str->s, str->len, &n) && str->len;
    if (!*ok) return vnull;
    bool k;
    V r = cast_to(vtype(t), n, false, &k);
    *ok = k;
    return r;
}

V static_call(TypeInfo *t, const char *n, V *args, int nargs) {
    double a0 = nargs > 0 ? to_dbl(args[0]) : 0, a1 = nargs > 1 ? to_dbl(args[1]) : 0;
    if (MN("new")) {
        switch (t->kind) {
        case TK_CLASS: return make_instance(t->cls, args, nargs);
        case TK_ARRAYLIST:
        case TK_LIST: {
            bool ok;
            Arr *a = arr_new(4);
            a->kind = 1;
            if (t->elem) a->elem = t->elem->kind == TK_INT ? "int" : t->elem->kind == TK_STRING ? "string" : t->elem->name->s;
            if (nargs && !is_num(args[0])) {
                V src = cast_to(vtype(t), args[0], true, &ok);
                return src;
            }
            return varr(a);
        }
        case TK_HASHTABLE:
        case TK_DICT: return vhash(hash_new());
        case TK_ORDERED: {
            Hash *h = hash_new();
            h->ordered = true;
            return vhash(h);
        }
        case TK_HASHSET: {
            V s = native_new(NK_HASHSET, t->full->s);
            if (nargs && args[0].t == V_ARR)
                for (int i = 0; i < args[0].a->n; i++) hash_set(s.o->native, args[0].a->v[i], vbool(true));
            return s;
        }
        case TK_QUEUE:
        case TK_STACK: {
            V s = native_new(t->kind == TK_QUEUE ? NK_QUEUE : NK_STACK, t->full->s);
            if (nargs && args[0].t == V_ARR)
                for (int i = 0; i < args[0].a->n; i++) arr_push(s.o->native, args[0].a->v[i]);
            return s;
        }
        case TK_SBUILDER: {
            V s = native_new(NK_SBUILDER, "System.Text.StringBuilder");
            if (nargs && !is_num(args[0])) sb_puts(s.o->native, cstr(args[0]));
            return s;
        }
        case TK_STOPWATCH: return native_new(NK_STOPWATCH, "System.Diagnostics.Stopwatch");
        case TK_RANDOM: {
            V r = native_new(NK_RANDOM, "System.Random");
            if (nargs) *(uint64_t *)r.o->native = (uint64_t)to_int(args[0]) * 2654435761u + 1;
            return r;
        }
        case TK_REGEX: return regex_obj(cstr(args[0]), nargs > 1 && strstr(cstr(args[1]), "IgnoreCase"));
        case TK_DATETIME: {
            if (nargs < 3) bad_args(n, nargs);
            int y = (int)to_int(args[0]), m = (int)to_int(args[1]), d = (int)to_int(args[2]);
            if (m < 1 || m > 12 || d < 1 || d > days_in_month(y, m))
                method_exc("new", nargs, "Year, Month, and Day parameters describe an un-representable DateTime.");
            return vdate(dt_make(y, m, d, nargs > 3 ? (int)to_int(args[3]) : 0, nargs > 4 ? (int)to_int(args[4]) : 0,
                                 nargs > 5 ? (int)to_int(args[5]) : 0) + (nargs > 6 ? to_dbl(args[6]) / 1000 : 0));
        }
        case TK_TIMESPAN:
            if (nargs == 1) return timespan_new(a0 / 1e7);
            if (nargs == 3) return timespan_new(a0 * 3600 + a1 * 60 + to_dbl(args[2]));
            if (nargs >= 4) return timespan_new(a0 * 86400 + a1 * 3600 + to_dbl(args[2]) * 60 + to_dbl(args[3]) + (nargs > 4 ? to_dbl(args[4]) / 1000 : 0));
            bad_args(n, nargs);
        case TK_VERSION: {
            bool ok;
            if (nargs == 1) {
                V v = version_new(cstr(args[0]), &ok);
                if (!ok) method_exc("new", 1, "Version string portion was too short or too long.");
                return v;
            }
            SB b = {0};
            for (int i = 0; i < nargs; i++) sb_printf(&b, "%s%lld", i ? "." : "", (long long)to_int(args[i]));
            return version_new(b.s, &ok);
        }
        case TK_EXCEPTION: {
            V e = make_exception(t->full->s, nargs ? cstr(args[0]) : cstr(vstrf("Exception of type '%s' was thrown.", t->full->s)));
            if (nargs > 1) obj_set(e.o, "InnerException", args[1]);
            return e;
        }
        case TK_GUID: return nargs ? (V){.t = V_STR, .s = to_str(args[0])} : vstr("00000000-0000-0000-0000-000000000000");
        case TK_STRING:
            if (nargs == 2) return op_mul(args[0], args[1]);
            if (nargs == 1 && args[0].t == V_ARR) return eval_unary(&(Node){.type = N_UNARY, .op = 'J', .a = &(Node){.type = N_CONST, .v = args[0]}});
            break;
        case TK_PSCUSTOM:
        case TK_OBJECT:
        case TK_PSOBJECT: return vobj(obj_new(0));
        case TK_FILEINFO:
        case TK_DIRINFO: {
            bool ok;
            V f = file_item(cstr(args[0]), &ok);
            if (!ok) {
                Obj *o = obj_new(t->full->s);
                char *fp = full_path(cstr(args[0]));
                const char *nm = strrchr(fp, '/');
                obj_set(o, "Name", vstr(nm ? nm + 1 : fp));
                obj_set(o, "FullName", vstr(fp));
                obj_set(o, "Exists", vbool(false));
                o->tostr = str_c(fp);
                return vobj(o);
            }
            return f;
        }
        case TK_ARRAY:
        case TK_SYSARRAY: {
            int64_t cnt = nargs ? to_int(args[0]) : 0;
            Arr *a = arr_new(cnt);
            V def = vnull;
            if (t->elem && (t->elem->kind == TK_INT || t->elem->kind == TK_LONG || t->elem->kind == TK_BYTE)) def = vint(0);
            else if (t->elem && t->elem->kind == TK_DOUBLE) def = vdbl(0);
            else if (t->elem && t->elem->kind == TK_BOOL) def = vbool(false);
            for (int64_t i = 0; i < cnt; i++) arr_push(a, def);
            if (t->elem && t->elem->kind != TK_OBJECT) a->elem = t->elem->kind == TK_INT ? "int" : t->elem->kind == TK_STRING ? "string" : t->elem->name->s;
            return varr(a);
        }
        default: break;
        }
        throw_msg("System.Management.Automation.MethodException", "Cannot create an instance of [%s] here.", t->full->s);
    }
    switch (t->kind) {
    case TK_CLASS: {
        Class *owner;
        Method *m = find_method(t->cls, n, nargs, true, &owner);
        if (m) return run_method(owner, m, 0, args, nargs);
        break;
    }
    case TK_ENUM:
    case TK_ENUMSTATIC: {
        Class *c = t->cls;
        if (t->kind == TK_ENUMSTATIC && nargs && args[0].t == V_TYPE) c = args[0].ty->cls;
        if (!c || !c->is_enum) break;
        if (MN("GetNames") || MN("GetValues")) {
            Arr *r = arr_new(c->enum_vals->n);
            for (int i = 0; i < c->enum_vals->n; i++) {
                bool ok;
                if (MN("GetNames")) arr_push(r, c->enum_vals->k[i]);
                else arr_push(r, enum_value(c, c->enum_vals->v[i], &ok));
            }
            return varr(r);
        }
        if (MN("Parse") || MN("ToObject")) {
            bool ok;
            V r = enum_value(c, args[nargs - 1], &ok);
            if (!ok) method_exc(n, nargs, cstr(vstrf("Requested value '%s' was not found.", cstr(args[nargs - 1]))));
            return r;
        }
        if (MN("IsDefined")) {
            bool ok;
            enum_value(c, args[nargs - 1], &ok);
            return vbool(ok);
        }
        break;
    }
    case TK_MATH:
        if (MN("Abs")) return args[0].t == V_INT ? vint(llabs(args[0].i)) : vdbl(fabs(a0));
        if (MN("Sqrt")) return vdbl(sqrt(a0));
        if (MN("Pow")) return vdbl(pow(a0, a1));
        if (MN("Floor")) return args[0].t == V_INT ? args[0] : vdbl(floor(a0));
        if (MN("Ceiling")) return args[0].t == V_INT ? args[0] : vdbl(ceil(a0));
        if (MN("Truncate")) return vdbl(trunc(a0));
        if (MN("Round")) {
            int digits = nargs > 1 && is_num(args[1]) ? (int)to_int(args[1]) : 0;
            bool away = false;
            for (int i = 1; i < nargs; i++)
                if (strstr(cstr(args[i]), "AwayFromZero")) away = true;
            if (args[0].t == V_INT) return args[0];
            return vdbl(math_round(a0, digits, away));
        }
        if (MN("Max") || MN("Min")) {
            if (nargs != 2) bad_args(n, nargs);
            bool ok;
            int c = ps_cmp(args[0], args[1], false, &ok);
            return MN("Max") ? (c >= 0 ? args[0] : args[1]) : (c <= 0 ? args[0] : args[1]);
        }
        if (MN("Sign")) return vint(a0 > 0 ? 1 : a0 < 0 ? -1 : 0);
        if (MN("Sin")) return vdbl(sin(a0));
        if (MN("Cos")) return vdbl(cos(a0));
        if (MN("Tan")) return vdbl(tan(a0));
        if (MN("Asin")) return vdbl(asin(a0));
        if (MN("Acos")) return vdbl(acos(a0));
        if (MN("Atan")) return vdbl(atan(a0));
        if (MN("Atan2")) return vdbl(atan2(a0, a1));
        if (MN("Sinh")) return vdbl(sinh(a0));
        if (MN("Cosh")) return vdbl(cosh(a0));
        if (MN("Tanh")) return vdbl(tanh(a0));
        if (MN("Exp")) return vdbl(exp(a0));
        if (MN("Log")) return vdbl(nargs > 1 ? log(a0) / log(a1) : log(a0));
        if (MN("Log10")) return vdbl(log10(a0));
        if (MN("Log2")) return vdbl(log2(a0));
        if (MN("Cbrt")) return vdbl(cbrt(a0));
        if (MN("Clamp")) return vdbl(a0 < a1 ? a1 : a0 > to_dbl(args[2]) ? to_dbl(args[2]) : a0);
        if (MN("DivRem")) {
            int64_t d = to_int(args[1]);
            if (!d) throw_msg("System.DivideByZeroException", "Attempted to divide by zero.");
            return vint(to_int(args[0]) / d);
        }
        if (MN("BigMul")) return vint(to_int(args[0]) * to_int(args[1]));
        break;
    case TK_INT:
    case TK_LONG:
    case TK_DOUBLE:
    case TK_DECIMAL:
    case TK_FLOAT:
    case TK_BYTE:
    case TK_SHORT:
    case TK_UINT:
    case TK_ULONG:
        if (MN("Parse")) {
            bool ok;
            V r = parse_number_static(t, args[0], &ok);
            if (!ok) method_exc(n, nargs, cstr(vstrf("The input string '%s' was not in a correct format.", cstr(args[0]))));
            return r;
        }
        if (MN("TryParse")) {
            bool ok;
            V r = parse_number_static(t, args[0], &ok);
            if (nargs > 1 && args[nargs - 1].t == V_REF) args[nargs - 1].r->v = ok ? r : vint(0);
            return vbool(ok);
        }
        if (MN("IsNaN")) return vbool(isnan(a0));
        if (MN("IsInfinity")) return vbool(isinf(a0));
        if (MN("IsPositiveInfinity")) return vbool(isinf(a0) && a0 > 0);
        if (MN("IsNegativeInfinity")) return vbool(isinf(a0) && a0 < 0);
        break;
    case TK_BOOL:
        if (MN("Parse") || MN("TryParse")) {
            const char *s = cstr(args[0]);
            bool ok = ieq(s, "true") || ieq(s, "false");
            if (MN("Parse")) {
                if (!ok) method_exc(n, nargs, cstr(vstrf("String '%s' was not recognized as a valid Boolean.", s)));
                return vbool(ieq(s, "true"));
            }
            if (nargs > 1 && args[1].t == V_REF) args[1].r->v = vbool(ieq(s, "true"));
            return vbool(ok);
        }
        break;
    case TK_STRING:
        if (MN("IsNullOrEmpty")) return vbool(is_nullish(args[0]) || (args[0].t == V_STR && !args[0].s->len));
        if (MN("IsNullOrWhiteSpace")) {
            if (is_nullish(args[0])) return vbool(true);
            Str *s = to_str(args[0]);
            for (int i = 0; i < s->len; i++)
                if (!isspace((unsigned char)s->s[i])) return vbool(false);
            return vbool(true);
        }
        if (MN("Join")) {
            if (nargs < 2) bad_args(n, nargs);
            Str *sep = to_str(args[0]);
            Arr *items = nargs == 2 && args[1].t == V_ARR ? args[1].a : args_arr(args + 1, nargs - 1);
            SB b = {0};
            for (int i = 0; i < items->n; i++) {
                if (i) sb_putn(&b, sep->s, sep->len);
                sb_puts(&b, cstr(items->v[i]));
            }
            return vstr_sb(&b);
        }
        if (MN("Concat")) {
            SB b = {0};
            for (int i = 0; i < nargs; i++) {
                if (args[i].t == V_ARR && nargs == 1)
                    for (int k = 0; k < args[i].a->n; k++) sb_puts(&b, cstr(args[i].a->v[k]));
                else
                    sb_puts(&b, cstr(args[i]));
            }
            return vstr_sb(&b);
        }
        if (MN("Format")) {
            if (nargs < 1) bad_args(n, nargs);
            return fmt_composite(cstr(args[0]), nargs == 2 ? args[1] : varr(args_arr(args + 1, nargs - 1)));
        }
        if (MN("Compare")) {
            bool ic = nargs > 2 && to_bool(args[2]);
            int r = ic ? icmp(cstr(args[0]), cstr(args[1])) : ps_cmp(args[0], args[1], true, 0);
            return vint(r < 0 ? -1 : r > 0);
        }
        if (MN("CompareOrdinal")) {
            int r = strcmp(cstr(args[0]), cstr(args[1]));
            return vint(r < 0 ? -1 : r > 0);
        }
        if (MN("Equals")) return vbool(!strcmp(cstr(args[0]), cstr(args[1])));
        break;
    case TK_CHAR: {
        Str *s = nargs ? to_str(args[0]) : str_c("");
        int c = s->len ? (unsigned char)s->s[nargs > 1 ? (int)to_int(args[1]) : 0] : 0;
        if (MN("IsDigit") || MN("IsNumber")) return vbool(isdigit(c));
        if (MN("IsLetter")) return vbool(isalpha(c) || c >= 0x80);
        if (MN("IsLetterOrDigit")) return vbool(isalnum(c) || c >= 0x80);
        if (MN("IsUpper")) return vbool(isupper(c));
        if (MN("IsLower")) return vbool(islower(c));
        if (MN("IsWhiteSpace")) return vbool(isspace(c));
        if (MN("IsPunctuation")) return vbool(ispunct(c));
        if (MN("IsControl")) return vbool(iscntrl(c));
        if (MN("ToUpper")) return string_method(s, "ToUpper", 0, 0);
        if (MN("ToLower")) return string_method(s, "ToLower", 0, 0);
        if (MN("ConvertFromUtf32")) {
            SB b = {0};
            put_utf8(&b, (uint32_t)to_int(args[0]));
            return vstr_sb(&b);
        }
        if (MN("ConvertToUtf32")) return vint(c);
        if (MN("GetNumericValue")) return isdigit(c) ? vdbl(c - '0') : vdbl(-1);
        break;
    }
    case TK_DATETIME:
        if (MN("Parse") || MN("ParseExact") || MN("TryParse")) {
            double d;
            bool ok = to_date(args[0], &d);
            if (MN("TryParse")) {
                if (nargs > 1 && args[nargs - 1].t == V_REF) args[nargs - 1].r->v = ok ? vdate(d) : vnull;
                return vbool(ok);
            }
            if (!ok) method_exc(n, nargs, cstr(vstrf("String '%s' was not recognized as a valid DateTime.", cstr(args[0]))));
            return vdate(d);
        }
        if (MN("DaysInMonth")) return vint(days_in_month((int)a0, (int)a1));
        if (MN("IsLeapYear")) {
            int y = (int)a0;
            return vbool((y % 4 == 0 && y % 100) || y % 400 == 0);
        }
        if (MN("SpecifyKind")) return args[0];
        break;
    case TK_TIMESPAN:
        if (MN("FromDays")) return timespan_new(a0 * 86400);
        if (MN("FromHours")) return timespan_new(a0 * 3600);
        if (MN("FromMinutes")) return timespan_new(a0 * 60);
        if (MN("FromSeconds")) return timespan_new(a0);
        if (MN("FromMilliseconds")) return timespan_new(a0 / 1000);
        if (MN("FromTicks")) return timespan_new(a0 / 1e7);
        if (MN("Parse")) {
            double s;
            if (!parse_timespan(cstr(args[0]), &s)) method_exc(n, nargs, "String was not recognized as a valid TimeSpan.");
            return timespan_new(s);
        }
        break;
    case TK_ENV:
        if (MN("GetEnvironmentVariable")) {
            const char *e = getenv(cstr(args[0]));
            return e ? vstr(e) : vnull;
        }
        if (MN("SetEnvironmentVariable")) {
            if (nargs > 1 && !is_nullish(args[1])) setenv(cstr(args[0]), cstr(args[1]), 1);
            else unsetenv(cstr(args[0]));
            return vvoid;
        }
        if (MN("GetEnvironmentVariables")) {
            Hash *h = hash_new();
            extern char **environ;
            for (char **e = environ; e && *e; e++) {
                const char *eq = strchr(*e, '=');
                if (eq) hash_set(h, vstrn(*e, eq - *e), vstr(eq + 1));
            }
            return vhash(h);
        }
        if (MN("Exit")) {
            fflush(stdout);
            exit((int)to_int(args[0]));
        }
        if (MN("GetFolderPath")) {
            const char *h = getenv("HOME");
            return vstr(h ? h : "/");
        }
        if (MN("ExpandEnvironmentVariables")) return args[0];
        break;
    case TK_FILE: {
        const char *path = nargs ? cstr(args[0]) : "";
        if (MN("Exists")) {
            struct stat st;
            return vbool(stat(full_path(path), &st) == 0 && !S_ISDIR(st.st_mode));
        }
        if (MN("ReadAllText")) {
            int len;
            char *s = read_file(full_path(path), &len);
            if (!s) method_exc(n, nargs, cstr(vstrf("Could not find file '%s'.", full_path(path))));
            return vstrn(s, len);
        }
        if (MN("ReadAllLines") || MN("ReadLines")) {
            bool ok;
            V r = read_file_lines(path, &ok);
            if (!ok) method_exc(n, nargs, cstr(vstrf("Could not find file '%s'.", full_path(path))));
            return r;
        }
        if (MN("ReadAllBytes")) {
            int len;
            char *s = read_file(full_path(path), &len);
            if (!s) method_exc(n, nargs, cstr(vstrf("Could not find file '%s'.", full_path(path))));
            Arr *a = arr_new(len);
            a->elem = "byte";
            for (int i = 0; i < len; i++) arr_push(a, vint((unsigned char)s[i]));
            return varr(a);
        }
        if (MN("WriteAllText") || MN("AppendAllText")) {
            Str *s = to_str(args[1]);
            if (!write_all(path, s->s, s->len, MN("AppendAllText"))) method_exc(n, nargs, strerror(errno));
            return vvoid;
        }
        if (MN("WriteAllLines") || MN("AppendAllLines")) {
            Arr *a = as_list(args[1]);
            SB b = {0};
            for (int i = 0; i < a->n; i++) {
                sb_puts(&b, cstr(a->v[i]));
                sb_putc(&b, '\n');
            }
            if (!write_all(path, b.s ? b.s : "", b.len, MN("AppendAllLines"))) method_exc(n, nargs, strerror(errno));
            return vvoid;
        }
        if (MN("WriteAllBytes")) {
            Arr *a = as_list(args[1]);
            char *buf = xmalloc(a->n + 1);
            for (int i = 0; i < a->n; i++) buf[i] = (char)to_int(a->v[i]);
            if (!write_all(path, buf, a->n, false)) method_exc(n, nargs, strerror(errno));
            return vvoid;
        }
        if (MN("Delete")) {
            unlink(full_path(path));
            return vvoid;
        }
        if (MN("Copy")) {
            char *to = full_path(cstr(args[1]));
            struct stat st;
            if (stat(to, &st) == 0 && !(nargs > 2 && to_bool(args[2]))) method_exc(n, nargs, cstr(vstrf("The file '%s' already exists.", to)));
            if (!copy_file(full_path(path), to)) method_exc(n, nargs, strerror(errno));
            return vvoid;
        }
        if (MN("Move")) {
            if (rename(full_path(path), full_path(cstr(args[1]))) != 0) method_exc(n, nargs, strerror(errno));
            return vvoid;
        }
        if (MN("GetLastWriteTime")) {
            struct stat st;
            if (stat(full_path(path), &st) != 0) return vdate(dt_make(1601, 1, 1, 0, 0, 0));
            return vdate(local_of(st.st_mtime));
        }
        break;
    }
    case TK_DIRECTORY: {
        const char *path = nargs ? cstr(args[0]) : ".";
        if (MN("Exists")) {
            struct stat st;
            return vbool(stat(full_path(path), &st) == 0 && S_ISDIR(st.st_mode));
        }
        if (MN("CreateDirectory")) {
            mkdir_p(full_path(path));
            bool ok;
            return file_item(path, &ok);
        }
        if (MN("Delete")) {
            if (nargs > 1 && to_bool(args[1])) rm_tree(full_path(path));
            else if (rmdir(full_path(path)) != 0) method_exc(n, nargs, strerror(errno));
            return vvoid;
        }
        if (MN("GetCurrentDirectory")) return vstr(cwd());
        if (MN("SetCurrentDirectory")) {
            if (chdir(full_path(path)) != 0) method_exc(n, nargs, strerror(errno));
            return vvoid;
        }
        if (MN("GetFiles") || MN("GetDirectories") || MN("EnumerateFiles") || MN("EnumerateDirectories") ||
            MN("GetFileSystemEntries")) {
            bool files = MN("GetFiles") || MN("EnumerateFiles") || MN("GetFileSystemEntries");
            bool dirs = MN("GetDirectories") || MN("EnumerateDirectories") || MN("GetFileSystemEntries");
            const char *pat = nargs > 1 ? cstr(args[1]) : "*";
            char *dir = full_path(path);
            DIR *d = opendir(dir);
            if (!d) method_exc(n, nargs, cstr(vstrf("Could not find a part of the path '%s'.", dir)));
            Arr *r = arr_new(8);
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char sub[PATH_MAX];
                snprintf(sub, sizeof sub, "%s/%s", strcmp(dir, "/") ? dir : "", e->d_name);
                struct stat st;
                if (stat(sub, &st) != 0) continue;
                bool isdir = S_ISDIR(st.st_mode);
                if ((isdir && dirs) || (!isdir && files))
                    if (wild_match(pat, e->d_name, false)) arr_push(r, vstr(sub));
            }
            closedir(d);
            sort_values(r->v, r->n, vnull, false, false);
            return varr(r);
        }
        break;
    }
    case TK_PATH: {
        const char *p = nargs ? cstr(args[0]) : "";
        if (MN("Combine") || MN("Join")) {
            SB b = {0};
            Arr *parts = nargs == 1 && args[0].t == V_ARR ? args[0].a : args_arr(args, nargs);
            for (int i = 0; i < parts->n; i++) {
                const char *s = cstr(parts->v[i]);
                if (!*s) continue;
                if (s[0] == '/' && MN("Combine")) b.len = 0;
                if (b.len && b.s[b.len - 1] != '/') sb_putc(&b, '/');
                sb_puts(&b, s);
            }
            return vstr_sb(&b);
        }
        const char *slash = strrchr(p, '/');
        const char *base = slash ? slash + 1 : p;
        const char *dot = strrchr(base, '.');
        if (MN("GetFileName")) return vstr(base);
        if (MN("GetFileNameWithoutExtension")) return dot ? vstrn(base, dot - base) : vstr(base);
        if (MN("GetExtension")) return vstr(dot ? dot : "");
        if (MN("HasExtension")) return vbool(dot && dot[1]);
        if (MN("GetDirectoryName")) {
            if (!slash) return vstr("");
            if (slash == p) return p[1] ? vstr("/") : vnull;
            return vstrn(p, slash - p);
        }
        if (MN("GetFullPath")) return vstr(full_path(p));
        if (MN("IsPathRooted") || MN("IsPathFullyQualified")) return vbool(p[0] == '/');
        if (MN("GetPathRoot")) return vstr(p[0] == '/' ? "/" : "");
        if (MN("ChangeExtension")) {
            int keep = dot ? (int)(dot - p) : (int)strlen(p);
            if (is_nullish(args[1])) return vstrn(p, keep);
            const char *ext = cstr(args[1]);
            return vstrf("%.*s%s%s", keep, p, ext[0] == '.' ? "" : ".", ext);
        }
        if (MN("GetTempPath")) {
            const char *t = getenv("TMPDIR");
            if (t && *t) return vstrf("%s%s", t, t[strlen(t) - 1] == '/' ? "" : "/");
            struct stat st;
            return vstr(stat("/tmp", &st) == 0 ? "/tmp/" : "/");
        }
        if (MN("GetRandomFileName") || MN("GetTempFileName")) {
            if (!g_rng_state) g_rng_state = (uint64_t)now_local() * 1000003 ^ getpid();
            char nm[16];
            for (int i = 0; i < 11; i++) nm[i] = "abcdefghijklmnopqrstuvwxyz0123456789"[rng_next(&g_rng_state) % 36];
            nm[8] = '.';
            nm[11] = 0;
            if (MN("GetTempFileName")) {
                V tmp = static_call(t, "GetTempPath", 0, 0);
                V f = vstrf("%stmp%.6s.tmp", cstr(tmp), nm);
                write_all(cstr(f), "", 0, false);
                return f;
            }
            return vstr(nm);
        }
        if (MN("GetInvalidFileNameChars") || MN("GetInvalidPathChars")) {
            Arr *a = arr_new(2);
            arr_push(a, vstrn("\0", 1));
            arr_push(a, vstr("/"));
            return varr(a);
        }
        break;
    }
    case TK_CONVERT:
        if (MN("ToInt32") || MN("ToInt64") || MN("ToInt16") || MN("ToByte") || MN("ToUInt32")) {
            if (nargs > 1) {
                errno = 0;
                char *end;
                const char *s = cstr(args[0]);
                int base = (int)to_int(args[1]);
                if (base == 16 && (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))) s += 2;
                long long v = strtoll(s, &end, base);
                if (*end || errno) method_exc(n, nargs, "Could not find any recognizable digits.");
                if (MN("ToInt32") && base != 10 && v > INT32_MAX && v <= UINT32_MAX) v = (int32_t)(uint32_t)v;
                return vint(v);
            }
            bool ok;
            V r = cast_to(make_type(MN("ToInt32") ? "int" : MN("ToInt16") ? "short" : MN("ToByte") ? "byte" : MN("ToUInt32") ? "uint" : "long", true),
                          args[0], false, &ok);
            if (!ok) method_exc(n, nargs, cstr(vstrf("The input string '%s' was not in a correct format.", cstr(args[0]))));
            return r;
        }
        if (MN("ToDouble") || MN("ToDecimal") || MN("ToSingle")) {
            bool ok;
            V r = cast_to(make_type("double", true), args[0], false, &ok);
            if (!ok) method_exc(n, nargs, cstr(vstrf("The input string '%s' was not in a correct format.", cstr(args[0]))));
            return r;
        }
        if (MN("ToBoolean")) {
            if (args[0].t == V_STR) {
                if (ieq(args[0].s->s, "true")) return vbool(true);
                if (ieq(args[0].s->s, "false")) return vbool(false);
                method_exc(n, nargs, cstr(vstrf("String '%s' was not recognized as a valid Boolean.", args[0].s->s)));
            }
            return vbool(to_bool(args[0]));
        }
        if (MN("ToString")) {
            if (nargs > 1 && is_num(args[1])) {
                int base = (int)to_int(args[1]);
                uint64_t v = (uint64_t)to_int(args[0]);
                if (base == 10) return vstrf("%lld", (long long)to_int(args[0]));
                char buf[80];
                int k = 79;
                buf[k] = 0;
                if (!v) buf[--k] = '0';
                while (v) buf[--k] = "0123456789abcdef"[v % base], v /= base;
                return vstr(buf + k);
            }
            return (V){.t = V_STR, .s = to_str(args[0])};
        }
        if (MN("ToChar")) {
            bool ok;
            return cast_to(make_type("char", true), args[0], true, &ok);
        }
        if (MN("ToBase64String")) {
            Arr *a = as_list(args[0]);
            static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            SB b = {0};
            for (int i = 0; i < a->n; i += 3) {
                uint32_t v = (uint32_t)(to_int(a->v[i]) & 255) << 16;
                if (i + 1 < a->n) v |= (uint32_t)(to_int(a->v[i + 1]) & 255) << 8;
                if (i + 2 < a->n) v |= (uint32_t)(to_int(a->v[i + 2]) & 255);
                sb_putc(&b, tbl[v >> 18 & 63]);
                sb_putc(&b, tbl[v >> 12 & 63]);
                sb_putc(&b, i + 1 < a->n ? tbl[v >> 6 & 63] : '=');
                sb_putc(&b, i + 2 < a->n ? tbl[v & 63] : '=');
            }
            return vstr_sb(&b);
        }
        if (MN("FromBase64String")) {
            const char *s = cstr(args[0]);
            Arr *a = arr_new(strlen(s));
            a->elem = "byte";
            uint32_t acc = 0;
            int bits = 0;
            for (; *s; s++) {
                const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                const char *p = strchr(tbl, *s);
                if (*s == '=' || isspace((unsigned char)*s)) continue;
                if (!p) method_exc(n, nargs, "The input is not a valid Base-64 string.");
                acc = acc << 6 | (p - tbl);
                bits += 6;
                if (bits >= 8) {
                    bits -= 8;
                    arr_push(a, vint(acc >> bits & 255));
                }
            }
            return varr(a);
        }
        if (MN("ToHexString")) {
            Arr *a = as_list(args[0]);
            SB b = {0};
            for (int i = 0; i < a->n; i++) sb_printf(&b, "%02X", (int)(to_int(a->v[i]) & 255));
            return vstr_sb(&b);
        }
        break;
    case TK_REGEX: {
        if (MN("Escape")) {
            SB b = {0};
            for (const char *p = cstr(args[0]); *p; p++) {
                if (strchr("\\*+?|{[()^$.# ", *p)) sb_putc(&b, '\\');
                if (*p == '\n') {
                    sb_puts(&b, "\\n");
                    continue;
                }
                if (*p == '\t') {
                    sb_puts(&b, "\\t");
                    continue;
                }
                sb_putc(&b, *p);
            }
            return vstr_sb(&b);
        }
        if (MN("Unescape")) {
            SB b = {0};
            for (const char *p = cstr(args[0]); *p; p++) {
                if (*p == '\\' && p[1]) {
                    p++;
                    sb_putc(&b, *p == 'n' ? '\n' : *p == 't' ? '\t' : *p);
                } else {
                    sb_putc(&b, *p);
                }
            }
            return vstr_sb(&b);
        }
        if (nargs < 2) bad_args(n, nargs);
        Str *s = to_str(args[0]);
        const char *pat = cstr(args[1]);
        if (MN("IsMatch")) {
            Regex *re = regex_with_opts(pat, nargs > 2 ? &args[2] : 0, false);
            int caps[2 * (re->ngroups + 1)];
            return vbool(re_search(re, s->s, s->len, 0, caps, 0));
        }
        if (MN("Match")) return regex_matches(regex_with_opts(pat, nargs > 2 ? &args[2] : 0, false), s, false);
        if (MN("Matches")) return regex_matches(regex_with_opts(pat, nargs > 2 ? &args[2] : 0, false), s, true);
        if (MN("Replace")) {
            if (nargs < 3) bad_args(n, nargs);
            return regex_replace(s, regex_with_opts(pat, nargs > 3 ? &args[3] : 0, false), args[2], -1);
        }
        if (MN("Split")) {
            Arr *out = arr_new(4);
            Regex *re = regex_with_opts(pat, nargs > 2 ? &args[2] : 0, false);
            (void)re;
            split_one(out, s, args[1], 0, !(nargs > 2 && strstr(cstr(args[2]), "IgnoreCase")), false);
            return varr(out);
        }
        break;
    }
    case TK_GUID:
        if (MN("NewGuid")) return new_guid();
        if (MN("Parse")) return (V){.t = V_STR, .s = to_str(args[0])};
        break;
    case TK_STOPWATCH:
        if (MN("StartNew")) {
            V s = native_new(NK_STOPWATCH, "System.Diagnostics.Stopwatch");
            double *sw = s.o->native;
            sw[0] = now_local();
            sw[2] = 1;
            return s;
        }
        if (MN("GetTimestamp")) return vint((int64_t)(now_local() * 1e7));
        break;
    case TK_THREAD:
        if (MN("Sleep")) {
            host_flush();
            fflush(stdout);
            int64_t ms = to_int(args[0]);
            if (ms > 0) usleep((useconds_t)(ms * 1000));
            return vvoid;
        }
        break;
    case TK_CONSOLE:
        if (MN("WriteLine") || MN("Write")) {
            host_flush();
            if (nargs > 1) {
                Str *s = to_str(fmt_composite(cstr(args[0]), varr(args_arr(args + 1, nargs - 1))));
                fwrite(s->s, 1, s->len, stdout);
            } else if (nargs) {
                Str *s = to_str(args[0]);
                fwrite(s->s, 1, s->len, stdout);
            }
            if (MN("WriteLine")) fputc('\n', stdout);
            fflush(stdout);
            return vvoid;
        }
        if (MN("ReadLine")) {
            char buf[4096];
            fflush(stdout);
            if (!fgets(buf, sizeof buf, stdin)) return vnull;
            buf[strcspn(buf, "\r\n")] = 0;
            return vstr(buf);
        }
        if (MN("Clear")) {
            fputs("\033[H\033[2J", stdout);
            fflush(stdout);
            return vvoid;
        }
        if (MN("Beep") || MN("ResetColor")) return vvoid;
        if (MN("ReadKey")) {
            char c = 0;
            fflush(stdout);
            if (read(0, &c, 1) != 1) c = 0;
            Obj *o = obj_new("System.ConsoleKeyInfo");
            obj_set(o, "KeyChar", vstrn(&c, 1));
            obj_set(o, "Key", vstrn(&c, 1));
            return vobj(o);
        }
        break;
    case TK_SYSARRAY:
    case TK_ARRAY:
        if (MN("Reverse")) {
            if (args[0].t == V_ARR) array_method(args[0], "Reverse", 0, 0, &(bool){0});
            return vvoid;
        }
        if (MN("Sort")) {
            if (args[0].t == V_ARR) sort_values(args[0].a->v, args[0].a->n, vnull, false, true);
            return vvoid;
        }
        if (MN("IndexOf") || MN("LastIndexOf")) {
            bool f;
            return array_method(args[0], n, args + 1, nargs - 1, &f);
        }
        if (MN("Exists") || MN("Find") || MN("FindAll") || MN("FindIndex") || MN("TrueForAll")) {
            bool f;
            return array_method(args[0], n, args + 1, nargs - 1, &f);
        }
        if (MN("Empty")) return varr_empty();
        if (MN("CreateInstance")) return static_call(make_type(cstr(vstrf("%s[]", cstr(args[0]))), true).ty, "new", args + 1, nargs - 1);
        if (MN("Resize")) return vvoid;
        if (MN("Copy")) {
            Arr *src = as_list(args[0]), *dst = as_list(args[1]);
            int64_t cnt = nargs > 2 ? to_int(args[nargs - 1]) : src->n;
            for (int64_t i = 0; i < cnt && i < src->n && i < dst->n; i++) dst->v[i] = src->v[i];
            return vvoid;
        }
        break;
    case TK_VERSION:
        if (MN("Parse")) {
            bool ok;
            V v = version_new(cstr(args[0]), &ok);
            if (!ok) method_exc(n, nargs, "Version string portion was too short or too long.");
            return v;
        }
        break;
    case TK_ENCODING:
        if (MN("GetEncoding")) return encoding_obj(cstr(args[0]));
        break;
    default: break;
    }
    throw_msg("System.Management.Automation.RuntimeException",
              "Method invocation failed because [%s] does not contain a method named '%s'.", t->full->s, n);
}

// --- number and date formatting --------------------------------------------------------------

// Digits of |d| rounded to dec decimals, with thousands separators if group.
static void put_fixed(SB *b, double d, int dec, bool group, int min_int) {
    char buf[400];
    snprintf(buf, sizeof buf, "%.*f", dec, fabs(d));
    char *dot = strchr(buf, '.');
    int ilen = dot ? (int)(dot - buf) : (int)strlen(buf);
    for (int z = ilen; z < min_int; z++) sb_putc(b, '0');
    for (int i = 0; i < ilen; i++) {
        sb_putc(b, buf[i]);
        int rest = ilen - i - 1;
        if (group && rest > 0 && rest % 3 == 0) sb_putc(b, ',');
    }
    if (dot) sb_puts(b, dot);
}

static bool all_zero_after(double d) { return d == 0; }

// Custom numeric formats: "0.00", "#,##0", "000", "0.#", "0%".
static void custom_number(SB *b, double d, const char *fmt) {
    // a section for negative numbers
    char pos[128], neg[128];
    const char *semi = strchr(fmt, ';');
    snprintf(pos, sizeof pos, "%.*s", semi ? (int)(semi - fmt) : (int)strlen(fmt), fmt);
    neg[0] = 0;
    if (semi) snprintf(neg, sizeof neg, "%s", semi + 1);
    const char *f = pos;
    bool use_neg = d < 0 && neg[0];
    if (use_neg) f = neg;
    bool percent = strchr(f, '%') != 0;
    if (percent) d *= 100;
    // find the placeholders
    int first = -1, last = -1;
    for (int i = 0; f[i]; i++)
        if (f[i] == '0' || f[i] == '#') {
            if (first < 0) first = i;
            last = i;
        }
    if (first < 0) {
        sb_puts(b, f);
        return;
    }
    const char *dot = strchr(f + first, '.');
    if (dot && dot - f > last) dot = 0;
    int min_dec = 0, max_dec = 0, min_int = 0;
    bool group = false;
    for (int i = first; i <= last; i++) {
        bool after = dot && f + i > dot;
        if (f[i] == '0') {
            if (after) min_dec++, max_dec++;
            else min_int++;
        } else if (f[i] == '#') {
            if (after) max_dec++;
        } else if (f[i] == ',' && !after) {
            group = true;
        }
    }
    // trailing commas before the point scale by 1000
    double v = fabs(d);
    char tmp[400];
    snprintf(tmp, sizeof tmp, "%.*f", max_dec, v);
    // drop optional trailing zeros
    char *tdot = strchr(tmp, '.');
    if (tdot) {
        int dec = strlen(tdot + 1);
        while (dec > min_dec && tdot[dec] == '0') tdot[dec--] = 0;
        if (dec == 0) *tdot = 0;
    }
    for (int i = 0; i < first; i++)
        if (f[i] != '\'' && f[i] != '"') sb_putc(b, f[i]);
    if (d < 0 && !use_neg && strcmp(tmp, "0") && atof(tmp) != 0) sb_putc(b, '-');
    char *idot = strchr(tmp, '.');
    int ilen = idot ? (int)(idot - tmp) : (int)strlen(tmp);
    bool int_is_zero = ilen == 1 && tmp[0] == '0';
    if (int_is_zero && min_int == 0) {
        ilen = 0;
    }
    for (int z = ilen; z < min_int; z++) sb_putc(b, '0');
    for (int i = 0; i < ilen; i++) {
        sb_putc(b, tmp[i]);
        int rest = ilen - i - 1;
        if (group && rest > 0 && rest % 3 == 0) sb_putc(b, ',');
    }
    if (idot) sb_puts(b, idot);
    for (int i = last + 1; f[i]; i++)
        if (f[i] != '\'' && f[i] != '"') sb_putc(b, f[i]);
    (void)all_zero_after;
}

static V fmt_value(V v, const char *fmt) {
    if (!fmt || !*fmt) return (V){.t = V_STR, .s = to_str(v)};
    if (v.t == V_DATE) {
        SB b = {0};
        date_format(&b, v.d, fmt);
        return vstr_sb(&b);
    }
    double secs;
    if (timespan_secs(v, &secs)) {
        V a = vstr(fmt);
        return call_method(v, str_c("ToString"), &a, 1, false);
    }
    V n;
    if (!is_num(v) && !(v.t == V_STR && parse_num(v.s->s, v.s->len, &n) && 0)) {
        if (!is_num(v)) return (V){.t = V_STR, .s = to_str(v)};
    }
    n = v;
    double d = to_dbl(n);
    char c = fmt[0];
    bool standard = isalpha((unsigned char)c) && (!fmt[1] || (isdigit((unsigned char)fmt[1]) && strspn(fmt + 1, "0123456789") == strlen(fmt + 1)));
    SB b = {0};
    if (standard) {
        int prec = fmt[1] ? atoi(fmt + 1) : -1;
        switch (upper(c)) {
        case 'D':
            if (n.t != V_INT && d != floor(d))
                throw_msg("System.FormatException", "Format specifier was invalid.");
            if (d < 0) sb_putc(&b, '-');
            sb_printf(&b, "%0*lld", prec < 0 ? 1 : prec, (long long)llabs((long long)d));
            return vstr_sb(&b);
        case 'N':
            if (d < 0 && round_even(fabs(d) * pow(10, prec < 0 ? 2 : prec)) != 0) sb_putc(&b, '-');
            put_fixed(&b, d, prec < 0 ? 2 : prec, true, 1);
            return vstr_sb(&b);
        case 'F':
            if (d < 0 && round_even(fabs(d) * pow(10, prec < 0 ? 2 : prec)) != 0) sb_putc(&b, '-');
            put_fixed(&b, d, prec < 0 ? 2 : prec, false, 1);
            return vstr_sb(&b);
        case 'P':
            if (d < 0) sb_putc(&b, '-');
            put_fixed(&b, d * 100, prec < 0 ? 2 : prec, true, 1);
            sb_puts(&b, " %"); // the invariant culture puts a space before %
            return vstr_sb(&b);
        case 'C':
            if (d < 0) sb_putc(&b, '-');
            sb_puts(&b, "\u00a4"); // the invariant culture has no currency symbol of its own
            put_fixed(&b, d, prec < 0 ? 2 : prec, true, 1);
            return vstr_sb(&b);
        case 'X': {
            int64_t i = to_int(n);
            uint64_t u = i < 0 && i >= INT32_MIN ? (uint32_t)i : (uint64_t)i;
            sb_printf(&b, c == 'X' ? "%0*llX" : "%0*llx", prec < 0 ? 1 : prec, (unsigned long long)u);
            return vstr_sb(&b);
        }
        case 'E': {
            char buf[64];
            snprintf(buf, sizeof buf, "%.*e", prec < 0 ? 6 : prec, d);
            // .NET: three exponent digits
            char *e = strchr(buf, 'e');
            if (e) {
                int ex = atoi(e + 1);
                snprintf(e, 16, "%c%c%03d", c == 'E' ? 'E' : 'e', ex < 0 ? '-' : '+', abs(ex));
            }
            sb_puts(&b, buf);
            return vstr_sb(&b);
        }
        case 'G':
            if (prec > 0) {
                char buf[64];
                snprintf(buf, sizeof buf, "%.*g", prec, d);
                char *e = strchr(buf, 'e');
                if (e) *e = 'E';
                sb_puts(&b, buf);
                return vstr_sb(&b);
            }
            return (V){.t = V_STR, .s = to_str(n)};
        case 'R': {
            char buf[64];
            snprintf(buf, sizeof buf, "%.17g", d);
            for (int p = 15; p <= 17; p++) {
                snprintf(buf, sizeof buf, "%.*g", p, d);
                if (strtod(buf, 0) == d) break;
            }
            sb_puts(&b, buf);
            return vstr_sb(&b);
        }
        }
    }
    custom_number(&b, d, fmt);
    return vstr_sb(&b);
}

static double tz_offset(void) {
    time_t t = time(0);
    struct tm l, g;
    localtime_r(&t, &l);
    gmtime_r(&t, &g);
    return dt_make(l.tm_year + 1900, l.tm_mon + 1, l.tm_mday, l.tm_hour, l.tm_min, l.tm_sec) -
           dt_make(g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec);
}

static void date_format(SB *b, double t, const char *fmt) {
    if (strlen(fmt) == 1) {
        switch (fmt[0]) {
        case 'd': fmt = "M/d/yyyy"; break;
        case 'D': fmt = "dddd, MMMM d, yyyy"; break;
        case 't': fmt = "h:mm tt"; break;
        case 'T': fmt = "h:mm:ss tt"; break;
        case 'f': fmt = "dddd, MMMM d, yyyy h:mm tt"; break;
        case 'F': fmt = "dddd, MMMM d, yyyy h:mm:ss tt"; break;
        case 'g': fmt = "M/d/yyyy h:mm tt"; break;
        case 'G': fmt = "M/d/yyyy h:mm:ss tt"; break;
        case 's': fmt = "yyyy-MM-ddTHH:mm:ss"; break;
        case 'u': fmt = "yyyy-MM-dd HH:mm:ssZ"; break;
        case 'o':
        case 'O': fmt = "yyyy-MM-ddTHH:mm:ss.fffffffzzz"; break;
        case 'm':
        case 'M': fmt = "MMMM d"; break;
        case 'y':
        case 'Y': fmt = "MMMM yyyy"; break;
        case 'r':
        case 'R': fmt = "ddd, dd MMM yyyy HH':'mm':'ss 'GMT'"; break;
        }
    }
    DT d = dt_split(t);
    double frac = t - floor(t);
    for (const char *p = fmt; *p;) {
        char c = *p;
        int n = 1;
        while (p[n] == c) n++;
        switch (c) {
        case 'y':
            if (n == 1) sb_printf(b, "%d", d.year % 100);
            else if (n == 2) sb_printf(b, "%02d", d.year % 100);
            else sb_printf(b, "%0*d", n, d.year);
            break;
        case 'M':
            if (n == 1) sb_printf(b, "%d", d.month);
            else if (n == 2) sb_printf(b, "%02d", d.month);
            else if (n == 3) sb_puts(b, month_abbr[d.month - 1]);
            else sb_puts(b, date_names_month[d.month - 1]);
            break;
        case 'd':
            if (n == 1) sb_printf(b, "%d", d.day);
            else if (n == 2) sb_printf(b, "%02d", d.day);
            else if (n == 3) sb_printf(b, "%.3s", date_names_day[d.wday]);
            else sb_puts(b, date_names_day[d.wday]);
            break;
        case 'H': sb_printf(b, n == 1 ? "%d" : "%02d", d.hour); break;
        case 'h': {
            int h = d.hour % 12;
            if (!h) h = 12;
            sb_printf(b, n == 1 ? "%d" : "%02d", h);
            break;
        }
        case 'm': sb_printf(b, n == 1 ? "%d" : "%02d", d.min); break;
        case 's': sb_printf(b, n == 1 ? "%d" : "%02d", d.sec); break;
        case 'f':
        case 'F': {
            char buf[16];
            snprintf(buf, sizeof buf, "%07lld", (long long)(frac * 1e7));
            int k = n > 7 ? 7 : n;
            buf[k] = 0;
            if (c == 'F') {
                while (k > 0 && buf[k - 1] == '0') buf[--k] = 0;
            }
            sb_puts(b, buf);
            break;
        }
        case 't': sb_puts(b, n == 1 ? (d.hour < 12 ? "A" : "P") : (d.hour < 12 ? "AM" : "PM")); break;
        case 'z': {
            double off = tz_offset();
            int m = (int)(fabs(off) / 60);
            char sign = off < 0 ? '-' : '+';
            if (n == 1) sb_printf(b, "%c%d", sign, m / 60);
            else if (n == 2) sb_printf(b, "%c%02d", sign, m / 60);
            else sb_printf(b, "%c%02d:%02d", sign, m / 60, m % 60);
            break;
        }
        case 'K': {
            double off = tz_offset();
            int m = (int)(fabs(off) / 60);
            sb_printf(b, "%c%02d:%02d", off < 0 ? '-' : '+', m / 60, m % 60);
            break;
        }
        case 'g': sb_puts(b, "A.D."); break;
        case '\'':
        case '"': {
            const char *e = strchr(p + 1, c);
            if (!e) e = p + strlen(p);
            sb_putn(b, p + 1, e - p - 1);
            p = *e ? e + 1 : e;
            continue;
        }
        case '\\':
            if (p[1]) sb_putc(b, p[1]), p += 2;
            else p++;
            continue;
        case '%': // "%d" alone means the custom format "d"
            p++;
            continue;
        default:
            sb_putn(b, p, n);
            break;
        }
        p += n;
    }
}

// The -f operator: "{0,-10:N2}".
static V fmt_composite(const char *fmt, V args) {
    Arr *a = args.t == V_ARR ? args.a : 0;
    int nargs = a ? a->n : 1;
    SB b = {0};
    for (const char *p = fmt; *p;) {
        if (*p == '{' && p[1] == '{') {
            sb_putc(&b, '{');
            p += 2;
            continue;
        }
        if (*p == '}' && p[1] == '}') {
            sb_putc(&b, '}');
            p += 2;
            continue;
        }
        if (*p != '{') {
            sb_putc(&b, *p++);
            continue;
        }
        p++;
        while (*p == ' ') p++;
        if (!isdigit((unsigned char)*p)) throw_msg("System.FormatException", "Input string was not in a correct format.");
        int idx = 0;
        while (isdigit((unsigned char)*p)) idx = idx * 10 + (*p++ - '0');
        while (*p == ' ') p++;
        int align = 0;
        if (*p == ',') {
            p++;
            while (*p == ' ') p++;
            int sign = 1;
            if (*p == '-') sign = -1, p++;
            while (isdigit((unsigned char)*p)) align = align * 10 + (*p++ - '0');
            align *= sign;
            while (*p == ' ') p++;
        }
        char spec[64] = "";
        if (*p == ':') {
            p++;
            int k = 0;
            while (*p && *p != '}' && k < 63) {
                if (*p == '}' && p[1] == '}') p++;
                spec[k++] = *p++;
            }
            spec[k] = 0;
        }
        if (*p != '}') throw_msg("System.FormatException", "Input string was not in a correct format.");
        p++;
        if (idx >= nargs)
            throw_msg("System.FormatException",
                      "Index (zero based) must be greater than or equal to zero and less than the size of the argument list.");
        V v = a ? a->v[idx] : args;
        Str *s = spec[0] ? to_str(fmt_value(v, spec)) : to_str(v);
        int w = text_width(s->s, s->len);
        if (align > 0) sb_pad(&b, align - w);
        sb_putn(&b, s->s, s->len);
        if (align < 0) sb_pad(&b, -align - w);
    }
    return vstr_sb(&b);
}

// --- displaying values -----------------------------------------------------------------------

static int console_width(void) {
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col) return ws.ws_col;
    const char *c = getenv("COLUMNS");
    if (c && atoi(c) > 20) return atoi(c);
    return 80;
}

static bool g_color_out, g_color_err;

static bool shows_as_text(V v) {
    switch (v.t) {
    case V_OBJ: {
        Obj *o = v.o;
        if (o->cls && o->cls->is_enum) return true;
        const char *t = o->type->s;
        if (!strcmp(t, "Microsoft.PowerShell.Commands.MatchInfo")) return true;
        if (!strcmp(t, "System.Management.Automation.ErrorRecord")) return true;
        if (!strcmp(t, "System.Management.Automation.InformationRecord")) return true;
        if (o->props->n == 0) return true;
        return false;
    }
    case V_HASH: return false;
    case V_TYPE: return false;
    default: return true;
    }
}

// A value as one table cell or list entry.
static Str *cell_text(V v, int depth) {
    switch (v.t) {
    case V_NULL:
    case V_VOID: return str_c("");
    case V_DATE: {
        SB b = {0};
        date_format(&b, v.d, "M/d/yyyy h:mm:ss tt");
        return str_new(b.s, b.len);
    }
    case V_ARR: {
        SB b = {0};
        sb_putc(&b, '{');
        int lim = 4;
        V e;
        if (lookup_var("FormatEnumerationLimit", &e)) lim = (int)to_int(e);
        for (int i = 0; i < v.a->n; i++) {
            if (i == lim && lim >= 0) {
                sb_puts(&b, "…");
                break;
            }
            if (i) sb_puts(&b, ", ");
            V el = v.a->v[i];
            Str *s;
            if (el.t == V_OBJ && !strcmp(el.o->type->s, "System.Text.RegularExpressions.Match")) {
                V nm;
                s = obj_get(el.o, "Name", &nm) ? to_str(nm) : str_c("0"); // PowerShell shows the group name
            } else {
                s = depth > 0 ? to_str(el) : cell_text(el, depth + 1);
            }
            sb_putn(&b, s->s, s->len);
        }
        sb_putc(&b, '}');
        return str_new(b.s, b.len);
    }
    case V_STR: {
        // one line in a cell
        if (!memchr(v.s->s, '\n', v.s->len)) return v.s;
        Str *r = str_new(v.s->s, v.s->len);
        for (int i = 0; i < r->len; i++)
            if (r->s[i] == '\n' || r->s[i] == '\r') r->s[i] = ' ';
        return r;
    }
    default: return to_str(v);
    }
}

static bool right_aligned(V v) { return v.t == V_INT || v.t == V_DBL; }

typedef struct {
    Str *header;
    V prop;  // name (V_STR), script block, or null for the object itself
    int align; // -1 left, 1 right, 0 by value
    Str *fmt;  // FormatString
    int width;
} Col;

static V col_value(Col *c, V item) {
    if (c->prop.t == V_SB) return call_block_value(c->prop.sb, 0, 0, &item);
    if (c->prop.t == V_NULL) return item;
    const char *n = cstr(c->prop);
    // special view columns
    if (n[0] == '\1') {
        if (!strcmp(n + 1, "lwt")) {
            V t = get_member(item, vstr("LastWriteTime"), false);
            if (t.t != V_DATE) return vstr("");
            SB d = {0}, tm = {0};
            date_format(&d, t.d, "M/d/yyyy");
            date_format(&tm, t.d, "h:mm tt");
            return vstrf("%10s %8s", d.s, tm.s);
        }
        if (!strcmp(n + 1, "len")) {
            V l = get_member(item, vstr("Length"), false);
            return is_nullish(l) ? vstr("") : l;
        }
        if (!strcmp(n + 1, "ws")) return fmt_value(vdbl(to_dbl(get_member(item, vstr("WorkingSet"), false)) / 1048576.0), "0.00");
        if (!strcmp(n + 1, "cpu")) return fmt_value(get_member(item, vstr("CPU"), false), "0.00");
        if (!strcmp(n + 1, "typename")) return (V){.t = V_STR, .s = item.ty->name};
        if (!strcmp(n + 1, "basetype")) {
            V bt = get_member(item, vstr("BaseType"), false);
            return bt.t == V_TYPE ? (V){.t = V_STR, .s = bt.ty->full} : vstr("");
        }
        if (!strcmp(n + 1, "true")) return vbool(true);
        if (!strcmp(n + 1, "alias")) {
            V nm = get_member(item, vstr("Name"), false), def = get_member(item, vstr("Definition"), false);
            if (!ieq(cstr(get_member(item, vstr("CommandType"), false)), "Alias")) return nm;
            return vstrf("%s -> %s", cstr(nm), cstr(def));
        }
    }
    if (item.t == V_HASH) {
        V v;
        if (hash_get(item.h, c->prop, &v)) return v;
        return vnull;
    }
    return get_member(item, c->prop, false);
}

// The columns PowerShell's formatting files define for some types.
static int view_cols(V v, Col *cols) {
    const char *t = v.t == V_OBJ ? v.o->type->s : "";
#define COL(h, p, al) cols[n++] = (Col){str_c(h), vstr(p), al, 0, 0}
    int n = 0;
    if (v.t == V_TYPE) {
        COL("IsPublic", "\1true", -1);
        COL("IsSerial", "\1true", -1);
        COL("Name", "\1typename", -1);
        COL("BaseType", "\1basetype", -1);
        return n;
    }
    if (!strcmp(t, "System.IO.FileInfo") || !strcmp(t, "System.IO.DirectoryInfo")) {
        COL("Mode", "Mode", -1);
        cols[n - 1].width = 9;
        COL("LastWriteTime", "\1lwt", 1);
        cols[n - 1].width = 25;
        COL("Length", "\1len", 1);
        cols[n - 1].width = 14;
        COL("Name", "Name", -1);
        return n;
    }
    if (!strcmp(t, "System.Diagnostics.Process")) {
        COL("WS(M)", "\1ws", 1);
        cols[n - 1].width = 10;
        COL("CPU(s)", "\1cpu", 1);
        cols[n - 1].width = 10;
        COL("Id", "Id", 1);
        cols[n - 1].width = 7;
        COL("ProcessName", "ProcessName", -1);
        return n;
    }
    if (!strcmp(t, "System.Collections.DictionaryEntry")) {
        COL("Name", "Key", -1);
        cols[n - 1].width = 30;
        COL("Value", "Value", -1);
        return n;
    }
    if (!strcmp(t, "System.Management.Automation.PathInfo")) {
        COL("Path", "Path", -1);
        return n;
    }
    if (!strcmp(t, "System.Management.Automation.CommandInfo")) {
        COL("CommandType", "CommandType", -1);
        cols[n - 1].width = 15;
        COL("Name", "\1alias", -1);
        COL("Version", "Version", -1);
        COL("Source", "Source", -1);
        return n;
    }
    if (!strcmp(t, "System.Management.Automation.PSVariable")) {
        COL("Name", "Name", -1);
        COL("Value", "Value", -1);
        return n;
    }
    if (!strcmp(t, "Microsoft.PowerShell.Commands.GroupInfo")) {
        COL("Count", "Count", 1);
        COL("Name", "Name", -1);
        COL("Group", "Group", -1);
        return n;
    }
    if (!strcmp(t, "Microsoft.PowerShell.Commands.HistoryInfo")) {
        COL("Id", "Id", 1);
        COL("CommandLine", "CommandLine", -1);
        return n;
    }
    if (!strcmp(t, "System.Management.Automation.PSMemberInfo")) {
        COL("Name", "Name", -1);
        COL("MemberType", "MemberType", -1);
        COL("Definition", "Definition", -1);
        return n;
    }
    return 0;
#undef COL
}

static bool has_view(V v) {
    Col tmp[8];
    return view_cols(v, tmp) > 0;
}

static void obj_props(V v, Str ***names, V **vals, int *n) {
    Hash *h = v.t == V_OBJ ? v.o->props : 0;
    *n = 0;
    if (!h) return;
    *names = xmalloc(sizeof(Str *) * (h->n + 1));
    *vals = xmalloc(sizeof(V) * (h->n + 1));
    for (int i = 0; i < h->n; i++) {
        Str *k = to_str(h->k[i]);
        if (v.o->cls) { // hidden class members stay hidden
            bool hidden = false;
            for (Class *c = v.o->cls; c; c = c->base)
                for (int j = 0; j < c->nprops; j++)
                    if (c->props[j].hidden && ieq(c->props[j].name->s, k->s)) hidden = true;
            if (hidden) continue;
        }
        if (!strcmp(v.o->type->s, "System.IO.FileInfo") || !strcmp(v.o->type->s, "System.IO.DirectoryInfo")) {
            if (ieqn(k->s, "PS", 2)) continue;
        }
        (*names)[*n] = k;
        (*vals)[*n] = h->v[i];
        (*n)++;
    }
}

// How many properties a value shows: tables for up to 4, lists for more.
static int default_cols(V v, Col *cols, int max) {
    int n = view_cols(v, cols);
    if (n) return n;
    if (v.t == V_HASH) {
        cols[0] = (Col){str_c("Name"), vstr("\1key"), -1, 0, 30};
        cols[1] = (Col){str_c("Value"), vstr("\1value"), -1, 0, 0};
        return 2;
    }
    Str **names;
    V *vals;
    obj_props(v, &names, &vals, &n);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) cols[i] = (Col){names[i], (V){.t = V_STR, .s = names[i]}, 0, 0, 0};
    return n;
}

static Str *shape_key(V v) {
    if (v.t == V_HASH) return str_c("\1hash");
    if (v.t == V_TYPE) return str_c("\1type");
    if (v.t != V_OBJ) return str_c("");
    if (has_view(v)) {
        if (!strcmp(v.o->type->s, "System.IO.DirectoryInfo")) return str_c("System.IO.FileInfo");
        return v.o->type;
    }
    SB b = {0};
    sb_puts(&b, v.o->type->s);
    Hash *h = v.o->props;
    for (int i = 0; i < h->n; i++) {
        sb_putc(&b, '|');
        sb_puts(&b, cstr(h->k[i]));
    }
    return str_new(b.s, b.len);
}

static void put_cell(SB *out, Str *s, int width, bool right, bool last) {
    int w = text_width(s->s, s->len);
    if (w > width && width > 0) {
        // cut with an ellipsis
        int keep = width - 1, bytes = 0, c = 0;
        while (bytes < s->len && c < keep) {
            bytes++;
            while (bytes < s->len && ((unsigned char)s->s[bytes] & 0xC0) == 0x80) bytes++;
            c++;
        }
        sb_putn(out, s->s, bytes);
        sb_puts(out, "…");
        return;
    }
    if (right) sb_pad(out, width - w);
    sb_putn(out, s->s, s->len);
    if (!right && !last) sb_pad(out, width - w);
}

static void trim_line(SB *out, int line_start) {
    while (out->len > line_start && out->s[out->len - 1] == ' ') out->len--;
    out->s[out->len] = 0;
}

// The console keeps the first table of a run open: later objects without a view of their
// own become rows of it (as PowerShell's Out-Default does).
static struct {
    bool on;
    int n;
    Col cols[64];
    int w[64];
    bool right[64];
    bool from_view; // started by a type with its own view: other types are listed instead
    Str *shape;
} g_sticky;
static bool g_tbl_save, g_tbl_use;

static void format_table(SB *out, Arr *items, Col *cols, int ncols, bool hide_headers) {
    if (g_tbl_use) {
        cols = g_sticky.cols;
        ncols = g_sticky.n;
    }
    if (!ncols || !items->n) return;
    // hashtables are listed one row per entry
    Arr *rows = items;
    bool hash_rows = items->v[0].t == V_HASH && cols[0].prop.t == V_STR && !strcmp(cstr(cols[0].prop), "\1key");
    if (hash_rows) {
        rows = arr_new(8);
        for (int i = 0; i < items->n; i++) {
            if (items->v[i].t != V_HASH) continue;
            Hash *h = items->v[i].h;
            for (int k = 0; k < h->n; k++) {
                Obj *e = obj_new("\1entry");
                obj_set(e, "\1key", h->k[k]);
                obj_set(e, "\1value", h->v[k]);
                arr_push(rows, vobj(e));
            }
        }
    }
    int n = rows->n;
    Str **cells = xmalloc(sizeof(Str *) * (n * ncols + 1));
    bool *right = xcalloc(ncols, sizeof(bool));
    int *w = xcalloc(ncols, sizeof(int));
    for (int c = 0; c < ncols; c++) {
        w[c] = text_width(cols[c].header->s, cols[c].header->len);
        right[c] = cols[c].align > 0;
    }
    for (int r = 0; r < n; r++) {
        for (int c = 0; c < ncols; c++) {
            V v = col_value(&cols[c], rows->v[r]);
            if (cols[c].align == 0 && right_aligned(v)) right[c] = true;
            Str *s = cols[c].fmt ? to_str(fmt_value(v, cols[c].fmt->s)) : cell_text(v, 0);
            cells[r * ncols + c] = s;
            int cw = text_width(s->s, s->len);
            if (cw > w[c]) w[c] = cw;
        }
    }
    for (int c = 0; c < ncols; c++)
        if (cols[c].width > w[c] && c < ncols - 1) w[c] = cols[c].width;
    // fit the console: the last column gets what is left
    int total = 0;
    for (int c = 0; c < ncols; c++) total += w[c] + (c ? 1 : 0);
    int cw = console_width();
    if (total > cw) {
        int used = 0;
        for (int c = 0; c < ncols - 1; c++) used += w[c] + 1;
        int last = cw - used - 1;
        if (last < 5) last = 5;
        w[ncols - 1] = last;
    }
    if (g_tbl_use) {
        for (int c = 0; c < ncols; c++) w[c] = g_sticky.w[c], right[c] = g_sticky.right[c];
        hide_headers = true;
    } else {
        sb_putc(out, '\n');
    }
    if (g_tbl_save) {
        g_sticky.on = true;
        g_sticky.n = ncols < 64 ? ncols : 64;
        for (int c = 0; c < g_sticky.n; c++) g_sticky.cols[c] = cols[c], g_sticky.w[c] = w[c], g_sticky.right[c] = right[c];
    }
    if (!hide_headers) {
        int ls = out->len;
        for (int c = 0; c < ncols; c++) {
            if (c) sb_putc(out, ' ');
            if (g_color_out) sb_puts(out, "\033[32;1m");
            put_cell(out, cols[c].header, w[c], right[c], c == ncols - 1 && !g_color_out);
            if (g_color_out) sb_puts(out, "\033[0m");
        }
        trim_line(out, ls);
        sb_putc(out, '\n');
        ls = out->len;
        for (int c = 0; c < ncols; c++) {
            if (c) sb_putc(out, ' ');
            int hw = text_width(cols[c].header->s, cols[c].header->len);
            if (hw > w[c]) hw = w[c];
            if (g_color_out) sb_puts(out, "\033[32;1m");
            if (right[c]) sb_pad(out, w[c] - hw);
            for (int k = 0; k < hw; k++) sb_putc(out, '-');
            if (g_color_out) sb_puts(out, "\033[0m");
            if (!right[c] && c < ncols - 1) sb_pad(out, w[c] - hw);
        }
        trim_line(out, ls);
        sb_putc(out, '\n');
    }
    for (int r = 0; r < n; r++) {
        int ls = out->len;
        for (int c = 0; c < ncols; c++) {
            if (c) sb_putc(out, ' ');
            put_cell(out, cells[r * ncols + c], w[c], right[c], c == ncols - 1);
        }
        (void)ls;
        sb_putc(out, '\n');
    }
}

static void list_entry(SB *out, Str *label, int lw, Str *val) {
    if (g_color_out) sb_puts(out, "\033[32;1m");
    sb_putn(out, label->s, label->len);
    sb_pad(out, lw - text_width(label->s, label->len));
    sb_puts(out, " : ");
    if (g_color_out) sb_puts(out, "\033[0m");
    // continuation lines line up under the value
    for (int i = 0; i < val->len; i++) {
        sb_putc(out, val->s[i]);
        if (val->s[i] == '\n' && i + 1 < val->len) sb_pad(out, lw + 3);
    }
    sb_putc(out, '\n');
}

static void format_list(SB *out, Arr *items, Col *cols, int ncols_given) {
    for (int i = 0; i < items->n; i++) {
        V v = items->v[i];
        if (i == 0) sb_putc(out, '\n');
        if (v.t == V_HASH && !ncols_given) {
            Hash *h = v.h;
            for (int k = 0; k < h->n; k++) {
                list_entry(out, str_c("Name"), 5, to_str(h->k[k]));
                list_entry(out, str_c("Value"), 5, cell_text(h->v[k], 0));
                sb_putc(out, '\n');
            }
            continue;
        }
        Col local[256];
        Col *cs = cols;
        int nc = ncols_given;
        if (!nc) {
            Str **names;
            V *vals;
            obj_props(v, &names, &vals, &nc);
            if (nc > 256) nc = 256;
            for (int k = 0; k < nc; k++) local[k] = (Col){names[k], (V){.t = V_STR, .s = names[k]}, 0, 0, 0};
            cs = local;
            if (!nc && !shows_as_text(v)) {
                nc = 0;
            }
            if (!nc) {
                Str *s = to_str(v);
                sb_putn(out, s->s, s->len);
                sb_putc(out, '\n');
                continue;
            }
        }
        int lw = 0;
        for (int k = 0; k < nc; k++) {
            int l = text_width(cs[k].header->s, cs[k].header->len);
            if (l > lw) lw = l;
        }
        for (int k = 0; k < nc; k++) {
            V x = col_value(&cs[k], v);
            Str *s = cs[k].fmt ? to_str(fmt_value(x, cs[k].fmt->s)) : x.t == V_STR ? x.s : cell_text(x, 0);
            list_entry(out, cs[k].header, lw, s);
        }
        sb_putc(out, '\n');
    }
}

// Text for a value on its own (not in a table).
static Str *display_text(V v) {
    if (v.t == V_DATE) {
        SB b = {0};
        date_format(&b, v.d, "dddd, MMMM d, yyyy h:mm:ss tt");
        return str_new(b.s, b.len);
    }
    return to_str(v);
}

static void error_text(SB *out, V rec, const char *cmd, bool color);

static bool g_host_mode; // formatting for the console (tables stay open)

// Objects that print as text, except while a table with its own view is open: then they are listed.
static bool host_text_like(V v) {
    if (!shows_as_text(v)) return false;
    if (g_sticky.on && g_sticky.from_view && v.t == V_OBJ && v.o->props->n && !is_errrec(v) &&
        strcmp(v.o->type->s, "Microsoft.PowerShell.Commands.Internal.Format.FormatText"))
        return false;
    return true;
}

// Formats a run of values the way Out-Default does.
static void format_auto(SB *out, Arr *items) {
    int i = 0;
    while (i < items->n) {
        V v = items->v[i];
        if (is_errrec(v)) {
            error_text(out, v, 0, g_color_out);
            i++;
            continue;
        }
        if (g_host_mode ? host_text_like(v) : shows_as_text(v)) {
            Str *s = display_text(v);
            sb_putn(out, s->s, s->len);
            sb_putc(out, '\n');
            i++;
            continue;
        }
        // a group of objects of the same shape
        Str *key = shape_key(v);
        int j = i + 1;
        while (j < items->n && !(g_host_mode ? host_text_like(items->v[j]) : shows_as_text(items->v[j])) &&
               !strcmp(shape_key(items->v[j])->s, key->s))
            j++;
        Arr *group = arr_new(j - i);
        for (int k = i; k < j; k++) arr_push(group, items->v[k]);
        // file listings get a "Directory:" heading per directory
        if (v.t == V_OBJ && (!strcmp(v.o->type->s, "System.IO.FileInfo") || !strcmp(v.o->type->s, "System.IO.DirectoryInfo"))) {
            int k = 0;
            while (k < group->n) {
                V first = group->v[k];
                Str *dir = to_str(get_member(first, vstr(first.o->type->s[10] == 'D' ? "Parent" : "DirectoryName"), false));
                int e = k + 1;
                while (e < group->n) {
                    V x = group->v[e];
                    Str *d2 = to_str(get_member(x, vstr(x.o->type->s[10] == 'D' ? "Parent" : "DirectoryName"), false));
                    if (strcmp(d2->s, dir->s)) break;
                    e++;
                }
                Arr *sub = arr_new(e - k);
                for (int q = k; q < e; q++) arr_push(sub, group->v[q]);
                sb_printf(out, "\n    Directory: %s\n", dir->s);
                Col cols[8];
                int nc = view_cols(first, cols);
                format_table(out, sub, cols, nc, false);
                k = e;
            }
            sb_putc(out, '\n');
            i = j;
            continue;
        }
        Col cols[64];
        int nc = default_cols(v, cols, 64);
        bool has = has_view(v) || v.t == V_HASH;
        if (g_host_mode && g_sticky.on && g_sticky.from_view && strcmp(key->s, g_sticky.shape->s)) {
            // out of band: each object as a list of its own
            for (int k = 0; k < group->n; k++) {
                V x = group->v[k];
                Arr *one = arr_new(4);
                if (x.t == V_HASH) {
                    for (int e = 0; e < x.h->n; e++) {
                        Obj *de = obj_new("System.Collections.DictionaryEntry");
                        obj_set(de, "Key", x.h->k[e]);
                        obj_set(de, "Value", x.h->v[e]);
                        obj_set(de, "Name", x.h->k[e]);
                        arr_push(one, vobj(de));
                    }
                } else {
                    arr_push(one, x);
                }
                for (int e = 0; e < one->n; e++) {
                    Arr *single = arr_new(1);
                    arr_push(single, one->v[e]);
                    format_list(out, single, 0, 0);
                }
            }
            i = j;
            continue;
        }
        if (g_host_mode && g_sticky.on) {
            g_tbl_use = true;
            format_table(out, group, cols, nc, false);
            g_tbl_use = false;
            i = j;
            continue;
        }
        if (g_host_mode && nc > 0 && (has || nc <= 4)) {
            if (v.t == V_OBJ && !strcmp(v.o->type->s, "System.Management.Automation.PSMemberInfo"))
                sb_printf(out, "\n   TypeName: %s\n", cstr(get_member(v, vstr("TypeName"), false)));
            g_tbl_save = true;
            format_table(out, group, cols, nc, false);
            g_tbl_save = false;
            g_sticky.from_view = has;
            g_sticky.shape = key;
            i = j;
            continue;
        }
        if (!has && nc > 4) {
            format_list(out, group, 0, 0);
        } else if (nc == 0) {
            for (int k = 0; k < group->n; k++) sb_putc(out, '\n');
        } else {
            format_table(out, group, cols, nc, false);
            sb_putc(out, '\n');
        }
        i = j;
    }
}

// --- the console (Out-Default) ---

typedef struct {
    Sink base;
    Arr *pending;
} HostSink;
static HostSink g_host_sink;

static void host_write(SB *b) {
    if (b->len) fwrite(b->s, 1, b->len, stdout);
    fflush(stdout);
}

static void host_flush(void) {
    if (!g_host_sink.pending || !g_host_sink.pending->n) return;
    SB b = {0};
    g_color_out = isatty(1);
    g_host_mode = true;
    format_auto(&b, g_host_sink.pending);
    g_host_mode = false;
    g_host_sink.pending->n = 0;
    host_write(&b);
}

// Ends the open table (a blank line follows it).
static void host_close(void) {
    host_flush();
    if (g_sticky.on) {
        g_sticky.on = false;
        fputc('\n', stdout);
        fflush(stdout);
    }
}

static void host_put(Sink *s, V v) {
    (void)s;
    if (v.t == V_VOID || v.t == V_NULL) return;
    if (v.t == V_ARR) { // the console shows the items of an array that reaches it
        for (int i = 0; i < v.a->n; i++) host_put(s, v.a->v[i]);
        return;
    }
    if (v.t == V_OBJ && !strcmp(v.o->type->s, "Microsoft.PowerShell.Commands.Internal.Format.FormatText")) host_close();
    if (!g_host_sink.pending) g_host_sink.pending = arr_new(8);
    Arr *p = g_host_sink.pending;
    if (host_text_like(v) && !is_errrec(v)) {
        host_flush();
        Str *t = display_text(v);
        fwrite(t->s, 1, t->len, stdout);
        fputc('\n', stdout);
        fflush(stdout);
        return;
    }
    if (p->n && strcmp(shape_key(p->v[p->n - 1])->s, shape_key(v)->s)) host_flush();
    arr_push(p, v);
}

// Values as the text Out-String / Out-File would make.
static Str *format_to_text(Arr *items, int width) {
    (void)width;
    SB b = {0};
    bool save = g_color_out;
    g_color_out = false;
    format_auto(&b, items);
    g_color_out = save;
    return str_new(b.s ? b.s : "", b.len);
}

static void write_text_file(const char *path, Arr *items, bool append) {
    Str *t = format_to_text(items, 120);
    if (!write_all(path, t->s, t->len, append))
        write_error("System.IO.IOException", "FileOpenFailure", vstr(path), "Could not open file '%s': %s", path, strerror(errno));
}

static Str *format_for_native(V v) {
    if (v.t == V_OBJ && !shows_as_text(v) && !v.o->tostr) {
        Arr *one = arr_new(1);
        arr_push(one, v);
        Str *t = format_to_text(one, 120);
        // without the blank lines around the table
        int st = 0, en = t->len;
        while (st < en && t->s[st] == '\n') st++;
        while (en > st && t->s[en - 1] == '\n') en--;
        return str_new(t->s + st, en - st);
    }
    return to_str(v);
}

// --- errors on the console ---

static void error_text(SB *out, V rec, const char *cmd, bool color) {
    Obj *r = rec.o;
    V exc;
    obj_get(r, "Exception", &exc);
    Str *msg = exc.t == V_OBJ ? to_str(get_member(exc, vstr("Message"), false)) : to_str(rec);
    if (!msg->len) msg = to_str(rec);
    const char *label = cmd;
    char lbuf[128];
    V ii = get_member(rec, vstr("InvocationInfo"), false);
    V mc = ii.t == V_OBJ ? get_member(ii, vstr("MyCommand"), false) : vnull;
    if (!label && mc.t == V_STR && mc.s->len) label = mc.s->s;
    V civ = get_member(rec, vstr("CategoryInfo"), false);
    const char *cat = civ.t == V_OBJ ? cstr(get_member(civ, vstr("Category"), false)) : "NotSpecified";
    const char *etype = exc.t == V_OBJ ? exc.o->type->s : "";
    if (!label && !strcmp(cat, "OperationStopped") && !strcmp(etype, "System.Management.Automation.RuntimeException")) label = "Exception";
    if (!label && strcmp(cat, "NotSpecified") && !strstr(etype, "CommandNotFound") && *cat) label = cat;
    if (!label) {
        const char *t = exc.t == V_OBJ ? exc.o->type->s : "Exception";
        const char *dot = strrchr(t, '.');
        snprintf(lbuf, sizeof lbuf, "%s", dot ? dot + 1 : t);
        if (!strcmp(lbuf, "RuntimeException")) snprintf(lbuf, sizeof lbuf, "Exception");
        if (!strcmp(lbuf, "ParseException")) snprintf(lbuf, sizeof lbuf, "ParserError");
        if (!strcmp(lbuf, "CommandNotFoundException")) snprintf(lbuf, sizeof lbuf, "%s", cstr(get_member(rec, vstr("TargetObject"), false)));
        label = lbuf;
    }
    V id;
    if (obj_get(r, "FullyQualifiedErrorId", &id) && ieq(cstr(id), "WriteErrorException")) label = "Write-Error";
    Node *at = r->native;
    const char *red = color ? "\033[31;1m" : "", *reset = color ? "\033[0m" : "";
    if (at && at->src && at->src->name && at->src->name[0]) {
        int line, col;
        line_col(at->src, at->pos, &line, &col);
        Str *text = src_line_text(at);
        sb_printf(out, "%s%s: %s:%d%s\n", red, label, at->src->name, line, reset);
        sb_printf(out, "%sLine |%s\n", red, reset);
        sb_printf(out, "%s%4d |%s  %s\n", red, line, reset, text->s);
        int len = text->len - (col - 1);
        while (len > 1 && isspace((unsigned char)text->s[col - 1 + len - 1])) len--;
        sb_printf(out, "%s     |  ", red);
        sb_pad(out, col - 1);
        for (int i = 0; i < len; i++) sb_putc(out, '~');
        sb_printf(out, "\n     | %s", "");
        // the message, wrapped at word boundaries to the console width
        int maxw = console_width() - 7, used = 0;
        const char *m = msg->s, *end = msg->s + msg->len;
        while (m < end) {
            if (*m == '\n') {
                sb_puts(out, "\n     | ");
                used = 0;
                m++;
                continue;
            }
            const char *w = m;
            while (w < end && *w != ' ' && *w != '\n') w++;
            int wl = text_width(m, w - m);
            bool last = w >= end || *w == '\n';
            int need = wl + (last ? 0 : 1);
            if (used && used + 1 + need > maxw) {
                sb_puts(out, "\n     | ");
                used = 0;
            } else if (used) {
                sb_putc(out, ' ');
                used++;
            }
            sb_putn(out, m, w - m);
            used += wl;
            if (!last) w++;
            m = w;
        }
        sb_printf(out, "%s\n", reset);
        return;
    }
    sb_printf(out, "%s%s: %s%s\n", red, label, msg->s, reset);
}

static void show_error(V rec, const char *cmd) {
    host_flush();
    fflush(stdout);
    SB b = {0};
    error_text(&b, rec, cmd, g_color_err);
    fwrite(b.s, 1, b.len, stderr);
    fflush(stderr);
}

static void show_warning(const char *msg) {
    host_flush();
    fprintf(stderr, "%sWARNING: %s%s\n", g_color_err ? "\033[33;1m" : "", msg, g_color_err ? "\033[0m" : "");
    fflush(stderr);
}

// --- JSON ------------------------------------------------------------------------------------

static void json_string(SB *b, Str *s) {
    sb_putc(b, '"');
    for (int i = 0; i < s->len; i++) {
        unsigned char c = s->s[i];
        switch (c) {
        case '"': sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\n': sb_puts(b, "\\n"); break;
        case '\r': sb_puts(b, "\\r"); break;
        case '\t': sb_puts(b, "\\t"); break;
        case '\b': sb_puts(b, "\\b"); break;
        case '\f': sb_puts(b, "\\f"); break;
        default:
            if (c < 0x20) sb_printf(b, "\\u%04x", c);
            else sb_putc(b, c);
        }
    }
    sb_putc(b, '"');
}

static bool g_json_truncated;

static void json_value(SB *b, V v, int depth, int max_depth, bool compress, int indent, bool enum_str) {
    const char *nl = compress ? "" : "\n";
    switch (v.t) {
    case V_NULL:
    case V_VOID: sb_puts(b, "null"); return;
    case V_BOOL: sb_puts(b, v.b ? "true" : "false"); return;
    case V_INT: sb_printf(b, "%lld", (long long)v.i); return;
    case V_DBL: {
        if (isnan(v.d) || isinf(v.d)) {
            json_string(b, to_str(v));
            return;
        }
        char buf[64];
        for (int p = 15; p <= 17; p++) {
            snprintf(buf, sizeof buf, "%.*g", p, v.d);
            if (strtod(buf, 0) == v.d) break;
        }
        char *e = strchr(buf, 'e');
        if (e) *e = 'E';
        sb_puts(b, buf);
        return;
    }
    case V_STR: json_string(b, v.s); return;
    case V_DATE: {
        SB d = {0};
        date_format(&d, v.d, "yyyy-MM-ddTHH:mm:ss.FFFFFFF");
        json_string(b, str_new(d.s, d.len));
        return;
    }
    case V_SB: json_string(b, to_str(v)); return;
    case V_TYPE: json_string(b, v.ty->full); return;
    default: break;
    }
    if (v.t == V_OBJ && v.o->cls && v.o->cls->is_enum) {
        if (enum_str) json_string(b, to_str(v));
        else {
            V x;
            obj_get(v.o, "value__", &x);
            sb_printf(b, "%lld", (long long)x.i);
        }
        return;
    }
    if (depth > max_depth) {
        g_json_truncated = true;
        json_string(b, to_str(v));
        return;
    }
    if (v.t == V_ARR) {
        if (!v.a->n) {
            sb_puts(b, "[]");
            return;
        }
        sb_putc(b, '[');
        sb_puts(b, nl);
        for (int i = 0; i < v.a->n; i++) {
            if (!compress) sb_pad(b, (indent + 1) * 2);
            json_value(b, v.a->v[i], depth + 1, max_depth, compress, indent + 1, enum_str);
            if (i + 1 < v.a->n) sb_putc(b, ',');
            sb_puts(b, nl);
        }
        if (!compress) sb_pad(b, indent * 2);
        sb_putc(b, ']');
        return;
    }
    Hash *h = v.t == V_HASH ? v.h : v.t == V_OBJ ? v.o->props : 0;
    if (v.t == V_OBJ && !h->n && v.o->tostr) {
        json_string(b, v.o->tostr);
        return;
    }
    if (!h) {
        json_string(b, to_str(v));
        return;
    }
    if (!h->n) {
        sb_puts(b, "{}");
        return;
    }
    sb_putc(b, '{');
    sb_puts(b, nl);
    for (int i = 0; i < h->n; i++) {
        if (!compress) sb_pad(b, (indent + 1) * 2);
        json_string(b, to_str(h->k[i]));
        sb_puts(b, compress ? ":" : ": ");
        json_value(b, h->v[i], depth + 1, max_depth, compress, indent + 1, enum_str);
        if (i + 1 < h->n) sb_putc(b, ',');
        sb_puts(b, nl);
    }
    if (!compress) sb_pad(b, indent * 2);
    sb_putc(b, '}');
}

typedef struct {
    const char *s;
    int pos, len;
    bool as_hash;
    const char *err;
} JP;

static void jp_ws(JP *j) {
    while (j->pos < j->len && isspace((unsigned char)j->s[j->pos])) j->pos++;
}

static V jp_value(JP *j);

static Str *jp_string(JP *j) {
    j->pos++; // "
    SB b = {0};
    sb_grow(&b, 8);
    while (j->pos < j->len && j->s[j->pos] != '"') {
        char c = j->s[j->pos++];
        if (c == '\\' && j->pos < j->len) {
            char e = j->s[j->pos++];
            switch (e) {
            case 'n': sb_putc(&b, '\n'); break;
            case 't': sb_putc(&b, '\t'); break;
            case 'r': sb_putc(&b, '\r'); break;
            case 'b': sb_putc(&b, '\b'); break;
            case 'f': sb_putc(&b, '\f'); break;
            case 'u': {
                uint32_t cp = 0;
                for (int i = 0; i < 4 && j->pos < j->len; i++) cp = cp * 16 + hexval(j->s[j->pos++]);
                if (cp >= 0xD800 && cp < 0xDC00 && j->pos + 6 <= j->len && j->s[j->pos] == '\\' && j->s[j->pos + 1] == 'u') {
                    uint32_t lo = 0;
                    j->pos += 2;
                    for (int i = 0; i < 4; i++) lo = lo * 16 + hexval(j->s[j->pos++]);
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                put_utf8(&b, cp);
                break;
            }
            default: sb_putc(&b, e);
            }
        } else {
            sb_putc(&b, c);
        }
    }
    if (j->pos >= j->len) j->err = "Unterminated string.";
    j->pos++;
    return str_new(b.s, b.len);
}

static V jp_value(JP *j) {
    jp_ws(j);
    if (j->pos >= j->len) {
        j->err = "Unexpected end of JSON input.";
        return vnull;
    }
    char c = j->s[j->pos];
    if (c == '{') {
        j->pos++;
        Hash *h = hash_new();
        h->ordered = true;
        jp_ws(j);
        if (j->pos < j->len && j->s[j->pos] == '}') {
            j->pos++;
        } else {
            for (;;) {
                jp_ws(j);
                if (j->pos >= j->len || j->s[j->pos] != '"') {
                    j->err = "Invalid property identifier character.";
                    return vnull;
                }
                Str *k = jp_string(j);
                jp_ws(j);
                if (j->pos >= j->len || j->s[j->pos] != ':') {
                    j->err = "Invalid JSON: ':' expected.";
                    return vnull;
                }
                j->pos++;
                V v = jp_value(j);
                if (j->err) return vnull;
                hash_set(h, (V){.t = V_STR, .s = k}, v);
                jp_ws(j);
                if (j->pos < j->len && j->s[j->pos] == ',') {
                    j->pos++;
                    continue;
                }
                if (j->pos < j->len && j->s[j->pos] == '}') {
                    j->pos++;
                    break;
                }
                j->err = "Invalid JSON: ',' or '}' expected.";
                return vnull;
            }
        }
        if (j->as_hash) return vhash(h);
        Obj *o = obj_new(0);
        o->props = h;
        return vobj(o);
    }
    if (c == '[') {
        j->pos++;
        Arr *a = arr_new(4);
        jp_ws(j);
        if (j->pos < j->len && j->s[j->pos] == ']') {
            j->pos++;
            return varr(a);
        }
        for (;;) {
            V v = jp_value(j);
            if (j->err) return vnull;
            arr_push(a, v);
            jp_ws(j);
            if (j->pos < j->len && j->s[j->pos] == ',') {
                j->pos++;
                continue;
            }
            if (j->pos < j->len && j->s[j->pos] == ']') {
                j->pos++;
                break;
            }
            j->err = "Invalid JSON: ',' or ']' expected.";
            return vnull;
        }
        return varr(a);
    }
    if (c == '"') return (V){.t = V_STR, .s = jp_string(j)};
    if (!strncmp(j->s + j->pos, "true", 4)) return j->pos += 4, vbool(true);
    if (!strncmp(j->s + j->pos, "false", 5)) return j->pos += 5, vbool(false);
    if (!strncmp(j->s + j->pos, "null", 4)) return j->pos += 4, vnull;
    if (c == '-' || isdigit((unsigned char)c)) {
        int st = j->pos;
        bool real = false;
        if (c == '-') j->pos++;
        while (j->pos < j->len && (isdigit((unsigned char)j->s[j->pos]) || strchr(".eE+-", j->s[j->pos]))) {
            if (strchr(".eE", j->s[j->pos])) real = true;
            j->pos++;
        }
        char tmp[64];
        snprintf(tmp, sizeof tmp, "%.*s", j->pos - st, j->s + st);
        if (!real) {
            errno = 0;
            long long v = strtoll(tmp, 0, 10);
            if (!errno) return vint(v);
        }
        return vdbl(strtod(tmp, 0));
    }
    j->err = "Unexpected character encountered while parsing value.";
    return vnull;
}

// --- CSV -------------------------------------------------------------------------------------

static void csv_field(SB *b, Str *s, char delim, int quote_mode) {
    // quote_mode: 0 always, 1 as needed, 2 never
    bool need = quote_mode == 0 || (quote_mode == 1 && (memchr(s->s, delim, s->len) || memchr(s->s, '"', s->len) ||
                                                          memchr(s->s, '\n', s->len) || memchr(s->s, '\r', s->len)));
    if (!need) {
        sb_putn(b, s->s, s->len);
        return;
    }
    sb_putc(b, '"');
    for (int i = 0; i < s->len; i++) {
        if (s->s[i] == '"') sb_putc(b, '"');
        sb_putc(b, s->s[i]);
    }
    sb_putc(b, '"');
}

static void csv_names(V v, Str ***names, int *n) {
    if (v.t == V_HASH) {
        *n = v.h->n;
        *names = xmalloc(sizeof(Str *) * (*n + 1));
        for (int i = 0; i < *n; i++) (*names)[i] = to_str(v.h->k[i]);
        return;
    }
    V *vals;
    if (v.t == V_OBJ) {
        obj_props(v, names, &vals, n);
        return;
    }
    *n = 1;
    *names = xmalloc(sizeof(Str *));
    (*names)[0] = str_c(v.t == V_STR ? "Length" : "Value");
}

// Parses one CSV line (which may continue over newlines inside quotes).
static Arr *csv_parse_line(const char *s, int len, int *pos, char delim) {
    Arr *a = arr_new(8);
    SB f = {0};
    sb_grow(&f, 8);
    bool inq = false, any = false;
    int i = *pos;
    for (; i < len; i++) {
        char c = s[i];
        if (inq) {
            if (c == '"') {
                if (i + 1 < len && s[i + 1] == '"') sb_putc(&f, '"'), i++;
                else inq = false;
            } else {
                sb_putc(&f, c);
            }
            continue;
        }
        if (c == '"') {
            inq = true;
            any = true;
        } else if (c == delim) {
            arr_push(a, vstr_sb(&f));
            f.len = 0;
            f.s[0] = 0;
        } else if (c == '\n') {
            break;
        } else if (c == '\r') {
        } else {
            sb_putc(&f, c);
            any = true;
        }
    }
    (void)any;
    arr_push(a, vstr_sb(&f));
    *pos = i + 1;
    return a;
}

static Arr *csv_to_objects(const char *text, int len, char delim, Arr *header) {
    Arr *out = arr_new(16);
    int pos = 0;
    Arr *names = header;
    while (pos < len) {
        // skip blank lines and #TYPE lines
        if (text[pos] == '\n' || text[pos] == '\r') {
            pos++;
            continue;
        }
        if (text[pos] == '#' && !names) {
            while (pos < len && text[pos] != '\n') pos++;
            continue;
        }
        Arr *f = csv_parse_line(text, len, &pos, delim);
        if (!names) {
            names = f;
            continue;
        }
        Obj *o = obj_new(0);
        for (int i = 0; i < names->n; i++) hash_set(o->props, names->v[i], i < f->n ? f->v[i] : vnull);
        arr_push(out, vobj(o));
    }
    return out;
}

// The full type name of a value ([string] -> System.String).
static Str *vtype_name(V v) {
    V t = type_of(v);
    return t.t == V_TYPE ? t.ty->full : str_c("System.Object");
}

// --- cmdlets ---------------------------------------------------------------------------------

static Arr *g_history;     // command lines typed at the prompt
static Arr *g_loc_stack;   // Push-Location
static char *g_loc_prev;   // cd -

// The items of a value (an array's elements, or the value on its own).
static Arr *items_of(V v) {
    Arr *a = arr_new(4);
    if (v.t == V_ARR) {
        for (int i = 0; i < v.a->n; i++) arr_push(a, v.a->v[i]);
    } else if (!is_nullish(v)) {
        arr_push(a, v);
    }
    return a;
}

// Positional arguments from index i on, with arrays flattened.
static Arr *pos_from(Cmd *c, int from) {
    Arr *a = arr_new(4);
    for (int i = from; i < c->npos; i++) {
        V v = c->pos[i];
        if (v.t == V_ARR)
            for (int k = 0; k < v.a->n; k++) arr_push(a, v.a->v[k]);
        else arr_push(a, v);
    }
    return a;
}

static const char *bstr(Cmd *c, const char *name, int pos, const char *def) {
    V *v = barg_pos(c, name, pos);
    return v && !is_nullish(*v) ? cstr(*v) : def;
}
static int64_t bint(Cmd *c, const char *name, int pos, int64_t def) {
    V *v = barg_pos(c, name, pos);
    return v && !is_nullish(*v) ? to_int(*v) : def;
}


static int cmp_names(const void *a, const void *b) {
    const char *x = *(char *const *)a, *y = *(char *const *)b;
    int r = icmp(x, y);
    return r ? r : strcmp(x, y);
}

// --- sorting (Sort-Object, [array]::Sort, .Sort()) ---

typedef struct {
    V *keys;
    bool *desc;
    int nkeys;
    bool cs;
} SortCtx;

static int sort_cmp_keys(SortCtx *s, V *a, V *b) {
    for (int k = 0; k < s->nkeys; k++) {
        V x = a[k], y = b[k];
        int r;
        bool xn = is_nullish(x), yn = is_nullish(y);
        if (xn || yn) r = xn == yn ? 0 : xn ? -1 : 1;
        else {
            bool ok = true;
            r = ps_cmp(x, y, s->cs, &ok);
            if (!ok) r = strcmp(cstr(x), cstr(y));
        }
        if (r) return s->desc[k] ? -r : r;
    }
    return 0;
}

// The sort key of item for one -Property entry.
static V sort_key(V prop, V item) {
    if (prop.t == V_NULL) return item;
    if (prop.t == V_SB) return call_block_value(prop.sb, 0, 0, &item);
    if (prop.t == V_HASH) {
        V e;
        if (hash_gets(prop.h, "Expression", &e) || hash_gets(prop.h, "e", &e)) return sort_key(e, item);
        return item;
    }
    return get_member(item, prop, false);
}

// Stable sort of items by -Property (a name, a script block, a hashtable or an array of them).
static void sort_values(V *items, int n, V props, bool desc, bool cs) {
    if (n < 2) return;
    Arr *pl = props.t == V_ARR ? props.a : items_of(props);
    int nk = pl->n ? pl->n : 1;
    SortCtx s = {xmalloc(sizeof(V) * nk * n), xmalloc(sizeof(bool) * nk), nk, cs};
    for (int k = 0; k < nk; k++) {
        s.desc[k] = desc;
        if (pl->n && pl->v[k].t == V_HASH) {
            V d;
            if (hash_gets(pl->v[k].h, "Descending", &d)) s.desc[k] = to_bool(d);
            if (hash_gets(pl->v[k].h, "Ascending", &d)) s.desc[k] = !to_bool(d);
        }
    }
    for (int i = 0; i < n; i++)
        for (int k = 0; k < nk; k++) s.keys[i * nk + k] = sort_key(pl->n ? pl->v[k] : vnull, items[i]);
    // merge sort of indexes
    int *idx = xmalloc(sizeof(int) * n), *tmp = xmalloc(sizeof(int) * n);
    for (int i = 0; i < n; i++) idx[i] = i;
    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int i = lo, j = mid, o = lo;
            while (i < mid && j < hi)
                tmp[o++] = sort_cmp_keys(&s, &s.keys[idx[j] * nk], &s.keys[idx[i] * nk]) < 0 ? idx[j++] : idx[i++];
            while (i < mid) tmp[o++] = idx[i++];
            while (j < hi) tmp[o++] = idx[j++];
        }
        int *t = idx;
        idx = tmp;
        tmp = t;
    }
    V *copy = xmalloc(sizeof(V) * n);
    memcpy(copy, items, sizeof(V) * n);
    for (int i = 0; i < n; i++) items[i] = copy[idx[i]];
}

// --- paths ---

static bool path_exists(const char *p) {
    struct stat st;
    return lstat(p, &st) == 0;
}
static bool is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

// Names in a directory, sorted (hidden ones only with all).
static char **dir_names(const char *dir, bool all, int *n) {
    *n = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    int cap = 16;
    char **names = xmalloc(sizeof(char *) * cap);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (e->d_name[0] == '.' && !all) continue;
        if (*n == cap) names = xrealloc(names, sizeof(char *) * (cap *= 2));
        names[(*n)++] = xstrdup(e->d_name);
    }
    closedir(d);
    qsort(names, *n, sizeof(char *), cmp_names);
    return names;
}

static char *path_join(const char *a, const char *b) {
    SB s = {0};
    sb_puts(&s, a);
    if (s.len && s.s[s.len - 1] != '/' && b[0] != '/') sb_putc(&s, '/');
    if (s.len && s.s[s.len - 1] == '/' && b[0] == '/') b++;
    sb_puts(&s, b);
    return sb_take(&s);
}

static void glob_walk(const char *base, char **segs, int nseg, int i, Arr *out) {
    if (i == nseg) {
        if (path_exists(base)) arr_push(out, vstr(base));
        return;
    }
    if (!has_wildcard(segs[i])) {
        char *p = path_join(base, segs[i]);
        glob_walk(p, segs, nseg, i + 1, out);
        return;
    }
    int n;
    char **names = dir_names(base, segs[i][0] == '.', &n);
    for (int k = 0; k < n; k++) {
        if (!wild_match(segs[i], names[k], true)) continue;
        char *p = path_join(base, names[k]);
        if (i + 1 < nseg && !is_dir(p)) continue;
        glob_walk(p, segs, nseg, i + 1, out);
    }
}

// Full paths a -Path argument stands for (wildcards expanded); empty if none exist.
static Arr *expand_path(const char *pat, bool literal) {
    Arr *out = arr_new(4);
    char *full = full_path(pat);
    if (literal || !has_wildcard(full)) {
        if (path_exists(full)) arr_push(out, vstr(full));
        return out;
    }
    char *copy = xstrdup(full);
    char *segs[256];
    int n = 0;
    char *save;
    for (char *t = strtok_r(copy, "/", &save); t && n < 256; t = strtok_r(0, "/", &save)) segs[n++] = t;
    glob_walk("/", segs, n, 0, out);
    return out;
}

static void path_not_found(const char *p, const char *id) {
    write_error("System.Management.Automation.ItemNotFoundException", id, vstr(p),
                "Cannot find path '%s' because it does not exist.", full_path(p));
}

// The -Path (or -LiteralPath) argument of a cmdlet, expanded; reports paths that do not exist.
static Arr *cmd_paths(Cmd *c, int pos, const char *def, const char *id) {
    V *lit = barg(c, "LiteralPath");
    V *pv = lit ? lit : barg_pos(c, "Path", pos);
    Arr *specs = pv ? items_of(*pv) : arr_new(1);
    if (!pv && def) arr_push(specs, vstr(def));
    Arr *out = arr_new(4);
    for (int i = 0; i < specs->n; i++) {
        V s = specs->v[i];
        if (s.t == V_OBJ) { // FileInfo from the pipeline
            V fn = get_member(s, vstr("FullName"), false);
            if (!is_nullish(fn)) s = fn;
        }
        Arr *e = expand_path(cstr(s), lit != 0);
        if (!e->n) path_not_found(cstr(s), id);
        for (int k = 0; k < e->n; k++) arr_push(out, e->v[k]);
    }
    return out;
}

// Provider paths: env:, variable:, function:, alias:
static int provider_of(const char *p, const char **rest) {
    static const char *names[] = {"env:", "variable:", "function:", "alias:", 0};
    for (int i = 0; names[i]; i++) {
        int n = strlen(names[i]);
        if (ieqn(p, names[i], n)) {
            *rest = p + n;
            if (**rest == '/' || **rest == '\\') (*rest)++;
            return i + 1;
        }
    }
    return 0;
}

static V dict_entry(const char *k, V v) {
    Obj *o = obj_new("System.Collections.DictionaryEntry");
    obj_set(o, "Name", vstr(k));
    obj_set(o, "Key", vstr(k));
    obj_set(o, "Value", v);
    return vobj(o);
}

static V variable_info(Str *name, V v) {
    Obj *o = obj_new("System.Management.Automation.PSVariable");
    obj_set(o, "Name", (V){.t = V_STR, .s = name});
    obj_set(o, "Value", v);
    return vobj(o);
}

// Items of a provider path (env:PATH, variable:x, function:*...).
static Arr *provider_items(int prov, const char *rest) {
    Arr *out = arr_new(8);
    const char *pat = *rest ? rest : "*";
    if (prov == 1) {
        extern char **environ;
        int n = 0;
        for (char **e = environ; e && *e; e++) n++;
        char **names = xmalloc(sizeof(char *) * (n + 1));
        for (int i = 0; i < n; i++) names[i] = environ[i];
        qsort(names, n, sizeof(char *), cmp_names);
        for (int i = 0; i < n; i++) {
            char *eq = strchr(names[i], '=');
            if (!eq) continue;
            char *k = xstrndup(names[i], eq - names[i]);
            if (wild_match(pat, k, false)) arr_push(out, dict_entry(k, vstr(eq + 1)));
        }
    } else if (prov == 2) {
        Hash *seen = hash_new();
        for (Scope *s = g_scope; s; s = s->parent)
            for (int i = 0; i < s->vars->n; i++) {
                Str *k = to_str(s->vars->k[i]);
                if (hash_find(seen, s->vars->k[i]) >= 0 || !wild_match(pat, k->s, false)) continue;
                hash_set(seen, s->vars->k[i], s->vars->v[i]);
            }
        Arr *all = arr_new(seen->n);
        for (int i = 0; i < seen->n; i++) arr_push(all, variable_info(to_str(seen->k[i]), seen->v[i]));
        sort_values(all->v, all->n, vstr("Name"), false, false);
        return all;
    } else if (prov == 3) {
        for (int i = 0; i < g_funcs->n; i++) {
            Str *k = to_str(g_funcs->k[i]);
            if (!wild_match(pat, k->s, false)) continue;
            V f = g_funcs->v[i];
            arr_push(out, dict_entry(k->s, vstr(f.sb->text ? f.sb->text->s : "")));
        }
    } else if (prov == 4) {
        for (int i = 0; i < g_aliases->n; i++) {
            Str *k = to_str(g_aliases->k[i]);
            if (wild_match(pat, k->s, false)) arr_push(out, dict_entry(k->s, g_aliases->v[i]));
        }
    }
    return out;
}

static bool provider_remove(int prov, const char *rest) {
    if (prov == 1) return unsetenv(rest) == 0;
    if (prov == 2) {
        for (Scope *s = g_scope; s; s = s->parent)
            if (hash_remove(s->vars, vstr(rest))) return true;
        return false;
    }
    if (prov == 3) return hash_remove(g_funcs, vstr(rest));
    if (prov == 4) return hash_remove(g_aliases, vstr(rest));
    return false;
}

// --- output cmdlets ---

static void bi_write_output(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        emit(in);
        return;
    }
    if (ph == PH_END && !c->got_input) {
        V *io = barg(c, "InputObject");
        if (io) {
            if (bsw(c, "NoEnumerate")) g_out->put(g_out, *io);
            else emit(*io);
            return;
        }
        if (c->npos == 1) {
            if (bsw(c, "NoEnumerate")) g_out->put(g_out, c->pos[0]);
            else emit(c->pos[0]);
        } else {
            for (int i = 0; i < c->npos; i++) emit(c->pos[i]);
        }
    }
}

static const char *ansi_color(const char *name, bool bg) {
    static const char *names[] = {"Black", "DarkBlue", "DarkGreen", "DarkCyan", "DarkRed", "DarkMagenta",
                                  "DarkYellow", "Gray", "DarkGray", "Blue", "Green", "Cyan", "Red",
                                  "Magenta", "Yellow", "White", 0};
    static const int codes[] = {30, 34, 32, 36, 31, 35, 33, 37, 90, 94, 92, 96, 91, 95, 93, 97};
    static char buf[16];
    for (int i = 0; names[i]; i++)
        if (ieq(name, names[i])) {
            snprintf(buf, sizeof buf, "\033[%dm", codes[i] + (bg ? 10 : 0));
            return buf;
        }
    return "";
}

static void host_text(SB *b, V v, const char *sep) {
    if (v.t == V_ARR) {
        for (int i = 0; i < v.a->n; i++) {
            if (i) sb_puts(b, sep);
            host_text(b, v.a->v[i], sep);
        }
        return;
    }
    Str *s = to_str(v);
    sb_putn(b, s->s, s->len);
}

static void bi_write_host(Cmd *c, int ph, V in) {
    if (ph == PH_BEGIN) return;
    if (ph == PH_END && c->got_input) return;
    const char *sep = bstr(c, "Separator", -1, " ");
    SB b = {0};
    if (ph == PH_PROCESS) host_text(&b, in, sep);
    else {
        V *o = barg(c, "Object");
        if (o) host_text(&b, *o, sep);
        for (int i = 0; i < c->npos; i++) {
            if (i || o) sb_puts(&b, sep);
            host_text(&b, c->pos[i], sep);
        }
    }
    host_flush();
    bool color = isatty(1);
    const char *fg = bstr(c, "ForegroundColor", -1, 0), *bg = bstr(c, "BackgroundColor", -1, 0);
    if (color && fg) fputs(ansi_color(fg, false), stdout);
    if (color && bg) fputs(ansi_color(bg, true), stdout);
    if (b.len) fwrite(b.s, 1, b.len, stdout);
    if (color && (fg || bg)) fputs("\033[0m", stdout);
    if (!bsw(c, "NoNewline")) fputc('\n', stdout);
    fflush(stdout);
}

static void bi_write_error(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    V *er = barg(c, "ErrorRecord");
    V *ex = barg(c, "Exception");
    V *msg = barg_pos(c, "Message", 0);
    V rec;
    if (er) rec = *er;
    else if (msg && is_errrec(*msg)) rec = *msg;
    else {
        V exc;
        if (ex && ex->t == V_OBJ) exc = *ex;
        else if (msg && msg->t == V_OBJ && strstr(msg->o->type->s, "Exception")) exc = *msg;
        else {
            SB b = {0};
            if (msg) host_text(&b, *msg, " ");
            for (int i = 1; c->pos && i < c->npos; i++) {
                sb_putc(&b, ' ');
                host_text(&b, c->pos[i], " ");
            }
            exc = make_exception("Microsoft.PowerShell.Commands.WriteErrorException", b.s ? b.s : "");
        }
        V *tgt = barg(c, "TargetObject");
        rec = make_error_rec(exc, bstr(c, "ErrorId", -1, "Microsoft.PowerShell.Commands.WriteErrorException"), tgt ? *tgt : vnull);
        const char *cat = bstr(c, "Category", -1, 0);
        if (cat) {
            V ci;
            if (obj_get(rec.o, "CategoryInfo", &ci)) {
                obj_set(ci.o, "Category", vstr(cat));
                ci.o->tostr = str_c(cat);
            }
        }
    }
    write_error_rec(rec);
}

static int pref_of(const char *var) {
    const char *s = cstr(get_var(var));
    if (ieq(s, "Continue")) return EA_CONTINUE;
    if (ieq(s, "Stop")) return EA_STOP;
    if (ieq(s, "Inquire")) return EA_CONTINUE;
    return EA_SILENT;
}

static Str *message_of(Cmd *c, V in, bool piped) {
    SB b = {0};
    if (piped) host_text(&b, in, " ");
    else {
        V *m = barg(c, "Message");
        if (!m) m = barg(c, "MessageData");
        if (m) host_text(&b, *m, " ");
        for (int i = 0; i < c->npos; i++) {
            if (i || m) sb_putc(&b, ' ');
            host_text(&b, c->pos[i], " ");
        }
    }
    return str_new(b.s ? b.s : "", b.len);
}

static void stream_message(Cmd *c, int ph, V in, const char *pref, const char *label) {
    if (ph == PH_BEGIN || (ph == PH_END && c->got_input)) return;
    Str *m = message_of(c, in, ph == PH_PROCESS);
    int p = pref_of(pref);
    V *wa = barg(c, "WarningAction");
    if (wa && !strcmp(label, "WARNING")) p = parse_ea(*wa);
    if (p == EA_SILENT || p == EA_IGNORE) return;
    if (p == EA_STOP)
        throw_msg("System.Management.Automation.ActionPreferenceStopException",
                  "The running command stopped because the preference variable \"%s\" or common parameter is set to Stop: %s", pref, m->s);
    host_flush();
    if (!strcmp(label, "WARNING")) {
        show_warning(m->s);
        return;
    }
    if (!*label) {
        fprintf(stdout, "%s\n", m->s);
    } else if (isatty(1)) {
        fprintf(stdout, "\033[33m%s: %s\033[0m\n", label, m->s);
    } else {
        fprintf(stdout, "%s: %s\n", label, m->s);
    }
    fflush(stdout);
}

static void bi_write_warning(Cmd *c, int ph, V in) { stream_message(c, ph, in, "WarningPreference", "WARNING"); }
static void bi_write_verbose(Cmd *c, int ph, V in) { stream_message(c, ph, in, "VerbosePreference", "VERBOSE"); }
static void bi_write_debug(Cmd *c, int ph, V in) { stream_message(c, ph, in, "DebugPreference", "DEBUG"); }
static void bi_write_information(Cmd *c, int ph, V in) { stream_message(c, ph, in, "InformationPreference", ""); }
static void bi_nop(Cmd *c, int ph, V in) { (void)c, (void)ph, (void)in; }

static void bi_out_null(Cmd *c, int ph, V in) { (void)c, (void)ph, (void)in; }

static void bi_out_host(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) g_host->put(g_host, in);
    else if (ph == PH_END) {
        if (!c->got_input) {
            V *io = barg_pos(c, "InputObject", 0);
            if (io) emit_to(g_host, *io);
        }
        if (ieq(c->bi->name, "Out-Host")) host_flush();
    }
}

static void collect_input(Cmd *c, int ph, V in, const char *param, int pos) {
    if (!c->input) c->input = arr_new(8);
    if (ph == PH_PROCESS) arr_push(c->input, in);
    else if (ph == PH_END && !c->got_input && param) {
        V *v = barg_pos(c, param, pos);
        if (v) {
            Arr *it = items_of(*v);
            for (int i = 0; i < it->n; i++) arr_push(c->input, it->v[i]);
        }
    }
}

static void bi_out_string(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", 0);
    if (ph != PH_END) return;
    Str *t = format_to_text(c->input, (int)bint(c, "Width", -1, 120));
    if (bsw(c, "Stream")) {
        int st = 0;
        for (int i = 0; i <= t->len; i++) {
            if (i == t->len || t->s[i] == '\n') {
                if (i > st || i < t->len) emit(vstrn(t->s + st, i - st));
                st = i + 1;
            }
        }
        return;
    }
    if (bsw(c, "NoNewline")) {
        SB b = {0};
        for (int i = 0; i < t->len; i++)
            if (t->s[i] != '\n') sb_putc(&b, t->s[i]);
        emit(vstr_sb(&b));
        return;
    }
    emit((V){.t = V_STR, .s = t});
}

static void bi_out_file(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END) return;
    const char *path = bstr(c, "FilePath", 0, 0);
    if (!path) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: FilePath.");
    bool append = bsw(c, "Append");
    if (bsw(c, "NoClobber") && path_exists(full_path(path)) && !append) {
        write_error("System.IO.IOException", "NoClobber", vstr(path), "The file '%s' already exists.", full_path(path));
        return;
    }
    if (bsw(c, "NoNewline")) {
        SB b = {0};
        for (int i = 0; i < c->input->n; i++) {
            Str *s = to_str(c->input->v[i]);
            sb_putn(&b, s->s, s->len);
        }
        write_all(full_path(path), b.s ? b.s : "", b.len, append);
        return;
    }
    write_text_file(full_path(path), c->input, append);
}

// --- locations ---

static void bi_get_location(Cmd *c, int ph, V in) {
    if (ph == PH_END) emit(pwd_value());
}

static bool change_dir(const char *p) {
    char *full = full_path(p);
    if (chdir(full) != 0) {
        if (!path_exists(full)) path_not_found(p, "PathNotFound,Microsoft.PowerShell.Commands.SetLocationCommand");
        else write_error("System.IO.IOException", "SetLocation", vstr(p), "%s: %s", full, strerror(errno));
        return false;
    }
    return true;
}

static void bi_set_location(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->sv[0] = in;
        return;
    }
    if (ph != PH_END) return;
    V *pv = c->got_input ? &c->sv[0] : barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    const char *p;
    if (!pv || is_nullish(*pv)) {
        p = getenv("HOME");
        if (!p) p = "/";
    } else if (pv->t == V_OBJ) {
        V f = get_member(*pv, vstr("FullName"), false);
        if (is_nullish(f)) f = get_member(*pv, vstr("Path"), false);
        p = cstr(f);
    } else {
        p = cstr(*pv);
    }
    char *before = xstrdup(cwd());
    if (!strcmp(p, "-")) {
        if (!g_loc_prev) return;
        p = g_loc_prev;
    } else if (has_wildcard(p) && !barg(c, "LiteralPath")) {
        Arr *e = expand_path(p, false);
        if (e->n) p = cstr(e->v[0]);
    }
    if (change_dir(p)) {
        g_loc_prev = before;
        setenv("PWD", cwd(), 1);
        if (bsw(c, "PassThru")) emit(pwd_value());
    }
}

static void bi_push_location(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    if (!g_loc_stack) g_loc_stack = arr_new(4);
    char *before = xstrdup(cwd());
    const char *p = bstr(c, "Path", 0, 0);
    if (p && !change_dir(p)) return;
    arr_push(g_loc_stack, vstr(before));
    setenv("PWD", cwd(), 1);
}

static void bi_pop_location(Cmd *c, int ph, V in) {
    if (ph != PH_END || !g_loc_stack || !g_loc_stack->n) return;
    V p = g_loc_stack->v[--g_loc_stack->n];
    if (change_dir(cstr(p))) setenv("PWD", cwd(), 1);
    if (bsw(c, "PassThru")) emit(pwd_value());
}

static V path_info(const char *p) {
    Obj *o = obj_new("System.Management.Automation.PathInfo");
    obj_set(o, "Path", vstr(p));
    obj_set(o, "Drive", vstr("/"));
    obj_set(o, "Provider", vstr("Microsoft.PowerShell.Core\\FileSystem"));
    obj_set(o, "ProviderPath", vstr(p));
    o->tostr = str_c(p);
    return vobj(o);
}

static char *relative_to_cwd(const char *full) {
    const char *here = cwd();
    int n = strlen(here);
    if (!strcmp(here, "/")) return xstrdup(cstr(vstrf(".%s", full)));
    if (!strncmp(full, here, n) && full[n] == '/') return xstrdup(cstr(vstrf(".%s", full + n)));
    if (!strcmp(full, here)) return xstrdup(".");
    return xstrdup(full);
}

static void bi_resolve_path(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->sv[0] = in;
        c->n1 = 1;
        return;
    }
    if (ph != PH_END) return;
    if (c->n1) {
        Cmd tmp = *c;
        add_named(&tmp, "Path", c->sv[0]);
        c = &tmp;
    }
    Arr *ps = cmd_paths(c, 0, 0, "PathNotFound,Microsoft.PowerShell.Commands.ResolvePathCommand");
    for (int i = 0; i < ps->n; i++) {
        const char *p = cstr(ps->v[i]);
        if (bsw(c, "Relative")) emit(vstr(relative_to_cwd(p)));
        else emit(path_info(p));
    }
}

static void bi_convert_path(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    Arr *ps = cmd_paths(c, 0, 0, "PathNotFound,Microsoft.PowerShell.Commands.ConvertPathCommand");
    for (int i = 0; i < ps->n; i++) emit(ps->v[i]);
}

static void bi_join_path(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->input) c->input = arr_new(2);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    Arr *bases = c->input ? c->input : items_of(barg_pos(c, "Path", 0) ? *barg_pos(c, "Path", 0) : vnull);
    int first_child = c->input ? 0 : 1;
    V *child = barg(c, "ChildPath");
    Arr *parts = arr_new(4);
    if (child) arr_push(parts, *child);
    else if (first_child < c->npos) arr_push(parts, c->pos[first_child++]);
    V *add = barg(c, "AdditionalChildPath");
    if (add) {
        Arr *a = items_of(*add);
        for (int i = 0; i < a->n; i++) arr_push(parts, a->v[i]);
    }
    for (int i = first_child; i < c->npos; i++) arr_push(parts, c->pos[i]);
    for (int i = 0; i < bases->n; i++) {
        char *p = xstrdup(cstr(bases->v[i]));
        for (int k = 0; k < parts->n; k++) {
            char *cp = xstrdup(cstr(parts->v[k]));
            for (char *q = cp; *q; q++)
                if (*q == '\\') *q = '/';
            p = *p ? path_join(p, cp) : cp;
        }
        if (bsw(c, "Resolve")) {
            Arr *e = expand_path(p, false);
            if (!e->n) path_not_found(p, "PathNotFound,Microsoft.PowerShell.Commands.JoinPathCommand");
            for (int k = 0; k < e->n; k++) emit(e->v[k]);
        } else {
            emit(vstr(p));
        }
    }
}

static void bi_split_path(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->input) c->input = arr_new(2);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    Arr *ps = c->input ? c->input : items_of(barg_pos(c, "Path", 0) ? *barg_pos(c, "Path", 0) : vnull);
    for (int i = 0; i < ps->n; i++) {
        V pv = ps->v[i];
        if (pv.t == V_OBJ) pv = get_member(pv, vstr("FullName"), false);
        const char *p = cstr(pv);
        if (bsw(c, "Resolve")) {
            Arr *e = expand_path(p, false);
            if (e->n) p = cstr(e->v[0]);
        }
        int len = strlen(p);
        while (len > 1 && p[len - 1] == '/') len--;
        const char *sl = 0;
        for (int k = len - 1; k >= 0; k--)
            if (p[k] == '/' || p[k] == '\\') {
                sl = p + k;
                break;
            }
        const char *leaf = sl ? sl + 1 : p;
        int leaflen = (p + len) - leaf;
        if (bsw(c, "IsAbsolute")) emit(vbool(p[0] == '/' || p[0] == '~'));
        else if (bsw(c, "Leaf")) emit(vstrn(leaf, leaflen));
        else if (bsw(c, "LeafBase") || bsw(c, "Extension")) {
            const char *dot = 0;
            for (int k = leaflen - 1; k > 0; k--)
                if (leaf[k] == '.') {
                    dot = leaf + k;
                    break;
                }
            if (bsw(c, "Extension")) emit(dot ? vstrn(dot, leaf + leaflen - dot) : vstr(""));
            else emit(vstrn(leaf, dot ? dot - leaf : leaflen));
        } else if (bsw(c, "Qualifier")) {
            emit(vstr(p[0] == '/' ? "/" : ""));
        } else if (bsw(c, "NoQualifier")) {
            emit(vstr(p));
        } else {
            if (!sl) emit(vstr(""));
            else if (sl == p) emit(vstr(len > 1 ? "/" : ""));
            else emit(vstrn(p, sl - p));
        }
    }
}

// --- items ---

static void gci_dir(Cmd *c, const char *dir, const char *rel, int depth, int max_depth) {
    int n;
    bool force = bsw(c, "Force") || bsw(c, "Hidden");
    char **names = dir_names(dir, force, &n);
    if (!names) {
        write_error("System.UnauthorizedAccessException", "DirUnauthorizedAccessError", vstr(dir),
                    "Access to the path '%s' is denied.", dir);
        return;
    }
    const char *filter = bstr(c, "Filter", 1, 0);
    Arr *inc = barg(c, "Include") ? items_of(*barg(c, "Include")) : 0;
    Arr *exc = barg(c, "Exclude") ? items_of(*barg(c, "Exclude")) : 0;
    bool only_files = bsw(c, "File"), only_dirs = bsw(c, "Directory"), names_only = bsw(c, "Name");
    // directories first, then files
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            char *full = path_join(dir, names[i]);
            bool d = is_dir(full);
            if (d != (pass == 0)) continue;
            if (filter && !wild_match(filter, names[i], false)) continue;
            bool keep = true;
            if (inc) {
                keep = false;
                for (int k = 0; k < inc->n; k++)
                    if (wild_match(cstr(inc->v[k]), names[i], false)) keep = true;
            }
            if (exc)
                for (int k = 0; k < exc->n; k++)
                    if (wild_match(cstr(exc->v[k]), names[i], false)) keep = false;
            if (!keep || (only_files && d) || (only_dirs && !d)) continue;
            if (names_only) {
                emit(vstr(*rel ? path_join(rel, names[i]) : names[i]));
            } else {
                bool ok;
                V item = file_item(full, &ok);
                if (ok) emit(item);
            }
            check_interrupt();
            if (g_ctl) return;
        }
    }
    if (max_depth == 0 || (max_depth > 0 && depth >= max_depth)) return;
    for (int i = 0; i < n; i++) {
        char *full = path_join(dir, names[i]);
        struct stat st;
        if (lstat(full, &st) != 0 || !S_ISDIR(st.st_mode)) continue; // do not follow links
        gci_dir(c, full, *rel ? path_join(rel, names[i]) : names[i], depth + 1, max_depth);
    }
}

static void bi_get_childitem(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->input) c->input = arr_new(2);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *pv = barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    Arr *specs = c->input ? c->input : pv ? items_of(*pv) : items_of(vstr("."));
    int max_depth = 0;
    if (bsw(c, "Recurse")) max_depth = -1;
    V *dep = barg(c, "Depth");
    if (dep) max_depth = (int)to_int(*dep);
    for (int i = 0; i < specs->n; i++) {
        V s = specs->v[i];
        if (s.t == V_OBJ) s = get_member(s, vstr("FullName"), false);
        const char *spec = cstr(s);
        const char *rest;
        int prov = provider_of(spec, &rest);
        if (prov) {
            Arr *items = provider_items(prov, rest);
            if (!items->n && *rest && !has_wildcard(rest)) path_not_found(spec, "PathNotFound");
            for (int k = 0; k < items->n; k++) emit(items->v[k]);
            continue;
        }
        Arr *e = expand_path(spec, barg(c, "LiteralPath") != 0);
        if (!e->n) {
            path_not_found(spec, "PathNotFound,Microsoft.PowerShell.Commands.GetChildItemCommand");
            continue;
        }
        bool wild = has_wildcard(spec);
        for (int k = 0; k < e->n; k++) {
            const char *p = cstr(e->v[k]);
            if (is_dir(p) && !wild) {
                gci_dir(c, p, "", 0, max_depth);
            } else if (is_dir(p) && wild && max_depth == 0) {
                bool ok;
                if (bsw(c, "File")) continue;
                if (bsw(c, "Name")) emit(vstr(strrchr(p, '/') + 1));
                else emit(file_item(p, &ok));
            } else if (is_dir(p)) {
                gci_dir(c, p, "", 0, max_depth);
            } else {
                if (bsw(c, "Directory")) continue;
                bool ok;
                if (bsw(c, "Name")) emit(vstr(strrchr(p, '/') ? strrchr(p, '/') + 1 : p));
                else emit(file_item(p, &ok));
            }
        }
    }
}

static void bi_get_item(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->input = c->input ? c->input : arr_new(2);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *pv = barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    Arr *specs = c->input ? c->input : pv ? items_of(*pv) : arr_new(0);
    for (int i = 0; i < specs->n; i++) {
        const char *spec = cstr(specs->v[i]);
        const char *rest;
        int prov = provider_of(spec, &rest);
        if (prov) {
            Arr *items = provider_items(prov, rest);
            if (!items->n) path_not_found(spec, "PathNotFound,Microsoft.PowerShell.Commands.GetItemCommand");
            for (int k = 0; k < items->n; k++) emit(items->v[k]);
            continue;
        }
        Arr *e = expand_path(spec, barg(c, "LiteralPath") != 0);
        if (!e->n) path_not_found(spec, "PathNotFound,Microsoft.PowerShell.Commands.GetItemCommand");
        for (int k = 0; k < e->n; k++) {
            bool ok;
            emit(file_item(cstr(e->v[k]), &ok));
        }
    }
}

static void bi_test_path(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->input = c->input ? c->input : arr_new(2);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *pv = barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    Arr *specs = c->input ? c->input : pv ? items_of(*pv) : arr_new(0);
    const char *type = bstr(c, "PathType", -1, "Any");
    for (int i = 0; i < specs->n; i++) {
        V s = specs->v[i];
        if (is_nullish(s) || (s.t == V_STR && !s.s->len)) {
            throw_msg("System.Management.Automation.ParameterBindingException",
                      "Cannot bind argument to parameter 'Path' because it is an empty string.");
        }
        const char *spec = cstr(s);
        if (bsw(c, "IsValid")) {
            emit(vbool(!memchr(spec, 0, strlen(spec))));
            continue;
        }
        const char *rest;
        int prov = provider_of(spec, &rest);
        if (prov) {
            emit(vbool(provider_items(prov, rest)->n > 0));
            continue;
        }
        Arr *e = expand_path(spec, barg(c, "LiteralPath") != 0);
        bool found = false;
        for (int k = 0; k < e->n; k++) {
            bool d = is_dir(cstr(e->v[k]));
            if (ieq(type, "Any") || (ieq(type, "Container") && d) || (ieq(type, "Leaf") && !d)) found = true;
        }
        emit(vbool(found));
    }
}

static void bi_new_item(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->sv[0] = in;
        c->n1 = 1;
        return;
    }
    if (ph != PH_END) return;
    V *pv = barg_pos(c, "Path", 0);
    Arr *paths = pv ? items_of(*pv) : items_of(vstr("."));
    const char *name = bstr(c, "Name", -1, 0);
    const char *type = bstr(c, "ItemType", -1, "File");
    V *val = barg(c, "Value");
    if (!val && c->n1) val = &c->sv[0];
    bool force = bsw(c, "Force");
    for (int i = 0; i < paths->n; i++) {
        const char *spec = cstr(paths->v[i]);
        const char *rest;
        int prov = provider_of(spec, &rest);
        if (prov == 1) {
            setenv(name ? name : rest, val ? cstr(*val) : "", 1);
            emit(dict_entry(name ? name : rest, val ? *val : vstr("")));
            continue;
        }
        if (prov == 2) {
            set_var(name ? name : rest, val ? *val : vnull);
            continue;
        }
        char *p = name ? path_join(full_path(spec), name) : full_path(spec);
        bool dir = ieq(type, "Directory") || ieq(type, "Container");
        if (!dir && !ieq(type, "File")) {
            write_error("System.NotSupportedException", "NotSupported", vstr(p), "The item type '%s' is not supported.", type);
            continue;
        }
        if (path_exists(p) && !(force && dir) && !(force && !dir && !is_dir(p))) {
            write_error("System.IO.IOException", dir ? "DirectoryExist,Microsoft.PowerShell.Commands.NewItemCommand"
                                                     : "NewItemIOError,Microsoft.PowerShell.Commands.NewItemCommand",
                        vstr(p), dir ? "An item with the specified name %s already exists." : "The file '%s' already exists.", p);
            continue;
        }
        if (force) {
            char parent[PATH_MAX];
            snprintf(parent, sizeof parent, "%s", p);
            char *sl = strrchr(parent, '/');
            if (sl && sl != parent) *sl = 0, mkdir_p(parent);
        }
        bool ok;
        if (dir) ok = force ? mkdir_p(p) : mkdir(p, 0755) == 0;
        else {
            Str *t = val ? to_str(*val) : str_c("");
            ok = write_all(p, t->s, t->len, false);
        }
        if (!ok) {
            write_error("System.IO.IOException", "NewItemIOError", vstr(p), "Could not create '%s': %s", p, strerror(errno));
            continue;
        }
        emit(file_item(p, &ok));
    }
}

static void bi_remove_item(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->input = c->input ? c->input : arr_new(4);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *pv = barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    Arr *specs = c->input ? c->input : pv ? items_of(*pv) : arr_new(0);
    bool recurse = bsw(c, "Recurse"), force = bsw(c, "Force");
    for (int i = 0; i < specs->n; i++) {
        V s = specs->v[i];
        if (s.t == V_OBJ) s = get_member(s, vstr("FullName"), false);
        const char *spec = cstr(s);
        const char *rest;
        int prov = provider_of(spec, &rest);
        if (prov) {
            if (!provider_remove(prov, rest)) path_not_found(spec, "PathNotFound,Microsoft.PowerShell.Commands.RemoveItemCommand");
            continue;
        }
        Arr *e = expand_path(spec, barg(c, "LiteralPath") != 0);
        if (!e->n) path_not_found(spec, "PathNotFound,Microsoft.PowerShell.Commands.RemoveItemCommand");
        for (int k = 0; k < e->n; k++) {
            const char *p = cstr(e->v[k]);
            struct stat st;
            if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
                int n;
                dir_names(p, true, &n);
                if (n && !recurse) {
                    write_error("System.IO.IOException", "DirectoryNotEmpty,Microsoft.PowerShell.Commands.RemoveItemCommand", vstr(p),
                                "The item at %s has children and the Recurse parameter was not specified.", p);
                    continue;
                }
                if (!rm_tree(p))
                    write_error("System.IO.IOException", "RemoveItemIOError", vstr(p), "Cannot remove '%s': %s", p, strerror(errno));
            } else {
                if (!force && lstat(p, &st) == 0 && !(st.st_mode & 0200)) {
                    write_error("System.IO.IOException", "RemoveFileSystemItemUnAuthorizedAccess", vstr(p),
                                "Cannot remove item %s: You do not have sufficient access rights to perform this operation.", p);
                    continue;
                }
                if (unlink(p) != 0)
                    write_error("System.IO.IOException", "RemoveItemIOError", vstr(p), "Cannot remove '%s': %s", p, strerror(errno));
            }
        }
    }
}

static const char *base_name(const char *p) {
    const char *s = strrchr(p, '/');
    return s && s[1] ? s + 1 : p;
}

static void copy_or_move(Cmd *c, int ph, V in, bool move) {
    if (ph == PH_PROCESS) {
        c->input = c->input ? c->input : arr_new(4);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    const char *dest_s = c->input ? bstr(c, "Destination", 0, 0) : bstr(c, "Destination", 1, 0);
    if (!dest_s) dest_s = ".";
    V *pv = c->input ? 0 : barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    Arr *specs = c->input ? c->input : pv ? items_of(*pv) : arr_new(0);
    char *dest = full_path(dest_s);
    for (int i = 0; i < specs->n; i++) {
        V s = specs->v[i];
        if (s.t == V_OBJ) s = get_member(s, vstr("FullName"), false);
        Arr *e = expand_path(cstr(s), barg(c, "LiteralPath") != 0);
        if (!e->n) path_not_found(cstr(s), move ? "PathNotFound,Microsoft.PowerShell.Commands.MoveItemCommand"
                                                : "PathNotFound,Microsoft.PowerShell.Commands.CopyItemCommand");
        for (int k = 0; k < e->n; k++) {
            const char *src = cstr(e->v[k]);
            char *to = is_dir(dest) ? path_join(dest, base_name(src)) : dest;
            if (!strcmp(src, to)) continue;
            bool ok;
            if (move) {
                if (path_exists(to) && !bsw(c, "Force")) {
                    write_error("System.IO.IOException", "MoveItemIOError", vstr(src), "Cannot create a file when that file already exists.");
                    continue;
                }
                ok = rename(src, to) == 0;
                if (!ok && errno == EXDEV) ok = (is_dir(src) ? copy_tree(src, to) : copy_file(src, to)) && rm_tree(src);
            } else if (is_dir(src)) {
                if (bsw(c, "Recurse")) ok = copy_tree(src, to);
                else ok = mkdir(to, 0755) == 0 || errno == EEXIST;
            } else {
                ok = copy_file(src, to);
            }
            if (!ok) {
                write_error("System.IO.IOException", move ? "MoveItemIOError" : "CopyItemIOError", vstr(src),
                            "Cannot %s '%s' to '%s': %s", move ? "move" : "copy", src, to, strerror(errno));
                continue;
            }
            if (bsw(c, "PassThru")) emit(file_item(to, &ok));
        }
    }
}
static void bi_copy_item(Cmd *c, int ph, V in) { copy_or_move(c, ph, in, false); }
static void bi_move_item(Cmd *c, int ph, V in) { copy_or_move(c, ph, in, true); }

static void bi_rename_item(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->sv[0] = in;
        c->n1 = 1;
        return;
    }
    if (ph != PH_END) return;
    V src = c->n1 ? c->sv[0] : barg_pos(c, "Path", 0) ? *barg_pos(c, "Path", 0) : vnull;
    if (src.t == V_OBJ) src = get_member(src, vstr("FullName"), false);
    const char *nn = c->n1 ? bstr(c, "NewName", 0, 0) : bstr(c, "NewName", 1, 0);
    if (!nn) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: NewName.");
    char *from = full_path(cstr(src));
    if (!path_exists(from)) {
        path_not_found(cstr(src), "PathNotFound,Microsoft.PowerShell.Commands.RenameItemCommand");
        return;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", from);
    char *sl = strrchr(dir, '/');
    if (sl == dir) dir[1] = 0;
    else if (sl) *sl = 0;
    char *to = strchr(nn, '/') ? full_path(nn) : path_join(dir, nn);
    if (path_exists(to)) {
        write_error("System.IO.IOException", "RenameItemIOError", vstr(from), "Cannot create a file when that file already exists.");
        return;
    }
    if (rename(from, to) != 0) {
        write_error("System.IO.IOException", "RenameItemIOError", vstr(from), "Cannot rename '%s': %s", from, strerror(errno));
        return;
    }
    bool ok;
    if (bsw(c, "PassThru")) emit(file_item(to, &ok));
}

static void bi_get_content(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->input = c->input ? c->input : arr_new(4);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *pv = barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    Arr *specs = c->input ? c->input : pv ? items_of(*pv) : arr_new(0);
    int64_t head = bint(c, "TotalCount", -1, -1), tail = bint(c, "Tail", -1, -1);
    for (int i = 0; i < specs->n; i++) {
        V s = specs->v[i];
        if (s.t == V_OBJ) s = get_member(s, vstr("FullName"), false);
        const char *spec = cstr(s);
        const char *rest;
        int prov = provider_of(spec, &rest);
        if (prov) {
            Arr *items = provider_items(prov, rest);
            if (!items->n) path_not_found(spec, "PathNotFound,Microsoft.PowerShell.Commands.GetContentCommand");
            for (int k = 0; k < items->n; k++) emit(get_member(items->v[k], vstr("Value"), false));
            continue;
        }
        Arr *e = expand_path(spec, barg(c, "LiteralPath") != 0);
        if (!e->n) path_not_found(spec, "PathNotFound,Microsoft.PowerShell.Commands.GetContentCommand");
        for (int k = 0; k < e->n; k++) {
            const char *p = cstr(e->v[k]);
            if (is_dir(p)) {
                write_error("System.UnauthorizedAccessException", "GetContentReaderUnauthorizedAccessError,Microsoft.PowerShell.Commands.GetContentCommand",
                            vstr(p), "Access to the path '%s' is denied.", p);
                continue;
            }
            if (bsw(c, "Raw")) {
                int len;
                char *t = read_file(p, &len);
                if (t) emit(vstrn(t, len));
                continue;
            }
            bool ok;
            V lines = read_file_lines(p, &ok);
            if (!ok) {
                write_error("System.IO.IOException", "GetContentReaderIOError", vstr(p), "%s: %s", p, strerror(errno));
                continue;
            }
            Arr *l = items_of(lines);
            int st = 0, en = l->n;
            if (head >= 0 && head < en) en = (int)head;
            if (tail >= 0 && tail < en - st) st = en - (int)tail;
            for (int q = st; q < en; q++) {
                g_out->put(g_out, l->v[q]);
                if (c->stopped || g_ctl) return;
            }
        }
    }
}

static void set_content(Cmd *c, int ph, V in, bool append) {
    if (ph == PH_PROCESS) {
        c->input = c->input ? c->input : arr_new(8);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    Arr *vals = c->input;
    if (!vals) {
        V *v = barg_pos(c, "Value", 1);
        vals = v ? items_of(*v) : arr_new(0);
    }
    V *pv = barg_pos(c, "Path", 0);
    if (!pv) pv = barg(c, "LiteralPath");
    Arr *specs = pv ? items_of(*pv) : arr_new(0);
    SB b = {0};
    bool nonl = bsw(c, "NoNewline");
    for (int i = 0; i < vals->n; i++) {
        Str *s = to_str(vals->v[i]);
        sb_putn(&b, s->s, s->len);
        if (!nonl) sb_putc(&b, '\n');
    }
    for (int i = 0; i < specs->n; i++) {
        const char *spec = cstr(specs->v[i]);
        const char *rest;
        int prov = provider_of(spec, &rest);
        if (prov == 1) {
            const char *old = getenv(rest);
            SB e = {0};
            if (append && old) sb_puts(&e, old);
            for (int k = 0; k < vals->n; k++) sb_puts(&e, cstr(vals->v[k]));
            setenv(rest, e.s ? e.s : "", 1);
            continue;
        }
        Arr *e = has_wildcard(spec) ? expand_path(spec, false) : items_of(vstr(full_path(spec)));
        if (!e->n) path_not_found(spec, "PathNotFound");
        for (int k = 0; k < e->n; k++) {
            const char *p = cstr(e->v[k]);
            int add_nl = 0;
            if (append && !nonl) {
                // Add-Content starts a new line if the file does not end with one
                int len;
                char *t = read_file(p, &len);
                if (t && len && t[len - 1] != '\n') add_nl = 1;
            }
            if (add_nl) write_all(p, "\n", 1, true);
            if (!write_all(p, b.s ? b.s : "", b.len, append))
                write_error("System.IO.IOException", "SetContentWriterIOError", vstr(p), "Could not write '%s': %s", p, strerror(errno));
            if (bsw(c, "PassThru"))
                for (int q = 0; q < vals->n; q++) emit(vals->v[q]);
        }
    }
}
static void bi_set_content(Cmd *c, int ph, V in) { set_content(c, ph, in, false); }
static void bi_add_content(Cmd *c, int ph, V in) { set_content(c, ph, in, true); }

static void bi_clear_content(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    Arr *ps = cmd_paths(c, 0, 0, "PathNotFound,Microsoft.PowerShell.Commands.ClearContentCommand");
    for (int i = 0; i < ps->n; i++) write_all(cstr(ps->v[i]), "", 0, false);
}

static void bi_set_item(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->sv[0] = in;
        c->n1 = 1;
        return;
    }
    if (ph != PH_END) return;
    const char *spec = bstr(c, "Path", 0, "");
    V val = c->n1 ? c->sv[0] : barg_pos(c, "Value", 1) ? *barg_pos(c, "Value", 1) : vnull;
    const char *rest;
    int prov = provider_of(spec, &rest);
    if (prov == 1) setenv(rest, cstr(val), 1);
    else if (prov == 2) set_var(rest, val);
    else if (prov == 3 && val.t == V_SB) define_function(str_c(rest), val.sb);
    else if (prov == 4) hash_sets(g_aliases, rest, vstr(cstr(val)));
    else write_error("System.NotSupportedException", "NotSupported", vstr(spec), "Set-Item is not supported on '%s'.", spec);
}

// --- pipeline cmdlets ---

// Runs a script block in the current scope with $_ set; returns its output items.
static Arr *sb_items(Block *b, V under) {
    V save = vnull;
    bool had = hash_gets(g_scope->vars, "_", &save);
    hash_sets(g_scope->vars, "_", under);
    const char *save_cmd = g_cmd_name;
    g_cmd_name = 0;
    Arr *r;
    if (b->has_params && b->nparams) {
        r = invoke_block_args(b, &under, 1, 0, 0);
    } else {
        r = capture_block(b->process ? b->process : b->end);
        if (g_ctl == CTL_RETURN) g_ctl = CTL_NONE;
    }
    g_cmd_name = save_cmd;
    if (had) hash_sets(g_scope->vars, "_", save);
    else hash_remove(g_scope->vars, vstr("_"));
    return r;
}

static void emit_items(Arr *a) {
    for (int i = 0; i < a->n && !g_ctl; i++) g_out->put(g_out, a->v[i]);
}

static bool has_property(V v, const char *name) {
    if (v.t == V_HASH) return hash_gets(v.h, name, 0) || hash_find(v.h, vstr(name)) >= 0;
    if (v.t == V_OBJ) {
        if (hash_find(v.o->props, vstr(name)) >= 0) return true;
        V m;
        return v.o->methods && hash_gets(v.o->methods, name, &m) && m.t == V_OBJ;
    }
    return !is_nullish(get_member(v, vstr(name), false));
}

static const char *where_ops[] = {"EQ", "NE", "GT", "GE", "LT", "LE", "Like", "NotLike", "Match", "NotMatch",
                                  "Contains", "NotContains", "In", "NotIn", 0};
static const int where_codes[] = {OP_EQ, OP_NE, OP_GT, OP_GE, OP_LT, OP_LE, OP_LIKE, OP_NOTLIKE, OP_MATCH,
                                  OP_NOTMATCH, OP_CONTAINS, OP_NOTCONTAINS, OP_IN, OP_NOTIN};

static void bi_where_object(Cmd *c, int ph, V in) {
    if (ph == PH_END && !c->got_input) {
        V *io = barg(c, "InputObject");
        if (io) {
            c->got_input = true;
            bi_where_object(c, PH_PROCESS, *io);
        }
        return;
    }
    if (ph != PH_PROCESS) return;
    V *fs = barg(c, "FilterScript");
    if (!fs && c->npos && c->pos[0].t == V_SB) fs = &c->pos[0];
    if (fs) {
        if (fs->t != V_SB) bind_error(c, "Cannot bind parameter 'FilterScript'. Cannot convert the value to type ScriptBlock.");
        Arr *r = sb_items(fs->sb, in);
        if (g_ctl) return;
        if (to_bool(collapse(r))) emit_to(g_out, in.t == V_ARR ? (V){.t = V_ARR, .a = items_of(in)} : in), (void)0;
        return;
    }
    const char *prop = bstr(c, "Property", 0, 0);
    if (!prop) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: FilterScript.");
    V pv = get_member(in, vstr(prop), false);
    V *val = barg_pos(c, "Value", 1);
    int op = -1;
    bool cs = false;
    for (int i = 0; where_ops[i] && op < 0; i++) {
        if (bsw(c, where_ops[i])) op = where_codes[i];
        else if (bsw(c, cstr(vstrf("C%s", where_ops[i])))) op = where_codes[i], cs = true;
    }
    bool keep;
    if (bsw(c, "Is") || bsw(c, "IsNot")) {
        keep = is_type_match(pv, val ? *val : vnull);
        if (bsw(c, "IsNot")) keep = !keep;
    } else if (bsw(c, "Not")) {
        keep = !to_bool(pv);
    } else if (op < 0) {
        keep = val ? ps_eq(pv, *val, false) : to_bool(pv);
    } else {
        keep = to_bool(binop(1000 + (op | (cs ? OPF_CS : 0)), pv, val ? *val : vnull, 0));
    }
    if (keep) g_out->put(g_out, in);
}

static void foreach_member(Cmd *c, V in, const char *name, int argstart) {
    if (is_nullish(in)) return;
    Arr *args = pos_from(c, argstart);
    V *al = barg(c, "ArgumentList");
    if (al) args = items_of(*al);
    if (!args->n && has_property(in, name)) {
        emit(get_member(in, vstr(name), false));
        return;
    }
    V r = call_method(in, str_c(name), args->v, args->n, false);
    emit(r);
}

static void bi_foreach_object(Cmd *c, int ph, V in) {
    V *begin = barg(c, "Begin"), *process = barg(c, "Process"), *end = barg(c, "End");
    V *member = barg(c, "MemberName");
    Arr *sbs = arr_new(3);
    if (!member && c->npos && c->pos[0].t != V_SB && !process) member = &c->pos[0];
    if (!member)
        for (int i = 0; i < c->npos; i++) arr_push(sbs, c->pos[i]);
    if (process) {
        Arr *p = items_of(*process);
        for (int i = 0; i < p->n; i++) arr_push(sbs, p->v[i]);
    }
    // three positional blocks are -Begin -Process -End
    if (!begin && !end && sbs->n == 3 && !process) {
        begin = &sbs->v[0];
        end = &sbs->v[2];
        sbs->v[0] = sbs->v[1];
        sbs->n = 1;
    } else if (!begin && sbs->n == 2 && !process && !end) {
        begin = &sbs->v[0];
        sbs->v[0] = sbs->v[1];
        sbs->n = 1;
    }
    if (ph == PH_BEGIN) {
        if (begin && begin->t == V_SB) emit_items(sb_items(begin->sb, vnull));
        return;
    }
    if (ph == PH_END && !c->got_input) {
        V *io = barg(c, "InputObject");
        if (io) {
            c->got_input = true;
            bi_foreach_object(c, PH_PROCESS, *io);
        }
    }
    if (ph == PH_END) {
        if (end && end->t == V_SB) emit_items(sb_items(end->sb, vnull));
        return;
    }
    if (member) {
        foreach_member(c, in, cstr(*member), 1);
        return;
    }
    for (int i = 0; i < sbs->n && !g_ctl; i++) {
        if (sbs->v[i].t != V_SB) continue;
        Arr *r = sb_items(sbs->v[i].sb, in);
        if (g_ctl == CTL_CONTINUE && !g_ctl_label) {
            g_ctl = CTL_NONE; // continue in ForEach-Object skips to the next item
            return;
        }
        emit_items(r);
    }
}

// The value and name of one -Property entry (a name, a script block, or @{Name=; Expression=}).
static Str *prop_label(V p) {
    if (p.t == V_HASH) {
        V n;
        if (hash_gets(p.h, "Name", &n) || hash_gets(p.h, "n", &n) || hash_gets(p.h, "Label", &n) || hash_gets(p.h, "l", &n))
            return to_str(n);
        V e;
        if (hash_gets(p.h, "Expression", &e) || hash_gets(p.h, "e", &e)) return prop_label(e);
        return str_c("");
    }
    if (p.t == V_SB) {
        Str *t = p.sb->text ? p.sb->text : str_c("");
        int st = 0, en = t->len;
        while (st < en && isspace((unsigned char)t->s[st])) st++;
        while (en > st && isspace((unsigned char)t->s[en - 1])) en--;
        return str_new(t->s + st, en - st);
    }
    return to_str(p);
}
static V prop_value(V p, V item) {
    if (p.t == V_HASH) {
        V e;
        if (hash_gets(p.h, "Expression", &e) || hash_gets(p.h, "e", &e)) return prop_value(e, item);
        return vnull;
    }
    if (p.t == V_SB) return call_block_value(p.sb, 0, 0, &item);
    return get_member(item, p, false);
}

// All property names of a value (for "*").
static Arr *all_prop_names(V v) {
    Arr *a = arr_new(8);
    if (v.t == V_HASH) {
        for (int i = 0; i < v.h->n; i++) arr_push(a, v.h->k[i]);
    } else if (v.t == V_OBJ) {
        Str **names;
        V *vals;
        int n;
        obj_props(v, &names, &vals, &n);
        for (int i = 0; i < n; i++) arr_push(a, (V){.t = V_STR, .s = names[i]});
    } else if (v.t == V_STR) {
        arr_push(a, vstr("Length"));
    }
    return a;
}

static V select_props(Cmd *c, V item, Arr *props) {
    Obj *o = obj_new(0);
    Arr *excl = barg(c, "ExcludeProperty") ? items_of(*barg(c, "ExcludeProperty")) : 0;
    for (int i = 0; i < props->n; i++) {
        V p = props->v[i];
        if (p.t == V_STR && has_wildcard(p.s->s)) {
            Arr *names = all_prop_names(item);
            for (int k = 0; k < names->n; k++) {
                const char *nm = cstr(names->v[k]);
                if (!wild_match(p.s->s, nm, false)) continue;
                bool skip = false;
                for (int x = 0; excl && x < excl->n; x++)
                    if (wild_match(cstr(excl->v[x]), nm, false)) skip = true;
                if (!skip) obj_set(o, nm, get_member(item, names->v[k], false));
            }
            continue;
        }
        Str *label = prop_label(p);
        hash_set(o->props, (V){.t = V_STR, .s = label}, prop_value(p, item));
    }
    return vobj(o);
}

static bool seen_before(Arr *seen, V v) {
    for (int i = 0; i < seen->n; i++) {
        V a = seen->v[i];
        if (a.t == V_OBJ && v.t == V_OBJ && is_pscustom(a.o) && is_pscustom(v.o)) {
            if (a.o->props->n != v.o->props->n) continue;
            bool same = true;
            for (int k = 0; k < a.o->props->n && same; k++)
                same = ps_eq(a.o->props->v[k], v.o->props->v[k], true);
            if (same) return true;
            continue;
        }
        if (ps_eq(a, v, true) && a.t == v.t) return true;
        if (a.t == V_STR && v.t == V_STR && !strcmp(a.s->s, v.s->s)) return true;
    }
    return false;
}

static void select_emit(Cmd *c, V item) {
    V *pp = barg_pos(c, "Property", 0);
    const char *expand = bstr(c, "ExpandProperty", -1, 0);
    if (expand) {
        V v = get_member(item, vstr(expand), false);
        if (is_nullish(v) && !has_property(item, expand)) {
            write_error("System.ArgumentException", "ExpandPropertyNotFound,Microsoft.PowerShell.Commands.SelectObjectCommand",
                        item, "Property \"%s\" cannot be found.", expand);
            return;
        }
        emit(v);
        return;
    }
    if (pp) {
        V r = select_props(c, item, items_of(*pp));
        if (bsw(c, "Unique")) {
            if (!c->st) c->st = arr_new(8);
            if (seen_before(c->st, r)) return;
            arr_push(c->st, r);
        }
        g_out->put(g_out, r);
        return;
    }
    if (bsw(c, "Unique")) {
        if (!c->st) c->st = arr_new(8);
        if (seen_before(c->st, item)) return;
        arr_push(c->st, item);
    }
    g_out->put(g_out, item);
}

static void bi_select_object(Cmd *c, int ph, V in) {
    V *first = barg(c, "First"), *last = barg(c, "Last"), *skip = barg(c, "Skip"), *skiplast = barg(c, "SkipLast");
    V *index = barg(c, "Index");
    bool buffered = last || skiplast;
    if (ph == PH_BEGIN) return;
    if (ph == PH_END && !c->got_input) {
        V *io = barg(c, "InputObject");
        if (io) {
            c->got_input = true;
            bi_select_object(c, PH_PROCESS, *io);
        }
    }
    if (ph == PH_PROCESS) {
        int64_t n = c->n1++;
        if (index) {
            Arr *ix = items_of(*index);
            bool want = false;
            for (int i = 0; i < ix->n; i++)
                if (to_int(ix->v[i]) == n) want = true;
            if (want) select_emit(c, in);
            return;
        }
        if (skip && n < to_int(*skip)) return;
        if (buffered) {
            if (!c->input) c->input = arr_new(8);
            arr_push(c->input, in);
            return;
        }
        if (first && c->n2 >= to_int(*first)) {
            c->stopped = true;
            return;
        }
        c->n2++;
        select_emit(c, in);
        if (first && c->n2 >= to_int(*first)) c->stopped = true;
        return;
    }
    if (ph == PH_END && buffered && c->input) {
        Arr *a = c->input;
        int st = 0, en = a->n;
        if (skiplast) en -= (int)to_int(*skiplast);
        if (last && en - (int)to_int(*last) > st) st = en - (int)to_int(*last);
        if (first && st + (int)to_int(*first) < en) {
            // -First and -Last together: the first n, then the last m
            int fn = (int)to_int(*first);
            for (int i = 0; i < fn && i < en; i++) select_emit(c, a->v[i]);
            if (st < fn) st = fn;
        }
        for (int i = st; i < en; i++) select_emit(c, a->v[i]);
    }
}

static void bi_sort_object(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END) return;
    Arr *a = c->input;
    V *pp = barg_pos(c, "Property", 0);
    bool cs = bsw(c, "CaseSensitive");
    sort_values(a->v, a->n, pp ? *pp : vnull, bsw(c, "Descending"), cs);
    int st = 0, en = a->n;
    V *top = barg(c, "Top"), *bottom = barg(c, "Bottom");
    if (top && to_int(*top) < en) en = (int)to_int(*top);
    if (bottom && en - to_int(*bottom) > 0) st = en - (int)to_int(*bottom);
    Arr *seen = bsw(c, "Unique") ? arr_new(8) : 0;
    for (int i = st; i < en; i++) {
        V v = a->v[i];
        if (seen) {
            bool dup = false;
            if (pp) {
                Arr *pl = items_of(*pp);
                V key = pl->n == 1 ? sort_key(pl->v[0], v) : v;
                for (int k = 0; k < seen->n && !dup; k++) dup = ps_eq(seen->v[k], key, cs);
                if (dup) continue;
                arr_push(seen, key);
            } else {
                for (int k = 0; k < seen->n && !dup; k++) dup = ps_eq(seen->v[k], v, cs);
                if (dup) continue;
                arr_push(seen, v);
            }
        }
        g_out->put(g_out, v);
    }
}

static V group_key(Arr *props, V item, Str **name) {
    if (!props->n) {
        *name = to_str(item);
        return item;
    }
    if (props->n == 1) {
        V k = prop_value(props->v[0], item);
        *name = to_str(k);
        return k;
    }
    Arr *ks = arr_new(props->n);
    SB b = {0};
    for (int i = 0; i < props->n; i++) {
        V k = prop_value(props->v[i], item);
        arr_push(ks, k);
        if (i) sb_puts(&b, ", ");
        Str *s = to_str(k);
        sb_putn(&b, s->s, s->len);
    }
    *name = str_new(b.s ? b.s : "", b.len);
    return varr(ks);
}

static void bi_group_object(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END) return;
    V *pp = barg_pos(c, "Property", 0);
    Arr *props = pp ? items_of(*pp) : arr_new(0);
    bool cs = bsw(c, "CaseSensitive");
    Arr *groups = arr_new(8);
    Hash *index = hash_new(); // name -> group
    index->cs = cs;
    for (int i = 0; i < c->input->n; i++) {
        V item = c->input->v[i];
        Str *name;
        V key = group_key(props, item, &name);
        V gi;
        Obj *g;
        if (hash_get(index, (V){.t = V_STR, .s = name}, &gi) && gi.t == V_OBJ && (!cs || !strcmp(cstr(gi.o->props->v[1]), name->s))) {
            g = gi.o;
        } else {
            g = obj_new("Microsoft.PowerShell.Commands.GroupInfo");
            obj_set(g, "Count", vint(0));
            obj_set(g, "Name", (V){.t = V_STR, .s = name});
            obj_set(g, "Values", varr(items_of(key.t == V_ARR ? key : varr(items_of(key)))));
            obj_set(g, "Group", varr(arr_new(4)));
            hash_set(index, (V){.t = V_STR, .s = name}, vobj(g));
            arr_push(groups, vobj(g));
        }
        V grp;
        obj_get(g, "Group", &grp);
        arr_push(grp.a, item);
        obj_set(g, "Count", vint(grp.a->n));
    }
    // groups come out sorted by their key
    Arr *keys = arr_new(groups->n);
    for (int i = 0; i < groups->n; i++) {
        V vals;
        obj_get(groups->v[i].o, "Values", &vals);
        arr_push(keys, vals.a->n == 1 ? vals.a->v[0] : vals);
    }
    {
        int n = groups->n;
        V *pairs = xmalloc(sizeof(V) * n);
        for (int i = 0; i < n; i++) {
            Obj *p = obj_new(0);
            obj_set(p, "k", keys->v[i]);
            obj_set(p, "g", groups->v[i]);
            pairs[i] = vobj(p);
        }
        sort_values(pairs, n, vstr("k"), false, cs);
        for (int i = 0; i < n; i++) obj_get(pairs[i].o, "g", &groups->v[i]);
    }
    if (bsw(c, "AsHashTable")) {
        Hash *h = hash_new();
        for (int i = 0; i < groups->n; i++) {
            V vals, grp, name;
            obj_get(groups->v[i].o, "Values", &vals);
            obj_get(groups->v[i].o, "Group", &grp);
            obj_get(groups->v[i].o, "Name", &name);
            V key = bsw(c, "AsString") ? name : vals.a->n == 1 ? vals.a->v[0] : name;
            hash_set(h, key, grp.a->n == 1 ? grp.a->v[0] : grp);
        }
        g_out->put(g_out, vhash(h));
        return;
    }
    for (int i = 0; i < groups->n; i++) {
        if (bsw(c, "NoElement")) {
            Obj *g = groups->v[i].o;
            Obj *ne = obj_new("Microsoft.PowerShell.Commands.GroupInfoNoElement");
            V v;
            obj_get(g, "Count", &v), obj_set(ne, "Count", v);
            obj_get(g, "Name", &v), obj_set(ne, "Name", v);
            g_out->put(g_out, vobj(ne));
            continue;
        }
        g_out->put(g_out, groups->v[i]);
    }
}

static void bi_measure_object(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END) return;
    Arr *a = c->input;
    if (bsw(c, "Line") || bsw(c, "Word") || bsw(c, "Character")) {
        int64_t lines = 0, words = 0, chars = 0;
        for (int i = 0; i < a->n; i++) {
            Str *s = to_str(a->v[i]);
            lines++;
            bool inw = false;
            for (int k = 0; k < s->len; k++) {
                if (((unsigned char)s->s[k] & 0xC0) != 0x80) chars++;
                if (s->s[k] == '\n') lines++;
                bool sp = isspace((unsigned char)s->s[k]);
                if (!sp && !inw) words++;
                inw = !sp;
            }
        }
        Obj *o = obj_new("Microsoft.PowerShell.Commands.TextMeasureInfo");
        obj_set(o, "Lines", bsw(c, "Line") ? vint(lines) : vnull);
        obj_set(o, "Words", bsw(c, "Word") ? vint(words) : vnull);
        obj_set(o, "Characters", bsw(c, "Character") ? vint(chars) : vnull);
        obj_set(o, "Property", vnull);
        g_out->put(g_out, vobj(o));
        return;
    }
    V *pp = barg_pos(c, "Property", 0);
    Arr *props = pp ? items_of(*pp) : items_of(vnull);
    if (!props->n) arr_push(props, vnull);
    bool all = bsw(c, "AllStats");
    bool sum = all || bsw(c, "Sum"), avg = all || bsw(c, "Average"), mx = all || bsw(c, "Maximum"), mn = all || bsw(c, "Minimum");
    bool sd = all || bsw(c, "StandardDeviation");
    for (int p = 0; p < props->n; p++) {
        V prop = props->v[p];
        int64_t count = 0;
        double total = 0, sq = 0;
        V vmax = vnull, vmin = vnull;
        bool all_int = true;
        for (int i = 0; i < a->n; i++) {
            V v = is_nullish(prop) ? a->v[i] : prop_value(prop, a->v[i]);
            if (is_nullish(prop) ? false : is_nullish(v) && !has_property(a->v[i], cstr(prop))) continue;
            count++;
            if (sum || avg || sd) {
                V num;
                if (!to_num(v, &num)) {
                    if (!(mx || mn) || sum || avg)
                        throw_msg("System.Management.Automation.PSInvalidCastException",
                                  "Input object \"%s\" is not numeric.", cstr(v));
                } else {
                    if (num.t != V_INT) all_int = false;
                    double d = to_dbl(num);
                    total += d;
                    sq += d * d;
                }
            }
            if (mx || mn) {
                V cmpv = v, num;
                if (v.t == V_STR && to_num(v, &num)) cmpv = num;
                bool ok;
                if (mx && (is_nullish(vmax) || ps_cmp(cmpv, vmax, false, &ok) > 0)) vmax = cmpv;
                if (mn && (is_nullish(vmin) || ps_cmp(cmpv, vmin, false, &ok) < 0)) vmin = cmpv;
            }
        }
        Obj *o = obj_new("Microsoft.PowerShell.Commands.GenericMeasureInfo");
        obj_set(o, "Count", vint(count));
        obj_set(o, "Average", avg && count ? vdbl(total / count) : vnull);
        obj_set(o, "Sum", sum ? (all_int && total == (double)(int64_t)total ? vint((int64_t)total) : vdbl(total)) : vnull);
        obj_set(o, "Maximum", vmax);
        obj_set(o, "Minimum", vmin);
        if (sd && count > 1) {
            double mean = total / count;
            obj_set(o, "StandardDeviation", vdbl(sqrt((sq - count * mean * mean) / (count - 1))));
        } else {
            obj_set(o, "StandardDeviation", sd ? vdbl(0) : vnull);
        }
        obj_set(o, "Property", is_nullish(prop) ? vnull : (V){.t = V_STR, .s = prop_label(prop)});
        g_out->put(g_out, vobj(o));
    }
}

static void bi_get_unique(Cmd *c, int ph, V in) {
    if (ph != PH_PROCESS) return;
    bool as_str = bsw(c, "AsString");
    if (c->n1) {
        V prev = c->sv[0];
        bool same = as_str || prev.t == V_STR ? !strcmp(cstr(prev), cstr(in)) : ps_eq(prev, in, true);
        if (bsw(c, "OnType")) same = !strcmp(vtype_name(prev)->s, vtype_name(in)->s);
        if (same) return;
    }
    c->sv[0] = in;
    c->n1 = 1;
    g_out->put(g_out, in);
}

// --- Select-String ---

static bool sls_line(Cmd *c, const char *line, int len, const char *file, int lineno) {
    V *pv = barg_pos(c, "Pattern", 0);
    Arr *pats = pv ? items_of(*pv) : arr_new(0);
    bool cs = bsw(c, "CaseSensitive"), simple = bsw(c, "SimpleMatch"), notm = bsw(c, "NotMatch");
    Arr *matches = arr_new(1);
    const char *hit_pat = 0;
    for (int p = 0; p < pats->n && !hit_pat; p++) {
        const char *pat = cstr(pats->v[p]);
        if (simple) {
            bool found = cs ? strstr(line, pat) != 0 : icontains(line, pat);
            if (found) hit_pat = pat;
            continue;
        }
        Regex *re = regex_get(pat, !cs);
        int caps[2 * (re->ngroups + 1) + 2];
        const char *err = 0;
        int start = 0;
        while (start <= len && re_search(re, line, len, start, caps, &err)) {
            hit_pat = pat;
            arr_push(matches, match_object(re, line, caps));
            if (!bsw(c, "AllMatches")) break;
            start = caps[1] > caps[0] ? caps[1] : caps[0] + 1;
        }
    }
    bool hit = (hit_pat != 0) != notm;
    if (!hit) return false;
    if (bsw(c, "Quiet")) return true;
    if (bsw(c, "Raw")) {
        g_out->put(g_out, vstrn(line, len));
        return true;
    }
    Obj *o = obj_new("Microsoft.PowerShell.Commands.MatchInfo");
    obj_set(o, "IgnoreCase", vbool(!cs));
    obj_set(o, "LineNumber", vint(lineno));
    obj_set(o, "Line", vstrn(line, len));
    obj_set(o, "Filename", vstr(file ? base_name(file) : "InputStream"));
    obj_set(o, "Path", vstr(file ? file : "InputStream"));
    obj_set(o, "Pattern", vstr(hit_pat ? hit_pat : pats->n ? cstr(pats->v[0]) : ""));
    obj_set(o, "Context", vnull);
    obj_set(o, "Matches", varr(matches));
    if (file) o->tostr = str_c(cstr(vstrf("%s:%d:%.*s", relative_to_cwd(file) + (strncmp(relative_to_cwd(file), "./", 2) ? 0 : 2), lineno, len, line)));
    else o->tostr = str_new(line, len);
    g_out->put(g_out, vobj(o));
    return true;
}

static void sls_file(Cmd *c, const char *p) {
    int len;
    char *t = read_file(p, &len);
    if (!t) {
        write_error("System.IO.IOException", "ProcessingFile", vstr(p), "Cannot read '%s': %s", p, strerror(errno));
        return;
    }
    int st = 0, lineno = 0;
    for (int i = 0; i <= len; i++) {
        if (i == len && i == st) break;
        if (i == len || t[i] == '\n') {
            int e = i;
            if (e > st && t[e - 1] == '\r') e--;
            char save = t[e];
            t[e] = 0;
            bool hit = sls_line(c, t + st, e - st, p, ++lineno);
            t[e] = save;
            if (hit) c->n2 = 1;
            if (hit && (bsw(c, "List") || bsw(c, "Quiet"))) return;
            st = i + 1;
        }
    }
}

static void bi_select_string(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (bsw(c, "Quiet") && c->n2) return;
        if (in.t == V_OBJ && !strcmp(in.o->type->s, "System.IO.FileInfo")) {
            sls_file(c, cstr(get_member(in, vstr("FullName"), false)));
            return;
        }
        Str *s = to_str(in);
        if (sls_line(c, s->s, s->len, 0, (int)++c->n1)) c->n2 = 1;
        return;
    }
    if (ph != PH_END) return;
    if (!c->got_input) {
        V *pv = barg_pos(c, "Path", 1);
        if (!pv) pv = barg(c, "LiteralPath");
        V *io = barg(c, "InputObject");
        if (io) {
            Str *s = to_str(*io);
            if (sls_line(c, s->s, s->len, 0, 1)) c->n2 = 1;
        } else if (pv) {
            Arr *ps = cmd_paths(c, 1, 0, "PathNotFound,Microsoft.PowerShell.Commands.SelectStringCommand");
            for (int i = 0; i < ps->n; i++) {
                if (bsw(c, "Quiet") && c->n2) break;
                if (!is_dir(cstr(ps->v[i]))) sls_file(c, cstr(ps->v[i]));
            }
        }
    }
    if (bsw(c, "Quiet")) g_out->put(g_out, vbool(c->n2 != 0));
}

// --- Get-Member ---

static void add_member_info(Arr *out, const char *tn, const char *name, const char *kind, const char *def) {
    Obj *o = obj_new("System.Management.Automation.PSMemberInfo");
    obj_set(o, "TypeName", vstr(tn));
    obj_set(o, "Name", vstr(name));
    obj_set(o, "MemberType", vstr(kind));
    obj_set(o, "Definition", vstr(def));
    arr_push(out, vobj(o));
}

static const char *short_type(V v) {
    switch (v.t) {
    case V_NULL: return "object";
    case V_BOOL: return "bool";
    case V_INT: return v.i == (int32_t)v.i ? "int" : "long";
    case V_DBL: return "double";
    case V_STR: return "string";
    case V_ARR: return "Object[]";
    case V_HASH: return "hashtable";
    case V_DATE: return "datetime";
    case V_SB: return "scriptblock";
    default: return vtype_name(v)->s;
    }
}

static void members_of(V v, Arr *out, const char *want_type, const char *name_pat, bool stat) {
    const char *tn = vtype_name(v)->s;
    Arr *m = arr_new(16);
    static const char *str_methods[] = {"Clone", "CompareTo", "Contains", "EndsWith", "Equals", "GetHashCode", "GetType",
                                        "IndexOf", "IndexOfAny", "Insert", "LastIndexOf", "PadLeft", "PadRight", "Remove",
                                        "Replace", "Split", "StartsWith", "Substring", "ToCharArray", "ToLower", "ToString",
                                        "ToUpper", "Trim", "TrimEnd", "TrimStart", 0};
    static const char *obj_methods[] = {"Equals", "GetHashCode", "GetType", "ToString", 0};
    static const char *arr_methods[] = {"Clone", "Contains", "CopyTo", "Equals", "ForEach", "GetHashCode", "GetType",
                                        "IndexOf", "ToString", "Where", 0};
    static const char *hash_methods[] = {"Add", "Clear", "Clone", "Contains", "ContainsKey", "ContainsValue", "Equals",
                                         "GetEnumerator", "GetHashCode", "GetType", "Remove", "ToString", 0};
    static const char *date_methods[] = {"AddDays", "AddHours", "AddMinutes", "AddMonths", "AddSeconds", "AddYears",
                                         "Equals", "GetType", "ToLocalTime", "ToLongDateString", "ToShortDateString",
                                         "ToString", "ToUniversalTime", 0};
    const char **methods = obj_methods;
    if (v.t == V_STR) methods = str_methods;
    else if (v.t == V_ARR) methods = arr_methods;
    else if (v.t == V_HASH) methods = hash_methods;
    else if (v.t == V_DATE) methods = date_methods;
    if (v.t == V_OBJ && v.o->cls) {
        for (Class *k = v.o->cls; k; k = k->base)
            for (int i = 0; i < k->nmethods; i++)
                add_member_info(m, tn, k->methods[i].name->s, "Method", cstr(vstrf("%s %s()", k->methods[i].ret ? k->methods[i].ret->s : "void", k->methods[i].name->s)));
    }
    for (int i = 0; methods[i]; i++) add_member_info(m, tn, methods[i], "Method", cstr(vstrf("%s()", methods[i])));
    if (v.t == V_OBJ && v.o->methods)
        for (int i = 0; i < v.o->methods->n; i++) {
            V mv = v.o->methods->v[i];
            const char *nm = cstr(v.o->methods->k[i]);
            if (mv.t == V_SB) add_member_info(m, tn, nm, "ScriptMethod", cstr(vstrf("System.Object %s();", nm)));
            else add_member_info(m, tn, nm, "ScriptProperty", cstr(vstrf("System.Object %s {get=...}", nm)));
        }
    if (v.t == V_STR) add_member_info(m, tn, "Length", "Property", "int Length {get;}");
    if (v.t == V_ARR) {
        add_member_info(m, tn, "Count", "AliasProperty", "Count = Length");
        add_member_info(m, tn, "Length", "Property", "int Length {get;}");
    }
    if (v.t == V_HASH) {
        add_member_info(m, tn, "Count", "Property", "int Count {get;}");
        add_member_info(m, tn, "Keys", "Property", "System.Collections.ICollection Keys {get;}");
        add_member_info(m, tn, "Values", "Property", "System.Collections.ICollection Values {get;}");
    }
    if (v.t == V_DATE) {
        static const char *dp[] = {"Date", "Day", "DayOfWeek", "DayOfYear", "Hour", "Millisecond", "Minute", "Month",
                                   "Second", "Ticks", "TimeOfDay", "Year", 0};
        for (int i = 0; dp[i]; i++) add_member_info(m, tn, dp[i], "Property", cstr(vstrf("int %s {get;}", dp[i])));
    }
    if (v.t == V_OBJ) {
        bool note = is_pscustom(v.o) || v.o->props->n;
        Str **names;
        V *vals;
        int n;
        obj_props(v, &names, &vals, &n);
        bool real = !is_pscustom(v.o) && v.o->cls;
        for (int i = 0; i < n; i++) {
            if (is_pscustom(v.o) || !real) {
                Str *val = to_str(vals[i]);
                add_member_info(m, tn, names[i]->s, is_pscustom(v.o) ? "NoteProperty" : "Property",
                                cstr(is_pscustom(v.o) ? vstrf("%s %s=%.40s", short_type(vals[i]), names[i]->s, val->s)
                                                      : vstrf("%s %s {get;set;}", short_type(vals[i]), names[i]->s)));
            } else {
                add_member_info(m, tn, names[i]->s, "Property", cstr(vstrf("%s %s {get;set;}", short_type(vals[i]), names[i]->s)));
            }
        }
        (void)note;
    }
    sort_values(m->v, m->n, varr(({ Arr *k = arr_new(2); arr_push(k, vstr("MemberType")); arr_push(k, vstr("Name")); k; })), false, false);
    for (int i = 0; i < m->n; i++) {
        V kind = get_member(m->v[i], vstr("MemberType"), false), nm = get_member(m->v[i], vstr("Name"), false);
        if (want_type && !icontains(cstr(kind), want_type)) continue;
        if (name_pat && !wild_match(name_pat, cstr(nm), false)) continue;
        arr_push(out, m->v[i]);
    }
    (void)stat;
}

static void bi_get_member(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->st) c->st = hash_new();
        Str *tn = vtype_name(in);
        if (in.t == V_OBJ && is_pscustom(in.o)) tn = shape_key(in);
        if (hash_find(c->st, (V){.t = V_STR, .s = tn}) >= 0) return;
        hash_set(c->st, (V){.t = V_STR, .s = tn}, vbool(true));
        Arr *out = arr_new(16);
        members_of(in, out, bstr(c, "MemberType", -1, 0), bstr(c, "Name", 0, 0), bsw(c, "Static"));
        for (int i = 0; i < out->n; i++) g_out->put(g_out, out->v[i]);
        return;
    }
    if (ph == PH_END && !c->got_input) {
        V *io = barg(c, "InputObject");
        if (io) {
            c->got_input = true;
            Arr *out = arr_new(16);
            members_of(*io, out, bstr(c, "MemberType", -1, 0), bstr(c, "Name", 0, 0), false);
            for (int i = 0; i < out->n; i++) g_out->put(g_out, out->v[i]);
            return;
        }
        throw_msg("System.InvalidOperationException",
                  "You must specify an object for the Get-Member cmdlet.");
    }
}

// --- comparing, teeing ---

static void bi_compare_object(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->input) c->input = arr_new(8);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *rv = barg_pos(c, "ReferenceObject", 0);
    V *dv = barg_pos(c, "DifferenceObject", c->input ? -1 : 1);
    Arr *ref = rv ? items_of(*rv) : arr_new(0);
    Arr *dif = c->input ? c->input : dv ? items_of(*dv) : arr_new(0);
    V *pp = barg(c, "Property");
    Arr *props = pp ? items_of(*pp) : 0;
    bool cs = bsw(c, "CaseSensitive"), inc_eq = bsw(c, "IncludeEqual"), excl_diff = bsw(c, "ExcludeDifferent");
    bool pass = bsw(c, "PassThru");
    bool *used = xcalloc(ref->n + 1, 1);
#define KEY(x) (props ? select_props(c, x, props) : x)
    for (int i = 0; i < dif->n; i++) {
        V d = KEY(dif->v[i]);
        int hit = -1;
        for (int k = 0; k < ref->n && hit < 0; k++) {
            if (used[k]) continue;
            V r = KEY(ref->v[k]);
            bool eq;
            if (props) {
                eq = true;
                for (int p = 0; p < r.o->props->n && eq; p++) eq = ps_eq(r.o->props->v[p], d.o->props->v[p], cs);
            } else {
                eq = ps_eq(r, d, cs);
            }
            if (eq) hit = k;
        }
        const char *side = hit >= 0 ? "==" : "=>";
        if (hit >= 0) used[hit] = true;
        if ((hit >= 0 && !inc_eq) || (hit < 0 && excl_diff)) continue;
        if (pass) {
            g_out->put(g_out, dif->v[i]);
            continue;
        }
        Obj *o;
        if (props) {
            o = d.o;
        } else {
            o = obj_new(0);
            obj_set(o, "InputObject", dif->v[i]);
        }
        obj_set(o, "SideIndicator", vstr(side));
        g_out->put(g_out, vobj(o));
    }
    if (!excl_diff)
        for (int k = 0; k < ref->n; k++) {
            if (used[k]) continue;
            if (pass) {
                g_out->put(g_out, ref->v[k]);
                continue;
            }
            V r = KEY(ref->v[k]);
            Obj *o;
            if (props) o = r.o;
            else {
                o = obj_new(0);
                obj_set(o, "InputObject", ref->v[k]);
            }
            obj_set(o, "SideIndicator", vstr("<="));
            g_out->put(g_out, vobj(o));
        }
#undef KEY
}

static void bi_tee_object(Cmd *c, int ph, V in) {
    if (!c->input) c->input = arr_new(8);
    if (ph == PH_PROCESS) {
        arr_push(c->input, in);
        g_out->put(g_out, in);
        return;
    }
    if (ph != PH_END) return;
    const char *var = bstr(c, "Variable", -1, 0);
    const char *file = bstr(c, "FilePath", 0, 0);
    if (var) set_var(var, collapse(c->input));
    else if (file) write_text_file(full_path(file), c->input, bsw(c, "Append"));
}

// --- formatting ---

static int build_cols(Cmd *c, V first, Col *cols, int max) {
    V *pp = barg_pos(c, "Property", 0);
    if (!pp) return default_cols(first, cols, max);
    Arr *props = items_of(*pp);
    int n = 0;
    for (int i = 0; i < props->n && n < max; i++) {
        V p = props->v[i];
        if (p.t == V_STR && has_wildcard(p.s->s)) {
            Arr *names = all_prop_names(first);
            for (int k = 0; k < names->n && n < max; k++)
                if (wild_match(p.s->s, cstr(names->v[k]), false))
                    cols[n++] = (Col){to_str(names->v[k]), names->v[k], 0, 0, 0};
            continue;
        }
        Col col = {prop_label(p), p, 0, 0, 0};
        if (p.t == V_HASH) {
            V e, f, w, a;
            col.prop = (hash_gets(p.h, "Expression", &e) || hash_gets(p.h, "e", &e)) ? e : vstr(prop_label(p)->s);
            if (hash_gets(p.h, "FormatString", &f) || hash_gets(p.h, "f", &f)) col.fmt = to_str(f);
            if (hash_gets(p.h, "Width", &w) || hash_gets(p.h, "w", &w)) col.width = (int)to_int(w);
            if (hash_gets(p.h, "Alignment", &a) || hash_gets(p.h, "a", &a)) col.align = ieq(cstr(a), "Right") ? 1 : ieq(cstr(a), "Left") ? -1 : 0;
        }
        cols[n++] = col;
    }
    return n;
}

static void emit_text_block(SB *b) {
    int len = b->len;
    while (len > 0 && b->s[len - 1] == '\n') len--;
    // keep one blank line after the table, as the console shows it
    Obj *o = obj_new("Microsoft.PowerShell.Commands.Internal.Format.FormatText");
    o->tostr = str_new(b->s ? b->s : "", len < b->len ? len + 1 : len);
    g_out->put(g_out, vobj(o));
}

static void bi_format_table(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END || !c->input->n) return;
    Arr *a = c->input;
    SB b = {0};
    int i = 0;
    while (i < a->n) {
        if (shows_as_text(a->v[i]) && !barg_pos(c, "Property", 0)) {
            Str *s = display_text(a->v[i]);
            sb_putn(&b, s->s, s->len);
            sb_putc(&b, '\n');
            i++;
            continue;
        }
        Str *key = shape_key(a->v[i]);
        int j = i + 1;
        while (j < a->n && (barg_pos(c, "Property", 0) || !strcmp(shape_key(a->v[j])->s, key->s))) j++;
        Arr *g = arr_new(j - i);
        for (int k = i; k < j; k++) arr_push(g, a->v[k]);
        Col cols[64];
        int nc = build_cols(c, a->v[i], cols, 64);
        format_table(&b, g, cols, nc, bsw(c, "HideTableHeaders"));
        sb_putc(&b, '\n');
        i = j;
    }
    emit_text_block(&b);
}

static void bi_format_list(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END || !c->input->n) return;
    SB b = {0};
    Col cols[64];
    V *pp = barg_pos(c, "Property", 0);
    int nc = 0;
    if (pp && !(pp->t == V_STR && !strcmp(pp->s->s, "*"))) nc = build_cols(c, c->input->v[0], cols, 64);
    Arr *objs = arr_new(c->input->n);
    for (int i = 0; i < c->input->n; i++) {
        V v = c->input->v[i];
        if (shows_as_text(v) && !pp && !is_errrec(v)) {
            Str *s = display_text(v);
            sb_putn(&b, s->s, s->len);
            sb_putc(&b, '\n');
        } else {
            arr_push(objs, v);
        }
    }
    if (objs->n) format_list(&b, objs, nc ? cols : 0, nc);
    emit_text_block(&b);
}

static void bi_format_wide(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END || !c->input->n) return;
    const char *prop = bstr(c, "Property", 0, 0);
    Arr *cells = arr_new(c->input->n);
    int w = 0;
    for (int i = 0; i < c->input->n; i++) {
        V v = c->input->v[i];
        V x = prop ? get_member(v, vstr(prop), false) : has_property(v, "Name") && v.t == V_OBJ ? get_member(v, vstr("Name"), false) : v;
        Str *s = to_str(x);
        if (v.t == V_OBJ && !strcmp(v.o->type->s, "System.IO.DirectoryInfo") && !prop) s = str_c(cstr(vstrf("[%s]", s->s)));
        arr_push(cells, (V){.t = V_STR, .s = s});
        int tw = text_width(s->s, s->len);
        if (tw > w) w = tw;
    }
    int width = console_width();
    int ncol = (int)bint(c, "Column", -1, 0);
    if (ncol <= 0) ncol = bsw(c, "AutoSize") ? width / (w + 1) : 2;
    if (ncol < 1) ncol = 1;
    int colw = width / ncol;
    SB b = {0};
    sb_putc(&b, '\n');
    for (int i = 0; i < cells->n; i++) {
        Str *s = cells->v[i].s;
        sb_putn(&b, s->s, s->len);
        bool last = (i + 1) % ncol == 0 || i + 1 == cells->n;
        if (!last) sb_pad(&b, colw - text_width(s->s, s->len));
        else sb_putc(&b, '\n');
    }
    sb_putc(&b, '\n');
    emit_text_block(&b);
}

// --- JSON and CSV ---

static void bi_convertto_json(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", 0);
    if (ph != PH_END) return;
    int depth = (int)bint(c, "Depth", -1, 2);
    if (depth > 100) {
        throw_msg("System.Management.Automation.ParameterBindingValidationException",
                  "Cannot validate argument on parameter 'Depth'. The %d argument is greater than the maximum allowed range of 100.", depth);
    }
    bool compress = bsw(c, "Compress"), enums = bsw(c, "EnumsAsStrings");
    V v;
    V *io = barg_pos(c, "InputObject", 0);
    if (!c->got_input && io) v = *io;
    else v = c->input->n == 1 && !bsw(c, "AsArray") ? c->input->v[0] : varr(c->input);
    if (bsw(c, "AsArray") && v.t != V_ARR) v = varr(items_of(v));
    if (!c->got_input && !io) return;
    g_json_truncated = false;
    SB b = {0};
    json_value(&b, v, 0, depth, compress, 0, enums);
    if (g_json_truncated) {
        host_flush();
        show_warning(cstr(vstrf("Resulting JSON is truncated as serialization has exceeded the set depth of %d.", depth)));
    }
    g_out->put(g_out, vstr_sb(&b));
}

static void bi_convertfrom_json(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", 0);
    if (ph != PH_END) return;
    SB b = {0};
    for (int i = 0; i < c->input->n; i++) {
        if (i) sb_putc(&b, '\n');
        Str *s = to_str(c->input->v[i]);
        sb_putn(&b, s->s, s->len);
    }
    if (!b.len) return;
    JP j = {b.s, 0, b.len, bsw(c, "AsHashtable"), 0};
    jp_ws(&j);
    V v = jp_value(&j);
    jp_ws(&j);
    if (!j.err && j.pos < j.len) j.err = "Additional text encountered after finished reading JSON content";
    if (j.err)
        throw_msg("System.ArgumentException", "Conversion from JSON failed with error: %s. Path '', position %d.", j.err, j.pos);
    if (bsw(c, "NoEnumerate")) g_out->put(g_out, v);
    else emit(v);
}

static int quote_mode(Cmd *c) {
    const char *q = bstr(c, "UseQuotes", -1, "Always");
    if (ieq(q, "Never")) return 2;
    if (ieq(q, "AsNeeded")) return 1;
    return 0;
}

static char delim_of(Cmd *c) {
    const char *d = bstr(c, "Delimiter", -1, ",");
    if (bsw(c, "UseCulture")) return ',';
    return d[0] ? d[0] : ',';
}

// CSV lines for objects: the header (with names from the first object), then a row per object.
static Arr *csv_lines(Cmd *c, Arr *items, bool header) {
    Arr *out = arr_new(items->n + 1);
    if (!items->n) return out;
    char delim = delim_of(c);
    int qm = quote_mode(c);
    Str **names;
    int n;
    csv_names(items->v[0], &names, &n);
    if (bsw(c, "IncludeTypeInformation")) arr_push(out, vstrf("#TYPE %s", vtype_name(items->v[0])->s));
    if (header) {
        SB b = {0};
        for (int i = 0; i < n; i++) {
            if (i) sb_putc(&b, delim);
            csv_field(&b, names[i], delim, qm);
        }
        arr_push(out, vstr_sb(&b));
    }
    for (int r = 0; r < items->n; r++) {
        SB b = {0};
        sb_grow(&b, 16);
        for (int i = 0; i < n; i++) {
            if (i) sb_putc(&b, delim);
            V v = get_member(items->v[r], (V){.t = V_STR, .s = names[i]}, false);
            if (is_nullish(v) && qm == 0) continue; // $null is an empty field (no quotes)
            csv_field(&b, to_str(v), delim, qm);
        }
        arr_push(out, vstr_sb(&b));
    }
    return out;
}

static void bi_convertto_csv(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", 0);
    if (ph != PH_END) return;
    Arr *l = csv_lines(c, c->input, !bsw(c, "NoHeader"));
    for (int i = 0; i < l->n; i++) g_out->put(g_out, l->v[i]);
}

static Arr *header_arg(Cmd *c) {
    V *h = barg(c, "Header");
    return h ? items_of(*h) : 0;
}

static void bi_convertfrom_csv(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", 0);
    if (ph != PH_END) return;
    SB b = {0};
    for (int i = 0; i < c->input->n; i++) {
        Str *s = to_str(c->input->v[i]);
        sb_putn(&b, s->s, s->len);
        sb_putc(&b, '\n');
    }
    Arr *objs = csv_to_objects(b.s ? b.s : "", b.len, delim_of(c), header_arg(c));
    for (int i = 0; i < objs->n; i++) g_out->put(g_out, objs->v[i]);
}

static void bi_export_csv(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END) return;
    const char *path = bstr(c, "Path", 0, 0);
    if (!path) path = bstr(c, "LiteralPath", -1, 0);
    if (!path) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: Path.");
    char *full = full_path(path);
    bool append = bsw(c, "Append") && path_exists(full);
    Arr *l = csv_lines(c, c->input, !append);
    SB b = {0};
    for (int i = 0; i < l->n; i++) {
        Str *s = to_str(l->v[i]);
        sb_putn(&b, s->s, s->len);
        sb_putc(&b, '\n');
    }
    if (!write_all(full, b.s ? b.s : "", b.len, append))
        write_error("System.IO.IOException", "FileOpenFailure", vstr(path), "Could not open file '%s': %s", full, strerror(errno));
}

static void bi_import_csv(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    Arr *ps = cmd_paths(c, 0, 0, "PathNotFound,Microsoft.PowerShell.Commands.ImportCsvCommand");
    for (int i = 0; i < ps->n; i++) {
        int len;
        char *t = read_file(cstr(ps->v[i]), &len);
        if (!t) continue;
        Arr *objs = csv_to_objects(t, len, delim_of(c), header_arg(c));
        for (int k = 0; k < objs->n; k++) g_out->put(g_out, objs->v[k]);
    }
}

// --- objects ---

static void bi_new_object(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    const char *tn = bstr(c, "TypeName", 0, 0);
    if (!tn) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: TypeName.");
    V *props = barg(c, "Property");
    V obj;
    if (ieq(tn, "PSObject") || ieq(tn, "PSCustomObject") || ieq(tn, "System.Management.Automation.PSObject") ||
        ieq(tn, "System.Object") || ieq(tn, "Object")) {
        obj = vobj(obj_new(0));
    } else {
        V t = make_type(tn, false);
        if (t.t != V_TYPE)
            throw_msg("System.Management.Automation.PSArgumentException",
                      "Cannot find type [%s]: verify that the assembly containing this type is loaded.", tn);
        V *al = barg_pos(c, "ArgumentList", 1);
        Arr *args = al ? items_of(*al) : arr_new(0);
        for (int i = 2; !al && c->pos && i < c->npos; i++) arr_push(args, c->pos[i]);
        if (!al) {
            Arr *rest = pos_from(c, 1);
            args = rest;
        }
        obj = static_call(t.ty, "new", args->v, args->n);
    }
    if (props && props->t == V_HASH) {
        for (int i = 0; i < props->h->n; i++) {
            if (obj.t == V_OBJ && (is_pscustom(obj.o) || !obj.o->cls))
                hash_set(obj.o->props, props->h->k[i], props->h->v[i]);
            else member_set(obj, to_str(props->h->k[i]), props->h->v[i], false);
        }
    }
    g_out->put(g_out, obj);
}

static void add_member_to(Cmd *c, V target) {
    if (target.t == V_HASH) {
        // a hashtable gets the member as a key
        V *n = barg_pos(c, "NotePropertyName", -1);
        const char *name = n ? cstr(*n) : bstr(c, "Name", 1, 0);
        V *val = n ? barg(c, "NotePropertyValue") : barg_pos(c, "Value", 2);
        if (name) hash_sets(target.h, name, val ? *val : vnull);
        if (bsw(c, "PassThru")) g_out->put(g_out, target);
        return;
    }
    if (target.t != V_OBJ) {
        if (bsw(c, "PassThru")) g_out->put(g_out, target);
        return;
    }
    Obj *o = target.o;
    bool force = bsw(c, "Force");
    V *members = barg(c, "NotePropertyMembers");
    if (members && members->t == V_HASH) {
        for (int i = 0; i < members->h->n; i++) hash_set(o->props, members->h->k[i], members->h->v[i]);
    } else {
        const char *kind = "NoteProperty";
        const char *name;
        V val = vnull, second = vnull;
        V *np = barg(c, "NotePropertyName");
        if (np) {
            name = cstr(*np);
            V *nv = barg_pos(c, "NotePropertyValue", 1);
            if (!nv && c->npos) nv = &c->pos[c->npos - 1];
            if (nv) val = *nv;
        } else {
            kind = bstr(c, "MemberType", 0, "NoteProperty");
            name = bstr(c, "Name", 1, 0);
            V *v = barg_pos(c, "Value", 2);
            if (v) val = *v;
            V *s2 = barg_pos(c, "SecondValue", 3);
            if (s2) second = *s2;
        }
        if (!name) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: Name.");
        bool exists = hash_find(o->props, vstr(name)) >= 0 || (o->methods && hash_find(o->methods, vstr(name)) >= 0);
        if (exists && !force) {
            write_error("System.InvalidOperationException", "MemberAlreadyExists,Microsoft.PowerShell.Commands.AddMemberCommand",
                        target, "Cannot add a member with the name \"%s\" because a member with that name already exists. To overwrite the member anyway, add the Force parameter to your command.", name);
            return;
        }
        if (ieq(kind, "ScriptMethod")) {
            if (!o->methods) o->methods = hash_new();
            hash_sets(o->methods, name, val);
        } else if (ieq(kind, "ScriptProperty")) {
            if (!o->methods) o->methods = hash_new();
            Obj *sp = obj_new("System.Management.Automation.PSScriptProperty");
            obj_set(sp, "Getter", val);
            obj_set(sp, "Setter", second);
            hash_sets(o->methods, name, vobj(sp));
        } else if (ieq(kind, "AliasProperty")) {
            obj_set(o, name, get_member(target, val, false));
        } else {
            obj_set(o, name, val);
        }
    }
    const char *tn = bstr(c, "TypeName", -1, 0);
    if (tn) o->type = str_c(tn);
    if (bsw(c, "PassThru")) g_out->put(g_out, target);
}

static void bi_add_member(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) add_member_to(c, in);
    else if (ph == PH_END && !c->got_input) {
        V *io = barg(c, "InputObject");
        if (io) add_member_to(c, *io);
    }
}

static void bi_join_string(Cmd *c, int ph, V in) {
    collect_input(c, ph, in, "InputObject", -1);
    if (ph != PH_END) return;
    V *pp = barg_pos(c, "Property", 0);
    const char *sep = bstr(c, "Separator", 1, "");
    const char *fmt = bstr(c, "FormatString", -1, 0);
    bool sq = bsw(c, "SingleQuote"), dq = bsw(c, "DoubleQuote");
    SB b = {0};
    sb_puts(&b, bstr(c, "OutputPrefix", -1, ""));
    for (int i = 0; i < c->input->n; i++) {
        if (i) sb_puts(&b, sep);
        V v = pp ? prop_value(*pp, c->input->v[i]) : c->input->v[i];
        Str *s = fmt ? to_str(fmt_composite(fmt, v)) : to_str(v);
        if (sq) sb_putc(&b, '\'');
        if (dq) sb_putc(&b, '"');
        sb_putn(&b, s->s, s->len);
        if (sq) sb_putc(&b, '\'');
        if (dq) sb_putc(&b, '"');
    }
    sb_puts(&b, bstr(c, "OutputSuffix", -1, ""));
    g_out->put(g_out, vstr_sb(&b));
}

// --- dates, random, time ---

static void ufmt(SB *b, double t, const char *f) {
    DT d = dt_split(t);
    static const char *days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static const char *months[] = {"January", "February", "March", "April", "May", "June", "July",
                                   "August", "September", "October", "November", "December"};
    for (; *f; f++) {
        if (*f != '%' || !f[1]) {
            sb_putc(b, *f);
            continue;
        }
        f++;
        switch (*f) {
        case 'Y': sb_printf(b, "%04d", d.year); break;
        case 'y': sb_printf(b, "%02d", d.year % 100); break;
        case 'C': sb_printf(b, "%02d", d.year / 100); break;
        case 'm': sb_printf(b, "%02d", d.month); break;
        case 'd': sb_printf(b, "%02d", d.day); break;
        case 'e': sb_printf(b, "%2d", d.day); break;
        case 'H': sb_printf(b, "%02d", d.hour); break;
        case 'I': sb_printf(b, "%02d", d.hour % 12 ? d.hour % 12 : 12); break;
        case 'M': sb_printf(b, "%02d", d.min); break;
        case 'S': sb_printf(b, "%02d", d.sec); break;
        case 'p': sb_puts(b, d.hour < 12 ? "AM" : "PM"); break;
        case 'A': sb_puts(b, days[d.wday]); break;
        case 'a': sb_printf(b, "%.3s", days[d.wday]); break;
        case 'u': sb_printf(b, "%d", d.wday ? d.wday : 7); break;
        case 'w': sb_printf(b, "%d", d.wday); break;
        case 'B': sb_puts(b, months[d.month - 1]); break;
        case 'b':
        case 'h': sb_printf(b, "%.3s", months[d.month - 1]); break;
        case 'j': sb_printf(b, "%03d", d.yday + 1); break;
        case 'F': sb_printf(b, "%04d-%02d-%02d", d.year, d.month, d.day); break;
        case 'T': sb_printf(b, "%02d:%02d:%02d", d.hour, d.min, d.sec); break;
        case 'R': sb_printf(b, "%02d:%02d", d.hour, d.min); break;
        case 'D': sb_printf(b, "%02d/%02d/%02d", d.month, d.day, d.year % 100); break;
        case 'x': sb_printf(b, "%02d/%02d/%02d", d.month, d.day, d.year % 100); break;
        case 'X': sb_printf(b, "%02d:%02d:%02d", d.hour, d.min, d.sec); break;
        case 'c': sb_printf(b, "%.3s %.3s %2d %02d:%02d:%02d %04d", days[d.wday], months[d.month - 1], d.day, d.hour, d.min, d.sec, d.year); break;
        case 's': sb_printf(b, "%lld", (long long)floor(t - tz_offset())); break;
        case 'Z': sb_printf(b, "%+03d", (int)(tz_offset() / 3600)); break;
        case 'n': sb_putc(b, '\n'); break;
        case 't': sb_putc(b, '\t'); break;
        case '%': sb_putc(b, '%'); break;
        default: sb_putc(b, '%'), sb_putc(b, *f);
        }
    }
}

static void bi_get_date(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->sv[0] = in;
        c->n1 = 1;
        return;
    }
    if (ph != PH_END) return;
    double t = now_local();
    V *dv = c->n1 ? &c->sv[0] : barg_pos(c, "Date", 0);
    if (dv && !is_nullish(*dv)) {
        if (!to_date(*dv, &t))
            throw_msg("System.Management.Automation.ParameterBindingException",
                      "Cannot bind parameter 'Date'. Cannot convert value \"%s\" to type \"System.DateTime\".", cstr(*dv));
    }
    V *ux = barg(c, "UnixTimeSeconds");
    if (ux) t = to_dbl(*ux) + tz_offset();
    DT d = dt_split(t);
    double frac = t - floor(t);
    V *x;
    if ((x = barg(c, "Year"))) d.year = (int)to_int(*x);
    if ((x = barg(c, "Month"))) d.month = (int)to_int(*x);
    if ((x = barg(c, "Day"))) d.day = (int)to_int(*x);
    if ((x = barg(c, "Hour"))) d.hour = (int)to_int(*x);
    if ((x = barg(c, "Minute"))) d.min = (int)to_int(*x);
    if ((x = barg(c, "Second"))) d.sec = (int)to_int(*x);
    if ((x = barg(c, "Millisecond"))) frac = to_int(*x) / 1000.0;
    t = dt_make(d.year, d.month, d.day, d.hour, d.min, d.sec) + frac;
    if (bsw(c, "AsUTC")) t -= tz_offset();
    const char *fmt = bstr(c, "Format", -1, 0), *uf = bstr(c, "UFormat", -1, 0);
    if (fmt) {
        SB b = {0};
        date_format(&b, t, fmt);
        g_out->put(g_out, vstr_sb(&b));
    } else if (uf) {
        SB b = {0};
        ufmt(&b, t, uf);
        g_out->put(g_out, vstr_sb(&b));
    } else {
        const char *hint = bstr(c, "DisplayHint", -1, 0);
        if (hint && ieq(hint, "Date")) t = floor(t / 86400) * 86400;
        g_out->put(g_out, vdate(t));
    }
}

static void seed_rng(void) {
    if (!g_rng_state) g_rng_state = (uint64_t)(now_local() * 1000) * 1000003 ^ (uint64_t)getpid() << 20;
}

static void bi_get_random(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->input) c->input = arr_new(8);
        arr_push(c->input, in);
        return;
    }
    if (ph == PH_BEGIN) {
        V *seed = barg(c, "SetSeed");
        if (seed) g_rng_state = (uint64_t)to_int(*seed) * 6364136223846793005ULL + 1442695040888963407ULL;
        return;
    }
    seed_rng();
    V *io = barg(c, "InputObject");
    Arr *list = c->input ? c->input : io ? items_of(*io) : 0;
    if (!list && c->npos > 0 && c->pos[0].t == V_ARR) list = items_of(c->pos[0]);
    int64_t count = bint(c, "Count", -1, 1);
    if (list || bsw(c, "Shuffle")) {
        if (!list) list = arr_new(0);
        Arr *a = arr_new(list->n);
        for (int i = 0; i < list->n; i++) arr_push(a, list->v[i]);
        int take = bsw(c, "Shuffle") ? a->n : (int)(count < a->n ? count : a->n);
        for (int i = 0; i < take; i++) {
            int j = i + (int)(rng_next(&g_rng_state) % (uint64_t)(a->n - i));
            V t = a->v[i];
            a->v[i] = a->v[j];
            a->v[j] = t;
            g_out->put(g_out, a->v[i]);
        }
        return;
    }
    V *mx = barg_pos(c, "Maximum", 0), *mn = barg(c, "Minimum");
    bool dbl = (mx && (mx->t == V_DBL || (mx->t == V_STR && strchr(mx->s->s, '.')))) ||
               (mn && (mn->t == V_DBL || (mn->t == V_STR && strchr(mn->s->s, '.'))));
    for (int64_t k = 0; k < count; k++) {
        if (dbl) {
            double lo = mn ? to_dbl(*mn) : 0, hi = mx ? to_dbl(*mx) : 1.7976931348623157e308;
            g_out->put(g_out, vdbl(lo + rng_double(&g_rng_state) * (hi - lo)));
        } else {
            int64_t lo = mn ? to_int(*mn) : 0, hi = mx ? to_int(*mx) : 2147483647;
            if (hi <= lo)
                throw_msg("System.ArgumentOutOfRangeException",
                          "The Minimum value (%lld) cannot be greater than or equal to the Maximum value (%lld).", (long long)lo, (long long)hi);
            g_out->put(g_out, vint(lo + (int64_t)(rng_next(&g_rng_state) % (uint64_t)(hi - lo))));
        }
    }
}

static void sleep_secs(double s) {
    while (s > 0) {
        check_interrupt();
        double step = s > 0.05 ? 0.05 : s;
        struct timespec ts = {(time_t)step, (long)((step - (time_t)step) * 1e9)};
        nanosleep(&ts, 0);
        s -= step;
    }
}

static void bi_start_sleep(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    double s = 0;
    V *sec = barg_pos(c, "Seconds", 0), *ms = barg(c, "Milliseconds"), *dur = barg(c, "Duration");
    if (sec) s = to_dbl(*sec);
    if (ms) s += to_dbl(*ms) / 1000;
    if (dur) timespan_secs(*dur, &s);
    host_flush();
    sleep_secs(s);
}

static double mono_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void bi_new_timespan(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    V *st = barg_pos(c, "Start", 0), *en = barg_pos(c, "End", 1);
    if (st || en) {
        double a = now_local(), b = now_local();
        if (st) to_date(*st, &a);
        if (en) to_date(*en, &b);
        g_out->put(g_out, timespan_new(b - a));
        return;
    }
    double s = bint(c, "Days", -1, 0) * 86400.0 + bint(c, "Hours", -1, 0) * 3600.0 + bint(c, "Minutes", -1, 0) * 60.0;
    V *x = barg(c, "Seconds");
    if (x) s += to_dbl(*x);
    x = barg(c, "Milliseconds");
    if (x) s += to_dbl(*x) / 1000;
    g_out->put(g_out, timespan_new(s));
}

static void bi_measure_command(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    V *e = barg_pos(c, "Expression", 0);
    if (!e || e->t != V_SB) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: Expression.");
    double t0 = mono_now();
    invoke_block(e->sb, 0, 0, &g_null_sink, true, 0, 0);
    if (g_ctl == CTL_RETURN) g_ctl = CTL_NONE;
    g_out->put(g_out, timespan_new(mono_now() - t0));
}

static void bi_new_guid(Cmd *c, int ph, V in) {
    if (ph == PH_END) g_out->put(g_out, new_guid());
}

static void bi_get_uptime(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    double up = mono_now();
    if (bsw(c, "Since")) g_out->put(g_out, vdate(now_local() - up));
    else g_out->put(g_out, timespan_new(up));
}

// --- commands, help, aliases ---

static V cmdinfo_for(const char *name) {
    V v;
    Obj *o = obj_new("System.Management.Automation.CommandInfo");
    o->tostr = str_c(name);
    if (hash_gets(g_aliases, name, &v)) {
        int k = hash_find(g_aliases, vstr(name));
        obj_set(o, "CommandType", vstr("Alias"));
        obj_set(o, "Name", g_aliases->k[k]);
        obj_set(o, "Definition", v);
        obj_set(o, "ResolvedCommandName", v);
        obj_set(o, "Version", vstr(""));
        obj_set(o, "Source", vstr(""));
        return vobj(o);
    }
    if (hash_gets(g_funcs, name, &v)) {
        int k = hash_find(g_funcs, vstr(name));
        obj_set(o, "CommandType", vstr(v.sb->is_filter ? "Filter" : "Function"));
        obj_set(o, "Name", g_funcs->k[k]);
        obj_set(o, "Definition", vstr(v.sb->text ? v.sb->text->s : ""));
        obj_set(o, "ScriptBlock", v);
        obj_set(o, "Version", vstr(""));
        obj_set(o, "Source", vstr(""));
        Arr *ps = arr_new(v.sb->nparams);
        for (int i = 0; i < v.sb->nparams; i++) arr_push(ps, (V){.t = V_STR, .s = v.sb->params[i].name});
        obj_set(o, "Parameters", varr(ps));
        return vobj(o);
    }
    const Builtin *bi = find_builtin(name);
    if (bi) {
        obj_set(o, "CommandType", vstr("Cmdlet"));
        obj_set(o, "Name", vstr(bi->name));
        obj_set(o, "Definition", vstr(bi->name));
        obj_set(o, "Version", vstr("7.4.0.0"));
        obj_set(o, "Source", vstr("Microsoft.PowerShell.Utility"));
        o->tostr = str_c(bi->name);
        return vobj(o);
    }
    char *p = find_in_path(name);
    if (p) {
        int len = strlen(name);
        bool ps1 = len > 4 && ieq(name + len - 4, ".ps1");
        obj_set(o, "CommandType", vstr(ps1 ? "ExternalScript" : "Application"));
        obj_set(o, "Name", vstr(base_name(name)));
        obj_set(o, "Definition", vstr(p));
        obj_set(o, "Version", vstr(""));
        obj_set(o, "Source", vstr(p));
        obj_set(o, "Path", vstr(p));
        return vobj(o);
    }
    return vnull;
}

static void bi_get_command(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    V *nv = barg_pos(c, "Name", 0);
    Arr *pats = nv ? items_of(*nv) : items_of(vstr("*"));
    const char *type = bstr(c, "CommandType", -1, 0);
    const char *verb = bstr(c, "Verb", -1, 0), *noun = bstr(c, "Noun", -1, 0);
    for (int p = 0; p < pats->n; p++) {
        const char *pat = cstr(pats->v[p]);
        if (!has_wildcard(pat)) {
            V ci = cmdinfo_for(pat);
            if (is_nullish(ci)) {
                write_error("System.Management.Automation.CommandNotFoundException",
                            "CommandNotFoundException,Microsoft.PowerShell.Commands.GetCommandCommand", vstr(pat),
                            "The term '%s' is not recognized as a name of a cmdlet, function, script file, or executable program.\n"
                            "Check the spelling of the name, or if a path was included, verify that the path is correct and try again.", pat);
                continue;
            }
            g_out->put(g_out, ci);
            continue;
        }
        Arr *all = arr_new(64);
        for (int i = 0; i < g_aliases->n; i++) arr_push(all, cmdinfo_for(cstr(g_aliases->k[i])));
        for (int i = 0; i < g_funcs->n; i++) arr_push(all, cmdinfo_for(cstr(g_funcs->k[i])));
        for (int i = 0; i < nbuiltins; i++) arr_push(all, cmdinfo_for(builtins[i].name));
        if (type && (icontains(type, "Application") || ieq(type, "All"))) {
            // programs on the PATH
            const char *path = getenv("PATH");
            if (!path) path = "/bin";
            char *copy = xstrdup(path), *save;
            for (char *d = strtok_r(copy, ":", &save); d; d = strtok_r(0, ":", &save)) {
                int n;
                char **names = dir_names(d, false, &n);
                for (int i = 0; i < n; i++) {
                    Obj *o = obj_new("System.Management.Automation.CommandInfo");
                    char *full = path_join(d, names[i]);
                    obj_set(o, "CommandType", vstr("Application"));
                    obj_set(o, "Name", vstr(names[i]));
                    obj_set(o, "Definition", vstr(full));
                    obj_set(o, "Version", vstr(""));
                    obj_set(o, "Source", vstr(full));
                    obj_set(o, "Path", vstr(full));
                    o->tostr = str_c(names[i]);
                    arr_push(all, vobj(o));
                }
            }
        }
        sort_values(all->v, all->n, vstr("Name"), false, false);
        for (int i = 0; i < all->n; i++) {
            V ci = all->v[i];
            const char *nm = cstr(get_member(ci, vstr("Name"), false));
            if (!wild_match(pat, nm, false)) continue;
            if (type && !ieq(type, "All") && !icontains(type, cstr(get_member(ci, vstr("CommandType"), false)))) continue;
            const char *dash = strchr(nm, '-');
            if (verb && (!dash || !wild_match(verb, cstr(vstrn(nm, dash - nm)), false))) continue;
            if (noun && (!dash || !wild_match(noun, dash + 1, false))) continue;
            g_out->put(g_out, ci);
        }
    }
}

static void spec_syntax(SB *b, const char *spec, bool sw) {
    if (!spec) return;
    const char *p = spec;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != ' ' && *e != '|') e++;
        if (sw) sb_printf(b, " [-%.*s]", (int)(e - p), p);
        else sb_printf(b, " [-%.*s <Object>]", (int)(e - p), p);
        while (*e && *e != ' ') e++;
        p = e;
    }
}

static void bi_get_help(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    const char *name = bstr(c, "Name", 0, 0);
    SB b = {0};
    if (!name) {
        sb_puts(&b, "\nTOPIC\n    PowerShell on exs\n\nSHORT DESCRIPTION\n"
                    "    pwsh runs PowerShell scripts: objects flow through pipelines between cmdlets.\n\n"
                    "    Get-Command            lists the cmdlets, functions and aliases\n"
                    "    Get-Help <name>        shows how to call one\n"
                    "    Get-Member             shows the properties and methods of objects\n"
                    "    Get-ChildItem | Where-Object Length -gt 1kb | Sort-Object Length\n");
        g_out->put(g_out, vstr_sb(&b));
        return;
    }
    Str *real = resolve_alias(str_c(name));
    const Builtin *bi = find_builtin(real->s);
    V f;
    sb_printf(&b, "\nNAME\n    %s\n\nSYNTAX\n    %s", bi ? bi->name : real->s, bi ? bi->name : real->s);
    if (bi) {
        spec_syntax(&b, bi->params, false);
        spec_syntax(&b, bi->switches, true);
    } else if (hash_gets(g_funcs, real->s, &f)) {
        for (int i = 0; i < f.sb->nparams; i++) {
            Param *p = &f.sb->params[i];
            if (p->is_switch) sb_printf(&b, " [-%s]", p->name->s);
            else sb_printf(&b, " [-%s <%s>]", p->name->s, p->type ? p->type->s : "Object");
        }
    } else {
        write_error("System.Management.Automation.ItemNotFoundException", "HelpNotFound", vstr(name),
                    "Get-Help could not find %s in a help file in this session.", name);
        return;
    }
    sb_puts(&b, "\n\nALIASES\n");
    bool any = false;
    for (int i = 0; i < g_aliases->n; i++)
        if (ieq(cstr(g_aliases->v[i]), real->s)) {
            sb_printf(&b, "    %s\n", cstr(g_aliases->k[i]));
            any = true;
        }
    if (!any) sb_puts(&b, "    None\n");
    g_out->put(g_out, vstr_sb(&b));
}

static void bi_get_alias(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    V *nv = barg_pos(c, "Name", 0);
    Arr *pats = nv ? items_of(*nv) : items_of(vstr("*"));
    const char *def = bstr(c, "Definition", -1, 0);
    Arr *all = arr_new(g_aliases->n);
    for (int i = 0; i < g_aliases->n; i++) arr_push(all, cmdinfo_for(cstr(g_aliases->k[i])));
    sort_values(all->v, all->n, vstr("Name"), false, false);
    for (int p = 0; p < pats->n; p++) {
        const char *pat = cstr(pats->v[p]);
        bool any = false;
        for (int i = 0; i < all->n; i++) {
            if (!wild_match(pat, cstr(get_member(all->v[i], vstr("Name"), false)), false)) continue;
            if (def && !wild_match(def, cstr(get_member(all->v[i], vstr("Definition"), false)), false)) continue;
            g_out->put(g_out, all->v[i]);
            any = true;
        }
        if (!any && !has_wildcard(pat))
            write_error("System.Management.Automation.ItemNotFoundException", "ItemNotFoundException,Microsoft.PowerShell.Commands.GetAliasCommand",
                        vstr(pat), "Cannot find alias because alias '%s' does not exist.", pat);
    }
}

static void bi_set_alias(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    const char *name = bstr(c, "Name", 0, 0), *value = bstr(c, "Value", 1, 0);
    if (!name || !value) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: Name Value.");
    if (ieq(c->bi->name, "New-Alias") && hash_gets(g_aliases, name, 0) && !bsw(c, "Force")) {
        write_error("System.Management.Automation.SessionStateException", "AliasAlreadyExists,Microsoft.PowerShell.Commands.NewAliasCommand",
                    vstr(name), "The alias is not allowed, because an alias with the name '%s' already exists.", name);
        return;
    }
    hash_remove(g_aliases, vstr(name));
    hash_sets(g_aliases, name, vstr(value));
    if (bsw(c, "PassThru")) g_out->put(g_out, cmdinfo_for(name));
}

// --- variables ---

static Scope *scope_arg(Cmd *c) {
    const char *s = bstr(c, "Scope", -1, 0);
    if (!s) return g_scope;
    if (ieq(s, "Global")) return g_global;
    if (ieq(s, "Script")) return g_script ? g_script : g_global;
    if (ieq(s, "Local")) return g_scope;
    int up = atoi(s);
    Scope *sc = g_scope;
    while (up-- > 0 && sc->parent) sc = sc->parent;
    return sc;
}

static void bi_get_variable(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    V *nv = barg_pos(c, "Name", 0);
    Arr *pats = nv ? items_of(*nv) : items_of(vstr("*"));
    bool vo = bsw(c, "ValueOnly");
    bool scoped = barg(c, "Scope") != 0;
    Scope *only = scoped ? scope_arg(c) : 0;
    for (int p = 0; p < pats->n; p++) {
        const char *pat = cstr(pats->v[p]);
        if (!has_wildcard(pat)) {
            V v;
            bool found = false;
            if (only) found = hash_gets(only->vars, pat, &v);
            else found = lookup_var(pat, &v);
            if (!found && (ieq(pat, "true") || ieq(pat, "false") || ieq(pat, "null") || ieq(pat, "PWD") || ieq(pat, "Error"))) {
                v = get_var(pat);
                found = true;
            }
            if (!found) {
                write_error("System.Management.Automation.ItemNotFoundException", "VariableNotFound,Microsoft.PowerShell.Commands.GetVariableCommand",
                            vstr(pat), "Cannot find a variable with the name '%s'.", pat);
                continue;
            }
            g_out->put(g_out, vo ? v : variable_info(str_c(pat), v));
            continue;
        }
        Arr *all;
        if (only) {
            all = arr_new(only->vars->n);
            for (int i = 0; i < only->vars->n; i++) arr_push(all, variable_info(to_str(only->vars->k[i]), only->vars->v[i]));
            sort_values(all->v, all->n, vstr("Name"), false, false);
        } else {
            all = provider_items(2, "*");
        }
        for (int i = 0; i < all->n; i++) {
            V name = get_member(all->v[i], vstr("Name"), false);
            if (!wild_match(pat, cstr(name), false)) continue;
            if (vo) g_out->put(g_out, get_member(all->v[i], vstr("Value"), false));
            else g_out->put(g_out, all->v[i]);
        }
    }
}

static void bi_set_variable(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->input) c->input = arr_new(4);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *nv = barg_pos(c, "Name", 0);
    if (!nv) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: Name.");
    V *vv = barg_pos(c, "Value", 1);
    V val = c->input ? collapse(c->input) : vv ? *vv : vnull;
    Scope *s = scope_arg(c);
    Arr *names = items_of(*nv);
    for (int i = 0; i < names->n; i++) {
        const char *n = cstr(names->v[i]);
        if (ieq(c->bi->name, "New-Variable") && hash_gets(s->vars, n, 0) && !bsw(c, "Force")) {
            write_error("System.Management.Automation.SessionStateException", "VariableAlreadyExists,Microsoft.PowerShell.Commands.NewVariableCommand",
                        vstr(n), "A variable with name '%s' already exists.", n);
            continue;
        }
        if (ieq(c->bi->name, "Clear-Variable")) val = vnull;
        hash_sets(s->vars, n, val);
        if (bsw(c, "PassThru")) g_out->put(g_out, variable_info(str_c(n), val));
    }
}

static void bi_remove_variable(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    V *nv = barg_pos(c, "Name", 0);
    Arr *names = nv ? items_of(*nv) : arr_new(0);
    bool scoped = barg(c, "Scope") != 0;
    for (int i = 0; i < names->n; i++) {
        const char *n = cstr(names->v[i]);
        bool done = false;
        if (scoped) done = hash_remove(scope_arg(c)->vars, vstr(n));
        else
            for (Scope *s = g_scope; s && !done; s = s->parent) done = hash_remove(s->vars, vstr(n));
        if (!done)
            write_error("System.Management.Automation.ItemNotFoundException", "VariableNotFound,Microsoft.PowerShell.Commands.RemoveVariableCommand",
                        vstr(n), "Cannot find a variable with the name '%s'.", n);
    }
}

// --- the host ---

static struct termios g_saved_tio;
static bool g_raw_on;

static void raw_off(void) {
    if (g_raw_on) {
        tcsetattr(0, TCSANOW, &g_saved_tio);
        g_raw_on = false;
    }
}

static void bi_read_host(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    const char *prompt = bstr(c, "Prompt", 0, 0);
    host_flush();
    if (prompt) printf("%s: ", prompt);
    fflush(stdout);
    bool secret = bsw(c, "AsSecureString") || bsw(c, "MaskInput");
    struct termios t, old;
    bool tty = isatty(0);
    if (secret && tty && tcgetattr(0, &old) == 0) {
        t = old;
        t.c_lflag &= ~ECHO;
        tcsetattr(0, TCSANOW, &t);
    }
    SB b = {0};
    int ch;
    bool any = false;
    while ((ch = fgetc(stdin)) != EOF) {
        any = true;
        if (ch == '\n') break;
        if (ch != '\r') sb_putc(&b, ch);
    }
    if (secret && tty) {
        tcsetattr(0, TCSANOW, &old);
        putchar('\n');
    }
    clearerr(stdin);
    if (!any && !tty) {
        g_out->put(g_out, vnull);
        return;
    }
    g_out->put(g_out, vstr_sb(&b));
}

static void bi_clear_host(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    host_flush();
    fputs("\033[2J\033[H", stdout);
    fflush(stdout);
}

static void bi_get_host(Cmd *c, int ph, V in) {
    if (ph == PH_END) g_out->put(g_out, get_var("Host"));
}

static void bi_get_history(Cmd *c, int ph, V in) {
    if (ph != PH_END || !g_history) return;
    int64_t count = bint(c, "Count", -1, g_history->n);
    for (int i = g_history->n - (int)(count < g_history->n ? count : g_history->n); i < g_history->n; i++) {
        Obj *o = obj_new("Microsoft.PowerShell.Commands.HistoryInfo");
        obj_set(o, "Id", vint(i + 1));
        obj_set(o, "CommandLine", g_history->v[i]);
        obj_set(o, "ExecutionStatus", vstr("Completed"));
        o->tostr = to_str(g_history->v[i]);
        g_out->put(g_out, vobj(o));
    }
}
static void bi_clear_history(Cmd *c, int ph, V in) {
    if (ph == PH_END && g_history) g_history->n = 0;
}

// --- processes ---

static V process_obj(int pid, int ppid, const char *name, double cpu, double mem_bytes) {
    Obj *o = obj_new("System.Diagnostics.Process");
    obj_set(o, "Id", vint(pid));
    obj_set(o, "ProcessName", vstr(name));
    obj_set(o, "Name", vstr(name));
    obj_set(o, "CPU", vdbl(cpu));
    obj_set(o, "WorkingSet", vint((int64_t)mem_bytes));
    obj_set(o, "WS", vint((int64_t)mem_bytes));
    obj_set(o, "PM", vint((int64_t)mem_bytes));
    obj_set(o, "ParentId", vint(ppid));
    obj_set(o, "Path", vstr(""));
    o->tostr = str_c(cstr(vstrf("System.Diagnostics.Process (%s)", name)));
    return vobj(o);
}

static Arr *process_list(void) {
    Arr *out = arr_new(16);
#ifdef HAVE_EXS
    struct exs_procinfo ps[256];
    int n = exs_proclist(ps, 256);
    for (int i = 0; i < n; i++)
        arr_push(out, process_obj(ps[i].pid, ps[i].ppid, ps[i].name, ps[i].cpu_ticks / 100.0, ps[i].mem_kib * 1024.0));
#else
    DIR *d = opendir("/proc");
    struct dirent *e;
    long hz = sysconf(_SC_CLK_TCK), page = sysconf(_SC_PAGESIZE);
    while (d && (e = readdir(d))) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char path[300];
        snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
        int len;
        char *t = read_file(path, &len);
        if (!t) continue;
        char *lp = strchr(t, '('), *rp = strrchr(t, ')');
        if (!lp || !rp) continue;
        char name[64];
        snprintf(name, sizeof name, "%.*s", (int)(rp - lp - 1), lp + 1);
        int ppid = 0;
        unsigned long ut = 0, st = 0;
        long rss = 0;
        sscanf(rp + 2, "%*c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu %*d %*d %*d %*d %*d %*d %*u %*u %ld", &ppid, &ut, &st, &rss);
        arr_push(out, process_obj(atoi(e->d_name), ppid, name, (ut + st) / (double)hz, (double)rss * page));
    }
    if (d) closedir(d);
#endif
    sort_values(out->v, out->n, vstr("ProcessName"), false, false);
    return out;
}

static void bi_get_process(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    Arr *all = process_list();
    V *nv = barg_pos(c, "Name", 0), *idv = barg(c, "Id");
    if (idv) {
        Arr *ids = items_of(*idv);
        for (int k = 0; k < ids->n; k++) {
            bool found = false;
            for (int i = 0; i < all->n; i++)
                if (to_int(get_member(all->v[i], vstr("Id"), false)) == to_int(ids->v[k])) {
                    g_out->put(g_out, all->v[i]);
                    found = true;
                }
            if (!found)
                write_error("Microsoft.PowerShell.Commands.ProcessCommandException", "NoProcessFoundForGivenId,Microsoft.PowerShell.Commands.GetProcessCommand",
                            ids->v[k], "Cannot find a process with the process identifier %lld.", (long long)to_int(ids->v[k]));
        }
        return;
    }
    Arr *pats = nv ? items_of(*nv) : items_of(vstr("*"));
    for (int k = 0; k < pats->n; k++) {
        const char *pat = cstr(pats->v[k]);
        bool found = false;
        for (int i = 0; i < all->n; i++)
            if (wild_match(pat, cstr(get_member(all->v[i], vstr("ProcessName"), false)), false)) {
                g_out->put(g_out, all->v[i]);
                found = true;
            }
        if (!found && !has_wildcard(pat))
            write_error("Microsoft.PowerShell.Commands.ProcessCommandException", "NoProcessFoundForGivenName,Microsoft.PowerShell.Commands.GetProcessCommand",
                        vstr(pat), "Cannot find a process with the name \"%s\". Verify the process name and call the cmdlet again.", pat);
    }
}

static void stop_one(Cmd *c, V p) {
    int pid = (int)to_int(get_member(p, vstr("Id"), false));
    if (kill(pid, bsw(c, "Force") ? SIGKILL : SIGTERM) != 0)
        write_error("Microsoft.PowerShell.Commands.ProcessCommandException", "CouldNotStopProcess,Microsoft.PowerShell.Commands.StopProcessCommand",
                    p, "Cannot stop process \"%s (%d)\": %s", cstr(get_member(p, vstr("ProcessName"), false)), pid, strerror(errno));
    else if (bsw(c, "PassThru")) g_out->put(g_out, p);
}

static void bi_stop_process(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        stop_one(c, in);
        return;
    }
    if (ph != PH_END || c->got_input) return;
    V *io = barg(c, "InputObject");
    if (io) {
        Arr *a = items_of(*io);
        for (int i = 0; i < a->n; i++) stop_one(c, a->v[i]);
        return;
    }
    V *idv = barg_pos(c, "Id", 0);
    V *nv = barg(c, "Name");
    Arr *all = process_list();
    if (idv) {
        Arr *ids = items_of(*idv);
        for (int k = 0; k < ids->n; k++) {
            bool found = false;
            for (int i = 0; i < all->n; i++)
                if (to_int(get_member(all->v[i], vstr("Id"), false)) == to_int(ids->v[k])) stop_one(c, all->v[i]), found = true;
            if (!found)
                write_error("Microsoft.PowerShell.Commands.ProcessCommandException", "NoProcessFoundForGivenId,Microsoft.PowerShell.Commands.StopProcessCommand",
                            ids->v[k], "Cannot find a process with the process identifier %lld.", (long long)to_int(ids->v[k]));
        }
    }
    if (nv) {
        Arr *pats = items_of(*nv);
        for (int k = 0; k < pats->n; k++)
            for (int i = 0; i < all->n; i++)
                if (wild_match(cstr(pats->v[k]), cstr(get_member(all->v[i], vstr("ProcessName"), false)), false)) stop_one(c, all->v[i]);
    }
}

static void bi_start_process(Cmd *c, int ph, V in) {
    if (ph != PH_END) return;
    const char *file = bstr(c, "FilePath", 0, 0);
    if (!file) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: FilePath.");
    char *path = find_in_path(file);
    if (!path) {
        write_error("System.InvalidOperationException", "InvalidOperationException,Microsoft.PowerShell.Commands.StartProcessCommand",
                    vstr(file), "This command cannot be run due to the error: No such file or directory.");
        return;
    }
    V *al = barg_pos(c, "ArgumentList", 1);
    Arr *args = al ? items_of(*al) : arr_new(0);
    char **argv = xmalloc(sizeof(char *) * (args->n * 8 + 2));
    int argc = 0;
    argv[argc++] = xstrdup(file);
    for (int i = 0; i < args->n; i++) {
        // a single string of arguments is split at spaces
        const char *s = cstr(args->v[i]);
        if (args->n == 1 && strchr(s, ' ')) {
            char *copy = xstrdup(s), *save;
            for (char *t = strtok_r(copy, " ", &save); t; t = strtok_r(0, " ", &save)) {
                argv = xrealloc(argv, sizeof(char *) * (argc + 2));
                argv[argc++] = t;
            }
        } else {
            argv[argc++] = xstrdup(s);
        }
    }
    argv[argc] = 0;
    const char *wd = bstr(c, "WorkingDirectory", -1, 0);
    const char *rout = bstr(c, "RedirectStandardOutput", -1, 0), *rerr = bstr(c, "RedirectStandardError", -1, 0);
    const char *rin = bstr(c, "RedirectStandardInput", -1, 0);
    host_flush();
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        if (wd && chdir(full_path(wd)) != 0) _exit(127);
        if (rout) {
            int fd = open(full_path(rout), O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) dup2(fd, 1), close(fd);
        }
        if (rerr) {
            int fd = open(full_path(rerr), O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) dup2(fd, 2), close(fd);
        }
        if (rin) {
            int fd = open(full_path(rin), O_RDONLY);
            if (fd >= 0) dup2(fd, 0), close(fd);
        }
        execv(path, argv);
        _exit(127);
    }
    if (pid < 0) {
        write_error("System.InvalidOperationException", "InvalidOperationException", vstr(file), "%s", strerror(errno));
        return;
    }
    int status = 0;
    bool waited = bsw(c, "Wait");
    if (waited)
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    if (bsw(c, "PassThru")) {
        V p = process_obj(pid, getpid(), base_name(file), 0, 0);
        if (waited) {
            obj_set(p.o, "HasExited", vbool(true));
            obj_set(p.o, "ExitCode", vint(WIFEXITED(status) ? WEXITSTATUS(status) : 1));
        }
        g_out->put(g_out, p);
    }
}

// --- running code ---

static void bi_invoke_expression(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        c->sv[0] = in;
        c->n1 = 1;
        return;
    }
    if (ph != PH_END) return;
    V *cv = c->n1 ? &c->sv[0] : barg_pos(c, "Command", 0);
    if (!cv || is_nullish(*cv)) return;
    Str *text = to_str(*cv);
    Source *src = xcalloc(1, sizeof(Source));
    src->name = "";
    src->text = text->s;
    src->len = text->len;
    bool ok;
    Block *b = parse_source(src, &ok);
    if (!ok) throw_rec(g_exc);
    invoke_block(b, 0, 0, g_out, true, 0, 0);
    if (g_ctl == CTL_RETURN) g_ctl = CTL_NONE;
}

static void bi_invoke_command(Cmd *c, int ph, V in) {
    if (ph == PH_PROCESS) {
        if (!c->input) c->input = arr_new(4);
        arr_push(c->input, in);
        return;
    }
    if (ph != PH_END) return;
    V *sb = barg_pos(c, "ScriptBlock", 0);
    if (!sb || sb->t != V_SB) bind_error(c, "Cannot process command because of one or more missing mandatory parameters: ScriptBlock.");
    if (barg(c, "ComputerName") || barg(c, "Session"))
        throw_msg("System.NotSupportedException", "Remoting is not supported on exs.");
    V *al = barg(c, "ArgumentList");
    Arr *args = al ? items_of(*al) : pos_from(c, 1);
    RawArg *raw = xmalloc(sizeof(RawArg) * (args->n + 1));
    for (int i = 0; i < args->n; i++) raw[i] = (RawArg){0, 0, args->v[i], false};
    if (c->input) hash_sets(g_scope->vars, "input", varr(c->input));
    invoke_block(sb->sb, raw, args->n, g_out, bsw(c, "NoNewScope"), 0, 0);
    if (g_ctl == CTL_RETURN) g_ctl = CTL_NONE;
}

// --- the table of cmdlets ---

static const Builtin builtins[] = {
    {"Add-Content", "ac", "NoNewline PassThru Force", "Path LiteralPath|PSPath Value Encoding", bi_add_content},
    {"Add-Member", "", "PassThru Force", "InputObject MemberType|Type Name Value SecondValue NotePropertyName NotePropertyValue NotePropertyMembers TypeName", bi_add_member},
    {"Clear-Content", "clc", "Force", "Path LiteralPath", bi_clear_content},
    {"Clear-History", "clhy", "", "Id Count CommandLine", bi_clear_history},
    {"Clear-Host", "cls", "", "", bi_clear_host},
    {"Clear-Variable", "clv", "PassThru Force", "Name Scope Include Exclude", bi_set_variable},
    {"Compare-Object", "compare", "IncludeEqual ExcludeDifferent PassThru CaseSensitive", "ReferenceObject DifferenceObject Property SyncWindow Culture", bi_compare_object},
    {"ConvertFrom-Csv", "", "UseCulture", "InputObject Delimiter Header", bi_convertfrom_csv},
    {"ConvertFrom-Json", "", "AsHashtable NoEnumerate", "InputObject Depth DateKind", bi_convertfrom_json},
    {"ConvertTo-Csv", "", "NoTypeInformation|NTI IncludeTypeInformation|ITI UseCulture NoHeader", "InputObject Delimiter UseQuotes QuoteFields", bi_convertto_csv},
    {"ConvertTo-Json", "", "Compress EnumsAsStrings AsArray", "InputObject Depth EscapeHandling", bi_convertto_json},
    {"Convert-Path", "cvpa", "", "Path LiteralPath|PSPath", bi_convert_path},
    {"Copy-Item", "cpi copy", "Recurse Force PassThru Container", "Path LiteralPath Destination Filter Include Exclude", bi_copy_item},
    {"Export-Csv", "epcsv", "Append Force NoClobber NoTypeInformation|NTI IncludeTypeInformation|ITI UseCulture NoHeader", "Path LiteralPath InputObject Delimiter Encoding UseQuotes QuoteFields", bi_export_csv},
    {"ForEach-Object", "% foreach", "", "Process Begin End MemberName ArgumentList|Args InputObject RemainingScripts", bi_foreach_object},
    {"Format-List", "fl", "Force", "Property GroupBy View InputObject", bi_format_list},
    {"Format-Table", "ft", "AutoSize HideTableHeaders Wrap Force RepeatHeader", "Property GroupBy View InputObject", bi_format_table},
    {"Format-Wide", "fw", "AutoSize Force", "Property Column GroupBy View InputObject", bi_format_wide},
    {"Get-Alias", "gal", "", "Name Definition Exclude Scope", bi_get_alias},
    {"Get-ChildItem", "gci ls dir", "Recurse|s Force File|af Directory|ad|d Name Hidden|ah ReadOnly|ar System FollowSymlink", "Path LiteralPath|PSPath Filter Include Exclude Depth Attributes", bi_get_childitem},
    {"Get-Command", "gcm", "All ListImported Syntax", "Name CommandType|Type Module Noun Verb", bi_get_command},
    {"Get-Content", "gc type", "Raw Wait Force", "Path LiteralPath|PSPath TotalCount|Head|First Tail|Last ReadCount Encoding Delimiter", bi_get_content},
    {"Get-Date", "", "AsUTC", "Date Format UFormat Year Month Day Hour Minute Second Millisecond DisplayHint UnixTimeSeconds", bi_get_date},
    {"Get-Help", "help", "Full Detailed Examples Online", "Name Parameter Category", bi_get_help},
    {"Get-History", "h history ghy", "", "Id Count", bi_get_history},
    {"Get-Host", "", "", "", bi_get_host},
    {"Get-Item", "gi", "Force", "Path LiteralPath|PSPath Filter Include Exclude Stream", bi_get_item},
    {"Get-Location", "gl pwd", "Stack", "PSProvider PSDrive StackName", bi_get_location},
    {"Get-Member", "gm", "Static Force", "Name MemberType|Type InputObject View", bi_get_member},
    {"Get-Process", "gps", "IncludeUserName Module FileVersionInfo", "Name|ProcessName Id|PID InputObject", bi_get_process},
    {"Get-Random", "", "Shuffle", "Maximum Minimum InputObject Count SetSeed", bi_get_random},
    {"Get-Unique", "gu", "AsString OnType CaseInsensitive", "InputObject", bi_get_unique},
    {"Get-Uptime", "", "Since", "", bi_get_uptime},
    {"Get-Variable", "gv", "ValueOnly", "Name Scope Include Exclude", bi_get_variable},
    {"Group-Object", "group", "NoElement AsHashTable|AHT AsString CaseSensitive", "Property InputObject Culture", bi_group_object},
    {"Import-Csv", "ipcsv", "UseCulture", "Path LiteralPath|PSPath Delimiter Header Encoding", bi_import_csv},
    {"Import-Module", "ipmo", "Force Global PassThru AsCustomObject DisableNameChecking", "Name Prefix MinimumVersion RequiredVersion", bi_nop},
    {"Invoke-Command", "icm", "NoNewScope", "ScriptBlock ArgumentList|Args InputObject ComputerName|Cn Session", bi_invoke_command},
    {"Invoke-Expression", "iex", "", "Command", bi_invoke_expression},
    {"Join-Path", "", "Resolve", "Path ChildPath AdditionalChildPath", bi_join_path},
    {"Join-String", "", "SingleQuote DoubleQuote UseCulture", "Property Separator OutputPrefix|op OutputSuffix|os FormatString InputObject", bi_join_string},
    {"Measure-Command", "", "", "Expression InputObject", bi_measure_command},
    {"Measure-Object", "measure", "Sum Average Maximum Minimum Line Word Character AllStats StandardDeviation IgnoreWhiteSpace", "Property InputObject", bi_measure_object},
    {"Move-Item", "mi move", "Force PassThru", "Path LiteralPath Destination Filter Include Exclude", bi_move_item},
    {"New-Alias", "nal", "PassThru Force", "Name Value Description Option Scope", bi_set_alias},
    {"New-Guid", "", "", "", bi_new_guid},
    {"New-Item", "ni", "Force", "Path Name ItemType|Type Value", bi_new_item},
    {"New-Object", "", "Strict", "TypeName ArgumentList|Args Property ComObject", bi_new_object},
    {"New-TimeSpan", "", "", "Start|LastWriteTime End Days Hours Minutes Seconds Milliseconds", bi_new_timespan},
    {"New-Variable", "nv", "PassThru Force", "Name Value Scope Option Description Visibility", bi_set_variable},
    {"Out-Default", "", "Transcript", "InputObject", bi_out_host},
    {"Out-File", "", "Append Force NoClobber NoNewline", "FilePath|Path LiteralPath Encoding Width InputObject", bi_out_file},
    {"Out-Host", "oh", "Paging", "InputObject", bi_out_host},
    {"Out-Null", "", "", "InputObject", bi_out_null},
    {"Out-String", "", "Stream NoNewline", "Width InputObject", bi_out_string},
    {"Pop-Location", "popd", "PassThru", "StackName", bi_pop_location},
    {"Push-Location", "pushd", "PassThru", "Path LiteralPath StackName", bi_push_location},
    {"Read-Host", "", "AsSecureString MaskInput", "Prompt", bi_read_host},
    {"Remove-Item", "ri del erase rd", "Recurse|r Force", "Path LiteralPath|PSPath Filter Include Exclude Stream", bi_remove_item},
    {"Remove-Variable", "rv", "Force", "Name Scope Include Exclude", bi_remove_variable},
    {"Rename-Item", "rni ren", "Force PassThru", "Path LiteralPath NewName", bi_rename_item},
    {"Resolve-Path", "rvpa", "Relative", "Path LiteralPath|PSPath RelativeBasePath", bi_resolve_path},
    {"Select-Object", "select", "Unique Wait CaseInsensitive", "Property ExcludeProperty ExpandProperty First Last Skip SkipLast Index SkipIndex InputObject", bi_select_object},
    {"Select-String", "sls", "SimpleMatch CaseSensitive NotMatch AllMatches Quiet List Raw NoEmphasis", "Pattern Path LiteralPath InputObject Context Encoding Include Exclude", bi_select_string},
    {"Set-Alias", "sal", "PassThru Force", "Name Value Description Option Scope", bi_set_alias},
    {"Set-Content", "sc", "NoNewline PassThru Force", "Path LiteralPath|PSPath Value Encoding", bi_set_content},
    {"Set-Item", "si", "Force PassThru", "Path LiteralPath Value", bi_set_item},
    {"Set-Location", "sl cd chdir", "PassThru", "Path LiteralPath|PSPath StackName", bi_set_location},
    {"Set-PSDebug", "", "Off Strict", "Trace Step", bi_nop},
    {"Set-StrictMode", "", "Off", "Version", bi_nop},
    {"Set-Variable", "set", "PassThru Force", "Name Value Scope Option Description Visibility", bi_set_variable},
    {"Sort-Object", "", "Descending Unique CaseSensitive Stable", "Property Top Bottom InputObject Culture", bi_sort_object},
    {"Split-Path", "", "Parent Leaf LeafBase Extension Qualifier NoQualifier IsAbsolute Resolve", "Path LiteralPath", bi_split_path},
    {"Start-Process", "saps start", "Wait NoNewWindow PassThru UseNewEnvironment", "FilePath ArgumentList|Args WorkingDirectory RedirectStandardOutput RedirectStandardError RedirectStandardInput", bi_start_process},
    {"Start-Sleep", "", "", "Seconds Milliseconds|ms Duration", bi_start_sleep},
    {"Stop-Process", "spps", "Force PassThru", "Id Name InputObject", bi_stop_process},
    {"Tee-Object", "", "Append", "FilePath|Path LiteralPath Variable InputObject Encoding", bi_tee_object},
    {"Test-Path", "", "IsValid", "Path LiteralPath|PSPath PathType|Type Filter Include Exclude OlderThan NewerThan", bi_test_path},
    {"Where-Object", "? where", "EQ|IEQ CEQ NE|INE CNE GT|IGT CGT GE|IGE CGE LT|ILT CLT LE|ILE CLE Like|ILike CLike NotLike|INotLike CNotLike Match|IMatch CMatch NotMatch|INotMatch CNotMatch Contains|IContains CContains NotContains|INotContains CNotContains In|IIn CIn NotIn|INotIn CNotIn Is IsNot Not",
     "FilterScript Property Value InputObject", bi_where_object},
    {"Write-Debug", "", "", "Message", bi_write_debug},
    {"Write-Error", "", "", "Message|Msg Exception ErrorRecord Category ErrorId TargetObject RecommendedAction CategoryActivity CategoryReason CategoryTargetName CategoryTargetType", bi_write_error},
    {"Write-Host", "", "NoNewline", "Object Separator ForegroundColor|fg BackgroundColor|bg", bi_write_host},
    {"Write-Information", "", "", "MessageData|Msg Tags", bi_write_information},
    {"Write-Output", "echo write", "NoEnumerate", "InputObject", bi_write_output},
    {"Write-Progress", "", "Completed", "Activity Status Id PercentComplete SecondsRemaining CurrentOperation ParentId SourceId", bi_nop},
    {"Write-Verbose", "", "", "Message", bi_write_verbose},
    {"Write-Warning", "", "", "Message", bi_write_warning},
};
static int nbuiltins = sizeof builtins / sizeof builtins[0];

static const Builtin *find_builtin(const char *name) {
    int lo = 0, hi = nbuiltins - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int r = icmp(name, builtins[mid].name);
        if (!r) return &builtins[mid];
        if (r < 0) hi = mid - 1;
        else lo = mid + 1;
    }
    return 0;
}

// --- parsing and running source text ---

static Block *parse_source(Source *src, bool *ok) {
    P p;
    Block *b = parse_script(&p, src);
    if (b) {
        *ok = true;
        return b;
    }
    *ok = false;
    Node *at = xcalloc(1, sizeof(Node));
    at->src = src;
    at->pos = p.err_pos;
    Node *save = g_cur;
    g_cur = at;
    V exc = make_exception("System.Management.Automation.ParseException", p.err);
    g_exc = make_error_rec(exc, p.incomplete ? "IncompleteParseException" : "ParseException", vnull);
    V ci;
    if (obj_get(g_exc.o, "CategoryInfo", &ci)) {
        obj_set(ci.o, "Category", vstr("ParserError"));
        ci.o->tostr = str_c("ParserError");
    }
    g_cur = save;
    return 0;
}

// Runs code; reports errors that nothing caught. Returns false if a terminating error stopped it.
static bool run_protected(void (*fn)(void *), void *arg) {
    Catch c;
    c.prev = g_catch;
    g_catch = &c;
    Scope *save_scope = g_scope;
    Sink *save_out = g_out;
    if (!setjmp(c.jb)) {
        fn(arg);
        g_catch = c.prev;
        return true;
    }
    g_catch = c.prev;
    g_scope = save_scope;
    g_out = save_out;
    g_ea = -1;
    g_err_mode = 0;
    g_depth = 0;
    g_in_method = false;
    V rec = g_exc;
    V exc = get_member(rec, vstr("Exception"), false);
    if (exc.t == V_OBJ && !strcmp(exc.o->type->s, "System.Management.Automation.PipelineStoppedException")) {
        host_flush();
        return false;
    }
    if (exc.t == V_OBJ && !strcmp(exc.o->type->s, "System.Management.Automation.ExitException")) return true;
    arr_insert(g_errors, 0, rec);
    show_error(rec, 0);
    return false;
}

typedef struct {
    Block *b;
    RawArg *raw;
    int nraw;
    const char *path;
    bool dot;
} RunReq;

static void run_req(void *arg) {
    RunReq *r = arg;
    Cmd *c = cmd_new();
    c->kind = CK_FUNC;
    c->sb = r->b;
    c->raw = r->raw;
    c->nraw = r->nraw;
    c->dot = r->dot;
    c->out = g_host;
    c->name = str_c(r->path ? r->path : "<ScriptBlock>");
    if (r->path) {
        c->is_script = true;
        c->script_path = str_c(r->path);
    }
    cmd_begin(c);
    if (g_ctl == CTL_EXIT) return;
    cmd_end(c);
    if (g_ctl == CTL_RETURN) g_ctl = CTL_NONE;
}

// Parses and runs text at the top level (in the global scope). Returns false on errors.
static bool run_text(const char *name, const char *text, int len) {
    Source *src = xcalloc(1, sizeof(Source));
    src->name = name;
    src->text = text;
    src->len = len;
    bool ok;
    Block *b = parse_source(src, &ok);
    if (!ok) {
        arr_insert(g_errors, 0, g_exc);
        show_error(g_exc, 0);
        g_last_ok = false;
        return false;
    }
    RunReq r = {b, 0, 0, 0, true};
    bool done = run_protected(run_req, &r);
    host_close();
    if (!done) g_last_ok = false;
    return done;
}

static int run_script_file(const char *path, char **args, int nargs) {
    bool ok;
    char *found = strchr(path, '/') ? xstrdup(path) : 0;
    if (!found) {
        struct stat st;
        found = stat(path, &st) == 0 ? xstrdup(path) : find_in_path(path);
    }
    if (!found) {
        fprintf(stderr, "The argument '%s' is not recognized as the name of a script file. Check the spelling of the name, or if a path was included, verify that the path is correct and try again.\n", path);
        return 64;
    }
    Block *b = load_script(found, &ok);
    if (!ok) {
        V exc = get_member(g_exc, vstr("Exception"), false);
        if (!strcmp(exc.o->type->s, "System.IO.FileNotFoundException")) {
            fprintf(stderr, "pwsh: cannot read '%s': %s\n", path, cstr(get_member(exc, vstr("Message"), false)));
            return 64;
        }
        show_error(g_exc, 0);
        return 1;
    }
    RawArg *raw = xmalloc(sizeof(RawArg) * (nargs + 1));
    int n = 0;
    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (a[0] == '-' && isalpha((unsigned char)a[1])) {
            const char *colon = strchr(a, ':');
            if (colon) raw[n++] = (RawArg){1, str_new(a + 1, colon - a - 1), vstr(colon + 1), true};
            else raw[n++] = (RawArg){1, str_c(a + 1), vnull, false};
        } else {
            raw[n++] = (RawArg){0, 0, vstr(a), false};
        }
    }
    RunReq r = {b, raw, n, found, false};
    bool done = run_protected(run_req, &r);
    host_close();
    if (g_ctl == CTL_EXIT) return g_exit_code;
    return done ? 0 : 1;
}

// --- the interactive prompt ---

static void raw_on(void) {
    struct termios t;
    if (tcgetattr(0, &g_saved_tio) != 0) return;
    t = g_saved_tio;
    t.c_lflag &= ~(ICANON | ECHO | ISIG);
    t.c_iflag &= ~(ICRNL | IXON);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &t);
    g_raw_on = true;
}

static int read_key(void) {
    unsigned char ch;
    for (;;) {
        ssize_t r = read(0, &ch, 1);
        if (r == 1) return ch;
        if (r < 0 && errno == EINTR) continue;
        return -1;
    }
}

static void redraw(const char *prompt, SB *line, int cur) {
    fputs("\r\033[K", stdout);
    fputs(prompt, stdout);
    fwrite(line->s ? line->s : "", 1, line->len, stdout);
    // move the cursor back to cur
    int back = text_width(line->s ? line->s + cur : "", line->len - cur);
    if (back) printf("\033[%dD", back);
    fflush(stdout);
}

// Completions for the word before the cursor.
static Arr *complete_word(const char *word, bool first) {
    Arr *out = arr_new(8);
    int wl = strlen(word);
    if (word[0] == '$') {
        Arr *vars = provider_items(2, "*");
        for (int i = 0; i < vars->n; i++) {
            const char *n = cstr(get_member(vars->v[i], vstr("Name"), false));
            if (iprefix(word + 1, n) || !word[1]) arr_push(out, vstrf("$%s", n));
        }
        return out;
    }
    if (word[0] == '-' && !first) return out;
    if (first && !strchr(word, '/')) {
        for (int i = 0; i < nbuiltins; i++)
            if (ieqn(builtins[i].name, word, wl)) arr_push(out, vstr(builtins[i].name));
        for (int i = 0; i < g_funcs->n; i++)
            if (ieqn(cstr(g_funcs->k[i]), word, wl)) arr_push(out, g_funcs->k[i]);
    }
    // file names
    const char *sl = strrchr(word, '/');
    char dir[PATH_MAX];
    const char *base = sl ? sl + 1 : word;
    if (sl) snprintf(dir, sizeof dir, "%.*s", (int)(sl - word + 1), word);
    else dir[0] = 0;
    int n;
    char **names = dir_names(dir[0] ? full_path(dir) : ".", base[0] == '.', &n);
    for (int i = 0; i < n; i++) {
        if (strncmp(names[i], base, strlen(base))) continue;
        char *full = path_join(dir[0] ? full_path(dir) : cwd(), names[i]);
        V v = vstrf("%s%s%s", dir, names[i], is_dir(full) ? "/" : "");
        if (first && !sl && !is_dir(full)) v = vstrf("./%s", names[i]);
        arr_push(out, v);
    }
    return out;
}

static void tab_complete(const char *prompt, SB *line, int *cur) {
    int st = *cur;
    while (st > 0 && !strchr(" \t|;(", line->s[st - 1])) st--;
    bool first = true;
    for (int i = st - 1; i >= 0; i--) {
        if (strchr("|;(", line->s[i])) break;
        if (!isspace((unsigned char)line->s[i])) first = false;
    }
    char *word = xstrndup(line->s + st, *cur - st);
    Arr *c = complete_word(word, first);
    if (!c->n) return;
    // the longest common prefix
    const char *f = cstr(c->v[0]);
    int pl = strlen(f);
    for (int i = 1; i < c->n; i++) {
        const char *s = cstr(c->v[i]);
        int k = 0;
        while (k < pl && s[k] && lower(s[k]) == lower(f[k])) k++;
        pl = k;
    }
    if (c->n > 1 && pl <= (int)strlen(word)) {
        fputs("\r\n", stdout);
        for (int i = 0; i < c->n && i < 200; i++) printf("%s  ", cstr(c->v[i]));
        fputs("\r\n", stdout);
        redraw(prompt, line, *cur);
        return;
    }
    char *ins = xstrndup(f, pl);
    SB nl = {0};
    sb_putn(&nl, line->s, st);
    sb_puts(&nl, ins);
    if (c->n == 1 && ins[pl - 1] != '/') sb_putc(&nl, ' ');
    int ncur = nl.len;
    sb_putn(&nl, line->s + *cur, line->len - *cur);
    *line = nl;
    *cur = ncur;
    redraw(prompt, line, *cur);
}

// Reads a line with editing and history; returns 0 at end of input.
static char *read_line(const char *prompt) {
    if (!isatty(0)) {
        fputs(prompt, stdout);
        fflush(stdout);
        SB b = {0};
        int ch;
        bool any = false;
        while ((ch = fgetc(stdin)) != EOF) {
            any = true;
            if (ch == '\n') break;
            sb_putc(&b, ch);
        }
        if (!any) return 0;
        return sb_take(&b);
    }
    raw_on();
    fputs(prompt, stdout);
    fflush(stdout);
    SB line = {0};
    sb_grow(&line, 64);
    int cur = 0;
    int hist = g_history ? g_history->n : 0;
    char *result = 0;
    for (;;) {
        int k = read_key();
        if (k < 0) break;
        if (k == '\r' || k == '\n') {
            fputs("\r\n", stdout);
            result = xstrndup(line.s, line.len);
            break;
        }
        if (k == 4) { // Ctrl+D
            if (!line.len) {
                fputs("\r\n", stdout);
                break;
            }
            if (cur < line.len) {
                memmove(line.s + cur, line.s + cur + 1, line.len - cur - 1);
                line.len--;
            }
        } else if (k == 3) { // Ctrl+C
            fputs("^C\r\n", stdout);
            result = xstrdup("\x03");
            break;
        } else if (k == 127 || k == 8) {
            if (cur > 0) {
                int st = cur - 1;
                while (st > 0 && ((unsigned char)line.s[st] & 0xC0) == 0x80) st--;
                memmove(line.s + st, line.s + cur, line.len - cur);
                line.len -= cur - st;
                cur = st;
            }
        } else if (k == 1) {
            cur = 0;
        } else if (k == 5) {
            cur = line.len;
        } else if (k == 11) {
            line.len = cur;
        } else if (k == 21) {
            memmove(line.s, line.s + cur, line.len - cur);
            line.len -= cur;
            cur = 0;
        } else if (k == 12) {
            fputs("\033[2J\033[H", stdout);
        } else if (k == 9) {
            tab_complete(prompt, &line, &cur);
            continue;
        } else if (k == 27) {
            int a = read_key();
            if (a != '[' && a != 'O') continue;
            int b = read_key();
            int arg = 0;
            while (b >= '0' && b <= '9') {
                arg = arg * 10 + b - '0';
                b = read_key();
            }
            if (b == 'A' || b == 'B') {
                if (!g_history || !g_history->n) continue;
                if (b == 'A' && hist > 0) hist--;
                else if (b == 'B' && hist < g_history->n) hist++;
                line.len = 0;
                if (hist < g_history->n) sb_puts(&line, cstr(g_history->v[hist]));
                cur = line.len;
            } else if (b == 'C') {
                if (cur < line.len) {
                    cur++;
                    while (cur < line.len && ((unsigned char)line.s[cur] & 0xC0) == 0x80) cur++;
                }
            } else if (b == 'D') {
                if (cur > 0) {
                    cur--;
                    while (cur > 0 && ((unsigned char)line.s[cur] & 0xC0) == 0x80) cur--;
                }
            } else if (b == 'H') {
                cur = 0;
            } else if (b == 'F') {
                cur = line.len;
            } else if (b == '~' && arg == 3) {
                if (cur < line.len) {
                    int e = cur + 1;
                    while (e < line.len && ((unsigned char)line.s[e] & 0xC0) == 0x80) e++;
                    memmove(line.s + cur, line.s + e, line.len - e);
                    line.len -= e - cur;
                }
            } else if (b == '~' && (arg == 1 || arg == 7)) {
                cur = 0;
            } else if (b == '~' && (arg == 4 || arg == 8)) {
                cur = line.len;
            }
        } else if (k >= 32) {
            sb_grow(&line, 1);
            memmove(line.s + cur + 1, line.s + cur, line.len - cur);
            line.s[cur] = (char)k;
            line.len++;
            cur++;
        }
        redraw(prompt, &line, cur);
    }
    raw_off();
    return result;
}

static char *prompt_text(void) {
    V f;
    if (hash_gets(g_funcs, "prompt", &f)) {
        Catch c;
        c.prev = g_catch;
        g_catch = &c;
        char *r = 0;
        if (!setjmp(c.jb)) {
            Arr *out = invoke_block_args(f.sb, 0, 0, 0, 0);
            SB b = {0};
            for (int i = 0; i < out->n; i++) sb_puts(&b, cstr(out->v[i]));
            r = sb_take(&b);
        }
        g_catch = c.prev;
        g_ctl = CTL_NONE;
        if (r) return r;
    }
    return xstrdup(cstr(vstrf("PS %s> ", cwd())));
}

static void on_sigint(int sig) {
    (void)sig;
    g_sigint = 1;
}

static int repl(void) {
    bool tty = isatty(0);
    for (;;) {
        g_sigint = 0;
        SB text = {0};
        char *pr = prompt_text();
        char *line = read_line(tty ? pr : "");
        if (!line) break;
        if (!strcmp(line, "\x03")) continue;
        sb_puts(&text, line);
        // more lines while the statement is not complete
        for (;;) {
            Source src = {"", text.s ? text.s : "", text.len};
            P p;
            Block *b = parse_script(&p, &src);
            if (b || !p.incomplete) break;
            char *more = read_line(tty ? ">> " : "");
            if (!more || !strcmp(more, "\x03")) {
                text.len = 0;
                break;
            }
            if (!*more) break; // an empty line ends the statement (and shows the error)
            sb_putc(&text, '\n');
            sb_puts(&text, more);
        }
        if (!text.len) continue;
        char *code = xstrndup(text.s, text.len);
        bool blank = true;
        for (char *q = code; *q; q++)
            if (!isspace((unsigned char)*q)) blank = false;
        if (blank) continue;
        if (!g_history) g_history = arr_new(32);
        arr_push(g_history, vstr(code));
        run_text("", code, strlen(code));
        if (g_ctl == CTL_EXIT) return g_exit_code;
        g_ctl = CTL_NONE;
    }
    return g_last_ok ? 0 : 1;
}

// --- start-up ---

static void init_session(int argc, char **argv) {
    g_global = scope_new(0);
    g_scope = g_script = g_global;
    g_funcs = hash_new();
    g_aliases = hash_new();
    g_classes = hash_new();
    g_errors = arr_new(8);
    g_host_sink.base.put = host_put;
    g_host = &g_host_sink.base;
    g_out = g_host;
    g_color_err = isatty(2);
    g_color_out = isatty(1);
    for (int i = 0; i < nbuiltins; i++) {
        const char *a = builtins[i].aliases;
        while (a && *a) {
            while (*a == ' ') a++;
            const char *e = a;
            while (*e && *e != ' ') e++;
            if (e > a) hash_set(g_aliases, vstrn(a, e - a), vstr(builtins[i].name));
            a = e;
        }
    }
    Hash *g = g_global->vars;
    bool ok;
    Hash *pvt = hash_new();
    pvt->ordered = true;
    hash_sets(pvt, "PSVersion", version_new("7.4.0", &ok));
    hash_sets(pvt, "PSEdition", vstr("Core"));
    hash_sets(pvt, "GitCommitId", vstr("7.4.0-exs"));
#ifdef HAVE_EXS
    hash_sets(pvt, "OS", vstr("exs"));
#else
    hash_sets(pvt, "OS", vstr("Linux"));
#endif
    hash_sets(pvt, "Platform", vstr("Unix"));
    Arr *compat = arr_new(4);
    arr_push(compat, version_new("1.0", &ok));
    arr_push(compat, version_new("2.0", &ok));
    arr_push(compat, version_new("3.0", &ok));
    arr_push(compat, version_new("4.0", &ok));
    arr_push(compat, version_new("5.0", &ok));
    arr_push(compat, version_new("5.1", &ok));
    arr_push(compat, version_new("6.0", &ok));
    arr_push(compat, version_new("7.0", &ok));
    hash_sets(pvt, "PSCompatibleVersions", varr(compat));
    hash_sets(pvt, "PSRemotingProtocolVersion", version_new("2.3", &ok));
    hash_sets(pvt, "SerializationVersion", version_new("1.1.0.1", &ok));
    hash_sets(pvt, "WSManStackVersion", version_new("3.0", &ok));
    hash_sets(g, "PSVersionTable", vhash(pvt));
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/";
    hash_sets(g, "HOME", vstr(home));
    hash_sets(g, "PID", vint(getpid()));
    hash_sets(g, "PSHOME", vstr("/usr/lib/pwsh"));
#ifdef HAVE_EXS
    hash_sets(g, "IsLinux", vbool(false));
    hash_sets(g, "IsExs", vbool(true));
#else
    hash_sets(g, "IsLinux", vbool(true));
    hash_sets(g, "IsExs", vbool(false));
#endif
    hash_sets(g, "IsWindows", vbool(false));
    hash_sets(g, "IsMacOS", vbool(false));
    hash_sets(g, "IsCoreCLR", vbool(true));
    hash_sets(g, "ErrorActionPreference", vstr("Continue"));
    hash_sets(g, "WarningPreference", vstr("Continue"));
    hash_sets(g, "VerbosePreference", vstr("SilentlyContinue"));
    hash_sets(g, "DebugPreference", vstr("SilentlyContinue"));
    hash_sets(g, "InformationPreference", vstr("SilentlyContinue"));
    hash_sets(g, "ProgressPreference", vstr("Continue"));
    hash_sets(g, "ConfirmPreference", vstr("High"));
    hash_sets(g, "WhatIfPreference", vbool(false));
    hash_sets(g, "FormatEnumerationLimit", vint(4));
    hash_sets(g, "MaximumHistoryCount", vint(4096));
    hash_sets(g, "NestedPromptLevel", vint(0));
    hash_sets(g, "ShellId", vstr("Microsoft.PowerShell"));
    hash_sets(g, "PSCulture", vstr("en-US"));
    hash_sets(g, "PSUICulture", vstr("en-US"));
    hash_sets(g, "PSEdition", vstr("Core"));
    hash_sets(g, "LASTEXITCODE", vnull);
    hash_sets(g, "PROFILE", vstrf("%s/.config/powershell/Microsoft.PowerShell_profile.ps1", strcmp(home, "/") ? home : ""));
    Obj *host = obj_new("System.Management.Automation.Internal.Host.InternalHost");
    obj_set(host, "Name", vstr("ConsoleHost"));
    obj_set(host, "Version", version_new("7.4.0", &ok));
    obj_set(host, "InstanceId", new_guid());
    obj_set(host, "CurrentCulture", vstr("en-US"));
    obj_set(host, "CurrentUICulture", vstr("en-US"));
    hash_sets(g, "Host", vobj(host));
    Obj *ctx = obj_new("System.Management.Automation.EngineIntrinsics");
    hash_sets(g, "ExecutionContext", vobj(ctx));
    Arr *args = arr_new(argc);
    for (int i = 0; i < argc; i++) arr_push(args, vstr(argv[i]));
    hash_sets(g, "args", varr(args));
    setenv("PWD", cwd(), 1);
    if (!g_types) g_types = hash_new();
    // .NET enums scripts use often
    static const char prelude[] =
        "enum StringComparison { CurrentCulture; CurrentCultureIgnoreCase; InvariantCulture; InvariantCultureIgnoreCase; Ordinal; OrdinalIgnoreCase }\n"
        "[Flags()] enum StringSplitOptions { None = 0; RemoveEmptyEntries = 1; TrimEntries = 2 }\n"
        "enum ConsoleColor { Black; DarkBlue; DarkGreen; DarkCyan; DarkRed; DarkMagenta; DarkYellow; Gray; DarkGray; Blue; Green; Cyan; Red; Magenta; Yellow; White }\n"
        "enum MidpointRounding { ToEven; AwayFromZero; ToZero; ToNegativeInfinity; ToPositiveInfinity }\n"
        "enum ActionPreference { SilentlyContinue; Stop; Continue; Inquire; Ignore; Suspend; Break }\n";
    run_text("", prelude, sizeof prelude - 1);
}

static void usage(void) {
    puts("Usage: pwsh [-NoProfile] [-NoLogo] [-Command <text> | -File <script.ps1> [args] | <script.ps1> [args]]\n"
         "\n"
         "  -Command, -c <text>   run PowerShell text (- reads it from standard input)\n"
         "  -File, -f <path>      run a script with its arguments\n"
         "  -NoProfile, -nop      do not run the profile script\n"
         "  -NoExit               stay at the prompt after -Command/-File\n"
         "  -Version, -v          show the version\n"
         "\n"
         "With no arguments pwsh starts an interactive prompt.");
}

int main(int argc, char **argv) {
    setvbuf(stdout, 0, _IOFBF, 1 << 14);
    int i = 1;
    bool noprofile = false, noexit = false, nologo = false;
    const char *command = 0, *file = 0;
    char *cmdbuf = 0;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1]) break;
        const char *o = a + 1;
        if (*o == '-') o++;
        if (ieq(o, "NoProfile") || ieq(o, "nop")) noprofile = true;
        else if (ieq(o, "NoLogo") || ieq(o, "nol")) nologo = true;
        else if (ieq(o, "NoExit") || ieq(o, "noe")) noexit = true;
        else if (ieq(o, "NonInteractive") || ieq(o, "noni") || ieq(o, "Login") || ieq(o, "l") || ieq(o, "Interactive") || ieq(o, "i")) {
        } else if ((ieq(o, "ExecutionPolicy") || ieq(o, "ep") || ieq(o, "OutputFormat") || ieq(o, "of") || ieq(o, "InputFormat") ||
                    ieq(o, "if") || ieq(o, "WorkingDirectory") || ieq(o, "wd") || ieq(o, "WindowStyle") || ieq(o, "w")) && i + 1 < argc) {
            if (ieq(o, "WorkingDirectory") || ieq(o, "wd")) {
                if (chdir(argv[i + 1]) != 0) fprintf(stderr, "pwsh: %s: %s\n", argv[i + 1], strerror(errno));
            }
            i++;
        } else if (ieq(o, "Version") || ieq(o, "v")) {
            puts("PowerShell 7.4.0 (exs pwsh 1.0)");
            return 0;
        } else if (ieq(o, "Help") || ieq(o, "h") || ieq(o, "?")) {
            usage();
            return 0;
        } else if (ieq(o, "Command") || ieq(o, "c")) {
            i++;
            if (i >= argc) {
                fputs("pwsh: -Command needs a value\n", stderr);
                return 64;
            }
            if (!strcmp(argv[i], "-")) {
                command = "-";
                i++;
                break;
            }
            SB b = {0};
            for (; i < argc; i++) {
                if (b.len) sb_putc(&b, ' ');
                sb_puts(&b, argv[i]);
            }
            cmdbuf = sb_take(&b);
            command = cmdbuf;
            break;
        } else if (ieq(o, "File") || ieq(o, "f")) {
            i++;
            if (i >= argc) {
                fputs("pwsh: -File needs a value\n", stderr);
                return 64;
            }
            file = argv[i++];
            break;
        } else {
            fprintf(stderr, "pwsh: unknown option '%s' (try pwsh -Help)\n", a);
            return 64;
        }
    }
    if (!command && !file && i < argc) file = argv[i++];
    init_session(file ? argc - i : 0, argv + i);
    signal(SIGINT, on_sigint);
    signal(SIGPIPE, SIG_IGN);
    atexit(raw_off);
    bool interactive = !command && !file;
    g_interactive = interactive;
    if ((interactive || noexit) && !noprofile) {
        V prof = get_var("PROFILE");
        struct stat st;
        if (stat(cstr(prof), &st) == 0) {
            int len;
            char *t = read_file(cstr(prof), &len);
            if (t) run_text(cstr(prof), t, len);
        }
    }
    int code = 0;
    if (file) {
        if (!strcmp(file, "-")) {
            command = "-";
        } else {
            code = run_script_file(file, argv + i, argc - i);
            fflush(stdout);
            if (!noexit) return code;
            g_ctl = CTL_NONE;
        }
    }
    if (command) {
        if (!strcmp(command, "-")) {
            int len;
            char *t = read_file("/dev/stdin", &len);
            if (!t) {
                SB b = {0};
                int ch;
                while ((ch = fgetc(stdin)) != EOF) sb_putc(&b, ch);
                t = sb_take(&b);
                len = b.len;
            }
            run_text("", t, len);
        } else {
            run_text("", command, strlen(command));
        }
        fflush(stdout);
        if (g_ctl == CTL_EXIT) return g_exit_code;
        if (!noexit) return g_last_ok ? 0 : 1;
        g_ctl = CTL_NONE;
    }
    if (interactive && isatty(0) && !nologo) {
        printf("PowerShell 7.4.0 (exs)\n");
        fflush(stdout);
    }
    code = repl();
    fflush(stdout);
    return code;
}
