// TCP: client connections (connect, then read and write a byte stream) and
// listening sockets (bind, listen, accept). A listener answers a SYN with a
// SYN-ACK from a new connection in SYN_RCVD; once the handshake's ACK comes
// the connection waits in the listener's accept queue until accept takes it.
// Each connection has a 64 KiB receive buffer, which is the window it
// advertises, and a 64 KiB send buffer kept until the peer acknowledges it.
// Lost segments are resent from the first unacknowledged byte, after a
// timeout that doubles each time or after three duplicate ACKs. Segments
// that arrive out of order are dropped and recovered by the sender.
#include "net/net.h"
#include "arch.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define BUF_SIZE 65536
#define OUR_MSS (ETH_MTU - 40)
#define SYN_RETRIES 4  // 1+2+4+8 s: a connect gives up after 15 seconds
#define DATA_RETRIES 8
#define TIME_WAIT_SECS 2
#define FIN_WAIT_SECS 30 // an orphan waiting for the peer's FIN
#define MAX_BACKLOG 64

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

enum {
    CLOSED, SYN_SENT, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSING, TIME_WAIT, CLOSE_WAIT, LAST_ACK, LISTEN, SYN_RCVD
};
static const char *const state_names[] = {"CLOSED",     "SYN_SENT",   "ESTABLISHED", "FIN_WAIT_1",
                                          "FIN_WAIT_2", "CLOSING",    "TIME_WAIT",   "CLOSE_WAIT",
                                          "LAST_ACK",   "LISTEN",     "SYN_RCVD"};

struct tcp_sock {
    struct vnode vn;
    int state;
    int err;     // why it closed (ECONNREFUSED, ECONNRESET, ETIMEDOUT...)
    bool orphan; // closed by its owner; freed once the connection is over
    bool linked; // on the conns list (connecting, connected, bound or listening)
    uint32_t lip, rip; // our address (127.0.0.1 over loopback) and the peer's
    uint16_t lport, rport;
    // a listener: connections not yet accepted, and the accept queue of the
    // established ones among them (oldest first)
    int backlog, pending;
    struct tcp_sock *aq_head, *aq_tail;
    // a connection made by a listener, until accept takes it
    struct tcp_sock *parent, *aq_next;
    bool in_queue;
    // sending: sbuf holds s_len bytes starting at sequence number snd_una
    uint32_t snd_una, snd_nxt, snd_wnd;
    uint16_t mss;
    uint8_t *sbuf;
    uint32_t s_start, s_len;
    bool fin_queued, fin_sent;
    int dupacks;
    // receiving: rbuf holds r_len bytes not yet read
    uint32_t rcv_nxt;
    uint8_t *rbuf;
    uint32_t r_start, r_len;
    uint32_t adv_wnd; // the window we last advertised
    bool fin_received;
    // timers, in ticks (0: off)
    uint64_t rto, rto_at, close_at;
    int retries;
    struct wait_queue wq;
    struct tcp_sock *next;
};

static struct tcp_sock *conns;
const struct vnode_ops tcp_vnode_ops;

static int32_t seqdiff(uint32_t a, uint32_t b) { return (int32_t)(a - b); }

static uint32_t rcv_space(struct tcp_sock *s) {
    uint32_t free = BUF_SIZE - s->r_len;
    return free > 65535 ? 65535 : free;
}

static uint32_t in_flight(struct tcp_sock *s) { return s->snd_nxt - s->snd_una; }

