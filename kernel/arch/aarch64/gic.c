// The ARM Generic Interrupt Controller, version 2 or 3 (and 4, which is 3
// plus virtual LPIs), as the ACPI MADT describes it. Only the boot CPU takes
// interrupts; every interrupt is Group 1 (non-secure), at one priority.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "mm/mm.h"

// distributor (both versions)
#define GICD_CTLR 0x0000
#define GICD_TYPER 0x0004
#define GICD_IGROUPR 0x0080
#define GICD_ISENABLER 0x0100
#define GICD_ICENABLER 0x0180
#define GICD_ICPENDR 0x0280
#define GICD_IPRIORITYR 0x0400
#define GICD_ITARGETSR 0x0800
#define GICD_ICFGR 0x0C00
#define GICD_IROUTER 0x6000
#define GICD_CTLR_RWP (1u << 31)

// GICv2 CPU interface
#define GICC_CTLR 0x0000
#define GICC_PMR 0x0004
#define GICC_BPR 0x0008
#define GICC_IAR 0x000C
#define GICC_EOIR 0x0010

// GICv3 redistributor: RD_base, then SGI_base 64 KiB on
#define GICR_TYPER 0x0008
#define GICR_WAKER 0x0014
#define GICR_SGI 0x10000

static volatile uint8_t *gicd, *gicc, *gicr; // gicr: this CPU's frame
static int version;

static inline uint32_t rd(volatile uint8_t *b, uint32_t off) { return *(volatile uint32_t *)(b + off); }
static inline void wr(volatile uint8_t *b, uint32_t off, uint32_t v) { *(volatile uint32_t *)(b + off) = v; }

// GICv3 CPU interface system registers (by encoding, for any assembler)
#define ICC_PMR_EL1 "S3_0_C4_C6_0"
#define ICC_IAR1_EL1 "S3_0_C12_C12_0"
#define ICC_EOIR1_EL1 "S3_0_C12_C12_1"
#define ICC_BPR1_EL1 "S3_0_C12_C12_3"
#define ICC_CTLR_EL1 "S3_0_C12_C12_4"
#define ICC_SRE_EL1 "S3_0_C12_C12_5"
#define ICC_IGRPEN1_EL1 "S3_0_C12_C12_7"

static void dist_wait(void) {
    for (int i = 0; i < 1000000 && (rd(gicd, GICD_CTLR) & GICD_CTLR_RWP); i++) cpu_relax();
}

static uint64_t mpidr_affinity(void) {
    uint64_t m;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(m));
    return (m & 0xFFFFFF) | ((m >> 32 & 0xFF) << 32); // aff0-2, aff3
}

static bool v3_find_redistributor(void) {
    volatile uint8_t *base = vmm_map_mmio(acpi.gicr_base, acpi.gicr_length, CACHE_UC);
    uint64_t me = mpidr_affinity();
    uint64_t want = (me & 0xFFFFFF) | ((me >> 32) << 24); // GICR_TYPER[63:32] packs aff3.aff2.aff1.aff0
    for (uint64_t off = 0; off + 0x20000 <= acpi.gicr_length;) {
        uint64_t typer = *(volatile uint64_t *)(base + off + GICR_TYPER);
        if ((typer >> 32) == want) {
            gicr = base + off;
            return true;
        }
        if (typer & (1 << 4)) break;                   // Last
        off += (typer & (1 << 1)) ? 0x40000 : 0x20000; // VLPIS: GICv4 frames are twice the size
    }
    return false;
}

