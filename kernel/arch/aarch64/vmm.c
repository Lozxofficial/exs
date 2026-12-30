// Page tables on ARM (4 KiB granule, 48-bit addresses, four levels).
//
// The layout is the PC's (kernel/mm/vmm.c): the upper half, through TTBR1, is
// the kernel's and the same in every address space; each process has its own
// lower half, through TTBR0. An address space is named, as on the PC, by the
// physical address of its top table, which here holds only the user half.
//   0xFFFF800000000000  direct map of RAM (HHDM), write-back
//   0xFFFFFF0000000000  MMIO window: device memory (or non-cacheable, for WC)
//   0xFFFFFFFF80000000  kernel image, mapped per section
//
// The rest of the kernel speaks in the PC's PTE_* flags (mm/mm.h); they are
// turned into ARM descriptors here and back in vmm_translate.
#include "kernel.h"
#include "arch.h"
#include "mm/mm.h"
#include "lib/spinlock.h"

#define MMIO_BASE 0xFFFFFF0000000000ULL
#define MMIO_SIZE (512ULL << 30)
#define KERNEL_HALF 0xFFFF000000000000ULL

// descriptor bits
#define D_VALID (1ULL << 0)
#define D_TABLE (1ULL << 1) // in levels 0-2: a table (else a block); in level 3: a page
#define D_ATTR(i) ((uint64_t)(i) << 2)
#define D_ATTR_MASK (7ULL << 2)
#define D_AP_EL0 (1ULL << 6) // EL0 may access
#define D_AP_RO (1ULL << 7)  // read-only
#define D_SH_INNER (3ULL << 8)
#define D_AF (1ULL << 10)
#define D_NG (1ULL << 11) // not global: user pages
#define D_PXN (1ULL << 53)
#define D_UXN (1ULL << 54)
#define D_SW_SHARED (1ULL << 55) // software bits: PTE_SHARED and PTE_COW
#define D_SW_COW (1ULL << 56)
#define D_ADDR 0x0000FFFFFFFFF000ULL

// MAIR_EL1: the same indices UEFI's ArmPkg uses, so the loader's tables mean
// the same before and after the kernel takes over.
#define ATTR_DEVICE 0 // Device-nGnRnE
#define ATTR_NC 1     // Normal, non-cacheable (write-combining)
#define ATTR_WT 2     // Normal, write-through
#define ATTR_WB 3     // Normal, write-back
#define MAIR_VALUE 0xFFBB4400ULL

extern char __text_start[], __text_end[], __rodata_start[], __rodata_end[], __data_start[], __kernel_end[];

static uint64_t kernel_root; // TTBR1
static uint64_t kernel_phys;
static uint64_t current_user = ~0ULL; // what TTBR0 holds
static uint64_t empty_user;           // a user half with nothing in it (kernel threads, boot)
static uint64_t mmio_next = MMIO_BASE;
static struct spinlock lock = SPINLOCK_INIT;

static inline uint64_t *table(uint64_t desc) { return (uint64_t *)P2V(desc & D_ADDR); }

