// Pipes: a ring buffer with a read end and a write end. Readers sleep while
// it is empty and see end of file once the write end is closed; writers
// sleep while it is full and get EPIPE once the read end is closed.
#include "fs/vfs.h"
#include "arch.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define PIPE_SIZE 4096

struct pipe {
    uint8_t buf[PIPE_SIZE];
    uint32_t head, tail; // bytes in use: head - tail
    bool reader_open, writer_open;
    struct wait_queue readers, writers;
    struct vnode *read_vn, *write_vn;
};

static int64_t pipe_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct pipe *p = vn->data;
    uint64_t fl = irq_save();
    while (p->head == p->tail && p->writer_open)
        if (wait_on(&p->readers)) {
            irq_restore(fl);
            return -EINTR;
        }
    uint64_t n = 0;
    uint8_t *out = buf;
    while (n < len && p->tail != p->head) out[n++] = p->buf[p->tail++ % PIPE_SIZE];
    if (n) wake_all(&p->writers);
    irq_restore(fl);
    return n;
}

static int64_t pipe_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct pipe *p = vn->data;
    const uint8_t *in = buf;
    uint64_t n = 0;
    uint64_t fl = irq_save();
    while (n < len) {
        if (!p->reader_open) {
            irq_restore(fl);
            if (!n) signal_send_thread(thread_current(), SIGPIPE);
            return n ? (int64_t)n : -EPIPE;
        }
        if (p->head - p->tail == PIPE_SIZE) {
            if (thread_current()->nonblock) break; // partial write
            wake_all(&p->readers);
            if (wait_on(&p->writers)) {
                irq_restore(fl);
                return n ? (int64_t)n : -EINTR;
            }
            continue;
        }
        while (n < len && p->head - p->tail < PIPE_SIZE) p->buf[p->head++ % PIPE_SIZE] = in[n++];
    }
    wake_all(&p->readers);
    irq_restore(fl);
    return n;
}

static int pipe_poll(struct vnode *vn) {
    struct pipe *p = vn->data;
    if (vn == p->read_vn)
        return (p->head != p->tail ? POLLIN : 0) | (p->writer_open ? 0 : POLLHUP);
    return p->reader_open ? (p->head - p->tail < PIPE_SIZE ? POLLOUT : 0) : POLLERR;
}

static void pipe_release(struct vnode *vn, struct file *f) {
    struct pipe *p = vn->data;
    uint64_t fl = irq_save();
    if (vn == p->read_vn) p->reader_open = false;
    else p->writer_open = false;
    wake_all(&p->readers);
    wake_all(&p->writers);
    bool done = !p->reader_open && !p->writer_open;
    irq_restore(fl);
    if (done) {
        kfree(p->read_vn);
        kfree(p->write_vn);
        kfree(p);
    }
}

static const struct vnode_ops pipe_ops = {.read = pipe_read, .write = pipe_write, .release = pipe_release,
                                        .poll = pipe_poll};

int pipe_create(struct file **read_end, struct file **write_end) {
    struct pipe *p = kzalloc(sizeof(*p));
    struct vnode *r = kzalloc(sizeof(*r)), *w = kzalloc(sizeof(*w));
    struct file *rf = 0, *wf = 0;
    if (p && r && w) {
        for (struct vnode *vn = r; vn; vn = vn == r ? w : 0) {
            vn->type = VFIFO;
            vn->mode = 0600;
            vn->ino = vfs_next_ino();
            vn->mtime = time_now();
            vn->ops = &pipe_ops;
            vn->data = p;
        }
        rf = file_open_vnode(r, O_RDONLY);
        wf = file_open_vnode(w, O_WRONLY);
    }
    if (!rf || !wf) {
        kfree(rf);
        kfree(wf);
        kfree(r);
        kfree(w);
        kfree(p);
        return -ENOMEM;
    }
    p->read_vn = r;
    p->write_vn = w;
    p->reader_open = p->writer_open = true;
    *read_end = rf;
    *write_end = wf;
    return 0;
}
