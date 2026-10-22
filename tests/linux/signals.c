// Signal checks for exs's Linux compatibility, built on the host with the
// host's own C library (glibc or musl, statically linked) and run unmodified
// on exs: handlers with siginfo, the saved registers and FPU state coming
// back after a handler, SA_RESTART, the alternate stack, masks and pending
// signals, sigsuspend, sigtimedwait, alarm and setitimer, SIGCHLD, SIGPIPE,
// and a fault caught by its handler. Prints one line per check and
// "signals: all passed" at the end.
#define _GNU_SOURCE
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#pragma GCC diagnostic ignored "-Wunused-result"

static int failures;

static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) failures++;
}

static volatile sig_atomic_t got, got_code, got_pid;
static volatile void *got_addr;

static void on_info(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    got = sig;
    got_code = si->si_code;
    got_pid = si->si_pid;
}

static void on_plain(int sig) { got = sig; }

static void handle(int sig, void (*fn)(int), int flags) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fn;
    sa.sa_flags = flags;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, 0);
}

static void handle_info(int sig, void (*fn)(int, siginfo_t *, void *), int flags) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = fn;
    sa.sa_flags = flags | SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, 0);
}

// A handler that wrecks the FPU and SSE registers; the interrupted code
// must not notice.
static void on_clobber(int sig) {
    volatile double x = 1e300;
    for (int i = 0; i < 8; i++) x = x * x;
    got = sig;
}

static jmp_buf segv_jump;
static char altstack[64 * 1024];
static volatile int on_alt;

static void on_segv(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    got = sig;
    got_addr = si->si_addr;
    char here;
    on_alt = &here >= altstack && &here < altstack + sizeof(altstack);
    siglongjmp(segv_jump, 1);
}

