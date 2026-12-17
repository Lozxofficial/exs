// virtio-net, the paravirtual card of QEMU/KVM (-nic user,model=virtio-net-pci),
// through the legacy PCI interface (I/O BAR) that transitional devices keep.
// Queue 0 receives and queue 1 transmits; both run with the device's
// interrupts turned off and are polled by the net thread like the other
// drivers. No offloads are negotiated, so every buffer starts with a 10-byte
// virtio_net_hdr of zeros.
#include "net/net.h"
#include "net/nic.h"
#include "arch.h"
#include "mm/mm.h"

#define VIRTIO_VENDOR 0x1AF4
#define VIRTIO_NET_LEGACY 0x1000

// legacy registers, from the I/O BAR
#define R_DEVICE_FEATURES 0x00
#define R_GUEST_FEATURES 0x04
#define R_QUEUE_PFN 0x08
#define R_QUEUE_SIZE 0x0C
#define R_QUEUE_SELECT 0x0E
#define R_QUEUE_NOTIFY 0x10
#define R_STATUS 0x12
#define R_ISR 0x13
#define R_CONFIG 0x14 // without MSI-X: the MAC, then the link status

#define S_ACKNOWLEDGE 1
#define S_DRIVER 2
#define S_DRIVER_OK 4
#define S_FAILED 128

#define F_MAC (1u << 5)
#define F_STATUS (1u << 16)

#define DESC_F_WRITE 2
#define AVAIL_F_NO_INTERRUPT 1
#define HDR_LEN 10
#define BUF_SIZE 2048
#define MAX_QUEUE 256 // we use at most this many entries of a bigger queue

struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
} __attribute__((packed));

struct vq_used_elem {
    uint32_t id, len;
} __attribute__((packed));

struct vq {
    uint16_t size;                 // entries, as the device says
    uint16_t n;                    // how many we use (≤ size)
    struct vq_desc *desc;
    volatile uint16_t *avail;      // flags, idx, ring[size]
    volatile uint16_t *used;       // flags, idx, then elements
    struct vq_used_elem *used_ring;
    uint16_t last_used;
    uint8_t *bufs;
    uint64_t bufs_phys;
};

static uint16_t io;
static struct vq rxq, txq;
static uint32_t features;
static uint16_t tx_next; // avail index of the next transmit

static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

static bool setup_queue(int index, struct vq *q) {
    nic_out16(io + R_QUEUE_SELECT, index);
    q->size = nic_in16(io + R_QUEUE_SIZE);
    if (!q->size) return false;
    q->n = q->size < MAX_QUEUE ? q->size : MAX_QUEUE;
    // the legacy layout: descriptors and available ring, then on the next
    // page the used ring, all for the device's full queue size
    uint32_t part1 = align_up(16 * q->size + 6 + 2 * q->size, PAGE_SIZE);
    uint32_t part2 = align_up(6 + 8 * q->size, PAGE_SIZE);
    uint64_t phys = pmm_alloc_contig((part1 + part2) / PAGE_SIZE);
    q->bufs_phys = pmm_alloc_contig(q->n * BUF_SIZE / PAGE_SIZE);
    if (!phys || !q->bufs_phys) return false;
    uint8_t *base = P2V(phys);
    q->desc = (struct vq_desc *)base;
    q->avail = (volatile uint16_t *)(base + 16 * q->size);
    q->used = (volatile uint16_t *)(base + part1);
    q->used_ring = (struct vq_used_elem *)(base + part1 + 4);
    q->bufs = P2V(q->bufs_phys);
    q->avail[0] = AVAIL_F_NO_INTERRUPT;
    for (int i = 0; i < q->n; i++) q->desc[i].addr = q->bufs_phys + (uint64_t)i * BUF_SIZE;
    nic_out32(io + R_QUEUE_PFN, phys / PAGE_SIZE);
    return true;
}

static bool link_up(void) {
    if (!(features & F_STATUS)) return true;
    return nic_in16(io + R_CONFIG + 6) & 1;
}

