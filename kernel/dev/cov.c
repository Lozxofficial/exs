// /dev/cov: structural coverage collection for the verification build
// (make COVERAGE=1, see cert/README.md). Empty in normal builds.
//
// Every program built with coverage writes its counters here when it exits
// (libc/src/covflush.c). They are summed per program, keyed by a fingerprint
// of the program's function-name table. Writing "dump" prints the kernel's
// own counters and every program's sums on the serial port, where
// tools/covreport.py turns them back into LLVM profiles:
//
//   @@EXSCOV <fingerprint> <counters> <bitmap bytes> <runs>
//   c <index>=<value> ...        nonzero counters, hex
//   b <index>=<byte> ...         nonzero MC/DC bitmap bytes, hex
//   @@EXSCOV-END
#include "kernel.h"
#include "dev/console.h"
#include "dev/devices.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"

#ifdef EXS_COVERAGE

#include "covdev.h"

extern char __start___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_bits[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_bits[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_names[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_names[] __attribute__((weak, visibility("hidden")));

#define MAX_PROGRAMS 256

struct program {
    uint64_t fingerprint, ncounters, nbits, runs;
    uint64_t *counters;
    uint8_t *bits;
};

static struct program programs[MAX_PROGRAMS];
static int nprograms;
static struct spinlock lock = SPINLOCK_INIT;

static void put_str(const char *s) {
    while (*s) serial_putc(*s++);
}

static void put_hex(uint64_t v) {
    char buf[17];
    int i = 16;
    buf[i] = 0;
    do {
        buf[--i] = "0123456789abcdef"[v & 15];
        v >>= 4;
    } while (v);
    put_str(buf + i);
}

// Nonzero entries, sixteen to a line.
static void put_sparse(char tag, const void *p, uint64_t n, int width) {
    int on_line = 0;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t v = width == 8 ? ((const uint64_t *)p)[i] : ((const uint8_t *)p)[i];
        if (!v) continue;
        if (!on_line) {
            serial_putc(tag);
        }
        serial_putc(' ');
        put_hex(i);
        serial_putc('=');
        put_hex(v);
        if (++on_line == 16) {
            serial_putc('\n');
            on_line = 0;
        }
    }
    if (on_line) serial_putc('\n');
}

static void put_program(uint64_t fp, const uint64_t *counters, uint64_t ncounters, const uint8_t *bits,
                        uint64_t nbits, uint64_t runs) {
    put_str("\n@@EXSCOV ");
    put_hex(fp);
    serial_putc(' ');
    put_hex(ncounters);
    serial_putc(' ');
    put_hex(nbits);
    serial_putc(' ');
    put_hex(runs);
    serial_putc('\n');
    put_sparse('c', counters, ncounters, 8);
    put_sparse('b', bits, nbits, 1);
    put_str("@@EXSCOV-END\n");
}

static void dump(void) {
    uint64_t fp = cov_fingerprint(__start___llvm_prf_names,
                                  (uint64_t)(__stop___llvm_prf_names - __start___llvm_prf_names),
                                  __start___llvm_prf_data,
                                  (uint64_t)(__stop___llvm_prf_data - __start___llvm_prf_data));
    put_program(fp, (const uint64_t *)__start___llvm_prf_cnts,
                (uint64_t)(__stop___llvm_prf_cnts - __start___llvm_prf_cnts) / 8,
                (const uint8_t *)__start___llvm_prf_bits,
                (uint64_t)(__stop___llvm_prf_bits - __start___llvm_prf_bits), 1);
    for (int i = 0; i < nprograms; i++) {
        struct program *p = &programs[i];
        put_program(p->fingerprint, p->counters, p->ncounters, p->bits, p->nbits, p->runs);
    }
}

static struct program *find(const struct cov_record *r) {
    for (int i = 0; i < nprograms; i++) {
        struct program *p = &programs[i];
        if (p->fingerprint == r->fingerprint && p->ncounters == r->ncounters && p->nbits == r->nbits) return p;
    }
    if (nprograms == MAX_PROGRAMS) return 0;
    struct program *p = &programs[nprograms];
    p->counters = kzalloc(r->ncounters * 8 + 8);
    p->bits = kzalloc(r->nbits + 8);
    if (!p->counters || !p->bits) {
        if (p->counters) kfree(p->counters);
        if (p->bits) kfree(p->bits);
        return 0;
    }
    p->fingerprint = r->fingerprint;
    p->ncounters = r->ncounters;
    p->nbits = r->nbits;
    p->runs = 0;
    nprograms++;
    return p;
}

static int64_t cov_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    if (len >= 4 && !memcmp(buf, "dump", 4)) {
        // with interrupts off so nothing else is printed in the middle
        uint64_t flags = spin_lock(&lock);
        dump();
        spin_unlock(&lock, flags);
        return len;
    }
    const struct cov_record *r = buf;
    if (len < sizeof(*r) || memcmp(r->magic, COV_MAGIC, sizeof(r->magic))) return -EINVAL;
    if (r->ncounters > COV_MAX_COUNTERS || r->nbits > COV_MAX_BITS) return -EINVAL;
    if (len != sizeof(*r) + r->ncounters * 8 + r->nbits) return -EINVAL;
    const uint64_t *counters = (const uint64_t *)(r + 1);
    const uint8_t *bits = (const uint8_t *)(counters + r->ncounters);
    uint64_t flags = spin_lock(&lock);
    struct program *p = find(r);
    if (p) {
        for (uint64_t i = 0; i < r->ncounters; i++) p->counters[i] += counters[i];
        for (uint64_t i = 0; i < r->nbits; i++) p->bits[i] |= bits[i];
        p->runs++;
    }
    spin_unlock(&lock, flags);
    return p ? (int64_t)len : -ENOMEM;
}

static const struct vnode_ops cov_ops = {.write = cov_write};
static struct vnode cov_vn = {.type = VCHR, .mode = 0666, .ops = &cov_ops};

void cov_init(struct vnode *dev) {
    cov_vn.ino = vfs_next_ino();
    ramfs_link(dev, "cov", &cov_vn);
}

#else

void cov_init(struct vnode *dev) {}

#endif
