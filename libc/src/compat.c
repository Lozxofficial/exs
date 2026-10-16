// Symbols that code compiled against glibc's headers expects: the
// Kotlin/Native runtime and the GNU C++ library (libstdc++, libgcc's
// unwinder) are built that way. Most map straight onto exs libc.
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <link.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "pthread_impl.h"
#include "syscall.h"

const Elf64_Phdr *__program_headers(size_t *n);

// --- glibc's versioned stat entry points
int __fxstat(int ver, int fd, struct stat *st) { return fstat(fd, st); }
int __xstat(int ver, const char *path, struct stat *st) { return stat(path, st); }
int __lxstat(int ver, const char *path, struct stat *st) { return lstat(path, st); }

// --- C23 / C99 named variants of scanf and strto*
unsigned long __isoc23_strtoul(const char *s, char **end, int base) { return strtoul(s, end, base); }
long __isoc23_strtol(const char *s, char **end, int base) { return strtol(s, end, base); }
long long __isoc23_strtoll(const char *s, char **end, int base) { return strtoll(s, end, base); }
unsigned long long __isoc23_strtoull(const char *s, char **end, int base) { return strtoull(s, end, base); }
int __isoc23_sscanf(const char *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf(s, fmt, ap);
    va_end(ap);
    return r;
}
int __isoc99_sscanf(const char *s, const char *fmt, ...) __attribute__((alias("__isoc23_sscanf")));

// --- _FORTIFY_SOURCE checked functions (the checks are not repeated here)
ssize_t __read_chk(int fd, void *buf, size_t n, size_t buflen) { return read(fd, buf, n); }
int __sprintf_chk(char *s, int flag, size_t slen, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsprintf(s, fmt, ap);
    va_end(ap);
    return r;
}
int __snprintf_chk(char *s, size_t n, int flag, size_t slen, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(s, n, fmt, ap);
    va_end(ap);
    return r;
}
int __vsnprintf_chk(char *s, size_t n, int flag, size_t slen, const char *fmt, va_list ap) {
    return vsnprintf(s, n, fmt, ap);
}
int __vsprintf_chk(char *s, int flag, size_t slen, const char *fmt, va_list ap) { return vsprintf(s, fmt, ap); }
int __fprintf_chk(FILE *f, int flag, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}
int __printf_chk(int flag, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}
int __vfprintf_chk(FILE *f, int flag, const char *fmt, va_list ap) { return vfprintf(f, fmt, ap); }
void *__memcpy_chk(void *d, const void *s, size_t n, size_t dlen) { return memcpy(d, s, n); }
void *__memmove_chk(void *d, const void *s, size_t n, size_t dlen) { return memmove(d, s, n); }
void *__memset_chk(void *d, int c, size_t n, size_t dlen) { return memset(d, c, n); }
char *__strcpy_chk(char *d, const char *s, size_t dlen) { return strcpy(d, s); }
char *__strcat_chk(char *d, const char *s, size_t dlen) { return strcat(d, s); }
char *__strncpy_chk(char *d, const char *s, size_t n, size_t dlen) { return strncpy(d, s, n); }

_Noreturn void __stack_chk_fail(void) {
    static const char msg[] = "*** stack smashing detected ***\n";
    write(2, msg, sizeof(msg) - 1);
    abort();
}
_Noreturn void __chk_fail(void) { abort(); }

// --- the program's own ELF headers, for the C++ exception unwinder

struct dl_find_object {
    unsigned long long dlfo_flags;
    void *dlfo_map_start, *dlfo_map_end;
    void *dlfo_link_map;
    void *dlfo_eh_frame;
    unsigned long long reserved[7];
};

static void image_range(uintptr_t *lo, uintptr_t *hi, void **eh) {
    size_t n;
    const Elf64_Phdr *ph = __program_headers(&n);
    *lo = UINTPTR_MAX, *hi = 0, *eh = 0;
    for (size_t i = 0; ph && i < n; i++) {
        if (ph[i].p_type == PT_LOAD) {
            if (ph[i].p_vaddr < *lo) *lo = ph[i].p_vaddr;
            if (ph[i].p_vaddr + ph[i].p_memsz > *hi) *hi = ph[i].p_vaddr + ph[i].p_memsz;
        } else if (ph[i].p_type == PT_GNU_EH_FRAME) {
            *eh = (void *)ph[i].p_vaddr;
        }
    }
}

int _dl_find_object(void *pc, struct dl_find_object *r) {
    uintptr_t lo, hi;
    void *eh;
    image_range(&lo, &hi, &eh);
    if ((uintptr_t)pc < lo || (uintptr_t)pc >= hi || !eh) return -1;
    memset(r, 0, sizeof(*r));
    r->dlfo_map_start = (void *)lo;
    r->dlfo_map_end = (void *)hi;
    r->dlfo_eh_frame = eh;
    return 0;
}

int dl_iterate_phdr(int (*cb)(struct dl_phdr_info *info, size_t size, void *data), void *data) {
    size_t n;
    struct dl_phdr_info info = {0, "", __program_headers(&n), 0};
    info.dlpi_phnum = (Elf64_Half)n;
    return cb(&info, sizeof(info), data);
}

