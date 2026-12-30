// graphql: GraphQL for exs. It reads a schema in the GraphQL schema language,
// checks it, and runs queries against local data kept as JSON.
//
//   graphql [-s SCHEMA] [-d DATA] [-v VARIABLES] [-o OPERATION] [-c] [QUERY | -f FILE]
//   graphql -s SCHEMA --check | -p
//
// The query is parsed into a syntax tree, validated against the schema with
// the rules of the GraphQL specification (fields, arguments, fragments,
// variables, directives, value types), and executed: every field is resolved
// from the data, completed to its declared type (non-null, lists, scalars,
// enums, objects, interfaces and unions), and errors go into "errors" with
// their locations and paths, as a GraphQL server answers. Introspection
// (__schema, __type, __typename) works on every schema.
//
// Resolving: the data file is a JSON object, the root value of every
// operation. A field reads the property of its name from the parent object.
// A field that returns one item from a JSON list, or a list with arguments,
// is filtered: each argument keeps the items whose property of the same name
// is equal to it, or holds it when the property is a list (a "tag" argument
// also looks in "tags"); first/limit, last and offset/skip count instead.
// The @from directive in a schema reads another property or joins lists:
//
//   author: User @from(path: "/users", by: "authorId")   # users[id == authorId]
//   posts: [Post] @from(path: "/posts", match: "authorId", by: "id")
//
// A value of an interface or union type names its type in "__typename"
// (unless only one type fits).
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define VERSION "1.0"

// --- memory -----------------------------------------------------------------------------------
// Everything lives until graphql exits, so it comes from an arena.

struct block {
    struct block *next;
    size_t used, size;
    long long data[];
};
static struct block *arena;

static _Noreturn void out_of_memory(void) {
    fputs("graphql: out of memory\n", stderr);
    exit(2);
}

static void *alloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!arena || arena->used + n > arena->size) {
        size_t size = n > 65536 ? n : 65536;
        struct block *b = malloc(sizeof(*b) + size);
        if (!b) out_of_memory();
        b->next = arena;
        b->used = 0;
        b->size = size;
        arena = b;
    }
    void *p = (char *)arena->data + arena->used;
    arena->used += n;
    memset(p, 0, n);
    return p;
}

static char *dup_n(const char *s, size_t n) {
    char *p = alloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static char *sdup(const char *s) { return dup_n(s, strlen(s)); }

static char *fmt(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(NULL, 0, f, ap);
    va_end(ap);
    char *p = alloc((size_t)n + 1);
    va_start(ap, f);
    vsnprintf(p, (size_t)n + 1, f, ap);
    va_end(ap);
    return p;
}

typedef struct {
    void **v;
    int n, cap;
} Vec;

static void push(Vec *a, void *x) {
    if (a->n == a->cap) {
        int cap = a->cap ? a->cap * 2 : 4;
        void **v = alloc((size_t)cap * sizeof(*v));
        if (a->n) memcpy(v, a->v, (size_t)a->n * sizeof(*v));
        a->v = v;
        a->cap = cap;
    }
    a->v[a->n++] = x;
}

typedef struct {
    char *s;
    int n, cap;
} Buf;

static void put_n(Buf *b, const char *s, int n) {
    if (!b->s || b->n + n + 1 > b->cap) {
        int cap = b->cap > 0 ? b->cap * 2 : 64;
        while (cap < b->n + n + 1) cap *= 2;
        char *p = alloc((size_t)cap);
        if (b->n) memcpy(p, b->s, (size_t)b->n);
        b->s = p;
        b->cap = cap;
    }
    if (n > 0) memcpy(b->s + b->n, s, (size_t)n);
    b->n += n;
    b->s[b->n] = 0;
}

static void put(Buf *b, const char *s) { put_n(b, s, (int)strlen(s)); }
static void putc_(Buf *b, char c) { put_n(b, &c, 1); }

static void putf(Buf *b, const char *f, ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(tmp, sizeof(tmp), f, ap);
    va_end(ap);
    if (n < (int)sizeof(tmp)) {
        put_n(b, tmp, n);
        return;
    }
    char *p = alloc((size_t)n + 1);
    va_start(ap, f);
    vsnprintf(p, (size_t)n + 1, f, ap);
    va_end(ap);
    put_n(b, p, n);
}

static const char *buf_str(Buf *b) { return b->s ? b->s : ""; }

// Appends the UTF-8 encoding of code point c.
static void put_utf8(Buf *b, unsigned c) {
    char s[4];
    int n;
    if (c < 0x80) s[0] = (char)c, n = 1;
    else if (c < 0x800) s[0] = (char)(0xC0 | c >> 6), s[1] = (char)(0x80 | (c & 63)), n = 2;
    else if (c < 0x10000)
        s[0] = (char)(0xE0 | c >> 12), s[1] = (char)(0x80 | (c >> 6 & 63)), s[2] = (char)(0x80 | (c & 63)), n = 3;
    else
        s[0] = (char)(0xF0 | c >> 18), s[1] = (char)(0x80 | (c >> 12 & 63)), s[2] = (char)(0x80 | (c >> 6 & 63)),
        s[3] = (char)(0x80 | (c & 63)), n = 4;
    put_n(b, s, n);
}

// --- JSON values --------------------------------------------------------------------------------

enum { J_NULL, J_BOOL, J_INT, J_FLOAT, J_STRING, J_LIST, J_OBJECT };

typedef struct Json Json;
struct Json {
    int kind;
    bool b;
    long long i;
    double f;
    const char *s;
    Vec items; // list items, or object values
    Vec keys;  // object keys (const char *)
};

static Json json_null_value = {.kind = J_NULL};
#define JNULL (&json_null_value)

static Json *jnew(int kind) {
    Json *j = alloc(sizeof(*j));
    j->kind = kind;
    return j;
}
static Json *jstr(const char *s) {
    Json *j = jnew(J_STRING);
    j->s = s;
    return j;
}
static Json *jint(long long i) {
    Json *j = jnew(J_INT);
    j->i = i;
    return j;
}
static Json *jfloat(double f) {
    Json *j = jnew(J_FLOAT);
    j->f = f;
    return j;
}
static Json *jbool(bool b) {
    Json *j = jnew(J_BOOL);
    j->b = b;
    return j;
}

static Json *jget(const Json *o, const char *key) {
    if (!o || o->kind != J_OBJECT) return NULL;
    for (int i = 0; i < o->keys.n; i++)
        if (!strcmp(o->keys.v[i], key)) return o->items.v[i];
    return NULL;
}

static void jset(Json *o, const char *key, Json *v) {
    for (int i = 0; i < o->keys.n; i++)
        if (!strcmp(o->keys.v[i], key)) {
            o->items.v[i] = v;
            return;
        }
    push(&o->keys, (void *)key);
    push(&o->items, v);
}

static bool is_number(const Json *j) { return j->kind == J_INT || j->kind == J_FLOAT; }
static double num(const Json *j) { return j->kind == J_INT ? (double)j->i : j->f; }

static bool jequal(const Json *a, const Json *b) {
    if (is_number(a) && is_number(b)) return num(a) == num(b);
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case J_NULL: return true;
    case J_BOOL: return a->b == b->b;
    case J_STRING: return !strcmp(a->s, b->s);
    case J_LIST:
        if (a->items.n != b->items.n) return false;
        for (int i = 0; i < a->items.n; i++)
            if (!jequal(a->items.v[i], b->items.v[i])) return false;
        return true;
    case J_OBJECT:
        if (a->keys.n != b->keys.n) return false;
        for (int i = 0; i < a->keys.n; i++) {
            Json *v = jget(b, a->keys.v[i]);
            if (!v || !jequal(a->items.v[i], v)) return false;
        }
        return true;
    }
    return false;
}

// JSON text. Parse errors longjmp to json_fail with a message.
static jmp_buf *json_fail;
static char json_err[256];

struct jparser {
    const char *s, *start;
};

static _Noreturn void jerror(struct jparser *p, const char *msg) {
    int line = 1, col = 1;
    for (const char *c = p->start; c < p->s; c++)
        if (*c == '\n') line++, col = 1;
        else col++;
    snprintf(json_err, sizeof(json_err), "%d:%d: %s", line, col, msg);
    longjmp(*json_fail, 1);
}

static void jskip(struct jparser *p) {
    for (;;) {
        while (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r') p->s++;
        if (p->s[0] == '/' && p->s[1] == '/') { // comments, as in .jsonc
            while (*p->s && *p->s != '\n') p->s++;
        } else break;
    }
}

static unsigned hex4(const char *s, bool *ok) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else {
            *ok = false;
            return 0;
        }
    }
    return v;
}

static const char *jstring(struct jparser *p) {
    Buf b = {0};
    p->s++;
    for (;;) {
        unsigned char c = (unsigned char)*p->s;
        if (!c) jerror(p, "unterminated string");
        if (c == '"') break;
        if (c < 0x20) jerror(p, "control character in string");
        if (c != '\\') {
            putc_(&b, (char)c);
            p->s++;
            continue;
        }
        c = (unsigned char)p->s[1];
        p->s += 2;
        switch (c) {
        case '"': putc_(&b, '"'); break;
        case '\\': putc_(&b, '\\'); break;
        case '/': putc_(&b, '/'); break;
        case 'b': putc_(&b, '\b'); break;
        case 'f': putc_(&b, '\f'); break;
        case 'n': putc_(&b, '\n'); break;
        case 'r': putc_(&b, '\r'); break;
        case 't': putc_(&b, '\t'); break;
        case 'u': {
            bool ok = true;
            unsigned u = hex4(p->s, &ok);
            if (!ok) jerror(p, "bad \\u escape");
            p->s += 4;
            if (u >= 0xD800 && u < 0xDC00 && p->s[0] == '\\' && p->s[1] == 'u') {
                unsigned lo = hex4(p->s + 2, &ok);
                if (ok && lo >= 0xDC00 && lo < 0xE000) {
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    p->s += 6;
                }
            }
            put_utf8(&b, u);
            break;
        }
        default: p->s--; jerror(p, "bad escape in string");
        }
    }
    p->s++;
    return b.s ? b.s : sdup("");
}

static Json *jvalue(struct jparser *p, int depth) {
    if (depth > 500) jerror(p, "nested too deeply");
    jskip(p);
    char c = *p->s;
    if (c == '{') {
        Json *o = jnew(J_OBJECT);
        p->s++;
        jskip(p);
        if (*p->s == '}') {
            p->s++;
            return o;
        }
        for (;;) {
            jskip(p);
            if (*p->s != '"') jerror(p, "expected a string key");
            const char *k = jstring(p);
            jskip(p);
            if (*p->s != ':') jerror(p, "expected ':'");
            p->s++;
            jset(o, k, jvalue(p, depth + 1));
            jskip(p);
            if (*p->s == ',') {
                p->s++;
                continue;
            }
            if (*p->s == '}') {
                p->s++;
                return o;
            }
            jerror(p, "expected ',' or '}'");
        }
    }
    if (c == '[') {
        Json *l = jnew(J_LIST);
        p->s++;
        jskip(p);
        if (*p->s == ']') {
            p->s++;
            return l;
        }
        for (;;) {
            push(&l->items, jvalue(p, depth + 1));
            jskip(p);
            if (*p->s == ',') {
                p->s++;
                continue;
            }
            if (*p->s == ']') {
                p->s++;
                return l;
            }
            jerror(p, "expected ',' or ']'");
        }
    }
    if (c == '"') return jstr(jstring(p));
    if (!strncmp(p->s, "true", 4)) return p->s += 4, jbool(true);
    if (!strncmp(p->s, "false", 5)) return p->s += 5, jbool(false);
    if (!strncmp(p->s, "null", 4)) return p->s += 4, JNULL;
    if (c == '-' || (c >= '0' && c <= '9')) {
        const char *s = p->s;
        if (*s == '-') s++;
        if (!isdigit((unsigned char)*s)) jerror(p, "bad number");
        while (isdigit((unsigned char)*s)) s++;
        bool flt = false;
        if (*s == '.') {
            flt = true;
            s++;
            if (!isdigit((unsigned char)*s)) jerror(p, "bad number");
            while (isdigit((unsigned char)*s)) s++;
        }
        if (*s == 'e' || *s == 'E') {
            flt = true;
            s++;
            if (*s == '+' || *s == '-') s++;
            if (!isdigit((unsigned char)*s)) jerror(p, "bad number");
            while (isdigit((unsigned char)*s)) s++;
        }
        Json *j;
        if (!flt) {
            errno = 0;
            long long v = strtoll(p->s, NULL, 10);
            j = errno ? jfloat(strtod(p->s, NULL)) : jint(v);
        } else j = jfloat(strtod(p->s, NULL));
        p->s = s;
        return j;
    }
    jerror(p, c ? "unexpected character" : "unexpected end of input");
}

// Parses JSON text; on an error returns NULL with the message in json_err.
static Json *json_parse(const char *text) {
    jmp_buf jb, *saved = json_fail;
    json_fail = &jb;
    Json *volatile j = NULL;
    if (!setjmp(jb)) {
        struct jparser p = {text, text};
        j = jvalue(&p, 0);
        jskip(&p);
        if (*p.s) jerror(&p, "unexpected text after the value");
    }
    json_fail = saved;
    return j;
}

static void put_jstring(Buf *b, const char *s) {
    putc_(b, '"');
    for (const unsigned char *c = (const unsigned char *)s; *c; c++) {
        switch (*c) {
        case '"': put(b, "\\\""); break;
        case '\\': put(b, "\\\\"); break;
        case '\n': put(b, "\\n"); break;
        case '\r': put(b, "\\r"); break;
        case '\t': put(b, "\\t"); break;
        case '\b': put(b, "\\b"); break;
        case '\f': put(b, "\\f"); break;
        default:
            if (*c < 0x20) putf(b, "\\u%04x", *c);
            else putc_(b, (char)*c);
        }
    }
    putc_(b, '"');
}

// Numbers are written as JavaScript writes them: the shortest text that reads
// back as the same double, with no ".0" on whole numbers.
static void put_double(Buf *b, double f) {
    if (isnan(f) || isinf(f)) {
        put(b, "null");
        return;
    }
    if (f == floor(f) && fabs(f) < 1e21) {
        putf(b, "%.0f", f);
        return;
    }
    char tmp[40];
    for (int prec = 1; prec <= 17; prec++) {
        snprintf(tmp, sizeof(tmp), "%.*g", prec, f);
        if (strtod(tmp, NULL) == f) break;
    }
    put(b, tmp);
}

static void put_json(Buf *b, const Json *j, int indent, int depth) {
    switch (j->kind) {
    case J_NULL: put(b, "null"); return;
    case J_BOOL: put(b, j->b ? "true" : "false"); return;
    case J_INT: putf(b, "%lld", j->i); return;
    case J_FLOAT: put_double(b, j->f); return;
    case J_STRING: put_jstring(b, j->s); return;
    default: break;
    }
    bool obj = j->kind == J_OBJECT;
    putc_(b, obj ? '{' : '[');
    if (!j->items.n) {
        putc_(b, obj ? '}' : ']');
        return;
    }
    for (int i = 0; i < j->items.n; i++) {
        if (i) putc_(b, ',');
        if (indent) {
            putc_(b, '\n');
            for (int k = 0; k < (depth + 1) * indent; k++) putc_(b, ' ');
        }
        if (obj) {
            put_jstring(b, j->keys.v[i]);
            put(b, indent ? ": " : ":");
        }
        put_json(b, j->items.v[i], indent, depth + 1);
    }
    if (indent) {
        putc_(b, '\n');
        for (int k = 0; k < depth * indent; k++) putc_(b, ' ');
    }
    putc_(b, obj ? '}' : ']');
}

// --- syntax tree --------------------------------------------------------------------------------

enum { V_VAR, V_INT, V_FLOAT, V_STRING, V_BOOL, V_NULL, V_ENUM, V_LIST, V_OBJECT };

typedef struct TypeRef TypeRef;
typedef struct Value Value;
struct Value {
    int kind, line, col;
    const char *s; // variable or enum name, number text, string value
    bool b;
    Vec items; // list items, or object field values
    Vec keys;  // object field names (const char *)
    Vec key_locs; // object field locations (struct loc *)
    // for variables, filled in by validation: the type expected where it is used
    TypeRef *expected;
    bool loc_has_default;
};

struct loc {
    int line, col;
};

enum { TR_NAMED, TR_LIST, TR_NONNULL };
struct TypeRef {
    int kind, line, col;
    const char *name;
    TypeRef *of;
};

typedef struct {
    const char *name;
    int line, col;
    Value *value;
} Arg;

typedef struct {
    const char *name;
    int line, col;
    Vec args; // Arg*
} Dir;

typedef struct Type Type;
typedef struct Field Field;

enum { S_FIELD, S_SPREAD, S_INLINE };
typedef struct Sel Sel;
struct Sel {
    int kind, line, col;
    const char *alias, *name; // a field; a spread names its fragment
    Vec args;                 // Arg*
    Vec dirs;                 // Dir*
    const char *type_cond;    // an inline fragment's type, or NULL
    int cond_line, cond_col;
    Vec sels; // Sel*
    bool has_set;
    // filled in by validation
    Field *def;
    Type *parent;
};

typedef struct {
    const char *name, *type_cond;
    int line, col, cond_line, cond_col;
    Vec dirs, sels;
    bool used, checked;
    int mark;
} Frag;

typedef struct {
    const char *name;
    int line, col, name_line, name_col;
    TypeRef *type;
    Value *def;
    Vec dirs;
    bool used;
} VarDef;

enum { OP_QUERY, OP_MUTATION, OP_SUBSCRIPTION };
static const char *op_names[] = {"query", "mutation", "subscription"};

typedef struct {
    int kind, line, col, name_line, name_col;
    const char *name; // NULL when anonymous
    Vec vars;         // VarDef*
    Vec dirs, sels;
} Op;

// The type system: definitions as written, and later the schema.
enum { K_SCALAR, K_OBJECT, K_INTERFACE, K_UNION, K_ENUM, K_INPUT };
static const char *kind_names[] = {"SCALAR", "OBJECT", "INTERFACE", "UNION", "ENUM", "INPUT_OBJECT"};
static const char *kind_words[] = {"scalar", "type", "interface", "union", "enum", "input"};

typedef struct {
    const char *name;
    int line, col;
} NameRef;

typedef struct {
    const char *name, *desc;
    int line, col;
    TypeRef *type;
    Value *def;
    Vec dirs;
} InputValue;

struct Field {
    const char *name, *desc;
    int line, col;
    Vec args; // InputValue*
    TypeRef *type;
    Vec dirs;
};

typedef struct {
    const char *name, *desc;
    int line, col;
    Vec dirs;
} EnumValue;

struct Type {
    int kind, line, col;
    const char *name, *desc;
    bool extend, builtin;
    Vec fields;  // Field* (object, interface) or InputValue* (input)
    Vec ifaces;  // NameRef*
    Vec members; // NameRef*
    Vec values;  // EnumValue*
    Vec dirs;
    Json *intro; // its __Type, made for introspection
};

typedef struct {
    bool extend;
    int line, col;
    Vec dirs;
    NameRef *ops[3];
} SchemaDef;

