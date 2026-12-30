// Signals, as Linux has them (x86_64 and, with its own frame, aarch64): handlers installed with rt_sigaction run
// on the user stack (or the sigaltstack) in a frame laid out like Linux's
// rt_sigframe, so unmodified Linux programs and their libc's sa_restorer
// (which calls rt_sigreturn) work. Default actions: terminate, ignore, or for
// the stop signals (no job control yet) ignore as well.
//
// Signals sent to a process wait in p->sig_pending until a thread that does
// not block them returns to user mode; tgkill and CPU faults go to one thread.
// A thread blocked in the kernel is woken so the call can end with EINTR (or
// be restarted, with SA_RESTART).
#include "proc/sched.h"
#include "arch/cpu.h"
#include "lib/errno.h"
#include "lib/uaccess.h"

#define SA_NOCLDSTOP 0x00000001
#define SA_SIGINFO 0x00000004
#define SA_ONSTACK 0x08000000
#define SA_RESTART 0x10000000
#define SA_NODEFER 0x40000000
#define SA_RESETHAND 0x80000000
#define SA_RESTORER 0x04000000

#define SIG_DFL 0
#define SIG_IGN 1

#define SS_ONSTACK 1
#define SS_DISABLE 2
#define MINSIGSTKSZ 2048

#define SI_USER 0
#define SI_KERNEL 0x80
#define SI_TKILL -6

#define UNBLOCKABLE (SIGBIT(SIGKILL) | SIGBIT(SIGSTOP))

// System call numbers that must not be restarted after a handler, even with
// SA_RESTART (Linux returns EINTR for these whatever the flags say).
#define NR_NANOSLEEP 35
#define NR_PAUSE 34
#define NR_POLL 7
#define NR_SELECT 23
#define NR_PSELECT6 270
#define NR_PPOLL 271
#define NR_RT_SIGSUSPEND 130
#define NR_RT_SIGTIMEDWAIT 128
#define NR_CLOCK_NANOSLEEP 230
#define NR_EPOLL_WAIT 232
#define NR_EPOLL_PWAIT 281

enum sigdefault { D_TERM, D_IGNORE };

static enum sigdefault default_action(int sig) {
    switch (sig) {
    case SIGCHLD:
    case SIGCONT:
    case SIGURG:
    case SIGWINCH:
    case SIGSTOP: // no job control: stopping is not supported, so these are ignored
    case SIGTSTP:
    case SIGTTIN:
    case SIGTTOU: return D_IGNORE;
    default: return D_TERM;
    }
}

static bool ignored(struct process *p, int sig) {
    uint64_t h = p->sigactions[sig - 1].handler;
    return h == SIG_IGN || (h == SIG_DFL && default_action(sig) == D_IGNORE);
}

// --- sending ------------------------------------------------------------------------

// A fatal signal with nothing to catch it: end the process the way kill() always did.
// (A process killing itself exits when the current call returns.)
static void kill_process(struct process *p, int sig) {
    if (!p->killed) p->killed = sig;
    proc_interrupt(p);
}

void signal_send(struct process *p, int sig, int from) {
    if (sig < 1 || sig > NSIG || p->state != P_ALIVE) return;
    uint64_t fl = irq_save();
    if (sig == SIGKILL) {
        kill_process(p, sig);
        irq_restore(fl);
        return;
    }
    // Ignored signals are dropped unless every thread blocks them (then they
    // wait, as on Linux, for sigtimedwait or a change of handler).
    bool all_block = true;
    for (struct thread *t = p->threads; t; t = t->sibling) all_block &= (t->sig_mask & SIGBIT(sig)) != 0;
    if (ignored(p, sig) && !all_block) {
        irq_restore(fl);
        return;
    }
    p->sig_pending |= SIGBIT(sig);
    p->sig_sender[sig - 1] = from;
    // Wake a thread that can take it.
    for (struct thread *t = p->threads; t; t = t->sibling)
        if (!(t->sig_mask & SIGBIT(sig))) {
            if (t != thread_current()) thread_interrupt(t);
            break;
        }
    irq_restore(fl);
}

