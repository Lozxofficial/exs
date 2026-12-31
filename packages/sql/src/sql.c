// sql: a small SQL database for exs.
//
//   sql [options] [FILE] [STATEMENT...]
//
// FILE holds the database: it is read when sql starts and written again after
// every statement that changes something (or at COMMIT). Without a FILE, or
// with :memory:, the database lives in memory only. Statements given as
// arguments run and sql exits; otherwise sql reads statements from standard
// input, with a prompt when that is a terminal.
//
// Every statement is compiled before it runs. The parser builds a syntax
// tree; the compiler turns each expression into bytecode for a small stack
// machine and the statement into a plan (sources to scan and join, a filter,
// grouping, sorting); the executor runs the plan. EXPLAIN shows the plan and
// its bytecode instead of running it.
//
// The SQL is a practical subset of SQLite's: CREATE/DROP TABLE and INDEX,
// ALTER TABLE, INSERT (OR REPLACE/IGNORE, ... SELECT), UPDATE, DELETE,
// SELECT with joins, subqueries, GROUP BY/HAVING, aggregates, compound
// queries, ORDER BY and LIMIT, transactions, and dynamically typed values
// (NULL, INTEGER, REAL, TEXT) with column affinity.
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

#define VERSION "1.0"

// --- errors and memory ------------------------------------------------------------------------

static jmp_buf *on_error;
static char errmsg[512];

static _Noreturn void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(errmsg, sizeof(errmsg), fmt, ap);
    va_end(ap);
    longjmp(*on_error, 1);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) fail("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) fail("out of memory");
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    return memcpy(xmalloc(n), s, n);
}

// Everything a statement needs only while it runs (tokens, syntax trees,
// compiled programs, intermediate results) comes from the arena, which is
// emptied after each statement. What outlives it (tables, rows) is malloc'd.
typedef struct Chunk {
    struct Chunk *prev;
    size_t used, cap;
    _Alignas(16) char data[];
} Chunk;

static Chunk *arena;

typedef struct {
    Chunk *c;
    size_t used;
} Mark;

static void *amalloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!arena || arena->used + n > arena->cap) {
        size_t cap = n > 60000 ? n : 60000;
        Chunk *c = malloc(sizeof(Chunk) + cap);
        if (!c) fail("out of memory");
        c->prev = arena, c->used = 0, c->cap = cap;
        arena = c;
    }
    void *p = arena->data + arena->used;
    arena->used += n;
    return p;
}

static void *azalloc(size_t n) { return memset(amalloc(n), 0, n); }

static Mark amark(void) { return (Mark){arena, arena ? arena->used : 0}; }

static void arelease(Mark m) {
    while (arena != m.c) {
        Chunk *prev = arena->prev;
        free(arena);
        arena = prev;
    }
    if (arena) arena->used = m.used;
}

static char *astrndup(const char *s, size_t n) {
    char *p = amalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static char *astrdup(const char *s) { return astrndup(s, strlen(s)); }

static char *aprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *p = amalloc(n + 1);
    va_start(ap, fmt);
    vsnprintf(p, n + 1, fmt, ap);
    va_end(ap);
    return p;
}

// grow an arena array by doubling
#define APUSH(arr, n, cap, item)                                                                     \
    do {                                                                                             \
        if ((n) == (cap)) {                                                                          \
            int ncap_ = (cap) ? (cap) * 2 : 8;                                                       \
            void *na_ = amalloc(ncap_ * sizeof(*(arr)));                                             \
            if (n) memcpy(na_, (arr), (n) * sizeof(*(arr)));                                         \
            (arr) = na_;                                                                             \
            (cap) = ncap_;                                                                           \
        }                                                                                            \
        (arr)[(n)++] = (item);                                                                       \
    } while (0)

// grow a heap array by doubling
#define HPUSH(arr, n, cap, item)                                                                     \
    do {                                                                                             \
        if ((n) == (cap)) {                                                                          \
            (cap) = (cap) ? (cap) * 2 : 8;                                                           \
            (arr) = xrealloc((arr), (cap) * sizeof(*(arr)));                                         \
        }                                                                                            \
        (arr)[(n)++] = (item);                                                                       \
    } while (0)

// a growing text buffer in the heap
typedef struct {
    char *s;
    size_t n, cap;
} Buf;

static void buf_add(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void buf_puts(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static void buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < (int)sizeof(tmp)) {
        buf_add(b, tmp, n);
        return;
    }
    char *big = xmalloc(n + 1);
    va_start(ap, fmt);
    vsnprintf(big, n + 1, fmt, ap);
    va_end(ap);
    buf_add(b, big, n);
    free(big);
}

// --- values -----------------------------------------------------------------------------------

enum { V_NULL, V_INT, V_REAL, V_TEXT };

typedef struct {
    uint8_t t;
    uint8_t mark; // rows only: used while finding rows that a statement removed
    union {
        int64_t i;
        double r;
        const char *s;
    };
} Value;

static const char *type_names[] = {"null", "integer", "real", "text"};

static Value vnull(void) { return (Value){.t = V_NULL}; }
static Value vint(int64_t i) { return (Value){.t = V_INT, .i = i}; }
static Value vreal(double r) { return (Value){.t = V_REAL, .r = r}; }
static Value vtext(const char *s) { return (Value){.t = V_TEXT, .s = s}; }
static Value vbool(bool b) { return vint(b); }

// Parses a number at the start of s. With whole, the text must be only the
// number (and spaces); otherwise any prefix counts and a non-number is 0.
static bool parse_num(const char *s, Value *out, bool whole) {
    while (isspace((unsigned char)*s)) s++;
    const char *p = s;
    if (*p == '+' || *p == '-') p++;
    if (!isdigit((unsigned char)*p) && !(*p == '.' && isdigit((unsigned char)p[1]))) {
        *out = vint(0);
        return false;
    }
    char *e;
    errno = 0;
    long long i = strtoll(s, &e, 10);
    if (*e == '.' || *e == 'e' || *e == 'E' || errno == ERANGE) {
        double d = strtod(s, &e);
        *out = vreal(d);
    } else
        *out = vint(i);
    if (whole) {
        while (isspace((unsigned char)*e)) e++;
        return *e == 0;
    }
    return true;
}

static void fmt_real(char *buf, size_t n, double r) {
    if (isnan(r)) {
        snprintf(buf, n, "NaN");
        return;
    }
    if (isinf(r)) {
        snprintf(buf, n, r < 0 ? "-Inf" : "Inf");
        return;
    }
    snprintf(buf, n, "%.15g", r);
    if (!strpbrk(buf, ".eE")) strncat(buf, ".0", n - strlen(buf) - 1);
}

static const char *to_text(Value v) {
    char buf[64];
    switch (v.t) {
    case V_TEXT: return v.s;
    case V_INT: snprintf(buf, sizeof(buf), "%lld", (long long)v.i); return astrdup(buf);
    case V_REAL: fmt_real(buf, sizeof(buf), v.r); return astrdup(buf);
    default: return "";
    }
}

static Value to_num(Value v) {
    if (v.t == V_TEXT) {
        Value n;
        parse_num(v.s, &n, false);
        return n;
    }
    return v;
}

static double to_real(Value v) {
    v = to_num(v);
    return v.t == V_INT ? (double)v.i : v.t == V_REAL ? v.r : 0;
}

static int64_t real_to_int(double r) {
    if (isnan(r)) return 0;
    if (r >= 9.2233720368547758e18) return INT64_MAX;
    if (r <= -9.2233720368547758e18) return INT64_MIN;
    return (int64_t)r;
}

static int64_t to_int(Value v) {
    v = to_num(v);
    return v.t == V_INT ? v.i : v.t == V_REAL ? real_to_int(v.r) : 0;
}

// 1 true, 0 false, -1 NULL
static int truth(Value v) {
    if (v.t == V_NULL) return -1;
    if (v.t == V_INT) return v.i != 0;
    return to_real(v) != 0;
}

// The order values sort in: NULL, then numbers, then text.
static int vcmp(Value a, Value b) {
    int ra = a.t == V_NULL ? 0 : a.t == V_TEXT ? 2 : 1, rb = b.t == V_NULL ? 0 : b.t == V_TEXT ? 2 : 1;
    if (ra != rb) return ra < rb ? -1 : 1;
    if (ra == 0) return 0;
    if (ra == 2) {
        int c = strcmp(a.s, b.s);
        return c < 0 ? -1 : c > 0;
    }
    if (a.t == V_INT && b.t == V_INT) return a.i < b.i ? -1 : a.i > b.i;
    double x = a.t == V_INT ? (double)a.i : a.r, y = b.t == V_INT ? (double)b.i : b.r;
    return x < y ? -1 : x > y;
}

// Comparison for = < > and friends: text that is a whole number compares as
// that number with a number, so id = '3' finds the row with id 3.
static int vcmp_loose(Value a, Value b) {
    Value n;
    if (a.t == V_TEXT && (b.t == V_INT || b.t == V_REAL) && parse_num(a.s, &n, true)) a = n;
    if (b.t == V_TEXT && (a.t == V_INT || a.t == V_REAL) && parse_num(b.s, &n, true)) b = n;
    return vcmp(a, b);
}

static uint64_t mix(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    return x ^ (x >> 33);
}

static uint64_t vhash(Value v) {
    switch (v.t) {
    case V_INT: return mix((uint64_t)v.i);
    case V_REAL:
        if (v.r >= -9.2e18 && v.r <= 9.2e18 && v.r == (double)(int64_t)v.r) return mix((uint64_t)(int64_t)v.r);
        {
            uint64_t bits;
            memcpy(&bits, &v.r, 8);
            return mix(bits);
        }
    case V_TEXT: {
        uint64_t h = 1469598103934665603ULL;
        for (const unsigned char *p = (const unsigned char *)v.s; *p; p++) h = (h ^ *p) * 1099511628211ULL;
        return h;
    }
    default: return 0x9e3779b97f4a7c15ULL;
    }
}

// --- sets of value tuples (DISTINCT, GROUP BY, UNION) ----------------------------------------

typedef struct {
    int width;
    Value **items;
    int n, cap;
    int *slots; // item index + 1, or 0
    int nslots;
} VSet;

static uint64_t thash(const Value *t, int w) {
    uint64_t h = 7;
    for (int i = 0; i < w; i++) h = mix(h ^ vhash(t[i])) + i;
    return h;
}

static bool teq(const Value *a, const Value *b, int w) {
    for (int i = 0; i < w; i++)
        if (vcmp(a[i], b[i])) return false;
    return true;
}

// Finds the tuple t, adding it if it is new. Returns its index.
static int vset_add(VSet *s, Value *t, bool *added) {
    if ((s->n + 1) * 2 > s->nslots) {
        int ns = s->nslots ? s->nslots * 2 : 64;
        int *slots = azalloc(ns * sizeof(int));
        for (int i = 0; i < s->n; i++) {
            uint64_t h = thash(s->items[i], s->width) & (ns - 1);
            while (slots[h]) h = (h + 1) & (ns - 1);
            slots[h] = i + 1;
        }
        s->slots = slots, s->nslots = ns;
    }
    uint64_t h = thash(t, s->width) & (s->nslots - 1);
    while (s->n && s->slots[h]) {
        int i = s->slots[h] - 1;
        if (teq(s->items[i], t, s->width)) {
            if (added) *added = false;
            return i;
        }
        h = (h + 1) & (s->nslots - 1);
    }
    APUSH(s->items, s->n, s->cap, t);
    s->slots[h] = s->n;
    if (added) *added = true;
    return s->n - 1;
}

static bool vset_has(VSet *s, Value *t) {
    if (!s->nslots) return false;
    uint64_t h = thash(t, s->width) & (s->nslots - 1);
    while (s->slots[h]) {
        if (teq(s->items[s->slots[h] - 1], t, s->width)) return true;
        h = (h + 1) & (s->nslots - 1);
    }
    return false;
}

// --- tables -----------------------------------------------------------------------------------

enum { AFF_NONE, AFF_INT, AFF_REAL, AFF_NUM, AFF_TEXT };

typedef struct {
    char *name;
    char *type; // as declared, or NULL
    int aff;
    bool notnull, pk, unique, autoinc;
    char *dflt; // the DEFAULT expression's text, or NULL
} Column;

enum { IX_COLUMN, IX_TABLE, IX_NAMED };

typedef struct {
    char *name; // CREATE INDEX's name; NULL for constraints
    int kind;
    bool unique, pk;
    int ncols;
    int *cols;
    // hash of the table's rows by these columns, built when first needed
    int *slots, nslots;
    bool valid;
} Index;

typedef struct {
    char *name;
    int ncols;
    Column *cols;
    Value **rows;
    int nrows, cap;
    Index *idx;
    int nidx;
    char **checks; // CHECK constraints' text
    int nchecks;
    int rowid_col; // the INTEGER PRIMARY KEY column, or -1
    int64_t max_id;
    bool max_id_ok;
} Table;

static Table **tables;
static int ntables, captables;
static char *db_path;     // NULL: in memory
// what the file lacks: nothing, rows added to one table (appended to the
// file), or anything else (the file is written again)
enum { D_NONE, D_APPEND, D_FULL };
static int dirty;
static Table *app_table;
static int app_from;
static long file_size, appended; // bytes written whole, and appended since
static bool loading;      // reading the file: don't write it back

// Rows are heap arrays of values with a hidden header holding their width.
static Value *row_new(int n) {
    Value *r = xmalloc(sizeof(Value) * (n + 1));
    r[0] = vint(n);
    return r + 1;
}

static int row_width(const Value *r) { return (int)r[-1].i; }

static void row_free(Value *r) {
    int n = row_width(r);
    for (int i = 0; i < n; i++)
        if (r[i].t == V_TEXT) free((char *)r[i].s);
    free(r - 1);
}

// a heap row from values that may live in the arena or another row
static Value *row_from(const Value *v, int n) {
    Value *r = row_new(n);
    for (int i = 0; i < n; i++) {
        r[i] = v[i];
        r[i].mark = 0;
        if (v[i].t == V_TEXT) r[i].s = xstrdup(v[i].s);
    }
    return r;
}

static Table *find_table(const char *name) {
    for (int i = 0; i < ntables; i++)
        if (!strcasecmp(tables[i]->name, name)) return tables[i];
    return NULL;
}

static Table *need_table(const char *name) {
    Table *t = find_table(name);
    if (!t) fail("no such table: %s", name);
    return t;
}

static int find_col(Table *t, const char *name) {
    for (int i = 0; i < t->ncols; i++)
        if (!strcasecmp(t->cols[i].name, name)) return i;
    return -1;
}

static Index *find_index(const char *name, Table **owner) {
    for (int i = 0; i < ntables; i++)
        for (int j = 0; j < tables[i]->nidx; j++)
            if (tables[i]->idx[j].name && !strcasecmp(tables[i]->idx[j].name, name)) {
                if (owner) *owner = tables[i];
                return &tables[i]->idx[j];
            }
    return NULL;
}

static int affinity_of(const char *type) {
    if (!type || !*type) return AFF_NONE;
    char up[128];
    size_t n = 0;
    for (; type[n] && n < sizeof(up) - 1; n++) up[n] = toupper((unsigned char)type[n]);
    up[n] = 0;
    if (strstr(up, "INT")) return AFF_INT;
    if (strstr(up, "CHAR") || strstr(up, "CLOB") || strstr(up, "TEXT")) return AFF_TEXT;
    if (strstr(up, "BLOB")) return AFF_NONE;
    if (strstr(up, "REAL") || strstr(up, "FLOA") || strstr(up, "DOUB")) return AFF_REAL;
    return AFF_NUM;
}

static Value apply_affinity(Value v, int aff) {
    Value n;
    switch (aff) {
    case AFF_INT:
    case AFF_NUM:
        if (v.t == V_TEXT && parse_num(v.s, &n, true)) v = n;
        if (v.t == V_REAL && v.r == (double)(int64_t)v.r && fabs(v.r) < 9e18) v = vint((int64_t)v.r);
        return v;
    case AFF_REAL:
        if (v.t == V_TEXT && parse_num(v.s, &n, true)) v = n;
        if (v.t == V_INT) v = vreal((double)v.i);
        return v;
    case AFF_TEXT:
        if (v.t == V_INT || v.t == V_REAL) v = vtext(to_text(v));
        return v;
    default: return v;
    }
}

static void table_free(Table *t, bool rows) {
    if (rows)
        for (int i = 0; i < t->nrows; i++) row_free(t->rows[i]);
    free(t->rows);
    for (int i = 0; i < t->ncols; i++) {
        free(t->cols[i].name);
        free(t->cols[i].type);
        free(t->cols[i].dflt);
    }
    free(t->cols);
    for (int i = 0; i < t->nidx; i++) {
        free(t->idx[i].name);
        free(t->idx[i].cols);
        free(t->idx[i].slots);
    }
    free(t->idx);
    for (int i = 0; i < t->nchecks; i++) free(t->checks[i]);
    free(t->checks);
    free(t->name);
    free(t);
}

static char *dupnull(const char *s) { return s ? xstrdup(s) : NULL; }

// a copy of the table that shares its rows (they never change once made)
static Table *table_clone(Table *t) {
    Table *c = xmalloc(sizeof(Table));
    *c = *t;
    c->name = xstrdup(t->name);
    c->cols = xmalloc(sizeof(Column) * (t->ncols ? t->ncols : 1));
    for (int i = 0; i < t->ncols; i++) {
        c->cols[i] = t->cols[i];
        c->cols[i].name = xstrdup(t->cols[i].name);
        c->cols[i].type = dupnull(t->cols[i].type);
        c->cols[i].dflt = dupnull(t->cols[i].dflt);
    }
    c->cap = t->nrows;
    c->rows = xmalloc(sizeof(Value *) * (t->nrows ? t->nrows : 1));
    memcpy(c->rows, t->rows, sizeof(Value *) * t->nrows);
    c->idx = xmalloc(sizeof(Index) * (t->nidx ? t->nidx : 1));
    for (int i = 0; i < t->nidx; i++) {
        c->idx[i] = t->idx[i];
        c->idx[i].name = dupnull(t->idx[i].name);
        c->idx[i].cols = xmalloc(sizeof(int) * t->idx[i].ncols);
        memcpy(c->idx[i].cols, t->idx[i].cols, sizeof(int) * t->idx[i].ncols);
        c->idx[i].slots = NULL, c->idx[i].nslots = 0, c->idx[i].valid = false;
    }
    c->checks = xmalloc(sizeof(char *) * (t->nchecks ? t->nchecks : 1));
    for (int i = 0; i < t->nchecks; i++) c->checks[i] = xstrdup(t->checks[i]);
    return c;
}

static void invalidate(Table *t) {
    for (int i = 0; i < t->nidx; i++) t->idx[i].valid = false;
    t->max_id_ok = false;
}

static void table_add_row(Table *t, Value *r) { HPUSH(t->rows, t->nrows, t->cap, r); }

static bool key_has_null(Index *ix, Value *r) {
    for (int i = 0; i < ix->ncols; i++)
        if (r[ix->cols[i]].t == V_NULL) return true;
    return false;
}

static uint64_t key_hash(Index *ix, Value *r) {
    uint64_t h = 7;
    for (int i = 0; i < ix->ncols; i++) h = mix(h ^ vhash(r[ix->cols[i]])) + i;
    return h;
}

static bool key_eq(Index *ix, Value *a, Value *b) {
    for (int i = 0; i < ix->ncols; i++)
        if (vcmp(a[ix->cols[i]], b[ix->cols[i]])) return false;
    return true;
}

static _Noreturn void unique_failed(Table *t, Index *ix) {
    char cols[256] = "";
    for (int i = 0; i < ix->ncols; i++) {
        size_t n = strlen(cols);
        snprintf(cols + n, sizeof(cols) - n, "%s%s.%s", i ? ", " : "", t->name, t->cols[ix->cols[i]].name);
    }
    fail("UNIQUE constraint failed: %s", cols);
}