static inline void tlb_flush_va(uint64_t va) {
    __asm__ volatile("dsb ishst; tlbi vaae1is, %0; dsb ish; isb" ::"r"((va >> 12) & 0xFFFFFFFFFFFULL) : "memory");
}
static inline void tlb_flush_all(void) { __asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb" ::: "memory"); }

// PTE_* flags -> a level 3 descriptor's attributes
static uint64_t to_desc(uint64_t flags, bool user) {
    uint64_t d = D_VALID | D_TABLE | D_AF;
    if (flags & (PTE_PCD | PTE_PWT)) d |= D_ATTR(ATTR_DEVICE);
    else if (flags & PTE_PAT) d |= D_ATTR(ATTR_NC) | D_SH_INNER;
    else d |= D_ATTR(ATTR_WB) | D_SH_INNER;
    if (!(flags & PTE_W)) d |= D_AP_RO;
    if (user) {
        d |= D_NG | D_PXN; // the kernel never runs user code
        if (flags & PTE_U) d |= D_AP_EL0;
        if (flags & PTE_NX) d |= D_UXN;
    } else {
        d |= D_UXN;
        if (flags & PTE_NX) d |= D_PXN;
    }
    if (flags & PTE_SHARED) d |= D_SW_SHARED;
    if (flags & PTE_COW) d |= D_SW_COW;
    return d;
}

static uint64_t from_desc(uint64_t d, bool user) {
    uint64_t f = PTE_P;
    if (!(d & D_AP_RO)) f |= PTE_W;
    if (d & D_AP_EL0) f |= PTE_U;
    if (d & (user ? D_UXN : D_PXN)) f |= PTE_NX;
    uint64_t attr = (d & D_ATTR_MASK) >> 2;
    if (attr == ATTR_DEVICE) f |= PTE_PCD | PTE_PWT;
    else if (attr == ATTR_NC) f |= PTE_PAT;
    if (d & D_SW_SHARED) f |= PTE_SHARED;
    if (d & D_SW_COW) f |= PTE_COW;
    if (!(d & D_NG)) f |= PTE_G;
    return f;
}

static uint64_t *next_level(uint64_t *t, int idx, bool create) {
    if (!(t[idx] & D_VALID)) {
        if (!create) return 0;
        uint64_t p = pmm_alloc();
        if (!p) return 0;
        __asm__ volatile("dsb ishst" ::: "memory"); // the zeroed table is visible to the walker first
        t[idx] = p | D_VALID | D_TABLE;
    } else if (!(t[idx] & D_TABLE)) {
        return 0; // a block mapping (the direct map): not split
    }
    return table(t[idx]);
}

static uint64_t *walk(uint64_t root, uint64_t va, bool create) {
    uint64_t *t = table(va >= KERNEL_HALF ? kernel_root : root);
    for (int shift = 39; shift > 12; shift -= 9) {
        t = next_level(t, (va >> shift) & 511, create);
        if (!t) return 0;
    }
    return &t[(va >> 12) & 511];
}

bool vmm_map(uint64_t root, uint64_t virt, uint64_t phys, uint64_t flags) {
    uint64_t f = spin_lock(&lock);
    bool user = virt < KERNEL_HALF;
    uint64_t *pte = walk(root, virt, true);
    if (pte) {
        bool had = *pte & D_VALID;
        if (had) {
            *pte = 0; // break before make
            tlb_flush_va(virt);
        }
        *pte = (phys & D_ADDR) | to_desc(flags, user);
        __asm__ volatile("dsb ishst; isb" ::: "memory");
    }
    spin_unlock(&lock, f);
    return pte != 0;
}

uint64_t vmm_unmap(uint64_t root, uint64_t virt) {
    uint64_t f = spin_lock(&lock);
    uint64_t *pte = walk(root, virt, false);
    uint64_t phys = 0;
    if (pte && (*pte & D_VALID)) {
        phys = *pte & D_ADDR;
        *pte = 0;
        tlb_flush_va(virt);
    }
    spin_unlock(&lock, f);
    return phys;
}

uint64_t vmm_translate(uint64_t root, uint64_t virt, uint64_t *flags) {
    uint64_t f = spin_lock(&lock);
    uint64_t *pte = walk(root, virt, false);
    uint64_t phys = 0;
    if (pte && (*pte & D_VALID)) {
        phys = (*pte & D_ADDR) | (virt & 0xFFF);
        if (flags) *flags = from_desc(*pte, virt < KERNEL_HALF);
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
    uint64_t cache = mode == CACHE_WC ? PTE_PAT : (PTE_PCD | PTE_PWT);
    for (uint64_t i = 0; i < pages; i++)
        if (!vmm_map(kernel_root, va + i * PAGE_SIZE, PAGE_DOWN(phys) + i * PAGE_SIZE, PTE_W | PTE_G | PTE_NX | cache))
            panic("vmm: out of memory mapping MMIO");
    return (void *)(va + off);
}

uint64_t vmm_kernel_pml4(void) { return empty_user; }

void vmm_switch(uint64_t root) {
    if (current_user == root) return;
    current_user = root;
    __asm__ volatile("msr ttbr0_el1, %0; isb" ::"r"(root));
    tlb_flush_all(); // (no ASIDs: every switch starts the user half afresh)
}

uint64_t vmm_new_space(void) { return pmm_alloc(); }

static void free_level(uint64_t phys, int level) {
    uint64_t *t = table(phys);
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & D_VALID)) continue;
        if (level > 1) free_level(t[i], level - 1);
        else if (!(t[i] & D_SW_SHARED)) pmm_free(t[i] & D_ADDR); // a private user data page
    }
    pmm_free(phys & D_ADDR);
}

