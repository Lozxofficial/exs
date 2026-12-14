// xHCI (USB 3) host controller driver with HID keyboards, mice and hubs.
//
// Devices can sit on the controller's root ports or behind USB 2 hubs (up to
// four hubs deep), and can be plugged in and out while exs runs. Control
// transfers do enumeration; HID devices report over interrupt-IN transfers.
// A kernel thread polls the event ring, the hubs' ports and halted endpoints.
//
// Things that only show up on real machines are handled here too: ports that
// need power switched on, endpoints that halt on a STALL (many mice refuse
// SET_IDLE) or a transmission error, Intel chipsets that start with their
// USB 2 ports routed to the EHCI controller, and the firmware's legacy USB
// support (it emulates a PS/2 keyboard and mouse until the OS takes over).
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
#define HCC_AC64 (1u << 0)
#define HCC_PPC (1u << 3)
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
#define PORT_CSC (1u << 17)
#define PORT_PRC (1u << 21)
#define PORT_CHANGE_BITS 0x00FE0000u
// PORTSC bits that keep their value when written back (read-only ones and the
// ones software sets); everything else is write-1-to-clear or acts on a 1.
#define PORT_RO ((1u << 0) | (1u << 3) | (0xFu << 10) | (1u << 30))
#define PORT_RWS ((0xFu << 5) | (1u << 9) | (3u << 14) | (7u << 25))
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
#define TRB_DISABLE_SLOT 10
#define TRB_ADDRESS_DEVICE 11
#define TRB_CONFIGURE_EP 12
#define TRB_EVALUATE_CTX 13
#define TRB_RESET_EP 14
#define TRB_STOP_EP 15
#define TRB_SET_TR_DEQ 16
#define TRB_EV_TRANSFER 32
#define TRB_EV_COMMAND 33
#define TRB_EV_PORT 34
#define TRB_CYCLE (1u << 0)
#define TRB_TOGGLE (1u << 1)
#define TRB_IOC (1u << 5)
#define TRB_IDT (1u << 6)
// completion codes
#define CC_SUCCESS 1
#define CC_STALL 6
#define CC_SHORT_PACKET 13
#define CC_STOPPED 26
#define CC_STOPPED_LENGTH 27

// endpoint states (endpoint context dword 0, bits 0-2)
#define EP_RUNNING 1
#define EP_HALTED 2

#define RING_SIZE 256
#define MAX_TIER 4      // hubs between a device and the root port (the route string has 5 levels)
#define HUB_POLL_MS 250 // how often hub ports are checked for devices coming and going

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

struct usb_dev {
    struct xhci *hc;
    int slot, port, speed; // port: the root port the device is reached through
    int tier;              // hubs between the device and the root port
    uint32_t route;        // route string: a hub port number for each tier
    struct usb_dev *parent; // the hub it is plugged into, 0 for a root port
    int parent_port;
    int tt_slot, tt_port; // a full/low-speed device's transaction translator (high-speed hub)
    int max_dci;          // highest endpoint context in use
    int hub_ports;        // a USB 2 hub: its number of ports; 0 for anything else
    struct ring ep0;
    void *in_ctx; // input context: [control, slot, ep0, ep1 ...]
    uint64_t in_ctx_phys;
    void *out_ctx;
    uint64_t out_ctx_phys;
    uint8_t *buf; // one page for descriptors
    uint64_t buf_phys;
    char where[24]; // "3" for root port 3, "3.2" for port 2 of a hub on it
    struct usb_dev *next;
};

// One field of a HID input report.
struct hid_field {
    bool present, abs;
    int off, size; // in bits
    int32_t min, max;
};

struct usb_hid {
    struct xhci *hc;
    struct usb_dev *dev;
    int slot, dci, len, ep_addr;
    bool mouse;
    int input_id; // in the /proc/input list
    int halted;   // completion code of a failed transfer: the endpoint needs resetting
    int failures; // resets in a row without a good report in between
    struct ring ring;
    uint8_t *buf; // HID_BUFS report buffers of 64 bytes, all queued at once
    uint64_t buf_phys;
    int done; // the buffer the next completion fills (they complete in order)
    // keyboards (boot protocol)
    uint8_t prev[8];
    uint8_t held_key; // for key repeat
    uint64_t held_since, last_repeat;
    // mice: report layout from the report descriptor
    int report_id, buttons_down;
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
    struct usb_dev *devs;
    struct usb_dev **root; // the device on each root port (1-based)
    uint8_t *port_changed; // root ports with a port status change event to look at
    bool any_port_changed;
    uint64_t next_hub_poll;
};

static inline uint32_t r32(volatile uint8_t *base, uint32_t off) { return *(volatile uint32_t *)(base + off); }
static inline void w32(volatile uint8_t *base, uint32_t off, uint32_t v) { *(volatile uint32_t *)(base + off) = v; }
static inline void w64(volatile uint8_t *base, uint32_t off, uint64_t v) {
    *(volatile uint32_t *)(base + off) = (uint32_t)v;
    *(volatile uint32_t *)(base + off + 4) = (uint32_t)(v >> 32);
}

