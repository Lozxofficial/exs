// HID report descriptors and reports of pointing devices, shared by the USB
// (xhci.c) and I2C (i2c_hid.c) transports.
#pragma once
#include <stdint.h>
#include <stdbool.h>

// One field of a HID input report.
struct hid_field {
    bool present, abs;
    int off, size; // in bits
    int32_t min, max;
};

// Where a mouse's buttons, X, Y and wheel are in its input report.
struct hid_mouse {
    int report_id; // 0: the device does not number its reports
    struct hid_field buttons, x, y, wheel;
    // A precision touchpad's own collection (Digitizer / Touch Pad) was seen:
    // it reports through its mouse collection until told to switch, which
    // exs does not do, so it works as a mouse.
    bool touchpad;
};

// Finds the mouse in a report descriptor: the first report with an X axis in a
// Mouse or Pointer application collection (so not the finger positions of a
// touchpad's multi-touch report or a touchscreen). Returns the longest input
// report in bytes (with its report id byte), 0 if there is no mouse.
int hid_parse_mouse(struct hid_mouse *m, const uint8_t *desc, int len);

// The boot protocol mouse report: buttons, X, Y (one byte each).
void hid_boot_mouse(struct hid_mouse *m);

// Decodes one input report (starting with its report id if the device numbers
// them) and passes the motion to the input layer. False if it is some other
// report of the device; *buttons gets the buttons held.
bool hid_mouse_report(const struct hid_mouse *m, const uint8_t *r, int len, int *buttons);

// A field's value from a report (sign extended when its logical minimum is
// negative).
int32_t hid_field_value(const struct hid_field *f, const uint8_t *r, int len);
