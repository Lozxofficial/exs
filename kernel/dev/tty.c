// Terminals: the console (/dev/console) and pseudo-terminals (/dev/ptmx).
//
// Each terminal has a canonical-mode line editor or raw key delivery. The
// console's input comes from the keyboards and serial port and its output
// goes to the screen and serial port. A pseudo-terminal's input is what the
// master side (a terminal emulator) writes, and its output is what the
// master reads.
#include "kernel.h"
#include "dev/console.h"
#include "dev/devices.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "lib/uaccess.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define LINE_MAX 1024
#define READY_SIZE (LINE_MAX * 4)
#define PTY_OUT_SIZE 16384
#define TCGETS 0x5401
#define TCSETS 0x5402
#define TIOCGPGRP 0x540F
#define TIOCSPGRP 0x5410
#define TIOCSCTTY 0x540E
#define TIOCNOTTY 0x5422
#define TIOCGSID 0x5429
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
#define TIOCGPTN 0x80045430
#define TIOCSPTLCK 0x40045431
#define TIOCGPTPEER 0x5441

// termios (Linux layout). Only ICANON and ECHO in c_lflag change behaviour:
// canonical mode edits a line here and hands it over on Enter; raw mode
// (used by the shell's line editor) delivers every key as it is typed.
struct termios {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    uint8_t c_line;
    uint8_t c_cc[19];
};
#define ISIG 0000001
#define ICANON 0000002
#define ECHO 0000010
#define ICRNL 0000400
#define OPOST 0000001
#define ONLCR 0000004

struct tty {
    struct termios tio;
    char line[LINE_MAX]; // being edited
    uint32_t line_len;
    char ready[READY_SIZE]; // finished lines (or raw keys) waiting for read()
    uint32_t ready_head, ready_tail;
    int eof_pending;
    int esc_state; // swallowing an escape sequence in canonical mode
    struct wait_queue readers;
    uint16_t rows, cols;
    void (*output)(struct tty *t, const char *s, uint64_t n);
    bool echoing; // output is echo of input: must not sleep
    int fg_pgid;  // the foreground process group (tcsetpgrp), which ^C and ^\ signal; 0: none

    // pseudo-terminals only
    int index;
    char *out; // slave output waiting for the master
    uint32_t out_head, out_tail;
    struct wait_queue out_readers, out_writers;
    bool master_open;
    int slave_files;
    struct vnode master_vn, slave_vn;
};

static const struct termios default_tio = {
    .c_iflag = ICRNL, .c_oflag = OPOST | ONLCR, .c_cflag = 0000277, .c_lflag = ISIG | ICANON | ECHO};

static void console_output(struct tty *t, const char *s, uint64_t n) { console_write(s, n); }

static struct tty console = {.tio = default_tio, .output = console_output};

static void echo(struct tty *t, const char *s, uint64_t n) {
    if (!(t->tio.c_lflag & ECHO)) return;
    t->echoing = true;
    t->output(t, s, n);
    t->echoing = false;
}

static void push_ready(struct tty *t, char c) {
    uint32_t next = (t->ready_head + 1) % READY_SIZE;
    if (next == t->ready_tail) return; // full: drop
    t->ready[t->ready_head] = c;
    t->ready_head = next;
}

static void commit(struct tty *t) {
    for (uint32_t i = 0; i < t->line_len; i++) push_ready(t, t->line[i]);
    t->line_len = 0;
    wake_all(&t->readers);
}

// One input character; interrupts are off.
static void input_locked(struct tty *t, char c) {
    if (c == '\r' && (t->tio.c_iflag & ICRNL)) c = '\n';
    if ((t->tio.c_lflag & ISIG) && t->fg_pgid && (c == 0x03 || c == 0x1C)) { // ^C, ^\ //
        signal_group(t->fg_pgid, c == 0x03 ? SIGINT : SIGQUIT);
        t->line_len = 0;
        echo(t, c == 0x03 ? "^C\n" : "^\\\n", 3);
        return;
    }
    if (!(t->tio.c_lflag & ICANON)) {
        push_ready(t, c);
        wake_all(&t->readers);
        return;
    }
    // canonical mode: drop escape sequences (arrow keys from a serial terminal)
    if (t->esc_state == 1) {
        t->esc_state = c == '[' ? 2 : 0;
        return;
    }
    if (t->esc_state == 2) {
        if (c >= 0x40 && c <= 0x7E) t->esc_state = 0;
        return;
    }
    switch (c) {
    case 0x1B:
        t->esc_state = 1;
        return;
    case '\n':
        if (t->line_len < LINE_MAX) t->line[t->line_len++] = '\n';
        echo(t, "\n", 1);
        commit(t);
        return;
    case '\b':
    case 0x7F:
        if (t->line_len) {
            t->line_len--;
            echo(t, "\b \b", 3);
        }
        return;
    case 0x03: // ^C with no foreground process group to signal: just drop the line
        t->line_len = 0;
        echo(t, "^C\n", 3);
        commit(t);
        return;
    case 0x04: // ^D: end of file when the line is empty
        if (!t->line_len) t->eof_pending = 1;
        commit(t);
        return;
    case 0x15: // ^U: erase the line
        while (t->line_len) {
            t->line_len--;
            echo(t, "\b \b", 3);
        }
        return;
    }
    if ((uint8_t)c < ' ' && c != '\t') return;
    if (t->line_len < LINE_MAX - 1) {
        t->line[t->line_len++] = c;
        echo(t, &c, 1);
    }
}

