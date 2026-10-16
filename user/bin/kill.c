// kill [-SIGNAL] pid...: send a signal (default SIGTERM) to processes
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    int sig = SIGTERM, i = 1;
    if (argc > 1 && argv[1][0] == '-') {
        const char *s = argv[1] + 1;
        if (!strcmp(s, "KILL")) sig = SIGKILL;
        else if (!strcmp(s, "TERM")) sig = SIGTERM;
        else if (!strcmp(s, "INT")) sig = SIGINT;
        else if (!strcmp(s, "HUP")) sig = SIGHUP;
        else sig = atoi(s);
        i = 2;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: kill [-SIGNAL] pid...\n");
        return 2;
    }
    int status = 0;
    for (; i < argc; i++)
        if (kill(atoi(argv[i]), sig) < 0) {
            fprintf(stderr, "kill: %s: ", argv[i]);
            perror(0);
            status = 1;
        }
    return status;
}
