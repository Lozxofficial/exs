// /proc, in the format Linux programs read: meminfo, uptime, mounts, cpuinfo,
// stat, loadavg and version at the top (plus exs's own "input": the keyboards
// and mice found, "sensors": CPU temperature, and "sockets": TCP, UDP and ping sockets), and a directory per process (and "self") with stat,
// status, cmdline, comm and statm. Files are generated when they are read and
// report size 0, as on Linux. readlink of /proc/<pid>/exe and cwd is answered
// by the system call.
#include "fs/vfs.h"
#include "arch.h"
#include "lib/errno.h"
#include "mm/mm.h"
#include "proc/sched.h"
#include "arch/power.h"
#include "dev/input.h"
#include "arch/sensors.h"
#include "net/net.h"

#define GEN_MAX 4096

enum pkind { K_MEMINFO, K_UPTIME, K_MOUNTS, K_CPUINFO, K_STAT, K_LOADAVG, K_VERSION, K_FILESYSTEMS, K_INPUT, K_POWER,
             K_KMSG, K_SENSORS, K_SOCKETS, NTOP };
static const char *const top_names[NTOP] = {"meminfo", "uptime", "mounts", "cpuinfo", "stat", "loadavg", "version",
                                            "filesystems", "input", "power", "kmsg", "sensors",
                                            "sockets"};

enum pidkind { P_STAT, P_STATUS, P_CMDLINE, P_COMM, P_STATM, NPID };
static const char *const pid_names[NPID] = {"stat", "status", "cmdline", "comm", "statm"};

struct pfile {
    struct vnode vn;
    int kind;
    struct pslot *slot; // 0 for the files at the top
};

// One process directory. Slots are reused for new pids once their process
// is gone, so a lookup never allocates more than MAX_SLOTS of them.
#define MAX_SLOTS 64
struct pslot {
    int pid;
    struct vnode dir;
    struct pfile files[NPID];
};

static const struct vnode_ops dir_ops, pid_dir_ops, file_ops;
static struct vnode root = {.type = VDIR, .mode = 0555, .ops = &dir_ops};
static struct pfile top[NTOP];
static struct pslot slots[MAX_SLOTS];

// --- generating the text ------------------------------------------------------------

struct out {
    char *buf;
    uint64_t len;
};

__attribute__((format(printf, 2, 3))) static void put(struct out *o, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (o->len < GEN_MAX) o->len += vsnprintf(o->buf + o->len, GEN_MAX - o->len, fmt, ap);
    va_end(ap);
    if (o->len > GEN_MAX) o->len = GEN_MAX;
}

#if !defined(__aarch64__)
static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}
#endif