enum {
    DL_QUERY, DL_MUTATION, DL_SUBSCRIPTION, DL_FIELD, DL_FRAGMENT_DEFINITION, DL_FRAGMENT_SPREAD,
    DL_INLINE_FRAGMENT, DL_VARIABLE_DEFINITION, DL_SCHEMA, DL_SCALAR, DL_OBJECT, DL_FIELD_DEFINITION,
    DL_ARGUMENT_DEFINITION, DL_INTERFACE, DL_UNION, DL_ENUM, DL_ENUM_VALUE, DL_INPUT_OBJECT,
    DL_INPUT_FIELD_DEFINITION, DL_COUNT
};
static const char *dl_names[] = {
    "QUERY", "MUTATION", "SUBSCRIPTION", "FIELD", "FRAGMENT_DEFINITION", "FRAGMENT_SPREAD", "INLINE_FRAGMENT",
    "VARIABLE_DEFINITION", "SCHEMA", "SCALAR", "OBJECT", "FIELD_DEFINITION", "ARGUMENT_DEFINITION", "INTERFACE",
    "UNION", "ENUM", "ENUM_VALUE", "INPUT_OBJECT", "INPUT_FIELD_DEFINITION"};

typedef struct {
    const char *name, *desc;
    int line, col;
    Vec args; // InputValue*
    bool repeatable, builtin;
    unsigned locations;
    int order[DL_COUNT], norder; // the locations as written
} DirDef;

typedef struct {
    Vec ops, frags;            // executable definitions
    Vec types, dirdefs, schemas; // type system definitions
    Vec sys_names;             // NameRef* of every type system definition, for messages
} Doc;

// --- lexer --------------------------------------------------------------------------------------

enum { T_EOF, T_PUNCT, T_NAME, T_INT, T_FLOAT, T_STRING, T_BLOCK };

typedef struct {
    int kind, line, col;
    const char *text; // punctuator, name, number, or the string's value
} Tok;

typedef struct {
    const char *src, *p, *line_start;
    int line;
    Tok tok;
    const char *file;
    jmp_buf *fail;
    char *err;
    int err_line, err_col;
} Lexer;

static _Noreturn void syntax_error(Lexer *L, int line, int col, const char *f, ...) {
    char msg[300];
    va_list ap;
    va_start(ap, f);
    vsnprintf(msg, sizeof(msg), f, ap);
    va_end(ap);
    L->err = fmt("Syntax Error: %s", msg);
    L->err_line = line;
    L->err_col = col;
    longjmp(*L->fail, 1);
}

