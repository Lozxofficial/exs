// PS/2 controller: keyboard on IRQ 1 (scancode set 1, translated by the
// controller from set 2) and mouse on IRQ 12.
//
// Set-1 make codes are the Linux key codes for the main block; the 0xE0
// prefixed keys (arrows, editing block, right-hand modifiers) are mapped.
#include "kernel.h"
#include "arch.h"
#include "dev/keyboard.h"
#include "dev/devices.h"
#include "dev/input.h"

#define PS2_DATA 0x60
#define PS2_STATUS 0x64
#define PS2_CMD 0x64

static bool extended;

static int extended_code(uint8_t sc) {
    switch (sc) {
    case 0x1C: return KEY_KPENTER;
    case 0x1D: return KEY_RIGHTCTRL;
    case 0x35: return KEY_KPSLASH;
    case 0x38: return KEY_RIGHTALT;
    case 0x47: return KEY_HOME;
    case 0x48: return KEY_UP;
    case 0x49: return KEY_PAGEUP;
    case 0x4B: return KEY_LEFT;
    case 0x4D: return KEY_RIGHT;
    case 0x4F: return KEY_END;
    case 0x50: return KEY_DOWN;
    case 0x51: return KEY_PAGEDOWN;
    case 0x52: return KEY_INSERT;
    case 0x53: return KEY_DELETE;
    case 0x5B: return KEY_LEFTMETA;
    case 0x5C: return KEY_RIGHTMETA;
    }
    return 0; // includes the fake shifts (0x2A, 0x36) around some keys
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
    int code = extended ? extended_code(sc) : sc;
    extended = false;
    if (code) input_key(code, !release);
}

static void ps2_wait_write(void) {
    for (int i = 0; i < 100000 && (inb(PS2_STATUS) & 2); i++) {
    }
}

static bool ps2_wait_read(void) {
    for (int i = 0; i < 100000; i++)
        if (inb(PS2_STATUS) & 1) return true;
    return false;
}

static uint8_t read_config(void) {
    ps2_wait_write();
    outb(PS2_CMD, 0x20);
    ps2_wait_read();
    return inb(PS2_DATA);
}

static void write_config(uint8_t cfg) {
    ps2_wait_write();
    outb(PS2_CMD, 0x60);
    ps2_wait_write();
    outb(PS2_DATA, cfg);
}

static bool has_controller;

void keyboard_init(void) {
    // Machines without a PS/2 controller read back all ones from its ports.
    if (inb(PS2_STATUS) == 0xFF) {
        kprintf("ps2: no controller\n");
        return;
    }
    has_controller = true;
    ps2_wait_write();
    outb(PS2_CMD, 0xAD); // disable port 1 while configuring
    ps2_wait_write();
    outb(PS2_CMD, 0xA7); // and port 2
    for (int i = 0; i < 64 && (inb(PS2_STATUS) & 1); i++) inb(PS2_DATA); // flush

    uint8_t cfg = read_config();
    cfg |= 0x01;  // port 1 interrupt
    cfg |= 0x40;  // translate to scancode set 1
    cfg &= ~0x10; // port 1 clock enabled
    cfg &= ~0x02; // port 2 interrupt off until the mouse is set up
    write_config(cfg);

    ps2_wait_write();
    outb(PS2_CMD, 0xAE); // enable port 1
    irq_register(1, kbd_irq);
}

// --- mouse --------------------------------------------------------------------

static uint8_t packet[4];
static int packet_len = 3, packet_pos;

static void mouse_irq(struct int_frame *f) {
    (void)f;
    if (!(inb(PS2_STATUS) & 0x20)) { // not from the mouse after all
        if (inb(PS2_STATUS) & 1) inb(PS2_DATA);
        return;
    }
    uint8_t b = inb(PS2_DATA);
    if (packet_pos == 0 && !(b & 0x08)) return; // resynchronise: byte 0 always has bit 3 set
    packet[packet_pos++] = b;
    if (packet_pos < packet_len) return;
    packet_pos = 0;
    if (packet[0] & 0xC0) return; // overflow
    int dx = packet[1] - ((packet[0] << 4) & 0x100);
    int dy = packet[2] - ((packet[0] << 3) & 0x100);
    int wheel = packet_len == 4 ? (int8_t)(packet[3] << 4) >> 4 : 0;
    // PS/2 has y growing upwards and wheel positive towards the user.
    input_pointer_rel(dx, -dy, -wheel, packet[0] & 7);
}

static int mouse_cmd(uint8_t cmd) {
    ps2_wait_write();
    outb(PS2_CMD, 0xD4); // next byte goes to port 2
    ps2_wait_write();
    outb(PS2_DATA, cmd);
    if (!ps2_wait_read()) return -1;
    return inb(PS2_DATA); // 0xFA acknowledges
}

static void mouse_set_rate(int rate) {
    mouse_cmd(0xF3);
    mouse_cmd(rate);
}

void ps2_mouse_init(void) {
    if (!has_controller) return;
    ps2_wait_write();
    outb(PS2_CMD, 0xA8); // enable port 2
    if (mouse_cmd(0xF6) != 0xFA) { // defaults
        kprintf("ps2: no mouse\n");
        return;
    }
    // IntelliMouse handshake: this rate sequence turns on the wheel byte.
    mouse_set_rate(200);
    mouse_set_rate(100);
    mouse_set_rate(80);
    mouse_cmd(0xF2); // get id
    int id = ps2_wait_read() ? inb(PS2_DATA) : 0;
    if (id == 3 || id == 4) packet_len = 4;
    mouse_set_rate(100);
    mouse_cmd(0xF4); // start streaming
    for (int i = 0; i < 16 && (inb(PS2_STATUS) & 1); i++) inb(PS2_DATA);

    uint8_t cfg = read_config();
    cfg |= 0x02;  // port 2 interrupt
    cfg &= ~0x20; // port 2 clock enabled
    write_config(cfg);
    irq_register(12, mouse_irq);
    kprintf("ps2: mouse%s\n", packet_len == 4 ? " with wheel" : "");
}
