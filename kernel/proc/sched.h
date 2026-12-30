// Threads, the scheduler, wait queues and processes.
#pragma once
#include "kernel.h"
#include "arch.h"
#include "lib/spinlock.h"

#define KSTACK_SIZE (32 * 1024)
#define MAX_FDS 64

enum thread_state { T_RUNNABLE, T_RUNNING, T_BLOCKED, T_DEAD };

struct process;
struct thread;

struct wait_queue {
    struct thread *head;
};

struct thread {
    uint64_t rsp; // saved by switch_context
    uint8_t *kstack;
    uint64_t kstack_top;
    int tid;
    enum thread_state state;
    struct process *proc; // 0 for kernel threads
    struct thread *next;  // run queue or wait queue link
    uint64_t wake_tick;   // for sleeping threads
    uint64_t fs_base;     // user TLS pointer
    uint64_t gs_base;     // user GS base (Windows programs keep their TEB there)
    bool nonblock;        // the current read/write is on an O_NONBLOCK file
    struct wait_queue *wq; // the queue it is blocked on, if any
    // user threads
    struct thread *sibling;    // the process's thread list
    bool reap_self;            // freed by the idle thread after exiting (not by wait())
    uint64_t clear_tid;        // set_tid_address / CLONE_CHILD_CLEARTID: zeroed and woken at exit
    struct process *futex_proc; // what a futex wait is for
    uint64_t futex_addr;
    bool futex_woken;
    char name[32];
    // signals (proc/signal.c)
    uint64_t sig_mask;         // blocked signals (bit n-1 for signal n)
    uint64_t sig_pending;      // sent to this thread (tgkill, faults)
    uint64_t sig_saved_mask;   // the mask to restore after rt_sigsuspend's handler runs
    bool sig_restore_mask;
    uint64_t fault_addr;       // si_addr for a SIGSEGV/SIGBUS/SIGILL/SIGFPE from a fault
    int fault_code;            // si_code to go with it
    uint64_t altstack_sp, altstack_size; // sigaltstack (size 0: none)
    struct wait_queue sig_wait; // rt_sigsuspend, pause and rt_sigtimedwait sleep here
    uint8_t fpu[FPU_STATE_SIZE] __attribute__((aligned(16)));
};

// A sleeping lock for kernel code that may block while holding it.
struct kmutex {
    struct thread *owner;
    struct wait_queue wq;
};
void kmutex_lock(struct kmutex *m);
void kmutex_unlock(struct kmutex *m);

// --- scheduler (proc/thread.c) ---------------------------------------------

void sched_init(void);
struct thread *thread_current(void);
struct thread *kthread_create(const char *name, void (*fn)(void *), void *arg);
struct thread *uthread_create(const char *name, const struct int_frame *frame);
void thread_make_runnable(struct thread *t);
void thread_free(struct thread *t);
noreturn void thread_exit(void);
void schedule(void);
void sched_tick(void);         // from the timer interrupt
void sched_maybe_preempt(void); // at the end of an interrupt
// Sleeps; -EINTR if a signal cut it short, else 0.
int thread_sleep_ticks(uint64_t ticks);

// Block on wq until woken. Call with interrupts disabled, after checking the
// condition, and re-check it afterwards (wakeups can be spurious). Returns
// -EINTR when a signal is waiting to be handled (the caller should give up
// and return that, or what it has done so far), else 0.
int wait_on(struct wait_queue *wq);
// The same, but not cut short by a kill (for locks and teardown).
void wait_on_uninterruptible(struct wait_queue *wq);
void wake_all(struct wait_queue *wq);
// poll(): sleep until any wait queue is woken or the tick `deadline` passes
// (UINT64_MAX: no timeout). Call with interrupts disabled.
int wait_any(uint64_t deadline);
// Futexes: sleep while *uaddr == val (until woken or the tick `deadline`),
// and wake up to n sleepers on an address. Private to the process.
int futex_wait(struct process *p, uint32_t *uaddr, uint32_t val, uint64_t deadline);
int futex_wake(struct process *p, uint64_t uaddr, int n);
// Wake a blocked thread wherever it waits (to deliver a kill).
void thread_interrupt(struct thread *t);
// Timer ticks spent idle since boot (for CPU usage).
uint64_t sched_idle_ticks(void);

// --- processes (proc/process.c) -------------------------------------------

struct vnode;
struct file;

enum proc_state { P_ALIVE, P_ZOMBIE };

// clone() flags
#define CLONE_VM 0x100
#define CLONE_VFORK 0x4000
#define CLONE_THREAD 0x10000
#define CLONE_SETTLS 0x80000
#define CLONE_PARENT_SETTID 0x100000
#define CLONE_CHILD_CLEARTID 0x200000
#define CLONE_CHILD_SETTID 0x1000000

// A MAP_SHARED mapping of a vnode (framebuffer, shared memory object).
#define MAX_VMAPS 64
struct vmap {
    uint64_t start, len;
    struct vnode *vn;
};

