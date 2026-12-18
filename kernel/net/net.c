// The network core: the interface, Ethernet, ARP, IPv4, loopback and ICMP
// echo, the net thread that polls the card and runs timers, /dev/net, which
// describes the interface as text (and takes commands to reconfigure it), and
// the list of drivers tried at boot.
#include "net/net.h"
#include "net/netconf.h"
#include "arch.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"
#include "proc/sched.h"

struct netif netif;

static const uint8_t broadcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

uint32_t net_random(void) {
    static uint64_t state;
    if (!state) {
        uint32_t lo, hi;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        state = ((uint64_t)hi << 32 | lo) ^ (uint64_t)netif.mac[5] << 40 ^ time_now();
    }
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state >> 16;
}

// --- checksums ------------------------------------------------------------------

static uint32_t sum16(const void *data, uint32_t len, uint32_t sum) {
    const uint8_t *p = data;
    for (; len > 1; p += 2, len -= 2) sum += (uint32_t)p[0] << 8 | p[1];
    if (len) sum += (uint32_t)p[0] << 8;
    return sum;
}

uint16_t ip_checksum(const void *data, uint32_t len, uint32_t initial) {
    uint32_t sum = sum16(data, len, initial);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return htons(~sum & 0xFFFF);
}

uint32_t ip_pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len) {
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto + len;
}

// --- Ethernet and ARP --------------------------------------------------------------

struct arp_packet {
    uint16_t htype, ptype;
    uint8_t hlen, plen;
    uint16_t op;
    uint8_t sha[6];
    uint32_t spa;
    uint8_t tha[6];
    uint32_t tpa;
} __attribute__((packed));

#define ARP_ENTRIES 16
#define ARP_TRIES 3

// A neighbour's address, or one being asked for with one packet waiting on it.
struct arp_entry {
    uint32_t ip;
    uint8_t mac[6];
    bool resolved;
    uint64_t used;      // tick, for replacing the oldest
    uint64_t asked;     // tick of the last request
    int tries;
    uint8_t *pending;   // a frame to send once the address is known
    uint32_t pending_len;
};
static struct arp_entry arp[ARP_ENTRIES];

static void eth_send(const uint8_t *dst_mac, uint16_t type, uint8_t *frame, uint32_t len) {
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, netif.mac, 6);
    frame[12] = type >> 8;
    frame[13] = type;
    if (netif.transmit(frame, len)) {
        netif.tx_packets++;
        netif.tx_bytes += len;
    } else {
        netif.tx_dropped++;
    }
}

static void arp_send(uint16_t op, const uint8_t *dst_mac, uint32_t target_ip, const uint8_t *target_mac) {
    uint8_t frame[ETH_HLEN + sizeof(struct arp_packet)];
    struct arp_packet *a = (struct arp_packet *)(frame + ETH_HLEN);
    *a = (struct arp_packet){htons(1), htons(ETH_TYPE_IP), 6, 4, htons(op), {0}, htonl(netif.ip), {0}, htonl(target_ip)};
    memcpy(a->sha, netif.mac, 6);
    if (target_mac) memcpy(a->tha, target_mac, 6);
    eth_send(dst_mac, ETH_TYPE_ARP, frame, sizeof(frame));
}

static struct arp_entry *arp_find(uint32_t ip) {
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (arp[i].ip == ip && (arp[i].resolved || arp[i].tries)) return &arp[i];
    return 0;
}

static struct arp_entry *arp_slot(uint32_t ip) {
    struct arp_entry *e = arp_find(ip);
    if (e) return e;
    e = &arp[0];
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (!arp[i].resolved && !arp[i].tries) {
            e = &arp[i];
            break;
        }
        if (arp[i].used < e->used) e = &arp[i];
    }
    kfree(e->pending);
    memset(e, 0, sizeof(*e));
    e->ip = ip;
    return e;
}

static void arp_learn(uint32_t ip, const uint8_t *mac, bool create) {
    struct arp_entry *e = arp_find(ip);
    if (!e && !create) return;
    if (!e) e = arp_slot(ip);
    memcpy(e->mac, mac, 6);
    e->resolved = true;
    e->tries = 0;
    e->used = timer_ticks();
    if (e->pending) {
        uint8_t *frame = e->pending;
        e->pending = 0;
        eth_send(mac, ETH_TYPE_IP, frame, e->pending_len);
        kfree(frame);
    }
}

