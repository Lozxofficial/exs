// The heap: fixed-size object slots in arenas, mark and sweep. Roots are the
// VM stacks, globals, compiled code's literals, and (conservatively) the C
// stack, so C code may keep VALUEs in local variables across allocations.
#include "ruby.h"

#define SLOT 80
#define ARENA_SLOTS 4096

typedef struct Arena { char *base; } Arena;
static Arena *arenas;
static long narenas, carenas;
static RBasic *freelist;
static long allocated_since, live_slots, total_slots;
static long threshold = 100000;
static size_t malloc_increase;
static void *stack_top;
int gc_disabled;
uint64_t gc_count;

static VALUE **roots;
static long nroots, croots;
static Iseq **iseqs;
static long niseqs, ciseqs;

static VALUE *mstack;
static long msp, mcap;

_Static_assert(sizeof(RProc) <= SLOT, "slot");
_Static_assert(sizeof(REnv) <= SLOT, "slot");
_Static_assert(sizeof(RMethod) <= SLOT, "slot");
_Static_assert(sizeof(RMatch) <= SLOT, "slot");
_Static_assert(sizeof(RData) <= SLOT, "slot");

static void oom(void) {
    fputs("ruby: out of memory\n", stderr);
    exit(1);
}

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        gc_collect();
        p = malloc(n ? n : 1);
        if (!p) oom();
    }
    malloc_increase += n;
    return p;
}

void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        gc_collect();
        q = realloc(p, n ? n : 1);
        if (!q) oom();
    }
    malloc_increase += n / 2;
    return q;
}

void *xcalloc(size_t n, size_t m) {
    void *p = xmalloc(n * m);
    memset(p, 0, n * m);
    return p;
}

static long stress; // EXS_RUBY_GC_STRESS=n: collect every n allocations (for testing)
void gc_init(void *top) {
    stack_top = top;
    const char *e = getenv("EXS_RUBY_GC_STRESS");
    if (e && atol(e) > 0) threshold = stress = atol(e);
}

void gc_register(VALUE *slot) {
    if (nroots == croots) {
        croots = croots ? croots * 2 : 64;
        roots = xrealloc(roots, croots * sizeof *roots);
    }
    roots[nroots++] = slot;
}

void gc_add_iseq(Iseq *is) {
    if (niseqs == ciseqs) {
        ciseqs = ciseqs ? ciseqs * 2 : 64;
        iseqs = xrealloc(iseqs, ciseqs * sizeof *iseqs);
    }
    iseqs[niseqs++] = is;
}

static void add_arena(void) {
    char *base = malloc((size_t)SLOT * ARENA_SLOTS);
    if (!base) oom();
    if (narenas == carenas) {
        carenas = carenas ? carenas * 2 : 16;
        arenas = realloc(arenas, carenas * sizeof *arenas);
        if (!arenas) oom();
    }
    long i = narenas++;
    while (i > 0 && arenas[i - 1].base > base) {
        arenas[i] = arenas[i - 1];
        i--;
    }
    arenas[i].base = base;
    for (long j = ARENA_SLOTS - 1; j >= 0; j--) {
        RBasic *o = (RBasic *)(base + (size_t)j * SLOT);
        o->type = T_NONE;
        o->klass = (VALUE)freelist;
        freelist = o;
    }
    total_slots += ARENA_SLOTS;
}

static bool is_heap_ptr(uintptr_t p) {
    long lo = 0, hi = narenas - 1;
    while (lo <= hi) {
        long mid = (lo + hi) / 2;
        uintptr_t b = (uintptr_t)arenas[mid].base;
        if (p < b) hi = mid - 1;
        else if (p >= b + (uintptr_t)SLOT * ARENA_SLOTS) lo = mid + 1;
        else return (p - b) % SLOT == 0 && ((RBasic *)p)->type != T_NONE;
    }
    return false;
}

VALUE obj_alloc(int type, VALUE klass) {
    if (!gc_disabled && (allocated_since > threshold || malloc_increase > 64u << 20)) gc_collect();
    if (!freelist) add_arena();
    RBasic *o = freelist;
    freelist = (RBasic *)o->klass;
    memset(o, 0, SLOT);
    o->type = type;
    o->klass = klass;
    allocated_since++;
    return (VALUE)o;
}

void gc_mark_value(VALUE v) {
    if (!HEAP_P(v)) return;
    RBasic *o = RBASIC(v);
    if (o->mark || o->type == T_NONE) return;
    o->mark = 1;
    if (msp == mcap) {
        mcap = mcap ? mcap * 2 : 4096;
        mstack = realloc(mstack, mcap * sizeof *mstack);
        if (!mstack) oom();
    }
    mstack[msp++] = v;
}

static void mark_cref(CRef *c) {
    for (; c; c = c->next) gc_mark_value(c->klass);
}

static void mark_method(Method *m) {
    if (!m) return;
    gc_mark_value(m->owner);
    gc_mark_value(m->proc);
    mark_cref(m->cref);
}

