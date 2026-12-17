// Realtek RTL8169 / RTL8168 / RTL8111 / RTL8101 gigabit (and fast) Ethernet:
// the card most desktop and server boards build in. One receive and one
// transmit ring of 16-byte descriptors, polled by the net thread with
// interrupts masked. QEMU has no model of these chips, so this driver is
// only exercised on real hardware; /dev/net and the kernel log say what it
// found.
#include "net/net.h"
#include "net/nic.h"
#include "arch.h"
#include "mm/mm.h"

#define R_IDR0 0x00
#define R_TNPDS 0x20 // transmit descriptors (64-bit)
#define R_CR 0x37
#define R_TPPOLL 0x38
#define R_IMR 0x3C
#define R_ISR 0x3E
#define R_TCR 0x40
#define R_RCR 0x44
#define R_9346CR 0x50
#define R_PHYSTATUS 0x6C
#define R_RMS 0xDA
#define R_CPCR 0xE0
#define R_RDSAR 0xE4 // receive descriptors (64-bit)
#define R_MTPS 0xEC

#define CR_TE 0x04
#define CR_RE 0x08
#define CR_RST 0x10
#define TPPOLL_NPQ 0x40
#define LINK_STS 0x02
#define UNLOCK 0xC0

#define OWN (1u << 31)
#define EOR (1u << 30)
#define FS (1u << 29)
#define LS (1u << 28)
#define RX_RES (1u << 21) // a receive error

#define NRX 128
#define NTX 64
#define BUF_SIZE 2048

struct desc {
    volatile uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} __attribute__((packed));

static volatile uint8_t *regs;
static uint16_t io; // when the card has no memory BAR we can use
static struct desc *rx, *tx;
static uint8_t *rx_bufs, *tx_bufs;
static uint32_t rx_next, tx_next;

static void w8(uint32_t r, uint8_t v) {
    if (regs) *(volatile uint8_t *)(regs + r) = v;
    else nic_out8(io + r, v);
}
static void w16(uint32_t r, uint16_t v) {
    if (regs) *(volatile uint16_t *)(regs + r) = v;
    else nic_out16(io + r, v);
}
static void w32(uint32_t r, uint32_t v) {
    if (regs) *(volatile uint32_t *)(regs + r) = v;
    else nic_out32(io + r, v);
}
static uint8_t r8(uint32_t r) { return regs ? *(volatile uint8_t *)(regs + r) : nic_in8(io + r); }

static const struct {
    uint16_t vendor, device;
    const char *name;
} cards[] = {
    {0x10EC, 0x8161, "RTL8168"}, {0x10EC, 0x8167, "RTL8169SC"}, {0x10EC, 0x8168, "RTL8168/8111"},
    {0x10EC, 0x8169, "RTL8169"}, {0x10EC, 0x8136, "RTL8101/8102"}, {0x1186, 0x4300, "D-Link DGE-528T"},
    {0x1186, 0x4302, "D-Link DGE-530T"}, {0x1259, 0xC107, "Allied Telesyn 8169"}, {0x16EC, 0x0116, "USR 997902"},
    {0x1737, 0x1032, "Linksys EG1032"},
};

static bool link_up(void) { return r8(R_PHYSTATUS) & LINK_STS; }

static bool transmit(const void *frame, uint32_t len) {
    if (len > BUF_SIZE) return false;
    struct desc *d = &tx[tx_next];
    for (int i = 0; i < 100 && (d->opts1 & OWN); i++) pit_wait_us(10);
    if (d->opts1 & OWN) return false; // ring full
    memcpy(tx_bufs + tx_next * BUF_SIZE, frame, len);
    if (len < 60) memset(tx_bufs + tx_next * BUF_SIZE + len, 0, 60 - len), len = 60;
    d->opts2 = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    d->opts1 = OWN | FS | LS | len | (tx_next == NTX - 1 ? EOR : 0);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    tx_next = (tx_next + 1) % NTX;
    w8(R_TPPOLL, TPPOLL_NPQ);
    return true;
}

static void give_rx(uint32_t i) {
    rx[i].opts2 = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    rx[i].opts1 = OWN | BUF_SIZE | (i == NRX - 1 ? EOR : 0);
}