static void arp_receive(const uint8_t *data, uint32_t len) {
    if (len < sizeof(struct arp_packet)) return;
    const struct arp_packet *a = (const void *)data;
    if (ntohs(a->htype) != 1 || ntohs(a->ptype) != ETH_TYPE_IP || a->hlen != 6 || a->plen != 4) return;
    uint32_t spa = ntohl(a->spa), tpa = ntohl(a->tpa);
    bool for_us = netif.configured && tpa == netif.ip;
    if (spa) arp_learn(spa, a->sha, for_us);
    if (for_us && ntohs(a->op) == 1) arp_send(2, a->sha, spa, a->sha);
}

// Retries outstanding requests once a second; gives up after ARP_TRIES.
static void arp_tick(void) {
    uint64_t now = timer_ticks();
    for (int i = 0; i < ARP_ENTRIES; i++) {
        struct arp_entry *e = &arp[i];
        if (e->resolved || !e->tries || now - e->asked < timer_hz()) continue;
        if (e->tries >= ARP_TRIES) {
            tcp_unreachable(e->ip);
            kfree(e->pending);
            memset(e, 0, sizeof(*e));
            continue;
        }
        e->tries++;
        e->asked = now;
        arp_send(1, broadcast_mac, e->ip, 0);
    }
}

// --- IPv4 ----------------------------------------------------------------------------

struct ip_header {
    uint8_t ver_ihl, tos;
    uint16_t len, id, frag;
    uint8_t ttl, proto;
    uint16_t csum;
    uint32_t src, dst;
} __attribute__((packed));

bool net_is_local(uint32_t dst) { return ip_is_loopback(dst) || (netif.configured && dst == netif.ip); }

uint32_t net_source(uint32_t dst) { return ip_is_loopback(dst) ? LOOPBACK_IP : netif.ip; }

bool net_reachable(uint32_t dst) {
    if (net_is_local(dst)) return true;
    if (!netif.up || !netif.configured) return false;
    return (dst & netif.mask) == (netif.ip & netif.mask) || netif.gateway;
}

// Loopback: packets to ourselves wait here until the net thread's next
// round, so that a reply is never sent from inside the code that handles
// the packet it answers.
struct lo_packet {
    struct lo_packet *next;
    uint32_t len;
    uint8_t data[]; // the IP packet
};
static struct lo_packet *lo_head, *lo_tail;
static int lo_queued;
#define LO_MAX 256

static void ip_receive(const uint8_t *data, uint32_t len);

static int loopback_send(const uint8_t *packet, uint32_t len) {
    if (lo_queued >= LO_MAX) return 0; // dropped, like a full ring; TCP resends
    struct lo_packet *p = kmalloc(sizeof(*p) + len);
    if (!p) return 0;
    p->next = 0;
    p->len = len;
    memcpy(p->data, packet, len);
    if (lo_tail) lo_tail->next = p;
    else lo_head = p;
    lo_tail = p;
    lo_queued++;
    netif.lo_packets++;
    return 0;
}

static void loopback_tick(void) {
    // only what is queued now: replies to these wait for the next round
    for (int n = lo_queued; n-- && lo_head;) {
        struct lo_packet *p = lo_head;
        if (!(lo_head = p->next)) lo_tail = 0;
        lo_queued--;
        ip_receive(p->data, p->len);
        kfree(p);
    }
}

int ip_send(uint32_t dst, uint8_t proto, uint8_t *buf, uint32_t len) {
    bool local = net_is_local(dst);
    if (!netif.up && !local) return -ENETUNREACH;
    static uint16_t next_id;
    struct ip_header *h = (struct ip_header *)(buf + ETH_HLEN);
    *h = (struct ip_header){0x45, 0, htons(20 + len), htons(next_id++), htons(0x4000), 64, proto, 0,
                            htonl(net_source(dst)), htonl(dst)};
    h->csum = ip_checksum(h, 20, 0);
    if (local) return loopback_send(buf + ETH_HLEN, 20 + len);
    uint32_t frame_len = ETH_HLEN + 20 + len;
    if (dst == 0xFFFFFFFF) {
        eth_send(broadcast_mac, ETH_TYPE_IP, buf, frame_len);
        return 0;
    }
    if (!netif.configured) return -ENETUNREACH;
    uint32_t hop = dst;
    if ((dst & netif.mask) != (netif.ip & netif.mask)) {
        if (!netif.gateway) return -ENETUNREACH;
        hop = netif.gateway;
    }
    struct arp_entry *e = arp_find(hop);
    if (e && e->resolved) {
        e->used = timer_ticks();
        eth_send(e->mac, ETH_TYPE_IP, buf, frame_len);
        return 0;
    }
    // ask, and keep the newest packet for when the answer comes
    bool new_request = !e;
    if (!e) e = arp_slot(hop);
    kfree(e->pending);
    e->pending = kmalloc(frame_len);
    if (e->pending) memcpy(e->pending, buf, frame_len);
    e->pending_len = frame_len;
    e->used = timer_ticks();
    if (new_request) {
        e->tries = 1;
        e->asked = timer_ticks();
        arp_send(1, broadcast_mac, hop, 0);
    }
    return 0;
}

