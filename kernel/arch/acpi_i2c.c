// Finding I2C HID devices (touchpads, touchscreens) in AML definition blocks
// without an AML interpreter.
//
// A HID-over-I2C device is a Device () whose _HID or _CID is "PNP0C50" or
// "ACPI0C50" (as a string, or EisaId ("PNP0C50"), the DWord 0x500CD041). Its
// I2C address is in an I2cSerialBusV2 resource descriptor somewhere inside the
// device: in a Name (..., ResourceTemplate ()) that _CRS returns, or in _CRS
// itself. Both are plain bytes in the AML, so they are found by looking for
// the descriptor (0x8E, serial bus type 1) inside the device's package. The
// descriptor also names the I2C controller ("\_SB.PCI0.I2C1"), and that
// controller's Name (_ADR, 0x00150001) gives its PCI device and function.
//
// Firmware that builds the descriptor at run time (a Method computing the
// address) or keeps several alternatives for different board options is only
// partly understood: every descriptor found is a candidate, and the driver
// probes each one for a valid HID descriptor before using it.
//
// The register that holds the HID descriptor comes from _DSM (function 1 of
// UUID 3cdff6f7-...). When _DSM returns a constant, "If (Arg2 == One) {
// Return (0x20) }", that constant is taken; otherwise it is unknown (-1).
#include "kernel.h"
#include "arch/acpi.h"

#define HDR 36 // the definition block header

// PkgLength at p: the package's length (counted from p) and the bytes it
// takes, or 0 if it does not fit.
static uint32_t pkg_length(const uint8_t *p, const uint8_t *end, int *bytes) {
    if (p >= end) return 0;
    int n = *p >> 6;
    if (end - p < 1 + n) return 0;
    uint32_t len = n ? (*p & 0x0F) : (*p & 0x3F);
    for (int i = 0; i < n; i++) len |= (uint32_t)p[1 + i] << (4 + 8 * i);
    *bytes = 1 + n;
    return len;
}

static bool name_char(uint8_t c, bool first) {
    return (c >= 'A' && c <= 'Z') || c == '_' || (!first && c >= '0' && c <= '9');
}

// A Device () at p (0x5B 0x82): its package's start and end and its name
// (the last name segment, for a device declared with a path). False if the
// bytes there are not one.
static bool device_at(const uint8_t *p, const uint8_t *end, const uint8_t **start, const uint8_t **dend,
                      char name[5]) {
    if (end - p < 7 || p[0] != 0x5B || p[1] != 0x82) return false;
    int nb;
    uint32_t len = pkg_length(p + 2, end, &nb);
    if (!len || len > (uint32_t)(end - (p + 2))) return false;
    const uint8_t *e = p + 2 + len, *q = p + 2 + nb;
    while (q < e && (*q == '\\' || *q == '^')) q++;
    int segs = 1;
    if (q < e && *q == 0x2E) segs = 2, q++;             // DualNamePrefix
    else if (q + 1 < e && *q == 0x2F) segs = q[1], q += 2; // MultiNamePrefix
    if (segs < 1 || q + 4 * segs > e) return false;
    for (int s = 0; s < segs; s++)
        for (int i = 0; i < 4; i++)
            if (!name_char(q[4 * s + i], i == 0)) return false;
    memcpy(name, q + 4 * (segs - 1), 4);
    name[4] = 0;
    *start = p + 2;
    *dend = e;
    return true;
}

// True if `pos` is inside the device whose package starts at `start`, and not
// inside a device nested in it.
static bool directly_in(const uint8_t *start, const uint8_t *end, const uint8_t *pos) {
    for (const uint8_t *q = start; q < pos; q++) {
        const uint8_t *s, *e;
        char n[5];
        if (q[0] == 0x5B && device_at(q, end, &s, &e, n) && pos < e) return false;
    }
    return true;
}

