// Turning the machine off and restarting it on ARM: PSCI (the firmware's
// Power State Coordination Interface), called with HVC or SMC as the ACPI
// FADT says.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "arch/power.h"
#include "dev/block.h"

#define PSCI_VERSION 0x84000000
#define PSCI_SYSTEM_OFF 0x84000008
#define PSCI_SYSTEM_RESET 0x84000009

static bool use_hvc;
static uint32_t psci_version;

static uint64_t psci_call(uint64_t fn) {
    register uint64_t x0 __asm__("x0") = fn;
    if (use_hvc) __asm__ volatile("hvc #0" : "+r"(x0)::"x1", "x2", "x3", "memory");
    else __asm__ volatile("smc #0" : "+r"(x0)::"x1", "x2", "x3", "memory");
    return x0;
}

void power_init(uint64_t efi_rt_phys, uint64_t phys_top) {
    (void)efi_rt_phys, (void)phys_top;
    // Without ACPI, assume QEMU virt without EL2 (HVC); with it, the FADT decides.
    use_hvc = acpi.present ? acpi.psci_hvc : true;
    psci_version = (uint32_t)psci_call(PSCI_VERSION);
    kprintf("power: PSCI %u.%u over %s\n", psci_version >> 16, psci_version & 0xFFFF, use_hvc ? "HVC" : "SMC");
}

int power_describe(char *buf, int cap) {
    return snprintf(buf, cap, "method: PSCI %u.%u (%s)\noff: PSCI SYSTEM_OFF\nreset: PSCI SYSTEM_RESET\n",
                    psci_version >> 16, psci_version & 0xFFFF, use_hvc ? "hvc" : "smc");
}

__attribute__((__noreturn__)) void power_do(enum power_action a) {
    irq_disable();
    // Data the drives still hold in their own caches goes to the media, and
    // NVMe drives get their shutdown notification (no "unsafe shutdown").
    block_shutdown_all(a == POWER_OFF);
    if (a == POWER_HALT) {
        kprintf("power: system halted\n");
        halt_forever();
    }
    if (a == POWER_OFF) {
        kprintf("power: turning off (PSCI)\n");
        psci_call(PSCI_SYSTEM_OFF);
        kprintf("power: could not turn the computer off; it is now safe to turn it off with its power button\n");
        halt_forever();
    }
    kprintf("power: restarting (PSCI)\n");
    psci_call(PSCI_SYSTEM_RESET);
    kprintf("power: could not restart\n");
    halt_forever();
}
