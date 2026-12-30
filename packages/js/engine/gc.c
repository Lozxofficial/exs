// The garbage collector: mark and sweep.
//
// It only runs at safe points in the interpreter (calls and backward
// jumps), never inside an allocation. Roots are the runtime's own objects,
// the VM stack, and, conservatively, the C stack: any word there that is the
// address of a heap object keeps it alive. That keeps native functions that
// call back into JavaScript (Array.prototype.map and friends) safe without
// registering their temporaries.

Rt R;

static void oom(void) {
    fputs("js: out of memory\n", stderr);
    exit(70);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) oom();
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) oom();
    return p;
}
static void *xcalloc(size_t n, size_t m) {
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) oom();
    return p;
}

static inline size_t ptr_hash(void *p) {
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 17;
    x *= 0xed5ad4bbU;
    x ^= x >> 11;
    return (size_t)x;
}

static void set_insert(void *p) {
    if ((R.setn + 1) * 2 > R.setcap) {
        size_t oc = R.setcap;
        void **old = R.set;
        R.setcap = oc ? oc * 2 : 4096;
        R.set = xcalloc(R.setcap, sizeof(void *));
        R.setn = 0;
        for (size_t i = 0; i < oc; i++)
            if (old[i]) set_insert(old[i]);
        free(old);
    }
    size_t m = R.setcap - 1, i = ptr_hash(p) & m;
    while (R.set[i]) i = (i + 1) & m;
    R.set[i] = p;
    R.setn++;
}

static bool set_has(void *p) {
    if (!R.setcap || ((uintptr_t)p & 7)) return false;
    size_t m = R.setcap - 1, i = ptr_hash(p) & m;
    while (R.set[i]) {
        if (R.set[i] == p) return true;
        i = (i + 1) & m;
    }
    return false;
}

static void *gc_alloc(size_t size, int type) {
    GCHdr *h = calloc(1, size);
    if (!h) {
        oom();
    }
    h->type = type;
    h->next = R.heap;
    R.heap = h;
    R.bytes += size;
    set_insert(h);
    return h;
}

// --- marking ---

static GCHdr **gray;
static size_t ngray, capgray;

static inline void mark_h(GCHdr *h) {
    if (!h || h->mark) return;
    h->mark = 1;
    if (h->type == GC_STR) return;
    if (ngray == capgray) {
        capgray = capgray ? capgray * 2 : 1024;
        gray = xrealloc(gray, capgray * sizeof(*gray));
    }
    gray[ngray++] = h;
}

static inline void mark_v(Value v) {
    if (v.tag == T_STR || v.tag == T_SYM || v.tag == T_OBJ) mark_h(v.h);
}

static void mark_vals(Value *v, size_t n) {
    for (size_t i = 0; i < n; i++) mark_v(v[i]);
}

static void mark_gen(Gen *g) {
    if (!g) return;
    mark_h(&g->func->h);
    if (g->callee) mark_h(&g->callee->h);
    if (g->env) mark_h(&g->env->h);
    mark_v(g->thisv);
    mark_v(g->newtarget);
    mark_vals(g->saved, g->nsaved);
    for (uint32_t i = 0; i < g->nhandlers; i++)
        if (g->handlers[i].env) mark_h(&g->handlers[i].env->h);
    if (g->promise) mark_h(&g->promise->h);
    mark_vals(g->queue, g->qlen * 3);
}

