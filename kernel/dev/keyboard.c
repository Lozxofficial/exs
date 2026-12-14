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
#include "arch/acpi.h"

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

static int kbd_input_id = -1;

static void kbd_irq(struct int_frame *f) {
    (void)f;
    uint8_t sc = inb(PS2_DATA);
    // listed once it has been typed on: the controller can be there without a keyboard
    if (kbd_input_id < 0) kbd_input_id = input_device_add("ps2 keyboard");
    input_device_report(kbd_input_id);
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

// --- mouse and touchpad ------------------------------------------------------------------
//
// Laptop touchpads on the PS/2 port (Synaptics, ALPS, Elantech) start in a
// basic mode where they act as a PS/2 mouse: moving a finger moves the
// pointer, the buttons are mouse buttons, and the touchpad's own firmware
// turns taps into left clicks. exs uses them in that mode. They are told apart
// only to say in the log (and /proc/input) what was found.

static uint8_t packet[4];
static int packet_len = 3, packet_pos;
static int mouse_input_id = -1;

static void mouse_irq(struct int_frame *f) {
    (void)f;
    uint8_t st = inb(PS2_STATUS);
    if (!(st & 1)) return;
    if (!(st & 0x20)) { // keyboard data after all: leave it for the keyboard's interrupt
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
    input_device_report(mouse_input_id);
    // PS/2 has y growing upwards and wheel positive towards the user.
    input_pointer_rel(dx, -dy, -wheel, packet[0] & 7);
}

// Reads a byte from the mouse (keyboard bytes in between are dropped),
// -1 after `ms` milliseconds without one.
static int aux_read(int ms) {
    for (int i = 0; i < ms * 20; i++) {
        uint8_t st = inb(PS2_STATUS);
        if (st & 1) {
            uint8_t b = inb(PS2_DATA);
            if (st & 0x20) return b;
            continue;
        }
        pit_wait_us(50);
    }
    return -1;
}

static void aux_write(uint8_t b) {
    ps2_wait_write();
    outb(PS2_CMD, 0xD4); // next byte goes to port 2
    ps2_wait_write();
    outb(PS2_DATA, b);
}

// Sends a command byte; returns the reply (0xFA acknowledges), -1 for none.
static int mouse_cmd(uint8_t cmd) {
    for (int tries = 0; tries < 3; tries++) {
        aux_write(cmd);
        int r = aux_read(100);
        if (r != 0xFE) return r; // 0xFE: send it again
    }
    return -1;
}

static bool mouse_cmd_arg(uint8_t cmd, uint8_t arg) { return mouse_cmd(cmd) == 0xFA && mouse_cmd(arg) == 0xFA; }

static void mouse_set_rate(int rate) { mouse_cmd_arg(0xF3, (uint8_t)rate); }

// Status request (0xE9): the three bytes that identification sequences answer with.
static bool mouse_status(uint8_t r[3]) {
    if (mouse_cmd(0xE9) != 0xFA) return false;
    for (int i = 0; i < 3; i++) {
        int b = aux_read(100);
        if (b < 0) return false;
        r[i] = (uint8_t)b;
    }
    return true;
}

// Reset; true if the device came back with its self-test passed. Touchpads
// can take most of a second.
static bool mouse_reset(void) {
    if (mouse_cmd(0xFF) != 0xFA) return false;
    int r = aux_read(1500);
    aux_read(50); // the device id after 0xAA
    return r == 0xAA;
}

static const char *identify_touchpad(void) {
    uint8_t r[3];
    // Synaptics: "identify" sent as a special command (a scaling setting, then
    // four resolution settings carrying its argument, 0) answers with 0x47 in the middle byte.
    bool ok = mouse_cmd(0xE6) == 0xFA;
    for (int i = 0; i < 4 && ok; i++) ok = mouse_cmd_arg(0xE8, 0);
    if (ok && mouse_status(r) && r[1] == 0x47) return "Synaptics touchpad";
    // Elantech and ALPS: three scaling 1:1 settings, then a status request.
    for (int i = 0; i < 3; i++) mouse_cmd(0xE6);
    if (!mouse_status(r)) return 0;
    if (r[0] == 0x3C && r[1] == 0x03 && (r[2] == 0xC8 || r[2] == 0x00)) return "Elantech touchpad";
    if (r[0] == 0 && r[1] == 0 && (r[2] == 0x0A || r[2] == 0x64)) {
        uint8_t e7[3];
        for (int i = 0; i < 3; i++) mouse_cmd(0xE7);
        if (mouse_status(e7) && (e7[0] == 0x33 || e7[0] == 0x52 || e7[0] == 0x53 || e7[0] == 0x60 || e7[0] == 0x63 ||
                                  e7[0] == 0x73))
            return "ALPS touchpad";
    }
    return 0;
}

void ps2_mouse_init(void) {
    if (!has_controller) return;
    ps2_wait_write();
    outb(PS2_CMD, 0xA8); // enable port 2
    for (int i = 0; i < 64 && (inb(PS2_STATUS) & 1); i++) inb(PS2_DATA);
    if (!mouse_reset() && mouse_cmd(0xF6) != 0xFA) { // no reset? some still take "defaults"
        kprintf("ps2: no mouse\n");
        return;
    }
    const char *touchpad = identify_touchpad();
    if (touchpad) mouse_reset(); // back to the basic mode after the queries
    mouse_cmd(0xF6);                  // defaults
    mouse_cmd_arg(0xE8, 3);           // 8 counts/mm: touchpads feel slow at the default 4
    mouse_cmd(0xE6);                  // scaling 1:1
    // IntelliMouse handshake: this rate sequence turns on the wheel byte.
    mouse_set_rate(200);
    mouse_set_rate(100);
    mouse_set_rate(80);
    int id = mouse_cmd(0xF2) == 0xFA ? aux_read(100) : 0; // get id
    if (id == 3 || id == 4) packet_len = 4;
    mouse_set_rate(100);
    mouse_cmd(0xF4); // start streaming
    for (int i = 0; i < 16 && (inb(PS2_STATUS) & 1); i++) inb(PS2_DATA);

    uint8_t cfg = read_config();
    cfg |= 0x02;  // port 2 interrupt
    cfg &= ~0x20; // port 2 clock enabled
    write_config(cfg);
    irq_register(12, mouse_irq);
    const char *what = touchpad ? touchpad : "mouse";
    char desc[64];
    snprintf(desc, sizeof(desc), "ps2 %s%s", what, packet_len == 4 ? " with wheel" : "");
    mouse_input_id = input_device_add(desc);
    kprintf("ps2: %s%s\n", what, packet_len == 4 ? " with wheel" : "");
}

// Most laptops from about 2016 on have their touchpad on I2C (ACPI id
// PNP0C50, "HID over I2C"), often with no PS/2 fallback. exs has no I2C
// driver yet; this at least tells the user why the touchpad does nothing.
void i2c_hid_notice(void) {
    static const uint8_t eisa_id[] = {0x0C, 0x41, 0xD0, 0x0C, 0x50}; // DWord EisaId("PNP0C50")
    if (!acpi_aml_contains("PNP0C50", 7) && !acpi_aml_contains(eisa_id, sizeof(eisa_id))) return;
    kprintf("acpi: I2C HID touchpad or touchscreen present (PNP0C50); exs has no I2C HID driver yet\n");
    input_device_add("i2c hid touchpad or touchscreen (PNP0C50): no driver yet");
}
