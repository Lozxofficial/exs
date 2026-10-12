// free: memory usage in MiB
#include <stdio.h>
#include <sys/sysinfo.h>

int main(void) {
    struct sysinfo si;
    if (sysinfo(&si) < 0) return 1;
    unsigned long total = si.totalram >> 20, fr = si.freeram >> 20;
    printf("         total      used      free\nMem: %9lu %9lu %9lu  (MiB)\n", total, total - fr, fr);
    return 0;
}