static void trace(GCHdr *h) {
    switch (h->type) {
    case GC_SYM: {
        Sym *y = (Sym *)h;
        if (y->desc) mark_h(&y->desc->h);
        break;
    }
    case GC_ENV: {
        Env *e = (Env *)h;
        if (e->parent) mark_h(&e->parent->h);
        mark_vals(e->v, e->n);
        break;
    }
    case GC_FUNC: {
        Func *f = (Func *)h;
        mark_vals(f->consts, f->nconsts);
        for (uint32_t i = 0; i < f->nfuncs; i++) mark_h(&f->funcs[i]->h);
        if (f->name) mark_h(&f->name->h);
        if (f->file) mark_h(&f->file->h);
        if (f->source) mark_h(&f->source->h);
        break;
    }
    case GC_OBJ: {
        Obj *o = (Obj *)h;
        if (o->proto) mark_h(&o->proto->h);
        for (uint32_t i = 0; i < o->nprops; i++) {
            Prop *p = &o->props[i];
            if (p->key) mark_h(p->key);
            mark_v(p->v);
            if (p->flags & PF_ACCESSOR) mark_v(p->set);
        }
        mark_vals(o->items, o->len);
        switch (o->cls) {
        case CLS_FUNCTION:
            if (o->u.fn.func) mark_h(&o->u.fn.func->h);
            if (o->u.fn.env) mark_h(&o->u.fn.env->h);
            if (o->u.fn.home) mark_h(&o->u.fn.home->h);
            mark_v(o->u.fn.thisv);
            mark_v(o->u.fn.fields);
            mark_v(o->u.fn.newtarget);
            break;
        case CLS_NATIVE:
            mark_v(o->u.nat.data[0]);
            mark_v(o->u.nat.data[1]);
            break;
        case CLS_BOUND:
            mark_v(o->u.bound.target);
            mark_v(o->u.bound.thisv);
            mark_vals(o->u.bound.args, o->u.bound.argc);
            break;
        case CLS_BOOLEAN: case CLS_NUMBER: case CLS_STRING: case CLS_SYMBOL: case CLS_DATE:
            mark_v(o->u.prim);
            break;
        case CLS_REGEXP:
            if (o->u.re.source) mark_h(&o->u.re.source->h);
            break;
        case CLS_MAP: case CLS_SET: case CLS_WEAKMAP: case CLS_WEAKSET:
            if (o->u.map)
                for (uint32_t i = 0; i < o->u.map->n; i++) {
                    mark_v(o->u.map->ents[i].k);
                    mark_v(o->u.map->ents[i].v);
                }
            break;
        case CLS_PROMISE:
            if (o->u.promise) {
                mark_v(o->u.promise->result);
                mark_vals(o->u.promise->reactions, o->u.promise->nreact * 3);
            }
            break;
        case CLS_GENERATOR: case CLS_ASYNCFN:
            mark_gen(o->u.gen);
            break;
        case CLS_ITER:
            mark_v(o->u.it.obj);
            break;
        case CLS_FORIN:
            mark_vals(o->u.forin.keys, o->u.forin.n);
            mark_v(o->u.forin.obj);
            break;
        }
        break;
    }
    }
}

__attribute__((no_sanitize_address)) static void mark_conservative(void **from, void **to) {
    for (void **p = from; p < to; p++) {
        void *q = *p;
        if (q && set_has(q)) mark_h((GCHdr *)q);
    }
}

static void mark_atoms(void);

__attribute__((noinline)) static void mark_cstack(void) {
    jmp_buf regs; // spills callee-saved registers onto the stack
    setjmp(regs);
    volatile char here;
    void *lo = (void *)&here, *hi = R.cstack_base;
    if (lo > hi) {
        void *t = lo;
        lo = hi;
        hi = t;
    }
    lo = (void *)((uintptr_t)lo & ~(uintptr_t)7);
    mark_conservative((void **)lo, (void **)hi);
    mark_conservative((void **)regs, (void **)((char *)regs + sizeof(regs)));
}

static void free_obj_data(Obj *o) {
    free(o->props);
    free(o->idx);
    free(o->items);
    switch (o->cls) {
    case CLS_BOUND: free(o->u.bound.args); break;
    case CLS_REGEXP: if (o->u.re.re) regex_free(o->u.re.re); break;
    case CLS_MAP: case CLS_SET: case CLS_WEAKMAP: case CLS_WEAKSET:
        if (o->u.map) {
            free(o->u.map->ents);
            free(o->u.map->buckets);
            free(o->u.map);
        }
        break;
    case CLS_PROMISE:
        if (o->u.promise) {
            free(o->u.promise->reactions);
            free(o->u.promise);
        }
        break;
    case CLS_GENERATOR: case CLS_ASYNCFN:
        if (o->u.gen) {
            free(o->u.gen->saved);
            free(o->u.gen->handlers);
            free(o->u.gen->queue);
            free(o->u.gen);
        }
        break;
    case CLS_FORIN: free(o->u.forin.keys); break;
    }
}

