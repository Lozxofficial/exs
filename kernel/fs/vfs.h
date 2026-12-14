// Virtual filesystem: vnodes, open files and path lookup.
#pragma once
#include "kernel.h"

#define NAME_MAX 255
#define PATH_MAX 1024

// open() flags (Linux values)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_ACCMODE 3
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_NONBLOCK 04000
#define O_DIRECTORY 0200000
#define O_NOFOLLOW 0400000
#define O_CLOEXEC 02000000

// VLNK: a symbolic link, whose contents (read with ops->read) are its target.
enum vtype { VREG = 1, VDIR, VCHR, VBLK, VFIFO, VSOCK, VLNK };

// poll() readiness bits (Linux values)
#define POLLIN 0x001
#define POLLOUT 0x004
#define POLLERR 0x008
#define POLLHUP 0x010
#define POLLNVAL 0x020

struct vnode;
struct file;

struct vnode_ops {
    // Files and devices. For devices `off` is ignored and reads may block.
    int64_t (*read)(struct vnode *vn, void *buf, uint64_t len, uint64_t off);
    int64_t (*write)(struct vnode *vn, const void *buf, uint64_t len, uint64_t off);
    int (*truncate)(struct vnode *vn, uint64_t size);
    int (*ioctl)(struct vnode *vn, uint64_t req, uint64_t arg);
    // Directories. readdir returns 0 and fills name/out for entry `index`,
    // or -1 past the end.
    struct vnode *(*lookup)(struct vnode *dir, const char *name);
    int (*readdir)(struct vnode *dir, uint64_t index, char *name, struct vnode **out);
    // Make a new file or directory; returns it or a negative errno cast.
    struct vnode *(*create)(struct vnode *dir, const char *name, enum vtype type);
    int (*unlink)(struct vnode *dir, const char *name);
    // Moves olddir/oldname to newdir/newname, replacing a file there. Both
    // directories belong to the filesystem whose op is called; -EXDEV if not.
    int (*rename)(struct vnode *olddir, const char *oldname, struct vnode *newdir, const char *newname);
    // Called when the last reference to an open file goes away (pipes).
    void (*release)(struct vnode *vn, struct file *f);
    // Called when a file is opened by path; may refuse (-EBUSY) or point
    // f->vn at a fresh vnode (clone devices such as /dev/ptmx).
    int (*open)(struct vnode *vn, struct file *f);
    // Current readiness as POLL* bits. Without it a vnode is always ready.
    int (*poll)(struct vnode *vn);
    // Shared mappings (MAP_SHARED): the physical page behind byte offset
    // `off`, or a negative errno; *pte gets extra PTE bits (caching).
    int64_t (*map_page)(struct vnode *vn, uint64_t off, uint64_t *pte);
    // A process mapped (+1) or unmapped (-1) the vnode.
    void (*map_ref)(struct vnode *vn, int delta);
};

struct vnode {
    enum vtype type;
    uint32_t mode; // permission bits
    uint64_t ino;
    uint64_t size;
    uint64_t mtime; // seconds since boot, until there is a clock
    const struct vnode_ops *ops;
    void *data;            // filesystem private
    struct vnode *parent;  // for "..", directories only
    struct vnode *mounted; // root of a filesystem mounted on this directory
    bool protected;        // part of the system (vfs_protect): can be read and run, never changed
};

struct file {
    struct vnode *vn;
    uint64_t off;
    int flags;
    int refs;
};

#define IS_ERR(p) ((uint64_t)(p) >= (uint64_t)-4095)
#define ERR_PTR(e) ((void *)(int64_t)(e))
#define PTR_ERR(p) ((int)(int64_t)(p))

void vfs_init(void);
struct vnode *vfs_root(void);
uint64_t vfs_next_ino(void);
// Protects the file or directory at `path`, and everything in it, for good:
// from then on nothing there can be written, cut short, removed, renamed,
// replaced or added (-EPERM), nor can its permission bits or date change, and those
// lose their write bits. Returns how many files it protected (directories not
// counted), or a negative errno.
int vfs_protect(const char *path);

// Resolve a path relative to `cwd` (or the root for absolute paths).
// With want_parent, stop at the parent directory and copy the last component
// into `last` (which may not exist yet).
// Symbolic links along the way are followed, and the last one too unless
// vfs_lookup_nofollow is used (lstat, readlink).
int vfs_lookup(const char *path, struct vnode *cwd, struct vnode **out);
int vfs_lookup_nofollow(const char *path, struct vnode *cwd, struct vnode **out);
// Makes `path` a symbolic link to `target`.
int vfs_symlink(const char *target, const char *path, struct vnode *cwd);
// A link's target (not NUL-terminated); returns its length or a negative errno.
int64_t vfs_readlink(struct vnode *vn, char *buf, uint64_t size);
int vfs_lookup_parent(const char *path, struct vnode *cwd, struct vnode **parent, char *last);

int vfs_open(const char *path, int flags, struct vnode *cwd, struct file **out);
struct file *file_open_vnode(struct vnode *vn, int flags);
int64_t file_read(struct file *f, void *buf, uint64_t len);
int file_poll(struct file *f);
int64_t file_write(struct file *f, const void *buf, uint64_t len);
void file_get(struct file *f);
// Puts f in the current process's descriptor table (proc/syscall.c).
int fd_install(struct file *f);
void file_put(struct file *f);

int vfs_mkdir(const char *path, struct vnode *cwd);
int vfs_unlink(const char *path, struct vnode *cwd);
int vfs_rename(const char *from, const char *to, struct vnode *cwd);
// A pipe: a read end and a write end sharing one buffer.
int pipe_create(struct file **read_end, struct file **write_end);
// Mounts a filesystem on a directory; source and type are what /proc/mounts shows.
int vfs_mount(struct vnode *dir, struct vnode *root, const char *source, const char *type);
#define MAX_MOUNTS 16
struct vfs_mountinfo {
    char path[64], source[32], type[16];
};
// The i-th mount (0 is the root), or 0 past the end.
const struct vfs_mountinfo *vfs_mount_at(int i);
// /proc
struct vnode *procfs_create_root(void);
// Shared memory objects (/dev/shm).
struct vnode *shmfs_create_root(void);
// Local (AF_UNIX) stream sockets.
int unix_socket(struct file **out);
int unix_socketpair(struct file **a, struct file **b);
int unix_bind(struct file *f, const char *path);
int unix_listen(struct file *f, int backlog);
int unix_accept(struct file *f, struct file **out);
int unix_connect(struct file *f, const char *path);
int unix_shutdown(struct file *f, int how);
// Canonical absolute path for `path` relative to `cwd_path`, no ".", "..", "//".
int vfs_normalize(const char *cwd_path, const char *path, char *out, uint64_t size);
// A directory's absolute path (for fchdir).
int vfs_path_of(struct vnode *dir, char *out, uint64_t size);

// Filesystems
struct vnode *ramfs_create_root(void);
int ramfs_link(struct vnode *dir, const char *name, struct vnode *child);
// Entries under devtools/ in the archive are developer tools: with dev they
// are unpacked without that prefix (devtools/bin/x becomes /bin/x), without it
// they are left out.
int tar_unpack(struct vnode *root, const uint8_t *data, uint64_t size, bool dev);
struct blockdev;
// Root vnode, or ERR_PTR. label (12 bytes) gets the volume label, trimmed.
struct vnode *fat_mount(struct blockdev *bd, char *label);
// Mount every recognisable filesystem found on block devices at /mnt/<name>.
void vfs_automount(void);
