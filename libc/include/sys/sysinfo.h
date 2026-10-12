#pragma once
#include <stdint.h>
struct sysinfo {
    long uptime;
    unsigned long loads[3];
    unsigned long totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    unsigned short procs, __pad;
    unsigned long totalhigh, freehigh;
    unsigned int mem_unit;
    char __f[4];
};
int sysinfo(struct sysinfo *si);