static void gc_collect(void) {
    // roots
    mark_atoms();
    for (Value *v = R.stack; v < R.hwm; v++) {
        if ((v->tag == T_STR || v->tag == T_OBJ || v->tag == T_SYM) && set_has(v->h)) mark_h(v->h);
    }
    for (uint32_t i = 0; i < R.nframes; i++) {
        Frame *f = &R.frames[i];
        if (f->callee) mark_h(&f->callee->h);
        if (f->func) mark_h(&f->func->h);
        if (f->env) mark_h(&f->env->h);
        mark_v(f->thisv);
        mark_v(f->newtarget);
        if (f->gen) mark_h(&f->gen->h);
    }
    for (uint32_t i = 0; i < R.nhandlers; i++)
        if (R.handlers[i].env) mark_h(&R.handlers[i].env->h);
    if (R.has_exc) mark_v(R.exc);
    mark_v(R.retval);
    mark_v(R.newtarget);
    mark_v(R.suspended_value);
    Obj **protos = &R.global;
    for (Obj **p = protos; p <= &R.forin_dummy; p++)
        if (*p) mark_h(&(*p)->h);
    Sym **syms = &R.sym_iterator;
    for (Sym **p = syms; p <= &R.sym_isConcatSpreadable; p++)
        if (*p) mark_h(&(*p)->h);
    if (R.symregistry) mark_h(&R.symregistry->h);
    for (uint32_t i = R.jobhead; i != R.jobtail; i = (i + 1) % R.jobcap) {
        mark_v(R.jobs[i].fn);
        mark_v(R.jobs[i].arg);
        mark_v(R.jobs[i].a2);
        mark_v(R.jobs[i].a3);
    }
    for (uint32_t i = 0; i < R.ntimers; i++) {
        mark_v(R.timers[i].fn);
        mark_vals(R.timers[i].args, R.timers[i].argc);
    }
    for (uint32_t i = 0; i < R.nrej; i++) mark_h(&R.rejections[i]->h);
    mark_cstack();
    while (ngray) trace(gray[--ngray]);

    // drop interned strings nobody uses
    for (uint32_t i = 0; i < R.capintern; i++) {
        Str *s = R.intern[i];
        if (s && s != (Str *)1 && !s->h.mark) R.intern[i] = (Str *)1; // tombstone
    }
    // sweep
    memset(R.set, 0, R.setcap * sizeof(void *));
    R.setn = 0;
    size_t live = 0;
    GCHdr **pp = &R.heap;
    while (*pp) {
        GCHdr *h = *pp;
        if (h->mark) {
            h->mark = 0;
            set_insert(h);
            live++;
            pp = &h->next;
        } else {
            *pp = h->next;
            if (h->type == GC_OBJ) free_obj_data((Obj *)h);
            else if (h->type == GC_FUNC) {
                Func *f = (Func *)h;
                free(f->code);
                free(f->consts);
                free(f->funcs);
                free(f->lines);
                free(f->calls);
            }
            free(h);
        }
    }
    // the byte count is approximate: objects own malloc'd parts too
    R.bytes = live * 96;
    size_t floor_bytes = R.gc_stress ? 4096 : (32u << 20);
    R.threshold = R.bytes * 2 < floor_bytes ? floor_bytes : R.bytes * 2;
    if (R.gc_stress) R.threshold = R.bytes + 4096;
}

static void gc_maybe(void) {
    if (R.bytes > R.threshold) gc_collect();
}