// Sends one segment carrying `len` bytes of the send buffer from `seq`.
static void send_segment(struct tcp_sock *s, uint32_t seq, uint8_t flags, uint32_t len) {
    uint8_t buf[ETH_HLEN + ETH_MTU];
    uint8_t *t = buf + IP_PAYLOAD_OFF;
    uint32_t hl = flags & F_SYN ? 24 : 20;
    uint32_t win = rcv_space(s);
    s->adv_wnd = win;
    uint32_t ack = flags & F_ACK ? s->rcv_nxt : 0;
    t[0] = s->lport >> 8, t[1] = s->lport, t[2] = s->rport >> 8, t[3] = s->rport;
    t[4] = seq >> 24, t[5] = seq >> 16, t[6] = seq >> 8, t[7] = seq;
    t[8] = ack >> 24, t[9] = ack >> 16, t[10] = ack >> 8, t[11] = ack;
    t[12] = (hl / 4) << 4, t[13] = flags, t[14] = win >> 8, t[15] = win;
    t[16] = t[17] = t[18] = t[19] = 0;
    if (flags & F_SYN) t[20] = 2, t[21] = 4, t[22] = OUR_MSS >> 8, t[23] = OUR_MSS & 0xFF;
    uint32_t off = seq - s->snd_una; // where in the send buffer
    for (uint32_t i = 0; i < len; i++) t[hl + i] = s->sbuf[(s->s_start + off + i) % BUF_SIZE];
    uint16_t c = ip_checksum(t, hl + len, ip_pseudo_sum(net_source(s->rip), s->rip, IP_PROTO_TCP, hl + len));
    memcpy(t + 16, &c, 2);
    ip_send(s->rip, IP_PROTO_TCP, buf, hl + len);
}

// A reset for a segment that belongs to no connection.
static void send_reset(uint32_t dst, uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack, uint8_t flags) {
    struct tcp_sock tmp = {.rip = dst, .lport = sport, .rport = dport, .rcv_nxt = ack, .r_len = BUF_SIZE};
    send_segment(&tmp, seq, flags, 0);
}

static void arm_rto(struct tcp_sock *s) { s->rto_at = timer_ticks() + s->rto; }

// Sends what the window allows, then the FIN once everything else is out.
static void output(struct tcp_sock *s) {
    if (s->state != ESTABLISHED && s->state != CLOSE_WAIT && s->state != FIN_WAIT_1 && s->state != CLOSING &&
        s->state != LAST_ACK)
        return;
    for (;;) {
        uint32_t sent = in_flight(s) - (s->fin_sent ? 1 : 0);
        uint32_t unsent = s->s_len - sent;
        uint32_t wnd = s->snd_wnd > in_flight(s) ? s->snd_wnd - in_flight(s) : 0;
        uint32_t n = unsent < s->mss ? unsent : s->mss;
        if (n > wnd) n = wnd;
        if (!n || s->fin_sent) break;
        send_segment(s, s->snd_nxt, F_ACK | (n == unsent ? F_PSH : 0), n);
        s->snd_nxt += n;
        if (!s->rto_at) arm_rto(s);
    }
    if (s->fin_queued && !s->fin_sent && in_flight(s) == s->s_len) {
        send_segment(s, s->snd_nxt, F_FIN | F_ACK, 0);
        s->snd_nxt++;
        s->fin_sent = true;
        if (s->state == ESTABLISHED) s->state = FIN_WAIT_1;
        else if (s->state == CLOSE_WAIT) s->state = LAST_ACK;
        if (!s->rto_at) arm_rto(s);
    }
}

