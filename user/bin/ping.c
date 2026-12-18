// ping: send ICMP echo requests to a host and report the replies, through a
// ping socket (socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)).
//   ping [-c count] [-i seconds] [-W seconds] [-s size] host
// Without -c it runs until Ctrl+C. Exits 0 if any reply came back.
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static volatile int stop;
static void on_int(int sig) { stop = 1; }

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void usage(void) {
    fprintf(stderr, "usage: ping [-c count] [-i seconds] [-W seconds] [-s size] host\n");
    exit(2);
}

int main(int argc, char **argv) {
    long count = -1, size = 56;
    double interval = 1, wait_s = 2;
    int opt;
    while ((opt = getopt(argc, argv, "c:i:W:s:")) != -1) {
        switch (opt) {
        case 'c': count = atol(optarg); break;
        case 'i': interval = atof(optarg); break;
        case 'W': wait_s = atof(optarg); break;
        case 's': size = atol(optarg); break;
        default: usage();
        }
    }
    if (optind != argc - 1 || count == 0 || size < 0 || size > 1400 || interval < 0.1 || wait_s <= 0) usage();
    const char *host = argv[optind];

    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *res;
    int r = getaddrinfo(host, 0, &hints, &res);
    if (r) {
        fprintf(stderr, "ping: %s: %s\n", host, gai_strerror(r));
        return 2;
    }
    struct sockaddr_in to = *(struct sockaddr_in *)res->ai_addr;
    freeaddrinfo(res);
    char addr[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &to.sin_addr, addr, sizeof(addr));

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if (fd < 0 || connect(fd, (struct sockaddr *)&to, sizeof(to)) < 0) {
        fprintf(stderr, "ping: %s: %s\n", host, strerror(errno));
        return 2;
    }
    signal(SIGINT, on_int);
    printf("PING %s (%s) %ld data bytes\n", host, addr, size);

    long sent = 0, received = 0;
    double min = 0, max = 0, sum = 0, start = now_ms();
    unsigned char pkt[1500], reply[1500];
    while (!stop && (count < 0 || sent < count)) {
        uint16_t seq = sent + 1;
        memset(pkt, 0, 8);
        pkt[0] = 8; // echo request; the kernel fills in the identifier and checksum
        pkt[6] = seq >> 8, pkt[7] = seq;
        for (long i = 0; i < size; i++) pkt[8 + i] = i;
        double t0 = now_ms();
        if (send(fd, pkt, 8 + size, 0) < 0) {
            fprintf(stderr, "ping: sending to %s: %s\n", addr, strerror(errno));
        }
        sent++;
        // wait for this reply, at most -W seconds (or until the next is due)
        double limit = t0 + (count >= 0 && sent == count ? wait_s : (interval > wait_s ? interval : wait_s)) * 1000;
        bool got = false;
        while (!stop) {
            double left = limit - now_ms();
            if (left <= 0) break;
            struct pollfd p = {fd, POLLIN, 0};
            if (poll(&p, 1, (int)left + 1) <= 0) continue;
            ssize_t n = recv(fd, reply, sizeof(reply), 0);
            if (n < 8 || reply[0] != 0) continue;
            uint16_t rseq = reply[6] << 8 | reply[7];
            if (rseq != seq) continue; // a late one
            double ms = now_ms() - t0;
            printf("%zd bytes from %s: icmp_seq=%u time=%.1f ms\n", n, addr, rseq, ms);
            fflush(stdout);
            if (!received || ms < min) min = ms;
            if (ms > max) max = ms;
            sum += ms;
            received++;
            got = true;
            break;
        }
        if (!got && !stop) {
            printf("no reply from %s: icmp_seq=%u\n", addr, seq);
            fflush(stdout);
        }
        if (stop || (count >= 0 && sent >= count)) break;
        // sleep out the rest of the interval
        double next = t0 + interval * 1000, left = next - now_ms();
        if (left > 0) {
            struct pollfd p = {fd, 0, 0};
            poll(&p, 1, (int)left);
        }
    }
    close(fd);
    printf("\n--- %s ping statistics ---\n", host);
    printf("%ld packets transmitted, %ld received, %ld%% packet loss, time %.0fms\n", sent, received,
           sent ? (sent - received) * 100 / sent : 0, now_ms() - start);
    if (received) printf("rtt min/avg/max = %.1f/%.1f/%.1f ms\n", min, sum / received, max);
    return received ? 0 : 1;
}
