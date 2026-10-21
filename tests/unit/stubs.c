/* What the exs code under test needs from the rest of exs, on the host: the
 * system calls behind malloc get real memory, everything else fails the way
 * exs does when a call is not possible. The code under test has every symbol
 * renamed to exs_<name> (kexs_ for the kernel), see unit.mk. */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>

int exs_errno;
int *exs___errno_location(void) { return &exs_errno; }
const char *exs___progname = "unit";
char *exs_environ_init[] = {"HOME=/", "PATH=/bin:/usr/bin", 0};
char **exs_environ = exs_environ_init;
void *exs_stdin, *exs_stdout, *exs_stderr;

/* malloc's memory: a 64 MiB arena for brk and the host's mmap for big blocks */
static char arena[64 << 20] __attribute__((aligned(4096)));
static size_t brk_used;
size_t unit_sbrk_limit = sizeof arena; /* tests lower it to see malloc fail */

void *exs_sbrk(intptr_t inc) {
    if (inc < 0 ? (size_t)-inc > brk_used : brk_used + (size_t)inc > unit_sbrk_limit) {
        exs_errno = 12; /* ENOMEM */
        return (void *)-1;
    }
    void *old = arena + brk_used;
    brk_used += inc;
    return old;
}

int unit_mmap_fail; /* tests set it to see malloc fail */
void *exs_mmap(void *addr, size_t len, int prot, int flags, int fd, long off) {
    if (unit_mmap_fail) {
        exs_errno = 12;
        return MAP_FAILED;
    }
    return mmap(addr, len, prot, flags, fd, off);
}
int exs_munmap(void *addr, size_t len) { return munmap(addr, len); }
void exs___lock(volatile int *l) { (void)l; }
void exs___unlock(volatile int *l) { (void)l; }

/* calls that need a running exs: they fail */
#define FAIL_INT(name, ...) int exs_##name(__VA_ARGS__) { exs_errno = 38; return -1; } /* ENOSYS */
FAIL_INT(access, const char *p, int m)
FAIL_INT(execve, const char *p, char *const *a, char *const *e)
FAIL_INT(fork, void)
FAIL_INT(mkdir, const char *p, int m)
FAIL_INT(raise, int s)
FAIL_INT(waitpid, int pid, int *st, int o)
FAIL_INT(fflush, void *f)
FAIL_INT(ferror, void *f)
FAIL_INT(fgetc, void *f)
FAIL_INT(ungetc, int c, void *f)
int unit_stat_ok; /* tests set it to make every path exist */
int exs_stat(const char *p, void *st) {
    (void)p; (void)st;
    if (unit_stat_ok) return 0;
    exs_errno = 2; /* ENOENT */
    return -1;
}
long exs_write(int fd, const void *p, size_t n) { (void)fd; (void)p; return (long)n; }
size_t exs_fwrite(const void *p, size_t s, size_t n, void *f) { (void)p; (void)s; (void)f; return n; }
char *exs_getcwd(char *b, size_t n) { (void)b; (void)n; exs_errno = 38; return 0; }
int exs_getpid(void) { return 42; }
void exs__exit(int code) { (void)code; __builtin_trap(); }

/* a fixed clock: 2026-10-16 12:34:56 UTC */
struct exs_timespec { long tv_sec, tv_nsec; };
long unit_clock_sec = 1792154096; /* tests move the clock on */
int exs_clock_gettime(int clk, struct exs_timespec *ts) {
    (void)clk;
    ts->tv_sec = unit_clock_sec;
    ts->tv_nsec = 500000000;
    return 0;
}

/* The time zone files localtime reads: tests set what they hold (0: no such file). */
const char *unit_usr_timezone, *unit_etc_timezone;
static const char *open_text;
static size_t open_pos;
int exs_open(const char *p, int f, ...) {
    (void)f;
    const char *text = 0;
    if (!strcmp(p, "/usr/etc/timezone")) text = unit_usr_timezone;
    if (!strcmp(p, "/etc/timezone")) text = unit_etc_timezone;
    if (!text) {
        exs_errno = 2; /* ENOENT */
        return -1;
    }
    open_text = text;
    open_pos = 0;
    return 99;
}
long exs_read(int fd, void *buf, unsigned long n) {
    if (fd != 99 || !open_text) {
        exs_errno = 9; /* EBADF */
        return -1;
    }
    size_t left = strlen(open_text) - open_pos;
    if (n > left) n = left;
    memcpy(buf, open_text + open_pos, n);
    open_pos += n;
    return (long)n;
}
int exs_close(int fd) {
    if (fd == 99) open_text = 0;
    return 0;
}
