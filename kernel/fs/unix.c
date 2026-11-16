// Local stream sockets (AF_UNIX, SOCK_STREAM): how programs talk to the
// display server. Names live in a table of their own rather than as files.
#include "fs/vfs.h"
#include "arch.h"
#include "lib/errno.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define RX_SIZE 65536
#define MAX_BACKLOG 32
#define NAME_LEN 108

enum { S_NEW, S_LISTEN, S_CONNECTED };

struct usock {
    struct vnode vn;
    int state;
    struct usock *peer; // 0 once the other end is gone
    bool peer_shut;     // the peer will send nothing more
    uint8_t *rx;
    uint32_t rx_head, rx_tail;
    struct wait_queue wq;
    // listening sockets
    char name[NAME_LEN];
    struct usock *backlog[MAX_BACKLOG];
    int nbacklog, max_backlog;
    struct usock *next_bound;
};

static const struct vnode_ops sock_ops;
static struct usock *bound;

static uint32_t rx_used(struct usock *s) { return s->rx_head - s->rx_tail; }

static struct usock *sock_new(void) {
    struct usock *s = kzalloc(sizeof(*s));
    if (!s) return 0;
    if (!(s->rx = kmalloc(RX_SIZE))) {
        kfree(s);
        return 0;
    }
    s->vn = (struct vnode){.type = VSOCK, .mode = 0777, .ino = vfs_next_ino(), .mtime = time_now(),
                           .ops = &sock_ops, .data = s};
    return s;
}

static void sock_free(struct usock *s) {
    kfree(s->rx);
    kfree(s);
}

static struct file *sock_file(struct usock *s) { return file_open_vnode(&s->vn, O_RDWR); }

static struct usock *sock_of(struct file *f) { return f->vn->type == VSOCK ? f->vn->data : 0; }

// Disconnects s from its peer; interrupts off.
static void disconnect(struct usock *s) {
    if (s->peer) {
        s->peer->peer = 0;
        wake_all(&s->peer->wq);
        s->peer = 0;
    }
}

static int64_t sock_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct usock *s = vn->data;
    if (s->state != S_CONNECTED) return -ENOTCONN;
    uint64_t fl = irq_save();
    while (!rx_used(s) && s->peer && !s->peer_shut) {
        if (thread_current()->nonblock) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (wait_on(&s->wq)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    uint64_t n = 0;
    uint8_t *o = buf;
    while (n < len && rx_used(s)) o[n++] = s->rx[s->rx_tail++ % RX_SIZE];
    if (n && s->peer) wake_all(&s->peer->wq); // a writer may be waiting for room
    irq_restore(fl);
    return n;
}

static int64_t sock_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct usock *s = vn->data;
    if (s->state != S_CONNECTED) return -ENOTCONN;
    const uint8_t *in = buf;
    uint64_t n = 0;
    uint64_t fl = irq_save();
    while (n < len) {
        struct usock *p = s->peer;
        if (!p || p->peer_shut) {
            irq_restore(fl);
            return n ? (int64_t)n : -EPIPE;
        }
        if (rx_used(p) == RX_SIZE) {
            if (thread_current()->nonblock) break;
            wake_all(&p->wq);
            if (wait_on(&s->wq)) {
                irq_restore(fl);
                return n ? (int64_t)n : -EINTR;
            }
            continue;
        }
        while (n < len && rx_used(p) < RX_SIZE) p->rx[p->rx_head++ % RX_SIZE] = in[n++];
        wake_all(&p->wq);
    }
    irq_restore(fl);
    return n ? (int64_t)n : -EAGAIN;
}

static int sock_poll(struct vnode *vn) {
    struct usock *s = vn->data;
    if (s->state == S_LISTEN) return s->nbacklog ? POLLIN : 0;
    if (s->state != S_CONNECTED) return POLLOUT;
    int r = 0;
    if (rx_used(s)) r |= POLLIN;
    if (!s->peer || s->peer_shut) r |= POLLIN | POLLHUP;
    else if (rx_used(s->peer) < RX_SIZE) r |= POLLOUT;
    return r;
}