static void gen_top(struct out *o, int kind) {
    uint64_t hz = timer_hz(), now = timer_ticks();
    uint64_t total = pmm_total_pages() * 4, free = pmm_free_pages() * 4; // KiB
    int pids[256];
    int n;
    switch (kind) {
    case K_MEMINFO:
        put(o, "MemTotal:       %8lu kB\nMemFree:        %8lu kB\nMemAvailable:   %8lu kB\n", total, free, free);
        put(o, "Buffers:               0 kB\nCached:                0 kB\nShmem:                 0 kB\n");
        put(o, "SwapTotal:             0 kB\nSwapFree:              0 kB\n");
        break;
    case K_UPTIME: {
        uint64_t idle = sched_idle_ticks();
        put(o, "%lu.%02lu %lu.%02lu\n", now / hz, now % hz * 100 / hz, idle / hz, idle % hz * 100 / hz);
        break;
    }
    case K_MOUNTS:
        for (int i = 0; vfs_mount_at(i); i++) {
            const struct vfs_mountinfo *m = vfs_mount_at(i);
            put(o, "%s %s %s rw 0 0\n", m->source, m->path, m->type);
        }
        break;
#if defined(__aarch64__)
    case K_CPUINFO: {
        // MIDR_EL1: implementer, variant, part number and revision, as Linux prints them
        uint64_t midr;
        __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
        uint32_t part = (midr >> 4) & 0xFFF;
        const char *name = part == 0xD03 ? "Cortex-A53" : part == 0xD07 ? "Cortex-A57" : part == 0xD08 ? "Cortex-A72"
                         : part == 0xD0B ? "Cortex-A76" : part == 0xD0C ? "Neoverse-N1" : part == 0xD40 ? "Neoverse-V1"
                         : part == 0xD49 ? "Neoverse-N2" : part == 0x000 ? "QEMU max" : "ARMv8 processor";
        put(o, "processor\t: 0\nmodel name\t: %s\nFeatures\t: fp asimd\nCPU implementer\t: 0x%02lx\n", name,
            (unsigned long)(midr >> 24) & 0xFF);
        put(o, "CPU architecture: 8\nCPU variant\t: 0x%lx\nCPU part\t: 0x%03x\nCPU revision\t: %lu\ncpu cores\t: 1\n\n",
            (unsigned long)(midr >> 20) & 0xF, part, (unsigned long)midr & 0xF);
        if (qemu_virt()) put(o, "Hardware\t: QEMU virt\n");
        break;
    }
#else
    case K_CPUINFO: {
        uint32_t r[4], brand[12] = {0};
        char vendor[13] = {0};
        cpuid(0, r);
        memcpy(vendor, &r[1], 4), memcpy(vendor + 4, &r[3], 4), memcpy(vendor + 8, &r[2], 4);
        cpuid(0x80000000, r);
        if (r[0] >= 0x80000004)
            for (int i = 0; i < 3; i++) cpuid(0x80000002 + i, brand + 4 * i);
        cpuid(1, r);
        put(o, "processor\t: 0\nvendor_id\t: %s\ncpu family\t: %u\nmodel\t\t: %u\nmodel name\t: %s\n", vendor,
            (r[0] >> 8) & 0xF, (r[0] >> 4) & 0xF, (char *)brand);
        put(o, "cpu cores\t: 1\nflags\t\t:%s%s%s%s%s%s\n\n", r[3] & (1 << 0) ? " fpu" : "", r[3] & (1 << 25) ? " sse" : "",
            r[3] & (1 << 26) ? " sse2" : "", r[2] & (1 << 0) ? " pni" : "", r[2] & (1 << 19) ? " sse4_1" : "",
            r[2] & (1 << 20) ? " sse4_2" : "");
        break;
    }
#endif
    case K_STAT: {
        // In USER_HZ (100) ticks: user nice system idle iowait irq softirq.
        uint64_t idle = sched_idle_ticks() * 100 / hz, busy = (now - sched_idle_ticks()) * 100 / hz;
        put(o, "cpu  %lu 0 0 %lu 0 0 0 0 0 0\ncpu0 %lu 0 0 %lu 0 0 0 0 0 0\n", busy, idle, busy, idle);
        n = proc_list(pids, 256);
        put(o, "btime %lu\nprocesses %d\nprocs_running 1\nprocs_blocked 0\n", time_now() - now / hz, n);
        break;
    }
    case K_LOADAVG:
        n = proc_list(pids, 256);
        put(o, "0.00 0.00 0.00 1/%d %d\n", n, n ? pids[n - 1] : 0);
        break;
    case K_VERSION: put(o, "exs version 0.3.0 (Linux system call interface)\n"); break;
    case K_FILESYSTEMS: put(o, "nodev\tramfs\nnodev\ttmpfs\nnodev\tproc\n\tvfat\n"); break;
    case K_INPUT: o->len += input_device_list(o->buf + o->len, (int)(GEN_MAX - o->len)); break;
    case K_POWER: // how this machine is turned off and restarted (arch/power.c)
        o->len += power_describe(o->buf + o->len, GEN_MAX - o->len);
        if (o->len > GEN_MAX) o->len = GEN_MAX;
        break;
    case K_SENSORS: o->len += sensors_report(o->buf + o->len, (int)(GEN_MAX - o->len)); break;
    case K_SOCKETS: { // exs's own: the network sockets, for netstat
        uint64_t fl = irq_save();
        put(o, "proto local                 remote                state\n");
        o->len += tcp_list(o->buf + o->len, (int)(GEN_MAX - o->len));
        o->len += udp_list(o->buf + o->len, (int)(GEN_MAX - o->len));
        o->len += icmp_list(o->buf + o->len, (int)(GEN_MAX - o->len));
        irq_restore(fl);
        break;
    }
    }
}

static void gen_pid(struct out *o, int kind, struct process *p) {
    uint64_t hz = timer_hz();
    int nthreads = p->nthreads ? p->nthreads : 1;
    uint64_t pages = p->state == P_ALIVE ? vmm_user_pages(p->pml4) : 0;
    char state = p->state == P_ZOMBIE ? 'Z' : p->thread && p->thread->state == T_RUNNING ? 'R' : 'S';
    int ppid = p->parent ? p->parent->pid : 0;
    switch (kind) {
    case P_STAT:
        put(o, "%d (%s) %c %d %d %d 0 -1 0 0 0 0 0 %lu 0 0 0 20 0 %d 0 %lu %lu %lu", p->pid, p->name, state, ppid, p->pgid,
            p->sid, p->cpu_ticks * 100 / hz, nthreads, p->start_tick * 100 / hz, (uint64_t)(pages * PAGE_SIZE), pages);
        put(o, " 18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
        break;
    case P_STATUS:
        put(o, "Name:\t%s\nState:\t%c\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\nUid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\n", p->name,
            state, p->pid, p->pid, ppid);
        put(o, "VmRSS:\t%8lu kB\nThreads:\t%d\n", pages * 4, nthreads);
        break;
    case P_CMDLINE:
        if (p->cmdline_len < GEN_MAX) {
            memcpy(o->buf, p->cmdline, p->cmdline_len);
            o->len = p->cmdline_len;
        }
        break;
    case P_COMM: put(o, "%.15s\n", p->name); break;
    case P_STATM: put(o, "%lu %lu 0 0 0 0 0\n", pages, pages); break;
    }
}

static int64_t proc_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct pfile *pf = vn->data;
    struct process *p = 0;
    if (pf->slot && !(p = proc_find(pf->slot->pid))) return -ESRCH; // the process is gone
    if (!pf->slot && pf->kind == K_KMSG) return (int64_t)klog_read(buf, off, len); // bigger than GEN_MAX
    struct out o = {kmalloc(GEN_MAX), 0};
    if (!o.buf) return -ENOMEM;
    if (pf->slot) gen_pid(&o, pf->kind, p);
    else gen_top(&o, pf->kind);
    uint64_t n = 0;
    if (off < o.len) {
        n = o.len - off < len ? o.len - off : len;
        memcpy(buf, o.buf + off, n);
    }
    kfree(o.buf);
    return n;
}

