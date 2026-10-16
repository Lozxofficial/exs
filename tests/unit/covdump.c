/* Writes the runner's coverage counters to unit.profraw when it exits. */
#include <stdio.h>
#include "covprof.h"

static void put(const void *data, size_t len, void *f) { fwrite(data, 1, len, f); }

__attribute__((destructor)) static void dump(void) {
    FILE *f = fopen("unit.profraw", "wb");
    if (!f) return;
    covprof_write(put, f);
    fclose(f);
}
