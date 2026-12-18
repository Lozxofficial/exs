// Helpers the network card drivers share: port I/O and finding a card's
// registers on the PCI bus.
#pragma once
#include "dev/pci.h"

static inline void nic_out8(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port)); }
static inline void nic_out16(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }
static inline void nic_out32(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint8_t nic_in8(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline uint16_t nic_in16(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline uint32_t nic_in32(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

// The port base of the first I/O-space BAR, 0 if the card has none.
static inline uint16_t nic_io_bar(struct pci_dev *d) {
    for (int bar = 0; bar < 6; bar++) {
        uint32_t v = pci_read32(d, 0x10 + bar * 4);
        if (v & 1) return v & 0xFFFC;
        if ((v & 6) == 4) bar++; // a 64-bit memory BAR takes two slots
    }
    return 0;
}

// I/O space, memory space and bus mastering on.
static inline void nic_enable(struct pci_dev *d) { pci_write16(d, 0x04, pci_read16(d, 0x04) | 0x7); }

// The kernel log line every driver prints for the card it took.
#define NIC_LOG(kind, name, link)                                                                              \
    kprintf("net: %s (%s) %02x:%02x:%02x:%02x:%02x:%02x, link %s\n", kind, name, netif.mac[0], netif.mac[1], \
            netif.mac[2], netif.mac[3], netif.mac[4], netif.mac[5], (link) ? "up" : "down")
