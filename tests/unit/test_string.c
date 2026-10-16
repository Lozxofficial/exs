/* libc/src/string.c: memory and string functions, ctype, messages. */
#include "check.h"
#include "exs.h"

TEST(mem_copy_set_compare, "LLR-LIBC-STR-001") {
    char a[16] = "abcdefghij", b[16];
    CHECK(exs_memcpy(b, a, 11) == b);
    CHECK_STR(b, "abcdefghij");
    CHECK(exs_memset(b, 'x', 3) == b);
    CHECK_STR(b, "xxxdefghij");
    CHECK_EQ(exs_memcmp(a, b, 0), 0);
    CHECK(exs_memcmp(a, b, 3) < 0);
    CHECK(exs_memcmp("\xff", "\x01", 1) > 0); /* bytes compare as unsigned */
    CHECK_EQ(exs_memcmp(a + 3, b + 3, 7), 0);
}

TEST(memmove_overlaps, "LLR-LIBC-STR-002") {
    char s[16] = "0123456789";
    exs_memmove(s + 2, s, 8); /* forward overlap */
    CHECK_STR(s, "0101234567");
    char t[16] = "0123456789";
    exs_memmove(t, t + 2, 9); /* backward overlap, with the terminator */
    CHECK_STR(t, "23456789");
    CHECK(exs_memmove(t, t, 5) == t);
}

TEST(mem_search, "LLR-LIBC-STR-003") {
    const char *s = "abcabc";
    CHECK(exs_memchr(s, 'c', 6) == s + 2);
    CHECK(exs_memchr(s, 'z', 6) == 0);
    CHECK(exs_memchr(s, 'a', 0) == 0);
    CHECK(exs_memrchr(s, 'a', 6) == s + 3);
    CHECK(exs_memrchr(s, 'z', 6) == 0);
    CHECK(exs_memmem(s, 6, "cab", 3) == s + 2);
    CHECK(exs_memmem(s, 6, "", 0) == s);
    CHECK(exs_memmem(s, 6, "abcabcd", 7) == 0);
    CHECK(exs_memmem(s, 6, "bd", 2) == 0);
}

TEST(string_length, "LLR-LIBC-STR-004") {
    CHECK_EQ(exs_strlen(""), 0);
    CHECK_EQ(exs_strlen("hello"), 5);
    CHECK_EQ(exs_strnlen("hello", 3), 3);
    CHECK_EQ(exs_strnlen("hi", 10), 2);
    CHECK_EQ(exs_strnlen("hi", 0), 0);
}

TEST(string_copy, "LLR-LIBC-STR-005") {
    char d[16];
    CHECK(exs_strcpy(d, "abc") == d);
    CHECK_STR(d, "abc");
    CHECK(exs_stpcpy(d, "hello") == d + 5);
    char n[8];
    exs_memset(n, 'x', 8);
    exs_strncpy(n, "ab", 5); /* pads with NULs */
    CHECK_MEM(n, "ab\0\0\0xxx", 8);
    exs_strncpy(n, "abcdefgh", 3); /* no terminator when the source is longer */
    CHECK_MEM(n, "abc\0\0xxx", 8);
}

TEST(strlcpy_strlcat_truncate, "LLR-LIBC-STR-006") {
    char d[6];
    CHECK_EQ(exs_strlcpy(d, "abcdefgh", sizeof d), 8);
    CHECK_STR(d, "abcde");
    CHECK_EQ(exs_strlcpy(d, "xy", 0), 2); /* size 0 writes nothing */
    CHECK_STR(d, "abcde");
    exs_strlcpy(d, "ab", sizeof d);
    CHECK_EQ(exs_strlcat(d, "cdefg", sizeof d), 7);
    CHECK_STR(d, "abcde");
    char full[3] = {'a', 'b', 'c'}; /* no terminator within size */
    CHECK_EQ(exs_strlcat(full, "xyz", 3), 6);
}

TEST(string_concatenate, "LLR-LIBC-STR-007") {
    char d[16] = "ab";
    CHECK(exs_strcat(d, "cd") == d);
    CHECK_STR(d, "abcd");
    exs_strncat(d, "efgh", 2);
    CHECK_STR(d, "abcdef");
    exs_strncat(d, "g", 5);
    CHECK_STR(d, "abcdefg");
}

TEST(string_compare, "LLR-LIBC-STR-008") {
    CHECK_EQ(exs_strcmp("abc", "abc"), 0);
    CHECK(exs_strcmp("abc", "abd") < 0);
    CHECK(exs_strcmp("abc", "ab") > 0);
    CHECK(exs_strcmp("a\xe9", "a\x41") > 0); /* unsigned */
    CHECK_EQ(exs_strncmp("abcx", "abcy", 3), 0);
    CHECK(exs_strncmp("abcx", "abcy", 4) < 0);
    CHECK_EQ(exs_strncmp("ab", "ab", 10), 0);
    CHECK_EQ(exs_strncmp("x", "y", 0), 0);
    CHECK_EQ(exs_strcasecmp("HeLLo", "hello"), 0);
    CHECK(exs_strcasecmp("apple", "Banana") < 0);
    CHECK_EQ(exs_strncasecmp("ABCx", "abcY", 3), 0);
    CHECK(exs_strncasecmp("ABCx", "abcY", 4) < 0);
    CHECK_EQ(exs_strncasecmp("ab", "AB", 5), 0);
}

