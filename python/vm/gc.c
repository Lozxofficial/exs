// Memory: every object is allocated here and kept on one list. When enough
// has been allocated, a collection marks what can still be reached and frees
// the rest.
//
// Marking starts from the roots (the running frames, the modules, the
// exception being raised, static variables registered with gc_root) and from
// the C stack: any word on it that points into an object keeps that object,
// so C code may hold objects in local variables across calls that allocate.
// The compiler keeps its objects in malloc'd memory, so it pauses collection.
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include "py.h"

static Obj *heap;               // every object, newest first
static size_t nobjs;
size_t gc_allocated;            // bytes in objects now
static size_t since_gc, next_gc = 8 << 20;
static uint32_t epoch = 1;
int gc_paused;
static void *stack_base;

static Obj ***roots;
static int nroots, caproots;

static Obj **markstack;
static size_t nmark, capmark;

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("python: out of memory\n", stderr);
        exit(1);
    }
    return p;
}

void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        fputs("python: out of memory\n", stderr);
        exit(1);
    }
    return p;
}

void *xcalloc(size_t n, size_t m) {
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) {
        fputs("python: out of memory\n", stderr);
        exit(1);
    }
    return p;
}

void gc_init(void *base) { stack_base = base; }

void gc_root(Obj **slot) {
    for (int i = 0; i < nroots; i++)
        if (roots[i] == slot) return;
    if (nroots == caproots) {
        caproots = caproots ? caproots * 2 : 64;
        roots = xrealloc(roots, caproots * sizeof(Obj **));
    }
    roots[nroots++] = slot;
}

void *gc_alloc(Type *t, size_t size) {
    if (since_gc >= next_gc && !gc_paused) gc_collect();
    Obj *o = calloc(1, size);
    if (!o) {
        gc_collect();
        o = xcalloc(1, size);
    }
    o->type = t;
    o->size = (uint32_t)size;
    o->gcnext = heap;
    heap = o;
    nobjs++;
    gc_allocated += size;
    since_gc += size;
    return o;
}

// --- marking ---

void mark_obj(Obj *o) {
    if (!o || o->mark == epoch) return;
    o->mark = epoch;
    if (nmark == capmark) {
        capmark = capmark ? capmark * 2 : 4096;
        markstack = xrealloc(markstack, capmark * sizeof(Obj *));
    }
    markstack[nmark++] = o;
}

void mark_frame(Frame *f) {
    if (!f) return;
    mark_obj((Obj *)f->code);
    mark_obj(f->globals);
    mark_obj(f->builtins);
    mark_obj(f->locals);
    mark_obj((Obj *)f->gen);
    int n = f->code ? f->code->nlocals + f->code->ncells + f->code->nfrees : 0;
    for (int i = 0; i < n; i++) mark_obj(f->vals[i]);
    for (int i = 0; i < f->sp; i++) mark_obj(f->stack[i]);
}

static void mark_children(Obj *o) {
    mark_obj((Obj *)o->type);
    if (is_subinst(o)) mark_obj(*slot_dict(o));
    switch (o->type->layout) {
    case L_TYPE: {
        Type *t = (Type *)o;
        mark_obj(t->name);
        mark_obj((Obj *)t->base);
        mark_obj(t->bases);
        mark_obj(t->mro);
        mark_obj(t->dict);
        mark_obj(t->module);
        break;
    }
    case L_TUPLE:
        for (int64_t i = 0; i < T(o)->n; i++) mark_obj(T(o)->items[i]);
        break;
    case L_LIST:
        for (int64_t i = 0; i < L(o)->n; i++) mark_obj(L(o)->items[i]);
        break;
    case L_DICT: {
        DictObj *d = D(o);
        for (int64_t i = 0; i < d->n; i++) {
            mark_obj(d->e[i].k);
            mark_obj(d->e[i].v);
        }
        break;
    }
    case L_SETOBJ: case L_FROZENSET: {
        SetObj *s = SET(o);
        for (int64_t i = 0; i <= s->mask && s->t; i++) mark_obj(s->t[i].k);
        break;
    }
    case L_SLICE:
        mark_obj(((SliceObj *)o)->start);
        mark_obj(((SliceObj *)o)->stop);
        mark_obj(((SliceObj *)o)->step);
        break;
    case L_FUNC: {
        FuncObj *f = F(o);
        mark_obj((Obj *)f->code);
        mark_obj(f->globals);
        mark_obj(f->defaults);
        mark_obj(f->kwdefaults);
        mark_obj(f->closure);
        mark_obj(f->name);
        mark_obj(f->qualname);
        mark_obj(f->module);
        mark_obj(f->doc);
        mark_obj(f->dict);
        mark_obj(f->annotations);
        break;
    }
    case L_BUILTIN: mark_obj(((BuiltinObj *)o)->self); break;
    case L_METHOD:
        mark_obj(((MethodObj *)o)->func);
        mark_obj(((MethodObj *)o)->self);
        break;
    case L_INSTANCE: case L_OBJECT: mark_obj(((InstanceObj *)o)->dict); break;
    case L_MODULE:
        mark_obj(((ModuleObj *)o)->dict);
        mark_obj(((ModuleObj *)o)->name);
        break;
    case L_CODE: {
        Code *c = (Code *)o;
        mark_obj(c->consts);
        mark_obj(c->names);
        mark_obj(c->varnames);
        mark_obj(c->cellvars);
        mark_obj(c->freevars);
        mark_obj(c->name);
        mark_obj(c->qualname);
        mark_obj(c->filename);
        break;
    }
    case L_CELL: mark_obj(((CellObj *)o)->v); break;
    case L_GEN: {
        GenObj *g = (GenObj *)o;
        mark_obj(g->name);
        mark_frame(g->frame);
        break;
    }
    case L_ITER:
        mark_obj(((IterObj *)o)->src);
        mark_obj(((IterObj *)o)->a);
        mark_obj(((IterObj *)o)->b);
        break;
    case L_PROPERTY: {
        PropertyObj *p = (PropertyObj *)o;
        mark_obj(p->fget);
        mark_obj(p->fset);
        mark_obj(p->fdel);
        mark_obj(p->doc);
        break;
    }
    case L_STATICMETHOD: case L_CLASSMETHOD: mark_obj(((WrapObj *)o)->f); break;
    case L_SUPER:
        mark_obj((Obj *)((SuperObj *)o)->t);
        mark_obj(((SuperObj *)o)->obj);
        break;
    case L_FILE:
        mark_obj(((FileObj *)o)->name);
        mark_obj(((FileObj *)o)->mode);
        break;
    case L_DICTVIEW: mark_obj(((DictViewObj *)o)->dict); break;
    default: break;
    }
}

