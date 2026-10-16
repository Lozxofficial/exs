// Coverage builds (make COVERAGE=1): at exit, hands this program's coverage
// counters to the kernel through /dev/cov (see kernel/dev/cov.c). Does
// nothing in normal builds.
#include <stdint.h>
#include <string.h>
#include "syscall.h"

void __cov_flush(void);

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

void __cov_flush(void) {
    if (!__start___llvm_prf_cnts) return;
    uint64_t ncnt = (uint64_t)(__stop___llvm_prf_cnts - __start___llvm_prf_cnts);
    uint64_t nbits = (uint64_t)(__stop___llvm_prf_bits - __start___llvm_prf_bits);
    struct cov_record r = {.ncounters = ncnt / 8, .nbits = nbits};
    memcpy(r.magic, COV_MAGIC, sizeof(r.magic));
    r.fingerprint = cov_fingerprint(__start___llvm_prf_names,
                                    (uint64_t)(__stop___llvm_prf_names - __start___llvm_prf_names),
                                    __start___llvm_prf_data,
                                    (uint64_t)(__stop___llvm_prf_data - __start___llvm_prf_data));
    // one write, from a copy, so the counters don't move while they are sent
    uint64_t len = sizeof(r) + ncnt + nbits;
    char *buf = (char *)__sc6(SYS_mmap, 0, (len + 4095) & ~4095ull, 3 /* rw */, 0x22 /* private|anon */, -1, 0);
    if ((long)buf < 0 && (long)buf > -4096) return;
    memcpy(buf, &r, sizeof(r));
    memcpy(buf + sizeof(r), __start___llvm_prf_cnts, ncnt);
    memcpy(buf + sizeof(r) + ncnt, __start___llvm_prf_bits, nbits);
    long fd = __sc3(SYS_open, (long)"/dev/cov", 1 /* O_WRONLY */, 0);
    if (fd < 0) return;
    __sc3(SYS_write, fd, (long)buf, len);
    __sc1(SYS_close, fd);
}

#else

void __cov_flush(void) {}

#endif