void signal_send_thread(struct thread *t, int sig) {
    struct process *p = t->proc;
    if (!p || sig < 1 || sig > NSIG) return;
    uint64_t fl = irq_save();
    if (sig == SIGKILL) {
        kill_process(p, sig);
    } else if (!ignored(p, sig) || (t->sig_mask & SIGBIT(sig))) {
        t->sig_pending |= SIGBIT(sig);
        if (t != thread_current()) thread_interrupt(t);
    }
    irq_restore(fl);
}

static uint64_t deliverable(struct thread *t) {
    return (t->sig_pending | t->proc->sig_pending) & ~t->sig_mask;
}

bool signal_interrupts(void) {
    struct thread *t = thread_current();
    struct process *p = t->proc;
    if (!p) return false;
    if (p->killed || p->exiting) return true;
    uint64_t d = deliverable(t);
    for (int sig = 1; d; sig++, d >>= 1)
        if ((d & 1) && !ignored(p, sig)) return true;
    return false;
}

// --- the signal frame -------------------------------------------------------------

struct siginfo_k {
    int32_t signo, errno_, code, _pad;
    union {
        struct {
            int32_t pid, uid;
        } kill;
        struct {
            uint64_t addr;
        } fault;
        uint8_t pad[112];
    };
};

_Static_assert(sizeof(struct siginfo_k) == 128, "siginfo layout");

static bool on_altstack(struct thread *t, uint64_t sp) {
    return t->altstack_size && sp > t->altstack_sp && sp <= t->altstack_sp + t->altstack_size;
}

#if defined(__aarch64__)
// The frame as Linux on 64-bit ARM lays it out: siginfo, then a ucontext
// whose mcontext holds x0-x30, sp, pc and pstate, followed by records in
// __reserved (here the FP/SIMD one and the terminating zero record). The
// handler is entered with x30 = sa_restorer, which calls rt_sigreturn with
// sp back at the frame.
struct stack_k {
    uint64_t sp;
    int32_t flags, _pad;
    uint64_t size;
};

struct sigcontext_k {
    uint64_t fault_address;
    uint64_t regs[31];
    uint64_t sp, pc, pstate;
    uint8_t reserved[4096] __attribute__((aligned(16)));
};

#define FPSIMD_MAGIC 0x46508001
struct fpsimd_context_k {
    uint32_t magic, size;
    uint32_t fpsr, fpcr;
    __uint128_t vregs[32];
};

struct ucontext_k {
    uint64_t flags;
    uint64_t link;
    struct stack_k stack;
    uint64_t sigmask;
    uint8_t _unused[1024 / 8 - 8]; // Linux leaves room for a 1024-bit mask
    struct sigcontext_k mcontext __attribute__((aligned(16)));
};

struct rt_sigframe {
    struct siginfo_k info;
    struct ucontext_k uc;
};

_Static_assert(__builtin_offsetof(struct ucontext_k, mcontext) == 176, "ucontext layout");
_Static_assert(sizeof(struct fpsimd_context_k) == 528, "fpsimd_context layout");

static bool setup_frame(struct int_frame *f, int sig, const struct sigaction_k *sa, const struct siginfo_k *info,
                        uint64_t old_mask) {
    struct thread *t = thread_current();
    uint64_t sp = f->sp;
    if ((sa->flags & SA_ONSTACK) && t->altstack_size && !on_altstack(t, sp)) sp = t->altstack_sp + t->altstack_size;
    uint64_t frame = (sp - sizeof(struct rt_sigframe)) & ~15ULL;

    static struct rt_sigframe fr; // 4.6 KiB: too big for the kernel stack (interrupts are off here)
    memset(&fr, 0, sizeof(fr));
    fr.info = *info;
    fr.uc.stack.sp = t->altstack_sp;
    fr.uc.stack.size = t->altstack_size;
    fr.uc.stack.flags = !t->altstack_size ? SS_DISABLE : on_altstack(t, f->sp) ? SS_ONSTACK : 0;
    fr.uc.sigmask = old_mask;
    struct sigcontext_k *c = &fr.uc.mcontext;
    memcpy(c->regs, f->x, sizeof(c->regs));
    c->sp = f->sp, c->pc = f->pc, c->pstate = f->pstate;
    c->fault_address = info->signo == SIGSEGV || info->signo == SIGBUS ? info->fault.addr : 0;
    struct fpsimd_context_k *fp = (struct fpsimd_context_k *)c->reserved;
    uint8_t live[FPU_STATE_SIZE] __attribute__((aligned(16)));
    fpu_save(live);
    fp->magic = FPSIMD_MAGIC;
    fp->size = sizeof(*fp);
    memcpy(fp->vregs, live, sizeof(fp->vregs));
    memcpy(&fp->fpsr, live + 512, 4);
    memcpy(&fp->fpcr, live + 520, 4);
    // (the zero record after it ends the list: fr is zeroed)

    if (copy_to_user((void *)frame, &fr, sizeof(fr))) return false;

    f->sp = frame;
    f->pc = sa->handler;
    f->x[0] = sig;
    f->x[1] = frame + __builtin_offsetof(struct rt_sigframe, info);
    f->x[2] = frame + __builtin_offsetof(struct rt_sigframe, uc);
    f->x[29] = frame; // a frame record for unwinders
    f->x[30] = sa->restorer;
    f->pstate = PSTATE_EL0;
    // The handler starts with a clean FPU (default FPCR).
    fpu_init_state(t->fpu);
    fpu_restore(t->fpu);
    return true;
}

