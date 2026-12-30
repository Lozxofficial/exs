// Boot CPU setup: per-CPU block, SSE for user programs, SYSCALL/SYSRET MSRs.
#include "kernel.h"
#include "arch.h"
#include "arch/cpu.h"
#include "proc/sched.h"

extern void syscall_entry(void);

static struct cpu boot_cpu;
static uint8_t clean_fpu[512] __attribute__((aligned(16)));

void cpu_init(void) {
    boot_cpu.self = &boot_cpu;
    wrmsr(MSR_GS_BASE, (uint64_t)&boot_cpu);
    wrmsr(MSR_KERNEL_GS_BASE, 0); // swapped in on entry from user mode

    // SSE: user code expects it (the kernel itself is built without it).
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 2); // EM off
    cr0 |= 1ULL << 1;    // MP on
    __asm__ volatile("mov %0, %%cr0" ::"r"(cr0));
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10); // OSFXSR, OSXMMEXCPT
    __asm__ volatile("mov %0, %%cr4" ::"r"(cr4));
    uint32_t mxcsr = 0x1F80;
    __asm__ volatile("fninit; ldmxcsr %0; fxsave %1" ::"m"(mxcsr), "m"(clean_fpu));

    // SYSCALL lands in syscall_entry with IF, DF, TF and AC cleared.
    // STAR: kernel CS = 0x08; SYSRET bases user selectors at 0x10 (+8 SS, +16 CS).
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1); // SCE
    wrmsr(MSR_STAR, ((uint64_t)(SEL_KDATA | 3) << 48) | ((uint64_t)SEL_KCODE << 32));
    wrmsr(MSR_LSTAR, (uint64_t)syscall_entry);
    wrmsr(MSR_FMASK, (1 << 9) | (1 << 10) | (1 << 8) | (1 << 18));
}

void fpu_init_state(uint8_t *area) { memcpy(area, clean_fpu, sizeof(clean_fpu)); }

void arch_thread_switch(struct thread *prev, struct thread *next) {
    tss_set_kernel_stack(next->kstack_top);
    if (next->proc) {
        wrmsr(MSR_FS_BASE, next->fs_base);
        wrmsr(MSR_KERNEL_GS_BASE, next->gs_base); // swapped in on the way back to user mode
    }
    fpu_save(prev->fpu);
    fpu_restore(next->fpu);
}

uint64_t arch_user_tls(void) {
    struct thread *t = this_cpu()->current;
    return t->fs_base;
}

void arch_reset_user_state(struct thread *t) {
    t->fs_base = 0;
    wrmsr(MSR_FS_BASE, 0);
    t->gs_base = 0;
    wrmsr(MSR_KERNEL_GS_BASE, 0); // the user's GS while we are in the kernel
    fpu_init_state(t->fpu);
    fpu_restore(t->fpu);
}
