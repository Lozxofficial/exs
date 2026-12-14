// CPU temperature for /proc/sensors, read where the processor offers it
// without a driver of its own:
//   Intel: the digital thermal sensor of the core exs runs on (MSR 0x19C) and
//          of the package (MSR 0x1B1), as degrees below TjMax (MSR 0x1A2).
//   AMD family 10h-16h: the northbridge's reported temperature (PCI 0:18.3
//          register 0xA4); family 17h and later: the same register through the
//          SMN index/data pair of the root complex (PCI 0:0.0, 0x60/0x64).
// Both read as Tctl on AMD, the value the fan control uses, which on some
// Ryzen models is offset above the real die temperature.
//
// Nothing is read inside a virtual machine (CPUID's hypervisor bit): KVM and
// QEMU do not emulate these MSRs, and reading one would fault.
//
// The file has one "key: value" per line, temperatures in whole degrees C:
//   source: intel-dts | amd-tctl | none
//   core: 54          (intel)       tctl: 61   (amd)
//   package: 57       (intel, when the package sensor exists)
//   tjmax: 100        (intel)
//   throttling: yes|no (intel: the thermal status bit is set right now)
//   cpus: 8           (logical processors the firmware lists; exs uses one)
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "arch/cpu.h"
#include "dev/pci.h"
#include "lib/spinlock.h"
#include "arch/sensors.h"

static void cpuid2(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}

static struct pci_dev *pci_at(int bus, int slot, int func) {
    for (struct pci_dev *d = pci_list(); d; d = d->next)
        if (d->bus == bus && d->slot == slot && d->func == func) return d;
    return 0;
}

static int intel(char *buf, int size) {
    uint32_t r[4];
    cpuid2(0, r);
    if (r[0] < 6) return 0;
    cpuid2(1, r);
    uint32_t family = (r[0] >> 8) & 0xF, model = ((r[0] >> 4) & 0xF) | ((r[0] >> 12) & 0xF0);
    cpuid2(6, r);
    if (!(r[0] & 1)) return 0; // no digital thermal sensor
    bool pkg = r[0] & (1 << 6);
    // TEMPERATURE_TARGET exists from Nehalem on; older parts are 100 C or so
    int tjmax = 100;
    if (family == 6 && model >= 0x1A) {
        int t = (int)((rdmsr(0x1A2) >> 16) & 0xFF);
        if (t >= 70 && t <= 125) tjmax = t;
    }
    uint64_t s = rdmsr(0x19C);
    if (!(s & (1u << 31))) return 0; // reading not valid
    int n = snprintf(buf, size, "source: intel-dts\ncore: %d\n", tjmax - (int)((s >> 16) & 0x7F));
    if (pkg) n += snprintf(buf + n, size - n, "package: %d\n", tjmax - (int)((rdmsr(0x1B1) >> 16) & 0x7F));
    n += snprintf(buf + n, size - n, "tjmax: %d\nthrottling: %s\n", tjmax, (s & 1) ? "yes" : "no");
    return n;
}

static int amd(char *buf, int size) {
    uint32_t r[4];
    cpuid2(1, r);
    uint32_t family = (r[0] >> 8) & 0xF;
    if (family == 0xF) family += (r[0] >> 20) & 0xFF;
    uint32_t reg;
    if (family >= 0x10 && family <= 0x16) {
        struct pci_dev *nb = pci_at(0, 0x18, 3);
        if (!nb || nb->vendor != 0x1022) return 0;
        reg = pci_read32(nb, 0xA4);
    } else if (family >= 0x17) {
        struct pci_dev *root = pci_at(0, 0, 0);
        if (!root || root->vendor != 0x1022) return 0;
        uint64_t fl = irq_save();
        pci_write32(root, 0x60, 0x00059800); // SMN: THM_TCON_CUR_TMP
        reg = pci_read32(root, 0x64);
        irq_restore(fl);
    } else {
        return 0;
    }
    int milli = (int)((reg >> 21) * 125); // 0.125 C steps
    if (family >= 0x17 && (reg & (1 << 19))) milli -= 49000; // the -49..206 C range
    return snprintf(buf, size, "source: amd-tctl\ntctl: %d\n", milli / 1000);
}

int sensors_report(char *buf, int size) {
    uint32_t r[4];
    char vendor[13] = {0};
    cpuid2(0, r);
    memcpy(vendor, &r[1], 4), memcpy(vendor + 4, &r[3], 4), memcpy(vendor + 8, &r[2], 4);
    cpuid2(1, r);
    bool vm = r[2] & (1u << 31);
    int n = 0;
    if (!vm && !strcmp(vendor, "GenuineIntel")) n = intel(buf, size);
    else if (!vm && !strcmp(vendor, "AuthenticAMD")) n = amd(buf, size);
    if (!n) n = snprintf(buf, size, "source: none\n");
    n += snprintf(buf + n, size - n, "cpus: %d\n", acpi.ncpus > 0 ? acpi.ncpus : 1);
    return n;
}