static uint64_t count_level(uint64_t phys, int level) {
    uint64_t *t = table(phys), n = 0;
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & D_VALID)) continue;
        if (level > 1) n += count_level(t[i], level - 1);
        else if (!(t[i] & D_SW_SHARED)) n++;
    }
    return n;
}

uint64_t vmm_user_pages(uint64_t root) {
    uint64_t *t = table(root), n = 0;
    for (int i = 0; i < 256; i++)
        if (t[i] & D_VALID) n += count_level(t[i], 3);
    return n;
}

void vmm_free_space(uint64_t root) {
    if (root == current_user) vmm_switch(empty_user); // nothing may walk freed tables
    uint64_t *t = table(root);
    for (int i = 0; i < 256; i++)
        if (t[i] & D_VALID) free_level(t[i], 3);
    pmm_free(root);
}

static bool clone_level(uint64_t *src, uint64_t *dst, int level) {
    for (int i = 0; i < 512; i++) {
        if (!(src[i] & D_VALID)) continue;
        if (level == 1 && (src[i] & D_SW_SHARED)) { // shared mappings stay shared
            dst[i] = src[i];
            continue;
        }
        uint64_t p = pmm_alloc();
        if (!p) return false;
        dst[i] = p | (src[i] & ~D_ADDR);
        if (level > 1) {
            if (!clone_level(table(src[i]), table(p), level - 1)) return false;
        } else {
            memcpy(P2V(p), table(src[i]), PAGE_SIZE);
            if (!(src[i] & D_UXN)) vmm_sync_code(P2V(p), PAGE_SIZE);
        }
    }
    return true;
}

uint64_t vmm_clone_space(uint64_t root) {
    uint64_t copy = vmm_new_space();
    if (!copy) return 0;
    uint64_t f = spin_lock(&lock);
    uint64_t *src = table(root), *dst = table(copy);
    bool ok = true;
    for (int i = 0; i < 256 && ok; i++) {
        if (!(src[i] & D_VALID)) continue;
        uint64_t p = pmm_alloc();
        if (!p) {
            ok = false;
            break;
        }
        dst[i] = p | (src[i] & ~D_ADDR);
        ok = clone_level(table(src[i]), table(p), 3);
    }
    spin_unlock(&lock, f);
    __asm__ volatile("dsb ish" ::: "memory");
    if (!ok) {
        vmm_free_space(copy);
        return 0;
    }
    return copy;
}

// Code written through the data side (the ELF loader, fork's copies) has to
// be cleaned to the point of unification and the instruction cache dropped:
// ARM's caches are not coherent between the two.
void vmm_sync_code(const void *kva, uint64_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uint64_t line = 4ULL << ((ctr >> 16) & 0xF); // DminLine
    for (uint64_t a = (uint64_t)kva & ~(line - 1); a < (uint64_t)kva + len; a += line)
        __asm__ volatile("dc cvau, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb ish; ic ialluis; dsb ish; isb" ::: "memory");
}

// --- boot-time setup ---------------------------------------------------------------

static uint64_t early_table(void) {
    uint64_t p = pmm_alloc();
    if (!p) panic("vmm: out of memory building kernel page tables");
    return p;
}

static void map_kernel_range(char *start, char *end, uint64_t flags) {
    for (uint64_t va = PAGE_DOWN((uint64_t)start); va < PAGE_UP((uint64_t)end); va += PAGE_SIZE)
        if (!vmm_map(kernel_root, va, kernel_phys + (va - KERNEL_VBASE), flags | PTE_G))
            panic("vmm: out of memory mapping the kernel");
}

