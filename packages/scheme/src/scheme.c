// scheme: a Scheme for exs (R7RS-small, most of it).
//
//   scheme                      a REPL
//   scheme FILE [ARG...]        run a program; (command-line) is (FILE ARG...)
//   scheme -e EXPR...           evaluate expressions and print their values
//   scheme -d FILE              show the bytecode FILE compiles to, without running it
//
// Every top-level form is compiled before it runs. The compiler expands
// macros (syntax-rules, with renaming so that a macro's own names cannot
// capture the user's), turns local variables into frame and slot numbers, and
// emits bytecode for a small virtual machine. The machine keeps its own stack,
// so calls in tail position never grow it, and call/cc copies that stack:
// continuations can be called more than once, from anywhere.
//
// Values are tagged words: small integers and characters live in the word,
// everything else is a heap object freed by a mark-and-sweep collector. The
// collector only runs between machine instructions, where everything alive is
// on the machine's stack, in its registers or in a global.
//
// Numbers are exact integers of any size (bignums past 62 bits) and doubles;
// dividing exact integers that do not divide evenly gives a double. Strings
// are bytes: UTF-8 text passes through, but string-length counts bytes.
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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define VERSION "1.0"

// --- values -------------------------------------------------------------------------------------

typedef struct Obj Obj;
typedef Obj *V;

enum {
    T_CONST, T_PAIR, T_SYMBOL, T_STRING, T_FLONUM, T_BIGNUM, T_VECTOR, T_BYTEVECTOR, T_PRIM, T_CLOSURE,
    T_CASE, T_CODE, T_FRAME, T_CONT, T_PROMISE, T_RECORD, T_RTD, T_PORT, T_VALUES, T_HASH, T_ALIAS,
    T_MACRO, T_SCOPE, T_ERROR, T_ENV,
};

struct Obj {
    uint8_t type, mark;
    uint16_t flags;
    uint32_t size; // bytes, for the collector's accounting
    Obj *next;     // every heap object, for the sweep
};

#define IS_FIX(v) (((uintptr_t)(v)&1) != 0)
#define FIX(n) ((V)(((uintptr_t)(intptr_t)(n) << 1) | 1))
#define FIXVAL(v) ((intptr_t)(v) >> 1)
#define FIX_MAX ((intptr_t)(INTPTR_MAX >> 1))
#define FIX_MIN ((intptr_t)(INTPTR_MIN >> 1))
#define IS_CHAR(v) (((uintptr_t)(v)&7) == 2)
#define MKCHAR(c) ((V)(((uintptr_t)(unsigned)(c) << 3) | 2))
#define CHARVAL(v) ((int)((uintptr_t)(v) >> 3))
#define IS_PTR(v) (((uintptr_t)(v)&7) == 0)
#define TYPE(v) (((Obj *)(v))->type)
#define IS(v, t) (IS_PTR(v) && (v) && TYPE(v) == (t))

typedef struct { Obj h; V car, cdr; } Pair;
typedef struct { Obj h; V name; V value; V syntax; int special; bool interned; } Symbol;
typedef struct { Obj h; size_t len, cap; char *s; } String;
typedef struct { Obj h; double d; } Flonum;
typedef struct { Obj h; int sign, n; uint32_t d[]; } Bignum; // magnitude in base 2^32, least significant first
typedef struct { Obj h; size_t len; V v[]; } Vector;
typedef struct { Obj h; size_t len; uint8_t b[]; } Bytes;
typedef V (*PrimFn)(int argc, V *argv);
typedef struct { Obj h; const char *name; PrimFn fn; int min, max, special; } Prim;
typedef struct Code Code;
typedef struct Frame Frame;
typedef struct { Obj h; Code *code; Frame *env; } Closure;
typedef struct { Obj h; V clauses; V name; } CaseLambda; // a list of closures
struct Code {
    Obj h;
    int32_t *ops;
    int nops, nreq, rest, nslots;
    V consts; // a vector
    V name;
    V lines; // a string of (pc, line) pairs, or #f
};
struct Frame { Obj h; Frame *up; int n; V slot[]; };
typedef struct { Obj h; size_t n; V stack[]; } Cont;
typedef struct { Obj h; V box; } Promise; // box: (done? . value-or-thunk), shared by delay-force chains
typedef struct { Obj h; V rtd; int n; V f[]; } Record;
typedef struct { Obj h; V name; V fields; } Rtd;
typedef struct {
    Obj h;
    int flags;
    FILE *f;
    char *buf;
    size_t len, cap, pos;
    int line, ahead, ahead2; // characters read back, or -2
    V name;
} Port;
enum { P_IN = 1, P_OUT = 2, P_STRING = 4, P_OPEN = 8, P_NOCLOSE = 16 };
typedef struct { Obj h; int n; V v[]; } Values;
typedef struct { Obj h; int kind, weak; size_t count, used, cap; V *keys, *vals; } Hash;
enum { H_EQ, H_EQV, H_EQUAL, H_STRING };
typedef struct { Obj h; V base; V scope; } Alias;
typedef struct { Obj h; V literals, rules, ellipsis, scope, name; } Macro;
typedef struct Scope { Obj h; struct Scope *up; V vars; V macros; bool runtime; } Scope; // vars: a list, newest first
typedef struct { Obj h; V kind, message, irritants; } Error;

static Obj nil_o = {T_CONST}, true_o = {T_CONST}, false_o = {T_CONST}, unspec_o = {T_CONST}, eof_o = {T_CONST},
           undef_o = {T_CONST}, unbound_o = {T_CONST}, default_o = {T_CONST};
#define NIL (&nil_o)
#define TRUE (&true_o)
#define FALSE (&false_o)
#define UNSPEC (&unspec_o)
#define EOFV (&eof_o)
#define UNDEF (&undef_o)     // a letrec variable read before its value is set
#define UNBOUND (&unbound_o) // a global with no value
#define DEFAULT (&default_o)
#define BOOL(b) ((b) ? TRUE : FALSE)

#define CAR(p) (((Pair *)(p))->car)
#define CDR(p) (((Pair *)(p))->cdr)
#define CADR(p) CAR(CDR(p))
#define CDDR(p) CDR(CDR(p))
#define CADDR(p) CAR(CDDR(p))
#define CDDDR(p) CDR(CDDR(p))
#define IS_PAIR(v) IS(v, T_PAIR)
#define IS_SYM(v) IS(v, T_SYMBOL)
#define IS_STR(v) IS(v, T_STRING)
#define STR(v) ((String *)(v))
#define SYM(v) ((Symbol *)(v))
#define VEC(v) ((Vector *)(v))

// --- errors ---------------------------------------------------------------------------------

static void raise_error(V kind, V msg, V irritants);
static V mkstr(const char *s);
static V mkstrn(const char *s, size_t n);
static V cons(V a, V b);
static V intern(const char *name);
static V S_error, S_file_error, S_read_error;

static _Noreturn void err(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    raise_error(S_error, mkstr(buf), NIL);
    abort();
}

// an error that shows a value: "car: not a pair" with the value as its irritant
static _Noreturn void err_obj(const char *who, const char *what, V obj) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%s: %s", who, what);
    raise_error(S_error, mkstr(buf), cons(obj, NIL));
    abort();
}

// --- the heap ----------------------------------------------------------------------------------

static Obj *heap;
static size_t heap_bytes, gc_threshold = 8 << 20, gc_since;
static bool gc_disabled;

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("scheme: out of memory\n", stderr);
        exit(70);
    }
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        fputs("scheme: out of memory\n", stderr);
        exit(70);
    }
    return p;
}

static void *alloc(int type, size_t size) {
    Obj *o = xmalloc(size);
    memset(o, 0, size);
    o->type = type;
    o->size = size > UINT32_MAX ? UINT32_MAX : (uint32_t)size;
    o->next = heap;
    heap = o;
    heap_bytes += size;
    gc_since += size;
    return o;
}

static V cons(V a, V b) {
    Pair *p = alloc(T_PAIR, sizeof(Pair));
    p->car = a;
    p->cdr = b;
    return (V)p;
}

static V list2(V a, V b) { return cons(a, cons(b, NIL)); }
static V list3(V a, V b, V c) { return cons(a, cons(b, cons(c, NIL))); }

static V mkflo(double d) {
    Flonum *f = alloc(T_FLONUM, sizeof(Flonum));
    f->d = d;
    return (V)f;
}

static V mkstrn(const char *s, size_t n) {
    String *o = alloc(T_STRING, sizeof(String));
    o->len = n;
    o->cap = n + 1;
    o->s = xmalloc(o->cap);
    if (s) memcpy(o->s, s, n);
    else memset(o->s, ' ', n);
    o->s[n] = 0;
    gc_since += n;
    return (V)o;
}

static V mkstr(const char *s) { return mkstrn(s, strlen(s)); }

static void str_add(V str, const char *s, size_t n) {
    String *o = STR(str);
    if (o->len + n + 1 > o->cap) {
        o->cap = (o->len + n + 1) * 2;
        o->s = xrealloc(o->s, o->cap);
    }
    memcpy(o->s + o->len, s, n);
    o->len += n;
    o->s[o->len] = 0;
}

static V mkvec(size_t n, V fill) {
    Vector *v = alloc(T_VECTOR, sizeof(Vector) + n * sizeof(V));
    v->len = n;
    for (size_t i = 0; i < n; i++) v->v[i] = fill;
    return (V)v;
}

static V mkbytes(size_t n, int fill) {
    Bytes *b = alloc(T_BYTEVECTOR, sizeof(Bytes) + n);
    b->len = n;
    memset(b->b, fill, n);
    return (V)b;
}

static V mkvalues(int n) {
    Values *v = alloc(T_VALUES, sizeof(Values) + n * sizeof(V));
    v->n = n;
    return (V)v;
}

static V mkprim(const char *name, PrimFn fn, int min, int max, int special) {
    Prim *p = alloc(T_PRIM, sizeof(Prim));
    p->name = name;
    p->fn = fn;
    p->min = min;
    p->max = max;
    p->special = special;
    return (V)p;
}

// --- symbols ---------------------------------------------------------------------------------

static Symbol **symtab;
static size_t nsyms, symcap;
static V *allsyms; // every symbol, interned or not: they are never freed
static size_t nall, allcap;

static uint32_t hash_bytes(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

static V new_symbol(V name, bool interned) {
    Symbol *s = xmalloc(sizeof(Symbol));
    memset(s, 0, sizeof(Symbol));
    s->h.type = T_SYMBOL;
    s->name = name;
    s->value = UNBOUND;
    s->syntax = FALSE;
    s->interned = interned;
    if (nall == allcap) {
        allcap = allcap ? allcap * 2 : 1024;
        allsyms = xrealloc(allsyms, allcap * sizeof(V));
    }
    allsyms[nall++] = (V)s;
    return (V)s;
}

static V intern_n(const char *name, size_t n) {
    if (nsyms * 2 >= symcap) {
        size_t ncap = symcap ? symcap * 2 : 1024;
        Symbol **nt = xmalloc(ncap * sizeof(*nt));
        memset(nt, 0, ncap * sizeof(*nt));
        for (size_t i = 0; i < symcap; i++)
            if (symtab[i]) {
                String *s = STR(symtab[i]->name);
                size_t j = hash_bytes(s->s, s->len) & (ncap - 1);
                while (nt[j]) j = (j + 1) & (ncap - 1);
                nt[j] = symtab[i];
            }
        free(symtab);
        symtab = nt;
        symcap = ncap;
    }
    size_t j = hash_bytes(name, n) & (symcap - 1);
    while (symtab[j]) {
        String *s = STR(symtab[j]->name);
        if (s->len == n && !memcmp(s->s, name, n)) return (V)symtab[j];
        j = (j + 1) & (symcap - 1);
    }
    bool was = gc_disabled;
    gc_disabled = true;
    V str = mkstrn(name, n);
    // symbol names live as long as the symbol: keep them off the heap list
    heap = ((Obj *)str)->next;
    heap_bytes -= ((Obj *)str)->size;
    gc_disabled = was;
    V sym = new_symbol(str, true);
    symtab[j] = (Symbol *)sym;
    nsyms++;
    return sym;
}

static V intern(const char *name) { return intern_n(name, strlen(name)); }

static const char *symname(V s) { return STR(SYM(s)->name)->s; }

static long gensym_count;

static V gensym(const char *prefix) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%s%ld", prefix, ++gensym_count);
    V str = mkstr(buf);
    heap = ((Obj *)str)->next;
    heap_bytes -= ((Obj *)str)->size;
    return new_symbol(str, false);
}

// --- the collector ---------------------------------------------------------------------------

static V *gc_roots[256];
static int ngc_roots;
#define PROTECT(v) (gc_roots[ngc_roots++] = &(v))
#define UNPROTECT(n)                                                                                          \
    do {                                                                                                       \
        for (int i_ = 0; i_ < (n); i_++) gc_roots[--ngc_roots] = NULL;                                         \
    } while (0)

static V *mark_stack;
static size_t nmark, markcap;

static void mark(V v) {
    if (!IS_PTR(v) || !v) return;
    Obj *o = (Obj *)v;
    if (o->mark || o->type == T_CONST) return;
    o->mark = 1;
    if (nmark == markcap) {
        markcap = markcap ? markcap * 2 : 4096;
        mark_stack = xrealloc(mark_stack, markcap * sizeof(V));
    }
    mark_stack[nmark++] = v;
}

static void mark_children(V v) {
    Obj *o = (Obj *)v;
    switch (o->type) {
    case T_PAIR: mark(CAR(v)); mark(CDR(v)); break;
    case T_SYMBOL: mark(SYM(v)->value); mark(SYM(v)->syntax); break;
    case T_VECTOR: for (size_t i = 0; i < VEC(v)->len; i++) mark(VEC(v)->v[i]); break;
    case T_CLOSURE: mark((V)((Closure *)v)->code); mark((V)((Closure *)v)->env); break;
    case T_CASE: mark(((CaseLambda *)v)->clauses); mark(((CaseLambda *)v)->name); break;
    case T_CODE: mark(((Code *)v)->consts); mark(((Code *)v)->name); mark(((Code *)v)->lines); break;
    case T_FRAME: {
        Frame *f = (Frame *)v;
        mark((V)f->up);
        for (int i = 0; i < f->n; i++) mark(f->slot[i]);
        break;
    }
    case T_CONT: for (size_t i = 0; i < ((Cont *)v)->n; i++) mark(((Cont *)v)->stack[i]); break;
    case T_PROMISE: mark(((Promise *)v)->box); break;
    case T_RECORD: {
        Record *r = (Record *)v;
        mark(r->rtd);
        for (int i = 0; i < r->n; i++) mark(r->f[i]);
        break;
    }
    case T_RTD: mark(((Rtd *)v)->name); mark(((Rtd *)v)->fields); break;
    case T_PORT: mark(((Port *)v)->name); break;
    case T_VALUES: for (int i = 0; i < ((Values *)v)->n; i++) mark(((Values *)v)->v[i]); break;
    case T_HASH: {
        Hash *h = (Hash *)v;
        for (size_t i = 0; i < h->cap; i++)
            if (h->keys[i]) {
                mark(h->keys[i]);
                mark(h->vals[i]);
            }
        break;
    }
    case T_ALIAS: mark(((Alias *)v)->base); mark(((Alias *)v)->scope); break;
    case T_MACRO: {
        Macro *m = (Macro *)v;
        mark(m->literals); mark(m->rules); mark(m->ellipsis); mark(m->scope); mark(m->name);
        break;
    }
    case T_SCOPE: {
        Scope *s = (Scope *)v;
        mark((V)s->up); mark(s->vars); mark(s->macros);
        break;
    }
    case T_ERROR: mark(((Error *)v)->kind); mark(((Error *)v)->message); mark(((Error *)v)->irritants); break;
    }
}

static void free_obj(Obj *o) {
    switch (o->type) {
    case T_STRING: free(((String *)o)->s); break;
    case T_CODE: free(((Code *)o)->ops); break;
    case T_PORT: {
        Port *p = (Port *)o;
        if ((p->flags & P_OPEN) && p->f && !(p->flags & P_NOCLOSE)) fclose(p->f);
        free(p->buf);
        break;
    }
    case T_HASH: free(((Hash *)o)->keys); free(((Hash *)o)->vals); break;
    }
    free(o);
}

static void vm_mark_roots(void);
static void mark_globals(void);

static void gc(void) {
    if (gc_disabled) return;
    for (size_t i = 0; i < nall; i++) mark_children(allsyms[i]);
    for (int i = 0; i < ngc_roots; i++) mark(*gc_roots[i]);
    vm_mark_roots();
    mark_globals();
    while (nmark) mark_children(mark_stack[--nmark]);
    Obj **pp = &heap;
    size_t live = 0;
    while (*pp) {
        Obj *o = *pp;
        if (o->mark) {
            o->mark = 0;
            live += o->size;
            pp = &o->next;
        } else {
            *pp = o->next;
            free_obj(o);
        }
    }
    heap_bytes = live;
    gc_since = 0;
    gc_threshold = live < (4 << 20) ? (8 << 20) : live * 2;
}

// --- numbers ---------------------------------------------------------------------------------
//
// An exact integer is a fixnum when it fits in 62 bits and a bignum otherwise
// (a sign and a magnitude in 32-bit limbs). Every operation on bignums ends in
// bnorm(), which turns a result that fits back into a fixnum.

#define IS_FLO(v) IS(v, T_FLONUM)
#define IS_BIG(v) IS(v, T_BIGNUM)
#define FLO(v) (((Flonum *)(v))->d)
#define BIG(v) ((Bignum *)(v))

static bool is_num(V v) { return IS_FIX(v) || IS_FLO(v) || IS_BIG(v); }
static bool is_exact_int(V v) { return IS_FIX(v) || IS_BIG(v); }

static Bignum *bnew(int n) {
    Bignum *b = alloc(T_BIGNUM, sizeof(Bignum) + (size_t)(n ? n : 1) * 4);
    b->n = n;
    b->sign = 1;
    return b;
}

static V bnorm(Bignum *b) {
    while (b->n && !b->d[b->n - 1]) b->n--;
    if (!b->n) return FIX(0);
    if (b->n <= 2) {
        uint64_t m = b->d[0] | (b->n == 2 ? (uint64_t)b->d[1] << 32 : 0);
        if (b->sign > 0 && m <= (uint64_t)FIX_MAX) return FIX((intptr_t)m);
        if (b->sign < 0 && m <= (uint64_t)FIX_MAX + 1) return FIX(-(intptr_t)(m - 1) - 1);
    }
    return (V)b;
}

static Bignum *from_u64(uint64_t m, int sign) {
    Bignum *b = bnew(2);
    b->d[0] = (uint32_t)m;
    b->d[1] = (uint32_t)(m >> 32);
    b->sign = sign;
    return b;
}

static V from_i64(int64_t x) {
    if (x >= FIX_MIN && x <= FIX_MAX) return FIX(x);
    return bnorm(from_u64(x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x, x < 0 ? -1 : 1));
}

static Bignum *tobig(V v) {
    if (IS_BIG(v)) return BIG(v);
    intptr_t x = FIXVAL(v);
    return from_u64(x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x, x < 0 ? -1 : 1);
}

static int mag_cmp(const Bignum *a, const Bignum *b) {
    int an = a->n, bn = b->n;
    while (an && !a->d[an - 1]) an--;
    while (bn && !b->d[bn - 1]) bn--;
    if (an != bn) return an < bn ? -1 : 1;
    for (int i = an - 1; i >= 0; i--)
        if (a->d[i] != b->d[i]) return a->d[i] < b->d[i] ? -1 : 1;
    return 0;
}

static Bignum *mag_add(const Bignum *a, const Bignum *b) {
    if (a->n < b->n) {
        const Bignum *t = a;
        a = b;
        b = t;
    }
    Bignum *r = bnew(a->n + 1);
    uint64_t c = 0;
    for (int i = 0; i < a->n; i++) {
        c += (uint64_t)a->d[i] + (i < b->n ? b->d[i] : 0);
        r->d[i] = (uint32_t)c;
        c >>= 32;
    }
    r->d[a->n] = (uint32_t)c;
    return r;
}

static Bignum *mag_sub(const Bignum *a, const Bignum *b) { // |a| >= |b|
    Bignum *r = bnew(a->n);
    int64_t c = 0;
    for (int i = 0; i < a->n; i++) {
        c += (int64_t)a->d[i] - (i < b->n ? b->d[i] : 0);
        r->d[i] = (uint32_t)c;
        c = c < 0 ? -1 : 0;
    }
    return r;
}

static V big_add(Bignum *a, Bignum *b, int bsign) {
    Bignum *r;
    if (a->sign == b->sign * bsign) {
        r = mag_add(a, b);
        r->sign = a->sign;
    } else if (mag_cmp(a, b) >= 0) {
        r = mag_sub(a, b);
        r->sign = a->sign;
    } else {
        r = mag_sub(b, a);
        r->sign = b->sign * bsign;
    }
    return bnorm(r);
}

static V big_mul(Bignum *a, Bignum *b) {
    Bignum *r = bnew(a->n + b->n);
    for (int i = 0; i < a->n; i++) {
        uint64_t c = 0;
        for (int j = 0; j < b->n; j++) {
            c += (uint64_t)a->d[i] * b->d[j] + r->d[i + j];
            r->d[i + j] = (uint32_t)c;
            c >>= 32;
        }
        r->d[i + b->n] = (uint32_t)c;
    }
    r->sign = a->sign * b->sign;
    return bnorm(r);
}

// divides the magnitude of a by d in place; returns the remainder
static uint32_t mag_div1(Bignum *a, uint32_t d) {
    uint64_t r = 0;
    for (int i = a->n - 1; i >= 0; i--) {
        r = (r << 32) | a->d[i];
        a->d[i] = (uint32_t)(r / d);
        r %= d;
    }
    return (uint32_t)r;
}

static Bignum *bcopy_(const Bignum *a, int extra) {
    Bignum *r = bnew(a->n + extra);
    memcpy(r->d, a->d, a->n * 4);
    r->sign = a->sign;
    return r;
}

// truncating division of bignums: *q and *r get the quotient and remainder
static void big_divmod(Bignum *a, Bignum *b, V *q, V *r) {
    int bn = b->n;
    while (bn && !b->d[bn - 1]) bn--;
    if (!bn) err("division by zero");
    if (bn == 1) {
        Bignum *qq = bcopy_(a, 0);
        uint32_t rem = mag_div1(qq, b->d[0]);
        qq->sign = a->sign * b->sign;
        if (q) *q = bnorm(qq);
        if (r) *r = from_i64(a->sign < 0 ? -(int64_t)rem : rem);
        return;
    }
    // shift and subtract, one bit at a time
    Bignum *qq = bnew(a->n), *rr = bnew(bn + 1);
    rr->n = bn + 1;
    for (int i = a->n * 32 - 1; i >= 0; i--) {
        uint32_t carry = (a->d[i / 32] >> (i % 32)) & 1;
        for (int k = 0; k < rr->n; k++) {
            uint32_t top = rr->d[k] >> 31;
            rr->d[k] = (rr->d[k] << 1) | carry;
            carry = top;
        }
        if (mag_cmp(rr, b) >= 0) {
            int64_t c = 0;
            for (int k = 0; k < rr->n; k++) {
                c += (int64_t)rr->d[k] - (k < b->n ? b->d[k] : 0);
                rr->d[k] = (uint32_t)c;
                c = c < 0 ? -1 : 0;
            }
            qq->d[i / 32] |= 1u << (i % 32);
        }
    }
    qq->sign = a->sign * b->sign;
    rr->sign = a->sign;
    if (q) *q = bnorm(qq);
    if (r) *r = bnorm(rr);
}

static double todouble(V v) {
    if (IS_FIX(v)) return (double)FIXVAL(v);
    if (IS_FLO(v)) return FLO(v);
    Bignum *b = BIG(v);
    double d = 0;
    for (int i = b->n - 1; i >= 0; i--) d = d * 4294967296.0 + b->d[i];
    return b->sign * d;
}

static V double_to_exact(double d, const char *who) {
    if (isnan(d) || isinf(d)) err("%s: no exact integer for %g", who, d);
    if (d != floor(d)) err("%s: %.17g is not an integer (exs has no exact fractions)", who, d);
    if (fabs(d) < 4e18) return from_i64((int64_t)d);
    int e;
    double m = frexp(fabs(d), &e); // d = m * 2^e, 0.5 <= m < 1
    int n = e / 32 + 2;
    Bignum *b = bnew(n);
    for (int i = n - 1; i >= 0; i--) {
        double scaled = ldexp(m, e - 32 * i);
        double limb = floor(scaled);
        if (limb >= 4294967296.0) limb = 4294967295.0;
        b->d[i] = (uint32_t)limb;
        m -= ldexp(limb, 32 * i - e);
    }
    b->sign = d < 0 ? -1 : 1;
    return bnorm(b);
}

static V num_add(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) {
        intptr_t r = FIXVAL(a) + FIXVAL(b);
        if (r >= FIX_MIN && r <= FIX_MAX) return FIX(r);
    } else if (IS_FLO(a) || IS_FLO(b))
        return mkflo(todouble(a) + todouble(b));
    return big_add(tobig(a), tobig(b), 1);
}

static V num_sub(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) {
        intptr_t r = FIXVAL(a) - FIXVAL(b);
        if (r >= FIX_MIN && r <= FIX_MAX) return FIX(r);
    } else if (IS_FLO(a) || IS_FLO(b))
        return mkflo(todouble(a) - todouble(b));
    return big_add(tobig(a), tobig(b), -1);
}

static V num_mul(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) {
        int64_t r;
        if (!__builtin_mul_overflow((int64_t)FIXVAL(a), (int64_t)FIXVAL(b), &r) && r >= FIX_MIN && r <= FIX_MAX)
            return FIX(r);
    } else if (IS_FLO(a) || IS_FLO(b))
        return mkflo(todouble(a) * todouble(b));
    return big_mul(tobig(a), tobig(b));
}

static int sign_of(V v) {
    if (IS_FIX(v)) return FIXVAL(v) > 0 ? 1 : FIXVAL(v) < 0 ? -1 : 0;
    if (IS_FLO(v)) return FLO(v) > 0 ? 1 : FLO(v) < 0 ? -1 : 0;
    return BIG(v)->sign;
}

