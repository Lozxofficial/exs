// System calls. Numbers, arguments and errors follow Linux x86_64, so
// unmodified Linux programs (statically linked with glibc or musl) run, as do
// exs's own libc and Kotlin/Native on top of it.
// Arguments arrive in rdi, rsi, rdx, r10, r8, r9; the result goes back in rax.
#include "proc/sched.h"
#include "arch/cpu.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/uaccess.h"
#include "mm/mm.h"
#include "net/net.h"
#include "net/netconf.h"
#include "arch/power.h"
#include "dev/block.h"

#define SYS_read 0
#define SYS_write 1
#define SYS_open 2
#define SYS_close 3
#define SYS_poll 7
#define SYS_stat 4
#define SYS_fstat 5
#define SYS_lstat 6
#define SYS_lseek 8
#define SYS_mmap 9
#define SYS_mprotect 10
#define SYS_munmap 11
#define SYS_brk 12
#define SYS_rt_sigaction 13
#define SYS_rt_sigprocmask 14
#define SYS_ioctl 16
#define SYS_readv 19
#define SYS_writev 20
#define SYS_access 21
#define SYS_select 23
#define SYS_pipe 22
#define SYS_sched_yield 24
#define SYS_dup 32
#define SYS_dup2 33
#define SYS_nanosleep 35
#define SYS_getpid 39
#define SYS_socket 41
#define SYS_connect 42
#define SYS_accept 43
#define SYS_sendto 44
#define SYS_recvfrom 45
#define SYS_sendmsg 46
#define SYS_recvmsg 47
#define SYS_shutdown 48
#define SYS_bind 49
#define SYS_listen 50
#define SYS_getsockname 51
#define SYS_getpeername 52
#define SYS_socketpair 53
#define SYS_setsockopt 54
#define SYS_getsockopt 55
#define SYS_fork 57
#define SYS_vfork 58
#define SYS_execve 59
#define SYS_exit 60
#define SYS_wait4 61
#define SYS_kill 62
#define SYS_uname 63
#define SYS_fcntl 72
#define SYS_fsync 74
#define SYS_fdatasync 75
#define SYS_truncate 76
#define SYS_ftruncate 77
#define SYS_getcwd 79
#define SYS_chdir 80
#define SYS_rename 82
#define SYS_mkdir 83
#define SYS_rmdir 84
#define SYS_unlink 87
#define SYS_symlink 88
#define SYS_readlink 89
#define SYS_chmod 90
#define SYS_fchmod 91
#define SYS_umask 95
#define SYS_gettimeofday 96
#define SYS_sysinfo 99
#define SYS_getuid 102
#define SYS_getgid 104
#define SYS_geteuid 107
#define SYS_getegid 108
#define SYS_getppid 110
#define SYS_arch_prctl 158
#define SYS_sethostname 170
#define SYS_gettid 186
#define SYS_getdents64 217
#define SYS_set_tid_address 218
#define SYS_clock_gettime 228
#define SYS_exit_group 231
#define SYS_openat 257
#define SYS_newfstatat 262
#define SYS_renameat 264
#define SYS_pselect6 270
#define SYS_ppoll 271
#define SYS_accept4 288
#define SYS_pipe2 293
#define SYS_pread64 17
#define SYS_pwrite64 18
#define SYS_rt_sigreturn 15
#define SYS_pause 34
#define SYS_getitimer 36
#define SYS_alarm 37
#define SYS_setitimer 38
#define SYS_flock 73
#define SYS_fchdir 81
#define SYS_chown 92
#define SYS_fchown 93
#define SYS_lchown 94
#define SYS_getrlimit 97
#define SYS_getrusage 98
#define SYS_times 100
#define SYS_setuid 105
#define SYS_setgid 106
#define SYS_setpgid 109
#define SYS_getpgrp 111
#define SYS_setsid 112
#define SYS_setreuid 113
#define SYS_setregid 114
#define SYS_getgroups 115
#define SYS_setgroups 116
#define SYS_setresuid 117
#define SYS_getresuid 118
#define SYS_setresgid 119
#define SYS_getresgid 120
#define SYS_getpgid 121
#define SYS_setfsuid 122
#define SYS_setfsgid 123
#define SYS_getsid 124
#define SYS_rt_sigpending 127
#define SYS_rt_sigtimedwait 128
#define SYS_rt_sigsuspend 130
#define SYS_sigaltstack 131
#define SYS_statfs 137
#define SYS_fstatfs 138
#define SYS_getpriority 140
#define SYS_setpriority 141
#define SYS_setrlimit 160
#define SYS_sync 162
#define SYS_reboot 169
#define SYS_time 201
#define SYS_clock_getres 229
#define SYS_clock_nanosleep 230
#define SYS_mkdirat 258
#define SYS_fchownat 260
#define SYS_unlinkat 263
#define SYS_symlinkat 266
#define SYS_readlinkat 267
#define SYS_fchmodat 268
#define SYS_faccessat 269
#define SYS_utimensat 280
#define SYS_dup3 292
#define SYS_prlimit64 302
#define SYS_syncfs 306
#define SYS_getcpu 309
#define SYS_renameat2 316
#define SYS_faccessat2 439
// exs extensions, far from Linux's range
#define SYS_clone 56
#define SYS_madvise 28
#define SYS_prctl 157
#define SYS_tkill 200
#define SYS_futex 202
#define SYS_sched_getaffinity 204
#define SYS_tgkill 234
#define SYS_set_robust_list 273
#define SYS_getrandom 318
#define SYS_exs_proclist 1000
#define SYS_exs_cpustat 1001
#define SYS_exs_trace 1002

#define AT_FDCWD -100
#define AT_REMOVEDIR 0x200
#define AT_EMPTY_PATH 0x1000
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define ARCH_SET_GS 0x1001
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004
#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define PROT_READ 0x1
#define PROT_WRITE 0x2
#define PROT_EXEC 0x4

#define S_IFCHR 0020000
#define S_IFBLK 0060000
#define S_IFDIR 0040000
#define S_IFREG 0100000
#define S_IFIFO 0010000
#define S_IFSOCK 0140000
#define S_IFLNK 0120000
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define F_DUPFD 0
#define F_DUPFD_CLOEXEC 1030
#define FD_CLOEXEC 1
#define CLOCK_REALTIME 0

static struct process *cur(void) { return thread_current()->proc; }

static struct file *get_fd(int fd) {
    if (fd < 0 || fd >= MAX_FDS) return 0;
    return cur()->fds[fd];
}

static int alloc_fd(struct file *f, int min) {
    struct process *p = cur();
    uint64_t fl = irq_save(); // another thread may be allocating too
    for (int i = min; i < MAX_FDS; i++)
        if (!p->fds[i]) {
            p->fds[i] = f;
            p->cloexec &= ~(1ULL << i);
            irq_restore(fl);
            return i;
        }
    irq_restore(fl);
    return -EMFILE;
}

int fd_install(struct file *f) { return alloc_fd(f, 0); }

static void set_cloexec(int fd, bool on) {
    if (fd < 0 || fd >= MAX_FDS) return;
    if (on) cur()->cloexec |= 1ULL << fd;
    else cur()->cloexec &= ~(1ULL << fd);
}

// The directory a *at() call's relative path starts from.
static int at_dir(int dirfd, const char *path, struct vnode **out) {
    if (*path == '/' || dirfd == AT_FDCWD) {
        *out = cur()->cwd;
        return 0;
    }
    struct file *f = get_fd(dirfd);
    if (!f) return -EBADF;
    if (f->vn->type != VDIR) return -ENOTDIR;
    *out = f->vn;
    return 0;
}

// Path arguments are copied into this kernel buffer first.
#define GET_PATH(var, uptr)                                  \
    char var[PATH_MAX];                                      \
    do {                                                     \
        int _e = copy_str_from_user(var, (const char *)(uptr), PATH_MAX); \
        if (_e) return _e;                                   \
    } while (0)

// --- files ----------------------------------------------------------------------

static int64_t sys_read(int fd, void *buf, uint64_t len) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (!user_range_ok(buf, len, true)) return -EFAULT;
    return file_read(f, buf, len);
}

static int64_t sys_write(int fd, const void *buf, uint64_t len) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (!user_range_ok(buf, len, false)) return -EFAULT;
    return file_write(f, buf, len);
}

struct iovec {
    void *base;
    uint64_t len;
};

static int64_t sys_rwv(int fd, const struct iovec *uiov, int cnt, bool write) {
    if (cnt < 0 || cnt > 1024) return -EINVAL;
    int64_t total = 0;
    for (int i = 0; i < cnt; i++) {
        struct iovec v;
        if (copy_from_user(&v, &uiov[i], sizeof(v))) return -EFAULT;
        if (!v.len) continue;
        int64_t n = write ? sys_write(fd, v.base, v.len) : sys_read(fd, v.base, v.len);
        if (n < 0) return total ? total : n;
        total += n;
        if ((uint64_t)n < v.len) break;
    }
    return total;
}

static void follow_proc_link(char *path);

static int64_t sys_openat(int dirfd, const char *upath, int flags) {
    GET_PATH(path, upath);
    follow_proc_link(path);
    struct vnode *base;
    int err = at_dir(dirfd, path, &base);
    if (err) return err;
    struct file *f;
    err = vfs_open(path, flags & ~O_CLOEXEC, base, &f);
    if (err) return err;
    int fd = alloc_fd(f, 0);
    if (fd < 0) file_put(f);
    else set_cloexec(fd, flags & O_CLOEXEC);
    return fd;
}