static bool name_start(char c) { return c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static bool name_char(char c) { return name_start(c) || (c >= '0' && c <= '9'); }

static const char *tok_desc(const Tok *t) {
    switch (t->kind) {
    case T_EOF: return "<EOF>";
    case T_PUNCT: return fmt("\"%s\"", t->text);
    case T_NAME: return fmt("Name \"%s\"", t->text);
    case T_INT: return fmt("Int \"%s\"", t->text);
    case T_FLOAT: return fmt("Float \"%s\"", t->text);
    case T_STRING: return fmt("String \"%s\"", t->text);
    default: return fmt("BlockString \"%s\"", t->text);
    }
}

static int col_of(Lexer *L, const char *p) { return (int)(p - L->line_start) + 1; }

static void newline(Lexer *L, const char *after) {
    L->line++;
    L->line_start = after;
}

static bool blank(const char *s, int n) {
    for (int i = 0; i < n; i++)
        if (s[i] != ' ' && s[i] != '\t') return false;
    return true;
}

// The value of a block string: common indentation and blank first and last
// lines removed (BlockStringValue in the specification).
static const char *block_value(const char *raw) {
    Vec lines = {0};
    const char *s = raw;
    for (;;) {
        const char *e = s;
        while (*e && *e != '\n' && *e != '\r') e++;
        push(&lines, dup_n(s, (size_t)(e - s)));
        if (!*e) break;
        s = e + (e[0] == '\r' && e[1] == '\n' ? 2 : 1);
    }
    int common = -1;
    for (int i = 1; i < lines.n; i++) {
        const char *l = lines.v[i];
        int ind = 0, len = (int)strlen(l);
        while (ind < len && (l[ind] == ' ' || l[ind] == '\t')) ind++;
        if (ind < len && (common < 0 || ind < common)) common = ind;
    }
    if (common > 0)
        for (int i = 1; i < lines.n; i++) {
            char *l = lines.v[i];
            int len = (int)strlen(l);
            lines.v[i] = l + (len < common ? len : common);
        }
    int first = 0, last = lines.n - 1;
    while (first <= last && blank(lines.v[first], (int)strlen(lines.v[first]))) first++;
    while (last >= first && blank(lines.v[last], (int)strlen(lines.v[last]))) last--;
    Buf b = {0};
    for (int i = first; i <= last; i++) {
        if (i > first) putc_(&b, '\n');
        put(&b, lines.v[i]);
    }
    return b.s ? b.s : sdup("");
}

static void lex_string(Lexer *L, const char *start) {
    int line = L->line, col = col_of(L, start);
    Buf b = {0};
    const char *p = start + 1;
    for (;;) {
        unsigned char c = (unsigned char)*p;
        if (!c || c == '\n' || c == '\r') syntax_error(L, L->line, col_of(L, p), "Unterminated string.");
        if (c == '"') break;
        if (c < 0x20 && c != '\t')
            syntax_error(L, L->line, col_of(L, p), "Invalid character within String: U+%04X.", c);
        if (c != '\\') {
            putc_(&b, (char)c);
            p++;
            continue;
        }
        char e = p[1];
        const char *esc = p;
        p += 2;
        switch (e) {
        case '"': putc_(&b, '"'); break;
        case '\\': putc_(&b, '\\'); break;
        case '/': putc_(&b, '/'); break;
        case 'b': putc_(&b, '\b'); break;
        case 'f': putc_(&b, '\f'); break;
        case 'n': putc_(&b, '\n'); break;
        case 'r': putc_(&b, '\r'); break;
        case 't': putc_(&b, '\t'); break;
        case 'u': {
            unsigned u = 0;
            bool ok = true;
            if (*p == '{') { // \u{1F600}
                const char *q = p + 1;
                int digits = 0;
                while (isxdigit((unsigned char)*q) && digits < 8) {
                    u = u * 16 + (unsigned)(isdigit((unsigned char)*q) ? *q - '0' : (tolower((unsigned char)*q) - 'a' + 10));
                    q++, digits++;
                }
                ok = digits > 0 && *q == '}' && u <= 0x10FFFF && !(u >= 0xD800 && u < 0xE000);
                if (ok) p = q + 1;
            } else {
                u = hex4(p, &ok);
                if (ok) {
                    p += 4;
                    if (u >= 0xD800 && u < 0xDC00) {
                        bool ok2 = p[0] == '\\' && p[1] == 'u';
                        unsigned lo = ok2 ? hex4(p + 2, &ok2) : 0;
                        if (ok2 && lo >= 0xDC00 && lo < 0xE000) {
                            u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        } else ok = false;
                    } else if (u >= 0xDC00 && u < 0xE000) ok = false;
                }
            }
            if (!ok) syntax_error(L, L->line, col_of(L, esc), "Invalid Unicode escape sequence.");
            put_utf8(&b, u);
            break;
        }
        default: syntax_error(L, L->line, col_of(L, esc), "Invalid character escape sequence: \"\\%c\".", e);
        }
    }
    L->tok = (Tok){T_STRING, line, col, b.s ? b.s : sdup("")};
    L->p = p + 1;
}

static void lex_block(Lexer *L, const char *start) {
    int line = L->line, col = col_of(L, start);
    Buf raw = {0};
    const char *p = start + 3;
    for (;;) {
        if (!*p) syntax_error(L, L->line, col_of(L, p), "Unterminated string.");
        if (p[0] == '"' && p[1] == '"' && p[2] == '"') break;
        if (p[0] == '\\' && p[1] == '"' && p[2] == '"' && p[3] == '"') {
            put(&raw, "\"\"\"");
            p += 4;
            continue;
        }
        if (*p == '\n' || *p == '\r') {
            if (p[0] == '\r' && p[1] == '\n') putc_(&raw, *p++);
            putc_(&raw, *p++);
            newline(L, p);
            continue;
        }
        putc_(&raw, *p++);
    }
    L->tok = (Tok){T_BLOCK, line, col, block_value(raw.s ? raw.s : "")};
    L->p = p + 3;
}

static void lex_number(Lexer *L, const char *start) {
    const char *p = start;
    bool flt = false;
    if (*p == '-') p++;
    if (*p == '0') {
        p++;
        if (isdigit((unsigned char)*p))
            syntax_error(L, L->line, col_of(L, p), "Invalid number, unexpected digit after 0: \"%c\".", *p);
    } else {
        if (!isdigit((unsigned char)*p))
            syntax_error(L, L->line, col_of(L, p), "Invalid number, expected digit but got: %s.",
                         *p ? fmt("\"%c\"", *p) : "<EOF>");
        while (isdigit((unsigned char)*p)) p++;
    }
    if (*p == '.') {
        flt = true;
        p++;
        if (!isdigit((unsigned char)*p))
            syntax_error(L, L->line, col_of(L, p), "Invalid number, expected digit but got: %s.",
                         *p ? fmt("\"%c\"", *p) : "<EOF>");
        while (isdigit((unsigned char)*p)) p++;
    }
    if (*p == 'e' || *p == 'E') {
        flt = true;
        p++;
        if (*p == '+' || *p == '-') p++;
        if (!isdigit((unsigned char)*p))
            syntax_error(L, L->line, col_of(L, p), "Invalid number, expected digit but got: %s.",
                         *p ? fmt("\"%c\"", *p) : "<EOF>");
        while (isdigit((unsigned char)*p)) p++;
    }
    if (*p == '.' || name_start(*p))
        syntax_error(L, L->line, col_of(L, p), "Invalid number, expected digit but got: \"%c\".", *p);
    L->tok = (Tok){flt ? T_FLOAT : T_INT, L->line, col_of(L, start), dup_n(start, (size_t)(p - start))};
    L->p = p;
}

static void next(Lexer *L) {
    const char *p = L->p;
    for (;;) {
        if (*p == ' ' || *p == '\t' || *p == ',') p++;
        else if (*p == '\n') newline(L, ++p);
        else if (*p == '\r') {
            p += p[1] == '\n' ? 2 : 1;
            newline(L, p);
        } else if (*p == '#')
            while (*p && *p != '\n' && *p != '\r') p++;
        else if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
        else break;
    }
    int col = col_of(L, p);
    char c = *p;
    if (!c) {
        L->tok = (Tok){T_EOF, L->line, col, ""};
        L->p = p;
        return;
    }
    if (strchr("!$&()=:@[]{}|", c)) {
        L->tok = (Tok){T_PUNCT, L->line, col, dup_n(p, 1)};
        L->p = p + 1;
        return;
    }
    if (c == '.') {
        if (p[1] == '.' && p[2] == '.') {
            L->tok = (Tok){T_PUNCT, L->line, col, "..."};
            L->p = p + 3;
            return;
        }
        syntax_error(L, L->line, col, "Unexpected \".\".");
    }
    if (name_start(c)) {
        const char *e = p;
        while (name_char(*e)) e++;
        L->tok = (Tok){T_NAME, L->line, col, dup_n(p, (size_t)(e - p))};
        L->p = e;
        return;
    }
    if (c == '-' || isdigit((unsigned char)c)) return lex_number(L, p);
    if (c == '"') {
        if (p[1] == '"' && p[2] == '"') return lex_block(L, p);
        return lex_string(L, p);
    }
    if ((unsigned char)c < 0x20 || (unsigned char)c >= 0x7F)
        syntax_error(L, L->line, col, "Unexpected character: U+%04X.", (unsigned char)c);
    syntax_error(L, L->line, col, "Unexpected character: \"%c\".", c);
}

// --- parser -------------------------------------------------------------------------------------

static bool is_punct(Lexer *L, const char *p) { return L->tok.kind == T_PUNCT && !strcmp(L->tok.text, p); }
static bool is_word(Lexer *L, const char *w) { return L->tok.kind == T_NAME && !strcmp(L->tok.text, w); }

static bool skip_punct(Lexer *L, const char *p) {
    if (!is_punct(L, p)) return false;
    next(L);
    return true;
}

static void expect(Lexer *L, const char *p) {
    if (!skip_punct(L, p)) syntax_error(L, L->tok.line, L->tok.col, "Expected \"%s\", found %s.", p, tok_desc(&L->tok));
}

static void expect_word(Lexer *L, const char *w) {
    if (!is_word(L, w)) syntax_error(L, L->tok.line, L->tok.col, "Expected \"%s\", found %s.", w, tok_desc(&L->tok));
    next(L);
}

static const char *name(Lexer *L) {
    if (L->tok.kind != T_NAME) syntax_error(L, L->tok.line, L->tok.col, "Expected Name, found %s.", tok_desc(&L->tok));
    const char *n = L->tok.text;
    next(L);
    return n;
}

static Value *parse_value(Lexer *L, bool is_const) {
    Value *v = alloc(sizeof(*v));
    v->line = L->tok.line;
    v->col = L->tok.col;
    Tok t = L->tok;
    if (is_punct(L, "[")) {
        next(L);
        v->kind = V_LIST;
        while (!skip_punct(L, "]")) push(&v->items, parse_value(L, is_const));
        return v;
    }
    if (is_punct(L, "{")) {
        next(L);
        v->kind = V_OBJECT;
        while (!skip_punct(L, "}")) {
            struct loc *l = alloc(sizeof(*l));
            l->line = L->tok.line;
            l->col = L->tok.col;
            push(&v->keys, (void *)name(L));
            push(&v->key_locs, l);
            expect(L, ":");
            push(&v->items, parse_value(L, is_const));
        }
        return v;
    }
    if (is_punct(L, "$")) {
        if (is_const) {
            next(L);
            if (L->tok.kind == T_NAME)
                syntax_error(L, t.line, t.col, "Unexpected variable \"$%s\" in constant value.", L->tok.text);
            syntax_error(L, t.line, t.col, "Unexpected \"$\".");
        }
        next(L);
        v->kind = V_VAR;
        v->s = name(L);
        return v;
    }
    switch (t.kind) {
    case T_INT: v->kind = V_INT; break;
    case T_FLOAT: v->kind = V_FLOAT; break;
    case T_STRING:
    case T_BLOCK: v->kind = V_STRING; break;
    case T_NAME:
        if (!strcmp(t.text, "true") || !strcmp(t.text, "false")) {
            v->kind = V_BOOL;
            v->b = t.text[0] == 't';
        } else if (!strcmp(t.text, "null")) v->kind = V_NULL;
        else v->kind = V_ENUM;
        break;
    default: syntax_error(L, t.line, t.col, "Unexpected %s.", tok_desc(&t));
    }
    v->s = t.text;
    next(L);
    return v;
}

static TypeRef *parse_type(Lexer *L) {
    TypeRef *t = alloc(sizeof(*t));
    t->line = L->tok.line;
    t->col = L->tok.col;
    if (skip_punct(L, "[")) {
        t->kind = TR_LIST;
        t->of = parse_type(L);
        expect(L, "]");
    } else {
        t->kind = TR_NAMED;
        t->name = name(L);
    }
    if (is_punct(L, "!")) {
        next(L);
        TypeRef *nn = alloc(sizeof(*nn));
        nn->kind = TR_NONNULL;
        nn->line = t->line;
        nn->col = t->col;
        nn->of = t;
        return nn;
    }
    return t;
}

static void parse_args(Lexer *L, Vec *args, bool is_const) {
    if (!skip_punct(L, "(")) return;
    do {
        Arg *a = alloc(sizeof(*a));
        a->line = L->tok.line;
        a->col = L->tok.col;
        a->name = name(L);
        expect(L, ":");
        a->value = parse_value(L, is_const);
        push(args, a);
    } while (!skip_punct(L, ")"));
}

static void parse_dirs(Lexer *L, Vec *dirs, bool is_const) {
    while (is_punct(L, "@")) {
        Dir *d = alloc(sizeof(*d));
        d->line = L->tok.line;
        d->col = L->tok.col;
        next(L);
        d->name = name(L);
        parse_args(L, &d->args, is_const);
        push(dirs, d);
    }
}

static void parse_selections(Lexer *L, Vec *sels);

static Sel *parse_selection(Lexer *L) {
    Sel *s = alloc(sizeof(*s));
    s->line = L->tok.line;
    s->col = L->tok.col;
    if (skip_punct(L, "...")) {
        if (L->tok.kind == T_NAME && strcmp(L->tok.text, "on")) {
            s->kind = S_SPREAD;
            s->cond_line = L->tok.line; // where the fragment's name is
            s->cond_col = L->tok.col;
            s->name = name(L);
            parse_dirs(L, &s->dirs, false);
            return s;
        }
        s->kind = S_INLINE;
        if (is_word(L, "on")) {
            next(L);
            s->cond_line = L->tok.line;
            s->cond_col = L->tok.col;
            s->type_cond = name(L);
        }
        parse_dirs(L, &s->dirs, false);
        s->has_set = true;
        parse_selections(L, &s->sels);
        return s;
    }
    s->kind = S_FIELD;
    s->name = name(L);
    if (skip_punct(L, ":")) {
        s->alias = s->name;
        s->name = name(L);
    }
    parse_args(L, &s->args, false);
    parse_dirs(L, &s->dirs, false);
    if (is_punct(L, "{")) {
        s->has_set = true;
        parse_selections(L, &s->sels);
    }
    return s;
}

static void parse_selections(Lexer *L, Vec *sels) {
    expect(L, "{");
    do push(sels, parse_selection(L));
    while (!skip_punct(L, "}"));
}

static Op *parse_operation(Lexer *L) {
    Op *op = alloc(sizeof(*op));
    op->line = L->tok.line;
    op->col = L->tok.col;
    if (is_punct(L, "{")) {
        op->kind = OP_QUERY;
        parse_selections(L, &op->sels);
        return op;
    }
    const char *w = name(L);
    op->kind = !strcmp(w, "query") ? OP_QUERY : !strcmp(w, "mutation") ? OP_MUTATION : OP_SUBSCRIPTION;
    if (L->tok.kind == T_NAME) {
        op->name_line = L->tok.line;
        op->name_col = L->tok.col;
        op->name = name(L);
    }
    if (skip_punct(L, "(")) {
        do {
            VarDef *v = alloc(sizeof(*v));
            v->line = L->tok.line;
            v->col = L->tok.col;
            expect(L, "$");
            v->name_line = L->tok.line;
            v->name_col = L->tok.col;
            v->name = name(L);
            expect(L, ":");
            v->type = parse_type(L);
            if (skip_punct(L, "=")) v->def = parse_value(L, true);
            parse_dirs(L, &v->dirs, true);
            push(&op->vars, v);
        } while (!skip_punct(L, ")"));
    }
    parse_dirs(L, &op->dirs, false);
    parse_selections(L, &op->sels);
    return op;
}

static Frag *parse_fragment(Lexer *L) {
    Frag *f = alloc(sizeof(*f));
    f->line = L->tok.line;
    f->col = L->tok.col;
    expect_word(L, "fragment");
    if (is_word(L, "on")) syntax_error(L, L->tok.line, L->tok.col, "Unexpected Name \"on\".");
    f->name = name(L);
    expect_word(L, "on");
    f->cond_line = L->tok.line;
    f->cond_col = L->tok.col;
    f->type_cond = name(L);
    parse_dirs(L, &f->dirs, false);
    parse_selections(L, &f->sels);
    return f;
}

static const char *parse_desc(Lexer *L) {
    if (L->tok.kind != T_STRING && L->tok.kind != T_BLOCK) return NULL;
    const char *d = L->tok.text;
    next(L);
    return d;
}

static InputValue *parse_input_value(Lexer *L) {
    InputValue *iv = alloc(sizeof(*iv));
    iv->desc = parse_desc(L);
    iv->line = L->tok.line;
    iv->col = L->tok.col;
    iv->name = name(L);
    expect(L, ":");
    iv->type = parse_type(L);
    if (skip_punct(L, "=")) iv->def = parse_value(L, true);
    parse_dirs(L, &iv->dirs, true);
    return iv;
}

static void parse_arg_defs(Lexer *L, Vec *args) {
    if (!skip_punct(L, "(")) return;
    do push(args, parse_input_value(L));
    while (!skip_punct(L, ")"));
}

static void parse_type_def(Lexer *L, Doc *doc, const char *desc, bool extend) {
    int line = L->tok.line, col = L->tok.col;
    const char *w = L->tok.text;
    if (!strcmp(w, "schema")) {
        next(L);
        SchemaDef *s = alloc(sizeof(*s));
        s->extend = extend;
        s->line = line;
        s->col = col;
        parse_dirs(L, &s->dirs, true);
        if (skip_punct(L, "{")) {
            do {
                int ol = L->tok.line, oc = L->tok.col;
                const char *o = name(L);
                int k = !strcmp(o, "query") ? 0 : !strcmp(o, "mutation") ? 1 : !strcmp(o, "subscription") ? 2 : -1;
                if (k < 0) syntax_error(L, ol, oc, "Unexpected Name \"%s\".", o);
                expect(L, ":");
                NameRef *r = alloc(sizeof(*r));
                r->line = L->tok.line;
                r->col = L->tok.col;
                r->name = name(L);
                if (s->ops[k]) syntax_error(L, ol, oc, "There can be only one %s type in schema.", o);
                s->ops[k] = r;
            } while (!skip_punct(L, "}"));
        } else if (!extend) expect(L, "{");
        push(&doc->schemas, s);
        NameRef *nr = alloc(sizeof(*nr));
        nr->name = "schema";
        nr->line = line;
        nr->col = col;
        push(&doc->sys_names, nr);
        return;
    }
    if (!strcmp(w, "directive")) {
        if (extend) syntax_error(L, line, col, "Unexpected Name \"directive\".");
        next(L);
        DirDef *d = alloc(sizeof(*d));
        d->desc = desc;
        expect(L, "@");
        d->line = L->tok.line;
        d->col = L->tok.col;
        d->name = name(L);
        parse_arg_defs(L, &d->args);
        if (is_word(L, "repeatable")) {
            next(L);
            d->repeatable = true;
        }
        expect_word(L, "on");
        skip_punct(L, "|");
        do {
            int ll = L->tok.line, lc = L->tok.col;
            const char *loc = name(L);
            int k = 0;
            while (k < DL_COUNT && strcmp(dl_names[k], loc)) k++;
            if (k == DL_COUNT) syntax_error(L, ll, lc, "Unexpected Name \"%s\".", loc);
            if (!(d->locations & (1u << k))) d->order[d->norder++] = k;
            d->locations |= 1u << k;
        } while (skip_punct(L, "|"));
        push(&doc->dirdefs, d);
        NameRef *nr = alloc(sizeof(*nr));
        nr->name = d->name;
        nr->line = line;
        nr->col = col;
        push(&doc->sys_names, nr);
        return;
    }
    int kind = 0;
    while (kind < 6 && strcmp(kind_words[kind], w)) kind++;
    if (kind == 6) syntax_error(L, line, col, "Unexpected %s.", tok_desc(&L->tok));
    next(L);
    Type *t = alloc(sizeof(*t));
    t->kind = kind;
    t->desc = desc;
    t->extend = extend;
    t->line = L->tok.line;
    t->col = L->tok.col;
    t->name = name(L);
    if ((kind == K_OBJECT || kind == K_INTERFACE) && is_word(L, "implements")) {
        next(L);
        skip_punct(L, "&");
        do {
            NameRef *r = alloc(sizeof(*r));
            r->line = L->tok.line;
            r->col = L->tok.col;
            r->name = name(L);
            push(&t->ifaces, r);
        } while (skip_punct(L, "&"));
    }
    parse_dirs(L, &t->dirs, true);
    if ((kind == K_OBJECT || kind == K_INTERFACE) && skip_punct(L, "{")) {
        do {
            Field *f = alloc(sizeof(*f));
            f->desc = parse_desc(L);
            f->line = L->tok.line;
            f->col = L->tok.col;
            f->name = name(L);
            parse_arg_defs(L, &f->args);
            expect(L, ":");
            f->type = parse_type(L);
            parse_dirs(L, &f->dirs, true);
            push(&t->fields, f);
        } while (!skip_punct(L, "}"));
    } else if (kind == K_INPUT && skip_punct(L, "{")) {
        do push(&t->fields, parse_input_value(L));
        while (!skip_punct(L, "}"));
    } else if (kind == K_ENUM && skip_punct(L, "{")) {
        do {
            EnumValue *e = alloc(sizeof(*e));
            e->desc = parse_desc(L);
            e->line = L->tok.line;
            e->col = L->tok.col;
            e->name = name(L);
            if (!strcmp(e->name, "true") || !strcmp(e->name, "false") || !strcmp(e->name, "null"))
                syntax_error(L, e->line, e->col, "Name \"%s\" is reserved and cannot be used for an enum value.", e->name);
            parse_dirs(L, &e->dirs, true);
            push(&t->values, e);
        } while (!skip_punct(L, "}"));
    } else if (kind == K_UNION && skip_punct(L, "=")) {
        skip_punct(L, "|");
        do {
            NameRef *r = alloc(sizeof(*r));
            r->line = L->tok.line;
            r->col = L->tok.col;
            r->name = name(L);
            push(&t->members, r);
        } while (skip_punct(L, "|"));
    }
    if (extend && !t->fields.n && !t->values.n && !t->members.n && !t->ifaces.n && !t->dirs.n)
        syntax_error(L, L->tok.line, L->tok.col, "Unexpected %s.", tok_desc(&L->tok));
    push(&doc->types, t);
    NameRef *nr = alloc(sizeof(*nr));
    nr->name = t->name;
    nr->line = line;
    nr->col = col;
    push(&doc->sys_names, nr);
}

// Parses a document; on a syntax error returns false with L->err set.
static bool parse_document(Lexer *L, const char *src, const char *file, Doc *doc) {
    jmp_buf jb;
    memset(L, 0, sizeof(*L));
    L->src = L->p = L->line_start = src;
    L->line = 1;
    L->file = file;
    L->fail = &jb;
    if (setjmp(jb)) {
        L->fail = NULL;
        return false;
    }
    next(L);
    if (L->tok.kind == T_EOF) syntax_error(L, L->tok.line, L->tok.col, "Unexpected <EOF>.");
    while (L->tok.kind != T_EOF) {
        if (is_punct(L, "{")) {
            push(&doc->ops, parse_operation(L));
            continue;
        }
        const char *desc = parse_desc(L);
        if (L->tok.kind != T_NAME) syntax_error(L, L->tok.line, L->tok.col, "Unexpected %s.", tok_desc(&L->tok));
        const char *w = L->tok.text;
        if (!desc && (!strcmp(w, "query") || !strcmp(w, "mutation") || !strcmp(w, "subscription")))
            push(&doc->ops, parse_operation(L));
        else if (!desc && !strcmp(w, "fragment"))
            push(&doc->frags, parse_fragment(L));
        else if (!desc && !strcmp(w, "extend")) {
            next(L);
            if (L->tok.kind != T_NAME) syntax_error(L, L->tok.line, L->tok.col, "Unexpected %s.", tok_desc(&L->tok));
            parse_type_def(L, doc, NULL, true);
        } else parse_type_def(L, doc, desc, false);
    }
    L->fail = NULL;
    return true;
}

// --- errors -------------------------------------------------------------------------------------

typedef struct {
    const char *msg;
    int nloc;
    struct loc locs[16];
    Json *path;
} Error;

static Vec errs; // Error*

static Error *verror(const char *f, va_list ap) {
    char tmp[600];
    vsnprintf(tmp, sizeof(tmp), f, ap);
    Error *e = alloc(sizeof(*e));
    e->msg = sdup(tmp);
    push(&errs, e);
    return e;
}

static void error_at(int line, int col, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    Error *e = verror(f, ap);
    va_end(ap);
    if (line) e->locs[e->nloc++] = (struct loc){line, col};
}

static void error_at2(int l1, int c1, int l2, int c2, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    Error *e = verror(f, ap);
    va_end(ap);
    e->locs[e->nloc++] = (struct loc){l1, c1};
    e->locs[e->nloc++] = (struct loc){l2, c2};
}

// --- suggestions ("Did you mean ...?") ------------------------------------------------------------

// The optimal string alignment distance between two names, compared in lower
// case (as graphql-js measures it), or -1 when over the threshold.
static int lex_distance(const char *input, const char *option, int threshold) {
    if (!strcmp(input, option)) return 0;
    int la = (int)strlen(option), lb = (int)strlen(input);
    char a[128], b[128];
    if (la > 120 || lb > 120) return -1;
    for (int i = 0; i < la; i++) a[i] = (char)tolower((unsigned char)option[i]);
    for (int i = 0; i < lb; i++) b[i] = (char)tolower((unsigned char)input[i]);
    if (la == lb && !memcmp(a, b, (size_t)la)) return 1;
    const char *A = a, *B = b;
    if (la < lb) {
        A = b, B = a;
        int t = la;
        la = lb, lb = t;
    }
    if (la - lb > threshold) return -1;
    int rows[3][128];
    for (int j = 0; j <= lb; j++) rows[0][j] = j;
    for (int i = 1; i <= la; i++) {
        int *up = rows[(i - 1) % 3], *cur = rows[i % 3];
        int smallest = cur[0] = i;
        for (int j = 1; j <= lb; j++) {
            int cost = A[i - 1] == B[j - 1] ? 0 : 1;
            int c = up[j] + 1;
            if (cur[j - 1] + 1 < c) c = cur[j - 1] + 1;
            if (up[j - 1] + cost < c) c = up[j - 1] + cost;
            if (i > 1 && j > 1 && A[i - 1] == B[j - 2] && A[i - 2] == B[j - 1] && rows[(i - 2) % 3][j - 2] + 1 < c)
                c = rows[(i - 2) % 3][j - 2] + 1;
            if (c < smallest) smallest = c;
            cur[j] = c;
        }
        if (smallest > threshold) return -1;
    }
    int d = rows[la % 3][lb];
    return d <= threshold ? d : -1;
}

static const char *quoted_or_list(const char *sub, Vec *names) {
    if (!names->n) return "";
    Buf b = {0};
    put(&b, " Did you mean ");
    if (sub) putf(&b, "%s ", sub);
    int n = names->n < 5 ? names->n : 5;
    for (int i = 0; i < n; i++) {
        if (i) put(&b, n == 2 ? " or " : i == n - 1 ? ", or " : ", ");
        putf(&b, "\"%s\"", (char *)names->v[i]);
    }
    putc_(&b, '?');
    return b.s;
}

// " Did you mean ...?" for the options close to input, or "".
static const char *did_you_mean(const char *sub, const char *input, Vec *options) {
    int threshold = (int)strlen(input) * 2 / 5 + 1;
    Vec hits = {0};
    int dist[256];
    for (int i = 0; i < options->n && hits.n < 256; i++) {
        int d = lex_distance(input, options->v[i], threshold);
        if (d < 0) continue;
        int at = hits.n;
        push(&hits, NULL);
        while (at > 0 && (dist[at - 1] > d || (dist[at - 1] == d && strcmp(hits.v[at - 1], options->v[i]) > 0))) {
            hits.v[at] = hits.v[at - 1];
            dist[at] = dist[at - 1];
            at--;
        }
        hits.v[at] = options->v[i];
        dist[at] = d;
    }
    return quoted_or_list(sub, &hits);
}

// --- the schema ---------------------------------------------------------------------------------

static struct {
    Vec types;   // Type*
    Vec dirdefs; // DirDef*
    Type *roots[3];
    int user_types; // types before this index are built in
    Vec user_schema; // SchemaDef* as written
} S;

static Type *find_type(const char *name) {
    for (int i = 0; i < S.types.n; i++) {
        Type *t = S.types.v[i];
        if (!strcmp(t->name, name)) return t;
    }
    return NULL;
}

static DirDef *find_dirdef(const char *name) {
    for (int i = 0; i < S.dirdefs.n; i++) {
        DirDef *d = S.dirdefs.v[i];
        if (!strcmp(d->name, name)) return d;
    }
    return NULL;
}

static Field *find_field(Type *t, const char *name) {
    if (!t || (t->kind != K_OBJECT && t->kind != K_INTERFACE)) return NULL;
    for (int i = 0; i < t->fields.n; i++) {
        Field *f = t->fields.v[i];
        if (!strcmp(f->name, name)) return f;
    }
    return NULL;
}

static InputValue *find_input(Vec *v, const char *name) {
    for (int i = 0; i < v->n; i++) {
        InputValue *iv = v->v[i];
        if (!strcmp(iv->name, name)) return iv;
    }
    return NULL;
}

static EnumValue *find_enum_value(Type *t, const char *name) {
    for (int i = 0; i < t->values.n; i++) {
        EnumValue *e = t->values.v[i];
        if (!strcmp(e->name, name)) return e;
    }
    return NULL;
}

static Dir *find_dir(Vec *dirs, const char *name) {
    for (int i = 0; i < dirs->n; i++) {
        Dir *d = dirs->v[i];
        if (!strcmp(d->name, name)) return d;
    }
    return NULL;
}

static Arg *find_arg(Vec *args, const char *name) {
    for (int i = 0; i < args->n; i++) {
        Arg *a = args->v[i];
        if (!strcmp(a->name, name)) return a;
    }
    return NULL;
}

static Vec type_names(void) {
    Vec v = {0};
    for (int i = 0; i < S.types.n; i++) {
        Type *t = S.types.v[i];
        push(&v, (void *)t->name);
    }
    return v;
}

static Vec input_names(Vec *ivs) {
    Vec v = {0};
    for (int i = 0; i < ivs->n; i++) {
        InputValue *iv = ivs->v[i];
        push(&v, (void *)iv->name);
    }
    return v;
}

static Vec value_names(Type *t) {
    Vec v = {0};
    for (int i = 0; i < t->values.n; i++) {
        EnumValue *e = t->values.v[i];
        push(&v, (void *)e->name);
    }
    return v;
}

static const char *unknown_type(const char *name) {
    Vec names = type_names();
    return fmt("Unknown type \"%s\".%s", name, did_you_mean(NULL, name, &names));
}

static const char *inner_name(TypeRef *t) {
    while (t->kind != TR_NAMED) t = t->of;
    return t->name;
}

static Type *named(TypeRef *t) {
    while (t->kind != TR_NAMED) t = t->of;
    return find_type(t->name);
}

static void put_typeref(Buf *b, TypeRef *t) {
    if (t->kind == TR_NAMED) put(b, t->name);
    else if (t->kind == TR_LIST) {
        putc_(b, '[');
        put_typeref(b, t->of);
        putc_(b, ']');
    } else {
        put_typeref(b, t->of);
        putc_(b, '!');
    }
}

static const char *type_str(TypeRef *t) {
    Buf b = {0};
    put_typeref(&b, t);
    return b.s;
}

static bool is_leaf(Type *t) { return t && (t->kind == K_SCALAR || t->kind == K_ENUM); }
static bool is_abstract(Type *t) { return t && (t->kind == K_INTERFACE || t->kind == K_UNION); }
static bool is_composite(Type *t) { return t && (t->kind == K_OBJECT || t->kind == K_INTERFACE || t->kind == K_UNION); }
static bool is_input_type(Type *t) { return t && (t->kind == K_SCALAR || t->kind == K_ENUM || t->kind == K_INPUT); }
static bool is_output_type(Type *t) { return t && t->kind != K_INPUT; }

static bool implements(Type *t, const char *iface) {
    for (int i = 0; i < t->ifaces.n; i++) {
        NameRef *r = t->ifaces.v[i];
        if (!strcmp(r->name, iface)) return true;
    }
    return false;
}

// Whether object type t is one of the possible types of abstract type a.
static bool possible(Type *a, Type *t) {
    if (a == t) return true;
    if (a->kind == K_UNION) {
        for (int i = 0; i < a->members.n; i++) {
            NameRef *r = a->members.v[i];
            if (!strcmp(r->name, t->name)) return true;
        }
        return false;
    }
    return a->kind == K_INTERFACE && implements(t, a->name);
}

// The object types an abstract type can be, in schema order.
static Vec possible_types(Type *a) {
    Vec v = {0};
    if (a->kind == K_UNION) {
        for (int i = 0; i < a->members.n; i++) {
            NameRef *r = a->members.v[i];
            Type *t = find_type(r->name);
            if (t) push(&v, t);
        }
    } else if (a->kind == K_INTERFACE) {
        for (int i = 0; i < S.types.n; i++) {
            Type *t = S.types.v[i];
            if (t->kind == K_OBJECT && implements(t, a->name)) push(&v, t);
        }
    } else if (a->kind == K_OBJECT) push(&v, a);
    return v;
}

// Whether two composite types can share an object type.
static bool overlap(Type *a, Type *b) {
    if (a == b) return true;
    if (!is_abstract(a) && !is_abstract(b)) return false;
    Vec pa = possible_types(a);
    for (int i = 0; i < pa.n; i++)
        if (is_abstract(b) ? possible(b, pa.v[i]) : pa.v[i] == b) return true;
    return false;
}

static bool same_type(TypeRef *a, TypeRef *b) {
    if (a->kind != b->kind) return false;
    if (a->kind == TR_NAMED) return !strcmp(a->name, b->name);
    return same_type(a->of, b->of);
}

// Whether a value of type a can be used where type b is expected (covariance
// of interface fields and variable positions).
static bool subtype(TypeRef *a, TypeRef *b) {
    if (b->kind == TR_NONNULL) return a->kind == TR_NONNULL && subtype(a->of, b->of);
    if (a->kind == TR_NONNULL) return subtype(a->of, b);
    if (b->kind == TR_LIST) return a->kind == TR_LIST && subtype(a->of, b->of);
    if (a->kind == TR_LIST) return false;
    if (!strcmp(a->name, b->name)) return true;
    Type *ta = find_type(a->name), *tb = find_type(b->name);
    return ta && tb && is_abstract(tb) && (ta->kind == K_OBJECT || ta->kind == K_INTERFACE) && possible(tb, ta);
}

static TypeRef *mk_named(const char *n) {
    TypeRef *t = alloc(sizeof(*t));
    t->kind = TR_NAMED;
    t->name = n;
    return t;
}

static TypeRef *mk_wrap(int kind, TypeRef *of) {
    TypeRef *t = alloc(sizeof(*t));
    t->kind = kind;
    t->of = of;
    return t;
}

static void put_value(Buf *b, Value *v) {
    switch (v->kind) {
    case V_VAR: putf(b, "$%s", v->s); break;
    case V_STRING: put_jstring(b, v->s); break;
    case V_BOOL: put(b, v->b ? "true" : "false"); break;
    case V_NULL: put(b, "null"); break;
    case V_LIST:
        putc_(b, '[');
        for (int i = 0; i < v->items.n; i++) {
            if (i) put(b, ", ");
            put_value(b, v->items.v[i]);
        }
        putc_(b, ']');
        break;
    case V_OBJECT:
        putc_(b, '{');
        for (int i = 0; i < v->items.n; i++) {
            put(b, i ? ", " : " ");
            putf(b, "%s: ", (char *)v->keys.v[i]);
            put_value(b, v->items.v[i]);
        }
        put(b, v->items.n ? " }" : "}");
        break;
    default: put(b, v->s);
    }
}

static const char *value_str(Value *v) {
    Buf b = {0};
    put_value(&b, v);
    return b.s;
}

static bool int32_text(const char *s) {
    errno = 0;
    long long v = strtoll(s, NULL, 10);
    return !errno && v >= INT_MIN && v <= INT_MAX;
}

// Checks a literal against an input type (ValuesOfCorrectType and
// UniqueInputFieldNames). Variables are noted with the type expected there.
static void check_value(Value *v, TypeRef *t, bool has_default) {
    if (v->kind == V_VAR) {
        v->expected = t;
        v->loc_has_default = has_default;
        return;
    }
    const char *ts = type_str(t);
    if (t->kind == TR_NONNULL) {
        if (v->kind == V_NULL) {
            error_at(v->line, v->col, "Expected value of type \"%s\", found null.", ts);
            return;
        }
        check_value(v, t->of, false);
        return;
    }
    if (v->kind == V_NULL) return;
    if (t->kind == TR_LIST) {
        if (v->kind == V_LIST)
            for (int i = 0; i < v->items.n; i++) check_value(v->items.v[i], t->of, false);
        else check_value(v, t->of, false);
        return;
    }
    Type *ty = find_type(t->name);
    if (!ty) return;
    if (ty->kind == K_INPUT) {
        if (v->kind != V_OBJECT) {
            error_at(v->line, v->col, "Expected value of type \"%s\", found %s.", ts, value_str(v));
            return;
        }
        for (int i = 0; i < v->keys.n; i++) {
            struct loc *l = v->key_locs.v[i];
            for (int j = 0; j < i; j++)
                if (!strcmp(v->keys.v[i], v->keys.v[j])) {
                    struct loc *k = v->key_locs.v[j];
                    error_at2(k->line, k->col, l->line, l->col, "There can be only one input field named \"%s\".",
                              (char *)v->keys.v[i]);
                }
            InputValue *iv = find_input(&ty->fields, v->keys.v[i]);
            if (!iv) {
                Vec names = input_names(&ty->fields);
                error_at(l->line, l->col, "Field \"%s\" is not defined by type \"%s\".%s", (char *)v->keys.v[i], ty->name,
                         did_you_mean(NULL, v->keys.v[i], &names));
            }
            else check_value(v->items.v[i], iv->type, iv->def != NULL);
        }
        if (find_dir(&ty->dirs, "oneOf")) {
            if (v->keys.n != 1)
                error_at(v->line, v->col, "OneOf Input Object \"%s\" must specify exactly one key.", ty->name);
            else {
                Value *x = v->items.v[0];
                if (x->kind == V_NULL)
                    error_at(v->line, v->col, "Field \"%s.%s\" must be non-null.", ty->name, (char *)v->keys.v[0]);
                else if (x->kind == V_VAR) x->expected = mk_wrap(TR_NONNULL, x->expected);
            }
        }
        for (int i = 0; i < ty->fields.n; i++) {
            InputValue *iv = ty->fields.v[i];
            bool given = false;
            for (int j = 0; j < v->keys.n; j++) given |= !strcmp(v->keys.v[j], iv->name);
            if (!given && iv->type->kind == TR_NONNULL && !iv->def)
                error_at(v->line, v->col, "Field \"%s.%s\" of required type \"%s\" was not provided.", ty->name,
                         iv->name, type_str(iv->type));
        }
        return;
    }
    if (ty->kind == K_ENUM) {
        if (v->kind != V_ENUM) {
            Vec names = value_names(ty);
            error_at(v->line, v->col, "Enum \"%s\" cannot represent non-enum value: %s.%s", ty->name, value_str(v),
                     did_you_mean("the enum value", value_str(v), &names));
        } else if (!find_enum_value(ty, v->s)) {
            Vec names = value_names(ty);
            error_at(v->line, v->col, "Value \"%s\" does not exist in \"%s\" enum.%s", v->s, ty->name,
                     did_you_mean("the enum value", v->s, &names));
        }
        return;
    }
    if (ty->kind != K_SCALAR) return;
    const char *n = ty->name;
    if (!strcmp(n, "Int")) {
        if (v->kind != V_INT) error_at(v->line, v->col, "Int cannot represent non-integer value: %s", value_str(v));
        else if (!int32_text(v->s))
            error_at(v->line, v->col, "Int cannot represent non 32-bit signed integer value: %s", v->s);
    } else if (!strcmp(n, "Float")) {
        if (v->kind != V_INT && v->kind != V_FLOAT)
            error_at(v->line, v->col, "Float cannot represent non numeric value: %s", value_str(v));
    } else if (!strcmp(n, "String")) {
        if (v->kind != V_STRING)
            error_at(v->line, v->col, "String cannot represent a non string value: %s", value_str(v));
    } else if (!strcmp(n, "Boolean")) {
        if (v->kind != V_BOOL)
            error_at(v->line, v->col, "Boolean cannot represent a non boolean value: %s", value_str(v));
    } else if (!strcmp(n, "ID")) {
        if (v->kind != V_STRING && v->kind != V_INT)
            error_at(v->line, v->col, "ID cannot represent a non-string and non-integer value: %s", value_str(v));
    }
}

// Checks the arguments given to a field or directive: known names, no
// duplicates, required ones present, values of the right types.
static void check_args(Vec *given, Vec *defs, const char *what, const char *short_name, int line, int col, bool is_dir) {
    for (int i = 0; i < given->n; i++) {
        Arg *a = given->v[i];
        for (int j = 0; j < i; j++) {
            Arg *b = given->v[j];
            if (!strcmp(a->name, b->name))
                error_at2(b->line, b->col, a->line, a->col, "There can be only one argument named \"%s\".", a->name);
        }
        InputValue *iv = find_input(defs, a->name);
        if (!iv) {
            Vec names = input_names(defs);
            error_at(a->line, a->col, is_dir ? "Unknown argument \"%s\" on directive \"@%s\".%s" : "Unknown argument \"%s\" on field \"%s\".%s",
                     a->name, what, did_you_mean(NULL, a->name, &names));
            continue;
        }
        check_value(a->value, iv->type, iv->def != NULL);
    }
    for (int i = 0; i < defs->n; i++) {
        InputValue *iv = defs->v[i];
        if (iv->type->kind == TR_NONNULL && !iv->def && !find_arg(given, iv->name))
            error_at(line, col,
                     is_dir ? "Directive \"@%s\" argument \"%s\" of type \"%s\" is required, but it was not provided."
                            : "Field \"%s\" argument \"%s\" of type \"%s\" is required, but it was not provided.",
                     short_name, iv->name, type_str(iv->type));
    }
}

// Directives used at one place: known, allowed there, not repeated, with
// good arguments.
static void check_dirs(Vec *dirs, int location) {
    for (int i = 0; i < dirs->n; i++) {
        Dir *d = dirs->v[i];
        DirDef *def = find_dirdef(d->name);
        if (!def) {
            error_at(d->line, d->col, "Unknown directive \"@%s\".", d->name);
            continue;
        }
        if (!(def->locations & (1u << location)))
            error_at(d->line, d->col, "Directive \"@%s\" may not be used on %s.", d->name, dl_names[location]);
        if (!def->repeatable)
            for (int j = 0; j < i; j++) {
                Dir *e = dirs->v[j];
                if (!strcmp(e->name, d->name)) {
                    error_at2(e->line, e->col, d->line, d->col,
                              "The directive \"@%s\" can only be used once at this location.", d->name);
                    break;
                }
            }
        check_args(&d->args, &def->args, d->name, d->name, d->line, d->col, true);
    }
}

static const char *builtin_sdl =
    "scalar Int scalar Float scalar String scalar Boolean scalar ID\n"
    "directive @include(if: Boolean!) on FIELD | FRAGMENT_SPREAD | INLINE_FRAGMENT\n"
    "directive @skip(if: Boolean!) on FIELD | FRAGMENT_SPREAD | INLINE_FRAGMENT\n"
    "directive @deprecated(reason: String = \"No longer supported\") on FIELD_DEFINITION | ARGUMENT_DEFINITION"
    " | INPUT_FIELD_DEFINITION | ENUM_VALUE\n"
    "directive @specifiedBy(url: String!) on SCALAR\n"
    "directive @oneOf on INPUT_OBJECT\n"
    "\"Where a field's value is in the data (exs graphql).\"\n"
    "directive @from(path: String!, match: String = \"id\", by: String) on FIELD_DEFINITION\n"
    "type __Schema { description: String types: [__Type!]! queryType: __Type! mutationType: __Type\n"
    "  subscriptionType: __Type directives: [__Directive!]! }\n"
    "type __Type { kind: __TypeKind! name: String description: String specifiedByURL: String\n"
    "  fields(includeDeprecated: Boolean = false): [__Field!] interfaces: [__Type!] possibleTypes: [__Type!]\n"
    "  enumValues(includeDeprecated: Boolean = false): [__EnumValue!]\n"
    "  inputFields(includeDeprecated: Boolean = false): [__InputValue!] ofType: __Type isOneOf: Boolean }\n"
    "enum __TypeKind { SCALAR OBJECT INTERFACE UNION ENUM INPUT_OBJECT LIST NON_NULL }\n"
    "type __Field { name: String! description: String args(includeDeprecated: Boolean = false): [__InputValue!]!\n"
    "  type: __Type! isDeprecated: Boolean! deprecationReason: String }\n"
    "type __InputValue { name: String! description: String type: __Type! defaultValue: String\n"
    "  isDeprecated: Boolean! deprecationReason: String }\n"
    "type __EnumValue { name: String! description: String isDeprecated: Boolean! deprecationReason: String }\n"
    "type __Directive { name: String! description: String isRepeatable: Boolean!\n"
    "  locations: [__DirectiveLocation!]! args(includeDeprecated: Boolean = false): [__InputValue!]! }\n"
    "enum __DirectiveLocation { QUERY MUTATION SUBSCRIPTION FIELD FRAGMENT_DEFINITION FRAGMENT_SPREAD\n"
    "  INLINE_FRAGMENT VARIABLE_DEFINITION SCHEMA SCALAR OBJECT FIELD_DEFINITION ARGUMENT_DEFINITION INTERFACE\n"
    "  UNION ENUM ENUM_VALUE INPUT_OBJECT INPUT_FIELD_DEFINITION }\n";

static void add_builtins(void) {
    Lexer L;
    Doc d = {0};
    if (!parse_document(&L, builtin_sdl, "builtin", &d)) {
        fprintf(stderr, "graphql: built-in schema: %d:%d: %s\n", L.err_line, L.err_col, L.err);
        exit(2);
    }
    for (int i = 0; i < d.types.n; i++) {
        Type *t = d.types.v[i];
        t->builtin = true;
        t->line = 0;
        push(&S.types, t);
    }
    for (int i = 0; i < d.dirdefs.n; i++) {
        DirDef *dd = d.dirdefs.v[i];
        dd->builtin = true;
        dd->line = 0;
        push(&S.dirdefs, dd);
    }
    S.user_types = S.types.n;
}

static bool reserved(const char *name, int line, int col) {
    if (name[0] == '_' && name[1] == '_') {
        error_at(line, col, "Name \"%s\" must not begin with \"__\", which is reserved by GraphQL introspection.", name);
        return true;
    }
    return false;
}

static void check_input_values(Vec *ivs, const char *owner, bool is_field, int location) {
    for (int i = 0; i < ivs->n; i++) {
        InputValue *iv = ivs->v[i];
        const char *what = is_field ? fmt("%s.%s", owner, iv->name) : fmt("%s(%s:)", owner, iv->name);
        reserved(iv->name, iv->line, iv->col);
        for (int j = 0; j < i; j++) {
            InputValue *o = ivs->v[j];
            if (!strcmp(o->name, iv->name))
                error_at2(o->line, o->col, iv->line, iv->col,
                          is_field ? "Field \"%s\" can only be defined once." : "Argument \"%s\" can only be defined once.",
                          what);
        }
        Type *t = named(iv->type);
        if (!t) {
            error_at(iv->type->line, iv->type->col, "%s", unknown_type(inner_name(iv->type)));
            continue;
        }
        if (!is_input_type(t))
            error_at(iv->type->line, iv->type->col, "The type of %s must be Input Type but got: %s.", what,
                     type_str(iv->type));
        else if (iv->def) check_value(iv->def, iv->type, false);
        check_dirs(&iv->dirs, location);
        Dir *dep = find_dir(&iv->dirs, "deprecated");
        if (dep && iv->type->kind == TR_NONNULL && !iv->def)
            error_at(dep->line, dep->col, is_field ? "Required input field %s cannot be deprecated."
                                                  : "Required argument %s cannot be deprecated.", what);
    }
}

static void check_implements(Type *t) {
    for (int i = 0; i < t->ifaces.n; i++) {
        NameRef *r = t->ifaces.v[i];
        Type *I = find_type(r->name);
        if (!I) {
            error_at(r->line, r->col, "%s", unknown_type(r->name));
            continue;
        }
        if (I->kind != K_INTERFACE) {
            error_at(r->line, r->col, "Type %s must only implement Interface types, it cannot implement %s.", t->name,
                     I->name);
            continue;
        }
        if (I == t) {
            error_at(r->line, r->col, "Type %s cannot implement itself because it would create a circular reference.",
                     t->name);
            continue;
        }
        bool dup_ = false;
        for (int j = 0; j < i; j++) {
            NameRef *o = t->ifaces.v[j];
            if (!strcmp(o->name, r->name)) dup_ = true;
        }
        if (dup_) {
            error_at(r->line, r->col, "Type %s can only implement %s once.", t->name, I->name);
            continue;
        }
        for (int j = 0; j < I->ifaces.n; j++) {
            NameRef *J = I->ifaces.v[j];
            if (strcmp(J->name, t->name) && !implements(t, J->name))
                error_at(r->line, r->col, "Type %s must implement %s because it is implemented by %s.", t->name,
                         J->name, I->name);
        }
        for (int j = 0; j < I->fields.n; j++) {
            Field *f = I->fields.v[j];
            Field *tf = find_field(t, f->name);
            if (!tf) {
                error_at2(f->line, f->col, t->line, t->col, "Interface field %s.%s expected but %s does not provide it.",
                          I->name, f->name, t->name);
                continue;
            }
            if (!subtype(tf->type, f->type))
                error_at2(f->type->line, f->type->col, tf->type->line, tf->type->col,
                          "Interface field %s.%s expects type %s but %s.%s is type %s.", I->name, f->name,
                          type_str(f->type), t->name, tf->name, type_str(tf->type));
            for (int k = 0; k < f->args.n; k++) {
                InputValue *a = f->args.v[k];
                InputValue *ta = find_input(&tf->args, a->name);
                if (!ta)
                    error_at2(a->line, a->col, tf->line, tf->col,
                              "Interface field argument %s.%s(%s:) expected but %s.%s does not provide it.", I->name,
                              f->name, a->name, t->name, f->name);
                else if (!same_type(a->type, ta->type))
                    error_at2(a->type->line, a->type->col, ta->type->line, ta->type->col,
                              "Interface field argument %s.%s(%s:) expects type %s but %s.%s(%s:) is type %s.", I->name,
                              f->name, a->name, type_str(a->type), t->name, f->name, a->name, type_str(ta->type));
            }
            for (int k = 0; k < tf->args.n; k++) {
                InputValue *ta = tf->args.v[k];
                if (!find_input(&f->args, ta->name) && ta->type->kind == TR_NONNULL && !ta->def)
                    error_at2(ta->line, ta->col, f->line, f->col,
                              "Object field %s.%s includes required argument %s that is missing from the Interface "
                              "field %s.%s.",
                              t->name, f->name, ta->name, I->name, f->name);
            }
        }
    }
}

// Input objects that need themselves through non-null fields can't be given.
static void input_cycles(Type *t, Vec *stack, Vec *path, Vec *done) {
    for (int i = 0; i < done->n; i++)
        if (done->v[i] == t) return;
    push(stack, t);
    for (int i = 0; i < t->fields.n; i++) {
        InputValue *iv = t->fields.v[i];
        if (iv->type->kind != TR_NONNULL || iv->type->of->kind != TR_NAMED) continue;
        Type *ft = find_type(iv->type->of->name);
        if (!ft || ft->kind != K_INPUT) continue;
        push(path, (void *)iv->name);
        int at = -1;
        for (int j = 0; j < stack->n; j++)
            if (stack->v[j] == ft) at = j;
        if (at >= 0) {
            Buf b = {0};
            for (int j = at; j < path->n; j++) {
                if (j > at) putc_(&b, '.');
                put(&b, path->v[j]);
            }
            error_at(iv->line, iv->col,
                     "Cannot reference Input Object \"%s\" within itself through a series of non-null fields: \"%s\".",
                     ft->name, b.s);
        } else input_cycles(ft, stack, path, done);
        path->n--;
    }
    stack->n--;
    push(done, t);
}

static const int kind_location[] = {DL_SCALAR, DL_OBJECT, DL_INTERFACE, DL_UNION, DL_ENUM, DL_INPUT_OBJECT};
static const char *kind_long[] = {"scalar", "object", "interface", "union", "enum", "input object"};

// Builds the schema from type system definitions and checks it. Errors are
// left in errs.
static void build_schema(Doc *d) {
    for (int i = 0; i < d->types.n; i++) {
        Type *t = d->types.v[i];
        if (t->extend || reserved(t->name, t->line, t->col)) continue;
        Type *o = find_type(t->name);
        if (o && o->builtin)
            error_at(t->line, t->col,
                     "Type \"%s\" already exists in the schema. It cannot also be defined in this type definition.",
                     t->name);
        else if (o) error_at2(o->line, o->col, t->line, t->col, "There can be only one type named \"%s\".", t->name);
        else push(&S.types, t);
    }
    for (int i = 0; i < d->types.n; i++) {
        Type *t = d->types.v[i];
        if (!t->extend) continue;
        Type *o = find_type(t->name);
        if (!o) {
            error_at(t->line, t->col, "Cannot extend type \"%s\" because it is not defined.", t->name);
            continue;
        }
        if (o->kind != t->kind) {
            error_at(t->line, t->col, "Cannot extend non-%s type \"%s\".", kind_long[t->kind], t->name);
            continue;
        }
        for (int j = 0; j < t->fields.n; j++) push(&o->fields, t->fields.v[j]);
        for (int j = 0; j < t->ifaces.n; j++) push(&o->ifaces, t->ifaces.v[j]);
        for (int j = 0; j < t->members.n; j++) push(&o->members, t->members.v[j]);
        for (int j = 0; j < t->values.n; j++) push(&o->values, t->values.v[j]);
        for (int j = 0; j < t->dirs.n; j++) push(&o->dirs, t->dirs.v[j]);
    }
    int user_dirs = S.dirdefs.n;
    for (int i = 0; i < d->dirdefs.n; i++) {
        DirDef *dd = d->dirdefs.v[i];
        if (reserved(dd->name, dd->line, dd->col)) continue;
        DirDef *o = find_dirdef(dd->name);
        if (o && o->builtin)
            error_at(dd->line, dd->col, "Directive \"@%s\" already exists in the schema. It cannot be redefined.",
                     dd->name);
        else if (o)
            error_at2(o->line, o->col, dd->line, dd->col, "There can be only one directive named \"@%s\".", dd->name);
        else push(&S.dirdefs, dd);
    }

    // root operation types
    NameRef *ops[3] = {0};
    int defs = 0;
    for (int i = 0; i < d->schemas.n; i++) {
        SchemaDef *sd = d->schemas.v[i];
        if (!sd->extend && ++defs > 1) error_at(sd->line, sd->col, "Must provide only one schema definition.");
        for (int k = 0; k < 3; k++)
            if (sd->ops[k]) {
                if (ops[k])
                    error_at(sd->ops[k]->line, sd->ops[k]->col,
                             "There can be only one %s type in schema.", op_names[k]);
                else ops[k] = sd->ops[k];
            }
        check_dirs(&sd->dirs, DL_SCHEMA);
        push(&S.user_schema, sd);
    }
    static const char *defaults[] = {"Query", "Mutation", "Subscription"};
    int qline = 1, qcol = 1;
    for (int k = 0; k < 3; k++) {
        if (ops[k]) {
            Type *t = find_type(ops[k]->name);
            if (!t) error_at(ops[k]->line, ops[k]->col, "%s", unknown_type(ops[k]->name));
            else if (t->kind != K_OBJECT)
                error_at(ops[k]->line, ops[k]->col, "%c%s root type must be Object type%s, it cannot be %s.",
                         toupper((unsigned char)op_names[k][0]), op_names[k] + 1, k ? " if provided" : "", t->name);
            else S.roots[k] = t;
        } else if (!defs) {
            Type *t = find_type(defaults[k]);
            if (t && t->kind == K_OBJECT) S.roots[k] = t;
            else if (t)
                error_at(t->line, t->col, "%c%s root type must be Object type%s, it cannot be %s.",
                         toupper((unsigned char)op_names[k][0]), op_names[k] + 1, k ? " if provided" : "", t->name);
        }
    }
    if (d->schemas.n) {
        SchemaDef *sd = d->schemas.v[0];
        qline = sd->line;
        qcol = sd->col;
    }
    if (!S.roots[0] && !ops[0] && (defs || !find_type("Query"))) error_at(qline, qcol, "Query root type must be provided.");

    // each type
    Vec done = {0};
    for (int i = S.user_types; i < S.types.n; i++) {
        Type *t = S.types.v[i];
        check_dirs(&t->dirs, kind_location[t->kind]);
        switch (t->kind) {
        case K_OBJECT:
        case K_INTERFACE:
            if (!t->fields.n) error_at(t->line, t->col, "Type %s must define one or more fields.", t->name);
            for (int j = 0; j < t->fields.n; j++) {
                Field *f = t->fields.v[j];
                reserved(f->name, f->line, f->col);
                for (int k = 0; k < j; k++) {
                    Field *o = t->fields.v[k];
                    if (!strcmp(o->name, f->name))
                        error_at2(o->line, o->col, f->line, f->col, "Field \"%s.%s\" can only be defined once.",
                                  t->name, f->name);
                }
                Type *ft = named(f->type);
                if (!ft) error_at(f->type->line, f->type->col, "%s", unknown_type(inner_name(f->type)));
                else if (!is_output_type(ft))
                    error_at(f->type->line, f->type->col, "The type of %s.%s must be Output Type but got: %s.",
                             t->name, f->name, type_str(f->type));
                check_input_values(&f->args, fmt("%s.%s", t->name, f->name), false, DL_ARGUMENT_DEFINITION);
                check_dirs(&f->dirs, DL_FIELD_DEFINITION);
            }
            check_implements(t);
            break;
        case K_UNION:
            if (!t->members.n) error_at(t->line, t->col, "Union type %s must define one or more member types.", t->name);
            for (int j = 0; j < t->members.n; j++) {
                NameRef *r = t->members.v[j];
                Type *m = find_type(r->name);
                bool again = false;
                for (int k = 0; k < j; k++) {
                    NameRef *o = t->members.v[k];
                    again |= !strcmp(o->name, r->name);
                }
                if (!m) error_at(r->line, r->col, "%s", unknown_type(r->name));
                else if (m->kind != K_OBJECT)
                    error_at(r->line, r->col, "Union type %s can only include Object types, it cannot include %s.",
                             t->name, m->name);
                else if (again) error_at(r->line, r->col, "Union type %s can only include type %s once.", t->name, m->name);
            }
            break;
        case K_ENUM:
            if (!t->values.n) error_at(t->line, t->col, "Enum type %s must define one or more values.", t->name);
            for (int j = 0; j < t->values.n; j++) {
                EnumValue *e = t->values.v[j];
                reserved(e->name, e->line, e->col);
                for (int k = 0; k < j; k++) {
                    EnumValue *o = t->values.v[k];
                    if (!strcmp(o->name, e->name))
                        error_at2(o->line, o->col, e->line, e->col, "Enum value \"%s.%s\" can only be defined once.",
                                  t->name, e->name);
                }
                check_dirs(&e->dirs, DL_ENUM_VALUE);
            }
            break;
        case K_INPUT: {
            if (find_dir(&t->dirs, "oneOf"))
                for (int j = 0; j < t->fields.n; j++) {
                    InputValue *iv = t->fields.v[j];
                    if (iv->type->kind == TR_NONNULL)
                        error_at(iv->type->line, iv->type->col, "OneOf input field %s.%s must be nullable.", t->name, iv->name);
                    if (iv->def)
                        error_at(iv->def->line, iv->def->col, "OneOf input field %s.%s cannot have a default value.", t->name,
                                 iv->name);
                }
            if (!t->fields.n) error_at(t->line, t->col, "Input Object type %s must define one or more fields.", t->name);
            check_input_values(&t->fields, t->name, true, DL_INPUT_FIELD_DEFINITION);
            Vec stack = {0}, path = {0};
            input_cycles(t, &stack, &path, &done);
            break;
        }
        default: break;
        }
    }
    for (int i = user_dirs; i < S.dirdefs.n; i++) {
        DirDef *dd = S.dirdefs.v[i];
        check_input_values(&dd->args, fmt("@%s", dd->name), false, DL_ARGUMENT_DEFINITION);
    }
}

// --- printing the schema ------------------------------------------------------------------------

static void put_desc(Buf *b, const char *desc, const char *indent) {
    if (!desc) return;
    if (!strchr(desc, '\n') && strlen(desc) < 70) {
        put(b, indent);
        put_jstring(b, desc);
        putc_(b, '\n');
        return;
    }
    putf(b, "%s\"\"\"\n", indent);
    const char *s = desc;
    for (;;) {
        const char *e = strchr(s, '\n');
        int n = e ? (int)(e - s) : (int)strlen(s);
        if (n) put(b, indent);
        for (int i = 0; i < n; i++) {
            if (!strncmp(s + i, "\"\"\"", 3)) {
                put(b, "\\\"\"\"");
                i += 2;
            } else putc_(b, s[i]);
        }
        putc_(b, '\n');
        if (!e) break;
        s = e + 1;
    }
    putf(b, "%s\"\"\"\n", indent);
}

static void put_dirs(Buf *b, Vec *dirs) {
    for (int i = 0; i < dirs->n; i++) {
        Dir *d = dirs->v[i];
        putf(b, " @%s", d->name);
        if (d->args.n) {
            putc_(b, '(');
            for (int j = 0; j < d->args.n; j++) {
                Arg *a = d->args.v[j];
                putf(b, "%s%s: ", j ? ", " : "", a->name);
                put_value(b, a->value);
            }
            putc_(b, ')');
        }
    }
}

static void put_input_value(Buf *b, InputValue *iv) {
    putf(b, "%s: ", iv->name);
    put_typeref(b, iv->type);
    if (iv->def) {
        put(b, " = ");
        put_value(b, iv->def);
    }
    put_dirs(b, &iv->dirs);
}

static void put_arg_defs(Buf *b, Vec *args, const char *indent) {
    if (!args->n) return;
    bool long_form = false;
    for (int i = 0; i < args->n; i++) {
        InputValue *iv = args->v[i];
        long_form |= iv->desc != NULL;
    }
    putc_(b, '(');
    for (int i = 0; i < args->n; i++) {
        InputValue *iv = args->v[i];
        if (long_form) {
            putc_(b, '\n');
            const char *in = fmt("%s  ", indent);
            put_desc(b, iv->desc, in);
            put(b, in);
        } else if (i) put(b, ", ");
        put_input_value(b, iv);
    }
    if (long_form) putf(b, "\n%s", indent);
    putc_(b, ')');
}

static void put_ifaces(Buf *b, Vec *ifaces) {
    for (int i = 0; i < ifaces->n; i++) {
        NameRef *r = ifaces->v[i];
        putf(b, "%s%s", i ? " & " : " implements ", r->name);
    }
}

static void print_schema(FILE *out) {
    Buf b = {0};
    static const char *defaults[] = {"Query", "Mutation", "Subscription"};
    bool custom = false;
    for (int k = 0; k < 3; k++)
        if (S.roots[k] && strcmp(S.roots[k]->name, defaults[k])) custom = true;
    for (int i = 0; i < S.user_schema.n; i++) {
        SchemaDef *sd = S.user_schema.v[i];
        if (sd->dirs.n) custom = true;
    }
    if (custom) {
        put(&b, "schema");
        for (int i = 0; i < S.user_schema.n; i++) {
            SchemaDef *sd = S.user_schema.v[i];
            put_dirs(&b, &sd->dirs);
        }
        put(&b, " {\n");
        for (int k = 0; k < 3; k++)
            if (S.roots[k]) putf(&b, "  %s: %s\n", op_names[k], S.roots[k]->name);
        put(&b, "}\n");
    }
    for (int i = 0; i < S.dirdefs.n; i++) {
        DirDef *d = S.dirdefs.v[i];
        if (d->builtin) continue;
        if (b.n) putc_(&b, '\n');
        put_desc(&b, d->desc, "");
        putf(&b, "directive @%s", d->name);
        put_arg_defs(&b, &d->args, "");
        if (d->repeatable) put(&b, " repeatable");
        put(&b, " on ");
        for (int k = 0; k < d->norder; k++) putf(&b, "%s%s", k ? " | " : "", dl_names[d->order[k]]);
        putc_(&b, '\n');
    }
    for (int i = S.user_types; i < S.types.n; i++) {
        Type *t = S.types.v[i];
        if (b.n) putc_(&b, '\n');
        put_desc(&b, t->desc, "");
        putf(&b, "%s %s", kind_words[t->kind], t->name);
        put_ifaces(&b, &t->ifaces);
        put_dirs(&b, &t->dirs);
        switch (t->kind) {
        case K_OBJECT:
        case K_INTERFACE:
            put(&b, " {\n");
            for (int j = 0; j < t->fields.n; j++) {
                Field *f = t->fields.v[j];
                put_desc(&b, f->desc, "  ");
                putf(&b, "  %s", f->name);
                put_arg_defs(&b, &f->args, "  ");
                put(&b, ": ");
                put_typeref(&b, f->type);
                put_dirs(&b, &f->dirs);
                putc_(&b, '\n');
            }
            put(&b, "}\n");
            break;
        case K_INPUT:
            put(&b, " {\n");
            for (int j = 0; j < t->fields.n; j++) {
                InputValue *iv = t->fields.v[j];
                put_desc(&b, iv->desc, "  ");
                put(&b, "  ");
                put_input_value(&b, iv);
                putc_(&b, '\n');
            }
            put(&b, "}\n");
            break;
        case K_ENUM:
            put(&b, " {\n");
            for (int j = 0; j < t->values.n; j++) {
                EnumValue *e = t->values.v[j];
                put_desc(&b, e->desc, "  ");
                putf(&b, "  %s", e->name);
                put_dirs(&b, &e->dirs);
                putc_(&b, '\n');
            }
            put(&b, "}\n");
            break;
        case K_UNION:
            for (int j = 0; j < t->members.n; j++) {
                NameRef *r = t->members.v[j];
                putf(&b, "%s%s", j ? " | " : " = ", r->name);
            }
            putc_(&b, '\n');
            break;
        default: putc_(&b, '\n');
        }
    }
    fputs(buf_str(&b), out);
}

// --- validating a query -------------------------------------------------------------------------

static Doc *Q; // the executable document

// Fields every type has, or the query root has, for introspection.
static Field typename_field, schema_field, type_field;

static void init_meta_fields(void) {
    typename_field.name = "__typename";
    typename_field.type = mk_wrap(TR_NONNULL, mk_named("String"));
    schema_field.name = "__schema";
    schema_field.type = mk_wrap(TR_NONNULL, mk_named("__Schema"));
    type_field.name = "__type";
    type_field.type = mk_named("__Type");
    InputValue *iv = alloc(sizeof(*iv));
    iv->name = "name";
    iv->type = mk_wrap(TR_NONNULL, mk_named("String"));
    push(&type_field.args, iv);
}

static Field *field_def(Type *parent, const char *name) {
    if (!strcmp(name, "__typename")) return &typename_field;
    if (parent == S.roots[OP_QUERY]) {
        if (!strcmp(name, "__schema")) return &schema_field;
        if (!strcmp(name, "__type")) return &type_field;
    }
    return find_field(parent, name);
}

static Frag *find_frag(const char *name) {
    for (int i = 0; Q && i < Q->frags.n; i++) {
        Frag *f = Q->frags.v[i];
        if (!strcmp(f->name, name)) return f;
    }
    return NULL;
}

static const char *resp_name(Sel *s) { return s->alias ? s->alias : s->name; }

// For a field a type doesn't have: the types that have it, or close names.
static const char *field_suggestion(Type *parent, const char *name) {
    if (is_abstract(parent)) {
        Vec pt = possible_types(parent), cand = {0};
        int count[256] = {0};
        for (int i = 0; i < pt.n; i++) {
            Type *t = pt.v[i];
            if (!find_field(t, name)) continue;
            Vec all = {0};
            push(&all, t);
            for (int k = 0; k < t->ifaces.n; k++) {
                NameRef *r = t->ifaces.v[k];
                Type *it = find_type(r->name);
                if (it && find_field(it, name)) push(&all, it);
            }
            for (int k = 0; k < all.n; k++) {
                int at = 0;
                while (at < cand.n && cand.v[at] != all.v[k]) at++;
                if (at == cand.n && at < 256) push(&cand, all.v[k]);
                if (at < 256) count[at]++;
            }
        }
        // most used first, an interface before its types, then by name
        for (int i = 1; i < cand.n; i++)
            for (int j = i; j > 0; j--) {
                Type *a = cand.v[j - 1], *b = cand.v[j];
                int d = count[j] - count[j - 1];
                bool swap = d > 0 || (!d && b->kind == K_INTERFACE && possible(b, a)) ||
                            (!d && !(a->kind == K_INTERFACE && possible(a, b)) && strcmp(a->name, b->name) > 0);
                if (!swap) break;
                cand.v[j - 1] = b, cand.v[j] = a;
                int c = count[j];
                count[j] = count[j - 1], count[j - 1] = c;
            }
        if (cand.n) {
            Vec names = {0};
            for (int i = 0; i < cand.n; i++) {
                Type *t = cand.v[i];
                push(&names, (void *)t->name);
            }
            return quoted_or_list("to use an inline fragment on", &names);
        }
    }
    Vec names = {0};
    for (int i = 0; (parent->kind == K_OBJECT || parent->kind == K_INTERFACE) && i < parent->fields.n; i++) {
        Field *f = parent->fields.v[i];
        push(&names, (void *)f->name);
    }
    return did_you_mean(NULL, name, &names);
}

static void check_selections(Vec *sels, Type *parent) {
    for (int i = 0; i < sels->n; i++) {
        Sel *s = sels->v[i];
        if (s->kind == S_FIELD) {
            check_dirs(&s->dirs, DL_FIELD);
            Field *def = field_def(parent, s->name);
            if (!def) {
                error_at(s->line, s->col, "Cannot query field \"%s\" on type \"%s\".%s", s->name, parent->name,
                         field_suggestion(parent, s->name));
                continue;
            }
            s->def = def;
            s->parent = parent;
            check_args(&s->args, &def->args, fmt("%s.%s", parent->name, s->name), s->name, s->line, s->col, false);
            Type *ft = named(def->type);
            if (!ft) continue;
            if (is_leaf(ft) && s->has_set)
                error_at(s->line, s->col, "Field \"%s\" must not have a selection since type \"%s\" has no subfields.",
                         s->name, type_str(def->type));
            else if (!is_leaf(ft) && !s->has_set)
                error_at(s->line, s->col,
                         "Field \"%s\" of type \"%s\" must have a selection of subfields. Did you mean \"%s { ... }\"?",
                         s->name, type_str(def->type), s->name);
            else if (s->has_set) check_selections(&s->sels, ft);
        } else if (s->kind == S_INLINE) {
            check_dirs(&s->dirs, DL_INLINE_FRAGMENT);
            Type *t = parent;
            if (s->type_cond) {
                t = find_type(s->type_cond);
                if (!t) {
                    error_at(s->cond_line, s->cond_col, "%s", unknown_type(s->type_cond));
                    continue;
                }
                if (!is_composite(t)) {
                    error_at(s->cond_line, s->cond_col, "Fragment cannot condition on non composite type \"%s\".",
                             s->type_cond);
                    continue;
                }
                if (!overlap(t, parent))
                    error_at(s->line, s->col,
                             "Fragment cannot be spread here as objects of type \"%s\" can never be of type \"%s\".",
                             parent->name, t->name);
            }
            check_selections(&s->sels, t);
        } else {
            check_dirs(&s->dirs, DL_FRAGMENT_SPREAD);
            Frag *f = find_frag(s->name);
            if (!f) {
                error_at(s->cond_line, s->cond_col, "Unknown fragment \"%s\".", s->name);
                continue;
            }
            Type *ft = find_type(f->type_cond);
            if (ft && is_composite(ft) && !overlap(ft, parent))
                error_at(s->line, s->col,
                         "Fragment \"%s\" cannot be spread here as objects of type \"%s\" can never be of type \"%s\".",
                         s->name, parent->name, ft->name);
        }
    }
}

// Fragment spreads that come back to their own fragment.
static void frag_cycles(Frag *f, Vec *path, Vec *spreads);

static void spreads_in(Vec *sels, Vec *out) {
    for (int i = 0; i < sels->n; i++) {
        Sel *s = sels->v[i];
        if (s->kind == S_SPREAD) push(out, s);
        else spreads_in(&s->sels, out);
    }
}

static void frag_cycles(Frag *f, Vec *path, Vec *stack) {
    f->mark = 1; // on the stack
    push(stack, f);
    Vec spreads = {0};
    spreads_in(&f->sels, &spreads);
    for (int i = 0; i < spreads.n; i++) {
        Sel *s = spreads.v[i];
        Frag *g = find_frag(s->name);
        if (!g) continue;
        push(path, s);
        if (g->mark == 1) {
            int at = 0;
            while (stack->v[at] != g) at++;
            Buf b = {0};
            int first = path->n - (stack->n - at);
            for (int j = first + 1; j < path->n; j++) {
                Sel *p = path->v[j - 1];
                putf(&b, "%s\"%s\"", j > first + 1 ? ", " : " via ", p->name);
            }
            Error *e = alloc(sizeof(*e));
            e->msg = fmt("Cannot spread fragment \"%s\" within itself%s.", g->name, buf_str(&b));
            for (int j = first; j < path->n && e->nloc < 16; j++) {
                Sel *p = path->v[j];
                e->locs[e->nloc++] = (struct loc){p->line, p->col};
            }
            push(&errs, e);
        } else if (!g->mark) frag_cycles(g, path, stack);
        path->n--;
    }
    stack->n--;
    f->mark = 2;
}

static void values_in(Value *v, Vec *out) {
    if (v->kind == V_VAR) push(out, v);
    for (int i = 0; i < v->items.n; i++) values_in(v->items.v[i], out);
}

static void dir_values(Vec *dirs, Vec *out) {
    for (int i = 0; i < dirs->n; i++) {
        Dir *d = dirs->v[i];
        for (int j = 0; j < d->args.n; j++) {
            Arg *a = d->args.v[j];
            values_in(a->value, out);
        }
    }
}

// The variables used by selections, through the fragments they spread.
static void usages(Vec *sels, Vec *out, Vec *seen) {
    for (int i = 0; i < sels->n; i++) {
        Sel *s = sels->v[i];
        dir_values(&s->dirs, out);
        for (int j = 0; j < s->args.n; j++) {
            Arg *a = s->args.v[j];
            values_in(a->value, out);
        }
        if (s->kind == S_SPREAD) {
            Frag *f = find_frag(s->name);
            bool again = false;
            for (int j = 0; f && j < seen->n; j++) again |= seen->v[j] == f;
            if (!f || again) continue;
            push(seen, f);
            f->used = true;
            dir_values(&f->dirs, out);
            usages(&f->sels, out, seen);
        } else usages(&s->sels, out, seen);
    }
}

// --- overlapping fields -------------------------------------------------------------------------

typedef struct {
    Sel *sel;
    Type *parent;
} FieldAt;

static void collect_static(Vec *sels, Type *parent, Vec *out, Vec *seen) {
    for (int i = 0; i < sels->n; i++) {
        Sel *s = sels->v[i];
        if (s->kind == S_FIELD) {
            FieldAt *fa = alloc(sizeof(*fa));
            fa->sel = s;
            fa->parent = parent;
            push(out, fa);
        } else if (s->kind == S_INLINE) {
            Type *t = s->type_cond ? find_type(s->type_cond) : parent;
            if (t && is_composite(t)) collect_static(&s->sels, t, out, seen);
        } else {
            Frag *f = find_frag(s->name);
            bool again = false;
            for (int j = 0; f && j < seen->n; j++) again |= seen->v[j] == f;
            if (!f || again) continue;
            push(seen, f);
            Type *t = find_type(f->type_cond);
            if (t && is_composite(t)) collect_static(&f->sels, t, out, seen);
            seen->n--;
        }
    }
}

static bool types_conflict(TypeRef *a, TypeRef *b) {
    if (a->kind == TR_LIST) return b->kind != TR_LIST || types_conflict(a->of, b->of);
    if (b->kind == TR_LIST) return true;
    if (a->kind == TR_NONNULL) return b->kind != TR_NONNULL || types_conflict(a->of, b->of);
    if (b->kind == TR_NONNULL) return true;
    Type *ta = find_type(a->name), *tb = find_type(b->name);
    if (is_leaf(ta) || is_leaf(tb)) return strcmp(a->name, b->name) != 0;
    return false;
}

static bool same_args(Vec *a, Vec *b) {
    if (a->n != b->n) return false;
    for (int i = 0; i < a->n; i++) {
        Arg *x = a->v[i];
        Arg *y = find_arg(b, x->name);
        if (!y || strcmp(value_str(x->value), value_str(y->value))) return false;
    }
    return true;
}

typedef struct {
    const char *name, *reason;
    Vec f1, f2; // Sel*: the fields on each side
} Conflict;

static Conflict *pair_conflict(FieldAt *a, FieldAt *b, bool exclusive, int depth) {
    Sel *x = a->sel, *y = b->sel;
    if (x == y || !x->def || !y->def) return NULL;
    exclusive = exclusive || (a->parent != b->parent && a->parent->kind == K_OBJECT && b->parent->kind == K_OBJECT);
    Conflict *c = alloc(sizeof(*c));
    c->name = resp_name(x);
    push(&c->f1, x);
    push(&c->f2, y);
    if (!exclusive) {
        if (strcmp(x->name, y->name))
            c->reason = fmt("\"%s\" and \"%s\" are different fields", x->name, y->name);
        else if (!same_args(&x->args, &y->args)) c->reason = "they have differing arguments";
    }
    if (!c->reason && types_conflict(x->def->type, y->def->type))
        c->reason = fmt("they return conflicting types \"%s\" and \"%s\"", type_str(x->def->type), type_str(y->def->type));
    if (c->reason) return c;
    if (!x->has_set || !y->has_set || depth > 20) return NULL;
    Type *tx = named(x->def->type), *ty = named(y->def->type);
    if (!tx || !ty) return NULL;
    Vec sub = {0}, seen = {0};
    collect_static(&x->sels, tx, &sub, &seen);
    int nx = sub.n;
    collect_static(&y->sels, ty, &sub, &seen);
    Buf why = {0};
    for (int i = 0; i < nx; i++)
        for (int j = nx; j < sub.n; j++) {
            FieldAt *p = sub.v[i], *q = sub.v[j];
            if (strcmp(resp_name(p->sel), resp_name(q->sel))) continue;
            Conflict *sc = pair_conflict(p, q, exclusive, depth + 1);
            if (!sc) continue;
            putf(&why, "%ssubfields \"%s\" conflict because %s", why.n ? " and " : "", sc->name, sc->reason);
            for (int k = 0; k < sc->f1.n; k++) push(&c->f1, sc->f1.v[k]);
            for (int k = 0; k < sc->f2.n; k++) push(&c->f2, sc->f2.v[k]);
        }
    if (!why.n) return NULL;
    c->reason = why.s;
    return c;
}

static void find_conflicts(Vec *fields) {
    for (int i = 0; i < fields->n; i++)
        for (int j = i + 1; j < fields->n; j++) {
            FieldAt *a = fields->v[i], *b = fields->v[j];
            if (strcmp(resp_name(a->sel), resp_name(b->sel))) continue;
            Conflict *c = pair_conflict(a, b, false, 0);
            if (!c) continue;
            error_at(0, 0,
                     "Fields \"%s\" conflict because %s. Use different aliases on the fields to fetch both if this was "
                     "intentional.",
                     c->name, c->reason);
            Error *e = errs.v[errs.n - 1];
            for (int k = 0; k < c->f1.n + c->f2.n && e->nloc < 16; k++) {
                Sel *f = k < c->f1.n ? c->f1.v[k] : c->f2.v[k - c->f1.n];
                e->locs[e->nloc++] = (struct loc){f->line, f->col};
            }
        }
}

// Every selection set in the document checked for conflicts.
static void overlapping(Vec *sels, Type *parent);

static void overlap_children(Vec *sels, Type *parent) {
    for (int i = 0; i < sels->n; i++) {
        Sel *s = sels->v[i];
        if (s->kind == S_FIELD && s->has_set && s->def) {
            Type *t = named(s->def->type);
            if (t && is_composite(t)) overlapping(&s->sels, t);
        } else if (s->kind == S_INLINE) {
            Type *t = s->type_cond ? find_type(s->type_cond) : parent;
            if (t && is_composite(t)) overlap_children(&s->sels, t);
        }
    }
}

static void overlapping(Vec *sels, Type *parent) {
    Vec fields = {0}, seen = {0};
    collect_static(sels, parent, &fields, &seen);
    find_conflicts(&fields);
    overlap_children(sels, parent);
}

static int top_fields(Vec *sels, Vec *seen) {
    int n = 0;
    for (int i = 0; i < sels->n; i++) {
        Sel *s = sels->v[i];
        if (s->kind == S_FIELD) n++;
        else if (s->kind == S_INLINE) n += top_fields(&s->sels, seen);
        else {
            Frag *f = find_frag(s->name);
            bool again = false;
            for (int j = 0; f && j < seen->n; j++) again |= seen->v[j] == f;
            if (!f || again) continue;
            push(seen, f);
            n += top_fields(&f->sels, seen);
        }
    }
    return n;
}

static void dedupe_errors(void) {
    Vec out = {0};
    for (int i = 0; i < errs.n; i++) {
        Error *e = errs.v[i];
        bool again = false;
        for (int j = 0; j < out.n && !again; j++) {
            Error *o = out.v[j];
            again = !strcmp(o->msg, e->msg) && o->nloc == e->nloc &&
                    (!e->nloc || (o->locs[0].line == e->locs[0].line && o->locs[0].col == e->locs[0].col));
        }
        if (!again) push(&out, e);
    }
    errs = out;
}

// The validation rules of the specification, on Q against the schema.
static void validate(void) {
    for (int i = 0; i < Q->sys_names.n; i++) {
        NameRef *r = Q->sys_names.v[i];
        error_at(r->line, r->col, "The \"%s\" definition is not executable.", r->name);
    }
    int anonymous = 0;
    for (int i = 0; i < Q->ops.n; i++) {
        Op *op = Q->ops.v[i];
        if (!op->name) anonymous++;
    }
    for (int i = 0; i < Q->ops.n; i++) {
        Op *op = Q->ops.v[i];
        if (!op->name && Q->ops.n > 1)
            error_at(op->line, op->col, "This anonymous operation must be the only defined operation.");
        for (int j = 0; op->name && j < i; j++) {
            Op *o = Q->ops.v[j];
            if (o->name && !strcmp(o->name, op->name))
                error_at2(o->name_line, o->name_col, op->name_line, op->name_col,
                          "There can be only one operation named \"%s\".", op->name);
        }
    }
    (void)anonymous;
    for (int i = 0; i < Q->frags.n; i++) {
        Frag *f = Q->frags.v[i];
        for (int j = 0; j < i; j++) {
            Frag *o = Q->frags.v[j];
            if (!strcmp(o->name, f->name))
                error_at2(o->line, o->col, f->line, f->col, "There can be only one fragment named \"%s\".", f->name);
        }
        check_dirs(&f->dirs, DL_FRAGMENT_DEFINITION);
        Type *t = find_type(f->type_cond);
        if (!t) error_at(f->cond_line, f->cond_col, "%s", unknown_type(f->type_cond));
        else if (!is_composite(t))
            error_at(f->cond_line, f->cond_col, "Fragment \"%s\" cannot condition on non composite type \"%s\".", f->name,
                     f->type_cond);
        else check_selections(&f->sels, t);
    }
    {
        Vec path = {0}, stack = {0};
        for (int i = 0; i < Q->frags.n; i++) {
            Frag *f = Q->frags.v[i];
            if (!f->mark) frag_cycles(f, &path, &stack);
        }
    }
    for (int i = 0; i < Q->ops.n; i++) {
        Op *op = Q->ops.v[i];
        Type *root = S.roots[op->kind];
        check_dirs(&op->dirs, DL_QUERY + op->kind);
        for (int j = 0; j < op->vars.n; j++) {
            VarDef *v = op->vars.v[j];
            for (int k = 0; k < j; k++) {
                VarDef *o = op->vars.v[k];
                if (!strcmp(o->name, v->name))
                    error_at2(o->name_line, o->name_col, v->name_line, v->name_col,
                              "There can be only one variable named \"$%s\".", v->name);
            }
            Type *t = named(v->type);
            if (!t) error_at(v->type->line, v->type->col, "%s", unknown_type(inner_name(v->type)));
            else if (!is_input_type(t))
                error_at(v->type->line, v->type->col, "Variable \"$%s\" cannot be non-input type \"%s\".", v->name,
                         type_str(v->type));
            else if (v->def) check_value(v->def, v->type, false);
            check_dirs(&v->dirs, DL_VARIABLE_DEFINITION);
        }
        if (!root) continue; // an error when it runs
        check_selections(&op->sels, root);
        if (op->kind == OP_SUBSCRIPTION) {
            Vec seen = {0};
            if (top_fields(&op->sels, &seen) != 1)
                error_at(op->line, op->col, op->name ? "Subscription \"%s\" must select only one top level field."
                                                     : "Anonymous Subscription must select only one top level field.",
                         op->name);
        }
        Vec used = {0}, seen = {0};
        dir_values(&op->dirs, &used);
        usages(&op->sels, &used, &seen);
        for (int j = 0; j < used.n; j++) {
            Value *u = used.v[j];
            VarDef *vd = NULL;
            for (int k = 0; k < op->vars.n && !vd; k++) {
                VarDef *c = op->vars.v[k];
                if (!strcmp(c->name, u->s)) vd = c;
            }
            if (!vd) {
                if (op->name)
                    error_at2(u->line, u->col, op->line, op->col, "Variable \"$%s\" is not defined by operation \"%s\".",
                              u->s, op->name);
                else error_at2(u->line, u->col, op->line, op->col, "Variable \"$%s\" is not defined.", u->s);
                continue;
            }
            for (int k = 0; k < op->vars.n; k++) {
                VarDef *c = op->vars.v[k];
                if (!strcmp(c->name, u->s)) c->used = true;
            }
            if (!u->expected || !named(vd->type)) continue;
            TypeRef *want = u->expected;
            if (want->kind == TR_NONNULL && vd->type->kind != TR_NONNULL &&
                ((vd->def && vd->def->kind != V_NULL) || u->loc_has_default))
                want = want->of;
            if (!subtype(vd->type, want))
                error_at2(vd->line, vd->col, u->line, u->col,
                          "Variable \"$%s\" of type \"%s\" used in position expecting type \"%s\".", vd->name,
                          type_str(vd->type), type_str(u->expected));
        }
        for (int j = 0; j < op->vars.n; j++) {
            VarDef *v = op->vars.v[j];
            if (!v->used) {
                if (op->name)
                    error_at(v->line, v->col, "Variable \"$%s\" is never used in operation \"%s\".", v->name, op->name);
                else error_at(v->line, v->col, "Variable \"$%s\" is never used.", v->name);
            }
        }
        overlapping(&op->sels, root);
    }
    for (int i = 0; i < Q->frags.n; i++) {
        Frag *f = Q->frags.v[i];
        if (!f->used) error_at(f->line, f->col, "Fragment \"%s\" is never used.", f->name);
        Type *t = find_type(f->type_cond);
        if (t && is_composite(t)) overlapping(&f->sels, t);
    }
    dedupe_errors();
}

// --- input coercion -----------------------------------------------------------------------------

static const char *jtext(Json *j) {
    Buf b = {0};
    put_json(&b, j, 0, 0);
    return b.s;
}

static char coerce_err[600];
static Json *coerce_bad;      // the value that couldn't be coerced
static const char *coerce_at; // where it is, as ".a[0]"

static bool coerce_fail(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    vsnprintf(coerce_err, sizeof(coerce_err), f, ap);
    va_end(ap);
    return false;
}

static bool int32_double(double d) { return d == floor(d) && d >= INT_MIN && d <= INT_MAX; }

// A JSON value as graphql-js shows one in messages: { a: 1, b: "x" }.
static void put_inspect(Buf *b, Json *v, int depth) {
    if (v->kind == J_LIST) {
        if (depth > 2) return put(b, "[Array]");
        putc_(b, '[');
        for (int i = 0; i < v->items.n; i++) {
            if (i) put(b, ", ");
            put_inspect(b, v->items.v[i], depth + 1);
        }
        putc_(b, ']');
    } else if (v->kind == J_OBJECT) {
        if (!v->keys.n) return put(b, "{}");
        if (depth > 2) return put(b, "[Object]");
        put(b, "{ ");
        for (int i = 0; i < v->keys.n; i++) {
            putf(b, "%s%s: ", i ? ", " : "", (char *)v->keys.v[i]);
            put_inspect(b, v->items.v[i], depth + 1);
        }
        put(b, " }");
    } else put_json(b, v, 0, 0);
}

static const char *inspect(Json *v) {
    Buf b = {0};
    put_inspect(&b, v, 0);
    return b.s;
}

static Json *literal(Value *v, TypeRef *t, Json *vars);

#define BAD(...) (coerce_bad = v, coerce_at = at, coerce_fail(__VA_ARGS__))

// Coerces a JSON value given for a variable to an input type. at is where
// the value is inside the variable, for messages.
static bool coerce_input(Json *v, TypeRef *t, Json **out, const char *at) {
    if (t->kind == TR_NONNULL) {
        if (v->kind == J_NULL) return BAD("Expected non-nullable type \"%s\" not to be null.", type_str(t));
        return coerce_input(v, t->of, out, at);
    }
    if (v->kind == J_NULL) {
        *out = JNULL;
        return true;
    }
    if (t->kind == TR_LIST) {
        Json *l = jnew(J_LIST);
        if (v->kind == J_LIST) {
            for (int i = 0; i < v->items.n; i++) {
                Json *x = JNULL;
                if (!coerce_input(v->items.v[i], t->of, &x, fmt("%s[%d]", at, i))) return false;
                push(&l->items, x);
            }
        } else {
            Json *x = JNULL;
            if (!coerce_input(v, t->of, &x, at)) return false;
            push(&l->items, x);
        }
        *out = l;
        return true;
    }
    Type *ty = find_type(t->name);
    if (ty->kind == K_INPUT) {
        if (v->kind != J_OBJECT) return BAD("Expected type \"%s\" to be an object.", ty->name);
        Json *o = jnew(J_OBJECT);
        for (int i = 0; i < ty->fields.n; i++) {
            InputValue *iv = ty->fields.v[i];
            Json *fv = jget(v, iv->name), *x = JNULL;
            if (!fv) {
                if (iv->def) jset(o, iv->name, literal(iv->def, iv->type, NULL));
                else if (iv->type->kind == TR_NONNULL)
                    return BAD("Field \"%s\" of required type \"%s\" was not provided.", iv->name, type_str(iv->type));
                continue;
            }
            if (!coerce_input(fv, iv->type, &x, fmt("%s.%s", at, iv->name))) return false;
            jset(o, iv->name, x);
        }
        if (find_dir(&ty->dirs, "oneOf")) {
            if (v->keys.n != 1) return BAD("Exactly one key must be specified for OneOf type \"%s\".", ty->name);
            Json *x = v->items.v[0];
            if (x->kind == J_NULL) {
                const char *k = v->keys.v[0];
                coerce_bad = x;
                coerce_at = fmt("%s.%s", at, k);
                return coerce_fail("Field \"%s\" must be non-null.", k);
            }
        }
        for (int i = 0; i < v->keys.n; i++)
            if (!find_input(&ty->fields, v->keys.v[i])) {
                Vec names = input_names(&ty->fields);
                return BAD("Field \"%s\" is not defined by type \"%s\".%s", (char *)v->keys.v[i], ty->name,
                           did_you_mean(NULL, v->keys.v[i], &names));
            }
        *out = o;
        return true;
    }
    if (ty->kind == K_ENUM) {
        if (v->kind != J_STRING) return BAD("Enum \"%s\" cannot represent non-string value: %s.", ty->name, inspect(v));
        if (!find_enum_value(ty, v->s)) {
            Vec names = value_names(ty);
            return BAD("Value \"%s\" does not exist in \"%s\" enum.%s", v->s, ty->name,
                       did_you_mean("the enum value", v->s, &names));
        }
        *out = v;
        return true;
    }
    const char *n = ty->name;
    if (!strcmp(n, "Int")) {
        if (!is_number(v) || !int32_double(num(v)))
            return BAD(is_number(v) && num(v) == floor(num(v)) ? "Int cannot represent non 32-bit signed integer value: %s"
                                                                 : "Int cannot represent non-integer value: %s",
                       inspect(v));
        *out = jint((long long)num(v));
    } else if (!strcmp(n, "Float")) {
        if (!is_number(v)) return BAD("Float cannot represent non numeric value: %s", inspect(v));
        *out = v;
    } else if (!strcmp(n, "String")) {
        if (v->kind != J_STRING) return BAD("String cannot represent a non string value: %s", inspect(v));
        *out = v;
    } else if (!strcmp(n, "Boolean")) {
        if (v->kind != J_BOOL) return BAD("Boolean cannot represent a non boolean value: %s", inspect(v));
        *out = v;
    } else if (!strcmp(n, "ID")) {
        if (v->kind == J_STRING) *out = v;
        else if (v->kind == J_INT) *out = jstr(fmt("%lld", v->i));
        else return BAD("ID cannot represent value: %s", inspect(v));
    } else *out = v;
    return true;
}

// The value of a literal of an input type, with variables from vars. A
// variable that wasn't given is NULL (left out).
static Json *literal(Value *v, TypeRef *t, Json *vars) {
    if (v->kind == V_VAR) return vars ? jget(vars, v->s) : NULL;
    if (t->kind == TR_NONNULL) t = t->of;
    switch (v->kind) {
    case V_NULL: return JNULL;
    case V_LIST: {
        Json *l = jnew(J_LIST);
        TypeRef *it = t->kind == TR_LIST ? t->of : t;
        for (int i = 0; i < v->items.n; i++) {
            Json *x = literal(v->items.v[i], it, vars);
            push(&l->items, x ? x : JNULL);
        }
        return l;
    }
    default: break;
    }
    if (t->kind == TR_LIST) { // one item where a list goes
        Json *l = jnew(J_LIST), *x = literal(v, t->of, vars);
        push(&l->items, x ? x : JNULL);
        return l;
    }
    Type *ty = find_type(t->name);
    if (v->kind == V_OBJECT) {
        Json *o = jnew(J_OBJECT);
        for (int i = 0; ty && i < ty->fields.n; i++) {
            InputValue *iv = ty->fields.v[i];
            Json *x = NULL;
            for (int j = 0; j < v->keys.n; j++)
                if (!strcmp(v->keys.v[j], iv->name)) x = literal(v->items.v[j], iv->type, vars);
            if (!x && iv->def) x = literal(iv->def, iv->type, NULL);
            if (x) jset(o, iv->name, x);
        }
        return o;
    }
    const char *n = ty ? ty->name : "";
    switch (v->kind) {
    case V_INT:
        if (!strcmp(n, "Float")) return jfloat(strtod(v->s, NULL));
        if (!strcmp(n, "ID")) return jstr(v->s);
        return jint(strtoll(v->s, NULL, 10));
    case V_FLOAT: return jfloat(strtod(v->s, NULL));
    case V_BOOL: return jbool(v->b);
    default: return jstr(v->s); // strings and enum values
    }
}

// The arguments of a field or directive, as a JSON object. False with an
// error message if a required one has no value.
static bool coerce_args(Vec *defs, Vec *given, Json *vars, Json **out) {
    Json *o = jnew(J_OBJECT);
    for (int i = 0; i < defs->n; i++) {
        InputValue *iv = defs->v[i];
        Arg *a = find_arg(given, iv->name);
        Json *x = a ? literal(a->value, iv->type, vars) : NULL;
        if (!x && iv->def) x = literal(iv->def, iv->type, NULL);
        if (!x) {
            if (iv->type->kind == TR_NONNULL) {
                if (a && a->value->kind == V_VAR)
                    return coerce_fail("Argument \"%s\" of required type \"%s\" was provided the variable \"$%s\" which "
                                       "was not provided a runtime value.",
                                       iv->name, type_str(iv->type), a->value->s);
                return coerce_fail("Argument \"%s\" of required type \"%s\" was not provided.", iv->name,
                                   type_str(iv->type));
            }
            continue;
        }
        if (x->kind == J_NULL && iv->type->kind == TR_NONNULL)
            return coerce_fail("Argument \"%s\" of non-null type \"%s\" must not be null.", iv->name, type_str(iv->type));
        jset(o, iv->name, x);
    }
    *out = o;
    return true;
}

// The variables of an operation, from the JSON given. Errors go to errs.
static Json *coerce_variables(Op *op, Json *given) {
    Json *o = jnew(J_OBJECT);
    for (int i = 0; i < op->vars.n; i++) {
        VarDef *vd = op->vars.v[i];
        Json *v = given ? jget(given, vd->name) : NULL, *x = JNULL;
        if (!v) {
            if (vd->def) jset(o, vd->name, literal(vd->def, vd->type, NULL));
            else if (vd->type->kind == TR_NONNULL)
                error_at(vd->line, vd->col, "Variable \"$%s\" of required type \"%s\" was not provided.", vd->name,
                         type_str(vd->type));
            continue;
        }
        if (v->kind == J_NULL && vd->type->kind == TR_NONNULL) {
            error_at(vd->line, vd->col, "Variable \"$%s\" of non-null type \"%s\" must not be null.", vd->name,
                     type_str(vd->type));
            continue;
        }
        if (!coerce_input(v, vd->type, &x, "")) {
            error_at(vd->line, vd->col, "Variable \"$%s\" got invalid value %s%s; %s", vd->name, inspect(coerce_bad),
                     *coerce_at ? fmt(" at \"%s%s\"", vd->name, coerce_at) : "", coerce_err);
            continue;
        }
        jset(o, vd->name, x);
    }
    return o;
}

// --- introspection ------------------------------------------------------------------------------

static Json *intro_schema_value;

static Json *intro_ref(TypeRef *t) {
    if (t->kind == TR_NAMED) {
        Type *ty = find_type(t->name);
        return ty && ty->intro ? ty->intro : JNULL;
    }
    Json *o = jnew(J_OBJECT);
    jset(o, "kind", jstr(t->kind == TR_LIST ? "LIST" : "NON_NULL"));
    jset(o, "name", JNULL);
    jset(o, "ofType", intro_ref(t->of));
    return o;
}

static void set_deprecation(Json *o, Vec *dirs) {
    Dir *d = find_dir(dirs, "deprecated");
    jset(o, "isDeprecated", jbool(d != NULL));
    Arg *r = d ? find_arg(&d->args, "reason") : NULL;
    jset(o, "deprecationReason", !d ? JNULL : r && r->value->kind == V_STRING ? jstr(r->value->s) : jstr("No longer supported"));
}

static Json *opt_str(const char *s) { return s ? jstr(s) : JNULL; }

static Json *intro_inputs(Vec *ivs) {
    Json *l = jnew(J_LIST);
    for (int i = 0; i < ivs->n; i++) {
        InputValue *iv = ivs->v[i];
        Json *o = jnew(J_OBJECT);
        jset(o, "name", jstr(iv->name));
        jset(o, "description", opt_str(iv->desc));
        jset(o, "type", intro_ref(iv->type));
        jset(o, "defaultValue", iv->def ? jstr(value_str(iv->def)) : JNULL);
        set_deprecation(o, &iv->dirs);
        push(&l->items, o);
    }
    return l;
}

static Json *intro_names(Vec *types) {
    Json *l = jnew(J_LIST);
    for (int i = 0; i < types->n; i++) {
        Type *t = types->v[i];
        if (t->intro) push(&l->items, t->intro);
    }
    return l;
}

static Json *intro_schema(void) {
    if (intro_schema_value) return intro_schema_value;
    for (int i = 0; i < S.types.n; i++) {
        Type *t = S.types.v[i];
        t->intro = jnew(J_OBJECT);
    }
    for (int i = 0; i < S.types.n; i++) {
        Type *t = S.types.v[i];
        Json *o = t->intro;
        jset(o, "kind", jstr(kind_names[t->kind]));
        jset(o, "name", jstr(t->name));
        jset(o, "description", opt_str(t->desc));
        Dir *sb = find_dir(&t->dirs, "specifiedBy");
        Arg *url = sb ? find_arg(&sb->args, "url") : NULL;
        jset(o, "specifiedByURL", url ? jstr(url->value->s) : JNULL);
        Json *fields = JNULL, *ifaces = JNULL, *possible_ = JNULL, *values = JNULL, *inputs = JNULL;
        if (t->kind == K_OBJECT || t->kind == K_INTERFACE) {
            fields = jnew(J_LIST);
            for (int j = 0; j < t->fields.n; j++) {
                Field *f = t->fields.v[j];
                Json *fo = jnew(J_OBJECT);
                jset(fo, "name", jstr(f->name));
                jset(fo, "description", opt_str(f->desc));
                jset(fo, "args", intro_inputs(&f->args));
                jset(fo, "type", intro_ref(f->type));
                set_deprecation(fo, &f->dirs);
                push(&fields->items, fo);
            }
            Vec iv = {0};
            for (int j = 0; j < t->ifaces.n; j++) {
                NameRef *r = t->ifaces.v[j];
                Type *it = find_type(r->name);
                if (it) push(&iv, it);
            }
            ifaces = intro_names(&iv);
        }
        if (is_abstract(t)) {
            Vec pt = possible_types(t);
            possible_ = intro_names(&pt);
        }
        if (t->kind == K_ENUM) {
            values = jnew(J_LIST);
            for (int j = 0; j < t->values.n; j++) {
                EnumValue *e = t->values.v[j];
                Json *eo = jnew(J_OBJECT);
                jset(eo, "name", jstr(e->name));
                jset(eo, "description", opt_str(e->desc));
                set_deprecation(eo, &e->dirs);
                push(&values->items, eo);
            }
        }
        if (t->kind == K_INPUT) inputs = intro_inputs(&t->fields);
        jset(o, "fields", fields);
        jset(o, "interfaces", ifaces);
        jset(o, "possibleTypes", possible_);
        jset(o, "enumValues", values);
        jset(o, "inputFields", inputs);
        jset(o, "ofType", JNULL);
        jset(o, "isOneOf", t->kind == K_INPUT ? jbool(find_dir(&t->dirs, "oneOf") != NULL) : JNULL);
    }
    Json *s = jnew(J_OBJECT);
    jset(s, "description", JNULL);
    jset(s, "types", intro_names(&S.types));
    for (int k = 0; k < 3; k++) {
        static const char *keys[] = {"queryType", "mutationType", "subscriptionType"};
        jset(s, keys[k], S.roots[k] ? S.roots[k]->intro : JNULL);
    }
    Json *dirs = jnew(J_LIST);
    for (int i = 0; i < S.dirdefs.n; i++) {
        DirDef *d = S.dirdefs.v[i];
        Json *o = jnew(J_OBJECT);
        jset(o, "name", jstr(d->name));
        jset(o, "description", opt_str(d->desc));
        jset(o, "isRepeatable", jbool(d->repeatable));
        Json *locs = jnew(J_LIST);
        for (int k = 0; k < d->norder; k++) push(&locs->items, jstr(dl_names[d->order[k]]));
        jset(o, "locations", locs);
        jset(o, "args", intro_inputs(&d->args));
        push(&dirs->items, o);
    }
    jset(s, "directives", dirs);
    return intro_schema_value = s;
}

// --- execution ----------------------------------------------------------------------------------

typedef struct Path Path;
struct Path {
    Path *prev;
    const char *key; // or NULL for a list index
    int index;
};

static Json *path_json(Path *p) {
    Vec segs = {0};
    for (; p; p = p->prev) push(&segs, p);
    Json *l = jnew(J_LIST);
    for (int i = segs.n - 1; i >= 0; i--) {
        Path *s = segs.v[i];
        push(&l->items, s->key ? jstr(s->key) : jint(s->index));
    }
    return l;
}

static struct {
    Json *vars, *root;
} X;

static void field_error(Vec *fields, Path *path, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    Error *e = verror(f, ap);
    va_end(ap);
    Sel *s = fields->v[0];
    e->locs[e->nloc++] = (struct loc){s->line, s->col};
    e->path = path_json(path);
}

static bool directive_if(Vec *dirs, const char *name, bool *value) {
    Dir *d = find_dir(dirs, name);
    if (!d) return false;
    Arg *a = find_arg(&d->args, "if");
    Json *v = a ? literal(a->value, mk_named("Boolean"), X.vars) : NULL;
    *value = v && v->kind == J_BOOL && v->b;
    return true;
}

static bool included(Vec *dirs) {
    bool v;
    if (directive_if(dirs, "skip", &v) && v) return false;
    if (directive_if(dirs, "include", &v) && !v) return false;
    return true;
}

static bool applies(const char *cond, Type *t) {
    if (!cond) return true;
    Type *c = find_type(cond);
    if (!c) return false;
    return c == t || (is_abstract(c) && possible(c, t));
}

typedef struct {
    Vec keys;   // response names
    Vec fields; // Vec* of Sel*, one per key
} Groups;

static void collect_fields(Type *t, Vec *sels, Groups *g, Vec *seen) {
    for (int i = 0; i < sels->n; i++) {
        Sel *s = sels->v[i];
        if (!included(&s->dirs)) continue;
        if (s->kind == S_FIELD) {
            const char *k = resp_name(s);
            int at = -1;
            for (int j = 0; j < g->keys.n && at < 0; j++)
                if (!strcmp(g->keys.v[j], k)) at = j;
            if (at < 0) {
                push(&g->keys, (void *)k);
                push(&g->fields, alloc(sizeof(Vec)));
                at = g->keys.n - 1;
            }
            push(g->fields.v[at], s);
        } else if (s->kind == S_INLINE) {
            if (applies(s->type_cond, t)) collect_fields(t, &s->sels, g, seen);
        } else {
            bool again = false;
            for (int j = 0; j < seen->n; j++) again |= !strcmp(seen->v[j], s->name);
            if (again) continue;
            push(seen, (void *)s->name);
            Frag *f = find_frag(s->name);
            if (f && applies(f->type_cond, t)) collect_fields(t, &f->sels, g, seen);
        }
    }
}

// Equality between a data value and an argument, where an ID argument (a
// string) can match a number.
static bool loose_equal(Json *a, Json *b) {
    if (jequal(a, b)) return true;
    if (a->kind == J_STRING && is_number(b)) return !strcmp(a->s, jtext(b));
    if (b->kind == J_STRING && is_number(a)) return !strcmp(b->s, jtext(a));
    return false;
}

static const char *dir_string(Dir *d, const char *arg, const char *def) {
    Arg *a = find_arg(&d->args, arg);
    return a && a->value->kind == V_STRING ? a->value->s : def;
}

// Follows a dotted path of properties.
static Json *walk_path(Json *v, const char *path) {
    while (*path && v) {
        const char *dot = strchr(path, '.');
        size_t n = dot ? (size_t)(dot - path) : strlen(path);
        v = jget(v, dup_n(path, n));
        path += n + (dot ? 1 : 0);
    }
    return v;
}

static bool is_list_type(TypeRef *t) { return (t->kind == TR_NONNULL ? t->of : t)->kind == TR_LIST; }

// Reads a field's value from the data (the default resolver; see the top of
// this file).
static Json *resolve(Type *parent, Field *def, Json *src, Json *args) {
    Json *v;
    Dir *from = find_dir(&def->dirs, "from");
    bool narrowed = false;
    if (from) {
        const char *path = dir_string(from, "path", "");
        Json *base = src;
        if (*path == '/') base = X.root, path++;
        v = walk_path(base, path);
        const char *by = dir_string(from, "by", NULL), *match = dir_string(from, "match", "id");
        if (by && v) {
            Json *key = jget(src, by);
            Json *l = jnew(J_LIST);
            Vec *items = &v->items;
            Vec one = {0};
            if (v->kind != J_LIST) push(&one, v), items = &one;
            for (int i = 0; key && i < items->n; i++) {
                Json *it = items->v[i], *mv = jget(it, match);
                if (!mv) continue;
                bool hit = false;
                if (key->kind == J_LIST)
                    for (int k = 0; k < key->items.n && !hit; k++) hit = loose_equal(mv, key->items.v[k]);
                else hit = loose_equal(mv, key);
                if (hit) push(&l->items, it);
            }
            v = l;
            narrowed = true;
        }
    } else v = jget(src, def->name);
    if (!v) v = JNULL;
    if (parent->name[0] == '_' && parent->name[1] == '_') { // introspection: includeDeprecated
        Json *inc = jget(args, "includeDeprecated");
        if (inc && inc->kind == J_BOOL && !inc->b && v->kind == J_LIST) {
            Json *l = jnew(J_LIST);
            for (int i = 0; i < v->items.n; i++) {
                Json *d = jget(v->items.v[i], "isDeprecated");
                if (!d || !d->b) push(&l->items, v->items.v[i]);
            }
            v = l;
        }
        return v;
    }
    if (v->kind == J_LIST && args->keys.n) {
        long long first = -1, last = -1, offset = 0;
        Json *l = jnew(J_LIST);
        for (int i = 0; i < v->items.n; i++) {
            Json *it = v->items.v[i];
            bool keep = true;
            for (int k = 0; k < args->keys.n && keep; k++) {
                const char *an = args->keys.v[k];
                Json *av = args->items.v[k];
                if (av->kind == J_NULL) continue;
                if (!strcmp(an, "first") || !strcmp(an, "limit") || !strcmp(an, "last") || !strcmp(an, "offset") ||
                    !strcmp(an, "skip"))
                    if (is_number(av) && !jget(it, an)) continue;
                Json *iv = jget(it, an);
                if (!iv) iv = jget(it, fmt("%ss", an)); // tag: "os" looks in tags
                keep = iv && loose_equal(iv, av);
                for (int x = 0; iv && !keep && iv->kind == J_LIST && x < iv->items.n; x++)
                    keep = loose_equal(iv->items.v[x], av);
            }
            if (keep) push(&l->items, it);
        }
        for (int k = 0; k < args->keys.n; k++) {
            const char *an = args->keys.v[k];
            Json *av = args->items.v[k];
            if (!is_number(av)) continue;
            long long n = (long long)num(av);
            if (!strcmp(an, "first") || !strcmp(an, "limit")) first = n;
            else if (!strcmp(an, "last")) last = n;
            else if (!strcmp(an, "offset") || !strcmp(an, "skip")) offset = n;
        }
        Json *r = jnew(J_LIST);
        int count = 0;
        for (int i = 0; i < l->items.n; i++) {
            if (i < offset) continue;
            if (first >= 0 && count >= first) break;
            push(&r->items, l->items.v[i]);
            count++;
        }
        if (last >= 0 && r->items.n > last) {
            Json *t = jnew(J_LIST);
            for (int i = r->items.n - (int)last; i < r->items.n; i++) push(&t->items, r->items.v[i]);
            r = t;
        }
        v = r;
        narrowed = true;
    }
    if (narrowed && v->kind == J_LIST && !is_list_type(def->type))
        v = v->items.n ? v->items.v[0] : JNULL;
    return v;
}

static Json *exec_set(Type *t, Vec *sels, Json *src, Path *path, bool *fail);

static Json *serialize(Type *t, Json *v, const char **err) {
    const char *n = t->name;
    if (t->kind == K_ENUM) {
        if (v->kind == J_STRING && find_enum_value(t, v->s)) return v;
        *err = fmt("Enum \"%s\" cannot represent value: %s", n, jtext(v));
        return NULL;
    }
    if (!strcmp(n, "Int")) {
        double d;
        if (v->kind == J_BOOL) return jint(v->b);
        if (is_number(v)) d = num(v);
        else if (v->kind == J_STRING && *v->s) {
            char *e;
            d = strtod(v->s, &e);
            if (*e) d = 0.5;
        } else d = 0.5;
        if (d == floor(d) && !int32_double(d)) {
            *err = fmt("Int cannot represent non 32-bit signed integer value: %s", jtext(v));
            return NULL;
        }
        if (d != floor(d)) {
            *err = fmt("Int cannot represent non-integer value: %s", jtext(v));
            return NULL;
        }
        return jint((long long)d);
    }
    if (!strcmp(n, "Float")) {
        if (is_number(v)) return v;
        if (v->kind == J_BOOL) return jint(v->b);
        if (v->kind == J_STRING && *v->s) {
            char *e;
            double d = strtod(v->s, &e);
            if (!*e) return jfloat(d);
        }
        *err = fmt("Float cannot represent non numeric value: %s", jtext(v));
        return NULL;
    }
    if (!strcmp(n, "String")) {
        if (v->kind == J_STRING) return v;
        if (is_number(v)) return jstr(jtext(v));
        if (v->kind == J_BOOL) return jstr(v->b ? "true" : "false");
        *err = fmt("String cannot represent value: %s", jtext(v));
        return NULL;
    }
    if (!strcmp(n, "Boolean")) {
        if (v->kind == J_BOOL) return v;
        if (is_number(v)) return jbool(num(v) != 0);
        *err = fmt("Boolean cannot represent a non boolean value: %s", jtext(v));
        return NULL;
    }
    if (!strcmp(n, "ID")) {
        if (v->kind == J_STRING) return v;
        if (v->kind == J_INT || (v->kind == J_FLOAT && v->f == floor(v->f))) return jstr(jtext(v));
        *err = fmt("ID cannot represent value: %s", jtext(v));
        return NULL;
    }
    return v; // a custom scalar: any JSON
}

// The object type of a value of an abstract type.
static Type *runtime_type(Type *a, Json *v, Vec *fields, Path *path, Type *parent) {
    Sel *s = fields->v[0];
    Json *tn = jget(v, "__typename");
    if (tn && tn->kind == J_STRING) {
        Type *t = find_type(tn->s);
        if (!t || t->kind != K_OBJECT) {
            field_error(fields, path, "Abstract type \"%s\" was resolved to a type \"%s\" that does not exist inside the schema.",
                        a->name, tn->s);
            return NULL;
        }
        if (!possible(a, t)) {
            field_error(fields, path, "Runtime Object type \"%s\" is not a possible type for \"%s\".", t->name, a->name);
            return NULL;
        }
        return t;
    }
    Vec pt = possible_types(a);
    if (pt.n == 1) return pt.v[0];
    Type *only = NULL;
    int fits = 0;
    for (int i = 0; i < pt.n; i++) {
        Type *t = pt.v[i];
        bool ok = true;
        for (int k = 0; k < v->keys.n && ok; k++) ok = find_field(t, v->keys.v[k]) != NULL;
        if (ok) fits++, only = t;
    }
    if (fits == 1) return only;
    field_error(fields, path,
                "Abstract type \"%s\" must resolve to an Object type at runtime for field \"%s.%s\". Give the value a "
                "\"__typename\".",
                a->name, parent->name, s->name);
    return NULL;
}

static Json *complete(TypeRef *t, Vec *fields, Json *v, Path *path, Type *parent, bool *fail);

static Json *complete_nullable(TypeRef *t, Vec *fields, Json *v, Path *path, Type *parent, bool *fail) {
    if (v->kind == J_NULL) return JNULL;
    Sel *s = fields->v[0];
    if (t->kind == TR_LIST) {
        if (v->kind != J_LIST) {
            field_error(fields, path, "Expected Iterable, but did not find one for field \"%s.%s\".", parent->name, s->name);
            *fail = true;
            return NULL;
        }
        Json *l = jnew(J_LIST);
        for (int i = 0; i < v->items.n; i++) {
            Path p = {path, NULL, i};
            bool f = false;
            Json *r = complete(t->of, fields, v->items.v[i], &p, parent, &f);
            if (f) {
                *fail = true;
                return NULL;
            }
            push(&l->items, r);
        }
        return l;
    }
    Type *ty = find_type(t->name);
    if (is_leaf(ty)) {
        const char *err = NULL;
        Json *r = serialize(ty, v, &err);
        if (!r) {
            field_error(fields, path, "%s", err);
            *fail = true;
        }
        return r;
    }
    if (v->kind != J_OBJECT) {
        field_error(fields, path, "Expected value of type \"%s\" to be an object, found: %s.", ty->name, jtext(v));
        *fail = true;
        return NULL;
    }
    if (is_abstract(ty)) {
        ty = runtime_type(ty, v, fields, path, parent);
        if (!ty) {
            *fail = true;
            return NULL;
        }
    }
    Vec sub = {0};
    for (int i = 0; i < fields->n; i++) {
        Sel *f = fields->v[i];
        for (int j = 0; j < f->sels.n; j++) push(&sub, f->sels.v[j]);
    }
    return exec_set(ty, &sub, v, path, fail);
}

static Json *complete(TypeRef *t, Vec *fields, Json *v, Path *path, Type *parent, bool *fail) {
    bool f = false;
    if (t->kind == TR_NONNULL) {
        Json *r = complete_nullable(t->of, fields, v, path, parent, &f);
        if (f) {
            *fail = true;
            return NULL;
        }
        if (r->kind == J_NULL) {
            Sel *s = fields->v[0];
            field_error(fields, path, "Cannot return null for non-nullable field %s.%s.", parent->name, s->name);
            *fail = true;
            return NULL;
        }
        return r;
    }
    Json *r = complete_nullable(t, fields, v, path, parent, &f);
    return f ? JNULL : r;
}

static Json *exec_field(Type *parent, Vec *fields, Json *src, Path *path, bool *fail) {
    Sel *s = fields->v[0];
    if (!strcmp(s->name, "__typename")) return jstr(parent->name);
    Field *def = field_def(parent, s->name);
    if (!def) return NULL; // can't happen after validation
    Json *args = NULL;
    if (!coerce_args(&def->args, &s->args, X.vars, &args)) {
        field_error(fields, path, "%s", coerce_err);
        if (def->type->kind == TR_NONNULL) *fail = true;
        return JNULL;
    }
    Json *v;
    if (def == &schema_field) v = intro_schema();
    else if (def == &type_field) {
        intro_schema();
        Json *n = jget(args, "name");
        Type *t = n ? find_type(n->s) : NULL;
        v = t ? t->intro : JNULL;
    } else v = resolve(parent, def, src, args);
    return complete(def->type, fields, v, path, parent, fail);
}

static Json *exec_set(Type *t, Vec *sels, Json *src, Path *path, bool *fail) {
    Groups g = {0};
    Vec seen = {0};
    collect_fields(t, sels, &g, &seen);
    Json *o = jnew(J_OBJECT);
    for (int i = 0; i < g.keys.n; i++) {
        Path p = {path, g.keys.v[i], 0};
        bool f = false;
        Json *r = exec_field(t, g.fields.v[i], src, &p, &f);
        if (f) {
            *fail = true;
            return NULL;
        }
        if (r) jset(o, g.keys.v[i], r);
    }
    return o;
}

static void put_errors(Buf *b, int indent) {
    Json *l = jnew(J_LIST);
    for (int i = 0; i < errs.n; i++) {
        Error *e = errs.v[i];
        Json *o = jnew(J_OBJECT);
        jset(o, "message", jstr(e->msg));
        if (e->nloc) {
            Json *locs = jnew(J_LIST);
            for (int k = 0; k < e->nloc; k++) {
                Json *lo = jnew(J_OBJECT);
                jset(lo, "line", jint(e->locs[k].line));
                jset(lo, "column", jint(e->locs[k].col));
                push(&locs->items, lo);
            }
            jset(o, "locations", locs);
        }
        if (e->path) jset(o, "path", e->path);
        push(&l->items, o);
    }
    put_json(b, l, indent, 1);
}

// Writes a response: {"errors": [...], "data": ...}. data NULL leaves it out.
static void respond(FILE *out, Json *data, bool has_data, int indent) {
    Buf b = {0};
    putc_(&b, '{');
    const char *nl = indent ? "\n  " : "";
    const char *sep = indent ? ": " : ":";
    if (errs.n) {
        putf(&b, "%s\"errors\"%s", nl, sep);
        put_errors(&b, indent);
        if (has_data) putc_(&b, ',');
    }
    if (has_data) {
        putf(&b, "%s\"data\"%s", nl, sep);
        put_json(&b, data ? data : JNULL, indent, 1);
    }
    put(&b, indent ? "\n}\n" : "}\n");
    fputs(b.s, out);
}

// Validates and runs one query document; returns whether it had no errors.
static bool run_query(const char *text, const char *op_name, Json *given_vars, bool check_only, int indent) {
    Lexer L;
    Doc *d = alloc(sizeof(*d));
    errs.n = 0;
    if (!parse_document(&L, text, "query", d)) {
        error_at(L.err_line, L.err_col, "%s", L.err);
        respond(stdout, NULL, false, indent);
        return false;
    }
    Q = d;
    validate();
    if (errs.n) {
        respond(stdout, NULL, false, indent);
        return false;
    }
    Op *op = NULL;
    if (op_name) {
        for (int i = 0; i < d->ops.n && !op; i++) {
            Op *o = d->ops.v[i];
            if (o->name && !strcmp(o->name, op_name)) op = o;
        }
        if (!op) error_at(0, 0, "Unknown operation named \"%s\".", op_name);
    } else if (d->ops.n == 1) op = d->ops.v[0];
    else if (!d->ops.n) error_at(0, 0, "Must provide an operation.");
    else error_at(0, 0, "Must provide operation name if query contains multiple operations.");
    if (!op) {
        respond(stdout, NULL, false, indent);
        return false;
    }
    if (check_only) {
        printf("%s%s%s is valid\n", op_names[op->kind], op->name ? " " : "", op->name ? op->name : "");
        return true;
    }
    X.vars = coerce_variables(op, given_vars);
    if (errs.n) {
        respond(stdout, NULL, false, indent);
        return false;
    }
    if (!S.roots[op->kind]) {
        error_at(op->line, op->col, "Schema is not configured to execute %s operation.", op_names[op->kind]);
        respond(stdout, NULL, true, indent);
        return false;
    }
    if (op->kind == OP_SUBSCRIPTION) {
        error_at(op->line, op->col, "Subscriptions need an event stream; graphql runs queries and mutations.");
        respond(stdout, NULL, true, indent);
        return false;
    }
    bool fail = false;
    Json *data = exec_set(S.roots[op->kind], &op->sels, X.root, NULL, &fail);
    respond(stdout, fail ? JNULL : data, true, indent);
    return errs.n == 0;
}

// --- the command --------------------------------------------------------------------------------

static char *read_file(const char *path) {
    FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!f) return NULL;
    Buf b = {0};
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) put_n(&b, tmp, (int)n);
    if (f != stdin) fclose(f);
    return b.s ? b.s : sdup("");
}