static void mark_children(VALUE v) {
    RBasic *o = RBASIC(v);
    gc_mark_value(o->klass);
    switch (o->type) {
    case T_OBJECT:
        for (long i = 0; i < ROBJ(v)->n; i++) gc_mark_value(ROBJ(v)->iv[i]);
        break;
    case T_CLASS: {
        ClassExt *x = CX(v);
        if (!x) break;
        gc_mark_value(x->name);
        gc_mark_value(x->super);
        gc_mark_value(x->incs);
        gc_mark_value(x->prepends);
        gc_mark_value(x->meta);
        gc_mark_value(x->attached);
        gc_mark_value(x->lexparent);
        gc_mark_value(x->anc);
        for (long i = 0; i < x->niv; i++) gc_mark_value(x->iv[i]);
        if (x->mtab)
            for (long i = 0; i < x->mtab->cap; i++)
                if (x->mtab->keys[i] && x->mtab->keys[i] != (uintptr_t)-1) mark_method((Method *)x->mtab->vals[i]);
        if (x->consts)
            for (long i = 0; i < x->consts->cap; i++)
                if (x->consts->keys[i] && x->consts->keys[i] != (uintptr_t)-1) gc_mark_value(x->consts->vals[i]);
        break;
    }
    case T_ARRAY:
        for (long i = 0; i < RARY(v)->len; i++) gc_mark_value(RARY(v)->ptr[i]);
        break;
    case T_HASH:
        htab_mark(RHASH(v)->t);
        gc_mark_value(RHASH(v)->ifnone);
        gc_mark_value(RHASH(v)->defproc);
        break;
    case T_RANGE:
        gc_mark_value(RRANGE(v)->beg);
        gc_mark_value(RRANGE(v)->end);
        break;
    case T_PROC:
        gc_mark_value(RPROC(v)->env);
        gc_mark_value(RPROC(v)->self);
        gc_mark_value(RPROC(v)->blk);
        mark_cref(RPROC(v)->cref);
        mark_method(RPROC(v)->me);
        break;
    case T_ENV:
        gc_mark_value(RENV(v)->parent);
        for (long i = 0; i < RENV(v)->n; i++) gc_mark_value(RENV(v)->slots[i]);
        break;
    case T_METHOD:
        gc_mark_value(RMETH(v)->recv);
        gc_mark_value(RMETH(v)->owner);
        mark_method(RMETH(v)->me);
        break;
    case T_REGEXP: gc_mark_value(RREGEXP(v)->src); break;
    case T_MATCH:
        gc_mark_value(RMATCH(v)->str);
        gc_mark_value(RMATCH(v)->re);
        break;
    case T_DATA:
        if (RDATA(v)->mark) RDATA(v)->mark(RDATA(v)->ptr);
        break;
    }
}

static void free_obj(RBasic *o) {
    VALUE v = (VALUE)o;
    switch (o->type) {
    case T_OBJECT: free(ROBJ(v)->iv); break;
    case T_STRING: free(RSTR(v)->ptr); break;
    case T_ARRAY: free(RARY(v)->ptr); break;
    case T_HASH: htab_free(RHASH(v)->t); break;
    case T_ENV:
        if (RENV(v)->slots != RENV(v)->inl) free(RENV(v)->slots);
        break;
    case T_BIGNUM: free(RBIG(v)->d); break;
    case T_REGEXP: regex_free(RREGEXP(v)->re); break;
    case T_MATCH: free(RMATCH(v)->caps); break;
    case T_DATA:
        if (RDATA(v)->free) RDATA(v)->free(RDATA(v)->ptr);
        break;
    }
}

#if defined(__SANITIZE_ADDRESS__)
#define NO_ASAN __attribute__((no_sanitize_address))
#else
#define NO_ASAN
#endif
static void __attribute__((noinline)) NO_ASAN scan_range(void *lo, void *hi) {
    uintptr_t *p = (uintptr_t *)(((uintptr_t)lo + 7) & ~(uintptr_t)7);
    for (; (void *)p < hi; p++)
        if (is_heap_ptr(*p)) gc_mark_value(*p);
}

static void __attribute__((noinline)) scan_stack(void) {
    jmp_buf regs;
    setjmp(regs);
    volatile char here;
    scan_range((void *)regs, (char *)regs + sizeof regs);
    void *lo = (void *)&here, *hi = stack_top;
    if (lo > hi) { void *t = lo; lo = hi; hi = t; }
    scan_range(lo, hi);
}

extern void vm_mark_roots(void);