static int64_t sys_pread(int fd, void *buf, uint64_t len, int64_t off, bool write) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type == VCHR || f->vn->type == VFIFO || f->vn->type == VSOCK) return -ESPIPE;
    if (off < 0) return -EINVAL;
    if (!user_range_ok(buf, len, !write)) return -EFAULT;
    // The file offset is left as it was (threads sharing the file may race on it).
    uint64_t saved = f->off;
    int saved_flags = f->flags;
    f->off = off;
    f->flags &= ~O_APPEND;
    int64_t r = write ? file_write(f, buf, len) : file_read(f, buf, len);
    f->off = saved;
    f->flags = saved_flags;
    return r;
}

static int64_t sys_close(int fd) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    cur()->fds[fd] = 0;
    set_cloexec(fd, false);
    file_put(f);
    return 0;
}

static int64_t sys_lseek(int fd, int64_t off, int whence) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type == VCHR || f->vn->type == VFIFO) return -ESPIPE;
    if (f->vn->type == VDIR && whence == SEEK_SET && off == 0) return f->off = 0; // rewinddir
    int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)f->off
                 : whence == SEEK_END ? (int64_t)f->vn->size : -1;
    if (base < 0 || base + off < 0) return -EINVAL;
    f->off = base + off;
    return f->off;
}

struct linux_stat {
    uint64_t dev, ino, nlink;
    uint32_t mode, uid, gid, _pad0;
    uint64_t rdev;
    int64_t size, blksize, blocks;
    uint64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    int64_t _reserved[3];
};

static int fill_stat(struct vnode *vn, void *ubuf) {
    struct linux_stat st = {0};
    st.dev = 1;
    st.ino = vn->ino;
    st.nlink = 1;
    st.mode = vn->mode | (vn->type == VDIR   ? S_IFDIR
                          : vn->type == VCHR ? S_IFCHR
                          : vn->type == VBLK ? S_IFBLK
                          : vn->type == VFIFO ? S_IFIFO
                          : vn->type == VSOCK ? S_IFSOCK
                          : vn->type == VLNK ? S_IFLNK
                                             : S_IFREG);
    st.size = vn->type == VREG || vn->type == VBLK || vn->type == VLNK ? vn->size : 0;
    st.blksize = 4096;
    st.blocks = (st.size + 511) / 512;
    st.atime = st.mtime = st.ctime = vn->mtime;
    return copy_to_user(ubuf, &st, sizeof(st));
}

static int64_t sys_fstatat(int dirfd, const char *upath, void *ubuf, int flags) {
    GET_PATH(path, upath);
    if (!*path && (flags & AT_EMPTY_PATH)) {
        if (dirfd == AT_FDCWD) return fill_stat(cur()->cwd, ubuf);
        struct file *f = get_fd(dirfd);
        return f ? fill_stat(f->vn, ubuf) : -EBADF;
    }
    if (!(flags & 0x100)) follow_proc_link(path); // AT_SYMLINK_NOFOLLOW (lstat) leaves the link
    struct vnode *base, *vn;
    int err = at_dir(dirfd, path, &base);
    if (!err) err = flags & 0x100 ? vfs_lookup_nofollow(path, base, &vn) : vfs_lookup(path, base, &vn);
    return err ? err : fill_stat(vn, ubuf);
}

static int64_t sys_fstat(int fd, void *ubuf) {
    struct file *f = get_fd(fd);
    return f ? fill_stat(f->vn, ubuf) : -EBADF;
}

static int64_t sys_ioctl(int fd, uint64_t req, uint64_t arg) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    return f->vn->ops->ioctl ? f->vn->ops->ioctl(f->vn, req, arg) : -ENOTTY;
}

static int64_t sys_dup2(int oldfd, int newfd) {
    struct file *f = get_fd(oldfd);
    if (!f || newfd < 0 || newfd >= MAX_FDS) return -EBADF;
    if (oldfd == newfd) return newfd;
    struct process *p = cur();
    if (p->fds[newfd]) file_put(p->fds[newfd]);
    file_get(f);
    p->fds[newfd] = f;
    set_cloexec(newfd, false);
    return newfd;
}

static int64_t sys_dup3(int oldfd, int newfd, int flags) {
    if (oldfd == newfd || (flags & ~O_CLOEXEC)) return -EINVAL;
    int64_t r = sys_dup2(oldfd, newfd);
    if (r >= 0) set_cloexec(newfd, flags & O_CLOEXEC);
    return r;
}

static int64_t sys_dup(int fd) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    int nfd = alloc_fd(f, 0);
    if (nfd >= 0) file_get(f);
    return nfd;
}

struct linux_dirent64 {
    uint64_t ino;
    int64_t off;
    uint16_t reclen;
    uint8_t type;
    char name[];
};

static int64_t sys_getdents64(int fd, uint8_t *ubuf, uint64_t len) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    struct vnode *dir = f->vn;
    if (dir->type != VDIR) return -ENOTDIR;
    if (!user_range_ok(ubuf, len, true)) return -EFAULT;

    uint64_t used = 0;
    char name[NAME_MAX + 1];
    for (;;) {
        struct vnode *vn;
        // offsets 0 and 1 are "." and ".."
        if (f->off == 0) {
            memcpy(name, ".", 2);
            vn = dir;
        } else if (f->off == 1) {
            memcpy(name, "..", 3);
            vn = dir->parent ? dir->parent : dir;
        } else if (dir->ops->readdir(dir, f->off - 2, name, &vn)) {
            break;
        }
        uint64_t namelen = strlen(name);
        uint64_t reclen = (sizeof(struct linux_dirent64) + namelen + 1 + 7) & ~7ULL;
        if (used + reclen > len) {
            if (!used) return -EINVAL;
            break;
        }
        struct linux_dirent64 *d = (struct linux_dirent64 *)(ubuf + used);
        d->ino = vn->ino;
        d->off = f->off + 1;
        d->reclen = reclen;
        d->type = vn->type == VDIR ? 4 : vn->type == VCHR ? 2 : vn->type == VBLK ? 6 : vn->type == VSOCK ? 12 : vn->type == VLNK ? 10 : 8; // DT_*
        memcpy(d->name, name, namelen + 1);
        used += reclen;
        f->off++;
    }
    return used;
}

static int64_t sys_getcwd(char *ubuf, uint64_t size) {
    struct process *p = cur();
    uint64_t n = strlen(p->cwd_path) + 1;
    if (n > size) return -ERANGE;
    int err = copy_to_user(ubuf, p->cwd_path, n);
    return err ? err : (int64_t)n;
}

static int64_t sys_chdir(const char *upath) {
    GET_PATH(path, upath);
    struct process *p = cur();
    struct vnode *vn;
    int err = vfs_lookup(path, p->cwd, &vn);
    if (err) return err;
    if (vn->type != VDIR) return -ENOTDIR;
    char norm[sizeof(p->cwd_path)];
    err = vfs_normalize(p->cwd_path, path, norm, sizeof(norm));
    if (err) return err;
    p->cwd = vn;
    memcpy(p->cwd_path, norm, sizeof(norm));
    return 0;
}

static int64_t sys_fchdir(int fd) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VDIR) return -ENOTDIR;
    struct process *p = cur();
    char path[sizeof(p->cwd_path)];
    int err = vfs_path_of(f->vn, path, sizeof(path));
    if (err) return err;
    p->cwd = f->vn;
    memcpy(p->cwd_path, path, sizeof(path));
    return 0;
}

static int64_t sys_mkdirat(int dirfd, const char *upath) {
    GET_PATH(path, upath);
    struct vnode *base;
    int err = at_dir(dirfd, path, &base);
    return err ? err : vfs_mkdir(path, base);
}

// unlink removes files, rmdir directories; the filesystems do either.
static int64_t sys_unlinkat(int dirfd, const char *upath, bool dir) {
    GET_PATH(path, upath);
    struct vnode *base, *vn;
    int err = at_dir(dirfd, path, &base);
    if (!err) err = vfs_lookup_nofollow(path, base, &vn); // removes a link, not what it points to
    if (err) return err;
    if (dir && vn->type != VDIR) return -ENOTDIR;
    if (!dir && vn->type == VDIR) return -EISDIR;
    return vfs_unlink(path, base);
}

#define RENAME_NOREPLACE 1

static int64_t sys_renameat(int olddirfd, const char *ufrom, int newdirfd, const char *uto, int flags) {
    GET_PATH(from, ufrom);
    GET_PATH(to, uto);
    struct vnode *obase, *nbase, *vn;
    int err = at_dir(olddirfd, from, &obase);
    if (!err) err = at_dir(newdirfd, to, &nbase);
    if (err) return err;
    if (flags & ~RENAME_NOREPLACE) return -EINVAL;
    if ((flags & RENAME_NOREPLACE) && !vfs_lookup_nofollow(to, nbase, &vn)) return -EEXIST;
    // vfs_rename takes one starting directory: fine unless both paths are
    // relative to different ones.
    if (*from != '/' && *to != '/' && obase != nbase) return -EXDEV;
    return vfs_rename(from, to, *from != '/' ? obase : nbase);
}

// No users or permissions yet: existence is all access() can check.
static int64_t sys_faccessat(int dirfd, const char *upath) {
    GET_PATH(path, upath);
    struct vnode *base, *vn;
    int err = at_dir(dirfd, path, &base);
    return err ? err : vfs_lookup(path, base, &vn);
}

#define UTIME_NOW ((1L << 30) - 1)
#define UTIME_OMIT ((1L << 30) - 2)

static int64_t sys_utimensat(int dirfd, const char *upath, const int64_t *utimes, int flags) {
    struct vnode *vn;
    if (!upath) { // futimens(fd)
        struct file *f = get_fd(dirfd);
        if (!f) return -EBADF;
        vn = f->vn;
    } else {
        GET_PATH(path, upath);
        struct vnode *base;
        int err = at_dir(dirfd, path, &base);
        if (!err) err = vfs_lookup(path, base, &vn);
        if (err) return err;
    }
    int64_t ts[4] = {0, UTIME_NOW, 0, UTIME_NOW};
    if (utimes && copy_from_user(ts, utimes, sizeof(ts))) return -EFAULT;
    if (vn->protected) return -EPERM; // the built-in apps keep their dates too
    // One time stamp is kept (in memory), the modification time.
    if (ts[3] == UTIME_NOW) vn->mtime = time_now();
    else if (ts[3] != UTIME_OMIT) vn->mtime = ts[2];
    return 0;
}

