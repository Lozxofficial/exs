/* LLVM raw profile writer: see covprof.h. */
#include "covprof.h"

#include <stdint.h>

/* The linker defines these for every section whose name is a C identifier. */
extern char __start___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_bits[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_bits[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_names[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_names[] __attribute__((weak, visibility("hidden")));

/* The instrumented code refers to this to pull in compiler-rt's runtime;
 * defining it here stands in for that runtime. */
int __llvm_profile_runtime;

#define RAW_MAGIC   0xff6c70726f667281ull /* "\xfflprofr\x81" */
#define RAW_VERSION 9ull
#define DATA_SIZE   64                    /* one __llvm_profile_data record */
#define IPVK_LAST   1ull                  /* indirect call targets, memop sizes */

static size_t pad8(size_t n) {
    return (8 - (n & 7)) & 7;
}

size_t covprof_write(void (*emit)(const void *data, size_t len, void *arg), void *arg) {
    static const uint8_t zeros[8];
    char *data = __start___llvm_prf_data, *cnts = __start___llvm_prf_cnts;
    char *bits = __start___llvm_prf_bits, *names = __start___llvm_prf_names;
    size_t data_len = (size_t)(__stop___llvm_prf_data - data);
    size_t cnts_len = (size_t)(__stop___llvm_prf_cnts - cnts);
    size_t bits_len = (size_t)(__stop___llvm_prf_bits - bits);
    size_t names_len = (size_t)(__stop___llvm_prf_names - names);
    if (!data)
        data_len = cnts_len = bits_len = names_len = 0;
    uint64_t header[14] = {
        RAW_MAGIC,
        RAW_VERSION,
        0,                        /* binary ids: none */
        data_len / DATA_SIZE,
        0,                        /* padding before the counters */
        cnts_len / 8,
        pad8(cnts_len),
        bits_len,
        pad8(bits_len),
        names_len,
        (uint64_t)(uintptr_t)cnts - (uint64_t)(uintptr_t)data,
        (uint64_t)(uintptr_t)bits - (uint64_t)(uintptr_t)data,
        (uint64_t)(uintptr_t)names,
        IPVK_LAST,
    };
    size_t total = 0;
#define PUT(p, n) do { if (n) { emit((p), (n), arg); total += (n); } } while (0)
    PUT(header, sizeof header);
    PUT(data, data_len);
    PUT(cnts, cnts_len);
    PUT(zeros, pad8(cnts_len));
    PUT(bits, bits_len);
    PUT(zeros, pad8(bits_len));
    PUT(names, names_len);
    PUT(zeros, pad8(names_len));
#undef PUT
    return total;
}

void covprof_reset(void) {
    for (char *p = __start___llvm_prf_cnts; p && p < __stop___llvm_prf_cnts; p++)
        *p = 0;
    for (char *p = __start___llvm_prf_bits; p && p < __stop___llvm_prf_bits; p++)
        *p = 0;
}
