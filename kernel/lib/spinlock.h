// Spinlocks that also disable interrupts on the local CPU while held, so code
// shared with interrupt handlers can't deadlock against itself.
#pragma once
#include <stdint.h>

struct spinlock {
    volatile uint32_t locked;
};

#define SPINLOCK_INIT {0}

static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags)::"memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if (flags & (1 << 9)) __asm__ volatile("sti" ::: "memory");
}

static inline uint64_t spin_lock(struct spinlock *l) {
    uint64_t flags = irq_save();
    while (__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE))
        while (l->locked) __asm__ volatile("pause");
    return flags;
}

static inline void spin_unlock(struct spinlock *l, uint64_t flags) {
    __atomic_store_n(&l->locked, 0, __ATOMIC_RELEASE);
    irq_restore(flags);
}
