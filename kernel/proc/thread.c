// Threads and a round-robin preemptive scheduler (single CPU for now).
//
// Interrupts are the only source of concurrency, so the scheduler's data is
// protected by disabling them. Each thread has its own kernel stack; a switch
// saves callee-saved registers on the old stack and resumes the new one.
#include "proc/sched.h"
#include "arch/cpu.h"
#include "mm/mm.h"
#include "lib/spinlock.h"
#include "lib/errno.h"
#include "lib/uaccess.h"

extern void switch_context(uint64_t *save_rsp, uint64_t load_rsp);
extern void kthread_trampoline(void);

static struct thread *run_head, *run_tail;
static struct thread *sleepers;
// Threads inside poll(): woken by any wake_all, or by the timer at their deadline.
static struct wait_queue poll_waiters;
// Threads in futex_wait(), each with its own address and deadline.
static struct wait_queue futex_q;
static void wake_list(struct wait_queue *wq);
static struct thread *dead; // waiting for someone else's stack to free them
static int next_tid = 1;

struct thread *thread_current(void) { return this_cpu()->current; }

static void enqueue(struct thread *t) {
    t->next = 0;
    if (run_tail) run_tail->next = t;
    else run_head = t;
    run_tail = t;
}

static struct thread *dequeue(void) {
    struct thread *t = run_head;
    if (t) {
        run_head = t->next;
        if (!run_head) run_tail = 0;
        t->next = 0;
    }
    return t;
}

static struct thread *thread_alloc(const char *name) {
    struct thread *t = kzalloc(sizeof(*t));
    if (!t) return 0;
    t->kstack = kmalloc(KSTACK_SIZE);
    if (!t->kstack) {
        kfree(t);
        return 0;
    }
    t->kstack_top = (uint64_t)t->kstack + KSTACK_SIZE;
    t->tid = __atomic_fetch_add(&next_tid, 1, __ATOMIC_RELAXED);
    t->state = T_BLOCKED;
    snprintf(t->name, sizeof(t->name), "%s", name);
    fpu_init_state(t->fpu);
    return t;
}

void thread_free(struct thread *t) {
    kfree(t->kstack);
    kfree(t);
}

#if defined(__aarch64__)
// Lays out the stack switch_context (arch/aarch64/switch.S) expects: x19-x30
// and DAIF (interrupts masked; the entry point unmasks them). x30 is where it
// returns to; kthread_trampoline takes the function in x19, its argument in x20.
static void push_switch_frame(struct thread *t, uint64_t sp, void (*ret)(void), uint64_t x19, uint64_t x20) {
    uint64_t *s = (uint64_t *)sp - 14;
    for (int i = 0; i < 14; i++) s[i] = 0;
    s[0] = x19;
    s[1] = x20;
    s[11] = (uint64_t)ret; // x30
    s[12] = 0x3C0;         // DAIF: all masked
    t->rsp = (uint64_t)s;
}
#else
// Lays out the stack switch_context expects: 6 saved registers, RFLAGS
// (interrupts off; the entry point turns them on) and a return address.
static void push_switch_frame(struct thread *t, uint64_t sp, void (*ret)(void), uint64_t r12, uint64_t r13) {
    uint64_t *s = (uint64_t *)sp;
    *--s = (uint64_t)ret;
    *--s = 0x2; // RFLAGS
    *--s = 0;   // rbp
    *--s = 0;   // rbx
    *--s = r12;
    *--s = r13;
    *--s = 0; // r14
    *--s = 0; // r15
    t->rsp = (uint64_t)s;
}
#endif

struct thread *kthread_create(const char *name, void (*fn)(void *), void *arg) {
    struct thread *t = thread_alloc(name);
    if (!t) return 0;
    push_switch_frame(t, t->kstack_top, kthread_trampoline, (uint64_t)fn, (uint64_t)arg);
    return t;
}

