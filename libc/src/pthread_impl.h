// The thread descriptor. %fs points at it; the program's thread-local
// storage sits just below (x86-64 TLS variant II). On ARM it is the other
// way round: see __self. The first words match
// glibc's tcbhead_t because compiled code reads them directly: %fs:0 is the
// descriptor's own address and %fs:0x28 the stack protector canary.
#pragma once
#include <pthread.h>
#include <stdint.h>

struct __pthread {
    struct __pthread *self; // 0x00
    void *dtv;              // 0x08
    struct __pthread *self2; // 0x10
    int multiple_threads;   // 0x18
    int gscope;             // 0x1c
    uintptr_t sysinfo;      // 0x20
    uintptr_t stack_guard;  // 0x28
    uintptr_t pointer_guard; // 0x30
    uintptr_t unused[5];

    volatile int tid; // cleared by the kernel (and woken) when the thread exits
    int errno_val;
    void *(*start)(void *);
    void *arg;
    void *result;
    int detached;
    int exited;
    void *map_base; // the mmap holding stack, TLS and this descriptor (0 for the main thread)
    size_t map_size;
    void *stack_base;
    size_t stack_size;
    char name[16];
    void *specific[PTHREAD_KEYS_MAX];
    struct __pthread *next_dead; // detached threads waiting to have their memory freed
};

#if defined(__aarch64__)
// ARM (TLS variant I): TPIDR_EL0 points just past the descriptor, at the
// 16-byte TCB that comes before the program's TLS block.
#define __TP_OFFSET ((sizeof(struct __pthread) + 15) & ~(size_t)15)
static inline struct __pthread *__self(void) {
    uintptr_t tp;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    return (struct __pthread *)(tp - __TP_OFFSET);
}
// The value of the thread pointer register for a thread's descriptor.
static inline void *__thread_pointer(struct __pthread *t) { return (char *)t + __TP_OFFSET; }
#else
static inline struct __pthread *__self(void) {
    struct __pthread *s;
    __asm__("mov %%fs:0, %0" : "=r"(s));
    return s;
}
static inline void *__thread_pointer(struct __pthread *t) { return t; }
#endif

// Thread-local storage layout of the program (from PT_TLS), set up at start.
extern size_t __tls_size, __tls_align, __tls_image_size;
extern const void *__tls_image;
// Fills a new thread's TLS block and descriptor inside `mem` (size
// __tls_area_size()); returns the descriptor.
size_t __tls_area_size(void);
struct __pthread *__tls_init_area(void *mem);
void __tls_setup_main(long *auxv);
int __futex_wait(volatile int *addr, int val, const struct timespec *abstime, int clock);
int __futex_wake(volatile int *addr, int n);
void __lock(volatile int *l);
void __unlock(volatile int *l);