static bool exists(const char *path) { return access(path, R_OK) == 0; }

static const char *dir_of(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? dup_n(path, (size_t)(slash - path + 1)) : "";
}

static void usage(FILE *out) {
    fputs("usage: graphql [-s SCHEMA] [-d DATA] [-v VARIABLES] [-o OPERATION] [-c] [QUERY | -f FILE]\n"
          "       graphql -s SCHEMA --check | -p\n"
          "Runs GraphQL queries against JSON data, checked against a schema.\n"
          "  -s FILE    the schema, in the GraphQL schema language (default: schema.graphql\n"
          "             beside the query file, or here)\n"
          "  -d FILE    the data, as JSON (default: data.json beside the schema)\n"
          "  -v JSON    the variables, as JSON text, or @FILE\n"
          "  -o NAME    the operation to run, when the query has several\n"
          "  -f FILE    read the query from FILE (- for standard input)\n"
          "  -c         compact JSON\n"
          "  -p         print the schema\n"
          "  --check    check the schema, and the query without running it\n"
          "Without a query, graphql reads one from standard input, or asks for queries at a prompt.\n",
          out);
}

// Loads and checks the schema; prints its errors and returns false on any.
static bool load_schema(const char *path) {
    char *text = read_file(path);
    if (!text) {
        fprintf(stderr, "graphql: %s: %s\n", path, strerror(errno));
        return false;
    }
    Lexer L;
    Doc *d = alloc(sizeof(*d));
    if (!parse_document(&L, text, path, d)) {
        fprintf(stderr, "%s:%d:%d: %s\n", path, L.err_line, L.err_col, L.err);
        return false;
    }
    errs.n = 0;
    for (int i = 0; i < d->ops.n; i++) {
        Op *op = d->ops.v[i];
        error_at(op->line, op->col, "An operation doesn't belong in a schema: give queries with -f or as an argument.");
    }
    for (int i = 0; i < d->frags.n; i++) {
        Frag *f = d->frags.v[i];
        error_at(f->line, f->col, "A fragment doesn't belong in a schema.");
    }
    build_schema(d);
    for (int i = 0; i < errs.n; i++) {
        Error *e = errs.v[i];
        if (e->nloc) fprintf(stderr, "%s:%d:%d: %s\n", path, e->locs[0].line, e->locs[0].col, e->msg);
        else fprintf(stderr, "%s: %s\n", path, e->msg);
    }
    bool ok = errs.n == 0;
    errs.n = 0;
    return ok;
}