// Called from the keyboard and serial interrupt handlers and the USB thread.
void tty_input(char c) {
    uint64_t fl = irq_save();
    input_locked(&console, c);
    irq_restore(fl);
}

static const char *const key_seq[] = {
    [KEY_UP_T] = "\033[A",   [KEY_DOWN_T] = "\033[B", [KEY_RIGHT_T] = "\033[C",     [KEY_LEFT_T] = "\033[D",
    [KEY_HOME_T] = "\033[H", [KEY_END_T] = "\033[F",  [KEY_DELETE_T] = "\033[3~",
    [KEY_PAGEUP_T] = "\033[5~", [KEY_PAGEDOWN_T] = "\033[6~", [KEY_INSERT_T] = "\033[2~",
};

// Keys without an ASCII code arrive as the VT100 sequences terminals send.
void tty_input_key(enum tty_key key) {
    uint64_t fl = irq_save();
    if (!(console.tio.c_lflag & ICANON))
        for (const char *p = key_seq[key]; *p; p++) input_locked(&console, *p);
    irq_restore(fl);
}

static bool slave_hung_up(struct tty *t) { return t->out && !t->master_open; }

static int64_t tty_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct tty *t = vn->data;
    uint64_t fl = irq_save();
    while (t->ready_head == t->ready_tail && !t->eof_pending && !slave_hung_up(t)) {
        if (thread_current()->nonblock) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (wait_on(&t->readers)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    bool canon = t->tio.c_lflag & ICANON;
    uint64_t n = 0;
    char *out = buf;
    while (n < len && t->ready_tail != t->ready_head) {
        char c = t->ready[t->ready_tail];
        t->ready_tail = (t->ready_tail + 1) % READY_SIZE;
        out[n++] = c;
        if (canon && c == '\n') break; // one line per read, like a real terminal
    }
    if (n == 0) t->eof_pending = 0;
    irq_restore(fl);
    return n;
}

static int64_t tty_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct tty *t = vn->data;
    if (slave_hung_up(t)) return -EIO;
    t->output(t, buf, len);
    return len;
}

static int tty_poll(struct vnode *vn) {
    struct tty *t = vn->data;
    int r = POLLOUT;
    if (t->ready_head != t->ready_tail || t->eof_pending) r |= POLLIN;
    if (slave_hung_up(t)) r |= POLLHUP;
    return r;
}

static int tty_ioctl_common(struct tty *t, uint64_t req, uint64_t arg) {
    switch (req) {
    case TIOCGWINSZ: {
        uint16_t ws[4] = {t->rows, t->cols, 0, 0};
        if (t == &console) ws[0] = fbcon_rows(), ws[1] = fbcon_cols();
        return copy_to_user((void *)arg, ws, sizeof(ws));
    }
    case TIOCSWINSZ: {
        uint16_t ws[4];
        int err = copy_from_user(ws, (const void *)arg, sizeof(ws));
        if (!err) t->rows = ws[0], t->cols = ws[1];
        return err;
    }
    case TCGETS:
        return copy_to_user((void *)arg, &t->tio, sizeof(t->tio));
    case TCSETS:
    case TCSETS + 1:
    case TCSETS + 2: { // TCSETS, TCSETSW, TCSETSF
        struct termios nt;
        int err = copy_from_user(&nt, (const void *)arg, sizeof(nt));
        if (err) return err;
        uint64_t fl = irq_save();
        if ((t->tio.c_lflag & ICANON) && !(nt.c_lflag & ICANON)) commit(t); // hand over a half-typed line
        if (req == TCSETS + 2) t->ready_head = t->ready_tail = 0;           // TCSETSF flushes input
        t->tio = nt;
        irq_restore(fl);
        return 0;
    }
    case TIOCGPGRP: {
        int pg = t->fg_pgid ? t->fg_pgid : thread_current()->proc->pgid;
        return copy_to_user((void *)arg, &pg, sizeof(pg));
    }
    case TIOCSPGRP: {
        int pg;
        if (copy_from_user(&pg, (void *)arg, sizeof(pg))) return -EFAULT;
        if (pg <= 0) return -EINVAL;
        t->fg_pgid = pg;
        return 0;
    }
    case TIOCGSID: {
        int sid = thread_current()->proc->sid;
        return copy_to_user((void *)arg, &sid, sizeof(sid));
    }
    case TIOCSCTTY:
    case TIOCNOTTY: return 0; // every process shares the terminal it was given
    }
    return -ENOTTY;
}

