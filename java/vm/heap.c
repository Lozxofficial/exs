// The Java heap: objects in arenas of 16-byte granules, allocated by bumping
// a pointer through free chunks, reclaimed by mark and sweep.
//
// Roots are found conservatively: every word on the Java stack and the C
// stack that points into a live object keeps it alive, so natives can hold
// objects in C variables without registering them. A bitmap per arena says
// where objects start. Arenas are always walkable: each block is an object
// (its first word is its class) or a free chunk (its first word is its size
// with the low bit set).
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"

#define GRANULE 16

typedef struct {
    uint8_t *base, *end;
    uint64_t *starts; // one bit per granule: an object starts here
    void *mem;        // from malloc
} Arena;

typedef struct Free {
    uintptr_t size; // with bit 0 set
    struct Free *next;
} Free;

static Arena *arenas;
static int narenas;
static size_t total, max_size, live_after_gc;
static Free *free_list;
static uint8_t *cur, *cur_end; // the chunk being allocated from
static void *stack_base;
static Object ***roots;
static int nroots;
static int gc_count;

void heap_set_stack_base(void *base) {
    stack_base = base;
}

void gc_add_root(Object **root) {
    roots = xrealloc(roots, (nroots + 1) * sizeof(Object **));
    roots[nroots++] = root;
}

static size_t round_up(size_t n) {
    return (n + GRANULE - 1) & ~(size_t)(GRANULE - 1);
}

static size_t object_size(Object *o) {
    Class *c = o->cls;
    if (c->is_array) return round_up(sizeof(Array) + (size_t)ALEN(o) * c->elem_size);
    return round_up(sizeof(Object) + (size_t)c->instance_slots * sizeof(Slot));
}

static size_t block_size(uint8_t *p) {
    uintptr_t w = *(uintptr_t *)p;
    return (w & 1) ? (w & ~(uintptr_t)1) : object_size((Object *)p);
}

static void make_free(uint8_t *p, size_t size) {
    Free *f = (Free *)p;
    f->size = size | 1;
    f->next = 0;
}

// over: past -Xmx in total, for an object the arenas are too fragmented for
static bool add_arena(size_t size, bool over) {
    size = round_up(size);
    if (total + size > max_size && !over) return false;
    uint8_t *mem = malloc(size + GRANULE);
    if (!mem) return false;
    uint8_t *base = (uint8_t *)round_up((uintptr_t)mem);
    size_t granules = size / GRANULE;
    uint64_t *starts = calloc((granules + 63) / 64, 8);
    if (!starts) {
        free(mem);
        return false;
    }
    arenas = xrealloc(arenas, (narenas + 1) * sizeof(Arena));
    arenas[narenas++] = (Arena){base, base + size, starts, mem};
    total += size;
    Free *f = (Free *)base;
    make_free(base, size);
    f->next = free_list;
    free_list = f;
    return true;
}

void heap_init(size_t initial, size_t max) {
    max_size = max < initial ? initial : max;
    if (!add_arena(initial, false)) fatal("cannot reserve a heap of %zu MiB", initial >> 20);
}

size_t heap_total(void) {
    return total;
}
size_t heap_max(void) {
    return max_size;
}
size_t heap_free(void) {
    size_t n = cur_end - cur;
    for (Free *f = free_list; f; f = f->next) n += f->size & ~(uintptr_t)1;
    return n;
}

static Arena *arena_of(const void *p) {
    for (int i = 0; i < narenas; i++)
        if ((const uint8_t *)p >= arenas[i].base && (const uint8_t *)p < arenas[i].end) return &arenas[i];
    return 0;
}

static bool start_bit(Arena *a, size_t g) {
    return a->starts[g / 64] >> (g % 64) & 1;
}
static void set_start(Arena *a, size_t g, bool on) {
    if (on) a->starts[g / 64] |= 1ull << (g % 64);
    else a->starts[g / 64] &= ~(1ull << (g % 64));
}

bool is_object(const void *p) {
    if (!p || ((uintptr_t)p & (GRANULE - 1))) return false;
    Arena *a = arena_of(p);
    return a && start_bit(a, ((const uint8_t *)p - a->base) / GRANULE);
}

// The object containing p (a pointer into its middle counts), or 0.
static Object *object_at(const void *p) {
    Arena *a = arena_of(p);
    if (!a) return 0;
    size_t g = ((const uint8_t *)p - a->base) / GRANULE;
    for (;;) {
        uint64_t w = a->starts[g / 64] & (~0ull >> (63 - g % 64));
        if (w) {
            g = g / 64 * 64 + (63 - __builtin_clzll(w));
            break;
        }
        if (g < 64) return 0;
        g = g / 64 * 64 - 1;
    }
    Object *o = (Object *)(a->base + g * GRANULE);
    return (const uint8_t *)p < (const uint8_t *)o + object_size(o) ? o : 0;
}

