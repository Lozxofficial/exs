// Spinlocks that also disable interrupts on the local CPU while held, so code
// shared with interrupt handlers can't deadlock against itself.
#pragma once
#include <stdint.h>

struct spinlock {
    volatile uint32_t locked;
};

#define SPINLOCK_INIT {0}

#if defined(__aarch64__)
// DAIF: bit 7 (I) set means IRQs are masked.
static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile("mrs %0, daif; msr daifset, #2" : "=r"(flags)::"memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if (!(flags & (1 << 7))) __asm__ volatile("msr daifclr, #2" ::: "memory");
}
#define SPIN_RELAX() __asm__ volatile("yield")
#else
static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags)::"memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if (flags & (1 << 9)) __asm__ volatile("sti" ::: "memory");
}
#define SPIN_RELAX() __asm__ volatile("pause")
#endif

static inline uint64_t spin_lock(struct spinlock *l) {
    uint64_t flags = irq_save();
    while (__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE))
        while (l->locked) SPIN_RELAX();
    return flags;
}

static inline void spin_unlock(struct spinlock *l, uint64_t flags) {
    __atomic_store_n(&l->locked, 0, __ATOMIC_RELEASE);
    irq_restore(flags);
}