#else
struct sigcontext_k {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2;
    uint64_t fpstate; // user pointer to the 512-byte FXSAVE image
    uint64_t reserved[8];
};

struct stack_k {
    uint64_t sp;
    int32_t flags, _pad;
    uint64_t size;
};

struct ucontext_k {
    uint64_t flags;
    uint64_t link;
    struct stack_k stack;
    struct sigcontext_k mcontext;
    uint64_t sigmask;
};

struct rt_sigframe {
    uint64_t pretcode; // the handler "returns" into sa_restorer
    struct ucontext_k uc;
    struct siginfo_k info;
};

_Static_assert(sizeof(struct sigcontext_k) == 256, "sigcontext layout");
_Static_assert(sizeof(struct ucontext_k) == 304, "ucontext layout");

// Builds the frame for `sig` and points f at the handler. False if the user
// stack can't take it (the process is then killed with SIGSEGV).
static bool setup_frame(struct int_frame *f, int sig, const struct sigaction_k *sa, const struct siginfo_k *info,
                        uint64_t old_mask) {
    struct thread *t = thread_current();
    uint64_t sp = f->rsp;
    if ((sa->flags & SA_ONSTACK) && t->altstack_size && !on_altstack(t, sp)) sp = t->altstack_sp + t->altstack_size;
    else sp -= 128; // the red zone below the interrupted code's stack pointer

    // FPU state: 512 bytes, 64-byte aligned (as XSAVE would want), then the frame.
    uint64_t fp = (sp - 512) & ~63ULL;
    uint64_t frame = ((fp - sizeof(struct rt_sigframe)) & ~15ULL) - 8; // as after a call: rsp+8 is 16-aligned

    uint8_t fpu[512] __attribute__((aligned(16)));
    fpu_save(fpu);

    struct rt_sigframe fr = {0};
    fr.pretcode = sa->restorer;
    fr.uc.stack.sp = t->altstack_sp;
    fr.uc.stack.size = t->altstack_size;
    fr.uc.stack.flags = !t->altstack_size ? SS_DISABLE : on_altstack(t, f->rsp) ? SS_ONSTACK : 0;
    struct sigcontext_k *c = &fr.uc.mcontext;
    c->r8 = f->r8, c->r9 = f->r9, c->r10 = f->r10, c->r11 = f->r11;
    c->r12 = f->r12, c->r13 = f->r13, c->r14 = f->r14, c->r15 = f->r15;
    c->rdi = f->rdi, c->rsi = f->rsi, c->rbp = f->rbp, c->rbx = f->rbx;
    c->rdx = f->rdx, c->rax = f->rax, c->rcx = f->rcx, c->rsp = f->rsp;
    c->rip = f->rip, c->eflags = f->rflags;
    c->cs = f->cs, c->ss = f->ss;
    c->trapno = f->vector < 32 ? f->vector : 0;
    c->err = f->vector < 32 ? f->error : 0;
    c->cr2 = info->signo == SIGSEGV || info->signo == SIGBUS ? info->fault.addr : 0;
    c->oldmask = old_mask;
    c->fpstate = fp;
    fr.uc.sigmask = old_mask;
    fr.info = *info;

    if (copy_to_user((void *)fp, fpu, sizeof(fpu)) || copy_to_user((void *)frame, &fr, sizeof(fr))) return false;

    f->rsp = frame;
    f->rip = sa->handler;
    f->rdi = sig;
    f->rsi = frame + __builtin_offsetof(struct rt_sigframe, info);
    f->rdx = frame + __builtin_offsetof(struct rt_sigframe, uc);
    f->rax = 0;
    f->rflags &= ~(0x100ULL | 0x400ULL); // TF and DF off, as the ABI wants on function entry
    f->cs = SEL_UCODE;
    f->ss = SEL_UDATA;
    // The handler starts with a clean FPU (default MXCSR and control word).
    fpu_init_state(t->fpu);
    fpu_restore(t->fpu);
    return true;
}

