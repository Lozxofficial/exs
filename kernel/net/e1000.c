// Intel 8254x / 82574 Ethernet ("e1000"): the card QEMU, VirtualBox and
// VMware emulate. Legacy descriptors, one receive and one transmit ring,
// polled by the net thread rather than interrupt driven.
#include "net/net.h"
#include "arch.h"
#include "dev/pci.h"
#include "mm/mm.h"

#define REG_CTRL 0x0000
#define REG_STATUS 0x0008
#define REG_EERD 0x0014
#define REG_ICR 0x00C0
#define REG_IMC 0x00D8
#define REG_RCTL 0x0100
#define REG_TCTL 0x0400
#define REG_TIPG 0x0410
#define REG_RDBAL 0x2800
#define REG_RDBAH 0x2804
#define REG_RDLEN 0x2808
#define REG_RDH 0x2810
#define REG_RDT 0x2818
#define REG_TDBAL 0x3800
#define REG_TDBAH 0x3804
#define REG_TDLEN 0x3808
#define REG_TDH 0x3810
#define REG_TDT 0x3818
#define REG_MTA 0x5200
#define REG_RAL 0x5400
#define REG_RAH 0x5404

#define CTRL_ASDE (1u << 5)
#define CTRL_SLU (1u << 6)
#define CTRL_RST (1u << 26)
#define RCTL_EN (1u << 1)
#define RCTL_BAM (1u << 15)
#define RCTL_SECRC (1u << 26) // BSIZE 00: 2048-byte buffers
#define TCTL_EN (1u << 1)
#define TCTL_PSP (1u << 3)
#define TX_CMD_EOP 0x01
#define TX_CMD_IFCS 0x02
#define TX_CMD_RS 0x08
#define DESC_DD 0x01
#define RX_EOP 0x02

// 128 receive buffers hold a whole 64 KiB TCP window between two polls
#define NRX 128
#define NTX 64
#define BUF_SIZE 2048

struct rx_desc {
    uint64_t addr;
    uint16_t length, csum;
    volatile uint8_t status;
    uint8_t errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso, cmd;
    volatile uint8_t status;
    uint8_t css;
    uint16_t special;
} __attribute__((packed));

static volatile uint8_t *regs;
static struct rx_desc *rx;
static struct tx_desc *tx;
static uint8_t *rx_bufs, *tx_bufs;
static uint32_t rx_next, tx_next;
static bool is_82574;

static uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(regs + r); }
static void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }

static const struct {
    uint16_t id;
    const char *name;
} cards[] = {
    {0x100E, "82540EM"}, {0x100F, "82545EM"}, {0x1004, "82543GC"}, {0x1026, "82545GM"},
    {0x100C, "82544GC"}, {0x1015, "82540EM-LOM"}, {0x10D3, "82574L"},
};

static uint16_t eeprom_read(uint8_t word) {
    // the 82574 moved the address and done bits
    wr(REG_EERD, is_82574 ? (uint32_t)word << 2 | 1 : (uint32_t)word << 8 | 1);
    uint32_t done = is_82574 ? 1u << 1 : 1u << 4;
    for (int i = 0; i < 10000; i++) {
        uint32_t v = rd(REG_EERD);
        if (v & done) return v >> 16;
        pit_wait_us(5);
    }
    return 0;
}

static bool transmit(const void *frame, uint32_t len) {
    if (len > BUF_SIZE) return false;
    struct tx_desc *d = &tx[tx_next];
    // the card still owns it: give it a moment to send what is queued
    for (int i = 0; i < 100 && !(d->status & DESC_DD); i++) pit_wait_us(10);
    if (!(d->status & DESC_DD)) return false; // ring full; TCP will resend
    memcpy(tx_bufs + tx_next * BUF_SIZE, frame, len);
    if (len < 60) memset(tx_bufs + tx_next * BUF_SIZE + len, 0, 60 - len), len = 60;
    d->length = len;
    d->cmd = TX_CMD_EOP | TX_CMD_IFCS | TX_CMD_RS;
    d->status = 0;
    tx_next = (tx_next + 1) % NTX;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    wr(REG_TDT, tx_next);
    return true;
}

