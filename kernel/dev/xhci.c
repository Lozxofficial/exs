// xHCI (USB 3) host controller driver with HID keyboards and mice.
//
// Scope for now: devices plugged straight into the controller's root ports
// (no hubs yet), control transfers for enumeration, and interrupt-IN
// transfers for HID devices. The event ring is polled by a kernel thread.
#include "kernel.h"
#include "dev/devices.h"
#include "dev/input.h"
#include "dev/pci.h"
#include "lib/errno.h"
#include "mm/mm.h"
#include "proc/sched.h"

// capability registers
#define CAP_CAPLENGTH 0x00
#define CAP_HCSPARAMS1 0x04
#define CAP_HCSPARAMS2 0x08
#define CAP_HCCPARAMS1 0x10
#define CAP_DBOFF 0x14
#define CAP_RTSOFF 0x18
// operational registers
#define OP_USBCMD 0x00
#define OP_USBSTS 0x04
#define OP_CRCR 0x18
#define OP_DCBAAP 0x30
#define OP_CONFIG 0x38
#define OP_PORTSC(n) (0x400 + 0x10 * (n))
#define CMD_RS (1u << 0)
#define CMD_HCRST (1u << 1)
#define STS_HCH (1u << 0)
#define STS_CNR (1u << 11)
#define PORT_CCS (1u << 0)
#define PORT_PED (1u << 1)
#define PORT_PR (1u << 4)
#define PORT_PP (1u << 9)
#define PORT_CHANGE_BITS 0x00FE0000u
// interrupter 0 (runtime registers + 0x20)
#define IR_IMAN 0x00
#define IR_ERSTSZ 0x08
#define IR_ERSTBA 0x10
#define IR_ERDP 0x18

// TRB types
#define TRB_NORMAL 1
#define TRB_SETUP 2
#define TRB_DATA 3
#define TRB_STATUS 4
#define TRB_LINK 6
#define TRB_ENABLE_SLOT 9
#define TRB_ADDRESS_DEVICE 11
#define TRB_CONFIGURE_EP 12
#define TRB_EVALUATE_CTX 13
#define TRB_EV_TRANSFER 32
#define TRB_EV_COMMAND 33
#define TRB_EV_PORT 34
#define TRB_CYCLE (1u << 0)
#define TRB_TOGGLE (1u << 1)
#define TRB_IOC (1u << 5)
#define TRB_IDT (1u << 6)
#define CC_SUCCESS 1
#define CC_SHORT_PACKET 13

#define RING_SIZE 256

struct trb {
    uint64_t param;
    uint32_t status;
    uint32_t control;
};

struct ring {
    struct trb *trbs;
    uint64_t phys;
    uint32_t idx;
    uint32_t cycle;
};

struct xhci;

// One field of a HID input report.
struct hid_field {
    bool present, abs;
    int off, size; // in bits
    int32_t min, max;
};

struct usb_hid {
    struct xhci *hc;
    int slot, dci, len;
    bool mouse;
    struct ring ring;
    uint8_t *buf; // HID_BUFS report buffers of 64 bytes, all queued at once
    uint64_t buf_phys;
    int done; // the buffer the next completion fills (they complete in order)
    // keyboards (boot protocol)
    uint8_t prev[8];
    uint8_t held_key; // for key repeat
    uint64_t held_since, last_repeat;
    // mice: report layout from the report descriptor
    int report_id;
    struct hid_field buttons, x, y, wheel;
    struct usb_hid *next;
};

struct xhci {
    volatile uint8_t *cap, *op, *rt;
    volatile uint32_t *db;
    uint32_t max_slots, max_ports;
    uint32_t ctx_size; // 32 or 64 bytes
    uint64_t *dcbaa;
    struct ring cmd;
    struct trb *events;
    uint64_t events_phys;
    uint32_t ev_idx, ev_cycle;
    struct usb_hid *hids;
};