int dladdr(const void *addr, Dl_info *info) { return 0; }

// --- C++ support: destructors registered at exit, per thread and per program

#define CXA_MAX 256
static struct {
    void (*fn)(void *);
    void *arg;
} cxa[CXA_MAX];
static int ncxa;
static volatile int cxa_lock;
void *__dso_handle = &__dso_handle;

int __cxa_atexit(void (*fn)(void *), void *arg, void *dso) {
    __lock(&cxa_lock);
    if (ncxa == CXA_MAX) {
        __unlock(&cxa_lock);
        return -1;
    }
    cxa[ncxa].fn = fn;
    cxa[ncxa].arg = arg;
    ncxa++;
    __unlock(&cxa_lock);
    return 0;
}

static void call_plain(void *fn) { ((void (*)(void))fn)(); }
int atexit(void (*fn)(void)) { return __cxa_atexit(call_plain, (void *)fn, 0); }

void __run_atexit(void) {
    for (;;) {
        __lock(&cxa_lock);
        if (!ncxa) {
            __unlock(&cxa_lock);
            return;
        }
        ncxa--;
        void (*fn)(void *) = cxa[ncxa].fn;
        void *arg = cxa[ncxa].arg;
        __unlock(&cxa_lock);
        fn(arg);
    }
}

// thread_local objects with destructors: run when their thread exits
struct tdtor {
    void (*fn)(void *);
    void *obj;
    struct tdtor *next;
};
static _Thread_local struct tdtor *thread_dtors;

int __cxa_thread_atexit_impl(void (*fn)(void *), void *obj, void *dso) {
    struct tdtor *d = malloc(sizeof(*d));
    if (!d) return -1;
    d->fn = fn;
    d->obj = obj;
    d->next = thread_dtors;
    thread_dtors = d;
    return 0;
}

void __run_thread_atexit(void) {
    while (thread_dtors) {
        struct tdtor *d = thread_dtors;
        thread_dtors = d->next;
        d->fn(d->obj);
        free(d);
    }
}

// --- randomness, processors, messages and the rest

int getentropy(void *buf, size_t n) {
    if (n > 256) {
        errno = EIO;
        return -1;
    }
    return __ret(__sc3(SYS_getrandom, buf, n, 0)) < 0 ? -1 : 0;
}
ssize_t getrandom(void *buf, size_t n, unsigned flags) { return __ret(__sc3(SYS_getrandom, buf, n, flags)); }
void arc4random_buf(void *buf, size_t n) {
    while (n) {
        long r = __sc3(SYS_getrandom, buf, n, 0);
        if (r <= 0) continue;
        buf = (char *)buf + r;
        n -= r;
    }
}
uint32_t arc4random(void) {
    uint32_t v;
    arc4random_buf(&v, sizeof(v));
    return v;
}
uint32_t arc4random_uniform(uint32_t bound) {
    if (bound < 2) return 0;
    uint32_t min = -bound % bound, r;
    do r = arc4random();
    while (r < min);
    return r % bound;
}

int get_nprocs(void) { return 1; }
int get_nprocs_conf(void) { return 1; }

char *gettext(const char *msg) { return (char *)msg; }
char *dgettext(const char *domain, const char *msg) { return (char *)msg; }
char *dcgettext(const char *domain, const char *msg, int category) { return (char *)msg; }

char *secure_getenv(const char *name) { return getenv(name); }

// GNU strerror_r returns the message (C++ libraries are built against this one).
char *strerror_r(int err, char *buf, size_t len) {
    const char *m = strerror(err);
    if (!buf || !len) return (char *)m;
    snprintf(buf, len, "%s", m);
    return buf;
}
int __xpg_strerror_r(int err, char *buf, size_t len) {
    if (!len) return ERANGE;
    snprintf(buf, len, "%s", strerror(err));
    return 0;
}

long syscall(long n, ...) {
    va_list ap;
    va_start(ap, n);
    long a = va_arg(ap, long), b = va_arg(ap, long), c = va_arg(ap, long), d = va_arg(ap, long),
         e = va_arg(ap, long), f = va_arg(ap, long);
    va_end(ap);
    return __ret(__syscall6(n, a, b, c, d, e, f));
}

int bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }

int getrusage(int who, struct rusage *u) {
    memset(u, 0, sizeof(*u));
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts); // no per-process accounting is exposed yet: report uptime
    u->ru_utime.tv_sec = ts.tv_sec;
    u->ru_utime.tv_usec = ts.tv_nsec / 1000;
    return 0;
}

void *memalign(size_t align, size_t size) {
    void *p;
    return posix_memalign(&p, align < sizeof(void *) ? sizeof(void *) : align, size) ? 0 : p;
}

// Classification functions (math.h has them as macros).
int isnan(double x) { return __builtin_isnan(x); }
int isinf(double x) { return __builtin_isinf_sign(x); }
int __isnan(double x) { return __builtin_isnan(x); }
int __isinf(double x) { return __builtin_isinf_sign(x); }
int __isnanf(float x) { return __builtin_isnan(x); }
int __isinff(float x) { return __builtin_isinf_sign(x); }
int __finite(double x) { return __builtin_isfinite(x); }
