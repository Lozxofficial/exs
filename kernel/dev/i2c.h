// I2C host controllers: the Synopsys DesignWare core that Intel (LPSS, "Serial
// IO") and AMD laptops have for their touchpads and touchscreens.
#pragma once
#include <stdint.h>
#include <stdbool.h>

struct pci_dev;

struct i2c_bus {
    volatile uint8_t *regs;
    struct pci_dev *pci; // 0 for a controller found only in ACPI
    uint64_t phys;
    int tx_depth, rx_depth; // FIFO sizes
    uint32_t speed;         // Hz the bus is set up for
    char name[24];          // "00:15.1" or the ACPI name
};

// Finds the DesignWare I2C controllers on PCI (Intel LPSS), powers them up and
// takes them out of reset. Returns how many (at most max).
int i2c_find_pci(struct i2c_bus *out, int max);
// A controller at a known MMIO address (from ACPI); false if there is none.
bool i2c_add_mmio(struct i2c_bus *bus, uint64_t phys, const char *name);
// Sets the bus speed (100 or 400 kHz; anything faster runs at 400).
void i2c_set_speed(struct i2c_bus *bus, uint32_t hz);
// Writes wn bytes to the device at addr, then (after a repeated start) reads rn
// bytes. Returns 0, -ENXIO when nothing answers at addr, or another -errno.
int i2c_transfer(struct i2c_bus *bus, uint16_t addr, const uint8_t *w, int wn, uint8_t *r, int rn);
