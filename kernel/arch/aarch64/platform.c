// The ARM board around the CPU: what the PC side gets from legacy hardware
// (I/O ports, CMOS clock, PS/2, fw_cfg ports) found the ARM way. Written for
// QEMU's virt machine and boards that describe themselves with ACPI (SBBR/SBSA
// servers and workstations); the addresses QEMU uses are the fallbacks.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "arch/sensors.h"
#include "dev/input.h"
#include "dev/keyboard.h"
#include "mm/mm.h"
#include <bootinfo.h>

volatile uint8_t *pci_io_base;

void serial_start(void);

bool qemu_virt(void) { return !acpi.present || !memcmp(acpi.oem, "BOCHS ", 6); }

void platform_init(struct boot_info *bi) {
    rtc_set_boot_time(bi->boot_time);
    serial_start();
    // PCI I/O space: QEMU virt's window (64 KiB at 0x3EFF0000). Elsewhere it
    // would come from the host bridge's _CRS in the DSDT, which exs does not
    // interpret: drivers that need I/O ports (RTL8139, legacy virtio) then find nothing.
    if (qemu_virt()) pci_io_base = vmm_map_mmio(0x3EFF0000, 0x10000, CACHE_UC);
}

// --- QEMU's fw_cfg: memory-mapped on virt (selector big-endian at +8, data at +0)

#define FW_CFG_SIGNATURE 0x0000
#define FW_CFG_FILE_DIR 0x0019

static volatile uint8_t *fwcfg;

static void fw_select(uint16_t key) { *(volatile uint16_t *)(fwcfg + 8) = __builtin_bswap16(key); }

static void fw_read(void *buf, uint32_t len) {
    uint8_t *p = buf;
    for (uint32_t i = 0; i < len; i++) p[i] = *(volatile uint8_t *)fwcfg;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

int fwcfg_read_file(const char *name, char *buf, uint32_t max) {
    if (!qemu_virt()) return -1;
    if (!fwcfg) fwcfg = vmm_map_mmio(0x09020000, PAGE_SIZE, CACHE_UC);
    char sig[4];
    fw_select(FW_CFG_SIGNATURE);
    fw_read(sig, 4);
    if (memcmp(sig, "QEMU", 4)) return -1;
    fw_select(FW_CFG_FILE_DIR);
    uint8_t n[4];
    fw_read(n, 4);
    uint32_t count = be32(n);
    for (uint32_t i = 0; i < count && i < 256; i++) {
        struct {
            uint8_t size[4];
            uint8_t select[2];
            uint8_t reserved[2];
            char name[56];
        } f;
        fw_read(&f, sizeof(f));
        f.name[55] = 0;
        if (strcmp(f.name, name)) continue;
        uint32_t size = be32(f.size);
        if (size > max) size = max;
        fw_select((uint16_t)(f.select[0] << 8 | f.select[1]));
        fw_read(buf, size);
        return (int)size;
    }
    return -1;
}

// --- what ARM boards don't have, or exs doesn't drive there yet --------------------

// No temperature source on ARM yet (that is SoC-specific: SCMI or a vendor's
// thermal block), so only the processor count, in the x86 format.
int sensors_report(char *buf, int size) {
    return snprintf(buf, size, "source: none\ncpus: %d\n", acpi.ncpus > 0 ? acpi.ncpus : 1);
}

void keyboard_init(void) {}    // no PS/2 controller: keyboards are on USB
void ps2_mouse_init(void) {}
void i2c_hid_init(void) {}     // (the LPSS I2C controllers are Intel's)
