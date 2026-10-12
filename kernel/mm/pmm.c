// Physical page allocator: one bit per 4 KiB page, 1 = in use.
//
// The bitmap itself lives in the first usable region big enough to hold it.
// Single pages come from a next-fit scan; contiguous runs (for DMA buffers and
// large heap blocks) from a first-fit scan.
#include "kernel.h"
#include "mm/mm.h"
#include "lib/spinlock.h"

#define MAX_REGIONS 512

static uint64_t *bitmap;
static uint64_t npages;      // pages covered by the bitmap
static uint64_t free_count, total_count;
static uint64_t next_hint;
static struct spinlock lock = SPINLOCK_INIT;

static struct mem_region regions[MAX_REGIONS];
static uint64_t region_count;

static inline bool test(uint64_t pg) { return bitmap[pg / 64] & (1ULL << (pg % 64)); }
static inline void set(uint64_t pg) { bitmap[pg / 64] |= 1ULL << (pg % 64); }
static inline void clear(uint64_t pg) { bitmap[pg / 64] &= ~(1ULL << (pg % 64)); }

static void free_range(uint64_t base, uint64_t len) {
    for (uint64_t pg = PAGE_UP(base) / PAGE_SIZE; pg < (base + len) / PAGE_SIZE && pg < npages; pg++) {
        if (test(pg)) {
            clear(pg);
            free_count++;
        }
    }
}

static void reserve_range(uint64_t base, uint64_t len) {
    for (uint64_t pg = base / PAGE_SIZE; pg < PAGE_UP(base + len) / PAGE_SIZE && pg < npages; pg++) {
        if (!test(pg)) {
            set(pg);
            free_count--;
        }
    }
}

void pmm_init(struct boot_info *bi) {
    region_count = bi->mmap_count < MAX_REGIONS ? bi->mmap_count : MAX_REGIONS;
    memcpy(regions, bi->mmap, region_count * sizeof(struct mem_region));

    uint64_t top = 0;
    for (uint64_t i = 0; i < region_count; i++) {
        uint32_t t = regions[i].type;
        if (t == MEM_USABLE || t == MEM_BOOTLOADER_RECLAIMABLE || t == MEM_KERNEL) {
            uint64_t end = regions[i].base + regions[i].length;
            if (end > top) top = end;
        }
    }
    npages = top / PAGE_SIZE;
    uint64_t bytes = PAGE_UP((npages + 63) / 64 * 8);

    for (uint64_t i = 0; i < region_count && !bitmap; i++) {
        struct mem_region *r = &regions[i];
        if (r->type == MEM_USABLE && r->base >= 0x100000 && r->length >= bytes) {
            bitmap = P2V(r->base);
        }
    }
    if (!bitmap) panic("pmm: no room for a %lu byte page bitmap", bytes);

    memset(bitmap, 0xFF, bytes); // everything in use until proven free
    free_count = 0;
    for (uint64_t i = 0; i < region_count; i++)
        if (regions[i].type == MEM_USABLE) free_range(regions[i].base, regions[i].length);
    reserve_range(0, 0x100000);           // keep the first MiB (real mode leftovers, SMP trampoline later)
    reserve_range(V2P(bitmap), bytes);    // the bitmap itself
    total_count = free_count;
    next_hint = 0x100000 / PAGE_SIZE;
}

// Called once the kernel no longer needs anything the loader allocated
// (boot_info, its memory map and the loader's page tables).
void pmm_reclaim_bootloader(void) {
    uint64_t f = spin_lock(&lock);
    uint64_t before = free_count;
    for (uint64_t i = 0; i < region_count; i++)
        if (regions[i].type == MEM_BOOTLOADER_RECLAIMABLE) free_range(regions[i].base, regions[i].length);
    total_count += free_count - before;
    spin_unlock(&lock, f);
}

uint64_t pmm_alloc(void) {
    uint64_t f = spin_lock(&lock);
    for (uint64_t n = 0; n < npages; n++) {
        uint64_t pg = next_hint + n;
        if (pg >= npages) pg -= npages;
        if (bitmap[pg / 64] == ~0ULL) { // skip full words quickly
            n += 63 - pg % 64;
            continue;
        }
        if (!test(pg)) {
            set(pg);
            free_count--;
            next_hint = pg + 1;
            spin_unlock(&lock, f);
            memset(P2V(pg * PAGE_SIZE), 0, PAGE_SIZE);
            return pg * PAGE_SIZE;
        }
    }
    spin_unlock(&lock, f);
    return 0;
}

uint64_t pmm_alloc_contig(uint64_t pages) {
    if (pages == 1) return pmm_alloc();
    uint64_t f = spin_lock(&lock);
    uint64_t run = 0;
    for (uint64_t pg = 0x100000 / PAGE_SIZE; pg < npages; pg++) {
        if (test(pg)) {
            run = 0;
            continue;
        }
        if (++run == pages) {
            uint64_t start = pg + 1 - pages;
            for (uint64_t p = start; p <= pg; p++) set(p);
            free_count -= pages;
            spin_unlock(&lock, f);
            memset(P2V(start * PAGE_SIZE), 0, pages * PAGE_SIZE);
            return start * PAGE_SIZE;
        }
    }
    spin_unlock(&lock, f);
    return 0;
}

void pmm_free_contig(uint64_t phys, uint64_t pages) {
    uint64_t f = spin_lock(&lock);
    for (uint64_t pg = phys / PAGE_SIZE; pg < phys / PAGE_SIZE + pages; pg++) {
        if (pg >= npages || !test(pg)) panic("pmm: double free of page %p", (void *)(pg * PAGE_SIZE));
        clear(pg);
        free_count++;
    }
    spin_unlock(&lock, f);
}

void pmm_free(uint64_t phys) { pmm_free_contig(phys, 1); }

uint64_t pmm_free_pages(void) { return free_count; }
uint64_t pmm_total_pages(void) { return total_count; }