static int num_cmp(V a, V b) {
    if (IS_FIX(a) && IS_FIX(b)) return FIXVAL(a) < FIXVAL(b) ? -1 : FIXVAL(a) > FIXVAL(b);
    if (IS_FLO(a) || IS_FLO(b)) {
        double x = todouble(a), y = todouble(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    Bignum *x = tobig(a), *y = tobig(b);
    if (x->sign != y->sign) return x->sign < y->sign ? -1 : 1;
    return x->sign * mag_cmp(x, y);
}

static bool num_is_zero(V v) { return IS_FIX(v) ? v == FIX(0) : IS_FLO(v) ? FLO(v) == 0 : false; }

// truncating quotient and remainder of integers (exact or integral doubles)
static void num_divmod(V a, V b, V *q, V *r) {
    if (IS_FLO(a) || IS_FLO(b)) {
        double x = todouble(a), y = todouble(b);
        if (y == 0) err("division by zero");
        if (q) *q = mkflo(trunc(x / y));
        if (r) *r = mkflo(fmod(x, y));
        return;
    }
    if (b == FIX(0)) err("division by zero");
    if (IS_FIX(a) && IS_FIX(b)) {
        if (q) *q = from_i64(FIXVAL(a) / FIXVAL(b));
        if (r) *r = FIX(FIXVAL(a) % FIXVAL(b));
        return;
    }
    big_divmod(tobig(a), tobig(b), q, r);
}

static V num_quotient(V a, V b) {
    V q;
    num_divmod(a, b, &q, NULL);
    return q;
}

static V num_remainder(V a, V b) {
    V r;
    num_divmod(a, b, NULL, &r);
    return r;
}

static V num_modulo(V a, V b) {
    V r = num_remainder(a, b);
    if (!num_is_zero(r) && sign_of(r) != sign_of(b)) r = num_add(r, b);
    return r;
}

static V num_div(V a, V b) {
    if (is_exact_int(a) && is_exact_int(b)) {
        if (b == FIX(0)) err("/: division by zero");
        V q, r;
        num_divmod(a, b, &q, &r);
        if (r == FIX(0)) return q;
    }
    return mkflo(todouble(a) / todouble(b));
}

static V num_neg(V a) { return num_sub(FIX(0), a); }

static V num_expt(V a, V b) {
    if (is_exact_int(a) && is_exact_int(b) && sign_of(b) >= 0) {
        V r = FIX(1);
        if (!IS_FIX(b)) {
            if (a == FIX(0) || a == FIX(1)) return a;
            err("expt: exponent too large");
        }
        intptr_t n = FIXVAL(b);
        while (n) {
            if (n & 1) r = num_mul(r, a);
            n >>= 1;
            if (n) a = num_mul(a, a);
        }
        return r;
    }
    if (is_exact_int(a) && is_exact_int(b)) return mkflo(pow(todouble(a), todouble(b)));
    return mkflo(pow(todouble(a), todouble(b)));
}

static V num_gcd(V a, V b) {
    if (sign_of(a) < 0) a = num_neg(a);
    if (sign_of(b) < 0) b = num_neg(b);
    while (!num_is_zero(b)) {
        V t = num_remainder(a, b);
        a = b;
        b = t;
    }
    return a;
}

static V exact_isqrt(V n, V *rest) {
    if (sign_of(n) < 0) err("exact-integer-sqrt: negative argument");
    double d = sqrt(todouble(n));
    V x;
    if (isinf(d)) {
        // 2^(bits/2) is above the root; Newton's method comes down from there
        x = num_expt(FIX(2), FIX(BIG(n)->n * 16 + 1));
    } else
        x = double_to_exact(floor(d), "exact-integer-sqrt");
    if (x == FIX(0)) {
        if (rest) *rest = n;
        return FIX(0);
    }
    for (;;) { // x = (x + n/x) / 2 until it stops decreasing
        V y = num_quotient(num_add(x, num_quotient(n, x)), FIX(2));
        if (num_cmp(y, x) >= 0) break;
        x = y;
    }
    while (num_cmp(num_mul(x, x), n) > 0) x = num_sub(x, FIX(1));
    while (num_cmp(num_mul(num_add(x, FIX(1)), num_add(x, FIX(1))), n) <= 0) x = num_add(x, FIX(1));
    if (rest) *rest = num_sub(n, num_mul(x, x));
    return x;
}

static void flo_to_str(double d, char *buf, size_t size) {
    if (isnan(d)) {
        snprintf(buf, size, "+nan.0");
        return;
    }
    if (isinf(d)) {
        snprintf(buf, size, d > 0 ? "+inf.0" : "-inf.0");
        return;
    }
    for (int prec = 15; prec <= 17; prec++) { // the shortest that reads back the same
        snprintf(buf, size, "%.*g", prec, d);
        if (strtod(buf, NULL) == d) break;
    }
    char *e = strchr(buf, 'e');
    if (e) { // 1e+21 is written 1e21, 1e-07 is 1e-7
        char *d = e + 1, *s = e + 1;
        if (*s == '+') s++;
        else if (*s == '-') *d++ = *s++;
        while (*s == '0' && s[1]) s++;
        memmove(d, s, strlen(s) + 1);
    }
    if (!strpbrk(buf, ".en")) strncat(buf, ".0", size - strlen(buf) - 1);
}

// appends the digits of an exact integer in a radix to a string
static void int_to_str(V v, int radix, V out) {
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    char tmp[80];
    if (IS_FIX(v)) {
        intptr_t x = FIXVAL(v);
        uint64_t m = x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
        int i = sizeof(tmp);
        tmp[--i] = 0;
        do {
            tmp[--i] = digits[m % radix];
            m /= radix;
        } while (m);
        if (x < 0) tmp[--i] = '-';
        str_add(out, tmp + i, strlen(tmp + i));
        return;
    }
    Bignum *b = bcopy_(BIG(v), 0);
    size_t cap = b->n * 33 + 2, i = cap;
    char *s = xmalloc(cap);
    // peel off as many digits at a time as fit in a limb
    uint32_t chunk = radix;
    int per = 1;
    while ((uint64_t)chunk * radix <= 0xFFFFFFFFu) {
        chunk *= radix;
        per++;
    }
    for (;;) {
        uint32_t r = mag_div1(b, chunk);
        while (b->n && !b->d[b->n - 1]) b->n--;
        for (int k = 0; k < per; k++) {
            s[--i] = digits[r % radix];
            r /= radix;
            if (!b->n && !r) break;
        }
        if (!b->n) break;
    }
    if (BIG(v)->sign < 0) s[--i] = '-';
    str_add(out, s + i, cap - i);
    free(s);
}

// parses a number; returns 0 when the text is not one
static V parse_number(const char *s, size_t n, int radix) {
    bool exact = false, inexact = false;
    while (n >= 2 && s[0] == '#') {
        char c = tolower((unsigned char)s[1]);
        if (c == 'x') radix = 16;
        else if (c == 'b') radix = 2;
        else if (c == 'o') radix = 8;
        else if (c == 'd') radix = 10;
        else if (c == 'e') exact = true;
        else if (c == 'i') inexact = true;
        else return 0;
        s += 2;
        n -= 2;
    }
    if (!n) return 0;
    char buf[256];
    if (n >= sizeof(buf)) {
        // a long literal can only be an integer
    } else {
        memcpy(buf, s, n);
        buf[n] = 0;
        if (!strcmp(buf, "+inf.0")) return mkflo(INFINITY);
        if (!strcmp(buf, "-inf.0")) return mkflo(-INFINITY);
        if (!strcmp(buf, "+nan.0") || !strcmp(buf, "-nan.0")) return mkflo(NAN);
    }
    size_t i = 0;
    int sign = 1;
    if (s[0] == '+' || s[0] == '-') {
        sign = s[0] == '-' ? -1 : 1;
        i = 1;
    }
    if (i == n) return 0;
    // an integer?
    size_t j = i;
    V acc = FIX(0);
    bool digits = false;
    for (; j < n; j++) {
        int c = tolower((unsigned char)s[j]), d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else break;
        if (d >= radix) break;
        acc = num_add(num_mul(acc, FIX(radix)), FIX(d));
        digits = true;
    }
    if (j == n && digits) {
        if (sign < 0) acc = num_neg(acc);
        return inexact ? mkflo(todouble(acc)) : acc;
    }
    // a fraction: a/b
    if (digits && j < n && s[j] == '/') {
        V den = parse_number(s + j + 1, n - j - 1, radix);
        if (!den || !is_exact_int(den) || sign_of(den) <= 0) return 0;
        if (sign < 0) acc = num_neg(acc);
        V r = num_div(acc, den);
        return exact && IS_FLO(r) ? 0 : inexact ? mkflo(todouble(r)) : r;
    }
    // a decimal
    if (radix != 10 || n >= sizeof(buf)) return 0;
    bool seen_digit = false, seen_dot = false, seen_e = false;
    for (j = i; j < n; j++) {
        char c = s[j];
        if (isdigit((unsigned char)c)) seen_digit = true;
        else if (c == '.' && !seen_dot && !seen_e) seen_dot = true;
        else if ((c == 'e' || c == 'E') && seen_digit && !seen_e) {
            seen_e = true;
            if (j + 1 < n && (s[j + 1] == '+' || s[j + 1] == '-')) j++;
            if (j + 1 >= n) return 0;
        } else
            return 0;
    }
    if (!seen_digit) return 0;
    double d = strtod(buf, NULL);
    if (exact) return double_to_exact(d, "#e");
    return mkflo(d);
}

// --- ports -----------------------------------------------------------------------------------

static V cur_in, cur_out, cur_err;

static V mkport(int flags, FILE *f, const char *name) {
    Port *p = alloc(T_PORT, sizeof(Port));
    p->flags = flags | P_OPEN;
    p->f = f;
    p->line = 1;
    p->ahead = p->ahead2 = -2;
    p->name = name ? mkstr(name) : FALSE;
    return (V)p;
}

static V mkstrport_in(const char *s, size_t n) {
    Port *p = (Port *)mkport(P_IN | P_STRING, NULL, NULL);
    p->buf = xmalloc(n + 1);
    memcpy(p->buf, s, n);
    p->len = n;
    p->cap = n + 1;
    return (V)p;
}

static int port_getc(V port) {
    Port *p = (Port *)port;
    int c;
    if (p->ahead != -2) {
        c = p->ahead;
        p->ahead = p->ahead2;
        p->ahead2 = -2;
    } else if (!(p->flags & P_OPEN))
        return EOF;
    else if (p->flags & P_STRING)
        c = p->pos < p->len ? (unsigned char)p->buf[p->pos++] : EOF;
    else {
        if (port == cur_in || p->f == stdin) fflush(stdout);
        c = getc(p->f);
    }
    if (c == '\n') p->line++;
    return c;
}

static void port_ungetc(V port, int c) {
    Port *p = (Port *)port;
    if (c == '\n') p->line--;
    p->ahead2 = p->ahead;
    p->ahead = c;
}

static int port_peek(V port) {
    int c = port_getc(port);
    port_ungetc(port, c);
    return c;
}

static void port_write(V port, const char *s, size_t n) {
    Port *p = (Port *)port;
    if (!(p->flags & P_OPEN)) err("write: the port is closed");
    if (p->flags & P_STRING) {
        if (p->len + n + 1 > p->cap) {
            p->cap = (p->len + n + 1) * 2;
            p->buf = xrealloc(p->buf, p->cap);
        }
        memcpy(p->buf + p->len, s, n);
        p->len += n;
    } else {
        fwrite(s, 1, n, p->f);
        if (p->f == stderr) fflush(stderr);
    }
}

static void port_puts(V port, const char *s) { port_write(port, s, strlen(s)); }

static void port_printf(V port, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    port_write(port, buf, n < (int)sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}

// writes a character as UTF-8
static void port_putchar(V port, int c) {
    char b[4];
    int n;
    if (c < 0x80) b[0] = c, n = 1;
    else if (c < 0x800) b[0] = 0xC0 | c >> 6, b[1] = 0x80 | (c & 63), n = 2;
    else if (c < 0x10000) b[0] = 0xE0 | c >> 12, b[1] = 0x80 | (c >> 6 & 63), b[2] = 0x80 | (c & 63), n = 3;
    else
        b[0] = 0xF0 | c >> 18, b[1] = 0x80 | (c >> 12 & 63), b[2] = 0x80 | (c >> 6 & 63), b[3] = 0x80 | (c & 63),
        n = 4;
    port_write(port, b, n);
}

// --- the reader ------------------------------------------------------------------------------

static V S_quote, S_quasiquote, S_unquote, S_unquote_splicing, S_dot;
static V read_datum(V port);

static _Noreturn void read_err(V port, const char *fmt, ...) {
    char buf[400], msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    snprintf(msg, sizeof(msg), "read: line %d: %s", ((Port *)port)->line, buf);
    raise_error(S_read_error, mkstr(msg), NIL);
    abort();
}

static bool is_delim(int c) {
    return c == EOF || isspace(c) || c == '(' || c == ')' || c == '[' || c == ']' || c == '"' || c == ';';
}

// skips white space and comments; returns the next character without reading it
static int skip_space(V port) {
    for (;;) {
        int c = port_getc(port);
        if (c == EOF) return EOF;
        if (isspace(c)) continue;
        if (c == ';') {
            while ((c = port_getc(port)) != EOF && c != '\n') {
            }
            continue;
        }
        if (c == '#') {
            int d = port_getc(port);
            if (d == '|') {
                int depth = 1, prev = 0;
                while (depth) {
                    c = port_getc(port);
                    if (c == EOF) read_err(port, "a #| comment is not closed");
                    if (prev == '|' && c == '#') depth--, c = 0;
                    else if (prev == '#' && c == '|') depth++, c = 0;
                    prev = c;
                }
                continue;
            }
            if (d == ';') {
                read_datum(port);
                continue;
            }
            port_ungetc(port, d);
            port_ungetc(port, '#');
            return '#';
        }
        port_ungetc(port, c);
        return c;
    }
}

static char *tok_buf;
static size_t tok_cap;

static size_t read_token(V port, int first) {
    size_t n = 0;
    if (first >= 0) {
        if (!tok_cap) tok_buf = xmalloc(tok_cap = 256);
        tok_buf[n++] = first;
    }
    for (;;) {
        int c = port_getc(port);
        if (is_delim(c)) {
            port_ungetc(port, c);
            break;
        }
        if (n + 2 >= tok_cap) tok_buf = xrealloc(tok_buf, tok_cap = tok_cap ? tok_cap * 2 : 256);
        tok_buf[n++] = c;
    }
    if (!tok_cap) tok_buf = xmalloc(tok_cap = 256);
    tok_buf[n] = 0;
    return n;
}

static V read_list(V port, int close) {
    V head = NIL, tail = NIL; // the collector does not run while reading
    for (;;) {
        int c = skip_space(port);
        if (c == EOF) read_err(port, "a list is not closed");
        if (c == ')' || c == ']') {
            port_getc(port);
            if (c != close) read_err(port, "'%c' closes a list opened with '%c'", c, close == ')' ? '(' : '[');
            break;
        }
        if (c == '.') {
            port_getc(port);
            int d = port_peek(port);
            if (is_delim(d)) {
                if (head == NIL) read_err(port, "nothing before '.' in a list");
                CDR(tail) = read_datum(port);
                c = skip_space(port);
                if (c != close) read_err(port, "more than one datum after '.' in a list");
                port_getc(port);
                break;
            }
            port_ungetc(port, '.');
        }
        V x = read_datum(port);
        V cell = cons(x, NIL);
        if (head == NIL) head = cell;
        else CDR(tail) = cell;
        tail = cell;
    }
    return head;
}

static const struct { const char *name; int c; } char_names[] = {
    {"space", ' '}, {"newline", '\n'}, {"tab", '\t'}, {"nul", 0}, {"null", 0}, {"return", '\r'},
    {"linefeed", '\n'}, {"alarm", 7}, {"backspace", 8}, {"delete", 127}, {"escape", 27}, {"altmode", 27},
    {"rubout", 127}, {"page", 12},
};

static int utf8_decode(const char *s, size_t n, size_t *used) {
    unsigned char c = s[0];
    int len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if ((size_t)len > n) len = 1;
    int cp = len == 1 ? c : len == 2 ? c & 31 : len == 3 ? c & 15 : c & 7;
    for (int i = 1; i < len; i++) cp = cp << 6 | (s[i] & 63);
    *used = len;
    return cp;
}

static V read_hash(V port) {
    int c = port_getc(port);
    if (c == '(') return read_list(port, ')'); // turned into a vector by the caller
    if (c == '\\') {
        int first = port_getc(port);
        if (first == EOF) read_err(port, "end of input after #\\");
        size_t n = read_token(port, first);
        if (n == 1) return MKCHAR((unsigned char)tok_buf[0]);
        size_t used;
        int cp = utf8_decode(tok_buf, n, &used);
        if (used == n) return MKCHAR(cp);
        for (size_t i = 0; i < sizeof(char_names) / sizeof(char_names[0]); i++)
            if (!strcmp(tok_buf, char_names[i].name)) return MKCHAR(char_names[i].c);
        if ((tok_buf[0] == 'x' || tok_buf[0] == 'U' || tok_buf[0] == 'u') && n > 1) {
            char *end;
            long v = strtol(tok_buf + 1, &end, 16);
            if (!*end) return MKCHAR(v);
        }
        read_err(port, "unknown character #\\%s", tok_buf);
    }
    if (c == 'u') { // #u8(
        size_t n = read_token(port, 'u');
        if (strcmp(tok_buf, "u8") || port_getc(port) != '(') read_err(port, "bad #u8 syntax");
        V l = read_list(port, ')');
        size_t len = 0;
        for (V x = l; IS_PAIR(x); x = CDR(x)) len++;
        V b = mkbytes(len, 0);
        size_t i = 0;
        for (V x = l; IS_PAIR(x); x = CDR(x), i++) {
            if (!IS_FIX(CAR(x)) || FIXVAL(CAR(x)) < 0 || FIXVAL(CAR(x)) > 255) read_err(port, "a bytevector holds bytes");
            ((Bytes *)b)->b[i] = FIXVAL(CAR(x));
        }
        (void)n;
        return b;
    }
    if (c == '!') {
        read_token(port, -1);
        if (!strcmp(tok_buf, "eof")) return EOFV;
        if (!strcmp(tok_buf, "default")) return DEFAULT;
        if (!strcmp(tok_buf, "unspecific")) return UNSPEC;
        return NULL; // #!fold-case and the like: ignored
    }
    size_t n = read_token(port, c);
    if (!strcmp(tok_buf, "t") || !strcmp(tok_buf, "true")) return TRUE;
    if (!strcmp(tok_buf, "f") || !strcmp(tok_buf, "false")) return FALSE;
    char *num = xmalloc(n + 2);
    num[0] = '#';
    memcpy(num + 1, tok_buf, n + 1);
    V v = parse_number(num, n + 1, 10);
    free(num);
    if (v) return v;
    read_err(port, "unknown syntax #%s", tok_buf);
}


static V read_string(V port) {
    V s = mkstrn("", 0);
    for (;;) {
        int c = port_getc(port);
        if (c == EOF) read_err(port, "a string is not closed");
        if (c == '"') break;
        if (c == '\\') {
            c = port_getc(port);
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'a': c = 7; break;
            case 'b': c = 8; break;
            case '0': c = 0; break;
            case 'e': c = 27; break;
            case 'x': case 'X': {
                char hex[16];
                int k = 0;
                while ((c = port_getc(port)) != ';' && c != EOF && k < 15) hex[k++] = c;
                hex[k] = 0;
                char b[4];
                long cp = strtol(hex, NULL, 16);
                if (cp < 0x80) {
                    b[0] = cp;
                    str_add(s, b, 1);
                } else {
                    V tmp = mkport(P_OUT | P_STRING, NULL, NULL);
                    port_putchar(tmp, cp);
                    str_add(s, ((Port *)tmp)->buf, ((Port *)tmp)->len);
                }
                continue;
            }
            case '\n': case ' ': case '\t': {
                // a line continuation: \ at the end of a line skips the next line's indent
                while (c == ' ' || c == '\t') c = port_getc(port);
                if (c != '\n') {
                    port_ungetc(port, c);
                    continue;
                }
                while ((c = port_getc(port)) == ' ' || c == '\t') {
                }
                port_ungetc(port, c);
                continue;
            }
            default: break;
            }
        }
        char ch = c;
        str_add(s, &ch, 1);
    }
    return s;
}

static V read_datum(V port) {
    for (;;) {
        int c = skip_space(port);
        if (c == EOF) return EOFV;
        if (c == '#') {
            port_getc(port);
            V v = read_hash(port);
            if (!v) continue;
            if (IS_PAIR(v) || v == NIL) {
                // #( ... ): a vector, unless read_hash read something else that is a list
                size_t len = 0;
                for (V x = v; IS_PAIR(x); x = CDR(x)) len++;
                V vec = mkvec(len, FALSE);
                size_t i = 0;
                for (V x = v; IS_PAIR(x); x = CDR(x)) VEC(vec)->v[i++] = CAR(x);
                return vec;
            }
            return v;
        }
        port_getc(port);
        switch (c) {
        case '(': return read_list(port, ')');
        case '[': return read_list(port, ']');
        case ')': case ']': read_err(port, "unexpected '%c'", c);
        case '\'': return list2(S_quote, read_datum(port));
        case '`': return list2(S_quasiquote, read_datum(port));
        case ',':
            if (port_peek(port) == '@') {
                port_getc(port);
                return list2(S_unquote_splicing, read_datum(port));
            }
            return list2(S_unquote, read_datum(port));
        case '"': return read_string(port);
        case '|': {
            V s = mkstrn("", 0);
            for (;;) {
                int d = port_getc(port);
                if (d == EOF) read_err(port, "a |symbol| is not closed");
                if (d == '|') break;
                if (d == '\\') d = port_getc(port);
                char ch = d;
                str_add(s, &ch, 1);
            }
            return intern_n(STR(s)->s, STR(s)->len);
        }
        default: {
            size_t n = read_token(port, c);
            V num = parse_number(tok_buf, n, 10);
            if (num) return num;
            if (n == 1 && tok_buf[0] == '.') read_err(port, "unexpected '.'");
            return intern_n(tok_buf, n);
        }
        }
    }
}

// --- the printer -----------------------------------------------------------------------------

static void print(V port, V v, bool write);

static bool sym_needs_bars(const char *s) {
    if (!*s) return true;
    if (parse_number(s, strlen(s), 10)) return true;
    for (const char *p = s; *p; p++)
        if (is_delim((unsigned char)*p) || *p == '|' || *p == '\'' || *p == '`' || *p == ',' ||
            (*p == '#' && p == s) || (unsigned char)*p < 32)
            return true;
    return false;
}

static void print_string(V port, V s, bool write) {
    String *o = STR(s);
    if (!write) {
        port_write(port, o->s, o->len);
        return;
    }
    port_write(port, "\"", 1);
    size_t start = 0;
    for (size_t i = 0; i < o->len; i++) {
        unsigned char c = o->s[i];
        const char *esc = c == '"' ? "\\\"" : c == '\\' ? "\\\\" : c == '\n' ? "\\n" : c == '\t' ? "\\t" : c == '\r' ? "\\r" : 0;
        char hex[8];
        if (!esc && (c < 32 || c == 127)) {
            snprintf(hex, sizeof(hex), "\\x%x;", c);
            esc = hex;
        }
        if (esc) {
            port_write(port, o->s + start, i - start);
            port_puts(port, esc);
            start = i + 1;
        }
    }
    port_write(port, o->s + start, o->len - start);
    port_write(port, "\"", 1);
}

static const char *proc_name(V v);

static void print(V port, V v, bool write) {
    char buf[64];
    if (IS_FIX(v)) {
        snprintf(buf, sizeof(buf), "%ld", (long)FIXVAL(v));
        port_puts(port, buf);
        return;
    }
    if (IS_CHAR(v)) {
        int c = CHARVAL(v);
        if (!write) {
            port_putchar(port, c);
            return;
        }
        port_puts(port, "#\\");
        for (size_t i = 0; i < sizeof(char_names) / sizeof(char_names[0]); i++)
            if (char_names[i].c == c && i != 4 && i != 6 && i != 11 && i != 12) {
                port_puts(port, char_names[i].name);
                return;
            }
        if (c < 32) port_printf(port, "x%x", c);
        else port_putchar(port, c);
        return;
    }
    if (v == NIL) port_puts(port, "()");
    else if (v == TRUE) port_puts(port, "#t");
    else if (v == FALSE) port_puts(port, "#f");
    else if (v == EOFV) port_puts(port, "#<eof>");
    else if (v == UNSPEC) port_puts(port, "#<unspecified>");
    else if (v == UNDEF) port_puts(port, "#<undefined>");
    else if (v == DEFAULT) port_puts(port, "#<default>");
    else if (v == UNBOUND) port_puts(port, "#<unbound>");
    else
        switch (TYPE(v)) {
        case T_PAIR: {
            V h = CAR(v);
            if ((h == S_quote || h == S_quasiquote || h == S_unquote || h == S_unquote_splicing) && IS_PAIR(CDR(v)) &&
                CDDR(v) == NIL) {
                port_puts(port, h == S_quote ? "'" : h == S_quasiquote ? "`" : h == S_unquote ? "," : ",@");
                print(port, CADR(v), write);
                return;
            }
            port_puts(port, "(");
            for (;;) {
                print(port, CAR(v), write);
                v = CDR(v);
                if (!IS_PAIR(v)) break;
                port_puts(port, " ");
            }
            if (v != NIL) {
                port_puts(port, " . ");
                print(port, v, write);
            }
            port_puts(port, ")");
            break;
        }
        case T_SYMBOL:
            if (write && sym_needs_bars(symname(v))) {
                port_puts(port, "|");
                port_puts(port, symname(v));
                port_puts(port, "|");
            } else
                port_puts(port, symname(v));
            break;
        case T_STRING: print_string(port, v, write); break;
        case T_FLONUM: flo_to_str(FLO(v), buf, sizeof(buf)); port_puts(port, buf); break;
        case T_BIGNUM: {
            V s = mkstrn("", 0);
            int_to_str(v, 10, s);
            port_write(port, STR(s)->s, STR(s)->len);
            break;
        }
        case T_VECTOR:
            port_puts(port, "#(");
            for (size_t i = 0; i < VEC(v)->len; i++) {
                if (i) port_puts(port, " ");
                print(port, VEC(v)->v[i], write);
            }
            port_puts(port, ")");
            break;
        case T_BYTEVECTOR:
            port_puts(port, "#u8(");
            for (size_t i = 0; i < ((Bytes *)v)->len; i++) port_printf(port, i ? " %d" : "%d", ((Bytes *)v)->b[i]);
            port_puts(port, ")");
            break;
        case T_PRIM: case T_CLOSURE: case T_CASE: {
            const char *name = proc_name(v);
            if (name) port_printf(port, "#<procedure %s>", name);
            else port_puts(port, "#<procedure>");
            break;
        }
        case T_CONT: port_puts(port, "#<continuation>"); break;
        case T_PROMISE: port_puts(port, "#<promise>"); break;
        case T_RECORD: {
            Record *r = (Record *)v;
            Rtd *t = (Rtd *)r->rtd;
            const char *name = symname(t->name);
            size_t nl = strlen(name);
            if (nl > 2 && name[0] == '<' && name[nl - 1] == '>') port_printf(port, "#<%.*s", (int)nl - 2, name + 1);
            else port_printf(port, "#<%s", name);
            for (int i = 0; i < r->n; i++) {
                port_puts(port, " ");
                print(port, r->f[i], write);
            }
            port_puts(port, ">");
            break;
        }
        case T_RTD: port_printf(port, "#<record-type %s>", symname(((Rtd *)v)->name)); break;
        case T_PORT: port_puts(port, "#<port>"); break;
        case T_VALUES:
            for (int i = 0; i < ((Values *)v)->n; i++) {
                if (i) port_puts(port, " ");
                print(port, ((Values *)v)->v[i], write);
            }
            break;
        case T_HASH: port_printf(port, "#<hash-table %zu>", ((Hash *)v)->count); break;
        case T_ALIAS: print(port, ((Alias *)v)->base, write); break;
        case T_MACRO: port_puts(port, "#<macro>"); break;
        case T_ERROR: {
            Error *e = (Error *)v;
            port_puts(port, "#<error ");
            print(port, e->message, true);
            for (V x = e->irritants; IS_PAIR(x); x = CDR(x)) {
                port_puts(port, " ");
                print(port, CAR(x), true);
            }
            port_puts(port, ">");
            break;
        }
        case T_ENV: port_puts(port, "#<environment>"); break;
        default: port_puts(port, "#<object>"); break;
        }
}

// --- the compiler ----------------------------------------------------------------------------
//
// comp() turns one expression into bytecode. Local variables live in frames
// (a lambda's parameters and internal defines, or a let's variables), so a
// reference compiles to "frame d up, slot i". Globals live in their symbols.
// Macros expand while compiling; identifiers a macro brings in are aliases,
// which look themselves up where the macro was defined.

enum {
    OP_CONST, OP_LREF, OP_LREFC, OP_LSET, OP_GREF, OP_GSET, OP_GDEF, OP_PUSH, OP_FRAME, OP_CALL, OP_TCALL,
    OP_RET, OP_JMP, OP_JMPF, OP_JMPT, OP_CLOSURE, OP_ENTER, OP_LEAVE, OP_HALT, OP_UNSPEC, OP_LREF0,
    OP_CAR, OP_CDR, OP_CONS, OP_ADD, OP_SUB, OP_LT, OP_NUMEQ, OP_EQ, OP_NULLP, OP_PAIRP, OP_NOT,
    OP_GT, OP_LE, OP_GE,
};
static const char *op_names[] = {
    "const", "lref", "lref-checked", "lset", "gref", "gset", "gdef", "push", "frame", "call", "tail-call",
    "return", "jump", "jump-if-false", "jump-if-true", "closure", "enter", "leave", "halt", "unspecified", "lref0",
    "car", "cdr", "cons", "add", "sub", "lt", "num-eq", "eq", "null?", "pair?", "not", "gt", "le", "ge",
};
static const int op_args[] = {1, 2, 3, 2, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 2, 0, 0, 0, 1,
                              1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

enum {
    SF_NONE, SF_QUOTE, SF_QUASIQUOTE, SF_LAMBDA, SF_DEFINE, SF_SET, SF_IF, SF_BEGIN, SF_LET, SF_LETSTAR, SF_LETREC,
    SF_LETRECSTAR, SF_COND, SF_CASE, SF_AND, SF_OR, SF_WHEN, SF_UNLESS, SF_DO, SF_DEFINE_SYNTAX, SF_LET_SYNTAX,
    SF_LETREC_SYNTAX, SF_SYNTAX_RULES, SF_DELAY, SF_DELAY_FORCE, SF_CONS_STREAM, SF_CASE_LAMBDA, SF_IMPORT,
    SF_INCLUDE, SF_COND_EXPAND, SF_DEFINE_RECORD, SF_DEFINE_VALUES, SF_UNQUOTE, SF_UNQUOTE_SPLICING,
    SF_NAMED_LAMBDA, SF_FLUID_LET, SF_DEFINE_LIBRARY, SF_MAKE_PARAM_SYNTAX, SF_COUNT
};
static const char *sf_names[SF_COUNT] = {
    [SF_QUOTE] = "quote", [SF_QUASIQUOTE] = "quasiquote", [SF_LAMBDA] = "lambda", [SF_DEFINE] = "define",
    [SF_SET] = "set!", [SF_IF] = "if", [SF_BEGIN] = "begin", [SF_LET] = "let", [SF_LETSTAR] = "let*",
    [SF_LETREC] = "letrec", [SF_LETRECSTAR] = "letrec*", [SF_COND] = "cond", [SF_CASE] = "case", [SF_AND] = "and",
    [SF_OR] = "or", [SF_WHEN] = "when", [SF_UNLESS] = "unless", [SF_DO] = "do",
    [SF_DEFINE_SYNTAX] = "define-syntax", [SF_LET_SYNTAX] = "let-syntax", [SF_LETREC_SYNTAX] = "letrec-syntax",
    [SF_SYNTAX_RULES] = "syntax-rules", [SF_DELAY] = "delay", [SF_DELAY_FORCE] = "delay-force",
    [SF_CONS_STREAM] = "cons-stream", [SF_CASE_LAMBDA] = "case-lambda", [SF_IMPORT] = "import",
    [SF_INCLUDE] = "include", [SF_COND_EXPAND] = "cond-expand", [SF_DEFINE_RECORD] = "define-record-type",
    [SF_DEFINE_VALUES] = "define-values", [SF_UNQUOTE] = "unquote", [SF_UNQUOTE_SPLICING] = "unquote-splicing",
    [SF_NAMED_LAMBDA] = "named-lambda", [SF_FLUID_LET] = "fluid-let", [SF_DEFINE_LIBRARY] = "define-library",
};
static V K[SF_COUNT]; // a hidden keyword for each special form, for code the compiler writes itself

static Obj quote_marker_o = {T_CONST}, ellipsis_tag_o = {T_CONST};
#define QUOTE_MARK (&quote_marker_o) // (QUOTE_MARK x) is x, quoted
#define ELLIPSIS_TAG (&ellipsis_tag_o)
static V S_ellipsis, S_underscore, S_else, S_arrow, S_define, S_lambda;
static V P_cons, P_list, P_append, P_list_to_vector, P_memv, P_make_promise, P_make_lazy, P_make_case,
    P_make_rtd, P_make_record, P_record_is, P_record_ref, P_record_set, P_call_with_values, P_values_list,
    P_dynamic_wind;

static bool compiling_library; // the built-in library: left out of backtraces

typedef struct {
    int32_t *ops;
    int n, cap;
    V consts; // newest first
    int nconsts;
} CB;

static int emit(CB *cb, int32_t op) {
    if (cb->n == cb->cap) {
        cb->cap = cb->cap ? cb->cap * 2 : 32;
        cb->ops = xrealloc(cb->ops, cb->cap * sizeof(int32_t));
    }
    cb->ops[cb->n] = op;
    return cb->n++;
}

static int add_const(CB *cb, V v) {
    int i = cb->nconsts - 1;
    if (!IS_PTR(v) || IS_SYM(v) || IS(v, T_PRIM) || TYPE(v) == T_CONST)
        for (V l = cb->consts; l != NIL; l = CDR(l), i--)
            if (CAR(l) == v) return i;
    cb->consts = cons(v, cb->consts);
    return cb->nconsts++;
}

static void emit_const(CB *cb, V v) {
    emit(cb, OP_CONST);
    emit(cb, add_const(cb, v));
}

static Code *finish(CB *cb, int nreq, int rest, int nslots, V name) {
    Code *c = alloc(T_CODE, sizeof(Code));
    c->ops = cb->ops;
    c->nops = cb->n;
    c->nreq = nreq;
    c->rest = rest;
    c->nslots = nslots;
    c->consts = mkvec(cb->nconsts, FALSE);
    int i = cb->nconsts;
    for (V l = cb->consts; l != NIL; l = CDR(l)) VEC(c->consts)->v[--i] = CAR(l);
    c->name = name;
    c->lines = FALSE;
    c->h.flags = compiling_library;
    cb->ops = NULL;
    return c;
}

static bool is_ident(V v) { return IS_SYM(v) || IS(v, T_ALIAS); }

static V strip_id(V v) {
    while (IS(v, T_ALIAS)) v = ((Alias *)v)->base;
    return v;
}

// syntax->datum: the form with every alias turned back into its symbol
static V strip(V v) {
    if (IS(v, T_ALIAS)) return strip_id(v);
    if (IS_PAIR(v)) {
        V a = strip(CAR(v)), d = strip(CDR(v));
        if (a == CAR(v) && d == CDR(v)) return v;
        return cons(a, d);
    }
    if (IS(v, T_VECTOR)) {
        V copy = 0;
        for (size_t i = 0; i < VEC(v)->len; i++) {
            V e = strip(VEC(v)->v[i]);
            if (e != VEC(v)->v[i] && !copy) {
                copy = mkvec(VEC(v)->len, FALSE);
                memcpy(VEC(copy)->v, VEC(v)->v, VEC(v)->len * sizeof(V));
            }
            if (copy) VEC(copy)->v[i] = e;
        }
        return copy ? copy : v;
    }
    return v;
}

static Scope *new_scope(Scope *up, bool runtime) {
    Scope *s = alloc(T_SCOPE, sizeof(Scope));
    s->up = up;
    s->vars = NIL;
    s->macros = NIL;
    s->runtime = runtime;
    return s;
}

// adds a variable to the end of a scope; returns its slot
static int scope_add(Scope *s, V id) {
    int i = 0;
    V *p = &s->vars;
    while (*p != NIL) {
        if (CAR(CAR(*p)) == id) return i; // defined twice in one body: the same slot
        p = &CDR(*p);
        i++;
    }
    *p = cons(cons(id, FALSE), NIL); // (id . checked?)
    return i;
}

static int scope_size(Scope *s) {
    int n = 0;
    for (V l = s->vars; l != NIL; l = CDR(l)) n++;
    return n;
}

enum { R_GLOBAL, R_LOCAL, R_MACRO };
typedef struct {
    int kind, idx;
    bool checked;
    Scope *where;
    V sym, macro;
} Ref;

static Ref resolve(V id, Scope *sc) {
    Ref r = {0};
    for (Scope *s = sc; s; s = s->up) {
        int i = 0;
        for (V l = s->vars; l != NIL; l = CDR(l), i++)
            if (CAR(CAR(l)) == id) {
                r.kind = R_LOCAL;
                r.where = s;
                r.idx = i;
                r.checked = CDR(CAR(l)) == TRUE;
                return r;
            }
        for (V l = s->macros; l != NIL; l = CDR(l))
            if (CAR(CAR(l)) == id) {
                r.kind = R_MACRO;
                r.macro = CDR(CAR(l));
                return r;
            }
    }
    if (IS(id, T_ALIAS)) return resolve(((Alias *)id)->base, (Scope *)((Alias *)id)->scope);
    r.kind = R_GLOBAL;
    r.sym = id;
    if (SYM(id)->syntax != FALSE) {
        r.kind = R_MACRO;
        r.macro = SYM(id)->syntax;
    }
    return r;
}

static int depth_to(Scope *from, Scope *to) {
    int d = 0;
    for (Scope *s = from; s; s = s->up) {
        if (s == to) return d;
        if (s->runtime) d++;
    }
    err("a macro refers to a variable outside its scope");
}

static bool at_toplevel(Scope *sc) {
    for (Scope *s = sc; s; s = s->up)
        if (s->runtime) return false;
    return true;
}

// the special form an expression's head names, if any
static int special_of(V head, Scope *sc, V *macro) {
    *macro = 0;
    if (!is_ident(head)) return SF_NONE;
    Ref r = resolve(head, sc);
    if (r.kind == R_LOCAL) return SF_NONE;
    if (r.kind == R_MACRO) {
        *macro = r.macro;
        return SF_NONE;
    }
    return SYM(r.sym)->special;
}

static long list_length(V l) {
    long n = 0;
    for (; IS_PAIR(l); l = CDR(l)) n++;
    return l == NIL ? n : -1;
}

static _Noreturn void syntax_err(const char *what, V form) {
    char buf[200];
    snprintf(buf, sizeof(buf), "syntax error: %s", what);
    raise_error(S_error, mkstr(buf), cons(strip(form), NIL));
    abort();
}

static V expand_macro(V macro, V form, Scope *sc);
static void comp(CB *cb, V x, Scope *sc, bool tail);
static void comp_body(CB *cb, V body, Scope *sc, bool tail);
static V comp_lambda_code(V params, V body, Scope *sc, V name);
static V compile_toplevel(V x, V name);
static V include_file(V name, V form);

static V name_hint = 0; // set by define, taken by the lambda it names
static int comp_depth;

static void comp_seq(CB *cb, V body, Scope *sc, bool tail) {
    if (body == NIL) {
        emit(cb, OP_UNSPEC);
        if (tail) emit(cb, OP_RET);
        return;
    }
    for (; IS_PAIR(body); body = CDR(body)) comp(cb, CAR(body), sc, tail && CDR(body) == NIL);
}

static void comp_ref(CB *cb, V id, Scope *sc) {
    Ref r = resolve(id, sc);
    if (r.kind == R_MACRO || (r.kind == R_GLOBAL && SYM(r.sym)->special))
        syntax_err("a syntax keyword is used as a variable", id);
    if (r.kind == R_LOCAL) {
        int d = depth_to(sc, r.where);
        if (r.checked) {
            emit(cb, OP_LREFC);
            emit(cb, d);
            emit(cb, r.idx);
            emit(cb, add_const(cb, strip_id(id)));
        } else if (d == 0) {
            emit(cb, OP_LREF0);
            emit(cb, r.idx);
        } else {
            emit(cb, OP_LREF);
            emit(cb, d);
            emit(cb, r.idx);
        }
    } else {
        emit(cb, OP_GREF);
        emit(cb, add_const(cb, r.sym));
    }
}

static void comp_set(CB *cb, V id, Scope *sc) { // stores the accumulator
    Ref r = resolve(id, sc);
    if (r.kind == R_MACRO) syntax_err("set! of a syntax keyword", id);
    if (r.kind == R_LOCAL) {
        emit(cb, OP_LSET);
        emit(cb, depth_to(sc, r.where));
        emit(cb, r.idx);
    } else {
        emit(cb, OP_GSET);
        emit(cb, add_const(cb, r.sym));
    }
}

// a call of a known procedure object with arguments already in the form (args are expressions)
static void comp_call(CB *cb, V fn_expr, V args, Scope *sc, bool tail) {
    int frame = -1, n = 0;
    if (!tail) {
        emit(cb, OP_FRAME);
        frame = emit(cb, 0);
    }
    for (V a = args; IS_PAIR(a); a = CDR(a), n++) {
        comp(cb, CAR(a), sc, false);
        emit(cb, OP_PUSH);
    }
    comp(cb, fn_expr, sc, false);
    emit(cb, tail ? OP_TCALL : OP_CALL);
    emit(cb, n);
    if (!tail) cb->ops[frame] = cb->n;
}

// inline primitives: (car x) and friends become one instruction while the global is the builtin
static int inline_op(V head, int argc) {
    static const struct { const char *name; int op, argc; } tab[] = {
        {"car", OP_CAR, 1}, {"cdr", OP_CDR, 1}, {"cons", OP_CONS, 2}, {"+", OP_ADD, 2}, {"-", OP_SUB, 2},
        {"<", OP_LT, 2}, {">", OP_GT, 2}, {"<=", OP_LE, 2}, {">=", OP_GE, 2}, {"=", OP_NUMEQ, 2},
        {"eq?", OP_EQ, 2}, {"null?", OP_NULLP, 1}, {"pair?", OP_PAIRP, 1}, {"not", OP_NOT, 1},
    };
    const char *name = symname(head);
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
        if (tab[i].argc == argc && !strcmp(tab[i].name, name)) return tab[i].op;
    return -1;
}

static bool inline_ok; // turned on once the builtins are in place

static void comp_app(CB *cb, V x, Scope *sc, bool tail) {
    V head = CAR(x);
    long argc = list_length(CDR(x));
    if (argc < 0) syntax_err("a call with a dotted argument list", x);
    if (inline_ok && is_ident(head) && argc <= 2) {
        Ref r = resolve(head, sc);
        if (r.kind == R_GLOBAL && IS(SYM(r.sym)->value, T_PRIM) && ((Prim *)SYM(r.sym)->value)->special == -1) {
            int op = inline_op(r.sym, (int)argc);
            if (op >= 0) {
                // the instruction checks the global still holds the builtin, else it calls it
                if (argc == 2) {
                    comp(cb, CADR(x), sc, false);
                    emit(cb, OP_PUSH);
                    comp(cb, CADDR(x), sc, false);
                } else
                    comp(cb, CADR(x), sc, false);
                emit(cb, op);
                emit(cb, add_const(cb, r.sym));
                if (tail) emit(cb, OP_RET);
                return;
            }
        }
    }
    comp_call(cb, head, CDR(x), sc, tail);
}

// --- quasiquote

static V qq(V x, int depth) {
    if (IS(x, T_VECTOR)) {
        V l = NIL;
        for (size_t i = VEC(x)->len; i-- > 0;) l = cons(VEC(x)->v[i], l);
        return list2(P_list_to_vector, qq(l, depth));
    }
    if (!IS_PAIR(x)) return list2(QUOTE_MARK, x);
    V h = strip_id(CAR(x));
    if (h == S_unquote && IS_PAIR(CDR(x))) {
        if (depth == 1) return CADR(x);
        return list3(P_list, list2(QUOTE_MARK, S_unquote), qq(CADR(x), depth - 1));
    }
    if (h == S_quasiquote && IS_PAIR(CDR(x)))
        return list3(P_list, list2(QUOTE_MARK, S_quasiquote), qq(CADR(x), depth + 1));
    if (IS_PAIR(CAR(x)) && strip_id(CAR(CAR(x))) == S_unquote_splicing && depth == 1) {
        V rest = qq(CDR(x), depth);
        return list3(P_append, CADR(CAR(x)), rest);
    }
    return list3(P_cons, qq(CAR(x), depth), qq(CDR(x), depth));
}

// --- bodies: internal definitions become slots of the body's frame

static V S_begin;

static V append_list(V a, V b) {
    if (a == NIL) return b;
    return cons(CAR(a), append_list(CDR(a), b));
}

// expands the forms of a body until their heads are not macros; splices begins;
// adds every defined name to the scope. Returns a list of items: (define-marker id expr) or expr.
static Obj define_marker_o = {T_CONST};
#define DEFINE_MARK (&define_marker_o)

static V define_parts(V x, V *value) { // (define (f . args) body...) and (define f expr)
    if (!IS_PAIR(CDR(x))) syntax_err("bad define", x);
    V target = CADR(x);
    if (IS_PAIR(target)) {
        // (define ((f a) b) ...) is (define (f a) (lambda (b) ...))
        V body = CDDR(x);
        while (IS_PAIR(CAR(target))) {
            body = cons(cons(K[SF_LAMBDA], cons(CDR(target), body)), NIL);
            target = CAR(target);
        }
        *value = cons(K[SF_NAMED_LAMBDA], cons(cons(CAR(target), CDR(target)), body));
        return CAR(target);
    }
    if (!is_ident(target)) syntax_err("define of a non-identifier", x);
    if (CDDR(x) == NIL) *value = UNSPEC;
    else if (!IS_PAIR(CDDR(x)) || CDR(CDDR(x)) != NIL) syntax_err("bad define", x);
    else *value = CADDR(x);
    return target;
}

static V make_macro(V spec, Scope *sc, V name);
static V comp_define_record(V x);
static V comp_define_values(V x);
static V cond_expand(V x);

static void scan_body(V body, Scope *sc, V *items_head, V **items_tail) {
    for (; IS_PAIR(body); body = CDR(body)) {
        V x = CAR(body);
        for (;;) {
            if (!IS_PAIR(x)) break;
            V macro;
            int sf = special_of(CAR(x), sc, &macro);
            if (macro) {
                x = expand_macro(macro, x, sc);
                continue;
            }
            if (sf == SF_BEGIN) {
                scan_body(CDR(x), sc, items_head, items_tail);
                x = 0;
                break;
            }
            if (sf == SF_DEFINE) {
                V value, id = define_parts(x, &value);
                int i = scope_add(sc, id);
                (void)i;
                x = list3(DEFINE_MARK, id, value);
                break;
            }
            if (sf == SF_DEFINE_RECORD) {
                x = comp_define_record(x);
                continue;
            }
            if (sf == SF_DEFINE_VALUES) {
                x = comp_define_values(x);
                continue;
            }
            if (sf == SF_COND_EXPAND) {
                x = cond_expand(x);
                continue;
            }
            if (sf == SF_DEFINE_SYNTAX) {
                if (list_length(x) != 3 || !is_ident(CADR(x))) syntax_err("bad define-syntax", x);
                sc->macros = cons(cons(CADR(x), make_macro(CADDR(x), sc, CADR(x))), sc->macros);
                x = 0;
                break;
            }
            break;
        }
        if (!x) continue;
        **items_tail = cons(x, NIL);
        *items_tail = &CDR(**items_tail);
    }
}

// compiles a body in a runtime scope whose frame already holds its parameters
static void comp_body(CB *cb, V body, Scope *sc, bool tail) {
    if (body == NIL) syntax_err("an empty body", body);
    V items = NIL, *tail_p = &items;
    int before = scope_size(sc);
    scan_body(body, sc, &items, &tail_p);
    // the slots defines added are read checked: they may be used before they are set
    int i = 0;
    for (V l = sc->vars; l != NIL; l = CDR(l), i++)
        if (i >= before) CDR(CAR(l)) = TRUE;
    if (items == NIL) {
        emit(cb, OP_UNSPEC);
        if (tail) emit(cb, OP_RET);
        return;
    }
    for (V l = items; l != NIL; l = CDR(l)) {
        V x = CAR(l);
        bool last = CDR(l) == NIL;
        if (IS_PAIR(x) && CAR(x) == DEFINE_MARK) {
            V id = CADR(x);
            if (IS_PAIR(CADDR(x)) && CAR(CADDR(x)) == K[SF_NAMED_LAMBDA]) name_hint = strip_id(id);
            comp(cb, CADDR(x), sc, false);
            Ref r = resolve(id, sc);
            emit(cb, OP_LSET);
            emit(cb, depth_to(sc, r.where));
            emit(cb, r.idx);
            if (last) {
                emit(cb, OP_UNSPEC);
                if (tail) emit(cb, OP_RET);
            }
        } else
            comp(cb, x, sc, tail && last);
    }
}

// --- lambda

static void parse_params(V params, Scope *s, int *nreq, int *rest, V form) {
    *nreq = 0;
    *rest = 0;
    for (; IS_PAIR(params); params = CDR(params)) {
        if (!is_ident(CAR(params))) syntax_err("a parameter is not an identifier", form);
        scope_add(s, CAR(params));
        (*nreq)++;
    }
    if (params != NIL) {
        if (!is_ident(params)) syntax_err("a parameter is not an identifier", form);
        scope_add(s, params);
        *rest = 1;
    }
}

static V comp_lambda_code(V params, V body, Scope *sc, V name) {
    CB cb = {0};
    cb.consts = NIL;
    Scope *s = new_scope(sc, true);
    int nreq, rest;
    parse_params(params, s, &nreq, &rest, params);
    comp_body(&cb, body, s, true);
    return (V)finish(&cb, nreq, rest, scope_size(s), name);
}

static void comp_lambda(CB *cb, V x, Scope *sc, bool named) {
    if (!IS_PAIR(CDR(x))) syntax_err("bad lambda", x);
    V name = name_hint ? name_hint : FALSE;
    name_hint = 0;
    V params = CADR(x);
    if (named) { // (named-lambda (name . params) body...)
        if (!IS_PAIR(params)) syntax_err("bad named-lambda", x);
        name = strip_id(CAR(params));
        params = CDR(params);
    }
    V code = comp_lambda_code(params, CDDR(x), sc, name);
    emit(cb, OP_CLOSURE);
    emit(cb, add_const(cb, code));
}

// --- let and friends

static void check_bindings(V b, V form) {
    for (; IS_PAIR(b); b = CDR(b))
        if (!IS_PAIR(CAR(b)) || !is_ident(CAR(CAR(b))) || (CDR(CAR(b)) != NIL && (!IS_PAIR(CDR(CAR(b))) || CDDR(CAR(b)) != NIL)))
            syntax_err("a bad binding", form);
    if (b != NIL) syntax_err("bad bindings", form);
}

static void comp_let(CB *cb, V x, Scope *sc, bool tail) {
    if (!IS_PAIR(CDR(x))) syntax_err("bad let", x);
    if (is_ident(CADR(x))) { // a named let: ((letrec ((name (lambda vars body...))) name) inits...)
        V name = CADR(x), bindings = CADDR(x), body = CDDDR(x);
        check_bindings(bindings, x);
        V vars = NIL, inits = NIL, *vt = &vars, *it = &inits;
        for (V b = bindings; IS_PAIR(b); b = CDR(b)) {
            *vt = cons(CAR(CAR(b)), NIL), vt = &CDR(*vt);
            *it = cons(CDR(CAR(b)) == NIL ? UNSPEC : CADR(CAR(b)), NIL), it = &CDR(*it);
        }
        V lam = cons(K[SF_NAMED_LAMBDA], cons(cons(name, vars), body));
        V rec = list3(K[SF_LETREC], cons(list2(name, lam), NIL), name);
        comp(cb, cons(rec, inits), sc, tail);
        return;
    }
    V bindings = CADR(x);
    check_bindings(bindings, x);
    int n = 0;
    for (V b = bindings; IS_PAIR(b); b = CDR(b), n++) {
        if (CDR(CAR(b)) == NIL) emit(cb, OP_UNSPEC);
        else comp(cb, CADR(CAR(b)), sc, false);
        emit(cb, OP_PUSH);
    }
    Scope *s = new_scope(sc, true);
    for (V b = bindings; IS_PAIR(b); b = CDR(b)) scope_add(s, CAR(CAR(b)));
    if (scope_size(s) != n) syntax_err("a variable is bound twice", x);
    emit(cb, OP_ENTER);
    emit(cb, n);
    int slots = emit(cb, 0);
    comp_body(cb, CDDR(x), s, tail);
    cb->ops[slots] = scope_size(s);
    if (!tail) emit(cb, OP_LEAVE);
}

static void comp_letrec(CB *cb, V x, Scope *sc, bool tail) {
    if (!IS_PAIR(CDR(x))) syntax_err("bad letrec", x);
    V bindings = CADR(x);
    check_bindings(bindings, x);
    Scope *s = new_scope(sc, true);
    for (V b = bindings; IS_PAIR(b); b = CDR(b)) scope_add(s, CAR(CAR(b)));
    for (V l = s->vars; l != NIL; l = CDR(l)) CDR(CAR(l)) = TRUE;
    emit(cb, OP_ENTER);
    emit(cb, 0);
    int slots = emit(cb, 0);
    int i = 0;
    for (V b = bindings; IS_PAIR(b); b = CDR(b), i++) {
        V init = CDR(CAR(b)) == NIL ? UNSPEC : CADR(CAR(b));
        if (IS_PAIR(init) && is_ident(CAR(init))) {
            V m;
            int sf = special_of(CAR(init), s, &m);
            if (sf == SF_LAMBDA || sf == SF_NAMED_LAMBDA) name_hint = strip_id(CAR(CAR(b)));
        }
        comp(cb, init, s, false);
        emit(cb, OP_LSET);
        emit(cb, 0);
        emit(cb, i);
    }
    comp_body(cb, CDDR(x), s, tail);
    cb->ops[slots] = scope_size(s);
    if (!tail) emit(cb, OP_LEAVE);
}

static void comp_letstar(CB *cb, V x, Scope *sc, bool tail) {
    if (!IS_PAIR(CDR(x))) syntax_err("bad let*", x);
    V bindings = CADR(x);
    check_bindings(bindings, x);
    if (bindings == NIL || CDR(bindings) == NIL) {
        comp_let(cb, cons(K[SF_LET], CDR(x)), sc, tail);
        return;
    }
    V inner = cons(K[SF_LETSTAR], cons(CDR(bindings), CDDR(x)));
    comp_let(cb, list3(K[SF_LET], cons(CAR(bindings), NIL), inner), sc, tail);
}

// --- conditionals

static void comp_if(CB *cb, V x, Scope *sc, bool tail) {
    long n = list_length(x);
    if (n != 3 && n != 4) syntax_err("bad if", x);
    comp(cb, CADR(x), sc, false);
    emit(cb, OP_JMPF);
    int jf = emit(cb, 0);
    comp(cb, CADDR(x), sc, tail);
    int jend = -1;
    if (!tail) {
        emit(cb, OP_JMP);
        jend = emit(cb, 0);
    }
    cb->ops[jf] = cb->n;
    if (n == 4) comp(cb, CAR(CDDDR(x)), sc, tail);
    else {
        emit(cb, OP_UNSPEC);
        if (tail) emit(cb, OP_RET);
    }
    if (jend >= 0) cb->ops[jend] = cb->n;
}

static void comp_andor(CB *cb, V x, Scope *sc, bool tail, bool is_and) {
    if (CDR(x) == NIL) {
        emit_const(cb, BOOL(is_and));
        if (tail) emit(cb, OP_RET);
        return;
    }
    int jumps[256], nj = 0;
    V l = CDR(x);
    for (; IS_PAIR(CDR(l)); l = CDR(l)) {
        comp(cb, CAR(l), sc, false);
        emit(cb, is_and ? OP_JMPF : OP_JMPT);
        if (nj == 256) syntax_err("too many clauses", x);
        jumps[nj++] = emit(cb, 0);
    }
    comp(cb, CAR(l), sc, tail);
    for (int i = 0; i < nj; i++) cb->ops[jumps[i]] = cb->n;
    if (tail && nj) emit(cb, OP_RET);
}

static void comp_cond(CB *cb, V clauses, Scope *sc, bool tail, V form) {
    if (clauses == NIL) {
        emit(cb, OP_UNSPEC);
        if (tail) emit(cb, OP_RET);
        return;
    }
    V c = CAR(clauses);
    if (!IS_PAIR(c)) syntax_err("bad cond clause", form);
    if (is_ident(CAR(c)) && strip_id(CAR(c)) == S_else && resolve(CAR(c), sc).kind != R_LOCAL) {
        comp_seq(cb, CDR(c), sc, tail);
        return;
    }
    comp(cb, CAR(c), sc, false);
    int jnext, jend = -1;
    if (CDR(c) == NIL) { // (test): the test's value
        emit(cb, OP_JMPF);
        jnext = emit(cb, 0);
        if (tail) emit(cb, OP_RET);
        else {
            emit(cb, OP_JMP);
            jend = emit(cb, 0);
        }
    } else if (is_ident(CADR(c)) && strip_id(CADR(c)) == S_arrow) { // (test => f)
        emit(cb, OP_JMPF);
        jnext = emit(cb, 0);
        int frame = -1;
        if (!tail) {
            emit(cb, OP_FRAME);
            frame = emit(cb, 0);
        }
        emit(cb, OP_PUSH);
        comp(cb, CADDR(c), sc, false);
        emit(cb, tail ? OP_TCALL : OP_CALL);
        emit(cb, 1);
        if (!tail) {
            cb->ops[frame] = cb->n;
            emit(cb, OP_JMP);
            jend = emit(cb, 0);
        }
    } else {
        emit(cb, OP_JMPF);
        jnext = emit(cb, 0);
        comp_seq(cb, CDR(c), sc, tail);
        if (!tail) {
            emit(cb, OP_JMP);
            jend = emit(cb, 0);
        }
    }
    cb->ops[jnext] = cb->n;
    comp_cond(cb, CDR(clauses), sc, tail, form);
    if (jend >= 0) cb->ops[jend] = cb->n;
}

static void comp_case(CB *cb, V x, Scope *sc, bool tail) {
    if (!IS_PAIR(CDR(x))) syntax_err("bad case", x);
    V tmp = gensym("case-key");
    V clauses = NIL, *t = &clauses;
    for (V l = CDDR(x); IS_PAIR(l); l = CDR(l)) {
        V c = CAR(l);
        if (!IS_PAIR(c)) syntax_err("bad case clause", x);
        V test;
        if (is_ident(CAR(c)) && strip_id(CAR(c)) == S_else) test = S_else;
        else test = list3(P_memv, tmp, list2(QUOTE_MARK, strip(CAR(c))));
        V body = CDR(c);
        if (IS_PAIR(body) && is_ident(CAR(body)) && strip_id(CAR(body)) == S_arrow && IS_PAIR(CDR(body)))
            body = cons(list2(CADR(body), tmp), NIL);
        *t = cons(cons(test, body), NIL);
        t = &CDR(*t);
    }
    comp_let(cb, list3(K[SF_LET], cons(list2(tmp, CADR(x)), NIL), cons(K[SF_COND], clauses)), sc, tail);
}

static void comp_do(CB *cb, V x, Scope *sc, bool tail) {
    // (do ((var init step)...) (test res...) body...) is a named let
    if (list_length(x) < 3 || !IS_PAIR(CADDR(x))) syntax_err("bad do", x);
    V loop = gensym("do-loop");
    V bindings = NIL, steps = NIL, *bt = &bindings, *st = &steps;
    for (V l = CADR(x); IS_PAIR(l); l = CDR(l)) {
        V b = CAR(l);
        if (!IS_PAIR(b) || !IS_PAIR(CDR(b))) syntax_err("bad do binding", x);
        *bt = cons(list2(CAR(b), CADR(b)), NIL), bt = &CDR(*bt);
        *st = cons(IS_PAIR(CDDR(b)) ? CADDR(b) : CAR(b), NIL), st = &CDR(*st);
    }
    V test = CAR(CADDR(x)), res = CDR(CADDR(x));
    V again = cons(loop, steps);
    V body = CDDDR(x);
    V step = body == NIL ? again : cons(K[SF_BEGIN], append_list(body, cons(again, NIL)));
    V done = res == NIL ? list2(QUOTE_MARK, UNSPEC) : cons(K[SF_BEGIN], res);
    V form = cons(K[SF_LET], cons(loop, cons(bindings, cons(cons(K[SF_IF], cons(test, list2(done, step))), NIL))));
    comp(cb, form, sc, tail);
}

// --- records and define-values, written as code for the compiler

static V comp_define_record(V x) {
    // (define-record-type <name> (ctor field...) pred (field accessor [modifier])...)
    if (list_length(x) < 3) syntax_err("bad define-record-type", x);
    V tname = CADR(x), ctor = CADDR(x), pred = CAR(CDDDR(x)), specs = CDR(CDDDR(x));
    V fields = NIL, *ft = &fields;
    int nf = 0;
    for (V l = specs; IS_PAIR(l); l = CDR(l), nf++) {
        V s = CAR(l);
        V f = IS_PAIR(s) ? CAR(s) : s;
        if (!is_ident(f)) syntax_err("bad record field", x);
        *ft = cons(f, NIL), ft = &CDR(*ft);
    }
    V fvec = mkvec(nf, FALSE);
    int i = 0;
    for (V l = fields; l != NIL; l = CDR(l)) VEC(fvec)->v[i++] = strip_id(CAR(l));
    V name = strip_id(IS_PAIR(tname) ? CAR(tname) : tname);
    if (IS_PAIR(tname)) tname = CAR(tname);
    V out = NIL, *ot = &out;
#define EMIT(form) (*ot = cons((form), NIL), ot = &CDR(*ot))
    EMIT(list3(K[SF_DEFINE], tname, list3(P_make_rtd, list2(QUOTE_MARK, name), list2(QUOTE_MARK, fvec))));
    if (ctor != FALSE) {
        V cname = ctor, cfields = fields;
        if (IS_PAIR(ctor)) {
            cname = CAR(ctor);
            cfields = CDR(ctor);
        }
        // (define (ctor f...) (%make-record rtd v0 v1 ...)) with #f for fields the constructor leaves out
        V args = NIL, *at = &args;
        for (V f = fields; f != NIL; f = CDR(f)) {
            V v = FALSE;
            for (V c = cfields; IS_PAIR(c); c = CDR(c))
                if (strip_id(CAR(c)) == strip_id(CAR(f))) v = CAR(c);
            *at = cons(v == FALSE ? list2(QUOTE_MARK, FALSE) : v, NIL), at = &CDR(*at);
        }
        for (V c = cfields; IS_PAIR(c); c = CDR(c)) {
            bool found = false;
            for (V f = fields; f != NIL; f = CDR(f))
                if (strip_id(CAR(c)) == strip_id(CAR(f))) found = true;
            if (!found) syntax_err("a constructor argument is not a field", x);
        }
        EMIT(list3(K[SF_DEFINE], cons(cname, cfields), cons(P_make_record, cons(tname, args))));
    }
    if (pred != FALSE) {
        V obj = gensym("obj");
        EMIT(list3(K[SF_DEFINE], list2(pred, obj), list3(P_record_is, obj, tname)));
    }
    i = 0;
    for (V l = specs; IS_PAIR(l); l = CDR(l), i++) {
        V s = CAR(l);
        if (!IS_PAIR(s)) continue;
        V r = gensym("rec"), v = gensym("val");
        if (IS_PAIR(CDR(s))) {
            V acc = CADR(s);
            EMIT(list3(K[SF_DEFINE], list2(acc, r),
                       cons(P_record_ref, cons(r, cons(tname, list2(FIX(i), list2(QUOTE_MARK, strip_id(acc))))))));
            if (IS_PAIR(CDDR(s))) {
                V mod = CADDR(s);
                EMIT(list3(K[SF_DEFINE], list3(mod, r, v),
                           cons(P_record_set, cons(r, cons(tname, cons(FIX(i), list2(v, list2(QUOTE_MARK, strip_id(mod)))))))));
            }
        }
    }
#undef EMIT
    return cons(K[SF_BEGIN], out);
}

static V comp_define_values(V x) {
    // (define-values formals expr): define each variable, then set them all from the values
    if (list_length(x) != 3) syntax_err("bad define-values", x);
    V formals = CADR(x), out = NIL, *ot = &out;
    V temps = NIL, *tt = &temps, sets = NIL, *st = &sets;
    V f = formals;
    for (; IS_PAIR(f); f = CDR(f)) {
        V t = gensym("v");
        *ot = cons(list2(K[SF_DEFINE], CAR(f)), NIL), ot = &CDR(*ot);
        *tt = cons(t, NIL), tt = &CDR(*tt);
        *st = cons(list3(K[SF_SET], CAR(f), t), NIL), st = &CDR(*st);
    }
    if (f != NIL) {
        V t = gensym("v");
        *ot = cons(list2(K[SF_DEFINE], f), NIL), ot = &CDR(*ot);
        *tt = t;
        *st = cons(list3(K[SF_SET], f, t), NIL);
    }
    V producer = cons(K[SF_LAMBDA], cons(NIL, cons(CADDR(x), NIL)));
    V consumer = cons(K[SF_LAMBDA], cons(temps, sets));
    *ot = cons(list3(P_call_with_values, producer, consumer), NIL);
    return cons(K[SF_BEGIN], out);
}

// --- cond-expand

static const char *features[] = {"r7rs", "exact-closed", "ratios-as-doubles", "exs", "scheme", "full-continuations",
                                 "tail-calls", "x86-64", 0};

static bool feature_true(V req) {
    req = strip(req);
    if (IS_SYM(req)) {
        if (req == S_else) return true;
        for (int i = 0; features[i]; i++)
            if (!strcmp(symname(req), features[i])) return true;
        return false;
    }
    if (!IS_PAIR(req) || !IS_SYM(CAR(req))) return false;
    const char *op = symname(CAR(req));
    if (!strcmp(op, "and")) {
        for (V l = CDR(req); IS_PAIR(l); l = CDR(l))
            if (!feature_true(CAR(l))) return false;
        return true;
    }
    if (!strcmp(op, "or")) {
        for (V l = CDR(req); IS_PAIR(l); l = CDR(l))
            if (feature_true(CAR(l))) return true;
        return false;
    }
    if (!strcmp(op, "not")) return IS_PAIR(CDR(req)) && !feature_true(CADR(req));
    if (!strcmp(op, "library")) { // (scheme ...) and (srfi ...) libraries are all built in
        V name = IS_PAIR(CDR(req)) ? CADR(req) : NIL;
        return IS_PAIR(name) && IS_SYM(CAR(name)) &&
               (!strcmp(symname(CAR(name)), "scheme") || !strcmp(symname(CAR(name)), "srfi"));
    }
    return false;
}

static V cond_expand(V x) {
    for (V l = CDR(x); IS_PAIR(l); l = CDR(l))
        if (IS_PAIR(CAR(l)) && feature_true(CAR(CAR(l)))) return cons(K[SF_BEGIN], CDR(CAR(l)));
    return cons(K[SF_BEGIN], NIL);
}

// --- the compiler's entry

static void comp(CB *cb, V x, Scope *sc, bool tail) {
    if (++comp_depth > 4000) {
        comp_depth = 0;
        err("the program is nested too deeply (or a macro expands forever)");
    }
    if (is_ident(x)) {
        comp_ref(cb, x, sc);
        if (tail) emit(cb, OP_RET);
        comp_depth--;
        return;
    }
    if (!IS_PAIR(x)) {
        if (x == NIL) syntax_err("() is not an expression (quote it: '())", x);
        emit_const(cb, x);
        if (tail) emit(cb, OP_RET);
        comp_depth--;
        return;
    }
    V head = CAR(x);
    if (head == QUOTE_MARK) {
        emit_const(cb, CADR(x));
        if (tail) emit(cb, OP_RET);
        comp_depth--;
        return;
    }
    V macro;
    int sf = special_of(head, sc, &macro);
    if (macro) {
        comp(cb, expand_macro(macro, x, sc), sc, tail);
        comp_depth--;
        return;
    }
    if (sf != SF_NAMED_LAMBDA && sf != SF_LAMBDA && sf != SF_DEFINE) name_hint = 0;
    switch (sf) {
    case SF_NONE: comp_app(cb, x, sc, tail); break;
    case SF_QUOTE:
        if (list_length(x) != 2) syntax_err("bad quote", x);
        emit_const(cb, strip(CADR(x)));
        if (tail) emit(cb, OP_RET);
        break;
    case SF_QUASIQUOTE:
        if (list_length(x) != 2) syntax_err("bad quasiquote", x);
        comp(cb, qq(CADR(x), 1), sc, tail);
        break;
    case SF_UNQUOTE: case SF_UNQUOTE_SPLICING: syntax_err("unquote outside a quasiquote", x);
    case SF_LAMBDA:
        comp_lambda(cb, x, sc, false);
        if (tail) emit(cb, OP_RET);
        break;
    case SF_NAMED_LAMBDA:
        comp_lambda(cb, x, sc, true);
        if (tail) emit(cb, OP_RET);
        break;
    case SF_DEFINE: {
        if (!at_toplevel(sc)) syntax_err("a define where an expression belongs", x);
        V value, id = define_parts(x, &value);
        V sym = strip_id(id);
        name_hint = sym;
        if (value == UNSPEC) emit(cb, OP_UNSPEC);
        else comp(cb, value, sc, false);
        name_hint = 0;
        emit(cb, OP_GDEF);
        emit(cb, add_const(cb, sym));
        SYM(sym)->syntax = FALSE;
        if (tail) emit(cb, OP_RET);
        break;
    }
    case SF_SET:
        if (list_length(x) != 3 || !is_ident(CADR(x))) syntax_err("bad set!", x);
        comp(cb, CADDR(x), sc, false);
        comp_set(cb, CADR(x), sc);
        if (tail) emit(cb, OP_RET);
        break;
    case SF_IF: comp_if(cb, x, sc, tail); break;
    case SF_BEGIN:
        if (at_toplevel(sc)) {
            // at the top, each form of a begin is a top-level form (and may define)
            if (CDR(x) == NIL) {
                emit(cb, OP_UNSPEC);
                if (tail) emit(cb, OP_RET);
            }
            for (V l = CDR(x); IS_PAIR(l); l = CDR(l)) comp(cb, CAR(l), sc, tail && CDR(l) == NIL);
        } else
            comp_seq(cb, CDR(x), sc, tail);
        break;
    case SF_LET: comp_let(cb, x, sc, tail); break;
    case SF_LETSTAR: comp_letstar(cb, x, sc, tail); break;
    case SF_LETREC: case SF_LETRECSTAR: comp_letrec(cb, x, sc, tail); break;
    case SF_COND: comp_cond(cb, CDR(x), sc, tail, x); break;
    case SF_CASE: comp_case(cb, x, sc, tail); break;
    case SF_AND: comp_andor(cb, x, sc, tail, true); break;
    case SF_OR: comp_andor(cb, x, sc, tail, false); break;
    case SF_WHEN: case SF_UNLESS: {
        if (list_length(x) < 2) syntax_err("bad when/unless", x);
        V body = cons(K[SF_BEGIN], CDDR(x));
        V test = CADR(x);
        V form = sf == SF_WHEN ? list3(K[SF_IF], test, body) : cons(K[SF_IF], list3(test, list2(QUOTE_MARK, UNSPEC), body));
        comp(cb, form, sc, tail);
        break;
    }
    case SF_DO: comp_do(cb, x, sc, tail); break;
    case SF_DEFINE_SYNTAX: {
        if (list_length(x) != 3 || !is_ident(CADR(x))) syntax_err("bad define-syntax", x);
        if (!at_toplevel(sc)) syntax_err("define-syntax where an expression belongs", x);
        V m = make_macro(CADDR(x), sc, CADR(x));
        if (sc) sc->macros = cons(cons(CADR(x), m), sc->macros);
        else SYM(strip_id(CADR(x)))->syntax = m;
        emit(cb, OP_UNSPEC);
        if (tail) emit(cb, OP_RET);
        break;
    }
    case SF_LET_SYNTAX: case SF_LETREC_SYNTAX: {
        if (list_length(x) < 2) syntax_err("bad let-syntax", x);
        bool top = at_toplevel(sc);
        Scope *s = new_scope(sc, !top);
        for (V b = CADR(x); IS_PAIR(b); b = CDR(b)) {
            if (!IS_PAIR(CAR(b)) || !is_ident(CAR(CAR(b))) || !IS_PAIR(CDR(CAR(b)))) syntax_err("bad let-syntax", x);
            V m = make_macro(CADR(CAR(b)), sf == SF_LETREC_SYNTAX ? s : sc, CAR(CAR(b)));
            s->macros = cons(cons(CAR(CAR(b)), m), s->macros);
        }
        if (top) {
            comp(cb, cons(K[SF_BEGIN], CDDR(x)), s, tail);
        } else {
            emit(cb, OP_ENTER);
            emit(cb, 0);
            int slots = emit(cb, 0);
            comp_body(cb, CDDR(x), s, tail);
            cb->ops[slots] = scope_size(s);
            if (!tail) emit(cb, OP_LEAVE);
        }
        break;
    }
    case SF_SYNTAX_RULES: syntax_err("syntax-rules outside define-syntax", x);
    case SF_DELAY: case SF_DELAY_FORCE: case SF_CONS_STREAM: {
        if (list_length(x) != (sf == SF_CONS_STREAM ? 3 : 2)) syntax_err("bad delay", x);
        V e = sf == SF_CONS_STREAM ? CADDR(x) : CADR(x);
        if (sf != SF_DELAY_FORCE) e = list2(P_make_promise, e);
        V p = list2(P_make_lazy, list3(K[SF_LAMBDA], NIL, e));
        comp(cb, sf == SF_CONS_STREAM ? list3(P_cons, CADR(x), p) : p, sc, tail);
        break;
    }
    case SF_CASE_LAMBDA: {
        V clauses = NIL, *t = &clauses;
        for (V l = CDR(x); IS_PAIR(l); l = CDR(l)) {
            if (!IS_PAIR(CAR(l))) syntax_err("bad case-lambda clause", x);
            *t = cons(cons(K[SF_LAMBDA], CAR(l)), NIL), t = &CDR(*t);
        }
        comp(cb, cons(P_make_case, clauses), sc, tail);
        break;
    }
    case SF_IMPORT: // every library is built in
        emit(cb, OP_UNSPEC);
        if (tail) emit(cb, OP_RET);
        break;
    case SF_INCLUDE: {
        V forms = NIL;
        for (V l = CDR(x); IS_PAIR(l); l = CDR(l)) forms = append_list(forms, include_file(CAR(l), x));
        comp(cb, cons(K[SF_BEGIN], forms), sc, tail);
        break;
    }
    case SF_COND_EXPAND: comp(cb, cond_expand(x), sc, tail); break;
    case SF_DEFINE_RECORD:
        if (!at_toplevel(sc)) syntax_err("define-record-type where an expression belongs", x);
        comp(cb, comp_define_record(x), sc, tail);
        break;
    case SF_DEFINE_VALUES:
        if (!at_toplevel(sc)) syntax_err("define-values where an expression belongs", x);
        comp(cb, comp_define_values(x), sc, tail);
        break;
    case SF_FLUID_LET: { // (fluid-let ((x v)...) body...): set, run, set back, also on escapes
        V bindings = CADR(x);
        check_bindings(bindings, x);
        V lets = NIL, swaps = NIL, *lt = &lets, *st = &swaps;
        V tmp = gensym("swap");
        for (V b = bindings; IS_PAIR(b); b = CDR(b)) {
            V t = gensym("fluid");
            *lt = cons(list2(t, CADR(CAR(b))), NIL), lt = &CDR(*lt);
            V swap = list3(K[SF_LET], cons(list2(tmp, CAR(CAR(b))), NIL),
                           list3(K[SF_BEGIN], list3(K[SF_SET], CAR(CAR(b)), t), list3(K[SF_SET], t, tmp)));
            *st = cons(swap, NIL), st = &CDR(*st);
        }
        V swapper = cons(K[SF_LAMBDA], cons(NIL, swaps));
        V body = cons(K[SF_LAMBDA], cons(NIL, CDDR(x)));
        comp(cb, list3(K[SF_LET], lets, cons(P_dynamic_wind, list3(swapper, body, swapper))), sc, tail);
        break;
    }
    case SF_DEFINE_LIBRARY: syntax_err("define-library is not supported (put the definitions at the top level)", x);
    default: syntax_err("unknown special form", x);
    }
    comp_depth--;
}

// compiles one top-level form into a procedure of no arguments
static V compile_toplevel(V x, V name) {
    CB cb = {0};
    cb.consts = NIL;
    comp_depth = 0;
    name_hint = 0;
    comp(&cb, x, NULL, true);
    return (V)finish(&cb, 0, 0, 0, name);
}

// --- syntax-rules --------------------------------------------------------------------------------

static V make_macro(V spec, Scope *sc, V name) {
    V m;
    if (is_ident(spec)) { // (define-syntax new old): another name for a macro
        Ref r = resolve(spec, sc);
        if (r.kind != R_MACRO) syntax_err("define-syntax of something that is not a macro", spec);
        return r.macro;
    }
    if (!IS_PAIR(spec) || !is_ident(CAR(spec)) || special_of(CAR(spec), sc, &m) != SF_SYNTAX_RULES)
        syntax_err("only syntax-rules macros are supported", spec);
    V rest = CDR(spec);
    V ellipsis = S_ellipsis;
    if (IS_PAIR(rest) && is_ident(CAR(rest))) { // (syntax-rules ::: (literals) rules...)
        ellipsis = CAR(rest);
        rest = CDR(rest);
    }
    if (!IS_PAIR(rest) || list_length(CAR(rest)) < 0) syntax_err("bad syntax-rules", spec);
    for (V r = CDR(rest); IS_PAIR(r); r = CDR(r))
        if (list_length(CAR(r)) != 2 || !IS_PAIR(CAR(CAR(r)))) syntax_err("bad syntax-rules rule", CAR(r));
    Macro *mac = alloc(T_MACRO, sizeof(Macro));
    mac->literals = CAR(rest);
    mac->rules = CDR(rest);
    mac->ellipsis = ellipsis;
    mac->scope = (V)sc;
    mac->name = strip_id(name);
    return (V)mac;
}

static bool is_ellipsis(Macro *m, V x) { return is_ident(x) && strip_id(x) == strip_id(m->ellipsis); }

static bool is_literal(Macro *m, V x) {
    for (V l = m->literals; IS_PAIR(l); l = CDR(l))
        if (CAR(l) == x) return true;
    return false;
}

static bool equal_p(V a, V b);

static void pattern_vars(Macro *m, V pat, V *out) {
    if (is_ident(pat)) {
        if (!is_literal(m, pat) && !is_ellipsis(m, pat) && strip_id(pat) != S_underscore) *out = cons(pat, *out);
    } else if (IS_PAIR(pat)) {
        pattern_vars(m, CAR(pat), out);
        pattern_vars(m, CDR(pat), out);
    } else if (IS(pat, T_VECTOR))
        for (size_t i = 0; i < VEC(pat)->len; i++) pattern_vars(m, VEC(pat)->v[i], out);
}

static V vec_to_list(V v) {
    V l = NIL;
    for (size_t i = VEC(v)->len; i-- > 0;) l = cons(VEC(v)->v[i], l);
    return l;
}

static V assq_(V key, V alist) {
    for (; IS_PAIR(alist); alist = CDR(alist))
        if (CAR(CAR(alist)) == key) return CAR(alist);
    return FALSE;
}

static bool match(Macro *m, V pat, V form, V *binds) {
    if (is_ident(pat)) {
        if (is_literal(m, pat)) return is_ident(form) && strip_id(form) == strip_id(pat);
        if (strip_id(pat) == S_underscore) return true;
        *binds = cons(cons(pat, form), *binds);
        return true;
    }
    if (IS_PAIR(pat)) {
        if (IS_PAIR(CDR(pat)) && is_ellipsis(m, CADR(pat))) {
            V after = CDDR(pat);
            long min = 0;
            for (V a = after; IS_PAIR(a); a = CDR(a)) min++;
            long avail = 0;
            for (V f = form; IS_PAIR(f); f = CDR(f)) avail++;
            long reps = avail - min;
            if (reps < 0) return false;
            V vars = NIL;
            pattern_vars(m, CAR(pat), &vars);
            V seqs = NIL; // per var: the list of its values, built backwards
            for (V v = vars; v != NIL; v = CDR(v)) seqs = cons(NIL, seqs);
            V f = form;
            for (long i = 0; i < reps; i++, f = CDR(f)) {
                V b = NIL;
                if (!match(m, CAR(pat), CAR(f), &b)) return false;
                V s = seqs;
                for (V v = vars; v != NIL; v = CDR(v), s = CDR(s)) CAR(s) = cons(CDR(assq_(CAR(v), b)), CAR(s));
            }
            V s = seqs;
            for (V v = vars; v != NIL; v = CDR(v), s = CDR(s)) {
                V rev = NIL;
                for (V e = CAR(s); e != NIL; e = CDR(e)) rev = cons(CAR(e), rev);
                *binds = cons(cons(CAR(v), cons(ELLIPSIS_TAG, rev)), *binds);
            }
            return match(m, after, f, binds);
        }
        if (!IS_PAIR(form)) return false;
        return match(m, CAR(pat), CAR(form), binds) && match(m, CDR(pat), CDR(form), binds);
    }
    if (pat == NIL) return form == NIL;
    if (IS(pat, T_VECTOR)) {
        if (!IS(form, T_VECTOR)) return false;
        return match(m, vec_to_list(pat), vec_to_list(form), binds);
    }
    return equal_p(strip(pat), strip(form));
}

static bool is_seq(V v) { return IS_PAIR(v) && CAR(v) == ELLIPSIS_TAG; }

static int seq_depth(V v) {
    if (!is_seq(v)) return 0;
    return 1 + (IS_PAIR(CDR(v)) ? seq_depth(CAR(CDR(v))) : 0);
}

// how many ellipses enclose the variable in the template
static int tmpl_depth(Macro *m, V t, V var, int d) {
    if (t == var) return d;
    if (IS_PAIR(t)) {
        if (is_ellipsis(m, CAR(t)) && IS_PAIR(CDR(t))) return -1; // (... ...) escapes
        int extra = 0;
        for (V r = CDR(t); IS_PAIR(r) && is_ellipsis(m, CAR(r)); r = CDR(r)) extra++;
        int a = tmpl_depth(m, CAR(t), var, d + extra);
        if (a >= 0) return a;
        V rest = CDR(t);
        while (IS_PAIR(rest) && is_ellipsis(m, CAR(rest))) rest = CDR(rest);
        return tmpl_depth(m, rest, var, d);
    }
    if (IS(t, T_VECTOR)) return tmpl_depth(m, vec_to_list(t), var, d);
    return -1;
}

static void tmpl_vars(Macro *m, V t, V binds, V *out) {
    if (is_ident(t)) {
        V b = assq_(t, binds);
        if (b != FALSE && assq_(t, *out) == FALSE) *out = cons(b, *out);
    } else if (IS_PAIR(t)) {
        tmpl_vars(m, CAR(t), binds, out);
        tmpl_vars(m, CDR(t), binds, out);
    } else if (IS(t, T_VECTOR))
        for (size_t i = 0; i < VEC(t)->len; i++) tmpl_vars(m, VEC(t)->v[i], binds, out);
}

static V instantiate(Macro *m, V t, V binds, V *renames, bool escaped);

static V instantiate_ellipsis(Macro *m, V sub, V binds, V *renames, int depth, V form) {
    V vars = NIL, iter = NIL;
    tmpl_vars(m, sub, binds, &vars);
    for (V l = vars; l != NIL; l = CDR(l)) {
        V b = CAR(l);
        if (is_seq(CDR(b)) && seq_depth(CDR(b)) > tmpl_depth(m, sub, CAR(b), 0)) iter = cons(b, iter);
    }
    if (iter == NIL) syntax_err("an ellipsis in a template follows no pattern variable", form);
    long n = -1;
    for (V l = iter; l != NIL; l = CDR(l)) {
        long len = list_length(CDR(CDR(CAR(l))));
        if (n >= 0 && len != n) syntax_err("pattern variables under one ellipsis matched different lengths", form);
        n = len;
    }
    V out = NIL, *ot = &out;
    for (long i = 0; i < n; i++) {
        V nb = binds;
        for (V l = iter; l != NIL; l = CDR(l)) {
            V seq = CDR(CDR(CAR(l)));
            for (long k = 0; k < i; k++) seq = CDR(seq);
            nb = cons(cons(CAR(CAR(l)), CAR(seq)), nb);
        }
        if (depth > 1) {
            V part = instantiate_ellipsis(m, sub, nb, renames, depth - 1, form);
            *ot = part;
            while (*ot != NIL) ot = &CDR(*ot);
        } else {
            *ot = cons(instantiate(m, sub, nb, renames, false), NIL);
            ot = &CDR(*ot);
        }
    }
    return out;
}

static V make_alias(V base, V scope) {
    Alias *a = alloc(T_ALIAS, sizeof(Alias));
    a->base = base;
    a->scope = scope;
    return (V)a;
}

static V instantiate(Macro *m, V t, V binds, V *renames, bool escaped) {
    if (is_ident(t)) {
        V b = assq_(t, binds);
        if (b != FALSE) {
            if (is_seq(CDR(b))) syntax_err("a pattern variable is used without its ellipsis", t);
            return CDR(b);
        }
        V r = assq_(t, *renames);
        if (r != FALSE) return CDR(r);
        V a = make_alias(t, m->scope);
        *renames = cons(cons(t, a), *renames);
        return a;
    }
    if (IS_PAIR(t)) {
        if (!escaped && is_ellipsis(m, CAR(t)) && IS_PAIR(CDR(t))) // (... template): ellipses are plain
            return instantiate(m, CADR(t), binds, renames, true);
        if (!escaped && IS_PAIR(CDR(t)) && is_ellipsis(m, CADR(t))) {
            int depth = 0;
            V rest = CDR(t);
            while (IS_PAIR(rest) && is_ellipsis(m, CAR(rest))) {
                depth++;
                rest = CDR(rest);
            }
            V items = instantiate_ellipsis(m, CAR(t), binds, renames, depth, t);
            V tail = instantiate(m, rest, binds, renames, escaped);
            if (items == NIL) return tail;
            V last = items;
            while (CDR(last) != NIL) last = CDR(last);
            CDR(last) = tail;
            return items;
        }
        return cons(instantiate(m, CAR(t), binds, renames, escaped), instantiate(m, CDR(t), binds, renames, escaped));
    }
    if (IS(t, T_VECTOR)) {
        V l = instantiate(m, vec_to_list(t), binds, renames, escaped);
        long n = list_length(l);
        V v = mkvec(n, FALSE);
        for (long i = 0; i < n; i++, l = CDR(l)) VEC(v)->v[i] = CAR(l);
        return v;
    }
    return t;
}

static V expand_macro(V macro, V form, Scope *sc) {
    (void)sc;
    Macro *m = (Macro *)macro;
    for (V r = m->rules; IS_PAIR(r); r = CDR(r)) {
        V pat = CAR(CAR(r)), tmpl = CADR(CAR(r));
        V binds = NIL;
        // the keyword position is not matched
        if (IS_PAIR(form) && match(m, CDR(pat), CDR(form), &binds)) {
            V renames = NIL;
            return instantiate(m, tmpl, binds, &renames, false);
        }
    }
    char buf[160];
    snprintf(buf, sizeof(buf), "no syntax-rules pattern of %s matches", m->name != FALSE && IS_SYM(m->name) ? symname(m->name) : "a macro");
    syntax_err(buf, form);
}

// --- the virtual machine -------------------------------------------------------------------------
//
// Registers: acc (the last value), env (the current frame), code and pc. A
// call pushes its arguments on the stack; a call that is not in tail position
// first pushes a return frame (code, pc, env). A tail call pushes none, so a
// loop written as a tail call runs in constant space.

enum { SP_NONE, SP_APPLY, SP_CALLCC, SP_VALUES, SP_CALL_WITH_VALUES, SP_EVAL, SP_LOAD, SP_INLINE = -1 };
enum { OP_APPLY_VALUES = 100 }; // only in the helper code below

static V *stk;
static size_t sp, stk_cap;
static V acc;
static Frame *env;
static Code *code;
static int pc;
static Code *halt_code, *cwv_code;
static V inline_prim[OP_GE + 1];
static jmp_buf *err_jmp;
static V pending_error;
static V S_raise, S_handlers;
static size_t max_stack = 8u << 20; // values: 64 MB

static void vm_mark_roots(void) {
    for (size_t i = 0; i < sp; i++) mark(stk[i]);
    mark(acc);
    mark((V)env);
    mark((V)code);
    mark(pending_error);
    mark((V)halt_code);
    mark((V)cwv_code);
    for (size_t i = 0; i < sizeof(inline_prim) / sizeof(inline_prim[0]); i++) mark(inline_prim[i]);
}

static void raise_error(V kind, V msg, V irritants) {
    Error *e = alloc(T_ERROR, sizeof(Error));
    e->kind = kind;
    e->message = msg;
    e->irritants = irritants;
    pending_error = (V)e;
    longjmp(*err_jmp, 1);
}

static inline void push(V v) {
    if (sp == stk_cap) {
        if (stk_cap >= max_stack) {
            sp = 0; // the stack is lost: unwind to the top level
            err("the stack overflowed (recursion too deep)");
        }
        stk_cap = stk_cap ? stk_cap * 2 : 65536;
        stk = xrealloc(stk, stk_cap * sizeof(V));
    }
    stk[sp++] = v;
}

static const char *proc_name(V v) {
    if (IS(v, T_PRIM)) return ((Prim *)v)->name;
    if (IS(v, T_CLOSURE)) {
        V n = ((Closure *)v)->code->name;
        return IS_SYM(n) ? symname(n) : NULL;
    }
    if (IS(v, T_CASE)) {
        V n = ((CaseLambda *)v)->name;
        return IS_SYM(n) ? symname(n) : NULL;
    }
    return NULL;
}

static _Noreturn void arity_err(V f, int n) {
    const char *name = proc_name(f);
    char buf[200];
    if (IS(f, T_CLOSURE)) {
        Code *c = ((Closure *)f)->code;
        snprintf(buf, sizeof(buf), "%s: expects %s%d argument%s, got %d", name ? name : "#<procedure>",
                 c->rest ? "at least " : "", c->nreq, c->nreq == 1 && !c->rest ? "" : "s", n);
    } else if (IS(f, T_PRIM)) {
        Prim *p = (Prim *)f;
        if (p->max < 0) snprintf(buf, sizeof(buf), "%s: expects at least %d argument%s, got %d", name, p->min, p->min == 1 ? "" : "s", n);
        else if (p->min == p->max) snprintf(buf, sizeof(buf), "%s: expects %d argument%s, got %d", name, p->min, p->min == 1 ? "" : "s", n);
        else snprintf(buf, sizeof(buf), "%s: expects %d to %d arguments, got %d", name, p->min, p->max, n);
    } else
        snprintf(buf, sizeof(buf), "%s: no clause takes %d argument%s", name ? name : "case-lambda", n, n == 1 ? "" : "s");
    raise_error(S_error, mkstr(buf), NIL);
    abort();
}

static V list_from(V *v, int n) {
    V l = NIL;
    for (int i = n; i-- > 0;) l = cons(v[i], l);
    return l;
}

static V compile_file_forms(V forms);
static V read_file_forms(const char *path, const char *who);
static bool num_compare(int op, V a, V b, const char *who);
static void report_error(V e);


// runs compiled code; returns the value, or 0 after an error that nothing handled
static V vm_run(Code *start) {
    jmp_buf here, *saved = err_jmp;
    err_jmp = &here;
    sp = 0;
    push((V)halt_code);
    push(FIX(0));
    push(NULL);
    code = start;
    env = NULL;
    pc = 0;
    acc = UNSPEC;
    int n;
    V f;
    int why = setjmp(here);
    if (why) {
        V e = pending_error;
        pending_error = FALSE;
        V raise = SYM(S_raise)->value;
        if (why == 1 && SYM(S_handlers)->value != NIL && (IS(raise, T_CLOSURE))) {
            // hand the error to the program's handlers, as (raise e) would
            push(e);
            acc = raise;
            n = 1;
            goto call;
        }
        if (why != 3) report_error(e);
        err_jmp = saved;
        sp = 0;
        acc = UNSPEC;
        return 0;
    }
    for (;;) {
        int32_t *ops = code->ops;
        V *consts = VEC(code->consts)->v;
        switch (ops[pc++]) {
        case OP_CONST: acc = consts[ops[pc++]]; break;
        case OP_LREF0: acc = env->slot[ops[pc++]]; break;
        case OP_LREF: {
            Frame *e = env;
            for (int d = ops[pc++]; d > 0; d--) e = e->up;
            acc = e->slot[ops[pc++]];
            break;
        }
        case OP_LREFC: {
            Frame *e = env;
            for (int d = ops[pc++]; d > 0; d--) e = e->up;
            acc = e->slot[ops[pc++]];
            V name = consts[ops[pc++]];
            if (acc == UNDEF) err("%s: used before its definition has a value", symname(name));
            break;
        }
        case OP_LSET: {
            Frame *e = env;
            for (int d = ops[pc++]; d > 0; d--) e = e->up;
            e->slot[ops[pc++]] = acc;
            acc = UNSPEC;
            break;
        }
        case OP_GREF: {
            V s = consts[ops[pc++]];
            acc = SYM(s)->value;
            if (acc == UNBOUND) err("%s: unbound variable", symname(s));
            break;
        }
        case OP_GSET: {
            V s = consts[ops[pc++]];
            if (SYM(s)->value == UNBOUND) err("set!: %s: unbound variable", symname(s));
            SYM(s)->value = acc;
            acc = UNSPEC;
            break;
        }
        case OP_GDEF: SYM(consts[ops[pc++]])->value = acc; acc = UNSPEC; break;
        case OP_PUSH: push(acc); break;
        case OP_FRAME:
            push((V)code);
            push(FIX(ops[pc++]));
            push((V)env);
            break;
        case OP_UNSPEC: acc = UNSPEC; break;
        case OP_JMP: pc = ops[pc]; break;
        case OP_JMPF: if (acc == FALSE) pc = ops[pc]; else pc++; break;
        case OP_JMPT: if (acc != FALSE) pc = ops[pc]; else pc++; break;
        case OP_CLOSURE: {
            Closure *c = alloc(T_CLOSURE, sizeof(Closure));
            c->code = (Code *)consts[ops[pc++]];
            c->env = env;
            acc = (V)c;
            break;
        }
        case OP_ENTER: {
            int nv = ops[pc++], ns = ops[pc++];
            Frame *fr = alloc(T_FRAME, sizeof(Frame) + ns * sizeof(V));
            fr->n = ns;
            fr->up = env;
            for (int i = 0; i < nv; i++) fr->slot[i] = stk[sp - nv + i];
            for (int i = nv; i < ns; i++) fr->slot[i] = UNDEF;
            sp -= nv;
            env = fr;
            break;
        }
        case OP_LEAVE: env = env->up; break;
        case OP_HALT: {
            err_jmp = saved;
            V v = acc;
            sp = 0;
            return v;
        }
        case OP_RET:
        ret:
            env = (Frame *)stk[--sp];
            pc = FIXVAL(stk[--sp]);
            code = (Code *)stk[--sp];
            break;
        case OP_APPLY_VALUES: { // call-with-values: the producer returned; call the consumer
            V consumer = stk[--sp];
            if (IS(acc, T_VALUES)) {
                Values *vs = (Values *)acc;
                for (int i = 0; i < vs->n; i++) push(vs->v[i]);
                n = vs->n;
            } else {
                push(acc);
                n = 1;
            }
            acc = consumer;
            goto call;
        }
        // inline primitives
        case OP_CAR: case OP_CDR: case OP_NULLP: case OP_PAIRP: case OP_NOT: {
            int op = ops[pc - 1];
            V s = consts[ops[pc++]];
            if (SYM(s)->value != inline_prim[op]) {
                push((V)code);
                push(FIX(pc));
                push((V)env);
                push(acc);
                acc = SYM(s)->value;
                n = 1;
                goto call;
            }
            switch (op) {
            case OP_CAR: if (!IS_PAIR(acc)) err_obj("car", "not a pair", acc); acc = CAR(acc); break;
            case OP_CDR: if (!IS_PAIR(acc)) err_obj("cdr", "not a pair", acc); acc = CDR(acc); break;
            case OP_NULLP: acc = BOOL(acc == NIL); break;
            case OP_PAIRP: acc = BOOL(IS_PAIR(acc)); break;
            case OP_NOT: acc = BOOL(acc == FALSE); break;
            }
            break;
        }
        case OP_CONS: case OP_ADD: case OP_SUB: case OP_LT: case OP_GT: case OP_LE: case OP_GE: case OP_NUMEQ:
        case OP_EQ: {
            int op = ops[pc - 1];
            V s = consts[ops[pc++]];
            V a = stk[--sp], b = acc;
            if (SYM(s)->value != inline_prim[op]) {
                push((V)code);
                push(FIX(pc));
                push((V)env);
                push(a);
                push(b);
                acc = SYM(s)->value;
                n = 2;
                goto call;
            }
            switch (op) {
            case OP_CONS: acc = cons(a, b); break;
            case OP_EQ: acc = BOOL(a == b); break;
            case OP_ADD:
                if (IS_FIX(a) && IS_FIX(b)) {
                    intptr_t r = FIXVAL(a) + FIXVAL(b);
                    if (r >= FIX_MIN && r <= FIX_MAX) {
                        acc = FIX(r);
                        break;
                    }
                }
                if (!is_num(a)) err_obj("+", "not a number", a);
                if (!is_num(b)) err_obj("+", "not a number", b);
                acc = num_add(a, b);
                break;
            case OP_SUB:
                if (IS_FIX(a) && IS_FIX(b)) {
                    intptr_t r = FIXVAL(a) - FIXVAL(b);
                    if (r >= FIX_MIN && r <= FIX_MAX) {
                        acc = FIX(r);
                        break;
                    }
                }
                if (!is_num(a)) err_obj("-", "not a number", a);
                if (!is_num(b)) err_obj("-", "not a number", b);
                acc = num_sub(a, b);
                break;
            default:
                if (IS_FIX(a) && IS_FIX(b)) {
                    intptr_t x = FIXVAL(a), y = FIXVAL(b);
                    acc = BOOL(op == OP_LT ? x < y : op == OP_GT ? x > y : op == OP_LE ? x <= y : op == OP_GE ? x >= y : x == y);
                } else
                    acc = BOOL(num_compare(op, a, b, op == OP_LT ? "<" : op == OP_GT ? ">" : op == OP_LE ? "<=" : op == OP_GE ? ">=" : "="));
            }
            break;
        }
        case OP_CALL: case OP_TCALL:
            n = ops[pc++];
        call:
            f = acc;
            if (gc_since > gc_threshold) gc();
        again:
            if (IS(f, T_CLOSURE)) {
                Code *c = ((Closure *)f)->code;
                if (n < c->nreq || (n > c->nreq && !c->rest)) arity_err(f, n);
                Frame *fr = alloc(T_FRAME, sizeof(Frame) + c->nslots * sizeof(V));
                fr->n = c->nslots;
                fr->up = ((Closure *)f)->env;
                V *args = &stk[sp - n];
                for (int i = 0; i < c->nreq; i++) fr->slot[i] = args[i];
                int k = c->nreq;
                if (c->rest) fr->slot[k++] = list_from(args + c->nreq, n - c->nreq);
                for (; k < c->nslots; k++) fr->slot[k] = UNDEF;
                sp -= n;
                env = fr;
                code = c;
                pc = 0;
                break;
            }
            if (IS(f, T_PRIM)) {
                Prim *p = (Prim *)f;
                if (n < p->min || (p->max >= 0 && n > p->max)) arity_err(f, n);
                V *args = &stk[sp - n];
                switch (p->special) {
                case SP_APPLY: {
                    V fn = args[0], last = args[n - 1];
                    long len = list_length(last);
                    if (len < 0) err_obj("apply", "the last argument is not a list", last);
                    for (int i = 1; i < n - 1; i++) stk[sp - n + i - 1] = args[i];
                    sp -= 2;
                    int m = n - 2;
                    for (V l = last; l != NIL; l = CDR(l)) push(CAR(l));
                    n = m + (int)len;
                    f = acc = fn;
                    goto again;
                }
                case SP_CALLCC: {
                    V fn = args[0];
                    sp -= n;
                    Cont *k = alloc(T_CONT, sizeof(Cont) + sp * sizeof(V));
                    k->n = sp;
                    memcpy(k->stack, stk, sp * sizeof(V));
                    push((V)k);
                    n = 1;
                    f = acc = fn;
                    goto again;
                }
                case SP_VALUES:
                    if (n == 1) acc = args[0];
                    else {
                        V vs = mkvalues(n);
                        memcpy(((Values *)vs)->v, args, n * sizeof(V));
                        acc = vs;
                    }
                    sp -= n;
                    goto ret;
                case SP_CALL_WITH_VALUES: {
                    V producer = args[0], consumer = args[1];
                    sp -= n;
                    push(consumer);
                    push((V)cwv_code);
                    push(FIX(0));
                    push((V)env);
                    n = 0;
                    f = acc = producer;
                    goto again;
                }
                case SP_EVAL: case SP_LOAD: {
                    V c;
                    if (p->special == SP_EVAL) c = compile_toplevel(args[0], FALSE);
                    else {
                        if (!IS_STR(args[0])) err_obj("load", "not a string", args[0]);
                        c = compile_file_forms(read_file_forms(STR(args[0])->s, "load"));
                    }
                    sp -= n;
                    Closure *cl = alloc(T_CLOSURE, sizeof(Closure));
                    cl->code = (Code *)c;
                    cl->env = NULL;
                    n = 0;
                    f = acc = (V)cl;
                    goto again;
                }
                default:
                    acc = p->fn(n, args);
                    sp -= n;
                    goto ret;
                }
            }
            if (IS(f, T_CONT)) {
                Cont *k = (Cont *)f;
                V v;
                if (n == 1) v = stk[sp - 1];
                else {
                    v = mkvalues(n);
                    memcpy(((Values *)v)->v, &stk[sp - n], n * sizeof(V));
                }
                while (stk_cap < k->n + 16) {
                    stk_cap = stk_cap ? stk_cap * 2 : 65536;
                    stk = xrealloc(stk, stk_cap * sizeof(V));
                }
                memcpy(stk, k->stack, k->n * sizeof(V));
                sp = k->n;
                acc = v;
                goto ret;
            }
            if (IS(f, T_CASE)) {
                for (V l = ((CaseLambda *)f)->clauses; l != NIL; l = CDR(l)) {
                    Code *c = ((Closure *)CAR(l))->code;
                    if (n == c->nreq || (n > c->nreq && c->rest)) {
                        f = CAR(l);
                        goto again;
                    }
                }
                arity_err(f, n);
            }
            err_obj("call", "not a procedure", f);
        default: err("bad instruction %d", ops[pc - 1]);
        }
    }
}

// --- bytecode listing ------------------------------------------------------------------------------

static void disassemble(V port, Code *c, int indent) {
    port_printf(port, "%*s%s: %d argument%s%s, %d slot%s\n", indent, "",
                IS_SYM(c->name) ? symname(c->name) : "top level", c->nreq, c->nreq == 1 ? "" : "s",
                c->rest ? " and a rest list" : "", c->nslots, c->nslots == 1 ? "" : "s");
    V *consts = VEC(c->consts)->v;
    for (int i = 0; i < c->nops;) {
        int op = c->ops[i];
        port_printf(port, "%*s%5d  %-14s", indent, "", i, op_names[op]);
        int na = op_args[op];
        for (int k = 1; k <= na; k++) port_printf(port, " %d", c->ops[i + k]);
        if (op == OP_CONST || op == OP_GREF || op == OP_GSET || op == OP_GDEF ||
            (op >= OP_CAR && op <= OP_GE)) {
            port_puts(port, "    ; ");
            V v = consts[c->ops[i + 1]];
            if (IS(v, T_CODE)) port_puts(port, "#<code>");
            else print(port, v, true);
        } else if (op == OP_LREFC) {
            port_puts(port, "    ; ");
            print(port, consts[c->ops[i + 3]], true);
        } else if (op == OP_CLOSURE) {
            Code *inner = (Code *)consts[c->ops[i + 1]];
            port_printf(port, "    ; %s", IS_SYM(inner->name) ? symname(inner->name) : "lambda");
        }
        port_puts(port, "\n");
        i += 1 + na;
    }
    for (size_t k = 0; k < VEC(c->consts)->len; k++)
        if (IS(consts[k], T_CODE)) {
            port_puts(port, "\n");
            disassemble(port, (Code *)consts[k], indent + 2);
        }
}

// --- primitives ----------------------------------------------------------------------------------

#define PRIM(fn) static V fn(int argc, V *argv)
#define UNUSED (void)argc, (void)argv

static bool eqv_p(V a, V b) {
    if (a == b) return true;
    if (IS_FLO(a) && IS_FLO(b)) return FLO(a) == FLO(b) || (isnan(FLO(a)) && isnan(FLO(b)));
    if (IS_BIG(a) && IS_BIG(b)) return num_cmp(a, b) == 0;
    if (IS_STR(a) && IS_STR(b)) return STR(a)->len == 0 && STR(b)->len == 0;
    return false;
}

static bool equal_p(V a, V b) {
    for (;;) {
        if (eqv_p(a, b)) return true;
        if (IS_PAIR(a) && IS_PAIR(b)) {
            if (!equal_p(CAR(a), CAR(b))) return false;
            a = CDR(a);
            b = CDR(b);
            continue;
        }
        if (IS_STR(a) && IS_STR(b))
            return STR(a)->len == STR(b)->len && !memcmp(STR(a)->s, STR(b)->s, STR(a)->len);
        if (IS(a, T_VECTOR) && IS(b, T_VECTOR)) {
            if (VEC(a)->len != VEC(b)->len) return false;
            for (size_t i = 0; i < VEC(a)->len; i++)
                if (!equal_p(VEC(a)->v[i], VEC(b)->v[i])) return false;
            return true;
        }
        if (IS(a, T_BYTEVECTOR) && IS(b, T_BYTEVECTOR))
            return ((Bytes *)a)->len == ((Bytes *)b)->len && !memcmp(((Bytes *)a)->b, ((Bytes *)b)->b, ((Bytes *)a)->len);
        return false;
    }
}

static void need(bool ok, const char *who, const char *what, V v) {
    if (!ok) err_obj(who, what, v);
}

static intptr_t need_int(const char *who, V v) {
    if (IS_FLO(v) && FLO(v) == floor(FLO(v)) && fabs(FLO(v)) < 4e18) return (intptr_t)FLO(v);
    need(IS_FIX(v), who, "not an integer", v);
    return FIXVAL(v);
}

static size_t need_index(const char *who, V v, size_t limit) {
    need(IS_FIX(v) && FIXVAL(v) >= 0, who, "not an index", v);
    if ((size_t)FIXVAL(v) >= limit) err_obj(who, "index out of range", v);
    return FIXVAL(v);
}

// optional [start [end]] arguments
static void range_args(const char *who, int argc, V *argv, int first, size_t len, size_t *s, size_t *e) {
    *s = 0;
    *e = len;
    if (argc > first) {
        need(IS_FIX(argv[first]) && FIXVAL(argv[first]) >= 0 && (size_t)FIXVAL(argv[first]) <= len, who,
             "start out of range", argv[first]);
        *s = FIXVAL(argv[first]);
    }
    if (argc > first + 1) {
        need(IS_FIX(argv[first + 1]) && (size_t)FIXVAL(argv[first + 1]) >= *s && (size_t)FIXVAL(argv[first + 1]) <= len,
             who, "end out of range", argv[first + 1]);
        *e = FIXVAL(argv[first + 1]);
    }
}

// pairs and lists
PRIM(p_cons) { UNUSED; return cons(argv[0], argv[1]); }
PRIM(p_car) { UNUSED; need(IS_PAIR(argv[0]), "car", "not a pair", argv[0]); return CAR(argv[0]); }
PRIM(p_cdr) { UNUSED; need(IS_PAIR(argv[0]), "cdr", "not a pair", argv[0]); return CDR(argv[0]); }
PRIM(p_set_car) { UNUSED; need(IS_PAIR(argv[0]), "set-car!", "not a pair", argv[0]); CAR(argv[0]) = argv[1]; return UNSPEC; }
PRIM(p_set_cdr) { UNUSED; need(IS_PAIR(argv[0]), "set-cdr!", "not a pair", argv[0]); CDR(argv[0]) = argv[1]; return UNSPEC; }

static V cxr(V x, const char *path, const char *who) { // path read right to left: "ad" is cadr
    V orig = x;
    for (int i = strlen(path) - 1; i >= 0; i--) {
        if (!IS_PAIR(x)) err_obj(who, "the list is too short", orig);
        x = path[i] == 'a' ? CAR(x) : CDR(x);
    }
    return x;
}
PRIM(p_caar) { UNUSED; return cxr(argv[0], "aa", "caar"); }
PRIM(p_cadr) { UNUSED; return cxr(argv[0], "ad", "cadr"); }
PRIM(p_cdar) { UNUSED; return cxr(argv[0], "da", "cdar"); }
PRIM(p_cddr) { UNUSED; return cxr(argv[0], "dd", "cddr"); }
PRIM(p_caddr) { UNUSED; return cxr(argv[0], "add", "caddr"); }
PRIM(p_cdddr) { UNUSED; return cxr(argv[0], "ddd", "cdddr"); }
PRIM(p_caadr) { UNUSED; return cxr(argv[0], "aad", "caadr"); }
PRIM(p_cddar) { UNUSED; return cxr(argv[0], "dda", "cddar"); }
PRIM(p_cdadr) { UNUSED; return cxr(argv[0], "dad", "cdadr"); }
PRIM(p_cadar) { UNUSED; return cxr(argv[0], "ada", "cadar"); }
PRIM(p_cadddr) { UNUSED; return cxr(argv[0], "addd", "cadddr"); }
PRIM(p_list) { return list_from(argv, argc); }
PRIM(p_cons_star) {
    V l = argv[argc - 1];
    for (int i = argc - 2; i >= 0; i--) l = cons(argv[i], l);
    return l;
}
PRIM(p_length) {
    UNUSED;
    long n = list_length(argv[0]);
    need(n >= 0, "length", "not a proper list", argv[0]);
    return FIX(n);
}
PRIM(p_append) {
    if (!argc) return NIL;
    V result = argv[argc - 1];
    for (int i = argc - 2; i >= 0; i--) {
        need(list_length(argv[i]) >= 0, "append", "not a proper list", argv[i]);
        V head = NIL, *t = &head;
        for (V l = argv[i]; l != NIL; l = CDR(l)) *t = cons(CAR(l), NIL), t = &CDR(*t);
        *t = result;
        result = head;
    }
    return result;
}
PRIM(p_reverse) {
    UNUSED;
    need(list_length(argv[0]) >= 0, "reverse", "not a proper list", argv[0]);
    V r = NIL;
    for (V l = argv[0]; l != NIL; l = CDR(l)) r = cons(CAR(l), r);
    return r;
}
PRIM(p_list_tail) {
    UNUSED;
    V l = argv[0];
    for (intptr_t k = need_int("list-tail", argv[1]); k > 0; k--) {
        need(IS_PAIR(l), "list-tail", "the list is too short", argv[0]);
        l = CDR(l);
    }
    return l;
}
PRIM(p_list_ref) {
    UNUSED;
    V l = argv[0];
    for (intptr_t k = need_int("list-ref", argv[1]); k > 0; k--) {
        need(IS_PAIR(l), "list-ref", "index out of range", argv[1]);
        l = CDR(l);
    }
    need(IS_PAIR(l), "list-ref", "index out of range", argv[1]);
    return CAR(l);
}
PRIM(p_list_set) {
    UNUSED;
    V l = argv[0];
    for (intptr_t k = need_int("list-set!", argv[1]); k > 0; k--) {
        need(IS_PAIR(l), "list-set!", "index out of range", argv[1]);
        l = CDR(l);
    }
    need(IS_PAIR(l), "list-set!", "index out of range", argv[1]);
    CAR(l) = argv[2];
    return UNSPEC;
}
PRIM(p_list_copy) {
    UNUSED;
    V head = NIL, *t = &head, l = argv[0];
    for (; IS_PAIR(l); l = CDR(l)) *t = cons(CAR(l), NIL), t = &CDR(*t);
    *t = l;
    return head;
}
PRIM(p_last_pair) {
    UNUSED;
    V l = argv[0];
    need(IS_PAIR(l), "last-pair", "not a pair", l);
    while (IS_PAIR(CDR(l))) l = CDR(l);
    return l;
}
PRIM(p_memq) { UNUSED; for (V l = argv[1]; IS_PAIR(l); l = CDR(l)) if (CAR(l) == argv[0]) return l; return FALSE; }
PRIM(p_memv) { UNUSED; for (V l = argv[1]; IS_PAIR(l); l = CDR(l)) if (eqv_p(CAR(l), argv[0])) return l; return FALSE; }
PRIM(p_member) { UNUSED; for (V l = argv[1]; IS_PAIR(l); l = CDR(l)) if (equal_p(CAR(l), argv[0])) return l; return FALSE; }
PRIM(p_assq) {
    UNUSED;
    for (V l = argv[1]; IS_PAIR(l); l = CDR(l))
        if (IS_PAIR(CAR(l)) && CAR(CAR(l)) == argv[0]) return CAR(l);
    return FALSE;
}
PRIM(p_assv) {
    UNUSED;
    for (V l = argv[1]; IS_PAIR(l); l = CDR(l))
        if (IS_PAIR(CAR(l)) && eqv_p(CAR(CAR(l)), argv[0])) return CAR(l);
    return FALSE;
}
PRIM(p_assoc) {
    UNUSED;
    for (V l = argv[1]; IS_PAIR(l); l = CDR(l))
        if (IS_PAIR(CAR(l)) && equal_p(CAR(CAR(l)), argv[0])) return CAR(l);
    return FALSE;
}
PRIM(p_nullp) { UNUSED; return BOOL(argv[0] == NIL); }
PRIM(p_pairp) { UNUSED; return BOOL(IS_PAIR(argv[0])); }
PRIM(p_listp) { UNUSED; return BOOL(list_length(argv[0]) >= 0); }
PRIM(p_make_list) {
    V fill = argc > 1 ? argv[1] : UNSPEC, l = NIL;
    for (intptr_t k = need_int("make-list", argv[0]); k > 0; k--) l = cons(fill, l);
    return l;
}
PRIM(p_iota) {
    intptr_t n = need_int("iota", argv[0]);
    V start = argc > 1 ? argv[1] : FIX(0), step = argc > 2 ? argv[2] : FIX(1);
    need(is_num(start), "iota", "not a number", start);
    need(is_num(step), "iota", "not a number", step);
    V l = NIL;
    for (intptr_t i = n - 1; i >= 0; i--) l = cons(num_add(start, num_mul(FIX(i), step)), l);
    return l;
}
PRIM(p_last) {
    UNUSED;
    need(IS_PAIR(argv[0]), "last", "not a pair", argv[0]);
    V l = argv[0];
    while (IS_PAIR(CDR(l))) l = CDR(l);
    return CAR(l);
}

// symbols
PRIM(p_symbolp) { UNUSED; return BOOL(IS_SYM(argv[0])); }
PRIM(p_symbol_to_string) { UNUSED; need(IS_SYM(argv[0]), "symbol->string", "not a symbol", argv[0]); return mkstr(symname(argv[0])); }
PRIM(p_string_to_symbol) {
    UNUSED;
    need(IS_STR(argv[0]), "string->symbol", "not a string", argv[0]);
    return intern_n(STR(argv[0])->s, STR(argv[0])->len);
}
PRIM(p_symbol_eq) {
    for (int i = 0; i < argc; i++) need(IS_SYM(argv[i]), "symbol=?", "not a symbol", argv[i]);
    for (int i = 1; i < argc; i++)
        if (argv[i] != argv[0]) return FALSE;
    return TRUE;
}
PRIM(p_symbol_lt) {
    for (int i = 0; i < argc; i++) need(IS_SYM(argv[i]), "symbol<?", "not a symbol", argv[i]);
    for (int i = 1; i < argc; i++)
        if (strcmp(symname(argv[i - 1]), symname(argv[i])) >= 0) return FALSE;
    return TRUE;
}
PRIM(p_gensym) {
    const char *prefix = "g";
    if (argc && IS_STR(argv[0])) prefix = STR(argv[0])->s;
    else if (argc && IS_SYM(argv[0])) prefix = symname(argv[0]);
    return gensym(prefix);
}

// numbers
static V need_num(const char *who, V v) {
    need(is_num(v), who, "not a number", v);
    return v;
}

static bool num_compare(int op, V a, V b, const char *who) {
    need_num(who, a);
    need_num(who, b);
    if (IS_FLO(a) || IS_FLO(b)) {
        double x = todouble(a), y = todouble(b);
        return op == OP_LT ? x < y : op == OP_GT ? x > y : op == OP_LE ? x <= y : op == OP_GE ? x >= y : x == y;
    }
    int c = num_cmp(a, b);
    return op == OP_LT ? c < 0 : op == OP_GT ? c > 0 : op == OP_LE ? c <= 0 : op == OP_GE ? c >= 0 : c == 0;
}

static V compare_chain(int op, const char *who, int argc, V *argv) {
    for (int i = 0; i < argc; i++) need_num(who, argv[i]);
    bool ok = true;
    for (int i = 1; i < argc; i++)
        if (!num_compare(op, argv[i - 1], argv[i], who)) ok = false;
    return BOOL(ok);
}
PRIM(p_numeq) { return compare_chain(OP_NUMEQ, "=", argc, argv); }
PRIM(p_lt) { return compare_chain(OP_LT, "<", argc, argv); }
PRIM(p_gt) { return compare_chain(OP_GT, ">", argc, argv); }
PRIM(p_le) { return compare_chain(OP_LE, "<=", argc, argv); }
PRIM(p_ge) { return compare_chain(OP_GE, ">=", argc, argv); }
PRIM(p_add) {
    V r = FIX(0);
    for (int i = 0; i < argc; i++) r = num_add(r, need_num("+", argv[i]));
    return r;
}
PRIM(p_mul) {
    V r = FIX(1);
    for (int i = 0; i < argc; i++) r = num_mul(r, need_num("*", argv[i]));
    return r;
}
PRIM(p_sub) {
    if (argc == 1) return num_neg(need_num("-", argv[0]));
    V r = need_num("-", argv[0]);
    for (int i = 1; i < argc; i++) r = num_sub(r, need_num("-", argv[i]));
    return r;
}
PRIM(p_div) {
    if (argc == 1) return num_div(FIX(1), need_num("/", argv[0]));
    V r = need_num("/", argv[0]);
    for (int i = 1; i < argc; i++) r = num_div(r, need_num("/", argv[i]));
    return r;
}
static V need_integer(const char *who, V v) {
    need(is_exact_int(v) || (IS_FLO(v) && FLO(v) == floor(FLO(v))), who, "not an integer", v);
    return v;
}
PRIM(p_quotient) { UNUSED; return num_quotient(need_integer("quotient", argv[0]), need_integer("quotient", argv[1])); }
PRIM(p_remainder) { UNUSED; return num_remainder(need_integer("remainder", argv[0]), need_integer("remainder", argv[1])); }
PRIM(p_modulo) { UNUSED; return num_modulo(need_integer("modulo", argv[0]), need_integer("modulo", argv[1])); }
static V floor_quotient(V a, V b) {
    V q, r;
    num_divmod(a, b, &q, &r);
    if (!num_is_zero(r) && sign_of(r) != sign_of(b)) q = num_sub(q, FIX(1));
    return q;
}
PRIM(p_floor_quotient) { UNUSED; return floor_quotient(need_integer("floor-quotient", argv[0]), need_integer("floor-quotient", argv[1])); }
PRIM(p_floor_div) {
    UNUSED;
    V a = need_integer("floor/", argv[0]), b = need_integer("floor/", argv[1]);
    V v = mkvalues(2);
    ((Values *)v)->v[0] = floor_quotient(a, b);
    ((Values *)v)->v[1] = num_modulo(a, b);
    return v;
}
PRIM(p_truncate_div) {
    UNUSED;
    V a = need_integer("truncate/", argv[0]), b = need_integer("truncate/", argv[1]);
    V v = mkvalues(2);
    num_divmod(a, b, &((Values *)v)->v[0], &((Values *)v)->v[1]);
    return v;
}
PRIM(p_abs) { UNUSED; need_num("abs", argv[0]); return sign_of(argv[0]) < 0 ? num_neg(argv[0]) : argv[0]; }
PRIM(p_min) {
    V r = need_num("min", argv[0]);
    bool inexact = IS_FLO(r);
    for (int i = 1; i < argc; i++) {
        need_num("min", argv[i]);
        if (IS_FLO(argv[i])) inexact = true;
        if (num_compare(OP_LT, argv[i], r, "min")) r = argv[i];
    }
    return inexact && !IS_FLO(r) ? mkflo(todouble(r)) : r;
}
PRIM(p_max) {
    V r = need_num("max", argv[0]);
    bool inexact = IS_FLO(r);
    for (int i = 1; i < argc; i++) {
        need_num("max", argv[i]);
        if (IS_FLO(argv[i])) inexact = true;
        if (num_compare(OP_GT, argv[i], r, "max")) r = argv[i];
    }
    return inexact && !IS_FLO(r) ? mkflo(todouble(r)) : r;
}
PRIM(p_gcd) {
    V r = FIX(0);
    for (int i = 0; i < argc; i++) r = num_gcd(r, need_integer("gcd", argv[i]));
    return r;
}
PRIM(p_lcm) {
    V r = FIX(1);
    for (int i = 0; i < argc; i++) {
        V x = need_integer("lcm", argv[i]);
        if (num_is_zero(x)) return FIX(0);
        V g = num_gcd(r, x);
        r = num_quotient(num_mul(r, x), g);
        if (sign_of(r) < 0) r = num_neg(r);
    }
    return r;
}
static double round_even(double x) {
    double r = floor(x + 0.5);
    if (r - x == 0.5 && fmod(r, 2) != 0) r -= 1;
    return r;
}
PRIM(p_floor) { UNUSED; need_num("floor", argv[0]); return IS_FLO(argv[0]) ? mkflo(floor(FLO(argv[0]))) : argv[0]; }
PRIM(p_ceiling) { UNUSED; need_num("ceiling", argv[0]); return IS_FLO(argv[0]) ? mkflo(ceil(FLO(argv[0]))) : argv[0]; }
PRIM(p_truncate) { UNUSED; need_num("truncate", argv[0]); return IS_FLO(argv[0]) ? mkflo(trunc(FLO(argv[0]))) : argv[0]; }
PRIM(p_round) { UNUSED; need_num("round", argv[0]); return IS_FLO(argv[0]) ? mkflo(round_even(FLO(argv[0]))) : argv[0]; }
PRIM(p_numberp) { UNUSED; return BOOL(is_num(argv[0])); }
PRIM(p_integerp) { UNUSED; return BOOL(is_exact_int(argv[0]) || (IS_FLO(argv[0]) && FLO(argv[0]) == floor(FLO(argv[0])))); }
PRIM(p_rationalp) { UNUSED; return BOOL(is_exact_int(argv[0]) || (IS_FLO(argv[0]) && isfinite(FLO(argv[0])))); }
PRIM(p_exactp) { UNUSED; need_num("exact?", argv[0]); return BOOL(is_exact_int(argv[0])); }
PRIM(p_inexactp) { UNUSED; need_num("inexact?", argv[0]); return BOOL(IS_FLO(argv[0])); }
PRIM(p_exact_intp) { UNUSED; return BOOL(is_exact_int(argv[0])); }
PRIM(p_exact_nonneg_intp) { UNUSED; return BOOL(is_exact_int(argv[0]) && sign_of(argv[0]) >= 0); }
PRIM(p_nanp) { UNUSED; need_num("nan?", argv[0]); return BOOL(IS_FLO(argv[0]) && isnan(FLO(argv[0]))); }
PRIM(p_infinitep) { UNUSED; need_num("infinite?", argv[0]); return BOOL(IS_FLO(argv[0]) && isinf(FLO(argv[0]))); }
PRIM(p_finitep) { UNUSED; need_num("finite?", argv[0]); return BOOL(!IS_FLO(argv[0]) || isfinite(FLO(argv[0]))); }
PRIM(p_zerop) { UNUSED; need_num("zero?", argv[0]); return BOOL(sign_of(argv[0]) == 0 && !(IS_FLO(argv[0]) && isnan(FLO(argv[0])))); }
PRIM(p_positivep) { UNUSED; need_num("positive?", argv[0]); return BOOL(sign_of(argv[0]) > 0); }
PRIM(p_negativep) { UNUSED; need_num("negative?", argv[0]); return BOOL(sign_of(argv[0]) < 0); }
PRIM(p_oddp) { UNUSED; return BOOL(!num_is_zero(num_remainder(need_integer("odd?", argv[0]), FIX(2)))); }
PRIM(p_evenp) { UNUSED; return BOOL(num_is_zero(num_remainder(need_integer("even?", argv[0]), FIX(2)))); }
PRIM(p_exact) {
    UNUSED;
    need_num("exact", argv[0]);
    return IS_FLO(argv[0]) ? double_to_exact(FLO(argv[0]), "exact") : argv[0];
}
PRIM(p_inexact) { UNUSED; need_num("inexact", argv[0]); return IS_FLO(argv[0]) ? argv[0] : mkflo(todouble(argv[0])); }
PRIM(p_sqrt) {
    UNUSED;
    V x = need_num("sqrt", argv[0]);
    if (is_exact_int(x) && sign_of(x) >= 0) {
        V rest, r = exact_isqrt(x, &rest);
        if (rest == FIX(0)) return r;
    }
    double d = todouble(x);
    if (d < 0) err_obj("sqrt", "no real square root (exs has no complex numbers)", x);
    return mkflo(sqrt(d));
}
PRIM(p_exact_isqrt) {
    UNUSED;
    need(is_exact_int(argv[0]), "exact-integer-sqrt", "not an exact integer", argv[0]);
    V v = mkvalues(2);
    ((Values *)v)->v[0] = exact_isqrt(argv[0], &((Values *)v)->v[1]);
    return v;
}
PRIM(p_expt) {
    UNUSED;
    need_num("expt", argv[0]);
    need_num("expt", argv[1]);
    return num_expt(argv[0], argv[1]);
}
PRIM(p_square) { UNUSED; return num_mul(need_num("square", argv[0]), argv[0]); }
PRIM(p_add1) { UNUSED; return num_add(need_num("1+", argv[0]), FIX(1)); }
PRIM(p_sub1) { UNUSED; return num_sub(need_num("1-", argv[0]), FIX(1)); }
#define MATH1(fn, cfn, name)                                                                                           \
    PRIM(fn) {                                                                                                         \
        UNUSED;                                                                                                        \
        return mkflo(cfn(todouble(need_num(name, argv[0]))));                                                          \
    }
MATH1(p_exp, exp, "exp")
MATH1(p_sin, sin, "sin")
MATH1(p_cos, cos, "cos")
MATH1(p_tan, tan, "tan")
MATH1(p_asin, asin, "asin")
MATH1(p_acos, acos, "acos")
PRIM(p_log) {
    double x = todouble(need_num("log", argv[0]));
    if (argc == 2) return mkflo(log(x) / log(todouble(need_num("log", argv[1]))));
    if (argv[0] == FIX(0)) err_obj("log", "the logarithm of exact 0 is undefined", argv[0]);
    return mkflo(log(x));
}
PRIM(p_atan) {
    if (argc == 2) return mkflo(atan2(todouble(need_num("atan", argv[0])), todouble(need_num("atan", argv[1]))));
    return mkflo(atan(todouble(need_num("atan", argv[0]))));
}
PRIM(p_number_to_string) {
    V n = need_num("number->string", argv[0]);
    int radix = argc > 1 ? (int)need_int("number->string", argv[1]) : 10;
    if (radix < 2 || radix > 36) err_obj("number->string", "bad radix", argv[1]);
    V s = mkstrn("", 0);
    if (IS_FLO(n)) {
        char buf[64];
        flo_to_str(FLO(n), buf, sizeof(buf));
        str_add(s, buf, strlen(buf));
    } else
        int_to_str(n, radix, s);
    return s;
}
PRIM(p_string_to_number) {
    need(IS_STR(argv[0]), "string->number", "not a string", argv[0]);
    int radix = argc > 1 ? (int)need_int("string->number", argv[1]) : 10;
    V v = parse_number(STR(argv[0])->s, STR(argv[0])->len, radix);
    return v ? v : FALSE;
}
PRIM(p_numerator) { UNUSED; return need_integer("numerator", argv[0]); }
PRIM(p_denominator) { UNUSED; need_integer("denominator", argv[0]); return IS_FLO(argv[0]) ? mkflo(1) : FIX(1); }

static uint64_t rng_state;
static uint64_t rng(void) {
    if (!rng_state) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        rng_state = (uint64_t)ts.tv_nsec * 6364136223846793005ull + (uint64_t)ts.tv_sec + 1;
    }
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}
PRIM(p_random) {
    UNUSED;
    V n = argv[0];
    if (IS_FLO(n)) return mkflo((rng() >> 11) * (1.0 / 9007199254740992.0) * FLO(n));
    need(is_exact_int(n) && sign_of(n) > 0, "random", "not a positive integer", n);
    if (IS_FIX(n)) return FIX((intptr_t)(rng() % (uint64_t)FIXVAL(n)));
    Bignum *b = bnew(BIG(n)->n + 1);
    for (int i = 0; i < b->n; i++) b->d[i] = (uint32_t)rng();
    return num_modulo(bnorm(b), n);
}

// booleans and equality
PRIM(p_not) { UNUSED; return BOOL(argv[0] == FALSE); }
PRIM(p_booleanp) { UNUSED; return BOOL(argv[0] == TRUE || argv[0] == FALSE); }
PRIM(p_boolean_eq) {
    for (int i = 0; i < argc; i++) need(argv[i] == TRUE || argv[i] == FALSE, "boolean=?", "not a boolean", argv[i]);
    for (int i = 1; i < argc; i++)
        if (argv[i] != argv[0]) return FALSE;
    return TRUE;
}
PRIM(p_eq) { UNUSED; return BOOL(argv[0] == argv[1]); }
PRIM(p_eqv) { UNUSED; return BOOL(eqv_p(argv[0], argv[1])); }
PRIM(p_equal) { UNUSED; return BOOL(equal_p(argv[0], argv[1])); }

// characters
static int need_char(const char *who, V v) {
    need(IS_CHAR(v), who, "not a character", v);
    return CHARVAL(v);
}
static int fold(int c) { return c < 128 ? tolower(c) : c; }
#define CHAR_CMP(fn, name, expr, f)                                                                                    \
    PRIM(fn) {                                                                                                         \
        for (int i = 0; i < argc; i++) need_char(name, argv[i]);                                                       \
        for (int i = 1; i < argc; i++) {                                                                               \
            int a = f(CHARVAL(argv[i - 1])), b = f(CHARVAL(argv[i]));                                                  \
            if (!(expr)) return FALSE;                                                                                 \
        }                                                                                                              \
        return TRUE;                                                                                                   \
    }
#define ID(x) (x)
CHAR_CMP(p_char_eq, "char=?", a == b, ID)
CHAR_CMP(p_char_lt, "char<?", a < b, ID)
CHAR_CMP(p_char_gt, "char>?", a > b, ID)
CHAR_CMP(p_char_le, "char<=?", a <= b, ID)
CHAR_CMP(p_char_ge, "char>=?", a >= b, ID)
CHAR_CMP(p_char_ci_eq, "char-ci=?", a == b, fold)
CHAR_CMP(p_char_ci_lt, "char-ci<?", a < b, fold)
CHAR_CMP(p_char_ci_gt, "char-ci>?", a > b, fold)
PRIM(p_charp) { UNUSED; return BOOL(IS_CHAR(argv[0])); }
PRIM(p_char_to_integer) { UNUSED; return FIX(need_char("char->integer", argv[0])); }
PRIM(p_integer_to_char) {
    UNUSED;
    intptr_t c = need_int("integer->char", argv[0]);
    need(c >= 0 && c <= 0x10FFFF, "integer->char", "not a character code", argv[0]);
    return MKCHAR(c);
}
PRIM(p_char_upcase) { UNUSED; int c = need_char("char-upcase", argv[0]); return MKCHAR(c < 128 ? toupper(c) : c); }
PRIM(p_char_downcase) { UNUSED; int c = need_char("char-downcase", argv[0]); return MKCHAR(c < 128 ? tolower(c) : c); }
PRIM(p_char_alphabetic) { UNUSED; int c = need_char("char-alphabetic?", argv[0]); return BOOL(c < 128 ? isalpha(c) : c > 127); }
PRIM(p_char_numeric) { UNUSED; int c = need_char("char-numeric?", argv[0]); return BOOL(c < 128 && isdigit(c)); }
PRIM(p_char_whitespace) { UNUSED; int c = need_char("char-whitespace?", argv[0]); return BOOL(c < 128 && isspace(c)); }
PRIM(p_char_upper) { UNUSED; int c = need_char("char-upper-case?", argv[0]); return BOOL(c < 128 && isupper(c)); }
PRIM(p_char_lower) { UNUSED; int c = need_char("char-lower-case?", argv[0]); return BOOL(c < 128 && islower(c)); }
PRIM(p_digit_value) {
    UNUSED;
    int c = need_char("digit-value", argv[0]);
    return c >= '0' && c <= '9' ? FIX(c - '0') : FALSE;
}

// strings
static String *need_str(const char *who, V v) {
    need(IS_STR(v), who, "not a string", v);
    return STR(v);
}
PRIM(p_stringp) { UNUSED; return BOOL(IS_STR(argv[0])); }
PRIM(p_make_string) {
    intptr_t n = need_int("make-string", argv[0]);
    need(n >= 0, "make-string", "a negative length", argv[0]);
    V s = mkstrn(NULL, n);
    if (argc > 1) memset(STR(s)->s, need_char("make-string", argv[1]), n);
    return s;
}
static void str_add_char(V s, int c) {
    if (c < 128) {
        char ch = c;
        str_add(s, &ch, 1);
        return;
    }
    V tmp = mkport(P_OUT | P_STRING, NULL, NULL);
    port_putchar(tmp, c);
    str_add(s, ((Port *)tmp)->buf, ((Port *)tmp)->len);
}
PRIM(p_string) {
    V s = mkstrn("", 0);
    for (int i = 0; i < argc; i++) str_add_char(s, need_char("string", argv[i]));
    return s;
}
PRIM(p_string_length) { UNUSED; return FIX(need_str("string-length", argv[0])->len); }
PRIM(p_string_ref) {
    UNUSED;
    String *s = need_str("string-ref", argv[0]);
    return MKCHAR((unsigned char)s->s[need_index("string-ref", argv[1], s->len)]);
}
PRIM(p_string_set) {
    UNUSED;
    String *s = need_str("string-set!", argv[0]);
    s->s[need_index("string-set!", argv[1], s->len)] = need_char("string-set!", argv[2]);
    return UNSPEC;
}
PRIM(p_substring) {
    String *s = need_str("substring", argv[0]);
    size_t a, b;
    range_args("substring", argc, argv, 1, s->len, &a, &b);
    return mkstrn(s->s + a, b - a);
}
PRIM(p_string_append) {
    V r = mkstrn("", 0);
    for (int i = 0; i < argc; i++) {
        String *s = need_str("string-append", argv[i]);
        str_add(r, s->s, s->len);
    }
    return r;
}
PRIM(p_string_copy_x) {
    String *to = need_str("string-copy!", argv[0]);
    size_t at = need_int("string-copy!", argv[1]);
    String *from = need_str("string-copy!", argv[2]);
    size_t a, b;
    range_args("string-copy!", argc, argv, 3, from->len, &a, &b);
    if (at > to->len || b - a > to->len - at) err_obj("string-copy!", "the copy does not fit", argv[1]);
    memmove(to->s + at, from->s + a, b - a);
    return UNSPEC;
}
PRIM(p_string_fill) {
    String *s = need_str("string-fill!", argv[0]);
    size_t a, b;
    range_args("string-fill!", argc, argv, 2, s->len, &a, &b);
    memset(s->s + a, need_char("string-fill!", argv[1]), b - a);
    return UNSPEC;
}
PRIM(p_string_to_list) {
    String *s = need_str("string->list", argv[0]);
    size_t a, b;
    range_args("string->list", argc, argv, 1, s->len, &a, &b);
    V l = NIL;
    for (size_t i = b; i-- > a;) l = cons(MKCHAR((unsigned char)s->s[i]), l);
    return l;
}
PRIM(p_list_to_string) {
    UNUSED;
    V r = mkstrn("", 0);
    for (V l = argv[0]; IS_PAIR(l); l = CDR(l)) str_add_char(r, need_char("list->string", CAR(l)));
    return r;
}
PRIM(p_string_to_vector) {
    String *s = need_str("string->vector", argv[0]);
    size_t a, b;
    range_args("string->vector", argc, argv, 1, s->len, &a, &b);
    V v = mkvec(b - a, FALSE);
    for (size_t i = a; i < b; i++) VEC(v)->v[i - a] = MKCHAR((unsigned char)s->s[i]);
    return v;
}
PRIM(p_vector_to_string) {
    need(IS(argv[0], T_VECTOR), "vector->string", "not a vector", argv[0]);
    size_t a, b;
    range_args("vector->string", argc, argv, 1, VEC(argv[0])->len, &a, &b);
    V r = mkstrn("", 0);
    for (size_t i = a; i < b; i++) str_add_char(r, need_char("vector->string", VEC(argv[0])->v[i]));
    return r;
}
static int str_cmp(V a, V b, bool ci, const char *who) {
    String *x = need_str(who, a), *y = need_str(who, b);
    size_t n = x->len < y->len ? x->len : y->len;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)x->s[i], d = (unsigned char)y->s[i];
        if (ci) c = fold(c), d = fold(d);
        if (c != d) return c < d ? -1 : 1;
    }
    return x->len < y->len ? -1 : x->len > y->len;
}
#define STR_CMP(fn, name, ci, expr)                                                                                    \
    PRIM(fn) {                                                                                                         \
        for (int i = 0; i < argc; i++) need_str(name, argv[i]);                                                        \
        for (int i = 1; i < argc; i++) {                                                                               \
            int c = str_cmp(argv[i - 1], argv[i], ci, name);                                                           \
            if (!(expr)) return FALSE;                                                                                 \
        }                                                                                                              \
        return TRUE;                                                                                                   \
    }