#endif

static bool restartable(int64_t nr) {
    switch (nr) {
    case NR_NANOSLEEP:
    case NR_PAUSE:
    case NR_POLL:
    case NR_SELECT:
    case NR_PSELECT6:
    case NR_PPOLL:
    case NR_RT_SIGSUSPEND:
    case NR_RT_SIGTIMEDWAIT:
    case NR_CLOCK_NANOSLEEP:
    case NR_EPOLL_WAIT:
    case NR_EPOLL_PWAIT: return false;
    default: return nr >= 0;
    }
}

void signal_deliver(struct int_frame *f, int64_t nr) {
    struct thread *t = thread_current();
    struct process *p = t->proc;
    if (!p || !FRAME_IS_USER(f)) return;
    uint64_t fl = irq_save();
    for (;;) {
        uint64_t d = deliverable(t);
        if (!d) break;
        int sig = __builtin_ctzll(d) + 1;
        bool own = t->sig_pending & SIGBIT(sig);
        struct siginfo_k info = {0};
        info.signo = sig;
        if (own) {
            t->sig_pending &= ~SIGBIT(sig);
            if (t->fault_code && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE)) {
                info.code = t->fault_code;
                info.fault.addr = t->fault_addr;
                t->fault_code = 0;
            } else {
                info.code = SI_TKILL;
                info.kill.pid = p->pid;
            }
        } else {
            p->sig_pending &= ~SIGBIT(sig);
            int from = p->sig_sender[sig - 1];
            info.code = from ? SI_USER : SI_KERNEL;
            info.kill.pid = from;
        }

        struct sigaction_k *sa = &p->sigactions[sig - 1];
        if (sa->handler == SIG_IGN) continue;
        if (sa->handler == SIG_DFL) {
            if (default_action(sig) == D_IGNORE) continue;
            irq_restore(fl);
            proc_exit(sig); // wait status: terminated by `sig`
        }

        // A system call cut short by this signal: restart it or let it fail with EINTR.
        if (nr >= 0 && (int64_t)FRAME_RET(f) == -EINTR && (sa->flags & SA_RESTART) && restartable(nr))
            frame_restart_syscall(f, nr); // back onto the system call instruction
        uint64_t old_mask = t->sig_restore_mask ? t->sig_saved_mask : t->sig_mask;
        t->sig_restore_mask = false;
        struct sigaction_k act = *sa;
        if (sa->flags & SA_RESETHAND) sa->handler = SIG_DFL;
        if (!(act.flags & SA_RESTORER) || !setup_frame(f, sig, &act, &info, old_mask)) {
            irq_restore(fl);
            kprintf("\n[%s (pid %d) killed: cannot run the handler for signal %d]\n", p->name, p->pid, sig);
            proc_exit(SIGSEGV);
        }
        t->sig_mask = (old_mask | act.mask | (act.flags & SA_NODEFER ? 0 : SIGBIT(sig))) & ~UNBLOCKABLE;
        break; // one handler at a time; the rest come when it returns
    }
    if (t->sig_restore_mask) { // rt_sigsuspend woke for a signal that needed no handler
        t->sig_mask = t->sig_saved_mask;
        t->sig_restore_mask = false;
    }
    irq_restore(fl);
}

