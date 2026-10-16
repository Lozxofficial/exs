// IPv4 address conversion and name lookup: numeric addresses, /etc/hosts,
// then a DNS query (A records over UDP) to each server in /etc/resolv.conf.
#include <arpa/inet.h>
#include <ctype.h>
#include <stdbool.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

int h_errno;

int inet_aton(const char *s, struct in_addr *out) {
    uint32_t parts[4];
    int n = 0;
    while (n < 4) {
        if (!isdigit((unsigned char)*s)) return 0;
        char *end;
        unsigned long v = strtoul(s, &end, 10);
        if (v > 255 || end - s > 3) return 0;
        parts[n++] = v;
        s = end;
        if (*s != '.') break;
        s++;
    }
    if (n != 4 || *s) return 0;
    out->s_addr = htonl(parts[0] << 24 | parts[1] << 16 | parts[2] << 8 | parts[3]);
    return 1;
}

int inet_pton(int af, const char *src, void *dst) {
    if (af != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    return inet_aton(src, dst);
}

const char *inet_ntop(int af, const void *src, char *dst, socklen_t size) {
    if (af != AF_INET) {
        errno = EAFNOSUPPORT;
        return 0;
    }
    const uint8_t *b = src;
    if (snprintf(dst, size, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]) >= (int)size) {
        errno = ENOSPC;
        return 0;
    }
    return dst;
}

in_addr_t inet_addr(const char *s) {
    struct in_addr a;
    return inet_aton(s, &a) ? a.s_addr : INADDR_NONE;
}

char *inet_ntoa(struct in_addr a) {
    static char buf[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return buf;
}

// --- /etc/hosts -------------------------------------------------------------------------

static int hosts_lookup(const char *name, uint32_t *addrs, int max) {
    FILE *f = fopen("/etc/hosts", "r");
    if (!f) return 0;
    char line[256];
    int n = 0;
    while (n < max && fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *save, *addr = strtok_r(line, " \t\n", &save);
        struct in_addr a;
        if (!addr || !inet_aton(addr, &a)) continue;
        for (char *alias; (alias = strtok_r(0, " \t\n", &save));)
            if (!strcasecmp(alias, name)) {
                addrs[n++] = a.s_addr;
                break;
            }
    }
    fclose(f);
    return n;
}

// --- DNS -------------------------------------------------------------------------------

// Skips a (possibly compressed) name; returns the offset after it, or -1.
static int skip_name(const uint8_t *msg, int len, int off) {
    while (off < len) {
        uint8_t l = msg[off];
        if (!l) return off + 1;
        if ((l & 0xC0) == 0xC0) return off + 2 <= len ? off + 2 : -1;
        off += 1 + l;
    }
    return -1;
}

// One query to one server. Returns addresses found, 0 if the name does not
// exist, -1 if the server did not answer.
static int dns_query(struct in_addr server, const char *name, uint32_t *addrs, int max) {
    uint8_t q[512];
    uint16_t id = (uint16_t)(rand() ^ getpid());
    uint8_t hdr[12] = {id >> 8, id & 0xFF, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0}; // recursion desired, 1 question
    memcpy(q, hdr, 12);
    int off = 12;
    for (const char *p = name; *p;) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        if (l == 0 || l > 63 || off + l + 6 > sizeof(q)) return 0;
        q[off++] = l;
        memcpy(q + off, p, l);
        off += l;
        p += l;
        if (*p == '.') p++;
    }
    q[off++] = 0;
    q[off++] = 0, q[off++] = 1; // type A
    q[off++] = 0, q[off++] = 1; // class IN

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr = server};
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    int found = -1;
    for (int attempt = 0; attempt < 3 && found < 0; attempt++) {
        if (send(fd, q, off, 0) < 0) break;
        struct pollfd pfd = {fd, POLLIN, 0};
        while (found < 0 && poll(&pfd, 1, 1500 << attempt) > 0) {
            uint8_t r[512];
            int len = recv(fd, r, sizeof(r), 0);
            if (len < 12 || (r[0] << 8 | r[1]) != id || !(r[2] & 0x80)) continue;
            int rcode = r[3] & 0xF;
            if (rcode == 3) { // no such name
                found = 0;
                break;
            }
            if (rcode != 0) break;
            int qd = r[4] << 8 | r[5], an = r[6] << 8 | r[7], p = 12;
            for (int i = 0; i < qd && p >= 0; i++) p = skip_name(r, len, p), p = p < 0 ? -1 : p + 4;
            found = 0;
            for (int i = 0; i < an && p >= 0 && found < max; i++) {
                if ((p = skip_name(r, len, p)) < 0 || p + 10 > len) break;
                int type = r[p] << 8 | r[p + 1], rdlen = r[p + 8] << 8 | r[p + 9];
                p += 10;
                if (p + rdlen > len) break;
                if (type == 1 && rdlen == 4) memcpy(&addrs[found++], r + p, 4);
                p += rdlen; // CNAMEs are followed by their A records in the same answer
            }
        }
    }
    close(fd);
    return found;
}