// --- allocation ---

static void retire_chunk(void) {
    if (cur < cur_end) {
        make_free(cur, cur_end - cur);
        Free *f = (Free *)cur;
        f->next = free_list;
        free_list = f;
    }
    cur = cur_end = 0;
}

static bool take_chunk(size_t size) {
    for (Free **pp = &free_list; *pp; pp = &(*pp)->next) {
        Free *f = *pp;
        size_t n = f->size & ~(uintptr_t)1;
        if (n >= size) {
            *pp = f->next;
            cur = (uint8_t *)f;
            cur_end = cur + n;
            return true;
        }
    }
    return false;
}

static void *allocate(size_t size) {
    size = round_up(size);
    if ((size_t)(cur_end - cur) < size) {
        retire_chunk();
        if (!take_chunk(size)) {
            gc();
            retire_chunk();
            if (!take_chunk(size)) {
                size_t grow = total < size ? size : total;
                if (total + grow > max_size) grow = max_size - total;
                if (grow < size || !add_arena(grow, false)) {
                    // the limit is on what is live: arenas emptied by later
                    // collections go back
                    if (!add_arena(size, live_after_gc + size <= max_size)) return 0;
                }
                if (!take_chunk(size)) return 0;
            }
        }
    }
    uint8_t *p = cur;
    cur += size;
    memset(p, 0, size);
    Arena *a = arena_of(p);
    set_start(a, (p - a->base) / GRANULE, true);
    return p;
}

// OutOfMemoryErrors made at start-up, for when there is no room to make one
static Object *oom_heap, *oom_limit;
static bool in_oom;

void heap_prepare_oom(void) {
    Slot a[1];
    a[0].l = new_string("Java heap space");
    oom_heap = new_instance("java/lang/OutOfMemoryError", "(Ljava/lang/String;)V", a);
    gc_add_root(&oom_heap);
    a[0].l = new_string("Requested array size exceeds VM limit");
    oom_limit = new_instance("java/lang/OutOfMemoryError", "(Ljava/lang/String;)V", a);
    gc_add_root(&oom_limit);
    vm.exc = 0;
}

// throws an OutOfMemoryError: a new one, with a stack trace, when there is
// room for it, or the one made at start-up
static void out_of_memory(bool limit) {
    const char *msg = limit ? "Requested array size exceeds VM limit" : "Java heap space";
    Object *e = 0;
    if (!in_oom) {
        in_oom = true;
        Slot a[1];
        a[0].l = new_string(msg);
        if (a[0].l) e = new_instance("java/lang/OutOfMemoryError", "(Ljava/lang/String;)V", a);
        in_oom = false;
    }
    if (!e) e = limit ? oom_limit : oom_heap;
    if (!e) fatal("out of memory (%s)", msg);
    vm.exc = e;
}

Object *alloc_object(Class *c) {
    Object *o = allocate(sizeof(Object) + (size_t)c->instance_slots * sizeof(Slot));
    if (!o) {
        out_of_memory(false);
        return 0;
    }
    o->cls = c;
    return o;
}

Object *alloc_array(Class *ac, int32_t length) {
    if (length < 0) {
        throw_fmt("java/lang/NegativeArraySizeException", "%d", length);
        return 0;
    }
    // HotSpot's limit: the largest array has a length of 2^31 - 3
    if (length > INT32_MAX - 2) {
        out_of_memory(true);
        return 0;
    }
    size_t size = sizeof(Array) + (size_t)length * ac->elem_size;
    Object *o = size > max_size ? 0 : allocate(size);
    if (!o) {
        out_of_memory(false);
        return 0;
    }
    o->cls = ac;
    ALEN(o) = length;
    return o;
}

Object *new_array(char type, int32_t length) {
    Class *e = type == 'L' ? vm.c_object : primitive_class(type);
    return alloc_array(array_class(e), length);
}

Object *new_object_array(Class *elem, int32_t length) {
    return alloc_array(array_class(elem), length);
}

uint32_t identity_hash(Object *o) {
    static uint32_t seed = 0x2545F491;
    if (!o->hash) {
        do {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
        } while (!(seed & 0x7FFFFFFF));
        o->hash = seed & 0x7FFFFFFF;
    }
    return o->hash;
}

Object *clone_object(Object *o) {
    size_t size = object_size(o);
    Object *c = allocate(size);
    if (!c) {
        out_of_memory(false);
        return 0;
    }
    memcpy(c, o, size);
    c->hash = 0;
    c->flags = 0;
    return c;
}

