// Per-CPU state, MSRs and FPU control (ARM: arch/aarch64/cpu.h).
#pragma once
#include <stdint.h>
#if defined(__aarch64__)
#include "arch/aarch64/cpu.h"
#else

struct thread;

// Reached through %gs in kernel mode. Field offsets are used by syscall.S.
struct cpu {
    struct cpu *self;       // 0
    uint64_t kstack_top;    // 8: kernel stack of the running thread
    uint64_t user_rsp;      // 16: scratch for the syscall entry path
    struct thread *current; // 24
    struct thread *idle;    // 32
    int need_resched;       // 40
};

#define MSR_FS_BASE 0xC0000100
#define MSR_GS_BASE 0xC0000101
#define MSR_KERNEL_GS_BASE 0xC0000102
#define MSR_EFER 0xC0000080
#define MSR_STAR 0xC0000081
#define MSR_LSTAR 0xC0000082
#define MSR_FMASK 0xC0000084

static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (uint64_t)hi << 32 | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t v) {
    __asm__ volatile("wrmsr" ::"a"((uint32_t)v), "d"((uint32_t)(v >> 32)), "c"(msr));
}

static inline struct cpu *this_cpu(void) {
    struct cpu *c;
    __asm__ volatile("mov %%gs:0, %0" : "=r"(c));
    return c;
}

void cpu_init(void);              // GS base, FPU/SSE enable, SYSCALL MSRs
void tss_set_kernel_stack(uint64_t top);
void fpu_init_state(uint8_t *area); // a clean FXSAVE image for new threads

// Per-thread user state the CPU holds (FS/GS bases), for the scheduler.
void arch_thread_switch(struct thread *prev, struct thread *next);
// The running thread's TLS pointer as user code last set it.
uint64_t arch_user_tls(void);
// A fresh start for exec: no TLS, a clean FPU.
void arch_reset_user_state(struct thread *t);
#endif
