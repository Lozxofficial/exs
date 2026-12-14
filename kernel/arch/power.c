// Power off, restart and halt.
//
// Power off is ACPI sleep state S5: the FADT says where the PM1 control
// registers are (or, on hardware-reduced ACPI, the sleep control register)
// and the \_S5 package in the DSDT or an SSDT gives the SLP_TYP values to
// write there. There is no AML interpreter, so \_S5 is found by its bytes
// (NameOp "_S5_" PackageOp ...), which is how firmware writes it in practice;
// \_PTS and \_TTS are not run. If that does not turn the machine off, UEFI's
// ResetSystem(EfiResetShutdown) is tried, then the ports QEMU, Bochs and
// VirtualBox use (only under a hypervisor), and last the CPU is halted with a
// message to press the power button.
//
// Restart tries the FADT's reset register, ResetSystem(EfiResetCold), the
// keyboard controller's reset line (0xFE to port 0x64), the PCI reset control
// register (0xCF9) and last a triple fault, which every x86 turns into a reset.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "arch/power.h"
#include "dev/block.h"
#include "mm/mm.h"

static inline void outw(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint16_t inw(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void outl(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint32_t inl(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

// Port 0x80 writes take about a microsecond on PCs; no timer is needed, so
// this works with interrupts off and whatever state the timers are in.
static void delay_ms(int ms) {
    for (int i = 0; i < ms * 1000; i++) io_wait();
}

// --- ACPI generic addresses -------------------------------------------------------

struct __attribute__((packed)) gas {
    uint8_t space; // 0 memory, 1 I/O port, 2 PCI configuration space
    uint8_t bit_width, bit_offset, access_size;
    uint64_t addr;
};

#define GAS_MEM 0
#define GAS_IO  1
#define GAS_PCI 2

static bool gas_valid(const struct gas *g) {
    return g->addr && (g->space == GAS_MEM || g->space == GAS_IO || g->space == GAS_PCI);
}

// The access width in bytes: access_size if given (1..4 = 8..64 bits), else bit_width.
static int gas_bytes(const struct gas *g, int dflt) {
    if (g->access_size >= 1 && g->access_size <= 3) return 1 << (g->access_size - 1);
    if (g->bit_width == 8 || g->bit_width == 16 || g->bit_width == 32) return g->bit_width / 8;
    return dflt;
}

static void pci_cfg_write8(uint64_t a, uint8_t v) {
    // a: device in bits 32-47, function in 16-31, register in 0-15, on bus 0
    uint32_t dev = (a >> 32) & 0x1F, fn = (a >> 16) & 7, reg = a & 0xFF;
    outl(0xCF8, 0x80000000u | dev << 11 | fn << 8 | (reg & 0xFC));
    outb(0xCFC + (reg & 3), v);
}

static uint32_t gas_read(const struct gas *g, int dflt) {
    int n = gas_bytes(g, dflt);
    if (g->space == GAS_IO) return n == 1 ? inb(g->addr) : n == 2 ? inw(g->addr) : inl(g->addr);
    if (g->space == GAS_MEM) {
        volatile void *p = vmm_map_mmio(g->addr & ~0xFFFULL, PAGE_SIZE, CACHE_UC);
        if (!p) return 0;
        p = (volatile uint8_t *)p + (g->addr & 0xFFF);
        return n == 1 ? *(volatile uint8_t *)p : n == 2 ? *(volatile uint16_t *)p : *(volatile uint32_t *)p;
    }
    return 0;
}

static void gas_write(const struct gas *g, int dflt, uint32_t v) {
    int n = gas_bytes(g, dflt);
    if (g->space == GAS_IO) {
        if (n == 1) outb(g->addr, v);
        else if (n == 2) outw(g->addr, v);
        else outl(g->addr, v);
    } else if (g->space == GAS_MEM) {
        volatile void *p = vmm_map_mmio(g->addr & ~0xFFFULL, PAGE_SIZE, CACHE_UC);
        if (!p) return;
        p = (volatile uint8_t *)p + (g->addr & 0xFFF);
        if (n == 1) *(volatile uint8_t *)p = v;
        else if (n == 2) *(volatile uint16_t *)p = v;
        else *(volatile uint32_t *)p = v;
    } else if (g->space == GAS_PCI) {
        pci_cfg_write8(g->addr, v);
    }
}

// A register from the FADT: the 64-bit generic address if there is one, else
// the old 32-bit I/O port.
static struct gas reg_from(const uint8_t *fadt, uint32_t len, int port_off, int x_off, int width) {
    struct gas g = {0};
    if (x_off && len >= (uint32_t)x_off + 12) memcpy(&g, fadt + x_off, 12);
    if (!gas_valid(&g)) {
        g = (struct gas){.space = GAS_IO, .bit_width = width * 8, .addr = 0};
        if (len >= (uint32_t)port_off + 4) g.addr = *(const uint32_t *)(fadt + port_off);
    }
    if (g.space == GAS_IO && g.addr > 0xFFFF) g.addr = 0;
    return g;
}

// --- what the firmware told us --------------------------------------------------

#define FADT_RESET_REG_SUP (1u << 10)
#define FADT_HW_REDUCED    (1u << 20)
#define BOOT_ARCH_8042     (1u << 1)

#define PM1_SCI_EN   (1u << 0)
#define PM1_SLP_TYP  (7u << 10)
#define PM1_SLP_EN   (1u << 13)
#define PM1_STS_ALL  0x8731 // the fixed status bits: timer, bus master, global lock, buttons, RTC, wake

static struct {
    bool fadt;
    bool hw_reduced;
    uint32_t smi_cmd;
    uint8_t acpi_enable;
    struct gas pm1a_evt, pm1b_evt, pm1a_cnt, pm1b_cnt, sleep_ctl, reset;
    uint8_t reset_value;
    bool reset_ok;
    uint16_t gpe_port[2];
    uint8_t gpe_len[2];
    bool kbc; // 8042 keyboard controller present (or not ruled out)
    bool s5;
    uint8_t slp_typa, slp_typb;
    uint64_t efi_rt; // UEFI runtime services table, physical
    uint64_t phys_top;
    bool hypervisor;
} pw;

static bool find_s5(const uint8_t *t) {
    return t && acpi_s5_parse(t, *(const uint32_t *)(t + 4), &pw.slp_typa, &pw.slp_typb);
}

void power_init(uint64_t efi_rt_phys, uint64_t phys_top) {
    uint32_t r[4];
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(1), "c"(0));
    pw.hypervisor = r[2] & (1u << 31);
    pw.efi_rt = efi_rt_phys;
    pw.phys_top = phys_top;
    pw.kbc = true;

    const uint8_t *f = acpi_find_table("FACP");
    if (!f) {
        kprintf("power: no FADT; power off and restart use the fallbacks\n");
        return;
    }
    uint32_t len = *(const uint32_t *)(f + 4);
    uint8_t rev = f[8];
    pw.fadt = true;
    uint32_t flags = len >= 116 ? *(const uint32_t *)(f + 112) : 0;
    pw.hw_reduced = (flags & FADT_HW_REDUCED) && len >= 268;
    pw.smi_cmd = *(const uint32_t *)(f + 48);
    pw.acpi_enable = f[52];
    pw.pm1a_evt = reg_from(f, len, 56, 148, 2);
    pw.pm1b_evt = reg_from(f, len, 60, 160, 2);
    pw.pm1a_cnt = reg_from(f, len, 64, 172, 2);
    pw.pm1b_cnt = reg_from(f, len, 68, 184, 2);
    if (pw.hw_reduced) memcpy(&pw.sleep_ctl, f + 244, 12);
    for (int i = 0; i < 2; i++) {
        pw.gpe_port[i] = *(const uint32_t *)(f + 80 + 4 * i);
        pw.gpe_len[i] = f[92 + i];
    }
    if (rev >= 2 && len >= 129 && (flags & FADT_RESET_REG_SUP)) {
        memcpy(&pw.reset, f + 116, 12);
        pw.reset_value = f[128];
        pw.reset_ok = gas_valid(&pw.reset);
    }
    // IAPC_BOOT_ARCH says whether there is an 8042; revision 1 tables leave it 0.
    if (rev >= 3 && len >= 111) pw.kbc = *(const uint16_t *)(f + 109) & BOOT_ARCH_8042;

    uint64_t dsdt = len >= 148 ? *(const uint64_t *)(f + 140) : 0;
    if (!dsdt) dsdt = *(const uint32_t *)(f + 40);
    pw.s5 = dsdt && find_s5(P2V(dsdt));
    for (int i = 0; !pw.s5; i++) {
        const uint8_t *ssdt = acpi_find_table_nth("SSDT", i);
        if (!ssdt) break;
        pw.s5 = find_s5(ssdt);
    }
    kprintf("power: ACPI S5 %s, reset register %s, %s, UEFI runtime %s\n",
            pw.s5 ? "found" : "not found", pw.reset_ok ? "yes" : "no", pw.hw_reduced ? "hardware-reduced" : "PM1 control",
            pw.efi_rt ? "yes" : "no");
}

int power_describe(char *buf, int cap) {
    return snprintf(buf, cap,
                    "fadt: %s\nmodel: %s\ns5: %s\nslp_typ: %u %u\npm1a_cnt: %s 0x%llx\npm1b_cnt: %s 0x%llx\n"
                    "reset_register: %s 0x%llx = 0x%02x\nkeyboard_controller: %s\nuefi_runtime: %s\nhypervisor: %s\n",
                    pw.fadt ? "yes" : "no", pw.hw_reduced ? "hardware-reduced" : "pm1",
                    pw.s5 ? "yes" : "no", pw.slp_typa, pw.slp_typb,
                    pw.pm1a_cnt.space == GAS_MEM ? "mem" : "io", (unsigned long long)pw.pm1a_cnt.addr,
                    pw.pm1b_cnt.space == GAS_MEM ? "mem" : "io", (unsigned long long)pw.pm1b_cnt.addr,
                    !pw.reset_ok ? "none" : pw.reset.space == GAS_MEM ? "mem" : pw.reset.space == GAS_IO ? "io" : "pci",
                    (unsigned long long)pw.reset.addr, pw.reset_value, pw.kbc ? "yes" : "no", pw.efi_rt ? "yes" : "no",
                    pw.hypervisor ? "yes" : "no");
}

// --- the ways out --------------------------------------------------------------------

// ACPI must be in ACPI mode (SCI_EN) for SLP_EN to mean anything on many
// chipsets: firmware that boots in legacy mode switches when ACPI_ENABLE is
// written to the SMI command port.
static void acpi_enable_mode(void) {
    if (pw.hw_reduced || !pw.pm1a_cnt.addr) return;
    if (gas_read(&pw.pm1a_cnt, 2) & PM1_SCI_EN) return;
    if (!pw.smi_cmd || !pw.acpi_enable || pw.smi_cmd > 0xFFFF) return;
    outb(pw.smi_cmd, pw.acpi_enable);
    for (int i = 0; i < 300 && !(gas_read(&pw.pm1a_cnt, 2) & PM1_SCI_EN); i++) delay_ms(10);
}

static void acpi_s5(void) {
    if (!pw.s5) return;
    kprintf("power: turning off (ACPI S5)\n");
    if (pw.hw_reduced) {
        if (!gas_valid(&pw.sleep_ctl)) return;
        gas_write(&pw.sleep_ctl, 1, (pw.slp_typa & 7) << 2 | 1 << 5); // SLP_TYP, SLP_EN
        delay_ms(3000);
        return;
    }
    if (!pw.pm1a_cnt.addr) return;
    acpi_enable_mode();
    // No wake-up from a stale status bit or an enabled GPE: clear and disable them.
    if (pw.pm1a_evt.addr) gas_write(&pw.pm1a_evt, 2, PM1_STS_ALL);
    if (pw.pm1b_evt.addr) gas_write(&pw.pm1b_evt, 2, PM1_STS_ALL);
    for (int b = 0; b < 2; b++) {
        int half = pw.gpe_len[b] / 2;
        if (!pw.gpe_port[b] || pw.gpe_port[b] > 0xFFFF) continue;
        for (int i = 0; i < half; i++) {
            outb(pw.gpe_port[b] + half + i, 0);  // enable bits off
            outb(pw.gpe_port[b] + i, 0xFF);      // status bits cleared
        }
    }
    // SLP_TYP first, then SLP_EN as well, PM1a then PM1b (ACPI 7.4.2 / 16.1.6).
    uint32_t a = (gas_read(&pw.pm1a_cnt, 2) & ~(PM1_SLP_TYP | PM1_SLP_EN)) | (uint32_t)pw.slp_typa << 10;
    uint32_t b = pw.pm1b_cnt.addr ? (gas_read(&pw.pm1b_cnt, 2) & ~(PM1_SLP_TYP | PM1_SLP_EN)) | (uint32_t)pw.slp_typb << 10 : 0;
    gas_write(&pw.pm1a_cnt, 2, a);
    if (pw.pm1b_cnt.addr) gas_write(&pw.pm1b_cnt, 2, b);
    gas_write(&pw.pm1a_cnt, 2, a | PM1_SLP_EN);
    if (pw.pm1b_cnt.addr) gas_write(&pw.pm1b_cnt, 2, b | PM1_SLP_EN);
    delay_ms(3000);
}

static void acpi_reset(void) {
    if (!pw.reset_ok) return;
    kprintf("power: restarting (ACPI reset register)\n");
    gas_write(&pw.reset, 1, pw.reset_value);
    delay_ms(500);
}

// UEFI ResetSystem. The loader never calls SetVirtualAddressMap, so the
// runtime services still run at their physical addresses: they get page
// tables of their own that map the first part of memory 1:1, executable,
// next to the kernel's half.
typedef void(__attribute__((ms_abi)) * efi_reset_fn)(uint32_t type, uint64_t status, uint64_t size, void *data);

static void efi_reset(uint32_t type) {
    uint64_t top = pw.phys_top < (64ULL << 30) ? pw.phys_top : 64ULL << 30;
    if (!pw.efi_rt || pw.efi_rt + 128 > top) return;
    uint64_t pml4_phys = pmm_alloc(), pdpt_phys = pmm_alloc();
    if (!pml4_phys || !pdpt_phys) return;
    uint64_t *pml4 = P2V(pml4_phys), *pdpt = P2V(pdpt_phys);
    memcpy(pml4 + 256, (uint64_t *)P2V(vmm_kernel_pml4()) + 256, 256 * sizeof(uint64_t));
    pml4[0] = pdpt_phys | PTE_P | PTE_W;
    for (uint64_t g = 0; g < top >> 30; g++) {
        uint64_t pd_phys = pmm_alloc();
        if (!pd_phys) return;
        uint64_t *pd = P2V(pd_phys);
        for (uint64_t i = 0; i < 512; i++) pd[i] = (g << 30 | i << 21) | PTE_P | PTE_W | PTE_PS;
        pdpt[g] = pd_phys | PTE_P | PTE_W;
    }
    const uint8_t *rt = P2V(pw.efi_rt);
    if (memcmp(rt, "RUNTSERV", 8)) return; // EFI_RUNTIME_SERVICES_SIGNATURE
    efi_reset_fn reset = *(efi_reset_fn const *)(rt + 24 + 10 * 8); // header, then the 11th function
    if (!reset || (uint64_t)reset >= top) return;
    kprintf("power: %s (UEFI ResetSystem)\n", type == 2 ? "turning off" : "restarting");
    __asm__ volatile("mov %0, %%cr3" ::"r"(pml4_phys) : "memory");
    reset(type, 0, 0, 0);
    __asm__ volatile("mov %0, %%cr3" ::"r"(vmm_kernel_pml4()) : "memory");
}

static void kbc_reset(void) {
    if (!pw.kbc || inb(0x64) == 0xFF) return; // no controller there
    kprintf("power: restarting (keyboard controller)\n");
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) io_wait();
    outb(0x64, 0xFE);
    delay_ms(500);
}

static void cf9_reset(void) {
    kprintf("power: restarting (PCI reset control)\n");
    uint8_t v = inb(0xCF9) & ~0x0E;
    outb(0xCF9, v | 0x02); // hard reset next time
    io_wait();
    outb(0xCF9, v | 0x06); // and now
    delay_ms(500);
}

__attribute__((__noreturn__)) static void triple_fault(void) {
    kprintf("power: restarting (triple fault)\n");
    struct __attribute__((packed)) {
        uint16_t limit;
        uint64_t base;
    } idt = {0, 0};
    __asm__ volatile("lidt %0; int3" ::"m"(idt));
    for (;;) __asm__ volatile("hlt");
}

__attribute__((__noreturn__)) static void stop(const char *msg) {
    kprintf("%s\n", msg);
    for (;;) __asm__ volatile("cli; hlt");
}

__attribute__((__noreturn__)) void power_do(enum power_action a) {
    irq_disable();
    // Data the drives still hold in their own caches goes to the media, and
    // NVMe drives get their shutdown notification (no "unsafe shutdown").
    block_shutdown_all(a == POWER_OFF);
    if (a == POWER_HALT) stop("power: system halted");
    if (a == POWER_OFF) {
        acpi_s5();
        efi_reset(2); // EfiResetShutdown
        if (pw.hypervisor) {
            kprintf("power: turning off (virtual machine ports)\n");
            outw(0x604, 0x2000);  // QEMU (q35, newer i440fx)
            outw(0xB004, 0x2000); // Bochs, older QEMU
            outw(0x4004, 0x3400); // VirtualBox
            delay_ms(500);
        }
        stop("power: could not turn the computer off; it is now safe to turn it off with its power button");
    }
    acpi_reset();
    efi_reset(0); // EfiResetCold
    kbc_reset();
    cf9_reset();
    triple_fault();
}
