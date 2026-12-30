// The PL011 UART: the serial console on ARM boards (QEMU virt's at
// 0x09000000, or where the ACPI SPCR table says). It can only be reached once
// the MMU tables are the kernel's own (platform_init), so what the kernel
// printed before that is replayed from the kernel log then.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "dev/console.h"
#include "dev/devices.h"
#include "mm/mm.h"

#define UART_DR 0x00
#define UART_FR 0x18
#define UART_CR 0x30
#define UART_IMSC 0x38
#define UART_ICR 0x44
#define FR_RXFE (1 << 4)
#define FR_TXFF (1 << 5)
#define IMSC_RX (1 << 4)
#define IMSC_RT (1 << 6)

static volatile uint8_t *uart;
static uint32_t uart_intid;

void serial_init(void) {
    // nothing yet: see serial_start
}

static void put_raw(char c) {
    for (int spin = 0; spin < 100000 && (*(volatile uint32_t *)(uart + UART_FR) & FR_TXFF); spin++) {
    }
    *(volatile uint32_t *)(uart + UART_DR) = (uint8_t)c;
}

void serial_putc(char c) {
    if (!uart) return;
    if (c == '\n') put_raw('\r');
    put_raw(c);
}

// Finds and maps the UART, then sends everything logged so far.
void serial_start(void) {
    uint64_t phys = 0x09000000;
    uart_intid = 33;
    const uint8_t *spcr = acpi_find_table("SPCR");
    if (spcr && *(const uint32_t *)(spcr + 4) >= 58) {
        uint64_t a = *(const uint64_t *)(spcr + 44); // base address (a GAS: address at +4)
        if (a) phys = a;
        uint32_t gsiv = *(const uint32_t *)(spcr + 54);
        if (gsiv) uart_intid = gsiv;
    }
    uart = vmm_map_mmio(phys, PAGE_SIZE, CACHE_UC);
    char buf[256];
    uint64_t off = 0, n;
    while ((n = klog_read(buf, off, sizeof(buf))) > 0) {
        for (uint64_t i = 0; i < n; i++) serial_putc(buf[i]);
        off += n;
    }
}

static void serial_irq(struct int_frame *f) {
    while (!(*(volatile uint32_t *)(uart + UART_FR) & FR_RXFE)) {
        char c = *(volatile uint32_t *)(uart + UART_DR) & 0xFF;
        tty_input(c == 0x7F ? '\b' : c);
    }
    *(volatile uint32_t *)(uart + UART_ICR) = IMSC_RX | IMSC_RT;
}

void serial_enable_input(void) {
    if (!uart) return;
    irq_register_intid(uart_intid, serial_irq, 0);
    *(volatile uint32_t *)(uart + UART_IMSC) = IMSC_RX | IMSC_RT; // receive and receive-timeout interrupts
}
