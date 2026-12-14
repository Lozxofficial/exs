// Block device registry, GPT/MBR partition discovery and a direct-mapped,
// write-through sector cache (filesystems re-read the same FAT and directory
// sectors a lot).
#include "kernel.h"
#include "dev/block.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"

#define CACHE_SLOTS 1024 // 512 KiB of 512-byte sectors

struct cache_slot {
    struct blockdev *disk; // always the whole disk, not a partition
    uint64_t lba;
    bool valid;
    uint8_t data[512];
};

static struct blockdev *devices;
static struct cache_slot *cache;
static struct spinlock cache_lock = SPINLOCK_INIT;

struct blockdev *block_list(void) { return devices; }

struct blockdev *block_find(const char *name) {
    for (struct blockdev *b = devices; b; b = b->next)
        if (!strcmp(b->name, name)) return b;
    return 0;
}

static struct blockdev *disk_of(struct blockdev *bd, uint64_t *lba) {
    while (bd->parent) {
        *lba += bd->start;
        bd = bd->parent;
    }
    return bd;
}

static struct cache_slot *cache_lookup(struct blockdev *disk, uint64_t lba) {
    struct cache_slot *s = &cache[(lba * 31 + (uint64_t)disk) % CACHE_SLOTS];
    return s->valid && s->disk == disk && s->lba == lba ? s : 0;
}

static void cache_store(struct blockdev *disk, uint64_t lba, const void *data) {
    struct cache_slot *s = &cache[(lba * 31 + (uint64_t)disk) % CACHE_SLOTS];
    s->disk = disk;
    s->lba = lba;
    s->valid = true;
    memcpy(s->data, data, 512);
}

int block_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf) {
    if (lba + count > bd->sectors) return -EIO;
    struct blockdev *disk = disk_of(bd, &lba);
    if (disk->sector_size != 512 || !cache) return disk->read(disk, lba, count, buf);

    uint8_t *out = buf;
    for (uint32_t i = 0; i < count;) {
        uint64_t f = spin_lock(&cache_lock);
        struct cache_slot *s = cache_lookup(disk, lba + i);
        if (s) {
            memcpy(out + i * 512, s->data, 512);
            spin_unlock(&cache_lock, f);
            i++;
            continue;
        }
        spin_unlock(&cache_lock, f);
        // read the run of uncached sectors in one request
        uint32_t run = 1;
        while (i + run < count && run < 128) {
            f = spin_lock(&cache_lock);
            bool hit = cache_lookup(disk, lba + i + run);
            spin_unlock(&cache_lock, f);
            if (hit) break;
            run++;
        }
        int err = disk->read(disk, lba + i, run, out + i * 512);
        if (err) return err;
        f = spin_lock(&cache_lock);
        for (uint32_t k = 0; k < run; k++) cache_store(disk, lba + i + k, out + (i + k) * 512);
        spin_unlock(&cache_lock, f);
        i += run;
    }
    return 0;
}

int block_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf) {
    if (lba + count > bd->sectors) return -EIO;
    struct blockdev *disk = disk_of(bd, &lba);
    if (!disk->write) return -EROFS;
    int err = disk->write(disk, lba, count, buf);
    if (err || disk->sector_size != 512 || !cache) return err;
    uint64_t f = spin_lock(&cache_lock);
    for (uint32_t k = 0; k < count; k++) cache_store(disk, lba + k, (const uint8_t *)buf + k * 512);
    spin_unlock(&cache_lock, f);
    return 0;
}

// --- partitions -----------------------------------------------------------------

int block_sync_all(void) {
    int err = 0;
    for (struct blockdev *b = devices; b; b = b->next)
        if (!b->parent && b->flush) {
            int e = b->flush(b, BLOCK_SYNC);
            if (e && !err) err = e;
        }
    return err;
}

void block_shutdown_all(bool power_off) {
    for (struct blockdev *b = devices; b; b = b->next)
        if (!b->parent && b->flush && b->flush(b, power_off ? BLOCK_POWER_OFF : BLOCK_RESTART))
            kprintf("block: %s did not confirm its cache was written\n", b->name);
}

struct __attribute__((packed)) gpt_header {
    char sig[8];
    uint32_t revision, header_size, header_crc, _r;
    uint64_t my_lba, alt_lba, first_usable, last_usable;
    uint8_t disk_guid[16];
    uint64_t entries_lba;
    uint32_t num_entries, entry_size, entries_crc;
};

struct __attribute__((packed)) gpt_entry {
    uint8_t type[16], unique[16];
    uint64_t first, last, attrs;
    uint16_t name[36];
};

static void add_partition(struct blockdev *disk, int n, uint64_t start, uint64_t count, const uint8_t *type,
                          int type_len) {
    if (!count || start + count > disk->sectors) return;
    struct blockdev *p = kzalloc(sizeof(*p));
    if (!p) return;
    snprintf(p->name, sizeof(p->name), "%sp%d", disk->name, n);
    p->sector_size = disk->sector_size;
    p->sectors = count;
    p->parent = disk;
    p->start = start;
    memcpy(p->type_guid, type, type_len);
    p->next = devices;
    devices = p;
    kprintf("block: %s: %lu MiB at sector %lu\n", p->name, count * p->sector_size >> 20, start);
}

