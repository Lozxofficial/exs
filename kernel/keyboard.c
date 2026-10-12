// PS/2 keyboard on IRQ 1, scancode set 1 (the controller translates from set 2).
//
// Most modern PCs only have USB keyboards; firmware hides them behind PS/2
// emulation only until ExitBootServices. A USB (xHCI) driver comes in step 2.
#include "kernel.h"
#include "arch.h"
#include "keyboard.h"

#define PS2_DATA 0x60
#define PS2_STATUS 0x64
#define PS2_CMD 0x64

// US layout, indexed by set-1 make code.
static const char keymap[128] = {
    0,    27,   '1', '2', '3',  '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q',  'w',  'e', 'r', 't',  'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,  'a',  's',
    'd',  'f',  'g', 'h', 'j',  'k', 'l', ';', '\'', '`', 0,  '\\', 'z', 'x', 'c', 'v',
    'b',  'n',  'm', ',', '.',  '/', 0,   '*', 0,   ' ', 0,
};
static const char keymap_shift[128] = {
    0,    27,   '!', '@', '#',  '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q',  'W',  'E', 'R', 'T',  'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0,  'A',  'S',
    'D',  'F',  'G', 'H', 'J',  'K', 'L', ':', '"', '~', 0,   '|', 'Z', 'X', 'C', 'V',
    'B',  'N',  'M', '<', '>',  '?', 0,   '*', 0,   ' ', 0,
};

#define SC_LSHIFT 0x2A
#define SC_RSHIFT 0x36
#define SC_CTRL 0x1D
#define SC_CAPS 0x3A

static bool shift, ctrl, caps, extended;

#define BUF_SIZE 256
static volatile char buf[BUF_SIZE];
static volatile uint32_t head, tail;

static void push(char c) {
    uint32_t next = (head + 1) % BUF_SIZE;
    if (next == tail) return; // full: drop
    buf[head] = c;
    head = next;
}

static void kbd_irq(struct int_frame *f) {
    (void)f;
    uint8_t sc = inb(PS2_DATA);
    if (sc == 0xE0) {
        extended = true;
        return;
    }
    bool release = sc & 0x80;
    sc &= 0x7F;
    if (extended) { // arrows, right ctrl, keypad enter... only ctrl matters for now
        extended = false;
        if (sc == SC_CTRL) ctrl = !release;
        return;
    }
    switch (sc) {
    case SC_LSHIFT:
    case SC_RSHIFT:
        shift = !release;
        return;
    case SC_CTRL:
        ctrl = !release;
        return;
    case SC_CAPS:
        if (!release) caps = !caps;
        return;
    }
    if (release) return;

    char c = shift ? keymap_shift[sc] : keymap[sc];
    if (!c) return;
    if (caps && c >= 'a' && c <= 'z' && !shift) c -= 32;
    else if (caps && c >= 'A' && c <= 'Z' && shift) c += 32;
    if (ctrl && ((c | 32) >= 'a' && (c | 32) <= 'z')) c = (c | 32) - 'a' + 1; // ^A..^Z
    push(c);
}

static void ps2_wait_write(void) {
    for (int i = 0; i < 100000 && (inb(PS2_STATUS) & 2); i++) {
    }
}

static void ps2_wait_read(void) {
    for (int i = 0; i < 100000 && !(inb(PS2_STATUS) & 1); i++) {
    }
}

void keyboard_init(void) {
    ps2_wait_write();
    outb(PS2_CMD, 0xAD); // disable port 1 while configuring
    while (inb(PS2_STATUS) & 1) inb(PS2_DATA); // flush

    ps2_wait_write();
    outb(PS2_CMD, 0x20); // read config byte
    ps2_wait_read();
    uint8_t cfg = inb(PS2_DATA);
    cfg |= 0x01;  // port 1 interrupt
    cfg |= 0x40;  // translate to scancode set 1
    cfg &= ~0x10; // port 1 clock enabled
    ps2_wait_write();
    outb(PS2_CMD, 0x60);
    ps2_wait_write();
    outb(PS2_DATA, cfg);

    ps2_wait_write();
    outb(PS2_CMD, 0xAE); // enable port 1
    irq_register(1, kbd_irq);
}

int keyboard_getc(void) {
    if (head == tail) return -1;
    char c = buf[tail];
    tail = (tail + 1) % BUF_SIZE;
    return (uint8_t)c;
}
