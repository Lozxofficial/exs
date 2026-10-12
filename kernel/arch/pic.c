// Legacy 8259A PIC pair and the 8253/8254 PIT.
//
// These are the simplest way to get a timer and keyboard interrupts going.
// Step 2 replaces them with the local APIC and IOAPIC, found through ACPI,
// which multi-core support needs anyway.
#include "kernel.h"
#include "arch.h"
#include "proc/sched.h"

#define PIC1_CMD 0x20
#define PIC1_DATA 0x21
#define PIC2_CMD 0xA0
#define PIC2_DATA 0xA1

void pic_init(void) {
    outb(PIC1_CMD, 0x11); // ICW1: init, expect ICW4
    io_wait();
    outb(PIC2_CMD, 0x11);
    io_wait();
    outb(PIC1_DATA, 32); // ICW2: IRQ 0-7  -> vectors 32-39
    io_wait();
    outb(PIC2_DATA, 40); // ICW2: IRQ 8-15 -> vectors 40-47
    io_wait();
    outb(PIC1_DATA, 4); // ICW3: slave on IRQ 2
    io_wait();
    outb(PIC2_DATA, 2);
    io_wait();
    outb(PIC1_DATA, 0x01); // ICW4: 8086 mode
    io_wait();
    outb(PIC2_DATA, 0x01);
    io_wait();
    outb(PIC1_DATA, 0xFB); // mask everything except the cascade line
    outb(PIC2_DATA, 0xFF);
}

void pic_unmask(int irq) {
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    outb(port, inb(port) & ~(1 << (irq & 7)));
}

void pic_eoi(int irq) {
    if (irq >= 8) outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

// --- PIT -------------------------------------------------------------------

#define PIT_FREQ 1193182

static volatile uint64_t ticks;
static uint32_t hz;

static void pit_irq(struct int_frame *f) {
    (void)f;
    ticks++;
    sched_tick();
}

void pit_init(uint32_t freq) {
    hz = freq;
    uint32_t div = PIT_FREQ / freq;
    outb(0x43, 0x36); // channel 0, lo/hi byte, mode 3 (square wave)
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);
    irq_register(0, pit_irq);
}

uint64_t timer_ticks(void) { return ticks; }
uint32_t timer_hz(void) { return hz; }
