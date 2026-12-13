// Processes: creation, fork, exec, exit and wait, and the threads in them.
//
// A process's first thread has the process's pid as its tid; clone() adds
// threads that share everything. exit_group() (or a kill, or a fault) ends
// them all: the thread that does it interrupts the others, waits until they
// are gone, then tears the process down.
#include "proc/sched.h"
#include "arch/cpu.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/uaccess.h"
#include "mm/mm.h"

#define MMAP_BASE 0x0000100000000000ULL

static struct process *all_procs;
static struct process *init_proc;
static int next_pid = 1;

static void link_proc(struct process *p) {
    uint64_t fl = irq_save();
    p->next = all_procs;
    all_procs = p;
    irq_restore(fl);
}

static void unlink_proc(struct process *p) {
    uint64_t fl = irq_save();
    for (struct process **pp = &all_procs; *pp; pp = &(*pp)->next)
        if (*pp == p) {
            *pp = p->next;
            break;
        }
    irq_restore(fl);
}

struct process *proc_find(int pid) {
    uint64_t fl = irq_save();
    struct process *p = all_procs;
    while (p && p->pid != pid) p = p->next;
    irq_restore(fl);
    return p;
}

int proc_list(int *pids, int max) {
    uint64_t fl = irq_save();
    int n = 0;
    for (struct process *p = all_procs; p && n < max; p = p->next) pids[n++] = p->pid;
    irq_restore(fl);
    for (int i = 1; i < n; i++) // the list is newest first; sort by pid
        for (int j = i; j > 0 && pids[j - 1] > pids[j]; j--) {
            int t = pids[j];
            pids[j] = pids[j - 1];
            pids[j - 1] = t;
        }
    return n;
}

static void set_cmdline(struct process *p, char *const argv[]) {
    uint32_t n = 0;
    for (int i = 0; argv && argv[i]; i++) {
        uint32_t len = strlen(argv[i]) + 1;
        if (n + len > sizeof(p->cmdline)) break;
        memcpy(p->cmdline + n, argv[i], len);
        n += len;
    }
    p->cmdline_len = n;
}

void proc_init(void) {}

static void add_thread(struct process *p, struct thread *t) {
    uint64_t fl = irq_save();
    t->proc = p;
    t->sibling = p->threads;
    p->threads = t;
    p->nthreads++;
    p->thread = t;
    irq_restore(fl);
}

void proc_interrupt(struct process *p) {
    uint64_t fl = irq_save();
    for (struct thread *t = p->threads; t; t = t->sibling)
        if (t != thread_current()) thread_interrupt(t);
    irq_restore(fl);
}

// Asks the other threads to exit and waits until they have.
static void end_other_threads(struct process *p) {
    struct thread *self = thread_current();
    p->exiting = true;
    p->exiter = self;
    while (p->nthreads > 1) {
        proc_interrupt(p);
        uint64_t fl = irq_save();
        if (p->nthreads > 1) wait_on_uninterruptible(&p->thread_wait);
        irq_restore(fl);
    }
}

// The calling thread leaves its process (which has other threads left).
static noreturn void thread_leave(void) {
    struct thread *t = thread_current();
    struct process *p = t->proc;
    if (t->clear_tid) {
        uint32_t zero = 0;
        if (copy_to_user((void *)t->clear_tid, &zero, 4) == 0) futex_wake(p, t->clear_tid, 1);
    }
    irq_disable();
    for (struct thread **pp = &p->threads; *pp; pp = &(*pp)->sibling)
        if (*pp == t) {
            *pp = t->sibling;
            break;
        }
    p->nthreads--;
    if (p->thread == t) p->thread = p->threads;
    wake_all(&p->thread_wait);
    t->reap_self = true;
    t->state = T_DEAD;
    schedule();
    panic("exited thread was scheduled");
}

noreturn void proc_thread_exit(int status) {
    struct process *p = thread_current()->proc;
    if (p->nthreads > 1 && !(p->exiting && p->exiter == thread_current())) thread_leave();
    proc_exit(status);
}

int proc_clone_thread(struct int_frame *frame, uint64_t flags, uint64_t sp, int *ptid, int *ctid, uint64_t tls) {
    struct process *p = thread_current()->proc;
    if (p->exiting) return -EAGAIN;
    struct int_frame f = *frame;
    f.rax = 0; // clone() returns 0 in the new thread
    if (sp) f.rsp = sp;
    struct thread *t = uthread_create(p->name, &f);
    if (!t) return -ENOMEM;
    t->tid = __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED); // tids and pids share one space
    t->fs_base = flags & CLONE_SETTLS ? tls : thread_current()->fs_base;
    t->gs_base = thread_current()->gs_base;
    if (flags & CLONE_CHILD_CLEARTID) t->clear_tid = (uint64_t)ctid;
    t->sig_mask = thread_current()->sig_mask;
    __asm__ volatile("fxsave %0" : "=m"(t->fpu));
    int tid = t->tid;
    if ((flags & CLONE_PARENT_SETTID) && copy_to_user(ptid, &tid, 4)) {
        thread_free(t);
        return -EFAULT;
    }
    if ((flags & CLONE_CHILD_SETTID) && copy_to_user(ctid, &tid, 4)) {
        thread_free(t);
        return -EFAULT;
    }
    add_thread(p, t);
    thread_make_runnable(t);
    return tid;
}

