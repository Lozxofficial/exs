// The network core: the interface, Ethernet, ARP, IPv4 and ICMP echo, the
// net thread that polls the card and runs timers, and /dev/net, which
// describes the interface as text.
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

bool net_reachable(uint32_t dst) {
    if (!netif.up || !netif.configured) return false;
    return (dst & netif.mask) == (netif.ip & netif.mask) || netif.gateway;
}

int ip_send(uint32_t dst, uint8_t proto, uint8_t *buf, uint32_t len) {
    if (!netif.up) return -ENETUNREACH;
    static uint16_t next_id;
    struct ip_header *h = (struct ip_header *)(buf + ETH_HLEN);
    *h = (struct ip_header){0x45, 0, htons(20 + len), htons(next_id++), htons(0x4000), 64, proto, 0,
                            htonl(netif.ip), htonl(dst)};
    h->csum = ip_checksum(h, 20, 0);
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
    if (len < 8 || data[0] != 8 || len > ETH_MTU - 20) return; // echo requests only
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
    bool ours = dst == 0xFFFFFFFF || (netif.configured && (dst == netif.ip || dst == (netif.ip | ~netif.mask)));
    if (!ours && netif.configured) return;
    data += hl;
    len = total - hl;
    switch (h->proto) {
    case IP_PROTO_ICMP:
        if (netif.configured && dst == netif.ip) icmp_receive(src, data, len);
        break;
    case IP_PROTO_UDP: udp_receive(src, dst, data, len); break;
    case IP_PROTO_TCP:
        if (netif.configured && dst == netif.ip) tcp_receive(src, dst, data, len);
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
        netif.poll();
        arp_tick();
        dhcp_tick();
        tcp_tick();
        irq_restore(fl);
        thread_sleep_ticks(1);
    }
}

static int fmt_ip(char *out, uint64_t size, uint32_t ip) {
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
        fmt_ip(ip, sizeof(ip), netif.ip);
        fmt_ip(gw, sizeof(gw), netif.gateway);
        fmt_ip(dns, sizeof(dns), netif.dns);
        n = snprintf(text, sizeof(text),
                     "interface: eth0 (e1000 %s)\nmac: %02x:%02x:%02x:%02x:%02x:%02x\n", netif.driver, m[0], m[1],
                     m[2], m[3], m[4], m[5]);
        n += snprintf(text + n, sizeof(text) - n, "config: %s\n", netif.is_static ? "static" : "dhcp");
        if (netif.configured)
            n += snprintf(text + n, sizeof(text) - n, "address: %s/%d\ngateway: %s\ndns: %s\n", ip, prefix, gw, dns);
        else
            n += snprintf(text + n, sizeof(text) - n, "address: none yet (asking DHCP)\n");
        n += snprintf(text + n, sizeof(text) - n, "received: %lu packets, %lu bytes\nsent: %lu packets, %lu bytes\n",
                      netif.rx_packets, netif.rx_bytes, netif.tx_packets, netif.tx_bytes);
    }
    if (off >= (uint64_t)n) return 0;
    if (len > n - off) len = n - off;
    memcpy(buf, text + off, len);
    return len;
}

static const struct vnode_ops netdev_ops = {.read = netdev_read};
// a regular file as far as readers are concerned, so its offset advances
static struct vnode netdev_vn = {.type = VREG, .mode = 0444, .ops = &netdev_ops};

const struct inet_ops *inet_ops_of(struct file *f) {
    if (f->vn->ops == &udp_vnode_ops) return udp_ops();
    if (f->vn->ops == &tcp_vnode_ops) return tcp_ops();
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
    if (!e1000_init()) {
        kprintf("net: no supported network card\n");
        return;
    }
    if (conf.is_static) {
        netif.is_static = true;
        netif.ip = conf.ip;
        netif.mask = conf.mask;
        netif.gateway = conf.gateway;
        netif.dns = conf.dns;
        netif.configured = true;
        if (conf.dns) write_resolv_conf(conf.dns);
        uint32_t a = conf.ip;
        kprintf("net: static address %u.%u.%u.%u/%d\n", a >> 24, (a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF,
                __builtin_popcount(conf.mask));
    } else {
        dhcp_start();
    }
    struct thread *t = kthread_create("net", net_thread, 0);
    if (t) thread_make_runnable(t);
}
