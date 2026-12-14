// HID report descriptors and reports of pointing devices (see hid.h).
#include "kernel.h"
#include "dev/hid.h"
#include "dev/input.h"

static int32_t get_bits(const uint8_t *r, int len, int off, int size, bool sign) {
    uint32_t v = 0;
    for (int i = 0; i < size && i < 32; i++) {
        int bit = off + i;
        if (bit / 8 >= len) break;
        v |= (uint32_t)((r[bit / 8] >> (bit % 8)) & 1) << i;
    }
    // size 0 (a malformed report descriptor) has no sign bit to extend
    if (sign && size > 0 && size < 32 && (v & (1u << (size - 1)))) v |= ~0u << size;
    return (int32_t)v;
}

int32_t hid_field_value(const struct hid_field *f, const uint8_t *r, int len) {
    return f->present ? get_bits(r, len, f->off, f->size, f->min < 0) : 0;
}

bool hid_mouse_report(const struct hid_mouse *m, const uint8_t *r, int len, int *buttons_out) {
    if (m->report_id) {
        if (len < 1 || r[0] != m->report_id) return false; // another report of the device (media keys, ...)
        r++;
        len--;
    }
    int buttons = 0;
    for (int i = 0; i < m->buttons.size && i < 3; i++)
        if (get_bits(r, len, m->buttons.off + i, 1, false)) buttons |= 1 << i;
    int32_t x = hid_field_value(&m->x, r, len), y = hid_field_value(&m->y, r, len);
    int32_t wheel = hid_field_value(&m->wheel, r, len);
    if (m->x.abs) {
        int64_t rx = m->x.max > m->x.min ? m->x.max - m->x.min : 1, ry = m->y.max > m->y.min ? m->y.max - m->y.min : 1;
        input_pointer_abs((int)((x - m->x.min) * (int64_t)ABS_MAX_VALUE / rx),
                          (int)((y - m->y.min) * (int64_t)ABS_MAX_VALUE / ry), wheel, buttons);
    } else {
        input_pointer_rel(x, y, wheel, buttons);
    }
    if (buttons_out) *buttons_out = buttons;
    return true;
}

void hid_boot_mouse(struct hid_mouse *m) {
    memset(m, 0, sizeof(*m));
    m->buttons = (struct hid_field){true, false, 0, 3, 0, 1};
    m->x = (struct hid_field){true, false, 8, 8, -127, 127};
    m->y = (struct hid_field){true, false, 16, 8, -127, 127};
}

int hid_parse_mouse(struct hid_mouse *m, const uint8_t *d, int len) {
    memset(m, 0, sizeof(*m));
    uint32_t page = 0, usages[16], umin = 0, umax = 0, app = 0;
    int nusages = 0, rsize = 0, rcount = 0, id = 0, depth = 0, max_bits = 0, buttons_id = 0;
    uint16_t bits[256] = {0}; // input bits so far in each report (by id)
    int32_t lmin = 0, lmax = 0;
    bool have_range = false, ids = false;
    for (int i = 0; i < len;) {
        uint8_t prefix = d[i++];
        if (prefix == 0xFE) { // long item
            if (i < len) i += 2 + d[i];
            continue;
        }
        int size = prefix & 3;
        if (size == 3) size = 4;
        if (i + size > len) break;
        uint32_t u = 0;
        for (int k = 0; k < size; k++) u |= (uint32_t)d[i + k] << (8 * k);
        int32_t sv = size == 1 ? (int8_t)u : size == 2 ? (int16_t)u : (int32_t)u;
        i += size;
        int type = (prefix >> 2) & 3, tag = prefix >> 4;
        if (type == 1) { // global
            switch (tag) {
            case 0: page = u; break;
            case 1: lmin = sv; break;
            case 2: lmax = sv; break;
            case 7: rsize = u; break;
            case 8:
                id = u & 0xFF;
                ids = true;
                break;
            case 9: rcount = u; break;
            }
        } else if (type == 2) { // local
            uint32_t full = size == 4 ? u : (page << 16) | u;
            if (tag == 0 && nusages < 16) usages[nusages++] = full;
            if (tag == 1) umin = full, have_range = true;
            if (tag == 2) umax = full;
        } else if (type == 0) { // main
            if (tag == 10) { // collection
                if (depth++ == 0) app = nusages ? usages[0] : have_range ? umin : 0;
                if (app == 0xD0005) m->touchpad = true; // Digitizer / Touch Pad
            } else if (tag == 12) { // end collection
                if (depth > 0 && --depth == 0) app = 0;
            } else if (tag == 8) { // input
                bool constant = u & 1, rel = u & 4;
                bool pointer = app == 0x10001 || app == 0x10002;
                int32_t mn = lmin, mx = lmax;
                if (mn >= 0 && mx < mn && size < 4) mx = (int32_t)(mx & ((1u << (8 * size)) - 1)); // unsigned max
                for (int k = 0; k < rcount && !constant && pointer; k++) {
                    uint32_t usage = k < nusages ? usages[k] : have_range ? umin + k : nusages ? usages[nusages - 1] : 0;
                    if (have_range && usage > umax) usage = umax;
                    struct hid_field f = {true, !rel, bits[id] + k * rsize, rsize, mn, mx};
                    if ((usage >> 16) == 9 && !m->buttons.present) {
                        f.size = rcount; // all the buttons, one bit each
                        if (rsize == 1 && (!m->x.present || m->report_id == id)) {
                            m->buttons = f;
                            buttons_id = id;
                        }
                    } else if (usage == 0x10030 && !m->x.present) {
                        m->x = f;
                        m->report_id = id;
                    } else if (usage == 0x10031 && !m->y.present && m->report_id == id) {
                        m->y = f;
                    } else if (usage == 0x10038 && !m->wheel.present && m->report_id == id) {
                        m->wheel = f;
                    }
                }
                int total = bits[id] + rsize * rcount;
                bits[id] = (uint16_t)(total < 0xFFFF ? total : 0xFFFF);
                if (bits[id] > max_bits) max_bits = bits[id];
            }
            nusages = 0;
            have_range = false;
        }
    }
    if (!m->x.present || !m->y.present) return 0;
    if (buttons_id != m->report_id) m->buttons.present = false; // buttons of some other report
    return (max_bits + 7) / 8 + (ids ? 1 : 0);
}
