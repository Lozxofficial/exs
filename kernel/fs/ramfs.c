// In-memory filesystem: the root filesystem, filled from the initrd at boot.
//
// Directories hold a linked list of (name, vnode) entries, so any vnode
// (a device, another filesystem's root) can be linked into the tree.
// File contents live in one growable kmalloc buffer.
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"
#include "arch.h"

struct dirent_node {
    char name[NAME_MAX + 1];
    struct vnode *vn;
    struct dirent_node *next;
};

struct ramfile {
    uint8_t *buf;
    uint64_t cap;
};

static const struct vnode_ops ramfs_file_ops, ramfs_dir_ops;
static struct spinlock lock = SPINLOCK_INIT;


static struct vnode *new_vnode(enum vtype type, struct vnode *parent) {
    struct vnode *vn = kzalloc(sizeof(*vn));
    if (!vn) return 0;
    vn->type = type;
    vn->mode = type == VDIR ? 0755 : type == VLNK ? 0777 : 0644;
    vn->ino = vfs_next_ino();
    vn->mtime = time_now();
    vn->ops = type == VDIR ? &ramfs_dir_ops : &ramfs_file_ops;
    if (type == VDIR) {
        vn->parent = parent;
    } else {
        vn->data = kzalloc(sizeof(struct ramfile));
        if (!vn->data) {
            kfree(vn);
            return 0;
        }
    }
    return vn;
}

struct vnode *ramfs_create_root(void) {
    struct vnode *r = new_vnode(VDIR, 0);
    if (!r) panic("ramfs: out of memory");
    return r;
}

// --- files ---------------------------------------------------------------------

static int64_t file_read_op(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct ramfile *rf = vn->data;
    uint64_t f = spin_lock(&lock);
    int64_t n = 0;
    if (off < vn->size) {
        n = len < vn->size - off ? len : vn->size - off;
        memcpy(buf, rf->buf + off, n);
    }
    spin_unlock(&lock, f);
    return n;
}

static int reserve(struct ramfile *rf, uint64_t size) {
    if (size <= rf->cap) return 0;
    uint64_t cap = rf->cap ? rf->cap : 256;
    while (cap < size) cap *= 2;
    uint8_t *nb = kmalloc(cap);
    if (!nb) return -ENOSPC;
    if (rf->buf) {
        memcpy(nb, rf->buf, rf->cap);
        kfree(rf->buf);
    }
    memset(nb + rf->cap, 0, cap - rf->cap);
    rf->buf = nb;
    rf->cap = cap;
    return 0;
}

static int64_t file_write_op(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct ramfile *rf = vn->data;
    uint64_t f = spin_lock(&lock);
    int err = reserve(rf, off + len);
    if (!err) {
        memcpy(rf->buf + off, buf, len);
        if (off + len > vn->size) vn->size = off + len;
        vn->mtime = time_now();
    }
    spin_unlock(&lock, f);
    return err ? err : (int64_t)len;
}

static int file_truncate_op(struct vnode *vn, uint64_t size) {
    struct ramfile *rf = vn->data;
    uint64_t f = spin_lock(&lock);
    int err = reserve(rf, size);
    if (!err) {
        if (size < vn->size) memset(rf->buf + size, 0, vn->size - size);
        vn->size = size;
        vn->mtime = time_now();
    }
    spin_unlock(&lock, f);
    return err;
}

// --- directories ----------------------------------------------------------------

static struct vnode *dir_lookup(struct vnode *dir, const char *name) {
    uint64_t f = spin_lock(&lock);
    struct vnode *vn = 0;
    for (struct dirent_node *e = dir->data; e; e = e->next)
        if (!strcmp(e->name, name)) {
            vn = e->vn;
            break;
        }
    spin_unlock(&lock, f);
    return vn;
}

static int dir_readdir(struct vnode *dir, uint64_t index, char *name, struct vnode **out) {
    uint64_t f = spin_lock(&lock);
    struct dirent_node *e = dir->data;
    while (e && index--) e = e->next;
    if (e) {
        memcpy(name, e->name, strlen(e->name) + 1);
        *out = e->vn;
    }
    spin_unlock(&lock, f);
    return e ? 0 : -1;
}