TEST(char_search, "LLR-LIBC-STR-009") {
    const char *s = "a/b/c";
    CHECK(exs_strchr(s, '/') == s + 1);
    CHECK(exs_strchr(s, 'z') == 0);
    CHECK(exs_strchr(s, 0) == s + 5);
    CHECK(exs_strchrnul(s, 'z') == s + 5);
    CHECK(exs_strrchr(s, '/') == s + 3);
    CHECK(exs_strrchr(s, 'z') == 0);
    CHECK(exs_strrchr(s, 0) == s + 5);
    CHECK(exs_strstr("hello world", "o w") != 0);
    CHECK_STR(exs_strstr("hello world", "world"), "world");
    CHECK(exs_strstr("hello", "") != 0);
    CHECK(exs_strstr("hello", "hellos") == 0);
}

TEST(span_search, "LLR-LIBC-STR-010") {
    CHECK_EQ(exs_strspn("aabbcd", "ab"), 4);
    CHECK_EQ(exs_strspn("xyz", "ab"), 0);
    CHECK_EQ(exs_strcspn("hello, world", ", "), 5);
    CHECK_EQ(exs_strcspn("hello", "z"), 5);
    CHECK_STR(exs_strpbrk("key=value", "=:"), "=value");
    CHECK(exs_strpbrk("key", "=:") == 0);
}

TEST(tokenize, "LLR-LIBC-STR-011") {
    char s[] = "  one,two,,three  ";
    char *save, *t;
    t = exs_strtok_r(s, " ,", &save);
    CHECK_STR(t, "one");
    CHECK_STR(exs_strtok_r(0, " ,", &save), "two");
    CHECK_STR(exs_strtok_r(0, " ,", &save), "three");
    CHECK(exs_strtok_r(0, " ,", &save) == 0);
    CHECK(exs_strtok_r(0, " ,", &save) == 0);
    char u[] = "a:b";
    CHECK_STR(exs_strtok(u, ":"), "a");
    CHECK_STR(exs_strtok(0, ":"), "b");
    CHECK(exs_strtok(0, ":") == 0);
    char e[] = ":::";
    CHECK(exs_strtok_r(e, ":", &save) == 0);
}

TEST(strsep_keeps_empty_fields, "LLR-LIBC-STR-011") {
    char s[] = "a,,b";
    char *p = s;
    CHECK_STR(exs_strsep(&p, ","), "a");
    CHECK_STR(exs_strsep(&p, ","), "");
    CHECK_STR(exs_strsep(&p, ","), "b");
    CHECK(p == 0);
    CHECK(exs_strsep(&p, ",") == 0);
}

TEST(duplicate, "LLR-LIBC-STR-012") {
    char *d = exs_strdup("copy me");
    CHECK_STR(d, "copy me");
    exs_free(d);
    d = exs_strndup("copy me", 4);
    CHECK_STR(d, "copy");
    exs_free(d);
    d = exs_strndup("ab", 10);
    CHECK_STR(d, "ab");
    exs_free(d);
}

TEST(error_and_signal_text, "LLR-LIBC-STR-013") {
    CHECK_STR(exs_strerror(0), "Success");
    CHECK_STR(exs_strerror(2), "No such file or directory");
    CHECK_STR(exs_strerror(9999), "Unknown error 9999");
    CHECK_STR(exs_strerror(-5), "Unknown error -5");
    CHECK_STR(exs_strsignal(9), "Killed");
    CHECK_STR(exs_strsignal(11), "Segmentation fault");
    CHECK_STR(exs_strsignal(0), "Unknown signal");
    CHECK_STR(exs_strsignal(10), "Unknown signal");
    CHECK_STR(exs_strsignal(1000), "Unknown signal");
}

TEST(ctype_ascii_classes, "LLR-LIBC-STR-014") {
    /* each class against the C locale's definition, over every byte and EOF */
    for (int c = -1; c < 256; c++) {
        int ascii = c >= 0 && c < 128;
        int alpha = ascii && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
        int digit = c >= '0' && c <= '9';
        CHECK_EQ(!!exs_isalpha(c), alpha);
        CHECK_EQ(!!exs_isdigit(c), digit);
        CHECK_EQ(!!exs_isalnum(c), alpha || digit);
        CHECK_EQ(!!exs_isupper(c), c >= 'A' && c <= 'Z');
        CHECK_EQ(!!exs_islower(c), c >= 'a' && c <= 'z');
        CHECK_EQ(!!exs_isspace(c), c == ' ' || (c >= 9 && c <= 13));
        CHECK_EQ(!!exs_isblank(c), c == ' ' || c == '\t');
        CHECK_EQ(!!exs_iscntrl(c), (c >= 0 && c < 32) || c == 127);
        CHECK_EQ(!!exs_isprint(c), c >= 32 && c < 127);
        CHECK_EQ(!!exs_isgraph(c), c > 32 && c < 127);
        CHECK_EQ(!!exs_ispunct(c), c > 32 && c < 127 && !alpha && !digit);
        CHECK_EQ(!!exs_isxdigit(c), digit || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'));
        CHECK_EQ(exs_toupper(c), c >= 'a' && c <= 'z' ? c - 32 : c);
        CHECK_EQ(exs_tolower(c), c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
}
