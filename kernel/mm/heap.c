// Kernel heap.
//
// Small blocks (up to 2 KiB) come from per-size free lists that are refilled a
// page at a time; larger blocks get their own physically contiguous pages.
// Every block has a 16-byte header recording its size class, so kfree needs no
// size and the returned memory stays 16-byte aligned.
#include "kernel.h"
#include "mm/mm.h"
#include "lib/spinlock.h"

#define HEAP_MAGIC 0x6B6D616C6C6F63ULL // "kmalloc"
#define MIN_SHIFT 5  // 32-byte blocks (16 header + 16 payload)
#define MAX_SHIFT 12 // 4 KiB blocks (2 KiB+ payload)
#define NCLASSES (MAX_SHIFT - MIN_SHIFT + 1)

struct header {
    uint64_t magic;
    uint32_t cls;   // size class, or NCLASSES for a large block
    uint32_t pages; // for large blocks
};

struct free_block {
    struct free_block *next;
};

static struct free_block *free_lists[NCLASSES];
static struct spinlock lock = SPINLOCK_INIT;

static int class_for(size_t total) {
    for (int c = 0; c < NCLASSES; c++)
        if (total <= (1UL << (MIN_SHIFT + c))) return c;
    return -1;
}

void *kmalloc(size_t size) {
    size_t total = size + sizeof(struct header);
    int cls = class_for(total);
    struct header *h;

    if (cls < 0) {
        uint64_t pages = PAGE_UP(total) / PAGE_SIZE;
        uint64_t phys = pmm_alloc_contig(pages);
        if (!phys) return 0;
        h = P2V(phys);
        h->cls = NCLASSES;
        h->pages = pages;
    } else {
        uint64_t f = spin_lock(&lock);
        if (!free_lists[cls]) {
            uint64_t phys = pmm_alloc();
            if (!phys) {
                spin_unlock(&lock, f);
                return 0;
            }
            size_t bs = 1UL << (MIN_SHIFT + cls);
            uint8_t *page = P2V(phys);
            for (size_t off = 0; off + bs <= PAGE_SIZE; off += bs) {
                struct free_block *b = (struct free_block *)(page + off);
                b->next = free_lists[cls];
                free_lists[cls] = b;
            }
        }
        h = (struct header *)free_lists[cls];
        free_lists[cls] = free_lists[cls]->next;
        spin_unlock(&lock, f);
        h->cls = cls;
        h->pages = 0;
    }
    h->magic = HEAP_MAGIC;
    return h + 1;
}

void *kzalloc(size_t size) {
    void *p = kmalloc(size);
    if (p) memset(p, 0, size);
    return p;
}

void kfree(void *p) {
    if (!p) return;
    struct header *h = (struct header *)p - 1;
    if (h->magic != HEAP_MAGIC) panic("kfree: bad pointer %p (corrupt heap or double free)", p);
    h->magic = 0;
    if (h->cls == NCLASSES) {
        pmm_free_contig(V2P(h), h->pages);
        return;
    }
    uint64_t f = spin_lock(&lock);
    struct free_block *b = (struct free_block *)h;
    b->next = free_lists[h->cls];
    free_lists[h->cls] = b;
    spin_unlock(&lock, f);
}

char *kstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = kmalloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