static void unlink_conn(struct tcp_sock *s) {
    for (struct tcp_sock **pp = &conns; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
}

// Takes a connection that was never accepted off its listener.
static void detach_child(struct tcp_sock *s) {
    struct tcp_sock *l = s->parent;
    if (!l) return;
    if (s->in_queue) {
        for (struct tcp_sock **pp = &l->aq_head; *pp; pp = &(*pp)->aq_next)
            if (*pp == s) {
                *pp = s->aq_next;
                break;
            }
        l->aq_tail = 0;
        for (struct tcp_sock *q = l->aq_head; q; q = q->aq_next) l->aq_tail = q;
        s->in_queue = false;
    }
    l->pending--;
    s->parent = 0;
}

static void free_conn(struct tcp_sock *s) {
    detach_child(s);
    unlink_conn(s);
    kfree(s->sbuf);
    kfree(s->rbuf);
    kfree(s);
}

// The connection is over (err: why, 0 for a normal end).
static void set_closed(struct tcp_sock *s, int err) {
    s->state = CLOSED;
    if (err && !s->err) s->err = err;
    s->rto_at = s->close_at = 0;
    wake_all(&s->wq); // an orphan is freed by tcp_tick
}

// Retransmission from the oldest unacknowledged byte.
static void retransmit(struct tcp_sock *s) {
    if (s->state == SYN_SENT || s->state == SYN_RCVD) {
        send_segment(s, s->snd_una, s->state == SYN_SENT ? F_SYN : F_SYN | F_ACK, 0);
        return;
    }
    s->snd_nxt = s->snd_una;
    s->fin_sent = false;
    uint32_t n = s->s_len < s->mss ? s->s_len : s->mss;
    if (n) {
        send_segment(s, s->snd_nxt, F_ACK | F_PSH, n); // also probes a zero window
        s->snd_nxt += n;
    }
    if (n == s->s_len) output(s); // the FIN, if it is due
    else if (s->snd_wnd > n) output(s);
}

void tcp_tick(void) {
    uint64_t now = timer_ticks();
    for (struct tcp_sock *s = conns, *next; s; s = next) {
        next = s->next;
        if ((s->orphan || s->parent) && s->state == CLOSED) {
            free_conn(s);
            continue;
        }
        if (s->close_at && now >= s->close_at) {
            set_closed(s, s->state == TIME_WAIT ? 0 : ETIMEDOUT);
            continue;
        }
        if (!s->rto_at || now < s->rto_at) continue;
        bool handshake = s->state == SYN_SENT || s->state == SYN_RCVD;
        if (++s->retries > (handshake ? SYN_RETRIES : DATA_RETRIES)) {
            if (s->state != SYN_SENT) send_segment(s, s->snd_nxt, F_RST | F_ACK, 0);
            set_closed(s, ETIMEDOUT);
            continue;
        }
        s->rto = s->rto * 2 > 16 * timer_hz() ? 16 * timer_hz() : s->rto * 2;
        arm_rto(s);
        retransmit(s);
    }
}

// The next hop for dst could not be found: connects to it fail now.
void tcp_unreachable(uint32_t hop) {
    for (struct tcp_sock *s = conns, *next; s; s = next) {
        next = s->next;
        uint32_t h = (s->rip & netif.mask) == (netif.ip & netif.mask) ? s->rip : netif.gateway;
        if (s->state == SYN_SENT && h == hop) set_closed(s, EHOSTUNREACH);
    }
}

static void got_ack(struct tcp_sock *s, uint32_t ack, uint32_t win, uint32_t datalen) {
    if (seqdiff(ack, s->snd_una) > 0 && seqdiff(ack, s->snd_nxt) <= 0) {
        uint32_t acked = ack - s->snd_una;
        uint32_t data = acked < s->s_len ? acked : s->s_len;
        s->s_start = (s->s_start + data) % BUF_SIZE;
        s->s_len -= data;
        bool fin_acked = s->fin_sent && ack == s->snd_nxt;
        s->snd_una = ack;
        s->snd_wnd = win;
        s->retries = 0;
        s->dupacks = 0;
        s->rto = timer_hz();
        s->rto_at = 0;
        if (in_flight(s)) arm_rto(s);
        wake_all(&s->wq); // room to write
        if (fin_acked) {
            if (s->state == FIN_WAIT_1) {
                s->state = FIN_WAIT_2;
                if (s->orphan) s->close_at = timer_ticks() + FIN_WAIT_SECS * timer_hz();
            } else if (s->state == CLOSING) {
                s->state = TIME_WAIT;
                s->close_at = timer_ticks() + TIME_WAIT_SECS * timer_hz();
            } else if (s->state == LAST_ACK) {
                set_closed(s, 0);
            }
        }
    } else if (ack == s->snd_una) {
        bool more_room = win > s->snd_wnd;
        s->snd_wnd = win;
        if (more_room) wake_all(&s->wq);
        if (!datalen && in_flight(s) && !more_room && ++s->dupacks == 3) {
            s->snd_nxt = s->snd_una; // fast retransmit
            s->fin_sent = false;
            output(s);
        }
    }
}

// The MSS option of a SYN (536 if it has none), within our limits.
static uint16_t peer_mss(const uint8_t *data, uint32_t hl) {
    uint32_t mss = 536;
    for (uint32_t i = 20; i + 1 < hl;) { // options: MSS is the one that matters
        uint8_t kind = data[i];
        if (kind == 0) break;
        if (kind == 1) {
            i++;
            continue;
        }
        uint8_t olen = data[i + 1];
        if (olen < 2 || i + olen > hl) break;
        if (kind == 2 && olen == 4) mss = data[i + 2] << 8 | data[i + 3];
        i += olen;
    }
    if (mss > OUR_MSS) mss = OUR_MSS;
    if (mss < 64) mss = 64;
    return mss;
}

static struct tcp_sock *new_sock(void);

// A SYN for a listening socket: a new connection answers it with a SYN-ACK.
static void listener_syn(struct tcp_sock *l, uint32_t src, uint32_t dst, const uint8_t *data, uint32_t hl) {
    if (l->pending >= l->backlog) return; // full: the client will try again
    struct tcp_sock *c = new_sock();
    if (!c) return;
    uint32_t seq = (uint32_t)data[4] << 24 | data[5] << 16 | data[6] << 8 | data[7];
    c->lip = dst;
    c->rip = src;
    c->lport = l->lport;
    c->rport = data[0] << 8 | data[1];
    c->rcv_nxt = seq + 1;
    c->snd_una = c->snd_nxt = net_random();
    c->snd_wnd = data[14] << 8 | data[15];
    c->mss = peer_mss(data, hl);
    c->rto = timer_hz();
    c->state = SYN_RCVD;
    c->parent = l;
    l->pending++;
    c->linked = true;
    c->next = conns;
    conns = c;
    send_segment(c, c->snd_nxt, F_SYN | F_ACK, 0);
    c->snd_nxt++;
    arm_rto(c);
}

void tcp_receive(uint32_t src, uint32_t dst, const uint8_t *data, uint32_t len) {
    if (len < 20) return;
    uint32_t hl = (data[12] >> 4) * 4;
    if (hl < 20 || hl > len) return;
    if (ip_checksum(data, len, ip_pseudo_sum(src, dst, IP_PROTO_TCP, len))) return;
    uint16_t sport = data[0] << 8 | data[1], dport = data[2] << 8 | data[3];
    uint32_t seq = (uint32_t)data[4] << 24 | data[5] << 16 | data[6] << 8 | data[7];
    uint32_t ack = (uint32_t)data[8] << 24 | data[9] << 16 | data[10] << 8 | data[11];
    uint8_t flags = data[13];
    uint32_t win = data[14] << 8 | data[15];
    const uint8_t *payload = data + hl;
    uint32_t plen = len - hl;

    struct tcp_sock *s = conns;
    while (s && !(s->lport == dport && s->rport == sport && s->rip == src && s->state != CLOSED && s->state != LISTEN))
        s = s->next;
    if (!s) { // a new connection for a listener?
        for (s = conns; s && !(s->state == LISTEN && s->lport == dport); s = s->next) {}
        if (s && (flags & (F_SYN | F_ACK | F_RST)) == F_SYN) {
            listener_syn(s, src, dst, data, hl);
            return;
        }
        if (s && (flags & F_RST)) return;
        if (s && !(flags & F_ACK)) return;
        s = 0; // an ACK for no connection: reset it
    }
    if (!s || s->state == CLOSED) {
        if (flags & F_RST) return;
        if (flags & F_ACK) send_reset(src, dport, sport, ack, 0, F_RST);
        else send_reset(src, dport, sport, 0, seq + plen + (flags & F_SYN ? 1 : 0) + (flags & F_FIN ? 1 : 0), F_RST | F_ACK);
        return;
    }

    if (s->state == SYN_SENT) {
        if ((flags & F_ACK) && ack != s->snd_nxt) {
            if (!(flags & F_RST)) send_reset(src, dport, sport, ack, 0, F_RST);
            return;
        }
        if (flags & F_RST) {
            if (flags & F_ACK) set_closed(s, ECONNREFUSED);
            return;
        }
        if (!(flags & F_SYN) || !(flags & F_ACK)) return; // simultaneous open is not supported
        s->rcv_nxt = seq + 1;
        s->snd_una = ack;
        s->snd_wnd = win;
        s->mss = peer_mss(data, hl);
        s->state = ESTABLISHED;
        s->retries = 0;
        s->rto = timer_hz();
        s->rto_at = 0;
        send_segment(s, s->snd_nxt, F_ACK, 0);
        wake_all(&s->wq);
        output(s);
        return;
    }

    if (s->state == SYN_RCVD) {
        if (flags & F_RST) {
            if ((uint32_t)seqdiff(seq, s->rcv_nxt) < 65536) set_closed(s, ECONNRESET);
            return;
        }
        if (flags & F_SYN) { // their SYN again: our SYN-ACK was lost
            send_segment(s, s->snd_una, F_SYN | F_ACK, 0);
            return;
        }
        if (!(flags & F_ACK)) return;
        if (ack != s->snd_nxt) {
            send_reset(src, dport, sport, ack, 0, F_RST);
            return;
        }
        // the handshake is done: into the accept queue
        s->snd_una = ack;
        s->snd_wnd = win;
        s->state = ESTABLISHED;
        s->retries = 0;
        s->rto = timer_hz();
        s->rto_at = 0;
        struct tcp_sock *l = s->parent;
        if (l) {
            s->in_queue = true;
            s->aq_next = 0;
            if (l->aq_tail) l->aq_tail->aq_next = s;
            else l->aq_head = s;
            l->aq_tail = s;
            wake_all(&l->wq);
        }
        // and on, for any data or FIN that came with the ACK
    }

    if (flags & F_RST) {
        if ((uint32_t)seqdiff(seq, s->rcv_nxt) < 65536) set_closed(s, s->state == TIME_WAIT ? 0 : ECONNRESET);
        return;
    }
    if (flags & F_SYN) { // a stray SYN in a synchronized state: say where we are
        send_segment(s, s->snd_nxt, F_ACK, 0);
        return;
    }
    if (flags & F_ACK) got_ack(s, ack, win, plen);
    if (s->state == CLOSED) return; // the ACK finished it

    bool send_ack = false;
    // trim what we already have from the front of a retransmission
    if (plen && seqdiff(seq, s->rcv_nxt) < 0) {
        uint32_t skip = s->rcv_nxt - seq;
        if (skip >= plen) {
            plen = 0;
            flags &= ~F_FIN;
            send_ack = true;
        } else {
            payload += skip;
            plen -= skip;
        }
        seq = s->rcv_nxt;
    }
    if (plen) {
        if (seq != s->rcv_nxt || s->fin_received) {
            send_ack = true; // out of order: the duplicate ACK asks for what is missing
            flags &= ~F_FIN;
            plen = 0;
        } else {
            uint32_t room = BUF_SIZE - s->r_len, n = plen < room ? plen : room;
            if (s->orphan) n = plen; // nobody will read it; take it and drop it
            for (uint32_t i = 0; i < n && !s->orphan; i++)
                s->rbuf[(s->r_start + s->r_len + i) % BUF_SIZE] = payload[i];
            if (!s->orphan) s->r_len += n;
            s->rcv_nxt += n;
            if (n < plen) flags &= ~F_FIN; // the FIN comes after what did not fit
            send_ack = true;
            wake_all(&s->wq);
        }
    }
    if ((flags & F_FIN) && seq + plen == s->rcv_nxt && !s->fin_received) {
        s->rcv_nxt++;
        s->fin_received = true;
        send_ack = true;
        if (s->state == ESTABLISHED) {
            s->state = CLOSE_WAIT;
        } else if (s->state == FIN_WAIT_1) {
            s->state = CLOSING;
        } else if (s->state == FIN_WAIT_2) {
            s->state = TIME_WAIT;
            s->close_at = timer_ticks() + TIME_WAIT_SECS * timer_hz();
        }
        wake_all(&s->wq);
    } else if ((flags & F_FIN) && s->fin_received) {
        send_ack = true; // our ACK of their FIN was lost
    }
    if (send_ack) send_segment(s, s->snd_nxt, F_ACK, 0);
    output(s);
}

// --- the socket ------------------------------------------------------------------------

static bool port_used(uint16_t port) {
    for (struct tcp_sock *s = conns; s; s = s->next)
        if (s->lport == port) return true;
    return false;
}

static int64_t tcp_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct tcp_sock *s = vn->data;
    uint64_t fl = irq_save();
    for (;;) {
        if (s->r_len || s->fin_received) break;
        if (s->state == LISTEN) {
            irq_restore(fl);
            return -ENOTCONN;
        }
        if (s->state == CLOSED) {
            int err = s->err;
            irq_restore(fl);
            return -(err ? err : ENOTCONN);
        }
        if (s->state == SYN_SENT && thread_current()->nonblock) break;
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
    while (n < len && s->r_len) {
        o[n++] = s->rbuf[s->r_start];
        s->r_start = (s->r_start + 1) % BUF_SIZE;
        s->r_len--;
    }
    // tell the peer when the window has opened up again
    if (n && s->state != CLOSED && rcv_space(s) >= s->adv_wnd + 2 * s->mss) send_segment(s, s->snd_nxt, F_ACK, 0);
    irq_restore(fl);
    if (!n && !s->r_len && !s->fin_received) return -EAGAIN;
    return n;
}

static int64_t tcp_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct tcp_sock *s = vn->data;
    const uint8_t *in = buf;
    uint64_t n = 0;
    uint64_t fl = irq_save();
    while (n < len) {
        if (s->state == SYN_SENT) {
            if (thread_current()->nonblock) break;
            if (wait_on(&s->wq)) {
                irq_restore(fl);
                return n ? (int64_t)n : -EINTR;
            }
            continue;
        }
        if ((s->state != ESTABLISHED && s->state != CLOSE_WAIT) || s->fin_queued) {
            irq_restore(fl);
            if (n) return n;
            return s->state == CLOSED && s->err ? -s->err : s->snd_una ? -EPIPE : -ENOTCONN;
        }
        if (s->s_len == BUF_SIZE) {
            if (thread_current()->nonblock) break;
            if (wait_on(&s->wq)) {
                irq_restore(fl);
                return n ? (int64_t)n : -EINTR;
            }
            continue;
        }
        while (n < len && s->s_len < BUF_SIZE) {
            s->sbuf[(s->s_start + s->s_len) % BUF_SIZE] = in[n++];
            s->s_len++;
        }
        output(s);
    }
    irq_restore(fl);
    return n ? (int64_t)n : -EAGAIN;
}

