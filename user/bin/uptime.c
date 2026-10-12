#include <stdio.h>
#include <sys/sysinfo.h>

int main(void) {
    struct sysinfo si;
    if (sysinfo(&si) < 0) return 1;
    printf("up %ld min %ld s\n", si.uptime / 60, si.uptime % 60);
    return 0;
}
