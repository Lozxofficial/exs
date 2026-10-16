/* libc/src/printf.c and libc/src/scanf.c: formatted output and input. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include "check.h"
#include "exs.h"

#define FMT(expect, ...)                                     \
    do {                                                     \
        char b_[256];                                        \
        int n_ = exs_snprintf(b_, sizeof b_, __VA_ARGS__);   \
        CHECK_STR(b_, expect);                               \
        CHECK_EQ(n_, (int)strlen(expect));                   \
    } while (0)

TEST(integers_match_host_printf, "LLR-LIBC-FMT-001") {
    /* every flag, width and precision combination against the host's printf */
    static const char *flags[] = {"", "-", "+", " ", "0", "#", "-+", "0+", "#0", "- "};
    static const char *widths[] = {"", "1", "8", "20"};
    static const char *precs[] = {"", ".0", ".1", ".5", ".12"};
    static const char convs[] = "dixXou";
    static const long long values[] = {0, 1, -1, 42, -42, 255, 65535, INT_MAX, INT_MIN, 123456789};
    char fmt[32], want[128], got[128];
    for (unsigned f = 0; f < sizeof flags / sizeof *flags; f++)
        for (unsigned w = 0; w < sizeof widths / sizeof *widths; w++)
            for (unsigned p = 0; p < sizeof precs / sizeof *precs; p++)
                for (const char *c = convs; *c; c++) {
                    if ((*c == 'd' || *c == 'i') && strchr(flags[f], '#')) continue; /* undefined */
                    snprintf(fmt, sizeof fmt, "%%%s%s%s%c", flags[f], widths[w], precs[p], *c);
                    for (unsigned v = 0; v < sizeof values / sizeof *values; v++) {
                        int wn = snprintf(want, sizeof want, fmt, (int)values[v]);
                        int gn = exs_snprintf(got, sizeof got, fmt, (int)values[v]);
                        if (strcmp(want, got) || wn != gn)
                            check_fail(__FILE__, __LINE__, "format %s value %lld: host \"%s\", exs \"%s\"", fmt,
                                       values[v], want, got);
                    }
                }
}

TEST(integer_sizes, "LLR-LIBC-FMT-001") {
    FMT("-1 255 65535", "%hhd %hhu %hu", 255, 255, -1);
    FMT("-32768", "%hd", 32768);
    FMT("9223372036854775807 -9223372036854775808", "%lld %lld", LLONG_MAX, LLONG_MIN);
    FMT("18446744073709551615", "%llu", ULLONG_MAX);
    FMT("ffffffffffffffff", "%lx", -1L);
    FMT("123 456", "%zu %jd", (size_t)123, (long long)456);
    FMT("101", "%b", 5);
}

TEST(strings_chars_pointers, "LLR-LIBC-FMT-002") {
    FMT("[hello]", "[%s]", "hello");
    FMT("[   hi]", "[%5s]", "hi");
    FMT("[hi   ]", "[%-5s]", "hi");
    FMT("[hel]", "[%.3s]", "hello");
    FMT("[  hel]", "[%*.*s]", 5, 3, "hello");
    FMT("[hi   ]", "[%*s]", -5, "hi");
    FMT("(null)", "%s", (char *)0);
    FMT("[x]", "[%c]", 'x');
    FMT("[  x]", "[%3c]", 'x');
    FMT("0x1234", "%p", (void *)0x1234);
    FMT("100%", "100%%");
    FMT("%y", "%y");
    FMT("end", "end%");
    int n = 0;
    FMT("abc", "abc%n", &n);
    CHECK_EQ(n, 3);
}