// --- collection ---

#define MARKED 1u

static Object **mark_stack;
static size_t mark_len, mark_cap;

static void mark(Object *o) {
    if (!o || (o->flags & MARKED)) return;
    o->flags |= MARKED;
    if (mark_len == mark_cap) {
        mark_cap = mark_cap ? mark_cap * 2 : 4096;
        mark_stack = realloc(mark_stack, mark_cap * sizeof(Object *));
        if (!mark_stack) fatal("out of memory while collecting garbage");
    }
    mark_stack[mark_len++] = o;
}

static void mark_maybe(const void *p) {
    if (is_object(p)) mark((Object *)p);
}

static void scan_words(void *from, void *to, bool interior) {
    uintptr_t lo = (uintptr_t)from & ~(uintptr_t)7, hi = (uintptr_t)to;
    for (uintptr_t a = lo; a + 8 <= hi; a += 8) {
        void *p = *(void **)a;
        if (interior) {
            Object *o = object_at(p);
            if (o) mark(o);
        } else {
            mark_maybe(p);
        }
    }
}

static void drain(void) {
    while (mark_len) {
        Object *o = mark_stack[--mark_len];
        Class *c = o->cls;
        if (c->is_array) {
            if (c->elem_type == 'L') {
                Object **e = ADATA(o, Object *);
                for (int32_t i = 0; i < ALEN(o); i++)
                    if (e[i]) mark(e[i]);
            }
        } else {
            Slot *f = FIELDS(o);
            for (int i = 0; i < c->instance_slots; i++) mark_maybe(f[i].l);
        }
    }
}

static void __attribute__((noinline)) scan_c_stack(void) {
    jmp_buf regs; // the callee-saved registers, spilled here
    setjmp(regs);
    volatile char here;
    void *lo = (void *)&here, *hi = stack_base;
    if (lo > hi) {
        void *t = lo;
        lo = hi;
        hi = t;
    }
    scan_words(lo, hi, true);
    scan_words(&regs, (char *)&regs + sizeof regs, true);
}

static void mark_class(Class *c) {
    mark(c->mirror);
    for (int i = 0; i < c->nstatics; i++) mark_maybe(c->statics[i].l);
    for (int i = 1; i < c->cp_count; i++)
        if (c->cp[i].tag == CONST_String && c->cp[i].resolved) mark(c->cp[i].v.str);
}

void intern_mark_roots(void (*m)(Object *));

void gc(void) {
    if (!stack_base) return;
    gc_count++;
    retire_chunk();
    scan_c_stack();
    scan_words(vm.stack, vm.top, false);
    for (Class *c = vm.classes; c; c = c->next) mark_class(c);
    for (int i = 0; i < nroots; i++) mark(*roots[i]);
    mark(vm.exc);
    intern_mark_roots(mark);
    indy_mark_roots(mark);
    drain();
    // sweep: unmarked objects and free chunks merge into free runs
    free_list = 0;
    size_t live = 0;
    for (int i = 0; i < narenas; i++) {
        Arena *a = &arenas[i];
        uint8_t *p = a->base, *run = 0;
        while (p < a->end) {
            size_t n = block_size(p);
            bool is_obj = !(*(uintptr_t *)p & 1);
            if (is_obj && (((Object *)p)->flags & MARKED)) {
                ((Object *)p)->flags &= ~MARKED;
                live += n;
                if (run) {
                    make_free(run, p - run);
                    ((Free *)run)->next = free_list;
                    free_list = (Free *)run;
                    run = 0;
                }
            } else {
                if (is_obj) set_start(a, (p - a->base) / GRANULE, false);
                if (!run) run = p;
            }
            p += n;
        }
        if (run == a->base && i > 0) {
            // an empty arena goes back to malloc, so that the heap can be
            // remade in bigger arenas for bigger objects
            total -= a->end - a->base;
            free(a->mem);
            free(a->starts);
            arenas[i--] = arenas[--narenas];
            continue;
        }
        if (run) {
            make_free(run, p - run);
            ((Free *)run)->next = free_list;
            free_list = (Free *)run;
        }
    }
    live_after_gc = live;
    if (vm.verbose) fprintf(stderr, "[gc %d: %zu KiB live of %zu KiB]\n", gc_count, live >> 10, total >> 10);
    // keep at least a quarter of the heap free, so collections stay rare
    if (total - live < total / 4 && total < max_size) {
        size_t grow = total;
        if (total + grow > max_size) grow = max_size - total;
        if (grow >= 64 * 1024) add_arena(grow, false);
    }
}