void signal_fault(struct int_frame *f, int sig, int code, uint64_t addr, const char *what) {
    struct thread *t = thread_current();
    struct process *p = t->proc;
    uint64_t h = p->sigactions[sig - 1].handler;
    // A handler that faults again on the same signal (it is blocked while it
    // runs) would loop forever, so that kills the process, as on Linux.
    if (h == SIG_DFL || h == SIG_IGN || (t->sig_mask & SIGBIT(sig))) proc_fault(f, what);
    t->fault_addr = addr;
    t->fault_code = code;
    t->sig_pending |= SIGBIT(sig);
    signal_deliver(f, -1);
}

void signal_exec(struct process *p) {
    for (int i = 0; i < NSIG; i++) {
        struct sigaction_k *sa = &p->sigactions[i];
        uint64_t h = sa->handler == SIG_IGN ? SIG_IGN : SIG_DFL;
        *sa = (struct sigaction_k){h, 0, 0, 0};
    }
    thread_current()->altstack_sp = thread_current()->altstack_size = 0;
}

void signal_fork(struct process *child, struct process *parent) {
    memcpy(child->sigactions, parent->sigactions, sizeof(child->sigactions));
    child->thread->sig_mask = thread_current()->sig_mask;
    child->thread->altstack_sp = thread_current()->altstack_sp;
    child->thread->altstack_size = thread_current()->altstack_size;
}

// --- system calls --------------------------------------------------------------------

int64_t sys_rt_sigaction(int sig, const void *uact, void *uold, uint64_t size) {
    if (sig < 1 || sig > NSIG || size != 8) return -EINVAL;
    struct process *p = thread_current()->proc;
    struct sigaction_k act;
    if (uact && copy_from_user(&act, uact, sizeof(act))) return -EFAULT;
    if (uact && (sig == SIGKILL || sig == SIGSTOP)) return -EINVAL;
    uint64_t fl = irq_save();
    struct sigaction_k old = p->sigactions[sig - 1];
    if (uact) {
        act.mask &= ~UNBLOCKABLE;
        p->sigactions[sig - 1] = act;
        // Pending signals that are now ignored go away.
        if (ignored(p, sig)) {
            p->sig_pending &= ~SIGBIT(sig);
            for (struct thread *t = p->threads; t; t = t->sibling) t->sig_pending &= ~SIGBIT(sig);
        }
    }
    irq_restore(fl);
    if (uold && copy_to_user(uold, &old, sizeof(old))) return -EFAULT;
    return 0;
}

#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

int64_t sys_rt_sigprocmask(int how, const uint64_t *uset, uint64_t *uold, uint64_t size) {
    if (size != 8) return -EINVAL;
    struct thread *t = thread_current();
    uint64_t old = t->sig_mask, set;
    if (uset) {
        if (copy_from_user(&set, uset, 8)) return -EFAULT;
        if (how == SIG_BLOCK) t->sig_mask |= set;
        else if (how == SIG_UNBLOCK) t->sig_mask &= ~set;
        else if (how == SIG_SETMASK) t->sig_mask = set;
        else return -EINVAL;
        t->sig_mask &= ~UNBLOCKABLE;
    }
    if (uold && copy_to_user(uold, &old, 8)) return -EFAULT;
    return 0;
}

#if defined(__aarch64__)
int64_t sys_rt_sigreturn(struct int_frame *f) {
    struct thread *t = thread_current();
    static struct rt_sigframe fr; // (see setup_frame)
    uint64_t fl = irq_save();
    if (copy_from_user(&fr, (void *)f->sp, sizeof(fr))) {
        irq_restore(fl);
        proc_fault(f, "bad signal frame");
    }
    struct sigcontext_k *c = &fr.uc.mcontext;
    if (c->pc >= USER_TOP || (c->pstate & PSTATE_MODE_MASK)) {
        irq_restore(fl);
        proc_fault(f, "bad signal frame");
    }
    memcpy(f->x, c->regs, sizeof(c->regs));
    f->sp = c->sp, f->pc = c->pc;
    // only the condition flags are the program's to change
    f->pstate = (c->pstate & 0xF0000000ULL) | PSTATE_EL0;
    struct fpsimd_context_k *fp = (struct fpsimd_context_k *)c->reserved;
    if (fp->magic == FPSIMD_MAGIC && fp->size == sizeof(*fp)) {
        memcpy(t->fpu, fp->vregs, sizeof(fp->vregs));
        uint64_t fpsr = fp->fpsr, fpcr = fp->fpcr;
        memcpy(t->fpu + 512, &fpsr, 8);
        memcpy(t->fpu + 520, &fpcr, 8);
        fpu_restore(t->fpu);
    }
    t->sig_mask = fr.uc.sigmask & ~UNBLOCKABLE;
    irq_restore(fl);
    return c->regs[0]; // syscall_dispatch puts it back in x0
}

