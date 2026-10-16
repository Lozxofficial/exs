// The heap: boundary-tag blocks on memory from brk, with neighbouring free
// blocks merged; large allocations get their own pages from mmap.
//
// Every block starts with a 16-byte header: the size of the block before it
// and its own size (header included, a multiple of 16) with flag bits.
// Free blocks also hold the free list links in their payload.
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define INUSE 1UL
#define MMAPPED 2UL
#define FLAGS 15UL
#define HDR 16UL
#define MIN_BLOCK 32UL
#define MMAP_THRESHOLD (256UL * 1024)
#define GROW_MIN (128UL * 1024)

struct block {
    size_t prev_size;
    size_t size;
    struct block *next, *prev; // free list, only while free
};

static struct block free_head = {0, 0, &free_head, &free_head};
static struct block *top; // zero-size in-use sentinel at the end of the heap

static size_t bsize(struct block *b) { return b->size & ~FLAGS; }
static struct block *after(struct block *b) { return (struct block *)((char *)b + bsize(b)); }
static struct block *before(struct block *b) { return (struct block *)((char *)b - b->prev_size); }

static void unlink_free(struct block *b) {
    b->prev->next = b->next;
    b->next->prev = b->prev;
}

static void push_free(struct block *b) {
    b->next = free_head.next;
    b->prev = &free_head;
    free_head.next->prev = b;
    free_head.next = b;
}

static void set_size(struct block *b, size_t size, size_t flags) {
    b->size = size | flags;
    after(b)->prev_size = size;
}

// Marks b free, merges it with free neighbours and puts it on the list.
static void release(struct block *b) {
    size_t size = bsize(b);
    struct block *n = after(b);
    if (!(n->size & INUSE)) {
        unlink_free(n);
        size += bsize(n);
    }
    if (b->prev_size && !(before(b)->size & INUSE)) {
        struct block *p = before(b);
        unlink_free(p);
        size += bsize(p);
        b = p;
    }
    set_size(b, size, 0);
    push_free(b);
}

static int grow(size_t need) {
    size_t amount = need + HDR < GROW_MIN ? GROW_MIN : (need + HDR + 4095) & ~4095UL;
    if (!top) { // first use: align the break and place a sentinel
        uintptr_t cur = (uintptr_t)sbrk(0);
        size_t pad = (16 - cur % 16) % 16;
        if (sbrk(pad + HDR) == (void *)-1) return -1;
        top = (struct block *)(cur + pad);
        top->prev_size = 0;
        top->size = INUSE;
    }
    char *mem = sbrk(amount);
    if (mem == (void *)-1) return -1;
    if (mem != (char *)top + HDR) return -1; // someone else moved the break
    struct block *b = top; // the old sentinel becomes the new free block
    size_t prev = top->prev_size;
    top = (struct block *)(mem + amount - HDR);
    top->size = INUSE;
    b->prev_size = prev;
    b->size = INUSE; // so release() sees a block to free
    set_size(b, amount, INUSE);
    release(b);
    return 0;
}

static size_t request_size(size_t n) {
    if (n > SIZE_MAX / 2) return 0;
    size_t s = (n + HDR + 15) & ~15UL;
    return s < MIN_BLOCK ? MIN_BLOCK : s;
}

static void *m_malloc(size_t n) {
    size_t need = request_size(n);
    if (!need) {
        errno = ENOMEM;
        return 0;
    }
    if (need >= MMAP_THRESHOLD) {
        size_t len = (need + 4095) & ~4095UL;
        struct block *b = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (b == MAP_FAILED) {
            errno = ENOMEM;
            return 0;
        }
        b->prev_size = 0;
        b->size = len | INUSE | MMAPPED;
        return (char *)b + HDR;
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        for (struct block *b = free_head.next; b != &free_head; b = b->next) {
            size_t have = bsize(b);
            if (have < need) continue;
            unlink_free(b);
            if (have - need >= MIN_BLOCK) {
                set_size(b, need, INUSE);
                struct block *rest = after(b);
                rest->prev_size = need;
                set_size(rest, have - need, 0);
                push_free(rest);
            } else {
                set_size(b, have, INUSE);
            }
            return (char *)b + HDR;
        }
        if (grow(need) < 0) break;
    }
    errno = ENOMEM;
    return 0;
}