// /proc/<pid>/exe and cwd (and /proc/self/...) act like Linux's links: readlink gives their target, and open,
// stat and execve follow them. Returns the target, or 0 for other paths.
static const char *proc_link(const char *path) {
    char norm[PATH_MAX];
    if (strncmp(path, "/proc/", 6) && *path == '/') return 0;
    if (vfs_normalize(cur()->cwd_path, path, norm, sizeof(norm)) || strncmp(norm, "/proc/", 6)) return 0;
    const char *s = norm + 6;
    struct process *p = 0;
    if (!strncmp(s, "self/", 5)) {
        p = cur();
        s += 5;
    } else if (*s >= '0' && *s <= '9') {
        int pid = 0;
        while (*s >= '0' && *s <= '9') pid = pid * 10 + (*s++ - '0');
        p = *s == '/' ? proc_find(pid) : 0;
        s++;
    }
    if (p && !strcmp(s, "exe")) return p->exe;
    if (p && !strcmp(s, "cwd")) return p->cwd_path;
    return 0;
}

// Replaces a /proc link in a path buffer with what it points to.
static void follow_proc_link(char *path) {
    const char *target = proc_link(path);
    if (target) snprintf(path, PATH_MAX, "%s", target);
}

static int64_t sys_readlinkat(int dirfd, const char *upath, char *ubuf, int64_t size) {
    GET_PATH(path, upath);
    if (size <= 0) return -EINVAL;
    const char *target = proc_link(path);
    if (!target) {
        struct vnode *base, *vn;
        int err = at_dir(dirfd, path, &base);
        if (!err) err = vfs_lookup_nofollow(path, base, &vn);
        if (err) return err;
        char buf[PATH_MAX];
        int64_t n = vfs_readlink(vn, buf, sizeof(buf)); // -EINVAL: it exists, but is not a link
        if (n < 0) return n;
        if (n > size) n = size;
        return copy_to_user(ubuf, buf, n) ? -EFAULT : n;
    }
    int64_t n = strlen(target);
    if (n > size) n = size;
    return copy_to_user(ubuf, target, n) ? -EFAULT : n;
}

static int64_t sys_symlinkat(const char *utarget, int dirfd, const char *upath) {
    GET_PATH(target, utarget);
    GET_PATH(path, upath);
    struct vnode *base;
    int err = at_dir(dirfd, path, &base);
    return err ? err : vfs_symlink(target, path, base);
}

static int64_t sys_pipe(int *ufds, int flags) {
    struct file *r, *w;
    int err = pipe_create(&r, &w);
    if (err) return err;
    r->flags |= flags & O_NONBLOCK;
    w->flags |= flags & O_NONBLOCK;
    int fds[2] = {alloc_fd(r, 0), -1};
    if (fds[0] >= 0) fds[1] = alloc_fd(w, 0);
    if (fds[1] < 0) {
        if (fds[0] >= 0) cur()->fds[fds[0]] = 0;
        file_put(r);
        file_put(w);
        return -EMFILE;
    }
    set_cloexec(fds[0], flags & O_CLOEXEC);
    set_cloexec(fds[1], flags & O_CLOEXEC);
    err = copy_to_user(ufds, fds, sizeof(fds));
    if (err) {
        sys_close(fds[0]);
        sys_close(fds[1]);
    }
    return err;
}

static int64_t sys_truncate_vn(struct vnode *vn, int64_t len) {
    if (len < 0) return -EINVAL;
    if (vn->type == VDIR) return -EISDIR;
    if (vn->type != VREG) return -EINVAL;
    if (vn->protected) return -EPERM;
    return vn->ops->truncate ? vn->ops->truncate(vn, len) : -EROFS;
}

static int64_t sys_truncate(const char *upath, int64_t len) {
    GET_PATH(path, upath);
    struct vnode *vn;
    int err = vfs_lookup(path, cur()->cwd, &vn);
    return err ? err : sys_truncate_vn(vn, len);
}

static int64_t sys_ftruncate(int fd, int64_t len) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EINVAL;
    return sys_truncate_vn(f->vn, len);
}

static int64_t sys_fchmodat(int dirfd, const char *upath, uint32_t mode) {
    GET_PATH(path, upath);
    struct vnode *base, *vn;
    int err = at_dir(dirfd, path, &base);
    if (!err) err = vfs_lookup(path, base, &vn);
    if (err) return err;
    if (vn->protected) return -EPERM;
    vn->mode = mode & 07777; // kept in memory only; FAT has no permission bits
    return 0;
}

static int64_t sys_fcntl(int fd, int cmd, uint64_t arg) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    switch (cmd) {
    case F_GETFD: return cur()->cloexec >> fd & 1 ? FD_CLOEXEC : 0;
    case F_SETFD: set_cloexec(fd, arg & FD_CLOEXEC); return 0;
    case F_GETFL: return f->flags;
    case F_SETFL: f->flags = (f->flags & ~(O_APPEND | O_NONBLOCK)) | (arg & (O_APPEND | O_NONBLOCK)); return 0;
    case F_DUPFD:
    case F_DUPFD_CLOEXEC: {
        if (arg >= MAX_FDS) return -EINVAL;
        int nfd = alloc_fd(f, arg);
        if (nfd >= 0) {
            file_get(f);
            set_cloexec(nfd, cmd == F_DUPFD_CLOEXEC);
        }
        return nfd;
    }
    case 5: // F_GETLK: nothing is ever locked
    case 6: // F_SETLK
    case 7: // F_SETLKW
        if (cmd == 5) {
            int16_t unlck = 2; // l_type = F_UNLCK
            return copy_to_user((void *)arg, &unlck, 2);
        }
        return 0;
    }
    return -EINVAL;
}

// --- poll and select -------------------------------------------------------------

struct pollfd {
    int fd;
    int16_t events, revents;
};

#define POLL_MAX 256

// Ticks from now for a timeout in ms (negative: forever).
static uint64_t deadline_ms(int64_t ms) {
    if (ms < 0) return UINT64_MAX;
    return timer_ticks() + (ms * timer_hz() + 999) / 1000;
}