static int tcp_poll(struct vnode *vn) {
    struct tcp_sock *s = vn->data;
    if (s->state == LISTEN) return s->aq_head ? POLLIN : 0;
    int r = 0;
    if (s->r_len || s->fin_received) r |= POLLIN;
    if ((s->state == ESTABLISHED || s->state == CLOSE_WAIT) && !s->fin_queued && s->s_len < BUF_SIZE) r |= POLLOUT;
    if (s->state == CLOSED && s->snd_una) r |= POLLIN | POLLHUP | (s->err ? POLLERR : 0);
    return r;
}

static void tcp_release(struct vnode *vn, struct file *f) {
    struct tcp_sock *s = vn->data;
    uint64_t fl = irq_save();
    s->orphan = true;
    if (s->state == LISTEN) {
        // connections nobody accepted are reset
        for (struct tcp_sock *c = conns, *next; c; c = next) {
            next = c->next;
            if (c->parent != s) continue;
            if (c->state != CLOSED) send_segment(c, c->snd_nxt, F_RST | F_ACK, 0);
            free_conn(c);
        }
        free_conn(s);
    } else if (s->state == CLOSED || s->state == SYN_SENT) {
        free_conn(s);
    } else if (s->state == ESTABLISHED || s->state == CLOSE_WAIT) {
        s->fin_queued = true;
        output(s);
    } else if (s->state == FIN_WAIT_2) {
        s->close_at = timer_ticks() + FIN_WAIT_SECS * timer_hz();
    }
    irq_restore(fl);
}