static void poll(void) {
    for (int budget = NRX; budget--;) {
        struct rx_desc *d = &rx[rx_next];
        if (!(d->status & DESC_DD)) break;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        // frames never span buffers at this MTU; drop any that do, and bad ones
        if ((d->status & RX_EOP) && !d->errors) net_receive(rx_bufs + rx_next * BUF_SIZE, d->length);
        d->status = 0;
        wr(REG_RDT, rx_next); // hand the descriptor back
        rx_next = (rx_next + 1) % NRX;
    }
    rd(REG_ICR); // clears causes; interrupts are masked anyway
}

static bool init_card(struct pci_dev *dev, const char *name) {
    uint64_t size;
    uint64_t bar = pci_bar(dev, 0, &size);
    if (!bar) return false;
    pci_enable(dev);
    regs = vmm_map_mmio(bar, size < 0x20000 ? 0x20000 : size, CACHE_UC);
    is_82574 = dev->device == 0x10D3;

    wr(REG_IMC, 0xFFFFFFFF);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_RST);
    pit_wait_us(10000);
    for (int i = 0; i < 1000 && (rd(REG_CTRL) & CTRL_RST); i++) pit_wait_us(100);
    wr(REG_IMC, 0xFFFFFFFF);
    rd(REG_ICR);
    wr(REG_CTRL, (rd(REG_CTRL) | CTRL_SLU | CTRL_ASDE) & ~(1u << 3 | 1u << 31 | 1u << 30)); // no reset, PHY on

    // the address the firmware loaded, else straight from the EEPROM
    uint32_t ral = rd(REG_RAL), rah = rd(REG_RAH);
    if (!ral && !(rah & 0xFFFF)) {
        uint16_t w[3] = {eeprom_read(0), eeprom_read(1), eeprom_read(2)};
        ral = w[0] | (uint32_t)w[1] << 16;
        rah = w[2];
    }
    for (int i = 0; i < 4; i++) netif.mac[i] = ral >> (8 * i);
    netif.mac[4] = rah;
    netif.mac[5] = rah >> 8;
    wr(REG_RAL, ral);
    wr(REG_RAH, (rah & 0xFFFF) | 1u << 31); // address valid
    for (int i = 0; i < 128; i++) wr(REG_MTA + 4 * i, 0);

    // rings: one page each for the descriptors, then the buffers
    uint64_t rx_phys = pmm_alloc(), tx_phys = pmm_alloc();
    uint64_t rxb_phys = pmm_alloc_contig(NRX * BUF_SIZE / PAGE_SIZE);
    uint64_t txb_phys = pmm_alloc_contig(NTX * BUF_SIZE / PAGE_SIZE);
    if (!rx_phys || !tx_phys || !rxb_phys || !txb_phys) return false;
    rx = P2V(rx_phys);
    tx = P2V(tx_phys);
    rx_bufs = P2V(rxb_phys);
    tx_bufs = P2V(txb_phys);
    for (int i = 0; i < NRX; i++) rx[i].addr = rxb_phys + i * BUF_SIZE;
    for (int i = 0; i < NTX; i++) {
        tx[i].addr = txb_phys + i * BUF_SIZE;
        tx[i].status = DESC_DD; // free
    }
    wr(REG_RDBAL, rx_phys);
    wr(REG_RDBAH, rx_phys >> 32);
    wr(REG_RDLEN, NRX * sizeof(struct rx_desc));
    wr(REG_RDH, 0);
    wr(REG_RDT, NRX - 1);
    wr(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);

    wr(REG_TDBAL, tx_phys);
    wr(REG_TDBAH, tx_phys >> 32);
    wr(REG_TDLEN, NTX * sizeof(struct tx_desc));
    wr(REG_TDH, 0);
    wr(REG_TDT, 0);
    wr(REG_TIPG, 0x0060200A);
    wr(REG_TCTL, TCTL_EN | TCTL_PSP | 0x10u << 4 | 0x40u << 12);

    netif.driver = name;
    netif.transmit = transmit;
    netif.poll = poll;
    netif.up = true;
    const uint8_t *m = netif.mac;
    kprintf("net: e1000 (%s) %02x:%02x:%02x:%02x:%02x:%02x, link %s\n", name, m[0], m[1], m[2], m[3], m[4], m[5],
            rd(REG_STATUS) & 2 ? "up" : "down");
    return true;
}

bool e1000_init(void) {
    for (struct pci_dev *d = pci_list(); d; d = d->next) {
        if (d->vendor != 0x8086) continue;
        for (unsigned i = 0; i < ARRAY_LEN(cards); i++)
            if (cards[i].id == d->device) return init_card(d, cards[i].name);
    }
    return false;
}