static int64_t do_poll(struct pollfd *ufds, uint64_t n, uint64_t deadline) {
    if (n > POLL_MAX) return -EINVAL;
    struct pollfd fds[POLL_MAX];
    if (copy_from_user(fds, ufds, n * sizeof(*fds))) return -EFAULT;
    int ready;
    uint64_t fl = irq_save();
    for (;;) {
        ready = 0;
        for (uint64_t i = 0; i < n; i++) {
            fds[i].revents = 0;
            if (fds[i].fd < 0) continue;
            struct file *f = get_fd(fds[i].fd);
            int r = f ? file_poll(f) : POLLNVAL;
            fds[i].revents = r & (fds[i].events | POLLERR | POLLHUP | POLLNVAL);
            if (fds[i].revents) ready++;
        }
        if (ready || timer_ticks() >= deadline) break;
        if (wait_any(deadline)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    irq_restore(fl);
    for (uint64_t i = 0; i < n; i++)
        if (copy_to_user(&ufds[i].revents, &fds[i].revents, sizeof(int16_t))) return -EFAULT;
    return ready;
}

static int64_t sys_ppoll(struct pollfd *ufds, uint64_t n, const int64_t *uts) {
    uint64_t deadline = UINT64_MAX;
    if (uts) {
        int64_t ts[2];
        if (copy_from_user(ts, uts, sizeof(ts))) return -EFAULT;
        deadline = deadline_ms(ts[0] * 1000 + (ts[1] + 999999) / 1000000);
    }
    return do_poll(ufds, n, deadline);
}

// select() on top of the same readiness checks; fd_set is a 1024-bit map.
static int64_t do_select(int nfds, uint64_t *urd, uint64_t *uwr, uint64_t *uex, uint64_t deadline) {
    if (nfds < 0) return -EINVAL;
    if (nfds > MAX_FDS) nfds = MAX_FDS;
    uint64_t rd = 0, wr = 0, ex = 0, ord, owr;
    int words = 1; // MAX_FDS == 64 fits one word
    if ((urd && copy_from_user(&rd, urd, 8 * words)) || (uwr && copy_from_user(&wr, uwr, 8 * words)) ||
        (uex && copy_from_user(&ex, uex, 8 * words)))
        return -EFAULT;
    if (nfds < 64) {
        uint64_t mask = (1ULL << nfds) - 1;
        rd &= mask, wr &= mask;
    }
    for (int i = 0; i < nfds; i++)
        if (((rd | wr) >> i & 1) && !get_fd(i)) return -EBADF;
    int ready;
    uint64_t fl = irq_save();
    for (;;) {
        ord = owr = 0;
        ready = 0;
        for (int i = 0; i < nfds; i++) {
            if (!((rd | wr) >> i & 1)) continue;
            int r = file_poll(get_fd(i));
            if ((rd >> i & 1) && (r & (POLLIN | POLLHUP | POLLERR))) ord |= 1ULL << i, ready++;
            if ((wr >> i & 1) && (r & (POLLOUT | POLLERR))) owr |= 1ULL << i, ready++;
        }
        if (ready || timer_ticks() >= deadline) break;
        if (wait_any(deadline)) {
            irq_restore(fl);
            return -EINTR;
        }
    }
    irq_restore(fl);
    uint64_t zero = 0;
    if ((urd && copy_to_user(urd, &ord, 8)) || (uwr && copy_to_user(uwr, &owr, 8)) || (uex && copy_to_user(uex, &zero, 8)))
        return -EFAULT;
    return ready;
}

static int64_t sys_select(int nfds, uint64_t *rd, uint64_t *wr, uint64_t *ex, const int64_t *utv, bool nsec) {
    uint64_t deadline = UINT64_MAX;
    if (utv) {
        int64_t tv[2];
        if (copy_from_user(tv, utv, sizeof(tv))) return -EFAULT;
        deadline = deadline_ms(tv[0] * 1000 + (nsec ? (tv[1] + 999999) / 1000000 : (tv[1] + 999) / 1000));
    }
    return do_select(nfds, rd, wr, ex, deadline);
}

// --- sockets -------------------------------------------------------------------------

#define AF_UNIX 1
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define IPPROTO_ICMP 1
#define SOCK_NONBLOCK 04000
#define MSG_DONTWAIT 0x40
#define SOL_SOCKET 1
#define SO_ERROR 4

// Name from a sockaddr_un: {u16 family; char path[108]}. Abstract names
// (leading NUL) are kept with an '@' in front.
static int sockaddr_name(const void *uaddr, uint64_t len, char *name) {
    uint8_t sa[110] = {0};
    if (len < 3 || len > sizeof(sa)) return -EINVAL;
    if (copy_from_user(sa, uaddr, len)) return -EFAULT;
    if ((sa[0] | sa[1] << 8) != AF_UNIX) return -EAFNOSUPPORT;
    if (sa[2] == 0) {
        name[0] = '@';
        memcpy(name + 1, sa + 3, len - 3);
        name[len - 2] = 0;
    } else {
        memcpy(name, sa + 2, len - 2);
        name[len - 2] = 0;
    }
    return 0;
}

#define SOCK_CLOEXEC 02000000

static int install_flags(struct file *f, int flags) {
    if (flags & SOCK_NONBLOCK) f->flags |= O_NONBLOCK;
    int fd = alloc_fd(f, 0);
    if (fd < 0) file_put(f);
    else set_cloexec(fd, flags & SOCK_CLOEXEC);
    return fd;
}

static int64_t sys_socket(int domain, int type, int proto) {
    struct file *f;
    int err;
    if (domain == AF_INET && (type & 0xF) == SOCK_STREAM) err = tcp_socket(&f);
    else if (domain == AF_INET && (type & 0xF) == SOCK_DGRAM && proto == IPPROTO_ICMP) err = icmp_socket(&f);
    else if (domain == AF_INET && (type & 0xF) == SOCK_DGRAM) err = udp_socket(&f);
    else if (domain != AF_UNIX && domain != AF_INET) return -EAFNOSUPPORT;
    else if ((type & 0xF) != SOCK_STREAM) return -EPROTONOSUPPORT;
    else err = unix_socket(&f);
    return err ? err : install_flags(f, type);
}

// An IPv4 sockaddr_in: {u16 family; u16 port; u32 addr}, both big-endian.
static int sockaddr_in(const void *uaddr, uint64_t len, uint32_t *ip, uint16_t *port) {
    uint8_t sa[8];
    if (len < sizeof(sa)) return -EINVAL;
    if (copy_from_user(sa, uaddr, sizeof(sa))) return -EFAULT;
    if ((sa[0] | sa[1] << 8) != AF_INET) return -EAFNOSUPPORT;
    *port = sa[2] << 8 | sa[3];
    *ip = (uint32_t)sa[4] << 24 | sa[5] << 16 | sa[6] << 8 | sa[7];
    return 0;
}

static int64_t sys_socketpair(int domain, int type, int proto, int *usv) {
    if (domain != AF_UNIX) return -EAFNOSUPPORT;
    if ((type & 0xF) != SOCK_STREAM) return -EPROTONOSUPPORT;
    struct file *a, *b;
    int err = unix_socketpair(&a, &b);
    if (err) return err;
    int fds[2] = {install_flags(a, type), -1};
    if (fds[0] < 0) {
        file_put(b);
        return fds[0];
    }
    if ((fds[1] = install_flags(b, type)) < 0) {
        sys_close(fds[0]);
        return fds[1];
    }
    if (copy_to_user(usv, fds, sizeof(fds))) {
        sys_close(fds[0]);
        sys_close(fds[1]);
        return -EFAULT;
    }
    return 0;
}

static int64_t sys_bind_connect(int fd, const void *uaddr, uint64_t len, bool connect) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    const struct inet_ops *in = inet_ops_of(f);
    if (in) {
        uint32_t ip;
        uint16_t port;
        int err = sockaddr_in(uaddr, len, &ip, &port);
        if (err) return err;
        return connect ? in->connect(f, ip, port) : in->bind(f, ip, port);
    }
    char name[110];
    int err = sockaddr_name(uaddr, len, name);
    if (err) return err;
    return connect ? unix_connect(f, name) : unix_bind(f, name);
}

// The peer's address of a new TCP connection, as a sockaddr_in.
static int put_sockaddr_in(void *uaddr, uint32_t *ulen, uint32_t ip, uint16_t port) {
    if (!uaddr || !ulen) return 0;
    uint32_t len;
    if (copy_from_user(&len, ulen, 4)) return -EFAULT;
    uint8_t sa[16] = {AF_INET, 0, port >> 8, port, ip >> 24, ip >> 16, ip >> 8, ip};
    if (copy_to_user(uaddr, sa, len < 16 ? len : 16)) return -EFAULT;
    len = 16;
    return copy_to_user(ulen, &len, 4);
}

static int64_t sys_accept(int fd, void *uaddr, uint32_t *ulen, int flags) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    const struct inet_ops *in = inet_ops_of(f);
    struct file *nf;
    if (in) {
        if (!in->accept) return -EOPNOTSUPP;
        uint32_t ip;
        uint16_t port;
        int err = in->accept(f, &nf, &ip, &port);
        if (err) return err;
        int nfd = install_flags(nf, flags);
        if (nfd >= 0 && put_sockaddr_in(uaddr, ulen, ip, port)) {
            sys_close(nfd);
            return -EFAULT;
        }
        return nfd;
    }
    int err = unix_accept(f, &nf);
    return err ? err : install_flags(nf, flags);
}

// send/recv: plain read/write, optionally non-blocking for this call only.
static int64_t sock_rw(int fd, void *buf, uint64_t len, int flags, bool write) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    if (write && !buf) return -EFAULT;
    int saved = f->flags;
    if (flags & MSG_DONTWAIT) f->flags |= O_NONBLOCK;
    int64_t r = write ? sys_write(fd, buf, len) : sys_read(fd, buf, len);
    f->flags = saved;
    return r;
}

struct msghdr {
    void *name;
    uint32_t namelen, _pad;
    struct iovec *iov;
    uint64_t iovlen;
    void *control;
    uint64_t controllen;
    int flags;
};

static int64_t sys_msg(int fd, struct msghdr *umsg, int flags, bool write) {
    struct msghdr m;
    if (copy_from_user(&m, umsg, sizeof(m))) return -EFAULT;
    if (m.iovlen > 1024) return -EINVAL;
    int64_t total = 0;
    for (uint64_t i = 0; i < m.iovlen; i++) {
        struct iovec v;
        if (copy_from_user(&v, &m.iov[i], sizeof(v))) return -EFAULT;
        if (!v.len) continue;
        int64_t n = sock_rw(fd, v.base, v.len, flags, write);
        if (n < 0) return total ? total : n;
        total += n;
        if ((uint64_t)n < v.len) break;
        flags |= MSG_DONTWAIT; // don't sleep for the rest once something moved
    }
    if (!write) { // no control messages or addresses come back
        uint64_t zero = 0;
        int zf = 0;
        if (copy_to_user(&umsg->controllen, &zero, 8) || copy_to_user(&umsg->flags, &zf, 4)) return -EFAULT;
    }
    return total;
}

static int64_t sys_sockname(int fd, void *uaddr, uint32_t *ulen, bool peer) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    uint32_t len;
    if (copy_from_user(&len, ulen, 4)) return -EFAULT;
    const struct inet_ops *in = inet_ops_of(f);
    if (in) {
        uint32_t ip;
        uint16_t port;
        in->name(f, peer, &ip, &port);
        uint8_t sa[16] = {AF_INET, 0, port >> 8, port, ip >> 24, ip >> 16, ip >> 8, ip};
        if (copy_to_user(uaddr, sa, len < 16 ? len : 16)) return -EFAULT;
        len = 16;
        return copy_to_user(ulen, &len, 4);
    }
    uint16_t fam = AF_UNIX;
    if (len >= 2 && copy_to_user(uaddr, &fam, 2)) return -EFAULT;
    len = 2;
    return copy_to_user(ulen, &len, 4);
}

static int64_t sys_sendto(int fd, void *buf, uint64_t len, int flags, const void *uaddr, uint64_t alen) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    const struct inet_ops *in = inet_ops_of(f);
    if (uaddr && in && (f->vn->ops == &udp_vnode_ops || f->vn->ops == &icmp_vnode_ops)) {
        uint32_t ip, rip;
        uint16_t port, rport;
        int err = sockaddr_in(uaddr, alen, &ip, &port);
        if (err) return err;
        in->name(f, true, &rip, &rport);
        if ((rip != ip || rport != port) && (err = in->connect(f, ip, port))) return err;
    }
    return sock_rw(fd, buf, len, flags, true);
}

// recvfrom: the sender is the connected peer (sockets here talk to one peer).
static int64_t sys_recvfrom(int fd, void *buf, uint64_t len, int flags, void *uaddr, uint32_t *ulen) {
    int64_t r = sock_rw(fd, buf, len, flags, false);
    struct file *f = r >= 0 && uaddr ? get_fd(fd) : 0;
    const struct inet_ops *in = f ? inet_ops_of(f) : 0;
    if (in) {
        uint32_t ip;
        uint16_t port;
        in->name(f, true, &ip, &port);
        if (put_sockaddr_in(uaddr, ulen, ip, port)) return -EFAULT;
    }
    return r;
}

