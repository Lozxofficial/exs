// exs-specific system calls.
#pragma once
#include <stdint.h>

struct exs_procinfo {
    int32_t pid, ppid, state, _pad;
    char name[32];
    uint64_t cpu_ticks; // timer ticks (100 per second) spent running
    uint64_t mem_kib;   // private memory in KiB
};
// Fills buf with up to max running processes; returns how many.
int exs_proclist(struct exs_procinfo *buf, int max);
// Timer ticks (100 per second) the CPU was idle, and since boot.
int exs_cpustat(uint64_t *idle, uint64_t *total);
// Log every system call this process (and what it forks or execs) makes to the
// kernel console: on != 0 starts, 0 stops.
int exs_trace(int on);
