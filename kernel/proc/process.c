// Processes: creation, fork, exec, exit and wait.
// Each process has one thread for now; clone() for threads comes later.
#include "proc/sched.h"
#include "arch/cpu.h"
#include "fs/vfs.h"
#include "lib/errno.h"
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

void proc_init(void) {}

static struct process *proc_alloc(const char *name) {
    struct process *p = kzalloc(sizeof(*p));
    if (!p) return 0;
    p->pid = __atomic_fetch_add(&next_pid, 1, __ATOMIC_RELAXED);
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->mmap_next = MMAP_BASE;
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

    char *argv[] = {(char *)path, 0};
    char *envp[] = {"PATH=/bin", "HOME=/", "TERM=exs", 0};
    uint64_t entry, sp;
    int err = elf_load(path, argv, envp, &p->pml4, &entry, &sp, &p->brk);
    if (err) panic("cannot start %s (error %d)", path, -err);
    p->brk_start = p->brk;

    struct int_frame f = user_frame(entry, sp);
    p->thread = uthread_create(p->name, &f);
    if (!p->thread) panic("out of memory creating init");
    p->thread->proc = p;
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
    child->thread = uthread_create(child->name, &f);
    if (!child->thread) {
        vmm_free_space(child->pml4);
        kfree(child);
        return -ENOMEM;
    }
    child->thread->proc = child;
    child->thread->fs_base = thread_current()->fs_base;
    __asm__ volatile("fxsave %0" : "=m"(child->thread->fpu)); // the parent's live FPU state

    child->parent = parent;
    child->cwd = parent->cwd;
    memcpy(child->cwd_path, parent->cwd_path, sizeof(child->cwd_path));
    child->brk_start = parent->brk_start;
    child->brk = parent->brk;
    child->mmap_next = parent->mmap_next;
    proc_copy_maps(child, parent);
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

    uint64_t old = p->pml4;
    p->pml4 = pml4;
    vmm_switch(pml4);
    vmm_free_space(old);
    proc_release_maps(p);

    p->brk_start = p->brk = brk;
    p->mmap_next = MMAP_BASE;
    snprintf(p->name, sizeof(p->name), "%s", basename(path));
    snprintf(thread_current()->name, sizeof(thread_current()->name), "%s", p->name);
    thread_current()->fs_base = 0;
    wrmsr(MSR_FS_BASE, 0);
    fpu_init_state(thread_current()->fpu);
    __asm__ volatile("fxrstor %0" ::"m"(thread_current()->fpu));
    // Every descriptor is inherited; close-on-exec is not implemented yet.
    *frame = user_frame(entry, sp);
    return 0;
}

noreturn void proc_exit(int status) {
    struct process *p = thread_current()->proc;
    if (p == init_proc) panic("init exited with status 0x%x", status);

    for (int i = 0; i < MAX_FDS; i++)
        if (p->fds[i]) {
            file_put(p->fds[i]);
            p->fds[i] = 0;
        }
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
    if (p->parent) wake_all(&p->parent->child_wait);
    if (orphan_zombies) wake_all(&init_proc->child_wait);
    thread_current()->state = T_DEAD;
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
        wait_on(&self->child_wait);
    }
}