static inline uint32_t r32(volatile uint8_t *base, uint32_t off) { return *(volatile uint32_t *)(base + off); }
static inline void w32(volatile uint8_t *base, uint32_t off, uint32_t v) { *(volatile uint32_t *)(base + off) = v; }
static inline void w64(volatile uint8_t *base, uint32_t off, uint64_t v) {
    *(volatile uint32_t *)(base + off) = (uint32_t)v;
    *(volatile uint32_t *)(base + off + 4) = (uint32_t)(v >> 32);
}

static void *dma_page(uint64_t *phys) {
    uint64_t p = pmm_alloc();
    if (phys) *phys = p;
    return p ? P2V(p) : 0;
}

static bool ring_init(struct ring *r) {
    r->trbs = dma_page(&r->phys);
    if (!r->trbs) return false;
    r->idx = 0;
    r->cycle = 1;
    struct trb *link = &r->trbs[RING_SIZE - 1];
    link->param = r->phys;
    link->control = (TRB_LINK << 10) | TRB_TOGGLE;
    return true;
}

// Queues one TRB; returns its physical address (to match completion events).
static uint64_t ring_push(struct ring *r, uint64_t param, uint32_t status, uint32_t control) {
    struct trb *t = &r->trbs[r->idx];
    t->param = param;
    t->status = status;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    t->control = (control & ~TRB_CYCLE) | r->cycle;
    uint64_t addr = r->phys + r->idx * sizeof(struct trb);
    if (++r->idx == RING_SIZE - 1) {
        struct trb *link = &r->trbs[RING_SIZE - 1];
        link->control = (link->control & ~TRB_CYCLE) | r->cycle;
        r->idx = 0;
        r->cycle ^= 1;
    }
    return addr;
}

// --- events --------------------------------------------------------------------------

static void hid_event(struct xhci *hc, struct trb *ev);

// Returns the next event, or 0 if the ring is empty.
static struct trb *next_event(struct xhci *hc) {
    struct trb *ev = &hc->events[hc->ev_idx];
    if ((ev->control & TRB_CYCLE) != hc->ev_cycle) return 0;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (++hc->ev_idx == RING_SIZE) {
        hc->ev_idx = 0;
        hc->ev_cycle ^= 1;
    }
    w64(hc->rt, 0x20 + IR_ERDP, (hc->events_phys + hc->ev_idx * sizeof(struct trb)) | (1 << 3));
    return ev;
}

// Waits for the completion of a command or transfer TRB at `trb_phys`.
static int wait_completion(struct xhci *hc, uint64_t trb_phys, uint32_t *slot_out) {
    for (uint64_t spins = 0; spins < 2000000; spins++) {
        struct trb *ev = next_event(hc);
        if (!ev) {
            pit_wait_us(10);
            continue;
        }
        uint32_t type = (ev->control >> 10) & 0x3F;
        if ((type == TRB_EV_COMMAND || type == TRB_EV_TRANSFER) && ev->param == trb_phys) {
            uint32_t cc = ev->status >> 24;
            if (slot_out) *slot_out = ev->control >> 24;
            return cc == CC_SUCCESS || cc == CC_SHORT_PACKET ? 0 : -(int)cc;
        }
        if (type == TRB_EV_TRANSFER) hid_event(hc, ev);
    }
    return -ETIMEDOUT;
}

static int command(struct xhci *hc, uint64_t param, uint32_t control, uint32_t *slot_out) {
    uint64_t t = ring_push(&hc->cmd, param, 0, control);
    hc->db[0] = 0;
    return wait_completion(hc, t, slot_out);
}

// --- device contexts -------------------------------------------------------------------

static uint32_t *ctx(struct xhci *hc, void *base, int index) {
    return (uint32_t *)((uint8_t *)base + index * hc->ctx_size);
}

struct usb_dev {
    int slot, port, speed;
    int max_dci; // highest endpoint context in use
    struct ring ep0;
    void *in_ctx; // input context: [control, slot, ep0, ep1 ...]
    uint64_t in_ctx_phys;
    void *out_ctx;
    uint8_t *buf; // one page for descriptors
    uint64_t buf_phys;
};

