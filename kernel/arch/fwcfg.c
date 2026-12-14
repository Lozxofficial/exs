// QEMU's firmware configuration device (fw_cfg), read over its I/O ports:
// `make run` and the boot tests pass extra kernel command line words with
// -fw_cfg name=opt/exs/cmdline,string=..., so they reach exs without being
// written onto the boot disk (which also goes onto USB sticks).
//
// The ports are only touched under QEMU (the CPUID hypervisor vendor is TCG
// or KVM): on a real PC, I/O ports 0x510-0x511 can belong to something else,
// such as the chipset's GPIO block, and must not be written.
#include "arch.h"
#include "kernel.h"

#define FW_CFG_SELECTOR 0x510
#define FW_CFG_DATA     0x511
#define FW_CFG_SIGNATURE 0x0000
#define FW_CFG_FILE_DIR  0x0019

static inline void outw(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }

static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}

static bool under_qemu(void) {
    uint32_t r[4];
    cpuid(1, r);
    if (!(r[2] & (1u << 31))) return false; // no hypervisor: a real PC
    cpuid(0x40000000, r);
    char vendor[13];
    memcpy(vendor, &r[1], 4);
    memcpy(vendor + 4, &r[2], 4);
    memcpy(vendor + 8, &r[3], 4);
    vendor[12] = 0;
    return !strcmp(vendor, "TCGTCGTCGTCG") || !memcmp(vendor, "KVMKVMKVM", 9);
}

static void fw_read(void *buf, uint32_t len) {
    uint8_t *p = buf;
    for (uint32_t i = 0; i < len; i++) p[i] = inb(FW_CFG_DATA);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

int fwcfg_read_file(const char *name, char *buf, uint32_t max) {
    if (!under_qemu()) return -1;
    char sig[4];
    outw(FW_CFG_SELECTOR, FW_CFG_SIGNATURE);
    fw_read(sig, 4);
    if (memcmp(sig, "QEMU", 4)) return -1;
    outw(FW_CFG_SELECTOR, FW_CFG_FILE_DIR);
    uint8_t n[4];
    fw_read(n, 4);
    uint32_t count = be32(n);
    for (uint32_t i = 0; i < count && i < 256; i++) {
        struct {
            uint8_t size[4];
            uint8_t select[2];
            uint8_t reserved[2];
            char name[56];
        } f;
        fw_read(&f, sizeof(f));
        f.name[55] = 0;
        if (strcmp(f.name, name)) continue;
        uint32_t size = be32(f.size);
        if (size > max) size = max;
        outw(FW_CFG_SELECTOR, (uint16_t)(f.select[0] << 8 | f.select[1]));
        fw_read(buf, size);
        return (int)size;
    }
    return -1;
}