static void sock_release(struct vnode *vn, struct file *f) {
    struct usock *s = vn->data;
    uint64_t fl = irq_save();
    if (s->state == S_LISTEN) {
        for (struct usock **pp = &bound; *pp; pp = &(*pp)->next_bound)
            if (*pp == s) {
                *pp = s->next_bound;
                break;
            }
        for (int i = 0; i < s->nbacklog; i++) { // connections nobody accepted
            disconnect(s->backlog[i]);
            sock_free(s->backlog[i]);
        }
    }
    disconnect(s);
    irq_restore(fl);
    sock_free(s);
}

static const struct vnode_ops sock_ops = {
    .read = sock_read, .write = sock_write, .poll = sock_poll, .release = sock_release};

int unix_socket(struct file **out) {
    struct usock *s = sock_new();
    if (!s) return -ENOMEM;
    if (!(*out = sock_file(s))) {
        sock_free(s);
        return -ENOMEM;
    }
    return 0;
}

int unix_socketpair(struct file **a, struct file **b) {
    struct usock *x = sock_new(), *y = sock_new();
    struct file *fa = x ? sock_file(x) : 0, *fb = y ? sock_file(y) : 0;
    if (!fa || !fb) {
        if (fa) file_put(fa);
        else if (x) sock_free(x);
        if (fb) file_put(fb);
        else if (y) sock_free(y);
        return -ENOMEM;
    }
    x->state = y->state = S_CONNECTED;
    x->peer = y;
    y->peer = x;
    *a = fa;
    *b = fb;
    return 0;
}

static struct usock *find_bound(const char *name) {
    for (struct usock *s = bound; s; s = s->next_bound)
        if (!strcmp(s->name, name)) return s;
    return 0;
}

int unix_bind(struct file *f, const char *name) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (s->state != S_NEW || s->name[0]) return -EINVAL;
    if (!name[0] || strlen(name) >= NAME_LEN) return -EINVAL;
    uint64_t fl = irq_save();
    int err = find_bound(name) ? -EADDRINUSE : 0;
    if (!err) {
        memcpy(s->name, name, strlen(name) + 1);
        s->next_bound = bound;
        bound = s;
    }
    irq_restore(fl);
    return err;
}

int unix_listen(struct file *f, int backlog) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (!s->name[0] || s->state == S_CONNECTED) return -EINVAL;
    s->state = S_LISTEN;
    s->max_backlog = backlog <= 0 ? 1 : backlog > MAX_BACKLOG ? MAX_BACKLOG : backlog;
    return 0;
}

int unix_connect(struct file *f, const char *name) {
    struct usock *c = sock_of(f);
    if (!c) return -ENOTSOCK;
    if (c->state == S_CONNECTED) return -EISCONN;
    if (c->state != S_NEW) return -EINVAL;
    struct usock *srv = sock_new();
    if (!srv) return -ENOMEM;
    uint64_t fl = irq_save();
    struct usock *l = find_bound(name);
    int err = !l || l->state != S_LISTEN || l->nbacklog >= l->max_backlog ? -ECONNREFUSED : 0;
    if (!err) {
        srv->state = c->state = S_CONNECTED;
        srv->peer = c;
        c->peer = srv;
        l->backlog[l->nbacklog++] = srv;
        wake_all(&l->wq);
    }
    irq_restore(fl);
    if (err) sock_free(srv);
    return err;
}

int unix_accept(struct file *f, struct file **out) {
    struct usock *l = sock_of(f);
    if (!l) return -ENOTSOCK;
    if (l->state != S_LISTEN) return -EINVAL;
    uint64_t fl = irq_save();
    while (!l->nbacklog) {
        if (f->flags & O_NONBLOCK) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (wait_on(&l->wq)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    struct usock *s = l->backlog[0];
    memmove(l->backlog, l->backlog + 1, --l->nbacklog * sizeof(l->backlog[0]));
    irq_restore(fl);
    if (!(*out = sock_file(s))) {
        fl = irq_save();
        disconnect(s);
        irq_restore(fl);
        sock_free(s);
        return -ENOMEM;
    }
    return 0;
}

// how: 0 no more reads, 1 no more writes, 2 both.
int unix_shutdown(struct file *f, int how) {
    struct usock *s = sock_of(f);
    if (!s) return -ENOTSOCK;
    if (s->state != S_CONNECTED) return -ENOTCONN;
    uint64_t fl = irq_save();
    if ((how == 1 || how == 2) && s->peer) {
        s->peer->peer_shut = true;
        wake_all(&s->peer->wq);
    }
    if (how == 0 || how == 2) s->peer_shut = true;
    irq_restore(fl);
    return 0;
}
