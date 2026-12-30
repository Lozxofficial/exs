// ACPI: walks RSDP -> XSDT (or RSDT) and reads the MADT and MCFG.
#include "kernel.h"
#include "arch/acpi.h"
#include "mm/mm.h"

struct __attribute__((packed)) rsdp {
    char sig[8];
    uint8_t checksum;
    char oem[6];
    uint8_t revision;
    uint32_t rsdt;
    uint32_t length;
    uint64_t xsdt;
    uint8_t ext_checksum;
    uint8_t _r[3];
};

struct __attribute__((packed)) sdt_header {
    char sig[4];
    uint32_t length;
    uint8_t revision, checksum;
    char oem[6], oem_table[8];
    uint32_t oem_rev, creator, creator_rev;
};

struct __attribute__((packed)) madt {
    struct sdt_header h;
    uint32_t lapic_addr;
    uint32_t flags;
    uint8_t entries[];
};

struct __attribute__((packed)) mcfg {
    struct sdt_header h;
    uint64_t _r;
    struct __attribute__((packed)) {
        uint64_t base;
        uint16_t segment;
        uint8_t bus_start, bus_end;
        uint32_t _r;
    } alloc[];
};

struct acpi_info acpi;
static struct sdt_header *root;
static bool use_xsdt;

static bool checksum_ok(const void *p, uint64_t len) {
    uint8_t sum = 0;
    for (uint64_t i = 0; i < len; i++) sum += ((const uint8_t *)p)[i];
    return sum == 0;
}

void *acpi_find_table(const char *sig) { return acpi_find_table_nth(sig, 0); }

void *acpi_find_table_nth(const char *sig, int nth) {
    if (!root) return 0;
    uint64_t n = (root->length - sizeof(*root)) / (use_xsdt ? 8 : 4);
    for (uint64_t i = 0; i < n; i++) {
        uint64_t phys = use_xsdt ? ((uint64_t *)(root + 1))[i] : ((uint32_t *)(root + 1))[i];
        struct sdt_header *h = P2V(phys);
        if (!memcmp(h->sig, sig, 4) && checksum_ok(h, h->length) && nth-- == 0) return h;
    }
    return 0;
}

static void parse_madt(void) {
    struct madt *m = acpi_find_table("APIC");
    if (!m) return;
    acpi.lapic_addr = m->lapic_addr;
    for (uint8_t *e = m->entries; e < (uint8_t *)m + m->h.length; e += e[1]) {
        if (e[1] < 2) break;
        switch (e[0]) {
        case 0: // processor local APIC: [2]=processor id, [3]=apic id, [4..7]=flags
            if ((*(uint32_t *)(e + 4) & 3) && acpi.ncpus < MAX_CPUS) acpi.cpu_apic_ids[acpi.ncpus++] = e[3];
            break;
        case 1: // IOAPIC
            if (acpi.nioapics < MAX_IOAPICS)
                acpi.ioapics[acpi.nioapics++] = (struct ioapic_info){
                    .id = e[2], .addr = *(uint32_t *)(e + 4), .gsi_base = *(uint32_t *)(e + 8)};
            break;
        case 2: // interrupt source override
            if (acpi.noverrides < MAX_OVERRIDES)
                acpi.overrides[acpi.noverrides++] = (struct irq_override){
                    .isa_irq = e[3], .gsi = *(uint32_t *)(e + 4), .flags = *(uint16_t *)(e + 8)};
            break;
        case 5: // 64-bit local APIC address override
            acpi.lapic_addr = *(uint64_t *)(e + 4);
            break;
        case 0x0B: // GIC CPU interface (ARM): [12..15]=flags, [32..39]=GICv2 base, [68..75]=MPIDR
            if (*(uint32_t *)(e + 12) & 1) {
                if (acpi.ncpus < MAX_CPUS) acpi.cpu_apic_ids[acpi.ncpus++] = *(uint8_t *)(e + 68);
                if (!acpi.gicc_base) acpi.gicc_base = *(uint64_t *)(e + 32);
            }
            break;
        case 0x0C: // GIC distributor: [8..15]=base, [20]=version
            acpi.gicd_base = *(uint64_t *)(e + 8);
            acpi.gic_version = e[20];
            break;
        case 0x0E: // GICv3 redistributor range: [4..11]=base, [12..15]=length
            if (!acpi.gicr_base) {
                acpi.gicr_base = *(uint64_t *)(e + 4);
                acpi.gicr_length = *(uint32_t *)(e + 12);
            }
            break;
        }
    }
}

