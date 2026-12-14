// Thin wrappers around system calls.
#include <dirent.h>
#include <exs.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/reboot.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "syscall.h"

ssize_t read(int fd, void *buf, size_t n) { return __ret(__sc3(SYS_read, fd, buf, n)); }
ssize_t write(int fd, const void *buf, size_t n) { return __ret(__sc3(SYS_write, fd, buf, n)); }
int open(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    return __ret(__sc3(SYS_open, path, flags, mode));
}
int creat(const char *path, mode_t mode) { return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode); }
int close(int fd) { return __ret(__sc1(SYS_close, fd)); }
off_t lseek(int fd, off_t off, int whence) { return __ret(__sc3(SYS_lseek, fd, off, whence)); }
int dup(int fd) { return __ret(__sc1(SYS_dup, fd)); }
int dup2(int oldfd, int newfd) { return __ret(__sc2(SYS_dup2, oldfd, newfd)); }
int pipe(int fds[2]) { return __ret(__sc1(SYS_pipe, fds)); }
int fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    long arg = va_arg(ap, long);
    va_end(ap);
    return __ret(__sc3(SYS_fcntl, fd, cmd, arg));
}
int ftruncate(int fd, off_t len) { return __ret(__sc2(SYS_ftruncate, fd, len)); }
int truncate(const char *path, off_t len) { return __ret(__sc2(SYS_truncate, path, len)); }
int fsync(int fd) { return __ret(__sc1(SYS_fsync, fd)); }
void sync(void) { __sc0(SYS_sync); }
int reboot(int cmd) { return __ret(__sc3(SYS_reboot, 0xfee1dead, 672274793, (unsigned)cmd)); }
int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    return __ret(__sc3(SYS_ioctl, fd, req, arg));
}
int isatty(int fd) {
    struct termios t;
    return tcgetattr(fd, &t) == 0;
}
int access(const char *path, int mode) { return __ret(__sc2(SYS_access, path, mode)); }
int stat(const char *path, struct stat *st) { return __ret(__sc2(SYS_stat, path, st)); }
int lstat(const char *path, struct stat *st) { return __ret(__sc2(SYS_lstat, path, st)); }
int fstat(int fd, struct stat *st) { return __ret(__sc2(SYS_fstat, fd, st)); }
int mkdir(const char *path, mode_t mode) { return __ret(__sc2(SYS_mkdir, path, mode)); }
int chmod(const char *path, mode_t mode) { return __ret(__sc2(SYS_chmod, path, mode)); }
mode_t umask(mode_t mask) { return (mode_t)__sc1(SYS_umask, mask); }
int unlink(const char *path) { return __ret(__sc1(SYS_unlink, path)); }
int rmdir(const char *path) { return __ret(__sc1(SYS_rmdir, path)); }
int rename(const char *from, const char *to) { return __ret(__sc2(SYS_rename, from, to)); }
int chdir(const char *path) { return __ret(__sc1(SYS_chdir, path)); }
char *getcwd(char *buf, size_t size) { return __ret(__sc2(SYS_getcwd, buf, size)) < 0 ? 0 : buf; }
int link(const char *from, const char *to) { errno = ENOSYS; return -1; }
int symlink(const char *from, const char *to) { return __ret(__sc2(SYS_symlink, from, to)); }
ssize_t readlink(const char *path, char *buf, size_t size) { return __ret(__sc3(SYS_readlink, path, buf, size)); }
int getdents64(int fd, void *buf, size_t n) { return __ret(__sc3(SYS_getdents64, fd, buf, n)); }