STR_CMP(p_string_eq, "string=?", false, c == 0)
STR_CMP(p_string_lt, "string<?", false, c < 0)
STR_CMP(p_string_gt, "string>?", false, c > 0)
STR_CMP(p_string_le, "string<=?", false, c <= 0)
STR_CMP(p_string_ge, "string>=?", false, c >= 0)
STR_CMP(p_string_ci_eq, "string-ci=?", true, c == 0)
STR_CMP(p_string_ci_lt, "string-ci<?", true, c < 0)
static V str_map(V v, int (*f)(int), const char *who) {
    String *s = need_str(who, v);
    V r = mkstrn(s->s, s->len);
    for (size_t i = 0; i < s->len; i++)
        if ((unsigned char)s->s[i] < 128) STR(r)->s[i] = f((unsigned char)s->s[i]);
    return r;
}
PRIM(p_string_upcase) { UNUSED; return str_map(argv[0], toupper, "string-upcase"); }
PRIM(p_string_downcase) { UNUSED; return str_map(argv[0], tolower, "string-downcase"); }
static const char *memmem_(const char *h, size_t hn, const char *n, size_t nn) {
    if (!nn) return h;
    for (size_t i = 0; i + nn <= hn; i++)
        if (!memcmp(h + i, n, nn)) return h + i;
    return NULL;
}
PRIM(p_string_search_forward) { // (string-search-forward pattern string start)
    String *p = need_str("string-search-forward", argv[0]), *s = need_str("string-search-forward", argv[1]);
    size_t start = argc > 2 ? need_int("string-search-forward", argv[2]) : 0;
    if (start > s->len) return FALSE;
    const char *at = memmem_(s->s + start, s->len - start, p->s, p->len);
    return at ? FIX(at - s->s) : FALSE;
}
PRIM(p_string_contains) { // (string-contains string pattern): SRFI-13 order
    UNUSED;
    String *s = need_str("string-contains", argv[0]), *p = need_str("string-contains", argv[1]);
    const char *at = memmem_(s->s, s->len, p->s, p->len);
    return at ? FIX(at - s->s) : FALSE;
}
PRIM(p_string_index) {
    UNUSED;
    String *s = need_str("string-index", argv[0]);
    int c = need_char("string-index", argv[1]);
    for (size_t i = 0; i < s->len; i++)
        if ((unsigned char)s->s[i] == c) return FIX(i);
    return FALSE;
}
PRIM(p_string_join) {
    V r = mkstrn("", 0);
    const char *sep = " ";
    size_t seplen = 1;
    if (argc > 1) {
        sep = need_str("string-join", argv[1])->s;
        seplen = STR(argv[1])->len;
    }
    bool first = true;
    for (V l = argv[0]; IS_PAIR(l); l = CDR(l)) {
        String *s = need_str("string-join", CAR(l));
        if (!first) str_add(r, sep, seplen);
        str_add(r, s->s, s->len);
        first = false;
    }
    return r;
}
PRIM(p_string_split) { // (string-split string char): the pieces between the separators
    UNUSED;
    String *s = need_str("string-split", argv[0]);
    int c = need_char("string-split", argv[1]);
    V head = NIL, *t = &head;
    size_t start = 0;
    for (size_t i = 0; i <= s->len; i++)
        if (i == s->len || (unsigned char)s->s[i] == c) {
            *t = cons(mkstrn(s->s + start, i - start), NIL), t = &CDR(*t);
            start = i + 1;
        }
    return head;
}
static V trim(V v, bool left, bool right, const char *who) {
    String *s = need_str(who, v);
    size_t a = 0, b = s->len;
    if (left) while (a < b && isspace((unsigned char)s->s[a])) a++;
    if (right) while (b > a && isspace((unsigned char)s->s[b - 1])) b--;
    return mkstrn(s->s + a, b - a);
}
PRIM(p_string_trim) { UNUSED; return trim(argv[0], true, true, "string-trim"); }
PRIM(p_string_trim_left) { UNUSED; return trim(argv[0], true, false, "string-trim-left"); }
PRIM(p_string_trim_right) { UNUSED; return trim(argv[0], false, true, "string-trim-right"); }
PRIM(p_string_prefixp) {
    UNUSED;
    String *p = need_str("string-prefix?", argv[0]), *s = need_str("string-prefix?", argv[1]);
    return BOOL(p->len <= s->len && !memcmp(p->s, s->s, p->len));
}
PRIM(p_string_suffixp) {
    UNUSED;
    String *p = need_str("string-suffix?", argv[0]), *s = need_str("string-suffix?", argv[1]);
    return BOOL(p->len <= s->len && !memcmp(p->s, s->s + s->len - p->len, p->len));
}
static V pad(int argc, V *argv, bool left, const char *who) {
    String *s = need_str(who, argv[0]);
    intptr_t n = need_int(who, argv[1]);
    need(n >= 0, who, "a negative length", argv[1]);
    char c = argc > 2 ? need_char(who, argv[2]) : ' ';
    V r = mkstrn(NULL, n);
    memset(STR(r)->s, c, n);
    if ((size_t)n <= s->len) memcpy(STR(r)->s, left ? s->s + s->len - n : s->s, n); // keeps the right end on the left pad
    else memcpy(STR(r)->s + (left ? n - s->len : 0), s->s, s->len);
    return r;
}
PRIM(p_string_pad_left) { return pad(argc, argv, true, "string-pad-left"); }
PRIM(p_string_pad_right) { return pad(argc, argv, false, "string-pad-right"); }
PRIM(p_string_reverse) {
    UNUSED;
    String *s = need_str("string-reverse", argv[0]);
    V r = mkstrn(s->s, s->len);
    for (size_t i = 0; i < s->len; i++) STR(r)->s[i] = s->s[s->len - 1 - i];
    return r;
}
PRIM(p_string_nullp) { UNUSED; return BOOL(need_str("string-null?", argv[0])->len == 0); }
PRIM(p_string_to_utf8) {
    String *s = need_str("string->utf8", argv[0]);
    size_t a, b;
    range_args("string->utf8", argc, argv, 1, s->len, &a, &b);
    V r = mkbytes(b - a, 0);
    memcpy(((Bytes *)r)->b, s->s + a, b - a);
    return r;
}
PRIM(p_utf8_to_string) {
    need(IS(argv[0], T_BYTEVECTOR), "utf8->string", "not a bytevector", argv[0]);
    Bytes *bv = (Bytes *)argv[0];
    size_t a, b;
    range_args("utf8->string", argc, argv, 1, bv->len, &a, &b);
    return mkstrn((char *)bv->b + a, b - a);
}

