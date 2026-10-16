// Programs are linked statically, so there is nothing to load; dladdr()
// just says it found nothing.
#pragma once
typedef struct {
    const char *dli_fname;
    void *dli_fbase;
    const char *dli_sname;
    void *dli_saddr;
} Dl_info;
int dladdr(const void *addr, Dl_info *info);