static int control(struct xhci *hc, struct usb_dev *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                   uint16_t len) {
    bool in = type & 0x80;
    uint64_t setup = type | (req << 8) | ((uint64_t)value << 16) | ((uint64_t)index << 32) | ((uint64_t)len << 48);
    uint32_t trt = len ? (in ? 3 : 2) : 0;
    ring_push(&d->ep0, setup, 8, (TRB_SETUP << 10) | TRB_IDT | (trt << 16));
    if (len) ring_push(&d->ep0, d->buf_phys, len, (TRB_DATA << 10) | (in ? 1u << 16 : 0));
    uint64_t st = ring_push(&d->ep0, 0, 0, (TRB_STATUS << 10) | TRB_IOC | ((len && in) ? 0 : 1u << 16));
    hc->db[d->slot] = 1; // endpoint 0 is DCI 1
    return wait_completion(hc, st, 0);
}

static int ep0_packet_size(int speed) { return speed == 4 ? 512 : speed == 3 ? 64 : 8; }

static int address_device(struct xhci *hc, struct usb_dev *d) {
    memset(d->in_ctx, 0, PAGE_SIZE);
    uint32_t *icc = ctx(hc, d->in_ctx, 0), *slot = ctx(hc, d->in_ctx, 1), *ep0 = ctx(hc, d->in_ctx, 2);
    icc[1] = 0x3; // add slot context and EP0
    slot[0] = (1u << 27) | ((uint32_t)d->speed << 20); // one context entry, speed
    slot[1] = (uint32_t)d->port << 16;                  // root hub port number
    ep0[1] = (3u << 1) | (4u << 3) | ((uint32_t)ep0_packet_size(d->speed) << 16); // CErr=3, control EP
    ep0[2] = (uint32_t)d->ep0.phys | 1; // dequeue pointer + DCS
    ep0[3] = (uint32_t)(d->ep0.phys >> 32);
    ep0[4] = 8; // average TRB length
    hc->dcbaa[d->slot] = V2P(d->out_ctx);
    return command(hc, d->in_ctx_phys, (TRB_ADDRESS_DEVICE << 10) | ((uint32_t)d->slot << 24), 0);
}

static int set_ep0_packet_size(struct xhci *hc, struct usb_dev *d, int mps) {
    memset(d->in_ctx, 0, PAGE_SIZE);
    uint32_t *icc = ctx(hc, d->in_ctx, 0), *ep0 = ctx(hc, d->in_ctx, 2);
    icc[1] = 0x2;
    ep0[1] = (3u << 1) | (4u << 3) | ((uint32_t)mps << 16);
    return command(hc, d->in_ctx_phys, (TRB_EVALUATE_CTX << 10) | ((uint32_t)d->slot << 24), 0);
}

// --- HID keyboards and mice ---------------------------------------------------------------

// HID keyboard usage IDs (0x00..0x65) to Linux key codes.
static const uint8_t usage_keys[0x66] = {
    0,   0,   0,   0,   30,  48,  46,  32,  18,  33,  34,  35,  23,  36,  37,  38,  // 0x00
    50,  49,  24,  25,  16,  19,  31,  20,  22,  47,  17,  45,  21,  44,  2,   3,   // 0x10
    4,   5,   6,   7,   8,   9,   10,  11,  28,  1,   14,  15,  57,  12,  13,  26,  // 0x20
    27,  43,  43,  39,  40,  41,  51,  52,  53,  58,  59,  60,  61,  62,  63,  64,  // 0x30
    65,  66,  67,  68,  87,  88,  99,  70,  119, 110, 102, 104, 111, 107, 109, 106, // 0x40
    105, 108, 103, 69,  98,  55,  74,  78,  96,  79,  80,  81,  75,  76,  77,  71,  // 0x50
    72,  73,  82,  83,  86,  127,                                                   // 0x60
};
// Modifier bits of the boot report: left ctrl, shift, alt, meta, then right.
static const uint8_t modifier_keys[8] = {29, 42, 56, 125, 97, 54, 100, 126};

// Several transfers stay queued so a burst of reports (fast typing while the
// poll thread is behind) is not limited to one per poll.
#define HID_BUFS 8

static void hid_queue(struct usb_hid *h, int i) {
    ring_push(&h->ring, h->buf_phys + i * 64, h->len, (TRB_NORMAL << 10) | TRB_IOC);
    h->hc->db[h->slot] = h->dci;
}

