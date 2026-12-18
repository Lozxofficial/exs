// DHCP client: asks for an address at boot, keeps asking until a server
// answers, renews halfway through the lease, and writes the DNS server to
// /etc/resolv.conf for libc's resolver.
#include "net/net.h"
#include "net/netconf.h"
#include "arch.h"
#include "fs/vfs.h"
#include "lib/errno.h"

#define MAGIC 0x63825363
#define DISCOVER 1
#define OFFER 2
#define REQUEST 3
#define ACK 5
#define NAK 6

enum { D_IDLE, D_SELECTING, D_REQUESTING, D_BOUND };

struct dhcp_packet {
    uint8_t op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t chaddr[16];
    uint8_t sname[64], file[128];
    uint32_t magic;
    uint8_t options[312];
} __attribute__((packed));

static int state;
static uint32_t xid, offered, server;
static uint64_t next_send; // tick to (re)send at
static int attempts;
static uint64_t renew_at;

static void send(int type) {
    struct dhcp_packet p = {0};
    p.op = 1;
    p.htype = 1;
    p.hlen = 6;
    p.xid = htonl(xid);
    p.flags = htons(0x8000); // answer by broadcast: we have no address to be sent to
    if (netif.configured) p.ciaddr = htonl(netif.ip);
    memcpy(p.chaddr, netif.mac, 6);
    p.magic = htonl(MAGIC);
    uint8_t *o = p.options;
    *o++ = 53, *o++ = 1, *o++ = type;
    if (type == REQUEST && !netif.configured) {
        *o++ = 50, *o++ = 4; // requested address
        uint32_t v = htonl(offered);
        memcpy(o, &v, 4), o += 4;
        *o++ = 54, *o++ = 4; // the server whose offer we take
        v = htonl(server);
        memcpy(o, &v, 4), o += 4;
    }
    uint32_t n = strlen(hostname); // host name
    *o++ = 12, *o++ = n;
    memcpy(o, hostname, n), o += n;
    *o++ = 55, *o++ = 3, *o++ = 1, *o++ = 3, *o++ = 6;      // want: mask, router, DNS
    *o++ = 255;
    udp_send(68, 0xFFFFFFFF, 67, &p, (uint32_t)(o - (uint8_t *)&p));
}

void write_resolv_conf(uint32_t dns) {
    char text[64];
    int n = snprintf(text, sizeof(text), "nameserver %u.%u.%u.%u\n", dns >> 24, (dns >> 16) & 0xFF,
                     (dns >> 8) & 0xFF, dns & 0xFF);
    struct file *f;
    if (vfs_open("/etc/resolv.conf", O_WRONLY | O_CREAT | O_TRUNC, 0, &f)) return;
    file_write(f, text, n);
    file_put(f);
}

void dhcp_receive(const uint8_t *data, uint32_t len) {
    if (len < 240 || state == D_IDLE) return;
    struct dhcp_packet p = {0};
    memcpy(&p, data, len < sizeof(p) ? len : sizeof(p));
    if (p.op != 2 || ntohl(p.xid) != xid || ntohl(p.magic) != MAGIC || memcmp(p.chaddr, netif.mac, 6)) return;
    int type = 0;
    uint32_t mask = 0xFFFFFF00, router = 0, dns = 0, sid = 0, lease = 86400;
    for (uint32_t i = 0; i < len - 240 && i < sizeof(p.options);) {
        uint8_t code = p.options[i];
        if (code == 255) break;
        if (code == 0) {
            i++;
            continue;
        }
        if (i + 1 >= sizeof(p.options)) break;
        uint8_t olen = p.options[i + 1];
        const uint8_t *v = &p.options[i + 2];
        if (i + 2 + olen > sizeof(p.options)) break;
        uint32_t word = olen >= 4 ? (uint32_t)v[0] << 24 | v[1] << 16 | v[2] << 8 | v[3] : 0;
        if (code == 53 && olen >= 1) type = v[0];
        else if (code == 1 && olen >= 4) mask = word;
        else if (code == 3 && olen >= 4) router = word;
        else if (code == 6 && olen >= 4) dns = word;
        else if (code == 54 && olen >= 4) sid = word;
        else if (code == 51 && olen >= 4) lease = word;
        i += 2 + olen;
    }
    if (state == D_SELECTING && type == OFFER) {
        offered = ntohl(p.yiaddr);
        server = sid;
        state = D_REQUESTING;
        attempts = 0;
        send(REQUEST);
        next_send = timer_ticks() + 2 * timer_hz();
    } else if (state == D_REQUESTING && type == ACK) {
        bool was = netif.configured;
        uint32_t old = netif.ip;
        netif.ip = ntohl(p.yiaddr);
        netif.mask = mask;
        netif.gateway = router;
        netif.dns = dns;
        netif.configured = true;
        state = D_BOUND;
        if (lease < 60) lease = 60;
        renew_at = timer_ticks() + (uint64_t)lease / 2 * timer_hz();
        if (dns) write_resolv_conf(dns);
        if (!was || old != netif.ip) {
            uint32_t a = netif.ip;
            kprintf("net: address %u.%u.%u.%u/%d, gateway %u.%u.%u.%u\n", a >> 24, (a >> 16) & 0xFF,
                    (a >> 8) & 0xFF, a & 0xFF, __builtin_popcount(mask), router >> 24, (router >> 16) & 0xFF,
                    (router >> 8) & 0xFF, router & 0xFF);
        }
    } else if (state == D_REQUESTING && type == NAK) {
        netif.configured = false;
        dhcp_start();
    }
}

void dhcp_start(void) {
    xid = net_random();
    state = D_SELECTING;
    attempts = 0;
    next_send = 0;
}

void dhcp_stop(void) { state = D_IDLE; }

void dhcp_tick(void) {
    uint64_t now = timer_ticks();
    if (state == D_BOUND) {
        if (now < renew_at) return;
        state = D_REQUESTING; // keep the address while renewing
        attempts = 0;
        next_send = 0;
    }
    if (state == D_IDLE || now < next_send) return;
    if (state == D_REQUESTING && ++attempts > 4) { // no answer: start over
        if (netif.configured) {
            renew_at = now + 60 * timer_hz(); // keep using it, try later
            state = D_BOUND;
            return;
        }
        dhcp_start();
        return;
    }
    send(state == D_SELECTING ? DISCOVER : REQUEST);
    // 1, 2, 4, then every 8 seconds
    uint64_t wait = state == D_SELECTING ? (attempts < 3 ? 1u << attempts : 8) : 2;
    if (state == D_SELECTING) attempts++;
    next_send = now + wait * timer_hz();
}