// --- directories ------------------------------------------------------------------

static void init_file(struct pfile *pf, int kind, struct pslot *slot) {
    pf->vn = (struct vnode){.type = VREG, .mode = 0444, .ino = vfs_next_ino(), .ops = &file_ops, .data = pf};
    pf->kind = kind;
    pf->slot = slot;
}

static struct vnode *pid_dir(int pid) {
    struct process *p = proc_find(pid);
    if (!p) return 0;
    uint64_t fl = irq_save();
    struct pslot *s = 0;
    for (int i = 0; i < MAX_SLOTS && !s; i++)
        if (slots[i].pid == pid) s = &slots[i];
    for (int i = 0; i < MAX_SLOTS && !s; i++)
        if (!slots[i].pid || !proc_find(slots[i].pid)) {
            s = &slots[i];
            s->pid = pid;
            s->dir = (struct vnode){.type = VDIR, .mode = 0555, .ino = vfs_next_ino(), .ops = &pid_dir_ops, .data = s,
                                    .parent = &root};
            for (int k = 0; k < NPID; k++) init_file(&s->files[k], k, s);
        }
    irq_restore(fl);
    if (s) s->dir.mtime = time_now() - (timer_ticks() - p->start_tick) / timer_hz();
    return s ? &s->dir : 0;
}

static struct vnode *root_lookup(struct vnode *dir, const char *name) {
    for (int i = 0; i < NTOP; i++)
        if (!strcmp(name, top_names[i])) return &top[i].vn;
    if (!strcmp(name, "self")) return pid_dir(thread_current()->proc->pid);
    int pid = 0;
    for (const char *s = name; *s; s++) {
        if (*s < '0' || *s > '9' || pid > 100000) return 0;
        pid = pid * 10 + (*s - '0');
    }
    return pid ? pid_dir(pid) : 0;
}

static int root_readdir(struct vnode *dir, uint64_t index, char *name, struct vnode **out) {
    if (index < NTOP) {
        snprintf(name, NAME_MAX + 1, "%s", top_names[index]);
        *out = &top[index].vn;
        return 0;
    }
    if (index == NTOP) {
        snprintf(name, NAME_MAX + 1, "self");
        return (*out = pid_dir(thread_current()->proc->pid)) ? 0 : -1;
    }
    int pids[256];
    int n = proc_list(pids, 256);
    for (uint64_t i = index - NTOP - 1; i < (uint64_t)n; i++) {
        // a process may have gone since the list was made: skip to the next
        if (!(*out = pid_dir(pids[i]))) continue;
        snprintf(name, NAME_MAX + 1, "%d", pids[i]);
        return 0;
    }
    return -1;
}

static struct vnode *pid_lookup(struct vnode *dir, const char *name) {
    struct pslot *s = dir->data;
    for (int k = 0; k < NPID; k++)
        if (!strcmp(name, pid_names[k])) return &s->files[k].vn;
    return 0;
}

static int pid_readdir(struct vnode *dir, uint64_t index, char *name, struct vnode **out) {
    struct pslot *s = dir->data;
    if (index >= NPID) return -1;
    snprintf(name, NAME_MAX + 1, "%s", pid_names[index]);
    *out = &s->files[index].vn;
    return 0;
}

static const struct vnode_ops dir_ops = {.lookup = root_lookup, .readdir = root_readdir};
static const struct vnode_ops pid_dir_ops = {.lookup = pid_lookup, .readdir = pid_readdir};
static const struct vnode_ops file_ops = {.read = proc_read};

struct vnode *procfs_create_root(void) {
    root.ino = vfs_next_ino();
    for (int i = 0; i < NTOP; i++) init_file(&top[i], i, 0);
    return &root;
}