static bool in_report(const uint8_t *r, uint8_t u) {
    for (int i = 2; i < 8; i++)
        if (r[i] == u) return true;
    return false;
}

static void kbd_report(struct usb_hid *k, const uint8_t *r) {
    if (r[2] == 1) return; // rollover error: too many keys held
    uint8_t changed = r[0] ^ k->prev[0];
    for (int i = 0; i < 8; i++)
        if (changed & (1 << i)) input_key(modifier_keys[i], (r[0] >> i) & 1);
    for (int i = 2; i < 8; i++) // released
        if (k->prev[i] >= 4 && k->prev[i] < sizeof(usage_keys) && !in_report(r, k->prev[i]))
            input_key(usage_keys[k->prev[i]], 0);
    for (int i = 2; i < 8; i++) { // pressed
        uint8_t u = r[i];
        if (u < 4 || u >= sizeof(usage_keys) || in_report(k->prev, u)) continue;
        input_key(usage_keys[u], 1);
        k->held_key = u;
        k->held_since = k->last_repeat = timer_ticks();
    }
    if (!in_report(r, k->held_key)) k->held_key = 0;
    memcpy(k->prev, r, 8);
}

static void key_repeat(struct usb_hid *k) {
    if (!k->held_key) return;
    uint64_t now = timer_ticks(), hz = timer_hz();
    if (now - k->held_since < hz / 2 || now - k->last_repeat < hz / 30) return; // 500 ms delay, ~30/s
    k->last_repeat = now;
    input_key(usage_keys[k->held_key], 1); // already down: the input layer reports a repeat
}

static int32_t get_bits(const uint8_t *r, int len, int off, int size, bool sign) {
    uint32_t v = 0;
    for (int i = 0; i < size && i < 32; i++) {
        int bit = off + i;
        if (bit / 8 >= len) break;
        v |= (uint32_t)((r[bit / 8] >> (bit % 8)) & 1) << i;
    }
    // size 0 (a malformed report descriptor) has no sign bit to extend
    if (sign && size > 0 && size < 32 && (v & (1u << (size - 1)))) v |= ~0u << size;
    return (int32_t)v;
}

static int32_t field_value(const struct hid_field *f, const uint8_t *r, int len) {
    return f->present ? get_bits(r, len, f->off, f->size, f->min < 0) : 0;
}

static void mouse_report(struct usb_hid *m, const uint8_t *r, int len) {
    if (m->report_id) {
        if (len < 1 || r[0] != m->report_id) return;
        r++;
        len--;
    }
    int buttons = 0;
    for (int i = 0; i < m->buttons.size && i < 3; i++)
        if (get_bits(r, len, m->buttons.off + i, 1, false)) buttons |= 1 << i;
    int32_t x = field_value(&m->x, r, len), y = field_value(&m->y, r, len);
    int32_t wheel = field_value(&m->wheel, r, len);
    if (m->x.abs) {
        int64_t rx = m->x.max > m->x.min ? m->x.max - m->x.min : 1, ry = m->y.max > m->y.min ? m->y.max - m->y.min : 1;
        input_pointer_abs((int)((x - m->x.min) * (int64_t)ABS_MAX_VALUE / rx),
                          (int)((y - m->y.min) * (int64_t)ABS_MAX_VALUE / ry), wheel, buttons);
    } else {
        input_pointer_rel(x, y, wheel, buttons);
    }
}

static void hid_event(struct xhci *hc, struct trb *ev) {
    uint32_t slot = ev->control >> 24, dci = (ev->control >> 16) & 0x1F;
    for (struct usb_hid *h = hc->hids; h; h = h->next) {
        if (h->slot != (int)slot || h->dci != (int)dci) continue;
        uint32_t cc = ev->status >> 24;
        int got = h->len - (int)(ev->status & 0xFFFFFF); // the event holds the bytes not transferred
        uint8_t *buf = h->buf + h->done * 64;
        if (cc == CC_SUCCESS || cc == CC_SHORT_PACKET) {
            if (h->mouse) mouse_report(h, buf, got);
            else kbd_report(h, buf);
        } else {
            kprintf("xhci: slot %u endpoint %u: transfer failed, code %u\n", slot, dci, cc);
        }
        hid_queue(h, h->done);
        h->done = (h->done + 1) % HID_BUFS;
    }
}