// Builds the index's hash; fails if two rows have the same key.
static void index_build(Table *t, Index *ix) {
    int ns = 64;
    while (ns < t->nrows * 2 + 16) ns *= 2;
    free(ix->slots);
    ix->slots = calloc(ns, sizeof(int));
    if (!ix->slots) fail("out of memory");
    ix->nslots = ns;
    ix->valid = true;
    if (!ix->unique) return; // a plain index only records what was asked
    for (int i = 0; i < t->nrows; i++) {
        Value *r = t->rows[i];
        if (key_has_null(ix, r)) continue;
        uint64_t h = key_hash(ix, r) & (ns - 1);
        while (ix->slots[h]) {
            if (key_eq(ix, t->rows[ix->slots[h] - 1], r)) {
                ix->valid = false;
                unique_failed(t, ix);
            }
            h = (h + 1) & (ns - 1);
        }
        ix->slots[h] = i + 1;
    }
}

// the row that has r's key, or -1
static int index_find(Table *t, Index *ix, Value *r) {
    if (!ix->valid) index_build(t, ix);
    if (key_has_null(ix, r)) return -1;
    uint64_t h = key_hash(ix, r) & (ix->nslots - 1);
    while (ix->slots[h]) {
        int i = ix->slots[h] - 1;
        if (key_eq(ix, t->rows[i], r)) return i;
        h = (h + 1) & (ix->nslots - 1);
    }
    return -1;
}

// records the table's last row in the index
static void index_note(Table *t, Index *ix) {
    if (!ix->valid) return;
    if (t->nrows * 2 >= ix->nslots) {
        ix->valid = false; // rebuilt bigger when next needed
        return;
    }
    Value *r = t->rows[t->nrows - 1];
    if (key_has_null(ix, r)) return;
    uint64_t h = key_hash(ix, r) & (ix->nslots - 1);
    while (ix->slots[h]) h = (h + 1) & (ix->nslots - 1);
    ix->slots[h] = t->nrows;
}

static void check_unique_all(Table *t) {
    for (int i = 0; i < t->nidx; i++)
        if (t->idx[i].unique) index_build(t, &t->idx[i]);
}

// --- changes, statements and transactions ------------------------------------------------------
//
// A statement changes one table. It first copies the table's list of rows;
// new rows it makes are "born". If the statement fails, the list comes back
// and the born rows are freed. If it succeeds, the rows it dropped are freed,
// or, inside a transaction, kept until COMMIT (ROLLBACK brings them back).

static struct {
    Table *t;
    bool insert_only;
    int nbefore;
    Value **snap;
    int nsnap;
    Value **born;
    int nborn, capborn;
} chg;

static bool in_txn;
static Table **txn_tables;
static int txn_ntables;
static Value **txn_born, **txn_dead;
static int txn_nborn, txn_capborn, txn_ndead, txn_capdead;

static void begin_change(Table *t, bool insert_only) {
    chg.t = t;
    chg.insert_only = insert_only;
    chg.nbefore = t->nrows;
    chg.nborn = 0;
    chg.snap = NULL;
    chg.nsnap = t->nrows;
    if (!insert_only) {
        chg.snap = xmalloc(sizeof(Value *) * (t->nrows ? t->nrows : 1));
        memcpy(chg.snap, t->rows, sizeof(Value *) * t->nrows);
    }
}

static void born(Value *r) { HPUSH(chg.born, chg.nborn, chg.capborn, r); }

static void dead(Value *r) {
    if (in_txn)
        HPUSH(txn_dead, txn_ndead, txn_capdead, r);
    else
        row_free(r);
}

static void end_change(void) {
    Table *t = chg.t;
    if (!t) return;
    if (!chg.insert_only) { // the dropped rows: those it had or made that it no longer has
        for (int i = 0; i < t->nrows; i++) t->rows[i][-1].mark = 1;
        for (int i = 0; i < chg.nsnap; i++)
            if (!chg.snap[i][-1].mark) {
                chg.snap[i][-1].mark = 1; // only once
                dead(chg.snap[i]);
            }
        for (int i = 0; i < chg.nborn; i++)
            if (!chg.born[i][-1].mark) {
                chg.born[i][-1].mark = 1;
                if (in_txn) HPUSH(txn_born, txn_nborn, txn_capborn, chg.born[i]);
                dead(chg.born[i]);
                chg.born[i] = NULL;
            }
        for (int i = 0; i < t->nrows; i++) t->rows[i][-1].mark = 0;
        if (in_txn) // dropped rows are kept until the transaction ends: clear their marks
            for (int i = 0; i < chg.nsnap; i++) chg.snap[i][-1].mark = 0;
    }
    if (in_txn)
        for (int i = 0; i < chg.nborn; i++)
            if (chg.born[i]) HPUSH(txn_born, txn_nborn, txn_capborn, chg.born[i]);
    if (chg.insert_only && !in_txn && dirty == D_NONE) {
        dirty = D_APPEND;
        app_table = t;
        app_from = chg.nbefore;
    } else
        dirty = D_FULL;
    free(chg.snap);
    chg.snap = NULL;
    chg.t = NULL;
}

static void rollback_change(void) {
    Table *t = chg.t;
    if (!t) return;
    if (chg.insert_only)
        t->nrows = chg.nbefore;
    else {
        if (t->cap < chg.nsnap) {
            t->cap = chg.nsnap;
            t->rows = xrealloc(t->rows, sizeof(Value *) * t->cap);
        }
        memcpy(t->rows, chg.snap, sizeof(Value *) * chg.nsnap);
        t->nrows = chg.nsnap;
    }
    for (int i = 0; i < chg.nborn; i++) row_free(chg.born[i]);
    free(chg.snap);
    chg.snap = NULL;
    invalidate(t);
    chg.t = NULL;
}

// drops a whole table's rows (DROP TABLE)
static void drop_rows(Table *t) {
    for (int i = 0; i < t->nrows; i++) dead(t->rows[i]);
    t->nrows = 0;
}

static void txn_begin(void) {
    if (in_txn) fail("cannot start a transaction within a transaction");
    txn_tables = xmalloc(sizeof(Table *) * (ntables ? ntables : 1));
    for (int i = 0; i < ntables; i++) txn_tables[i] = table_clone(tables[i]);
    txn_ntables = ntables;
    in_txn = true;
}

static void save_db(void);

static void txn_end(bool commit) {
    if (!in_txn) fail("cannot %s - no transaction is active", commit ? "commit" : "rollback");
    if (commit) {
        for (int i = 0; i < txn_ntables; i++) table_free(txn_tables[i], false);
        for (int i = 0; i < txn_ndead; i++) row_free(txn_dead[i]);
    } else {
        for (int i = 0; i < ntables; i++) table_free(tables[i], false);
        free(tables);
        tables = txn_tables;
        ntables = captables = txn_ntables;
        txn_tables = NULL;
        for (int i = 0; i < txn_nborn; i++) row_free(txn_born[i]);
    }
    free(txn_tables);
    txn_tables = NULL;
    txn_nborn = txn_ndead = 0;
    in_txn = false;
    dirty = commit ? D_FULL : D_NONE;
    if (commit) save_db();
}

// --- tokens -----------------------------------------------------------------------------------

enum { TK_EOF, TK_ID, TK_STR, TK_NUM, TK_OP };

typedef struct {
    int kind;
    const char *s; // where it starts in the source
    int n;         // its length there
    char *str;     // identifier or string, decoded
    bool quoted;
} Token;

static Token *tokenize(const char *src, int *count) {
    Token *t = NULL;
    int n = 0, cap = 0;
    const char *p = src;
    for (;;) {
        while (*p) {
            if (isspace((unsigned char)*p))
                p++;
            else if (p[0] == '-' && p[1] == '-')
                while (*p && *p != '\n') p++;
            else if (p[0] == '/' && p[1] == '*') {
                p += 2;
                while (*p && !(p[0] == '*' && p[1] == '/')) p++;
                if (*p) p += 2;
            } else
                break;
        }
        Token k = {.s = p};
        unsigned char c = *p;
        if (!c) {
            k.kind = TK_EOF;
            APUSH(t, n, cap, k);
            break;
        }
        if (isalpha(c) || c == '_' || c >= 0x80) {
            while (isalnum((unsigned char)*p) || *p == '_' || *p == '$' || (unsigned char)*p >= 0x80) p++;
            k.kind = TK_ID;
            k.str = astrndup(k.s, p - k.s);
        } else if (isdigit(c) || (c == '.' && isdigit((unsigned char)p[1]))) {
            if (c == '0' && (p[1] == 'x' || p[1] == 'X') && isxdigit((unsigned char)p[2])) {
                p += 2;
                while (isxdigit((unsigned char)*p)) p++;
            } else {
                while (isdigit((unsigned char)*p)) p++;
                if (*p == '.') {
                    p++;
                    while (isdigit((unsigned char)*p)) p++;
                }
                if (*p == 'e' || *p == 'E') {
                    const char *q = p + 1;
                    if (*q == '+' || *q == '-') q++;
                    if (isdigit((unsigned char)*q)) {
                        p = q;
                        while (isdigit((unsigned char)*p)) p++;
                    }
                }
            }
            if (isalpha((unsigned char)*p) || *p == '_') {
                while (isalnum((unsigned char)*p) || *p == '_') p++;
                fail("unrecognized token: \"%.*s\"", (int)(p - k.s), k.s);
            }
            k.kind = TK_NUM;
        } else if (c == '\'' || c == '"' || c == '`' || c == '[') {
            char close = c == '[' ? ']' : c;
            Buf b = {0};
            p++;
            for (;;) {
                if (!*p) {
                    free(b.s);
                    fail("unrecognized token: \"%.20s\"", k.s);
                }
                if (*p == close) {
                    if (close != ']' && p[1] == close) {
                        buf_add(&b, p, 1);
                        p += 2;
                        continue;
                    }
                    p++;
                    break;
                }
                buf_add(&b, p++, 1);
            }
            k.str = astrdup(b.s ? b.s : "");
            free(b.s);
            k.kind = c == '\'' ? TK_STR : TK_ID;
            k.quoted = c != '\'';
        } else {
            static const char *two[] = {"||", "==", "!=", "<>", "<=", ">=", "<<", ">>"};
            k.kind = TK_OP;
            p++;
            for (size_t i = 0; i < sizeof(two) / sizeof(*two); i++)
                if (c == two[i][0] && *p == two[i][1]) {
                    p++;
                    break;
                }
            if (p - k.s == 1 && !strchr("(),;.+-*/%=<>~&|", c)) fail("unrecognized token: \"%c\"", c);
        }
        k.n = p - k.s;
        APUSH(t, n, cap, k);
    }
    *count = n;
    return t;
}

// --- syntax trees -----------------------------------------------------------------------------

enum {
    E_LIT, E_COL, E_UNARY, E_BINARY, E_ISNULL, E_NOTNULL, E_BETWEEN, E_IN_LIST, E_IN_SELECT, E_EXISTS,
    E_SUBQ, E_CASE, E_CAST, E_FUNC, E_LIKE,
};

enum {
    B_ADD, B_SUB, B_MUL, B_DIV, B_MOD, B_CONCAT, B_EQ, B_NE, B_LT, B_LE, B_GT, B_GE, B_IS, B_ISNOT, B_AND,
    B_OR, B_BITAND, B_BITOR, B_SHL, B_SHR,
};

static const char *binop_names[] = {"add", "sub", "mul", "div", "mod", "concat", "eq", "ne", "lt", "le",
                                    "gt", "ge", "is", "isnot", "and", "or", "bitand", "bitor", "shl", "shr"};

enum { U_NEG, U_NOT, U_BITNOT };

typedef struct Select Select;
typedef struct Expr Expr;

struct Expr {
    int kind, op;
    Value v;
    const char *table, *name;
    Expr *a, *b, *c;
    Expr **list;
    int n;
    bool star, distinct, not, glob;
    Select *sel;
};

typedef struct {
    Expr *e;
    const char *alias;
    const char *text; // as written, for the column's name
    bool star, busy;
    const char *star_table;
} ResultCol;

enum { J_FIRST, J_INNER, J_LEFT };

typedef struct {
    const char *table, *alias;
    Select *sub;
    int join;
    Expr *on;
    const char **using;
    int nusing;
} FromItem;

enum { C_FIRST, C_UNION, C_UNION_ALL, C_INTERSECT, C_EXCEPT };
static const char *compound_names[] = {"", "UNION", "UNION ALL", "INTERSECT", "EXCEPT"};

typedef struct {
    int op;
    bool distinct;
    ResultCol *cols;
    int ncols;
    FromItem *from;
    int nfrom;
    Expr *where, *having;
    Expr **group;
    int ngroup;
    Expr ***values; // VALUES (...), (...)
    int nvalues, width;
} Core;

typedef struct {
    Expr *e;
    bool desc;
} OrderItem;

struct Select {
    Core **cores;
    int ncores;
    OrderItem *order;
    int norder;
    Expr *limit, *offset;
};

// --- parser -----------------------------------------------------------------------------------

static struct {
    Token *t;
    int i, n;
} P;

#define TOK (P.t[P.i])

static const char *reserved[] = {
    "SELECT", "FROM", "WHERE", "GROUP", "ORDER", "HAVING", "LIMIT", "OFFSET", "UNION", "INTERSECT",
    "EXCEPT", "JOIN", "LEFT", "INNER", "CROSS", "NATURAL", "OUTER", "ON", "USING", "AS", "AND", "OR",
    "NOT", "IN", "IS", "NULL", "LIKE", "GLOB", "BETWEEN", "CASE", "WHEN", "THEN", "ELSE", "END", "INTO",
    "VALUES", "SET", "DISTINCT", "ALL", "EXISTS", "COLLATE", "ESCAPE", "ISNULL", "NOTNULL", "CREATE",
    "DROP", "INSERT", "UPDATE", "DELETE", "TABLE", "PRIMARY", "UNIQUE", "CHECK", "DEFAULT", "REFERENCES",
    "CONSTRAINT", "FOREIGN", "BY", "ASC", "DESC", NULL,
};

static bool is_reserved(const char *s) {
    for (int i = 0; reserved[i]; i++)
        if (!strcasecmp(s, reserved[i])) return true;
    return false;
}

static bool at_kw(const char *kw) { return TOK.kind == TK_ID && !TOK.quoted && !strcasecmp(TOK.str, kw); }

static bool at_kw_ahead(int ahead, const char *kw) {
    if (P.i + ahead >= P.n) return false;
    Token *k = &P.t[P.i + ahead];
    return k->kind == TK_ID && !k->quoted && !strcasecmp(k->str, kw);
}

static bool accept_kw(const char *kw) {
    if (!at_kw(kw)) return false;
    P.i++;
    return true;
}

static _Noreturn void syntax_error(void) {
    if (TOK.kind == TK_EOF) fail("incomplete input");
    fail("near \"%.*s\": syntax error", TOK.n, TOK.s);
}

static void expect_kw(const char *kw) {
    if (!accept_kw(kw)) syntax_error();
}

static bool at_op_ahead(int ahead, const char *op) {
    if (P.i + ahead >= P.n) return false;
    Token *k = &P.t[P.i + ahead];
    return k->kind == TK_OP && k->n == (int)strlen(op) && !memcmp(k->s, op, k->n);
}

static bool at_op(const char *op) { return at_op_ahead(0, op); }

static bool accept_op(const char *op) {
    if (!at_op(op)) return false;
    P.i++;
    return true;
}

static void expect_op(const char *op) {
    if (!accept_op(op)) syntax_error();
}

static bool at_ident(void) { return TOK.kind == TK_ID && (TOK.quoted || !is_reserved(TOK.str)); }

static const char *ident(void) {
    if (!at_ident()) syntax_error();
    return P.t[P.i++].str;
}

// the source text from token a up to (not including) token b
static const char *text_between(int a, int b) {
    if (b <= a) return "";
    const char *s = P.t[a].s, *e = P.t[b - 1].s + P.t[b - 1].n;
    return astrndup(s, e - s);
}

static Expr *new_expr(int kind) {
    Expr *e = azalloc(sizeof(Expr));
    e->kind = kind;
    return e;
}

static Expr *bin(int op, Expr *a, Expr *b) {
    Expr *e = new_expr(E_BINARY);
    e->op = op, e->a = a, e->b = b;
    return e;
}

static Expr *expr(void);
static Select *parse_select(void);

static bool at_select(void) { return at_kw("SELECT") || at_kw("VALUES"); }

static Value number_value(Token *k) {
    char *s = astrndup(k->s, k->n);
    Value v;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        v = vint((int64_t)strtoull(s + 2, NULL, 16));
    else
        parse_num(s, &v, false);
    return v;
}

static const char *type_name(void) {
    int start = P.i;
    while (TOK.kind == TK_ID && !TOK.quoted &&
           !(at_kw("CONSTRAINT") || at_kw("PRIMARY") || at_kw("NOT") || at_kw("NULL") || at_kw("UNIQUE") ||
             at_kw("DEFAULT") || at_kw("CHECK") || at_kw("REFERENCES") || at_kw("COLLATE") || at_kw("AS")))
        P.i++;
    if (P.i > start && accept_op("(")) {
        accept_op("+"), accept_op("-");
        if (TOK.kind != TK_NUM) syntax_error();
        P.i++;
        if (accept_op(",")) {
            accept_op("+"), accept_op("-");
            if (TOK.kind != TK_NUM) syntax_error();
            P.i++;
        }
        expect_op(")");
    }
    return P.i > start ? text_between(start, P.i) : NULL;
}

static Expr *primary(void) {
    Token *k = &TOK;
    Expr *e;
    if (k->kind == TK_NUM) {
        P.i++;
        e = new_expr(E_LIT);
        e->v = number_value(k);
        return e;
    }
    if (k->kind == TK_STR) {
        P.i++;
        e = new_expr(E_LIT);
        e->v = vtext(k->str);
        return e;
    }
    if (accept_op("(")) {
        if (at_select()) {
            e = new_expr(E_SUBQ);
            e->sel = parse_select();
        } else
            e = expr();
        expect_op(")");
        return e;
    }
    if (accept_kw("NULL")) return new_expr(E_LIT);
    if (accept_kw("EXISTS")) {
        e = new_expr(E_EXISTS);
        expect_op("(");
        e->sel = parse_select();
        expect_op(")");
        return e;
    }
    if (accept_kw("CASE")) {
        e = new_expr(E_CASE);
        int cap = 0;
        if (!at_kw("WHEN")) e->a = expr();
        while (accept_kw("WHEN")) {
            APUSH(e->list, e->n, cap, expr());
            expect_kw("THEN");
            APUSH(e->list, e->n, cap, expr());
        }
        if (!e->n) syntax_error();
        if (accept_kw("ELSE")) e->c = expr();
        expect_kw("END");
        return e;
    }
    if (at_kw("CAST") && at_op_ahead(1, "(")) {
        P.i += 2;
        e = new_expr(E_CAST);
        e->a = expr();
        expect_kw("AS");
        const char *t = type_name();
        if (!t) syntax_error();
        e->op = affinity_of(t);
        expect_op(")");
        return e;
    }
    if (at_kw("CURRENT_TIMESTAMP") || at_kw("CURRENT_DATE") || at_kw("CURRENT_TIME")) {
        e = new_expr(E_FUNC);
        e->name = !strcasecmp(TOK.str, "CURRENT_DATE") ? "date" : !strcasecmp(TOK.str, "CURRENT_TIME") ? "time" : "datetime";
        P.i++;
        return e;
    }
    if ((at_kw("TRUE") || at_kw("FALSE")) && !at_op_ahead(1, "(") && !at_op_ahead(1, ".")) {
        e = new_expr(E_LIT);
        e->v = vint(at_kw("TRUE"));
        P.i++;
        return e;
    }
    if (TOK.kind == TK_ID && !TOK.quoted && at_op_ahead(1, "(")) { // a function call
        e = new_expr(E_FUNC);
        e->name = TOK.str;
        P.i += 2;
        int cap = 0;
        if (accept_op("*"))
            e->star = true;
        else if (!at_op(")")) {
            if (accept_kw("DISTINCT")) e->distinct = true;
            do APUSH(e->list, e->n, cap, expr());
            while (accept_op(","));
        }
        expect_op(")");
        return e;
    }
    if (at_ident()) {
        e = new_expr(E_COL);
        e->name = ident();
        if (at_op(".") && !at_op_ahead(1, "*")) {
            P.i++;
            e->table = e->name;
            e->name = ident();
        }
        return e;
    }
    syntax_error();
}