static void m_free(void *p) {
    if (!p) return;
    struct block *b = (struct block *)((char *)p - HDR);
    if (b->size & MMAPPED) {
        munmap(b, bsize(b));
        return;
    }
    release(b);
}

void *calloc(size_t n, size_t size) {
    if (size && n > SIZE_MAX / size) {
        errno = ENOMEM;
        return 0;
    }
    void *p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}

static void *m_realloc(void *p, size_t n) {
    if (!p) return m_malloc(n);
    if (!n) {
        m_free(p);
        return 0;
    }
    struct block *b = (struct block *)((char *)p - HDR);
    size_t have = bsize(b) - HDR;
    if (have >= n && !(b->size & MMAPPED)) {
        size_t need = request_size(n);
        if (bsize(b) - need >= MIN_BLOCK) { // give the tail back
            size_t old = bsize(b);
            set_size(b, need, INUSE);
            struct block *rest = after(b);
            rest->prev_size = need;
            rest->size = INUSE;
            set_size(rest, old - need, INUSE);
            release(rest);
        }
        return p;
    }
    if (!(b->size & MMAPPED)) { // try to grow into a free neighbour
        struct block *nb = after(b);
        size_t need = request_size(n);
        if (need && !(nb->size & INUSE) && bsize(b) + bsize(nb) >= need) {
            unlink_free(nb);
            size_t total = bsize(b) + bsize(nb);
            if (total - need >= MIN_BLOCK) {
                set_size(b, need, INUSE);
                struct block *rest = after(b);
                rest->prev_size = need;
                set_size(rest, total - need, 0);
                push_free(rest);
            } else {
                set_size(b, total, INUSE);
            }
            return p;
        }
    }
    void *q = m_malloc(n);
    if (!q) return 0;
    memcpy(q, p, have < n ? have : n);
    m_free(p);
    return q;
}

void *reallocarray(void *p, size_t n, size_t size) {
    if (size && n > SIZE_MAX / size) {
        errno = ENOMEM;
        return 0;
    }
    return realloc(p, n * size);
}

// Over-allocates and returns an aligned pointer inside; the block before it
// is split off and freed so free() works on the result.
static void *m_aligned_alloc(size_t align, size_t n) {
    if (align <= 16) return m_malloc(n);
    if (align & (align - 1)) {
        errno = EINVAL;
        return 0;
    }
    char *raw = m_malloc(n + align + MIN_BLOCK);
    if (!raw) return 0;
    struct block *b = (struct block *)(raw - HDR);
    if (b->size & MMAPPED || (uintptr_t)raw % align == 0) {
        if ((uintptr_t)raw % align == 0) return raw;
        // mmapped: leak the head, which is at most one alignment unit
        char *aligned = (char *)(((uintptr_t)raw + MIN_BLOCK + align - 1) & ~(align - 1));
        struct block *nb = (struct block *)(aligned - HDR);
        nb->prev_size = 0;
        nb->size = (bsize(b) - (aligned - raw)) | INUSE | MMAPPED;
        return aligned;
    }
    char *aligned = (char *)(((uintptr_t)raw + MIN_BLOCK + align - 1) & ~(align - 1));
    size_t lead = aligned - raw, total = bsize(b);
    set_size(b, lead, INUSE);
    struct block *nb = after(b);
    nb->prev_size = lead;
    set_size(nb, total - lead, INUSE);
    release(b);
    return aligned;
}

int posix_memalign(void **out, size_t align, size_t n) {
    void *p = aligned_alloc(align, n);
    if (!p) return errno == EINVAL ? EINVAL : ENOMEM;
    *out = p;
    return 0;
}

// Threads share the heap: one lock around it.
#include "pthread_impl.h"
static volatile int heap_lock;

void *malloc(size_t n) {
    __lock(&heap_lock);
    void *p = m_malloc(n);
    __unlock(&heap_lock);
    return p;
}

void free(void *p) {
    if (!p) return;
    __lock(&heap_lock);
    m_free(p);
    __unlock(&heap_lock);
}

void *realloc(void *p, size_t n) {
    __lock(&heap_lock);
    void *q = m_realloc(p, n);
    __unlock(&heap_lock);
    return q;
}

void *aligned_alloc(size_t align, size_t n) {
    __lock(&heap_lock);
    void *p = m_aligned_alloc(align, n);
    __unlock(&heap_lock);
    return p;
}