#else
int64_t sys_rt_sigreturn(struct int_frame *f) {
    struct thread *t = thread_current();
    uint64_t frame = f->rsp - 8; // the handler's `ret` popped pretcode
    struct rt_sigframe fr;
    uint8_t fpu[512] __attribute__((aligned(16)));
    if (copy_from_user(&fr, (void *)frame, sizeof(fr))) proc_fault(f, "bad signal frame");
    struct sigcontext_k *c = &fr.uc.mcontext;
    if (c->rip >= USER_TOP) proc_fault(f, "bad signal frame");
    f->r8 = c->r8, f->r9 = c->r9, f->r10 = c->r10, f->r11 = c->r11;
    f->r12 = c->r12, f->r13 = c->r13, f->r14 = c->r14, f->r15 = c->r15;
    f->rdi = c->rdi, f->rsi = c->rsi, f->rbp = c->rbp, f->rbx = c->rbx;
    f->rdx = c->rdx, f->rcx = c->rcx, f->rsp = c->rsp, f->rip = c->rip;
    // Only the flags user code may change (CF PF AF ZF SF TF DF OF, AC, ID); IF stays on.
    const uint64_t user_flags = 0x1 | 0x4 | 0x10 | 0x40 | 0x80 | 0x100 | 0x400 | 0x800 | 0x40000 | 0x200000;
    f->rflags = (f->rflags & ~user_flags) | (c->eflags & user_flags) | 0x200;
    f->cs = SEL_UCODE;
    f->ss = SEL_UDATA;
    if (c->fpstate) {
        if (copy_from_user(fpu, (void *)c->fpstate, sizeof(fpu))) proc_fault(f, "bad signal frame");
        uint32_t *mxcsr = (uint32_t *)(fpu + 24);
        *mxcsr &= 0xFFFF; // reserved MXCSR bits would make FXRSTOR fault in the kernel
        memcpy(t->fpu, fpu, sizeof(fpu));
        fpu_restore(t->fpu);
    }
    t->sig_mask = fr.uc.sigmask & ~UNBLOCKABLE;
    return c->rax; // syscall_dispatch puts it back in rax
}

#endif

int64_t sys_rt_sigsuspend(const uint64_t *umask, uint64_t size) {
    if (size != 8) return -EINVAL;
    uint64_t mask;
    if (copy_from_user(&mask, umask, 8)) return -EFAULT;
    struct thread *t = thread_current();
    uint64_t fl = irq_save();
    t->sig_saved_mask = t->sig_mask;
    t->sig_restore_mask = true;
    t->sig_mask = mask & ~UNBLOCKABLE;
    while (!signal_interrupts()) wait_on(&t->sig_wait);
    irq_restore(fl);
    return -EINTR;
}

int64_t sys_pause(void) {
    struct thread *t = thread_current();
    uint64_t fl = irq_save();
    while (!signal_interrupts()) wait_on(&t->sig_wait);
    irq_restore(fl);
    return -EINTR;
}

int64_t sys_rt_sigpending(uint64_t *uset, uint64_t size) {
    if (size > 8) return -EINVAL;
    struct thread *t = thread_current();
    uint64_t set = (t->sig_pending | t->proc->sig_pending) & t->sig_mask;
    return copy_to_user(uset, &set, size) ? -EFAULT : 0;
}

