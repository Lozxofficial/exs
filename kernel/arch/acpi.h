// ACPI table discovery: just enough to find interrupt controllers and PCIe.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define MAX_IOAPICS 8
#define MAX_CPUS 64
#define MAX_OVERRIDES 16

struct ioapic_info {
    uint8_t id;
    uint32_t addr;
    uint32_t gsi_base;
};

// An ISA IRQ that is wired to a different GSI or with non-default polarity.
struct irq_override {
    uint8_t isa_irq;
    uint32_t gsi;
    uint16_t flags; // MPS INTI flags: bits 0-1 polarity, 2-3 trigger mode
};

struct acpi_info {
    bool present;
    uint64_t lapic_addr;
    int ncpus;
    uint8_t cpu_apic_ids[MAX_CPUS];
    int nioapics;
    struct ioapic_info ioapics[MAX_IOAPICS];
    int noverrides;
    struct irq_override overrides[MAX_OVERRIDES];
    uint64_t ecam_base; // PCIe config space for segment 0, 0 if none
    uint8_t ecam_bus_start, ecam_bus_end;
    // ARM (MADT GIC entries and the FADT's ARM boot flags)
    uint64_t gicd_base;  // GIC distributor
    uint64_t gicr_base;  // GICv3 redistributors (the first range)
    uint32_t gicr_length;
    uint64_t gicc_base;  // GICv2 CPU interface
    uint8_t gic_version; // from the distributor entry: 2, 3 or 4 (0: not given)
    bool psci_hvc;       // PSCI is called with HVC, not SMC
    char oem[7];         // the RSDP's OEM id ("BOCHS " under QEMU)
};

extern struct acpi_info acpi;

void acpi_init(uint64_t rsdp_phys);
// Find a table by signature ("APIC", "MCFG", "FACP", ...); returns its HHDM address.
void *acpi_find_table(const char *sig);
// The nth table with that signature (there can be several SSDTs), from 0.
void *acpi_find_table_nth(const char *sig, int nth);
// True if the DSDT or an SSDT has these bytes (a crude look for a device id
// without interpreting AML).
bool acpi_aml_contains(const void *needle, uint64_t n);

// An I2C HID device (touchpad, touchscreen) found in AML (acpi_i2c.c).
struct acpi_i2c_dev {
    char device[5];     // its ACPI name, such as "TPD0"
    char hid[10];       // its _HID string when it is a constant ("SYNA2393"), else empty
    char controller[5]; // the I2C controller's name from the descriptor ("I2C1")
    uint16_t addr;      // 7-bit address; 0xFFFF if no descriptor was found
    bool ten_bit;
    uint32_t speed;     // Hz
    int hid_register;   // register of the HID descriptor from _DSM, -1 if not a constant
};
// Collects the I2C HID devices of one definition block (DSDT or SSDT), one
// entry per I2C descriptor found in each. Returns how many.
int acpi_i2c_hid_scan(const uint8_t *block, uint32_t len, struct acpi_i2c_dev *out, int max);
// The _ADR of the device with this (4-character) name in a definition block.
bool acpi_device_adr(const uint8_t *block, uint32_t len, const char *name, uint32_t *adr);
// The base of the first Memory32Fixed descriptor directly in that device (a
// controller in "ACPI mode", not on PCI); a zero base (filled in at run time) is not taken.
bool acpi_device_mmio(const uint8_t *block, uint32_t len, const char *name, uint64_t *base);
// The DSDT (i = 0) and SSDTs (i = 1, 2, ...); 0 past the last.
const uint8_t *acpi_aml_block(int i, uint32_t *len);
