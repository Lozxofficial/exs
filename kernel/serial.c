// 16550 UART on COM1, 115200 8N1. Used for logs and automated tests.
#include "arch.h"
#include "console.h"

#define COM1 0x3F8

static int present;

void serial_init(void) {
    outb(COM1 + 1, 0x00); // no interrupts
    outb(COM1 + 3, 0x80); // DLAB on
    outb(COM1 + 0, 0x01); // divisor 1 = 115200 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); // 8N1, DLAB off
    outb(COM1 + 2, 0xC7); // FIFO on, cleared, 14-byte threshold
    outb(COM1 + 4, 0x13); // loopback mode for the self test
    outb(COM1 + 0, 0xAE);
    present = inb(COM1 + 0) == 0xAE;
    outb(COM1 + 4, 0x03); // normal mode, DTR + RTS
}

void serial_putc(char c) {
    if (!present) return;
    if (c == '\n') serial_putc('\r');
    for (int spin = 0; spin < 100000 && !(inb(COM1 + 5) & 0x20); spin++) {
    }
    outb(COM1, (uint8_t)c);
}
