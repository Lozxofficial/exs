// Objects, the garbage collector, symbols, attributes and environments.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "r.h"

static Obj *all_objs;
static size_t bytes_since, live_bytes, threshold = 32u << 20;
int gc_pending;

Obj *R_Nil, *R_True, *R_False, *R_Missing, *R_NaString, *R_BlankString;
Obj *R_Global, *R_Base, *R_Empty;

static Obj **prot;
static int prot_n, prot_cap;

#define MAX_ROOTS 64
static Obj **roots[MAX_ROOTS];
static int nroots;
void gc_root(Obj **p);
void gc_root(Obj **p) { roots[nroots++] = p; }

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) { fputs("R: out of memory\n", stderr); exit(2); }
    return p;
}
void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) { fputs("R: out of memory\n", stderr); exit(2); }
    return p;
}
char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = xmalloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

static void account(size_t n) {
    bytes_since += n;
    if (bytes_since > threshold) gc_pending = 1;
}

Obj *alloc_obj(Type t) {
    Obj *o = calloc(1, sizeof(Obj));
    if (!o) { fputs("R: out of memory\n", stderr); exit(2); }
    o->type = t;
    o->gcnext = all_objs;
    all_objs = o;
    account(sizeof(Obj));
    return o;
}

static size_t elt_size(Type t) {
    switch (t) {
    case T_LGL: case T_INT: return 4;
    case T_DBL: return 8;
    default: return sizeof(Obj *);
    }
}

Obj *alloc_vec(Type t, int64_t n) {
    if (t == T_NULL) return R_Nil;
    Obj *o = alloc_obj(t);
    o->v.len = n;
    o->v.cap = n;
    size_t sz = elt_size(t) * (size_t)(n ? n : 1);
    o->v.data = malloc(sz);
    if (!o->v.data) { fputs("R: cannot allocate vector\n", stderr); exit(2); }
    account(sz);
    if (t == T_STR) for (int64_t i = 0; i < n; i++) OBJS(o)[i] = R_BlankString;
    else if (t == T_LIST || t == T_DOTS || t == T_LANG) for (int64_t i = 0; i < n; i++) OBJS(o)[i] = R_Nil;
    else memset(o->v.data, 0, elt_size(t) * (size_t)n);
    return o;
}

void vec_reserve(Obj *v, int64_t n) {
    if (n <= v->v.cap) return;
    int64_t nc = v->v.cap * 2;
    if (nc < n) nc = n;
    if (nc < 4) nc = 4;
    size_t es = elt_size(v->type);
    v->v.data = xrealloc(v->v.data, es * (size_t)nc);
    if (v->v.tags) {
        v->v.tags = xrealloc(v->v.tags, sizeof(Obj *) * (size_t)nc);
        for (int64_t i = v->v.cap; i < nc; i++) v->v.tags[i] = NULL;
    }
    account(es * (size_t)(nc - v->v.cap));
    v->v.cap = nc;
}

void vec_setlen(Obj *v, int64_t n) {
    int64_t old = v->v.len;
    vec_reserve(v, n);
    if (n > old) {
        if (v->type == T_STR) for (int64_t i = old; i < n; i++) OBJS(v)[i] = R_NaString;
        else if (v->type == T_LIST || v->type == T_DOTS) for (int64_t i = old; i < n; i++) OBJS(v)[i] = R_Nil;
        else if (v->type == T_DBL) for (int64_t i = old; i < n; i++) DBLS(v)[i] = R_NaReal;
        else for (int64_t i = old; i < n; i++) INTS(v)[i] = NA_INT;
    }
    v->v.len = n;
}

Obj *mk_charn(const char *s, int64_t n) {
    Obj *o = alloc_obj(T_CHAR);
    o->c.s = xmalloc((size_t)n + 1);
    memcpy(o->c.s, s, (size_t)n);
    o->c.s[n] = 0;
    o->c.len = n;
    account((size_t)n);
    return o;
}
Obj *mk_char(const char *s) { return mk_charn(s, (int64_t)strlen(s)); }
Obj *mk_strobj(Obj *ch) {
    Obj *v = alloc_vec(T_STR, 1);
    OBJS(v)[0] = ch;
    return v;
}
Obj *mk_str(const char *s) {
    Obj *ch = mk_char(s);
    return mk_strobj(ch);
}
Obj *mk_int(int x) { Obj *v = alloc_vec(T_INT, 1); INTS(v)[0] = x; return v; }
Obj *mk_dbl(double x) { Obj *v = alloc_vec(T_DBL, 1); DBLS(v)[0] = x; return v; }
Obj *mk_lgl(int x) { Obj *v = alloc_vec(T_LGL, 1); LGLS(v)[0] = x; return v; }
Obj *mk_list(int64_t n) { return alloc_vec(T_LIST, n); }