// Finds the buttons, X, Y and wheel in a HID report descriptor (the first
// report that has an X axis).
static bool parse_report_desc(struct usb_hid *m, const uint8_t *d, int len) {
    uint32_t page = 0, usages[16], umin = 0, umax = 0;
    int nusages = 0, rsize = 0, rcount = 0, id = 0, bitpos = 0;
    int32_t lmin = 0, lmax = 0;
    bool have_range = false;
    for (int i = 0; i < len;) {
        uint8_t prefix = d[i++];
        if (prefix == 0xFE) { // long item
            if (i < len) i += 2 + d[i];
            continue;
        }
        int size = prefix & 3;
        if (size == 3) size = 4;
        if (i + size > len) break;
        uint32_t u = 0;
        for (int k = 0; k < size; k++) u |= (uint32_t)d[i + k] << (8 * k);
        int32_t sv = size == 1 ? (int8_t)u : size == 2 ? (int16_t)u : (int32_t)u;
        i += size;
        int type = (prefix >> 2) & 3, tag = prefix >> 4;
        if (type == 1) { // global
            switch (tag) {
            case 0: page = u; break;
            case 1: lmin = sv; break;
            case 2: lmax = sv; break;
            case 7: rsize = u; break;
            case 8:
                if ((int)u != id) bitpos = 0;
                id = u;
                break;
            case 9: rcount = u; break;
            }
        } else if (type == 2) { // local
            uint32_t full = size == 4 ? u : (page << 16) | u;
            if (tag == 0 && nusages < 16) usages[nusages++] = full;
            if (tag == 1) umin = full, have_range = true;
            if (tag == 2) umax = full;
        } else if (type == 0) { // main
            if (tag == 8) { // input
                bool constant = u & 1, rel = u & 4;
                int32_t mn = lmin, mx = lmax;
                if (mn >= 0 && mx < mn) mx = (int32_t)(mx & ((1u << (8 * size)) - 1)); // unsigned max
                for (int k = 0; k < rcount && !constant; k++) {
                    uint32_t usage = k < nusages ? usages[k] : have_range ? umin + k : nusages ? usages[nusages - 1] : 0;
                    if (have_range && usage > umax) usage = umax;
                    struct hid_field f = {true, !rel, bitpos + k * rsize, rsize, mn, mx};
                    if ((usage >> 16) == 9 && !m->buttons.present) {
                        f.size = rcount; // all the buttons, one bit each
                        if (rsize == 1) m->buttons = f;
                    } else if (usage == 0x10030 && !m->x.present) {
                        m->x = f;
                        m->report_id = id;
                    } else if (usage == 0x10031 && !m->y.present) {
                        m->y = f;
                    } else if (usage == 0x10038 && !m->wheel.present) {
                        m->wheel = f;
                    }
                }
                bitpos += rsize * rcount;
            }
            nusages = 0;
            have_range = false;
        }
    }
    return m->x.present && m->y.present;
}

struct hid_iface {
    int iface, subclass, protocol, report_len;
    int ep, mps, interval;
};

// Collects the HID interfaces with an interrupt-IN endpoint.
static int find_hids(const uint8_t *cfg, int len, struct hid_iface *out, int max) {
    int n = 0;
    struct hid_iface cur = {.iface = -1};
    for (int off = 0; off + 2 <= len && cfg[off]; off += cfg[off]) {
        const uint8_t *d = cfg + off;
        if (d[1] == 4) { // interface
            cur = (struct hid_iface){.iface = -1};
            if (d[5] == 3) cur = (struct hid_iface){d[2], d[6], d[7], 0, -1, 0, 0};
        } else if (d[1] == 0x21 && cur.iface >= 0 && off + 9 <= len) { // HID descriptor
            cur.report_len = d[7] | (d[8] << 8);
        } else if (d[1] == 5 && cur.iface >= 0 && cur.ep < 0 && (d[2] & 0x80) && (d[3] & 3) == 3) {
            cur.ep = d[2] & 0xF;
            cur.mps = d[4] | (d[5] << 8);
            cur.interval = d[6];
            if (n < max) out[n++] = cur;
        }
    }
    return n;
}

