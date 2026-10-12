// The console terminal (/dev/console): keyboard and serial input with a
// canonical-mode line editor, output to the screen and serial port.
#include "kernel.h"
#include "dev/console.h"
#include "dev/devices.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "lib/uaccess.h"
#include "proc/sched.h"

#define LINE_MAX 1024
#define TCGETS 0x5401
#define TCSETS 0x5402
#define TIOCGWINSZ 0x5413
#define TIOCGPGRP 0x540F

static char line[LINE_MAX]; // being edited
static uint32_t line_len;
static char ready[LINE_MAX * 4]; // finished lines waiting for read()
static uint32_t ready_head, ready_tail;
static int eof_pending;
static struct wait_queue readers;

static void echo(const char *s, uint64_t n) { console_write(s, n); }

static void commit(void) {
    for (uint32_t i = 0; i < line_len; i++) {
        uint32_t next = (ready_head + 1) % sizeof(ready);
        if (next == ready_tail) break; // full: drop the rest
        ready[ready_head] = line[i];
        ready_head = next;
    }
    line_len = 0;
    wake_all(&readers);
}

static void input_locked(char c);

// Called from the keyboard and serial interrupt handlers and the USB thread.
void tty_input(char c) {
    uint64_t fl = irq_save();
    input_locked(c);
    irq_restore(fl);
}

static void input_locked(char c) {
    switch (c) {
    case '\r':
    case '\n':
        if (line_len < LINE_MAX) line[line_len++] = '\n';
        echo("\n", 1);
        commit();
        return;
    case '\b':
    case 0x7F:
        if (line_len) {
            line_len--;
            echo("\b \b", 3);
        }
        return;
    case 0x03: // ^C: no signals yet, so just drop the line
        line_len = 0;
        echo("^C\n", 3);
        commit();
        return;
    case 0x04: // ^D: end of file when the line is empty
        if (!line_len) eof_pending = 1;
        commit();
        return;
    case 0x15: // ^U: erase the line
        while (line_len) {
            line_len--;
            echo("\b \b", 3);
        }
        return;
    }
    if ((uint8_t)c < ' ' && c != '\t') return;
    if (line_len < LINE_MAX - 1) {
        line[line_len++] = c;
        echo(&c, 1);
    }
}

static int64_t tty_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    uint64_t fl = irq_save();
    while (ready_head == ready_tail && !eof_pending) wait_on(&readers);
    uint64_t n = 0;
    char *out = buf;
    while (n < len && ready_tail != ready_head) {
        char c = ready[ready_tail];
        ready_tail = (ready_tail + 1) % sizeof(ready);
        out[n++] = c;
        if (c == '\n') break; // one line per read, like a real terminal
    }
    if (n == 0) eof_pending = 0;
    irq_restore(fl);
    return n;
}

static int64_t tty_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    console_write(buf, len);
    return len;
}

static int tty_ioctl(struct vnode *vn, uint64_t req, uint64_t arg) {
    switch (req) {
    case TIOCGWINSZ: {
        uint16_t ws[4] = {(uint16_t)fbcon_rows(), (uint16_t)fbcon_cols(), 0, 0};
        return copy_to_user((void *)arg, ws, sizeof(ws));
    }
    case TCGETS: { // report a plain canonical terminal; enough for isatty()
        uint8_t termios[60] = {0};
        return copy_to_user((void *)arg, termios, sizeof(termios));
    }
    case TCSETS:
    case TCSETS + 1:
    case TCSETS + 2:
        return 0;
    case TIOCGPGRP: {
        int pg = 1;
        return copy_to_user((void *)arg, &pg, sizeof(pg));
    }
    }
    return -ENOTTY;
}

static const struct vnode_ops tty_ops = {.read = tty_read, .write = tty_write, .ioctl = tty_ioctl};

static int64_t null_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) { return 0; }
static int64_t null_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) { return len; }
static int64_t zero_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    memset(buf, 0, len);
    return len;
}

static const struct vnode_ops null_ops = {.read = null_read, .write = null_write};
static const struct vnode_ops zero_ops = {.read = zero_read, .write = null_write};

static struct vnode console_vn = {.type = VCHR, .mode = 0620, .ops = &tty_ops};
static struct vnode null_vn = {.type = VCHR, .mode = 0666, .ops = &null_ops};
static struct vnode zero_vn = {.type = VCHR, .mode = 0666, .ops = &zero_ops};

void devices_init(void) {
    struct vnode *dev;
    if (vfs_lookup("/dev", 0, &dev)) {
        vfs_mkdir("/dev", 0);
        vfs_lookup("/dev", 0, &dev);
    }
    console_vn.ino = vfs_next_ino();
    null_vn.ino = vfs_next_ino();
    zero_vn.ino = vfs_next_ino();
    ramfs_link(dev, "console", &console_vn);
    ramfs_link(dev, "tty", &console_vn);
    ramfs_link(dev, "null", &null_vn);
    ramfs_link(dev, "zero", &zero_vn);
}
