// netstat: list the network sockets (from /proc/sockets).
//   netstat [-t] [-u] [-w] [-l]
// -t TCP, -u UDP, -w ping (ICMP) sockets; all of them when none is given.
// -l only listening (and bound) sockets.
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    bool tcp = false, udp = false, icmp = false, listening = false;
    int opt;
    while ((opt = getopt(argc, argv, "tuwlan")) != -1) {
        switch (opt) {
        case 't': tcp = true; break;
        case 'u': udp = true; break;
        case 'w': icmp = true; break;
        case 'l': listening = true; break;
        case 'a': case 'n': break; // all and numeric are what it does anyway
        default: fprintf(stderr, "usage: netstat [-t] [-u] [-w] [-l]\n"); return 2;
        }
    }
    if (!tcp && !udp && !icmp) tcp = udp = icmp = true;
    FILE *f = fopen("/proc/sockets", "r");
    if (!f) {
        perror("netstat: /proc/sockets");
        return 1;
    }
    char line[256];
    bool header = true;
    int shown = 0;
    while (fgets(line, sizeof(line), f)) {
        if (header) {
            fputs(line, stdout);
            header = false;
            continue;
        }
        if (!strncmp(line, "tcp", 3) ? !tcp : !strncmp(line, "udp", 3) ? !udp : !icmp) continue;
        if (listening && !strstr(line, "LISTEN") && !strstr(line, "BOUND") && !strstr(line, " bound")) continue;
        fputs(line, stdout);
        shown++;
    }
    fclose(f);
    if (!shown) printf("(no sockets)\n");
    return 0;
}