int ramfs_link(struct vnode *dir, const char *name, struct vnode *child) {
    if (strlen(name) > NAME_MAX) return -ENAMETOOLONG;
    if (dir_lookup(dir, name)) return -EEXIST;
    struct dirent_node *e = kzalloc(sizeof(*e));
    if (!e) return -ENOMEM;
    memcpy(e->name, name, strlen(name) + 1);
    e->vn = child;
    uint64_t f = spin_lock(&lock);
    // keep entries in insertion order so listings look natural
    struct dirent_node **pp = (struct dirent_node **)&dir->data;
    while (*pp) pp = &(*pp)->next;
    *pp = e;
    dir->size++;
    spin_unlock(&lock, f);
    return 0;
}

static struct vnode *dir_create(struct vnode *dir, const char *name, enum vtype type) {
    struct vnode *vn = new_vnode(type, dir);
    if (!vn) return ERR_PTR(-ENOMEM);
    int err = ramfs_link(dir, name, vn);
    if (err) {
        kfree(vn->data);
        kfree(vn);
        return ERR_PTR(err);
    }
    return vn;
}

static int dir_unlink(struct vnode *dir, const char *name) {
    uint64_t f = spin_lock(&lock);
    struct dirent_node **pp = (struct dirent_node **)&dir->data;
    while (*pp && strcmp((*pp)->name, name)) pp = &(*pp)->next;
    struct dirent_node *e = *pp;
    int err = 0;
    if (!e) err = -ENOENT;
    else if (e->vn->type == VDIR && e->vn->data) err = -ENOTEMPTY;
    else if (e->vn->mounted) err = -EBUSY;
    else {
        *pp = e->next;
        dir->size--;
    }
    spin_unlock(&lock, f);
    if (err) return err;
    // Open files may still point at the vnode; without reference counting on
    // vnodes yet, its memory is kept rather than risk a use-after-free.
    kfree(e);
    return 0;
}

static int dir_rename(struct vnode *odir, const char *oname, struct vnode *ndir, const char *nname) {
    if (ndir->ops != &ramfs_dir_ops) return -EXDEV;
    if (strlen(nname) > NAME_MAX) return -ENAMETOOLONG;
    struct dirent_node *victim = 0;
    uint64_t f = spin_lock(&lock);
    struct dirent_node **op = (struct dirent_node **)&odir->data;
    while (*op && strcmp((*op)->name, oname)) op = &(*op)->next;
    struct dirent_node *e = *op;
    int err = e ? 0 : -ENOENT;
    struct dirent_node **np = (struct dirent_node **)&ndir->data;
    while (!err && *np && strcmp((*np)->name, nname)) np = &(*np)->next;
    if (!err && *np == e) goto out; // renamed onto itself
    if (!err && *np) { // replace what is there, if the kinds agree
        struct vnode *t = (*np)->vn;
        if (t->type == VDIR && e->vn->type != VDIR) err = -EISDIR;
        else if (t->type != VDIR && e->vn->type == VDIR) err = -ENOTDIR;
        else if (t->type == VDIR && t->data) err = -ENOTEMPTY;
        else if (t->mounted || e->vn->mounted) err = -EBUSY;
        if (!err) {
            victim = *np;
            *np = victim->next;
            ndir->size--;
        }
    }
    if (!err) {
        op = (struct dirent_node **)&odir->data; // removing the victim may have moved it
        while (*op != e) op = &(*op)->next;
        *op = e->next;
        odir->size--;
        memcpy(e->name, nname, strlen(nname) + 1);
        e->next = 0;
        struct dirent_node **tail = (struct dirent_node **)&ndir->data;
        while (*tail) tail = &(*tail)->next;
        *tail = e;
        ndir->size++;
        if (e->vn->type == VDIR) e->vn->parent = ndir;
        e->vn->mtime = time_now();
    }
out:
    spin_unlock(&lock, f);
    kfree(victim); // its vnode stays, like dir_unlink
    return err;
}

static const struct vnode_ops ramfs_file_ops = {
    .read = file_read_op,
    .write = file_write_op,
    .truncate = file_truncate_op,
};

static const struct vnode_ops ramfs_dir_ops = {
    .lookup = dir_lookup,
    .readdir = dir_readdir,
    .create = dir_create,
    .unlink = dir_unlink,
    .rename = dir_rename,
};
