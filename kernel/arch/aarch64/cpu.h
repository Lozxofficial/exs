// Per-CPU state on ARM, reached through TPIDR_EL1; included by arch/cpu.h.
#pragma once
#include <stdint.h>

struct thread;

struct cpu {
    struct cpu *self;       // 0
    uint64_t kstack_top;    // 8: kernel stack of the running thread
    uint64_t user_rsp;      // 16: (unused on ARM: SP_EL0 keeps the user stack pointer)
    struct thread *current; // 24
    struct thread *idle;    // 32
    int need_resched;       // 40
};

static inline struct cpu *this_cpu(void) {
    struct cpu *c;
    __asm__ volatile("mrs %0, tpidr_el1" : "=r"(c));
    return c;
}

void cpu_init(void);                // per-CPU block, FP/SIMD for user programs, EL0 access to the counter
static inline void tss_set_kernel_stack(uint64_t top) { (void)top; }
void fpu_init_state(uint8_t *area); // a clean FP/SIMD image for new threads

// The scheduler's switch of user state the CPU holds: FP/SIMD registers and
// the TLS register TPIDR_EL0 (which programs set themselves).
void arch_thread_switch(struct thread *prev, struct thread *next);
uint64_t arch_user_tls(void);
void arch_reset_user_state(struct thread *t);