const struct vnode_ops tcp_vnode_ops = {.read = tcp_read, .write = tcp_write, .poll = tcp_poll, .release = tcp_release};

static int tcp_connect(struct file *f, uint32_t ip, uint16_t port) {
    struct tcp_sock *s = f->vn->data;
    if (s->state != CLOSED || s->snd_una) return s->state == SYN_SENT ? -EALREADY : -EISCONN;
    if (!netif.up && !net_is_local(ip)) return -ENETDOWN;
    if (!net_reachable(ip)) return -ENETUNREACH;
    uint64_t fl = irq_save();
    static uint16_t next_port;
    if (!next_port) next_port = 49152 + net_random() % 16384;
    for (int i = 0; i < 16384 && !s->lport; i++) { // a bound socket keeps its port
        uint16_t p = next_port;
        next_port = next_port == 65535 ? 49152 : next_port + 1;
        if (!port_used(p)) s->lport = p;
    }
    if (!s->lport) {
        irq_restore(fl);
        return -EADDRINUSE;
    }
    s->lip = net_source(ip);
    s->rip = ip;
    s->rport = port;
    s->snd_una = s->snd_nxt = net_random();
    s->mss = 536;
    s->rto = timer_hz();
    s->state = SYN_SENT;
    if (!s->linked) {
        s->next = conns;
        conns = s;
        s->linked = true;
    }
    send_segment(s, s->snd_nxt, F_SYN, 0);
    s->snd_nxt++;
    arm_rto(s);
    if (f->flags & O_NONBLOCK) {
        irq_restore(fl);
        return -EINPROGRESS;
    }
    while (s->state == SYN_SENT)
        if (wait_on(&s->wq)) {
            irq_restore(fl);
            return -EINTR; // the connection goes on being made, as Linux does
        }
    int err = s->state == CLOSED ? -(s->err ? s->err : ECONNREFUSED) : 0;
    if (err) s->err = 0;
    irq_restore(fl);
    return err;
}