static int64_t sys_listen(int fd, int backlog) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    const struct inet_ops *in = inet_ops_of(f);
    if (in) return in->listen ? in->listen(f, backlog) : -EOPNOTSUPP;
    return unix_listen(f, backlog);
}

static int64_t sys_shutdown(int fd, int how) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    const struct inet_ops *in = inet_ops_of(f);
    return in ? in->shutdown(f, how) : unix_shutdown(f, how);
}

static int64_t sys_getsockopt(int fd, int level, int name, void *uval, uint32_t *ulen) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    const struct inet_ops *in = inet_ops_of(f);
    int v = in && level == SOL_SOCKET && name == SO_ERROR ? in->error(f) : 0; // anything else: 0
    uint32_t len = 4;
    if (copy_to_user(uval, &v, 4) || copy_to_user(ulen, &len, 4)) return -EFAULT;
    return 0;
}

// --- memory ----------------------------------------------------------------------

static int64_t sys_brk(uint64_t want) {
    struct process *p = cur();
    if (want < p->brk_start || want > p->brk_start + (1ULL << 32)) return p->brk;
    uint64_t old_end = PAGE_UP(p->brk), new_end = PAGE_UP(want);
    for (uint64_t va = old_end; va < new_end; va += PAGE_SIZE) {
        uint64_t phys = pmm_alloc();
        if (!phys || !vmm_map(p->pml4, va, phys, PTE_U | PTE_W | PTE_NX)) {
            if (phys) pmm_free(phys);
            for (uint64_t u = old_end; u < va; u += PAGE_SIZE) pmm_free(vmm_unmap(p->pml4, u));
            return p->brk;
        }
    }
    for (uint64_t va = new_end; va < old_end; va += PAGE_SIZE) {
        uint64_t phys = vmm_unmap(p->pml4, va);
        if (phys) pmm_free(phys);
    }
    p->brk = want;
    return want;
}

// Unmaps [start, end). Private pages are freed; shared ones belong to their vnode.
static void unmap_range(struct process *p, uint64_t start, uint64_t end) {
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        uint64_t fl, phys = vmm_translate(p->pml4, va, &fl);
        if (!phys) continue;
        vmm_unmap(p->pml4, va);
        if (!(fl & PTE_SHARED)) pmm_free(PAGE_DOWN(phys));
    }
}

static void forget_maps(struct process *p, uint64_t start, uint64_t end) {
    for (int i = 0; i < MAX_VMAPS; i++) {
        struct vmap *m = &p->maps[i];
        if (!m->len || m->start >= end || m->start + m->len <= start) continue;
        if (start <= m->start && end >= m->start + m->len) {
            m->len = 0;
            if (m->vn->ops->map_ref) m->vn->ops->map_ref(m->vn, -1);
        } else if (start <= m->start) { // trim the front
            m->len -= end - m->start;
            m->start = end;
        } else if (end >= m->start + m->len) { // trim the back
            m->len = start - m->start;
        } // a hole in the middle: the reference is kept until exit
    }
}

// Page table bits for PROT_* (PROT_NONE: present, so the page is kept, but
// out of the program's reach).
static uint64_t prot_pte(int prot) {
    if (!(prot & (PROT_READ | PROT_WRITE | PROT_EXEC))) return PTE_NX;
    return PTE_U | ((prot & PROT_WRITE) ? PTE_W : 0) | ((prot & PROT_EXEC) ? 0 : PTE_NX);
}

static int64_t sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, int64_t off) {
    if (!len || (off & 0xFFF) || off < 0) return -EINVAL;
    struct process *p = cur();
    len = PAGE_UP(len);
    struct file *f = 0;
    if (!(flags & MAP_ANONYMOUS)) {
        if (!(f = get_fd(fd))) return -EBADF;
        if (f->vn->type == VDIR) return -ENODEV;
    }
    uint64_t base = p->mmap_next;
    if (flags & MAP_FIXED) {
        if ((addr & 0xFFF) || addr < PAGE_SIZE || addr + len > USER_TOP || addr + len < addr) return -EINVAL;
        base = addr;
        unmap_range(p, base, base + len);
        forget_maps(p, base, base + len);
    }
    uint64_t pte = prot_pte(prot);
    bool shared = f && (flags & MAP_SHARED) && f->vn->ops->map_page;
    int slot = -1;
    if (shared) {
        for (int i = 0; i < MAX_VMAPS && slot < 0; i++)
            if (!p->maps[i].len) slot = i;
        if (slot < 0) return -ENOMEM;
    }
    int64_t err = 0;
    uint64_t va;
    for (va = base; va < base + len; va += PAGE_SIZE) {
        uint64_t phys, extra = 0;
        if (shared) {
            int64_t r = f->vn->ops->map_page(f->vn, off + (va - base), &extra);
            if (r < 0) {
                err = r;
                break;
            }
            phys = r;
            extra |= PTE_SHARED;
        } else if (!(phys = pmm_alloc())) {
            err = -ENOMEM;
            break;
        }
        if (!vmm_map(p->pml4, va, phys, pte | extra)) {
            if (!shared) pmm_free(phys);
            err = -ENOMEM;
            break;
        }
        // A private file mapping is a copy of the file's contents.
        if (f && !shared && f->vn->ops->read && (uint64_t)off + (va - base) < f->vn->size) {
            int64_t n = f->vn->ops->read(f->vn, P2V(phys), PAGE_SIZE, off + (va - base));
            if (n < 0) {
                err = n;
                va += PAGE_SIZE;
                break;
            }
        }
    }
    if (err) {
        unmap_range(p, base, va);
        return err;
    }
    if (shared) {
        p->maps[slot] = (struct vmap){base, len, f->vn};
        if (f->vn->ops->map_ref) f->vn->ops->map_ref(f->vn, 1);
    }
    if (!(flags & MAP_FIXED)) p->mmap_next = base + len + PAGE_SIZE; // leave a guard page
    return base;
}

// Changes the access to mapped pages: ld.so makes relocated data read-only,
// glibc gives thread stacks a PROT_NONE guard page, JIT compilers flip code
// between writable and executable. Pages not mapped are skipped.
static int64_t sys_mprotect(uint64_t addr, uint64_t len, int prot) {
    if ((addr & 0xFFF) || addr + len > USER_TOP || addr + len < addr) return -EINVAL;
    struct process *p = cur();
    uint64_t pte = prot_pte(prot), keep = PTE_SHARED | PTE_PWT | PTE_PCD | PTE_PAT;
    for (uint64_t va = addr; va < addr + PAGE_UP(len); va += PAGE_SIZE) {
        uint64_t fl, phys = vmm_translate(p->pml4, va, &fl);
        if (phys && !vmm_map(p->pml4, va, PAGE_DOWN(phys), pte | (fl & keep))) return -ENOMEM;
    }
    return 0;
}

static int64_t sys_munmap(uint64_t addr, uint64_t len) {
    if (addr & 0xFFF || addr + len > USER_TOP || addr + len < addr) return -EINVAL;
    struct process *p = cur();
    unmap_range(p, addr, addr + PAGE_UP(len));
    forget_maps(p, addr, addr + PAGE_UP(len));
    return 0;
}

// --- processes ----------------------------------------------------------------------

#define MAX_EXEC_ARGS 256
#define EXEC_STRINGS (64 * 1024)

// Copies a user argv/envp array into kernel memory (vector + string pool).
static int copy_strv(char *const *uv, char **kv, char *pool, uint64_t *pool_used) {
    int n = 0;
    if (!uv) {
        kv[0] = 0;
        return 0;
    }
    for (;; n++) {
        if (n >= MAX_EXEC_ARGS) return -E2BIG;
        char *s;
        if (copy_from_user(&s, &uv[n], sizeof(s))) return -EFAULT;
        if (!s) break;
        int err = copy_str_from_user(pool + *pool_used, s, EXEC_STRINGS - *pool_used);
        if (err) return err == -ENAMETOOLONG ? -E2BIG : err;
        kv[n] = pool + *pool_used;
        *pool_used += strlen(kv[n]) + 1;
    }
    kv[n] = 0;
    return 0;
}

static int64_t sys_execve(struct int_frame *f, const char *upath, char *const *uargv, char *const *uenvp) {
    GET_PATH(path, upath);
    follow_proc_link(path);
    char **argv = kmalloc(sizeof(char *) * (MAX_EXEC_ARGS + 1) * 2);
    char *pool = kmalloc(EXEC_STRINGS);
    int err = -ENOMEM;
    if (argv && pool) {
        uint64_t used = 0;
        err = copy_strv(uargv, argv, pool, &used);
        if (!err) err = copy_strv(uenvp, argv + MAX_EXEC_ARGS + 1, pool, &used);
        if (!err) err = proc_execve(f, path, argv, argv + MAX_EXEC_ARGS + 1);
    }
    kfree(argv);
    kfree(pool);
    return err; // on success the frame now points at the new program
}

static int64_t sys_wait4(int pid, int *ustatus, int options) {
    if (ustatus && !user_range_ok(ustatus, sizeof(int), true)) return -EFAULT;
    int status = 0;
    int ret = proc_wait(pid, &status, options);
    if (ret > 0 && ustatus) *ustatus = status;
    return ret;
}

