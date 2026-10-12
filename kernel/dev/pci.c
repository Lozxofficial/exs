// PCI configuration through the legacy 0xCF8/0xCFC ports (the first 256
// bytes of each function's config space, which is all the drivers need yet).
#include "kernel.h"
#include "dev/pci.h"
#include "arch/apic.h"
#include "mm/mm.h"

#define CONFIG_ADDR 0xCF8
#define CONFIG_DATA 0xCFC

static struct pci_dev *devices;

static inline void outl(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint32_t inl(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static uint32_t cfg_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    outl(CONFIG_ADDR, 0x80000000u | (bus << 16) | (slot << 11) | (func << 8) | (off & 0xFC));
    return inl(CONFIG_DATA);
}

static void cfg_write(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off, uint32_t v) {
    outl(CONFIG_ADDR, 0x80000000u | (bus << 16) | (slot << 11) | (func << 8) | (off & 0xFC));
    outl(CONFIG_DATA, v);
}

uint32_t pci_read32(struct pci_dev *d, uint8_t off) { return cfg_read(d->bus, d->slot, d->func, off); }
void pci_write32(struct pci_dev *d, uint8_t off, uint32_t v) { cfg_write(d->bus, d->slot, d->func, off, v); }

uint16_t pci_read16(struct pci_dev *d, uint8_t off) { return pci_read32(d, off & ~3) >> ((off & 2) * 8); }

void pci_write16(struct pci_dev *d, uint8_t off, uint16_t v) {
    uint32_t old = pci_read32(d, off & ~3);
    int shift = (off & 2) * 8;
    pci_write32(d, off & ~3, (old & ~(0xFFFFu << shift)) | ((uint32_t)v << shift));
}

static const char *class_name(uint8_t c, uint8_t s) {
    switch (c) {
    case 0x01:
        return s == 0x06 ? "SATA controller" : s == 0x08 ? "NVMe controller" : s == 0x01 ? "IDE controller" : "storage";
    case 0x02: return "network";
    case 0x03: return "display";
    case 0x04: return "multimedia";
    case 0x06: return "bridge";
    case 0x0C: return s == 0x03 ? "USB controller" : s == 0x05 ? "SMBus" : "serial bus";
    default: return "device";
    }
}

static void add(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t id = cfg_read(bus, slot, func, 0);
    struct pci_dev *d = kzalloc(sizeof(*d));
    if (!d) return;
    d->bus = bus, d->slot = slot, d->func = func;
    d->vendor = id & 0xFFFF;
    d->device = id >> 16;
    uint32_t cls = cfg_read(bus, slot, func, 0x08);
    d->class_code = cls >> 24;
    d->subclass = (cls >> 16) & 0xFF;
    d->prog_if = (cls >> 8) & 0xFF;
    d->irq_line = cfg_read(bus, slot, func, 0x3C) & 0xFF;
    // keep discovery order
    struct pci_dev **pp = &devices;
    while (*pp) pp = &(*pp)->next;
    *pp = d;
    kprintf("pci %02x:%02x.%u %04x:%04x %s\n", bus, slot, func, d->vendor, d->device,
            class_name(d->class_code, d->subclass));
}

void pci_init(void) {
    for (int bus = 0; bus < 256; bus++)
        for (int slot = 0; slot < 32; slot++) {
            if ((cfg_read(bus, slot, 0, 0) & 0xFFFF) == 0xFFFF) continue;
            bool multi = (cfg_read(bus, slot, 0, 0x0C) >> 16) & 0x80;
            for (int func = 0; func < (multi ? 8 : 1); func++)
                if ((cfg_read(bus, slot, func, 0) & 0xFFFF) != 0xFFFF) add(bus, slot, func);
        }
}

struct pci_dev *pci_list(void) { return devices; }

struct pci_dev *pci_find_class(struct pci_dev *from, int c, int s, int p) {
    for (struct pci_dev *d = from ? from->next : devices; d; d = d->next)
        if ((c < 0 || d->class_code == c) && (s < 0 || d->subclass == s) && (p < 0 || d->prog_if == p))
            return d;
    return 0;
}

uint64_t pci_bar(struct pci_dev *d, int bar, uint64_t *size) {
    uint8_t off = 0x10 + bar * 4;
    uint32_t lo = pci_read32(d, off);
    if (lo & 1) return 0; // I/O space BAR
    bool is64 = ((lo >> 1) & 3) == 2;
    uint64_t addr = lo & ~0xFULL;
    if (is64) addr |= (uint64_t)pci_read32(d, off + 4) << 32;
    if (size) {
        // size by writing all ones and reading back (decoding off meanwhile)
        uint16_t cmd = pci_read16(d, 0x04);
        pci_write16(d, 0x04, cmd & ~0x3);
        pci_write32(d, off, 0xFFFFFFFF);
        uint64_t mask = pci_read32(d, off) & ~0xFULL;
        pci_write32(d, off, lo);
        if (is64) {
            uint32_t hi = pci_read32(d, off + 4);
            pci_write32(d, off + 4, 0xFFFFFFFF);
            mask |= (uint64_t)pci_read32(d, off + 4) << 32;
            pci_write32(d, off + 4, hi);
        } else {
            mask |= 0xFFFFFFFF00000000ULL;
        }
        pci_write16(d, 0x04, cmd);
        *size = ~mask + 1;
    }
    return addr;
}

void pci_enable(struct pci_dev *d) {
    pci_write16(d, 0x04, pci_read16(d, 0x04) | 0x2 | 0x4); // memory space, bus master
}

uint8_t pci_find_cap(struct pci_dev *d, uint8_t cap_id) {
    if (!(pci_read16(d, 0x06) & 0x10)) return 0; // no capability list
    uint8_t ptr = pci_read32(d, 0x34) & 0xFC;
    for (int guard = 0; ptr && guard < 48; guard++) {
        uint32_t hdr = pci_read32(d, ptr);
        if ((hdr & 0xFF) == cap_id) return ptr;
        ptr = (hdr >> 8) & 0xFC;
    }
    return 0;
}

bool pci_enable_msi(struct pci_dev *d, uint8_t vector) {
    uint8_t cap = pci_find_cap(d, 0x05);
    if (!cap || !apic_active()) return false;
    uint16_t ctrl = pci_read16(d, cap + 2);
    bool is64 = ctrl & (1 << 7);
    pci_write32(d, cap + 4, 0xFEE00000u | (lapic_id() << 12));
    if (is64) {
        pci_write32(d, cap + 8, 0);
        pci_write16(d, cap + 12, vector);
    } else {
        pci_write16(d, cap + 8, vector);
    }
    ctrl &= ~(7 << 4); // one vector
    pci_write16(d, cap + 2, ctrl | 1);
    pci_write16(d, 0x04, pci_read16(d, 0x04) | (1 << 10)); // legacy INTx off
    return true;
}