// Another socket that owns `port` for incoming connections.
static bool port_taken(struct tcp_sock *self, uint16_t port) {
    for (struct tcp_sock *s = conns; s; s = s->next)
        if (s != self && s->lport == port && (s->state == LISTEN || (s->state == CLOSED && !s->rport))) return true;
    return false;
}

// Port 0 is left for connect or listen to choose. The address is not
// checked: a socket listens on every address the machine has.
static int tcp_bind(struct file *f, uint32_t ip, uint16_t port) {
    struct tcp_sock *s = f->vn->data;
    if (s->lport || s->state != CLOSED || s->snd_una) return -EINVAL;
    if (!port) return 0;
    uint64_t fl = irq_save();
    int err = port_taken(s, port) ? -EADDRINUSE : 0;
    if (!err) {
        s->lport = port;
        s->lip = ip;
        s->next = conns;
        conns = s;
        s->linked = true;
    }
    irq_restore(fl);
    return err;
}

static int tcp_listen(struct file *f, int backlog) {
    struct tcp_sock *s = f->vn->data;
    if (s->state == LISTEN) {
        s->backlog = backlog < 1 ? 1 : backlog > MAX_BACKLOG ? MAX_BACKLOG : backlog;
        return 0;
    }
    if (s->state != CLOSED || s->snd_una) return -EINVAL;
    uint64_t fl = irq_save();
    if (!s->lport) { // listen without bind: any free port
        static uint16_t next;
        if (!next) next = 49152 + net_random() % 16384;
        for (int i = 0; i < 16384 && !s->lport; i++) {
            uint16_t p = next;
            next = next == 65535 ? 49152 : next + 1;
            if (!port_used(p)) s->lport = p;
        }
        if (!s->lport) {
            irq_restore(fl);
            return -EADDRINUSE;
        }
        s->next = conns;
        conns = s;
        s->linked = true;
    }
    s->backlog = backlog < 1 ? 1 : backlog > MAX_BACKLOG ? MAX_BACKLOG : backlog;
    s->state = LISTEN;
    irq_restore(fl);
    return 0;
}

