// Local APIC and IOAPIC.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "arch/apic.h"
#include "arch/cpu.h"
#include "mm/mm.h"

#define LAPIC_ID 0x020
#define LAPIC_TPR 0x080
#define LAPIC_EOI 0x0B0
#define LAPIC_SVR 0x0F0
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_TIMER_INIT 0x380
#define LAPIC_TIMER_CUR 0x390
#define LAPIC_TIMER_DIV 0x3E0
#define LVT_MASKED (1 << 16)
#define LVT_PERIODIC (1 << 17)

#define IOAPIC_REGSEL 0x00
#define IOAPIC_WIN 0x10
#define IOAPIC_VER 0x01
#define IOAPIC_REDTBL(n) (0x10 + 2 * (n))

static volatile uint32_t *lapic;
static bool active;

struct ioapic {
    volatile uint32_t *mmio;
    uint32_t gsi_base, count;
};
static struct ioapic ioapics[MAX_IOAPICS];
static int nioapics;

static inline uint32_t lapic_read(uint32_t reg) { return lapic[reg / 4]; }
static inline void lapic_write(uint32_t reg, uint32_t v) {
    lapic[reg / 4] = v;
    (void)lapic[LAPIC_ID / 4]; // make sure the write has landed
}

static uint32_t ioapic_read(struct ioapic *io, uint32_t reg) {
    io->mmio[IOAPIC_REGSEL / 4] = reg;
    return io->mmio[IOAPIC_WIN / 4];
}

static void ioapic_write(struct ioapic *io, uint32_t reg, uint32_t v) {
    io->mmio[IOAPIC_REGSEL / 4] = reg;
    io->mmio[IOAPIC_WIN / 4] = v;
}

bool apic_active(void) { return active; }
void lapic_eoi(void) { lapic_write(LAPIC_EOI, 0); }
uint32_t lapic_id(void) { return lapic_read(LAPIC_ID) >> 24; }

bool apic_init(void) {
    if (!acpi.present || !acpi.lapic_addr || !acpi.nioapics) return false;

    pic_disable();
    lapic = vmm_map_mmio(acpi.lapic_addr, PAGE_SIZE, CACHE_UC);
    wrmsr(0x1B, rdmsr(0x1B) | (1 << 11)); // IA32_APIC_BASE: global enable
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_SVR, 0x100 | VEC_SPURIOUS); // software enable

    for (int i = 0; i < acpi.nioapics; i++) {
        struct ioapic *io = &ioapics[nioapics++];
        io->mmio = vmm_map_mmio(acpi.ioapics[i].addr, PAGE_SIZE, CACHE_UC);
        io->gsi_base = acpi.ioapics[i].gsi_base;
        io->count = ((ioapic_read(io, IOAPIC_VER) >> 16) & 0xFF) + 1;
        for (uint32_t n = 0; n < io->count; n++) ioapic_write(io, IOAPIC_REDTBL(n), LVT_MASKED);
    }
    active = true;
    kprintf("apic: local APIC %u, %d IOAPIC%s\n", lapic_id(), nioapics, nioapics == 1 ? "" : "s");
    return true;
}

void ioapic_route_isa(int irq, uint8_t vector) {
    uint32_t gsi = irq;
    uint16_t flags = 0;
    for (int i = 0; i < acpi.noverrides; i++)
        if (acpi.overrides[i].isa_irq == irq) {
            gsi = acpi.overrides[i].gsi;
            flags = acpi.overrides[i].flags;
        }
    for (int i = 0; i < nioapics; i++) {
        struct ioapic *io = &ioapics[i];
        if (gsi < io->gsi_base || gsi >= io->gsi_base + io->count) continue;
        uint32_t low = vector;
        if ((flags & 3) == 3) low |= 1 << 13;        // active low
        if (((flags >> 2) & 3) == 3) low |= 1 << 15; // level triggered
        uint32_t n = gsi - io->gsi_base;
        ioapic_write(io, IOAPIC_REDTBL(n) + 1, lapic_id() << 24);
        ioapic_write(io, IOAPIC_REDTBL(n), low);
        return;
    }
    kprintf("apic: no IOAPIC handles GSI %u (ISA IRQ %d)\n", gsi, irq);
}

void lapic_timer_start(uint32_t hz, uint8_t vector) {
    // Count how far the timer runs in 10 ms, measured with the PIT.
    lapic_write(LAPIC_TIMER_DIV, 0x3); // divide by 16
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
    lapic_write(LAPIC_TIMER_INIT, 0xFFFFFFFF);
    pit_wait_us(10000);
    uint32_t per_10ms = 0xFFFFFFFF - lapic_read(LAPIC_TIMER_CUR);
    uint32_t initial = per_10ms * 100 / hz;

    lapic_write(LAPIC_LVT_TIMER, vector | LVT_PERIODIC);
    lapic_write(LAPIC_TIMER_INIT, initial);
    kprintf("apic: timer %u counts per tick (bus ~%u MHz)\n", initial, per_10ms * 16 / 10000);
}
