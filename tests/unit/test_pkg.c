/* user/pkg: SHA-256 (package integrity), gzip and ustar (package archives). */
#include <stdlib.h>
#include "check.h"
#include "exs.h"
#include "vectors.h"

TEST(sha256_known_answers, "LLR-PKG-SHA-001") {
    char hex[65];
    /* FIPS 180-4 examples */
    exs_sha256_hex("abc", 3, hex);
    CHECK_STR(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    exs_sha256_hex("", 0, hex);
    CHECK_STR(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    exs_sha256_hex(two, exs_strlen(two), hex);
    CHECK_STR(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    static char million[1000000];
    exs_memset(million, 'a', sizeof million);
    exs_sha256_hex(million, sizeof million, hex);
    CHECK_STR(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(sha256_padding_boundaries, "LLR-PKG-SHA-001") {
    /* 'a' * n for lengths at the 55/56/64-byte padding edges */
    static const struct { int n; const char *hex; } v[] = {
        {55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
        {56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
        {64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
    };
    char buf[64], hex[65];
    exs_memset(buf, 'a', sizeof buf);
    for (unsigned i = 0; i < sizeof v / sizeof *v; i++) {
        exs_sha256_hex(buf, v[i].n, hex);
        CHECK_STR(hex, v[i].hex);
    }
    uint8_t raw[32];
    exs_sha256("abc", 3, raw);
    CHECK_EQ(raw[0], 0xba);
    CHECK_EQ(raw[31], 0xad);
}

static void check_gunzip(const uint8_t *gz, size_t len, const uint8_t *want, size_t want_len) {
    const char *err = 0;
    size_t out_len = 0;
    uint8_t *out = exs_gunzip(gz, len, &out_len, &err);
    if (!out) check_fail(__FILE__, __LINE__, "gunzip failed: %s", err ? err : "?");
    CHECK_EQ(out_len, want_len);
    CHECK_MEM(out, want, want_len);
    exs_free(out);
}

TEST(gunzip_block_types, "LLR-PKG-GZ-001") {
    check_gunzip(GZ_DYNAMIC, sizeof GZ_DYNAMIC, TEXT, sizeof TEXT);
    check_gunzip(GZ_STORED, sizeof GZ_STORED, TEXT, 3000);
    check_gunzip(GZ_FIXED, sizeof GZ_FIXED, (const uint8_t *)"abcabcabcabc hello hello hello", 30);
}

TEST(gunzip_header_fields, "LLR-PKG-GZ-002") {
    check_gunzip(GZ_FLAGS, sizeof GZ_FLAGS, TEXT, 500);
    const char *err = 0;
    size_t n = 99;
    uint8_t *out = exs_gunzip(GZ_EMPTY, sizeof GZ_EMPTY, &n, &err);
    CHECK(out != 0);
    CHECK_EQ(n, 0);
    exs_free(out);
}

static int gunzip_rejects(const uint8_t *gz, size_t len, const char *want_err) {
    const char *err = 0;
    size_t n;
    uint8_t *out = exs_gunzip(gz, len, &n, &err);
    if (out) {
        exs_free(out);
        return 0;
    }
    return err && (!want_err || !strcmp(err, want_err));
}

TEST(gunzip_rejects_bad_input, "LLR-PKG-GZ-003") {
    uint8_t buf[sizeof GZ_DYNAMIC];
    CHECK(gunzip_rejects((const uint8_t *)"hello, not gzip at all", 22, "not a gzip file"));
    CHECK(gunzip_rejects(GZ_DYNAMIC, 10, "not a gzip file"));
    exs_memcpy(buf, GZ_DYNAMIC, sizeof buf);
    buf[2] = 7; /* not deflate */
    CHECK(gunzip_rejects(buf, sizeof buf, "not a gzip file"));
    exs_memcpy(buf, GZ_DYNAMIC, sizeof buf);
    buf[sizeof buf - 8] ^= 1; /* CRC */
    CHECK(gunzip_rejects(buf, sizeof buf, "checksum mismatch in compressed data"));
    exs_memcpy(buf, GZ_DYNAMIC, sizeof buf);
    buf[sizeof buf - 4] ^= 1; /* length */
    CHECK(gunzip_rejects(buf, sizeof buf, "checksum mismatch in compressed data"));
    exs_memcpy(buf, GZ_DYNAMIC, sizeof buf);
    buf[10] |= 6; /* reserved block type 3 */
    CHECK(gunzip_rejects(buf, sizeof buf, 0));
    /* a header claiming a file name that never ends */
    uint8_t name[40] = {0x1f, 0x8b, 8, 8, 0, 0, 0, 0, 0, 255};
    exs_memset(name + 10, 'n', sizeof name - 10);
    CHECK(gunzip_rejects(name, sizeof name, "truncated gzip header"));
    /* an extra field longer than the file */
    uint8_t extra[24] = {0x1f, 0x8b, 8, 4, 0, 0, 0, 0, 0, 255, 0xff, 0xff};
    CHECK(gunzip_rejects(extra, sizeof extra, "truncated gzip header"));
}

TEST(gunzip_survives_corruption, "LLR-PKG-GZ-003") {
    /* every truncation, and a few thousand random corruptions: never a crash,
     * and never success with wrong data (the CRC check catches it) */
    for (size_t len = 0; len < sizeof GZ_DYNAMIC; len += 7) {
        const char *err;
        size_t n;
        uint8_t *out = exs_gunzip(GZ_DYNAMIC, len, &n, &err);
        CHECK(out == 0);
    }
    static uint8_t buf[sizeof GZ_DYNAMIC];
    srand(1234);
    int rejected = 0;
    for (int round = 0; round < 3000; round++) {
        exs_memcpy(buf, GZ_DYNAMIC, sizeof buf);
        int flips = 1 + rand() % 4;
        for (int i = 0; i < flips; i++) buf[10 + rand() % (sizeof buf - 18)] ^= 1 << (rand() % 8);
        const char *err;
        size_t n;
        uint8_t *out = exs_gunzip(buf, sizeof buf, &n, &err);
        if (!out) {
            rejected++;
            continue;
        }
        CHECK_EQ(n, sizeof TEXT);
        CHECK_MEM(out, TEXT, sizeof TEXT);
        exs_free(out);
    }
    CHECK(rejected > 2900);
}

TEST(tar_lists_entries, "LLR-PKG-TAR-001") {
    struct exs_tar_entry *e = 0;
    int n = exs_tar_list(TAR, sizeof TAR, &e);
    CHECK_EQ(n, 5);
    CHECK_STR(e[0].path, "usr");
    CHECK_EQ(e[0].type, '5');
    CHECK_STR(e[1].path, "usr/bin");
    CHECK_STR(e[2].path, "usr/bin/tool");
    CHECK_EQ(e[2].type, '0');
    CHECK_EQ(e[2].mode, 0755);
    CHECK_EQ(e[2].size, 18);
    CHECK_MEM(e[2].data, "\x7f" "ELF fake program\n", 18);
    CHECK(exs_strlen(e[3].path) > 100); /* the ustar prefix field is joined on */
    CHECK_STR(e[3].path + exs_strlen(e[3].path) - 8, "ffff.txt");
    CHECK_MEM(e[3].data, "long path\n", 10);
    CHECK_STR(e[4].path, "empty");
    CHECK_EQ(e[4].size, 0);
    exs_free(e);
}

TEST(tar_rejects_bad_archives, "LLR-PKG-TAR-002") {
    static uint8_t buf[sizeof TAR];
    struct exs_tar_entry *e = 0;
    exs_memcpy(buf, TAR, sizeof buf);
    buf[0] ^= 1; /* header checksum no longer matches */
    CHECK_EQ(exs_tar_list(buf, sizeof buf, &e), -1);
    exs_memcpy(buf, TAR, sizeof buf);
    /* the fourth entry's data (10 bytes after its header at 2048) runs past the end */
    CHECK_EQ(exs_tar_list(buf, 512 * 5 + 5, &e), -1);
    CHECK_EQ(exs_tar_list(buf, 0, &e), 0);
    exs_free(e);
    e = 0;
    CHECK_EQ(exs_tar_list(buf, 511, &e), 0);
    exs_free(e);
    /* random corruption of headers: never a crash, never an entry outside the buffer */
    srand(99);
    for (int round = 0; round < 2000; round++) {
        exs_memcpy(buf, TAR, sizeof buf);
        for (int i = 0; i < 3; i++) buf[(rand() % 6) * 512 + rand() % 512] = rand();
        e = 0;
        int n = exs_tar_list(buf, sizeof buf, &e);
        for (int i = 0; i < n; i++) {
            CHECK(e[i].data >= buf && e[i].data + e[i].size <= buf + sizeof buf);
            CHECK(exs_strlen(e[i].path) < sizeof e[i].path);
        }
        exs_free(e);
    }
}
