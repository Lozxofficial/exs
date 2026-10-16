/* A small unit test harness for the host-side tests (tests/unit/unit.mk).
 *
 * Every test names the low-level requirements it verifies, so tools/trace.py
 * can join requirements, tests and results:
 *
 *   TEST(strlen_counts_bytes, "LLR-LIBC-STR-001") {
 *       CHECK_EQ(exs_strlen("abc"), 3);
 *   }
 *
 * The runner writes each test's outcome to the JSON file named on its
 * command line. */
#ifndef CHECK_H
#define CHECK_H

#include <stdio.h>
#include <string.h>

struct test {
    const char *name, *reqs, *file;
    int line;
    void (*fn)(void);
    struct test *next;
};

void check_register(struct test *t);
void check_fail(const char *file, int line, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#define TEST(name, reqs)                                                    \
    static void test_##name(void);                                          \
    static struct test test_rec_##name = {#name, reqs, __FILE__, __LINE__, \
                                          test_##name, 0};                  \
    __attribute__((constructor)) static void test_reg_##name(void) {       \
        check_register(&test_rec_##name);                                   \
    }                                                                       \
    static void test_##name(void)

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) check_fail(__FILE__, __LINE__, "CHECK(%s) failed", #cond);   \
    } while (0)

#define CHECK_EQ(a, b)                                                                            \
    do {                                                                                          \
        long long a_ = (long long)(a), b_ = (long long)(b);                                       \
        if (a_ != b_) check_fail(__FILE__, __LINE__, "%s == %s: %lld != %lld", #a, #b, a_, b_);   \
    } while (0)

#define CHECK_STR(a, b)                                                                           \
    do {                                                                                          \
        const char *a_ = (a), *b_ = (b);                                                          \
        if (!a_ || !b_ || strcmp(a_, b_))                                                         \
            check_fail(__FILE__, __LINE__, "%s == %s: \"%s\" != \"%s\"", #a, #b, a_ ? a_ : "(null)", \
                       b_ ? b_ : "(null)");                                                       \
    } while (0)

#define CHECK_MEM(a, b, n) CHECK(memcmp((a), (b), (n)) == 0)

#endif
