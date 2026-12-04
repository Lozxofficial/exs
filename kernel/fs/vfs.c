// Path lookup and open-file handling shared by every filesystem.
#include "fs/vfs.h"
#include "lib/errno.h"
#include "mm/mm.h"
#include "dev/block.h"
#include "proc/sched.h"

static struct vnode *root;
static uint64_t ino_counter = 1;

uint64_t vfs_next_ino(void) { return __atomic_fetch_add(&ino_counter, 1, __ATOMIC_RELAXED); }

void vfs_init(void) { root = ramfs_create_root(); }

struct vnode *vfs_root(void) { return root; }

static struct vnode *follow_mounts(struct vnode *vn) {
    while (vn->mounted) vn = vn->mounted;
    return vn;
}

// Copies the next path component of *p into name; returns its length, 0 at the end.
static int next_component(const char **p, char *name) {
    const char *s = *p;
    while (*s == '/') s++;
    int n = 0;
    while (*s && *s != '/') {
        if (n >= NAME_MAX) return -ENAMETOOLONG;
        name[n++] = *s++;
    }
    name[n] = 0;
    *p = s;
    return n;
}

static int step(struct vnode *dir, const char *name, struct vnode **out) {
    if (dir->type != VDIR) return -ENOTDIR;
    if (!strcmp(name, ".")) {
        *out = dir;
    } else if (!strcmp(name, "..")) {
        *out = dir->parent ? dir->parent : dir;
    } else {
        struct vnode *vn = dir->ops->lookup ? dir->ops->lookup(dir, name) : 0;
        if (!vn) return -ENOENT;
        *out = vn;
    }
    *out = follow_mounts(*out);
    return 0;
}

#define MAX_LINKS 40 // links followed in one lookup before giving up (-ELOOP), as on Linux
#define MAX_NESTED 8 // links inside the targets of links (each level is a recursion)

int64_t vfs_readlink(struct vnode *vn, char *buf, uint64_t size) {
    if (vn->type != VLNK) return -EINVAL;
    return vn->ops->read ? vn->ops->read(vn, buf, size, 0) : -EINVAL;
}

// Whether a link just found must be followed even if it is the last
// component: something comes after it, if only a slash ("link/").
static bool more_components(const char *p) { return *p == '/'; }

static int walk(const char *path, struct vnode *start, bool follow_last, int *links, int nest, struct vnode **out);

// *vn was found in `dir`: if it is a link, replaces it with what it points to.
static int resolve(struct vnode *dir, struct vnode **vn, int *links, int nest) {
    if ((*vn)->type != VLNK) return 0;
    if (++*links > MAX_LINKS || nest >= MAX_NESTED) return -ELOOP;
    char *target = kmalloc(PATH_MAX);
    if (!target) return -ENOMEM;
    int64_t n = vfs_readlink(*vn, target, PATH_MAX - 1);
    int err = n < 0 ? (int)n : n == 0 ? -ENOENT : 0;
    if (!err) {
        target[n] = 0;
        err = walk(target, dir, true, links, nest + 1, vn);
    }
    kfree(target);
    return err;
}

static int walk(const char *path, struct vnode *start, bool follow_last, int *links, int nest, struct vnode **out) {
    if (!*path) return -ENOENT;
    struct vnode *vn = follow_mounts(*path == '/' || !start ? root : start);
    char name[NAME_MAX + 1];
    int n;
    while ((n = next_component(&path, name)) > 0) {
        struct vnode *dir = vn;
        int err = step(dir, name, &vn);
        if (!err && (follow_last || more_components(path))) err = resolve(dir, &vn, links, nest);
        if (err) return err;
    }
    if (n < 0) return n;
    *out = vn;
    return 0;
}

int vfs_lookup(const char *path, struct vnode *cwd, struct vnode **out) {
    int links = 0;
    return walk(path, cwd, true, &links, 0, out);
}

int vfs_lookup_nofollow(const char *path, struct vnode *cwd, struct vnode **out) {
    int links = 0;
    return walk(path, cwd, false, &links, 0, out);
}