static Expr *unary(void) {
    if (accept_op("-")) {
        Expr *a = unary();
        if (a->kind == E_LIT && a->v.t == V_INT && a->v.i != INT64_MIN) {
            a->v.i = -a->v.i;
            return a;
        }
        if (a->kind == E_LIT && a->v.t == V_REAL) {
            a->v.r = -a->v.r;
            return a;
        }
        Expr *e = new_expr(E_UNARY);
        e->op = U_NEG, e->a = a;
        return e;
    }
    if (accept_op("+")) return unary();
    if (accept_op("~")) {
        Expr *e = new_expr(E_UNARY);
        e->op = U_BITNOT, e->a = unary();
        return e;
    }
    Expr *e = primary();
    while (accept_kw("COLLATE")) ident(); // collations are ignored: text compares by bytes
    return e;
}

static Expr *concat_expr(void) {
    Expr *e = unary();
    while (accept_op("||")) e = bin(B_CONCAT, e, unary());
    return e;
}

static Expr *mul_expr(void) {
    Expr *e = concat_expr();
    for (;;) {
        if (accept_op("*")) e = bin(B_MUL, e, concat_expr());
        else if (accept_op("/")) e = bin(B_DIV, e, concat_expr());
        else if (accept_op("%")) e = bin(B_MOD, e, concat_expr());
        else return e;
    }
}

static Expr *add_expr(void) {
    Expr *e = mul_expr();
    for (;;) {
        if (accept_op("+")) e = bin(B_ADD, e, mul_expr());
        else if (accept_op("-")) e = bin(B_SUB, e, mul_expr());
        else return e;
    }
}

static Expr *bit_expr(void) {
    Expr *e = add_expr();
    for (;;) {
        if (accept_op("&")) e = bin(B_BITAND, e, add_expr());
        else if (accept_op("|")) e = bin(B_BITOR, e, add_expr());
        else if (accept_op("<<")) e = bin(B_SHL, e, add_expr());
        else if (accept_op(">>")) e = bin(B_SHR, e, add_expr());
        else return e;
    }
}

static Expr *rel_expr(void) {
    Expr *e = bit_expr();
    for (;;) {
        if (accept_op("<")) e = bin(B_LT, e, bit_expr());
        else if (accept_op("<=")) e = bin(B_LE, e, bit_expr());
        else if (accept_op(">")) e = bin(B_GT, e, bit_expr());
        else if (accept_op(">=")) e = bin(B_GE, e, bit_expr());
        else return e;
    }
}

static Expr *cmp_expr(void) {
    Expr *e = rel_expr();
    for (;;) {
        if (accept_op("=") || accept_op("==")) {
            e = bin(B_EQ, e, rel_expr());
            continue;
        }
        if (accept_op("!=") || accept_op("<>")) {
            e = bin(B_NE, e, rel_expr());
            continue;
        }
        if (accept_kw("IS")) {
            bool n = accept_kw("NOT");
            if (accept_kw("DISTINCT")) {
                expect_kw("FROM");
                n = !n;
            }
            e = bin(n ? B_ISNOT : B_IS, e, rel_expr());
            continue;
        }
        if (accept_kw("ISNULL")) {
            Expr *x = new_expr(E_ISNULL);
            x->a = e, e = x;
            continue;
        }
        if (accept_kw("NOTNULL")) {
            Expr *x = new_expr(E_NOTNULL);
            x->a = e, e = x;
            continue;
        }
        int save = P.i;
        bool neg = accept_kw("NOT");
        if (neg && accept_kw("NULL")) {
            Expr *x = new_expr(E_NOTNULL);
            x->a = e, e = x;
            continue;
        }
        if (accept_kw("IN")) {
            Expr *x;
            if (accept_op("(")) {
                if (at_select()) {
                    x = new_expr(E_IN_SELECT);
                    x->sel = parse_select();
                } else {
                    x = new_expr(E_IN_LIST);
                    int cap = 0;
                    if (!at_op(")")) do APUSH(x->list, x->n, cap, expr());
                        while (accept_op(","));
                }
                expect_op(")");
            } else { // IN table
                x = new_expr(E_IN_SELECT);
                Select *s = azalloc(sizeof(Select));
                Core *c = azalloc(sizeof(Core));
                c->cols = azalloc(sizeof(ResultCol));
                c->ncols = 1;
                c->cols[0].star = true;
                c->from = azalloc(sizeof(FromItem));
                c->nfrom = 1;
                c->from[0].table = ident();
                s->cores = azalloc(sizeof(Core *));
                s->cores[0] = c;
                s->ncores = 1;
                x->sel = s;
            }
            x->a = e, x->not = neg, e = x;
            continue;
        }
        if (at_kw("LIKE") || at_kw("GLOB")) {
            Expr *x = new_expr(E_LIKE);
            x->glob = at_kw("GLOB");
            P.i++;
            x->a = e, x->b = rel_expr(), x->not = neg;
            if (accept_kw("ESCAPE")) x->c = rel_expr();
            e = x;
            continue;
        }
        if (accept_kw("BETWEEN")) {
            Expr *x = new_expr(E_BETWEEN);
            x->a = e, x->b = rel_expr();
            expect_kw("AND");
            x->c = rel_expr();
            x->not = neg, e = x;
            continue;
        }
        P.i = save;
        return e;
    }
}

static Expr *not_expr(void) {
    if (accept_kw("NOT")) {
        Expr *e = new_expr(E_UNARY);
        e->op = U_NOT, e->a = not_expr();
        return e;
    }
    return cmp_expr();
}

static Expr *and_expr(void) {
    Expr *e = not_expr();
    while (accept_kw("AND")) e = bin(B_AND, e, not_expr());
    return e;
}

static Expr *expr(void) {
    Expr *e = and_expr();
    while (accept_kw("OR")) e = bin(B_OR, e, and_expr());
    return e;
}

static const char *alias(void) {
    if (accept_kw("AS")) {
        if (TOK.kind == TK_STR) return P.t[P.i++].str;
        return ident();
    }
    if (at_ident() || TOK.kind == TK_STR) return P.t[P.i++].str;
    return NULL;
}

static FromItem from_item(void) {
    FromItem f = {0};
    if (accept_op("(")) {
        f.sub = parse_select();
        expect_op(")");
    } else
        f.table = ident();
    f.alias = alias();
    return f;
}

static Core *parse_core(void) {
    Core *c = azalloc(sizeof(Core));
    if (accept_kw("VALUES")) {
        int cap = 0;
        do {
            expect_op("(");
            Expr **row = NULL;
            int n = 0, rcap = 0;
            do APUSH(row, n, rcap, expr());
            while (accept_op(","));
            expect_op(")");
            if (c->nvalues && n != c->width) fail("all VALUES must have the same number of terms");
            c->width = n;
            APUSH(c->values, c->nvalues, cap, row);
        } while (accept_op(","));
        return c;
    }
    expect_kw("SELECT");
    if (accept_kw("DISTINCT")) c->distinct = true;
    else accept_kw("ALL");
    int cap = 0;
    do {
        ResultCol rc = {0};
        if (accept_op("*"))
            rc.star = true;
        else if (TOK.kind == TK_ID && at_op_ahead(1, ".") && at_op_ahead(2, "*")) {
            rc.star = true;
            rc.star_table = TOK.str;
            P.i += 3;
        } else {
            int start = P.i;
            rc.e = expr();
            rc.text = text_between(start, P.i);
            rc.alias = alias();
        }
        APUSH(c->cols, c->ncols, cap, rc);
    } while (accept_op(","));
    if (accept_kw("FROM")) {
        cap = 0;
        FromItem f = from_item();
        f.join = J_FIRST;
        APUSH(c->from, c->nfrom, cap, f);
        for (;;) {
            int join;
            if (accept_op(","))
                join = J_INNER;
            else {
                accept_kw("NATURAL");
                if (accept_kw("LEFT")) {
                    accept_kw("OUTER");
                    join = J_LEFT;
                } else {
                    if (!accept_kw("INNER")) accept_kw("CROSS");
                    join = J_INNER;
                }
                if (!accept_kw("JOIN")) {
                    if (P.t[P.i - 1].kind == TK_ID && P.i > 0 &&
                        (at_kw_ahead(-1, "LEFT") || at_kw_ahead(-1, "INNER") || at_kw_ahead(-1, "CROSS") ||
                         at_kw_ahead(-1, "OUTER") || at_kw_ahead(-1, "NATURAL")))
                        syntax_error();
                    break;
                }
            }
            f = from_item();
            f.join = join;
            if (accept_kw("ON"))
                f.on = expr();
            else if (accept_kw("USING")) {
                expect_op("(");
                int ucap = 0;
                do APUSH(f.using, f.nusing, ucap, ident());
                while (accept_op(","));
                expect_op(")");
            }
            APUSH(c->from, c->nfrom, cap, f);
        }
    }
    if (accept_kw("WHERE")) c->where = expr();
    if (accept_kw("GROUP")) {
        expect_kw("BY");
        cap = 0;
        do APUSH(c->group, c->ngroup, cap, expr());
        while (accept_op(","));
    }
    if (accept_kw("HAVING")) c->having = expr();
    return c;
}

static Select *parse_select(void) {
    Select *s = azalloc(sizeof(Select));
    int cap = 0;
    int op = C_FIRST;
    for (;;) {
        Core *c = parse_core();
        c->op = op;
        APUSH(s->cores, s->ncores, cap, c);
        if (accept_kw("UNION")) op = accept_kw("ALL") ? C_UNION_ALL : C_UNION;
        else if (accept_kw("INTERSECT")) op = C_INTERSECT;
        else if (accept_kw("EXCEPT")) op = C_EXCEPT;
        else break;
    }
    if (accept_kw("ORDER")) {
        expect_kw("BY");
        cap = 0;
        do {
            OrderItem o = {expr(), false};
            while (accept_kw("COLLATE")) ident();
            if (accept_kw("DESC")) o.desc = true;
            else accept_kw("ASC");
            APUSH(s->order, s->norder, cap, o);
        } while (accept_op(","));
    }
    if (accept_kw("LIMIT")) {
        s->limit = expr();
        if (accept_kw("OFFSET"))
            s->offset = expr();
        else if (accept_op(",")) {
            s->offset = s->limit;
            s->limit = expr();
        }
    }
    return s;
}

// --- compiled programs ------------------------------------------------------------------------

enum {
    OP_PUSH, OP_COL, OP_AGG, OP_UNARY, OP_BIN, OP_ISNULL, OP_NOTNULL, OP_BETWEEN, OP_INSTEP, OP_INEND,
    OP_INSUB, OP_EXISTS, OP_SUBQ, OP_JMP, OP_JMPF, OP_POP, OP_DUP, OP_FUNC, OP_CAST, OP_LIKE,
};

static const char *op_names[] = {"push", "column", "aggregate", "unary", "binary", "isnull", "notnull",
                                 "between", "in.step", "in.end", "in.select", "exists", "scalar.select",
                                 "jump", "jump.ifnot", "pop", "dup", "call", "cast", "like"};

typedef struct {
    uint8_t op;
    int a, b, c;
    Value v;
    void *p;
    const char *label;
} Instr;

typedef struct {
    Instr *code;
    int n, cap;
} Prog;

typedef struct Ctx {
    struct Ctx *parent;
    Value **rows; // each source's current row (NULL: the empty row of a LEFT JOIN)
    Value *agg;   // the current group's aggregates
} Ctx;

typedef Value (*FnImpl)(int argc, Value *argv);

typedef struct {
    const char *name;
    int min, max; // max -1: any number
    FnImpl fn;
} Func;

enum { A_COUNT, A_SUM, A_TOTAL, A_AVG, A_MIN, A_MAX, A_GROUP_CONCAT };
static const char *agg_names[] = {"count", "sum", "total", "avg", "min", "max", "group_concat"};

typedef struct {
    int kind;
    bool star, distinct;
    Prog *arg, *sep;
} AggDef;

typedef struct {
    int ncols, width; // visible columns; width also counts hidden sort keys
    const char **names;
    Value **rows;
    int nrows, cap;
} Result;

typedef struct CSelect CSelect;

typedef struct {
    const char *name;
    Table *t;
    CSelect *sub;
    int ncols;
    const char **cols;
    int join;
    Prog *on;
    Value **rows; // while running
    int nrows;
} Source;

typedef struct Scope Scope;

typedef struct {
    int op;
    bool distinct, agg;
    int nsrc;
    Source *src;
    Prog *where, *having;
    Prog **group;
    int ngroup;
    Prog **cols;
    int ncols;
    const char **names;
    Prog **keys;
    int nkeys, capkeys;
    AggDef *aggs;
    int naggs, capaggs;
    Prog ***values;
    int nvalues;
    Scope *scope;
} CCore;

struct CSelect {
    CCore *cores;
    int ncores;
    int ncols;
    const char **names;
    int *order; // row positions of the sort keys
    bool *desc;
    int norder;
    Prog *limit, *offset;
};

typedef struct {
    CSelect *sel;
    bool correlated;
    Result *cached;
} SubQ;

struct Scope {
    Scope *parent;
    CCore *core;
    Core *ast; // for result columns' aliases in WHERE, GROUP BY and HAVING
    SubQ *owner;
    bool aggs_ok;
};

static void emit(Prog *p, Instr in) { APUSH(p->code, p->n, p->cap, in); }

static Prog *new_prog(void) { return azalloc(sizeof(Prog)); }

static CSelect *compile_select(Select *s, Scope *parent, SubQ *owner);
static const Func *find_func(const char *name);

static int agg_kind(const char *name, int argc) {
    for (int i = 0; i < 7; i++)
        if (!strcasecmp(name, agg_names[i])) {
            if ((i == A_MIN || i == A_MAX) && argc != 1) return -1; // min(a, b) is the scalar one
            return i;
        }
    if (!strcasecmp(name, "string_agg")) return A_GROUP_CONCAT;
    return -1;
}

static bool resolve(Scope *sc, Expr *e, Instr *in) {
    int d = 0;
    for (Scope *s = sc; s; s = s->parent, d++) {
        CCore *c = s->core;
        int found = 0;
        for (int i = 0; i < c->nsrc; i++) {
            if (e->table && strcasecmp(e->table, c->src[i].name)) continue;
            for (int j = 0; j < c->src[i].ncols; j++)
                if (!strcasecmp(c->src[i].cols[j], e->name)) {
                    if (found) fail("ambiguous column name: %s", e->name);
                    found = 1;
                    in->b = i, in->c = j;
                }
        }
        if (found) {
            in->a = d;
            for (Scope *x = sc; x != s; x = x->parent)
                if (x->owner) x->owner->correlated = true;
            in->label = e->table ? aprintf("%s.%s", e->table, e->name) : e->name;
            return true;
        }
    }
    return false;
}

static void cexpr(Scope *sc, Prog *p, Expr *e);

// a column name that is a result column's alias: compile what it stands for
static bool compile_alias(Scope *sc, Prog *p, Expr *e) {
    if (e->table || !sc || !sc->ast) return false;
    for (int i = 0; i < sc->ast->ncols; i++) {
        ResultCol *rc = &sc->ast->cols[i];
        if (!rc->alias || rc->busy || strcasecmp(rc->alias, e->name)) continue;
        rc->busy = true;
        cexpr(sc, p, rc->e);
        rc->busy = false;
        return true;
    }
    return false;
}

static SubQ *compile_subq(Scope *sc, Select *s) {
    SubQ *q = azalloc(sizeof(SubQ));
    q->sel = compile_select(s, sc, q);
    return q;
}

static void cexpr(Scope *sc, Prog *p, Expr *e) {
    Instr in = {0};
    switch (e->kind) {
    case E_LIT:
        in.op = OP_PUSH, in.v = e->v;
        emit(p, in);
        return;
    case E_COL:
        in.op = OP_COL;
        if (!resolve(sc, e, &in)) {
            if (compile_alias(sc, p, e)) return;
            if (e->table) fail("no such column: %s.%s", e->table, e->name);
            fail("no such column: %s", e->name);
        }
        emit(p, in);
        return;
    case E_UNARY:
        cexpr(sc, p, e->a);
        in.op = OP_UNARY, in.a = e->op;
        emit(p, in);
        return;
    case E_BINARY:
        cexpr(sc, p, e->a);
        cexpr(sc, p, e->b);
        in.op = OP_BIN, in.a = e->op;
        emit(p, in);
        return;
    case E_ISNULL:
    case E_NOTNULL:
        cexpr(sc, p, e->a);
        in.op = e->kind == E_ISNULL ? OP_ISNULL : OP_NOTNULL;
        emit(p, in);
        return;
    case E_BETWEEN:
        cexpr(sc, p, e->a);
        cexpr(sc, p, e->b);
        cexpr(sc, p, e->c);
        in.op = OP_BETWEEN, in.b = e->not;
        emit(p, in);
        return;
    case E_IN_LIST:
        cexpr(sc, p, e->a);
        emit(p, (Instr){.op = OP_PUSH, .v = vint(0)});
        for (int i = 0; i < e->n; i++) {
            cexpr(sc, p, e->list[i]);
            emit(p, (Instr){.op = OP_INSTEP});
        }
        in.op = OP_INEND, in.b = e->not;
        emit(p, in);
        return;
    case E_IN_SELECT:
    case E_EXISTS:
    case E_SUBQ: {
        SubQ *q = compile_subq(sc, e->sel);
        if (e->kind != E_EXISTS && q->sel->ncols != 1)
            fail("sub-select returns %d columns - expected 1", q->sel->ncols);
        if (e->kind == E_IN_SELECT) cexpr(sc, p, e->a);
        in.op = e->kind == E_IN_SELECT ? OP_INSUB : e->kind == E_EXISTS ? OP_EXISTS : OP_SUBQ;
        in.p = q, in.b = e->not;
        emit(p, in);
        return;
    }
    case E_CASE: {
        int *ends = amalloc(sizeof(int) * (e->n / 2 + 1));
        int nends = 0;
        if (e->a) cexpr(sc, p, e->a);
        for (int i = 0; i < e->n; i += 2) {
            if (e->a) {
                emit(p, (Instr){.op = OP_DUP});
                cexpr(sc, p, e->list[i]);
                emit(p, (Instr){.op = OP_BIN, .a = B_EQ});
            } else
                cexpr(sc, p, e->list[i]);
            int jf = p->n;
            emit(p, (Instr){.op = OP_JMPF});
            if (e->a) emit(p, (Instr){.op = OP_POP});
            cexpr(sc, p, e->list[i + 1]);
            ends[nends++] = p->n;
            emit(p, (Instr){.op = OP_JMP});
            p->code[jf].a = p->n;
        }
        if (e->a) emit(p, (Instr){.op = OP_POP});
        if (e->c) cexpr(sc, p, e->c);
        else emit(p, (Instr){.op = OP_PUSH});
        for (int i = 0; i < nends; i++) p->code[ends[i]].a = p->n;
        return;
    }
    case E_CAST:
        cexpr(sc, p, e->a);
        in.op = OP_CAST, in.a = e->op;
        emit(p, in);
        return;
    case E_LIKE:
        cexpr(sc, p, e->a);
        cexpr(sc, p, e->b);
        if (e->c) cexpr(sc, p, e->c);
        else emit(p, (Instr){.op = OP_PUSH});
        in.op = OP_LIKE, in.a = e->glob, in.b = e->not;
        emit(p, in);
        return;
    case E_FUNC: {
        int k = agg_kind(e->name, e->n);
        if (k >= 0) {
            if (!sc || !sc->aggs_ok) fail("misuse of aggregate function %s()", e->name);
            if (e->star && k != A_COUNT) fail("wrong number of arguments to function %s()", e->name);
            if (!e->star && (e->n < 1 || e->n > (k == A_GROUP_CONCAT ? 2 : 1)))
                fail("wrong number of arguments to function %s()", e->name);
            AggDef d = {.kind = k, .star = e->star, .distinct = e->distinct};
            Scope inner = *sc;
            inner.aggs_ok = false;
            if (!e->star) {
                d.arg = new_prog();
                cexpr(&inner, d.arg, e->list[0]);
                if (e->n > 1) {
                    d.sep = new_prog();
                    cexpr(&inner, d.sep, e->list[1]);
                }
            }
            CCore *c = sc->core;
            APUSH(c->aggs, c->naggs, c->capaggs, d);
            in.op = OP_AGG, in.a = c->naggs - 1, in.label = agg_names[k];
            emit(p, in);
            return;
        }
        const Func *f = find_func(e->name);
        if (!f) fail("no such function: %s", e->name);
        if (e->star || e->distinct || e->n < f->min || (f->max >= 0 && e->n > f->max))
            fail("wrong number of arguments to function %s()", e->name);
        for (int i = 0; i < e->n; i++) cexpr(sc, p, e->list[i]);
        in.op = OP_FUNC, in.p = (void *)f, in.a = e->n, in.label = f->name;
        emit(p, in);
        return;
    }
    }
}

