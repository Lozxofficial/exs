// Legacy 8259A PIC pair and the 8253/8254 PIT.
//
// Used only when ACPI reports no APIC; otherwise the PIC is remapped and fully
// masked, and the PIT just calibrates the local APIC timer.
#include "kernel.h"
#include "arch.h"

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

void pic_disable(void) {
    outb(PIC1_DATA, 0xFF);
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

// --- PIT ---------------------------------------------------------------------

#define PIT_FREQ 1193182

void pit_start_periodic(uint32_t hz) {
    uint32_t div = PIT_FREQ / hz;
    outb(0x43, 0x36); // channel 0, lo/hi byte, mode 3 (square wave)
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);
}

// Busy-waits using PIT channel 2 (the speaker channel, gated through port
// 0x61), which works with interrupts off. Used to calibrate the APIC timer.
void pit_wait_us(uint32_t us) {
    uint32_t count = (uint64_t)PIT_FREQ * us / 1000000;
    uint8_t gate = inb(0x61);
    outb(0x61, (gate & ~0x02) | 0x01); // speaker off, gate on
    outb(0x43, 0xB0);                  // channel 2, lo/hi byte, mode 0
    outb(0x42, count & 0xFF);
    outb(0x42, count >> 8);
    outb(0x61, gate & ~0x01); // restart the count by toggling the gate
    outb(0x61, (gate & ~0x02) | 0x01);
    while (!(inb(0x61) & 0x20)) {
    }
    outb(0x61, gate);
}
