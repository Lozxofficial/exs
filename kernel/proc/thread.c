// Threads and a round-robin preemptive scheduler (single CPU for now).
//
// Interrupts are the only source of concurrency, so the scheduler's data is
// protected by disabling them. Each thread has its own kernel stack; a switch
// saves callee-saved registers on the old stack and resumes the new one.
#include "proc/sched.h"
#include "arch/cpu.h"
#include "mm/mm.h"
#include "lib/spinlock.h"

extern void switch_context(uint64_t *save_rsp, uint64_t load_rsp);
extern void kthread_trampoline(void);

static struct thread *run_head, *run_tail;
static struct thread *sleepers;
// Threads inside poll(): woken by any wake_all, or by the timer at their deadline.
static struct wait_queue poll_waiters;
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
        __asm__ volatile("sti; hlt");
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
    tss_set_kernel_stack(next->kstack_top);
    if (next->proc) {
        vmm_switch(next->proc->pml4);
        wrmsr(MSR_FS_BASE, next->fs_base);
    }
    if (prev->state == T_DEAD && !prev->proc) {
        prev->next = dead; // the idle thread frees it once we're off its stack
        dead = prev;
    }

    __asm__ volatile("fxsave %0" : "=m"(prev->fpu));
    __asm__ volatile("fxrstor %0" ::"m"(next->fpu));
    switch_context(&prev->rsp, next->rsp);
    irq_restore(fl);
}

noreturn void thread_exit(void) {
    irq_disable();
    thread_current()->state = T_DEAD;
    schedule();
    panic("dead thread was scheduled");
}

void sched_tick(void) {
    uint64_t now = timer_ticks();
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
    this_cpu()->need_resched = 1; // 10 ms time slice
}

void sched_maybe_preempt(void) {
    if (this_cpu()->need_resched) schedule();
}

void thread_sleep_ticks(uint64_t ticks) {
    uint64_t fl = irq_save();
    struct thread *t = thread_current();
    t->wake_tick = timer_ticks() + ticks;
    t->state = T_BLOCKED;
    t->next = sleepers;
    sleepers = t;
    schedule();
    irq_restore(fl);
}

void wait_on(struct wait_queue *wq) {
    struct thread *t = thread_current();
    t->state = T_BLOCKED;
    t->next = wq->head;
    wq->head = t;
    schedule();
}

void wait_any(uint64_t deadline) {
    thread_current()->wake_tick = deadline;
    wait_on(&poll_waiters);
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
        if (t->state == T_BLOCKED) {
            t->state = T_RUNNABLE;
            enqueue(t);
        }
        t = n;
    }
    irq_restore(fl);
}
