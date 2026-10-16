/* libc/src/stdlib.c: number conversion, sorting, random numbers, environment. */
#include <limits.h>
#include "check.h"
#include "exs.h"

TEST(integer_parse_bases, "LLR-LIBC-CONV-001") {
    char *end;
    CHECK_EQ(exs_strtol("  -42xyz", &end, 10), -42);
    CHECK_STR(end, "xyz");
    CHECK_EQ(exs_strtol("+17", 0, 10), 17);
    CHECK_EQ(exs_strtol("0x1F", 0, 16), 31);
    CHECK_EQ(exs_strtol("0x1F", 0, 0), 31);
    CHECK_EQ(exs_strtol("017", 0, 0), 15);
    CHECK_EQ(exs_strtol("0", &end, 0), 0);
    CHECK_STR(end, "");
    CHECK_EQ(exs_strtol("zz", 0, 36), 35 * 36 + 35);
    CHECK_EQ(exs_strtol("101", 0, 2), 5);
    CHECK_EQ(exs_strtoul("ff", 0, 16), 255);
    CHECK_EQ(exs_atoi("  123abc"), 123);
}

TEST(integer_parse_no_digits, "LLR-LIBC-CONV-002") {
    char *end;
    const char *s = "  +xyz";
    CHECK_EQ(exs_strtol(s, &end, 10), 0);
    CHECK(end == s);
    s = "0x";
    exs_strtol(s, &end, 16); /* "0x" with no hex digit parses the 0 */
    CHECK(end == s + 1);
    CHECK_EQ(exs_strtol("", &end, 10), 0);
}

TEST(integer_parse_overflow, "LLR-LIBC-CONV-003") {
    char *end;
    exs_errno = 0;
    CHECK_EQ(exs_strtoll("9223372036854775807", 0, 10), LLONG_MAX);
    CHECK_EQ(exs_errno, 0);
    CHECK_EQ(exs_strtoll("-9223372036854775808", 0, 10), LLONG_MIN);
    CHECK_EQ(exs_errno, 0);
    CHECK_EQ(exs_strtoll("9223372036854775808", 0, 10), LLONG_MAX);
    CHECK_EQ(exs_errno, 34); /* ERANGE */
    exs_errno = 0;
    CHECK_EQ(exs_strtoll("-9223372036854775809", &end, 10), LLONG_MIN);
    CHECK_EQ(exs_errno, 34);
    CHECK_STR(end, "");
    exs_errno = 0;
    CHECK(exs_strtoull("99999999999999999999999", 0, 10) == ULLONG_MAX);
    CHECK_EQ(exs_errno, 34);
    exs_errno = 0;
    CHECK(exs_strtoull("18446744073709551615", 0, 10) == ULLONG_MAX);
    CHECK_EQ(exs_errno, 0);
    CHECK(exs_strtoull("-1", 0, 10) == ULLONG_MAX); /* negation, as C requires */
}

TEST(float_parse, "LLR-LIBC-CONV-004") {
    char *end;
    CHECK(exs_strtod("3.25", 0) == 3.25);
    CHECK(exs_strtod("-0.5e2", 0) == -50.0);
    CHECK(exs_strtod("1e-3", 0) == 0.001);
    CHECK(exs_strtod("  .5x", &end) == 0.5);
    CHECK_STR(end, "x");
    CHECK(exs_strtod("12e", &end) == 12.0); /* exponent without digits is not consumed */
    CHECK_STR(end, "e");
    CHECK(exs_strtod("123456789012345678901234", 0) == 123456789012345678901234.0);
    CHECK(exs_strtod("0.1", 0) == 0.1);
    CHECK(exs_strtod("inf", 0) == __builtin_inf());
    CHECK(exs_strtod("-Infinity", &end) == -__builtin_inf());
    CHECK_STR(end, "");
    double n = exs_strtod("nan", &end);
    CHECK(n != n);
    const char *s = "abc";
    CHECK(exs_strtod(s, &end) == 0 && end == s);
}

TEST(float_parse_range, "LLR-LIBC-CONV-005") {
    exs_errno = 0;
    CHECK(exs_strtod("1e400", 0) == __builtin_inf());
    CHECK_EQ(exs_errno, 34);
    exs_errno = 0;
    CHECK(exs_strtod("1e-99999", 0) == 0);
    CHECK_EQ(exs_errno, 34);
}

TEST(absolute_values, "LLR-LIBC-CONV-006") {
    CHECK_EQ(exs_abs(-5), 5);
    CHECK_EQ(exs_abs(5), 5);
    CHECK_EQ(exs_llabs(-5000000000LL), 5000000000LL);
}

static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