static const uint8_t *find(const uint8_t *from, const uint8_t *to, const void *needle, int n) {
    for (const uint8_t *q = from; q + n <= to; q++)
        if (!memcmp(q, needle, n)) return q;
    return 0;
}

// Whether the device's own _HID/_CID say HID over I2C.
static bool is_i2c_hid(const uint8_t *s, const uint8_t *e) {
    static const uint8_t pnp[] = {0x0D, 'P', 'N', 'P', '0', 'C', '5', '0', 0};
    static const uint8_t acpi[] = {0x0D, 'A', 'C', 'P', 'I', '0', 'C', '5', '0', 0};
    static const uint8_t eisa[] = {0x0C, 0x41, 0xD0, 0x0C, 0x50};
    const uint8_t *hit;
    for (const uint8_t *q = s; (hit = find(q, e, pnp, sizeof(pnp))); q = hit + 1)
        if (directly_in(s, e, hit)) return true;
    for (const uint8_t *q = s; (hit = find(q, e, acpi, sizeof(acpi))); q = hit + 1)
        if (directly_in(s, e, hit)) return true;
    for (const uint8_t *q = s; (hit = find(q, e, eisa, sizeof(eisa))); q = hit + 1)
        if (directly_in(s, e, hit)) return true;
    return false;
}

static const uint8_t *aml_int(const uint8_t *p, const uint8_t *end, uint32_t *v) {
    if (p >= end) return 0;
    switch (*p) {
    case 0x00: *v = 0; return p + 1;
    case 0x01: *v = 1; return p + 1;
    case 0x0A: if (end - p < 2) return 0; *v = p[1]; return p + 2;
    case 0x0B: if (end - p < 3) return 0; *v = p[1] | p[2] << 8; return p + 3;
    case 0x0C:
        if (end - p < 5) return 0;
        *v = p[1] | p[2] << 8 | p[3] << 16 | (uint32_t)p[4] << 24;
        return p + 5;
    }
    return 0;
}

// _DSM's "If (Arg2 == One) { Return (constant) }": LEqual (0x93) Arg2 (0x6A)
// One (0x01), then within a few bytes ReturnOp (0xA4) and an integer.
static int dsm_hid_register(const uint8_t *s, const uint8_t *e) {
    static const uint8_t arg2_one[] = {0x93, 0x6A, 0x01};
    const uint8_t *dsm = find(s, e, "_DSM", 4);
    if (!dsm) return -1;
    for (const uint8_t *q = dsm; (q = find(q, e, arg2_one, 3)); q++) {
        for (const uint8_t *r = q + 3; r < q + 12 && r < e; r++) {
            uint32_t v;
            if (*r == 0xA4 && aml_int(r + 1, e, &v) && v <= 0xFFFF) return (int)v;
        }
    }
    return -1;
}

// The I2C serial bus descriptor at p (0x8E), if it is one.
static bool i2c_desc_at(const uint8_t *p, const uint8_t *end, struct acpi_i2c_dev *d) {
    if (end - p < 20 || p[0] != 0x8E) return false;
    uint32_t len = p[1] | p[2] << 8;
    if (len < 17 || len > (uint32_t)(end - p - 3) || (p[3] != 1 && p[3] != 2) || p[5] != 1) return false;
    uint32_t tdl = p[10] | p[11] << 8;
    if (tdl < 6 || 12 + tdl > 3 + len) return false;
    uint32_t speed = p[12] | p[13] << 8 | p[14] << 16 | (uint32_t)p[15] << 24;
    if (speed < 10000 || speed > 5000000) return false;
    d->addr = (uint16_t)(p[16] | p[17] << 8);
    d->ten_bit = p[7] & 1;
    d->speed = speed;
    // the resource source: a path ending in the controller's name
    const uint8_t *src = p + 12 + tdl, *se = p + 3 + len;
    int n = 0;
    while (src + n < se && src[n]) n++;
    if (n < 4) return false;
    const uint8_t *last = src + n - 4;
    for (int i = 0; i < 4; i++)
        if (!name_char(last[i], i == 0)) return false;
    memcpy(d->controller, last, 4);
    d->controller[4] = 0;
    return true;
}