static Prog *compile_expr(Scope *sc, Expr *e) {
    Prog *p = new_prog();
    cexpr(sc, p, e);
    return p;
}

static Expr *col_expr(const char *table, const char *name) {
    Expr *e = new_expr(E_COL);
    e->table = table, e->name = name;
    return e;
}

static void compile_core(CCore *c, Core *k, Scope *parent, SubQ *owner) {
    Scope *sc = azalloc(sizeof(Scope));
    sc->parent = parent, sc->core = c, sc->owner = owner, sc->ast = k;
    c->scope = sc;
    c->op = k->op;
    c->distinct = k->distinct;
    if (k->values) {
        c->nvalues = k->nvalues;
        c->values = amalloc(sizeof(Prog **) * k->nvalues);
        for (int i = 0; i < k->nvalues; i++) {
            c->values[i] = amalloc(sizeof(Prog *) * k->width);
            for (int j = 0; j < k->width; j++) c->values[i][j] = compile_expr(sc, k->values[i][j]);
        }
        c->ncols = k->width;
        c->names = amalloc(sizeof(char *) * k->width);
        for (int j = 0; j < k->width; j++) c->names[j] = aprintf("column%d", j + 1);
        return;
    }
    c->src = azalloc(sizeof(Source) * (k->nfrom ? k->nfrom : 1));
    for (int i = 0; i < k->nfrom; i++) {
        FromItem *f = &k->from[i];
        Source *s = &c->src[i];
        if (f->sub) {
            s->sub = compile_select(f->sub, parent, NULL);
            s->name = f->alias ? f->alias : aprintf("(subquery-%d)", i + 1);
            s->ncols = s->sub->ncols;
            s->cols = s->sub->names;
        } else {
            s->t = need_table(f->table);
            s->name = f->alias ? f->alias : s->t->name;
            s->ncols = s->t->ncols;
            s->cols = amalloc(sizeof(char *) * (s->ncols ? s->ncols : 1));
            for (int j = 0; j < s->ncols; j++) s->cols[j] = s->t->cols[j].name;
        }
        for (int j = 0; j < i; j++)
            if (!strcasecmp(c->src[j].name, s->name)) fail("ambiguous table name: %s", s->name);
        s->join = f->join;
        c->nsrc = i + 1;
        Expr *on = f->on;
        for (int u = 0; u < f->nusing; u++) {
            const char *name = f->using[u];
            int left = -1;
            for (int j = 0; j < i && left < 0; j++)
                for (int m = 0; m < c->src[j].ncols; m++)
                    if (!strcasecmp(c->src[j].cols[m], name)) left = j;
            if (left < 0) fail("cannot join using column %s - column not present in both tables", name);
            Expr *eq = bin(B_EQ, col_expr(c->src[left].name, name), col_expr(s->name, name));
            on = on ? bin(B_AND, on, eq) : eq;
        }
        if (on) s->on = compile_expr(sc, on);
    }
    if (k->where) c->where = compile_expr(sc, k->where);
    if (k->ngroup) {
        c->ngroup = k->ngroup;
        c->group = amalloc(sizeof(Prog *) * k->ngroup);
        for (int i = 0; i < k->ngroup; i++) {
            Expr *g = k->group[i];
            // GROUP BY 2 means the second result column
            if (g->kind == E_LIT && g->v.t == V_INT) {
                if (g->v.i < 1 || g->v.i > k->ncols || k->cols[g->v.i - 1].star)
                    fail("%d. GROUP BY term out of range - should be between 1 and %d", i + 1, k->ncols);
                g = k->cols[g->v.i - 1].e;
            }
            c->group[i] = compile_expr(sc, g);
        }
    }
    sc->aggs_ok = true;
    Prog **cols = NULL;
    const char **names = NULL;
    int n = 0, cap = 0, ncap = 0, nn = 0;
    for (int i = 0; i < k->ncols; i++) {
        ResultCol *rc = &k->cols[i];
        if (rc->star) {
            if (!c->nsrc) fail("no tables specified");
            bool any = false;
            for (int s = 0; s < c->nsrc; s++) {
                if (rc->star_table && strcasecmp(rc->star_table, c->src[s].name)) continue;
                any = true;
                for (int j = 0; j < c->src[s].ncols; j++) {
                    Prog *p = new_prog();
                    emit(p, (Instr){.op = OP_COL, .b = s, .c = j, .label = c->src[s].cols[j]});
                    APUSH(cols, n, cap, p);
                    APUSH(names, nn, ncap, c->src[s].cols[j]);
                }
            }
            if (!any) fail("no such table: %s", rc->star_table);
            continue;
        }
        APUSH(cols, n, cap, compile_expr(sc, rc->e));
        const char *name = rc->alias ? rc->alias : rc->e->kind == E_COL ? rc->e->name : rc->text;
        APUSH(names, nn, ncap, name);
    }
    c->cols = cols, c->names = names, c->ncols = n;
    if (k->having) c->having = compile_expr(sc, k->having);
    c->agg = c->naggs > 0 || c->ngroup > 0;
    if (k->having && !c->agg) fail("a GROUP BY clause is required before HAVING");
}

static CSelect *compile_select(Select *s, Scope *parent, SubQ *owner) {
    CSelect *cs = azalloc(sizeof(CSelect));
    cs->ncores = s->ncores;
    cs->cores = azalloc(sizeof(CCore) * s->ncores);
    for (int i = 0; i < s->ncores; i++) {
        compile_core(&cs->cores[i], s->cores[i], parent, owner);
        if (i && cs->cores[i].ncols != cs->cores[0].ncols)
            fail("SELECTs to the left and right of %s do not have the same number of result columns",
                 compound_names[cs->cores[i].op]);
    }
    CCore *c0 = &cs->cores[0];
    cs->ncols = c0->ncols;
    cs->names = c0->names;
    cs->norder = s->norder;
    cs->order = amalloc(sizeof(int) * (s->norder ? s->norder : 1));
    cs->desc = amalloc(sizeof(bool) * (s->norder ? s->norder : 1));
    for (int i = 0; i < s->norder; i++) {
        Expr *e = s->order[i].e;
        int col = -1;
        cs->desc[i] = s->order[i].desc;
        if (e->kind == E_LIT && e->v.t == V_INT) {
            if (e->v.i < 1 || e->v.i > cs->ncols)
                fail("%d. ORDER BY term out of range - should be between 1 and %d", i + 1, cs->ncols);
            col = (int)e->v.i - 1;
        } else if (e->kind == E_COL && !e->table) {
            for (int j = 0; j < cs->ncols && col < 0; j++)
                if (!strcasecmp(cs->names[j], e->name)) col = j;
        }
        if (col < 0) {
            if (cs->ncores > 1) fail("%d. ORDER BY term does not match any column in the result set", i + 1);
            APUSH(c0->keys, c0->nkeys, c0->capkeys, compile_expr(c0->scope, e));
            col = c0->ncols + c0->nkeys - 1;
        }
        cs->order[i] = col;
    }
    c0->agg = c0->naggs > 0 || c0->ngroup > 0;
    Scope empty = {0};
    CCore none = {0};
    empty.core = &none;
    Scope *ls = parent ? parent : &empty;
    if (s->limit) cs->limit = compile_expr(ls, s->limit);
    if (s->offset) cs->offset = compile_expr(ls, s->offset);
    return cs;
}

// --- the machine ------------------------------------------------------------------------------

static Result *run_select(CSelect *s, Ctx *parent);

static Result *subq_result(SubQ *q, Ctx *ctx) {
    if (q->cached) return q->cached;
    Result *r = run_select(q->sel, ctx);
    if (!q->correlated) q->cached = r;
    return r;
}

static Value binop(int op, Value a, Value b) {
    switch (op) {
    case B_AND: {
        int x = truth(a), y = truth(b);
        if (x == 0 || y == 0) return vint(0);
        if (x < 0 || y < 0) return vnull();
        return vint(1);
    }
    case B_OR: {
        int x = truth(a), y = truth(b);
        if (x == 1 || y == 1) return vint(1);
        if (x < 0 || y < 0) return vnull();
        return vint(0);
    }
    case B_IS:
    case B_ISNOT: {
        bool same = a.t == V_NULL || b.t == V_NULL ? a.t == b.t : vcmp_loose(a, b) == 0;
        return vbool(op == B_IS ? same : !same);
    }
    }
    if (a.t == V_NULL || b.t == V_NULL) return vnull();
    switch (op) {
    case B_CONCAT: {
        const char *x = to_text(a), *y = to_text(b);
        size_t n = strlen(x), m = strlen(y);
        char *s = amalloc(n + m + 1);
        memcpy(s, x, n);
        memcpy(s + n, y, m + 1);
        return vtext(s);
    }
    case B_EQ: return vbool(vcmp_loose(a, b) == 0);
    case B_NE: return vbool(vcmp_loose(a, b) != 0);
    case B_LT: return vbool(vcmp_loose(a, b) < 0);
    case B_LE: return vbool(vcmp_loose(a, b) <= 0);
    case B_GT: return vbool(vcmp_loose(a, b) > 0);
    case B_GE: return vbool(vcmp_loose(a, b) >= 0);
    case B_BITAND: return vint(to_int(a) & to_int(b));
    case B_BITOR: return vint(to_int(a) | to_int(b));
    case B_SHL: {
        int64_t s = to_int(b);
        return vint(s >= 64 || s <= -64 ? 0 : s >= 0 ? (int64_t)((uint64_t)to_int(a) << s) : to_int(a) >> -s);
    }
    case B_SHR: {
        int64_t s = to_int(b);
        return vint(s >= 64 || s <= -64 ? 0 : s >= 0 ? to_int(a) >> s : (int64_t)((uint64_t)to_int(a) << -s));
    }
    }
    a = to_num(a), b = to_num(b);
    if (a.t == V_INT && b.t == V_INT) {
        int64_t r;
        switch (op) {
        case B_ADD:
            if (!__builtin_add_overflow(a.i, b.i, &r)) return vint(r);
            break;
        case B_SUB:
            if (!__builtin_sub_overflow(a.i, b.i, &r)) return vint(r);
            break;
        case B_MUL:
            if (!__builtin_mul_overflow(a.i, b.i, &r)) return vint(r);
            break;
        case B_DIV:
            if (b.i == 0) return vnull();
            if (a.i == INT64_MIN && b.i == -1) break;
            return vint(a.i / b.i);
        case B_MOD:
            if (b.i == 0) return vnull();
            if (b.i == -1) return vint(0);
            return vint(a.i % b.i);
        }
    }
    double x = to_real(a), y = to_real(b);
    switch (op) {
    case B_ADD: return vreal(x + y);
    case B_SUB: return vreal(x - y);
    case B_MUL: return vreal(x * y);
    case B_DIV: return y == 0 ? vnull() : vreal(x / y);
    default: return y == 0 ? vnull() : vreal(fmod(x, y));
    }
}

// LIKE: % any run, _ one character, letters match either case. GLOB: * ? [..], exact case.
static int utf8_len(unsigned char c) { return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4; }

static bool like(const char *p, const char *s, bool glob, int esc) {
    while (*p) {
        unsigned char c = *p;
        if (!glob && c == esc && p[1]) {
            p++;
            if (*s != *p) return false;
            p++, s++;
            continue;
        }
        if ((!glob && c == '%') || (glob && c == '*')) {
            while (*p == c) p++;
            if (!*p) return true;
            for (; *s; s += utf8_len(*s))
                if (like(p, s, glob, esc)) return true;
            return false;
        }
        if (!*s) return false;
        if ((!glob && c == '_') || (glob && c == '?')) {
            p += utf8_len(c), s += utf8_len(*s);
            continue;
        }
        if (glob && c == '[') {
            const char *q = p + 1;
            bool neg = *q == '^';
            if (neg) q++;
            bool hit = false;
            if (*q == ']') hit |= *s == ']', q++;
            for (; *q && *q != ']'; q++) {
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    if ((unsigned char)*s >= (unsigned char)q[0] && (unsigned char)*s <= (unsigned char)q[2]) hit = true;
                    q += 2;
                } else if (*q == *s)
                    hit = true;
            }
            if (!*q || hit == neg) return false;
            p = q + 1, s++;
            continue;
        }
        if (glob ? c != (unsigned char)*s : tolower(c) != tolower((unsigned char)*s)) return false;
        p++, s++;
    }
    return !*s;
}

static Value cast(Value v, int aff) {
    if (v.t == V_NULL) return v;
    switch (aff) {
    case AFF_INT: return vint(to_int(v));
    case AFF_REAL: return vreal(to_real(v));
    case AFF_TEXT: return vtext(to_text(v));
    case AFF_NUM: {
        Value n = to_num(v);
        if (n.t == V_REAL && n.r == (double)(int64_t)n.r && fabs(n.r) < 9e18) n = vint((int64_t)n.r);
        return n;
    }
    default: return v;
    }
}

#define STACK 128

static Value run(Prog *p, Ctx *ctx) {
    Value st[STACK];
    int sp = 0;
    for (int pc = 0; pc < p->n; pc++) {
        Instr *in = &p->code[pc];
        if (sp >= STACK - 2) fail("expression too complex");
        switch (in->op) {
        case OP_PUSH: st[sp++] = in->v; break;
        case OP_COL: {
            Ctx *c = ctx;
            for (int d = in->a; d > 0 && c; d--) c = c->parent;
            if (!c || !c->rows) fail("column %s is out of reach", in->label);
            Value *row = c->rows[in->b];
            st[sp++] = row ? row[in->c] : vnull();
            break;
        }
        case OP_AGG:
            if (!ctx->agg) fail("misuse of aggregate %s()", in->label);
            st[sp++] = ctx->agg[in->a];
            break;
        case OP_UNARY: {
            Value v = st[sp - 1];
            if (in->a == U_NOT) {
                int t = truth(v);
                st[sp - 1] = t < 0 ? vnull() : vint(!t);
            } else if (v.t == V_NULL)
                ;
            else if (in->a == U_BITNOT)
                st[sp - 1] = vint(~to_int(v));
            else {
                v = to_num(v);
                st[sp - 1] = v.t == V_INT && v.i != INT64_MIN ? vint(-v.i) : vreal(-to_real(v));
            }
            break;
        }
        case OP_BIN: {
            Value b = st[--sp];
            st[sp - 1] = binop(in->a, st[sp - 1], b);
            break;
        }
        case OP_ISNULL: st[sp - 1] = vbool(st[sp - 1].t == V_NULL); break;
        case OP_NOTNULL: st[sp - 1] = vbool(st[sp - 1].t != V_NULL); break;
        case OP_BETWEEN: {
            Value hi = st[--sp], lo = st[--sp], x = st[sp - 1];
            Value r = binop(B_AND, binop(B_GE, x, lo), binop(B_LE, x, hi));
            if (in->b && r.t != V_NULL) r.i = !r.i;
            st[sp - 1] = r;
            break;
        }
        case OP_INSTEP: {
            Value item = st[--sp], x = st[sp - 2], *acc = &st[sp - 1];
            if (acc->t == V_INT && acc->i == 1) break;
            if (x.t == V_NULL || item.t == V_NULL) *acc = vnull();
            else if (vcmp_loose(x, item) == 0) *acc = vint(1);
            break;
        }
        case OP_INEND: {
            Value acc = st[--sp];
            if (in->b && acc.t != V_NULL) acc.i = !acc.i;
            st[sp - 1] = acc;
            break;
        }
        case OP_INSUB: {
            Result *r = subq_result(in->p, ctx);
            Value x = st[sp - 1], acc = vint(0);
            for (int i = 0; i < r->nrows; i++) {
                Value item = r->rows[i][0];
                if (x.t == V_NULL || item.t == V_NULL) acc = vnull();
                else if (vcmp_loose(x, item) == 0) {
                    acc = vint(1);
                    break;
                }
            }
            if (in->b && acc.t != V_NULL) acc.i = !acc.i;
            st[sp - 1] = acc;
            break;
        }
        case OP_EXISTS: {
            Result *r = subq_result(in->p, ctx);
            st[sp++] = vbool((r->nrows > 0) != in->b);
            break;
        }
        case OP_SUBQ: {
            Result *r = subq_result(in->p, ctx);
            st[sp++] = r->nrows ? r->rows[0][0] : vnull();
            break;
        }
        case OP_JMP: pc = in->a - 1; break;
        case OP_JMPF:
            if (truth(st[--sp]) != 1) pc = in->a - 1;
            break;
        case OP_POP: sp--; break;
        case OP_DUP: st[sp] = st[sp - 1], sp++; break;
        case OP_FUNC: {
            const Func *f = in->p;
            sp -= in->a;
            st[sp] = f->fn(in->a, &st[sp]);
            sp++;
            break;
        }
        case OP_CAST: st[sp - 1] = cast(st[sp - 1], in->a); break;
        case OP_LIKE: {
            Value e = st[--sp], pat = st[--sp], x = st[sp - 1];
            if (x.t == V_NULL || pat.t == V_NULL) {
                st[sp - 1] = vnull();
                break;
            }
            int esc = -1;
            if (e.t != V_NULL) {
                const char *es = to_text(e);
                if (strlen(es) != 1) fail("ESCAPE expression must be a single character");
                esc = (unsigned char)es[0];
            }
            bool m = like(to_text(pat), to_text(x), in->a, esc);
            st[sp - 1] = vbool(m != in->b);
            break;
        }
        }
    }
    return sp ? st[sp - 1] : vnull();
}

// --- functions --------------------------------------------------------------------------------

static int utf8_count(const char *s) {
    int n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xc0) != 0x80) n++;
    return n;
}

// byte offset of character i (0-based) in s
static const char *utf8_at(const char *s, int64_t i) {
    while (*s && i > 0) {
        s += utf8_len(*s);
        i--;
    }
    return s;
}

static Value f_abs(int n, Value *v) {
    Value x = to_num(v[0]);
    if (v[0].t == V_NULL) return vnull();
    if (x.t == V_INT) {
        if (x.i == INT64_MIN) fail("integer overflow");
        return vint(x.i < 0 ? -x.i : x.i);
    }
    return vreal(fabs(x.r));
}

static Value f_length(int n, Value *v) {
    if (v[0].t == V_NULL) return vnull();
    return vint(utf8_count(to_text(v[0])));
}

static Value f_case(Value v, bool up) {
    if (v.t == V_NULL) return v;
    char *s = astrdup(to_text(v));
    for (char *p = s; *p; p++) *p = up ? toupper((unsigned char)*p) : tolower((unsigned char)*p);
    return vtext(s);
}

static Value f_lower(int n, Value *v) { return f_case(v[0], false); }
static Value f_upper(int n, Value *v) { return f_case(v[0], true); }

static Value f_substr(int n, Value *v) {
    if (v[0].t == V_NULL || v[1].t == V_NULL || (n > 2 && v[2].t == V_NULL)) return vnull();
    const char *s = to_text(v[0]);
    int64_t len = utf8_count(s), start = to_int(v[1]), cnt = n > 2 ? to_int(v[2]) : INT64_MAX / 2;
    if (start < 0) start = len + start + 1;
    else if (start == 0) cnt--; // position 0 is just before the first character
    if (start < 1) {
        cnt += start - 1;
        start = 1;
    }
    if (cnt < 0) { // a negative length counts back from start
        start += cnt;
        cnt = -cnt;
        if (start < 1) {
            cnt += start - 1;
            start = 1;
        }
    }
    if (cnt <= 0 || start > len) return vtext("");
    const char *a = utf8_at(s, start - 1), *b = utf8_at(a, cnt);
    return vtext(astrndup(a, b - a));
}

static Value f_trim_side(int n, Value *v, bool left, bool right) {
    if (v[0].t == V_NULL || (n > 1 && v[1].t == V_NULL)) return vnull();
    const char *s = to_text(v[0]), *set = n > 1 ? to_text(v[1]) : " ";
    const char *a = s, *b = s + strlen(s);
    if (left)
        while (*a && strchr(set, *a)) a++;
    if (right)
        while (b > a && strchr(set, b[-1])) b--;
    return vtext(astrndup(a, b - a));
}