pid_t fork(void) { return __ret(__sc0(SYS_fork)); }
int execve(const char *path, char *const argv[], char *const envp[]) {
    return __ret(__sc3(SYS_execve, path, argv, envp));
}
pid_t waitpid(pid_t pid, int *status, int options) { return __ret(__sc4(SYS_wait4, pid, status, options, 0)); }
pid_t wait(int *status) { return waitpid(-1, status, 0); }
pid_t getpid(void) { return __sc0(SYS_getpid); }
pid_t getppid(void) { return __sc0(SYS_getppid); }
uid_t getuid(void) { return __sc0(SYS_getuid); }
uid_t geteuid(void) { return __sc0(SYS_geteuid); }
gid_t getgid(void) { return __sc0(SYS_getgid); }
gid_t getegid(void) { return __sc0(SYS_getegid); }
int kill(pid_t pid, int sig) { return __ret(__sc2(SYS_kill, pid, sig)); }
int uname(struct utsname *u) { return __ret(__sc1(SYS_uname, u)); }
int sysinfo(struct sysinfo *si) { return __ret(__sc1(SYS_sysinfo, si)); }
int exs_proclist(struct exs_procinfo *buf, int max) { return __ret(__sc2(SYS_exs_proclist, buf, max)); }
int exs_cpustat(uint64_t *idle, uint64_t *total) { return __ret(__sc2(SYS_exs_cpustat, idle, total)); }
int exs_trace(int on) { return __ret(__sc1(SYS_exs_trace, on)); }
int gethostname(char *name, size_t len) {
    struct utsname u;
    if (uname(&u) < 0) return -1;
    size_t n = 0;
    while (u.nodename[n] && n + 1 < len) name[n] = u.nodename[n], n++;
    if (len) name[n] = 0;
    return 0;
}
int sethostname(const char *name, size_t len) { return __ret(__sc2(SYS_sethostname, name, len)); }
long sysconf(int name) {
    switch (name) {
    case _SC_PAGESIZE: return 4096;
    case _SC_CLK_TCK: return 100;
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF: return 1;
    }
    errno = EINVAL;
    return -1;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    long r = __syscall6(SYS_mmap, (long)addr, len, prot, flags, fd, off);
    return __ret(r) == -1 ? MAP_FAILED : (void *)r;
}
int munmap(void *addr, size_t len) { return __ret(__sc2(SYS_munmap, addr, len)); }
int mprotect(void *addr, size_t len, int prot) { return __ret(__sc3(SYS_mprotect, addr, len, prot)); }

static uintptr_t cur_brk;
int brk(void *addr) {
    uintptr_t got = __sc1(SYS_brk, addr);
    cur_brk = got;
    if (got != (uintptr_t)addr) {
        errno = ENOMEM;
        return -1;
    }
    return 0;
}
void *sbrk(intptr_t inc) {
    if (!cur_brk) cur_brk = __sc1(SYS_brk, 0);
    uintptr_t old = cur_brk;
    if (inc && brk((void *)(old + inc)) < 0) return (void *)-1;
    return (void *)old;
}

int clock_gettime(clockid_t clk, struct timespec *ts) { return __ret(__sc2(SYS_clock_gettime, clk, ts)); }
int gettimeofday(struct timeval *tv, void *tz) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) < 0) return -1;
    if (tv) tv->tv_sec = ts.tv_sec, tv->tv_usec = ts.tv_nsec / 1000;
    return 0;
}
int nanosleep(const struct timespec *req, struct timespec *rem) { return __ret(__sc2(SYS_nanosleep, req, rem)); }
unsigned sleep(unsigned seconds) {
    struct timespec ts = {seconds, 0};
    nanosleep(&ts, 0);
    return 0;
}
int usleep(useconds_t usec) {
    struct timespec ts = {usec / 1000000, (long)(usec % 1000000) * 1000};
    return nanosleep(&ts, 0);
}

