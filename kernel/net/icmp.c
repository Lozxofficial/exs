// Ping sockets: socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP), as on Linux. A
// program writes an ICMP echo request (type 8: header and payload) to a
// connected socket; the kernel puts the socket's identifier in it, fills in
// the checksum and sends it. Echo replies carrying that identifier are queued
// on the socket, and a read returns one of them, ICMP header first.
#include "net/net.h"
#include "arch.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define MAX_QUEUED 32

struct echo {
    struct echo *next;
    uint32_t len;
    uint8_t data[];
};

struct icmp_sock {
    struct vnode vn;
    uint32_t rip;
    uint16_t ident; // in place of a port
    bool connected;
    struct echo *head, *tail;
    int queued;
    uint64_t sent, received;
    struct wait_queue wq;
    struct icmp_sock *next;
};

static struct icmp_sock *socks;
const struct vnode_ops icmp_vnode_ops;

static bool ident_used(uint16_t id) {
    for (struct icmp_sock *s = socks; s; s = s->next)
        if (s->ident == id) return true;
    return false;
}

void icmp_echo_reply(uint32_t src, const uint8_t *data, uint32_t len) {
    uint16_t id = data[4] << 8 | data[5];
    for (struct icmp_sock *s = socks; s; s = s->next) {
        if (s->ident != id || (s->connected && s->rip != src)) continue;
        if (s->queued >= MAX_QUEUED) return;
        struct echo *e = kmalloc(sizeof(*e) + len);
        if (!e) return;
        e->next = 0;
        e->len = len;
        memcpy(e->data, data, len);
        if (s->tail) s->tail->next = e;
        else s->head = e;
        s->tail = e;
        s->queued++;
        s->received++;
        wake_all(&s->wq);
        return;
    }
}

static int64_t icmp_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct icmp_sock *s = vn->data;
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
    struct echo *e = s->head;
    if (!(s->head = e->next)) s->tail = 0;
    s->queued--;
    irq_restore(fl);
    uint64_t n = e->len < len ? e->len : len;
    memcpy(buf, e->data, n);
    kfree(e);
    return n;
}

static int64_t icmp_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct icmp_sock *s = vn->data;
    if (!s->connected) return -EDESTADDRREQ;
    if (len < 8) return -EINVAL;
    if (len > ETH_MTU - 20) return -EMSGSIZE;
    uint8_t frame[ETH_HLEN + ETH_MTU];
    uint8_t *m = frame + IP_PAYLOAD_OFF;
    memcpy(m, buf, len);
    if (m[0] != 8 || m[1] != 0) return -EINVAL; // echo requests only
    m[2] = m[3] = 0;
    m[4] = s->ident >> 8, m[5] = s->ident;
    uint16_t c = ip_checksum(m, len, 0);
    memcpy(m + 2, &c, 2);
    uint64_t fl = irq_save();
    int err = ip_send(s->rip, IP_PROTO_ICMP, frame, len);
    if (!err) s->sent++;
    irq_restore(fl);
    return err ? err : (int64_t)len;
}

static int icmp_poll(struct vnode *vn) {
    struct icmp_sock *s = vn->data;
    return POLLOUT | (s->head ? POLLIN : 0);
}

static void icmp_release(struct vnode *vn, struct file *f) {
    struct icmp_sock *s = vn->data;
    uint64_t fl = irq_save();
    for (struct icmp_sock **pp = &socks; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    irq_restore(fl);
    while (s->head) {
        struct echo *e = s->head;
        s->head = e->next;
        kfree(e);
    }
    kfree(s);
}

const struct vnode_ops icmp_vnode_ops = {
    .read = icmp_read, .write = icmp_write, .poll = icmp_poll, .release = icmp_release};

static int icmp_connect(struct file *f, uint32_t ip, uint16_t port) {
    struct icmp_sock *s = f->vn->data;
    if (!net_reachable(ip)) return -ENETUNREACH;
    s->rip = ip;
    s->connected = true;
    return 0;
}

// bind's port picks the identifier (0: keep the one chosen at random)
static int icmp_bind(struct file *f, uint32_t ip, uint16_t port) {
    struct icmp_sock *s = f->vn->data;
    if (!port || port == s->ident) return 0;
    uint64_t fl = irq_save();
    int err = ident_used(port) ? -EADDRINUSE : 0;
    if (!err) s->ident = port;
    irq_restore(fl);
    return err;
}

static int icmp_shutdown(struct file *f, int how) { return 0; }

static void icmp_name(struct file *f, bool peer, uint32_t *ip, uint16_t *port) {
    struct icmp_sock *s = f->vn->data;
    *ip = peer ? s->rip : s->connected ? net_source(s->rip) : netif.ip;
    *port = peer ? 0 : s->ident;
}

static int icmp_error(struct file *f) { return 0; }

static const struct inet_ops icmp_inet_ops = {icmp_connect, icmp_bind, icmp_shutdown, icmp_name, icmp_error, 0, 0};
const struct inet_ops *icmp_ops(void) { return &icmp_inet_ops; }

int icmp_list(char *out, int size) {
    int n = 0;
    char r[16];
    for (struct icmp_sock *s = socks; s && n < size; s = s->next) {
        net_fmt_ip(r, sizeof(r), s->rip);
        n += snprintf(out + n, size - n, "icmp  id %-5u -> %s, %lu sent, %lu replies\n", s->ident, r, s->sent,
                      s->received);
    }
    return n < size ? n : size;
}

int icmp_socket(struct file **out) {
    struct icmp_sock *s = kzalloc(sizeof(*s));
    if (!s) return -ENOMEM;
    s->vn = (struct vnode){.type = VSOCK, .mode = 0777, .ino = vfs_next_ino(), .mtime = time_now(),
                           .ops = &icmp_vnode_ops, .data = s};
    if (!(*out = file_open_vnode(&s->vn, O_RDWR))) {
        kfree(s);
        return -ENOMEM;
    }
    uint64_t fl = irq_save();
    do s->ident = net_random() | 1;
    while (ident_used(s->ident));
    s->next = socks;
    socks = s;
    irq_restore(fl);
    return 0;
}
