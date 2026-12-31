// lisp_gc.h: the heap, allocation and the mark-and-sweep collector.

#define BLOCK_CELLS 32768

typedef struct Block {
    Obj *cells;   // BLOCK_CELLS cells, 32-byte aligned
    void *raw;
} Block;

static Block *blocks;
static int nblocks, blocks_cap;
static Obj *free_list;
static size_t live_cells, alloc_since_gc, gc_threshold = BLOCK_CELLS * 4;
static size_t extra_bytes; // malloc'd payload since the last collection
static bool gc_wanted;
static void *stack_bottom;
static size_t gc_count;

// Roots outside the heap and the stack: static V variables and arrays.
typedef struct { V *p; size_t n; } RootRange;
static RootRange roots[64];
static int nroots;
static void add_root(V *p, size_t n) { roots[nroots].p = p; roots[nroots++].n = n; }

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) { fputs("lisp: out of memory\n", stderr); exit(70); }
    extra_bytes += n;
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) { fputs("lisp: out of memory\n", stderr); exit(70); }
    extra_bytes += n / 2;
    return p;
}

static int block_cmp(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)((const Block *)a)->cells, y = (uintptr_t)((const Block *)b)->cells;
    return x < y ? -1 : x > y;
}

static void new_block(void) {
    void *raw = malloc(BLOCK_CELLS * sizeof(Obj) + 32);
    if (!raw) { fputs("lisp: out of memory\n", stderr); exit(70); }
    Obj *cells = (Obj *)(((uintptr_t)raw + 31) & ~(uintptr_t)31);
    for (int i = BLOCK_CELLS - 1; i >= 0; i--) {
        cells[i].type = T_FREE;
        cells[i].mark = 0;
        cells[i].u.free.next = free_list;
        free_list = &cells[i];
    }
    if (nblocks == blocks_cap) {
        blocks_cap = blocks_cap ? blocks_cap * 2 : 16;
        blocks = realloc(blocks, blocks_cap * sizeof(Block));
    }
    blocks[nblocks].cells = cells;
    blocks[nblocks++].raw = raw;
    qsort(blocks, nblocks, sizeof(Block), block_cmp);
}

// The cell that p points into, or NULL if p is not a heap pointer.
static Obj *heap_cell(uintptr_t p) {
    int lo = 0, hi = nblocks - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uintptr_t start = (uintptr_t)blocks[mid].cells, end = start + BLOCK_CELLS * sizeof(Obj);
        if (p < start) hi = mid - 1;
        else if (p >= end) lo = mid + 1;
        else {
            Obj *c = (Obj *)(start + (p - start) / sizeof(Obj) * sizeof(Obj));
            return c->type == T_FREE ? NULL : c;
        }
    }
    return NULL;
}

static V alloc(int type) {
    if (!free_list) new_block();
    Obj *o = free_list;
    free_list = o->u.free.next;
    memset(o, 0, sizeof *o);
    o->type = type;
    live_cells++;
    if (++alloc_since_gc > gc_threshold || extra_bytes > 64u << 20) gc_wanted = true;
    return o;
}

// ---------- marking ----------
static V *mstack;
static size_t mstack_n, mstack_cap;

static inline void mpush(V v) {
    if (!IS_PTR(v) || !v || v->mark) return;
    v->mark = 1;
    if (mstack_n == mstack_cap) {
        mstack_cap = mstack_cap ? mstack_cap * 2 : 4096;
        mstack = realloc(mstack, mstack_cap * sizeof(V));
    }
    mstack[mstack_n++] = v;
}

