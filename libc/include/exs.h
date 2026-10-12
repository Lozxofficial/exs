// exs-specific system calls.
#pragma once
#include <stdint.h>

struct exs_procinfo {
    int32_t pid, ppid, state, _pad;
    char name[32];
};
// Fills buf with up to max running processes; returns how many.
int exs_proclist(struct exs_procinfo *buf, int max);