int64_t sys_rt_sigtimedwait(const uint64_t *uset, void *uinfo, const int64_t *uts, uint64_t size) {
    if (size != 8) return -EINVAL;
    uint64_t set;
    if (copy_from_user(&set, uset, 8)) return -EFAULT;
    set &= ~UNBLOCKABLE;
    uint64_t deadline = UINT64_MAX;
    if (uts) {
        int64_t ts[2];
        if (copy_from_user(ts, uts, sizeof(ts))) return -EFAULT;
        uint64_t hz = timer_hz();
        deadline = timer_ticks() + ts[0] * hz + (ts[1] * hz + 999999999) / 1000000000;
    }
    struct thread *t = thread_current();
    struct process *p = t->proc;
    uint64_t fl = irq_save();
    int sig = 0, from = 0;
    for (;;) {
        uint64_t mine = t->sig_pending & set, shared = p->sig_pending & set;
        if (mine) {
            sig = __builtin_ctzll(mine) + 1;
            t->sig_pending &= ~SIGBIT(sig);
            from = p->pid;
            break;
        }
        if (shared) {
            sig = __builtin_ctzll(shared) + 1;
            p->sig_pending &= ~SIGBIT(sig);
            from = p->sig_sender[sig - 1];
            break;
        }
        if (timer_ticks() >= deadline) {
            irq_restore(fl);
            return -EAGAIN;
        }
        if (signal_interrupts()) {
            irq_restore(fl);
            return -EINTR;
        }
        t->wake_tick = deadline;
        wait_any(deadline);
    }
    irq_restore(fl);
    if (uinfo) {
        struct siginfo_k info = {0};
        info.signo = sig;
        info.code = from ? SI_USER : SI_KERNEL;
        info.kill.pid = from;
        if (copy_to_user(uinfo, &info, sizeof(info))) return -EFAULT;
    }
    return sig;
}

int64_t sys_sigaltstack(const void *uss, void *uold) {
    struct thread *t = thread_current();
    struct stack_k old = {t->altstack_sp, 0, 0, t->altstack_size}, ss;
    old.flags = !t->altstack_size ? SS_DISABLE : 0;
    if (uss) {
        if (copy_from_user(&ss, uss, sizeof(ss))) return -EFAULT;
        // The stack can't change while a handler runs on it (the frame
        // pointer is the best sign of that we have here).
        if (t->altstack_size && on_altstack(t, (uint64_t)__builtin_frame_address(0))) return -EPERM;
        if (ss.flags & SS_DISABLE) {
            t->altstack_sp = t->altstack_size = 0;
        } else {
            if (ss.flags & ~SS_ONSTACK) return -EINVAL;
            if (ss.size < MINSIGSTKSZ) return -ENOMEM;
            if (ss.sp >= USER_TOP || ss.sp + ss.size > USER_TOP) return -EFAULT;
            t->altstack_sp = ss.sp;
            t->altstack_size = ss.size;
        }
    }
    if (uold && copy_to_user(uold, &old, sizeof(old))) return -EFAULT;
    return 0;
}

// Every process in group `pgid`, or (all) every one but init and the caller.
// Returns how many there were.
static int send_group(int pgid, int sig, bool all, int from) {
    struct process *self = thread_current()->proc;
    int found = 0;
    for (int pid = 2; pid < 32768; pid++) {
        struct process *p = proc_find(pid);
        if (!p || p->state != P_ALIVE) continue;
        if (all ? p == self : p->pgid != pgid) continue;
        found++;
        if (sig) signal_send(p, sig, from);
    }
    return found;
}

void signal_group(int pgid, int sig) { send_group(pgid, sig, false, 0); }

static int64_t kill_group(int pgid, int sig, bool all) {
    struct process *self = thread_current()->proc;
    if (!all && pgid == 0) pgid = self->pgid;
    int found = send_group(pgid, sig, all, self->pid);
    if (!all && pgid == self->pgid && self->pid == 1) found++; // init's own group
    return found ? 0 : -ESRCH;
}

int64_t sys_kill(int pid, int sig) {
    if (sig < 0 || sig > NSIG) return -EINVAL;
    struct process *self = thread_current()->proc;
    if (pid == -1) return kill_group(0, sig, true);
    if (pid <= 0) return kill_group(-pid, sig, false);
    struct process *p = proc_find(pid);
    if (!p || p->state != P_ALIVE) return -ESRCH;
    if (pid == 1 && p != self) return -EPERM; // init can't be killed
    if (sig) signal_send(p, sig, self->pid);
    return 0;
}