TEST(qsort_orders, "LLR-LIBC-SORT-001") {
    /* sizes around the insertion-sort cut-over, sorted, reversed, equal, random */
    static int v[2000];
    for (int n = 0; n < 2000; n = n < 20 ? n + 1 : n * 3) {
        for (int kind = 0; kind < 4; kind++) {
            exs_srand(n * 7 + kind);
            for (int i = 0; i < n; i++)
                v[i] = kind == 0 ? i : kind == 1 ? n - i : kind == 2 ? 7 : exs_rand() % 50;
            exs_qsort(v, n, sizeof(int), cmp_int);
            for (int i = 1; i < n; i++) CHECK(v[i - 1] <= v[i]);
        }
    }
}

struct rec {
    char key[3];
    int val;
};

static int cmp_rec(const void *a, const void *b) {
    return exs_strcmp(((const struct rec *)a)->key, ((const struct rec *)b)->key);
}

TEST(qsort_odd_element_size, "LLR-LIBC-SORT-001") {
    struct rec r[12];
    for (int i = 0; i < 12; i++) {
        r[i].key[0] = 'a' + (i * 5) % 12;
        r[i].key[1] = 0;
        r[i].val = i;
    }
    exs_qsort(r, 12, sizeof(struct rec), cmp_rec);
    for (int i = 0; i < 12; i++) CHECK_EQ(r[i].key[0], 'a' + i);
}

TEST(bsearch_finds, "LLR-LIBC-SORT-002") {
    int v[100];
    for (int i = 0; i < 100; i++) v[i] = i * 2;
    for (int k = -1; k < 201; k++) {
        int *p = exs_bsearch(&k, v, 100, sizeof(int), cmp_int);
        if (k >= 0 && k % 2 == 0 && k < 200) {
            CHECK(p && *p == k);
        } else {
            CHECK(p == 0);
        }
    }
    int k = 3;
    CHECK(exs_bsearch(&k, v, 0, sizeof(int), cmp_int) == 0);
}

TEST(rand_repeatable, "LLR-LIBC-SORT-003") {
    exs_srand(1);
    int a = exs_rand(), b = exs_rand();
    exs_srand(1);
    CHECK_EQ(exs_rand(), a);
    CHECK_EQ(exs_rand(), b);
    for (int i = 0; i < 1000; i++) {
        int r = exs_rand();
        CHECK(r >= 0 && r <= 0x7fffffff);
    }
}

TEST(environment_set_get_unset, "LLR-LIBC-ENV-001") {
    CHECK_STR(exs_getenv("HOME"), "/");
    CHECK(exs_getenv("HOM") == 0);
    CHECK(exs_getenv("NOPE") == 0);
    CHECK_EQ(exs_setenv("GREETING", "hi", 1), 0);
    CHECK_STR(exs_getenv("GREETING"), "hi");
    CHECK_EQ(exs_setenv("GREETING", "ignored", 0), 0);
    CHECK_STR(exs_getenv("GREETING"), "hi");
    CHECK_EQ(exs_setenv("GREETING", "hello", 1), 0);
    CHECK_STR(exs_getenv("GREETING"), "hello");
    char s[] = "PUT=yes";
    CHECK_EQ(exs_putenv(s), 0);
    CHECK_STR(exs_getenv("PUT"), "yes");
    for (int i = 0; i < 40; i++) { /* grows the table */
        char name[16];
        exs_snprintf(name, sizeof name, "V%d", i);
        CHECK_EQ(exs_setenv(name, "x", 1), 0);
    }
    CHECK_STR(exs_getenv("V39"), "x");
    CHECK_STR(exs_getenv("HOME"), "/");
    CHECK_EQ(exs_unsetenv("GREETING"), 0);
    CHECK(exs_getenv("GREETING") == 0);
    CHECK_EQ(exs_unsetenv("NEVER_SET"), 0);
    CHECK_EQ(exs_clearenv(), 0);
    CHECK(exs_getenv("HOME") == 0);
}

TEST(environment_rejects_bad_names, "LLR-LIBC-ENV-002") {
    exs_errno = 0;
    CHECK_EQ(exs_setenv("", "x", 1), -1);
    CHECK_EQ(exs_errno, 22); /* EINVAL */
    CHECK_EQ(exs_setenv("A=B", "x", 1), -1);
    CHECK_EQ(exs_setenv(0, "x", 1), -1);
    char noeq[] = "NOEQUALS";
    CHECK_EQ(exs_putenv(noeq), -1);
    char empty[] = "=x";
    CHECK_EQ(exs_putenv(empty), -1);
}

TEST(realpath_absolute, "LLR-LIBC-ENV-003") {
    char out[1024];
    unit_stat_ok = 0;
    CHECK(exs_realpath("/missing", out) == 0); /* must exist */
    unit_stat_ok = 1;
    CHECK_STR(exs_realpath("/a/./b/../c//d/", out), "/a/c/d");
    CHECK_STR(exs_realpath("/..", out), "/");
    CHECK_STR(exs_realpath("/", out), "/");
    /* a relative path needs the current directory, which the host stub can't give */
    CHECK(exs_realpath("rel", out) == 0);
    char *m = exs_realpath("/x/y/..", 0);
    CHECK_STR(m, "/x");
    exs_free(m);
    unit_stat_ok = 0;
}
