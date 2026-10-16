/* libc/src/math.c, libc/src/time.c and kernel/lib/lib.c. */
#include <math.h>
#include "check.h"
#include "exs.h"

static int near(double a, double b) { return fabs(a - b) <= 1e-12 * (fabs(b) > 1 ? fabs(b) : 1); }

TEST(math_rounding, "LLR-LIBC-MATH-001") {
    CHECK(exs_trunc(2.7) == 2.0 && exs_trunc(-2.7) == -2.0);
    CHECK(exs_floor(2.7) == 2.0 && exs_floor(-2.2) == -3.0 && exs_floor(5.0) == 5.0);
    CHECK(exs_ceil(2.2) == 3.0 && exs_ceil(-2.7) == -2.0 && exs_ceil(5.0) == 5.0);
    CHECK(exs_trunc(1e300) == 1e300);
    CHECK(exs_floor(-0.5) == -1.0);
    double ip;
    CHECK(exs_modf(3.25, &ip) == 0.25 && ip == 3.0);
    CHECK(exs_fmod(7.5, 2.0) == 1.5);
    CHECK(exs_fmod(-7.5, 2.0) == -1.5);
    int e;
    CHECK(exs_frexp(8.0, &e) == 0.5 && e == 4);
    CHECK(exs_ldexp(0.5, 4) == 8.0);
}

TEST(math_functions_match_host, "LLR-LIBC-MATH-002") {
    static const double xs[] = {0.001, 0.5, 1.0, 2.0, 3.14159, 10.0, 123.456, 1e10};
    for (unsigned i = 0; i < sizeof xs / sizeof *xs; i++) {
        double x = xs[i];
        CHECK(near(exs_sqrt(x), sqrt(x)));
        CHECK(near(exs_log(x), log(x)));
        CHECK(near(exs_log2(x), log2(x)));
        CHECK(near(exs_log10(x), log10(x)));
        if (x < 1e3) { /* x87 fsin/fcos lose accuracy for large arguments (PR-008) */
            CHECK(fabs(exs_sin(x) - sin(x)) < 1e-12);
            CHECK(fabs(exs_cos(x) - cos(x)) < 1e-12);
        }
        CHECK(near(exs_atan2(x, 1.5), atan2(x, 1.5)));
        CHECK(near(exs_hypot(x, 3.0), hypot(x, 3.0)));
        if (x < 700) CHECK(near(exs_exp(x), exp(x)));
        CHECK(near(exs_pow(x, 1.5), pow(x, 1.5)));
    }
    CHECK(exs_pow(2.0, 10.0) == 1024.0);
    CHECK(exs_pow(-2.0, 3.0) == -8.0);
    CHECK(exs_pow(0.0, 0.0) == 1.0);
    CHECK(near(exs_pow(2.0, -2.0), 0.25));
}

TEST(math_domain_edges, "LLR-LIBC-MATH-003") {
    CHECK(isnan(exs_sqrt(-1.0)));
    CHECK(isinf(exs_log(0.0)) && exs_log(0.0) < 0);
    CHECK(isnan(exs_log(-1.0)));
    CHECK(exs_exp(-1000.0) == 0.0);
    CHECK(isinf(exs_exp(1000.0)));
    CHECK(isnan(exs_pow(-2.0, 0.5)));
}

TEST(calendar_conversion, "LLR-LIBC-TIME-001") {
    struct exs_tm tm;
    long t = 0;
    exs_gmtime_r(&t, &tm);
    CHECK(tm.tm_year == 70 && tm.tm_mon == 0 && tm.tm_mday == 1 && tm.tm_wday == 4 && tm.tm_yday == 0);
    t = 951782400; /* 2000-02-29, a leap day */
    exs_gmtime_r(&t, &tm);
    CHECK(tm.tm_year == 100 && tm.tm_mon == 1 && tm.tm_mday == 29 && tm.tm_wday == 2 && tm.tm_yday == 59);
    t = 1792154096; /* 2026-10-16 12:34:56 */
    exs_gmtime_r(&t, &tm);
    CHECK(tm.tm_year == 126 && tm.tm_mon == 9 && tm.tm_mday == 16);
    CHECK(tm.tm_hour == 12 && tm.tm_min == 34 && tm.tm_sec == 56);
    CHECK_EQ(exs_timegm(&tm), 1792154096);
    t = -86400; /* before the epoch */
    exs_gmtime_r(&t, &tm);
    CHECK(tm.tm_year == 69 && tm.tm_mon == 11 && tm.tm_mday == 31);
    /* every day for 400 years round-trips */
    for (long d = -36524; d < 146097 - 36524; d += 1) {
        long s = d * 86400 + 3661;
        exs_gmtime_r(&s, &tm);
        if (exs_timegm(&tm) != s) check_fail(__FILE__, __LINE__, "day %ld does not round-trip", d);
    }
    /* timegm normalises out-of-range fields */
    struct exs_tm n = {.tm_year = 126, .tm_mon = 12, .tm_mday = 1};
    CHECK_EQ(exs_timegm(&n), 1798761600); /* 2027-01-01 */
    CHECK_EQ(exs_time(0), 1792154096);
}

TEST(strftime_formats, "LLR-LIBC-TIME-002") {
    struct exs_tm tm;
    long t = 1792154096;
    exs_gmtime_r(&t, &tm);
    char b[128];
    CHECK_EQ(exs_strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &tm), 19);
    CHECK_STR(b, "2026-10-16 12:34:56");
    exs_strftime(b, sizeof b, "%a %b %e %j %%", &tm);
    CHECK_STR(b, "Fri Oct 16 289 %");
    CHECK_EQ(exs_strftime(b, 5, "%Y-%m-%d", &tm), 0); /* does not fit */
}

TEST(kernel_memory_and_strings, "LLR-KLIB-001") {
    char a[32], b[32];
    CHECK(kexs_memset(a, 'q', 10) == a);
    CHECK(kexs_memcpy(b, a, 10) == b);
    CHECK_EQ(kexs_memcmp(a, b, 10), 0);
    b[9] = 'r';
    CHECK(kexs_memcmp(a, b, 10) < 0);
    CHECK(kexs_memcmp("\x80", "\x7f", 1) > 0);
    char m[16] = "0123456789";
    kexs_memmove(m + 1, m, 9);
    CHECK_MEM(m, "0012345678", 10);
    kexs_memmove(m, m + 1, 9);
    CHECK_MEM(m, "0123456788", 10);
    CHECK_EQ(kexs_strlen("kernel"), 6);
    CHECK_EQ(kexs_strcmp("a", "a"), 0);
    CHECK(kexs_strcmp("a", "b") < 0);
    CHECK(kexs_strcmp("ab", "a") > 0);
    CHECK_EQ(kexs_strncmp("abcd", "abce", 3), 0);
    CHECK(kexs_strncmp("abcd", "abce", 4) < 0);
    CHECK_EQ(kexs_strncmp("ab", "ab", 9), 0);
    const char *s = "dev/sda";
    CHECK(kexs_strchr(s, '/') == s + 3);
    CHECK(kexs_strchr(s, 'z') == 0);
    CHECK(kexs_strchr(s, 0) == s + 7);
}