// A thread that will start by returning to user mode through `frame`.
struct thread *uthread_create(const char *name, const struct int_frame *frame) {
    extern void isr_exit(void);
    struct thread *t = thread_alloc(name);
    if (!t) return 0;
    struct int_frame *f = (struct int_frame *)(t->kstack_top - sizeof(*f));
    *f = *frame;
    push_switch_frame(t, (uint64_t)f, isr_exit, 0, 0);
    return t;
}

void thread_make_runnable(struct thread *t) {
    uint64_t fl = irq_save();
    if (t->state != T_RUNNABLE && t->state != T_RUNNING) {
        t->state = T_RUNNABLE;
        enqueue(t);
    }
    irq_restore(fl);
}

static void idle_loop(void *arg) {
    for (;;) {
        // Free threads that died on their own stack.
        uint64_t fl = irq_save();
        struct thread *d = dead;
        dead = 0;
        irq_restore(fl);
        while (d) {
            struct thread *n = d->next;
            thread_free(d);
            d = n;
        }
        cpu_idle();
    }
}

void sched_init(void) {
    struct cpu *c = this_cpu();
    // The boot code becomes a thread so it has somewhere to be switched out of.
    struct thread *boot = kzalloc(sizeof(*boot));
    boot->tid = 0;
    boot->state = T_RUNNING;
    snprintf(boot->name, sizeof(boot->name), "boot");
    fpu_init_state(boot->fpu);
    c->current = boot;
    c->idle = kthread_create("idle", idle_loop, 0);
}

void schedule(void) {
    uint64_t fl = irq_save();
    struct cpu *c = this_cpu();
    struct thread *prev = c->current;
    c->need_resched = 0;

    if (prev->state == T_RUNNING && prev != c->idle) {
        prev->state = T_RUNNABLE;
        enqueue(prev);
    }
    struct thread *next = dequeue();
    if (!next) next = c->idle;
    if (next == prev) {
        prev->state = T_RUNNING;
        irq_restore(fl);
        return;
    }
    next->state = T_RUNNING;
    c->current = next;
    c->kstack_top = next->kstack_top;
    if (next->proc) vmm_switch(next->proc->pml4);
    if (prev->state == T_DEAD && (!prev->proc || prev->reap_self)) {
        prev->next = dead; // the idle thread frees it once we're off its stack
        dead = prev;
    }

    arch_thread_switch(prev, next); // FPU state, TLS
    switch_context(&prev->rsp, next->rsp);
    irq_restore(fl);
}

noreturn void thread_exit(void) {
    irq_disable();
    thread_current()->state = T_DEAD;
    schedule();
    panic("dead thread was scheduled");
}

static uint64_t idle_ticks;

uint64_t sched_idle_ticks(void) { return idle_ticks; }

void sched_tick(void) {
    uint64_t now = timer_ticks();
    struct thread *cur = thread_current();
    if (cur == this_cpu()->idle) idle_ticks++;
    else if (cur->proc) cur->proc->cpu_ticks++;
    struct thread **pp = &sleepers;
    while (*pp) {
        struct thread *t = *pp;
        if (t->wake_tick <= now) {
            *pp = t->next;
            t->state = T_RUNNABLE;
            enqueue(t);
        } else {
            pp = &t->next;
        }
    }
    for (struct thread *t = poll_waiters.head; t; t = t->next)
        if (t->wake_tick <= now) {
            wake_list(&poll_waiters);
            break;
        }
    for (struct thread **fp = &futex_q.head; *fp;) {
        struct thread *t = *fp;
        if (t->wake_tick <= now) {
            *fp = t->next;
            t->wq = 0;
            t->state = T_RUNNABLE;
            enqueue(t);
        } else {
            fp = &t->next;
        }
    }
    signal_tick(now);
    this_cpu()->need_resched = 1; // 10 ms time slice
}

void sched_maybe_preempt(void) {
    if (this_cpu()->need_resched) schedule();
}

