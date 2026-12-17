// IPv4 networking: one Ethernet interface plus loopback (127.0.0.0/8 and
// our own address), ARP, IP, ICMP echo and ping sockets, UDP, TCP (clients
// and listening servers) and a DHCP client. Everything runs with interrupts disabled (the kernel
// has one CPU), either in the "net" thread, which polls the card every tick,
// or in system calls.
#pragma once
#include "kernel.h"

struct file;

static inline uint16_t htons(uint16_t v) { return __builtin_bswap16(v); }
static inline uint32_t htonl(uint32_t v) { return __builtin_bswap32(v); }
#define ntohs htons
#define ntohl htonl

#define ETH_HLEN 14
#define ETH_MTU 1500
#define ETH_TYPE_IP 0x0800
#define ETH_TYPE_ARP 0x0806
#define IP_PROTO_ICMP 1
#define IP_PROTO_TCP 6
#define IP_PROTO_UDP 17
#define LOOPBACK_IP 0x7F000001

// 127.0.0.0/8 never leaves the machine.
static inline bool ip_is_loopback(uint32_t ip) { return (ip >> 24) == 127; }

// Addresses are kept in host byte order: 10.0.2.15 is 0x0A00020F.
struct netif {
    bool up;          // a card was found
    bool configured;  // it has an address (from DHCP or /etc/net.conf)
    bool is_static;   // the address came from /etc/net.conf
    uint8_t mac[6];
    uint32_t ip, mask, gateway, dns;
    const char *driver;
    uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes;
    uint64_t rx_dropped, tx_dropped; // a bad frame, or the send ring was full
    uint64_t lo_packets;              // sent to ourselves over loopback
    // true while the cable is plugged in (0: the driver can't tell)
    bool (*link_up)(void);
    // Sends one Ethernet frame (header included); false if the ring is full.
    bool (*transmit)(const void *frame, uint32_t len);
    // Hands every received frame to net_receive.
    void (*poll)(void);
};

extern struct netif netif;

// net.c
void net_init(void);                                    // finds a card, starts DHCP
void net_receive(const uint8_t *frame, uint32_t len);   // from the driver
uint16_t ip_checksum(const void *data, uint32_t len, uint32_t initial);
// Pseudo-header sum for TCP and UDP checksums.
uint32_t ip_pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len);
// Sends an IP packet with `len` bytes of payload. The payload must start
// IP_PAYLOAD_OFF bytes into `buf` so the headers can be filled in front.
// Returns 0, or -EHOSTUNREACH / -ENETUNREACH.
#define IP_PAYLOAD_OFF (ETH_HLEN + 20)
int ip_send(uint32_t dst, uint8_t proto, uint8_t *buf, uint32_t len);
bool net_reachable(uint32_t dst); // there is an interface and a route (or it is loopback)
// Our address as seen from dst: 127.0.0.1 for loopback, else the card's.
uint32_t net_source(uint32_t dst);
// dst is this machine (one of the loopback addresses, or our own).
bool net_is_local(uint32_t dst);
uint32_t net_random(void);

// Network card drivers; each returns true if it found and started a card.
// e1000.c: Intel 8254x / 82574 / 82583 and the I217/I218/I219 PCH parts.
bool e1000_init(void);
// virtio_net.c: QEMU/KVM's paravirtual card (legacy and transitional).
bool virtio_net_init(void);
// rtl8139.c: Realtek RTL8139 (QEMU, older PCs).
bool rtl8139_init(void);
// rtl8169.c: Realtek RTL8169/8168/8111/8101 gigabit cards (most desktop boards).
bool rtl8169_init(void);

// udp.c / tcp.c: packets for them, and their timers (called every tick).
void udp_receive(uint32_t src, uint32_t dst, const uint8_t *data, uint32_t len);
void tcp_receive(uint32_t src, uint32_t dst, const uint8_t *data, uint32_t len);
void tcp_tick(void);
// ARP found no one at `hop`: connections waiting on it fail.
void tcp_unreachable(uint32_t hop);
// icmp.c: echo replies go to the ping socket with that identifier.
void icmp_echo_reply(uint32_t src, const uint8_t *data, uint32_t len);
int icmp_socket(struct file **out);
// /proc/sockets: one line per TCP, UDP and ping socket.
int tcp_list(char *out, int size);
int udp_list(char *out, int size);
int icmp_list(char *out, int size);
int net_fmt_ip(char *out, uint64_t size, uint32_t ip);
// dhcp.c
void dhcp_start(void);
void dhcp_stop(void); // for a static address set at run time
void write_resolv_conf(uint32_t dns);
void dhcp_tick(void);
// Port 68 traffic goes to the DHCP client, not to sockets.
void dhcp_receive(const uint8_t *data, uint32_t len);
// Sends one datagram from our address (0.0.0.0 before DHCP is done).
int udp_send(uint16_t sport, uint32_t dst, uint16_t dport, const void *data, uint32_t len);

// Sockets (syscall.c calls these through inet.c).
struct file;
int udp_socket(struct file **out);
int tcp_socket(struct file **out);
// The operations an AF_INET socket supports, so syscall.c needs no switch.
struct inet_ops {
    int (*connect)(struct file *f, uint32_t ip, uint16_t port);
    int (*bind)(struct file *f, uint32_t ip, uint16_t port);
    int (*shutdown)(struct file *f, int how);
    // local or remote address of the socket
    void (*name)(struct file *f, bool peer, uint32_t *ip, uint16_t *port);
    int (*error)(struct file *f); // SO_ERROR: the pending error, cleared
    // TCP only (0 elsewhere): start listening, take the next connection
    int (*listen)(struct file *f, int backlog);
    int (*accept)(struct file *f, struct file **out, uint32_t *ip, uint16_t *port);
};
// The ops of an AF_INET socket file, 0 for any other file.
const struct inet_ops *inet_ops_of(struct file *f);
struct vnode_ops;
extern const struct vnode_ops udp_vnode_ops, tcp_vnode_ops, icmp_vnode_ops;
const struct inet_ops *udp_ops(void);
const struct inet_ops *icmp_ops(void);
const struct inet_ops *tcp_ops(void);
