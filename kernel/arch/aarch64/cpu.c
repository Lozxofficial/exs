// Boot CPU setup on ARM: the per-CPU block, FP/SIMD, and what user programs
// may touch directly (the virtual counter, cache maintenance for code they write).
#include "kernel.h"
#include "arch.h"
#include "arch/cpu.h"
#include "proc/sched.h"

static struct cpu boot_cpu;
static uint8_t clean_fpu[FPU_STATE_SIZE] __attribute__((aligned(16)));

void cpu_init(void) {
    boot_cpu.self = &boot_cpu;
    __asm__ volatile("msr tpidr_el1, %0" ::"r"(&boot_cpu));

    // CPACR_EL1.FPEN = 0b11: FP/SIMD at EL0 and EL1 without trapping (the
    // kernel's C code never uses it: -mgeneral-regs-only).
    uint64_t cpacr;
    __asm__ volatile("mrs %0, cpacr_el1" : "=r"(cpacr));
    cpacr |= 3ULL << 20;
    __asm__ volatile("msr cpacr_el1, %0; isb" ::"r"(cpacr));

    // SCTLR_EL1: no alignment faults (A), EL0 may use DC ZVA (DZE), read
    // CTR_EL0 (UCT) and clean caches (UCI) for code it generates; SPAN set so
    // taking an exception leaves PAN alone (the kernel reads user memory directly).
    uint64_t sctlr;
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr &= ~(1ULL << 1);
    sctlr |= (1ULL << 14) | (1ULL << 15) | (1ULL << 26) | (1ULL << 23);
    __asm__ volatile("msr sctlr_el1, %0; isb" ::"r"(sctlr));

    // CNTKCTL_EL1: EL0 may read the physical and virtual counters.
    uint64_t kctl;
    __asm__ volatile("mrs %0, cntkctl_el1" : "=r"(kctl));
    kctl |= 3;
    __asm__ volatile("msr cntkctl_el1, %0" ::"r"(kctl));

    // A clean FP/SIMD state: all registers zero, FPCR default (round to nearest).
    memset(clean_fpu, 0, sizeof(clean_fpu));
    fpu_restore(clean_fpu);
}

void fpu_init_state(uint8_t *area) { memcpy(area, clean_fpu, sizeof(clean_fpu)); }

static inline uint64_t read_tpidr_el0(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(v));
    return v;
}

void arch_thread_switch(struct thread *prev, struct thread *next) {
    prev->fs_base = read_tpidr_el0();
    __asm__ volatile("msr tpidr_el0, %0" ::"r"(next->fs_base));
    fpu_save(prev->fpu);
    fpu_restore(next->fpu);
}

uint64_t arch_user_tls(void) { return read_tpidr_el0(); }

void arch_reset_user_state(struct thread *t) {
    t->fs_base = 0;
    __asm__ volatile("msr tpidr_el0, xzr");
    fpu_init_state(t->fpu);
    fpu_restore(t->fpu);
}