void gic_init(void) {
    version = acpi.gic_version;
    if (!acpi.gicd_base) {
        // no MADT: QEMU virt's addresses (GICv3)
        acpi.gicd_base = 0x08000000;
        acpi.gicr_base = 0x080A0000;
        acpi.gicr_length = 0xF60000;
        version = 3;
    }
    if (!version) version = acpi.gicr_base ? 3 : 2;
    gicd = vmm_map_mmio(acpi.gicd_base, 0x10000, CACHE_UC);
    uint32_t lines = ((rd(gicd, GICD_TYPER) & 0x1F) + 1) * 32;
    if (lines > 1020) lines = 1020;

    // distributor off while the SPIs are set up: all disabled, Group 1, level, middle priority
    wr(gicd, GICD_CTLR, 0);
    dist_wait();
    for (uint32_t i = 32; i < lines; i += 32) {
        wr(gicd, GICD_ICENABLER + i / 8, 0xFFFFFFFF);
        wr(gicd, GICD_ICPENDR + i / 8, 0xFFFFFFFF);
        wr(gicd, GICD_IGROUPR + i / 8, 0xFFFFFFFF);
    }
    for (uint32_t i = 32; i < lines; i += 4) wr(gicd, GICD_IPRIORITYR + i, 0xA0A0A0A0);
    for (uint32_t i = 32; i < lines; i += 16) wr(gicd, GICD_ICFGR + i / 4, 0);

    if (version >= 3) {
        wr(gicd, GICD_CTLR, (1 << 4) | (1 << 1) | (1 << 0)); // ARE_NS, EnableGrp1A, EnableGrp1
        dist_wait();
        if (!acpi.gicr_base || !v3_find_redistributor()) panic("gic: no redistributor for this CPU");
        // wake the redistributor
        wr(gicr, GICR_WAKER, rd(gicr, GICR_WAKER) & ~(1u << 1));
        for (int i = 0; i < 1000000 && (rd(gicr, GICR_WAKER) & (1u << 2)); i++) cpu_relax();
        volatile uint8_t *sgi = gicr + GICR_SGI;
        wr(sgi, GICD_ICENABLER, 0xFFFFFFFF);
        wr(sgi, GICD_ICPENDR, 0xFFFFFFFF);
        wr(sgi, GICD_IGROUPR, 0xFFFFFFFF);
        for (uint32_t i = 0; i < 32; i += 4) wr(sgi, GICD_IPRIORITYR + i, 0xA0A0A0A0);
        // the CPU interface, through system registers
        uint64_t sre;
        __asm__ volatile("mrs %0, " ICC_SRE_EL1 : "=r"(sre));
        __asm__ volatile("msr " ICC_SRE_EL1 ", %0; isb" ::"r"(sre | 1));
        __asm__ volatile("msr " ICC_PMR_EL1 ", %0" ::"r"(0xFFUL));
        __asm__ volatile("msr " ICC_BPR1_EL1 ", %0" ::"r"(0UL));
        __asm__ volatile("msr " ICC_CTLR_EL1 ", %0" ::"r"(0UL)); // EOI drops priority and deactivates
        __asm__ volatile("msr " ICC_IGRPEN1_EL1 ", %0; isb" ::"r"(1UL));
    } else {
        if (!acpi.gicc_base) acpi.gicc_base = 0x08010000;
        gicc = vmm_map_mmio(acpi.gicc_base, 0x2000, CACHE_UC);
        wr(gicd, GICD_ICENABLER, 0xFFFF0000); // PPIs off (SGIs stay as they are)
        for (uint32_t i = 0; i < 32; i += 4) wr(gicd, GICD_IPRIORITYR + i, 0xA0A0A0A0);
        wr(gicd, GICD_CTLR, 3); // both groups on
        wr(gicc, GICC_PMR, 0xF0);
        wr(gicc, GICC_BPR, 0);
        wr(gicc, GICC_CTLR, 3);
    }
    kprintf("gic: GICv%d, %u interrupt lines\n", version, lines);
}

const char *gic_describe(void) { return version >= 3 ? "GICv3" : "GICv2"; }

void gic_enable(uint32_t intid, int edge) {
    if (!gicd) return;
    volatile uint8_t *b = gicd;
    if (intid < 32 && version >= 3) b = gicr + GICR_SGI;
    // trigger: 2 bits per line in ICFGR, bit 1 set = edge
    if (intid >= 16) {
        uint32_t reg = GICD_ICFGR + intid / 16 * 4, shift = (intid % 16) * 2 + 1;
        uint32_t v = rd(b, reg);
        v = edge ? v | (1u << shift) : v & ~(1u << shift);
        wr(b, reg, v);
    }
    if (intid >= 32) {
        if (version >= 3) *(volatile uint64_t *)(gicd + GICD_IROUTER + intid * 8) = mpidr_affinity();
        else *(volatile uint8_t *)(gicd + GICD_ITARGETSR + intid) = 1; // CPU interface 0
    }
    wr(b, GICD_ISENABLER + intid / 32 * 4, 1u << (intid % 32));
}

uint32_t gic_ack(void) {
    if (version >= 3) {
        uint64_t v;
        __asm__ volatile("mrs %0, " ICC_IAR1_EL1 : "=r"(v));
        return (uint32_t)v & 0xFFFFFF;
    }
    return gicc ? rd(gicc, GICC_IAR) & 0x3FF : 1023;
}

void gic_eoi(uint32_t intid) {
    if (version >= 3) __asm__ volatile("msr " ICC_EOIR1_EL1 ", %0" ::"r"((uint64_t)intid));
    else if (gicc) wr(gicc, GICC_EOIR, intid);
}
