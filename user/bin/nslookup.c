// nslookup: ask a DNS server for a host name's IPv4 addresses (A records),
// or for the name of an address (PTR), and print the answer.
//   nslookup [-port=N] [-timeout=S] NAME|ADDRESS [SERVER]
// The server is the first nameserver in /etc/resolv.conf unless one is given.
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define T_A 1
#define T_CNAME 5
#define T_PTR 12

static int put_name(unsigned char *q, const char *name) {
    int n = 0;
    while (*name) {
        const char *dot = strchr(name, '.');
        size_t len = dot ? (size_t)(dot - name) : strlen(name);
        if (len == 0 || len > 63 || n + len + 2 > 255) return -1;
        q[n++] = len;
        memcpy(q + n, name, len);
        n += len;
        name += len + (dot ? 1 : 0);
    }
    q[n++] = 0;
    return n;
}

// Reads a (possibly compressed) name at off into out; returns the offset after it.
static int get_name(const unsigned char *m, int len, int off, char *out, size_t size) {
    int next = -1, jumps = 0;
    size_t o = 0;
    out[0] = 0;
    while (off < len) {
        unsigned c = m[off];
        if (c == 0) {
            if (next < 0) next = off + 1;
            if (o && out[o - 1] == '.') out[o - 1] = 0;
            return next;
        }
        if ((c & 0xC0) == 0xC0) {
            if (off + 1 >= len || ++jumps > 16) return -1;
            if (next < 0) next = off + 2;
            off = (c & 0x3F) << 8 | m[off + 1];
            continue;
        }
        if (off + 1 + (int)c > len || o + c + 2 > size) return -1;
        memcpy(out + o, m + off + 1, c);
        o += c;
        out[o++] = '.';
        out[o] = 0;
        off += c + 1;
    }
    return -1;
}

static bool default_server(char *out, size_t size) {
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (!f) return false;
    char line[128];
    bool found = false;
    while (!found && fgets(line, sizeof(line), f)) {
        char addr[64];
        if (sscanf(line, " nameserver %63s", addr) == 1) {
            snprintf(out, size, "%s", addr);
            found = true;
        }
    }
    fclose(f);
    return found;
}

static int usage(void) {
    fprintf(stderr, "usage: nslookup [-port=N] [-timeout=S] NAME|ADDRESS [SERVER]\n");
    return 2;
}

int main(int argc, char **argv) {
    int port = 53, timeout = 5, i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strncmp(argv[i], "-port=", 6)) port = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "-timeout=", 9)) timeout = atoi(argv[i] + 9);
        else return usage();
    }
    if (i >= argc || argc - i > 2 || port <= 0 || port > 65535 || timeout <= 0) return usage();
    const char *query = argv[i];
    char server[64];
    if (i + 1 < argc) snprintf(server, sizeof(server), "%s", argv[i + 1]);
    else if (!default_server(server, sizeof(server))) {
        fprintf(stderr, "nslookup: no nameserver in /etc/resolv.conf\n");
        return 1;
    }
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (!inet_aton(server, &to.sin_addr)) {
        fprintf(stderr, "nslookup: the server must be an IPv4 address: %s\n", server);
        return 2;
    }

    // an address asks for its name through in-addr.arpa
    char qname[300];
    struct in_addr qa;
    int qtype = T_A;
    if (inet_aton(query, &qa)) {
        unsigned char *b = (unsigned char *)&qa.s_addr;
        snprintf(qname, sizeof(qname), "%u.%u.%u.%u.in-addr.arpa", b[3], b[2], b[1], b[0]);
        qtype = T_PTR;
    } else {
        snprintf(qname, sizeof(qname), "%s", query);
        size_t l = strlen(qname);
        if (l && qname[l - 1] == '.') qname[l - 1] = 0;
    }

    unsigned char msg[512];
    srand(time(0) ^ getpid());
    uint16_t id = rand();
    memset(msg, 0, 12);
    msg[0] = id >> 8, msg[1] = id;
    msg[2] = 0x01; // recursion desired
    msg[5] = 1;    // one question
    int n = put_name(msg + 12, qname);
    if (n < 0) {
        fprintf(stderr, "nslookup: %s is not a valid name\n", query);
        return 2;
    }
    n += 12;
    msg[n++] = 0, msg[n++] = qtype, msg[n++] = 0, msg[n++] = 1; // class IN

    printf("Server:  %s\n", server);
    if (port != 53) printf("Port:    %d\n", port);
    printf("\n");
    fflush(stdout);
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&to, sizeof(to)) < 0) {
        fprintf(stderr, "nslookup: %s: %s\n", server, strerror(errno));
        return 1;
    }
    unsigned char ans[1500];
    ssize_t len = -1;
    for (int attempt = 0; attempt < 2 && len < 0; attempt++) {
        if (send(fd, msg, n, 0) < 0) {
            fprintf(stderr, "nslookup: %s: %s\n", server, strerror(errno));
            return 1;
        }
        struct pollfd p = {fd, POLLIN, 0};
        int ms = timeout * 1000 / 2;
        while (poll(&p, 1, ms) > 0) {
            ssize_t r = recv(fd, ans, sizeof(ans), 0);
            if (r >= 12 && ans[0] == msg[0] && ans[1] == msg[1] && (ans[2] & 0x80)) {
                len = r;
                break;
            }
        }
    }
    close(fd);
    if (len < 0) {
        printf(";; connection timed out; no servers could be reached\n");
        return 1;
    }
    int rcode = ans[3] & 0x0F;
    if (rcode) {
        printf("** server can't find %s: %s\n", query,
               rcode == 3 ? "NXDOMAIN" : rcode == 2 ? "SERVFAIL" : rcode == 5 ? "REFUSED" : "error");
        return 1;
    }
    int qd = ans[4] << 8 | ans[5], an = ans[6] << 8 | ans[7];
    int off = 12;
    char name[300], data[300];
    for (int q = 0; q < qd && off > 0; q++) {
        off = get_name(ans, len, off, name, sizeof(name));
        if (off > 0) off += 4;
    }
    int found = 0;
    for (int a = 0; a < an && off > 0 && off < len; a++) {
        off = get_name(ans, len, off, name, sizeof(name));
        if (off < 0 || off + 10 > len) break;
        int type = ans[off] << 8 | ans[off + 1], rdlen = ans[off + 8] << 8 | ans[off + 9];
        off += 10;
        if (off + rdlen > len) break;
        if (type == T_A && rdlen == 4) {
            if (!found) printf("Name:    %s\n", name);
            printf("Address: %u.%u.%u.%u\n", ans[off], ans[off + 1], ans[off + 2], ans[off + 3]);
            found++;
        } else if (type == T_CNAME && get_name(ans, len, off, data, sizeof(data)) > 0) {
            printf("%s\tcanonical name = %s\n", name, data);
        } else if (type == T_PTR && get_name(ans, len, off, data, sizeof(data)) > 0) {
            printf("%s\tname = %s\n", name, data);
            found++;
        }
        off += rdlen;
    }
    if (!found) {
        printf("*** Can't find %s: No answer\n", query);
        return 1;
    }
    return 0;
}
