// HID over I2C: laptop touchpads (and, as pointers, touchscreens).
//
// ACPI says where the device is (acpi_i2c.c): its I2C address, the controller
// it hangs off and, often, the register of its HID descriptor. That
// descriptor names the registers for everything else: the report descriptor
// (parsed by hid.c), the command register (power on, reset) and the input
// register, which a plain I2C read returns the next input report from.
//
// The device signals a waiting report on an interrupt line (a GPIO pin), which
// exs does not use: a kernel thread reads the input register 100 times a
// second instead, and a device with nothing to say answers with a zero length.
//
// Precision touchpads come up reporting through a mouse collection (pointer
// motion, buttons, the touchpad's own tap-to-click) until the host switches
// them to multi-touch, which exs does not do. So they work as a mouse.
//
// Everything found, and every step that fails, is written to the kernel log
// (dmesg) and /proc/input, so a machine where it does not work can be told
// apart from one where it does.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "dev/hid.h"
#include "dev/i2c.h"
#include "dev/input.h"
#include "dev/pci.h"
#include "lib/errno.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define MAX_BUSES 8
#define MAX_ACPI 16

struct hid_desc { // HID descriptor, 30 bytes, little endian
    uint16_t length, bcd_version, report_desc_length, report_desc_register;
    uint16_t input_register, max_input_length, output_register, max_output_length;
    uint16_t command_register, data_register, vendor, product, version;
    uint32_t reserved;
} __attribute__((packed));

struct i2c_hid {
    struct i2c_bus *bus;
    uint16_t addr;
    uint16_t desc_register;
    struct hid_desc desc;
    struct hid_mouse m;
    uint8_t *buf; // max_input_length bytes
    int input_id;
    uint32_t errors;
    struct i2c_hid *next;
};

static struct i2c_bus buses[MAX_BUSES];
static int nbuses;
static struct i2c_hid *devices;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// A line for the log and /proc/input, about a device that does not work.
static void note(const char *fmt, ...) {
    char line[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    kprintf("i2c-hid: %s\n", line);
    input_device_note(line);
}

static int read_reg(struct i2c_hid *h, uint16_t reg, void *out, int n) {
    uint8_t w[2] = {(uint8_t)reg, (uint8_t)(reg >> 8)};
    return i2c_transfer(h->bus, h->addr, w, 2, out, n);
}

// SET_POWER (opcode 8) or RESET (opcode 1) through the command register.
static int command(struct i2c_hid *h, int opcode, int arg) {
    uint16_t reg = h->desc.command_register;
    uint8_t w[4] = {(uint8_t)reg, (uint8_t)(reg >> 8), (uint8_t)arg, (uint8_t)opcode};
    return i2c_transfer(h->bus, h->addr, w, 4, 0, 0);
}

static bool desc_valid(const struct hid_desc *d) {
    return d->length == 30 && d->bcd_version == 0x0100 && d->report_desc_length > 0 &&
           d->report_desc_length <= 8192 && d->max_input_length >= 2 && d->max_input_length <= 1024 &&
           d->command_register && d->input_register;
}

// Reads the HID descriptor at each likely register; true when one is valid.
static bool find_desc(struct i2c_hid *h, int acpi_register) {
    int regs[] = {acpi_register, 0x20, 0x01, 0x00, 0x30};
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        if (regs[i] < 0 || (i > 0 && regs[i] == acpi_register)) continue;
        int r = read_reg(h, (uint16_t)regs[i], &h->desc, sizeof(h->desc));
        if (r == -ENXIO) return false; // nothing at this address
        if (!r && desc_valid(&h->desc)) {
            h->desc_register = (uint16_t)regs[i];
            return true;
        }
    }
    return false;
}