static struct process *proc_alloc(const char *name) {
    struct process *p = kzalloc(sizeof(*p));
    if (!p) return 0;
    p->pid = __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED);
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->mmap_next = MMAP_BASE;
    p->start_tick = timer_ticks();
    return p;
}

static const char *basename(const char *path) {
    const char *b = path;
    for (const char *s = path; *s; s++)
        if (*s == '/' && s[1]) b = s + 1;
    return b;
}

static struct int_frame user_frame(uint64_t entry, uint64_t sp) {
    struct int_frame f = {0};
    f.rip = entry;
    f.rsp = sp;
    f.cs = SEL_UCODE;
    f.ss = SEL_UDATA;
    f.rflags = 0x202; // IF
    return f;
}

struct process *proc_spawn_init(const char *path) {
    struct process *p = proc_alloc(basename(path));
    if (!p) panic("out of memory creating init");
    p->cwd = vfs_root();
    snprintf(p->cwd_path, sizeof(p->cwd_path), "/");
    p->pgid = p->sid = p->pid;
    snprintf(p->exe, sizeof(p->exe), "%s", path);

    char *argv[] = {(char *)path, 0};
    char *envp[] = {"PATH=/bin", "HOME=/", "TERM=exs", 0};
    set_cmdline(p, argv);
    uint64_t entry, sp;
    int err = elf_load(path, argv, envp, &p->pml4, &entry, &sp, &p->brk);
    if (err) panic("cannot start %s (error %d)", path, -err);
    p->brk_start = p->brk;

    struct int_frame f = user_frame(entry, sp);
    struct thread *t = uthread_create(p->name, &f);
    if (!t) panic("out of memory creating init");
    t->tid = p->pid;
    add_thread(p, t);
    init_proc = p;
    link_proc(p);
    thread_make_runnable(p->thread);
    return p;
}

int proc_fork(struct int_frame *frame) {
    struct process *parent = thread_current()->proc;
    struct process *child = proc_alloc(parent->name);
    if (!child) return -ENOMEM;
    child->pml4 = vmm_clone_space(parent->pml4);
    if (!child->pml4) {
        kfree(child);
        return -ENOMEM;
    }
    struct int_frame f = *frame;
    f.rax = 0; // fork() returns 0 in the child
    struct thread *t = uthread_create(child->name, &f);
    if (!t) {
        vmm_free_space(child->pml4);
        kfree(child);
        return -ENOMEM;
    }
    t->tid = child->pid;
    t->fs_base = thread_current()->fs_base;
    t->gs_base = thread_current()->gs_base;
    __asm__ volatile("fxsave %0" : "=m"(t->fpu)); // the parent's live FPU state
    add_thread(child, t); // only the calling thread is copied

    child->parent = parent;
    child->cwd = parent->cwd;
    memcpy(child->cwd_path, parent->cwd_path, sizeof(child->cwd_path));
    child->brk_start = parent->brk_start;
    child->brk = parent->brk;
    child->mmap_next = parent->mmap_next;
    child->trace = parent->trace;
    child->pgid = parent->pgid;
    child->sid = parent->sid;
    signal_fork(child, parent);
    proc_copy_maps(child, parent);
    child->cloexec = parent->cloexec;
    memcpy(child->exe, parent->exe, sizeof(child->exe));
    memcpy(child->cmdline, parent->cmdline, sizeof(child->cmdline));
    child->cmdline_len = parent->cmdline_len;
    for (int i = 0; i < MAX_FDS; i++) {
        child->fds[i] = parent->fds[i];
        if (child->fds[i]) file_get(child->fds[i]);
    }
    link_proc(child);
    thread_make_runnable(child->thread);
    return child->pid;
}