static void icmp_receive(uint32_t src, const uint8_t *data, uint32_t len) {
    if (len < 8 || len > ETH_MTU - 20 || ip_checksum(data, len, 0)) return;
    if (data[0] == 0) { // an echo reply: for a ping socket
        icmp_echo_reply(src, data, len);
        return;
    }
    if (data[0] != 8) return; // otherwise echo requests only
    uint8_t buf[ETH_HLEN + ETH_MTU];
    uint8_t *reply = buf + IP_PAYLOAD_OFF;
    memcpy(reply, data, len);
    reply[0] = 0; // echo reply
    reply[2] = reply[3] = 0;
    uint16_t c = ip_checksum(reply, len, 0);
    memcpy(reply + 2, &c, 2);
    ip_send(src, IP_PROTO_ICMP, buf, len);
}

static void ip_receive(const uint8_t *data, uint32_t len) {
    if (len < 20) return;
    const struct ip_header *h = (const void *)data;
    uint32_t hl = (h->ver_ihl & 0xF) * 4, total = ntohs(h->len);
    if ((h->ver_ihl >> 4) != 4 || hl < 20 || total < hl || total > len) return;
    if (ip_checksum(h, hl, 0) != 0) return;
    if (ntohs(h->frag) & 0x3FFF) return; // fragments are not reassembled
    uint32_t src = ntohl(h->src), dst = ntohl(h->dst);
    bool ours = dst == 0xFFFFFFFF || net_is_local(dst) || (netif.configured && dst == (netif.ip | ~netif.mask));
    if (!ours && netif.configured) return;
    if (ip_is_loopback(src) && !ip_is_loopback(dst)) return; // martian: 127.x only comes from ourselves
    data += hl;
    len = total - hl;
    switch (h->proto) {
    case IP_PROTO_ICMP:
        if (net_is_local(dst)) icmp_receive(src, data, len);
        break;
    case IP_PROTO_UDP: udp_receive(src, dst, data, len); break;
    case IP_PROTO_TCP:
        if (net_is_local(dst)) tcp_receive(src, dst, data, len);
        break;
    }
}

void net_receive(const uint8_t *frame, uint32_t len) {
    if (len < ETH_HLEN) return;
    netif.rx_packets++;
    netif.rx_bytes += len;
    uint16_t type = frame[12] << 8 | frame[13];
    if (type == ETH_TYPE_ARP) arp_receive(frame + ETH_HLEN, len - ETH_HLEN);
    else if (type == ETH_TYPE_IP) ip_receive(frame + ETH_HLEN, len - ETH_HLEN);
}

// --- the net thread and /dev/net --------------------------------------------------

static void net_thread(void *arg) {
    for (;;) {
        uint64_t fl = irq_save();
        if (netif.up) netif.poll();
        loopback_tick();
        arp_tick();
        dhcp_tick();
        tcp_tick();
        irq_restore(fl);
        thread_sleep_ticks(1);
    }
}

int net_fmt_ip(char *out, uint64_t size, uint32_t ip) {
    return snprintf(out, size, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
}

static int64_t netdev_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    char text[512], ip[16], gw[16], dns[16];
    int n;
    if (!netif.up) {
        n = snprintf(text, sizeof(text), safe_mode() ? "off in safe mode\n" : "no network card\n");
    } else {
        const uint8_t *m = netif.mac;
        int prefix = __builtin_popcount(netif.mask);
        net_fmt_ip(ip, sizeof(ip), netif.ip);
        net_fmt_ip(gw, sizeof(gw), netif.gateway);
        net_fmt_ip(dns, sizeof(dns), netif.dns);
        n = snprintf(text, sizeof(text),
                     "interface: eth0 (%s)\nmac: %02x:%02x:%02x:%02x:%02x:%02x\n", netif.driver, m[0], m[1],
                     m[2], m[3], m[4], m[5]);
        if (netif.link_up) n += snprintf(text + n, sizeof(text) - n, "link: %s\n", netif.link_up() ? "up" : "down");
        n += snprintf(text + n, sizeof(text) - n, "config: %s\n", netif.is_static ? "static" : "dhcp");
        if (netif.configured)
            n += snprintf(text + n, sizeof(text) - n, "address: %s/%d\ngateway: %s\ndns: %s\n", ip, prefix, gw, dns);
        else
            n += snprintf(text + n, sizeof(text) - n, "address: none yet (asking DHCP)\n");
        n += snprintf(text + n, sizeof(text) - n, "received: %lu packets, %lu bytes\nsent: %lu packets, %lu bytes\n",
                      netif.rx_packets, netif.rx_bytes, netif.tx_packets, netif.tx_bytes);
        n += snprintf(text + n, sizeof(text) - n, "dropped: %lu received, %lu sent\n", netif.rx_dropped,
                      netif.tx_dropped);
    }
    if (!safe_mode()) n += snprintf(text + n, sizeof(text) - n, "loopback: lo 127.0.0.1/8, %lu packets\n", netif.lo_packets);
    if (off >= (uint64_t)n) return 0;
    if (len > n - off) len = n - off;
    memcpy(buf, text + off, len);
    return len;
}

