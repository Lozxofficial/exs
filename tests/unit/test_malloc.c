/* libc/src/malloc.c: the heap. */
#include <stdint.h>
#include "check.h"
#include "exs.h"

TEST(malloc_alignment_and_use, "LLR-LIBC-MEM-001") {
    void *p[200];
    for (int i = 0; i < 200; i++) {
        size_t n = (size_t)i * 37 + 1;
        p[i] = exs_malloc(n);
        CHECK(p[i] != 0);
        CHECK_EQ((uintptr_t)p[i] % 16, 0);
        exs_memset(p[i], i, n);
    }
    for (int i = 0; i < 200; i++) {
        unsigned char *b = p[i];
        size_t n = (size_t)i * 37 + 1;
        CHECK(b[0] == (unsigned char)i && b[n - 1] == (unsigned char)i); /* nothing overlapped */
    }
    for (int i = 0; i < 200; i += 2) exs_free(p[i]);
    for (int i = 1; i < 200; i += 2) exs_free(p[i]);
    exs_free(0);
    void *z = exs_malloc(0);
    CHECK(z != 0);
    exs_free(z);
}

TEST(free_blocks_are_merged, "LLR-LIBC-MEM-002") {
    /* blocks carved one after another from fresh memory are neighbours; freeing
     * them merges them into one free block (its header records the size) */
    void *a = exs_malloc(1000), *b = exs_malloc(1000), *c = exs_malloc(1000), *guard = exs_malloc(16);
    CHECK((char *)b == (char *)a + 1024 && (char *)c == (char *)b + 1024);
    exs_free(a);
    exs_free(c);
    exs_free(b);
    size_t merged = ((size_t *)a)[-1] & ~(size_t)15;
    CHECK(merged >= 3 * 1024);
    void *again = exs_malloc(2900); /* the merged block is used for a bigger request */
    CHECK(again != 0);
    exs_free(again);
    exs_free(guard);
}

TEST(calloc_zeroes_and_checks_overflow, "LLR-LIBC-MEM-003") {
    unsigned char *p = exs_malloc(4096);
    exs_memset(p, 0xAA, 4096);
    exs_free(p);
    p = exs_calloc(512, 8);
    CHECK(p != 0);
    for (int i = 0; i < 4096; i++) CHECK_EQ(p[i], 0);
    exs_free(p);
    exs_errno = 0;
    CHECK(exs_calloc(SIZE_MAX / 2, 4) == 0);
    CHECK_EQ(exs_errno, 12);
    CHECK(exs_reallocarray(0, SIZE_MAX / 2, 4) == 0);
}

TEST(realloc_keeps_contents, "LLR-LIBC-MEM-004") {
    char *p = exs_realloc(0, 10);
    CHECK(p != 0);
    exs_memcpy(p, "123456789", 10);
    for (size_t n = 20; n < 1 << 20; n *= 3) { /* through the mmap threshold */
        p = exs_realloc(p, n);
        CHECK(p != 0);
        CHECK_STR(p, "123456789");
    }
    p = exs_realloc(p, 5);
    CHECK_MEM(p, "12345", 5);
    p = exs_realloc(p, 0);
    exs_free(p);
}

TEST(large_blocks_use_mmap, "LLR-LIBC-MEM-005") {
    char *p = exs_malloc(4 << 20);
    CHECK(p != 0);
    p[0] = 1;
    p[(4 << 20) - 1] = 2;
    exs_free(p);
    unit_mmap_fail = 1;
    exs_errno = 0;
    CHECK(exs_malloc(8 << 20) == 0);
    CHECK_EQ(exs_errno, 12);
    unit_mmap_fail = 0;
}

TEST(aligned_allocation, "LLR-LIBC-MEM-006") {
    for (size_t align = 16; align <= 8192; align *= 2) {
        void *p = exs_aligned_alloc(align, 100);
        CHECK(p != 0);
        CHECK_EQ((uintptr_t)p % align, 0);
        exs_memset(p, 1, 100);
        exs_free(p);
    }
    void *q = 0;
    CHECK_EQ(exs_posix_memalign(&q, 64, 10), 0);
    CHECK_EQ((uintptr_t)q % 64, 0);
    exs_free(q);
    CHECK_EQ(exs_posix_memalign(&q, 24, 10), 22); /* not a power of two */
}

TEST(heap_exhaustion_reported, "LLR-LIBC-MEM-007") {
    size_t old = unit_sbrk_limit;
    unit_sbrk_limit = 0; /* brk can't grow; small blocks come from what is free */
    exs_errno = 0;
    void *p[64];
    int got = 0;
    for (int i = 0; i < 64; i++) {
        p[i] = exs_malloc(200000);
        if (!p[i]) break;
        got++;
    }
    CHECK(got < 64);
    CHECK_EQ(exs_errno, 12);
    for (int i = 0; i < got; i++) exs_free(p[i]);
    unit_sbrk_limit = old;
    void *ok = exs_malloc(200000);
    CHECK(ok != 0);
    exs_free(ok);
}
