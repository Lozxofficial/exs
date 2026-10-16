/* What a program built with coverage writes to /dev/cov when it exits
 * (libc/src/covflush.c, kernel/dev/cov.c): this header, its
 * __llvm_prf_cnts section (64-bit counters) and its __llvm_prf_bits section
 * (MC/DC bitmaps). Shared by the kernel, libc and tools/covreport.py. */
#ifndef COVDEV_H
#define COVDEV_H

#include <stdint.h>

#define COV_MAGIC "EXSCOV1"
#define COV_MAX_COUNTERS (1u << 22)
#define COV_MAX_BITS (1u << 22)

struct cov_record {
    char magic[8];
    uint64_t fingerprint; /* cov_fingerprint() of __llvm_prf_names and __llvm_prf_data */
    uint64_t ncounters;
    uint64_t nbits;
};

/* FNV-1a over the function names and then the per-function records (which
 * hold addresses, so no two programs share them): identifies the program, so
 * the counters can be matched with its ELF file on the host. */
static inline uint64_t cov_fnv(uint64_t h, const void *data, uint64_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (uint64_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

static inline uint64_t cov_fingerprint(const void *names, uint64_t names_len, const void *data, uint64_t data_len) {
    return cov_fnv(cov_fnv(0xcbf29ce484222325ull, names, names_len), data, data_len);
}

#endif
