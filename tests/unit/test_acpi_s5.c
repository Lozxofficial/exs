/* kernel/arch/acpi_s5.c: the \_S5 sleep type values from AML definition blocks. */
#include "check.h"
#include "exs.h"
#include <string.h>

/* A definition block: a 36-byte header (only its length matters here), then body. */
static uint32_t block(uint8_t *buf, const uint8_t *body, uint32_t n) {
    memset(buf, 0, 36);
    memcpy(buf, "DSDT", 4);
    memcpy(buf + 36, body, n);
    uint32_t len = 36 + n;
    memcpy(buf + 4, &len, 4);
    return len;
}

TEST(s5_qemu, "LLR-KARCH-S5-001") {
    /* QEMU's: Name (_S5, Package (0x04) { Zero, Zero, Zero, Zero }) after another name */
    static const uint8_t body[] = {0x08, '_', 'S', '4', '_', 0x12, 0x06, 0x04, 0x0A, 0x05, 0x00, 0x00, 0x00,
                                   0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00};
    uint8_t buf[128], a = 9, b = 9;
    CHECK(kexs_acpi_s5_parse(buf, block(buf, body, sizeof(body)), &a, &b));
    CHECK(a == 0 && b == 0);
}

TEST(s5_real_firmware_forms, "LLR-KARCH-S5-001") {
    uint8_t buf[128], a, b;
    /* Name (\_S5, Package (0x04) { 0x07, 0x07, Zero, Zero }): root prefix, BytePrefix values (Intel boards) */
    static const uint8_t intel[] = {0x10, 0x08, 0x08, '\\', '_', 'S', '5', '_', 0x12, 0x0A, 0x04,
                                    0x0A, 0x07, 0x0A, 0x07, 0x00, 0x00};
    CHECK(kexs_acpi_s5_parse(buf, block(buf, intel, sizeof(intel)), &a, &b) && a == 7 && b == 7);
    /* different a and b, One and a WordPrefix; values are masked to 3 bits */
    static const uint8_t mixed[] = {0x08, '_', 'S', '5', '_', 0x12, 0x07, 0x02, 0x01, 0x0B, 0x05, 0x00};
    CHECK(kexs_acpi_s5_parse(buf, block(buf, mixed, sizeof(mixed)), &a, &b) && a == 1 && b == 5);
    /* a package of one element: b is a */
    static const uint8_t one[] = {0x08, '_', 'S', '5', '_', 0x12, 0x04, 0x01, 0x0A, 0x05};
    CHECK(kexs_acpi_s5_parse(buf, block(buf, one, sizeof(one)), &a, &b) && a == 5 && b == 5);
    /* a two-byte PkgLength and a DWordPrefix value */
    static const uint8_t longpkg[] = {0x08, '_', 'S', '5', '_', 0x12, 0x4C, 0x00, 0x02, 0x0C, 0x06, 0, 0, 0, 0x00};
    CHECK(kexs_acpi_s5_parse(buf, block(buf, longpkg, sizeof(longpkg)), &a, &b) && a == 6 && b == 0);
}

TEST(s5_not_found, "LLR-KARCH-S5-001") {
    uint8_t buf[128], a = 9, b = 9;
    /* _S5_ as a method (14 = MethodOp) or referred to, not named: not understood */
    static const uint8_t method[] = {0x14, 0x08, '_', 'S', '5', '_', 0x00, 0xA4, 0x00, 0x00, 0x00};
    CHECK(!kexs_acpi_s5_parse(buf, block(buf, method, sizeof(method)), &a, &b));
    static const uint8_t ref[] = {0x70, '_', 'S', '5', '_', 0x12, 0x04, 0x01, 0x00, 0x00};
    CHECK(!kexs_acpi_s5_parse(buf, block(buf, ref, sizeof(ref)), &a, &b));
    /* cut short at the end of the block, an empty package, an unknown element */
    static const uint8_t cut[] = {0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x02, 0x0C, 0x01};
    CHECK(!kexs_acpi_s5_parse(buf, block(buf, cut, sizeof(cut)), &a, &b));
    static const uint8_t empty[] = {0x08, '_', 'S', '5', '_', 0x12, 0x02, 0x00, 0x00, 0x00};
    CHECK(!kexs_acpi_s5_parse(buf, block(buf, empty, sizeof(empty)), &a, &b));
    static const uint8_t odd[] = {0x08, '_', 'S', '5', '_', 0x12, 0x04, 0x02, 0x5B, 0x00};
    CHECK(!kexs_acpi_s5_parse(buf, block(buf, odd, sizeof(odd)), &a, &b));
    /* a block no longer than its header, and none */
    CHECK(!kexs_acpi_s5_parse(buf, 36, &a, &b));
    CHECK(!kexs_acpi_s5_parse(0, 100, &a, &b));
    CHECK(a == 9 && b == 9);
}