void gc_collect(void) {
    if (gc_disabled) return;
    gc_count++;
    msp = 0;
    for (long i = 0; i < nroots; i++) gc_mark_value(*roots[i]);
    for (long i = 0; i < niseqs; i++)
        for (int j = 0; j < iseqs[i]->nlits; j++) gc_mark_value(iseqs[i]->lits[j]);
    vm_mark_roots();
    scan_stack();
    while (msp > 0) mark_children(mstack[--msp]);
    live_slots = 0;
    for (long a = 0; a < narenas; a++) {
        char *base = arenas[a].base;
        for (long j = 0; j < ARENA_SLOTS; j++) {
            RBasic *o = (RBasic *)(base + (size_t)j * SLOT);
            if (o->type == T_NONE) continue;
            if (o->mark) {
                o->mark = 0;
                live_slots++;
                continue;
            }
            free_obj(o);
            o->type = T_NONE;
            o->klass = (VALUE)freelist;
            freelist = o;
        }
    }
    allocated_since = 0;
    malloc_increase = 0;
    threshold = stress ? stress : live_slots < 100000 ? 100000 : live_slots;
}

// --- tables: open addressing, keys are IDs or pointers (never 0) ---
#define TOMB ((uintptr_t)-1)

Table *tbl_new(void) {
    Table *t = xcalloc(1, sizeof *t);
    return t;
}

static inline uint64_t mix(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return k;
}

bool tbl_get(Table *t, uintptr_t k, uintptr_t *v) {
    if (!t || !t->cap) return false;
    long m = t->cap - 1, i = mix(k) & m;
    for (;;) {
        uintptr_t kk = t->keys[i];
        if (kk == k) {
            if (v) *v = t->vals[i];
            return true;
        }
        if (!kk) return false;
        i = (i + 1) & m;
    }
}

static void tbl_grow(Table *t) {
    long oc = t->cap;
    uintptr_t *ok = t->keys, *ov = t->vals;
    t->cap = oc ? oc * 2 : 8;
    t->keys = xcalloc(t->cap, sizeof(uintptr_t));
    t->vals = xcalloc(t->cap, sizeof(uintptr_t));
    t->n = 0;
    for (long i = 0; i < oc; i++)
        if (ok[i] && ok[i] != TOMB) tbl_set(t, ok[i], ov[i]);
    free(ok);
    free(ov);
}

void tbl_set(Table *t, uintptr_t k, uintptr_t v) {
    if ((t->n + 1) * 4 >= t->cap * 3) tbl_grow(t);
    long m = t->cap - 1, i = mix(k) & m, tomb = -1;
    for (;;) {
        uintptr_t kk = t->keys[i];
        if (kk == k) {
            t->vals[i] = v;
            return;
        }
        if (kk == TOMB && tomb < 0) tomb = i;
        if (!kk) break;
        i = (i + 1) & m;
    }
    if (tomb >= 0) i = tomb;
    else t->n++;
    t->keys[i] = k;
    t->vals[i] = v;
}

bool tbl_del(Table *t, uintptr_t k) {
    if (!t || !t->cap) return false;
    long m = t->cap - 1, i = mix(k) & m;
    for (;;) {
        uintptr_t kk = t->keys[i];
        if (kk == k) {
            t->keys[i] = TOMB;
            return true;
        }
        if (!kk) return false;
        i = (i + 1) & m;
    }
}

// --- symbols ---
static char **sym_names;
static long *sym_lens;
static long nsyms = 1, csyms;
static uint32_t *sym_idx;
static long sym_icap;

static uint64_t fnv(const char *s, long n) {
    uint64_t h = 1469598103934665603ULL;
    for (long i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void sym_rehash(void) {
    free(sym_idx);
    sym_icap = sym_icap ? sym_icap * 2 : 1024;
    sym_idx = xcalloc(sym_icap, sizeof *sym_idx);
    for (long id = 1; id < nsyms; id++) {
        long i = fnv(sym_names[id], sym_lens[id]) & (sym_icap - 1);
        while (sym_idx[i]) i = (i + 1) & (sym_icap - 1);
        sym_idx[i] = id;
    }
}

ID intern2(const char *s, long n) {
    if (!sym_icap) sym_rehash();
    long i = fnv(s, n) & (sym_icap - 1);
    while (sym_idx[i]) {
        ID id = sym_idx[i];
        if (sym_lens[id] == n && !memcmp(sym_names[id], s, n)) return id;
        i = (i + 1) & (sym_icap - 1);
    }
    if (nsyms == csyms || !csyms) {
        csyms = csyms ? csyms * 2 : 1024;
        sym_names = xrealloc(sym_names, csyms * sizeof *sym_names);
        sym_lens = xrealloc(sym_lens, csyms * sizeof *sym_lens);
    }
    char *c = xmalloc(n + 1);
    memcpy(c, s, n);
    c[n] = 0;
    ID id = nsyms++;
    sym_names[id] = c;
    sym_lens[id] = n;
    sym_idx[i] = id;
    if (nsyms * 2 > sym_icap) sym_rehash();
    return id;
}

ID intern(const char *s) { return intern2(s, strlen(s)); }
const char *id_name(ID id) { return id && id < nsyms ? sym_names[id] : "?"; }
long id_len(ID id) { return id && id < nsyms ? sym_lens[id] : 1; }