Obj *mk_lang(Obj *fn, int n) {
    Obj *o = alloc_vec(T_LANG, n + 1);
    o->v.tags = calloc((size_t)(n + 1), sizeof(Obj *));
    OBJS(o)[0] = fn;
    return o;
}
Obj *lang2(Obj *f, Obj *a) { Obj *l = mk_lang(f, 1); OBJS(l)[1] = a; return l; }
Obj *lang3(Obj *f, Obj *a, Obj *b) { Obj *l = mk_lang(f, 2); OBJS(l)[1] = a; OBJS(l)[2] = b; return l; }

Obj *mk_builtin(const char *name, BuiltinFn fn, int kind) {
    Obj *o = alloc_obj(T_BUILTIN);
    o->flags |= F_PERM;
    o->bi.fn = fn;
    o->bi.name = name;
    o->bi.kind = kind;
    return o;
}

Obj *mk_prom(Obj *expr, Obj *code, Obj *env) {
    Obj *p = alloc_obj(T_PROM);
    p->prom.expr = expr;
    p->prom.code = code;
    p->prom.env = env;
    p->prom.value = NULL;
    return p;
}

Obj *mk_env(Obj *parent) {
    Obj *e = alloc_obj(T_ENV);
    e->env.parent = parent;
    e->env.cap = 0;
    e->env.n = 0;
    return e;
}

// --- symbols ---
static Obj **symtab;
static int sym_n, sym_cap;