// Whether a document holds only type system definitions (it is a schema).
static bool is_schema_text(const char *text) {
    Lexer L;
    Doc d = {0};
    return parse_document(&L, text, "", &d) && !d.ops.n && !d.frags.n && d.sys_names.n;
}

// Reads queries at a prompt: a query ends where its braces close.
static int interactive(const char *op_name, Json *vars, bool check_only, int indent) {
    Buf q = {0};
    int depth = 0, status = 0;
    char line[4096];
    for (;;) {
        fputs(q.n ? "   ...> " : "graphql> ", stdout);
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) break;
        if (!q.n && (!strcmp(line, "quit\n") || !strcmp(line, "exit\n"))) break;
        bool in_string = false;
        for (char *c = line; *c; c++) {
            if (*c == '"' && (c == line || c[-1] != '\\')) in_string = !in_string;
            else if (in_string) continue;
            else if (*c == '#') break;
            else if (*c == '{') depth++;
            else if (*c == '}') depth--;
        }
        put(&q, line);
        bool blank_ = true;
        for (char *c = q.s; *c; c++) blank_ &= isspace((unsigned char)*c) != 0;
        if (blank_) {
            q.n = 0;
            continue;
        }
        if (depth <= 0) {
            if (!run_query(q.s, op_name, vars, check_only, indent)) status = 1;
            q.n = 0;
            q.s[0] = 0;
            depth = 0;
        }
    }
    if (q.n) putchar('\n');
    return status;
}