static int tty_ioctl(struct vnode *vn, uint64_t req, uint64_t arg) { return tty_ioctl_common(vn->data, req, arg); }

static const struct vnode_ops tty_ops = {.read = tty_read, .write = tty_write, .ioctl = tty_ioctl, .poll = tty_poll};

// --- pseudo-terminals ---------------------------------------------------------------

static const struct vnode_ops pty_master_ops, pty_slave_ops;
static int next_pty;

static uint32_t out_used(struct tty *t) { return t->out_head - t->out_tail; }

// Slave output (and echo) goes to the master's read buffer, with ONLCR.
static void pty_output(struct tty *t, const char *s, uint64_t n) {
    uint64_t fl = irq_save();
    for (uint64_t i = 0; i < n && t->master_open; i++) {
        bool crlf = s[i] == '\n' && (t->tio.c_oflag & (OPOST | ONLCR)) == (OPOST | ONLCR);
        if (t->echoing && out_used(t) + 2 > PTY_OUT_SIZE) break; // drop echo rather than sleep
        while (out_used(t) + (crlf ? 2 : 1) > PTY_OUT_SIZE && t->master_open) {
            wake_all(&t->out_readers);
            if (wait_on(&t->out_writers)) break; // the terminal emulator is behind
        }
        if (out_used(t) + (crlf ? 2 : 1) > PTY_OUT_SIZE) break; // a signal came: drop the rest
        if (!t->master_open) break;
        if (crlf) t->out[t->out_head++ % PTY_OUT_SIZE] = '\r';
        t->out[t->out_head++ % PTY_OUT_SIZE] = s[i];
    }
    wake_all(&t->out_readers);
    irq_restore(fl);
}

static void pty_maybe_free(struct tty *t) {
    if (t->master_open || t->slave_files) return;
    kfree(t->out);
    kfree(t);
}

static int ptmx_open(struct vnode *vn, struct file *f) {
    struct tty *t = kzalloc(sizeof(*t));
    if (!t || !(t->out = kmalloc(PTY_OUT_SIZE))) {
        kfree(t);
        return -ENOMEM;
    }
    t->tio = default_tio;
    t->rows = 24;
    t->cols = 80;
    t->output = pty_output;
    t->index = __atomic_fetch_add(&next_pty, 1, __ATOMIC_RELAXED);
    t->master_open = true;
    for (struct vnode *v = &t->master_vn; v; v = v == &t->master_vn ? &t->slave_vn : 0) {
        v->type = VCHR;
        v->mode = 0620;
        v->ino = vfs_next_ino();
        v->mtime = time_now();
        v->data = t;
    }
    t->master_vn.ops = &pty_master_ops;
    t->slave_vn.ops = &pty_slave_ops;
    f->vn = &t->master_vn;
    return 0;
}

static int64_t master_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct tty *t = vn->data;
    uint64_t fl = irq_save();
    while (!out_used(t) && t->slave_files) {
        if (thread_current()->nonblock) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (wait_on(&t->out_readers)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    uint64_t n = 0;
    char *o = buf;
    while (n < len && out_used(t)) o[n++] = t->out[t->out_tail++ % PTY_OUT_SIZE];
    if (n) wake_all(&t->out_writers);
    irq_restore(fl);
    return n; // 0: every slave descriptor is closed
}

static int64_t master_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct tty *t = vn->data;
    const char *s = buf;
    uint64_t fl = irq_save();
    for (uint64_t i = 0; i < len; i++) input_locked(t, s[i]);
    irq_restore(fl);
    return len;
}