int tcgetattr(int fd, struct termios *t) { return ioctl(fd, TCGETS, t); }
int tcsetattr(int fd, int when, const struct termios *t) { return ioctl(fd, TCSETS + when, t); }
void cfmakeraw(struct termios *t) {
    t->c_iflag &= ~(ICRNL | IXON);
    t->c_oflag &= ~OPOST;
    t->c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

// --- signals ---

void __sigreturn(void); // sigreturn.S: what a handler returns into

int sigaction(int sig, const struct sigaction *act, struct sigaction *old) {
    struct sigaction k;
    if (act) {
        k = *act;
        k.sa_flags |= SA_RESTORER;
        k.sa_restorer = __sigreturn;
    }
    return __ret(__sc4(SYS_rt_sigaction, sig, act ? &k : 0, old, sizeof(sigset_t)));
}
sighandler_t signal(int sig, sighandler_t handler) {
    struct sigaction sa = {.sa_handler = handler, .sa_flags = SA_RESTART}, old;
    if (sigaction(sig, &sa, &old) < 0) return SIG_ERR;
    return old.sa_handler;
}
int sigprocmask(int how, const sigset_t *set, sigset_t *old) {
    return __ret(__sc4(SYS_rt_sigprocmask, how, set, old, sizeof(sigset_t)));
}
int sigsuspend(const sigset_t *mask) { return __ret(__sc2(SYS_rt_sigsuspend, mask, sizeof(sigset_t))); }
int sigpending(sigset_t *set) { return __ret(__sc2(SYS_rt_sigpending, set, sizeof(sigset_t))); }
int sigaltstack(const stack_t *ss, stack_t *old) { return __ret(__sc2(SYS_sigaltstack, ss, old)); }
int raise(int sig) { return __ret(__sc3(SYS_tgkill, getpid(), __sc0(SYS_gettid), sig)); }
int pause(void) { return __ret(__sc0(SYS_pause)); }
unsigned alarm(unsigned seconds) { return __sc1(SYS_alarm, seconds); }
pid_t getpgrp(void) { return __sc0(SYS_getpgrp); }
int setpgid(pid_t pid, pid_t pgid) { return __ret(__sc2(SYS_setpgid, pid, pgid)); }
pid_t setsid(void) { return __ret(__sc0(SYS_setsid)); }
pid_t tcgetpgrp(int fd) {
    pid_t pg;
    return ioctl(fd, 0x540F, &pg) < 0 ? -1 : pg; // TIOCGPGRP
}
int tcsetpgrp(int fd, pid_t pg) { return ioctl(fd, 0x5410, &pg); } // TIOCSPGRP
int sigemptyset(sigset_t *s) { *s = 0; return 0; }
int sigfillset(sigset_t *s) { *s = ~(sigset_t)0; return 0; }
int sigaddset(sigset_t *s, int sig) { *s |= 1ULL << (sig - 1); return 0; }
int sigdelset(sigset_t *s, int sig) { *s &= ~(1ULL << (sig - 1)); return 0; }
int sigismember(const sigset_t *s, int sig) { return (*s >> (sig - 1)) & 1; }

// --- directories ---

struct __dir {
    int fd;
    int pos, len;
    char buf[4096];
    struct dirent ent;
};

DIR *opendir(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return 0;
    extern void *malloc(size_t);
    DIR *d = malloc(sizeof(DIR));
    if (!d) {
        close(fd);
        errno = ENOMEM;
        return 0;
    }
    d->fd = fd;
    d->pos = d->len = 0;
    return d;
}

struct dirent *readdir(DIR *d) {
    if (d->pos >= d->len) {
        int n = getdents64(d->fd, d->buf, sizeof(d->buf));
        if (n <= 0) return 0;
        d->len = n;
        d->pos = 0;
    }
    struct {
        uint64_t ino;
        int64_t off;
        uint16_t reclen;
        uint8_t type;
        char name[];
    } *raw = (void *)(d->buf + d->pos);
    d->pos += raw->reclen;
    d->ent.d_ino = raw->ino;
    d->ent.d_off = raw->off;
    d->ent.d_reclen = sizeof(d->ent);
    d->ent.d_type = raw->type;
    size_t i = 0;
    for (; raw->name[i] && i < sizeof(d->ent.d_name) - 1; i++) d->ent.d_name[i] = raw->name[i];
    d->ent.d_name[i] = 0;
    return &d->ent;
}

int closedir(DIR *d) {
    extern void free(void *);
    int r = close(d->fd);
    free(d);
    return r;
}

void rewinddir(DIR *d) {
    lseek(d->fd, 0, SEEK_SET);
    d->pos = d->len = 0;
}

int dirfd(DIR *d) { return d->fd; }