int acpi_i2c_hid_scan(const uint8_t *block, uint32_t len, struct acpi_i2c_dev *out, int max) {
    if (!block || len <= HDR) return 0;
    const uint8_t *end = block + len;
    int n = 0;
    for (const uint8_t *p = block + HDR; p + 7 <= end && n < max; p++) {
        const uint8_t *s, *e;
        char name[5];
        if (p[0] != 0x5B || !device_at(p, end, &s, &e, name) || !is_i2c_hid(s, e)) continue;
        struct acpi_i2c_dev d = {0};
        memcpy(d.device, name, 5);
        d.hid_register = dsm_hid_register(s, e);
        static const uint8_t hid_name[] = {0x08, '_', 'H', 'I', 'D', 0x0D};
        const uint8_t *h = find(s, e, hid_name, sizeof(hid_name));
        if (h) {
            h += sizeof(hid_name);
            for (int i = 0; i < 9 && h + i < e && h[i] >= 0x20 && h[i] < 0x7F; i++) d.hid[i] = (char)h[i];
        }
        int found = 0;
        for (const uint8_t *q = s; q < e && n < max; q++) {
            if (*q != 0x8E || !i2c_desc_at(q, e, &d) || !directly_in(s, e, q)) continue;
            // a template that firmware fills in at run time (address 0, controller "NULL")
            if (d.addr == 0 || !strcmp(d.controller, "NULL")) continue;
            bool dup = false;
            for (int i = 0; i < n; i++)
                if (!strcmp(out[i].device, d.device) && out[i].addr == d.addr && !strcmp(out[i].controller, d.controller))
                    dup = true;
            if (!dup) out[n++] = d;
            found++;
        }
        if (!found && n < max) { // an I2C HID device whose address is computed at run time
            d.addr = 0xFFFF;
            out[n++] = d;
        }
    }
    return n;
}

bool acpi_device_adr(const uint8_t *block, uint32_t len, const char *name, uint32_t *adr) {
    if (!block || len <= HDR) return false;
    const uint8_t *end = block + len;
    static const uint8_t adr_name[] = {0x08, '_', 'A', 'D', 'R'};
    for (const uint8_t *p = block + HDR; p + 7 <= end; p++) {
        const uint8_t *s, *e;
        char n[5];
        if (p[0] != 0x5B || !device_at(p, end, &s, &e, n) || memcmp(n, name, 4)) continue;
        const uint8_t *a = find(s, e, adr_name, sizeof(adr_name));
        if (a && directly_in(s, e, a) && aml_int(a + sizeof(adr_name), e, adr)) return true;
    }
    return false;
}

bool acpi_device_mmio(const uint8_t *block, uint32_t len, const char *name, uint64_t *base) {
    if (!block || len <= HDR) return false;
    const uint8_t *end = block + len;
    for (const uint8_t *p = block + HDR; p + 7 <= end; p++) {
        const uint8_t *s, *e;
        char n[5];
        if (p[0] != 0x5B || !device_at(p, end, &s, &e, n) || memcmp(n, name, 4)) continue;
        // Memory32Fixed: 0x86, length 9, read/write flag, base, size
        for (const uint8_t *q = s; q + 12 <= e; q++) {
            if (q[0] != 0x86 || q[1] != 9 || q[2] != 0 || q[3] > 1 || !directly_in(s, e, q)) continue;
            uint32_t b = q[4] | q[5] << 8 | q[6] << 16 | (uint32_t)q[7] << 24;
            uint32_t size = q[8] | q[9] << 8 | q[10] << 16 | (uint32_t)q[11] << 24;
            if (b && size >= 0x100) {
                *base = b;
                return true;
            }
        }
    }
    return false;
}