int main(int argc, char **argv) {
    const char *schema_path = NULL, *data_path = NULL, *vars_text = NULL, *op_name = NULL, *query_file = NULL,
               *query = NULL;
    bool check_only = false, print = false;
    int indent = 2;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool more = i + 1 < argc;
        if (!strcmp(a, "-s") && more) schema_path = argv[++i];
        else if (!strcmp(a, "-d") && more) data_path = argv[++i];
        else if (!strcmp(a, "-v") && more) vars_text = argv[++i];
        else if (!strcmp(a, "-o") && more) op_name = argv[++i];
        else if (!strcmp(a, "-f") && more) query_file = argv[++i];
        else if (!strcmp(a, "-c")) indent = 0;
        else if (!strcmp(a, "-p")) print = true;
        else if (!strcmp(a, "--check")) check_only = true;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "--version")) {
            puts("graphql " VERSION " (GraphQL, October 2021 edition and later)");
            return 0;
        } else if (a[0] == '-' && a[1] && !query) {
            fprintf(stderr, "graphql: unknown option %s\n", a);
            usage(stderr);
            return 2;
        } else if (!query) query = a;
        else {
            fprintf(stderr, "graphql: give one query (quote it)\n");
            return 2;
        }
    }
    if (query && query_file) {
        fprintf(stderr, "graphql: give a query or -f FILE, not both\n");
        return 2;
    }
    char *query_text = NULL;
    if (query_file) {
        query_text = read_file(query_file);
        if (!query_text) {
            fprintf(stderr, "graphql: %s: %s\n", query_file, strerror(errno));
            return 2;
        }
    } else if (query) query_text = (char *)query;

    add_builtins();
    init_meta_fields();

    // A file of type definitions is a schema to check.
    if (query_text && !schema_path && is_schema_text(query_text)) {
        const char *name = query_file ? query_file : "schema";
        if (!query_file) {
            fprintf(stderr, "graphql: that is a schema: give it with -s FILE\n");
            return 2;
        }
        if (!load_schema(name)) return 1;
        if (print) print_schema(stdout);
        else printf("%s: the schema is valid (%d types)\n", name, S.types.n - S.user_types);
        return 0;
    }

    if (!schema_path) {
        const char *guess = query_file && strcmp(query_file, "-") ? fmt("%sschema.graphql", dir_of(query_file))
                                                                  : "schema.graphql";
        if (exists(guess)) schema_path = guess;
        else {
            fprintf(stderr, "graphql: no schema: give one with -s FILE, or put %s here\n", guess);
            return 2;
        }
    }
    if (!load_schema(schema_path)) return 1;
    if (print) {
        print_schema(stdout);
        if (!query_text) return 0;
    }
    if (check_only && !query_text) {
        printf("%s: the schema is valid (%d types)\n", schema_path, S.types.n - S.user_types);
        return 0;
    }

    if (!data_path) {
        const char *guess = fmt("%sdata.json", dir_of(schema_path));
        if (exists(guess)) data_path = guess;
    }
    X.root = jnew(J_OBJECT);
    if (data_path) {
        char *text = read_file(data_path);
        if (!text) {
            fprintf(stderr, "graphql: %s: %s\n", data_path, strerror(errno));
            return 2;
        }
        Json *j = json_parse(text);
        if (!j) {
            fprintf(stderr, "graphql: %s:%s\n", data_path, json_err);
            return 2;
        }
        if (j->kind != J_OBJECT) {
            fprintf(stderr, "graphql: %s: the data must be a JSON object\n", data_path);
            return 2;
        }
        X.root = j;
    }
    Json *vars = NULL;
    if (vars_text) {
        const char *t = vars_text;
        if (t[0] == '@') {
            t = read_file(t + 1);
            if (!t) {
                fprintf(stderr, "graphql: %s: %s\n", vars_text + 1, strerror(errno));
                return 2;
            }
        }
        vars = json_parse(t);
        if (!vars || vars->kind != J_OBJECT) {
            fprintf(stderr, "graphql: variables: %s\n", vars ? "must be a JSON object" : json_err);
            return 2;
        }
    }
    if (!query_text) {
        if (isatty(0)) return interactive(op_name, vars, check_only, indent);
        query_text = read_file("-");
    }
    return run_query(query_text, op_name, vars, check_only, indent) ? 0 : 1;
}