static void mark_children(V v) {
    switch (v->type) {
    case T_CONS: mpush(CAR(v)); mpush(CDR(v)); break;
    case T_SYMBOL: {
        Symbol *s = v->u.sym;
        mpush(s->name); mpush(s->value); mpush(s->fn); mpush(s->plist);
        mpush(s->setf); mpush(s->cls); mpush(s->type);
        break;
    }
    case T_RATIO: mpush(v->u.rat.num); mpush(v->u.rat.den); break;
    case T_VECTOR:
        for (size_t i = 0; i < v->u.vec.cap; i++) mpush(v->u.vec.items[i]);
        break;
    case T_ARRAY: mpush(v->u.arr.dims); mpush(v->u.arr.data); break;
    case T_HASH: {
        Hash *h = v->u.hash;
        mpush(h->test);
        for (size_t i = 0; i < h->cap; i++)
            if (h->keys[i] && h->keys[i] != UNBOUND) { mpush(h->keys[i]); mpush(h->vals[i]); }
        break;
    }
    case T_CLOSURE: mpush(v->u.fn.code); mpush(v->u.fn.env); mpush(v->u.fn.name); break;
    case T_BUILTIN: mpush(v->u.bi.name); break;
    case T_MACRO: mpush(v->u.mac.fn); break;
    case T_INSTANCE: mpush(v->u.inst.cls); mpush(v->u.inst.slots); break;
    case T_CLASS: {
        Class *c = v->u.cls;
        mpush(c->name); mpush(c->supers); mpush(c->cpl); mpush(c->dslots);
        mpush(c->slots); mpush(c->report); mpush(c->initargs); mpush(c->subclasses);
        break;
    }
    case T_GENERIC: mpush(v->u.gf->name); mpush(v->u.gf->methods); mpush(v->u.gf->lambda_list); break;
    case T_STREAM: mpush(v->u.stream->str); mpush(v->u.stream->name); break;
    case T_TAG: mpush(v->u.tag.name); break;
    default: break;
    }
}

static void mark_range(void *lo, void *hi) {
    uintptr_t a = ((uintptr_t)lo + 7) & ~(uintptr_t)7;
    for (; a + sizeof(void *) <= (uintptr_t)hi; a += sizeof(void *)) {
        uintptr_t p = *(uintptr_t *)a;
        if ((p & 7) == 1 || (p & 7) == 2) continue; // fixnum or character
        Obj *c = heap_cell(p & ~(uintptr_t)7);
        if (c) mpush(c);
    }
}

static void free_cell_payload(V v) {
    switch (v->type) {
    case T_STRING: free(v->u.str.s); break;
    case T_VECTOR: free(v->u.vec.items); break;
    case T_BIGNUM: free(v->u.big.d); break;
    case T_SYMBOL: free(v->u.sym); break;
    case T_HASH: free(v->u.hash->keys); free(v->u.hash->vals); free(v->u.hash); break;
    case T_CLASS: free(v->u.cls); break;
    case T_GENERIC: free(v->u.gf); break;
    case T_STREAM:
        if (v->u.stream->kind == ST_FILE && v->u.stream->open && v->u.stream->f) fclose(v->u.stream->f);
        free(v->u.stream);
        break;
    default: break;
    }
}

static void mark_extra_roots(void);

static __attribute__((noinline)) void gc_collect(void) {
    jmp_buf regs; // spills callee-saved registers onto the stack
    setjmp(regs);
    volatile char here;
    mark_range((void *)&here, stack_bottom);
    mark_range(regs, (char *)regs + sizeof regs);
    for (int i = 0; i < nroots; i++)
        for (size_t j = 0; j < roots[i].n; j++) mpush(roots[i].p[j]);
    mpush(NIL);
    mark_extra_roots();
    while (mstack_n) mark_children(mstack[--mstack_n]);
    // sweep
    size_t live = 0;
    for (int b = 0; b < nblocks; b++) {
        Obj *cells = blocks[b].cells;
        for (int i = 0; i < BLOCK_CELLS; i++) {
            Obj *o = &cells[i];
            if (o->type == T_FREE) continue;
            if (o->mark) { o->mark = 0; live++; continue; }
            free_cell_payload(o);
            o->type = T_FREE;
            o->u.free.next = free_list;
            free_list = o;
        }
    }
    nil_obj.mark = 0;
    live_cells = live;
    alloc_since_gc = 0;
    extra_bytes = 0;
    gc_wanted = false;
    gc_count++;
    // keep the heap at least twice the live data
    gc_threshold = live > BLOCK_CELLS * 2 ? live : BLOCK_CELLS * 2;
}

static int gc_torture; // LISP_GC_TORTURE=N: collect every N safe points (testing)
static int gc_torture_count;
static inline void gc_safepoint(void) {
    if (gc_wanted || (gc_torture && ++gc_torture_count >= gc_torture)) {
        gc_torture_count = 0;
        gc_collect();
    }
}
