// AHCI (SATA) disk driver. One command slot per port, polled completion.
#include "kernel.h"
#include "dev/block.h"
#include "dev/pci.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"
#include "arch.h"

// HBA registers
#define HBA_CAP 0x00
#define HBA_GHC 0x04
#define HBA_PI 0x0C
#define GHC_AE (1u << 31)

// Port registers (at 0x100 + port * 0x80)
#define PX_CLB 0x00
#define PX_FB 0x08
#define PX_IS 0x10
#define PX_IE 0x14
#define PX_CMD 0x18
#define PX_TFD 0x20
#define PX_SIG 0x24
#define PX_SSTS 0x28
#define PX_SCTL 0x2C
#define PX_SERR 0x30
#define PX_CI 0x38
#define CMD_ST (1u << 0)
#define CMD_SUD (1u << 1)
#define CMD_POD (1u << 2)
#define CMD_FRE (1u << 4)
#define CMD_FR (1u << 14)
#define CMD_CR (1u << 15)
#define TFD_ERR 0x01
#define TFD_BSY 0x80
#define TFD_DRQ 0x08
#define SIG_ATA 0x00000101

#define ATA_IDENTIFY 0xEC
#define ATA_READ_DMA_EXT 0x25
#define ATA_WRITE_DMA_EXT 0x35
#define ATA_FLUSH_CACHE_EXT 0xEA
#define ATA_STANDBY_IMMEDIATE 0xE0

#define MAX_SECTORS 128 // per command: one 64 KiB bounce buffer

struct cmd_header {
    uint16_t flags; // CFL (FIS length in dwords) | W bit (6) | ...
    uint16_t prdtl;
    volatile uint32_t prdbc;
    uint64_t ctba;
    uint32_t _r[4];
};

struct prd {
    uint64_t dba;
    uint32_t _r;
    uint32_t dbc; // byte count - 1, bit 31 = interrupt on completion
};

struct cmd_table {
    uint8_t cfis[64];
    uint8_t acmd[16];
    uint8_t _r[48];
    struct prd prdt[16];
};

struct ahci_port {
    struct blockdev bd;
    volatile uint8_t *regs;
    struct cmd_header *clist;
    struct cmd_table *table;
    uint8_t *bounce;
    uint64_t bounce_phys;
    struct spinlock lock;
};

static int disks;

static inline uint32_t rd(struct ahci_port *p, uint32_t r) { return *(volatile uint32_t *)(p->regs + r); }
static inline void wr(struct ahci_port *p, uint32_t r, uint32_t v) { *(volatile uint32_t *)(p->regs + r) = v; }

static bool wait_clear(struct ahci_port *p, uint32_t reg, uint32_t bits, uint64_t spins) {
    while (spins--)
        if (!(rd(p, reg) & bits)) return true;
    return false;
}

static void port_stop(struct ahci_port *p) {
    wr(p, PX_CMD, rd(p, PX_CMD) & ~CMD_ST);
    wait_clear(p, PX_CMD, CMD_CR, 10000000);
    wr(p, PX_CMD, rd(p, PX_CMD) & ~CMD_FRE);
    wait_clear(p, PX_CMD, CMD_FR, 10000000);
}

static void port_start(struct ahci_port *p) {
    wait_clear(p, PX_CMD, CMD_CR, 10000000);
    wr(p, PX_CMD, rd(p, PX_CMD) | CMD_FRE);
    wr(p, PX_CMD, rd(p, PX_CMD) | CMD_ST);
}