static Value f_trim(int n, Value *v) { return f_trim_side(n, v, true, true); }
static Value f_ltrim(int n, Value *v) { return f_trim_side(n, v, true, false); }
static Value f_rtrim(int n, Value *v) { return f_trim_side(n, v, false, true); }

static Value f_replace(int n, Value *v) {
    if (v[0].t == V_NULL || v[1].t == V_NULL || v[2].t == V_NULL) return vnull();
    const char *s = to_text(v[0]), *from = to_text(v[1]), *to = to_text(v[2]);
    size_t fl = strlen(from), tl = strlen(to);
    if (!fl) return vtext(s);
    Buf b = {0};
    buf_add(&b, "", 0);
    for (const char *p; (p = strstr(s, from)); s = p + fl) {
        buf_add(&b, s, p - s);
        buf_add(&b, to, tl);
    }
    buf_puts(&b, s);
    Value r = vtext(astrdup(b.s));
    free(b.s);
    return r;
}

static Value f_instr(int n, Value *v) {
    if (v[0].t == V_NULL || v[1].t == V_NULL) return vnull();
    const char *s = to_text(v[0]), *p = strstr(s, to_text(v[1]));
    if (!p) return vint(0);
    return vint(utf8_count(astrndup(s, p - s)) + 1);
}

static Value f_round(int n, Value *v) {
    if (v[0].t == V_NULL) return vnull();
    double x = to_real(v[0]);
    int64_t d = n > 1 ? to_int(v[1]) : 0;
    if (d < 0) d = 0;
    if (d > 15) return vreal(x);
    double m = pow(10, (double)d);
    return vreal(round(x * m) / m);
}

static Value f_coalesce(int n, Value *v) {
    for (int i = 0; i < n; i++)
        if (v[i].t != V_NULL) return v[i];
    return vnull();
}

static Value f_nullif(int n, Value *v) { return vcmp_loose(v[0], v[1]) == 0 ? vnull() : v[0]; }

static Value f_iif(int n, Value *v) { return truth(v[0]) == 1 ? v[1] : v[2]; }

static Value f_typeof(int n, Value *v) { return vtext(type_names[v[0].t]); }

static Value f_minmax(int n, Value *v, int sign) {
    Value best = v[0];
    for (int i = 0; i < n; i++) {
        if (v[i].t == V_NULL) return vnull();
        if (vcmp(v[i], best) * sign > 0) best = v[i];
    }
    return best;
}

static Value f_min(int n, Value *v) { return f_minmax(n, v, -1); }
static Value f_max(int n, Value *v) { return f_minmax(n, v, 1); }

static uint64_t rng = 0x2545F4914F6CDD1DULL;

static Value f_random(int n, Value *v) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return vint((int64_t)rng);
}

static Value math1(Value v, double (*fn)(double)) {
    if (v.t == V_NULL) return v;
    return vreal(fn(to_real(v)));
}

static Value f_sqrt(int n, Value *v) {
    if (v[0].t != V_NULL && to_real(v[0]) < 0) return vnull();
    return math1(v[0], sqrt);
}
static Value f_floor(int n, Value *v) {
    Value x = to_num(v[0]);
    return v[0].t == V_NULL ? vnull() : x.t == V_INT ? x : vreal(floor(x.r));
}
static Value f_ceil(int n, Value *v) {
    Value x = to_num(v[0]);
    return v[0].t == V_NULL ? vnull() : x.t == V_INT ? x : vreal(ceil(x.r));
}
static Value f_exp(int n, Value *v) { return math1(v[0], exp); }
static Value f_ln(int n, Value *v) { return math1(v[0], log); }
static Value f_log10(int n, Value *v) { return math1(v[0], log10); }

static Value f_pow(int n, Value *v) {
    if (v[0].t == V_NULL || v[1].t == V_NULL) return vnull();
    return vreal(pow(to_real(v[0]), to_real(v[1])));
}

static Value f_sign(int n, Value *v) {
    if (v[0].t == V_NULL) return vnull();
    double x = to_real(v[0]);
    return vint(x > 0 ? 1 : x < 0 ? -1 : 0);
}

static Value f_hex(int n, Value *v) {
    const char *s = to_text(v[0]);
    char *o = amalloc(strlen(s) * 2 + 1), *q = o;
    for (; *s; s++) q += sprintf(q, "%02X", (unsigned char)*s);
    *q = 0;
    return vtext(o);
}

static Value f_quote(int n, Value *v) {
    if (v[0].t != V_TEXT) return v[0].t == V_NULL ? vtext("NULL") : vtext(to_text(v[0]));
    Buf b = {0};
    buf_puts(&b, "'");
    for (const char *s = v[0].s; *s; s++)
        if (*s == '\'') buf_puts(&b, "''");
        else buf_add(&b, s, 1);
    buf_puts(&b, "'");
    Value r = vtext(astrdup(b.s));
    free(b.s);
    return r;
}

static Value f_char(int n, Value *v) {
    char *o = amalloc(n * 4 + 1), *q = o;
    for (int i = 0; i < n; i++) {
        uint32_t c = (uint32_t)to_int(v[i]);
        if (c < 0x80) *q++ = c;
        else if (c < 0x800) *q++ = 0xc0 | c >> 6, *q++ = 0x80 | (c & 0x3f);
        else if (c < 0x10000) *q++ = 0xe0 | c >> 12, *q++ = 0x80 | ((c >> 6) & 0x3f), *q++ = 0x80 | (c & 0x3f);
        else
            *q++ = 0xf0 | c >> 18, *q++ = 0x80 | ((c >> 12) & 0x3f), *q++ = 0x80 | ((c >> 6) & 0x3f),
            *q++ = 0x80 | (c & 0x3f);
    }
    *q = 0;
    return vtext(o);
}

static Value f_unicode(int n, Value *v) {
    if (v[0].t == V_NULL) return vnull();
    const unsigned char *s = (const unsigned char *)to_text(v[0]);
    if (!*s) return vnull();
    int len = utf8_len(*s);
    uint32_t c = len == 1 ? s[0] : s[0] & (0x7f >> len);
    for (int i = 1; i < len && s[i]; i++) c = c << 6 | (s[i] & 0x3f);
    return vint(c);
}

// printf('%d items, %.2f each, %s', ...)
static Value f_printf(int n, Value *v) {
    if (v[0].t == V_NULL) return vnull();
    const char *f = to_text(v[0]);
    Buf b = {0};
    buf_add(&b, "", 0);
    int arg = 1;
    while (*f) {
        if (*f != '%') {
            buf_add(&b, f++, 1);
            continue;
        }
        if (f[1] == '%') {
            buf_add(&b, "%", 1);
            f += 2;
            continue;
        }
        char spec[32];
        int k = 0;
        spec[k++] = *f++;
        while (*f && strchr("-+ 0#", *f) && k < 20) spec[k++] = *f++;
        while (isdigit((unsigned char)*f) && k < 24) spec[k++] = *f++;
        if (*f == '.') {
            spec[k++] = *f++;
            while (isdigit((unsigned char)*f) && k < 28) spec[k++] = *f++;
        }
        char conv = *f ? *f++ : 's';
        Value a = arg < n ? v[arg++] : vnull();
        switch (conv) {
        case 'd':
        case 'i':
        case 'x':
        case 'X':
        case 'o':
        case 'c':
            if (conv == 'c') {
                spec[k++] = 's';
                spec[k] = 0;
                buf_printf(&b, spec, astrndup(to_text(a), 1));
            } else {
                spec[k++] = 'l', spec[k++] = 'l', spec[k++] = conv == 'i' ? 'd' : conv;
                spec[k] = 0;
                buf_printf(&b, spec, (long long)to_int(a));
            }
            break;
        case 'f':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
            spec[k++] = conv;
            spec[k] = 0;
            buf_printf(&b, spec, to_real(a));
            break;
        case 'q':
        case 'Q': {
            Value q = f_quote(1, &a);
            spec[k++] = 's';
            spec[k] = 0;
            buf_printf(&b, spec, conv == 'q' && a.t == V_TEXT ? astrndup(q.s + 1, strlen(q.s) - 2) : q.s);
            break;
        }
        default:
            spec[k++] = 's';
            spec[k] = 0;
            buf_printf(&b, spec, a.t == V_NULL ? "" : to_text(a));
        }
    }
    Value r = vtext(astrdup(b.s));
    free(b.s);
    return r;
}

// date and time: 'now', 'YYYY-MM-DD[ HH:MM[:SS]]', or seconds with 'unixepoch'
static bool get_time(int n, Value *v, time_t *out) {
    if (n == 0 || (v[0].t == V_TEXT && !strcasecmp(v[0].s, "now"))) {
        *out = time(NULL);
        return true;
    }
    if (v[0].t == V_NULL) return false;
    bool epoch = n > 1 && v[1].t == V_TEXT && !strcasecmp(v[1].s, "unixepoch");
    if (v[0].t != V_TEXT || epoch) {
        if (!epoch) return false;
        *out = (time_t)to_int(v[0]);
        return true;
    }
    struct tm tm = {0};
    int y, mo, d, h = 0, mi = 0, s = 0;
    const char *p = v[0].s;
    if (sscanf(p, "%d-%d-%d", &y, &mo, &d) == 3) {
        const char *t = strpbrk(p, " T");
        if (t) sscanf(t + 1, "%d:%d:%d", &h, &mi, &s);
    } else if (sscanf(p, "%d:%d:%d", &h, &mi, &s) >= 2) {
        y = 2000, mo = 1, d = 1;
    } else
        return false;
    tm.tm_year = y - 1900, tm.tm_mon = mo - 1, tm.tm_mday = d, tm.tm_hour = h, tm.tm_min = mi, tm.tm_sec = s;
    *out = timegm(&tm);
    // modifiers: '+N days', '-N hours', ...
    for (int i = 1; i < n; i++) {
        if (v[i].t != V_TEXT) continue;
        double amount;
        char unit[16];
        if (sscanf(v[i].s, "%lf %15s", &amount, unit) == 2) {
            size_t ul = strlen(unit);
            if (ul && unit[ul - 1] == 's') unit[ul - 1] = 0;
            if (!strcasecmp(unit, "day")) *out += (time_t)(amount * 86400);
            else if (!strcasecmp(unit, "hour")) *out += (time_t)(amount * 3600);
            else if (!strcasecmp(unit, "minute")) *out += (time_t)(amount * 60);
            else if (!strcasecmp(unit, "second")) *out += (time_t)amount;
        }
    }
    return true;
}

static Value fmt_time(int n, Value *v, const char *fmt) {
    time_t t;
    if (!get_time(n, v, &t)) return vnull();
    struct tm tm;
    gmtime_r(&t, &tm);
    char buf[64];
    strftime(buf, sizeof(buf), fmt, &tm);
    return vtext(astrdup(buf));
}

static Value f_date(int n, Value *v) { return fmt_time(n, v, "%Y-%m-%d"); }
static Value f_time(int n, Value *v) { return fmt_time(n, v, "%H:%M:%S"); }
static Value f_datetime(int n, Value *v) { return fmt_time(n, v, "%Y-%m-%d %H:%M:%S"); }

static Value f_strftime(int n, Value *v) {
    if (v[0].t == V_NULL) return vnull();
    time_t t;
    if (!get_time(n - 1, v + 1, &t)) return vnull();
    struct tm tm;
    gmtime_r(&t, &tm);
    const char *f = to_text(v[0]);
    if (strstr(f, "%s")) { // seconds since 1970, which strftime may not know
        char buf[32];
        snprintf(buf, sizeof(buf), "%lld", (long long)t);
        Value args[3] = {vtext(f), vtext("%s"), vtext(buf)};
        f = f_replace(3, args).s;
    }
    char buf[256];
    strftime(buf, sizeof(buf), f, &tm);
    return vtext(astrdup(buf));
}

static Value f_unixepoch(int n, Value *v) {
    time_t t;
    if (!get_time(n, v, &t)) return vnull();
    return vint((int64_t)t);
}

static Value f_last_insert_rowid(int n, Value *v);
static Value f_changes(int n, Value *v);

static const Func funcs[] = {
    {"abs", 1, 1, f_abs},         {"length", 1, 1, f_length},     {"lower", 1, 1, f_lower},
    {"upper", 1, 1, f_upper},     {"substr", 2, 3, f_substr},     {"substring", 2, 3, f_substr},
    {"trim", 1, 2, f_trim},       {"ltrim", 1, 2, f_ltrim},       {"rtrim", 1, 2, f_rtrim},
    {"replace", 3, 3, f_replace}, {"instr", 2, 2, f_instr},       {"round", 1, 2, f_round},
    {"coalesce", 1, -1, f_coalesce}, {"ifnull", 2, 2, f_coalesce}, {"nullif", 2, 2, f_nullif},
    {"iif", 3, 3, f_iif},         {"typeof", 1, 1, f_typeof},     {"min", 2, -1, f_min},
    {"max", 2, -1, f_max},        {"random", 0, 0, f_random},     {"sqrt", 1, 1, f_sqrt},
    {"floor", 1, 1, f_floor},     {"ceil", 1, 1, f_ceil},         {"ceiling", 1, 1, f_ceil},
    {"exp", 1, 1, f_exp},         {"ln", 1, 1, f_ln},             {"log", 1, 1, f_log10},
    {"log10", 1, 1, f_log10},     {"pow", 2, 2, f_pow},           {"power", 2, 2, f_pow},
    {"sign", 1, 1, f_sign},       {"hex", 1, 1, f_hex},           {"quote", 1, 1, f_quote},
    {"char", 0, -1, f_char},      {"unicode", 1, 1, f_unicode},   {"printf", 1, -1, f_printf},
    {"format", 1, -1, f_printf},  {"date", 0, -1, f_date},        {"time", 0, -1, f_time},
    {"datetime", 0, -1, f_datetime}, {"strftime", 1, -1, f_strftime}, {"unixepoch", 0, -1, f_unixepoch},
    {"last_insert_rowid", 0, 0, f_last_insert_rowid}, {"changes", 0, 0, f_changes},
};

static const Func *find_func(const char *name) {
    for (size_t i = 0; i < sizeof(funcs) / sizeof(*funcs); i++)
        if (!strcasecmp(funcs[i].name, name)) return &funcs[i];
    return NULL;
}

static int64_t last_rowid, last_changes;

static Value f_last_insert_rowid(int n, Value *v) { return vint(last_rowid); }
static Value f_changes(int n, Value *v) { return vint(last_changes); }

// --- running queries --------------------------------------------------------------------------

typedef struct {
    int64_t count, isum;
    double rsum;
    bool has, real;
    Value best;
    Buf text;
    VSet seen;
} AggState;

static void agg_step(AggDef *d, AggState *s, Ctx *ctx) {
    if (d->star) {
        s->count++;
        return;
    }
    Value v = run(d->arg, ctx);
    if (v.t == V_NULL) return;
    if (d->distinct) {
        Value *t = amalloc(sizeof(Value));
        *t = v;
        s->seen.width = 1;
        bool added;
        vset_add(&s->seen, t, &added);
        if (!added) return;
    }
    s->count++;
    switch (d->kind) {
    case A_SUM:
    case A_TOTAL:
    case A_AVG: {
        Value x = to_num(v);
        if (x.t == V_INT && !s->real) {
            if (__builtin_add_overflow(s->isum, x.i, &s->isum)) {
                if (d->kind == A_SUM) fail("integer overflow");
                s->real = true;
            }
        } else
            s->real = true;
        s->rsum += to_real(x);
        break;
    }
    case A_MIN:
    case A_MAX:
        if (!s->has || vcmp(v, s->best) * (d->kind == A_MIN ? -1 : 1) > 0) s->best = v;
        break;
    case A_GROUP_CONCAT: {
        if (s->has) {
            const char *sep = ",";
            if (d->sep) {
                Value sv = run(d->sep, ctx);
                sep = sv.t == V_NULL ? "" : to_text(sv);
            }
            buf_puts(&s->text, sep);
        }
        buf_puts(&s->text, to_text(v));
        break;
    }
    }
    s->has = true;
}

static Value agg_final(AggDef *d, AggState *s) {
    switch (d->kind) {
    case A_COUNT: return vint(s->count);
    case A_SUM: return !s->has ? vnull() : s->real ? vreal(s->rsum) : vint(s->isum);
    case A_TOTAL: return vreal(s->rsum);
    case A_AVG: return s->has ? vreal(s->rsum / s->count) : vnull();
    case A_MIN:
    case A_MAX: return s->has ? s->best : vnull();
    default: {
        if (!s->has) return vnull();
        Value r = vtext(astrdup(s->text.s ? s->text.s : ""));
        free(s->text.s);
        s->text = (Buf){0};
        return r;
    }
    }
}

typedef struct {
    Value *key;
    Value **rep; // the rows of the group's first match, for plain columns
    AggState *st;
} Group;

typedef struct {
    CCore *c;
    Result *out;
    VSet gset;
    Group *groups;
    int ngroups, capgroups;
} Run;

static void result_add(Result *r, Value *row) { APUSH(r->rows, r->nrows, r->cap, row); }

static void emit_row(CCore *c, Ctx *ctx, Result *out) {
    int w = c->ncols + c->nkeys;
    Value *row = amalloc(sizeof(Value) * (w ? w : 1));
    for (int i = 0; i < c->ncols; i++) row[i] = run(c->cols[i], ctx);
    for (int i = 0; i < c->nkeys; i++) row[c->ncols + i] = run(c->keys[i], ctx);
    result_add(out, row);
}

static Group *new_group(Run *r, Value *key, Ctx *ctx) {
    Group g = {key, amalloc(sizeof(Value *) * (r->c->nsrc + 1)), azalloc(sizeof(AggState) * (r->c->naggs + 1))};
    for (int i = 0; i < r->c->nsrc; i++) g.rep[i] = ctx ? ctx->rows[i] : NULL;
    APUSH(r->groups, r->ngroups, r->capgroups, g);
    return &r->groups[r->ngroups - 1];
}

static void leaf(Run *r, Ctx *ctx) {
    CCore *c = r->c;
    if (c->where && truth(run(c->where, ctx)) != 1) return;
    if (!c->agg) {
        emit_row(c, ctx, r->out);
        return;
    }
    Group *g;
    if (c->ngroup) {
        Value *key = amalloc(sizeof(Value) * c->ngroup);
        for (int i = 0; i < c->ngroup; i++) key[i] = run(c->group[i], ctx);
        bool added;
        int gi = vset_add(&r->gset, key, &added);
        g = added ? new_group(r, key, ctx) : &r->groups[gi];
    } else {
        g = &r->groups[0];
        if (!g->key) { // the first row: it stands for the plain columns
            g->key = (Value *)1;
            for (int i = 0; i < c->nsrc; i++) g->rep[i] = ctx->rows[i];
        }
    }
    for (int i = 0; i < c->naggs; i++) agg_step(&c->aggs[i], &g->st[i], ctx);
}

static void join(Run *r, Ctx *ctx, int lv) {
    CCore *c = r->c;
    if (lv == c->nsrc) {
        leaf(r, ctx);
        return;
    }
    Source *s = &c->src[lv];
    bool matched = false;
    Value **rows = s->rows;
    int n = s->nrows;
    for (int i = 0; i < n; i++) {
        ctx->rows[lv] = rows[i];
        if (s->on && truth(run(s->on, ctx)) != 1) continue;
        matched = true;
        join(r, ctx, lv + 1);
    }
    ctx->rows[lv] = NULL;
    if (s->join == J_LEFT && !matched) join(r, ctx, lv + 1);
}

static int group_width;

static int cmp_groups(const void *a, const void *b) {
    const Group *x = a, *y = b;
    for (int i = 0; i < group_width; i++) {
        int c = vcmp(x->key[i], y->key[i]);
        if (c) return c;
    }
    return 0;
}