static void poll_thread(void *arg) {
    (void)arg;
    for (;;) {
        for (struct i2c_hid *h = devices; h; h = h->next) {
            int n = h->desc.max_input_length;
            if (i2c_transfer(h->bus, h->addr, 0, 0, h->buf, n)) {
                if (h->errors++ == 10) kprintf("i2c-hid: %s 0x%02x: reads keep failing\n", h->bus->name, h->addr);
                continue;
            }
            int len = h->buf[0] | (h->buf[1] << 8);
            if (len <= 2 || len > n) continue; // nothing waiting (0), or junk
            int buttons;
            if (hid_mouse_report(&h->m, h->buf + 2, len - 2, &buttons)) input_device_report(h->input_id);
        }
        thread_sleep_ticks(1);
    }
}

// Sets up the HID device at addr on bus; true if it is now in use.
static bool start_device(struct i2c_bus *bus, uint16_t addr, int acpi_register, const char *what) {
    struct i2c_hid *h = kzalloc(sizeof(*h));
    if (!h) return false;
    h->bus = bus;
    h->addr = addr;
    if (!find_desc(h, acpi_register)) {
        kfree(h);
        return false;
    }
    struct hid_desc *d = &h->desc;
    kprintf("i2c-hid: %s at 0x%02x on %s: HID descriptor at 0x%x, device %04x:%04x, report descriptor %u bytes\n",
            what, addr, bus->name, h->desc_register, d->vendor, d->product, d->report_desc_length);
    command(h, 8, 0); // SET_POWER: on
    pit_wait_us(1000);
    command(h, 1, 0); // RESET
    pit_wait_us(100000);
    uint8_t *rd = kmalloc(d->report_desc_length);
    h->buf = kzalloc(d->max_input_length);
    if (!rd || !h->buf) goto fail;
    i2c_transfer(bus, addr, 0, 0, h->buf, d->max_input_length); // the reset's empty report
    if (read_reg(h, d->report_desc_register, rd, d->report_desc_length)) {
        note("%s %04x:%04x at 0x%02x on %s: report descriptor unreadable", what, d->vendor, d->product, addr,
             bus->name);
        goto fail;
    }
    int bytes = hid_parse_mouse(&h->m, rd, d->report_desc_length);
    kfree(rd);
    rd = 0;
    if (!bytes) {
        note("%s %04x:%04x at 0x%02x on %s: no mouse collection, not supported yet", what, d->vendor, d->product,
             addr, bus->name);
        goto fail;
    }
    char desc[80];
    snprintf(desc, sizeof(desc), "i2c %s %04x:%04x at 0x%02x on %s", h->m.touchpad ? "touchpad" : what, d->vendor,
             d->product, addr, bus->name);
    h->input_id = input_device_add(desc);
    kprintf("i2c-hid: %s%s\n", desc, h->m.touchpad ? " (precision touchpad, as a mouse)" : "");
    h->next = devices;
    devices = h;
    return true;
fail:
    kfree(rd);
    kfree(h->buf);
    kfree(h);
    return true; // something answered there: do not try it again under another name
}

// The PCI controller ACPI calls `name`, by its _ADR.
static struct i2c_bus *bus_for(const char *name) {
    uint32_t adr = 0, len;
    bool found = false;
    const uint8_t *blk;
    for (int i = 0; !found && (blk = acpi_aml_block(i, &len)); i++) found = acpi_device_adr(blk, len, name, &adr);
    for (int i = 0; i < nbuses; i++) {
        struct pci_dev *p = buses[i].pci;
        if (found && p && p->bus == 0 && p->slot == (adr >> 16) && p->func == (adr & 0xFFFF)) return &buses[i];
        if (!p && !strcmp(buses[i].name, name)) return &buses[i];
    }
    // a controller in "ACPI mode": not on PCI, its registers in its _CRS
    uint64_t base = 0;
    found = false;
    for (int i = 0; !found && (blk = acpi_aml_block(i, &len)); i++) found = acpi_device_mmio(blk, len, name, &base);
    if (!found || nbuses >= MAX_BUSES) return 0;
    if (!i2c_add_mmio(&buses[nbuses], base, name)) {
        kprintf("i2c: no DesignWare controller at %s's address 0x%llx\n", name, (unsigned long long)base);
        return 0;
    }
    kprintf("i2c: controller %s at 0x%llx (ACPI)\n", name, (unsigned long long)base);
    return &buses[nbuses++];
}