static int xhci_interval(int speed, int binterval) {
    if (speed >= 3) return binterval ? binterval - 1 : 0; // already 2^(n-1) microframes
    int frames = binterval ? binterval : 1, iv = 3;      // frames -> 125 us units, log2
    while ((1 << iv) < frames * 8 && iv < 10) iv++;
    return iv;
}

static void setup_hid(struct xhci *hc, struct usb_dev *d, const struct hid_iface *hi) {
    bool keyboard = hi->subclass == 1 && hi->protocol == 1;
    if (!keyboard && hi->protocol == 1) return; // a keyboard without the boot protocol
    struct usb_hid *h = kzalloc(sizeof(*h));
    if (!h || !ring_init(&h->ring) || !(h->buf = dma_page(&h->buf_phys))) return;
    h->hc = hc;
    h->slot = d->slot;
    h->dci = hi->ep * 2 + 1;
    h->len = keyboard ? 8 : (hi->mps < 64 ? hi->mps : 64);
    h->mouse = !keyboard;

    control(hc, d, 0x21, 0x0A, 0, hi->iface, 0); // SET_IDLE: only report changes
    if (keyboard) {
        control(hc, d, 0x21, 0x0B, 0, hi->iface, 0); // SET_PROTOCOL: boot
    } else {
        int rl = hi->report_len > 0 && hi->report_len <= (int)PAGE_SIZE ? hi->report_len : 0;
        bool ok = rl && !control(hc, d, 0x81, 6, 0x2200, hi->iface, rl) && parse_report_desc(h, d->buf, rl);
        if (!ok && hi->subclass == 1) { // fall back to the boot mouse report
            control(hc, d, 0x21, 0x0B, 0, hi->iface, 0);
            h->report_id = 0;
            h->buttons = (struct hid_field){true, false, 0, 3, 0, 1};
            h->x = (struct hid_field){true, false, 8, 8, -127, 127};
            h->y = (struct hid_field){true, false, 16, 8, -127, 127};
            h->wheel = (struct hid_field){0};
        } else if (!ok) {
            return; // not a pointing device we understand
        }
    }

    if (h->dci > d->max_dci) d->max_dci = h->dci;
    memset(d->in_ctx, 0, PAGE_SIZE);
    uint32_t *icc = ctx(hc, d->in_ctx, 0), *slot = ctx(hc, d->in_ctx, 1), *epc = ctx(hc, d->in_ctx, 1 + h->dci);
    icc[1] = 1 | (1u << h->dci);
    memcpy(slot, ctx(hc, d->out_ctx, 0), hc->ctx_size);
    slot[0] = (slot[0] & ~(0x1Fu << 27)) | ((uint32_t)d->max_dci << 27);
    slot[3] = 0;
    epc[0] = (uint32_t)xhci_interval(d->speed, hi->interval) << 16;
    epc[1] = (3u << 1) | (7u << 3) | ((uint32_t)hi->mps << 16); // CErr=3, interrupt IN
    epc[2] = (uint32_t)h->ring.phys | 1;
    epc[3] = (uint32_t)(h->ring.phys >> 32);
    epc[4] = (uint32_t)h->len | ((uint32_t)hi->mps << 16); // average TRB length, max ESIT payload
    if (command(hc, d->in_ctx_phys, (TRB_CONFIGURE_EP << 10) | ((uint32_t)d->slot << 24), 0)) {
        kprintf("xhci: configuring a HID endpoint failed\n");
        return;
    }
    h->next = hc->hids;
    hc->hids = h;
    for (int i = 0; i < HID_BUFS; i++) hid_queue(h, i);
    kprintf("usb: %s on port %d\n", keyboard ? "keyboard" : h->x.abs ? "tablet" : "mouse", d->port);
}

