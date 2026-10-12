// x86_64 CPU and legacy-platform interfaces.
#pragma once
#include <stdint.h>

static inline void outb(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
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