int64_t sys_tgkill(int tgid, int tid, int sig) {
    if (sig < 0 || sig > NSIG) return -EINVAL;
    for (int pid = 1; pid < 32768; pid++) {
        struct process *p = proc_find(pid);
        if (!p || p->state != P_ALIVE || (tgid > 0 && p->pid != tgid)) continue;
        for (struct thread *t = p->threads; t; t = t->sibling)
            if (t->tid == tid) {
                if (pid == 1 && p != thread_current()->proc) return -EPERM;
                if (sig) signal_send_thread(t, sig);
                return 0;
            }
        if (tgid > 0) break;
    }
    return -ESRCH;
}

// --- alarm and setitimer(ITIMER_REAL) -------------------------------------------------

#define MAX_ALARMS 64
static struct process *alarms[MAX_ALARMS]; // processes with a timer armed

static void arm(struct process *p, uint64_t tick, uint64_t interval) {
    uint64_t fl = irq_save();
    p->alarm_tick = tick;
    p->alarm_interval = interval;
    int slot = -1;
    for (int i = 0; i < MAX_ALARMS; i++) {
        if (alarms[i] == p) slot = -2;
        if (!alarms[i] && slot == -1) slot = i;
    }
    if (tick && slot >= 0) alarms[slot] = p;
    irq_restore(fl);
}

void signal_tick(uint64_t now) {
    for (int i = 0; i < MAX_ALARMS; i++) {
        struct process *p = alarms[i];
        if (!p) continue;
        if (!p->alarm_tick || p->state != P_ALIVE) {
            alarms[i] = 0;
            continue;
        }
        if (p->alarm_tick > now) continue;
        p->alarm_tick = p->alarm_interval ? now + p->alarm_interval : 0;
        signal_send(p, SIGALRM, 0);
    }
}

// Forget a process's timer before it is freed (proc_exit).
void signal_exit(struct process *p) {
    uint64_t fl = irq_save();
    for (int i = 0; i < MAX_ALARMS; i++)
        if (alarms[i] == p) alarms[i] = 0;
    p->alarm_tick = 0;
    irq_restore(fl);
}

static uint64_t ticks_left(struct process *p) {
    uint64_t now = timer_ticks();
    return p->alarm_tick > now ? p->alarm_tick - now : p->alarm_tick ? 1 : 0;
}

int64_t sys_alarm(uint64_t seconds) {
    struct process *p = thread_current()->proc;
    uint64_t hz = timer_hz(), left = ticks_left(p);
    arm(p, seconds ? timer_ticks() + seconds * hz : 0, 0);
    return (left + hz - 1) / hz;
}

#define ITIMER_REAL 0

// struct itimerval: {interval sec, usec}, {value sec, usec}
static void to_timeval(uint64_t ticks, int64_t *tv) {
    uint64_t hz = timer_hz();
    tv[0] = ticks / hz;
    tv[1] = (ticks % hz) * (1000000 / hz);
}

static uint64_t from_timeval(const int64_t *tv) {
    uint64_t hz = timer_hz();
    if (tv[0] < 0 || tv[1] < 0) return 0;
    return tv[0] * hz + ((uint64_t)tv[1] * hz + 999999) / 1000000;
}

int64_t sys_getitimer(int which, int64_t *ucur) {
    if (which != ITIMER_REAL) return -EINVAL;
    struct process *p = thread_current()->proc;
    int64_t v[4];
    to_timeval(p->alarm_interval, v);
    to_timeval(ticks_left(p), v + 2);
    return copy_to_user(ucur, v, sizeof(v)) ? -EFAULT : 0;
}

int64_t sys_setitimer(int which, const int64_t *unew, int64_t *uold) {
    if (which != ITIMER_REAL) return -EINVAL;
    struct process *p = thread_current()->proc;
    int64_t v[4];
    if (uold) {
        int err = sys_getitimer(which, uold);
        if (err) return err;
    }
    if (!unew) return 0;
    if (copy_from_user(v, unew, sizeof(v))) return -EFAULT;
    uint64_t value = from_timeval(v + 2), interval = from_timeval(v);
    arm(p, value ? timer_ticks() + value : 0, interval);
    return 0;
}
