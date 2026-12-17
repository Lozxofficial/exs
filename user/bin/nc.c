// nc (netcat): connect to a TCP port, or listen on one, and copy standard
// input to the connection and the connection to standard output.
//   nc [-w SECONDS] HOST PORT     connect
//   nc -l [-k] PORT               listen; take one connection (-k: one after another)
//   nc -l -p PORT                 the same, the way some netcats spell it
//   nc -z HOST PORT               only check that the port accepts connections
// When standard input ends, the sending half of the connection is closed; nc
// carries on printing what arrives until the other side closes too.
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int usage(void) {
    fprintf(stderr, "usage: nc [-w SECONDS] HOST PORT | nc -l [-k] [-p] PORT | nc -z HOST PORT\n");
    return 2;
}

static bool write_all(int fd, const char *p, ssize_t len) {
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) return false;
        p += n;
        len -= n;
    }
    return true;
}

// Copies both ways until the peer closes. idle_ms < 0: no limit.
static int relay(int s, int idle_ms) {
    bool in_open = true;
    char buf[4096];
    for (;;) {
        struct pollfd p[2] = {{s, POLLIN, 0}, {0, in_open ? POLLIN : 0, 0}};
        int r = poll(p, in_open ? 2 : 1, idle_ms);
        if (r < 0) {
            if (errno == EINTR) continue;
            return 1;
        }
        if (r == 0) return 0; // -w: idle for too long
        if (p[0].revents) {
            ssize_t n = read(s, buf, sizeof(buf));
            if (n < 0) {
                fprintf(stderr, "nc: %s\n", strerror(errno));
                return 1;
            }
            if (n == 0) return 0; // the other side is done
            if (!write_all(1, buf, n)) return 1;
        }
        if (in_open && p[1].revents) {
            ssize_t n = read(0, buf, sizeof(buf));
            if (n <= 0) {
                in_open = false;
                shutdown(s, SHUT_WR);
            } else if (!write_all(s, buf, n)) {
                fprintf(stderr, "nc: %s\n", strerror(errno));
                return 1;
            }
        }
    }
}

int main(int argc, char **argv) {
    bool listen_mode = false, keep = false, zero = false;
    int idle = -1, opt;
    const char *port_opt = 0;
    while ((opt = getopt(argc, argv, "lkzw:p:vn")) != -1) {
        switch (opt) {
        case 'l': listen_mode = true; break;
        case 'k': keep = true; break;
        case 'z': zero = true; break;
        case 'w': idle = atoi(optarg) * 1000; break;
        case 'p': port_opt = optarg; break;
        case 'v': case 'n': break;
        default: return usage();
        }
    }
    if (listen_mode) {
        const char *port = port_opt ? port_opt : optind < argc ? argv[optind++] : 0;
        if (!port || optind != argc) return usage();
        int ls = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(atoi(port))};
        int one = 1;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(ls, 4) < 0) {
            fprintf(stderr, "nc: port %s: %s\n", port, strerror(errno));
            return 1;
        }
        int rc = 0;
        do {
            struct sockaddr_in peer;
            socklen_t pl = sizeof(peer);
            int s = accept(ls, (struct sockaddr *)&peer, &pl);
            if (s < 0) {
                fprintf(stderr, "nc: accept: %s\n", strerror(errno));
                return 1;
            }
            rc = relay(s, idle);
            close(s);
        } while (keep);
        close(ls);
        return rc;
    }
    if (argc - optind != 2) return usage();
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res;
    int r = getaddrinfo(argv[optind], argv[optind + 1], &hints, &res);
    if (r) {
        fprintf(stderr, "nc: %s: %s\n", argv[optind], gai_strerror(r));
        return 1;
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0 || connect(s, res->ai_addr, res->ai_addrlen) < 0) {
        fprintf(stderr, "nc: %s port %s: %s\n", argv[optind], argv[optind + 1], strerror(errno));
        return 1;
    }
    freeaddrinfo(res);
    if (zero) {
        printf("Connection to %s port %s succeeded\n", argv[optind], argv[optind + 1]);
        close(s);
        return 0;
    }
    int rc = relay(s, idle);
    close(s);
    return rc;
}