// Issues one ATA command through slot 0 using the bounce buffer.
static int issue(struct ahci_port *p, uint8_t cmd, uint64_t lba, uint32_t count, uint32_t bytes, bool write) {
    if (!wait_clear(p, PX_TFD, TFD_BSY | TFD_DRQ, 10000000)) return -EIO;

    struct cmd_header *h = &p->clist[0];
    h->flags = 5 | (write ? (1 << 6) : 0); // 5 dwords = 20-byte host-to-device FIS
    h->prdtl = bytes ? 1 : 0; // no data: FLUSH CACHE, STANDBY IMMEDIATE
    h->prdbc = 0;
    memset(p->table, 0, sizeof(*p->table));
    p->table->prdt[0].dba = p->bounce_phys;
    p->table->prdt[0].dbc = bytes ? bytes - 1 : 0;

    uint8_t *fis = p->table->cfis;
    fis[0] = 0x27;  // register FIS, host to device
    fis[1] = 0x80;  // this is a command
    fis[2] = cmd;
    fis[4] = lba, fis[5] = lba >> 8, fis[6] = lba >> 16;
    fis[7] = 1 << 6; // LBA mode
    fis[8] = lba >> 24, fis[9] = lba >> 32, fis[10] = lba >> 40;
    fis[12] = count, fis[13] = count >> 8;

    wr(p, PX_IS, 0xFFFFFFFF);
    wr(p, PX_CI, 1);
    for (uint64_t spins = 0; rd(p, PX_CI) & 1; spins++) {
        if (rd(p, PX_TFD) & TFD_ERR) return -EIO;
        if (spins > 100000000) return -EIO;
    }
    return (rd(p, PX_TFD) & TFD_ERR) ? -EIO : 0;
}

static int ahci_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf) {
    struct ahci_port *p = bd->priv;
    while (count) {
        uint32_t n = count < MAX_SECTORS ? count : MAX_SECTORS;
        uint64_t f = spin_lock(&p->lock);
        int err = issue(p, ATA_READ_DMA_EXT, lba, n, n * 512, false);
        if (!err) memcpy(buf, p->bounce, n * 512);
        spin_unlock(&p->lock, f);
        if (err) return err;
        lba += n, count -= n, buf = (uint8_t *)buf + n * 512;
    }
    return 0;
}

static int ahci_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf) {
    struct ahci_port *p = bd->priv;
    while (count) {
        uint32_t n = count < MAX_SECTORS ? count : MAX_SECTORS;
        uint64_t f = spin_lock(&p->lock);
        memcpy(p->bounce, buf, n * 512);
        int err = issue(p, ATA_WRITE_DMA_EXT, lba, n, n * 512, true);
        spin_unlock(&p->lock, f);
        if (err) return err;
        lba += n, count -= n, buf = (const uint8_t *)buf + n * 512;
    }
    return 0;
}

// The drive's write cache to the media; before power goes, also spin down and
// park the heads (a hard disk counts losing power while spinning as an
// emergency retract).
static int ahci_flush(struct blockdev *bd, int stop) {
    struct ahci_port *p = bd->priv;
    uint64_t f = spin_lock(&p->lock);
    int err = issue(p, ATA_FLUSH_CACHE_EXT, 0, 0, 0, false);
    if (!err && stop == BLOCK_POWER_OFF) err = issue(p, ATA_STANDBY_IMMEDIATE, 0, 0, 0, false);
    spin_unlock(&p->lock, f);
    return err;
}

// Brings a port's link up when the firmware left it down (AAVMF on ARM has no
// AHCI driver, so nothing has touched the ports): power and spin the device up,
// then a COMRESET, and wait up to 100 ms for the link.
static void link_up(struct ahci_port *p) {
    wr(p, PX_CMD, rd(p, PX_CMD) | CMD_SUD | CMD_POD);
    wr(p, PX_SCTL, (rd(p, PX_SCTL) & ~0xFu) | 1);
    pit_wait_us(1000);
    wr(p, PX_SCTL, rd(p, PX_SCTL) & ~0xFu);
    for (int i = 0; i < 100 && (rd(p, PX_SSTS) & 0xF) != 3; i++) pit_wait_us(1000);
    wr(p, PX_SERR, 0xFFFFFFFF);
}

