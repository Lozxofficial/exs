// Raw system calls (Linux x86_64 numbers, on both PCs and ARM; the registers
// are each CPU's own) and errno handling.
#pragma once
#include <stdint.h>
#include <errno.h>

#if defined(__aarch64__)
// SVC #0: number in x8, arguments in x0-x5, result in x0.
static inline long __syscall6(long n, long a, long b, long c, long d, long e, long f) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    return x0;
}
#else
static inline long __syscall6(long n, long a, long b, long c, long d, long e, long f) {
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    long ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}
#endif
#define __sc0(n) __syscall6(n, 0, 0, 0, 0, 0, 0)
#define __sc1(n, a) __syscall6(n, (long)(a), 0, 0, 0, 0, 0)
#define __sc2(n, a, b) __syscall6(n, (long)(a), (long)(b), 0, 0, 0, 0)
#define __sc3(n, a, b, c) __syscall6(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define __sc4(n, a, b, c, d) __syscall6(n, (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define __sc6(n, a, b, c, d, e, f) __syscall6(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))

// Turns a raw kernel result into the libc convention: -1 and errno.
static inline long __ret(long r) {
    if (r < 0 && r > -4096) {
        errno = (int)-r;
        return -1;
    }
    return r;
}

enum {
    SYS_read = 0, SYS_write = 1, SYS_open = 2, SYS_close = 3, SYS_stat = 4, SYS_fstat = 5,
    SYS_lstat = 6, SYS_lseek = 8, SYS_mmap = 9, SYS_mprotect = 10, SYS_munmap = 11, SYS_brk = 12,
    SYS_ioctl = 16, SYS_access = 21, SYS_pipe = 22, SYS_sched_yield = 24, SYS_dup = 32,
    SYS_dup2 = 33, SYS_nanosleep = 35, SYS_getpid = 39, SYS_fork = 57, SYS_execve = 59,
    SYS_exit = 60, SYS_wait4 = 61, SYS_kill = 62, SYS_uname = 63, SYS_fcntl = 72, SYS_fsync = 74,
    SYS_truncate = 76, SYS_ftruncate = 77, SYS_getcwd = 79, SYS_chdir = 80, SYS_rename = 82,
    SYS_mkdir = 83, SYS_rmdir = 84, SYS_unlink = 87, SYS_symlink = 88, SYS_readlink = 89, SYS_chmod = 90,
    SYS_umask = 95, SYS_gettimeofday = 96, SYS_sysinfo = 99, SYS_getuid = 102, SYS_getgid = 104,
    SYS_geteuid = 107, SYS_getegid = 108, SYS_getppid = 110, SYS_getdents64 = 217,
    SYS_clock_gettime = 228, SYS_poll = 7, SYS_select = 23, SYS_socket = 41, SYS_connect = 42,
    SYS_accept = 43, SYS_sendto = 44, SYS_recvfrom = 45, SYS_sendmsg = 46, SYS_recvmsg = 47,
    SYS_shutdown = 48, SYS_bind = 49, SYS_listen = 50, SYS_getsockname = 51, SYS_getpeername = 52,
    SYS_socketpair = 53, SYS_setsockopt = 54, SYS_getsockopt = 55, SYS_accept4 = 288, SYS_pipe2 = 293, SYS_exit_group = 231, SYS_arch_prctl = 158, SYS_gettid = 186, SYS_futex = 202, SYS_set_tid_address = 218, SYS_tgkill = 234,
    SYS_getrandom = 318, SYS_prctl = 157, SYS_madvise = 28, SYS_clone = 56, SYS_getrusage = 98,
    SYS_sethostname = 170, SYS_sync = 162, SYS_reboot = 169,
    SYS_rt_sigaction = 13, SYS_rt_sigprocmask = 14, SYS_rt_sigreturn = 15, SYS_rt_sigsuspend = 130,
    SYS_rt_sigpending = 127, SYS_sigaltstack = 131, SYS_pause = 34, SYS_alarm = 37, SYS_getpgrp = 111,
    SYS_setpgid = 109, SYS_setsid = 112,
    SYS_exs_proclist = 1000, SYS_exs_cpustat = 1001, SYS_exs_trace = 1002,
};
