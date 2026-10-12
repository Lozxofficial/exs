// PCI bus enumeration and configuration.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "arch.h"

struct pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if;
    uint8_t irq_line;
    struct pci_dev *next;
};

void pci_init(void);
struct pci_dev *pci_list(void);
// Next device after `from` (0 = start) with the given class/subclass/prog_if (-1 = any).
struct pci_dev *pci_find_class(struct pci_dev *from, int class_code, int subclass, int prog_if);

uint32_t pci_read32(struct pci_dev *d, uint8_t off);
void pci_write32(struct pci_dev *d, uint8_t off, uint32_t v);
uint16_t pci_read16(struct pci_dev *d, uint8_t off);
void pci_write16(struct pci_dev *d, uint8_t off, uint16_t v);

// Physical address of a memory BAR (handles 64-bit BARs), 0 if it is not one.
uint64_t pci_bar(struct pci_dev *d, int bar, uint64_t *size);
void pci_enable(struct pci_dev *d); // memory space + bus mastering
uint8_t pci_find_cap(struct pci_dev *d, uint8_t cap_id);
// Point the device's MSI at `vector` on this CPU; false if it has no MSI.
bool pci_enable_msi(struct pci_dev *d, uint8_t vector);
