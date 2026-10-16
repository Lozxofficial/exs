// Shared memory objects, mounted at /dev/shm (shm_open in libc).
//
// An object's contents are whole physical pages so processes can map them
// with MAP_SHARED: the display server and its clients share window pixels
// this way. An object lives while it has a name, an open file or a mapping.
#include "fs/vfs.h"
#include "arch.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"

struct shm_obj {
    char name[NAME_MAX + 1];
    struct vnode vn;
    uint64_t *pages; // physical addresses, 0 for not yet allocated
    uint64_t npages;
    int opens, maps;
    bool linked;
    struct shm_obj *next;
};

static const struct vnode_ops shm_file_ops, shm_dir_ops;
static struct shm_obj *objects;
static struct vnode root = {.type = VDIR, .mode = 01777, .ops = &shm_dir_ops};

#define OBJ(vn) ((struct shm_obj *)(vn)->data)

static void maybe_free(struct shm_obj *o) {
    if (o->linked || o->opens || o->maps) return;
    for (uint64_t i = 0; i < o->npages; i++)
        if (o->pages[i]) pmm_free(o->pages[i]);
    kfree(o->pages);
    kfree(o);
}

// Resizes the page array; pages beyond the new end are freed unless mapped.
static int resize(struct shm_obj *o, uint64_t size) {
    uint64_t n = PAGE_UP(size) / PAGE_SIZE;
    if (n > o->npages) {
        uint64_t *p = kzalloc(n * sizeof(uint64_t));
        if (!p) return -ENOMEM;
        if (o->pages) memcpy(p, o->pages, o->npages * sizeof(uint64_t));
        kfree(o->pages);
        o->pages = p;
        o->npages = n;
    } else if (n < o->npages && !o->maps) {
        for (uint64_t i = n; i < o->npages; i++)
            if (o->pages[i]) pmm_free(o->pages[i]), o->pages[i] = 0;
        o->npages = n;
    }
    o->vn.size = size;
    o->vn.mtime = time_now();
    return 0;
}

static uint64_t page_at(struct shm_obj *o, uint64_t idx) {
    if (idx >= o->npages) return 0;
    if (!o->pages[idx]) o->pages[idx] = pmm_alloc(); // zeroed
    return o->pages[idx];
}

static int64_t shm_rw(struct vnode *vn, void *buf, uint64_t len, uint64_t off, bool write) {
    struct shm_obj *o = OBJ(vn);
    if (write && off + len > vn->size) {
        int err = resize(o, off + len);
        if (err) return err;
    }
    if (off >= vn->size) return 0;
    if (len > vn->size - off) len = vn->size - off;
    uint64_t done = 0;
    while (done < len) {
        uint64_t pos = off + done, in_page = pos % PAGE_SIZE;
        uint64_t n = PAGE_SIZE - in_page < len - done ? PAGE_SIZE - in_page : len - done;
        uint64_t phys = page_at(o, pos / PAGE_SIZE);
        if (!phys) return done ? (int64_t)done : -ENOMEM;
        uint8_t *page = (uint8_t *)P2V(phys) + in_page;
        if (write) memcpy(page, (const uint8_t *)buf + done, n);
        else memcpy((uint8_t *)buf + done, page, n);
        done += n;
    }
    return done;
}

static int64_t shm_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    return shm_rw(vn, buf, len, off, false);
}
static int64_t shm_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    return shm_rw(vn, (void *)buf, len, off, true);
}
static int shm_truncate(struct vnode *vn, uint64_t size) { return resize(OBJ(vn), size); }

static int shm_open_op(struct vnode *vn, struct file *f) {
    OBJ(vn)->opens++;
    return 0;
}

static void shm_release(struct vnode *vn, struct file *f) {
    OBJ(vn)->opens--;
    maybe_free(OBJ(vn));
}

static int64_t shm_map_page(struct vnode *vn, uint64_t off, uint64_t *pte) {
    uint64_t phys = off < vn->size ? page_at(OBJ(vn), off / PAGE_SIZE) : 0;
    return phys ? (int64_t)phys : off < vn->size ? -ENOMEM : -ENXIO;
}

static void shm_map_ref(struct vnode *vn, int delta) {
    OBJ(vn)->maps += delta;
    if (delta < 0) maybe_free(OBJ(vn));
}

static struct shm_obj *find(const char *name) {
    for (struct shm_obj *o = objects; o; o = o->next)
        if (!strcmp(o->name, name)) return o;
    return 0;
}

static struct vnode *dir_lookup(struct vnode *dir, const char *name) {
    struct shm_obj *o = find(name);
    return o ? &o->vn : 0;
}

static int dir_readdir(struct vnode *dir, uint64_t index, char *name, struct vnode **out) {
    struct shm_obj *o = objects;
    while (o && index--) o = o->next;
    if (!o) return -1;
    memcpy(name, o->name, strlen(o->name) + 1);
    *out = &o->vn;
    return 0;
}

static struct vnode *dir_create(struct vnode *dir, const char *name, enum vtype type) {
    if (type != VREG) return ERR_PTR(-EPERM);
    if (strlen(name) > NAME_MAX) return ERR_PTR(-ENAMETOOLONG);
    struct shm_obj *o = kzalloc(sizeof(*o));
    if (!o) return ERR_PTR(-ENOMEM);
    memcpy(o->name, name, strlen(name) + 1);
    o->vn = (struct vnode){.type = VREG, .mode = 0600, .ino = vfs_next_ino(), .mtime = time_now(),
                           .ops = &shm_file_ops, .data = o};
    o->linked = true;
    uint64_t fl = irq_save();
    o->next = objects;
    objects = o;
    root.size++;
    irq_restore(fl);
    return &o->vn;
}

static int dir_unlink(struct vnode *dir, const char *name) {
    uint64_t fl = irq_save();
    struct shm_obj **pp = &objects;
    while (*pp && strcmp((*pp)->name, name)) pp = &(*pp)->next;
    struct shm_obj *o = *pp;
    if (o) {
        *pp = o->next;
        o->linked = false;
        root.size--;
    }
    irq_restore(fl);
    if (!o) return -ENOENT;
    maybe_free(o);
    return 0;
}

static const struct vnode_ops shm_file_ops = {
    .read = shm_read, .write = shm_write, .truncate = shm_truncate, .open = shm_open_op,
    .release = shm_release, .map_page = shm_map_page, .map_ref = shm_map_ref};
static const struct vnode_ops shm_dir_ops = {
    .lookup = dir_lookup, .readdir = dir_readdir, .create = dir_create, .unlink = dir_unlink};

struct vnode *shmfs_create_root(void) {
    root.ino = vfs_next_ino();
    root.mtime = time_now();
    return &root;
}