// vectors
static Vector *need_vec(const char *who, V v) {
    need(IS(v, T_VECTOR), who, "not a vector", v);
    return VEC(v);
}
PRIM(p_vectorp) { UNUSED; return BOOL(IS(argv[0], T_VECTOR)); }
PRIM(p_make_vector) {
    intptr_t n = need_int("make-vector", argv[0]);
    need(n >= 0, "make-vector", "a negative length", argv[0]);
    return mkvec(n, argc > 1 ? argv[1] : FALSE);
}
PRIM(p_vector) {
    V v = mkvec(argc, FALSE);
    memcpy(VEC(v)->v, argv, argc * sizeof(V));
    return v;
}
PRIM(p_vector_length) { UNUSED; return FIX(need_vec("vector-length", argv[0])->len); }
PRIM(p_vector_ref) {
    UNUSED;
    Vector *v = need_vec("vector-ref", argv[0]);
    return v->v[need_index("vector-ref", argv[1], v->len)];
}
PRIM(p_vector_set) {
    UNUSED;
    Vector *v = need_vec("vector-set!", argv[0]);
    v->v[need_index("vector-set!", argv[1], v->len)] = argv[2];
    return UNSPEC;
}
PRIM(p_vector_to_list) {
    Vector *v = need_vec("vector->list", argv[0]);
    size_t a, b;
    range_args("vector->list", argc, argv, 1, v->len, &a, &b);
    V l = NIL;
    for (size_t i = b; i-- > a;) l = cons(v->v[i], l);
    return l;
}
PRIM(p_list_to_vector) {
    UNUSED;
    long n = list_length(argv[0]);
    need(n >= 0, "list->vector", "not a proper list", argv[0]);
    V v = mkvec(n, FALSE);
    long i = 0;
    for (V l = argv[0]; l != NIL; l = CDR(l)) VEC(v)->v[i++] = CAR(l);
    return v;
}
PRIM(p_vector_fill) {
    Vector *v = need_vec("vector-fill!", argv[0]);
    size_t a, b;
    range_args("vector-fill!", argc, argv, 2, v->len, &a, &b);
    for (size_t i = a; i < b; i++) v->v[i] = argv[1];
    return UNSPEC;
}
PRIM(p_vector_copy) {
    Vector *v = need_vec("vector-copy", argv[0]);
    size_t a, b;
    range_args("vector-copy", argc, argv, 1, v->len, &a, &b);
    V r = mkvec(b - a, FALSE);
    memcpy(VEC(r)->v, v->v + a, (b - a) * sizeof(V));
    return r;
}
PRIM(p_vector_copy_x) {
    Vector *to = need_vec("vector-copy!", argv[0]);
    size_t at = need_int("vector-copy!", argv[1]);
    Vector *from = need_vec("vector-copy!", argv[2]);
    size_t a, b;
    range_args("vector-copy!", argc, argv, 3, from->len, &a, &b);
    if (at > to->len || b - a > to->len - at) err_obj("vector-copy!", "the copy does not fit", argv[1]);
    memmove(to->v + at, from->v + a, (b - a) * sizeof(V));
    return UNSPEC;
}
PRIM(p_vector_append) {
    size_t n = 0;
    for (int i = 0; i < argc; i++) n += need_vec("vector-append", argv[i])->len;
    V r = mkvec(n, FALSE);
    n = 0;
    for (int i = 0; i < argc; i++) {
        memcpy(VEC(r)->v + n, VEC(argv[i])->v, VEC(argv[i])->len * sizeof(V));
        n += VEC(argv[i])->len;
    }
    return r;
}
PRIM(p_vector_grow) {
    UNUSED;
    Vector *v = need_vec("vector-grow", argv[0]);
    intptr_t n = need_int("vector-grow", argv[1]);
    need(n >= (intptr_t)v->len, "vector-grow", "smaller than the vector", argv[1]);
    V r = mkvec(n, FALSE);
    memcpy(VEC(r)->v, v->v, v->len * sizeof(V));
    return r;
}