static void parse_fadt_arm(void) {
    const uint8_t *fadt = acpi_find_table("FACP");
    if (fadt && ((const struct sdt_header *)fadt)->length >= 131)
        acpi.psci_hvc = *(const uint16_t *)(fadt + 129) & 2; // ARM_BOOT_ARCH: PSCI_USE_HVC
}

static void parse_mcfg(void) {
    struct mcfg *m = acpi_find_table("MCFG");
    if (!m) return;
    int n = (m->h.length - sizeof(*m)) / sizeof(m->alloc[0]);
    for (int i = 0; i < n; i++)
        if (m->alloc[i].segment == 0) {
            acpi.ecam_base = m->alloc[i].base;
            acpi.ecam_bus_start = m->alloc[i].bus_start;
            acpi.ecam_bus_end = m->alloc[i].bus_end;
        }
}

static bool table_contains(const struct sdt_header *h, const void *needle, uint64_t n) {
    const uint8_t *p = (const uint8_t *)h;
    for (uint64_t i = sizeof(*h); i + n <= h->length; i++)
        if (!memcmp(p + i, needle, n)) return true;
    return false;
}

const uint8_t *acpi_aml_block(int i, uint32_t *len) {
    if (!root) return 0;
    struct sdt_header *h = 0;
    if (i == 0) {
        const uint8_t *fadt = acpi_find_table("FACP");
        if (!fadt) return 0;
        uint32_t flen = ((const struct sdt_header *)fadt)->length;
        uint64_t dsdt = flen >= 148 ? *(const uint64_t *)(fadt + 140) : 0; // X_DSDT
        if (!dsdt) dsdt = *(const uint32_t *)(fadt + 40);
        if (!dsdt) return 0;
        h = P2V(dsdt);
    } else {
        h = acpi_find_table_nth("SSDT", i - 1);
    }
    if (!h) return 0;
    *len = h->length;
    return (const uint8_t *)h;
}

bool acpi_aml_contains(const void *needle, uint64_t n) {
    if (!root) return false;
    const uint8_t *fadt = acpi_find_table("FACP");
    if (fadt) {
        uint32_t len = ((const struct sdt_header *)fadt)->length;
        uint64_t dsdt = len >= 148 ? *(const uint64_t *)(fadt + 140) : 0; // X_DSDT
        if (!dsdt) dsdt = *(const uint32_t *)(fadt + 40);
        if (dsdt && table_contains(P2V(dsdt), needle, n)) return true;
    }
    uint64_t count = (root->length - sizeof(*root)) / (use_xsdt ? 8 : 4);
    for (uint64_t i = 0; i < count; i++) {
        uint64_t phys = use_xsdt ? ((uint64_t *)(root + 1))[i] : ((uint32_t *)(root + 1))[i];
        struct sdt_header *h = P2V(phys);
        if (!memcmp(h->sig, "SSDT", 4) && table_contains(h, needle, n)) return true;
    }
    return false;
}

void acpi_init(uint64_t rsdp_phys) {
    if (!rsdp_phys) {
        kprintf("acpi: no RSDP from firmware\n");
        return;
    }
    struct rsdp *r = P2V(rsdp_phys);
    if (memcmp(r->sig, "RSD PTR ", 8) || !checksum_ok(r, 20)) {
        kprintf("acpi: bad RSDP\n");
        return;
    }
    use_xsdt = r->revision >= 2 && r->xsdt;
    root = P2V(use_xsdt ? r->xsdt : r->rsdt);
    if (!checksum_ok(root, root->length)) {
        kprintf("acpi: bad %s checksum\n", use_xsdt ? "XSDT" : "RSDT");
        root = 0;
        return;
    }
    acpi.present = true;
    memcpy(acpi.oem, r->oem, 6);
    parse_madt();
    parse_mcfg();
    parse_fadt_arm();
#if defined(__aarch64__)
    kprintf("acpi: %d CPU%s, GICv%d, PCIe ECAM %s\n", acpi.ncpus, acpi.ncpus == 1 ? "" : "s", acpi.gic_version,
            acpi.ecam_base ? "yes" : "no");
#else
    kprintf("acpi: %d CPU%s, %d IOAPIC%s, PCIe ECAM %s\n", acpi.ncpus, acpi.ncpus == 1 ? "" : "s",
            acpi.nioapics, acpi.nioapics == 1 ? "" : "s", acpi.ecam_base ? "yes" : "no");
#endif
}