TEST(floats_fixed_and_exponent, "LLR-LIBC-FMT-003") {
    FMT("3.141593", "%f", 3.14159265);
    FMT("3.14", "%.2f", 3.14159);
    FMT("3", "%.0f", 3.14);
    FMT("3.", "%#.0f", 3.14);
    FMT("-0.500", "%.3f", -0.5);
    FMT("  1.50", "%6.2f", 1.5);
    FMT("001.50", "%06.2f", 1.5);
    FMT("+1.5", "%+.1f", 1.5);
    FMT("1.000000e+00", "%e", 1.0);
    FMT("1.234568e+05", "%e", 123456.789);
    FMT("1.23E-05", "%.2E", 0.0000123);
    FMT("0.000000e+00", "%e", 0.0);
    FMT("1e+100", "%.0e", 1e100);
    FMT("100000", "%g", 100000.0);
    FMT("1e+06", "%g", 1000000.0);
    FMT("0.0001", "%g", 0.0001);
    FMT("1e-05", "%g", 0.00001);
    FMT("0.333333", "%g", 1.0 / 3);
    FMT("2.5", "%g", 2.5);
    FMT("1000000.000000", "%f", 1e6);
    FMT("0.000", "%.3f", 0.0001);
    FMT("10.0", "%.1f", 9.96);
    FMT("1.0e+01", "%.1e", 9.96);
}

TEST(floats_match_host_printf, "LLR-LIBC-FMT-003") {
    /* values with no exact ties at these precisions, against the host */
    static const double values[] = {0.1, 0.3, 2.0 / 3, 1234.5678, 1e-7, 1e15, 299792.458, -77.7};
    static const char *fmts[] = {"%f", "%.1f", "%.4f", "%e", "%.3e", "%g", "%.3g", "%.10g", "%12.3f", "%-12.2e|"};
    char want[128], got[128];
    for (unsigned i = 0; i < sizeof values / sizeof *values; i++)
        for (unsigned j = 0; j < sizeof fmts / sizeof *fmts; j++) {
            snprintf(want, sizeof want, fmts[j], values[i]);
            exs_snprintf(got, sizeof got, fmts[j], values[i]);
            if (strcmp(want, got))
                check_fail(__FILE__, __LINE__, "format %s value %.17g: host \"%s\", exs \"%s\"", fmts[j], values[i],
                           want, got);
        }
}

TEST(floats_seventeen_digits, "LLR-LIBC-FMT-003") {
    /* 17 significant digits identify any double; beyond that exs's digits are
     * not exact (cert/problem-reports.md PR-007) */
    static const double values[] = {6.02214076e23, 1.7976931348623157e308, 4.9406564584124654e-324, 0.1, 1.0 / 3};
    char want[64], got[64];
    for (unsigned i = 0; i < sizeof values / sizeof *values; i++) {
        snprintf(want, sizeof want, "%.16e", values[i]);
        exs_snprintf(got, sizeof got, "%.16e", values[i]);
        if (strcmp(want, got)) check_fail(__FILE__, __LINE__, "%%.16e: host \"%s\", exs \"%s\"", want, got);
    }
}

TEST(floats_special_values, "LLR-LIBC-FMT-004") {
    FMT("inf -inf", "%f %f", __builtin_inf(), -__builtin_inf());
    FMT("INF", "%F", __builtin_inf());
    FMT("nan", "%f", __builtin_nan(""));
    FMT("  inf", "%5f", __builtin_inf());
    FMT("-0.000000", "%f", -0.0);
}

TEST(output_truncates_safely, "LLR-LIBC-FMT-005") {
    char b[8];
    exs_memset(b, 'z', sizeof b);
    CHECK_EQ(exs_snprintf(b, 4, "%s", "abcdef"), 6);
    CHECK_STR(b, "abc");
    CHECK_EQ(b[4], 'z');
    CHECK_EQ(exs_snprintf(b, 1, "%d", 12345), 5);
    CHECK_EQ(b[0], 0);
    CHECK_EQ(exs_snprintf(0, 0, "%d-%s", 7, "seven"), 7);
    char big[600];
    CHECK_EQ(exs_snprintf(big, sizeof big, "%500d|", 1), 501);
    CHECK_EQ(big[499], '1');
    char *a = 0;
    CHECK_EQ(exs_asprintf(&a, "%s=%d", "x", 10), 4);
    CHECK_STR(a, "x=10");
    exs_free(a);
}