int main(void) {
    // A handler with siginfo, from kill() and from raise().
    handle_info(SIGUSR1, on_info, 0);
    got = 0;
    kill(getpid(), SIGUSR1);
    check(got == SIGUSR1 && got_code == SI_USER && got_pid == getpid(), "kill runs the handler with siginfo");
    got = 0;
    raise(SIGUSR1);
    check(got == SIGUSR1 && got_code == SI_TKILL, "raise (tgkill) runs the handler");

    // Registers and FPU state survive a handler.
    handle(SIGUSR2, on_clobber, 0);
    volatile double before = 3.25;
    double sum = 0;
    for (int i = 0; i < 4; i++) {
        sum += before * i;
        if (i == 2) raise(SIGUSR2);
    }
    check(sum == 3.25 * 6 && got == SIGUSR2, "floating point state is restored after a handler");

    // A blocked signal waits until it is unblocked.
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, &old);
    got = 0;
    raise(SIGUSR1);
    sigset_t pend;
    sigpending(&pend);
    check(got == 0 && sigismember(&pend, SIGUSR1), "a blocked signal is pending, not delivered");
    sigprocmask(SIG_SETMASK, &old, 0);
    check(got == SIGUSR1, "unblocking delivers it");

    // SIG_IGN, and SIG_DFL for a signal whose default is to ignore it.
    signal(SIGUSR2, SIG_IGN);
    raise(SIGUSR2);
    signal(SIGWINCH, SIG_DFL);
    raise(SIGWINCH);
    check(1, "ignored signals do nothing");

    // SA_RESTART: a read from a pipe interrupted by a signal carries on;
    // without it the read fails with EINTR.
    int fds[2];
    pipe(fds);
    pid_t child = fork();
    if (child == 0) {
        usleep(200000);
        kill(getppid(), SIGUSR1);
        usleep(200000);
        write(fds[1], "x", 1);
        _exit(0);
    }
    handle(SIGUSR1, on_plain, SA_RESTART);
    got = 0;
    char c = 0;
    ssize_t n = read(fds[0], &c, 1);
    check(n == 1 && c == 'x' && got == SIGUSR1, "SA_RESTART restarts an interrupted read");
    waitpid(child, 0, 0);

    child = fork();
    if (child == 0) {
        usleep(200000);
        kill(getppid(), SIGUSR1);
        _exit(0);
    }
    handle(SIGUSR1, on_plain, 0);
    got = 0;
    errno = 0;
    n = read(fds[0], &c, 1);
    check(n == -1 && errno == EINTR && got == SIGUSR1, "without SA_RESTART the read fails with EINTR");
    waitpid(child, 0, 0);

    // SIGCHLD when a child exits, and sigsuspend waiting for it.
    handle(SIGCHLD, on_plain, 0);
    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigprocmask(SIG_BLOCK, &set, &old);
    got = 0;
    child = fork();
    if (child == 0) _exit(7);
    sigset_t wait_mask = old;
    sigdelset(&wait_mask, SIGCHLD);
    sigsuspend(&wait_mask);
    sigprocmask(SIG_SETMASK, &old, 0);
    int status = 0;
    waitpid(child, &status, 0);
    check(got == SIGCHLD && WIFEXITED(status) && WEXITSTATUS(status) == 7, "SIGCHLD wakes sigsuspend");
    signal(SIGCHLD, SIG_DFL);

    // sigtimedwait takes a blocked signal without running a handler.
    sigemptyset(&set);
    sigaddset(&set, SIGUSR2);
    sigprocmask(SIG_BLOCK, &set, &old);
    raise(SIGUSR2);
    siginfo_t si;
    struct timespec ts = {1, 0};
    int s = sigtimedwait(&set, &si, &ts);
    check(s == SIGUSR2 && si.si_signo == SIGUSR2, "sigtimedwait takes a pending signal");
    ts.tv_sec = 0;
    ts.tv_nsec = 50000000;
    errno = 0;
    s = sigtimedwait(&set, &si, &ts);
    check(s == -1 && errno == EAGAIN, "sigtimedwait times out");
    sigprocmask(SIG_SETMASK, &old, 0);

    // alarm() and setitimer() send SIGALRM; pause() waits for it.
    handle(SIGALRM, on_plain, 0);
    got = 0;
    alarm(1);
    pause();
    check(got == SIGALRM, "alarm wakes pause");
    struct itimerval it = {{0, 100000}, {0, 100000}};
    setitimer(ITIMER_REAL, &it, 0);
    int ticks = 0;
    while (ticks < 3) {
        got = 0;
        pause();
        if (got == SIGALRM) ticks++;
    }
    memset(&it, 0, sizeof(it));
    setitimer(ITIMER_REAL, &it, 0);
    check(ticks == 3, "setitimer repeats");

    // nanosleep cut short by a signal reports the time left.
    child = fork();
    if (child == 0) {
        usleep(200000);
        kill(getppid(), SIGUSR1);
        _exit(0);
    }
    handle(SIGUSR1, on_plain, 0);
    struct timespec req = {3, 0}, rem = {0, 0};
    int r = nanosleep(&req, &rem);
    check(r == -1 && errno == EINTR && rem.tv_sec >= 1 && rem.tv_sec <= 3, "nanosleep is interrupted and says how long was left");
    waitpid(child, 0, 0);

    // Writing to a pipe nobody reads: SIGPIPE, or EPIPE when it's ignored.
    child = fork();
    if (child == 0) {
        int p[2];
        pipe(p);
        close(p[0]);
        write(p[1], "x", 1);
        _exit(0);
    }
    waitpid(child, &status, 0);
    check(WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE, "SIGPIPE ends a writer with no reader");
    signal(SIGPIPE, SIG_IGN);
    int p2[2];
    pipe(p2);
    close(p2[0]);
    errno = 0;
    check(write(p2[1], "x", 1) == -1 && errno == EPIPE, "with SIGPIPE ignored the write fails with EPIPE");

    // A fault caught on the alternate signal stack.
    stack_t ss = {.ss_sp = altstack, .ss_size = sizeof(altstack), .ss_flags = 0};
    sigaltstack(&ss, 0);
    handle_info(SIGSEGV, on_segv, SA_ONSTACK);
    got = 0;
    volatile int *volatile bad = (int *)16;
    if (!sigsetjmp(segv_jump, 1)) {
        *bad = 1;
        check(0, "the fault was not caught");
    }
    check(got == SIGSEGV && got_addr == (void *)16 && on_alt, "SIGSEGV runs its handler on the alternate stack");

    // A default action ends the process with that signal.
    child = fork();
    if (child == 0) {
        signal(SIGTERM, SIG_DFL);
        raise(SIGTERM);
        _exit(0);
    }
    waitpid(child, &status, 0);
    check(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM, "the default action for SIGTERM ends the process");

    if (failures) printf("signals: %d failed\n", failures);
    else printf("signals: all passed\n");
    return failures != 0;
}
