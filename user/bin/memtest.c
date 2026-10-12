// memtest [MiB]: allocates, fills and checks memory (exercises brk and paging)
#include "../lib/ulib.h"

int main(int argc, char **argv) {
    long mib = argc > 1 ? atol(argv[1]) : 16;
    uint64_t n = (uint64_t)mib << 20;
    uint8_t *p = malloc(n);
    if (!p) {
        printf("malloc(%ld MiB) failed\n", mib);
        return 1;
    }
    for (uint64_t i = 0; i < n; i++) p[i] = (uint8_t)(i * 7);
    for (uint64_t i = 0; i < n; i++)
        if (p[i] != (uint8_t)(i * 7)) {
            printf("mismatch at %lu\n", i);
            return 1;
        }
    printf("memtest: %ld MiB ok\n", mib);
    return 0;
}
