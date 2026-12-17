// Realtek RTL8139 (QEMU -nic user,model=rtl8139, and many older PCs). It
// receives into one ring buffer and sends from four transmit slots, all of
// which must sit below 4 GiB. Polled by the net thread, interrupts masked.
#include "net/net.h"
#include "net/nic.h"
#include "arch.h"
#include "mm/mm.h"

#define R_IDR0 0x00
#define R_TSD0 0x10 // four of them, 4 bytes apart
#define R_TSAD0 0x20
#define R_RBSTART 0x30
#define R_CR 0x37
#define R_CAPR 0x38
#define R_IMR 0x3C
#define R_ISR 0x3E
#define R_TCR 0x40
#define R_RCR 0x44
#define R_CONFIG1 0x52
#define R_MSR 0x58

#define CR_BUFE 0x01 // receive buffer empty
#define CR_TE 0x04
#define CR_RE 0x08
#define CR_RST 0x10
#define TSD_OWN (1u << 13) // the card has finished with the slot
#define RX_OK 0x0001
#define RCR_APM 0x02 // our address
#define RCR_AM 0x04  // multicast
#define RCR_AB 0x08  // broadcast
#define RCR_WRAP 0x80
#define MSR_LINKB 0x04 // link fail (inverted)

#define RX_RING 8192 // RBLEN 00
#define RX_ALLOC (RX_RING + 16 + 1536 + PAGE_SIZE) // WRAP lets a frame run past the end
#define TX_SLOTS 4
#define TX_SIZE 2048

static uint16_t io;
static uint8_t *rx_buf, *tx_buf;
static uint64_t tx_phys;
static uint32_t rx_off;
static int tx_next;

static bool link_up(void) { return !(nic_in8(io + R_MSR) & MSR_LINKB); }

static bool transmit(const void *frame, uint32_t len) {
    if (len > TX_SIZE) return false;
    uint16_t tsd = io + R_TSD0 + 4 * tx_next;
    // the slot is busy until the card sets OWN (all start out free)
    for (int i = 0; i < 100 && !(nic_in32(tsd) & TSD_OWN); i++) pit_wait_us(10);
    if (!(nic_in32(tsd) & TSD_OWN)) return false;
    uint8_t *b = tx_buf + tx_next * TX_SIZE;
    memcpy(b, frame, len);
    if (len < 60) memset(b + len, 0, 60 - len), len = 60;
    nic_out32(io + R_TSAD0 + 4 * tx_next, tx_phys + tx_next * TX_SIZE);
    nic_out32(tsd, len); // clearing OWN starts the send
    tx_next = (tx_next + 1) % TX_SLOTS;
    return true;
}

static void poll(void) {
    for (int budget = 64; budget-- && !(nic_in8(io + R_CR) & CR_BUFE);) {
        uint8_t *p = rx_buf + rx_off;
        uint16_t status = p[0] | p[1] << 8, len = p[2] | p[3] << 8; // len counts the CRC
        if (!(status & RX_OK) || len < 64 || len > 1522) {
            // a bad header means the ring is out of step: start it over
            netif.rx_dropped++;
            nic_out8(io + R_CR, CR_TE);
            nic_out8(io + R_CR, CR_TE | CR_RE);
            rx_off = 0;
            nic_out16(io + R_CAPR, (uint16_t)(rx_off - 16));
            break;
        }
        net_receive(p + 4, len - 4);
        rx_off = (rx_off + len + 4 + 3) & ~3u;
        rx_off %= RX_RING;
        nic_out16(io + R_CAPR, (uint16_t)(rx_off - 16));
    }
    nic_out16(io + R_ISR, 0xFFFF); // clears causes; interrupts are masked anyway
}

static bool init_card(struct pci_dev *dev) {
    io = nic_io_bar(dev);
    if (!io) return false;
    nic_enable(dev);
    uint64_t rx_phys = pmm_alloc_contig((RX_ALLOC + PAGE_SIZE - 1) / PAGE_SIZE);
    tx_phys = pmm_alloc_contig(TX_SLOTS * TX_SIZE / PAGE_SIZE);
    if (!rx_phys || !tx_phys || rx_phys + RX_ALLOC > 0x100000000ull || tx_phys >= 0x100000000ull) {
        kprintf("net: rtl8139: no memory below 4 GiB for its buffers\n");
        return false;
    }
    rx_buf = P2V(rx_phys);
    tx_buf = P2V(tx_phys);
    nic_out8(io + R_CONFIG1, 0); // out of low-power mode
    nic_out8(io + R_CR, CR_RST);
    for (int i = 0; i < 1000 && (nic_in8(io + R_CR) & CR_RST); i++) pit_wait_us(100);
    for (int i = 0; i < 6; i++) netif.mac[i] = nic_in8(io + R_IDR0 + i);
    nic_out32(io + R_RBSTART, rx_phys);
    nic_out16(io + R_IMR, 0);
    nic_out16(io + R_ISR, 0xFFFF);
    nic_out8(io + R_CR, CR_TE | CR_RE);
    nic_out32(io + R_RCR, RCR_APM | RCR_AM | RCR_AB | RCR_WRAP | 7u << 8); // unlimited DMA burst
    nic_out32(io + R_TCR, 6u << 8);                                      // 1024-byte DMA burst
    rx_off = 0;
    nic_out16(io + R_CAPR, (uint16_t)(rx_off - 16));

    netif.driver = "rtl8139";
    netif.transmit = transmit;
    netif.poll = poll;
    netif.link_up = link_up;
    netif.up = true;
    NIC_LOG("rtl8139", "RTL8139", link_up());
    return true;
}

bool rtl8139_init(void) {
    for (struct pci_dev *d = pci_list(); d; d = d->next)
        if ((d->vendor == 0x10EC && d->device == 0x8139) || (d->vendor == 0x1186 && d->device == 0x1300))
            return init_card(d);
    return false;
}