static void run_core(CCore *c, Ctx *parent, Result *out) {
    Ctx ctx = {parent, azalloc(sizeof(Value *) * (c->nsrc + 1)), NULL};
    if (c->values) {
        for (int i = 0; i < c->nvalues; i++) {
            Value *row = amalloc(sizeof(Value) * c->ncols);
            for (int j = 0; j < c->ncols; j++) row[j] = run(c->values[i][j], &ctx);
            result_add(out, row);
        }
        return;
    }
    for (int i = 0; i < c->nsrc; i++) {
        Source *s = &c->src[i];
        if (s->sub) {
            Result *m = run_select(s->sub, parent);
            s->rows = m->rows, s->nrows = m->nrows;
        } else
            s->rows = s->t->rows, s->nrows = s->t->nrows;
    }
    Run r = {.c = c, .out = out};
    r.gset.width = c->ngroup;
    if (c->agg && !c->ngroup) new_group(&r, NULL, NULL);
    join(&r, &ctx, 0);
    if (!c->agg) return;
    if (c->ngroup) {
        group_width = c->ngroup;
        qsort(r.groups, r.ngroups, sizeof(Group), cmp_groups);
    }
    for (int i = 0; i < r.ngroups; i++) {
        Group *g = &r.groups[i];
        ctx.rows = g->rep;
        ctx.agg = amalloc(sizeof(Value) * (c->naggs + 1));
        for (int j = 0; j < c->naggs; j++) ctx.agg[j] = agg_final(&c->aggs[j], &g->st[j]);
        if (c->having && truth(run(c->having, &ctx)) != 1) continue;
        emit_row(c, &ctx, out);
    }
}

static void dedupe(Result *r) {
    VSet s = {.width = r->ncols};
    int k = 0;
    for (int i = 0; i < r->nrows; i++) {
        bool added;
        vset_add(&s, r->rows[i], &added);
        if (added) r->rows[k++] = r->rows[i];
    }
    r->nrows = k;
}

static struct {
    int n;
    int *cols;
    bool *desc;
} sortspec;

typedef struct {
    Value *row;
    int i;
} SortItem;

static int cmp_rows(const void *a, const void *b) {
    const SortItem *x = a, *y = b;
    for (int k = 0; k < sortspec.n; k++) {
        int c = vcmp(x->row[sortspec.cols[k]], y->row[sortspec.cols[k]]);
        if (c) return sortspec.desc[k] ? -c : c;
    }
    return x->i - y->i;
}

static Result *run_select(CSelect *s, Ctx *parent) {
    Result *res = azalloc(sizeof(Result));
    res->ncols = s->ncols;
    res->names = s->names;
    res->width = s->ncols + s->cores[0].nkeys;
    run_core(&s->cores[0], parent, res);
    if (s->cores[0].distinct) dedupe(res);
    for (int i = 1; i < s->ncores; i++) {
        CCore *c = &s->cores[i];
        Result tmp = {.ncols = s->ncols, .width = s->ncols};
        run_core(c, parent, &tmp);
        if (c->distinct) dedupe(&tmp);
        if (c->op == C_UNION || c->op == C_UNION_ALL) {
            for (int j = 0; j < tmp.nrows; j++) result_add(res, tmp.rows[j]);
            if (c->op == C_UNION) dedupe(res);
        } else {
            dedupe(res);
            VSet other = {.width = s->ncols};
            for (int j = 0; j < tmp.nrows; j++) vset_add(&other, tmp.rows[j], NULL);
            int k = 0;
            for (int j = 0; j < res->nrows; j++)
                if (vset_has(&other, res->rows[j]) == (c->op == C_INTERSECT)) res->rows[k++] = res->rows[j];
            res->nrows = k;
        }
    }
    if (s->norder && res->nrows > 1) {
        SortItem *items = amalloc(sizeof(SortItem) * res->nrows);
        for (int i = 0; i < res->nrows; i++) items[i] = (SortItem){res->rows[i], i};
        sortspec.n = s->norder, sortspec.cols = s->order, sortspec.desc = s->desc;
        qsort(items, res->nrows, sizeof(SortItem), cmp_rows);
        for (int i = 0; i < res->nrows; i++) res->rows[i] = items[i].row;
    }
    if (s->limit || s->offset) {
        Ctx root = {0};
        Ctx *c = parent ? parent : &root;
        int64_t limit = s->limit ? to_int(run(s->limit, c)) : -1, offset = s->offset ? to_int(run(s->offset, c)) : 0;
        if (offset < 0) offset = 0;
        if (offset >= res->nrows) res->nrows = 0;
        else {
            res->rows += offset;
            res->nrows -= offset;
        }
        if (limit >= 0 && limit < res->nrows) res->nrows = (int)limit;
    }
    return res;
}

// --- output -----------------------------------------------------------------------------------

enum { M_LIST, M_TABLE, M_CSV, M_LINE };
static int mode = M_LIST;
static bool headers;
static const char *separator = "|";
static const char *null_text = "";

static int display_width(const char *s) {
    int n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xc0) != 0x80) n++;
    return n;
}

static void print_csv_field(const char *s) {
    if (!strpbrk(s, ",\"\n\r")) {
        fputs(s, stdout);
        return;
    }
    putchar('"');
    for (; *s; s++) {
        if (*s == '"') putchar('"');
        putchar(*s);
    }
    putchar('"');
}

static const char *cell(Value v) { return v.t == V_NULL ? (mode == M_TABLE ? "NULL" : null_text) : to_text(v); }

static void print_rule(int *w, int n) {
    putchar('+');
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < w[i] + 2; j++) putchar('-');
        putchar('+');
    }
    putchar('\n');
}

static void print_result(Result *r) {
    int n = r->ncols;
    if (mode == M_TABLE) {
        if (!r->nrows) return;
        int *w = amalloc(sizeof(int) * (n ? n : 1));
        for (int i = 0; i < n; i++) w[i] = display_width(r->names[i]);
        for (int j = 0; j < r->nrows; j++)
            for (int i = 0; i < n; i++) {
                int d = display_width(cell(r->rows[j][i]));
                if (d > w[i]) w[i] = d;
            }
        print_rule(w, n);
        if (headers) {
            putchar('|');
            for (int i = 0; i < n; i++) printf(" %s%*s |", r->names[i], w[i] - display_width(r->names[i]), "");
            putchar('\n');
            print_rule(w, n);
        }
        for (int j = 0; j < r->nrows; j++) {
            putchar('|');
            for (int i = 0; i < n; i++) {
                Value v = r->rows[j][i];
                const char *s = cell(v);
                int pad = w[i] - display_width(s);
                if (v.t == V_INT || v.t == V_REAL) printf(" %*s%s |", pad, "", s);
                else printf(" %s%*s |", s, pad, "");
            }
            putchar('\n');
        }
        print_rule(w, n);
        return;
    }
    if (mode == M_LINE) {
        int w = 0;
        for (int i = 0; i < n; i++)
            if (display_width(r->names[i]) > w) w = display_width(r->names[i]);
        for (int j = 0; j < r->nrows; j++) {
            if (j) putchar('\n');
            for (int i = 0; i < n; i++)
                printf("%*s%s = %s\n", w - display_width(r->names[i]), "", r->names[i], cell(r->rows[j][i]));
        }
        return;
    }
    const char *sep = mode == M_CSV ? "," : separator;
    if (headers && r->nrows) {
        for (int i = 0; i < n; i++) {
            if (i) fputs(sep, stdout);
            if (mode == M_CSV) print_csv_field(r->names[i]);
            else fputs(r->names[i], stdout);
        }
        putchar('\n');
    }
    for (int j = 0; j < r->nrows; j++) {
        for (int i = 0; i < n; i++) {
            if (i) fputs(sep, stdout);
            if (mode == M_CSV) print_csv_field(cell(r->rows[j][i]));
            else fputs(cell(r->rows[j][i]), stdout);
        }
        putchar('\n');
    }
}

// --- EXPLAIN ----------------------------------------------------------------------------------

static void explain_prog(const char *what, Prog *p, int indent) {
    if (!p) return;
    printf("%*s%s:\n", indent, "", what);
    for (int i = 0; i < p->n; i++) {
        Instr *in = &p->code[i];
        printf("%*s  %3d  %-13s", indent, "", i, op_names[in->op]);
        switch (in->op) {
        case OP_PUSH:
            if (in->v.t == V_TEXT) printf(" '%s'", in->v.s);
            else printf(" %s", in->v.t == V_NULL ? "NULL" : to_text(in->v));
            break;
        case OP_COL: printf(" %s (source %d, column %d%s)", in->label, in->b, in->c, in->a ? ", outer" : ""); break;
        case OP_AGG: printf(" #%d", in->a); break;
        case OP_UNARY: printf(" %s", in->a == U_NEG ? "neg" : in->a == U_NOT ? "not" : "bitnot"); break;
        case OP_BIN: printf(" %s", binop_names[in->a]); break;
        case OP_JMP:
        case OP_JMPF: printf(" -> %d", in->a); break;
        case OP_FUNC: printf(" %s/%d", in->label, in->a); break;
        case OP_CAST: printf(" %s", (const char *[]){"none", "integer", "real", "numeric", "text"}[in->a]); break;
        case OP_INSUB:
        case OP_EXISTS:
        case OP_SUBQ: printf(" (%s)", ((SubQ *)in->p)->correlated ? "correlated, runs for each row" : "runs once"); break;
        case OP_LIKE: printf(" %s%s", in->a ? "glob" : "like", in->b ? " not" : ""); break;
        case OP_BETWEEN:
        case OP_INEND: if (in->b) printf(" not"); break;
        }
        putchar('\n');
    }
}

static void explain_select(CSelect *s, int indent) {
    for (int i = 0; i < s->ncores; i++) {
        CCore *c = &s->cores[i];
        if (i) printf("%*s%s\n", indent, "", compound_names[c->op]);
        if (c->values) {
            printf("%*svalues: %d rows of %d\n", indent, "", c->nvalues, c->ncols);
            continue;
        }
        for (int j = 0; j < c->nsrc; j++) {
            Source *src = &c->src[j];
            printf("%*s%s %s%s%s\n", indent, "", j == 0 ? "scan" : src->join == J_LEFT ? "left join" : "join",
                   src->sub ? "subquery" : src->t->name, src->sub || strcasecmp(src->name, src->t->name) ? " as " : "",
                   src->sub || strcasecmp(src->name, src->t->name) ? src->name : "");
            if (src->sub) explain_select(src->sub, indent + 4);
            explain_prog("on", src->on, indent + 2);
        }
        explain_prog("where", c->where, indent);
        for (int j = 0; j < c->ngroup; j++) explain_prog(aprintf("group by %d", j + 1), c->group[j], indent);
        for (int j = 0; j < c->naggs; j++) {
            AggDef *d = &c->aggs[j];
            printf("%*saggregate #%d: %s(%s%s)\n", indent, "", j, agg_names[d->kind], d->distinct ? "distinct " : "",
                   d->star ? "*" : "");
            explain_prog("argument", d->arg, indent + 2);
        }
        explain_prog("having", c->having, indent);
        for (int j = 0; j < c->ncols; j++) explain_prog(aprintf("column %s", c->names[j]), c->cols[j], indent);
        for (int j = 0; j < c->nkeys; j++) explain_prog(aprintf("sort key %d", j + 1), c->keys[j], indent);
        if (c->distinct) printf("%*sdistinct\n", indent, "");
        // subqueries in this core's programs
    }
    for (int i = 0; i < s->norder; i++)
        printf("%*sorder by row value %d%s\n", indent, "", s->order[i] + 1, s->desc[i] ? " desc" : "");
    explain_prog("limit", s->limit, indent);
    explain_prog("offset", s->offset, indent);
}

// --- schema text ------------------------------------------------------------------------------

static bool plain_ident(const char *s) {
    if (!*s || isdigit((unsigned char)*s)) return false;
    for (const char *p = s; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '_') return false;
    return !is_reserved(s);
}

static void buf_ident(Buf *b, const char *s) {
    if (plain_ident(s)) {
        buf_puts(b, s);
        return;
    }
    buf_puts(b, "\"");
    for (; *s; s++) {
        if (*s == '"') buf_puts(b, "\"");
        buf_add(b, s, 1);
    }
    buf_puts(b, "\"");
}

static void buf_cols(Buf *b, Table *t, Index *ix) {
    buf_puts(b, "(");
    for (int i = 0; i < ix->ncols; i++) {
        if (i) buf_puts(b, ", ");
        buf_ident(b, t->cols[ix->cols[i]].name);
    }
    buf_puts(b, ")");
}

// CREATE TABLE as it would be written now (heap string)
static char *table_sql(Table *t) {
    Buf b = {0};
    buf_puts(&b, "CREATE TABLE ");
    buf_ident(&b, t->name);
    buf_puts(&b, " (");
    for (int i = 0; i < t->ncols; i++) {
        Column *c = &t->cols[i];
        if (i) buf_puts(&b, ", ");
        buf_ident(&b, c->name);
        if (c->type) buf_printf(&b, " %s", c->type);
        if (c->pk) buf_puts(&b, c->autoinc ? " PRIMARY KEY AUTOINCREMENT" : " PRIMARY KEY");
        if (c->notnull) buf_puts(&b, " NOT NULL");
        if (c->unique) buf_puts(&b, " UNIQUE");
        if (c->dflt) buf_printf(&b, " DEFAULT %s", c->dflt);
    }
    for (int i = 0; i < t->nidx; i++) {
        Index *ix = &t->idx[i];
        if (ix->kind != IX_TABLE) continue;
        buf_puts(&b, ix->pk ? ", PRIMARY KEY " : ", UNIQUE ");
        buf_cols(&b, t, ix);
    }
    for (int i = 0; i < t->nchecks; i++) buf_printf(&b, ", CHECK (%s)", t->checks[i]);
    buf_puts(&b, ")");
    return b.s;
}