struct process {
    int pid;
    char name[32];
    enum proc_state state;
    int exit_status; // Linux wait status encoding
    uint64_t pml4;
    struct thread *thread;
    struct process *parent;
    struct process *next; // all-processes list
    struct wait_queue child_wait;
    int killed;          // a fatal signal from kill(), acted on at the next chance
    struct thread *threads; // all its threads (thread is the first, or the one that exited last)
    int nthreads;
    bool exiting;           // one thread is ending the process (or exec is ending the others)
    struct thread *exiter;
    struct wait_queue thread_wait; // woken as threads exit
    struct kmutex mm_lock;  // mmap, munmap and brk, which threads may call at once
    uint64_t cpu_ticks;  // timer ticks spent running
    int pgid, sid;       // process group and session
    // signals (proc/signal.c)
    struct sigaction_k {
        uint64_t handler, flags, restorer, mask;
    } sigactions[64];       // [n-1] for signal n
    uint64_t sig_pending;   // sent to the process: any thread may take them
    int sig_sender[64];     // si_pid for each pending signal
    uint64_t alarm_tick;    // SIGALRM due at this tick (0: none)
    uint64_t alarm_interval; // setitimer's reload, in ticks
    bool trace;          // log every system call (exs_trace, `strace`); kept across fork and exec

    struct file *fds[MAX_FDS];
    uint64_t cloexec;    // descriptors closed by execve (bit n: fd n)
    char exe[256];       // the running program's path (/proc/<pid>/exe)
    char cmdline[256];   // its arguments, each ending in a NUL (/proc/<pid>/cmdline)
    uint32_t cmdline_len;
    uint64_t start_tick; // when it was created
    struct vnode *cwd;
    char cwd_path[256];

    uint64_t brk_start, brk;
    uint64_t mmap_next;
    struct vmap maps[MAX_VMAPS]; // shared mappings of vnodes (len 0: free slot)
};

void proc_init(void);
// Start the first user process from a path; it becomes pid 1.
struct process *proc_spawn_init(const char *path);
struct process *proc_find(int pid);
// Fills pids with up to max live or zombie process ids, smallest first; returns how many.
int proc_list(int *pids, int max);
noreturn void proc_exit(int status);
// exit(): ends the calling thread, or the process if it is the last one.
noreturn void proc_thread_exit(int status);
// clone() with CLONE_VM | CLONE_THREAD: a new thread in this process.
int proc_clone_thread(struct int_frame *f, uint64_t flags, uint64_t sp, int *ptid, int *ctid, uint64_t tls);
// Interrupt every thread of p (to deliver a kill).
void proc_interrupt(struct process *p);
// Exit now if another process killed this one.
void proc_check_killed(void);
// Kill the current process because of a CPU fault in user mode.
noreturn void proc_fault(struct int_frame *f, const char *what);

int proc_fork(struct int_frame *f);
int proc_execve(struct int_frame *f, const char *path, char *const argv[], char *const envp[]);
int proc_wait(int pid, int *status, int options);
// Drop every shared mapping reference (exit, exec); fork takes new ones.
void proc_release_maps(struct process *p);
void proc_copy_maps(struct process *child, struct process *parent);

// --- signals (proc/signal.c) ----------------------------------------------

#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGBUS 7
#define SIGFPE 8
#define SIGKILL 9
#define SIGSEGV 11
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define SIGTSTP 20
#define SIGTTIN 21
#define SIGTTOU 22
#define SIGURG 23
#define SIGWINCH 28
#define NSIG 64
#define SIGBIT(n) (1ULL << ((n) - 1))

// Sends sig to a process (any thread that does not block it takes it), or
// to one thread. `from` is the sender's pid for siginfo (0: the kernel).
void signal_send(struct process *p, int sig, int from);
void signal_send_thread(struct thread *t, int sig);
// Every process in a process group (^C on a terminal).
void signal_group(int pgid, int sig);
// A signal is waiting that would interrupt a blocking call (one that is not
// blocked and not ignored, or a kill).
bool signal_interrupts(void);
// On the way back to user mode: runs the handler of a pending signal by
// building a signal frame on the user stack and pointing f at the handler,
// or carries out the default action. `nr` is the system call that is
// returning (-1 after an interrupt): one that failed with EINTR is restarted
// if the handler has SA_RESTART.
void signal_deliver(struct int_frame *f, int64_t nr);
// A CPU fault in user mode: delivered to a handler if there is one (returns),
// otherwise the process is killed (proc_fault).
void signal_fault(struct int_frame *f, int sig, int code, uint64_t addr, const char *what);
// exec: handlers go back to the default; fork: the child copies them.
void signal_exec(struct process *p);
void signal_fork(struct process *child, struct process *parent);
// Timer tick: fires alarm() and setitimer(ITIMER_REAL).
void signal_tick(uint64_t now);
// The process is exiting: drop its timer.
void signal_exit(struct process *p);
// The signal system calls (numbers as Linux).
int64_t sys_rt_sigaction(int sig, const void *act, void *old, uint64_t size);
int64_t sys_rt_sigprocmask(int how, const uint64_t *set, uint64_t *old, uint64_t size);
int64_t sys_rt_sigreturn(struct int_frame *f);
int64_t sys_rt_sigsuspend(const uint64_t *mask, uint64_t size);
int64_t sys_rt_sigpending(uint64_t *set, uint64_t size);
int64_t sys_rt_sigtimedwait(const uint64_t *set, void *info, const int64_t *ts, uint64_t size);
int64_t sys_sigaltstack(const void *ss, void *old);
int64_t sys_pause(void);
int64_t sys_kill(int pid, int sig);
int64_t sys_tgkill(int tgid, int tid, int sig);
int64_t sys_alarm(uint64_t seconds);
int64_t sys_setitimer(int which, const int64_t *new, int64_t *old);
int64_t sys_getitimer(int which, int64_t *cur);

// ELF loader (proc/elf.c). Builds a fresh address space with the program and
// its initial stack; on success *entry and *sp are set for the first IRETQ.
int elf_load(const char *path, char *const argv[], char *const envp[], uint64_t *pml4_out,
             uint64_t *entry, uint64_t *sp, uint64_t *brk);
