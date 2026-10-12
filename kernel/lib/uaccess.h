// Checked access to user memory from system calls.
//
// Pointers from user space are checked page by page against the current
// process's page tables before the kernel touches them, so a bad pointer
// returns -EFAULT instead of faulting in the kernel.
#pragma once
#include "kernel.h"

#define USER_TOP 0x0000800000000000ULL

bool user_range_ok(const void *ptr, uint64_t len, bool write);
int copy_from_user(void *dst, const void *usrc, uint64_t len);
int copy_to_user(void *udst, const void *src, uint64_t len);
// Copies a NUL-terminated string of at most max-1 characters.
int copy_str_from_user(char *dst, const char *usrc, uint64_t max);