// bytevectors
static Bytes *need_bytes(const char *who, V v) {
    need(IS(v, T_BYTEVECTOR), who, "not a bytevector", v);
    return (Bytes *)v;
}
static int need_byte(const char *who, V v) {
    need(IS_FIX(v) && FIXVAL(v) >= 0 && FIXVAL(v) < 256, who, "not a byte", v);
    return FIXVAL(v);
}
PRIM(p_bytevectorp) { UNUSED; return BOOL(IS(argv[0], T_BYTEVECTOR)); }
PRIM(p_make_bytevector) {
    intptr_t n = need_int("make-bytevector", argv[0]);
    need(n >= 0, "make-bytevector", "a negative length", argv[0]);
    return mkbytes(n, argc > 1 ? need_byte("make-bytevector", argv[1]) : 0);
}
PRIM(p_bytevector) {
    V b = mkbytes(argc, 0);
    for (int i = 0; i < argc; i++) ((Bytes *)b)->b[i] = need_byte("bytevector", argv[i]);
    return b;
}
PRIM(p_bytevector_length) { UNUSED; return FIX(need_bytes("bytevector-length", argv[0])->len); }
PRIM(p_bytevector_ref) {
    UNUSED;
    Bytes *b = need_bytes("bytevector-u8-ref", argv[0]);
    return FIX(b->b[need_index("bytevector-u8-ref", argv[1], b->len)]);
}
PRIM(p_bytevector_set) {
    UNUSED;
    Bytes *b = need_bytes("bytevector-u8-set!", argv[0]);
    b->b[need_index("bytevector-u8-set!", argv[1], b->len)] = need_byte("bytevector-u8-set!", argv[2]);
    return UNSPEC;
}
PRIM(p_bytevector_copy) {
    Bytes *b = need_bytes("bytevector-copy", argv[0]);
    size_t s, e;
    range_args("bytevector-copy", argc, argv, 1, b->len, &s, &e);
    V r = mkbytes(e - s, 0);
    memcpy(((Bytes *)r)->b, b->b + s, e - s);
    return r;
}
PRIM(p_bytevector_copy_x) {
    Bytes *to = need_bytes("bytevector-copy!", argv[0]);
    size_t at = need_int("bytevector-copy!", argv[1]);
    Bytes *from = need_bytes("bytevector-copy!", argv[2]);
    size_t a, b;
    range_args("bytevector-copy!", argc, argv, 3, from->len, &a, &b);
    if (at > to->len || b - a > to->len - at) err_obj("bytevector-copy!", "the copy does not fit", argv[1]);
    memmove(to->b + at, from->b + a, b - a);
    return UNSPEC;
}
PRIM(p_bytevector_append) {
    size_t n = 0;
    for (int i = 0; i < argc; i++) n += need_bytes("bytevector-append", argv[i])->len;
    V r = mkbytes(n, 0);
    n = 0;
    for (int i = 0; i < argc; i++) {
        memcpy(((Bytes *)r)->b + n, ((Bytes *)argv[i])->b, ((Bytes *)argv[i])->len);
        n += ((Bytes *)argv[i])->len;
    }
    return r;
}

