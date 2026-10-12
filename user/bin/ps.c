// ps: list processes
#include "../lib/ulib.h"

int main(void) {
    struct procinfo p[128];
    int n = proclist(p, 128);
    if (n < 0) {
        perror("proclist");
        return 1;
    }
    printf("  PID  PPID STATE  NAME\n");
    for (int i = 0; i < n; i++)
        printf("%5d %5d %-6s %s\n", p[i].pid, p[i].ppid, p[i].state ? "zombie" : "alive", p[i].name);
    return 0;
}