static void *dma_page(uint64_t *phys) {
    uint64_t p = pmm_alloc(); // zeroed
    if (phys) *phys = p;
    return p ? P2V(p) : 0;
}

static void free_page(void *virt) {
    if (virt) pmm_free(V2P(virt));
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

// Where the next TRB goes, with the cycle state, for Set TR Dequeue Pointer.
static uint64_t ring_enqueue_ptr(const struct ring *r) { return (r->phys + r->idx * sizeof(struct trb)) | r->cycle; }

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

static uint32_t event_type(const struct trb *ev) { return (ev->control >> 10) & 0x3F; }

// Events nobody is waiting for: HID reports and ports changing.
static void other_event(struct xhci *hc, struct trb *ev) {
    uint32_t type = event_type(ev);
    if (type == TRB_EV_TRANSFER) {
        hid_event(hc, ev);
    } else if (type == TRB_EV_PORT) {
        uint32_t port = (uint32_t)(ev->param >> 24) & 0xFF;
        if (port >= 1 && port <= hc->max_ports) {
            hc->port_changed[port] = 1;
            hc->any_port_changed = true;
        }
    }
}

#define WAIT_SPINS 300000 // ~3 s of 10 us waits

// Waits for the completion of the command TRB at `trb_phys`.
static int wait_command(struct xhci *hc, uint64_t trb_phys, uint32_t *slot_out) {
    for (uint32_t spins = 0; spins < WAIT_SPINS; spins++) {
        struct trb *ev = next_event(hc);
        if (!ev) {
            pit_wait_us(10);
            continue;
        }
        if (event_type(ev) == TRB_EV_COMMAND && ev->param == trb_phys) {
            uint32_t cc = ev->status >> 24;
            if (slot_out) *slot_out = ev->control >> 24;
            return cc == CC_SUCCESS ? 0 : -(int)cc;
        }
        other_event(hc, ev);
    }
    return -ETIMEDOUT;
}

// Waits for a transfer event on (slot, dci) that is for `trb_phys` or reports
// an error (an error event can name any TRB of the transfer, such as the setup
// stage of a control transfer that the device STALLed).
static int wait_transfer(struct xhci *hc, int slot, int dci, uint64_t trb_phys) {
    for (uint32_t spins = 0; spins < WAIT_SPINS; spins++) {
        struct trb *ev = next_event(hc);
        if (!ev) {
            pit_wait_us(10);
            continue;
        }
        if (event_type(ev) == TRB_EV_TRANSFER && (int)(ev->control >> 24) == slot &&
            (int)((ev->control >> 16) & 0x1F) == dci) {
            uint32_t cc = ev->status >> 24;
            if (cc == CC_STOPPED || cc == CC_STOPPED_LENGTH) continue; // left over from resetting the endpoint
            if (cc == CC_SUCCESS || cc == CC_SHORT_PACKET) {
                if (ev->param == trb_phys) return 0;
                continue; // a short data stage; the status stage is still to come
            }
            return -(int)cc;
        }
        other_event(hc, ev);
    }
    return -ETIMEDOUT;
}

static int command(struct xhci *hc, uint64_t param, uint32_t control, uint32_t *slot_out) {
    uint64_t t = ring_push(&hc->cmd, param, 0, control);
    hc->db[0] = 0;
    return wait_command(hc, t, slot_out);
}

// --- device contexts -------------------------------------------------------------------

static uint32_t *ctx(struct xhci *hc, void *base, int index) {
    return (uint32_t *)((uint8_t *)base + index * hc->ctx_size);
}

// Gets a halted or stuck endpoint going again from the next TRB to be queued
// (whatever was queued before is dropped).
static void reset_endpoint(struct xhci *hc, struct usb_dev *d, int dci, struct ring *ring) {
    uint32_t state = ctx(hc, d->out_ctx, dci)[0] & 7;
    uint32_t sd = ((uint32_t)d->slot << 24) | ((uint32_t)dci << 16);
    if (state == EP_HALTED) command(hc, 0, (TRB_RESET_EP << 10) | sd, 0);
    else if (state == EP_RUNNING) command(hc, 0, (TRB_STOP_EP << 10) | sd, 0);
    command(hc, ring_enqueue_ptr(ring), (TRB_SET_TR_DEQ << 10) | sd, 0);
}

static int control(struct xhci *hc, struct usb_dev *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                   uint16_t len) {
    bool in = type & 0x80;
    uint64_t setup = type | (req << 8) | ((uint64_t)value << 16) | ((uint64_t)index << 32) | ((uint64_t)len << 48);
    uint32_t trt = len ? (in ? 3 : 2) : 0;
    ring_push(&d->ep0, setup, 8, (TRB_SETUP << 10) | TRB_IDT | (trt << 16));
    if (len) ring_push(&d->ep0, d->buf_phys, len, (TRB_DATA << 10) | (in ? 1u << 16 : 0));
    uint64_t st = ring_push(&d->ep0, 0, 0, (TRB_STATUS << 10) | TRB_IOC | ((len && in) ? 0 : 1u << 16));
    hc->db[d->slot] = 1; // endpoint 0 is DCI 1
    int r = wait_transfer(hc, d->slot, 1, st);
    // A STALL (the device does not support the request) or an error halts
    // endpoint 0 on the controller's side: without a reset every later
    // request on it would fail too.
    if (r) reset_endpoint(hc, d, 1, &d->ep0);
    return r;
}

static int ep0_packet_size(int speed) { return speed == 4 ? 512 : speed == 3 ? 64 : 8; }

static int address_device(struct xhci *hc, struct usb_dev *d) {
    memset(d->in_ctx, 0, PAGE_SIZE);
    uint32_t *icc = ctx(hc, d->in_ctx, 0), *slot = ctx(hc, d->in_ctx, 1), *ep0 = ctx(hc, d->in_ctx, 2);
    icc[1] = 0x3; // add slot context and EP0
    slot[0] = (1u << 27) | ((uint32_t)d->speed << 20) | (d->route & 0xFFFFF); // one context entry
    slot[1] = (uint32_t)d->port << 16;                                       // root hub port number
    slot[2] = (uint32_t)d->tt_slot | ((uint32_t)d->tt_port << 8);
    ep0[1] = (3u << 1) | (4u << 3) | ((uint32_t)ep0_packet_size(d->speed) << 16); // CErr=3, control EP
    ep0[2] = (uint32_t)d->ep0.phys | 1; // dequeue pointer + DCS
    ep0[3] = (uint32_t)(d->ep0.phys >> 32);
    ep0[4] = 8; // average TRB length
    hc->dcbaa[d->slot] = d->out_ctx_phys;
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
        if (len < 1 || r[0] != m->report_id) return; // another report of the device (media keys, ...)
        r++;
        len--;
    }
    int buttons = 0;
    for (int i = 0; i < m->buttons.size && i < 3; i++)
        if (get_bits(r, len, m->buttons.off + i, 1, false)) buttons |= 1 << i;
    int32_t x = field_value(&m->x, r, len), y = field_value(&m->y, r, len);
    int32_t wheel = field_value(&m->wheel, r, len);
    m->buttons_down = buttons;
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
        if (cc == CC_STOPPED || cc == CC_STOPPED_LENGTH || h->halted) return; // being reset
        if (cc != CC_SUCCESS && cc != CC_SHORT_PACKET) {
            // The endpoint has halted (STALL, babble, a transmission error):
            // the poll thread resets it, or drops the device if it was unplugged.
            h->halted = (int)cc;
            return;
        }
        int got = h->len - (int)(ev->status & 0xFFFFFF); // the event holds the bytes not transferred
        uint8_t *buf = h->buf + h->done * 64;
        if (h->mouse) mouse_report(h, buf, got);
        else kbd_report(h, buf);
        h->failures = 0;
        input_device_report(h->input_id);
        hid_queue(h, h->done);
        h->done = (h->done + 1) % HID_BUFS;
        return;
    }
}