static void poll(void) {
    for (int budget = NRX; budget--;) {
        struct desc *d = &rx[rx_next];
        uint32_t o = d->opts1;
        if (o & OWN) break;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        uint32_t len = o & 0x3FFF; // counts the CRC
        if ((o & FS) && (o & LS) && !(o & RX_RES) && len > 4 && len <= BUF_SIZE)
            net_receive(rx_bufs + rx_next * BUF_SIZE, len - 4);
        else netif.rx_dropped++;
        give_rx(rx_next);
        rx_next = (rx_next + 1) % NRX;
    }
    w16(R_ISR, 0xFFFF); // clears causes; interrupts are masked anyway
}

static bool init_card(struct pci_dev *dev, const char *name) {
    // the registers are in the first memory BAR (BAR1 on the 8169, BAR2 on
    // the 8168), and also in I/O space (BAR0)
    for (int bar = 0; bar < 6 && !regs; bar++) {
        uint64_t size, phys = pci_bar(dev, bar, &size);
        if (phys && size >= 256) regs = vmm_map_mmio(phys, size < PAGE_SIZE ? PAGE_SIZE : size, CACHE_UC);
    }
    if (!regs && !(io = nic_io_bar(dev))) return false;
    nic_enable(dev);

    w8(R_CR, CR_RST);
    for (int i = 0; i < 1000 && (r8(R_CR) & CR_RST); i++) pit_wait_us(100);
    w16(R_IMR, 0);
    w16(R_ISR, 0xFFFF);
    for (int i = 0; i < 6; i++) netif.mac[i] = r8(R_IDR0 + i);

    uint64_t rx_phys = pmm_alloc(), tx_phys = pmm_alloc(); // descriptors: 256-byte aligned
    uint64_t rxb_phys = pmm_alloc_contig(NRX * BUF_SIZE / PAGE_SIZE);
    uint64_t txb_phys = pmm_alloc_contig(NTX * BUF_SIZE / PAGE_SIZE);
    if (!rx_phys || !tx_phys || !rxb_phys || !txb_phys) return false;
    rx = P2V(rx_phys);
    tx = P2V(tx_phys);
    rx_bufs = P2V(rxb_phys);
    tx_bufs = P2V(txb_phys);
    for (int i = 0; i < NRX; i++) {
        rx[i].addr = rxb_phys + (uint64_t)i * BUF_SIZE;
        give_rx(i);
    }
    for (int i = 0; i < NTX; i++) {
        tx[i].addr = txb_phys + (uint64_t)i * BUF_SIZE;
        tx[i].opts1 = i == NTX - 1 ? EOR : 0;
    }

    w8(R_9346CR, UNLOCK); // the configuration registers can be written
    w16(R_CPCR, 0x0008);   // PCI multiple read/write
    w16(R_RMS, BUF_SIZE);  // no frame longer than a buffer
    w8(R_MTPS, 0x3B);      // largest transmit, in 128-byte units
    w32(R_RDSAR, rx_phys);
    w32(R_RDSAR + 4, rx_phys >> 32);
    w32(R_TNPDS, tx_phys);
    w32(R_TNPDS + 4, tx_phys >> 32);
    // the 8168s only take the receive and transmit settings once enabled,
    // the 8169s only before: write them on both sides
    uint32_t rcr = 0xE << 0 | 7u << 8 | 7u << 13; // ours, multicast, broadcast; unlimited DMA, no FIFO threshold
    uint32_t tcr = 7u << 8 | 3u << 24;            // unlimited DMA burst, standard interframe gap
    w32(R_RCR, rcr);
    w32(R_TCR, tcr);
    w8(R_CR, CR_TE | CR_RE);
    w32(R_RCR, rcr);
    w32(R_TCR, tcr);
    w8(R_9346CR, 0);

    netif.driver = name;
    netif.transmit = transmit;
    netif.poll = poll;
    netif.link_up = link_up;
    netif.up = true;
    NIC_LOG("rtl8169", name, link_up());
    return true;
}

bool rtl8169_init(void) {
    for (struct pci_dev *d = pci_list(); d; d = d->next)
        for (unsigned i = 0; i < ARRAY_LEN(cards); i++)
            if (cards[i].vendor == d->vendor && cards[i].device == d->device) return init_card(d, cards[i].name);
    return false;
}
