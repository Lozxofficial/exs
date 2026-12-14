// Synopsys DesignWare I2C master (see i2c.h), polled.
//
// Intel's LPSS controllers are PCI functions (00:15.x, 00:19.x on most
// laptops since Skylake) with the DesignWare registers at the start of BAR 0
// and Intel's own registers at 0x200 (a reset control, among others). The
// input clock differs between chipsets (120 MHz on Skylake/Kaby Lake, 133 on
// Apollo Lake, 216 from Cannon Lake on, 150 on AMD) and exs has no table of
// them, so the SCL timing is worked out for the fastest, 216 MHz: on a slower
// clock the bus just runs slower than asked (at 400 kHz asked: 220 to 400).
#include "kernel.h"
#include "arch.h"
#include "dev/i2c.h"
#include "dev/pci.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"

#define IC_CON 0x00
#define IC_TAR 0x04
#define IC_DATA_CMD 0x10
#define IC_SS_SCL_HCNT 0x14
#define IC_SS_SCL_LCNT 0x18
#define IC_FS_SCL_HCNT 0x1C
#define IC_FS_SCL_LCNT 0x20
#define IC_INTR_MASK 0x30
#define IC_RAW_INTR_STAT 0x34
#define IC_RX_TL 0x38
#define IC_TX_TL 0x3C
#define IC_CLR_INTR 0x40
#define IC_CLR_TX_ABRT 0x54
#define IC_CLR_STOP_DET 0x60
#define IC_ENABLE 0x6C
#define IC_STATUS 0x70
#define IC_TXFLR 0x74
#define IC_RXFLR 0x78
#define IC_SDA_HOLD 0x7C
#define IC_TX_ABRT_SOURCE 0x80
#define IC_ENABLE_STATUS 0x9C
#define IC_COMP_PARAM_1 0xF4
#define IC_COMP_TYPE 0xFC
#define DW_COMP_TYPE 0x44570140

#define CON_MASTER (1u << 0)
#define CON_SPEED_STD (1u << 1)
#define CON_SPEED_FAST (2u << 1)
#define CON_RESTART_EN (1u << 5)
#define CON_SLAVE_DISABLE (1u << 6)
#define CMD_READ (1u << 8)
#define CMD_STOP (1u << 9)
#define CMD_RESTART (1u << 10)
#define INTR_TX_ABRT (1u << 6)
#define INTR_STOP_DET (1u << 9)
#define ABRT_ADDR_NACK 0xFu // 7-bit and 10-bit address not acknowledged

// Intel LPSS private registers
#define LPSS_RESETS 0x204
#define LPSS_RESETS_OUT 0x7 // function and DMA out of reset
#define LPSS_REMAP_LO 0x240
#define LPSS_REMAP_HI 0x244

// SCL high/low counts for a 216 MHz input clock (see the top).
#define SS_HCNT 864 // 4.0 us
#define SS_LCNT 1016 // 4.7 us
#define FS_HCNT 195 // 0.9 us
#define FS_LCNT 346 // 1.6 us
#define SDA_HOLD 65 // 300 ns

static inline uint32_t rd(struct i2c_bus *b, uint32_t off) { return *(volatile uint32_t *)(b->regs + off); }
static inline void wr(struct i2c_bus *b, uint32_t off, uint32_t v) { *(volatile uint32_t *)(b->regs + off) = v; }

static bool disable(struct i2c_bus *b) {
    wr(b, IC_ENABLE, 0);
    for (int i = 0; i < 1000; i++) {
        if (!(rd(b, IC_ENABLE_STATUS) & 1)) return true;
        io_wait();
    }
    return false;
}

void i2c_set_speed(struct i2c_bus *b, uint32_t hz) {
    disable(b);
    bool fast = hz >= 400000;
    wr(b, IC_CON, CON_MASTER | (fast ? CON_SPEED_FAST : CON_SPEED_STD) | CON_RESTART_EN | CON_SLAVE_DISABLE);
    wr(b, IC_SS_SCL_HCNT, SS_HCNT);
    wr(b, IC_SS_SCL_LCNT, SS_LCNT);
    wr(b, IC_FS_SCL_HCNT, FS_HCNT);
    wr(b, IC_FS_SCL_LCNT, FS_LCNT);
    if ((rd(b, IC_SDA_HOLD) & 0xFFFF) < SDA_HOLD) wr(b, IC_SDA_HOLD, SDA_HOLD);
    wr(b, IC_INTR_MASK, 0);
    wr(b, IC_RX_TL, 0);
    wr(b, IC_TX_TL, 0);
    b->speed = fast ? 400000 : 100000;
}