void i2c_hid_init(void) {
    struct acpi_i2c_dev acpi_devs[MAX_ACPI];
    int nacpi = 0;
    uint32_t len;
    const uint8_t *blk;
    for (int i = 0; nacpi < MAX_ACPI && (blk = acpi_aml_block(i, &len)); i++)
        nacpi += acpi_i2c_hid_scan(blk, len, acpi_devs + nacpi, MAX_ACPI - nacpi);
    static const uint8_t eisa_id[] = {0x0C, 0x41, 0xD0, 0x0C, 0x50}; // DWord EisaId ("PNP0C50")
    bool mentioned = acpi_aml_contains("PNP0C50", 7) || acpi_aml_contains("ACPI0C50", 8) ||
                     acpi_aml_contains(eisa_id, sizeof(eisa_id));
    if (!nacpi && !mentioned) return; // no I2C HID device on this machine
    for (int i = 0; i < nacpi; i++) {
        struct acpi_i2c_dev *a = &acpi_devs[i];
        if (a->addr == 0xFFFF) {
            kprintf("acpi: I2C HID device %s%s%s%s, address set at run time\n", a->device, a->hid[0] ? " (" : "",
                    a->hid, a->hid[0] ? ")" : "");
            continue;
        }
        kprintf("acpi: I2C HID device %s%s%s%s at 0x%02x on %s, %u kHz, HID descriptor register %d\n", a->device,
                a->hid[0] ? " (" : "", a->hid, a->hid[0] ? ")" : "", a->addr, a->controller, a->speed / 1000,
                a->hid_register);
    }

    nbuses = i2c_find_pci(buses, MAX_BUSES);

    bool started = false;
    for (int i = 0; i < nacpi; i++) {
        struct acpi_i2c_dev *a = &acpi_devs[i];
        if (a->addr == 0xFFFF || a->ten_bit) continue;
        const char *what = a->hid[0] ? a->hid : a->device;
        struct i2c_bus *b = bus_for(a->controller);
        if (b) {
            i2c_set_speed(b, a->speed);
            if (start_device(b, a->addr, a->hid_register, what)) {
                started = true;
                continue;
            }
            note("%s (ACPI %s) at 0x%02x on %s (%s): no answer", what, a->device, a->addr, a->controller, b->name);
            continue;
        }
        // the controller's PCI function is not known: try each
        bool ok = false;
        for (int k = 0; k < nbuses && !ok; k++) ok = start_device(&buses[k], a->addr, a->hid_register, what);
        if (ok) started = true;
        else note("%s (ACPI %s) at 0x%02x: not found on any I2C controller", what, a->device, a->addr);
    }
    if (!started && mentioned) {
        // Addresses ACPI did not give away: the usual touchpad ones.
        static const uint16_t usual[] = {0x15, 0x2C, 0x20, 0x2A, 0x38, 0x14, 0x10};
        for (int k = 0; k < nbuses && !started; k++) {
            kprintf("i2c-hid: trying the usual touchpad addresses on %s\n", buses[k].name);
            for (unsigned j = 0; j < sizeof(usual) / sizeof(usual[0]) && !started; j++)
                started = start_device(&buses[k], usual[j], -1, "touchpad");
        }
        if (!started && nbuses) note("I2C HID device in ACPI, but none answered on %d I2C controllers", nbuses);
        if (!nbuses) note("I2C HID device in ACPI, but no I2C controller found");
    }
    if (devices) {
        struct thread *t = kthread_create("i2c-hid", poll_thread, 0);
        if (t) thread_make_runnable(t);
    }
}
