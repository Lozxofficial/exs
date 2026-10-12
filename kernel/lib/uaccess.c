#include "lib/uaccess.h"
#include "lib/errno.h"
#include "mm/mm.h"
#include "proc/sched.h"

bool user_range_ok(const void *ptr, uint64_t len, bool write) {
    uint64_t start = (uint64_t)ptr, end = start + len;
    if (end < start || end > USER_TOP) return false;
    struct process *p = thread_current()->proc;
    if (!p) return false;
    for (uint64_t va = PAGE_DOWN(start); va < end; va += PAGE_SIZE) {
        uint64_t flags;
        if (!vmm_translate(p->pml4, va, &flags)) return false;
        if (!(flags & PTE_U) || (write && !(flags & PTE_W))) return false;
    }
    return true;
}

int copy_from_user(void *dst, const void *usrc, uint64_t len) {
    if (!user_range_ok(usrc, len, false)) return -EFAULT;
    memcpy(dst, usrc, len);
    return 0;
}

int copy_to_user(void *udst, const void *src, uint64_t len) {
    if (!user_range_ok(udst, len, true)) return -EFAULT;
    memcpy(udst, src, len);
    return 0;
}

int copy_str_from_user(char *dst, const char *usrc, uint64_t max) {
    for (uint64_t i = 0; i < max; i++) {
        // re-check whenever the string crosses into a new page
        if (i == 0 || ((uint64_t)(usrc + i) & 0xFFF) == 0)
            if (!user_range_ok(usrc + i, 1, false)) return -EFAULT;
        dst[i] = usrc[i];
        if (!dst[i]) return 0;
    }
    return -ENAMETOOLONG;
}
