// Input event queue (/dev/events) and the keyboard-to-terminal translation.
#include "kernel.h"
#include "arch.h"
#include "dev/devices.h"
#include "dev/input.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "proc/sched.h"

// US layout by key code (the codes 1..58 are PC scancode set 1).
static const char keymap[128] = {
    0,   27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,   'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0,  '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0,   '*', 0,   ' ', 0,   [KEY_KPMINUS] = '-', [KEY_KPPLUS] = '+',
    [KEY_KPENTER] = '\n', [KEY_KPSLASH] = '/',
};
static const char keymap_shift[128] = {
    0,   27,  '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0,   'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0,   '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0,   '*', 0,   ' ', 0,   [KEY_KPMINUS] = '-', [KEY_KPPLUS] = '+',
    [KEY_KPENTER] = '\n', [KEY_KPSLASH] = '/',
};

#define QUEUE 1024

static struct exs_input_event queue[QUEUE];
static uint32_t q_head, q_tail;
static struct wait_queue readers;
static struct file *owner;
static uint8_t down[256 / 8];
static int lshift, rshift, lctrl, rctrl, lalt, ralt, lmeta, rmeta, caps;
static int last_buttons;

static uint16_t mods(void) {
    return ((lshift || rshift) ? MOD_SHIFT : 0) | ((lctrl || rctrl) ? MOD_CTRL : 0) |
           ((lalt || ralt) ? MOD_ALT : 0) | ((lmeta || rmeta) ? MOD_META : 0) | (caps ? MOD_CAPS : 0);
}

static void push(uint16_t type, uint16_t code, int32_t value, uint16_t ch) {
    uint32_t next = (q_head + 1) % QUEUE;
    if (next == q_tail) return; // full: drop
    uint32_t ms = (uint32_t)(timer_ticks() * 1000 / timer_hz());
    queue[q_head] = (struct exs_input_event){ms, type, code, value, ch, mods()};
    q_head = next;
}

static uint16_t key_char(int code) {
    if (code < 0 || code >= 128) return 0;
    bool shift = lshift || rshift;
    char c = shift ? keymap_shift[code] : keymap[code];
    if (caps && c >= 'a' && c <= 'z') c -= 32;
    else if (caps && c >= 'A' && c <= 'Z') c += 32;
    if ((lctrl || rctrl) && ((c | 32) >= 'a' && (c | 32) <= 'z')) c = (c | 32) - 'a' + 1; // ^A..^Z
    else if ((lctrl || rctrl) && c >= '[' && c <= '_') c &= 0x1F;     // ^[ ^\ ^] ^^ ^_
    else if ((lctrl || rctrl) && c == '/') c = 0x1F;                    // Ctrl+/ is ^_, as in xterm
    else if ((lctrl || rctrl) && c == '6') c = 0x1E;                    // Ctrl+6 is ^^
    return (uint8_t)c;
}

static void to_terminal(int code, uint16_t ch) {
    switch (code) {
    case KEY_UP: tty_input_key(KEY_UP_T); return;
    case KEY_DOWN: tty_input_key(KEY_DOWN_T); return;
    case KEY_LEFT: tty_input_key(KEY_LEFT_T); return;
    case KEY_RIGHT: tty_input_key(KEY_RIGHT_T); return;
    case KEY_HOME: tty_input_key(KEY_HOME_T); return;
    case KEY_END: tty_input_key(KEY_END_T); return;
    case KEY_DELETE: tty_input_key(KEY_DELETE_T); return;
    case KEY_PAGEUP: tty_input_key(KEY_PAGEUP_T); return;
    case KEY_PAGEDOWN: tty_input_key(KEY_PAGEDOWN_T); return;
    case KEY_INSERT: tty_input_key(KEY_INSERT_T); return;
    }
    if (ch && (lalt || ralt)) tty_input(0x1B); // Alt+key sends ESC first, like xterm's metaSendsEscape
    if (ch) tty_input((char)ch);
}

void input_key(int code, int value) {
    if (code <= 0 || code > 255) return;
    uint64_t fl = irq_save();
    bool was_down = down[code / 8] & (1 << (code % 8));
    if (value) down[code / 8] |= 1 << (code % 8);
    else down[code / 8] &= ~(1 << (code % 8));
    if (value && was_down) value = 2; // typematic repeat
    switch (code) {
    case KEY_LEFTSHIFT: lshift = value != 0; break;
    case KEY_RIGHTSHIFT: rshift = value != 0; break;
    case KEY_LEFTCTRL: lctrl = value != 0; break;
    case KEY_RIGHTCTRL: rctrl = value != 0; break;
    case KEY_LEFTALT: lalt = value != 0; break;
    case KEY_RIGHTALT: ralt = value != 0; break;
    case KEY_LEFTMETA: lmeta = value != 0; break;
    case KEY_RIGHTMETA: rmeta = value != 0; break;
    case KEY_CAPSLOCK:
        if (value == 1) caps = !caps;
        break;
    }
    uint16_t ch = value ? key_char(code) : 0;
    if (owner) {
        push(EV_KEY, code, value, ch);
        push(EV_SYN, 0, 0, 0);
        wake_all(&readers);
    } else if (value) {
        to_terminal(code, ch);
    }
    irq_restore(fl);
}

