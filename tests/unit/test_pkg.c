/* user/pkg: SHA-256 (package integrity), gzip and ustar (package archives),
 * and making packages (gzip compression, the ustar writer, name and path checks). */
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

/* a gzip file without its 10-byte header and 8-byte trailer is a raw DEFLATE
   stream, as zip and jar files hold */
static void check_inflate(const uint8_t *gz, size_t len, const uint8_t *want, size_t want_len) {
    const char *err = 0;
    size_t out_len = 0;
    uint8_t *out = exs_inflate(gz + 10, len - 18, &out_len, &err);
    if (!out) check_fail(__FILE__, __LINE__, "inflate failed: %s", err ? err : "?");
    CHECK_EQ(out_len, want_len);
    CHECK_MEM(out, want, want_len);
    exs_free(out);
}

TEST(inflate_raw_deflate, "LLR-PKG-GZ-004") {
    check_inflate(GZ_DYNAMIC, sizeof GZ_DYNAMIC, TEXT, sizeof TEXT);
    check_inflate(GZ_STORED, sizeof GZ_STORED, TEXT, 3000);
    check_inflate(GZ_FIXED, sizeof GZ_FIXED, (const uint8_t *)"abcabcabcabc hello hello hello", 30);
    const char *err = 0;
    size_t n;
    uint8_t buf[sizeof GZ_DYNAMIC];
    exs_memcpy(buf, GZ_DYNAMIC, sizeof buf);
    buf[10] |= 6; /* reserved block type 3 */
    CHECK(exs_inflate(buf + 10, sizeof buf - 18, &n, &err) == 0);
    CHECK(err && !strcmp(err, "corrupt compressed data"));
    err = 0; /* cut short: the stream runs out */
    CHECK(exs_inflate(GZ_DYNAMIC + 10, (sizeof GZ_DYNAMIC - 18) / 2, &n, &err) == 0);
    CHECK(err != 0);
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

/* --- making packages --- */

static void check_round_trip(const uint8_t *in, size_t len) {
    size_t gz_len = 0, out_len = 0;
    uint8_t *gz = exs_gzip_compress(in, len, &gz_len);
    CHECK(gz != 0);
    /* a gzip header: magic, deflate, no flags */
    CHECK_EQ(gz[0], 0x1f);
    CHECK_EQ(gz[1], 0x8b);
    CHECK_EQ(gz[2], 8);
    CHECK_EQ(gz[3], 0);
    /* never more than stored blocks would take: 5 bytes per 64 KiB and the 18-byte wrapper */
    CHECK(gz_len <= len + 5 * (len / 65535 + 1) + 18);
    const char *err = 0;
    uint8_t *out = exs_gunzip(gz, gz_len, &out_len, &err);
    if (!out) check_fail(__FILE__, __LINE__, "gunzip of gzip_compress output failed: %s", err ? err : "?");
    CHECK_EQ(out_len, len);
    CHECK_MEM(out, in, len);
    exs_free(out);
    exs_free(gz);
}

TEST(gzip_compress_round_trip, "LLR-PKG-DEFL-001") {
    check_round_trip((const uint8_t *)"", 0);
    check_round_trip((const uint8_t *)"a", 1);
    check_round_trip((const uint8_t *)"abcabcabcabc hello hello hello", 30);
    check_round_trip(TEXT, sizeof TEXT);
    /* matches at the window's far end, the longest match length and every distance code */
    static uint8_t big[200000];
    srand(7);
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = i < 40000 ? "exs package "[i % 12] : i < 100000 ? big[i - 1 - rand() % 32767] : (uint8_t)rand();
    check_round_trip(big, sizeof big);
    exs_memset(big, 'z', sizeof big);
    check_round_trip(big, sizeof big);
}

TEST(gzip_compress_shrinks_text, "LLR-PKG-DEFL-001") {
    static uint8_t rep[100000];
    for (size_t i = 0; i < sizeof rep; i++) rep[i] = "abcdefgh"[i % 8];
    size_t n = 0;
    uint8_t *gz = exs_gzip_compress(rep, sizeof rep, &n);
    CHECK(gz != 0);
    CHECK(n < 1000);
    exs_free(gz);
    gz = exs_gzip_compress(TEXT, sizeof TEXT, &n);
    CHECK(n < sizeof TEXT * 3 / 4);
    exs_free(gz);
}

TEST(gzip_compress_stores_random_data, "LLR-PKG-DEFL-002") {
    /* data that does not compress goes in stored blocks (BTYPE 00), several of them past 64 KiB */
    static uint8_t rnd[150000];
    srand(42);
    for (size_t i = 0; i < sizeof rnd; i++) rnd[i] = rand() >> 7;
    size_t n = 0;
    uint8_t *gz = exs_gzip_compress(rnd, sizeof rnd, &n);
    CHECK(gz != 0);
    CHECK_EQ(n, sizeof rnd + 3 * 5 + 18);
    CHECK_EQ(gz[10] & 7, 0); /* first block: not final, stored */
    exs_free(gz);
    check_round_trip(rnd, sizeof rnd);
}

TEST(tar_writer_round_trip, "LLR-PKG-PACK-001") {
    struct exs_tar_writer t = {0};
    static uint8_t big[70000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = i * 7;
    exs_tar_add(&t, ".PKGINFO", '0', 0644, "name: x\n", 8);
    exs_tar_add(&t, "bin", '5', 0755, 0, 0);
    exs_tar_add(&t, "bin/x", '0', 0755, "\x7f" "ELF", 4);
    exs_tar_add(&t, "share/x/empty", '0', 0644, "", 0);
    exs_tar_add(&t, "share/x/big", '0', 0100644, big, sizeof big); /* only the permission bits are kept */
    exs_tar_finish(&t);
    CHECK(!t.failed);
    CHECK_EQ(t.len % 512, 0);
    CHECK_EQ(t.len, 512 * 5 + 512 + 512 + (sizeof big + 511) / 512 * 512 + 1024);
    CHECK_MEM(t.buf + 257, "ustar\0" "00", 8);
    struct exs_tar_entry *e = 0;
    CHECK_EQ(exs_tar_list(t.buf, t.len, &e), 5); /* every header checksum is right */
    CHECK_STR(e[0].path, ".PKGINFO");
    CHECK_MEM(e[0].data, "name: x\n", 8);
    CHECK_EQ(e[1].type, '5');
    CHECK_EQ(e[1].mode, 0755);
    CHECK_STR(e[2].path, "bin/x");
    CHECK_EQ(e[2].mode, 0755);
    CHECK_EQ(e[2].size, 4);
    CHECK_EQ(e[3].size, 0);
    CHECK_EQ(e[4].mode, 0644);
    CHECK_EQ(e[4].size, sizeof big);
    CHECK_MEM(e[4].data, big, sizeof big);
    exs_free(e);
    exs_free(t.buf);
}

TEST(tar_writer_refuses_long_paths, "LLR-PKG-PACK-001") {
    char path[102];
    exs_memset(path, 'p', 101);
    path[101] = 0;
    struct exs_tar_writer t = {0};
    exs_tar_add(&t, path + 1, '0', 0644, "x", 1); /* 100 characters fit */
    CHECK(!t.failed);
    exs_tar_add(&t, path, '0', 0644, "x", 1);
    CHECK(t.failed);
    exs_free(t.buf);
}

TEST(package_names_are_checked, "LLR-PKG-PACK-002") {
    static const char *good[] = {"calc", "hello2", "lib-foo", "a.b_c+d", "1.0", "0", "X"};
    for (unsigned i = 0; i < sizeof good / sizeof *good; i++) CHECK(exs_pkg_check_name(good[i]) == 0);
    static const char *bad[] = {"", "-x", ".hidden", "_x", "two words", "a/b", "a\\b", "caf\xc3\xa9", "x\n",
                                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}; /* 64 */
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(exs_pkg_check_name(bad[i]) != 0);
    CHECK(exs_pkg_check_name("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == 0); /* 63 */
}

TEST(install_paths_are_checked, "LLR-PKG-PACK-003") {
    static const char *good[] = {"bin/calc", "share/calc/readme.txt", "lib/libx.so", "lib/pkgconfig/x.pc", "x",
                                 "share/a..b", "share/.config"};
    for (unsigned i = 0; i < sizeof good / sizeof *good; i++) CHECK(exs_pkg_check_dest(good[i]) == 0);
    static const char *bad[] = {"", "/usr/bin/calc", "bin/", "bin//calc", "./bin/calc", "bin/../../etc/passwd",
                                "..", "lib/pkg", "lib/pkg/installed/calc", "bin/a\tb", "bin\\calc", "bin/\x7f"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(exs_pkg_check_dest(bad[i]) != 0);
    char longp[102];
    exs_memset(longp, 'p', 101);
    longp[101] = 0;
    CHECK(exs_pkg_check_dest(longp) != 0);
    CHECK(exs_pkg_check_dest(longp + 1) == 0);
}