int vfs_lookup_parent(const char *path, struct vnode *cwd, struct vnode **parent, char *last) {
    if (!*path) return -ENOENT;
    struct vnode *vn = follow_mounts(*path == '/' || !cwd ? root : cwd);
    char name[NAME_MAX + 1];
    int n = next_component(&path, name), links = 0;
    if (n < 0) return n;
    if (n == 0) return -EEXIST; // the path was "/"
    for (;;) {
        char next[NAME_MAX + 1];
        const char *save = path;
        int m = next_component(&path, next);
        if (m < 0) return m;
        if (m == 0) {
            path = save;
            break;
        }
        struct vnode *dir = vn;
        int err = step(dir, name, &vn);
        if (!err) err = resolve(dir, &vn, &links, 0);
        if (err) return err;
        memcpy(name, next, m + 1);
    }
    if (vn->type != VDIR) return -ENOTDIR;
    *parent = vn;
    memcpy(last, name, strlen(name) + 1);
    return 0;
}

int vfs_symlink(const char *target, const char *path, struct vnode *cwd) {
    struct vnode *dir, *vn;
    char name[NAME_MAX + 1];
    uint64_t len = strlen(target);
    if (!len) return -ENOENT;
    if (len >= PATH_MAX) return -ENAMETOOLONG;
    int err = vfs_lookup_parent(path, cwd, &dir, name);
    if (err) return err;
    if (!step(dir, name, &vn)) return -EEXIST;
    if (dir->protected) return -EPERM;
    if (!dir->ops->create) return -EROFS;
    vn = dir->ops->create(dir, name, VLNK);
    if (IS_ERR(vn)) return PTR_ERR(vn);
    if (!vn->ops->write || vn->ops->write(vn, target, len, 0) != (int64_t)len) {
        dir->ops->unlink(dir, name);
        return vn->ops->write ? -ENOSPC : -EPERM;
    }
    return 0;
}

struct file *file_open_vnode(struct vnode *vn, int flags) {
    struct file *f = kzalloc(sizeof(*f));
    if (!f) return 0;
    f->vn = vn;
    f->flags = flags;
    f->refs = 1;
    return f;
}

int vfs_open(const char *path, int flags, struct vnode *cwd, struct file **out) {
    struct vnode *vn;
    int err = vfs_lookup_nofollow(path, cwd, &vn);
    if (!err && vn->type == VLNK) {
        if (flags & O_NOFOLLOW) return -ELOOP;
        err = vfs_lookup(path, cwd, &vn);
    }
    if (err == -ENOENT && (flags & O_CREAT)) {
        struct vnode *dir;
        char name[NAME_MAX + 1];
        err = vfs_lookup_parent(path, cwd, &dir, name);
        if (err) return err;
        if (dir->protected) return -EPERM;
        if (!dir->ops->create) return -EROFS;
        vn = dir->ops->create(dir, name, VREG);
        if (IS_ERR(vn)) return PTR_ERR(vn);
    } else if (err) {
        return err;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
        return -EEXIST;
    }

    int acc = flags & O_ACCMODE;
    if (vn->type == VDIR && acc != O_RDONLY) return -EISDIR;
    if ((flags & O_DIRECTORY) && vn->type != VDIR) return -ENOTDIR;
    if (vn->protected && (acc != O_RDONLY || (flags & O_TRUNC))) return -EPERM;
    if ((flags & O_TRUNC) && vn->type == VREG && acc != O_RDONLY) {
        if (!vn->ops->truncate) return -EROFS;
        err = vn->ops->truncate(vn, 0);
        if (err) return err;
    }
    struct file *f = file_open_vnode(vn, flags);
    if (!f) return -ENOMEM;
    if (vn->ops->open && (err = vn->ops->open(vn, f))) {
        kfree(f);
        return err;
    }
    *out = f;
    return 0;
}

int file_poll(struct file *f) {
    return f->vn->ops->poll ? f->vn->ops->poll(f->vn) : POLLIN | POLLOUT;
}

// Streams (devices, pipes, sockets) don't advance the file offset.
static bool is_stream(struct vnode *vn) { return vn->type == VCHR || vn->type == VFIFO || vn->type == VSOCK; }

int64_t file_read(struct file *f, void *buf, uint64_t len) {
    if ((f->flags & O_ACCMODE) == O_WRONLY) return -EBADF;
    if (f->vn->type == VDIR) return -EISDIR;
    if (!f->vn->ops->read) return -EINVAL;
    // O_NONBLOCK: fail rather than sleep when nothing is ready. Interrupts
    // only ever add data, so a read after a positive check won't block.
    if ((f->flags & O_NONBLOCK) && len && !(file_poll(f) & (POLLIN | POLLHUP | POLLERR))) return -EAGAIN;
    thread_current()->nonblock = f->flags & O_NONBLOCK;
    int64_t n = f->vn->ops->read(f->vn, buf, len, f->off);
    thread_current()->nonblock = false;
    if (n > 0 && !is_stream(f->vn)) f->off += n;
    return n;
}