static void hid_restart(struct usb_hid *h) {
    struct xhci *hc = h->hc;
    if (++h->failures > 20) {
        if (h->failures == 21) kprintf("usb %s: endpoint keeps failing (code %d), giving up\n", h->dev->where, h->halted);
        return;
    }
    if (h->halted == CC_STALL) control(hc, h->dev, 0x02, 1, 0, (uint16_t)h->ep_addr, 0); // CLEAR_FEATURE(ENDPOINT_HALT)
    reset_endpoint(hc, h->dev, h->dci, &h->ring);
    h->halted = 0;
    h->done = 0;
    for (int i = 0; i < HID_BUFS; i++) hid_queue(h, i);
}

// Finds the buttons, X, Y and wheel of a mouse in a HID report descriptor:
// the first report with an X axis in a Mouse or Pointer application
// collection (so not the finger positions of a touchpad's multi-touch report
// or a touchscreen). Returns the longest input report in bytes, 0 if there is
// no mouse.
static int parse_report_desc(struct usb_hid *m, const uint8_t *d, int len) {
    uint32_t page = 0, usages[16], umin = 0, umax = 0, app = 0;
    int nusages = 0, rsize = 0, rcount = 0, id = 0, depth = 0, max_bits = 0, buttons_id = 0;
    static uint16_t bits[256]; // input bits so far in each report (by id); the poll thread is the only user
    memset(bits, 0, sizeof(bits));
    int32_t lmin = 0, lmax = 0;
    bool have_range = false, ids = false;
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
                id = u & 0xFF;
                ids = true;
                break;
            case 9: rcount = u; break;
            }
        } else if (type == 2) { // local
            uint32_t full = size == 4 ? u : (page << 16) | u;
            if (tag == 0 && nusages < 16) usages[nusages++] = full;
            if (tag == 1) umin = full, have_range = true;
            if (tag == 2) umax = full;
        } else if (type == 0) { // main
            if (tag == 10) { // collection
                if (depth++ == 0) app = nusages ? usages[0] : have_range ? umin : 0;
            } else if (tag == 12) { // end collection
                if (depth > 0 && --depth == 0) app = 0;
            } else if (tag == 8) { // input
                bool constant = u & 1, rel = u & 4;
                bool pointer = app == 0x10001 || app == 0x10002;
                int32_t mn = lmin, mx = lmax;
                if (mn >= 0 && mx < mn) mx = (int32_t)(mx & ((1u << (8 * size)) - 1)); // unsigned max
                for (int k = 0; k < rcount && !constant && pointer; k++) {
                    uint32_t usage = k < nusages ? usages[k] : have_range ? umin + k : nusages ? usages[nusages - 1] : 0;
                    if (have_range && usage > umax) usage = umax;
                    struct hid_field f = {true, !rel, bits[id] + k * rsize, rsize, mn, mx};
                    if ((usage >> 16) == 9 && !m->buttons.present) {
                        f.size = rcount; // all the buttons, one bit each
                        if (rsize == 1 && (!m->x.present || m->report_id == id)) {
                            m->buttons = f;
                            buttons_id = id;
                        }
                    } else if (usage == 0x10030 && !m->x.present) {
                        m->x = f;
                        m->report_id = id;
                    } else if (usage == 0x10031 && !m->y.present && m->report_id == id) {
                        m->y = f;
                    } else if (usage == 0x10038 && !m->wheel.present && m->report_id == id) {
                        m->wheel = f;
                    }
                }
                int total = bits[id] + rsize * rcount;
                bits[id] = (uint16_t)(total < 0xFFFF ? total : 0xFFFF);
                if (bits[id] > max_bits) max_bits = bits[id];
            }
            nusages = 0;
            have_range = false;
        }
    }
    if (!m->x.present || !m->y.present) return 0;
    if (buttons_id != m->report_id) m->buttons.present = false; // buttons of some other report
    return (max_bits + 7) / 8 + (ids ? 1 : 0);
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
            if (d[5] == 3 && d[3] == 0) cur = (struct hid_iface){d[2], d[6], d[7], 0, -1, 0, 0}; // HID, alternate 0
        } else if (d[1] == 0x21 && cur.iface >= 0 && off + 9 <= len) { // HID descriptor
            cur.report_len = d[7] | (d[8] << 8);
        } else if (d[1] == 5 && cur.iface >= 0 && cur.ep < 0 && (d[2] & 0x80) && (d[3] & 3) == 3) {
            cur.ep = d[2] & 0xF;
            cur.mps = (d[4] | (d[5] << 8)) & 0x7FF;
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

static void hid_free(struct usb_hid *h) {
    free_page(h->ring.trbs);
    free_page(h->buf);
    kfree(h);
}

static void setup_hid(struct xhci *hc, struct usb_dev *d, const struct hid_iface *hi) {
    bool keyboard = hi->subclass == 1 && hi->protocol == 1;
    if (!keyboard && hi->protocol == 1) return; // a keyboard without the boot protocol
    struct usb_hid *h = kzalloc(sizeof(*h));
    if (!h) return;
    if (!ring_init(&h->ring) || !(h->buf = dma_page(&h->buf_phys))) {
        hid_free(h);
        return;
    }
    h->hc = hc;
    h->dev = d;
    h->slot = d->slot;
    h->dci = hi->ep * 2 + 1;
    h->ep_addr = 0x80 | hi->ep;
    h->mouse = !keyboard;
    h->len = 8;

    // SET_IDLE: only report changes. Many mice STALL it, which is fine.
    control(hc, d, 0x21, 0x0A, 0, hi->iface, 0);
    if (keyboard) {
        control(hc, d, 0x21, 0x0B, 0, hi->iface, 0); // SET_PROTOCOL: boot
    } else {
        int rl = hi->report_len > 0 && hi->report_len <= (int)PAGE_SIZE ? hi->report_len : 0;
        int bytes = rl && !control(hc, d, 0x81, 6, 0x2200, hi->iface, rl) ? parse_report_desc(h, d->buf, rl) : 0;
        if (bytes) {
            // The transfer is as long as the longest report: a shorter one ends
            // it with a short packet, and two reports never share a transfer.
            h->len = bytes < 64 ? bytes : 64;
        } else if (hi->subclass == 1) { // fall back to the boot mouse report
            control(hc, d, 0x21, 0x0B, 0, hi->iface, 0);
            h->report_id = 0;
            h->buttons = (struct hid_field){true, false, 0, 3, 0, 1};
            h->x = (struct hid_field){true, false, 8, 8, -127, 127};
            h->y = (struct hid_field){true, false, 16, 8, -127, 127};
            h->wheel = (struct hid_field){0};
            h->len = hi->mps < 8 ? hi->mps : 8;
        } else {
            hid_free(h); // not a pointing device we understand
            return;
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
        kprintf("usb %s: configuring a HID endpoint failed\n", d->where);
        hid_free(h);
        return;
    }
    const char *kind = keyboard ? "keyboard" : h->x.abs ? "tablet" : "mouse";
    char desc[64];
    snprintf(desc, sizeof(desc), "usb %s on port %s", kind, d->where);
    h->input_id = input_device_add(desc);
    h->next = hc->hids;
    hc->hids = h;
    for (int i = 0; i < HID_BUFS; i++) hid_queue(h, i);
    kprintf("usb: %s on port %s\n", kind, d->where);
}

// --- hubs ------------------------------------------------------------------------------

// Hub class requests to one of its ports (recipient "other").
#define HUB_PORT_STATUS(p) 0xA3, 0, 0, (uint16_t)(p), 4
#define PORT_FEAT_RESET 4
#define PORT_FEAT_POWER 8
#define PORT_FEAT_C_CONNECTION 16
#define HUB_ST_CONNECTION (1u << 0)
#define HUB_ST_ENABLE (1u << 1)
#define HUB_ST_LOW_SPEED (1u << 9)
#define HUB_ST_HIGH_SPEED (1u << 10)
#define HUB_CH_RESET (1u << 4)

static struct usb_dev *attach(struct xhci *hc, struct usb_dev *parent, int pport, int root_port, int speed);
static void detach(struct xhci *hc, struct usb_dev *d);

static int hub_port_set(struct usb_dev *hub, int feature, int port) {
    return control(hub->hc, hub, 0x23, 3, (uint16_t)feature, (uint16_t)port, 0);
}
static int hub_port_clear(struct usb_dev *hub, int feature, int port) {
    return control(hub->hc, hub, 0x23, 1, (uint16_t)feature, (uint16_t)port, 0);
}
static bool hub_port_status(struct usb_dev *hub, int port, uint32_t *status, uint32_t *change) {
    if (control(hub->hc, hub, HUB_PORT_STATUS(port))) return false;
    *status = hub->buf[0] | (hub->buf[1] << 8);
    *change = hub->buf[2] | (hub->buf[3] << 8);
    return true;
}

static struct usb_dev *child_on(struct xhci *hc, struct usb_dev *hub, int port) {
    for (struct usb_dev *c = hc->devs; c; c = c->next)
        if (c->parent == hub && c->parent_port == port) return c;
    return 0;
}

// Looks at one port of a hub: drops a device that went away, resets and
// enumerates one that arrived.
// False if the hub did not answer.
static bool hub_port_check(struct xhci *hc, struct usb_dev *hub, int port) {
    uint32_t status, change;
    if (!hub_port_status(hub, port, &status, &change)) return false;
    for (int f = 0; f < 5; f++) // acknowledge every change: C_PORT_CONNECTION (16) to C_PORT_RESET (20)
        if (change & (1u << f)) hub_port_clear(hub, PORT_FEAT_C_CONNECTION + f, port);
    struct usb_dev *child = child_on(hc, hub, port);
    if (child && (!(status & HUB_ST_CONNECTION) || (change & 1))) {
        detach(hc, child);
        child = 0;
    }
    if (child || !(status & HUB_ST_CONNECTION)) return true;

    pit_wait_us(100000); // connection debounce
    if (!hub_port_status(hub, port, &status, &change) || !(status & HUB_ST_CONNECTION)) return true;
    hub_port_set(hub, PORT_FEAT_RESET, port);
    bool reset_done = false;
    for (int i = 0; i < 50 && !reset_done; i++) {
        pit_wait_us(10000);
        if (hub_port_status(hub, port, &status, &change)) reset_done = change & HUB_CH_RESET;
    }
    hub_port_clear(hub, 20, port); // C_PORT_RESET
    if (!reset_done || !(status & HUB_ST_ENABLE)) {
        kprintf("usb %s.%d: port reset failed\n", hub->where, port);
        return true;
    }
    pit_wait_us(10000); // reset recovery
    int speed = (status & HUB_ST_LOW_SPEED) ? 2 : (status & HUB_ST_HIGH_SPEED) ? 3 : 1;
    attach(hc, hub, port, hub->port, speed);
    return true;
}

// Sets up a USB 2 hub (after SET_CONFIGURATION): tells the controller it is a
// hub, powers its ports and enumerates what is plugged in.
static void hub_init(struct xhci *hc, struct usb_dev *d) {
    if (d->tier >= MAX_TIER) {
        kprintf("usb %s: hub too deep, not used\n", d->where);
        return;
    }
    if (control(hc, d, 0xA0, 6, 0x2900, 0, 9)) return; // hub descriptor
    int ports = d->buf[2], chars = d->buf[3] | (d->buf[4] << 8), power_ms = d->buf[5] * 2;
    if (ports > 15) ports = 15;
    memset(d->in_ctx, 0, PAGE_SIZE);
    uint32_t *icc = ctx(hc, d->in_ctx, 0), *slot = ctx(hc, d->in_ctx, 1);
    icc[1] = 1;
    memcpy(slot, ctx(hc, d->out_ctx, 0), hc->ctx_size);
    slot[0] |= 1u << 26; // hub
    slot[1] = (slot[1] & 0x00FFFFFF) | ((uint32_t)ports << 24);
    if (d->speed == 3) slot[2] = (slot[2] & ~(3u << 16)) | ((uint32_t)((chars >> 5) & 3) << 16); // TT think time
    slot[3] = 0;
    if (command(hc, d->in_ctx_phys, (TRB_CONFIGURE_EP << 10) | ((uint32_t)d->slot << 24), 0) &&
        command(hc, d->in_ctx_phys, (TRB_EVALUATE_CTX << 10) | ((uint32_t)d->slot << 24), 0)) {
        kprintf("usb %s: the controller did not take the hub\n", d->where);
        return;
    }
    d->hub_ports = ports;
    kprintf("usb: hub with %d ports on port %s\n", ports, d->where);
    for (int p = 1; p <= ports; p++) hub_port_set(d, PORT_FEAT_POWER, p);
    pit_wait_us((uint32_t)(power_ms < 20 ? 20 : power_ms > 500 ? 500 : power_ms) * 1000 + 100000);
    for (int p = 1; p <= ports; p++) hub_port_check(hc, d, p);
}

// --- enumeration -------------------------------------------------------------------------

static const char *const speed_names[] = {"?", "full", "low", "high", "super", "super+"};

static void dev_free(struct usb_dev *d) {
    free_page(d->ep0.trbs);
    free_page(d->in_ctx);
    free_page(d->out_ctx);
    free_page(d->buf);
    kfree(d);
}

// Addresses and configures a device that has just been reset (and enabled)
// on a root port (parent 0) or on port `pport` of a hub.
static struct usb_dev *attach(struct xhci *hc, struct usb_dev *parent, int pport, int root_port, int speed) {
    struct usb_dev *d = kzalloc(sizeof(*d));
    if (!d) return 0;
    d->hc = hc;
    d->port = root_port;
    d->speed = speed;
    d->parent = parent;
    d->parent_port = pport;
    if (parent) {
        d->tier = parent->tier + 1;
        d->route = parent->route | ((uint32_t)(pport & 0xF) << (4 * parent->tier));
        snprintf(d->where, sizeof(d->where), "%s.%d", parent->where, pport);
        if (speed <= 2 && parent->speed == 3) { // full/low speed behind a high-speed hub: its TT
            d->tt_slot = parent->slot;
            d->tt_port = pport;
        } else {
            d->tt_slot = parent->tt_slot;
            d->tt_port = parent->tt_port;
        }
    } else {
        snprintf(d->where, sizeof(d->where), "%d", root_port);
    }
    if (!ring_init(&d->ep0) || !(d->in_ctx = dma_page(&d->in_ctx_phys)) || !(d->out_ctx = dma_page(&d->out_ctx_phys)) ||
        !(d->buf = dma_page(&d->buf_phys))) {
        dev_free(d);
        return 0;
    }
    uint32_t slot;
    if (command(hc, 0, TRB_ENABLE_SLOT << 10, &slot) || !slot) {
        kprintf("usb %s: no free device slot\n", d->where);
        dev_free(d);
        return 0;
    }
    d->slot = slot;
    d->max_dci = 1;
    d->next = hc->devs;
    hc->devs = d;
    if (address_device(hc, d)) {
        kprintf("usb %s: address device failed\n", d->where);
        return d; // stays listed so that unplugging it frees the slot
    }
    // device descriptor: first 8 bytes to learn EP0's packet size, then all of it
    if (control(hc, d, 0x80, 6, 0x0100, 0, 8)) {
        kprintf("usb %s: no device descriptor\n", d->where);
        return d;
    }
    int mps = d->speed >= 4 ? 1 << d->buf[7] : d->buf[7];
    if (mps != ep0_packet_size(d->speed) && set_ep0_packet_size(hc, d, mps)) return d;
    if (control(hc, d, 0x80, 6, 0x0100, 0, 18)) return d;
    int dev_class = d->buf[4];
    uint16_t vendor = d->buf[8] | (d->buf[9] << 8), product = d->buf[10] | (d->buf[11] << 8);

    if (control(hc, d, 0x80, 6, 0x0200, 0, 9)) return d; // configuration descriptor header
    uint16_t total = d->buf[2] | (d->buf[3] << 8);
    if (total > PAGE_SIZE) total = PAGE_SIZE;
    if (control(hc, d, 0x80, 6, 0x0200, 0, total)) return d;
    int cfg = d->buf[5];
    kprintf("usb: port %s: device %04x:%04x, %s speed\n", d->where, vendor, product,
            speed_names[d->speed < 6 ? d->speed : 0]);

    if (dev_class == 9) {
        if (d->speed >= 4) return d; // a USB 3 hub's own half: keyboards and mice show up on its USB 2 half
        if (!control(hc, d, 0x00, 9, cfg, 0, 0)) hub_init(hc, d);
        return d;
    }
    struct hid_iface hids[8];
    int n = find_hids(d->buf, total, hids, 8);
    if (!n || control(hc, d, 0x00, 9, cfg, 0, 0)) return d; // SET_CONFIGURATION
    for (int i = 0; i < n; i++) setup_hid(hc, d, &hids[i]);
    return d;
}

// Forgets a device that was unplugged (and everything behind it if it is a hub).
static void detach(struct xhci *hc, struct usb_dev *d) {
    for (struct usb_dev *c; (c = hc->devs);) { // children first
        while (c && c->parent != d) c = c->next;
        if (!c) break;
        detach(hc, c);
    }
    for (struct usb_hid **pp = &hc->hids; *pp;) {
        struct usb_hid *h = *pp;
        if (h->dev != d) {
            pp = &h->next;
            continue;
        }
        *pp = h->next;
        if (h->mouse && h->buttons_down) input_pointer_rel(0, 0, 0, 0); // let go of held buttons
        if (!h->mouse) {
            static const uint8_t none[8];
            kbd_report(h, none); // releases held keys and modifiers
        }
        input_device_remove(h->input_id);
        hid_free(h);
    }
    if (d->slot) {
        command(hc, 0, (TRB_DISABLE_SLOT << 10) | ((uint32_t)d->slot << 24), 0);
        hc->dcbaa[d->slot] = 0;
    }
    for (struct usb_dev **pp = &hc->devs; *pp; pp = &(*pp)->next)
        if (*pp == d) {
            *pp = d->next;
            break;
        }
    if (!d->parent && hc->root[d->port] == d) hc->root[d->port] = 0;
    kprintf("usb: device on port %s disconnected\n", d->where);
    dev_free(d);
}

// --- root ports -----------------------------------------------------------------------------

static uint32_t port_neutral(uint32_t sc) { return sc & (PORT_RO | PORT_RWS); }

// Resets a USB 2 root port; true once it is enabled.
static bool root_port_reset(struct xhci *hc, int port) {
    uint32_t off = OP_PORTSC(port - 1);
    w32(hc->op, off, port_neutral(r32(hc->op, off)) | PORT_PR);
    uint32_t sc = 0;
    for (int i = 0; i < 500; i++) {
        pit_wait_us(1000);
        sc = r32(hc->op, off);
        if ((sc & PORT_PRC) || ((sc & PORT_PED) && !(sc & PORT_PR))) break;
    }
    w32(hc->op, off, port_neutral(sc) | (sc & PORT_CHANGE_BITS));
    return r32(hc->op, off) & PORT_PED;
}

// Looks at a root port after a port status change (or at start-up).
static void root_port_check(struct xhci *hc, int port) {
    uint32_t off = OP_PORTSC(port - 1);
    uint32_t sc = r32(hc->op, off), changes = sc & PORT_CHANGE_BITS;
    if (changes) w32(hc->op, off, port_neutral(sc) | changes); // acknowledge
    struct usb_dev *d = hc->root[port];
    if (d && (!(sc & PORT_CCS) || (changes & PORT_CSC))) {
        detach(hc, d);
        d = 0;
    }
    if (d || !(sc & PORT_CCS)) return;

    for (int i = 0; i < 4; i++) { // connection debounce: stay connected for 100 ms
        pit_wait_us(25000);
        if (!(r32(hc->op, off) & PORT_CCS)) return;
    }
    sc = r32(hc->op, off);
    if (!(sc & PORT_PED)) { // USB 2 ports need a reset to enable; USB 3 ports enable themselves
        if (!root_port_reset(hc, port)) {
            kprintf("usb %d: port reset failed\n", port);
            return;
        }
        pit_wait_us(10000); // reset recovery
        sc = r32(hc->op, off);
    }
    hc->root[port] = attach(hc, 0, 0, port, (sc >> 10) & 0xF);
}

// --- the poll thread -------------------------------------------------------------------------

static void poll_thread(void *arg) {
    struct xhci *hc = arg;
    for (;;) {
        struct trb *ev;
        while ((ev = next_event(hc))) other_event(hc, ev);
        if (hc->any_port_changed) {
            hc->any_port_changed = false;
            for (uint32_t p = 1; p <= hc->max_ports; p++)
                if (hc->port_changed[p]) {
                    hc->port_changed[p] = 0;
                    root_port_check(hc, (int)p);
                }
        }
        uint64_t now = timer_ticks();
        if (now >= hc->next_hub_poll) {
            hc->next_hub_poll = now + (uint64_t)timer_hz() * HUB_POLL_MS / 1000;
            for (struct usb_dev *d = hc->devs; d; d = d->next)
                for (int p = 1; p <= d->hub_ports; p++)
                    if (!hub_port_check(hc, d, p)) break; // unplugged: its root port says so soon
        }
        for (struct usb_hid *h = hc->hids; h; h = h->next) {
            if (h->halted) hid_restart(h);
            if (!h->mouse) key_repeat(h);
        }
        thread_sleep_ticks(1);
    }
}

// --- controller start-up --------------------------------------------------------------------

// Takes the controller from the firmware (USB legacy support capability).
// While the firmware owns it, it may be emulating a PS/2 keyboard and mouse
// with SMIs; taking it over ends that.
static void bios_handoff(struct xhci *hc) {
    uint32_t xecp = (r32(hc->cap, CAP_HCCPARAMS1) >> 16) << 2;
    while (xecp) {
        uint32_t v = r32(hc->cap, xecp);
        if ((v & 0xFF) == 1) {
            if (v & (1u << 16)) {
                w32(hc->cap, xecp, v | (1u << 24)); // OS owned
                int i = 0;
                for (; i < 1000 && (r32(hc->cap, xecp) & (1u << 16)); i++) pit_wait_us(1000);
                if (i == 1000) { // the firmware did not let go: take it anyway
                    kprintf("xhci: firmware kept the controller, taking it over\n");
                    w32(hc->cap, xecp, (r32(hc->cap, xecp) & ~(1u << 16)) | (1u << 24));
                }
            }
            w32(hc->cap, xecp + 4, r32(hc->cap, xecp + 4) & 0xFFFF1FEE); // SMIs off
            return;
        }
        uint32_t next = (v >> 8) & 0xFF;
        xecp = next ? xecp + next * 4 : 0;
    }
}

// Intel 7, 8 and 9 series chipsets start with every USB port on the EHCI
// controller; exs has no EHCI driver, so it moves the ports that can be
// switched to the xHCI controller (as Linux and Windows do).
static void intel_route_ports(struct pci_dev *pd) {
    static const uint16_t switchable[] = {0x1E31, 0x8C31, 0x9C31, 0x8CB1, 0x9CB1, 0x8D31};
    if (pd->vendor != 0x8086) return;
    for (unsigned i = 0; i < sizeof(switchable) / sizeof(switchable[0]); i++)
        if (pd->device == switchable[i]) {
            pci_write32(pd, 0xD8, pci_read32(pd, 0xDC)); // USB3_PSSEN from USB3PRM: SuperSpeed on
            pci_write32(pd, 0xD0, pci_read32(pd, 0xD4)); // XUSB2PR from USB2PRM: USB 2 ports to xHCI
            kprintf("xhci: USB 2 ports routed from EHCI to xHCI\n");
            return;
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
    uint32_t hcc1 = r32(hc->cap, CAP_HCCPARAMS1);
    hc->max_slots = hcs1 & 0xFF;
    hc->max_ports = hcs1 >> 24;
    hc->ctx_size = (hcc1 & (1 << 2)) ? 64 : 32;
    hc->root = kzalloc((hc->max_ports + 1) * sizeof(*hc->root));
    hc->port_changed = kzalloc(hc->max_ports + 1);
    if (!hc->root || !hc->port_changed) return;
    if (!(hcc1 & HCC_AC64)) kprintf("xhci: controller takes 32-bit addresses only\n");

    bios_handoff(hc);
    intel_route_ports(pd);
    w32(hc->op, OP_USBCMD, r32(hc->op, OP_USBCMD) & ~CMD_RS);
    for (int i = 0; i < 100 && !(r32(hc->op, OP_USBSTS) & STS_HCH); i++) pit_wait_us(1000);
    w32(hc->op, OP_USBCMD, CMD_HCRST);
    pit_wait_us(1000); // some Intel controllers hang if touched right after the reset starts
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

    // With port power control, ports come out of the reset unpowered.
    if (hcc1 & HCC_PPC) {
        for (uint32_t p = 1; p <= hc->max_ports; p++) {
            uint32_t sc = r32(hc->op, OP_PORTSC(p - 1));
            if (!(sc & PORT_PP)) w32(hc->op, OP_PORTSC(p - 1), port_neutral(sc) | PORT_PP);
        }
        pit_wait_us(20000);
    }
    // Let attached devices report their connection: USB 2 detection is quick,
    // USB 3 link training can take a while longer.
    pit_wait_us(200000);
    for (uint32_t p = 1; p <= hc->max_ports; p++) root_port_check(hc, (int)p);
    struct thread *t = kthread_create("xhci", poll_thread, hc);
    if (t) thread_make_runnable(t);
}

void xhci_init(void) {
    for (struct pci_dev *d = 0; (d = pci_find_class(d, 0x0C, 0x03, 0x30));) init_controller(d);
}
