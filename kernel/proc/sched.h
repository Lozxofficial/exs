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
    char name[32];
    uint8_t fpu[512] __attribute__((aligned(16)));
};

struct wait_queue {
    struct thread *head;
};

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
void wake_all(struct wait_queue *wq);
// poll(): sleep until any wait queue is woken or the tick `deadline` passes
// (UINT64_MAX: no timeout). Call with interrupts disabled.
void wait_any(uint64_t deadline);

// --- processes (proc/process.c) -------------------------------------------

struct vnode;
struct file;

enum proc_state { P_ALIVE, P_ZOMBIE };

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