static int tcp_accept(struct file *f, struct file **out, uint32_t *ip, uint16_t *port) {
    struct tcp_sock *s = f->vn->data;
    if (s->state != LISTEN) return -EINVAL;
    uint64_t fl = irq_save();
    while (!s->aq_head) {
        if (f->flags & O_NONBLOCK) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (wait_on(&s->wq)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    struct tcp_sock *c = s->aq_head;
    detach_child(c);
    irq_restore(fl);
    if (!(*out = file_open_vnode(&c->vn, O_RDWR))) {
        fl = irq_save();
        if (c->state != CLOSED) send_segment(c, c->snd_nxt, F_RST | F_ACK, 0);
        free_conn(c);
        irq_restore(fl);
        return -ENOMEM;
    }
    *ip = c->rip;
    *port = c->rport;
    return 0;
}

int tcp_list(char *out, int size) {
    int n = 0;
    char l[16], r[16];
    for (struct tcp_sock *s = conns; s && n < size; s = s->next) {
        net_fmt_ip(l, sizeof(l), s->lip);
        net_fmt_ip(r, sizeof(r), s->rip);
        n += snprintf(out + n, size - n, "tcp   %15s:%-5u %15s:%-5u %s\n", l, s->lport, r, s->rport,
                      s->state == CLOSED && !s->rport ? "BOUND" : state_names[s->state]);
    }
    return n < size ? n : size;
}

static int tcp_shutdown(struct file *f, int how) {
    struct tcp_sock *s = f->vn->data;
    if (s->state != ESTABLISHED && s->state != CLOSE_WAIT) return s->state == CLOSED ? -ENOTCONN : 0;
    if (how == 0) return 0; // SHUT_RD: nothing to do
    uint64_t fl = irq_save();
    s->fin_queued = true;
    output(s);
    irq_restore(fl);
    return 0;
}

static void tcp_name(struct file *f, bool peer, uint32_t *ip, uint16_t *port) {
    struct tcp_sock *s = f->vn->data;
    *ip = peer ? s->rip : s->lip;
    *port = peer ? s->rport : s->lport;
}

static int tcp_error(struct file *f) {
    struct tcp_sock *s = f->vn->data;
    int err = s->state == CLOSED ? s->err : 0;
    s->err = 0;
    return err;
}

static const struct inet_ops tcp_inet_ops = {tcp_connect, tcp_bind, tcp_shutdown, tcp_name, tcp_error, tcp_listen,
                                             tcp_accept};
const struct inet_ops *tcp_ops(void) { return &tcp_inet_ops; }

// A connection with its buffers and vnode, but no file yet.
static struct tcp_sock *new_sock(void) {
    struct tcp_sock *s = kzalloc(sizeof(*s));
    if (!s) return 0;
    s->sbuf = kmalloc(BUF_SIZE);
    s->rbuf = kmalloc(BUF_SIZE);
    if (!s->sbuf || !s->rbuf) {
        kfree(s->sbuf);
        kfree(s->rbuf);
        kfree(s);
        return 0;
    }
    s->vn = (struct vnode){.type = VSOCK, .mode = 0777, .ino = vfs_next_ino(), .mtime = time_now(),
                           .ops = &tcp_vnode_ops, .data = s};
    return s;
}

int tcp_socket(struct file **out) {
    struct tcp_sock *s = new_sock();
    if (!s) return -ENOMEM;
    if (!(*out = file_open_vnode(&s->vn, O_RDWR))) {
        kfree(s->sbuf);
        kfree(s->rbuf);
        kfree(s);
        return -ENOMEM;
    }
    return 0;
}
