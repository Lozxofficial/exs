// System calls. Numbers, arguments and errors follow Linux x86_64, so a
// standard libc (musl) can be ported in step 3 and later Kotlin/Native on top.
// Arguments arrive in rdi, rsi, rdx, r10, r8, r9; the result goes back in rax.
#include "proc/sched.h"
#include "arch/cpu.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/uaccess.h"
#include "mm/mm.h"
#include "net/net.h"
#include "net/netconf.h"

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

#define AT_FDCWD -100
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define PROT_WRITE 0x2
#define PROT_EXEC 0x4

#define S_IFCHR 0020000
#define S_IFBLK 0060000
#define S_IFDIR 0040000
#define S_IFREG 0100000
#define S_IFIFO 0010000
#define S_IFSOCK 0140000
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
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
            irq_restore(fl);
            return i;
        }
    irq_restore(fl);
    return -EMFILE;
}

int fd_install(struct file *f) { return alloc_fd(f, 0); }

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

static int64_t sys_open(const char *upath, int flags) {
    GET_PATH(path, upath);
    struct file *f;
    int err = vfs_open(path, flags, cur()->cwd, &f);
    if (err) return err;
    int fd = alloc_fd(f, 0);
    if (fd < 0) file_put(f);
    return fd;
}

static int64_t sys_close(int fd) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    cur()->fds[fd] = 0;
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
                                             : S_IFREG);
    st.size = vn->type == VREG || vn->type == VBLK ? vn->size : 0;
    st.blksize = 4096;
    st.blocks = (st.size + 511) / 512;
    st.atime = st.mtime = st.ctime = vn->mtime;
    return copy_to_user(ubuf, &st, sizeof(st));
}

