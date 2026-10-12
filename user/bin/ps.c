// ps: list processes
#include <exs.h>
#include <stdio.h>

int main(void) {
    struct exs_procinfo p[128];
    int n = exs_proclist(p, 128);
    if (n < 0) {
        perror("ps");
        return 1;
    }
    printf("  PID  PPID STATE  NAME\n");
    for (int i = 0; i < n; i++)
        printf("%5d %5d %-6s %s\n", p[i].pid, p[i].ppid, p[i].state ? "zombie" : "alive", p[i].name);
    return 0;
}
