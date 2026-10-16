/* Coverage profiles for code built with -fprofile-instr-generate.
 *
 * The compiler places counters, MC/DC bitmaps, per-function records and
 * function names in the __llvm_prf_* sections. covprof_write() serialises
 * them in LLVM's raw profile format (version 9, as LLVM 18 writes it), so
 * `llvm-profdata merge` reads the result exactly as if compiler-rt had
 * written it. It needs no C library, so the kernel uses it too.
 *
 * Used only by the coverage build (make COVERAGE=1); see cert/README.md. */
#ifndef COVPROF_H
#define COVPROF_H

#include <stddef.h>

/* Calls emit() with consecutive pieces of the raw profile; returns its size. */
size_t covprof_write(void (*emit)(const void *data, size_t len, void *arg), void *arg);

/* Sets every counter and bitmap byte back to zero. */
void covprof_reset(void);

#endif
