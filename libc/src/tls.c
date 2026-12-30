// Thread-local storage and the main thread's descriptor. Programs are
// static, so all TLS is one block (the PT_TLS segment) copied for each
// thread just below its descriptor.
#include <elf.h>
#include <string.h>
#include <sys/mman.h>
#include "pthread_impl.h"
#include "syscall.h"

size_t __tls_size, __tls_align = 16, __tls_image_size;
const void *__tls_image;
static const Elf64_Phdr *phdrs;
static size_t phnum;
static uintptr_t canary;

const Elf64_Phdr *__program_headers(size_t *n) {
    *n = phnum;
    return phdrs;
}

static size_t round_up(size_t x, size_t a) { return (x + a - 1) & ~(a - 1); }

// Bytes of TLS before the descriptor, keeping the descriptor aligned.
__attribute__((unused)) static size_t tls_offset(void) { return round_up(__tls_size, __tls_align); }

#if defined(__aarch64__)
// ARM: descriptor, 16-byte TCB (where TPIDR_EL0 points), then the TLS block
// at the next multiple of its alignment, as the compiler's code expects.
static size_t tp_align(void) { return __tls_align > 16 ? __tls_align : 16; }

size_t __tls_area_size(void) {
    return __TP_OFFSET + round_up(16, __tls_align) + round_up(__tls_size, 16) + tp_align();
}

struct __pthread *__tls_init_area(void *mem) {
    uintptr_t tp = round_up((uintptr_t)mem + __TP_OFFSET, tp_align());
    struct __pthread *t = (struct __pthread *)(tp - __TP_OFFSET);
    char *tls = (char *)tp + round_up(16, __tls_align);
    memset(t, 0, (size_t)(tls - (char *)t) + __tls_size);
    if (__tls_image_size) memcpy(tls, __tls_image, __tls_image_size);
    t->self = t->self2 = t;
    t->stack_guard = canary;
    return t;
}
#else
size_t __tls_area_size(void) { return tls_offset() + sizeof(struct __pthread) + __tls_align; }

struct __pthread *__tls_init_area(void *mem) {
    uintptr_t p = round_up((uintptr_t)mem, __tls_align) + tls_offset();
    struct __pthread *t = (struct __pthread *)p;
    void *tls = (char *)t - tls_offset();
    memset(tls, 0, tls_offset() + sizeof(*t));
    if (__tls_image_size) memcpy(tls, __tls_image, __tls_image_size);
    t->self = t->self2 = t;
    t->stack_guard = canary;
    return t;
}
#endif

void __tls_setup_main(long *auxv) {
    uintptr_t random = 0;
    for (long *a = auxv; a[0] != AT_NULL; a += 2) {
        if (a[0] == AT_PHDR) phdrs = (const Elf64_Phdr *)a[1];
        else if (a[0] == AT_PHNUM) phnum = a[1];
        else if (a[0] == AT_RANDOM) random = a[1];
    }
    for (size_t i = 0; phdrs && i < phnum; i++)
        if (phdrs[i].p_type == PT_TLS) {
            __tls_image = (const void *)phdrs[i].p_vaddr;
            __tls_image_size = phdrs[i].p_filesz;
            __tls_size = phdrs[i].p_memsz;
            if (phdrs[i].p_align > __tls_align) __tls_align = phdrs[i].p_align;
        }
    if (random) memcpy(&canary, (const void *)random, sizeof(canary));
    canary &= ~(uintptr_t)0xFF; // a zero byte stops string overflows from copying it
    size_t size = round_up(__tls_area_size(), 4096);
    void *mem = (void *)__sc6(SYS_mmap, 0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    struct __pthread *t = __tls_init_area(mem);
    t->tid = (int)__sc0(SYS_gettid);
#if defined(__aarch64__)
    __asm__ volatile("msr tpidr_el0, %0" ::"r"(__thread_pointer(t)));
#else
    __sc2(SYS_arch_prctl, 0x1002 /* ARCH_SET_FS */, (long)t);
#endif
}