static char *index_sql(Table *t, Index *ix) {
    Buf b = {0};
    buf_puts(&b, ix->unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ");
    buf_ident(&b, ix->name);
    buf_puts(&b, " ON ");
    buf_ident(&b, t->name);
    buf_puts(&b, " ");
    buf_cols(&b, t, ix);
    return b.s;
}

// --- the database file ------------------------------------------------------------------------
//
//   exsdb 1
//   table CREATE TABLE ...
//   rows N
//   <N lines: tab-separated values, each N (null), i<integer>, r<real> or t<text>>
//   index CREATE INDEX ...
//
// Text escapes \\, \t, \n and \r. The file is written to FILE.tmp and renamed
// over FILE, so a crash leaves the old or the new database, never half of one.

static void write_text(FILE *f, const char *s) {
    for (; *s; s++) {
        if (*s == '\\') fputs("\\\\", f);
        else if (*s == '\t') fputs("\\t", f);
        else if (*s == '\n') fputs("\\n", f);
        else if (*s == '\r') fputs("\\r", f);
        else fputc(*s, f);
    }
}

// undoes write_text in place
static char *read_text(char *s) {
    char *q = s;
    for (char *c = s; *c; c++) {
        if (*c == '\\' && c[1]) {
            c++;
            *q++ = *c == 't' ? '\t' : *c == 'n' ? '\n' : *c == 'r' ? '\r' : *c;
        } else
            *q++ = *c;
    }
    *q = 0;
    return s;
}

static void write_value(FILE *f, Value v) {
    switch (v.t) {
    case V_NULL: fputc('N', f); break;
    case V_INT: fprintf(f, "i%lld", (long long)v.i); break;
    case V_REAL: fprintf(f, "r%.17g", v.r); break;
    default: fputc('t', f), write_text(f, v.s);
    }
}

static void write_rows(FILE *f, Table *t, int from) {
    for (int j = from; j < t->nrows; j++) {
        for (int k = 0; k < t->ncols; k++) {
            if (k) fputc('\t', f);
            write_value(f, t->rows[j][k]);
        }
        fputc('\n', f);
    }
}

static bool close_file(FILE *f) {
    bool ok = fflush(f) == 0 && !ferror(f);
    if (ok) fsync(fileno(f));
    return fclose(f) == 0 && ok;
}

// adds the rows an INSERT made to the end of the file
static bool append_db(void) {
    FILE *f = fopen(db_path, "a");
    if (!f) return false;
    long before = ftell(f);
    if (before != file_size + appended) { // someone else changed the file
        fclose(f);
        return false;
    }
    fprintf(f, "add %d\t", app_table->nrows - app_from);
    write_text(f, app_table->name);
    fputc('\n', f);
    write_rows(f, app_table, app_from);
    long after = ftell(f);
    if (!close_file(f)) fail("cannot write %s", db_path);
    appended += after - before;
    return true;
}

static void save_db(void) {
    if (!db_path || loading || in_txn || dirty == D_NONE) return;
    // appending is cheaper, until the additions outgrow what was written whole
    if (dirty == D_APPEND && file_size > 0 && appended < file_size + 65536 && append_db()) {
        dirty = D_NONE;
        return;
    }
    char *tmp = aprintf("%s.tmp", db_path);
    FILE *f = fopen(tmp, "w");
    if (!f) fail("cannot write %s: %s", tmp, strerror(errno));
    fprintf(f, "exsdb 1\n");
    for (int i = 0; i < ntables; i++) {
        Table *t = tables[i];
        char *sql = table_sql(t);
        fprintf(f, "table %s\nrows %d\n", sql, t->nrows);
        free(sql);
        write_rows(f, t, 0);
        for (int j = 0; j < t->nidx; j++)
            if (t->idx[j].kind == IX_NAMED) {
                char *s = index_sql(t, &t->idx[j]);
                fprintf(f, "index %s\n", s);
                free(s);
            }
    }
    long size = ftell(f);
    if (!close_file(f)) {
        remove(tmp);
        fail("cannot write %s", tmp);
    }
    if (rename(tmp, db_path) != 0) {
        remove(tmp);
        fail("cannot replace %s: %s", db_path, strerror(errno));
    }
    dirty = D_NONE;
    file_size = size, appended = 0;
}

// --- statements -------------------------------------------------------------------------------

static bool explain;

static Expr *parse_expr_text(const char *text) {
    typeof(P) save = P;
    P.t = tokenize(text, &P.n);
    P.i = 0;
    Expr *e = expr();
    if (TOK.kind != TK_EOF) syntax_error();
    P = save;
    return e;
}

static Scope *table_scope(Table *t, const char *name) {
    CCore *c = azalloc(sizeof(CCore));
    c->nsrc = 1;
    c->src = azalloc(sizeof(Source));
    c->src[0].t = t;
    c->src[0].name = name ? name : t->name;
    c->src[0].ncols = t->ncols;
    c->src[0].cols = amalloc(sizeof(char *) * (t->ncols ? t->ncols : 1));
    for (int i = 0; i < t->ncols; i++) c->src[0].cols[i] = t->cols[i].name;
    Scope *sc = azalloc(sizeof(Scope));
    sc->core = c;
    return sc;
}

static Prog **compile_checks(Table *t) {
    Prog **p = amalloc(sizeof(Prog *) * (t->nchecks + 1));
    Scope *sc = table_scope(t, NULL);
    for (int i = 0; i < t->nchecks; i++) p[i] = compile_expr(sc, parse_expr_text(t->checks[i]));
    return p;
}

// NOT NULL, the INTEGER PRIMARY KEY's type and CHECKs for a new or changed row
static void check_row(Table *t, Value *row, Prog **checks) {
    for (int i = 0; i < t->ncols; i++) {
        if (t->cols[i].notnull && row[i].t == V_NULL) fail("NOT NULL constraint failed: %s.%s", t->name, t->cols[i].name);
        if (i == t->rowid_col && row[i].t != V_INT) fail("datatype mismatch");
    }
    if (t->nchecks) {
        Value *rows[1] = {row};
        Ctx ctx = {NULL, rows, NULL};
        for (int i = 0; i < t->nchecks; i++)
            if (truth(run(checks[i], &ctx)) == 0) fail("CHECK constraint failed: %s", t->checks[i]);
    }
}

static int64_t next_rowid(Table *t) {
    if (!t->max_id_ok) {
        t->max_id = 0;
        for (int i = 0; i < t->nrows; i++) {
            Value v = t->rows[i][t->rowid_col];
            if (v.t == V_INT && v.i > t->max_id) t->max_id = v.i;
        }
        t->max_id_ok = true;
    }
    if (t->max_id == INT64_MAX) fail("database or disk is full");
    return t->max_id + 1;
}

static void delete_row_at(Table *t, int i) {
    memmove(&t->rows[i], &t->rows[i + 1], sizeof(Value *) * (t->nrows - i - 1));
    t->nrows--;
    invalidate(t);
}

enum { OR_ABORT, OR_REPLACE, OR_IGNORE };

static int conflict_clause(void) {
    if (!accept_kw("OR")) return OR_ABORT;
    if (accept_kw("REPLACE")) return OR_REPLACE;
    if (accept_kw("IGNORE")) return OR_IGNORE;
    if (accept_kw("ABORT") || accept_kw("FAIL") || accept_kw("ROLLBACK")) return OR_ABORT;
    syntax_error();
}

static void stmt_insert(int conflict) {
    expect_kw("INTO");
    Table *t = need_table(ident());
    if (accept_kw("AS")) ident();
    int *map = NULL, nmap = t->ncols;
    if (accept_op("(")) {
        int cap = 0;
        nmap = 0;
        do {
            const char *name = ident();
            int c = find_col(t, name);
            if (c < 0) fail("table %s has no column named %s", t->name, name);
            APUSH(map, nmap, cap, c);
        } while (accept_op(","));
        expect_op(")");
    } else {
        map = amalloc(sizeof(int) * (t->ncols ? t->ncols : 1));
        for (int i = 0; i < t->ncols; i++) map[i] = i;
    }
    CSelect *src = NULL;
    bool defaults = false;
    if (accept_kw("DEFAULT")) {
        expect_kw("VALUES");
        defaults = true;
        nmap = 0;
    } else {
        src = compile_select(parse_select(), NULL, NULL);
        if (src->ncols != nmap) fail("%d values for %d columns", src->ncols, nmap);
    }
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    Prog **dflt = azalloc(sizeof(Prog *) * (t->ncols + 1));
    Scope none = {0};
    CCore nocore = {0};
    none.core = &nocore;
    for (int i = 0; i < t->ncols; i++)
        if (t->cols[i].dflt) dflt[i] = compile_expr(&none, parse_expr_text(t->cols[i].dflt));
    Prog **checks = compile_checks(t);
    if (explain) {
        printf("insert into %s\n", t->name);
        if (src) explain_select(src, 2);
        for (int i = 0; i < t->ncols; i++)
            if (dflt[i]) explain_prog(aprintf("default %s", t->cols[i].name), dflt[i], 2);
        return;
    }
    Result *rows = src ? run_select(src, NULL) : NULL;
    int n = src ? rows->nrows : 1;
    begin_change(t, conflict != OR_REPLACE);
    Ctx root = {0};
    Value *tmp = amalloc(sizeof(Value) * (t->ncols + 1));
    int64_t changes = 0;
    for (int r = 0; r < n; r++) {
        bool *given = azalloc(t->ncols + 1);
        for (int i = 0; i < t->ncols; i++) tmp[i] = vnull();
        for (int i = 0; i < nmap && !defaults; i++) {
            tmp[map[i]] = rows->rows[r][i];
            given[map[i]] = true;
        }
        for (int i = 0; i < t->ncols; i++) {
            if (!given[i] && dflt[i]) tmp[i] = run(dflt[i], &root);
            tmp[i] = apply_affinity(tmp[i], t->cols[i].aff);
        }
        if (t->rowid_col >= 0) {
            Value *id = &tmp[t->rowid_col];
            if (id->t == V_NULL) *id = vint(next_rowid(t));
        }
        check_row(t, tmp, checks);
        bool skip = false;
        for (int i = 0; i < t->nidx && !skip; i++) {
            Index *ix = &t->idx[i];
            if (!ix->unique) continue;
            int at = index_find(t, ix, tmp);
            if (at < 0) continue;
            if (conflict == OR_IGNORE) skip = true;
            else if (conflict == OR_REPLACE) {
                delete_row_at(t, at);
                i = -1; // indexes were rebuilt: check them all again
            } else
                unique_failed(t, ix);
        }
        if (skip) continue;
        Value *row = row_from(tmp, t->ncols);
        born(row);
        table_add_row(t, row);
        for (int i = 0; i < t->nidx; i++) index_note(t, &t->idx[i]);
        if (t->rowid_col >= 0) {
            int64_t id = row[t->rowid_col].i;
            if (t->max_id_ok && id > t->max_id) t->max_id = id;
            last_rowid = id;
        } else
            last_rowid = t->nrows;
        changes++;
    }
    end_change();
    last_changes = changes;
}

static void stmt_update(int conflict) {
    Table *t = need_table(ident());
    const char *name = NULL;
    if (accept_kw("AS")) name = ident();
    expect_kw("SET");
    Scope *sc = table_scope(t, name);
    int *cols = NULL, n = 0, cap = 0, pcap = 0, np = 0;
    Prog **vals = NULL;
    do {
        const char *col = ident();
        int c = find_col(t, col);
        if (c < 0) fail("no such column: %s", col);
        expect_op("=");
        APUSH(cols, n, cap, c);
        APUSH(vals, np, pcap, compile_expr(sc, expr()));
    } while (accept_op(","));
    Prog *where = accept_kw("WHERE") ? compile_expr(sc, expr()) : NULL;
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    Prog **checks = compile_checks(t);
    if (explain) {
        printf("update %s\n", t->name);
        explain_prog("where", where, 2);
        for (int i = 0; i < n; i++) explain_prog(aprintf("set %s", t->cols[cols[i]].name), vals[i], 2);
        return;
    }
    begin_change(t, false);
    Value *rows[1];
    Ctx ctx = {NULL, rows, NULL};
    Value *tmp = amalloc(sizeof(Value) * (t->ncols + 1)), *newv = amalloc(sizeof(Value) * (n + 1));
    int64_t changes = 0;
    int total = t->nrows;
    Value **fresh = azalloc(sizeof(Value *) * (total + 1));
    for (int i = 0; i < total; i++) {
        rows[0] = t->rows[i];
        if (where && truth(run(where, &ctx)) != 1) continue;
        for (int j = 0; j < n; j++) newv[j] = run(vals[j], &ctx);
        memcpy(tmp, t->rows[i], sizeof(Value) * t->ncols);
        for (int j = 0; j < n; j++) tmp[cols[j]] = apply_affinity(newv[j], t->cols[cols[j]].aff);
        check_row(t, tmp, checks);
        fresh[i] = row_from(tmp, t->ncols);
        born(fresh[i]);
        changes++;
    }
    for (int i = 0; i < total; i++)
        if (fresh[i]) t->rows[i] = fresh[i];
    if (changes) {
        invalidate(t);
        check_unique_all(t);
    }
    end_change();
    last_changes = changes;
}

static void stmt_delete(void) {
    expect_kw("FROM");
    Table *t = need_table(ident());
    const char *name = NULL;
    if (accept_kw("AS")) name = ident();
    Scope *sc = table_scope(t, name);
    Prog *where = accept_kw("WHERE") ? compile_expr(sc, expr()) : NULL;
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    if (explain) {
        printf("delete from %s\n", t->name);
        explain_prog("where", where, 2);
        return;
    }
    begin_change(t, false);
    Value *rows[1];
    Ctx ctx = {NULL, rows, NULL};
    bool *gone = azalloc(t->nrows + 1);
    for (int i = 0; i < t->nrows; i++) {
        rows[0] = t->rows[i];
        gone[i] = !where || truth(run(where, &ctx)) == 1;
    }
    int k = 0;
    for (int i = 0; i < t->nrows; i++)
        if (!gone[i]) t->rows[k++] = t->rows[i];
    last_changes = t->nrows - k;
    t->nrows = k;
    invalidate(t);
    end_change();
}

static void add_index(Table *t, Index ix) {
    t->idx = xrealloc(t->idx, sizeof(Index) * (t->nidx + 1));
    t->idx[t->nidx++] = ix;
}

static int *col_list(Table *t, int *n) {
    int *cols = NULL, cap = 0;
    *n = 0;
    expect_op("(");
    do {
        const char *name = ident();
        int c = find_col(t, name);
        if (c < 0) fail("no such column: %s", name);
        while (accept_kw("COLLATE")) ident();
        if (!accept_kw("ASC")) accept_kw("DESC");
        APUSH(cols, *n, cap, c);
    } while (accept_op(","));
    expect_op(")");
    int *h = xmalloc(sizeof(int) * *n);
    memcpy(h, cols, sizeof(int) * *n);
    return h;
}

static void skip_references(void) {
    ident();
    if (accept_op("(")) {
        do ident();
        while (accept_op(","));
        expect_op(")");
    }
    for (;;) {
        if (accept_kw("ON")) {
            if (!accept_kw("DELETE")) expect_kw("UPDATE");
            if (accept_kw("SET")) {
                if (!accept_kw("NULL")) expect_kw("DEFAULT");
            } else if (accept_kw("NO"))
                expect_kw("ACTION");
            else if (!accept_kw("CASCADE"))
                expect_kw("RESTRICT");
        } else if (accept_kw("MATCH"))
            ident();
        else if (at_kw("DEFERRABLE") || (at_kw("NOT") && at_kw_ahead(1, "DEFERRABLE"))) {
            accept_kw("NOT");
            P.i++;
            if (accept_kw("INITIALLY")) {
                if (!accept_kw("DEFERRED")) expect_kw("IMMEDIATE");
            }
        } else
            break;
    }
}

// a column definition; t is the table it is being added to
static Column column_def(Table *t, int *index_kind) {
    Column c = {0};
    c.name = xstrdup(ident());
    const char *type = type_name();
    c.type = type ? xstrdup(type) : NULL;
    c.aff = affinity_of(type);
    *index_kind = 0;
    for (;;) {
        if (accept_kw("CONSTRAINT")) ident();
        if (accept_kw("PRIMARY")) {
            expect_kw("KEY");
            if (!accept_kw("ASC")) accept_kw("DESC");
            if (accept_kw("ON")) expect_kw("CONFLICT"), ident();
            c.pk = true;
            if (accept_kw("AUTOINCREMENT")) c.autoinc = true;
        } else if (accept_kw("NOT")) {
            expect_kw("NULL");
            if (accept_kw("ON")) expect_kw("CONFLICT"), ident();
            c.notnull = true;
        } else if (accept_kw("NULL"))
            ;
        else if (accept_kw("UNIQUE")) {
            if (accept_kw("ON")) expect_kw("CONFLICT"), ident();
            c.unique = true;
        } else if (accept_kw("DEFAULT")) {
            int start = P.i;
            if (at_op("(")) {
                P.i++;
                expr();
                expect_op(")");
            } else if (at_ident() && !at_op_ahead(1, "(")) // DEFAULT CURRENT_TIMESTAMP or a bare word
                primary();
            else
                unary();
            free(c.dflt);
            c.dflt = xstrdup(text_between(start, P.i));
            if (TOK.kind == TK_ID && at_kw_ahead(-1, "DEFAULT")) syntax_error();
            // a bare word that isn't a known constant is text, as SQLite reads it
            Token *k = &P.t[start];
            if (P.i == start + 1 && k->kind == TK_ID && !k->quoted && strcasecmp(k->str, "CURRENT_TIMESTAMP") &&
                strcasecmp(k->str, "CURRENT_DATE") && strcasecmp(k->str, "CURRENT_TIME") &&
                strcasecmp(k->str, "TRUE") && strcasecmp(k->str, "FALSE") && strcasecmp(k->str, "NULL")) {
                free(c.dflt);
                Buf b = {0};
                buf_puts(&b, "'");
                buf_puts(&b, k->str);
                buf_puts(&b, "'");
                c.dflt = b.s;
            }
        } else if (accept_kw("CHECK")) {
            expect_op("(");
            int start = P.i;
            expr();
            t->checks = xrealloc(t->checks, sizeof(char *) * (t->nchecks + 1));
            t->checks[t->nchecks++] = xstrdup(text_between(start, P.i));
            expect_op(")");
        } else if (accept_kw("REFERENCES"))
            skip_references();
        else if (accept_kw("COLLATE"))
            ident();
        else if (accept_kw("GENERATED") || at_kw("AS"))
            fail("generated columns are not supported");
        else
            break;
    }
    return c;
}

static void column_indexes(Table *t, int col) {
    Column *c = &t->cols[col];
    if (c->pk || c->unique) {
        Index ix = {.kind = IX_COLUMN, .unique = true, .pk = c->pk, .ncols = 1};
        ix.cols = xmalloc(sizeof(int));
        ix.cols[0] = col;
        add_index(t, ix);
    }
}

static void finish_table(Table *t) {
    t->rowid_col = -1;
    int npk = 0;
    for (int i = 0; i < t->ncols; i++) npk += t->cols[i].pk;
    for (int i = 0; i < t->nidx; i++)
        if (t->idx[i].pk && t->idx[i].kind == IX_TABLE) npk++;
    if (npk > 1) fail("table \"%s\" has more than one primary key", t->name);
    for (int i = 0; i < t->ncols; i++) {
        Column *c = &t->cols[i];
        if (c->pk && c->type && !strcasecmp(c->type, "INTEGER")) t->rowid_col = i;
        else if (c->autoinc) fail("AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY");
    }
}

static void stmt_create_table(bool temp) {
    bool if_not = false;
    if (accept_kw("IF")) {
        expect_kw("NOT");
        expect_kw("EXISTS");
        if_not = true;
    }
    const char *name = ident();
    if (accept_op(".")) name = ident(); // main.t
    if (find_table(name)) {
        if (if_not) return;
        fail("table %s already exists", name);
    }
    Table *t = xmalloc(sizeof(Table));
    memset(t, 0, sizeof(Table));
    t->name = xstrdup(name);
    jmp_buf here, *outer = on_error;
    on_error = &here;
    if (setjmp(here)) {
        on_error = outer;
        table_free(t, true);
        longjmp(*on_error, 1);
    }
    if (accept_kw("AS")) {
        CSelect *s = compile_select(parse_select(), NULL, NULL);
        t->ncols = s->ncols;
        t->cols = xmalloc(sizeof(Column) * (s->ncols ? s->ncols : 1));
        for (int i = 0; i < s->ncols; i++) {
            t->cols[i] = (Column){0};
            t->cols[i].name = xstrdup(s->names[i]);
            for (int j = 0; j < i; j++)
                if (!strcasecmp(t->cols[j].name, s->names[i])) {
                    free(t->cols[i].name);
                    t->cols[i].name = xstrdup(aprintf("%s:%d", s->names[i], i));
                }
        }
        finish_table(t);
        if (!explain) {
            Result *r = run_select(s, NULL);
            for (int i = 0; i < r->nrows; i++) table_add_row(t, row_from(r->rows[i], t->ncols));
        }
    } else {
        expect_op("(");
        int cap = 0;
        do {
            if (at_kw("PRIMARY") || at_kw("UNIQUE") || at_kw("CHECK") || at_kw("FOREIGN") || at_kw("CONSTRAINT")) {
                if (accept_kw("CONSTRAINT")) ident();
                if (accept_kw("CHECK")) {
                    expect_op("(");
                    int start = P.i;
                    expr();
                    t->checks = xrealloc(t->checks, sizeof(char *) * (t->nchecks + 1));
                    t->checks[t->nchecks++] = xstrdup(text_between(start, P.i));
                    expect_op(")");
                } else if (accept_kw("FOREIGN")) {
                    expect_kw("KEY");
                    expect_op("(");
                    do ident();
                    while (accept_op(","));
                    expect_op(")");
                    expect_kw("REFERENCES");
                    skip_references();
                } else {
                    bool pk = accept_kw("PRIMARY");
                    if (pk) expect_kw("KEY");
                    else expect_kw("UNIQUE");
                    Index ix = {.kind = IX_TABLE, .unique = true, .pk = pk};
                    ix.cols = col_list(t, &ix.ncols);
                    if (accept_kw("ON")) expect_kw("CONFLICT"), ident();
                    if (pk && ix.ncols == 1) { // the same as a column's PRIMARY KEY
                        t->cols[ix.cols[0]].pk = true;
                        ix.kind = IX_COLUMN;
                    }
                    add_index(t, ix);
                }
                continue;
            }
            int kind;
            Column c = column_def(t, &kind);
            if (find_col(t, c.name) >= 0) {
                char *n = c.name;
                free(c.type);
                free(c.dflt);
                char *copy = astrdup(n);
                free(n);
                fail("duplicate column name: %s", copy);
            }
            if (t->ncols == cap) {
                cap = cap ? cap * 2 : 8;
                t->cols = xrealloc(t->cols, sizeof(Column) * cap);
            }
            t->cols[t->ncols++] = c;
            column_indexes(t, t->ncols - 1);
        } while (accept_op(","));
        expect_op(")");
        while (TOK.kind == TK_ID && !TOK.quoted && (accept_kw("WITHOUT") || accept_kw("STRICT"))) {
            if (at_kw("ROWID")) P.i++;
            accept_op(",");
        }
        if (!t->ncols) fail("a table needs at least one column");
        finish_table(t);
        // the PRIMARY KEY's index first, so it is the one REPLACE matches on
    }
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    on_error = outer;
    if (explain) {
        char *s = table_sql(t);
        printf("create table: %s\n", s);
        free(s);
        table_free(t, true);
        return;
    }
    (void)temp;
    HPUSH(tables, ntables, captables, t);
    dirty = D_FULL;
}

static void stmt_create_index(bool unique) {
    bool if_not = false;
    if (accept_kw("IF")) {
        expect_kw("NOT");
        expect_kw("EXISTS");
        if_not = true;
    }
    const char *name = ident();
    expect_kw("ON");
    Table *t = need_table(ident());
    if (find_index(name, NULL) || find_table(name)) {
        if (if_not) {
            while (TOK.kind != TK_EOF && !at_op(";")) P.i++;
            return;
        }
        fail("index %s already exists", name);
    }
    Index ix = {.name = xstrdup(name), .kind = IX_NAMED, .unique = unique};
    jmp_buf here, *outer = on_error;
    on_error = &here;
    if (setjmp(here)) {
        on_error = outer;
        free(ix.name);
        free(ix.cols);
        free(ix.slots);
        longjmp(*on_error, 1);
    }
    ix.cols = col_list(t, &ix.ncols);
    if (accept_kw("WHERE")) fail("partial indexes are not supported");
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    if (unique) index_build(t, &ix);
    on_error = outer;
    if (explain) {
        printf("create %sindex %s on %s\n", unique ? "unique " : "", name, t->name);
        free(ix.name), free(ix.cols), free(ix.slots);
        return;
    }
    add_index(t, ix);
    dirty = D_FULL;
}

static void stmt_drop(void) {
    bool table = accept_kw("TABLE");
    if (!table) expect_kw("INDEX");
    bool if_exists = false;
    if (accept_kw("IF")) {
        expect_kw("EXISTS");
        if_exists = true;
    }
    const char *name = ident();
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    if (explain) {
        printf("drop %s %s\n", table ? "table" : "index", name);
        return;
    }
    if (table) {
        Table *t = find_table(name);
        if (!t) {
            if (if_exists) return;
            fail("no such table: %s", name);
        }
        drop_rows(t);
        for (int i = 0; i < ntables; i++)
            if (tables[i] == t) {
                memmove(&tables[i], &tables[i + 1], sizeof(Table *) * (ntables - i - 1));
                ntables--;
                break;
            }
        table_free(t, false);
    } else {
        Table *t;
        Index *ix = find_index(name, &t);
        if (!ix) {
            if (if_exists) return;
            fail("no such index: %s", name);
        }
        free(ix->name), free(ix->cols), free(ix->slots);
        int at = ix - t->idx;
        memmove(&t->idx[at], &t->idx[at + 1], sizeof(Index) * (t->nidx - at - 1));
        t->nidx--;
    }
    dirty = D_FULL;
}

static void stmt_alter(void) {
    expect_kw("TABLE");
    Table *t = need_table(ident());
    if (accept_kw("RENAME")) {
        if (accept_kw("TO")) {
            const char *name = ident();
            if (find_table(name) || find_index(name, NULL)) fail("there is already another table or index with this name: %s", name);
            if (explain) return;
            free(t->name);
            t->name = xstrdup(name);
        } else {
            accept_kw("COLUMN");
            const char *from = ident();
            expect_kw("TO");
            const char *to = ident();
            int c = find_col(t, from);
            if (c < 0) fail("no such column: \"%s\"", from);
            if (find_col(t, to) >= 0) fail("duplicate column name: %s", to);
            if (t->nchecks) fail("cannot rename a column of a table with CHECK constraints");
            if (explain) return;
            free(t->cols[c].name);
            t->cols[c].name = xstrdup(to);
        }
    } else if (accept_kw("ADD")) {
        accept_kw("COLUMN");
        int saved_checks = t->nchecks, kind;
        Column c = column_def(t, &kind);
        bool bad = find_col(t, c.name) >= 0 || c.pk || c.unique || (c.notnull && !c.dflt);
        const char *why = find_col(t, c.name) >= 0 ? "duplicate column name"
                          : c.pk || c.unique           ? "Cannot add a PRIMARY KEY or UNIQUE column"
                                                       : "Cannot add a NOT NULL column with default value NULL";
        if (bad || explain) {
            for (int i = saved_checks; i < t->nchecks; i++) free(t->checks[i]);
            t->nchecks = saved_checks;
            char *name = astrdup(c.name);
            free(c.name), free(c.type), free(c.dflt);
            if (bad) fail("%s: %s", why, name);
            return;
        }
        Value d = vnull();
        if (c.dflt) {
            Scope none = {0};
            CCore nocore = {0};
            none.core = &nocore;
            Ctx root = {0};
            d = apply_affinity(run(compile_expr(&none, parse_expr_text(c.dflt)), &root), c.aff);
        }
        begin_change(t, false);
        Value *tmp = amalloc(sizeof(Value) * (t->ncols + 2));
        for (int i = 0; i < t->nrows; i++) {
            memcpy(tmp, t->rows[i], sizeof(Value) * t->ncols);
            tmp[t->ncols] = d;
            Value *r = row_from(tmp, t->ncols + 1);
            born(r);
            t->rows[i] = r;
        }
        t->cols = xrealloc(t->cols, sizeof(Column) * (t->ncols + 1));
        t->cols[t->ncols++] = c;
        end_change();
    } else if (accept_kw("DROP")) {
        accept_kw("COLUMN");
        const char *name = ident();
        int c = find_col(t, name);
        if (c < 0) fail("no such column: \"%s\"", name);
        for (int i = 0; i < t->nidx; i++)
            for (int j = 0; j < t->idx[i].ncols; j++)
                if (t->idx[i].cols[j] == c) fail("cannot drop column \"%s\": it is in a key or index", name);
        if (t->ncols == 1) fail("cannot drop column \"%s\": no other columns exist", name);
        if (t->nchecks) fail("cannot drop a column of a table with CHECK constraints");
        if (explain) return;
        begin_change(t, false);
        Value *tmp = amalloc(sizeof(Value) * t->ncols);
        for (int i = 0; i < t->nrows; i++) {
            int k = 0;
            for (int j = 0; j < t->ncols; j++)
                if (j != c) tmp[k++] = t->rows[i][j];
            Value *r = row_from(tmp, t->ncols - 1);
            born(r);
            t->rows[i] = r;
        }
        free(t->cols[c].name), free(t->cols[c].type), free(t->cols[c].dflt);
        memmove(&t->cols[c], &t->cols[c + 1], sizeof(Column) * (t->ncols - c - 1));
        t->ncols--;
        for (int i = 0; i < t->nidx; i++)
            for (int j = 0; j < t->idx[i].ncols; j++)
                if (t->idx[i].cols[j] > c) t->idx[i].cols[j]--;
        finish_table(t);
        invalidate(t);
        end_change();
    } else
        syntax_error();
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    dirty = D_FULL;
}

static void stmt_select(void) {
    CSelect *s = compile_select(parse_select(), NULL, NULL);
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
    if (explain) {
        explain_select(s, 0);
        return;
    }
    Result *r = run_select(s, NULL);
    print_result(r);
}

// Runs one statement starting at P.i.
static void statement(void) {
    explain = false;
    if (accept_kw("EXPLAIN")) {
        explain = true;
        if (accept_kw("QUERY")) expect_kw("PLAN");
    }
    if (at_select()) stmt_select();
    else if (accept_kw("INSERT")) stmt_insert(conflict_clause());
    else if (accept_kw("REPLACE")) stmt_insert(OR_REPLACE);
    else if (accept_kw("UPDATE")) stmt_update(conflict_clause());
    else if (accept_kw("DELETE")) stmt_delete();
    else if (accept_kw("CREATE")) {
        bool temp = accept_kw("TEMP") || accept_kw("TEMPORARY");
        if (accept_kw("TABLE")) stmt_create_table(temp);
        else if (accept_kw("UNIQUE")) {
            expect_kw("INDEX");
            stmt_create_index(true);
        } else if (accept_kw("INDEX"))
            stmt_create_index(false);
        else
            syntax_error();
    } else if (at_kw("DROP")) {
        P.i++;
        stmt_drop();
    } else if (accept_kw("ALTER"))
        stmt_alter();
    else if (accept_kw("BEGIN")) {
        if (!accept_kw("DEFERRED") && !accept_kw("IMMEDIATE")) accept_kw("EXCLUSIVE");
        accept_kw("TRANSACTION");
        if (!explain) txn_begin();
    } else if (accept_kw("COMMIT") || accept_kw("END")) {
        accept_kw("TRANSACTION");
        if (!explain) txn_end(true);
    } else if (accept_kw("ROLLBACK")) {
        accept_kw("TRANSACTION");
        if (!explain) txn_end(false);
    } else if (accept_kw("VACUUM") || accept_kw("ANALYZE")) {
        dirty = D_FULL;
    } else
        syntax_error();
    if (TOK.kind != TK_EOF && !at_op(";")) syntax_error();
}

// Runs the statements in text; returns the number that failed.
static int run_sql(const char *text) {
    int errors = 0;
    Mark m0 = amark();
    jmp_buf here, *outer = on_error;
    on_error = &here;
    if (setjmp(here)) {
        fprintf(stderr, "Error: %s\n", errmsg);
        on_error = outer;
        arelease(m0);
        return 1;
    }
    P.t = tokenize(text, &P.n);
    P.i = 0;
    Mark m = amark();
    for (;;) {
        while (accept_op(";"))
            ;
        if (TOK.kind == TK_EOF) break;
        if (setjmp(here)) {
            fflush(stdout);
            fprintf(stderr, "Error: %s\n", errmsg);
            errors++;
            rollback_change();
            arelease(m);
            // go on after the failed statement
            while (TOK.kind != TK_EOF && !at_op(";")) P.i++;
            continue;
        }
        statement();
        save_db();
        fflush(stdout);
        arelease(m);
    }
    on_error = outer;
    arelease(m0);
    return errors;
}

static bool load_db(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return errno == ENOENT; // a new database
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    bool ok = true;
    Table *t = NULL;
    loading = true;
    jmp_buf here, *outer = on_error;
    on_error = &here;
    if (setjmp(here)) {
        fprintf(stderr, "sql: %s: %s\n", path, errmsg);
        ok = false;
        goto out;
    }
    if (getline(&line, &cap, f) <= 0 || strncmp(line, "exsdb 1", 7)) fail("file is not a database");
    while ((len = getline(&line, &cap, f)) > 0) {
        if (line[len - 1] == '\n') line[--len] = 0;
        if (!strncmp(line, "table ", 6) || !strncmp(line, "index ", 6)) {
            if (run_sql(line + 6)) fail("database disk image is malformed");
            if (line[0] == 't') t = tables[ntables - 1];
        } else if (!strncmp(line, "rows ", 5) || !strncmp(line, "add ", 4)) {
            bool add = line[0] == 'a';
            long n = atol(line + (add ? 4 : 5));
            if (add) {
                char *name = strchr(line, '\t');
                t = name ? find_table(read_text(name + 1)) : NULL;
            }
            if (!t) fail("database disk image is malformed");
            for (long r = 0; r < n; r++) {
                if ((len = getline(&line, &cap, f)) <= 0) fail("database disk image is malformed");
                if (line[len - 1] == '\n') line[--len] = 0;
                Value *row = row_new(t->ncols);
                for (int i = 0; i < t->ncols; i++) row[i] = vnull();
                table_add_row(t, row);
                char *p = line;
                for (int i = 0; i < t->ncols; i++) {
                    char *e = strchr(p, '\t');
                    if (e) *e = 0;
                    if (*p == 'i') row[i] = vint(strtoll(p + 1, NULL, 10));
                    else if (*p == 'r') row[i] = vreal(strtod(p + 1, NULL));
                    else if (*p == 't') row[i] = vtext(xstrdup(read_text(p + 1))); else if (*p != 'N')
                        fail("database disk image is malformed");
                    if (!e) {
                        if (i != t->ncols - 1) fail("database disk image is malformed");
                        break;
                    }
                    p = e + 1;
                }
            }
        } else if (len)
            fail("database disk image is malformed");
    }
out:
    on_error = outer;
    loading = false;
    dirty = D_NONE;
    file_size = ftell(f), appended = 0;
    free(line);
    fclose(f);
    return ok;
}

static void close_db(void) {
    for (int i = 0; i < ntables; i++) table_free(tables[i], true);
    ntables = 0;
    free(db_path);
    db_path = NULL;
    dirty = D_NONE;
    file_size = appended = 0;
}

static bool open_db(const char *path) {
    close_db();
    if (path && strcmp(path, ":memory:") && *path) {
        db_path = xstrdup(path);
        if (!load_db(path)) {
            close_db();
            return false;
        }
    }
    return true;
}

// --- the shell --------------------------------------------------------------------------------

static bool interactive;
static int status;

static void dump_value(Value v) {
    if (v.t == V_TEXT) {
        putchar('\'');
        for (const char *s = v.s; *s; s++) {
            if (*s == '\'') putchar('\'');
            putchar(*s);
        }
        putchar('\'');
    } else if (v.t == V_REAL) {
        char buf[40];
        snprintf(buf, sizeof(buf), "%.17g", v.r);
        printf(strpbrk(buf, ".eEnN") ? "%s" : "%s.0", buf);
    }
    else
        fputs(v.t == V_NULL ? "NULL" : to_text(v), stdout);
}

static void help(void) {
    puts(".dump              the database as SQL\n"
         ".exit, .quit       leave sql\n"
         ".headers on|off    show column names\n"
         ".help              this list\n"
         ".mode MODE         list, table, csv or line\n"
         ".nullvalue TEXT    how NULL shows in list and csv mode\n"
         ".open FILE         use the database in FILE (:memory: for none)\n"
         ".read FILE         run the SQL in FILE\n"
         ".schema [TABLE]    the CREATE statements\n"
         ".separator TEXT    the column separator in list mode\n"
         ".tables            the tables\n"
         "Statements end with ';'. EXPLAIN shows how a statement compiles.");
}

static int run_stream(FILE *f, bool prompt);

static bool word_is(const char *a, const char *b) { return !strcmp(a, b); }

// Returns false for .quit.
static bool dot_command(char *line) {
    char *argv[4] = {0};
    int argc = 0;
    for (char *p = line; *p && argc < 4;) {
        while (isspace((unsigned char)*p)) p++;
        if (!*p) break;
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            argv[argc++] = p;
            while (*p && *p != q) p++;
        } else {
            argv[argc++] = p;
            while (*p && !isspace((unsigned char)*p)) p++;
        }
        if (*p) *p++ = 0;
    }
    if (!argc) return true;
    const char *c = argv[0];
    Mark m = amark();
    jmp_buf here, *outer = on_error;
    on_error = &here;
    if (setjmp(here)) {
        fflush(stdout);
        fprintf(stderr, "Error: %s\n", errmsg);
        status = 1;
        on_error = outer;
        arelease(m);
        return true;
    }
    if (word_is(c, ".quit") || word_is(c, ".exit") || word_is(c, ".q")) {
        on_error = outer;
        return false;
    } else if (word_is(c, ".help"))
        help();
    else if (word_is(c, ".tables")) {
        const char **names = amalloc(sizeof(char *) * (ntables + 1));
        for (int i = 0; i < ntables; i++) names[i] = tables[i]->name;
        for (int i = 1; i < ntables; i++) // sorted
            for (int j = i; j > 0 && strcasecmp(names[j - 1], names[j]) > 0; j--) {
                const char *x = names[j];
                names[j] = names[j - 1], names[j - 1] = x;
            }
        for (int i = 0; i < ntables; i++) printf("%s%s", i ? "  " : "", names[i]);
        if (ntables) putchar('\n');
    } else if (word_is(c, ".schema")) {
        for (int i = 0; i < ntables; i++) {
            Table *t = tables[i];
            if (argc > 1 && strcasecmp(argv[1], t->name)) continue;
            char *s = table_sql(t);
            printf("%s;\n", s);
            free(s);
            for (int j = 0; j < t->nidx; j++)
                if (t->idx[j].kind == IX_NAMED) {
                    s = index_sql(t, &t->idx[j]);
                    printf("%s;\n", s);
                    free(s);
                }
        }
    } else if (word_is(c, ".dump")) {
        puts("BEGIN TRANSACTION;");
        for (int i = 0; i < ntables; i++) {
            Table *t = tables[i];
            char *s = table_sql(t);
            printf("%s;\n", s);
            free(s);
            for (int r = 0; r < t->nrows; r++) {
                Buf b = {0};
                buf_ident(&b, t->name);
                printf("INSERT INTO %s VALUES(", b.s);
                free(b.s);
                for (int k = 0; k < t->ncols; k++) {
                    if (k) putchar(',');
                    dump_value(t->rows[r][k]);
                }
                puts(");");
            }
            for (int j = 0; j < t->nidx; j++)
                if (t->idx[j].kind == IX_NAMED) {
                    s = index_sql(t, &t->idx[j]);
                    printf("%s;\n", s);
                    free(s);
                }
        }
        puts("COMMIT;");
    } else if (word_is(c, ".headers") || word_is(c, ".header")) {
        if (argc < 2) fail("usage: .headers on|off");
        headers = !strcasecmp(argv[1], "on") || !strcmp(argv[1], "1") || !strcasecmp(argv[1], "yes");
    } else if (word_is(c, ".mode")) {
        if (argc < 2) printf("current output mode: %s\n", (const char *[]){"list", "table", "csv", "line"}[mode]);
        else if (!strcmp(argv[1], "list")) mode = M_LIST;
        else if (!strcmp(argv[1], "table") || !strcmp(argv[1], "box") || !strcmp(argv[1], "column")) mode = M_TABLE;
        else if (!strcmp(argv[1], "csv")) mode = M_CSV;
        else if (!strcmp(argv[1], "line")) mode = M_LINE;
        else fail("mode should be one of: csv line list table");
    } else if (word_is(c, ".separator")) {
        if (argc < 2) fail("usage: .separator TEXT");
        separator = xstrdup(argv[1]);
    } else if (word_is(c, ".nullvalue")) {
        if (argc < 2) fail("usage: .nullvalue TEXT");
        null_text = xstrdup(argv[1]);
    } else if (word_is(c, ".open")) {
        if (in_txn) fail("cannot open another database in a transaction");
        if (!open_db(argc > 1 ? argv[1] : NULL)) status = 1;
    } else if (word_is(c, ".read")) {
        if (argc < 2) fail("usage: .read FILE");
        FILE *f = fopen(argv[1], "r");
        if (!f) fail("cannot open \"%s\"", argv[1]);
        on_error = outer;
        if (run_stream(f, false)) status = 1;
        fclose(f);
        arelease(m);
        return true;
    } else
        fail("unknown command or invalid arguments: \"%s\". Enter \".help\" for help", c + 1);
    on_error = outer;
    arelease(m);
    return true;
}

