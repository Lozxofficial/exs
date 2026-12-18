// UDP: datagram sockets. A socket is connected (to one peer) before it
// sends, which is all the resolver in libc needs; recv returns one datagram.
#include "net/net.h"
#include "arch.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define MAX_QUEUED 32

struct datagram {
    struct datagram *next;
    uint32_t len;
    uint8_t data[];
};

struct udp_sock {
    struct vnode vn;
    uint32_t rip;
    uint16_t lport, rport;
    struct datagram *head, *tail;
    int queued;
    struct wait_queue wq;
    struct udp_sock *next;
};

static struct udp_sock *socks;
static const struct inet_ops udp_inet_ops;
const struct vnode_ops udp_vnode_ops;

int udp_send(uint16_t sport, uint32_t dst, uint16_t dport, const void *data, uint32_t len) {
    if (len > ETH_MTU - 28) return -EMSGSIZE;
    uint8_t buf[ETH_HLEN + ETH_MTU];
    uint8_t *u = buf + IP_PAYLOAD_OFF;
    uint16_t ulen = 8 + len;
    u[0] = sport >> 8, u[1] = sport, u[2] = dport >> 8, u[3] = dport;
    u[4] = ulen >> 8, u[5] = ulen, u[6] = u[7] = 0;
    memcpy(u + 8, data, len);
    uint16_t c = ip_checksum(u, ulen, ip_pseudo_sum(net_source(dst), dst, IP_PROTO_UDP, ulen));
    if (!c) c = 0xFFFF;
    memcpy(u + 6, &c, 2);
    return ip_send(dst, IP_PROTO_UDP, buf, ulen);
}

void udp_receive(uint32_t src, uint32_t dst, const uint8_t *data, uint32_t len) {
    if (len < 8) return;
    uint16_t sport = data[0] << 8 | data[1], dport = data[2] << 8 | data[3], ulen = data[4] << 8 | data[5];
    if (ulen < 8 || ulen > len) return;
    if ((data[6] | data[7]) && ip_checksum(data, ulen, ip_pseudo_sum(src, dst, IP_PROTO_UDP, ulen))) return;
    if (dport == 68) {
        dhcp_receive(data + 8, ulen - 8);
        return;
    }
    for (struct udp_sock *s = socks; s; s = s->next) {
        if (s->lport != dport || (s->rport && (s->rip != src || s->rport != sport))) continue;
        if (s->queued >= MAX_QUEUED) return;
        struct datagram *d = kmalloc(sizeof(*d) + ulen - 8);
        if (!d) return;
        d->next = 0;
        d->len = ulen - 8;
        memcpy(d->data, data + 8, d->len);
        if (s->tail) s->tail->next = d;
        else s->head = d;
        s->tail = d;
        s->queued++;
        wake_all(&s->wq);
        return;
    }
}

static bool port_used(uint16_t port) {
    for (struct udp_sock *s = socks; s; s = s->next)
        if (s->lport == port) return true;
    return port == 68;
}

static int bind_port(struct udp_sock *s, uint16_t port) {
    if (s->lport) return port ? -EINVAL : 0;
    if (!port) {
        static uint16_t next = 0;
        if (!next) next = 49152 + net_random() % 16384;
        for (int i = 0; i < 16384 && !port; i++) {
            uint16_t p = next;
            next = next == 65535 ? 49152 : next + 1;
            if (!port_used(p)) port = p;
        }
        if (!port) return -EADDRINUSE;
    } else if (port_used(port)) {
        return -EADDRINUSE;
    }
    s->lport = port;
    s->next = socks;
    socks = s;
    return 0;
}

static int64_t udp_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct udp_sock *s = vn->data;
    uint64_t fl = irq_save();
    while (!s->head) {
        if (thread_current()->nonblock) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (wait_on(&s->wq)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    struct datagram *d = s->head;
    if (!(s->head = d->next)) s->tail = 0;
    s->queued--;
    irq_restore(fl);
    uint64_t n = d->len < len ? d->len : len;
    memcpy(buf, d->data, n);
    kfree(d);
    return n;
}

static int64_t udp_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct udp_sock *s = vn->data;
    if (!s->rport) return -EDESTADDRREQ;
    if (len > ETH_MTU - 28) return -EMSGSIZE;
    uint8_t data[ETH_MTU];
    memcpy(data, buf, len);
    uint64_t fl = irq_save();
    int err = udp_send(s->lport, s->rip, s->rport, data, len);
    irq_restore(fl);
    return err ? err : (int64_t)len;
}

static int udp_poll(struct vnode *vn) {
    struct udp_sock *s = vn->data;
    return POLLOUT | (s->head ? POLLIN : 0);
}

static void udp_release(struct vnode *vn, struct file *f) {
    struct udp_sock *s = vn->data;
    uint64_t fl = irq_save();
    for (struct udp_sock **pp = &socks; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    irq_restore(fl);
    while (s->head) {
        struct datagram *d = s->head;
        s->head = d->next;
        kfree(d);
    }
    kfree(s);
}

const struct vnode_ops udp_vnode_ops = {.read = udp_read, .write = udp_write, .poll = udp_poll, .release = udp_release};

static int udp_connect(struct file *f, uint32_t ip, uint16_t port) {
    struct udp_sock *s = f->vn->data;
    if (!net_reachable(ip)) return -ENETUNREACH;
    uint64_t fl = irq_save();
    int err = bind_port(s, 0);
    if (!err) s->rip = ip, s->rport = port;
    irq_restore(fl);
    return err;
}

static int udp_bind(struct file *f, uint32_t ip, uint16_t port) {
    uint64_t fl = irq_save();
    int err = bind_port(f->vn->data, port);
    irq_restore(fl);
    return err;
}

static int udp_shutdown(struct file *f, int how) { return 0; }

static void udp_name(struct file *f, bool peer, uint32_t *ip, uint16_t *port) {
    struct udp_sock *s = f->vn->data;
    *ip = peer ? s->rip : s->rport ? net_source(s->rip) : netif.ip;
    *port = peer ? s->rport : s->lport;
}

int udp_list(char *out, int size) {
    int n = 0;
    char l[16], r[16];
    for (struct udp_sock *s = socks; s && n < size; s = s->next) {
        net_fmt_ip(l, sizeof(l), s->rport ? net_source(s->rip) : 0);
        net_fmt_ip(r, sizeof(r), s->rip);
        n += snprintf(out + n, size - n, "udp   %15s:%-5u %15s:%-5u %s\n", l, s->lport, r, s->rport,
                      s->rport ? "connected" : "bound");
    }
    return n < size ? n : size;
}

static int udp_error(struct file *f) { return 0; }

static const struct inet_ops udp_inet_ops = {udp_connect, udp_bind, udp_shutdown, udp_name, udp_error, 0, 0};

int udp_socket(struct file **out) {
    struct udp_sock *s = kzalloc(sizeof(*s));
    if (!s) return -ENOMEM;
    s->vn = (struct vnode){.type = VSOCK, .mode = 0777, .ino = vfs_next_ino(), .mtime = time_now(),
                           .ops = &udp_vnode_ops, .data = s};
    if (!(*out = file_open_vnode(&s->vn, O_RDWR))) {
        kfree(s);
        return -ENOMEM;
    }
    return 0;
}

const struct inet_ops *udp_ops(void) { return &udp_inet_ops; }