static uint32_t hash_str(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

Obj *mk_sym(const char *name) {
    if (sym_cap == 0) {
        sym_cap = 4096;
        symtab = calloc((size_t)sym_cap, sizeof(Obj *));
    }
    uint32_t h = hash_str(name);
    int i = (int)(h & (uint32_t)(sym_cap - 1));
    while (symtab[i]) {
        if (strcmp(symtab[i]->sym.name, name) == 0) return symtab[i];
        i = (i + 1) & (sym_cap - 1);
    }
    Obj *s = alloc_obj(T_SYM);
    s->flags |= F_PERM;
    s->sym.name = xstrdup(name);
    s->aux = (int32_t)h;
    symtab[i] = s;
    if (++sym_n * 2 > sym_cap) {
        Obj **old = symtab;
        int oc = sym_cap;
        sym_cap *= 2;
        symtab = calloc((size_t)sym_cap, sizeof(Obj *));
        for (int k = 0; k < oc; k++) if (old[k]) {
            int j = (int)((uint32_t)old[k]->aux & (uint32_t)(sym_cap - 1));
            while (symtab[j]) j = (j + 1) & (sym_cap - 1);
            symtab[j] = old[k];
        }
        free(old);
    }
    return s;
}

// --- protection ---
void protect(Obj *o) {
    if (prot_n == prot_cap) {
        prot_cap = prot_cap ? prot_cap * 2 : 1024;
        prot = xrealloc(prot, sizeof(Obj *) * (size_t)prot_cap);
    }
    prot[prot_n++] = o;
}
void unprotect(int n) { prot_n -= n; }
int protect_height(void) { return prot_n; }
void protect_reset(int h) { prot_n = h; }

// --- collector ---
static Obj **mstack;
static int ms_n, ms_cap;

static void push_mark(Obj *o) {
    if (!o || o->mark) return;
    o->mark = 1;
    if (ms_n == ms_cap) {
        ms_cap = ms_cap ? ms_cap * 2 : 4096;
        mstack = xrealloc(mstack, sizeof(Obj *) * (size_t)ms_cap);
    }
    mstack[ms_n++] = o;
}

static void mark_children(Obj *o) {
    push_mark(o->attr);
    switch (o->type) {
    case T_STR: case T_LIST: case T_LANG: case T_DOTS:
        for (int64_t i = 0; i < o->v.len; i++) push_mark(OBJS(o)[i]);
        if (o->v.tags) for (int64_t i = 0; i < o->v.len; i++) push_mark(o->v.tags[i]);
        break;
    case T_SYM: push_mark(o->sym.value); break;
    case T_CLOS:
        push_mark(o->clo.formals); push_mark(o->clo.body); push_mark(o->clo.env);
        push_mark(o->clo.code); push_mark(o->clo.src);
        break;
    case T_ENV:
        push_mark(o->env.parent);
        for (int i = 0; i < o->env.cap; i++) if (o->env.keys[i]) push_mark(o->env.vals[i]);
        break;
    case T_PROM:
        push_mark(o->prom.code); push_mark(o->prom.expr); push_mark(o->prom.env); push_mark(o->prom.value);
        break;
    case T_CODE: push_mark(o->code.consts); push_mark(o->code.src); break;
    default: break;
    }
}

extern Handler *handler_top;
extern Obj *pending_warnings;
void mark_extra_roots(void (*mark)(Obj *));

void gc_collect(void) {
    gc_pending = 0;
    // roots
    for (int i = 0; i < sym_cap; i++) if (symtab[i]) push_mark(symtab[i]);
    push_mark(R_Global); push_mark(R_Base); push_mark(R_Empty);
    push_mark(R_Nil); push_mark(R_True); push_mark(R_False); push_mark(R_NaString); push_mark(R_BlankString);
    for (int i = 0; i < vm_sp; i++) push_mark(vm_stack[i]);
    for (int i = 0; i < prot_n; i++) push_mark(prot[i]);
    for (int i = 0; i < nroots; i++) push_mark(*roots[i]);
    for (Ctx *c = ctx_top; c; c = c->prev) {
        push_mark(c->call); push_mark(c->fn); push_mark(c->env); push_mark(c->callenv);
        push_mark(c->promargs); push_mark(c->onexit); push_mark(c->retval); push_mark(c->sysparent);
    }
    for (Handler *h = handler_top; h; h = h->prev) { push_mark(h->cls); push_mark(h->fn); }
    mark_extra_roots(push_mark);
    while (ms_n) mark_children(mstack[--ms_n]);
    // sweep
    Obj **pp = &all_objs;
    size_t live = 0;
    while (*pp) {
        Obj *o = *pp;
        if (o->mark || (o->flags & F_PERM)) {
            o->mark = 0;
            pp = &o->gcnext;
            live += sizeof(Obj);
            if (o->type >= T_LGL && o->type <= T_LIST) live += (size_t)o->v.cap * elt_size(o->type);
            continue;
        }
        *pp = o->gcnext;
        switch (o->type) {
        case T_LGL: case T_INT: case T_DBL: case T_STR: case T_LIST: case T_LANG: case T_DOTS:
            free(o->v.data); free(o->v.tags); break;
        case T_CHAR: free(o->c.s); break;
        case T_ENV: free(o->env.keys); free(o->env.vals); break;
        case T_CODE: free(o->code.ins); break;
        default: break;
        }
        free(o);
    }
    live_bytes = live;
    bytes_since = 0;
    threshold = live_bytes > (16u << 20) ? live_bytes : (16u << 20);
}

void gc_maybe(void) { if (gc_pending) gc_collect(); }

// --- copies ---
Obj *shallow_dup(Obj *o) {
    switch (o->type) {
    case T_LGL: case T_INT: case T_DBL: case T_STR: case T_LIST: case T_LANG: case T_DOTS: {
        Obj *n = alloc_vec(o->type, o->v.len);
        memcpy(n->v.data, o->v.data, elt_size(o->type) * (size_t)o->v.len);
        if (o->v.tags) {
            n->v.tags = xmalloc(sizeof(Obj *) * (size_t)(o->v.len ? o->v.len : 1));
            memcpy(n->v.tags, o->v.tags, sizeof(Obj *) * (size_t)o->v.len);
        }
        if (o->attr) n->attr = shallow_dup(o->attr);
        return n;
    }
    case T_CLOS: {
        Obj *n = alloc_obj(T_CLOS);
        n->clo = o->clo;
        if (o->attr) n->attr = shallow_dup(o->attr);
        return n;
    }
    default: return o;
    }
}

Obj *deep_dup(Obj *o) {
    Obj *n = shallow_dup(o);
    if (n != o && (n->type == T_LIST || n->type == T_LANG))
        for (int64_t i = 0; i < n->v.len; i++) OBJS(n)[i] = deep_dup(OBJS(n)[i]);
    return n;
}

// --- attributes: a T_LIST [tag1, val1, tag2, val2, ...] ---
Obj *getattr(Obj *o, Obj *sym) {
    Obj *a = o->attr;
    if (!a) return R_Nil;
    for (int64_t i = 0; i + 1 < a->v.len; i += 2)
        if (OBJS(a)[i] == sym) return OBJS(a)[i + 1];
    return R_Nil;
}

void setattr(Obj *o, Obj *sym, Obj *val) {
    if (o == R_Nil || o->type == T_SYM || o->type == T_BUILTIN) return;
    Obj *a = o->attr;
    if (val == R_Nil) {
        if (!a) return;
        for (int64_t i = 0; i + 1 < a->v.len; i += 2)
            if (OBJS(a)[i] == sym) {
                memmove(&OBJS(a)[i], &OBJS(a)[i + 2], sizeof(Obj *) * (size_t)(a->v.len - i - 2));
                a->v.len -= 2;
                if (a->v.len == 0) o->attr = NULL;
                return;
            }
        return;
    }
    if (val->named < 2 && val->type != T_ENV) val->named = 2;
    if (!a) {
        a = o->attr = alloc_vec(T_LIST, 0);
    }
    for (int64_t i = 0; i + 1 < a->v.len; i += 2)
        if (OBJS(a)[i] == sym) { OBJS(a)[i + 1] = val; return; }
    int64_t n = a->v.len;
    vec_reserve(a, n + 2);
    a->v.len = n + 2;
    OBJS(a)[n] = sym;
    OBJS(a)[n + 1] = val;
}

void copy_attrs(Obj *dst, Obj *src) {
    if (!src->attr) { dst->attr = NULL; return; }
    dst->attr = shallow_dup(src->attr);
}

void copy_most_attrs(Obj *dst, Obj *src) {
    Obj *a = src->attr;
    if (!a) return;
    for (int64_t i = 0; i + 1 < a->v.len; i += 2) {
        Obj *t = OBJS(a)[i];
        if (t == S_names || t == S_dim || t == S_dimnames) continue;
        setattr(dst, t, OBJS(a)[i + 1]);
    }
}

Obj *get_names(Obj *o) {
    if (o->type == T_LANG || o->type == T_DOTS) {
        if (!o->v.tags) return R_Nil;
        int any = 0;
        for (int64_t i = 0; i < o->v.len; i++) if (o->v.tags[i]) any = 1;
        if (!any) return R_Nil;
        Obj *r = alloc_vec(T_STR, o->v.len);
        for (int64_t i = 0; i < o->v.len; i++)
            OBJS(r)[i] = o->v.tags[i] ? mk_char(o->v.tags[i]->sym.name) : R_BlankString;
        return r;
    }
    if (o->type == T_ENV) return R_Nil;
    Obj *n = getattr(o, S_names);
    if (n == R_Nil) {
        Obj *dim = getattr(o, S_dim);
        if (dim != R_Nil && LEN(dim) == 1) {
            Obj *dn = getattr(o, S_dimnames);
            if (dn != R_Nil) return OBJS(dn)[0];
        }
    }
    return n;
}

Obj *get_class(Obj *o) { return o->attr ? getattr(o, S_class) : R_Nil; }

int inherits(Obj *o, const char *cls) {
    Obj *c = get_class(o);
    for (int64_t i = 0; c != R_Nil && i < LEN(c); i++)
        if (strcmp(CS(OBJS(c)[i]), cls) == 0) return 1;
    return 0;
}

Obj *implicit_class(Obj *o) {
    Obj *c = get_class(o);
    if (c != R_Nil) return c;
    Obj *dim = getattr(o, S_dim);
    const char *a = NULL, *b = NULL, *t = NULL;
    if (dim != R_Nil) { a = LEN(dim) == 2 ? "matrix" : "array"; if (LEN(dim) == 2) b = "array"; }
    switch (o->type) {
    case T_INT: t = "integer"; break;
    case T_DBL: t = "double"; break;
    case T_CLOS: case T_BUILTIN: t = "function"; break;
    default: t = type_name(o); break;
    }
    int numeric = o->type == T_INT || o->type == T_DBL;
    const char *v[4];
    int n = 0;
    if (a) v[n++] = a;
    if (b) v[n++] = b;
    v[n++] = t;
    if (numeric) v[n++] = "numeric";
    Obj *r = alloc_vec(T_STR, n);
    for (int i = 0; i < n; i++) OBJS(r)[i] = mk_char(v[i]);
    return r;
}

// --- environments: open addressing on the symbol pointer ---
static inline uint32_t sym_slot(Obj *sym, int cap) { return ((uint32_t)sym->aux) & (uint32_t)(cap - 1); }

Obj *env_get(Obj *env, Obj *sym) {
    if (env->env.cap == 0) return NULL;
    uint32_t i = sym_slot(sym, env->env.cap);
    for (;;) {
        Obj *k = env->env.keys[i];
        if (k == sym) return env->env.vals[i];
        if (!k) return NULL;
        i = (i + 1) & (uint32_t)(env->env.cap - 1);
    }
}

static void env_grow(Obj *env) {
    int oc = env->env.cap;
    Obj **ok = env->env.keys, **ov = env->env.vals;
    int nc = oc ? oc * 2 : 8;
    env->env.keys = calloc((size_t)nc, sizeof(Obj *));
    env->env.vals = calloc((size_t)nc, sizeof(Obj *));
    env->env.cap = nc;
    for (int i = 0; i < oc; i++) if (ok[i] && ok[i] != R_Missing) {
        uint32_t j = sym_slot(ok[i], nc);
        while (env->env.keys[j]) j = (j + 1) & (uint32_t)(nc - 1);
        env->env.keys[j] = ok[i];
        env->env.vals[j] = ov[i];
    }
    free(ok); free(ov);
    account(sizeof(Obj *) * 2 * (size_t)nc);
}

void env_set(Obj *env, Obj *sym, Obj *val) {
    if (env == R_Base && sym->type == T_SYM) { sym->sym.value = val; }
    if ((env->env.n + 1) * 4 > env->env.cap * 3) env_grow(env);
    uint32_t i = sym_slot(sym, env->env.cap);
    for (;;) {
        Obj *k = env->env.keys[i];
        if (k == sym) { env->env.vals[i] = val; return; }
        if (!k) break;
        i = (i + 1) & (uint32_t)(env->env.cap - 1);
    }
    env->env.keys[i] = sym;
    env->env.vals[i] = val;
    env->env.n++;
}

int env_remove(Obj *env, Obj *sym) {
    if (env->env.cap == 0) return 0;
    uint32_t i = sym_slot(sym, env->env.cap);
    for (;;) {
        Obj *k = env->env.keys[i];
        if (!k) return 0;
        if (k == sym) break;
        i = (i + 1) & (uint32_t)(env->env.cap - 1);
    }
    // backward-shift deletion
    uint32_t mask = (uint32_t)env->env.cap - 1, j = i;
    for (;;) {
        j = (j + 1) & mask;
        Obj *k = env->env.keys[j];
        if (!k) break;
        uint32_t h = sym_slot(k, env->env.cap);
        if ((j > i && (h <= i || h > j)) || (j < i && (h <= i && h > j))) {
            env->env.keys[i] = k;
            env->env.vals[i] = env->env.vals[j];
            i = j;
        }
    }
    env->env.keys[i] = NULL;
    env->env.vals[i] = NULL;
    env->env.n--;
    return 1;
}

Obj *env_lookup(Obj *env, Obj *sym, Obj **where) {
    for (Obj *e = env; e && e != R_Empty; e = e->env.parent) {
        if (e == R_Base) {
            if (sym->sym.value) { if (where) *where = e; return sym->sym.value; }
            return NULL;
        }
        Obj *v = env_get(e, sym);
        if (v) { if (where) *where = e; return v; }
    }
    return NULL;
}

void env_define(const char *name, Obj *val) { env_set(R_Base, mk_sym(name), val); }

Obj *mk_env_from_list(Obj *list, Obj *parent) {
    Obj *e = mk_env(parent);
    Obj *nm = get_names(list);
    for (int64_t i = 0; i < LEN(list); i++)
        if (nm != R_Nil && CS(OBJS(nm)[i])[0]) env_set(e, mk_sym(CS(OBJS(nm)[i])), OBJS(list)[i]);
    return e;
}

double R_NaReal;
int r_isna(double x) {
    if (!isnan(x)) return 0;
    union { double d; uint64_t u; } v = {x};
    return (uint32_t)v.u == 1954;
}

void mem_init(void) {
    union { double d; uint64_t u; } v;
    v.u = 0x7FF00000000007A2ull;
    R_NaReal = v.d;
    R_Nil = alloc_obj(T_NULL);
    R_Nil->flags |= F_PERM;
    R_Missing = mk_sym("");
    R_NaString = mk_char("NA");
    R_NaString->flags |= F_PERM;
    R_BlankString = mk_char("");
    R_BlankString->flags |= F_PERM;
    R_True = mk_lgl(1); R_True->flags |= F_PERM; R_True->named = 2;
    R_False = mk_lgl(0); R_False->flags |= F_PERM; R_False->named = 2;
    R_Empty = mk_env(NULL);
    R_Base = mk_env(R_Empty);
    R_Global = mk_env(R_Base);
}