static bool setup(struct i2c_bus *b) {
    if (rd(b, IC_COMP_TYPE) != DW_COMP_TYPE) return false;
    uint32_t p = rd(b, IC_COMP_PARAM_1);
    b->tx_depth = p ? (int)((p >> 16) & 0xFF) + 1 : 16;
    b->rx_depth = p ? (int)((p >> 8) & 0xFF) + 1 : 16;
    if (b->tx_depth < 2) b->tx_depth = 2;
    if (b->rx_depth < 2) b->rx_depth = 2;
    i2c_set_speed(b, 400000);
    return true;
}

bool i2c_add_mmio(struct i2c_bus *b, uint64_t phys, const char *name) {
    memset(b, 0, sizeof(*b));
    b->phys = phys;
    b->regs = vmm_map_mmio(phys, 0x1000, CACHE_UC);
    snprintf(b->name, sizeof(b->name), "%s", name);
    return b->regs && setup(b);
}

// Intel LPSS I2C functions by device id (Skylake to Meteor Lake, from Linux's
// intel-lpss-pci table): only these are taken out of reset, since the same
// PCI class holds other devices (the thermal subsystem) whose registers at
// those offsets mean something else. Other Intel functions are used only if
// the DesignWare registers already answer.
static const uint16_t lpss_i2c[] = {
    0x9d60, 0x9d61, 0x9d62, 0x9d63, 0x9d64, 0x9d65, 0xa160, 0xa161, 0xa162, 0xa163, 0xa2e0, 0xa2e1, 0xa2e2, 0xa2e3,
    0x9de8, 0x9de9, 0x9dea, 0x9deb, 0x9dc5, 0x9dc6, 0xa368, 0xa369, 0xa36a, 0xa36b, 0x02e8, 0x02e9, 0x02ea, 0x02eb,
    0x02c5, 0x02c6, 0x06e8, 0x06e9, 0x06ea, 0x06eb, 0xa3e0, 0xa3e1, 0xa3e2, 0xa3e3, 0x34e8, 0x34e9, 0x34ea, 0x34eb,
    0x34c5, 0x34c6, 0xa0e8, 0xa0e9, 0xa0ea, 0xa0eb, 0xa0c5, 0xa0c6, 0xa0d8, 0xa0d9, 0x43e8, 0x43e9, 0x43ea, 0x43eb,
    0x43ad, 0x43ae, 0x43d8, 0x43d9, 0x51e8, 0x51e9, 0x51ea, 0x51eb, 0x51c5, 0x51c6, 0x51d8, 0x51d9, 0x54e8, 0x54e9,
    0x54ea, 0x54eb, 0x54c5, 0x54c6, 0x7acc, 0x7acd, 0x7ace, 0x7acf, 0x7afc, 0x7afd, 0x7a4c, 0x7a4d, 0x7a4e, 0x7a4f,
    0x7a7c, 0x7a7d, 0x7e50, 0x7e51, 0x7e78, 0x7e79, 0x7e7a, 0x7e7b, 0x4de8, 0x4de9, 0x4dea, 0x4deb, 0x4dc5, 0x4dc6,
    0x4b44, 0x4b45, 0x4b4a, 0x4b4b, 0x4b78, 0x4b79, 0x4b7a, 0x4b7b, 0x5aac, 0x5aae, 0x5ab0, 0x5ab2, 0x5ab4, 0x5ab6,
    0x5ab8, 0x5aba, 0x31ac, 0x31ae, 0x31b0, 0x31b2, 0x31b4, 0x31b6, 0x31b8, 0x31ba,
};

static bool known_lpss_i2c(uint16_t device) {
    for (unsigned i = 0; i < sizeof(lpss_i2c) / sizeof(lpss_i2c[0]); i++)
        if (lpss_i2c[i] == device) return true;
    return false;
}

