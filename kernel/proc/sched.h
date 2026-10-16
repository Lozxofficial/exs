// Threads, the scheduler, wait queues and processes.
#pragma once
#include "kernel.h"
#include "arch.h"
#include "lib/spinlock.h"

#define KSTACK_SIZE (32 * 1024)
#define MAX_FDS 64

enum thread_state { T_RUNNABLE, T_RUNNING, T_BLOCKED, T_DEAD };

struct process;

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
    uint8_t fpu[512] __attribute__((aligned(16)));
};

struct wait_queue {
    struct thread *head;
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
void thread_sleep_ticks(uint64_t ticks);

// Block on wq until woken. Call with interrupts disabled, after checking the
// condition, and re-check it afterwards (wakeups can be spurious).
void wait_on(struct wait_queue *wq);
// The same, but not cut short by a kill (for locks and teardown).
void wait_on_uninterruptible(struct wait_queue *wq);
void wake_all(struct wait_queue *wq);
// poll(): sleep until any wait queue is woken or the tick `deadline` passes
// (UINT64_MAX: no timeout). Call with interrupts disabled.
void wait_any(uint64_t deadline);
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

    struct file *fds[MAX_FDS];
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

// ELF loader (proc/elf.c). Builds a fresh address space with the program and
// its initial stack; on success *entry and *sp are set for the first IRETQ.
int elf_load(const char *path, char *const argv[], char *const envp[], uint64_t *pml4_out,
             uint64_t *entry, uint64_t *sp, uint64_t *brk);
