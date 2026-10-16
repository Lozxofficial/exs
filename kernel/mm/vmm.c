// Page tables.
//
// Kernel virtual layout (shared by every address space):
//   0xFFFF800000000000  direct map of all physical memory (HHDM), write-back
//   0xFFFFFF0000000000  MMIO window: device memory, uncached or write-combining
//   0xFFFFFFFF80000000  kernel image, mapped per section (text RX, rodata R, data RW+NX)
// User space gets the lower half, 0 .. 0x00007FFFFFFFFFFF.
#include "kernel.h"
#include "arch.h"
#include "mm/mm.h"
#include "lib/spinlock.h"

#define MMIO_BASE 0xFFFFFF0000000000ULL
#define MMIO_SIZE (512ULL << 30)

#define MSR_EFER 0xC0000080
#define MSR_PAT 0x277
#define EFER_NXE (1ULL << 11)

extern char __text_start[], __text_end[], __rodata_start[], __rodata_end[], __data_start[],
    __kernel_end[];

static uint64_t kernel_pml4;
static uint64_t kernel_phys;
static uint64_t nx_bit; // PTE_NX when the CPU supports it, else 0
static uint64_t mmio_next = MMIO_BASE;
static struct spinlock lock = SPINLOCK_INIT;

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

static inline uint64_t *table(uint64_t phys) { return (uint64_t *)P2V(phys & PTE_ADDR); }

static inline void invlpg(uint64_t va) { __asm__ volatile("invlpg (%0)" ::"r"(va) : "memory"); }

static inline uint64_t read_cr3(void) {
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}

// Returns the next-level table for entry idx, allocating it if `create`.
static uint64_t *next_level(uint64_t *t, int idx, bool create, bool user) {
    if (!(t[idx] & PTE_P)) {
        if (!create) return 0;
        uint64_t p = pmm_alloc();
        if (!p) return 0;
        t[idx] = p | PTE_P | PTE_W | (user ? PTE_U : 0);
    } else if (user && !(t[idx] & PTE_U)) {
        t[idx] |= PTE_U;
    }
    return table(t[idx]);
}

static uint64_t *walk(uint64_t pml4, uint64_t va, bool create) {
    bool user = va < 0x0000800000000000ULL;
    uint64_t *t = table(pml4);
    for (int shift = 39; shift > 12; shift -= 9) {
        t = next_level(t, (va >> shift) & 511, create, user);
        if (!t) return 0;
    }
    return &t[(va >> 12) & 511];
}

bool vmm_map(uint64_t pml4, uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t f = spin_lock(&lock);
    uint64_t *pte = walk(pml4, virt, true);
    if (pte) {
        bool had = *pte & PTE_P;
        *pte = (phys & PTE_ADDR) | (flags & ~PTE_ADDR & (nx_bit | 0xFFF)) | PTE_P;
        if (had && (read_cr3() & PTE_ADDR) == pml4) invlpg(virt);
    }
    spin_unlock(&lock, f);
    return pte != 0;
}

uint64_t vmm_unmap(uint64_t pml4, uint64_t virt) {
    uint64_t f = spin_lock(&lock);
    uint64_t *pte = walk(pml4, virt, false);
    uint64_t phys = 0;
    if (pte && (*pte & PTE_P)) {
        phys = *pte & PTE_ADDR;
        *pte = 0;
        if ((read_cr3() & PTE_ADDR) == pml4) invlpg(virt);
    }
    spin_unlock(&lock, f);
    return phys;
}

uint64_t vmm_translate(uint64_t pml4, uint64_t virt, uint64_t *flags) {
    uint64_t f = spin_lock(&lock);
    uint64_t *pte = walk(pml4, virt, false);
    uint64_t phys = 0;
    if (pte && (*pte & PTE_P)) {
        phys = (*pte & PTE_ADDR) | (virt & 0xFFF);
        if (flags) *flags = *pte & ~PTE_ADDR;
    }
    spin_unlock(&lock, f);
    return phys;
}

void *vmm_map_mmio(uint64_t phys, uint64_t size, enum cache_mode mode) {
    uint64_t off = phys & 0xFFF;
    uint64_t pages = PAGE_UP(size + off) / PAGE_SIZE;
    uint64_t f = spin_lock(&lock);
    uint64_t va = mmio_next;
    mmio_next += (pages + 1) * PAGE_SIZE; // one unmapped guard page between mappings
    spin_unlock(&lock, f);
    if (mmio_next > MMIO_BASE + MMIO_SIZE) panic("vmm: MMIO window exhausted");

    // PAT index 3 = uncached; index 4 = write-combining (programmed in vmm_init).
    uint64_t cache = mode == CACHE_WC ? PTE_PAT : (PTE_PCD | PTE_PWT);
    for (uint64_t i = 0; i < pages; i++)
        if (!vmm_map(kernel_pml4, va + i * PAGE_SIZE, PAGE_DOWN(phys) + i * PAGE_SIZE,
                     PTE_W | PTE_G | nx_bit | cache))
            panic("vmm: out of memory mapping MMIO");
    return (void *)(va + off);
}

uint64_t vmm_kernel_pml4(void) { return kernel_pml4; }

void vmm_switch(uint64_t pml4) {
    if ((read_cr3() & PTE_ADDR) != pml4) __asm__ volatile("mov %0, %%cr3" ::"r"(pml4) : "memory");
}

uint64_t vmm_new_space(void) {
    uint64_t pml4 = pmm_alloc();
    if (!pml4) return 0;
    memcpy(table(pml4) + 256, table(kernel_pml4) + 256, 256 * sizeof(uint64_t));
    return pml4;
}