static int master_poll(struct vnode *vn) {
    struct tty *t = vn->data;
    return POLLOUT | (out_used(t) ? POLLIN : 0) | (t->slave_files ? 0 : POLLHUP);
}

static void master_release(struct vnode *vn, struct file *f) {
    struct tty *t = vn->data;
    uint64_t fl = irq_save();
    t->master_open = false;
    wake_all(&t->readers);
    wake_all(&t->out_writers);
    irq_restore(fl);
    pty_maybe_free(t);
}

static int master_ioctl(struct vnode *vn, uint64_t req, uint64_t arg) {
    struct tty *t = vn->data;
    switch (req) {
    case TIOCGPTN: {
        uint32_t n = t->index;
        return copy_to_user((void *)arg, &n, sizeof(n));
    }
    case TIOCSPTLCK: return 0;
    case TIOCGPTPEER: { // a descriptor for the slave side, opened with flags `arg`
        struct file *sf = file_open_vnode(&t->slave_vn, (int)arg & (O_ACCMODE | O_NONBLOCK));
        if (!sf) return -ENOMEM;
        uint64_t fl = irq_save();
        t->slave_files++;
        irq_restore(fl);
        int fd = fd_install(sf);
        if (fd < 0) file_put(sf);
        return fd;
    }
    }
    return tty_ioctl_common(t, req, arg);
}

static void slave_release(struct vnode *vn, struct file *f) {
    struct tty *t = vn->data;
    uint64_t fl = irq_save();
    t->slave_files--;
    wake_all(&t->out_readers);
    irq_restore(fl);
    pty_maybe_free(t);
}

static const struct vnode_ops pty_master_ops = {.read = master_read, .write = master_write, .poll = master_poll,
                                                .ioctl = master_ioctl, .release = master_release};
static const struct vnode_ops pty_slave_ops = {.read = tty_read, .write = tty_write, .poll = tty_poll,
                                               .ioctl = tty_ioctl, .release = slave_release};
static const struct vnode_ops ptmx_ops = {.open = ptmx_open};

// --- simple devices -------------------------------------------------------------------

static int64_t null_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) { return 0; }
static int64_t null_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) { return len; }
static int64_t zero_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    memset(buf, 0, len);
    return len;
}

// /dev/cmdline: the kernel command line and a newline
static int64_t cmdline_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    char text[BOOT_CMDLINE_MAX + 1];
    uint64_t n = snprintf(text, sizeof(text), "%s\n", boot_cmdline());
    if (off >= n) return 0;
    if (len > n - off) len = n - off;
    memcpy(buf, text + off, len);
    return len;
}

static const struct vnode_ops cmdline_ops = {.read = cmdline_read};
static const struct vnode_ops null_ops = {.read = null_read, .write = null_write};
static const struct vnode_ops zero_ops = {.read = zero_read, .write = null_write};

static struct vnode console_vn = {.type = VCHR, .mode = 0620, .ops = &tty_ops, .data = &console};
static struct vnode null_vn = {.type = VCHR, .mode = 0666, .ops = &null_ops};
static struct vnode zero_vn = {.type = VCHR, .mode = 0666, .ops = &zero_ops};
static struct vnode ptmx_vn = {.type = VCHR, .mode = 0666, .ops = &ptmx_ops};
// a regular file as far as readers are concerned, so its offset advances
static struct vnode cmdline_vn = {.type = VREG, .mode = 0444, .ops = &cmdline_ops};

void devices_init(void) {
    struct vnode *dev;
    if (vfs_lookup("/dev", 0, &dev)) {
        vfs_mkdir("/dev", 0);
        vfs_lookup("/dev", 0, &dev);
    }
    struct vnode *nodes[] = {&console_vn, &null_vn, &zero_vn, &ptmx_vn, &cmdline_vn};
    for (int i = 0; i < 5; i++) nodes[i]->ino = vfs_next_ino();
    ramfs_link(dev, "console", &console_vn);
    ramfs_link(dev, "tty", &console_vn);
    ramfs_link(dev, "null", &null_vn);
    ramfs_link(dev, "zero", &zero_vn);
    ramfs_link(dev, "ptmx", &ptmx_vn);
    ramfs_link(dev, "cmdline", &cmdline_vn);
    fbdev_init(dev);
    input_init(dev);
    cov_init(dev);
    struct vnode *shm = shmfs_create_root();
    if (!IS_ERR(shm) && !vfs_mkdir("/dev/shm", 0)) {
        struct vnode *dir;
        if (!vfs_lookup("/dev/shm", 0, &dir)) vfs_mount(dir, shm, "shm", "tmpfs");
    }
}