static int64_t sys_stat(const char *upath, void *ubuf) {
    GET_PATH(path, upath);
    struct vnode *vn;
    int err = vfs_lookup(path, cur()->cwd, &vn);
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
    return newfd;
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
        d->type = vn->type == VDIR ? 4 : vn->type == VCHR ? 2 : vn->type == VBLK ? 6 : vn->type == VSOCK ? 12 : 8; // DT_*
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

static int64_t sys_mkdir(const char *upath) {
    GET_PATH(path, upath);
    return vfs_mkdir(path, cur()->cwd);
}

// unlink removes files, rmdir directories; the filesystems do either.
static int64_t sys_unlink(const char *upath, bool dir) {
    GET_PATH(path, upath);
    struct vnode *vn;
    int err = vfs_lookup(path, cur()->cwd, &vn);
    if (err) return err;
    if (dir && vn->type != VDIR) return -ENOTDIR;
    if (!dir && vn->type == VDIR) return -EISDIR;
    return vfs_unlink(path, cur()->cwd);
}

static int64_t sys_rename(const char *ufrom, const char *uto) {
    GET_PATH(from, ufrom);
    GET_PATH(to, uto);
    return vfs_rename(from, to, cur()->cwd);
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

static int64_t sys_chmod(const char *upath, uint32_t mode) {
    GET_PATH(path, upath);
    struct vnode *vn;
    int err = vfs_lookup(path, cur()->cwd, &vn);
    if (err) return err;
    if (vn->protected) return -EPERM;
    vn->mode = mode & 07777; // kept in memory only; FAT has no permission bits
    return 0;
}

static int64_t sys_fcntl(int fd, int cmd, uint64_t arg) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    switch (cmd) {
    case F_GETFD:
    case F_SETFD: return 0; // close-on-exec is not tracked yet
    case F_GETFL: return f->flags;
    case F_SETFL: f->flags = (f->flags & ~(O_APPEND | O_NONBLOCK)) | (arg & (O_APPEND | O_NONBLOCK)); return 0;
    case 0: { // F_DUPFD
        int nfd = alloc_fd(f, arg);
        if (nfd >= 0) file_get(f);
        return nfd;
    }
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
        wait_any(deadline);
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
        wait_any(deadline);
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

static int install_flags(struct file *f, int flags) {
    if (flags & SOCK_NONBLOCK) f->flags |= O_NONBLOCK;
    int fd = alloc_fd(f, 0);
    if (fd < 0) file_put(f);
    return fd;
}

static int64_t sys_socket(int domain, int type, int proto) {
    struct file *f;
    int err;
    if (domain == AF_INET && (type & 0xF) == SOCK_STREAM) err = tcp_socket(&f);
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

static int64_t sys_accept(int fd, int flags) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    if (inet_ops_of(f)) return -EOPNOTSUPP;
    struct file *nf;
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
    if (uaddr && in && f->vn->ops == &udp_vnode_ops) {
        uint32_t ip, rip;
        uint16_t port, rport;
        int err = sockaddr_in(uaddr, alen, &ip, &port);
        if (err) return err;
        in->name(f, true, &rip, &rport);
        if ((rip != ip || rport != port) && (err = in->connect(f, ip, port))) return err;
    }
    return sock_rw(fd, buf, len, flags, true);
}

static int64_t sys_listen(int fd, int backlog) {
    struct file *f = get_fd(fd);
    if (!f) return -EBADF;
    if (f->vn->type != VSOCK) return -ENOTSOCK;
    if (inet_ops_of(f)) return -EOPNOTSUPP; // TCP listening sockets come later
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
    uint64_t pte = PTE_U | ((prot & PROT_WRITE) ? PTE_W : 0) | ((prot & PROT_EXEC) ? 0 : PTE_NX);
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

static int64_t sys_nanosleep(const int64_t *ureq) {
    int64_t ts[2];
    if (copy_from_user(ts, ureq, sizeof(ts))) return -EFAULT;
    uint64_t hz = timer_hz();
    uint64_t ticks = ts[0] * hz + (ts[1] * hz + 999999999) / 1000000000;
    thread_sleep_ticks(ticks ? ticks : 1);
    return 0;
}

static int64_t sys_clock_gettime(int clk, int64_t *uts) {
    uint64_t t = timer_ticks(), hz = timer_hz();
    int64_t ts[2] = {(int64_t)(t / hz), (int64_t)((t % hz) * (1000000000 / hz))};
    if (clk == CLOCK_REALTIME) ts[0] = time_now();
    return copy_to_user(uts, ts, sizeof(ts));
}

static int64_t sys_uname(void *ubuf) {
    char u[6][65] = {"exs", "", "0.3.0", "#1", "x86_64", "(none)"};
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

// No signal handlers yet: termination signals end the process, the rest
// (SIGCHLD, SIGWINCH, SIGCONT...) are ignored.
static int64_t sys_kill_other(int pid, int sig) {
    struct process *p = proc_find(pid);
    if (!p || p->state != P_ALIVE) return -ESRCH;
    if (sig < 0 || sig > 64) return -EINVAL;
    if (pid == 1) return -EPERM;
    bool fatal = sig == 1 || sig == 2 || sig == 3 || sig == 6 || sig == 9 || sig == 13 || sig == 14 || sig == 15;
    if (!fatal) return 0;
    if (!p->killed) p->killed = sig;
    proc_interrupt(p);
    return 0;
}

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
        uint32_t lo, hi;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        rng_state = ((uint64_t)hi << 32 | lo) ^ 0x9E3779B97F4A7C15ULL ^ (uint64_t)time_now() << 20;
    }
    uint8_t chunk[64];
    uint64_t done = 0;
    while (done < len) {
        int n = len - done < sizeof(chunk) ? (int)(len - done) : (int)sizeof(chunk);
        for (int i = 0; i < n; i++) { // xorshift64*, stirred with the time stamp counter
            uint32_t lo, hi;
            __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
            rng_state ^= rng_state >> 12;
            rng_state ^= rng_state << 25;
            rng_state ^= rng_state >> 27;
            rng_state += lo;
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

static int64_t sys_arch_prctl(int code, uint64_t addr) {
    if (code == ARCH_SET_FS) {
        if (addr >= USER_TOP) return -EPERM;
        thread_current()->fs_base = addr;
        wrmsr(MSR_FS_BASE, addr);
        return 0;
    }
    if (code == ARCH_GET_FS) return copy_to_user((void *)addr, &thread_current()->fs_base, 8);
    return -EINVAL;
}

void syscall_dispatch(struct int_frame *f) {
    uint64_t a = f->rdi, b = f->rsi, c = f->rdx, d = f->r10, e = f->r8, g = f->r9;
    int64_t r;
    switch (f->rax) {
    case SYS_read: r = sys_read(a, (void *)b, c); break;
    case SYS_write: r = sys_write(a, (const void *)b, c); break;
    case SYS_open: r = sys_open((const char *)a, b); break;
    case SYS_openat:
        r = (int)a == AT_FDCWD ? sys_open((const char *)b, c) : -ENOSYS;
        break;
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
    case SYS_accept: r = sys_accept(a, 0); break;
    case SYS_accept4: r = sys_accept(a, d); break;
    case SYS_sendto: r = sys_sendto(a, (void *)b, c, d, (const void *)e, g); break;
    case SYS_recvfrom: r = sock_rw(a, (void *)b, c, d, false); break;
    case SYS_sendmsg: r = sys_msg(a, (struct msghdr *)b, c, true); break;
    case SYS_recvmsg: r = sys_msg(a, (struct msghdr *)b, c, false); break;
    case SYS_shutdown: r = sys_shutdown(a, b); break;
    case SYS_getsockname: r = sys_sockname(a, (void *)b, (uint32_t *)c, false); break;
    case SYS_getpeername: r = sys_sockname(a, (void *)b, (uint32_t *)c, true); break;
    case SYS_setsockopt: r = get_fd(a) ? 0 : -EBADF; break;
    case SYS_getsockopt: r = sys_getsockopt(a, b, c, (void *)d, (uint32_t *)e); break;
    case SYS_stat:
    case SYS_lstat: r = sys_stat((const char *)a, (void *)b); break;
    case SYS_newfstatat:
        r = (int)a == AT_FDCWD ? sys_stat((const char *)b, (void *)c) : -ENOSYS;
        break;
    case SYS_fstat: r = sys_fstat(a, (void *)b); break;
    case SYS_lseek: r = sys_lseek(a, b, c); break;
    case SYS_mmap:
        kmutex_lock(&cur()->mm_lock);
        r = sys_mmap(a, b, c, d, e, g);
        kmutex_unlock(&cur()->mm_lock);
        break;
    case SYS_mprotect: r = 0; break; // permissions are fixed at map time for now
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
    case SYS_rt_sigaction:
    case SYS_rt_sigprocmask: r = 0; break; // signals come later; accept and ignore
    case SYS_ioctl: r = sys_ioctl(a, b, c); break;
    case SYS_readv: r = sys_rwv(a, (const struct iovec *)b, c, false); break;
    case SYS_writev: r = sys_rwv(a, (const struct iovec *)b, c, true); break;
    case SYS_access: { // existence only; there are no permissions to check yet
        char path[PATH_MAX];
        struct vnode *vn;
        r = copy_str_from_user(path, (const char *)a, sizeof(path));
        if (!r) r = vfs_lookup(path, cur()->cwd, &vn);
        break;
    }
    case SYS_sched_yield: schedule(); r = 0; break;
    case SYS_dup: r = sys_dup(a); break;
    case SYS_dup2: r = sys_dup2(a, b); break;
    case SYS_nanosleep: r = sys_nanosleep((const int64_t *)a); break;
    case SYS_getpid: r = cur()->pid; break;
    case SYS_gettid: r = thread_current()->tid; break;
    case SYS_getppid: r = cur()->parent ? cur()->parent->pid : 0; break;
    case SYS_getuid:
    case SYS_getgid:
    case SYS_geteuid:
    case SYS_getegid: r = 0; break; // everyone is root until there are users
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
    case SYS_tkill:
    case SYS_tgkill: { // signals go to the whole process; the thread id names it
        bool tk = f->rax == SYS_tkill;
        int tid = tk ? (int)a : (int)b, sig = tk ? (int)b : (int)c;
        bool mine = false;
        for (struct thread *t = cur()->threads; t; t = t->sibling) mine |= t->tid == tid;
        if (!mine) r = -ESRCH;
        else if (sig == 0) r = 0;
        else proc_exit(sig & 0x7F);
        break;
    }
    case SYS_getrandom: r = sys_getrandom((uint8_t *)a, b); break;
    case SYS_wait4: r = sys_wait4(a, (int *)b, c); break;
    case SYS_uname: r = sys_uname((void *)a); break;
    case SYS_sethostname: r = sys_sethostname((const char *)a, (int64_t)b); break;
    case SYS_fcntl: r = sys_fcntl(a, b, c); break;
    case SYS_pipe: r = sys_pipe((int *)a, 0); break;
    case SYS_pipe2: r = sys_pipe((int *)a, b); break;
    case SYS_rename: r = sys_rename((const char *)a, (const char *)b); break;
    case SYS_renameat:
        r = (int)a == AT_FDCWD && (int)c == AT_FDCWD ? sys_rename((const char *)b, (const char *)d) : -ENOSYS;
        break;
    case SYS_truncate: r = sys_truncate((const char *)a, b); break;
    case SYS_ftruncate: r = sys_ftruncate(a, b); break;
    case SYS_fsync:
    case SYS_fdatasync: r = get_fd(a) ? 0 : -EBADF; break; // the block cache writes through
    case SYS_chmod: r = sys_chmod((const char *)a, b); break;
    case SYS_fchmod: r = get_fd(a) ? (get_fd(a)->vn->mode = b & 07777, 0) : -EBADF; break;
    case SYS_umask: r = 022; break;
    case SYS_readlink: r = -EINVAL; break; // no symbolic links
    case SYS_kill:
        if ((int)a == cur()->pid || (int)a == 0) {
            if (b == 0) r = 0;
            else proc_exit(b & 0x7F); // no handlers yet: every signal is fatal
        } else {
            r = sys_kill_other(a, b);
        }
        break;
    case SYS_getcwd: r = sys_getcwd((char *)a, b); break;
    case SYS_chdir: r = sys_chdir((const char *)a); break;
    case SYS_mkdir: r = sys_mkdir((const char *)a); break;
    case SYS_rmdir: r = sys_unlink((const char *)a, true); break;
    case SYS_unlink: r = sys_unlink((const char *)a, false); break;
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
    default: r = -ENOSYS;
    }
    f->rax = r; // after a successful execve this is the new program's initial rax (0)
    proc_check_killed();
}