TEST(scan_integers, "LLR-LIBC-SCAN-001") {
    int a = 0, b = 0, c = 0;
    long l = 0;
    CHECK_EQ(exs_sscanf("  12 -34 0x1f", "%d %d %i", &a, &b, &c), 3);
    CHECK_EQ(a, 12);
    CHECK_EQ(b, -34);
    CHECK_EQ(c, 31);
    unsigned u = 0, x = 0, o = 0;
    CHECK_EQ(exs_sscanf("42 ff 17", "%u %x %o", &u, &x, &o), 3);
    CHECK_EQ(u, 42);
    CHECK_EQ(x, 255);
    CHECK_EQ(o, 15);
    CHECK_EQ(exs_sscanf("123456", "%3d%ld", &a, &l), 2);
    CHECK_EQ(a, 123);
    CHECK_EQ(l, 456);
    short h = 0;
    signed char hh = 0;
    CHECK_EQ(exs_sscanf("-7 9", "%hd %hhd", &h, &hh), 2);
    CHECK_EQ(h, -7);
    CHECK_EQ(hh, 9);
    int n = 0;
    CHECK_EQ(exs_sscanf("5 6", "%*d %d%n", &a, &n), 1);
    CHECK_EQ(a, 6);
    CHECK_EQ(n, 3);
}

TEST(scan_floats, "LLR-LIBC-SCAN-001") {
    float f = 0;
    double d = 0;
    CHECK_EQ(exs_sscanf("1.5 -2.5e-3", "%f %lf", &f, &d), 2);
    CHECK(f == 1.5f);
    CHECK(d == -2.5e-3);
    CHECK_EQ(exs_sscanf("3e+2x", "%lf", &d), 1);
    CHECK(d == 300.0);
}

TEST(scan_strings_and_sets, "LLR-LIBC-SCAN-002") {
    char s[32], t[32], c[4] = {0};
    CHECK_EQ(exs_sscanf("hello world", "%s %s", s, t), 2);
    CHECK_STR(s, "hello");
    CHECK_STR(t, "world");
    CHECK_EQ(exs_sscanf("abcdef", "%3s", s), 1);
    CHECK_STR(s, "abc");
    CHECK_EQ(exs_sscanf("key=value", "%[a-z]=%[^\n]", s, t), 2);
    CHECK_STR(s, "key");
    CHECK_STR(t, "value");
    CHECK_EQ(exs_sscanf("]]x", "%[]]", s), 1);
    CHECK_STR(s, "]]");
    CHECK_EQ(exs_sscanf(" xy", "%2c", c), 1);
    CHECK_STR(c, " x");
    CHECK_EQ(exs_sscanf("50%", "%d%%", &(int){0}), 1);
}

TEST(scan_mismatch_and_end, "LLR-LIBC-SCAN-003") {
    int a = 0, b = 0;
    CHECK_EQ(exs_sscanf("", "%d", &a), -1);
    CHECK_EQ(exs_sscanf("   ", "%d", &a), -1);
    CHECK_EQ(exs_sscanf("abc", "%d", &a), 0);
    CHECK_EQ(exs_sscanf("7 abc", "%d %d", &a, &b), 1);
    CHECK_EQ(a, 7);
    CHECK_EQ(exs_sscanf("7,8", "%d;%d", &a, &b), 1);
    CHECK_EQ(exs_sscanf("x", "y"), 0);
    CHECK_EQ(exs_sscanf("", "y"), -1);
    char s[8];
    CHECK_EQ(exs_sscanf("", "%s", s), -1);
    CHECK_EQ(exs_sscanf("1.x", "%d.%s", &a, s), 2);
}