// Is the SQL in s finished: does it end with a ';' outside quotes and comments?
static bool complete(const char *s) {
    bool done = false;
    while (*s) {
        char c = *s;
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            char close = c == '[' ? ']' : c;
            s++;
            while (*s && *s != close) s++;
            if (!*s) return false;
            s++;
            done = false;
        } else if (c == '-' && s[1] == '-') {
            while (*s && *s != '\n') s++;
        } else if (c == '/' && s[1] == '*') {
            s += 2;
            while (*s && !(s[0] == '*' && s[1] == '/')) s++;
            if (!*s) return false;
            s += 2;
        } else {
            if (c == ';') done = true;
            else if (!isspace((unsigned char)c)) done = false;
            s++;
        }
    }
    return done;
}

static bool blank(const char *s) {
    for (; *s; s++)
        if (!isspace((unsigned char)*s)) return false;
    return true;
}

// Reads statements and dot commands from f; returns the number of errors.
static int run_stream(FILE *f, bool prompt) {
    Buf sql = {0};
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int errors = 0;
    for (;;) {
        if (prompt) {
            fputs(sql.n ? "   ...> " : "sql> ", stdout);
            fflush(stdout);
        }
        if ((len = getline(&line, &cap, f)) <= 0) break;
        if (!sql.n || blank(sql.s)) {
            char *p = line;
            while (isspace((unsigned char)*p)) p++;
            if (*p == '.') {
                size_t n = strlen(p);
                while (n && isspace((unsigned char)p[n - 1])) p[--n] = 0;
                sql.n = 0;
                if (!dot_command(p)) {
                    free(line);
                    free(sql.s);
                    return -1 - errors; // .quit
                }
                continue;
            }
        }
        buf_add(&sql, line, len);
        if (complete(sql.s)) {
            errors += run_sql(sql.s);
            sql.n = 0;
            sql.s[0] = 0;
        }
    }
    if (sql.n && !blank(sql.s)) errors += run_sql(sql.s);
    if (prompt) putchar('\n');
    free(line);
    free(sql.s);
    return errors;
}

static void usage(FILE *out) {
    fprintf(out, "usage: sql [options] [FILE] [STATEMENT...]\n"
                 "A SQL database. FILE holds it (none or :memory: keeps it in memory).\n"
                 "Statements given as arguments run and sql exits; otherwise sql reads\n"
                 "them from standard input.\n"
                 "  -header, -noheader       show column names, or not\n"
                 "  -list, -table, -csv, -line   the output mode\n"
                 "  -separator TEXT          the column separator in list mode\n"
                 "  -bail                    stop at the first error\n"
                 "  -version                 print the version\n"
                 "Type .help inside sql for its commands.\n");
}

int main(int argc, char **argv) {
    static jmp_buf top;
    on_error = &top;
    if (setjmp(top)) {
        fprintf(stderr, "sql: %s\n", errmsg);
        return 1;
    }
    const char *path = NULL;
    int first_sql = argc;
    bool bail = false, set_mode = false, set_headers = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1]) {
            if (a[1] == '-') a++;
            if (!strcmp(a, "-header") || !strcmp(a, "-headers")) headers = true, set_headers = true;
            else if (!strcmp(a, "-noheader")) headers = false, set_headers = true;
            else if (!strcmp(a, "-list")) mode = M_LIST, set_mode = true;
            else if (!strcmp(a, "-table") || !strcmp(a, "-box") || !strcmp(a, "-column")) mode = M_TABLE, set_mode = true;
            else if (!strcmp(a, "-csv")) mode = M_CSV, set_mode = true;
            else if (!strcmp(a, "-line")) mode = M_LINE, set_mode = true;
            else if (!strcmp(a, "-bail")) bail = true;
            else if (!strcmp(a, "-separator") && i + 1 < argc) separator = argv[++i];
            else if (!strcmp(a, "-version")) {
                printf("sql %s\n", VERSION);
                return 0;
            } else if (!strcmp(a, "-help") || !strcmp(a, "-h")) {
                usage(stdout);
                return 0;
            } else {
                fprintf(stderr, "sql: unknown option %s\n", argv[i]);
                usage(stderr);
                return 1;
            }
            continue;
        }
        if (!path) path = a;
        else {
            first_sql = i;
            break;
        }
    }
    interactive = first_sql == argc && isatty(0);
    if (interactive) {
        if (!set_mode) mode = M_TABLE;
        if (!set_headers) headers = true;
    }
    if (!open_db(path)) return 1;
    if (first_sql < argc) {
        for (int i = first_sql; i < argc; i++) {
            const char *a = argv[i];
            if (a[0] == '.') {
                char *copy = xstrdup(a);
                bool go = dot_command(copy);
                free(copy);
                if (!go) break;
            } else if (run_sql(a)) {
                status = 1;
                if (bail) break;
            }
        }
    } else {
        if (interactive) {
            printf("sql %s, the exs SQL database. Enter \".help\" for help.\n", VERSION);
            if (!db_path) printf("The database is in memory: use \".open FILE\" to keep it in a file.\n");
        }
        int e = run_stream(stdin, interactive);
        if (e && !interactive) status = 1;
        (void)bail;
    }
    if (in_txn) { // an unfinished transaction is rolled back, as the file never saw it
        static jmp_buf end;
        on_error = &end;
        if (!setjmp(end)) txn_end(false);
    }
    fflush(stdout);
    return status;
}
