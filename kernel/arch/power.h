// Turning the machine off, restarting it and halting it, on real PCs and in VMs.
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum power_action { POWER_HALT, POWER_OFF, POWER_REBOOT };

// Reads the FADT and finds \_S5 in the DSDT/SSDTs. After acpi_init. efi_rt_phys
// is the UEFI runtime services table (0 when started by the BIOS loader),
// phys_top the end of the direct map.
void power_init(uint64_t efi_rt_phys, uint64_t phys_top);

// Flushes and parks every disk, then does `a`. Does not return.
__attribute__((__noreturn__)) void power_do(enum power_action a);

// What power_init found, for /proc/power: one "key: value" line each.
int power_describe(char *buf, int cap);

// Finds Name(\_S5, Package(){SLP_TYPa, SLP_TYPb, ...}) in a DSDT or SSDT of
// len bytes (header included) and gives its first two values (acpi_s5.c).
bool acpi_s5_parse(const uint8_t *block, uint32_t len, uint8_t *slp_typa, uint8_t *slp_typb);