static void free_level(uint64_t phys, int level) {
    uint64_t *t = table(phys);
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & PTE_P)) continue;
        if (level > 1) free_level(t[i], level - 1);
        else if (!(t[i] & PTE_SHARED)) pmm_free(t[i] & PTE_ADDR); // a private user data page
    }
    pmm_free(phys);
}

static uint64_t count_level(uint64_t phys, int level) {
    uint64_t *t = table(phys), n = 0;
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & PTE_P)) continue;
        if (level > 1) n += count_level(t[i], level - 1);
        else if (!(t[i] & PTE_SHARED)) n++;
    }
    return n;
}

uint64_t vmm_user_pages(uint64_t pml4) {
    uint64_t *t = table(pml4), n = 0;
    for (int i = 0; i < 256; i++)
        if (t[i] & PTE_P) n += count_level(t[i], 3);
    return n;
}

void vmm_free_space(uint64_t pml4) {
    uint64_t *t = table(pml4);
    for (int i = 0; i < 256; i++)
        if (t[i] & PTE_P) free_level(t[i], 3);
    pmm_free(pml4);
}

// Deep-copies one level of the user half. Returns false when out of memory
// (the partial copy is still a valid tree, freed by the caller).
static bool clone_level(uint64_t *src, uint64_t *dst, int level) {
    for (int i = 0; i < 512; i++) {
        if (!(src[i] & PTE_P)) continue;
        if (level == 1 && (src[i] & PTE_SHARED)) { // shared mappings stay shared
            dst[i] = src[i];
            continue;
        }
        uint64_t p = pmm_alloc();
        if (!p) return false;
        dst[i] = p | (src[i] & ~PTE_ADDR);
        if (level > 1) {
            if (!clone_level(table(src[i]), table(p), level - 1)) return false;
        } else {
            memcpy(P2V(p), table(src[i]), PAGE_SIZE);
        }
    }
    return true;
}

uint64_t vmm_clone_space(uint64_t pml4) {
    uint64_t copy = vmm_new_space();
    if (!copy) return 0;
    uint64_t f = spin_lock(&lock);
    uint64_t *src = table(pml4), *dst = table(copy);
    bool ok = true;
    for (int i = 0; i < 256 && ok; i++) {
        if (!(src[i] & PTE_P)) continue;
        uint64_t p = pmm_alloc();
        if (!p) {
            ok = false;
            break;
        }
        dst[i] = p | (src[i] & ~PTE_ADDR);
        ok = clone_level(table(src[i]), table(p), 3);
    }
    spin_unlock(&lock, f);
    if (!ok) {
        vmm_free_space(copy);
        return 0;
    }
    return copy;
}

// --- boot-time setup ---------------------------------------------------------------

static uint64_t early_table(void) {
    uint64_t p = pmm_alloc();
    if (!p) panic("vmm: out of memory building kernel page tables");
    return p;
}

static void map_kernel_range(char *start, char *end, uint64_t flags) {
    for (uint64_t va = PAGE_DOWN((uint64_t)start); va < PAGE_UP((uint64_t)end); va += PAGE_SIZE)
        if (!vmm_map(kernel_pml4, va, kernel_phys + (va - KERNEL_VBASE), flags | PTE_G))
            panic("vmm: out of memory mapping the kernel");
}

void vmm_init(struct boot_info *bi) {
    uint32_t a, b, c, d;
    cpuid(0x80000001, &a, &b, &c, &d);
    bool has_nx = d & (1u << 20), has_1g = d & (1u << 26);

    if (has_nx) {
        uint32_t lo, hi;
        __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(MSR_EFER));
        uint64_t efer = ((uint64_t)hi << 32 | lo) | EFER_NXE;
        __asm__ volatile("wrmsr" ::"a"((uint32_t)efer), "d"((uint32_t)(efer >> 32)), "c"(MSR_EFER));
        nx_bit = PTE_NX;
    }
    // PAT: keep the power-on defaults but make entry 4 write-combining.
    uint64_t pat = 0x0007040100070406ULL;
    __asm__ volatile("wrmsr" ::"a"((uint32_t)pat), "d"((uint32_t)(pat >> 32)), "c"(MSR_PAT));

    kernel_phys = bi->kernel_phys;
    kernel_pml4 = early_table();
    uint64_t *pml4 = table(kernel_pml4);
    // Pre-create every kernel-half PDPT so address spaces can share them by
    // copying the top 256 PML4 entries once.
    for (int i = 256; i < 512; i++) pml4[i] = early_table() | PTE_P | PTE_W;

    // Direct map with the largest pages the CPU supports.
    uint64_t top = bi->phys_top;
    for (uint64_t pa = 0; pa < top;) {
        uint64_t va = HHDM_BASE + pa;
        uint64_t *pdpt = table(pml4[(va >> 39) & 511]);
        if (has_1g) {
            pdpt[(va >> 30) & 511] = pa | PTE_P | PTE_W | PTE_PS | PTE_G | nx_bit;
            pa += 1ULL << 30;
        } else {
            uint64_t *pd = next_level(pdpt, (va >> 30) & 511, true, false);
            if (!pd) panic("vmm: out of memory");
            pd[(va >> 21) & 511] = pa | PTE_P | PTE_W | PTE_PS | PTE_G | nx_bit;
            pa += 2ULL << 20;
        }
    }

    map_kernel_range(__text_start, __text_end, 0);
    map_kernel_range(__rodata_start, __rodata_end, nx_bit);
    map_kernel_range(__data_start, __kernel_end, PTE_W | nx_bit);

    // CR0.WP: honour read-only pages in ring 0 too. CR4.PGE: global pages.
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0" ::"r"(cr0 | (1ULL << 16)));
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    __asm__ volatile("mov %0, %%cr4" ::"r"(cr4 | (1ULL << 7)));

    __asm__ volatile("mov %0, %%cr3" ::"r"(kernel_pml4) : "memory");
}