// nanosleep and clock_nanosleep; on EINTR *urem gets the time left.
static int64_t sys_clock_nanosleep(int clk, int flags, const int64_t *ureq, int64_t *urem) {
    int64_t ts[2];
    if (copy_from_user(ts, ureq, sizeof(ts))) return -EFAULT;
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000) return -EINVAL;
    uint64_t hz = timer_hz(), now = timer_ticks();
    uint64_t ticks = ts[0] * hz + (ts[1] * hz + 999999999) / 1000000000;
    if (flags & 1) { // TIMER_ABSTIME
        uint64_t at = clk == CLOCK_REALTIME ? ticks - time_now() * hz + now - now % hz : ticks;
        if ((int64_t)at <= (int64_t)now) return 0;
        ticks = at - now;
    }
    uint64_t until = now + (ticks ? ticks : 1);
    if (!thread_sleep_ticks(until - now)) return 0;
    if (urem && !(flags & 1)) {
        uint64_t left = timer_ticks() < until ? until - timer_ticks() : 0;
        int64_t rem[2] = {(int64_t)(left / hz), (int64_t)((left % hz) * (1000000000 / hz))};
        if (copy_to_user(urem, rem, sizeof(rem))) return -EFAULT;
    }
    return -EINTR;
}

static int64_t sys_clock_gettime(int clk, int64_t *uts) {
    uint64_t t = timer_ticks(), hz = timer_hz();
    int64_t ts[2] = {(int64_t)(t / hz), (int64_t)((t % hz) * (1000000000 / hz))};
    if (clk == CLOCK_REALTIME) ts[0] = time_now();
    return copy_to_user(uts, ts, sizeof(ts));
}

static int64_t sys_uname(void *ubuf) {
#if defined(__aarch64__)
    char u[6][65] = {"exs", "", "0.3.0", "#1", "aarch64", "(none)"};
#else
    char u[6][65] = {"exs", "", "0.3.0", "#1", "x86_64", "(none)"};
#endif
    memcpy(u[1], hostname, sizeof(hostname));
    return copy_to_user(ubuf, u, sizeof(u));
}

static int64_t sys_sethostname(const char *uname, int64_t len) {
    char name[HOSTNAME_MAX + 1];
    if (len < 0 || len > HOSTNAME_MAX) return -EINVAL;
    if (copy_from_user(name, uname, len)) return -EFAULT;
    name[len] = 0;
    memcpy(hostname, name, len + 1);
    return 0;
}

struct linux_sysinfo {
    int64_t uptime;
    uint64_t loads[3];
    uint64_t totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    uint16_t procs, _pad;
    uint64_t totalhigh, freehigh;
    uint32_t mem_unit;
    char _f[4];
};

static int64_t sys_sysinfo(void *ubuf) {
    struct linux_sysinfo si = {0};
    si.uptime = timer_ticks() / timer_hz();
    si.totalram = pmm_total_pages() * PAGE_SIZE;
    si.freeram = pmm_free_pages() * PAGE_SIZE;
    si.mem_unit = 1;
    return copy_to_user(ubuf, &si, sizeof(si));
}

// exs_proclist(buf, max): fills {pid, ppid, state, name[32]} records.
struct exs_procinfo {
    int32_t pid, ppid, state, _pad;
    char name[32];
    uint64_t cpu_ticks; // timer ticks (100 Hz) spent running
    uint64_t mem_kib;   // private memory
};

// exs_cpustat(&idle, &total): timer ticks idle and since boot.
static int64_t sys_cpustat(uint64_t *idle, uint64_t *total) {
    uint64_t v[2] = {sched_idle_ticks(), timer_ticks()};
    if (copy_to_user(idle, &v[0], 8) < 0 || copy_to_user(total, &v[1], 8) < 0) return -EFAULT;
    return 0;
}

// --- threads ---------------------------------------------------------------------------

static int64_t sys_clone(struct int_frame *f, uint64_t flags, uint64_t sp, int *ptid, int *ctid, uint64_t tls) {
    if ((flags & (CLONE_VM | CLONE_THREAD)) == (CLONE_VM | CLONE_THREAD))
        return proc_clone_thread(f, flags, sp, ptid, ctid, tls);
    if (flags & CLONE_VM && !(flags & CLONE_VFORK)) return -EINVAL; // shared memory without being a thread
    if (sp) return -EINVAL;
    return proc_fork(f); // fork and vfork (which just copies, like fork)
}

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10

static int64_t sys_futex(uint32_t *uaddr, int op, uint32_t val, const int64_t *uts) {
    int cmd = op & 0x7F; // without FUTEX_PRIVATE_FLAG and FUTEX_CLOCK_REALTIME
    if (cmd == FUTEX_WAKE || cmd == FUTEX_WAKE_BITSET) return futex_wake(cur(), (uint64_t)uaddr, (int)val);
    if (cmd != FUTEX_WAIT && cmd != FUTEX_WAIT_BITSET) return -ENOSYS;
    uint64_t deadline = UINT64_MAX;
    if (uts) {
        int64_t ts[2];
        if (copy_from_user(ts, uts, sizeof(ts))) return -EFAULT;
        uint64_t hz = timer_hz(), now = timer_ticks();
        uint64_t ticks = ts[0] * hz + (ts[1] * hz + 999999999) / 1000000000;
        if (cmd == FUTEX_WAIT_BITSET) { // an absolute time on the monotonic (or real-time) clock
            if (op & 256) ticks -= time_now() * hz - (now - now % hz); // CLOCK_REALTIME: shift to ticks
            deadline = ticks;
        } else {
            deadline = now + ticks;
        }
        if (deadline <= now) deadline = now + 1;
    }
    return futex_wait(cur(), uaddr, val, deadline);
}

static uint64_t rng_state;
static int64_t sys_getrandom(uint8_t *ubuf, uint64_t len) {
    if (!rng_state) {
        rng_state = cpu_cycles() ^ 0x9E3779B97F4A7C15ULL ^ (uint64_t)time_now() << 20;
    }
    uint8_t chunk[64];
    uint64_t done = 0;
    while (done < len) {
        int n = len - done < sizeof(chunk) ? (int)(len - done) : (int)sizeof(chunk);
        for (int i = 0; i < n; i++) { // xorshift64*, stirred with the CPU's cycle counter
            rng_state ^= rng_state >> 12;
            rng_state ^= rng_state << 25;
            rng_state ^= rng_state >> 27;
            rng_state += (uint32_t)cpu_cycles();
            chunk[i] = (uint8_t)((rng_state * 0x2545F4914F6CDD1DULL) >> 56);
        }
        if (copy_to_user(ubuf + done, chunk, n)) return -EFAULT;
        done += n;
    }
    return (int64_t)len;
}

static int64_t sys_proclist(struct exs_procinfo *ubuf, int max) {
    if (max < 0 || !user_range_ok(ubuf, (uint64_t)max * sizeof(*ubuf), true)) return -EFAULT;
    int n = 0;
    for (int pid = 1; pid < 32768 && n < max; pid++) {
        struct process *p = proc_find(pid);
        if (!p) continue;
        struct exs_procinfo pi = {p->pid, p->parent ? p->parent->pid : 0, p->state, 0, {0}, p->cpu_ticks, 0};
        memcpy(pi.name, p->name, sizeof(pi.name));
        if (p->state == P_ALIVE) pi.mem_kib = vmm_user_pages(p->pml4) * 4;
        ubuf[n++] = pi;
    }
    return n;
}

#if defined(__aarch64__)
// ARM programs set their TLS pointer (TPIDR_EL0) themselves.
static int64_t sys_arch_prctl(int code, uint64_t addr) { return -EINVAL; }
#else
static int64_t sys_arch_prctl(int code, uint64_t addr) {
    if (code == ARCH_SET_FS) {
        if (addr >= USER_TOP) return -EPERM;
        thread_current()->fs_base = addr;
        wrmsr(MSR_FS_BASE, addr);
        return 0;
    }
    if (code == ARCH_GET_FS) return copy_to_user((void *)addr, &thread_current()->fs_base, 8);
    // GS: we are in the kernel, so the user's value is the one swapgs put aside
    if (code == ARCH_SET_GS) {
        if (addr >= USER_TOP) return -EPERM;
        thread_current()->gs_base = addr;
        wrmsr(MSR_KERNEL_GS_BASE, addr);
        return 0;
    }
    if (code == ARCH_GET_GS) return copy_to_user((void *)addr, &thread_current()->gs_base, 8);
    return -EINVAL;
}
#endif

// --- process groups, limits and accounting -----------------------------------------

static int64_t sys_setpgid(int pid, int pgid) {
    struct process *self = cur(), *p = pid ? proc_find(pid) : self;
    if (!p || p->state != P_ALIVE || (p != self && p->parent != self)) return -ESRCH;
    if (pgid < 0) return -EINVAL;
    if (p->pid == p->sid) return -EPERM; // a session leader stays in its group
    p->pgid = pgid ? pgid : p->pid;
    return 0;
}

static int64_t sys_getpgid(int pid, bool sid) {
    struct process *p = pid ? proc_find(pid) : cur();
    if (!p) return -ESRCH;
    return sid ? p->sid : p->pgid;
}

static int64_t sys_setsid(void) {
    struct process *p = cur();
    if (p->pgid == p->pid) return -EPERM; // a group leader can't start a session
    p->sid = p->pgid = p->pid;
    return p->sid;
}

#define RLIMIT_STACK 3
#define RLIMIT_NOFILE 7
#define RLIM_INFINITY (~0ULL)

static int64_t sys_prlimit(int pid, int res, const uint64_t *unew, uint64_t *uold) {
    if (pid && pid != cur()->pid) return -ESRCH;
    if (res < 0 || res >= 16) return -EINVAL;
    uint64_t lim[2] = {RLIM_INFINITY, RLIM_INFINITY};
    if (res == RLIMIT_NOFILE) lim[0] = lim[1] = MAX_FDS;
    if (res == RLIMIT_STACK) lim[0] = 8 << 20; // what Linux gives by default
    if (uold && copy_to_user(uold, lim, sizeof(lim))) return -EFAULT;
    (void)unew; // limits can't be changed; accepted and ignored
    return 0;
}