// control
PRIM(p_procedurep) {
    UNUSED;
    V v = argv[0];
    return BOOL(IS(v, T_PRIM) || IS(v, T_CLOSURE) || IS(v, T_CASE) || IS(v, T_CONT));
}
PRIM(p_make_promise) {
    UNUSED;
    if (IS(argv[0], T_PROMISE)) return argv[0];
    Promise *p = alloc(T_PROMISE, sizeof(Promise));
    p->box = cons(TRUE, argv[0]);
    return (V)p;
}
PRIM(p_make_lazy) {
    UNUSED;
    Promise *p = alloc(T_PROMISE, sizeof(Promise));
    p->box = cons(FALSE, argv[0]);
    return (V)p;
}
PRIM(p_promisep) { UNUSED; return BOOL(IS(argv[0], T_PROMISE)); }
PRIM(p_promise_done) { UNUSED; need(IS(argv[0], T_PROMISE), "force", "not a promise", argv[0]); return CAR(((Promise *)argv[0])->box); }
PRIM(p_promise_value) { UNUSED; need(IS(argv[0], T_PROMISE), "force", "not a promise", argv[0]); return CDR(((Promise *)argv[0])->box); }
PRIM(p_promise_update) { // (%promise-update! new old): old takes new's state, and they share it from now on
    UNUSED;
    need(IS(argv[0], T_PROMISE), "force", "delay-force did not give a promise", argv[0]);
    Promise *n = (Promise *)argv[0], *o = (Promise *)argv[1];
    CAR(o->box) = CAR(n->box);
    CDR(o->box) = CDR(n->box);
    n->box = o->box;
    return UNSPEC;
}
PRIM(p_make_case_lambda) {
    CaseLambda *c = alloc(T_CASE, sizeof(CaseLambda));
    c->clauses = list_from(argv, argc);
    c->name = FALSE;
    return (V)c;
}
PRIM(p_make_rtd) {
    UNUSED;
    Rtd *r = alloc(T_RTD, sizeof(Rtd));
    r->name = argv[0];
    r->fields = argv[1];
    return (V)r;
}
PRIM(p_make_record) {
    Rtd *t = (Rtd *)argv[0];
    Record *r = alloc(T_RECORD, sizeof(Record) + (argc - 1) * sizeof(V));
    r->rtd = (V)t;
    r->n = argc - 1;
    memcpy(r->f, argv + 1, (argc - 1) * sizeof(V));
    return (V)r;
}
PRIM(p_record_is) { UNUSED; return BOOL(IS(argv[0], T_RECORD) && ((Record *)argv[0])->rtd == argv[1]); }
static Record *need_record(V r, V rtd, V who) {
    if (!IS(r, T_RECORD) || ((Record *)r)->rtd != rtd) {
        char buf[128];
        snprintf(buf, sizeof(buf), "not a %s", symname(((Rtd *)rtd)->name));
        err_obj(symname(who), buf, r);
    }
    return (Record *)r;
}
PRIM(p_record_ref) { UNUSED; return need_record(argv[0], argv[1], argv[3])->f[FIXVAL(argv[2])]; }
PRIM(p_record_set) { UNUSED; need_record(argv[0], argv[1], argv[4])->f[FIXVAL(argv[2])] = argv[3]; return UNSPEC; }
PRIM(p_recordp) { UNUSED; return BOOL(IS(argv[0], T_RECORD)); }
PRIM(p_make_error) { // (%make-error message irritants)
    UNUSED;
    Error *e = alloc(T_ERROR, sizeof(Error));
    e->kind = S_error;
    e->message = argv[0];
    e->irritants = argv[1];
    return (V)e;
}
PRIM(p_error_objectp) { UNUSED; return BOOL(IS(argv[0], T_ERROR)); }
PRIM(p_error_message) {
    UNUSED;
    need(IS(argv[0], T_ERROR), "error-object-message", "not an error object", argv[0]);
    return ((Error *)argv[0])->message;
}
PRIM(p_error_irritants) {
    UNUSED;
    need(IS(argv[0], T_ERROR), "error-object-irritants", "not an error object", argv[0]);
    return ((Error *)argv[0])->irritants;
}
PRIM(p_file_errorp) { UNUSED; return BOOL(IS(argv[0], T_ERROR) && ((Error *)argv[0])->kind == S_file_error); }
PRIM(p_read_errorp) { UNUSED; return BOOL(IS(argv[0], T_ERROR) && ((Error *)argv[0])->kind == S_read_error); }
PRIM(p_uncaught) { // the end of raise when no handler is left: report and go back to the top level
    UNUSED;
    pending_error = argv[0];
    longjmp(*err_jmp, 2);
}
static int exit_code(V v) {
    if (v == TRUE || v == UNSPEC) return 0;
    if (v == FALSE) return 1;
    if (IS_FIX(v)) return (int)FIXVAL(v);
    return 0;
}
PRIM(p_exit) {
    fflush(stdout);
    exit(argc ? exit_code(argv[0]) : 0);
}
PRIM(p_emergency_exit) { _exit(argc ? exit_code(argv[0]) : 0); }
PRIM(p_void) { UNUSED; return UNSPEC; }
static double now(clockid_t clk) {
    struct timespec ts;
    clock_gettime(clk, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
PRIM(p_current_second) { UNUSED; return mkflo(now(CLOCK_REALTIME)); }
PRIM(p_current_jiffy) { UNUSED; return from_i64((int64_t)(now(CLOCK_MONOTONIC) * 1e6)); }
PRIM(p_jiffies_per_second) { UNUSED; return FIX(1000000); }
PRIM(p_runtime) { UNUSED; return mkflo((double)clock() / CLOCKS_PER_SEC); }
static V command_line = 0;
PRIM(p_command_line) { UNUSED; return command_line ? command_line : NIL; }
PRIM(p_features) {
    UNUSED;
    V l = NIL;
    for (int i = 0; features[i]; i++) l = cons(intern(features[i]), l);
    return l;
}
PRIM(p_environment) {
    UNUSED;
    static Obj env_o = {T_CONST};
    return &env_o;
}
PRIM(p_getenv) {
    UNUSED;
    const char *v = getenv(need_str("get-environment-variable", argv[0])->s);
    return v ? mkstr(v) : FALSE;
}
PRIM(p_system) {
    UNUSED;
    fflush(stdout);
    return FIX(system(need_str("system", argv[0])->s));
}
PRIM(p_symbol_append) {
    V s = mkstrn("", 0);
    for (int i = 0; i < argc; i++) {
        need(IS_SYM(argv[i]), "symbol-append", "not a symbol", argv[i]);
        str_add(s, symname(argv[i]), strlen(symname(argv[i])));
    }
    return intern_n(STR(s)->s, STR(s)->len);
}
PRIM(p_macro_expand) { // (expand '(form)): what the macros at the top level turn it into
    UNUSED;
    V x = argv[0];
    for (;;) {
        if (!IS_PAIR(x) || !is_ident(CAR(x))) break;
        V m;
        special_of(CAR(x), NULL, &m);
        if (!m) break;
        x = expand_macro(m, x, NULL);
    }
    return strip(x);
}
PRIM(p_disassemble) {
    UNUSED;
    V f = argv[0];
    need(IS(f, T_CLOSURE), "disassemble", "not a compiled procedure", f);
    disassemble(cur_out, ((Closure *)f)->code, 0);
    return UNSPEC;
}

// ports
static V need_port(const char *who, V v, int dir) {
    need(IS(v, T_PORT) && (((Port *)v)->flags & dir), who, dir == P_IN ? "not an input port" : "not an output port", v);
    return v;
}
static V out_port(const char *who, int argc, V *argv, int i) { return argc > i ? need_port(who, argv[i], P_OUT) : cur_out; }
static V in_port(const char *who, int argc, V *argv, int i) { return argc > i ? need_port(who, argv[i], P_IN) : cur_in; }

PRIM(p_display) { print(out_port("display", argc, argv, 1), argv[0], false); return UNSPEC; }
PRIM(p_write) { print(out_port("write", argc, argv, 1), argv[0], true); return UNSPEC; }
PRIM(p_newline) { port_write(out_port("newline", argc, argv, 0), "\n", 1); return UNSPEC; }
PRIM(p_write_char) { port_putchar(out_port("write-char", argc, argv, 1), need_char("write-char", argv[0])); return UNSPEC; }
PRIM(p_write_u8) {
    char b = need_byte("write-u8", argv[0]);
    port_write(out_port("write-u8", argc, argv, 1), &b, 1);
    return UNSPEC;
}
PRIM(p_write_string) {
    String *s = need_str("write-string", argv[0]);
    size_t a, b;
    range_args("write-string", argc, argv, 2, s->len, &a, &b);
    port_write(out_port("write-string", argc, argv, 1), s->s + a, b - a);
    return UNSPEC;
}
static V file_error(const char *who, const char *path) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s: cannot open %s: %s", who, path, strerror(errno));
    raise_error(S_file_error, mkstr(buf), NIL);
    return UNSPEC;
}
PRIM(p_read) {
    V p = in_port("read", argc, argv, 0);
    return read_datum(p);
}
PRIM(p_read_char) {
    int c = port_getc(in_port("read-char", argc, argv, 0));
    return c == EOF ? EOFV : MKCHAR(c);
}
PRIM(p_peek_char) {
    int c = port_peek(in_port("peek-char", argc, argv, 0));
    return c == EOF ? EOFV : MKCHAR(c);
}
PRIM(p_read_u8) {
    int c = port_getc(in_port("read-u8", argc, argv, 0));
    return c == EOF ? EOFV : FIX(c);
}
PRIM(p_read_line) {
    V p = in_port("read-line", argc, argv, 0);
    V s = mkstrn("", 0);
    int c;
    bool any = false;
    while ((c = port_getc(p)) != EOF) {
        any = true;
        if (c == '\n') break;
        char ch = c;
        str_add(s, &ch, 1);
    }
    if (!any) return EOFV;
    if (STR(s)->len && STR(s)->s[STR(s)->len - 1] == '\r') STR(s)->s[--STR(s)->len] = 0;
    return s;
}
PRIM(p_read_string) { // (read-string k [port])
    intptr_t k = need_int("read-string", argv[0]);
    V p = in_port("read-string", argc, argv, 1);
    V s = mkstrn("", 0);
    int c;
    while (k-- > 0 && (c = port_getc(p)) != EOF) {
        char ch = c;
        str_add(s, &ch, 1);
    }
    return STR(s)->len ? s : EOFV;
}
PRIM(p_char_ready) { UNUSED; return TRUE; }
PRIM(p_eof_object) { UNUSED; return EOFV; }
PRIM(p_eof_objectp) { UNUSED; return BOOL(argv[0] == EOFV); }
PRIM(p_cur_in) { UNUSED; return cur_in; }
PRIM(p_cur_out) { UNUSED; return cur_out; }
PRIM(p_cur_err) { UNUSED; return cur_err; }
PRIM(p_set_cur_in) { UNUSED; cur_in = need_port("current-input-port", argv[0], P_IN); return UNSPEC; }
PRIM(p_set_cur_out) { UNUSED; cur_out = need_port("current-output-port", argv[0], P_OUT); return UNSPEC; }
PRIM(p_set_cur_err) { UNUSED; cur_err = need_port("current-error-port", argv[0], P_OUT); return UNSPEC; }
PRIM(p_open_input_file) {
    UNUSED;
    String *s = need_str("open-input-file", argv[0]);
    FILE *f = fopen(s->s, "r");
    if (!f) return file_error("open-input-file", s->s);
    return mkport(P_IN, f, s->s);
}
PRIM(p_open_output_file) {
    String *s = need_str("open-output-file", argv[0]);
    FILE *f = fopen(s->s, argc > 1 && argv[1] != FALSE ? "a" : "w");
    if (!f) return file_error("open-output-file", s->s);
    return mkport(P_OUT, f, s->s);
}
PRIM(p_open_input_string) {
    UNUSED;
    String *s = need_str("open-input-string", argv[0]);
    return mkstrport_in(s->s, s->len);
}
PRIM(p_open_output_string) { UNUSED; return mkport(P_OUT | P_STRING, NULL, NULL); }
PRIM(p_get_output_string) {
    UNUSED;
    need(IS(argv[0], T_PORT) && (((Port *)argv[0])->flags & P_STRING) && (((Port *)argv[0])->flags & P_OUT),
         "get-output-string", "not a string output port", argv[0]);
    Port *p = (Port *)argv[0];
    return mkstrn(p->buf, p->len);
}
PRIM(p_close_port) {
    UNUSED;
    need(IS(argv[0], T_PORT), "close-port", "not a port", argv[0]);
    Port *p = (Port *)argv[0];
    if ((p->flags & P_OPEN) && p->f) {
        if (p->flags & P_NOCLOSE) fflush(p->f);
        else fclose(p->f);
        if (!(p->flags & P_NOCLOSE)) p->f = NULL;
    }
    if (!(p->flags & P_NOCLOSE)) p->flags &= ~P_OPEN;
    return UNSPEC;
}
PRIM(p_flush_output) {
    V p = out_port("flush-output-port", argc, argv, 0);
    if (((Port *)p)->f) fflush(((Port *)p)->f);
    return UNSPEC;
}
PRIM(p_portp) { UNUSED; return BOOL(IS(argv[0], T_PORT)); }
PRIM(p_input_portp) { UNUSED; return BOOL(IS(argv[0], T_PORT) && (((Port *)argv[0])->flags & P_IN)); }
PRIM(p_output_portp) { UNUSED; return BOOL(IS(argv[0], T_PORT) && (((Port *)argv[0])->flags & P_OUT)); }
PRIM(p_port_openp) { UNUSED; return BOOL(IS(argv[0], T_PORT) && (((Port *)argv[0])->flags & P_OPEN)); }
PRIM(p_file_existsp) {
    UNUSED;
    struct stat st;
    return BOOL(stat(need_str("file-exists?", argv[0])->s, &st) == 0);
}
PRIM(p_delete_file) {
    UNUSED;
    String *s = need_str("delete-file", argv[0]);
    if (remove(s->s)) {
        char buf[512];
        snprintf(buf, sizeof(buf), "delete-file: cannot delete %s: %s", s->s, strerror(errno));
        raise_error(S_file_error, mkstr(buf), NIL);
    }
    return UNSPEC;
}

// (format dest fmt arg...): ~a displays, ~s writes, ~% is a newline, ~~ a tilde
PRIM(p_format) {
    int first = 1;
    V dest = argv[0], port;
    bool to_string = false;
    if (IS_STR(dest)) { // (format "fmt" args...)
        first = 0;
        to_string = true;
        port = mkport(P_OUT | P_STRING, NULL, NULL);
    } else if (dest == FALSE) {
        to_string = true;
        port = mkport(P_OUT | P_STRING, NULL, NULL);
    } else if (dest == TRUE)
        port = cur_out;
    else
        port = need_port("format", dest, P_OUT);
    if (argc <= first) err("format: no format string");
    String *f = need_str("format", argv[first]);
    int ai = first + 1;
    for (size_t i = 0; i < f->len; i++) {
        char c = f->s[i];
        if (c != '~' || i + 1 == f->len) {
            port_write(port, &c, 1);
            continue;
        }
        char d = tolower((unsigned char)f->s[++i]);
        if (d == '%' || d == 'n') port_write(port, "\n", 1);
        else if (d == '~') port_write(port, "~", 1);
        else if (strchr("asdxbo", d)) {
            if (ai >= argc) err("format: too few arguments for \"%s\"", f->s);
            V v = argv[ai++];
            if (d == 'x' || d == 'b' || d == 'o') {
                V num[2] = {v, FIX(d == 'x' ? 16 : d == 'b' ? 2 : 8)};
                v = p_number_to_string(2, num);
                d = 'a';
            }
            print(port, v, d == 's');
        } else
            err("format: unknown directive ~%c", f->s[i]);
    }
    if (to_string) return mkstrn(((Port *)port)->buf, ((Port *)port)->len);
    return UNSPEC;
}

// --- hash tables ---------------------------------------------------------------------------------

static Obj deleted_o = {T_CONST};
#define DELETED (&deleted_o)

static uint64_t mix(uint64_t h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return h;
}

static uint64_t hash_value(V v, int kind, int depth) {
    if (kind == H_EQ || !IS_PTR(v)) return mix((uint64_t)(uintptr_t)v);
    if (IS_FLO(v)) {
        double d = FLO(v);
        uint64_t b;
        memcpy(&b, &d, 8);
        return mix(b);
    }
    if (IS_BIG(v)) {
        uint64_t h = BIG(v)->sign;
        for (int i = 0; i < BIG(v)->n; i++) h = mix(h ^ BIG(v)->d[i]);
        return h;
    }
    if (kind == H_EQV) return mix((uint64_t)(uintptr_t)v);
    if (IS_STR(v)) return hash_bytes(STR(v)->s, STR(v)->len);
    if (kind == H_STRING) return mix((uint64_t)(uintptr_t)v);
    if (depth > 3) return 7;
    if (IS_PAIR(v)) return mix(hash_value(CAR(v), kind, depth + 1) * 31 + hash_value(CDR(v), kind, depth + 1));
    if (IS(v, T_VECTOR)) {
        uint64_t h = VEC(v)->len;
        for (size_t i = 0; i < VEC(v)->len && i < 8; i++) h = mix(h * 31 + hash_value(VEC(v)->v[i], kind, depth + 1));
        return h;
    }
    if (IS(v, T_BYTEVECTOR)) return hash_bytes((char *)((Bytes *)v)->b, ((Bytes *)v)->len);
    return mix((uint64_t)(uintptr_t)v);
}

static bool hash_same(int kind, V a, V b) {
    switch (kind) {
    case H_EQ: return a == b;
    case H_EQV: return eqv_p(a, b);
    case H_STRING: return IS_STR(a) && IS_STR(b) ? STR(a)->len == STR(b)->len && !memcmp(STR(a)->s, STR(b)->s, STR(a)->len) : a == b;
    default: return equal_p(a, b);
    }
}

static V mkhash(int kind, size_t cap) {
    Hash *h = alloc(T_HASH, sizeof(Hash));
    h->kind = kind;
    h->cap = cap;
    h->keys = xmalloc(cap * sizeof(V));
    h->vals = xmalloc(cap * sizeof(V));
    memset(h->keys, 0, cap * sizeof(V));
    return (V)h;
}

static long hash_find(Hash *h, V key) {
    size_t i = hash_value(key, h->kind, 0) & (h->cap - 1);
    for (;;) {
        V k = h->keys[i];
        if (!k) return -1;
        if (k != DELETED && hash_same(h->kind, k, key)) return (long)i;
        i = (i + 1) & (h->cap - 1);
    }
}

static void hash_put(Hash *h, V key, V val) {
    long at = hash_find(h, key);
    if (at >= 0) {
        h->vals[at] = val;
        return;
    }
    if ((h->used + 1) * 4 >= h->cap * 3) { // grow (and drop deleted slots)
        size_t ocap = h->cap;
        V *ok = h->keys, *ov = h->vals;
        size_t ncap = h->count * 2 + 2 > ocap / 2 ? ocap * 2 : ocap;
        h->cap = ncap;
        h->keys = xmalloc(ncap * sizeof(V));
        h->vals = xmalloc(ncap * sizeof(V));
        memset(h->keys, 0, ncap * sizeof(V));
        h->count = h->used = 0;
        for (size_t i = 0; i < ocap; i++)
            if (ok[i] && ok[i] != DELETED) hash_put(h, ok[i], ov[i]);
        free(ok);
        free(ov);
    }
    size_t i = hash_value(key, h->kind, 0) & (h->cap - 1);
    while (h->keys[i] && h->keys[i] != DELETED) i = (i + 1) & (h->cap - 1);
    if (!h->keys[i]) h->used++;
    h->keys[i] = key;
    h->vals[i] = val;
    h->count++;
}

static Hash *need_hash(const char *who, V v) {
    need(IS(v, T_HASH), who, "not a hash table", v);
    return (Hash *)v;
}

PRIM(p_make_hash_table) {
    int kind = H_EQUAL;
    if (argc && IS(argv[0], T_PRIM)) {
        PrimFn fn = ((Prim *)argv[0])->fn;
        kind = fn == p_eq ? H_EQ : fn == p_eqv ? H_EQV : fn == p_string_eq ? H_STRING : H_EQUAL;
    }
    return mkhash(kind, 16);
}
PRIM(p_make_eq_hash_table) { UNUSED; return mkhash(H_EQ, 16); }
PRIM(p_make_eqv_hash_table) { UNUSED; return mkhash(H_EQV, 16); }
PRIM(p_make_string_hash_table) { UNUSED; return mkhash(H_STRING, 16); }
PRIM(p_hash_tablep) { UNUSED; return BOOL(IS(argv[0], T_HASH)); }
PRIM(p_hash_set) { UNUSED; hash_put(need_hash("hash-table-set!", argv[0]), argv[1], argv[2]); return UNSPEC; }
PRIM(p_hash_ref_default) {
    UNUSED;
    Hash *h = need_hash("hash-table-ref/default", argv[0]);
    long at = hash_find(h, argv[1]);
    return at >= 0 ? h->vals[at] : argv[2];
}
PRIM(p_hash_delete) {
    UNUSED;
    Hash *h = need_hash("hash-table-delete!", argv[0]);
    long at = hash_find(h, argv[1]);
    if (at >= 0) {
        h->keys[at] = DELETED;
        h->vals[at] = FALSE;
        h->count--;
    }
    return UNSPEC;
}
PRIM(p_hash_contains) { UNUSED; return BOOL(hash_find(need_hash("hash-table-contains?", argv[0]), argv[1]) >= 0); }
PRIM(p_hash_count) { UNUSED; return FIX(need_hash("hash-table-count", argv[0])->count); }
static V hash_list(V t, int what, const char *who) {
    Hash *h = need_hash(who, t);
    V l = NIL;
    for (size_t i = h->cap; i-- > 0;)
        if (h->keys[i] && h->keys[i] != DELETED)
            l = cons(what == 0 ? h->keys[i] : what == 1 ? h->vals[i] : cons(h->keys[i], h->vals[i]), l);
    return l;
}
PRIM(p_hash_keys) { UNUSED; return hash_list(argv[0], 0, "hash-table-keys"); }
PRIM(p_hash_values) { UNUSED; return hash_list(argv[0], 1, "hash-table-values"); }
PRIM(p_hash_alist) { UNUSED; return hash_list(argv[0], 2, "hash-table->alist"); }
PRIM(p_hash_clear) {
    UNUSED;
    Hash *h = need_hash("hash-table-clear!", argv[0]);
    memset(h->keys, 0, h->cap * sizeof(V));
    h->count = h->used = 0;
    return UNSPEC;
}
PRIM(p_hash_copy) {
    UNUSED;
    Hash *h = need_hash("hash-table-copy", argv[0]);
    Hash *c = (Hash *)mkhash(h->kind, h->cap);
    memcpy(c->keys, h->keys, h->cap * sizeof(V));
    memcpy(c->vals, h->vals, h->cap * sizeof(V));
    c->count = h->count;
    c->used = h->used;
    return (V)c;
}
PRIM(p_equal_hash) { UNUSED; return FIX(hash_value(argv[0], H_EQUAL, 0) & 0x3FFFFFFF); }
PRIM(p_string_hash) { UNUSED; String *s = need_str("string-hash", argv[0]); return FIX(hash_bytes(s->s, s->len) & 0x3FFFFFFF); }

// --- the table of builtins -------------------------------------------------------------------------

static const struct {
    const char *name;
    PrimFn fn;
    int min, max, special, inline_op;
} prims[] = {
    {"cons", p_cons, 2, 2, SP_INLINE, OP_CONS}, {"car", p_car, 1, 1, SP_INLINE, OP_CAR},
    {"cdr", p_cdr, 1, 1, SP_INLINE, OP_CDR}, {"set-car!", p_set_car, 2, 2, 0, 0}, {"set-cdr!", p_set_cdr, 2, 2, 0, 0},
    {"caar", p_caar, 1, 1, 0, 0}, {"cadr", p_cadr, 1, 1, 0, 0}, {"cdar", p_cdar, 1, 1, 0, 0},
    {"cddr", p_cddr, 1, 1, 0, 0}, {"caddr", p_caddr, 1, 1, 0, 0}, {"cdddr", p_cdddr, 1, 1, 0, 0},
    {"caadr", p_caadr, 1, 1, 0, 0}, {"cddar", p_cddar, 1, 1, 0, 0}, {"cdadr", p_cdadr, 1, 1, 0, 0},
    {"cadar", p_cadar, 1, 1, 0, 0}, {"cadddr", p_cadddr, 1, 1, 0, 0},
    {"list", p_list, 0, -1, 0, 0}, {"cons*", p_cons_star, 1, -1, 0, 0}, {"list*", p_cons_star, 1, -1, 0, 0},
    {"length", p_length, 1, 1, 0, 0}, {"append", p_append, 0, -1, 0, 0}, {"append!", p_append, 0, -1, 0, 0},
    {"reverse", p_reverse, 1, 1, 0, 0}, {"reverse!", p_reverse, 1, 1, 0, 0}, {"list-tail", p_list_tail, 2, 2, 0, 0},
    {"list-ref", p_list_ref, 2, 2, 0, 0}, {"list-set!", p_list_set, 3, 3, 0, 0}, {"list-copy", p_list_copy, 1, 1, 0, 0},
    {"last-pair", p_last_pair, 1, 1, 0, 0}, {"last", p_last, 1, 1, 0, 0}, {"memq", p_memq, 2, 2, 0, 0},
    {"memv", p_memv, 2, 2, 0, 0}, {"%member", p_member, 2, 2, 0, 0}, {"assq", p_assq, 2, 2, 0, 0},
    {"assv", p_assv, 2, 2, 0, 0}, {"%assoc", p_assoc, 2, 2, 0, 0}, {"null?", p_nullp, 1, 1, SP_INLINE, OP_NULLP},
    {"pair?", p_pairp, 1, 1, SP_INLINE, OP_PAIRP}, {"list?", p_listp, 1, 1, 0, 0}, {"make-list", p_make_list, 1, 2, 0, 0},
    {"iota", p_iota, 1, 3, 0, 0},
    {"symbol?", p_symbolp, 1, 1, 0, 0}, {"symbol->string", p_symbol_to_string, 1, 1, 0, 0},
    {"string->symbol", p_string_to_symbol, 1, 1, 0, 0}, {"intern", p_string_to_symbol, 1, 1, 0, 0},
    {"symbol=?", p_symbol_eq, 1, -1, 0, 0}, {"symbol<?", p_symbol_lt, 1, -1, 0, 0}, {"gensym", p_gensym, 0, 1, 0, 0},
    {"generate-uninterned-symbol", p_gensym, 0, 1, 0, 0}, {"symbol-append", p_symbol_append, 0, -1, 0, 0},
    {"=", p_numeq, 1, -1, SP_INLINE, OP_NUMEQ}, {"<", p_lt, 1, -1, SP_INLINE, OP_LT}, {">", p_gt, 1, -1, SP_INLINE, OP_GT},
    {"<=", p_le, 1, -1, SP_INLINE, OP_LE}, {">=", p_ge, 1, -1, SP_INLINE, OP_GE}, {"+", p_add, 0, -1, SP_INLINE, OP_ADD},
    {"*", p_mul, 0, -1, 0, 0}, {"-", p_sub, 1, -1, SP_INLINE, OP_SUB}, {"/", p_div, 1, -1, 0, 0},
    {"quotient", p_quotient, 2, 2, 0, 0}, {"remainder", p_remainder, 2, 2, 0, 0}, {"modulo", p_modulo, 2, 2, 0, 0},
    {"truncate-quotient", p_quotient, 2, 2, 0, 0}, {"truncate-remainder", p_remainder, 2, 2, 0, 0},
    {"floor-quotient", p_floor_quotient, 2, 2, 0, 0}, {"floor-remainder", p_modulo, 2, 2, 0, 0},
    {"floor/", p_floor_div, 2, 2, 0, 0}, {"truncate/", p_truncate_div, 2, 2, 0, 0}, {"abs", p_abs, 1, 1, 0, 0},
    {"magnitude", p_abs, 1, 1, 0, 0}, {"min", p_min, 1, -1, 0, 0}, {"max", p_max, 1, -1, 0, 0},
    {"gcd", p_gcd, 0, -1, 0, 0}, {"lcm", p_lcm, 0, -1, 0, 0}, {"floor", p_floor, 1, 1, 0, 0},
    {"ceiling", p_ceiling, 1, 1, 0, 0}, {"truncate", p_truncate, 1, 1, 0, 0}, {"round", p_round, 1, 1, 0, 0},
    {"number?", p_numberp, 1, 1, 0, 0}, {"complex?", p_numberp, 1, 1, 0, 0}, {"real?", p_numberp, 1, 1, 0, 0},
    {"rational?", p_rationalp, 1, 1, 0, 0}, {"integer?", p_integerp, 1, 1, 0, 0}, {"exact?", p_exactp, 1, 1, 0, 0},
    {"inexact?", p_inexactp, 1, 1, 0, 0}, {"exact-integer?", p_exact_intp, 1, 1, 0, 0},
    {"exact-rational?", p_exact_intp, 1, 1, 0, 0}, {"exact-nonnegative-integer?", p_exact_nonneg_intp, 1, 1, 0, 0},
    {"nan?", p_nanp, 1, 1, 0, 0}, {"infinite?", p_infinitep, 1, 1, 0, 0}, {"finite?", p_finitep, 1, 1, 0, 0},
    {"zero?", p_zerop, 1, 1, 0, 0}, {"positive?", p_positivep, 1, 1, 0, 0}, {"negative?", p_negativep, 1, 1, 0, 0},
    {"odd?", p_oddp, 1, 1, 0, 0}, {"even?", p_evenp, 1, 1, 0, 0}, {"exact", p_exact, 1, 1, 0, 0},
    {"inexact", p_inexact, 1, 1, 0, 0}, {"inexact->exact", p_exact, 1, 1, 0, 0},
    {"exact->inexact", p_inexact, 1, 1, 0, 0}, {"sqrt", p_sqrt, 1, 1, 0, 0},
    {"exact-integer-sqrt", p_exact_isqrt, 1, 1, 0, 0}, {"expt", p_expt, 2, 2, 0, 0}, {"square", p_square, 1, 1, 0, 0},
    {"1+", p_add1, 1, 1, 0, 0}, {"1-", p_sub1, 1, 1, 0, 0}, {"-1+", p_sub1, 1, 1, 0, 0}, {"exp", p_exp, 1, 1, 0, 0},
    {"log", p_log, 1, 2, 0, 0}, {"sin", p_sin, 1, 1, 0, 0}, {"cos", p_cos, 1, 1, 0, 0}, {"tan", p_tan, 1, 1, 0, 0},
    {"asin", p_asin, 1, 1, 0, 0}, {"acos", p_acos, 1, 1, 0, 0}, {"atan", p_atan, 1, 2, 0, 0},
    {"number->string", p_number_to_string, 1, 2, 0, 0}, {"string->number", p_string_to_number, 1, 2, 0, 0},
    {"numerator", p_numerator, 1, 1, 0, 0}, {"denominator", p_denominator, 1, 1, 0, 0},
    {"random", p_random, 1, 2, 0, 0},
    {"not", p_not, 1, 1, SP_INLINE, OP_NOT}, {"boolean?", p_booleanp, 1, 1, 0, 0}, {"boolean=?", p_boolean_eq, 2, -1, 0, 0},
    {"eq?", p_eq, 2, 2, SP_INLINE, OP_EQ}, {"eqv?", p_eqv, 2, 2, 0, 0}, {"equal?", p_equal, 2, 2, 0, 0},
    {"char?", p_charp, 1, 1, 0, 0}, {"char->integer", p_char_to_integer, 1, 1, 0, 0},
    {"integer->char", p_integer_to_char, 1, 1, 0, 0}, {"char=?", p_char_eq, 1, -1, 0, 0},
    {"char<?", p_char_lt, 1, -1, 0, 0}, {"char>?", p_char_gt, 1, -1, 0, 0}, {"char<=?", p_char_le, 1, -1, 0, 0},
    {"char>=?", p_char_ge, 1, -1, 0, 0}, {"char-ci=?", p_char_ci_eq, 1, -1, 0, 0},
    {"char-ci<?", p_char_ci_lt, 1, -1, 0, 0}, {"char-ci>?", p_char_ci_gt, 1, -1, 0, 0},
    {"char-upcase", p_char_upcase, 1, 1, 0, 0}, {"char-downcase", p_char_downcase, 1, 1, 0, 0},
    {"char-foldcase", p_char_downcase, 1, 1, 0, 0}, {"char-alphabetic?", p_char_alphabetic, 1, 1, 0, 0},
    {"char-numeric?", p_char_numeric, 1, 1, 0, 0}, {"char-whitespace?", p_char_whitespace, 1, 1, 0, 0},
    {"char-upper-case?", p_char_upper, 1, 1, 0, 0}, {"char-lower-case?", p_char_lower, 1, 1, 0, 0},
    {"digit-value", p_digit_value, 1, 1, 0, 0},
    {"string?", p_stringp, 1, 1, 0, 0}, {"make-string", p_make_string, 1, 2, 0, 0}, {"string", p_string, 0, -1, 0, 0},
    {"string-length", p_string_length, 1, 1, 0, 0}, {"string-ref", p_string_ref, 2, 2, 0, 0},
    {"string-set!", p_string_set, 3, 3, 0, 0}, {"substring", p_substring, 2, 3, 0, 0},
    {"string-copy", p_substring, 1, 3, 0, 0}, {"string-append", p_string_append, 0, -1, 0, 0},
    {"string-copy!", p_string_copy_x, 3, 5, 0, 0}, {"string-fill!", p_string_fill, 2, 4, 0, 0},
    {"string->list", p_string_to_list, 1, 3, 0, 0}, {"list->string", p_list_to_string, 1, 1, 0, 0},
    {"string->vector", p_string_to_vector, 1, 3, 0, 0}, {"vector->string", p_vector_to_string, 1, 3, 0, 0},
    {"string=?", p_string_eq, 1, -1, 0, 0}, {"string<?", p_string_lt, 1, -1, 0, 0},
    {"string>?", p_string_gt, 1, -1, 0, 0}, {"string<=?", p_string_le, 1, -1, 0, 0},
    {"string>=?", p_string_ge, 1, -1, 0, 0}, {"string-ci=?", p_string_ci_eq, 1, -1, 0, 0},
    {"string-ci<?", p_string_ci_lt, 1, -1, 0, 0}, {"string-upcase", p_string_upcase, 1, 1, 0, 0},
    {"string-downcase", p_string_downcase, 1, 1, 0, 0}, {"string-foldcase", p_string_downcase, 1, 1, 0, 0},
    {"string-search-forward", p_string_search_forward, 2, 3, 0, 0}, {"string-contains", p_string_contains, 2, 2, 0, 0},
    {"string-index", p_string_index, 2, 2, 0, 0}, {"string-join", p_string_join, 1, 2, 0, 0},
    {"string-split", p_string_split, 2, 2, 0, 0}, {"string-trim", p_string_trim, 1, 1, 0, 0},
    {"string-trim-left", p_string_trim_left, 1, 1, 0, 0}, {"string-trim-right", p_string_trim_right, 1, 1, 0, 0},
    {"string-prefix?", p_string_prefixp, 2, 2, 0, 0}, {"string-suffix?", p_string_suffixp, 2, 2, 0, 0},
    {"string-pad-left", p_string_pad_left, 2, 3, 0, 0}, {"string-pad-right", p_string_pad_right, 2, 3, 0, 0},
    {"string-reverse", p_string_reverse, 1, 1, 0, 0}, {"string-null?", p_string_nullp, 1, 1, 0, 0},
    {"string->utf8", p_string_to_utf8, 1, 3, 0, 0}, {"utf8->string", p_utf8_to_string, 1, 3, 0, 0},
    {"vector?", p_vectorp, 1, 1, 0, 0}, {"make-vector", p_make_vector, 1, 2, 0, 0}, {"vector", p_vector, 0, -1, 0, 0},
    {"vector-length", p_vector_length, 1, 1, 0, 0}, {"vector-ref", p_vector_ref, 2, 2, 0, 0},
    {"vector-set!", p_vector_set, 3, 3, 0, 0}, {"vector->list", p_vector_to_list, 1, 3, 0, 0},
    {"list->vector", p_list_to_vector, 1, 1, 0, 0}, {"vector-fill!", p_vector_fill, 2, 4, 0, 0},
    {"vector-copy", p_vector_copy, 1, 3, 0, 0}, {"subvector", p_vector_copy, 3, 3, 0, 0},
    {"vector-copy!", p_vector_copy_x, 3, 5, 0, 0}, {"vector-append", p_vector_append, 0, -1, 0, 0},
    {"vector-grow", p_vector_grow, 2, 2, 0, 0},
    {"bytevector?", p_bytevectorp, 1, 1, 0, 0}, {"make-bytevector", p_make_bytevector, 1, 2, 0, 0},
    {"bytevector", p_bytevector, 0, -1, 0, 0}, {"bytevector-length", p_bytevector_length, 1, 1, 0, 0},
    {"bytevector-u8-ref", p_bytevector_ref, 2, 2, 0, 0}, {"bytevector-u8-set!", p_bytevector_set, 3, 3, 0, 0},
    {"bytevector-copy", p_bytevector_copy, 1, 3, 0, 0}, {"bytevector-copy!", p_bytevector_copy_x, 3, 5, 0, 0},
    {"bytevector-append", p_bytevector_append, 0, -1, 0, 0},
    {"procedure?", p_procedurep, 1, 1, 0, 0}, {"apply", NULL, 2, -1, SP_APPLY, 0},
    {"%call/cc", NULL, 1, 1, SP_CALLCC, 0}, {"values", NULL, 0, -1, SP_VALUES, 0},
    {"call-with-values", NULL, 2, 2, SP_CALL_WITH_VALUES, 0}, {"eval", NULL, 1, 2, SP_EVAL, 0},
    {"load", NULL, 1, 2, SP_LOAD, 0},
    {"make-promise", p_make_promise, 1, 1, 0, 0}, {"%make-lazy", p_make_lazy, 1, 1, 0, 0},
    {"promise?", p_promisep, 1, 1, 0, 0}, {"%promise-done?", p_promise_done, 1, 1, 0, 0},
    {"%promise-value", p_promise_value, 1, 1, 0, 0}, {"%promise-update!", p_promise_update, 2, 2, 0, 0},
    {"%make-case-lambda", p_make_case_lambda, 0, -1, 0, 0}, {"%make-rtd", p_make_rtd, 2, 2, 0, 0},
    {"%make-record", p_make_record, 1, -1, 0, 0}, {"%record-is?", p_record_is, 2, 2, 0, 0},
    {"%record-ref", p_record_ref, 4, 4, 0, 0}, {"%record-set!", p_record_set, 5, 5, 0, 0},
    {"record?", p_recordp, 1, 1, 0, 0}, {"%make-error", p_make_error, 2, 2, 0, 0},
    {"error-object?", p_error_objectp, 1, 1, 0, 0}, {"condition?", p_error_objectp, 1, 1, 0, 0},
    {"error-object-message", p_error_message, 1, 1, 0, 0}, {"error-object-irritants", p_error_irritants, 1, 1, 0, 0},
    {"file-error?", p_file_errorp, 1, 1, 0, 0}, {"read-error?", p_read_errorp, 1, 1, 0, 0},
    {"%uncaught", p_uncaught, 1, 1, 0, 0}, {"exit", p_exit, 0, 1, 0, 0}, {"emergency-exit", p_emergency_exit, 0, 1, 0, 0},
    {"void", p_void, 0, -1, 0, 0}, {"current-second", p_current_second, 0, 0, 0, 0},
    {"current-jiffy", p_current_jiffy, 0, 0, 0, 0}, {"jiffies-per-second", p_jiffies_per_second, 0, 0, 0, 0},
    {"runtime", p_runtime, 0, 0, 0, 0}, {"real-time", p_current_jiffy, 0, 0, 0, 0},
    {"command-line", p_command_line, 0, 0, 0, 0}, {"features", p_features, 0, 0, 0, 0},
    {"interaction-environment", p_environment, 0, 0, 0, 0}, {"scheme-report-environment", p_environment, 0, 1, 0, 0},
    {"null-environment", p_environment, 0, 1, 0, 0}, {"environment", p_environment, 0, -1, 0, 0},
    {"system-global-environment", p_environment, 0, 0, 0, 0},
    {"get-environment-variable", p_getenv, 1, 1, 0, 0}, {"system", p_system, 1, 1, 0, 0},
    {"expand", p_macro_expand, 1, 1, 0, 0}, {"disassemble", p_disassemble, 1, 1, 0, 0},
    {"display", p_display, 1, 2, 0, 0}, {"write", p_write, 1, 2, 0, 0}, {"write-simple", p_write, 1, 2, 0, 0},
    {"write-shared", p_write, 1, 2, 0, 0}, {"newline", p_newline, 0, 1, 0, 0}, {"write-char", p_write_char, 1, 2, 0, 0},
    {"write-u8", p_write_u8, 1, 2, 0, 0}, {"write-string", p_write_string, 1, 4, 0, 0}, {"read", p_read, 0, 1, 0, 0},
    {"read-char", p_read_char, 0, 1, 0, 0}, {"peek-char", p_peek_char, 0, 1, 0, 0}, {"read-u8", p_read_u8, 0, 1, 0, 0},
    {"read-line", p_read_line, 0, 1, 0, 0}, {"read-string", p_read_string, 1, 2, 0, 0},
    {"char-ready?", p_char_ready, 0, 1, 0, 0}, {"eof-object", p_eof_object, 0, 0, 0, 0},
    {"eof-object?", p_eof_objectp, 1, 1, 0, 0}, {"%current-input-port", p_cur_in, 0, 0, 0, 0},
    {"%current-output-port", p_cur_out, 0, 0, 0, 0}, {"%current-error-port", p_cur_err, 0, 0, 0, 0},
    {"%set-current-input-port!", p_set_cur_in, 1, 1, 0, 0}, {"%set-current-output-port!", p_set_cur_out, 1, 1, 0, 0},
    {"%set-current-error-port!", p_set_cur_err, 1, 1, 0, 0}, {"open-input-file", p_open_input_file, 1, 1, 0, 0},
    {"open-output-file", p_open_output_file, 1, 2, 0, 0}, {"open-input-string", p_open_input_string, 1, 1, 0, 0},
    {"open-output-string", p_open_output_string, 0, 0, 0, 0}, {"get-output-string", p_get_output_string, 1, 1, 0, 0},
    {"close-port", p_close_port, 1, 1, 0, 0}, {"close-input-port", p_close_port, 1, 1, 0, 0},
    {"close-output-port", p_close_port, 1, 1, 0, 0}, {"flush-output-port", p_flush_output, 0, 1, 0, 0},
    {"flush-output", p_flush_output, 0, 1, 0, 0}, {"port?", p_portp, 1, 1, 0, 0},
    {"input-port?", p_input_portp, 1, 1, 0, 0}, {"output-port?", p_output_portp, 1, 1, 0, 0},
    {"textual-port?", p_portp, 1, 1, 0, 0}, {"binary-port?", p_portp, 1, 1, 0, 0},
    {"input-port-open?", p_port_openp, 1, 1, 0, 0}, {"output-port-open?", p_port_openp, 1, 1, 0, 0},
    {"file-exists?", p_file_existsp, 1, 1, 0, 0}, {"delete-file", p_delete_file, 1, 1, 0, 0},
    {"format", p_format, 1, -1, 0, 0},
    {"make-hash-table", p_make_hash_table, 0, -1, 0, 0}, {"make-equal-hash-table", p_make_hash_table, 0, 1, 0, 0},
    {"make-strong-eqv-hash-table", p_make_eqv_hash_table, 0, 1, 0, 0},
    {"make-eqv-hash-table", p_make_eqv_hash_table, 0, 1, 0, 0}, {"make-eq-hash-table", p_make_eq_hash_table, 0, 1, 0, 0},
    {"make-strong-eq-hash-table", p_make_eq_hash_table, 0, 1, 0, 0},
    {"make-string-hash-table", p_make_string_hash_table, 0, 1, 0, 0}, {"hash-table?", p_hash_tablep, 1, 1, 0, 0},
    {"hash-table-set!", p_hash_set, 3, 3, 0, 0}, {"hash-table/put!", p_hash_set, 3, 3, 0, 0},
    {"hash-table-ref/default", p_hash_ref_default, 3, 3, 0, 0}, {"hash-table/get", p_hash_ref_default, 3, 3, 0, 0},
    {"%hash-ref", p_hash_ref_default, 3, 3, 0, 0}, {"hash-table-delete!", p_hash_delete, 2, 2, 0, 0},
    {"hash-table/remove!", p_hash_delete, 2, 2, 0, 0}, {"hash-table-contains?", p_hash_contains, 2, 2, 0, 0},
    {"hash-table-exists?", p_hash_contains, 2, 2, 0, 0}, {"hash-table-count", p_hash_count, 1, 1, 0, 0},
    {"hash-table-size", p_hash_count, 1, 1, 0, 0}, {"hash-table/count", p_hash_count, 1, 1, 0, 0},
    {"hash-table-keys", p_hash_keys, 1, 1, 0, 0}, {"hash-table/key-list", p_hash_keys, 1, 1, 0, 0},
    {"hash-table-values", p_hash_values, 1, 1, 0, 0}, {"hash-table/datum-list", p_hash_values, 1, 1, 0, 0},
    {"hash-table->alist", p_hash_alist, 1, 1, 0, 0}, {"hash-table-clear!", p_hash_clear, 1, 1, 0, 0},
    {"hash-table-copy", p_hash_copy, 1, 2, 0, 0}, {"equal-hash", p_equal_hash, 1, 2, 0, 0},
    {"hash", p_equal_hash, 1, 2, 0, 0}, {"string-hash", p_string_hash, 1, 2, 0, 0},
};

static V prim_value(const char *name) { return SYM(intern(name))->value; }

static void mark_globals(void) {
    mark(cur_in);
    mark(cur_out);
    mark(cur_err);
    if (command_line) mark(command_line);
    V ps[] = {P_cons, P_list, P_append, P_list_to_vector, P_memv, P_make_promise, P_make_lazy, P_make_case,
              P_make_rtd, P_make_record, P_record_is, P_record_ref, P_record_set, P_call_with_values,
              P_values_list, P_dynamic_wind};
    for (size_t i = 0; i < sizeof(ps) / sizeof(ps[0]); i++)
        if (ps[i]) mark(ps[i]);
}

// --- errors at the top level ---------------------------------------------------------------------

static const char *err_where; // "file.scm:12" while a file's form runs

static void report_error(V e) {
    fflush(stdout);
    V port = mkport(P_OUT, stderr, NULL);
    ((Port *)port)->flags |= P_NOCLOSE;
    if (err_where) port_printf(port, "%s: ", err_where);
    port_puts(port, "Error: ");
    if (IS(e, T_ERROR)) {
        print(port, ((Error *)e)->message, false);
        for (V l = ((Error *)e)->irritants; IS_PAIR(l); l = CDR(l)) {
            port_puts(port, " ");
            print(port, CAR(l), true);
        }
    } else {
        port_puts(port, "uncaught exception: ");
        print(port, e, true);
    }
    port_puts(port, "\n");
    // where it happened: the procedure running and the ones waiting for it
    const char *names[8];
    int counts[8], n = 0;
    if (code && IS_SYM(code->name) && !code->h.flags) names[n] = symname(code->name), counts[n++] = 1;
    for (size_t i = sp; i-- > 0 && n < 8;)
        if (IS_PTR(stk[i]) && stk[i] && TYPE(stk[i]) == T_CODE) {
            V name = ((Code *)stk[i])->name;
            if (!IS_SYM(name) || ((Code *)stk[i])->h.flags) continue;
            if (n && names[n - 1] == symname(name)) counts[n - 1]++;
            else names[n] = symname(name), counts[n++] = 1;
        }
    if (n) {
        port_puts(port, "  in ");
        for (int i = 0; i < n; i++) {
            port_printf(port, i ? ", called from %s" : "%s", names[i]);
            if (counts[i] > 1) port_printf(port, " (%d times)", counts[i]);
        }
        port_puts(port, "\n");
    }
    fflush(stderr);
}

// --- files ---------------------------------------------------------------------------------------

static V read_port_forms(V port) {
    V head = NIL, *t = &head;
    for (;;) {
        V x = read_datum(port);
        if (x == EOFV) break;
        *t = cons(x, NIL), t = &CDR(*t);
    }
    return head;
}

static FILE *open_source(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    // a #! line at the top (a script) is skipped
    int c1 = getc(f), c2 = getc(f);
    if (c1 == '#' && c2 == '!') {
        int c3 = getc(f);
        if (c3 == '/' || c3 == ' ') {
            int c;
            while ((c = getc(f)) != EOF && c != '\n') {
            }
            return f;
        }
    }
    rewind(f);
    return f;
}

static V read_file_forms(const char *path, const char *who) {
    FILE *f = open_source(path);
    if (!f) file_error(who, path);
    V port = mkport(P_IN, f, path);
    V forms = read_port_forms(port);
    p_close_port(1, &port);
    return forms;
}

static V compile_file_forms(V forms) { return compile_toplevel(cons(K[SF_BEGIN], forms), FALSE); }

static V include_file(V name, V form) {
    if (!IS_STR(name)) syntax_err("include takes file names", form);
    return read_file_forms(STR(name)->s, "include");
}

// --- start up ------------------------------------------------------------------------------------

static const char prelude[] =
    "(define (caaar x) (car (caar x)))\n"
    "(define (cdaar x) (cdr (caar x)))\n"
    "(define (cddddr x) (cdr (cdddr x)))\n"
    "(define (first l) (car l))\n"
    "(define (second l) (cadr l))\n"
    "(define (third l) (caddr l))\n"
    "(define (fourth l) (cadddr l))\n"
    "(define (fifth l) (car (cddddr l)))\n"
    "(define %winders '())\n"
    "(define %handlers '())\n"
    "(define (%common-tail x y)\n"
    "  (let ((lx (length x)) (ly (length y)))\n"
    "    (do ((x (if (> lx ly) (list-tail x (- lx ly)) x) (cdr x))\n"
    "         (y (if (> ly lx) (list-tail y (- ly lx)) y) (cdr y)))\n"
    "        ((eq? x y) x))))\n"
    "(define (%travel-to target)\n"
    "  (let ((common (%common-tail target %winders)))\n"
    "    (let unwind ()\n"
    "      (unless (eq? %winders common)\n"
    "        (let ((w (car %winders)))\n"
    "          (set! %winders (cdr %winders))\n"
    "          ((cdr w))\n"
    "          (unwind))))\n"
    "    (let rewind ((ws target))\n"
    "      (unless (eq? ws common)\n"
    "        (rewind (cdr ws))\n"
    "        ((caar ws))\n"
    "        (set! %winders ws)))))\n"
    "(define (dynamic-wind before thunk after)\n"
    "  (before)\n"
    "  (set! %winders (cons (cons before after) %winders))\n"
    "  (call-with-values thunk\n"
    "    (lambda results\n"
    "      (set! %winders (cdr %winders))\n"
    "      (after)\n"
    "      (apply values results))))\n"
    "(define (call-with-current-continuation f)\n"
    "  (%call/cc\n"
    "   (lambda (k)\n"
    "     (let ((winders %winders) (handlers %handlers))\n"
    "       (f (lambda vals\n"
    "            (unless (eq? %winders winders) (%travel-to winders))\n"
    "            (set! %handlers handlers)\n"
    "            (apply k vals)))))))\n"
    "(define call/cc call-with-current-continuation)\n"
    "(define (call-with-escape-continuation f) (call/cc f))\n"
    "(define within-continuation (lambda (k thunk) (call-with-values thunk k)))\n"
    "(define (with-exception-handler handler thunk)\n"
    "  (let ((outer %handlers))\n"
    "    (dynamic-wind\n"
    "     (lambda () (set! %handlers (cons handler outer)))\n"
    "     thunk\n"
    "     (lambda () (set! %handlers outer)))))\n"
    "(define (raise-continuable obj)\n"
    "  (if (null? %handlers)\n"
    "      (%uncaught obj)\n"
    "      (let ((handler (car %handlers)) (saved %handlers))\n"
    "        (set! %handlers (cdr saved))\n"
    "        (call-with-values (lambda () (handler obj))\n"
    "          (lambda results\n"
    "            (set! %handlers saved)\n"
    "            (apply values results))))))\n"
    "(define (raise obj)\n"
    "  (if (null? %handlers)\n"
    "      (%uncaught obj)\n"
    "      (let ((handler (car %handlers)))\n"
    "        (set! %handlers (cdr %handlers))\n"
    "        (handler obj)\n"
    "        (raise obj))))\n"
    "(define (%message->string m)\n"
    "  (if (string? m) m (call-with-output-string (lambda (p) (display m p)))))\n"
    "(define (error message . irritants)\n"
    "  (raise (%make-error (%message->string message) irritants)))\n"
    "(define (error-message e) (error-object-message e))\n"
    "(define (error-irritants e) (error-object-irritants e))\n"
    "(define (error-object-message* e) (if (error-object? e) (error-object-message e) e))\n"
    "(define (condition/report-string e)\n"
    "  (if (error-object? e)\n"
    "      (call-with-output-string\n"
    "       (lambda (p)\n"
    "         (display (error-object-message e) p)\n"
    "         (for-each (lambda (x) (display \" \" p) (write x p)) (error-object-irritants e))))\n"
    "      (call-with-output-string (lambda (p) (write e p)))))\n"
    "(define-syntax guard\n"
    "  (syntax-rules ()\n"
    "    ((_ (var clause ...) body ...)\n"
    "     ((call/cc\n"
    "       (lambda (guard-k)\n"
    "         (with-exception-handler\n"
    "          (lambda (condition)\n"
    "            ((call/cc\n"
    "              (lambda (handler-k)\n"
    "                (guard-k\n"
    "                 (lambda ()\n"
    "                   (let ((var condition))\n"
    "                     (%guard-clauses (handler-k (lambda () (raise-continuable condition)))\n"
    "                                     clause ...))))))))\n"
    "          (lambda ()\n"
    "            (call-with-values (lambda () body ...)\n"
    "              (lambda args (guard-k (lambda () (apply values args)))))))))))))\n"
    "(define-syntax %guard-clauses\n"
    "  (syntax-rules (else =>)\n"
    "    ((_ reraise) reraise)\n"
    "    ((_ reraise (else e ...)) (begin e ...))\n"
    "    ((_ reraise (test => f) clause ...)\n"
    "     (let ((t test)) (if t (f t) (%guard-clauses reraise clause ...))))\n"
    "    ((_ reraise (test) clause ...)\n"
    "     (let ((t test)) (if t t (%guard-clauses reraise clause ...))))\n"
    "    ((_ reraise (test e ...) clause ...)\n"
    "     (if test (begin e ...) (%guard-clauses reraise clause ...)))))\n"
    "(define-syntax assert\n"
    "  (syntax-rules ()\n"
    "    ((_ e) (if e #t (error \"assertion failed:\" 'e)))))\n"
    "(define %param-set (list 'set))\n"
    "(define %param-convert (list 'convert))\n"
    "(define (make-parameter value . converter)\n"
    "  (let ((convert (if (pair? converter) (car converter) (lambda (x) x))))\n"
    "    (set! value (convert value))\n"
    "    (lambda args\n"
    "      (cond ((null? args) value)\n"
    "            ((eq? (car args) %param-set) (set! value (cadr args)))\n"
    "            ((eq? (car args) %param-convert) (convert (cadr args)))\n"
    "            (else (set! value (convert (car args))))))))\n"
    "(define-syntax parameterize\n"
    "  (syntax-rules ()\n"
    "    ((_ () body ...) (let () body ...))\n"
    "    ((_ ((p v) rest ...) body ...)\n"
    "     (let* ((param p) (new (param %param-convert v)) (old #f))\n"
    "       (dynamic-wind\n"
    "        (lambda () (set! old (param)) (param %param-set new))\n"
    "        (lambda () (parameterize (rest ...) body ...))\n"
    "        (lambda () (param %param-set old)))))))\n"
    "(define (%port-parameter get set)\n"
    "  (lambda args\n"
    "    (cond ((null? args) (get))\n"
    "          ((eq? (car args) %param-set) (set (cadr args)))\n"
    "          ((eq? (car args) %param-convert) (cadr args))\n"
    "          (else (set (car args))))))\n"
    "(define current-input-port (%port-parameter %current-input-port %set-current-input-port!))\n"
    "(define current-output-port (%port-parameter %current-output-port %set-current-output-port!))\n"
    "(define current-error-port (%port-parameter %current-error-port %set-current-error-port!))\n"
    "(define-syntax receive\n"
    "  (syntax-rules ()\n"
    "    ((_ formals expr body ...)\n"
    "     (call-with-values (lambda () expr) (lambda formals body ...)))))\n"
    "(define-syntax let*-values\n"
    "  (syntax-rules ()\n"
    "    ((_ () body ...) (let () body ...))\n"
    "    ((_ ((formals expr) rest ...) body ...)\n"
    "     (call-with-values (lambda () expr)\n"
    "       (lambda formals (let*-values (rest ...) body ...))))))\n"
    "(define-syntax let-values\n"
    "  (syntax-rules ()\n"
    "    ((_ bindings body ...) (let*-values bindings body ...))))\n"
    "(define (force p)\n"
    "  (if (promise? p)\n"
    "      (let loop ()\n"
    "        (if (%promise-done? p)\n"
    "            (%promise-value p)\n"
    "            (let ((p2 ((%promise-value p))))\n"
    "              (unless (%promise-done? p) (%promise-update! p2 p))\n"
    "              (loop))))\n"
    "      p))\n"
    "(define make-lazy-promise %make-lazy)\n"
    "(define the-empty-stream '())\n"
    "(define stream-nil '())\n"
    "(define (stream-pair? s) (and (pair? s) (promise? (cdr s))))\n"
    "(define (stream-null? s) (null? s))\n"
    "(define empty-stream? stream-null?)\n"
    "(define (stream-car s) (car s))\n"
    "(define (stream-cdr s) (force (cdr s)))\n"
    "(define (stream-head s n) (if (= n 0) '() (cons (stream-car s) (stream-head (stream-cdr s) (- n 1)))))\n"
    "(define (stream-tail s n) (if (= n 0) s (stream-tail (stream-cdr s) (- n 1))))\n"
    "(define (stream-ref s n) (stream-car (stream-tail s n)))\n"
    "(define (stream . items) (if (null? items) '() (cons-stream (car items) (apply stream (cdr items)))))\n"
    "(define (stream->list s . n)\n"
    "  (let loop ((s s) (n (if (pair? n) (car n) -1)) (acc '()))\n"
    "    (if (or (null? s) (= n 0)) (reverse acc) (loop (stream-cdr s) (- n 1) (cons (stream-car s) acc)))))\n"
    "(define (%cars ls) (if (null? ls) '() (cons (caar ls) (%cars (cdr ls)))))\n"
    "(define (%cdrs ls) (if (null? ls) '() (cons (cdar ls) (%cdrs (cdr ls)))))\n"
    "(define (%all-pairs? ls) (or (null? ls) (and (pair? (car ls)) (%all-pairs? (cdr ls)))))\n"
    "(define (map f l . ls)\n"
    "  (if (null? ls)\n"
    "      (let loop ((l l) (acc '()))\n"
    "        (if (pair? l) (loop (cdr l) (cons (f (car l)) acc)) (reverse! acc)))\n"
    "      (let loop ((ls (cons l ls)) (acc '()))\n"
    "        (if (%all-pairs? ls) (loop (%cdrs ls) (cons (apply f (%cars ls)) acc)) (reverse! acc)))))\n"
    "(define (for-each f l . ls)\n"
    "  (if (null? ls)\n"
    "      (let loop ((l l))\n"
    "        (when (pair? l) (f (car l)) (loop (cdr l))))\n"
    "      (let loop ((ls (cons l ls)))\n"
    "        (when (%all-pairs? ls) (apply f (%cars ls)) (loop (%cdrs ls))))))\n"
    "(define (append-map f . ls) (apply append (apply map f ls)))\n"
    "(define (filter-map f . ls) (filter (lambda (x) x) (apply map f ls)))\n"
    "(define (vector-map f v . vs) (list->vector (apply map f (vector->list v) (map vector->list vs))))\n"
    "(define (vector-for-each f v . vs) (apply for-each f (vector->list v) (map vector->list vs)))\n"
    "(define (string-map f s . ss) (list->string (apply map f (string->list s) (map string->list ss))))\n"
    "(define (string-for-each f s . ss) (apply for-each f (string->list s) (map string->list ss)))\n"
    "(define (string-count s pred)\n"
    "  (let loop ((l (string->list s)) (n 0))\n"
    "    (if (null? l) n (loop (cdr l) (if (pred (car l)) (+ n 1) n)))))\n"
    "(define (filter pred l)\n"
    "  (let loop ((l l) (acc '()))\n"
    "    (cond ((null? l) (reverse! acc))\n"
    "          ((pred (car l)) (loop (cdr l) (cons (car l) acc)))\n"
    "          (else (loop (cdr l) acc)))))\n"
    "(define (remove pred l) (filter (lambda (x) (not (pred x))) l))\n"
    "(define (partition pred l) (values (filter pred l) (remove pred l)))\n"
    "(define (delete x l . eq)\n"
    "  (let ((same? (if (pair? eq) (car eq) equal?)))\n"
    "    (filter (lambda (y) (not (same? x y))) l)))\n"
    "(define delete! delete)\n"
    "(define (delete-duplicates l . eq)\n"
    "  (let ((same? (if (pair? eq) (car eq) equal?)))\n"
    "    (let loop ((l l) (acc '()))\n"
    "      (cond ((null? l) (reverse! acc))\n"
    "            ((let seen ((a acc)) (and (pair? a) (or (same? (car a) (car l)) (seen (cdr a)))))\n"
    "             (loop (cdr l) acc))\n"
    "            (else (loop (cdr l) (cons (car l) acc)))))))\n"
    "(define (fold-left f init l . ls)\n"
    "  (if (null? ls)\n"
    "      (let loop ((acc init) (l l))\n"
    "        (if (null? l) acc (loop (f acc (car l)) (cdr l))))\n"
    "      (let loop ((acc init) (ls (cons l ls)))\n"
    "        (if (%all-pairs? ls) (loop (apply f acc (%cars ls)) (%cdrs ls)) acc))))\n"
    "(define (fold-right f init l . ls)\n"
    "  (if (null? ls)\n"
    "      (let loop ((l (reverse l)) (acc init))\n"
    "        (if (null? l) acc (loop (cdr l) (f (car l) acc))))\n"
    "      (let loop ((ls (map reverse (cons l ls))) (acc init))\n"
    "        (if (%all-pairs? ls) (loop (%cdrs ls) (apply f (append (%cars ls) (list acc)))) acc))))\n"
    "(define (fold f init l . ls)\n"
    "  (if (null? ls)\n"
    "      (let loop ((acc init) (l l))\n"
    "        (if (null? l) acc (loop (f (car l) acc) (cdr l))))\n"
    "      (let loop ((acc init) (ls (cons l ls)))\n"
    "        (if (%all-pairs? ls) (loop (apply f (append (%cars ls) (list acc))) (%cdrs ls)) acc))))\n"
    "(define (reduce f init l)\n"
    "  (if (null? l) init (fold f (car l) (cdr l))))\n"
    "(define (reduce-left f init l)\n"
    "  (if (null? l) init (fold-left f (car l) (cdr l))))\n"
    "(define (reduce-right f init l)\n"
    "  (if (null? l) init\n"
    "      (let loop ((l l))\n"
    "        (if (null? (cdr l)) (car l) (f (car l) (loop (cdr l)))))))\n"
    "(define (find pred l)\n"
    "  (cond ((null? l) #f) ((pred (car l)) (car l)) (else (find pred (cdr l)))))\n"
    "(define (find-tail pred l)\n"
    "  (cond ((null? l) #f) ((pred (car l)) l) (else (find-tail pred (cdr l)))))\n"
    "(define (any pred l . ls)\n"
    "  (if (null? ls)\n"
    "      (let loop ((l l)) (and (pair? l) (or (pred (car l)) (loop (cdr l)))))\n"
    "      (let loop ((ls (cons l ls))) (and (%all-pairs? ls) (or (apply pred (%cars ls)) (loop (%cdrs ls)))))))\n"
    "(define (every pred l . ls)\n"
    "  (if (null? ls)\n"
    "      (let loop ((l l) (last #t))\n"
    "        (if (null? l) last (let ((v (pred (car l)))) (and v (loop (cdr l) v)))))\n"
    "      (let loop ((ls (cons l ls)) (last #t))\n"
    "        (if (%all-pairs? ls) (let ((v (apply pred (%cars ls)))) (and v (loop (%cdrs ls) v))) last))))\n"
    "(define (count pred l)\n"
    "  (let loop ((l l) (n 0)) (if (null? l) n (loop (cdr l) (if (pred (car l)) (+ n 1) n)))))\n"
    "(define (list-index pred l)\n"
    "  (let loop ((l l) (i 0)) (cond ((null? l) #f) ((pred (car l)) i) (else (loop (cdr l) (+ i 1))))))\n"
    "(define (take l k) (if (= k 0) '() (cons (car l) (take (cdr l) (- k 1)))))\n"
    "(define list-head take)\n"
    "(define (drop l k) (list-tail l k))\n"
    "(define (take-while pred l)\n"
    "  (let loop ((l l) (acc '()))\n"
    "    (if (and (pair? l) (pred (car l))) (loop (cdr l) (cons (car l) acc)) (reverse! acc))))\n"
    "(define (drop-while pred l)\n"
    "  (if (and (pair? l) (pred (car l))) (drop-while pred (cdr l)) l))\n"
    "(define (list-tabulate n f) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons (f i) acc)))))\n"
    "(define (make-initialized-list n f) (list-tabulate n f))\n"
    "(define (vector-tabulate f n) (list->vector (list-tabulate n f)))\n"
    "(define (append-reverse rev tail) (if (null? rev) tail (append-reverse (cdr rev) (cons (car rev) tail))))\n"
    "(define (flatten x)\n"
    "  (cond ((null? x) '()) ((pair? x) (append (flatten (car x)) (flatten (cdr x)))) (else (list x))))\n"
    "(define (member x l . eq)\n"
    "  (if (null? eq)\n"
    "      (%member x l)\n"
    "      (let loop ((l l))\n"
    "        (cond ((null? l) #f) (((car eq) x (car l)) l) (else (loop (cdr l)))))))\n"
    "(define (assoc x l . eq)\n"
    "  (if (null? eq)\n"
    "      (%assoc x l)\n"
    "      (let loop ((l l))\n"
    "        (cond ((null? l) #f) (((car eq) x (caar l)) (car l)) (else (loop (cdr l)))))))\n"
    "(define (%merge a b less?)\n"
    "  (let loop ((a a) (b b) (acc '()))\n"
    "    (cond ((null? a) (append-reverse acc b))\n"
    "          ((null? b) (append-reverse acc a))\n"
    "          ((less? (car b) (car a)) (loop a (cdr b) (cons (car b) acc)))\n"
    "          (else (loop (cdr a) b (cons (car a) acc))))))\n"
    "(define (%sort l less?)\n"
    "  (let ((n (length l)))\n"
    "    (if (< n 2)\n"
    "        l\n"
    "        (let ((h (quotient n 2)))\n"
    "          (%merge (%sort (take l h) less?) (%sort (list-tail l h) less?) less?)))))\n"
    "(define (sort seq less?)\n"
    "  (cond ((procedure? seq) (sort less? seq))\n"
    "        ((vector? seq) (list->vector (%sort (vector->list seq) less?)))\n"
    "        (else (%sort seq less?))))\n"
    "(define sort! sort)\n"
    "(define (list-sort a b) (sort a b))\n"
    "(define (vector-sort a b) (sort a b))\n"
    "(define (merge-sort a b) (sort a b))\n"
    "(define (vector-sort! v less?)\n"
    "  (let ((sorted (sort v less?)))\n"
    "    (vector-copy! v 0 sorted)))\n"
    "(define (vector-binary-search v key key-compare)\n"
    "  (let loop ((lo 0) (hi (- (vector-length v) 1)))\n"
    "    (if (> lo hi)\n"
    "        #f\n"
    "        (let* ((mid (quotient (+ lo hi) 2)) (c (key-compare key (vector-ref v mid))))\n"
    "          (cond ((= c 0) (vector-ref v mid)) ((< c 0) (loop lo (- mid 1))) (else (loop (+ mid 1) hi)))))))\n"
    "(define (exact-round x) (exact (round x)))\n"
    "(define (exact-floor x) (exact (floor x)))\n"
    "(define (exact-ceiling x) (exact (ceiling x)))\n"
    "(define (exact-truncate x) (exact (truncate x)))\n"
    "(define (round->exact x) (exact (round x)))\n"
    "(define (floor->exact x) (exact (floor x)))\n"
    "(define (truncate->exact x) (exact (truncate x)))\n"
    "(define (ceiling->exact x) (exact (ceiling x)))\n"
    "(define (rationalize x y) x)\n"
    "(define (exact-nonnegative-integer? x) (and (exact-integer? x) (>= x 0)))\n"
    "(define (char-ascii? c) (< (char->integer c) 128))\n"
    "(define %missing (list 'missing))\n"
    "(define (hash-table-ref table key . rest)\n"
    "  (let ((v (%hash-ref table key %missing)))\n"
    "    (cond ((not (eq? v %missing)) (if (and (pair? rest) (pair? (cdr rest))) ((cadr rest) v) v))\n"
    "          ((pair? rest) ((car rest)))\n"
    "          (else (error \"hash-table-ref: no such key:\" key)))))\n"
    "(define (hash-table-update! table key f . rest)\n"
    "  (hash-table-set! table key (f (apply hash-table-ref table key rest))))\n"
    "(define (hash-table-update!/default table key f default)\n"
    "  (hash-table-set! table key (f (hash-table-ref/default table key default))))\n"
    "(define (hash-table-walk table f)\n"
    "  (for-each (lambda (p) (f (car p) (cdr p))) (hash-table->alist table)))\n"
    "(define (hash-table-for-each table f) (hash-table-walk table f))\n"
    "(define (hash-table-fold table f init)\n"
    "  (fold (lambda (p acc) (f (car p) (cdr p) acc)) init (hash-table->alist table)))\n"
    "(define (alist->hash-table alist . eq)\n"
    "  (let ((t (apply make-hash-table eq)))\n"
    "    (for-each (lambda (p) (unless (hash-table-contains? t (car p)) (hash-table-set! t (car p) (cdr p)))) alist)\n"
    "    t))\n"
    "(define (hash-table . args)\n"
    "  (let ((t (make-equal-hash-table)))\n"
    "    (let loop ((a (if (and (pair? args) (procedure? (car args))) (cdr args) args)))\n"
    "      (when (and (pair? a) (pair? (cdr a)))\n"
    "        (hash-table-set! t (car a) (cadr a))\n"
    "        (loop (cddr a))))\n"
    "    t))\n"
    "(define (call-with-output-string proc)\n"
    "  (let ((p (open-output-string))) (proc p) (get-output-string p)))\n"
    "(define (with-output-to-string thunk)\n"
    "  (let ((p (open-output-string)))\n"
    "    (parameterize ((current-output-port p)) (thunk))\n"
    "    (get-output-string p)))\n"
    "(define (with-input-from-string s thunk)\n"
    "  (parameterize ((current-input-port (open-input-string s))) (thunk)))\n"
    "(define (call-with-port port proc)\n"
    "  (call-with-values (lambda () (proc port))\n"
    "    (lambda results (close-port port) (apply values results))))\n"
    "(define (call-with-input-file name proc) (call-with-port (open-input-file name) proc))\n"
    "(define (call-with-output-file name proc) (call-with-port (open-output-file name) proc))\n"
    "(define (with-input-from-file name thunk)\n"
    "  (let ((p (open-input-file name)))\n"
    "    (call-with-values (lambda () (parameterize ((current-input-port p)) (thunk)))\n"
    "      (lambda results (close-port p) (apply values results)))))\n"
    "(define (with-output-to-file name thunk)\n"
    "  (let ((p (open-output-file name)))\n"
    "    (call-with-values (lambda () (parameterize ((current-output-port p)) (thunk)))\n"
    "      (lambda results (close-port p) (apply values results)))))\n"
    "(define (read-all . port)\n"
    "  (let loop ((acc '()))\n"
    "    (let ((x (apply read port)))\n"
    "      (if (eof-object? x) (reverse! acc) (loop (cons x acc))))))\n"
    "(define (pp x . port) (apply write x port) (apply newline port))\n"
    "(define pretty-print pp)\n"
    "(define (displayln x . port) (apply display x port) (apply newline port))\n"
    "(define (writeln x . port) (apply write x port) (apply newline port))\n"
    ;

// runs C code that may raise outside the machine (reading, compiling); false after an error
static jmp_buf *outer_jmp;

static bool run_datum(V x, V *result) {
    jmp_buf here, *saved = err_jmp;
    err_jmp = &here;
    if (setjmp(here)) {
        err_jmp = saved;
        report_error(pending_error);
        pending_error = FALSE;
        return false;
    }
    V c = compile_toplevel(x, FALSE);
    err_jmp = saved;
    V r = vm_run((Code *)c);
    if (!r) return false;
    if (result) *result = r;
    return true;
}

// reads one datum; returns 0 at the end, false (with *x unset) after a read error
static int read_one(V port, V *x, int *line) {
    jmp_buf here, *saved = err_jmp;
    err_jmp = &here;
    if (setjmp(here)) {
        err_jmp = saved;
        report_error(pending_error);
        pending_error = FALSE;
        // skip the rest of the line
        int c;
        while ((c = port_getc(port)) != EOF && c != '\n') {
        }
        return c == EOF ? 0 : -1;
    }
    int c = skip_space(port);
    if (line) *line = ((Port *)port)->line;
    *x = c == EOF ? EOFV : read_datum(port);
    err_jmp = saved;
    return *x == EOFV ? 0 : 1;
}

static void print_result(V v) {
    if (v == UNSPEC || (IS(v, T_VALUES) && ((Values *)v)->n == 0)) return;
    if (IS(v, T_VALUES)) {
        for (int i = 0; i < ((Values *)v)->n; i++) {
            print(cur_out, ((Values *)v)->v[i], true);
            port_puts(cur_out, "\n");
        }
        return;
    }
    print(cur_out, v, true);
    port_puts(cur_out, "\n");
}

static void init(void) {
    static jmp_buf boot;
    err_jmp = &boot;
    outer_jmp = &boot;
    if (setjmp(boot)) {
        report_error(pending_error);
        fputs("scheme: the built-in library did not load\n", stderr);
        exit(70);
    }
    S_quote = intern("quote");
    S_quasiquote = intern("quasiquote");
    S_unquote = intern("unquote");
    S_unquote_splicing = intern("unquote-splicing");
    S_dot = intern(".");
    S_ellipsis = intern("...");
    S_underscore = intern("_");
    S_else = intern("else");
    S_arrow = intern("=>");
    S_define = intern("define");
    S_lambda = intern("lambda");
    S_begin = intern("begin");
    S_error = intern("error");
    S_file_error = intern("file-error");
    S_read_error = intern("read-error");
    S_raise = intern("raise");
    S_handlers = intern("%handlers");
    SYM(S_handlers)->value = NIL;
    for (int i = 1; i < SF_COUNT; i++) {
        if (!sf_names[i]) continue;
        SYM(intern(sf_names[i]))->special = i;
        char hidden[64];
        snprintf(hidden, sizeof(hidden), "%%%s", sf_names[i]);
        K[i] = gensym(hidden);
        SYM(K[i])->special = i;
    }
    cur_in = mkport(P_IN | P_NOCLOSE, stdin, "stdin");
    cur_out = mkport(P_OUT | P_NOCLOSE, stdout, "stdout");
    cur_err = mkport(P_OUT | P_NOCLOSE, stderr, "stderr");
    for (size_t i = 0; i < sizeof(prims) / sizeof(prims[0]); i++) {
        V p = mkprim(prims[i].name, prims[i].fn, prims[i].min, prims[i].max, prims[i].special);
        SYM(intern(prims[i].name))->value = p;
        if (prims[i].special == SP_INLINE) inline_prim[prims[i].inline_op] = p;
    }
    P_cons = prim_value("cons");
    P_list = prim_value("list");
    P_append = prim_value("append");
    P_list_to_vector = prim_value("list->vector");
    P_memv = prim_value("memv");
    P_make_promise = prim_value("make-promise");
    P_make_lazy = prim_value("%make-lazy");
    P_make_case = prim_value("%make-case-lambda");
    P_make_rtd = prim_value("%make-rtd");
    P_make_record = prim_value("%make-record");
    P_record_is = prim_value("%record-is?");
    P_record_ref = prim_value("%record-ref");
    P_record_set = prim_value("%record-set!");
    P_call_with_values = prim_value("call-with-values");
    halt_code = alloc(T_CODE, sizeof(Code));
    halt_code->ops = xmalloc(sizeof(int32_t));
    halt_code->ops[0] = OP_HALT;
    halt_code->nops = 1;
    halt_code->consts = mkvec(0, FALSE);
    halt_code->name = FALSE;
    halt_code->lines = FALSE;
    cwv_code = alloc(T_CODE, sizeof(Code));
    cwv_code->ops = xmalloc(sizeof(int32_t));
    cwv_code->ops[0] = OP_APPLY_VALUES;
    cwv_code->nops = 1;
    cwv_code->consts = mkvec(0, FALSE);
    cwv_code->name = FALSE;
    cwv_code->lines = FALSE;
    inline_ok = true;
    // the library written in Scheme
    gc_disabled = true;
    V port = mkstrport_in(prelude, strlen(prelude));
    V forms = read_port_forms(port);
    gc_disabled = false;
    PROTECT(forms);
    compiling_library = true;
    for (V l = forms; l != NIL; l = CDR(l)) {
        V c = compile_toplevel(CAR(l), FALSE);
        if (!vm_run((Code *)c)) {
            fputs("scheme: the built-in library did not load\n", stderr);
            exit(70);
        }
    }
    UNPROTECT(1);
    compiling_library = false;
    P_dynamic_wind = prim_value("dynamic-wind");
    // name the procedures the library defined
    err_jmp = NULL;
}

static void usage(FILE *f) {
    fputs("usage: scheme                 a read-eval-print loop\n"
          "       scheme FILE [ARG...]   run a program\n"
          "       scheme -e EXPR...      evaluate expressions and print their values\n"
          "       scheme -d FILE         show the bytecode a program compiles to\n"
          "       scheme --version\n",
          f);
}

static int run_file(const char *path) {
    FILE *f = open_source(path);
    if (!f) {
        fprintf(stderr, "scheme: cannot open %s: %s\n", path, strerror(errno));
        return 2;
    }
    V port = mkport(P_IN, f, path);
    PROTECT(port);
    char where[512];
    for (;;) {
        V x;
        int line = 0;
        int r = read_one(port, &x, &line);
        snprintf(where, sizeof(where), "%s:%d", path, line);
        if (r == 0) break;
        if (r < 0) return 1;
        err_where = where;
        bool ok = run_datum(x, NULL);
        err_where = NULL;
        if (!ok) return 1;
    }
    UNPROTECT(1);
    return 0;
}

static int run_disassemble(const char *path) {
    jmp_buf here;
    err_jmp = &here;
    if (setjmp(here)) {
        report_error(pending_error);
        return 1;
    }
    V forms = read_file_forms(path, "scheme");
    PROTECT(forms);
    int i = 0;
    for (V l = forms; l != NIL; l = CDR(l), i++) {
        Code *c = (Code *)compile_toplevel(CAR(l), FALSE);
        if (i) port_puts(cur_out, "\n");
        port_puts(cur_out, ";; ");
        print(cur_out, CAR(l), true);
        port_puts(cur_out, "\n");
        disassemble(cur_out, c, 0);
    }
    UNPROTECT(1);
    return 0;
}

static void repl(bool interactive) {
    if (interactive) printf("exs Scheme %s. (exit) or Ctrl-D leaves.\n", VERSION);
    for (;;) {
        if (interactive) {
            printf("> ");
            fflush(stdout);
        }
        V x;
        int r = read_one(cur_in, &x, NULL);
        if (r == 0) break;
        if (r < 0) continue;
        V v;
        if (run_datum(x, &v)) print_result(v);
        fflush(stdout);
    }
    if (interactive) printf("\n");
}

int main(int argc, char **argv) {
    init();
    if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
        usage(stdout);
        return 0;
    }
    if (argc > 1 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--version"))) {
        printf("scheme %s (exs): R7RS-small, compiled to bytecode\n", VERSION);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "-e")) {
        int status = 0;
        for (int i = 2; i < argc && !status; i++) {
            V port = mkstrport_in(argv[i], strlen(argv[i]));
            PROTECT(port);
            for (;;) {
                V x, v;
                int r = read_one(port, &x, NULL);
                if (r == 0) break;
                if (r < 0 || !run_datum(x, &v)) {
                    status = 1;
                    break;
                }
                print_result(v);
            }
            UNPROTECT(1);
        }
        fflush(stdout);
        return status;
    }
    if (argc > 1 && !strcmp(argv[1], "-d")) {
        if (argc != 3) {
            usage(stderr);
            return 2;
        }
        int r = run_disassemble(argv[2]);
        fflush(stdout);
        return r;
    }
    if (argc > 1 && argv[1][0] == '-' && argv[1][1]) {
        fprintf(stderr, "scheme: unknown option %s\n", argv[1]);
        usage(stderr);
        return 2;
    }
    if (argc > 1) {
        command_line = NIL;
        for (int i = argc - 1; i >= 1; i--) command_line = cons(mkstr(argv[i]), command_line);
        int r = run_file(argv[1]);
        fflush(stdout);
        return r;
    }
    command_line = cons(mkstr("scheme"), NIL);
    repl(isatty(0));
    fflush(stdout);
    return 0;
}