static void init_port(volatile uint8_t *abar, int n) {
    struct ahci_port *p = kzalloc(sizeof(*p));
    if (!p) return;
    p->regs = abar + 0x100 + n * 0x80;
    if ((rd(p, PX_SSTS) & 0xF) != 3) link_up(p);
    if ((rd(p, PX_SSTS) & 0xF) != 3) { // no device
        kfree(p);
        return;
    }
    port_stop(p);
    // command list (1 KiB), received FIS (256 B) and command table share one page;
    // the bounce buffer is 64 KiB of contiguous memory
    uint64_t page = pmm_alloc();
    p->bounce_phys = pmm_alloc_contig(MAX_SECTORS * 512 / PAGE_SIZE);
    if (!page || !p->bounce_phys) {
        if (page) pmm_free(page);
        if (p->bounce_phys) pmm_free_contig(p->bounce_phys, MAX_SECTORS * 512 / PAGE_SIZE);
        kfree(p);
        return;
    }
    p->clist = P2V(page);
    p->table = P2V(page + 1024 + 256);
    p->bounce = P2V(p->bounce_phys);
    p->clist[0].ctba = page + 1024 + 256;
    wr(p, PX_CLB, page), wr(p, PX_CLB + 4, page >> 32);
    wr(p, PX_FB, page + 1024), wr(p, PX_FB + 4, (page + 1024) >> 32);
    wr(p, PX_SERR, 0xFFFFFFFF);
    wr(p, PX_IE, 0); // polled
    // the device's signature arrives in its first register FIS, which a port
    // that nobody started yet only takes once FIS receive is on
    wr(p, PX_CMD, rd(p, PX_CMD) | CMD_FRE);
    for (int i = 0; i < 100 && ((rd(p, PX_TFD) & TFD_BSY) || rd(p, PX_SIG) == 0xFFFFFFFF); i++) pit_wait_us(1000);
    if (rd(p, PX_SIG) != SIG_ATA) { // not a disk (ATAPI...)
        port_stop(p);
        pmm_free(page);
        pmm_free_contig(p->bounce_phys, MAX_SECTORS * 512 / PAGE_SIZE);
        kfree(p);
        return;
    }
    port_start(p);

    if (issue(p, ATA_IDENTIFY, 0, 0, 512, false)) {
        kprintf("ahci: port %d: IDENTIFY failed\n", n);
        return;
    }
    uint16_t *id = (uint16_t *)p->bounce;
    uint64_t sectors = *(uint64_t *)&id[100]; // LBA48 sector count
    if (!sectors) sectors = *(uint32_t *)&id[60];
    char model[41];
    for (int i = 0; i < 20; i++) model[2 * i] = id[27 + i] >> 8, model[2 * i + 1] = id[27 + i] & 0xFF;
    model[40] = 0;
    for (int i = 39; i >= 0 && model[i] == ' '; i--) model[i] = 0;

    snprintf(p->bd.name, sizeof(p->bd.name), "sata%d", disks++);
    p->bd.sector_size = 512;
    p->bd.sectors = sectors;
    p->bd.read = ahci_read;
    p->bd.write = ahci_write;
    p->bd.flush = ahci_flush;
    p->bd.priv = p;
    kprintf("ahci: port %d: %s\n", n, model);
    block_register(&p->bd);
}

void ahci_init(void) {
    for (struct pci_dev *d = 0; (d = pci_find_class(d, 0x01, 0x06, 0x01));) {
        uint64_t size, phys = pci_bar(d, 5, &size);
        if (!phys) continue;
        pci_enable(d);
        volatile uint8_t *abar = vmm_map_mmio(phys, size, CACHE_UC);
        *(volatile uint32_t *)(abar + HBA_GHC) |= GHC_AE;
        uint32_t pi = *(volatile uint32_t *)(abar + HBA_PI);
        for (int n = 0; n < 32; n++)
            if (pi & (1u << n)) init_port(abar, n);
    }
}
