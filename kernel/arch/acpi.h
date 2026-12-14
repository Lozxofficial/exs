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
