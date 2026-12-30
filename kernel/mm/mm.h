// Memory management: physical pages (pmm.c), page tables (vmm.c) and the
// kernel heap (heap.c).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <bootinfo.h>

#define PAGE_SIZE 4096ULL
#define PAGE_MASK (~(PAGE_SIZE - 1))
#define PAGE_UP(x) (((x) + PAGE_SIZE - 1) & PAGE_MASK)
#define PAGE_DOWN(x) ((x) & PAGE_MASK)

// Physical <-> virtual through the higher-half direct map.
#define P2V(p) ((void *)((uint64_t)(p) + HHDM_BASE))
#define V2P(v) ((uint64_t)(v) - HHDM_BASE)

// --- physical memory ---------------------------------------------------------

void pmm_init(struct boot_info *bi);
void pmm_reclaim_bootloader(void);
uint64_t pmm_alloc(void);        // one zeroed page, 0 when out of memory
uint64_t pmm_alloc_contig(uint64_t pages); // zeroed, physically contiguous
void pmm_free(uint64_t phys);
void pmm_free_contig(uint64_t phys, uint64_t pages);
uint64_t pmm_free_pages(void);
uint64_t pmm_total_pages(void);

// --- virtual memory ------------------------------------------------------------

#define PTE_P   (1ULL << 0)
#define PTE_W   (1ULL << 1)
#define PTE_U   (1ULL << 2)
#define PTE_PWT (1ULL << 3)
#define PTE_PCD (1ULL << 4)
#define PTE_PS  (1ULL << 7)
#define PTE_PAT (1ULL << 7) // in 4 KiB entries
#define PTE_G   (1ULL << 8)
#define PTE_COW (1ULL << 9) // available bit: copy-on-write (reserved for later)
#define PTE_SHARED (1ULL << 10) // available bit: page owned by a vnode, not the address space
#define PTE_NX  (1ULL << 63)
#define PTE_ADDR 0x000FFFFFFFFFF000ULL

// Caching for vmm_map_mmio.
enum cache_mode { CACHE_UC, CACHE_WC };

void vmm_init(struct boot_info *bi);
uint64_t vmm_kernel_pml4(void);

// Address spaces are identified by the physical address of their PML4.
// The upper half (kernel) is shared by all of them.
uint64_t vmm_new_space(void);
void vmm_free_space(uint64_t pml4); // frees user pages and page tables
uint64_t vmm_user_pages(uint64_t pml4); // private user pages mapped (for the system monitor)
uint64_t vmm_clone_space(uint64_t pml4); // deep copy of user half (for fork)
void vmm_switch(uint64_t pml4);

// Map one 4 KiB page. Returns false when out of memory for page tables.
bool vmm_map(uint64_t pml4, uint64_t virt, uint64_t phys, uint64_t flags);
// Unmap one page; returns the physical address it pointed to, or 0.
uint64_t vmm_unmap(uint64_t pml4, uint64_t virt);
// Physical address for virt, or 0 if not mapped. *flags gets the PTE flags.
uint64_t vmm_translate(uint64_t pml4, uint64_t virt, uint64_t *flags);

// Map device memory into the kernel's MMIO window; returns its virtual address.
void *vmm_map_mmio(uint64_t phys, uint64_t size, enum cache_mode mode);

// After writing code into memory through the direct map: makes the CPU's
// instruction fetches see it (ARM; a PC keeps its caches coherent).
#if defined(__aarch64__)
void vmm_sync_code(const void *kva, uint64_t len);
#else
static inline void vmm_sync_code(const void *kva, uint64_t len) { (void)kva, (void)len; }
#endif

// --- kernel heap -----------------------------------------------------------------

void *kmalloc(size_t size);
void *kzalloc(size_t size);
void kfree(void *p);
char *kstrdup(const char *s);