// The direct map of one physical range: 1 GiB and 2 MiB blocks where they
// fit, pages elsewhere.
static void map_direct(uint64_t start, uint64_t end, int attr) {
    uint64_t blk = D_VALID | D_AF | D_SH_INNER | D_ATTR(attr) | D_UXN | D_PXN;
    uint64_t *l0 = table(kernel_root);
    for (uint64_t pa = start; pa < end;) {
        uint64_t va = HHDM_BASE + pa;
        uint64_t *l1 = next_level(l0, (va >> 39) & 511, true);
        if (!l1) panic("vmm: out of memory");
        if (!(pa & ((1ULL << 30) - 1)) && end - pa >= (1ULL << 30) && !(l1[(va >> 30) & 511] & D_VALID)) {
            l1[(va >> 30) & 511] = pa | blk;
            pa += 1ULL << 30;
            continue;
        }
        uint64_t *l2 = next_level(l1, (va >> 30) & 511, true);
        if (!l2) { // already a 1 GiB block
            pa = (pa | ((1ULL << 30) - 1)) + 1;
            continue;
        }
        if (!(pa & ((1ULL << 21) - 1)) && end - pa >= (1ULL << 21) && !(l2[(va >> 21) & 511] & D_VALID)) {
            l2[(va >> 21) & 511] = pa | blk;
            pa += 1ULL << 21;
            continue;
        }
        uint64_t *l3 = next_level(l2, (va >> 21) & 511, true);
        if (!l3) {
            pa = (pa | ((1ULL << 21) - 1)) + 1;
            continue;
        }
        l3[(va >> 12) & 511] = pa | blk | D_TABLE;
        pa += PAGE_SIZE;
    }
}

void vmm_init(struct boot_info *bi) {
    kernel_phys = bi->kernel_phys;
    kernel_root = early_table();
    empty_user = early_table();

    // RAM (all of it the firmware reported as memory) through the direct map;
    // device memory only through vmm_map_mmio.
    for (uint64_t i = 0; i < bi->mmap_count; i++) {
        const struct mem_region *r = &bi->mmap[i];
        // (reserved: firmware runtime memory and device regions, which must
        // not be mapped cacheable; exs needs none of them on ARM)
        if (r->type == MEM_BAD || r->type == MEM_RESERVED) continue;
        map_direct(PAGE_DOWN(r->base), PAGE_UP(r->base + r->length), r->type == MEM_FRAMEBUFFER ? ATTR_NC : ATTR_WB);
    }
    // the framebuffer, wherever it is
    uint64_t fb_end = bi->fb.phys + (uint64_t)bi->fb.pitch * bi->fb.height;
    if (bi->fb.phys) map_direct(PAGE_DOWN(bi->fb.phys), PAGE_UP(fb_end), ATTR_NC);

    map_kernel_range(__text_start, __text_end, 0);
    map_kernel_range(__rodata_start, __rodata_end, PTE_NX);
    map_kernel_range(__data_start, __kernel_end, PTE_W | PTE_NX);

    // TCR_EL1: 48-bit halves with 4 KiB granules, walks write-back cacheable
    // and inner shareable, the physical address size the CPU has.
    uint64_t mmfr0;
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    uint64_t ips = mmfr0 & 7;
    if (ips > 5) ips = 5;
    uint64_t tcr = 16 | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) | (0ULL << 14) | // T0SZ, IRGN0, ORGN0, SH0, TG0 4K
                   (16ULL << 16) | (1ULL << 24) | (1ULL << 26) | (3ULL << 28) | (2ULL << 30) | // T1SZ ... TG1 4K
                   (ips << 32);
    __asm__ volatile("dsb ish; isb" ::: "memory");
    __asm__ volatile("msr mair_el1, %0" ::"r"(MAIR_VALUE));
    __asm__ volatile("msr tcr_el1, %0" ::"r"(tcr));
    __asm__ volatile("msr ttbr1_el1, %0" ::"r"(kernel_root));
    __asm__ volatile("msr ttbr0_el1, %0" ::"r"(empty_user)); // the loader's identity map goes
    __asm__ volatile("isb" ::: "memory");
    tlb_flush_all();
    current_user = empty_user;
}