int i2c_find_pci(struct i2c_bus *out, int max) {
    int n = 0;
    for (struct pci_dev *d = pci_list(); d && n < max; d = d->next) {
        // LPSS I2C: Intel, class "signal processing" (0x11) or "serial bus, other"
        // (0x0C/0x80, but not the SPI flash controller at 00:1f.5)
        if (d->vendor != 0x8086) continue;
        bool known = known_lpss_i2c(d->device);
        if (!known && d->class_code != 0x11 && !(d->class_code == 0x0C && d->subclass == 0x80 && d->slot != 0x1F))
            continue;
        uint64_t size, phys = pci_bar(d, 0, &size);
        if (!phys) continue;
        struct i2c_bus *b = &out[n];
        memset(b, 0, sizeof(*b));
        b->pci = d;
        b->phys = phys;
        int power = -1;
        if (known) {
            uint8_t pm = pci_find_cap(d, 0x01);
            if (pm) power = pci_read16(d, pm + 4) & 3;
            if (power > 0) {
                // In D3: to D0. Coming out of D3 may reset the function and
                // with it the BAR, so the BAR is written back afterwards.
                uint32_t bar_lo = pci_read32(d, 0x10), bar_hi = pci_read32(d, 0x14);
                pci_write16(d, pm + 4, pci_read16(d, pm + 4) & ~3);
                pit_wait_us(10000);
                pci_write32(d, 0x10, bar_lo);
                pci_write32(d, 0x14, bar_hi);
            }
            pci_enable(d);
        } else if (!(pci_read16(d, 0x04) & 2)) {
            continue; // memory decoding off: not set up by the firmware, leave it alone
        }
        b->regs = vmm_map_mmio(phys, size < 0x1000 ? 0x1000 : size, CACHE_UC);
        if (!b->regs) continue;
        if (known && size >= 0x248) {
            wr(b, LPSS_RESETS, 0); // through a reset, as Linux does
            pit_wait_us(1000);
            wr(b, LPSS_RESETS, LPSS_RESETS_OUT);
            pit_wait_us(1000);
            wr(b, LPSS_REMAP_LO, (uint32_t)phys);
            wr(b, LPSS_REMAP_HI, (uint32_t)(phys >> 32));
        }
        snprintf(b->name, sizeof(b->name), "%02x:%02x.%x", d->bus, d->slot, d->func);
        if (!setup(b)) { // not an I2C controller (or one still in reset)
            if (known)
                kprintf("i2c: %s (%04x:%04x) not usable: BAR 0x%llx size 0x%llx, D%d, command 0x%04x, "
                        "type 0x%08x, LPSS caps 0x%08x, resets 0x%08x\n",
                        b->name, d->vendor, d->device, (unsigned long long)phys, (unsigned long long)size, power,
                        pci_read16(d, 0x04), rd(b, IC_COMP_TYPE), size >= 0x300 ? rd(b, 0x2FC) : 0,
                        size >= 0x248 ? rd(b, LPSS_RESETS) : 0);
            continue;
        }
        if (!known) pci_enable(d); // bus mastering too, now that it is known to be one
        kprintf("i2c: controller %s (%04x:%04x), FIFOs %d/%d\n", b->name, d->vendor, d->device, b->tx_depth,
                b->rx_depth);
        n++;
    }
    return n;
}

int i2c_transfer(struct i2c_bus *b, uint16_t addr, const uint8_t *w, int wn, uint8_t *r, int rn) {
    int total = wn + rn;
    if (total <= 0) return -EINVAL;
    // Interrupts stay off for the transfer: if the transmit FIFO ran dry in
    // the middle (this thread preempted), the controller would end the
    // transfer early. A 64-byte report at 400 kHz takes under 2 ms.
    uint64_t fl = irq_save();
    int ret = -ETIMEDOUT;
    if (!disable(b)) goto out;
    wr(b, IC_TAR, addr & 0x3FF);
    rd(b, IC_CLR_INTR);
    wr(b, IC_ENABLE, 1);
    int sent = 0, got = 0;
    // about 1 ms per byte at the slowest (100 kHz on a 120 MHz clock is ~55 kHz), plus 10 ms
    long budget = (long)(total + 10) * 1000;
    for (long t = 0; t < budget; t++) {
        while (sent < total && (int)rd(b, IC_TXFLR) < b->tx_depth) {
            int reads_queued = sent > wn ? sent - wn : 0;
            if (sent >= wn && reads_queued - got >= b->rx_depth) break; // room for the answers first
            uint32_t cmd = sent < wn ? w[sent] : CMD_READ;
            if (sent == wn && wn > 0) cmd |= CMD_RESTART;
            if (sent == total - 1) cmd |= CMD_STOP;
            wr(b, IC_DATA_CMD, cmd);
            sent++;
        }
        while (got < rn && rd(b, IC_RXFLR)) r[got++] = (uint8_t)rd(b, IC_DATA_CMD);
        uint32_t raw = rd(b, IC_RAW_INTR_STAT);
        if (raw & INTR_TX_ABRT) {
            uint32_t src = rd(b, IC_TX_ABRT_SOURCE);
            rd(b, IC_CLR_TX_ABRT);
            ret = (src & ABRT_ADDR_NACK) ? -ENXIO : -EIO;
            break;
        }
        if (sent == total && got == rn && (raw & INTR_STOP_DET)) {
            ret = 0;
            break;
        }
        io_wait(); // ~1 us
    }
    rd(b, IC_CLR_STOP_DET);
    disable(b);
out:
    irq_restore(fl);
    return ret;
}