static void buttons_changed(int buttons) {
    static const uint16_t codes[3] = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
    for (int i = 0; i < 3; i++)
        if ((buttons ^ last_buttons) & (1 << i)) push(EV_KEY, codes[i], (buttons >> i) & 1, 0);
    last_buttons = buttons;
}

void input_pointer_rel(int dx, int dy, int wheel, int buttons) {
    uint64_t fl = irq_save();
    if (owner) {
        if (dx) push(EV_REL, REL_X, dx, 0);
        if (dy) push(EV_REL, REL_Y, dy, 0);
        if (wheel) push(EV_REL, REL_WHEEL, wheel, 0);
        buttons_changed(buttons);
        push(EV_SYN, 0, 0, 0);
        wake_all(&readers);
    }
    irq_restore(fl);
}

void input_pointer_abs(int x, int y, int wheel, int buttons) {
    uint64_t fl = irq_save();
    if (owner) {
        push(EV_ABS, ABS_X, x, 0);
        push(EV_ABS, ABS_Y, y, 0);
        if (wheel) push(EV_REL, REL_WHEEL, wheel, 0);
        buttons_changed(buttons);
        push(EV_SYN, 0, 0, 0);
        wake_all(&readers);
    }
    irq_restore(fl);
}

static int ev_open(struct vnode *vn, struct file *f) {
    uint64_t fl = irq_save();
    int err = owner ? -EBUSY : 0;
    if (!err) {
        owner = f;
        q_head = q_tail = 0;
    }
    irq_restore(fl);
    return err;
}

static void ev_release(struct vnode *vn, struct file *f) {
    uint64_t fl = irq_save();
    if (f == owner) owner = 0;
    irq_restore(fl);
}

static int64_t ev_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    if (len < sizeof(struct exs_input_event)) return -EINVAL;
    uint64_t fl = irq_save();
    while (q_head == q_tail) {
        if (thread_current()->nonblock) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (wait_on(&readers)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    uint64_t n = 0;
    struct exs_input_event *out = buf;
    while (q_tail != q_head && (n + 1) * sizeof(*out) <= len) {
        out[n++] = queue[q_tail];
        q_tail = (q_tail + 1) % QUEUE;
    }
    irq_restore(fl);
    return n * sizeof(*out);
}

static int ev_poll(struct vnode *vn) { return q_head != q_tail ? POLLIN : 0; }

static const struct vnode_ops ev_ops = {
    .open = ev_open, .release = ev_release, .read = ev_read, .poll = ev_poll};
static struct vnode ev_vn = {.type = VCHR, .mode = 0640, .ops = &ev_ops};

void input_init(struct vnode *dev) {
    ev_vn.ino = vfs_next_ino();
    ramfs_link(dev, "events", &ev_vn);
}

// --- the device list (/proc/input) ---------------------------------------------------

#define MAX_DEVICES 32

static struct {
    bool used;
    char desc[96];
    uint32_t reports;
} devices[MAX_DEVICES];

int input_device_add(const char *desc) {
    uint64_t fl = irq_save();
    for (int i = 0; i < MAX_DEVICES; i++)
        if (!devices[i].used) {
            devices[i].used = true;
            devices[i].reports = 0;
            snprintf(devices[i].desc, sizeof(devices[i].desc), "%s", desc);
            irq_restore(fl);
            return i;
        }
    irq_restore(fl);
    return -1;
}

void input_device_remove(int id) {
    if (id >= 0 && id < MAX_DEVICES) devices[id].used = false;
}

#define NOTE 0xFFFFFFFFu // a line about a device that does not work, without a count

void input_device_report(int id) {
    if (id >= 0 && id < MAX_DEVICES && devices[id].reports != NOTE) devices[id].reports++;
}

void input_device_note(const char *text) {
    int id = input_device_add(text);
    if (id >= 0) devices[id].reports = NOTE;
}

int input_device_list(char *buf, int size) {
    int len = 0;
    uint64_t fl = irq_save();
    for (int i = 0; i < MAX_DEVICES && len < size; i++)
        if (devices[i].used && devices[i].reports == NOTE)
            len += snprintf(buf + len, size - len, "%s\n", devices[i].desc);
        else if (devices[i].used)
            len += snprintf(buf + len, size - len, "%s: %u reports\n", devices[i].desc, devices[i].reports);
    irq_restore(fl);
    return len < size ? len : size;
}