// Applies a configuration given as net.conf text ("mode = dhcp", or "mode =
// static" with address, gateway and dns lines), as ifconfig writes it.
static void apply_config(const struct netconf *c) {
    if (c->is_static) {
        dhcp_stop();
        netif.is_static = true;
        netif.ip = c->ip;
        netif.mask = c->mask;
        netif.gateway = c->gateway;
        netif.dns = c->dns;
        netif.configured = true;
        if (c->dns) write_resolv_conf(c->dns);
        char a[16];
        net_fmt_ip(a, sizeof(a), c->ip);
        kprintf("net: static address %s/%d\n", a, __builtin_popcount(c->mask));
    } else {
        netif.is_static = false;
        netif.configured = false;
        netif.ip = netif.mask = netif.gateway = 0;
        dhcp_start();
    }
}

static int64_t netdev_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    char text[1024];
    if (len >= sizeof(text)) return -EINVAL;
    if (!netif.up) return -ENODEV;
    memcpy(text, buf, len);
    text[len] = 0;
    struct netconf c;
    if (netconf_parse(text, &c)) return -EINVAL;
    uint64_t fl = irq_save();
    apply_config(&c);
    irq_restore(fl);
    return len;
}

static const struct vnode_ops netdev_ops = {.read = netdev_read, .write = netdev_write};
// a regular file as far as readers are concerned, so its offset advances
static struct vnode netdev_vn = {.type = VREG, .mode = 0644, .ops = &netdev_ops};

const struct inet_ops *inet_ops_of(struct file *f) {
    if (f->vn->ops == &udp_vnode_ops) return udp_ops();
    if (f->vn->ops == &tcp_vnode_ops) return tcp_ops();
    if (f->vn->ops == &icmp_vnode_ops) return icmp_ops();
    return 0;
}

// Reads a small file from /etc into buf (NUL-terminated); false if it is missing.
static bool read_etc(const char *path, char *buf, uint64_t size) {
    struct file *f;
    if (vfs_open(path, O_RDONLY, 0, &f)) return false;
    int64_t n = file_read(f, buf, size - 1);
    file_put(f);
    if (n < 0) return false;
    buf[n] = 0;
    return true;
}

// /etc/hostname and /etc/net.conf, which the build writes from exs.conf.
static struct netconf load_config(void) {
    static char text[1024];
    struct netconf c = {0};
    if (read_etc("/etc/hostname", text, sizeof(text)) && hostname_parse(text, hostname) < 0)
        kprintf("net: /etc/hostname is not a valid host name, keeping \"%s\"\n", hostname);
    if (read_etc("/etc/net.conf", text, sizeof(text))) {
        int err = netconf_parse(text, &c);
        if (err > 0) kprintf("net: /etc/net.conf line %d is not valid, using DHCP\n", err);
        else if (err < 0) kprintf("net: /etc/net.conf has mode = static but no address, using DHCP\n");
    }
    return c;
}

void net_init(void) {
    struct netconf conf = load_config();
    struct vnode *dev;
    if (!vfs_lookup("/dev", 0, &dev)) {
        netdev_vn.ino = vfs_next_ino();
        ramfs_link(dev, "net", &netdev_vn);
    }
    if (safe_mode()) {
        kprintf("net: off in safe mode\n");
        return;
    }
    // the first card any driver takes is eth0
    static bool (*const drivers[])(void) = {e1000_init, virtio_net_init, rtl8169_init, rtl8139_init};
    bool found = false;
    for (unsigned i = 0; i < ARRAY_LEN(drivers) && !found; i++) found = drivers[i]();
    if (found) apply_config(&conf);
    else kprintf("net: no supported network card (loopback only)\n");
    // the thread also runs loopback and TCP timers when there is no card
    struct thread *t = kthread_create("net", net_thread, 0);
    if (t) thread_make_runnable(t);
}