// struct rusage: user and system time as timevals, then 14 counters.
static int64_t sys_getrusage(int who, int64_t *uru) {
    int64_t ru[18] = {0};
    uint64_t t = cur()->cpu_ticks, hz = timer_hz();
    if (who == 0 || who == 1) { // RUSAGE_SELF, RUSAGE_THREAD
        ru[0] = t / hz;
        ru[1] = (t % hz) * (1000000 / hz);
    }
    return copy_to_user(uru, ru, sizeof(ru)) ? -EFAULT : 0;
}

// times(): clock ticks at 100 Hz, Linux's USER_HZ, which is also exs's timer rate.
static int64_t sys_times(int64_t *utms) {
    uint64_t hz = timer_hz(), scale = 100;
    int64_t tms[4] = {(int64_t)(cur()->cpu_ticks * scale / hz), 0, 0, 0};
    if (utms && copy_to_user(utms, tms, sizeof(tms))) return -EFAULT;
    return timer_ticks() * scale / hz;
}

// struct statfs: what df and friends need. Sizes are not tracked per
// filesystem yet, so only the type and block size are real.
static int64_t fill_statfs(struct vnode *vn, void *ubuf) {
    int64_t st[15] = {0};
    st[0] = 0x858458f6; // RAMFS_MAGIC; every filesystem says this for now
    st[1] = 4096;       // f_bsize
    st[8] = NAME_MAX;   // f_namelen
    st[9] = 4096;       // f_frsize
    (void)vn;
    return copy_to_user(ubuf, st, sizeof(st)) ? -EFAULT : 0;
}

static int64_t sys_statfs(const char *upath, void *ubuf) {
    GET_PATH(path, upath);
    struct vnode *vn;
    int err = vfs_lookup(path, cur()->cwd, &vn);
    return err ? err : fill_statfs(vn, ubuf);
}

static int64_t put_ids(uint32_t *a, uint32_t *b, uint32_t *c) {
    uint32_t zero = 0; // root, until there are users
    if ((a && copy_to_user(a, &zero, 4)) || (b && copy_to_user(b, &zero, 4)) || (c && copy_to_user(c, &zero, 4)))
        return -EFAULT;
    return 0;
}

// reboot(2), with Linux's magic numbers and commands. Ctrl+Alt+Del on/off is
// accepted and changes nothing (exs never reboots on it).
#define REBOOT_MAGIC1 0xfee1deadu
#define REBOOT_CMD_RESTART 0x01234567u
#define REBOOT_CMD_HALT 0xCDEF0123u
#define REBOOT_CMD_POWER_OFF 0x4321FEDCu
#define REBOOT_CMD_CAD_ON 0x89ABCDEFu
#define REBOOT_CMD_CAD_OFF 0x00000000u

static int64_t sys_reboot(uint64_t magic1, uint64_t magic2, uint64_t cmd) {
    uint32_t m2 = magic2;
    if ((uint32_t)magic1 != REBOOT_MAGIC1 || (m2 != 672274793 && m2 != 85072278 && m2 != 369367448 && m2 != 537993216))
        return -EINVAL;
    switch ((uint32_t)cmd) {
    case REBOOT_CMD_CAD_ON:
    case REBOOT_CMD_CAD_OFF: return 0;
    case REBOOT_CMD_RESTART: power_do(POWER_REBOOT);
    case REBOOT_CMD_HALT: power_do(POWER_HALT);
    case REBOOT_CMD_POWER_OFF: power_do(POWER_OFF);
    }
    return -EINVAL;
}

