// NVMe disk driver: one admin queue pair and one I/O queue pair, polled.
#include "kernel.h"
#include "dev/block.h"
#include "dev/pci.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"

#define REG_CAP 0x00
#define REG_CC 0x14
#define REG_CSTS 0x1C
#define REG_AQA 0x24
#define REG_ASQ 0x28
#define REG_ACQ 0x30

#define QDEPTH 64
#define MAX_BYTES (64 * 1024) // per command, through the bounce buffer

struct sqe {
    uint8_t opc, flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t _r, mptr, prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};

struct cqe {
    uint32_t dw0, _r;
    uint16_t sq_head, sq_id, cid;
    volatile uint16_t status; // bit 0 = phase
};

struct queue {
    struct sqe *sq;
    volatile struct cqe *cq;
    uint16_t sq_tail, cq_head;
    uint8_t phase;
    volatile uint32_t *sq_db, *cq_db;
};

struct nvme {
    struct blockdev bd;
    volatile uint8_t *regs;
    struct queue admin, io;
    uint32_t nsid;
    uint32_t lba_shift;
    uint8_t *bounce;
    uint64_t bounce_phys;
    uint64_t *prp_list;
    uint64_t prp_list_phys;
    uint16_t next_cid;
    struct spinlock lock;
};

static int disks;

static inline uint64_t rd64(struct nvme *n, uint32_t r) { return *(volatile uint64_t *)(n->regs + r); }
static inline uint32_t rd32(struct nvme *n, uint32_t r) { return *(volatile uint32_t *)(n->regs + r); }
static inline void wr32(struct nvme *n, uint32_t r, uint32_t v) { *(volatile uint32_t *)(n->regs + r) = v; }
static inline void wr64(struct nvme *n, uint32_t r, uint64_t v) { *(volatile uint64_t *)(n->regs + r) = v; }

static bool queue_alloc(struct nvme *n, struct queue *q, int qid, uint32_t stride) {
    uint64_t sq = pmm_alloc(), cq = pmm_alloc();
    if (!sq || !cq) return false;
    q->sq = P2V(sq);
    q->cq = P2V(cq);
    q->phase = 1;
    q->sq_db = (volatile uint32_t *)(n->regs + 0x1000 + (2 * qid) * stride);
    q->cq_db = (volatile uint32_t *)(n->regs + 0x1000 + (2 * qid + 1) * stride);
    return true;
}

// Submits one command and spins until its completion arrives.
static int submit(struct nvme *n, struct queue *q, struct sqe *cmd, uint32_t *result) {
    cmd->cid = n->next_cid++;
    q->sq[q->sq_tail] = *cmd;
    q->sq_tail = (q->sq_tail + 1) % QDEPTH;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *q->sq_db = q->sq_tail;

    for (uint64_t spins = 0;; spins++) {
        volatile struct cqe *c = &q->cq[q->cq_head];
        if ((c->status & 1) == q->phase) {
            uint16_t status = c->status >> 1;
            if (result) *result = c->dw0;
            q->cq_head = (q->cq_head + 1) % QDEPTH;
            if (q->cq_head == 0) q->phase ^= 1;
            *q->cq_db = q->cq_head;
            return status ? -EIO : 0;
        }
        if (spins > 200000000) return -EIO;
        __asm__ volatile("pause");
    }
}

// Fills prp1/prp2 for `bytes` starting at the (page-aligned) bounce buffer.
static void set_prps(struct nvme *n, struct sqe *c, uint32_t bytes) {
    c->prp1 = n->bounce_phys;
    if (bytes <= PAGE_SIZE) return;
    if (bytes <= 2 * PAGE_SIZE) {
        c->prp2 = n->bounce_phys + PAGE_SIZE;
        return;
    }
    for (uint32_t i = 1; i * PAGE_SIZE < bytes; i++) n->prp_list[i - 1] = n->bounce_phys + i * PAGE_SIZE;
    c->prp2 = n->prp_list_phys;
}

static int rw(struct nvme *n, bool write, uint64_t lba, uint32_t count, void *buf) {
    uint32_t bs = 1u << n->lba_shift, per = MAX_BYTES / bs;
    while (count) {
        uint32_t k = count < per ? count : per;
        uint64_t f = spin_lock(&n->lock);
        if (write) memcpy(n->bounce, buf, k * bs);
        struct sqe c = {0};
        c.opc = write ? 0x01 : 0x02;
        c.nsid = n->nsid;
        set_prps(n, &c, k * bs);
        c.cdw10 = lba;
        c.cdw11 = lba >> 32;
        c.cdw12 = k - 1;
        int err = submit(n, &n->io, &c, 0);
        if (!err && !write) memcpy(buf, n->bounce, k * bs);
        spin_unlock(&n->lock, f);
        if (err) return err;
        lba += k, count -= k, buf = (uint8_t *)buf + k * bs;
    }
    return 0;
}

static int nvme_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf) {
    return rw(bd->priv, false, lba, count, buf);
}
static int nvme_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf) {
    return rw(bd->priv, true, lba, count, (void *)buf);
}