int proc_execve(struct int_frame *frame, const char *path, char *const argv[], char *const envp[]) {
    struct process *p = thread_current()->proc;
    uint64_t pml4, entry, sp, brk;
    int err = elf_load(path, argv, envp, &pml4, &entry, &sp, &brk);
    if (err) return err;
    if (p->nthreads > 1) { // the new program starts with just this thread
        end_other_threads(p);
        p->exiting = false;
        p->exiter = 0;
    }
    thread_current()->clear_tid = 0;

    uint64_t old = p->pml4;
    p->pml4 = pml4;
    vmm_switch(pml4);
    vmm_free_space(old);
    proc_release_maps(p);

    p->brk_start = p->brk = brk;
    p->mmap_next = MMAP_BASE;
    snprintf(p->name, sizeof(p->name), "%s", basename(path));
    snprintf(thread_current()->name, sizeof(thread_current()->name), "%s", p->name);
    signal_exec(p);
    thread_current()->fs_base = 0;
    wrmsr(MSR_FS_BASE, 0);
    thread_current()->gs_base = 0;
    wrmsr(MSR_KERNEL_GS_BASE, 0); // the user's GS while we are in the kernel
    fpu_init_state(thread_current()->fpu);
    __asm__ volatile("fxrstor %0" ::"m"(thread_current()->fpu));
    for (int i = 0; i < MAX_FDS; i++)
        if ((p->cloexec >> i & 1) && p->fds[i]) {
            file_put(p->fds[i]);
            p->fds[i] = 0;
        }
    p->cloexec = 0;
    set_cmdline(p, argv);
    if (vfs_normalize(p->cwd_path, path, p->exe, sizeof(p->exe))) snprintf(p->exe, sizeof(p->exe), "%s", path);
    *frame = user_frame(entry, sp);
    return 0;
}

void proc_check_killed(void) {
    struct thread *t = thread_current();
    struct process *p = t->proc;
    if (!p) return;
    if (p->exiting) {
        if (p->exiter != t) thread_leave(); // another thread is ending the process
        return;
    }
    if (p->killed) proc_exit(p->killed); // wait status: terminated by that signal
}

noreturn void proc_exit(int status) {
    struct thread *self = thread_current();
    struct process *p = self->proc;
    if (p->exiting && p->exiter != self) thread_leave(); // someone else is already at it
    if (p == init_proc) panic("init exited with status 0x%x", status);
    end_other_threads(p);
    p->thread = self;

    for (int i = 0; i < MAX_FDS; i++)
        if (p->fds[i]) {
            file_put(p->fds[i]);
            p->fds[i] = 0;
        }
    signal_exit(p);
    vmm_switch(vmm_kernel_pml4());
    vmm_free_space(p->pml4);
    proc_release_maps(p);
    p->pml4 = vmm_kernel_pml4();

    uint64_t fl = irq_save();
    // Orphans are adopted by init, which reaps them.
    bool orphan_zombies = false;
    for (struct process *c = all_procs; c; c = c->next)
        if (c->parent == p) {
            c->parent = init_proc;
            if (c->state == P_ZOMBIE) orphan_zombies = true;
        }
    p->exit_status = status;
    p->state = P_ZOMBIE;
    if (p->parent) {
        wake_all(&p->parent->child_wait);
        signal_send(p->parent, SIGCHLD, p->pid);
    }
    if (orphan_zombies) wake_all(&init_proc->child_wait);
    self->state = T_DEAD;
    schedule();
    irq_restore(fl);
    panic("exited process was scheduled");
}

noreturn void proc_fault(struct int_frame *f, const char *what) {
    struct process *p = thread_current()->proc;
    uint64_t cr2;
    __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    kprintf("\n[%s (pid %d) killed: %s at rip %p", p->name, p->pid, what, (void *)f->rip);
    if (f->vector == 14) kprintf(", address %p", (void *)cr2);
    kprintf("]\n");
    int sig = f->vector == 14 || f->vector == 13 ? 11 : f->vector == 6 ? 4 : f->vector == 0 ? 8 : 6;
    proc_exit(sig); // wait status: terminated by signal `sig`
}

void proc_release_maps(struct process *p) {
    for (int i = 0; i < MAX_VMAPS; i++)
        if (p->maps[i].len) {
            struct vnode *vn = p->maps[i].vn;
            p->maps[i].len = 0;
            if (vn->ops->map_ref) vn->ops->map_ref(vn, -1);
        }
}

void proc_copy_maps(struct process *child, struct process *parent) {
    memcpy(child->maps, parent->maps, sizeof(child->maps));
    for (int i = 0; i < MAX_VMAPS; i++)
        if (child->maps[i].len && child->maps[i].vn->ops->map_ref) child->maps[i].vn->ops->map_ref(child->maps[i].vn, 1);
}

#define WNOHANG 1

int proc_wait(int pid, int *status, int options) {
    struct process *self = thread_current()->proc;
    uint64_t fl = irq_save();
    for (;;) {
        bool have_child = false;
        struct process *found = 0;
        for (struct process *c = all_procs; c; c = c->next) {
            if (c->parent != self || (pid > 0 && c->pid != pid)) continue;
            have_child = true;
            if (c->state == P_ZOMBIE) {
                found = c;
                break;
            }
        }
        if (found) {
            int cpid = found->pid;
            if (status) *status = found->exit_status;
            irq_restore(fl);
            unlink_proc(found);
            thread_free(found->thread);
            kfree(found);
            return cpid;
        }
        if (!have_child) {
            irq_restore(fl);
            return -ECHILD;
        }
        if (options & WNOHANG) {
            irq_restore(fl);
            return 0;
        }
        if (wait_on(&self->child_wait)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
}
