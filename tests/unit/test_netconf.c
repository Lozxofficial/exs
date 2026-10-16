/* kernel/net/netconf.c: /etc/net.conf and /etc/hostname, written by the build from exs.conf. */
#include "check.h"
#include "exs.h"

TEST(netconf_static, "LLR-KNET-CFG-001") {
    struct kexs_netconf c;
    CHECK(kexs_netconf_parse("# from exs.conf\nmode = static\naddress = 10.0.2.15/24\n"
                             "gateway = 10.0.2.2\ndns = 10.0.2.3\n", &c) == 0);
    CHECK(c.is_static);
    CHECK(c.ip == 0x0A00020F && c.mask == 0xFFFFFF00);
    CHECK(c.gateway == 0x0A000202 && c.dns == 0x0A000203);
}

TEST(netconf_blanks_comments_and_defaults, "LLR-KNET-CFG-001") {
    struct kexs_netconf c;
    /* blanks around everything, CRLF, no final newline, /24 when no prefix */
    CHECK(kexs_netconf_parse("\n  # comment\r\n\tmode=static \r\n address\t=  192.168.1.50 ", &c) == 0);
    CHECK(c.is_static && c.ip == 0xC0A80132 && c.mask == 0xFFFFFF00 && c.gateway == 0 && c.dns == 0);
    CHECK(kexs_netconf_parse("mode = static\naddress = 10.1.2.3/8\n", &c) == 0 && c.mask == 0xFF000000);
    CHECK(kexs_netconf_parse("mode = static\naddress = 10.1.2.3/32\n", &c) == 0 && c.mask == 0xFFFFFFFF);
    CHECK(kexs_netconf_parse("mode = static\naddress = 10.1.2.3/0\n", &c) == 0 && c.mask == 0);
    /* the last mode wins; address may come first */
    CHECK(kexs_netconf_parse("address = 1.2.3.4\nmode = dhcp\nmode = static\n", &c) == 0 && c.is_static);
}

TEST(netconf_dhcp, "LLR-KNET-CFG-001") {
    struct kexs_netconf c;
    CHECK(kexs_netconf_parse("mode = dhcp\n", &c) == 0 && !c.is_static);
    CHECK(kexs_netconf_parse("", &c) == 0 && !c.is_static);
    CHECK(kexs_netconf_parse("# nothing\n\n", &c) == 0 && !c.is_static);
}

TEST(netconf_rejects_bad_lines, "LLR-KNET-CFG-002") {
    struct kexs_netconf c;
    static const char *const bad[] = {
        "mode = auto\n", "mode static\n", "= static\n", "Mode = static\n", "speed = 100\n",
        "address = 10.0.2\n", "address = 10.0.2.256\n", "address = 10.0.2.1.5\n", "address = 1.2.3.4/33\n",
        "address = 1.2.3.4/\n", "address = 1.2.3.4x\n", "address = 0001.2.3.4\n", "address = \n",
        "gateway = 1.2.3.4/24\n", "dns = one.two\n", "address = 1..2.3\n", "address = -1.2.3.4\n",
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        c.is_static = 1;
        CHECK(kexs_netconf_parse(bad[i], &c) == 1);
        CHECK(!c.is_static && c.ip == 0); /* *out is DHCP */
    }
    /* the number of the first bad line, counting comments and blank lines */
    CHECK(kexs_netconf_parse("# a\n\nmode = static\naddress = 1.2.3.4\ndns = x\ngateway = y\n", &c) == 5);
    CHECK(!c.is_static);
}

TEST(netconf_static_needs_address, "LLR-KNET-CFG-002") {
    struct kexs_netconf c;
    CHECK(kexs_netconf_parse("mode = static\ngateway = 10.0.2.2\n", &c) == -1);
    CHECK(!c.is_static);
}

TEST(hostname_first_line, "LLR-KNET-CFG-003") {
    char name[65] = "old";
    CHECK(kexs_hostname_parse("exs-test\n", name) == 8 && !strcmp(name, "exs-test"));
    CHECK(kexs_hostname_parse("  build.box.lan \r\nignored\n", name) == 13 && !strcmp(name, "build.box.lan"));
    CHECK(kexs_hostname_parse("A9", name) == 2 && !strcmp(name, "A9"));
    char longest[66];
    memset(longest, 'a', 64);
    longest[64] = '\n', longest[65] = 0;
    CHECK(kexs_hostname_parse(longest, name) == 64 && strlen(name) == 64);
    CHECK(!strcmp(kexs_hostname, "exs")); /* the name before /etc/hostname is read */
}

TEST(hostname_rejects_bad_names, "LLR-KNET-CFG-003") {
    char name[65] = "kept";
    char too_long[70];
    memset(too_long, 'a', 65);
    too_long[65] = 0;
    static const char *const bad[] = {"", "\n", "   \n", "has space\n", "semi;colon", "under_score", "\nexs\n"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(kexs_hostname_parse(bad[i], name) == -1);
    CHECK(kexs_hostname_parse(too_long, name) == -1);
    CHECK(!strcmp(name, "kept"));
}