static void scan_partitions(struct blockdev *disk) {
    if (disk->sector_size != 512) return;
    uint8_t *buf = kmalloc(4096);
    if (!buf) return;
    if (block_read(disk, 1, 1, buf) == 0 && !memcmp(buf, "EFI PART", 8)) {
        struct gpt_header h;
        memcpy(&h, buf, sizeof(h));
        int n = 0;
        uint32_t per_sector = 512 / h.entry_size;
        for (uint32_t i = 0; i < h.num_entries && i < 128; i++) {
            if (i % per_sector == 0 && block_read(disk, h.entries_lba + i / per_sector, 1, buf)) break;
            struct gpt_entry *e = (struct gpt_entry *)(buf + (i % per_sector) * h.entry_size);
            static const uint8_t zero[16];
            if (!memcmp(e->type, zero, 16)) continue;
            add_partition(disk, ++n, e->first, e->last - e->first + 1, e->type, 16);
        }
    } else if (block_read(disk, 0, 1, buf) == 0 && buf[510] == 0x55 && buf[511] == 0xAA) {
        for (int i = 0; i < 4; i++) {
            uint8_t *e = buf + 0x1BE + i * 16;
            uint8_t type = e[4];
            if (!type || type == 0xEE) continue; // empty, or a protective MBR
            uint32_t start, count;
            memcpy(&start, e + 8, 4);
            memcpy(&count, e + 12, 4);
            add_partition(disk, i + 1, start, count, &type, 1);
        }
    }
    kfree(buf);
}

// --- device nodes: /dev/<name>, byte-addressed reads and writes ---------------------

// Whole sectors move in runs of up to DEV_RUN bytes, so reading or writing a
// disk from start to end (clone, or a program copying an image) costs one
// driver request per run instead of one per sector, and a write of whole
// sectors does not read them first. Only a partial sector at either end is
// read, changed and written back.
#define DEV_RUN (64 * 1024)

static int64_t dev_rw(struct vnode *vn, void *buf, uint64_t len, uint64_t off, bool write) {
    struct blockdev *bd = vn->data;
    uint32_t ss = bd->sector_size;
    uint64_t total = bd->sectors * ss;
    if (off >= total) return 0;
    if (len > total - off) len = total - off;
    uint32_t run = DEV_RUN / ss ? DEV_RUN / ss : 1; // sectors per request
    uint8_t *tmp = kmalloc((uint64_t)run * ss);
    if (!tmp) return -ENOMEM;
    uint64_t done = 0;
    while (done < len) {
        uint64_t pos = off + done, lba = pos / ss, in = pos % ss;
        uint64_t chunk;
        int err;
        if (in == 0 && len - done >= ss) {
            uint64_t n = (len - done) / ss;
            if (n > run) n = run;
            chunk = n * ss;
            if (write) {
                memcpy(tmp, (const uint8_t *)buf + done, chunk);
                err = block_write(bd, lba, n, tmp);
            } else {
                err = block_read(bd, lba, n, tmp);
                if (!err) memcpy((uint8_t *)buf + done, tmp, chunk);
            }
        } else {
            chunk = ss - in;
            if (chunk > len - done) chunk = len - done;
            err = block_read(bd, lba, 1, tmp);
            if (!err && write) {
                memcpy(tmp + in, (const uint8_t *)buf + done, chunk);
                err = block_write(bd, lba, 1, tmp);
            } else if (!err) {
                memcpy((uint8_t *)buf + done, tmp + in, chunk);
            }
        }
        if (err) {
            kfree(tmp);
            return done ? (int64_t)done : err;
        }
        done += chunk;
    }
    kfree(tmp);
    return done;
}

static int64_t dev_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    return dev_rw(vn, buf, len, off, false);
}
static int64_t dev_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    return dev_rw(vn, (void *)buf, len, off, true);
}
static const struct vnode_ops blockdev_ops = {.read = dev_read, .write = dev_write};

static void make_node(struct blockdev *bd) {
    struct vnode *dev;
    if (vfs_lookup("/dev", 0, &dev)) return;
    struct vnode *vn = kzalloc(sizeof(*vn));
    if (!vn) return;
    vn->type = VBLK;
    vn->mode = 0660;
    vn->ino = vfs_next_ino();
    vn->size = bd->sectors * bd->sector_size;
    vn->ops = &blockdev_ops;
    vn->data = bd;
    ramfs_link(dev, bd->name, vn);
}

void block_register(struct blockdev *bd) {
    if (!cache) cache = kzalloc(sizeof(struct cache_slot) * CACHE_SLOTS);
    bd->next = devices;
    devices = bd;
    kprintf("block: %s: %lu MiB, %u-byte sectors\n", bd->name, bd->sectors * bd->sector_size >> 20,
            bd->sector_size);
    struct blockdev *before = devices;
    scan_partitions(bd);
    make_node(bd);
    for (struct blockdev *p = devices; p != before; p = p->next) make_node(p);
}