static int dns_lookup(const char *name, uint32_t *addrs, int max, int *err) {
    FILE *f = fopen("/etc/resolv.conf", "r");
    *err = EAI_AGAIN;
    if (!f) return 0;
    char line[256];
    int n = 0;
    while (!n && fgets(line, sizeof(line), f)) {
        char *save, *key = strtok_r(line, " \t\n", &save), *val = strtok_r(0, " \t\n", &save);
        struct in_addr server;
        if (!key || !val || strcmp(key, "nameserver") || !inet_aton(val, &server)) continue;
        int r = dns_query(server, name, addrs, max);
        if (r == 0) *err = EAI_NONAME;
        if (r > 0) n = r;
        if (r >= 0) break; // an answer, even "no such name", is final
    }
    fclose(f);
    return n;
}

// --- getaddrinfo ------------------------------------------------------------------------

static int lookup(const char *node, uint32_t *addrs, int max, bool numeric_only, int *err) {
    struct in_addr a;
    if (inet_aton(node, &a)) {
        addrs[0] = a.s_addr;
        return 1;
    }
    *err = EAI_NONAME;
    if (numeric_only) return 0;
    int n = hosts_lookup(node, addrs, max);
    if (n) return n;
    if (!strcasecmp(node, "localhost")) {
        addrs[0] = htonl(INADDR_LOOPBACK);
        return 1;
    }
    return dns_lookup(node, addrs, max, err);
}

static int service_port(const char *service, int flags) {
    if (!service) return 0;
    char *end;
    long v = strtol(service, &end, 10);
    if (*service && !*end) return v >= 0 && v <= 65535 ? (int)v : -1;
    if (flags & AI_NUMERICSERV) return -1;
    static const struct {
        const char *name;
        int port;
    } known[] = {{"http", 80}, {"https", 443}, {"domain", 53}, {"ftp", 21}, {"ssh", 22}, {"telnet", 23}};
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if (!strcmp(known[i].name, service)) return known[i].port;
    return -1;
}

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res) {
    struct addrinfo h = hints ? *hints : (struct addrinfo){0};
    if (h.ai_family != AF_UNSPEC && h.ai_family != AF_INET) return EAI_FAMILY;
    if (!node && !service) return EAI_NONAME;
    int port = service_port(service, h.ai_flags);
    if (port < 0) return EAI_SERVICE;
    uint32_t addrs[8];
    int n, err = EAI_NONAME;
    if (node) {
        n = lookup(node, addrs, 8, h.ai_flags & AI_NUMERICHOST, &err);
        if (!n) return err;
    } else {
        addrs[0] = htonl(h.ai_flags & AI_PASSIVE ? INADDR_ANY : INADDR_LOOPBACK);
        n = 1;
    }
    // one entry per address and socket type (both when none was asked for)
    int types[2] = {h.ai_socktype ? h.ai_socktype : SOCK_STREAM, SOCK_DGRAM};
    int ntypes = h.ai_socktype ? 1 : 2;
    struct addrinfo *head = 0, **tail = &head;
    for (int i = 0; i < n; i++)
        for (int t = 0; t < ntypes; t++) {
            struct {
                struct addrinfo ai;
                struct sockaddr_in sa;
            } *e = calloc(1, sizeof(*e));
            if (!e) {
                freeaddrinfo(head);
                return EAI_MEMORY;
            }
            e->sa = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(port), .sin_addr = {addrs[i]}};
            e->ai = (struct addrinfo){.ai_family = AF_INET, .ai_socktype = types[t],
                                      .ai_protocol = types[t] == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP,
                                      .ai_addrlen = sizeof(e->sa), .ai_addr = (struct sockaddr *)&e->sa};
            if (i == 0 && t == 0 && (h.ai_flags & AI_CANONNAME) && node) e->ai.ai_canonname = strdup(node);
            *tail = &e->ai;
            tail = &e->ai.ai_next;
        }
    *res = head;
    return 0;
}

void freeaddrinfo(struct addrinfo *res) {
    while (res) {
        struct addrinfo *next = res->ai_next;
        free(res->ai_canonname);
        free(res); // the sockaddr lives in the same allocation
        res = next;
    }
}

const char *gai_strerror(int err) {
    switch (err) {
    case 0: return "Success";
    case EAI_NONAME: return "Name or service not known";
    case EAI_AGAIN: return "Temporary failure in name resolution";
    case EAI_FAIL: return "Non-recoverable failure in name resolution";
    case EAI_FAMILY: return "Address family not supported";
    case EAI_SOCKTYPE: return "Socket type not supported";
    case EAI_SERVICE: return "Service not supported for socket type";
    case EAI_MEMORY: return "Out of memory";
    case EAI_SYSTEM: return strerror(errno);
    default: return "Unknown error";
    }
}

struct hostent *gethostbyname(const char *name) {
    static uint32_t addrs[8];
    static char *list[9];
    static char hname[256];
    static struct hostent he;
    static char *no_aliases[1];
    int err;
    int n = lookup(name, addrs, 8, false, &err);
    if (!n) {
        h_errno = err == EAI_AGAIN ? TRY_AGAIN : HOST_NOT_FOUND;
        return 0;
    }
    for (int i = 0; i < n; i++) list[i] = (char *)&addrs[i];
    list[n] = 0;
    snprintf(hname, sizeof(hname), "%s", name);
    he = (struct hostent){hname, no_aliases, AF_INET, 4, list};
    return &he;
}