// Flush (the volatile write cache to flash); before a restart or turning
// off, also tell the controller it is shutting down (CC.SHN), so it does not
// count an unsafe shutdown.
static int nvme_flush(struct blockdev *bd, int stop) {
    struct nvme *n = bd->priv;
    uint64_t f = spin_lock(&n->lock);
    struct sqe c = {.opc = 0x00, .nsid = n->nsid};
    int err = submit(n, &n->io, &c, 0);
    if (stop != BLOCK_SYNC) {
        wr32(n, REG_CC, (rd32(n, REG_CC) & ~(3u << 14)) | (1u << 14)); // SHN = normal shutdown
        uint64_t s = 0;
        while (((rd32(n, REG_CSTS) >> 2) & 3) != 2 && s++ < 400000000) __asm__ volatile("pause"); // SHST = complete
    }
    spin_unlock(&n->lock, f);
    return err;
}

static void init_controller(struct pci_dev *d) {
    uint64_t size, phys = pci_bar(d, 0, &size);
    if (!phys) return;
    pci_enable(d);
    struct nvme *n = kzalloc(sizeof(*n));
    if (!n) return;
    n->regs = vmm_map_mmio(phys, size < 0x4000 ? 0x4000 : size, CACHE_UC);

    uint64_t cap = rd64(n, REG_CAP);
    uint32_t stride = 4u << ((cap >> 32) & 0xF);
    uint64_t timeout_spins = (((cap >> 24) & 0xFF) + 1) * 50000000ULL;

    wr32(n, REG_CC, 0); // disable, then wait until the controller says so
    for (uint64_t s = 0; rd32(n, REG_CSTS) & 1; s++)
        if (s > timeout_spins) goto fail;

    if (!queue_alloc(n, &n->admin, 0, stride) || !queue_alloc(n, &n->io, 1, stride)) goto fail;
    wr32(n, REG_AQA, ((QDEPTH - 1) << 16) | (QDEPTH - 1));
    wr64(n, REG_ASQ, V2P(n->admin.sq));
    wr64(n, REG_ACQ, V2P((void *)n->admin.cq));
    wr32(n, REG_CC, (4 << 20) | (6 << 16) | 1); // IOCQES=16 B, IOSQES=64 B, 4 KiB pages, enable
    for (uint64_t s = 0; !(rd32(n, REG_CSTS) & 1); s++)
        if (s > timeout_spins || (rd32(n, REG_CSTS) & 2)) goto fail;

    n->bounce_phys = pmm_alloc_contig(MAX_BYTES / PAGE_SIZE);
    n->prp_list_phys = pmm_alloc();
    if (!n->bounce_phys || !n->prp_list_phys) goto fail;
    n->bounce = P2V(n->bounce_phys);
    n->prp_list = P2V(n->prp_list_phys);

    // Identify controller (for the model name), then namespace 1.
    struct sqe c = {.opc = 0x06, .cdw10 = 1};
    set_prps(n, &c, 4096);
    if (submit(n, &n->admin, &c, 0)) goto fail;
    char model[41];
    memcpy(model, n->bounce + 24, 40);
    model[40] = 0;
    for (int i = 39; i >= 0 && model[i] == ' '; i--) model[i] = 0;

    n->nsid = 1;
    c = (struct sqe){.opc = 0x06, .nsid = 1, .cdw10 = 0};
    set_prps(n, &c, 4096);
    if (submit(n, &n->admin, &c, 0)) goto fail;
    uint64_t nsze = *(uint64_t *)n->bounce;
    uint8_t flbas = n->bounce[26] & 0xF;
    n->lba_shift = (*(uint32_t *)(n->bounce + 128 + 4 * flbas) >> 16) & 0xFF;
    if (!nsze || n->lba_shift < 9) goto fail;

    // I/O completion queue 1, then submission queue 1 (polled: no interrupts)
    c = (struct sqe){.opc = 0x05, .prp1 = V2P((void *)n->io.cq), .cdw10 = ((QDEPTH - 1) << 16) | 1, .cdw11 = 1};
    if (submit(n, &n->admin, &c, 0)) goto fail;
    c = (struct sqe){.opc = 0x01, .prp1 = V2P(n->io.sq), .cdw10 = ((QDEPTH - 1) << 16) | 1, .cdw11 = (1 << 16) | 1};
    if (submit(n, &n->admin, &c, 0)) goto fail;

    snprintf(n->bd.name, sizeof(n->bd.name), "nvme%d", disks++);
    n->bd.sector_size = 1u << n->lba_shift;
    n->bd.sectors = nsze;
    n->bd.read = nvme_read;
    n->bd.write = nvme_write;
    n->bd.flush = nvme_flush;
    n->bd.priv = n;
    kprintf("nvme: %s\n", model);
    block_register(&n->bd);
    return;
fail:
    kprintf("nvme: controller %02x:%02x.%u failed to initialise\n", d->bus, d->slot, d->func);
}

void nvme_init(void) {
    for (struct pci_dev *d = 0; (d = pci_find_class(d, 0x01, 0x08, 0x02));) init_controller(d);
}
