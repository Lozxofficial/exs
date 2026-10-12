// Global descriptor table and task state segment.
#include "kernel.h"
#include "arch.h"
#include "arch/cpu.h"

struct __attribute__((packed)) tss {
    uint32_t _r0;
    uint64_t rsp[3]; // stacks used when entering ring 0 from rings 0-2
    uint64_t _r1;
    uint64_t ist[7]; // interrupt stack table
    uint64_t _r2;
    uint16_t _r3;
    uint16_t iomap_base;
};

struct __attribute__((packed)) gdtr {
    uint16_t limit;
    uint64_t base;
};

static struct tss tss;
static uint64_t gdt[7];
static uint8_t df_stack[16384] __attribute__((aligned(16)));

// Flags/access for flat 64-bit segments.
#define SEG_KCODE 0x00AF9A000000FFFFULL // present, ring 0, code, long mode
#define SEG_KDATA 0x00CF92000000FFFFULL // present, ring 0, data
#define SEG_UDATA 0x00CFF2000000FFFFULL // present, ring 3, data
#define SEG_UCODE 0x00AFFA000000FFFFULL // present, ring 3, code, long mode

void gdt_init(void) {
    tss.ist[0] = (uint64_t)(df_stack + sizeof(df_stack)); // IST1: double fault
    tss.iomap_base = sizeof(tss);

    uint64_t base = (uint64_t)&tss, limit = sizeof(tss) - 1;
    gdt[0] = 0;
    gdt[1] = SEG_KCODE;
    gdt[2] = SEG_KDATA;
    gdt[3] = SEG_UDATA;
    gdt[4] = SEG_UCODE;
    // 16-byte system descriptor for the 64-bit TSS
    gdt[5] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40) |
             (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
    gdt[6] = base >> 32;

    struct gdtr gdtr = {sizeof(gdt) - 1, (uint64_t)gdt};
    __asm__ volatile(
        "lgdt %0\n"
        "pushq %1\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n" // reload CS
        "1:\n"
        "mov %2, %%ax\n"
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "mov %%ax, %%ss\n"
        "xor %%eax, %%eax\n"
        "mov %%ax, %%fs\n"
        "mov %%ax, %%gs\n"
        "mov %3, %%ax\n"
        "ltr %%ax\n"
        :
        : "m"(gdtr), "i"(SEL_KCODE), "i"(SEL_KDATA), "i"(SEL_TSS)
        : "rax", "memory");
}

void tss_set_kernel_stack(uint64_t top) { tss.rsp[0] = top; }