static bool transmit(const void *frame, uint32_t len) {
    if (len + HDR_LEN > BUF_SIZE) return false;
    // reclaim: everything the device has used is free again
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    txq.last_used = txq.used[1];
    if ((uint16_t)(tx_next - txq.last_used) >= txq.n) return false; // all in flight
    uint16_t slot = tx_next % txq.n;
    uint8_t *buf = txq.bufs + (uint64_t)slot * BUF_SIZE;
    memset(buf, 0, HDR_LEN);
    memcpy(buf + HDR_LEN, frame, len);
    txq.desc[slot].len = HDR_LEN + len;
    txq.desc[slot].flags = 0;
    txq.avail[2 + tx_next % txq.size] = slot;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    tx_next++;
    txq.avail[1] = tx_next;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    nic_out16(io + R_QUEUE_NOTIFY, 1);
    return true;
}

static void poll(void) {
    bool gave_back = false;
    for (int budget = rxq.n; budget--;) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (rxq.last_used == rxq.used[1]) break;
        struct vq_used_elem e = rxq.used_ring[rxq.last_used % rxq.size];
        rxq.last_used++;
        if (e.id < rxq.n && e.len > HDR_LEN) net_receive(rxq.bufs + (uint64_t)e.id * BUF_SIZE + HDR_LEN, e.len - HDR_LEN);
        else netif.rx_dropped++;
        // hand the buffer back
        uint16_t idx = rxq.avail[1];
        rxq.avail[2 + idx % rxq.size] = e.id < rxq.n ? e.id : 0;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        rxq.avail[1] = idx + 1;
        gave_back = true;
    }
    if (gave_back) nic_out16(io + R_QUEUE_NOTIFY, 0);
    nic_in8(io + R_ISR); // clears a pending interrupt
}

static bool init_card(struct pci_dev *dev) {
    io = nic_io_bar(dev);
    if (!io) return false;
    nic_enable(dev);
    nic_out8(io + R_STATUS, 0); // reset
    nic_out8(io + R_STATUS, S_ACKNOWLEDGE);
    nic_out8(io + R_STATUS, S_ACKNOWLEDGE | S_DRIVER);
    features = nic_in32(io + R_DEVICE_FEATURES) & (F_MAC | F_STATUS);
    nic_out32(io + R_GUEST_FEATURES, features);
    if (!setup_queue(0, &rxq) || !setup_queue(1, &txq)) {
        nic_out8(io + R_STATUS, S_FAILED);
        kprintf("net: virtio-net: could not set up its queues\n");
        return false;
    }
    // every receive buffer goes to the device
    for (int i = 0; i < rxq.n; i++) {
        rxq.desc[i].len = BUF_SIZE;
        rxq.desc[i].flags = DESC_F_WRITE;
        rxq.avail[2 + i] = i;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    rxq.avail[1] = rxq.n;
    if (features & F_MAC) {
        for (int i = 0; i < 6; i++) netif.mac[i] = nic_in8(io + R_CONFIG + i);
    } else { // a locally administered address of our own
        uint32_t r = net_random();
        uint8_t mac[6] = {0x02, 0x00, r >> 24, r >> 16, r >> 8, r};
        memcpy(netif.mac, mac, 6);
    }
    nic_out8(io + R_STATUS, S_ACKNOWLEDGE | S_DRIVER | S_DRIVER_OK);
    nic_out16(io + R_QUEUE_NOTIFY, 0);

    netif.driver = "virtio-net";
    netif.transmit = transmit;
    netif.poll = poll;
    netif.link_up = link_up;
    netif.up = true;
    NIC_LOG("virtio-net", "legacy", link_up());
    return true;
}

bool virtio_net_init(void) {
    for (struct pci_dev *d = pci_list(); d; d = d->next)
        if (d->vendor == VIRTIO_VENDOR && d->device == VIRTIO_NET_LEGACY) return init_card(d);
    return false;
}