void syscall_dispatch(struct int_frame *f) {
    uint64_t a = FRAME_ARG(f, 0), b = FRAME_ARG(f, 1), c = FRAME_ARG(f, 2), d = FRAME_ARG(f, 3),
             e = FRAME_ARG(f, 4), g = FRAME_ARG(f, 5);
    int64_t r;
    const uint64_t num = FRAME_SYSNR(f);
    int64_t nr = num; // for restarting after a signal handler; -1: not a call to restart
    if (cur()->trace && (num == SYS_execve || num == SYS_exit || num == SYS_exit_group))
        kprintf("[%d] %lu(%lx, %lx, %lx, %lx)\n", thread_current()->tid, num, a, b, c, d);
    switch (num) {
    case SYS_read: r = sys_read(a, (void *)b, c); break;
    case SYS_write: r = sys_write(a, (const void *)b, c); break;
    case SYS_open: r = sys_openat(AT_FDCWD, (const char *)a, b); break;
    case SYS_openat: r = sys_openat(a, (const char *)b, c); break;
    case SYS_pread64: r = sys_pread(a, (void *)b, c, d, false); break;
    case SYS_pwrite64: r = sys_pread(a, (void *)b, c, d, true); break;
    case SYS_close: r = sys_close(a); break;
    case SYS_poll: r = do_poll((struct pollfd *)a, b, deadline_ms((int)c)); break;
    case SYS_ppoll: r = sys_ppoll((struct pollfd *)a, b, (const int64_t *)c); break;
    case SYS_select: r = sys_select(a, (uint64_t *)b, (uint64_t *)c, (uint64_t *)d, (const int64_t *)e, false); break;
    case SYS_pselect6: r = sys_select(a, (uint64_t *)b, (uint64_t *)c, (uint64_t *)d, (const int64_t *)e, true); break;
    case SYS_socket: r = sys_socket(a, b, c); break;
    case SYS_socketpair: r = sys_socketpair(a, b, c, (int *)d); break;
    case SYS_bind: r = sys_bind_connect(a, (const void *)b, c, false); break;
    case SYS_connect: r = sys_bind_connect(a, (const void *)b, c, true); break;
    case SYS_listen: r = sys_listen(a, b); break;
    case SYS_accept: r = sys_accept(a, (void *)b, (uint32_t *)c, 0); break;
    case SYS_accept4: r = sys_accept(a, (void *)b, (uint32_t *)c, d); break;
    case SYS_sendto: r = sys_sendto(a, (void *)b, c, d, (const void *)e, g); break;
    case SYS_recvfrom: r = sys_recvfrom(a, (void *)b, c, d, (void *)e, (uint32_t *)g); break;
    case SYS_sendmsg: r = sys_msg(a, (struct msghdr *)b, c, true); break;
    case SYS_recvmsg: r = sys_msg(a, (struct msghdr *)b, c, false); break;
    case SYS_shutdown: r = sys_shutdown(a, b); break;
    case SYS_getsockname: r = sys_sockname(a, (void *)b, (uint32_t *)c, false); break;
    case SYS_getpeername: r = sys_sockname(a, (void *)b, (uint32_t *)c, true); break;
    case SYS_setsockopt: r = get_fd(a) ? 0 : -EBADF; break;
    case SYS_getsockopt: r = sys_getsockopt(a, b, c, (void *)d, (uint32_t *)e); break;
    case SYS_stat: r = sys_fstatat(AT_FDCWD, (const char *)a, (void *)b, 0); break;
    case SYS_lstat: r = sys_fstatat(AT_FDCWD, (const char *)a, (void *)b, 0x100); break;
    case SYS_newfstatat: r = sys_fstatat(a, (const char *)b, (void *)c, d); break;
    case SYS_statfs: r = sys_statfs((const char *)a, (void *)b); break;
    case SYS_fstatfs: r = get_fd(a) ? fill_statfs(get_fd(a)->vn, (void *)b) : -EBADF; break;
    case SYS_fstat: r = sys_fstat(a, (void *)b); break;
    case SYS_lseek: r = sys_lseek(a, b, c); break;
    case SYS_mmap:
        kmutex_lock(&cur()->mm_lock);
        r = sys_mmap(a, b, c, d, e, g);
        kmutex_unlock(&cur()->mm_lock);
        break;
    case SYS_mprotect: r = sys_mprotect(a, b, c); break;
    case 188 ... 199: r = -EOPNOTSUPP; break; // the *xattr calls: no extended attributes (as on FAT)
    case SYS_munmap:
        kmutex_lock(&cur()->mm_lock);
        r = sys_munmap(a, b);
        kmutex_unlock(&cur()->mm_lock);
        break;
    case SYS_brk:
        kmutex_lock(&cur()->mm_lock);
        r = sys_brk(a);
        kmutex_unlock(&cur()->mm_lock);
        break;
    case SYS_rt_sigaction: r = sys_rt_sigaction(a, (const void *)b, (void *)c, d); break;
    case SYS_rt_sigprocmask: r = sys_rt_sigprocmask(a, (const uint64_t *)b, (uint64_t *)c, d); break;
    case SYS_rt_sigreturn:
        r = sys_rt_sigreturn(f);
        nr = -1; // what returns now is the interrupted code, not a system call
        break;
    case SYS_rt_sigsuspend: r = sys_rt_sigsuspend((const uint64_t *)a, b); break;
    case SYS_rt_sigpending: r = sys_rt_sigpending((uint64_t *)a, b); break;
    case SYS_rt_sigtimedwait: r = sys_rt_sigtimedwait((const uint64_t *)a, (void *)b, (const int64_t *)c, d); break;
    case SYS_sigaltstack: r = sys_sigaltstack((const void *)a, (void *)b); break;
    case SYS_pause: r = sys_pause(); break;
    case SYS_alarm: r = sys_alarm(a); break;
    case SYS_getitimer: r = sys_getitimer(a, (int64_t *)b); break;
    case SYS_setitimer: r = sys_setitimer(a, (const int64_t *)b, (int64_t *)c); break;
    case SYS_ioctl: r = sys_ioctl(a, b, c); break;
    case SYS_readv: r = sys_rwv(a, (const struct iovec *)b, c, false); break;
    case SYS_writev: r = sys_rwv(a, (const struct iovec *)b, c, true); break;
    case SYS_access: r = sys_faccessat(AT_FDCWD, (const char *)a); break;
    case SYS_faccessat:
    case SYS_faccessat2: r = sys_faccessat(a, (const char *)b); break;
    case SYS_sched_yield: schedule(); r = 0; break;
    case SYS_dup: r = sys_dup(a); break;
    case SYS_dup2: r = sys_dup2(a, b); break;
    case SYS_dup3: r = sys_dup3(a, b, c); break;
    case SYS_nanosleep: r = sys_clock_nanosleep(CLOCK_REALTIME, 0, (const int64_t *)a, (int64_t *)b); break;
    case SYS_clock_nanosleep: r = sys_clock_nanosleep(a, b, (const int64_t *)c, (int64_t *)d); break;
    case SYS_getpid: r = cur()->pid; break;
    case SYS_gettid: r = thread_current()->tid; break;
    case SYS_getppid: r = cur()->parent ? cur()->parent->pid : 0; break;
    case SYS_getuid:
    case SYS_getgid:
    case SYS_geteuid:
    case SYS_getegid: r = 0; break; // everyone is root until there are users
    case SYS_getresuid:
    case SYS_getresgid: r = put_ids((uint32_t *)a, (uint32_t *)b, (uint32_t *)c); break;
    case SYS_setuid:
    case SYS_setgid:
    case SYS_setfsuid:
    case SYS_setfsgid: r = (uint32_t)a == 0 ? 0 : -EPERM; break;
    case SYS_setreuid:
    case SYS_setregid: r = ((uint32_t)a == 0 || (int)a == -1) && ((uint32_t)b == 0 || (int)b == -1) ? 0 : -EPERM; break;
    case SYS_setresuid:
    case SYS_setresgid:
        r = ((uint32_t)a == 0 || (int)a == -1) && ((uint32_t)b == 0 || (int)b == -1) && ((uint32_t)c == 0 || (int)c == -1) ? 0 : -EPERM;
        break;
    case SYS_getgroups: r = 0; break; // no supplementary groups
    case SYS_setgroups: r = 0; break;
    case SYS_setpgid: r = sys_setpgid(a, b); break;
    case SYS_getpgid: r = sys_getpgid(a, false); break;
    case SYS_getpgrp: r = cur()->pgid; break;
    case SYS_getsid: r = sys_getpgid(a, true); break;
    case SYS_setsid: r = sys_setsid(); break;
    case SYS_getrlimit: r = sys_prlimit(0, a, 0, (uint64_t *)b); break;
    case SYS_setrlimit: r = 0; break;
    case SYS_prlimit64: r = sys_prlimit(a, b, (const uint64_t *)c, (uint64_t *)d); break;
    case SYS_getrusage: r = sys_getrusage(a, (int64_t *)b); break;
    case SYS_times: r = sys_times((int64_t *)a); break;
    case SYS_getpriority: r = 20; break; // nice 0 (the system call returns 20 - nice)
    case SYS_setpriority: r = 0; break;
    case SYS_getcpu: r = put_ids((uint32_t *)a, (uint32_t *)b, 0); break;
    case SYS_time: {
        int64_t t = time_now();
        r = a && copy_to_user((void *)a, &t, 8) ? -EFAULT : t;
        break;
    }
    case SYS_clock_getres: {
        int64_t res[2] = {0, 1000000000 / (int64_t)timer_hz()};
        r = b && copy_to_user((void *)b, res, sizeof(res)) ? -EFAULT : 0;
        break;
    }
    case SYS_fork:
    case SYS_vfork: r = proc_fork(f); break;
    case SYS_execve: r = sys_execve(f, (const char *)a, (char *const *)b, (char *const *)c); break;
    case SYS_exit: proc_thread_exit((a & 0xFF) << 8);
    case SYS_exit_group: proc_exit((a & 0xFF) << 8);
    case SYS_clone: r = sys_clone(f, a, b, (int *)c, (int *)d, e); break;
    case SYS_futex: r = sys_futex((uint32_t *)a, b, c, (const int64_t *)d); break;
    case SYS_set_robust_list: r = 0; break; // robust mutexes are not supported
    case SYS_madvise: r = 0; break;
    case SYS_prctl:
        if (a == 15) { // PR_SET_NAME
            char name[16] = {0};
            r = copy_from_user(name, (const void *)b, 15) ? -EFAULT : 0;
            if (!r) snprintf(thread_current()->name, sizeof(thread_current()->name), "%s", name);
        } else {
            r = -EINVAL;
        }
        break;
    case SYS_sched_getaffinity: { // one CPU
        uint8_t mask[8] = {1};
        r = b < 8 ? -EINVAL : copy_to_user((void *)c, mask, 8) ? -EFAULT : 8;
        break;
    }
    case SYS_tkill: r = sys_tgkill(0, a, b); break;
    case SYS_tgkill: r = sys_tgkill(a, b, c); break;
    case SYS_getrandom: r = sys_getrandom((uint8_t *)a, b); break;
    case SYS_wait4: r = sys_wait4(a, (int *)b, c); break;
    case SYS_uname: r = sys_uname((void *)a); break;
    case SYS_sethostname: r = sys_sethostname((const char *)a, (int64_t)b); break;
    case SYS_fcntl: r = sys_fcntl(a, b, c); break;
    case SYS_pipe: r = sys_pipe((int *)a, 0); break;
    case SYS_pipe2: r = sys_pipe((int *)a, b); break;
    case SYS_rename: r = sys_renameat(AT_FDCWD, (const char *)a, AT_FDCWD, (const char *)b, 0); break;
    case SYS_renameat: r = sys_renameat(a, (const char *)b, c, (const char *)d, 0); break;
    case SYS_renameat2: r = sys_renameat(a, (const char *)b, c, (const char *)d, e); break;
    case SYS_truncate: r = sys_truncate((const char *)a, b); break;
    case SYS_ftruncate: r = sys_ftruncate(a, b); break;
    case SYS_fsync:
    case SYS_fdatasync:
    case SYS_flock: r = get_fd(a) ? 0 : -EBADF; break; // nothing locks
    // The block cache writes through, so sync only has the disks write out their own caches.
    case SYS_syncfs: r = get_fd(a) ? block_sync_all() : -EBADF; break;
    case SYS_sync: block_sync_all(); r = 0; break;
    case SYS_reboot: r = sys_reboot(a, b, c); break;
    case SYS_chmod: r = sys_fchmodat(AT_FDCWD, (const char *)a, b); break;
    case SYS_fchmodat: r = sys_fchmodat(a, (const char *)b, c); break;
    case SYS_chown:
    case SYS_lchown:
    case SYS_fchownat: r = 0; break; // no owners to change yet
    case SYS_fchown: r = get_fd(a) ? 0 : -EBADF; break;
    case SYS_utimensat: r = sys_utimensat(a, (const char *)b, (const int64_t *)c, d); break;
    case SYS_fchmod: {
        struct file *file = get_fd(a);
        if (!file) r = -EBADF;
        else if (file->vn->protected) r = -EPERM; // like chmod: the built-in apps keep their permissions
        else file->vn->mode = b & 07777, r = 0;
        break;
    }
    case SYS_umask: r = 022; break;
    case SYS_symlink: r = sys_symlinkat((const char *)a, AT_FDCWD, (const char *)b); break;
    case SYS_symlinkat: r = sys_symlinkat((const char *)a, b, (const char *)c); break;
    case SYS_readlink: r = sys_readlinkat(AT_FDCWD, (const char *)a, (char *)b, c); break;
    case SYS_readlinkat: r = sys_readlinkat(a, (const char *)b, (char *)c, d); break;
    case SYS_kill: r = sys_kill(a, b); break;
    case SYS_getcwd: r = sys_getcwd((char *)a, b); break;
    case SYS_chdir: r = sys_chdir((const char *)a); break;
    case SYS_fchdir: r = sys_fchdir(a); break;
    case SYS_mkdir: r = sys_mkdirat(AT_FDCWD, (const char *)a); break;
    case SYS_mkdirat: r = sys_mkdirat(a, (const char *)b); break;
    case SYS_rmdir: r = sys_unlinkat(AT_FDCWD, (const char *)a, true); break;
    case SYS_unlink: r = sys_unlinkat(AT_FDCWD, (const char *)a, false); break;
    case SYS_unlinkat: r = sys_unlinkat(a, (const char *)b, c & AT_REMOVEDIR); break;
    case SYS_gettimeofday: {
        uint64_t t = timer_ticks(), hz = timer_hz();
        int64_t tv[2] = {(int64_t)time_now(), (int64_t)((t % hz) * (1000000 / hz))};
        r = a ? copy_to_user((void *)a, tv, sizeof(tv)) : 0;
        break;
    }
    case SYS_sysinfo: r = sys_sysinfo((void *)a); break;
    case SYS_arch_prctl: r = sys_arch_prctl(a, b); break;
    case SYS_getdents64: r = sys_getdents64(a, (uint8_t *)b, c); break;
    case SYS_set_tid_address:
        thread_current()->clear_tid = a;
        r = thread_current()->tid;
        break;
    case SYS_clock_gettime: r = sys_clock_gettime(a, (int64_t *)b); break;
    case SYS_exs_proclist: r = sys_proclist((struct exs_procinfo *)a, b); break;
    case SYS_exs_cpustat: r = sys_cpustat((uint64_t *)a, (uint64_t *)b); break;
    case SYS_exs_trace: cur()->trace = a != 0; r = 0; break;
    default: r = -ENOSYS;
    }
    if (cur()->trace && (num != SYS_execve || r < 0))
        kprintf("[%d] %lu(%lx, %lx, %lx, %lx) = %ld\n", thread_current()->tid, num, a, b, c, d, r);
    FRAME_RET(f) = r; // after a successful execve this is the new program's first register value (0)
    proc_check_killed();
    signal_deliver(f, nr);
}
