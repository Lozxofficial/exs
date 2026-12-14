// Finding the \_S5 sleep type values in an AML definition block (DSDT or
// SSDT) without an AML interpreter. Firmware declares it as a named package,
//   Name (\_S5, Package (n) { SLP_TYPa, SLP_TYPb, ... })
// which is the bytes 08 ['\'] "_S5_" 12 PkgLength NumElements Elements; each
// element is ZeroOp (00), OneOp (01), OnesOp (FF) or a BytePrefix (0A),
// WordPrefix (0B) or DWordPrefix (0C) integer. A \_S5 that is a method is
// not understood.
#include "kernel.h"
#include "arch/power.h"

static const uint8_t *aml_int(const uint8_t *p, const uint8_t *end, uint32_t *v) {
    if (p >= end) return 0;
    switch (*p) {
    case 0x00: *v = 0; return p + 1;
    case 0x01: *v = 1; return p + 1;
    case 0xFF: *v = 0xFFFFFFFF; return p + 1;
    case 0x0A: if (end - p < 2) return 0; *v = p[1]; return p + 2;
    case 0x0B: if (end - p < 3) return 0; *v = p[1] | p[2] << 8; return p + 3;
    case 0x0C:
        if (end - p < 5) return 0;
        *v = p[1] | p[2] << 8 | p[3] << 16 | (uint32_t)p[4] << 24;
        return p + 5;
    }
    return 0;
}

bool acpi_s5_parse(const uint8_t *block, uint32_t len, uint8_t *slp_typa, uint8_t *slp_typb) {
    if (!block || len <= 36) return false;
    const uint8_t *end = block + len;
    for (const uint8_t *p = block + 36; end - p >= 8; p++) { // after the table header
        if (memcmp(p, "_S5_", 4)) continue;
        bool named = p[-1] == 0x08 || (p[-1] == '\\' && p[-2] == 0x08);
        if (!named || p[4] != 0x12) continue; // NameOp ... PackageOp
        const uint8_t *q = p + 5;
        q += 1 + (*q >> 6); // PkgLength: the lead byte's top two bits count the bytes after it
        if (q >= end) continue;
        uint8_t count = *q++;
        uint32_t a, b;
        q = aml_int(q, end, &a);
        if (!q || !count) continue;
        if (count < 2 || !aml_int(q, end, &b)) b = a;
        *slp_typa = a & 7;
        *slp_typb = b & 7;
        return true;
    }
    return false;
}
