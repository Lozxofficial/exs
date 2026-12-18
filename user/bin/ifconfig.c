// ifconfig: show the network interfaces, or change eth0's address until the
// next boot (exs.conf's NET_MODE sets it at boot).
//   ifconfig                       eth0 and lo
//   ifconfig [eth0] dhcp           ask DHCP for an address again
//   ifconfig [eth0] ADDR[/PREFIX] [netmask MASK] [gateway GW] [dns DNS]
// A static address keeps the current gateway and DNS server unless they are
// given. The change is made by writing net.conf lines to /dev/net.
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char info[2048];

// The value after "key: " in /dev/net, or "" if it is missing.
static const char *field(const char *key, char *out, size_t size) {
    size_t kl = strlen(key);
    out[0] = 0;
    for (const char *l = info; *l;) {
        const char *eol = strchr(l, '\n');
        size_t len = eol ? (size_t)(eol - l) : strlen(l);
        if (len > kl + 1 && !strncmp(l, key, kl) && l[kl] == ':') {
            const char *v = l + kl + 1;
            while (*v == ' ') v++;
            snprintf(out, size, "%.*s", (int)(len - (v - l)), v);
            break;
        }
        l += len + (eol ? 1 : 0);
    }
    return out;
}

static int read_info(void) {
    FILE *f = fopen("/dev/net", "r");
    if (!f) {
        perror("ifconfig: /dev/net");
        return -1;
    }
    size_t n = fread(info, 1, sizeof(info) - 1, f);
    info[n] = 0;
    fclose(f);
    return 0;
}

static int show(void) {
    char a[64], b[64], c[64], d4[16];
    if (!strchr(info, ':')) { // "no network card" or "off in safe mode"
        printf("eth0: %s", info);
    } else {
        field("interface", a, sizeof(a)); // "eth0 (driver name)"
        char *d = strchr(a, '(');
        d = d ? d + 1 : a;
        if (strchr(d, ')')) *strchr(d, ')') = 0;
        printf("eth0: %s", d);
        if (*field("link", a, sizeof(a))) printf(", link %s", a);
        printf("\n");
        field("address", a, sizeof(a));
        if (!strncmp(a, "none", 4)) {
            printf("        no address yet (asking DHCP)\n");
        } else {
            printf("        inet %s  gateway %s  dns %s  (%s)\n", a, field("gateway", b, sizeof(b)),
                   field("dns", c, sizeof(c)), field("config", d4, sizeof(d4)));
        }
        printf("        ether %s\n", field("mac", a, sizeof(a)));
        printf("        RX %s\n", field("received", a, sizeof(a)));
        printf("        TX %s\n", field("sent", a, sizeof(a)));
        if (*field("dropped", a, sizeof(a))) printf("        dropped %s\n", a);
    }
    if (*field("loopback", a, sizeof(a))) {
        // "lo 127.0.0.1/8, N packets"
        printf("lo:     inet %s\n", a + 3);
    }
    return 0;
}

static int usage(void) {
    fprintf(stderr, "usage: ifconfig [eth0] [dhcp | ADDR[/PREFIX] [netmask MASK] [gateway GW] [dns DNS]]\n");
    return 2;
}

static int valid_ip(const char *s) {
    struct in_addr a;
    return inet_aton(s, &a);
}

int main(int argc, char **argv) {
    if (read_info()) return 1;
    int i = 1;
    if (i < argc && !strcmp(argv[i], "eth0")) i++;
    if (i < argc && !strcmp(argv[i], "lo")) {
        if (i + 1 < argc) {
            fprintf(stderr, "ifconfig: lo is always 127.0.0.1/8\n");
            return 1;
        }
        char a[64];
        printf("lo:     inet %s\n", *field("loopback", a, sizeof(a)) ? a + 3 : "127.0.0.1/8");
        return 0;
    }
    if (i >= argc) return show();
    if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) return usage();

    char conf[512];
    if (!strcmp(argv[i], "dhcp")) {
        if (i + 1 != argc) return usage();
        snprintf(conf, sizeof(conf), "mode = dhcp\n");
    } else {
        char addr[64], gw[64], dns[64], mask[64] = "";
        snprintf(addr, sizeof(addr), "%s", argv[i++]);
        char *slash = strchr(addr, '/');
        if (slash) *slash = 0;
        if (!valid_ip(addr)) {
            fprintf(stderr, "ifconfig: %s is not an IPv4 address\n", argv[i - 1]);
            return 1;
        }
        int prefix = slash ? atoi(slash + 1) : 24;
        field("gateway", gw, sizeof(gw));
        field("dns", dns, sizeof(dns));
        for (; i < argc; i += 2) {
            if (i + 1 >= argc) return usage();
            char *dst = !strcmp(argv[i], "netmask") ? mask
                        : !strcmp(argv[i], "gateway") || !strcmp(argv[i], "gw") ? gw
                        : !strcmp(argv[i], "dns") ? dns
                        : 0;
            if (!dst || !valid_ip(argv[i + 1])) return usage();
            snprintf(dst, 64, "%s", argv[i + 1]);
        }
        if (*mask) {
            struct in_addr m;
            inet_aton(mask, &m);
            uint32_t v = ntohl(m.s_addr);
            prefix = __builtin_popcount(v);
            if (v != (prefix ? 0xFFFFFFFFu << (32 - prefix) : 0)) {
                fprintf(stderr, "ifconfig: %s is not a netmask\n", mask);
                return 1;
            }
        }
        if (prefix < 1 || prefix > 32) {
            fprintf(stderr, "ifconfig: bad prefix length /%d\n", prefix);
            return 1;
        }
        int n = snprintf(conf, sizeof(conf), "mode = static\naddress = %s/%d\n", addr, prefix);
        if (valid_ip(gw) && strcmp(gw, "0.0.0.0")) n += snprintf(conf + n, sizeof(conf) - n, "gateway = %s\n", gw);
        if (valid_ip(dns) && strcmp(dns, "0.0.0.0")) snprintf(conf + n, sizeof(conf) - n, "dns = %s\n", dns);
    }
    int fd = open("/dev/net", O_WRONLY);
    if (fd < 0 || write(fd, conf, strlen(conf)) < 0) {
        perror("ifconfig: /dev/net");
        return 1;
    }
    close(fd);
    if (read_info()) return 1;
    return show();
}