static void enumerate_port(struct xhci *hc, int port) {
    uint32_t sc = r32(hc->op, OP_PORTSC(port - 1));
    if (!(sc & PORT_CCS)) return;
    if (!(sc & PORT_PED)) { // USB 2 ports need a reset to enable; USB 3 ports enable themselves
        w32(hc->op, OP_PORTSC(port - 1), (sc & ~(PORT_PED | PORT_CHANGE_BITS)) | PORT_PR);
        for (int i = 0; i < 1000 && !(r32(hc->op, OP_PORTSC(port - 1)) & PORT_PED); i++) pit_wait_us(1000);
        sc = r32(hc->op, OP_PORTSC(port - 1));
        w32(hc->op, OP_PORTSC(port - 1), (sc & ~PORT_PED) | PORT_CHANGE_BITS); // ack changes
        if (!(sc & PORT_PED)) return;
    }

    struct usb_dev *d = kzalloc(sizeof(*d));
    if (!d) return;
    d->port = port;
    d->speed = (sc >> 10) & 0xF;
    uint32_t slot;
    if (command(hc, 0, TRB_ENABLE_SLOT << 10, &slot) || !slot) return;
    d->slot = slot;
    if (!ring_init(&d->ep0) || !(d->in_ctx = dma_page(&d->in_ctx_phys)) || !(d->out_ctx = dma_page(0)) ||
        !(d->buf = dma_page(&d->buf_phys)))
        return;
    if (address_device(hc, d)) {
        kprintf("xhci: port %d: address device failed\n", port);
        return;
    }
    // device descriptor: first 8 bytes to learn EP0's packet size, then all of it
    if (control(hc, d, 0x80, 6, 0x0100, 0, 8)) return;
    int mps = d->speed == 4 ? 1 << d->buf[7] : d->buf[7];
    if (mps != ep0_packet_size(d->speed) && set_ep0_packet_size(hc, d, mps)) return;
    if (control(hc, d, 0x80, 6, 0x0100, 0, 18)) return;
    uint16_t vendor = d->buf[8] | (d->buf[9] << 8), product = d->buf[10] | (d->buf[11] << 8);

    if (control(hc, d, 0x80, 6, 0x0200, 0, 9)) return; // configuration descriptor header
    uint16_t total = d->buf[2] | (d->buf[3] << 8);
    if (total > PAGE_SIZE) total = PAGE_SIZE;
    if (control(hc, d, 0x80, 6, 0x0200, 0, total)) return;
    int cfg = d->buf[5];
    static const char *speeds[] = {"?", "full", "low", "high", "super", "super+"};
    kprintf("usb: port %d: device %04x:%04x, %s speed\n", port, vendor, product, speeds[d->speed < 6 ? d->speed : 0]);

    struct hid_iface hids[4];
    int n = find_hids(d->buf, total, hids, 4);
    if (!n || control(hc, d, 0x00, 9, cfg, 0, 0)) return; // SET_CONFIGURATION
    d->max_dci = 1;
    for (int i = 0; i < n; i++) setup_hid(hc, d, &hids[i]);
}

static void poll_thread(void *arg) {
    struct xhci *hc = arg;
    for (;;) {
        struct trb *ev;
        while ((ev = next_event(hc))) {
            uint32_t type = (ev->control >> 10) & 0x3F;
            if (type == TRB_EV_TRANSFER) hid_event(hc, ev);
            // port status changes (hot plug) are not handled yet
        }
        for (struct usb_hid *h = hc->hids; h; h = h->next)
            if (!h->mouse) key_repeat(h);
        thread_sleep_ticks(1);
    }
}

// Takes the controller from the firmware (USB legacy support capability).
static void bios_handoff(struct xhci *hc) {
    uint32_t xecp = (r32(hc->cap, CAP_HCCPARAMS1) >> 16) << 2;
    while (xecp) {
        uint32_t v = r32(hc->cap, xecp);
        if ((v & 0xFF) == 1) {
            w32(hc->cap, xecp, v | (1u << 24)); // OS owned
            for (int i = 0; i < 1000 && (r32(hc->cap, xecp) & (1u << 16)); i++) pit_wait_us(1000);
            w32(hc->cap, xecp + 4, r32(hc->cap, xecp + 4) & 0xFFFF1FEE); // SMIs off
            return;
        }
        uint32_t next = (v >> 8) & 0xFF;
        xecp = next ? xecp + next * 4 : 0;
    }
}