int64_t file_write(struct file *f, const void *buf, uint64_t len) {
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    if (!f->vn->ops->write) return -EINVAL;
    if ((f->flags & O_APPEND) && f->vn->type == VREG) f->off = f->vn->size;
    if ((f->flags & O_NONBLOCK) && len && !(file_poll(f) & (POLLOUT | POLLHUP | POLLERR))) return -EAGAIN;
    thread_current()->nonblock = f->flags & O_NONBLOCK;
    int64_t n = f->vn->ops->write(f->vn, buf, len, f->off);
    thread_current()->nonblock = false;
    if (n > 0 && !is_stream(f->vn)) f->off += n;
    return n;
}

void file_get(struct file *f) { __atomic_fetch_add(&f->refs, 1, __ATOMIC_RELAXED); }

void file_put(struct file *f) {
    if (__atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (f->vn->ops->release) f->vn->ops->release(f->vn, f);
    kfree(f);
}

// --- protected files (the built-in apps in /apps) --------------------------------
// A protected vnode is never unprotected, and protected directories only ever
// hold protected vnodes, as nothing can be added to them.

static int protect_tree(struct vnode *vn) {
    vn->protected = true;
    vn->mode &= ~0222u;
    if (vn->type != VDIR) return 1;
    int files = 0;
    char name[NAME_MAX + 1];
    struct vnode *child;
    for (uint64_t i = 0; vn->ops->readdir && !vn->ops->readdir(vn, i, name, &child); i++)
        if (!child->protected) files += protect_tree(child);
    return files;
}

int vfs_protect(const char *path) {
    struct vnode *vn;
    int err = vfs_lookup(path, 0, &vn);
    return err ? err : protect_tree(vn);
}

int vfs_mkdir(const char *path, struct vnode *cwd) {
    struct vnode *dir, *vn;
    char name[NAME_MAX + 1];
    int err = vfs_lookup_parent(path, cwd, &dir, name);
    if (err) return err;
    if (!step(dir, name, &vn)) return -EEXIST;
    if (dir->protected) return -EPERM;
    if (!dir->ops->create) return -EROFS;
    vn = dir->ops->create(dir, name, VDIR);
    return IS_ERR(vn) ? PTR_ERR(vn) : 0;
}

int vfs_unlink(const char *path, struct vnode *cwd) {
    struct vnode *dir;
    char name[NAME_MAX + 1];
    int err = vfs_lookup_parent(path, cwd, &dir, name);
    if (err) return err;
    struct vnode *vn;
    if (dir->protected || (!step(dir, name, &vn) && vn->protected)) return -EPERM;
    if (!dir->ops->unlink) return -EROFS;
    return dir->ops->unlink(dir, name);
}

int vfs_rename(const char *from, const char *to, struct vnode *cwd) {
    struct vnode *odir, *ndir, *vn;
    char oname[NAME_MAX + 1], nname[NAME_MAX + 1];
    int err = vfs_lookup_parent(from, cwd, &odir, oname);
    if (!err) err = vfs_lookup_parent(to, cwd, &ndir, nname);
    if (err) return err;
    if (!strcmp(oname, ".") || !strcmp(oname, "..") || !strcmp(nname, ".") || !strcmp(nname, ".."))
        return -EINVAL;
    if ((err = step(odir, oname, &vn))) return err;
    struct vnode *old;
    if (odir->protected || ndir->protected || vn->protected) return -EPERM;
    if (!step(ndir, nname, &old) && old->protected) return -EPERM;
    // a directory cannot move inside itself
    for (struct vnode *d = ndir; d; d = d->parent)
        if (d == vn) return -EINVAL;
    if (!odir->ops->rename) return -EROFS;
    return odir->ops->rename(odir, oname, ndir, nname);
}

static struct vfs_mountinfo mounts[MAX_MOUNTS] = {{"/", "rootfs", "ramfs"}};
static int nmounts = 1;

const struct vfs_mountinfo *vfs_mount_at(int i) { return i >= 0 && i < nmounts ? &mounts[i] : 0; }

int vfs_mount(struct vnode *dir, struct vnode *fsroot, const char *source, const char *type) {
    if (dir->type != VDIR) return -ENOTDIR;
    if (dir->mounted) return -EBUSY;
    if (nmounts < MAX_MOUNTS) {
        struct vfs_mountinfo *m = &mounts[nmounts++];
        if (vfs_path_of(dir, m->path, sizeof(m->path))) snprintf(m->path, sizeof(m->path), "?");
        snprintf(m->source, sizeof(m->source), "%s", source);
        snprintf(m->type, sizeof(m->type), "%s", type);
    }
    fsroot->parent = dir->parent;
    dir->mounted = fsroot;
    return 0;
}

// Finds a directory's absolute path by walking up through ".." and looking
// for each directory's name in its parent.
int vfs_path_of(struct vnode *dir, char *out, uint64_t size) {
    char buf[PATH_MAX], name[NAME_MAX + 1];
    uint64_t start = sizeof(buf) - 1;
    buf[start] = 0;
    struct vnode *vn = follow_mounts(dir);
    for (int depth = 0; vn != follow_mounts(root); depth++) {
        struct vnode *parent = vn->parent ? follow_mounts(vn->parent) : 0;
        if (!parent || depth > 64) return -ENOENT;
        bool found = false;
        struct vnode *child;
        for (uint64_t i = 0; parent->ops->readdir && !parent->ops->readdir(parent, i, name, &child); i++)
            if (follow_mounts(child) == vn) {
                found = true;
                break;
            }
        if (!found) return -ENOENT;
        uint64_t n = strlen(name);
        if (n + 1 > start) return -ENAMETOOLONG;
        start -= n;
        memcpy(buf + start, name, n);
        buf[--start] = '/';
        vn = parent;
    }
    if (!buf[start]) buf[--start] = '/';
    if (sizeof(buf) - start > size) return -ENAMETOOLONG;
    memcpy(out, buf + start, sizeof(buf) - start);
    return 0;
}

int vfs_normalize(const char *cwd_path, const char *path, char *out, uint64_t size) {
    char buf[PATH_MAX];
    if (*path == '/') snprintf(buf, sizeof(buf), "%s", path);
    else snprintf(buf, sizeof(buf), "%s/%s", cwd_path, path);

    uint64_t len = 0;
    const char *p = buf;
    char name[NAME_MAX + 1];
    int n;
    while ((n = next_component(&p, name)) > 0) {
        if (!strcmp(name, ".")) continue;
        if (!strcmp(name, "..")) {
            while (len > 0 && out[len - 1] != '/') len--;
            if (len > 0) len--; // drop the slash too
            continue;
        }
        if (len + 1 + n + 1 > size) return -ENAMETOOLONG;
        out[len++] = '/';
        memcpy(out + len, name, n);
        len += n;
    }
    if (n < 0) return n;
    if (len == 0) out[len++] = '/';
    out[len] = 0;
    return 0;
}

void vfs_automount(void) {
    bool have_usr = false;
    for (struct blockdev *bd = block_list(); bd; bd = bd->next) {
        char label[12];
        struct vnode *fsroot = fat_mount(bd, label);
        if (IS_ERR(fsroot)) continue;
        // The volume labelled EXSDATA holds installed packages: it becomes /usr.
        // In safe mode it goes to /mnt/usr instead, so that nothing on it is
        // used and what is wrong with it can be put right.
        bool data = !have_usr && !strcmp(label, "EXSDATA");
        if (data && !safe_mode()) {
            struct vnode *usr;
            vfs_mkdir("/usr", 0);
            if (!vfs_lookup("/usr", 0, &usr) && !vfs_mount(usr, fsroot, bd->name, "vfat")) {
                kprintf("mounted %s on /usr\n", bd->name);
                have_usr = true;
                continue;
            }
        }
        char path[64];
        snprintf(path, sizeof(path), "/mnt/%s", data ? "usr" : bd->name);
        if (data) have_usr = true;
        vfs_mkdir("/mnt", 0);
        struct vnode *dir;
        if (vfs_mkdir(path, 0) && vfs_mkdir(path, 0) != -EEXIST) continue;
        if (vfs_lookup(path, 0, &dir) || vfs_mount(dir, fsroot, bd->name, "vfat")) continue;
        kprintf("mounted %s on %s\n", bd->name, path);
    }
}