static void drain(void) {
    while (nmark) {
        Obj *o = markstack[--nmark];
        mark_children(o);
    }
}

// --- the C stack ---

static Obj **sorted;
static size_t nsorted;

static int cmp_addr(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)*(Obj **)a, y = (uintptr_t)*(Obj **)b;
    return x < y ? -1 : x > y;
}

static void mark_word(uintptr_t w) {
    if (!nsorted || w < (uintptr_t)sorted[0]) return;
    size_t lo = 0, hi = nsorted;
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if ((uintptr_t)sorted[mid] <= w) lo = mid;
        else hi = mid;
    }
    Obj *o = sorted[lo];
    if (w < (uintptr_t)o + o->size) mark_obj(o);
}

static void __attribute__((noinline)) scan_stack(void) {
    jmp_buf regs;   // the callee-saved registers, spilled to the stack
    setjmp(regs);
    volatile uintptr_t here = 0;
    uintptr_t *p = (uintptr_t *)(((uintptr_t)&here) & ~(uintptr_t)7);
    uintptr_t *end = (uintptr_t *)stack_base;
    for (; p < end; p++) mark_word(*p);
    uintptr_t *r = (uintptr_t *)&regs;
    for (size_t i = 0; i < (sizeof(regs)) / (sizeof(uintptr_t)); i++) mark_word(r[i]);
}

// --- sweeping ---

static void finalize(Obj *o) {
    switch (o->type->layout) {
    case L_LIST: free(L(o)->items); break;
    case L_DICT: free(D(o)->e); free(D(o)->ix); break;
    case L_SETOBJ: case L_FROZENSET: free(SET(o)->t); break;
    case L_INT: case L_BOOL: if (I(o)->big) big_free(I(o)->big); break;
    case L_CODE: {
        Code *c = (Code *)o;
        free(c->ops);
        free(c->lines);
        free(c->cell2arg);
        break;
    }
    case L_GEN: if (((GenObj *)o)->frame) free_frame(((GenObj *)o)->frame); break;
    case L_FILE: {
        FileObj *f = (FileObj *)o;
        if (f->f && !f->closed && f->owned) fclose(f->f);
        else if (f->f && !f->closed) fflush(f->f);
        break;
    }
    case L_BYTEARRAY: free(((ByteArrayObj *)o)->s); break;
    default: break;
    }
}

extern Obj *intern_table;

void gc_collect(void) {
    if (gc_paused || !stack_base) return;
    epoch++;
    if (epoch == 0) epoch = 1;
    // the heap's objects by address, for the stack scan
    nsorted = 0;
    sorted = xrealloc(sorted, (nobjs + 1) * sizeof(Obj *));
    for (Obj *o = heap; o; o = o->gcnext) sorted[nsorted++] = o;
    qsort(sorted, nsorted, sizeof(Obj *), cmp_addr);
    for (int i = 0; i < nroots; i++) mark_obj(*roots[i]);
    mark_obj(vm.exc);
    mark_obj(vm.builtins);
    mark_obj(vm.modules);
    mark_obj(vm.path);
    mark_obj(vm.argv);
    mark_obj(vm.tb);
    mark_obj(vm.main_dir);
    for (int i = 0; i < vm.nexc; i++) mark_obj(vm.excstack[i]);
    for (Frame *f = vm.frame; f; f = f->back) mark_frame(f);
    drain();
    scan_stack();
    drain();
    // sweep
    Obj **link = &heap;
    size_t live = 0, n = 0;
    while (*link) {
        Obj *o = *link;
        if (o->mark != epoch) {
            *link = o->gcnext;
            finalize(o);
            gc_allocated -= o->size;
            free(o);
        } else {
            live += o->size;
            n++;
            link = &o->gcnext;
        }
    }
    nobjs = n;
    since_gc = 0;
    next_gc = live * 2 > (8u << 20) ? live * 2 : (8u << 20);
    free(sorted);
    sorted = NULL;
    nsorted = 0;
}