int thread_sleep_ticks(uint64_t ticks) {
    uint64_t fl = irq_save();
    struct thread *t = thread_current();
    if (signal_interrupts()) {
        irq_restore(fl);
        proc_check_killed();
        return -EINTR;
    }
    t->wake_tick = timer_ticks() + ticks;
    t->state = T_BLOCKED;
    t->next = sleepers;
    sleepers = t;
    schedule();
    irq_restore(fl);
    proc_check_killed();
    return timer_ticks() < t->wake_tick && signal_interrupts() ? -EINTR : 0;
}

void wait_on_uninterruptible(struct wait_queue *wq) {
    struct thread *t = thread_current();
    t->state = T_BLOCKED;
    t->wq = wq;
    t->next = wq->head;
    wq->head = t;
    schedule();
    t->wq = 0;
}

int wait_on(struct wait_queue *wq) {
    if (!signal_interrupts()) wait_on_uninterruptible(wq);
    proc_check_killed();
    return signal_interrupts() ? -EINTR : 0;
}

void kmutex_lock(struct kmutex *m) {
    uint64_t fl = irq_save();
    while (m->owner) wait_on_uninterruptible(&m->wq);
    m->owner = thread_current();
    irq_restore(fl);
}

void kmutex_unlock(struct kmutex *m) {
    uint64_t fl = irq_save();
    m->owner = 0;
    wake_list(&m->wq);
    irq_restore(fl);
}

int futex_wait(struct process *p, uint32_t *uaddr, uint32_t val, uint64_t deadline) {
    struct thread *t = thread_current();
    uint64_t fl = irq_save();
    uint32_t now;
    if (copy_from_user(&now, uaddr, 4)) {
        irq_restore(fl);
        return -EFAULT;
    }
    if (now != val) {
        irq_restore(fl);
        return -EAGAIN;
    }
    t->futex_proc = p;
    t->futex_addr = (uint64_t)uaddr;
    t->futex_woken = false;
    if (signal_interrupts()) {
        irq_restore(fl);
        proc_check_killed();
        return -EINTR;
    }
    t->wake_tick = deadline;
    wait_on_uninterruptible(&futex_q);
    bool woken = t->futex_woken;
    irq_restore(fl);
    proc_check_killed();
    if (woken) return 0;
    if (deadline != UINT64_MAX && timer_ticks() >= deadline) return -ETIMEDOUT;
    return -EINTR;
}

int futex_wake(struct process *p, uint64_t uaddr, int n) {
    uint64_t fl = irq_save();
    int woken = 0;
    for (struct thread **pp = &futex_q.head; *pp && woken < n;) {
        struct thread *t = *pp;
        if (t->futex_proc == p && t->futex_addr == uaddr) {
            *pp = t->next;
            t->wq = 0;
            t->futex_woken = true;
            t->state = T_RUNNABLE;
            enqueue(t);
            woken++;
        } else {
            pp = &t->next;
        }
    }
    irq_restore(fl);
    return woken;
}

void thread_interrupt(struct thread *t) {
    uint64_t fl = irq_save();
    if (t->state == T_BLOCKED) {
        struct thread **pp = t->wq ? &t->wq->head : &sleepers;
        for (; *pp; pp = &(*pp)->next)
            if (*pp == t) {
                *pp = t->next;
                break;
            }
        t->wq = 0;
        t->state = T_RUNNABLE;
        enqueue(t);
    }
    irq_restore(fl);
}

int wait_any(uint64_t deadline) {
    thread_current()->wake_tick = deadline;
    return wait_on(&poll_waiters);
}

void wake_all(struct wait_queue *wq) {
    uint64_t fl = irq_save();
    wake_list(wq);
    if (wq != &poll_waiters && poll_waiters.head) wake_list(&poll_waiters);
    irq_restore(fl);
}

static void wake_list(struct wait_queue *wq) {
    uint64_t fl = irq_save();
    struct thread *t = wq->head;
    wq->head = 0;
    while (t) {
        struct thread *n = t->next;
        t->wq = 0;
        if (t->state == T_BLOCKED) {
            t->state = T_RUNNABLE;
            enqueue(t);
        }
        t = n;
    }
    irq_restore(fl);
}
