// CPU and platform interfaces: x86_64 here, 64-bit ARM in arch/aarch64/arch.h.
//
// Both give the same things to the rest of the kernel: struct int_frame (the
// registers saved on entry from user mode or an interrupt) with the FRAME_*
// accessors, interrupt control, the timer, port I/O (on ARM, PCI I/O space
// through its memory window) and short busy waits.
#pragma once
#include <stdint.h>
#if defined(__aarch64__)
#include "arch/aarch64/arch.h"
#else

static inline void outb(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void outw(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint16_t inw(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void outl(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint32_t inl(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void io_wait(void) { outb(0x80, 0); }
static inline void irq_enable(void) { __asm__ volatile("sti"); }
static inline void irq_disable(void) { __asm__ volatile("cli"); }

// Segment selectors. The order (kernel code, kernel data, user data, user
// code) is what SYSCALL/SYSRET expect, which step 2 will rely on.
#define SEL_KCODE 0x08
#define SEL_KDATA 0x10
#define SEL_UDATA 0x1B
#define SEL_UCODE 0x23
#define SEL_TSS   0x28

// Register state pushed by isr.S, in push order reversed.
struct int_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss; // pushed by the CPU
};

// Frame accessors shared with aarch64: the user program counter and stack
// pointer, the system call number, arguments and result, and whether the
// frame came from user mode.
#define FRAME_PC(f) ((f)->rip)
#define FRAME_SP(f) ((f)->rsp)
#define FRAME_RET(f) ((f)->rax)
#define FRAME_SYSNR(f) ((f)->rax)
#define FRAME_ARG(f, n) ((n) == 0 ? (f)->rdi : (n) == 1 ? (f)->rsi : (n) == 2 ? (f)->rdx : \
                         (n) == 3 ? (f)->r10 : (n) == 4 ? (f)->r8 : (f)->r9)
#define FRAME_IS_USER(f) (((f)->cs & 3) != 0)
// A fresh frame that enters user mode at entry with stack sp.
static inline void frame_init_user(struct int_frame *f, uint64_t entry, uint64_t sp) {
    f->rip = entry;
    f->rsp = sp;
    f->cs = SEL_UCODE;
    f->ss = SEL_UDATA;
    f->rflags = 0x202; // IF
}
// Back onto the system call instruction, to run call nr again.
static inline void frame_restart_syscall(struct int_frame *f, int64_t nr) {
    f->rax = nr;
    f->rip -= 2; // SYSCALL is 2 bytes
}

// Bytes of floating point / vector state saved per thread (FXSAVE).
#define FPU_STATE_SIZE 512
static inline void fpu_save(uint8_t *area) { __asm__ volatile("fxsave %0" : "=m"(*(uint8_t(*)[512])area)); }
static inline void fpu_restore(const uint8_t *area) { __asm__ volatile("fxrstor %0" ::"m"(*(const uint8_t(*)[512])area)); }

static inline void cpu_relax(void) { __asm__ volatile("pause"); }
// Wait for an interrupt with interrupts on (the idle thread).
static inline void cpu_idle(void) { __asm__ volatile("sti; hlt"); }
static inline uint64_t cpu_cycles(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
// Whether a fault frame is a page fault (then fault_address() has the
// address), and the signal a fault in user mode gets.
static inline int frame_is_page_fault(const struct int_frame *f) { return f->vector == 14; }
static inline int frame_fault_signal(const struct int_frame *f) {
    return f->vector == 14 || f->vector == 13 ? 11 : f->vector == 6 ? 4 : f->vector == 0 ? 8 : 6;
}
// The faulting address of the last page fault.
static inline uint64_t fault_address(void) {
    uint64_t v;
    __asm__ volatile("mov %%cr2, %0" : "=r"(v));
    return v;
}

typedef void (*irq_handler_t)(struct int_frame *);

void gdt_init(void);
void idt_init(void);
// Legacy ISA interrupt line (0-15), routed through the IOAPIC or the PIC.
void irq_register(int irq, irq_handler_t handler);
// Any vector, e.g. the APIC timer.
void irq_set_vector_handler(uint8_t vector, irq_handler_t handler);
// A free vector for a device with MSI; 0 when none is left.
uint8_t irq_alloc_vector(irq_handler_t handler);

void pic_init(void);
void pic_disable(void);
void pic_unmask(int irq);
void pic_eoi(int irq);
void pit_start_periodic(uint32_t hz);
void pit_wait_us(uint32_t us);

void timer_init(uint32_t hz);
uint64_t timer_ticks(void);
uint32_t timer_hz(void);
// rtc.c: reads the CMOS clock once at boot; seconds since 1970 (UTC) after.
void rtc_init(void);
uint64_t time_now(void);
#endif