static void init_controller(struct pci_dev *pd) {
    uint64_t size, phys = pci_bar(pd, 0, &size);
    if (!phys) return;
    pci_enable(pd);
    struct xhci *hc = kzalloc(sizeof(*hc));
    if (!hc) return;
    hc->cap = vmm_map_mmio(phys, size, CACHE_UC);
    hc->op = hc->cap + (r32(hc->cap, CAP_CAPLENGTH) & 0xFF);
    hc->rt = hc->cap + (r32(hc->cap, CAP_RTSOFF) & ~0x1Fu);
    hc->db = (volatile uint32_t *)(hc->cap + (r32(hc->cap, CAP_DBOFF) & ~0x3u));
    uint32_t hcs1 = r32(hc->cap, CAP_HCSPARAMS1), hcs2 = r32(hc->cap, CAP_HCSPARAMS2);
    hc->max_slots = hcs1 & 0xFF;
    hc->max_ports = hcs1 >> 24;
    hc->ctx_size = (r32(hc->cap, CAP_HCCPARAMS1) & (1 << 2)) ? 64 : 32;

    bios_handoff(hc);
    w32(hc->op, OP_USBCMD, r32(hc->op, OP_USBCMD) & ~CMD_RS);
    for (int i = 0; i < 100 && !(r32(hc->op, OP_USBSTS) & STS_HCH); i++) pit_wait_us(1000);
    w32(hc->op, OP_USBCMD, CMD_HCRST);
    for (int i = 0; i < 1000 && (r32(hc->op, OP_USBCMD) & CMD_HCRST); i++) pit_wait_us(1000);
    for (int i = 0; i < 1000 && (r32(hc->op, OP_USBSTS) & STS_CNR); i++) pit_wait_us(1000);

    w32(hc->op, OP_CONFIG, hc->max_slots);
    uint64_t dcbaa_phys;
    hc->dcbaa = dma_page(&dcbaa_phys);
    uint32_t scratch = ((hcs2 >> 27) & 0x1F) | (((hcs2 >> 21) & 0x1F) << 5);
    if (scratch) {
        uint64_t arr_phys;
        uint64_t *arr = dma_page(&arr_phys);
        for (uint32_t i = 0; i < scratch && i < 512; i++) arr[i] = pmm_alloc();
        hc->dcbaa[0] = arr_phys;
    }
    w64(hc->op, OP_DCBAAP, dcbaa_phys);

    ring_init(&hc->cmd);
    w64(hc->op, OP_CRCR, hc->cmd.phys | 1);

    hc->events = dma_page(&hc->events_phys);
    uint64_t erst_phys;
    uint64_t *erst = dma_page(&erst_phys);
    erst[0] = hc->events_phys;
    erst[1] = RING_SIZE;
    hc->ev_cycle = 1;
    w32(hc->rt, 0x20 + IR_ERSTSZ, 1);
    w64(hc->rt, 0x20 + IR_ERDP, hc->events_phys);
    w64(hc->rt, 0x20 + IR_ERSTBA, erst_phys);

    w32(hc->op, OP_USBCMD, CMD_RS);
    for (int i = 0; i < 100 && (r32(hc->op, OP_USBSTS) & STS_HCH); i++) pit_wait_us(1000);
    kprintf("xhci: %u ports, %u slots\n", hc->max_ports, hc->max_slots);

    pit_wait_us(50000); // let attached devices report their connection
    for (uint32_t p = 1; p <= hc->max_ports; p++) enumerate_port(hc, p);
    struct thread *t = kthread_create("xhci", poll_thread, hc);
    if (t) thread_make_runnable(t);
}

void xhci_init(void) {
    for (struct pci_dev *d = 0; (d = pci_find_class(d, 0x0C, 0x03, 0x30));) init_controller(d);
}
