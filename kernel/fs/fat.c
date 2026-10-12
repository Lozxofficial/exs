// FAT16/FAT32 filesystem with long file names, read and write.
//
// FAT is what UEFI boots from and what every other OS can read, so it is the
// first on-disk filesystem: files can be copied onto an exs disk from
// CachyOS or Windows and run directly.
//
// Vnodes are cached per (directory entry location) so a file always maps to
// the same vnode; they are never freed yet (the VFS has no reference counts).
#include "fs/vfs.h"
#include "dev/block.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "mm/mm.h"

#define ATTR_RO 0x01
#define ATTR_HIDDEN 0x02
#define ATTR_SYSTEM 0x04
#define ATTR_VOLUME 0x08
#define ATTR_DIR 0x10
#define ATTR_ARCHIVE 0x20
#define ATTR_LFN 0x0F

#define DIRENT_SIZE 32
#define FREE_CLUSTER 0
#define LFN_CHARS 13

struct __attribute__((packed)) bpb {
    uint8_t jmp[3];
    char oem[8];
    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t num_fats;
    uint16_t root_entries;
    uint16_t total_sectors16;
    uint8_t media;
    uint16_t fat_size16;
    uint16_t sectors_per_track, heads;
    uint32_t hidden_sectors, total_sectors32;
    // FAT32 extension
    uint32_t fat_size32;
    uint16_t ext_flags, version;
    uint32_t root_cluster;
};

struct __attribute__((packed)) dirent {
    char name[11];
    uint8_t attr, nt_reserved, ctime_tenth;
    uint16_t ctime, cdate, adate, cluster_hi, mtime, mdate, cluster_lo;
    uint32_t size;
};

struct __attribute__((packed)) lfn {
    uint8_t ord;
    uint16_t name1[5];
    uint8_t attr, type, checksum;
    uint16_t name2[6];
    uint16_t cluster;
    uint16_t name3[2];
};

struct fatfs {
    struct blockdev *bd;
    int type; // 16 or 32
    uint32_t spc;            // sectors per cluster
    uint32_t cluster_bytes;
    uint64_t fat_start;
    uint32_t fat_sectors, nfats;
    uint64_t root16_start; // FAT16 fixed root directory
    uint32_t root16_sectors;
    uint64_t data_start;
    uint32_t clusters;     // data clusters (numbered from 2)
    uint32_t root_cluster; // FAT32
    uint32_t alloc_hint;
    struct spinlock lock;
    struct fatnode *nodes; // vnode cache
    uint8_t *sector;       // scratch, guarded by lock
};

struct fatnode {
    struct vnode vn;
    struct fatfs *fs;
    uint32_t first_cluster; // 0 = empty file, or the FAT16 root
    bool is_root;
    // where the short directory entry lives (to update size and cluster)
    uint64_t ent_sector;
    uint32_t ent_offset;
    struct fatnode *next;
};

static const struct vnode_ops fat_file_ops, fat_dir_ops;

// --- clusters and the allocation table -------------------------------------------

static uint64_t cluster_sector(struct fatfs *fs, uint32_t c) { return fs->data_start + (uint64_t)(c - 2) * fs->spc; }

static uint32_t eoc(struct fatfs *fs) { return fs->type == 32 ? 0x0FFFFFF8 : 0xFFF8; }

static int fat_get(struct fatfs *fs, uint32_t c, uint32_t *next) {
    uint64_t off = (uint64_t)c * (fs->type == 32 ? 4 : 2);
    int err = block_read(fs->bd, fs->fat_start + off / 512, 1, fs->sector);
    if (err) return err;
    if (fs->type == 32) *next = *(uint32_t *)(fs->sector + off % 512) & 0x0FFFFFFF;
    else *next = *(uint16_t *)(fs->sector + off % 512);
    return 0;
}

static int fat_set(struct fatfs *fs, uint32_t c, uint32_t val) {
    uint64_t off = (uint64_t)c * (fs->type == 32 ? 4 : 2);
    for (uint32_t copy = 0; copy < fs->nfats; copy++) {
        uint64_t lba = fs->fat_start + (uint64_t)copy * fs->fat_sectors + off / 512;
        int err = block_read(fs->bd, lba, 1, fs->sector);
        if (err) return err;
        if (fs->type == 32) {
            uint32_t *e = (uint32_t *)(fs->sector + off % 512);
            *e = (*e & 0xF0000000) | (val & 0x0FFFFFFF);
        } else {
            *(uint16_t *)(fs->sector + off % 512) = val;
        }
        err = block_write(fs->bd, lba, 1, fs->sector);
        if (err) return err;
    }
    return 0;
}

static bool is_eoc(struct fatfs *fs, uint32_t c) { return c >= eoc(fs) || c < 2; }

static int zero_cluster(struct fatfs *fs, uint32_t c) {
    memset(fs->sector, 0, 512);
    for (uint32_t s = 0; s < fs->spc; s++) {
        int err = block_write(fs->bd, cluster_sector(fs, c) + s, 1, fs->sector);
        if (err) return err;
    }
    return 0;
}

// Allocates a zeroed cluster and links it after `prev` (if non-zero).
static int alloc_cluster(struct fatfs *fs, uint32_t prev, uint32_t *out) {
    for (uint32_t i = 0; i < fs->clusters; i++) {
        uint32_t c = 2 + (fs->alloc_hint + i) % fs->clusters;
        uint32_t v;
        int err = fat_get(fs, c, &v);
        if (err) return err;
        if (v != FREE_CLUSTER) continue;
        if ((err = fat_set(fs, c, 0x0FFFFFFF)) || (err = zero_cluster(fs, c))) return err;
        if (prev && (err = fat_set(fs, prev, c))) return err;
        fs->alloc_hint = c - 2 + 1;
        *out = c;
        return 0;
    }
    return -ENOSPC;
}

static int free_chain(struct fatfs *fs, uint32_t c) {
    while (!is_eoc(fs, c)) {
        uint32_t next;
        int err = fat_get(fs, c, &next);
        if (err) return err;
        if ((err = fat_set(fs, c, FREE_CLUSTER))) return err;
        c = next;
    }
    return 0;
}

// The cluster holding byte `off` of a chain; optionally extends the chain.
static int chain_seek(struct fatfs *fs, uint32_t *first, uint64_t off, bool extend, uint32_t *out) {
    uint32_t c = *first, prev = 0;
    if (!c) {
        if (!extend) return -EIO;
        int err = alloc_cluster(fs, 0, &c);
        if (err) return err;
        *first = c;
    }
    for (uint64_t n = off / fs->cluster_bytes; n; n--) {
        uint32_t next;
        int err = fat_get(fs, c, &next);
        if (err) return err;
        prev = c;
        if (is_eoc(fs, next)) {
            if (!extend) return -EIO;
            if ((err = alloc_cluster(fs, prev, &next))) return err;
        }
        c = next;
    }
    *out = c;
    return 0;
}

// --- directory entries ---------------------------------------------------------------

// Sector and offset of raw entry `index` in a directory; may extend the directory.
static int dir_slot(struct fatnode *dir, uint32_t index, bool extend, uint64_t *sector, uint32_t *offset) {
    struct fatfs *fs = dir->fs;
    uint64_t byte = (uint64_t)index * DIRENT_SIZE;
    if (dir->is_root && fs->type == 16) {
        if (byte >= (uint64_t)fs->root16_sectors * 512) return -ENOSPC;
        *sector = fs->root16_start + byte / 512;
    } else {
        uint32_t c;
        int err = chain_seek(fs, &dir->first_cluster, byte, extend, &c);
        if (err) return err;
        *sector = cluster_sector(fs, c) + (byte % fs->cluster_bytes) / 512;
    }
    *offset = byte % 512;
    return 0;
}

static int read_entry(struct fatnode *dir, uint32_t index, struct dirent *out, uint64_t *sector, uint32_t *offset) {
    uint64_t s;
    uint32_t o;
    int err = dir_slot(dir, index, false, &s, &o);
    if (err) return err;
    if ((err = block_read(dir->fs->bd, s, 1, dir->fs->sector))) return err;
    memcpy(out, dir->fs->sector + o, sizeof(*out));
    if (sector) *sector = s, *offset = o;
    return 0;
}

static int write_raw(struct fatfs *fs, uint64_t sector, uint32_t offset, const void *ent) {
    int err = block_read(fs->bd, sector, 1, fs->sector);
    if (err) return err;
    memcpy(fs->sector + offset, ent, DIRENT_SIZE);
    return block_write(fs->bd, sector, 1, fs->sector);
}

static uint8_t lfn_checksum(const char *shortname) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = ((sum & 1) << 7) + (sum >> 1) + (uint8_t)shortname[i];
    return sum;
}

static void short_to_name(const struct dirent *d, char *out) {
    int n = 0;
    for (int i = 0; i < 8 && d->name[i] != ' '; i++)
        out[n++] = (d->nt_reserved & 0x08) && d->name[i] >= 'A' && d->name[i] <= 'Z' ? d->name[i] + 32 : d->name[i];
    if (d->name[8] != ' ') {
        out[n++] = '.';
        for (int i = 8; i < 11 && d->name[i] != ' '; i++)
            out[n++] = (d->nt_reserved & 0x10) && d->name[i] >= 'A' && d->name[i] <= 'Z' ? d->name[i] + 32 : d->name[i];
    }
    out[n] = 0;
    if ((uint8_t)out[0] == 0x05) out[0] = (char)0xE5;
}

struct found {
    char name[NAME_MAX + 1];
    struct dirent ent;
    uint32_t first_index; // first raw slot (LFN entries included)
    uint32_t index;       // the short entry
    uint64_t sector;
    uint32_t offset;
};

// Walks the directory from raw slot *pos, returning the next real entry.
// Returns 1 when found, 0 at the end, negative on error.
static int next_entry(struct fatnode *dir, uint32_t *pos, struct found *f) {
    char lfn[NAME_MAX + 1];
    int have_lfn = 0;
    uint8_t lfn_sum = 0;
    uint32_t start = *pos;
    for (;; (*pos)++) {
        struct dirent d;
        int err = read_entry(dir, *pos, &d, &f->sector, &f->offset);
        if (err == -EIO || err == -ENOSPC) return 0; // past the end of the chain
        if (err) return err;
        uint8_t first = (uint8_t)d.name[0];
        if (first == 0x00) return 0;
        if (first == 0xE5) {
            have_lfn = 0;
            start = *pos + 1;
            continue;
        }
        if (d.attr == ATTR_LFN) {
            struct lfn *l = (struct lfn *)&d;
            int seq = l->ord & 0x1F;
            if (l->ord & 0x40) {
                memset(lfn, 0, sizeof(lfn));
                have_lfn = 1;
                lfn_sum = l->checksum;
                start = *pos;
            }
            if (!have_lfn || seq < 1 || seq * LFN_CHARS > NAME_MAX) {
                have_lfn = 0;
                continue;
            }
            uint16_t chars[LFN_CHARS];
            memcpy(chars, l->name1, 10);
            memcpy(chars + 5, l->name2, 12);
            memcpy(chars + 11, l->name3, 4);
            for (int i = 0; i < LFN_CHARS; i++) {
                uint16_t ch = chars[i];
                lfn[(seq - 1) * LFN_CHARS + i] = ch == 0xFFFF ? 0 : ch < 128 ? (char)ch : '?';
            }
            continue;
        }
        if (d.attr & ATTR_VOLUME) {
            have_lfn = 0;
            start = *pos + 1;
            continue;
        }
        if (have_lfn && lfn_sum == lfn_checksum(d.name)) memcpy(f->name, lfn, sizeof(lfn));
        else short_to_name(&d, f->name);
        f->ent = d;
        f->first_index = have_lfn ? start : *pos;
        f->index = *pos;
        (*pos)++;
        return 1;
    }
}

static bool name_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
        char y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y) return false;
    }
    return *a == *b;
}

static int find(struct fatnode *dir, const char *name, struct found *f) {
    uint32_t pos = 0;
    int r;
    while ((r = next_entry(dir, &pos, f)) > 0) {
        if (!strcmp(f->name, ".") || !strcmp(f->name, "..")) continue;
        if (name_eq(f->name, name)) return 1;
    }
    return r;
}

// --- vnodes --------------------------------------------------------------------------

static struct fatnode *get_node(struct fatfs *fs, struct fatnode *parent, const struct found *f) {
    for (struct fatnode *n = fs->nodes; n; n = n->next)
        if (!n->is_root && n->ent_sector == f->sector && n->ent_offset == f->offset) return n;
    struct fatnode *n = kzalloc(sizeof(*n));
    if (!n) return 0;
    n->fs = fs;
    n->first_cluster = ((uint32_t)f->ent.cluster_hi << 16) | f->ent.cluster_lo;
    n->ent_sector = f->sector;
    n->ent_offset = f->offset;
    bool dir = f->ent.attr & ATTR_DIR;
    n->vn.type = dir ? VDIR : VREG;
    n->vn.mode = (dir ? 0755 : 0644) & ~((f->ent.attr & ATTR_RO) ? 0222 : 0);
    n->vn.ino = vfs_next_ino();
    n->vn.size = dir ? 0 : f->ent.size;
    n->vn.ops = dir ? &fat_dir_ops : &fat_file_ops;
    n->vn.data = n;
    n->vn.parent = dir ? &parent->vn : 0;
    n->next = fs->nodes;
    fs->nodes = n;
    return n;
}

static int update_entry(struct fatnode *n) {
    struct fatfs *fs = n->fs;
    int err = block_read(fs->bd, n->ent_sector, 1, fs->sector);
    if (err) return err;
    struct dirent *d = (struct dirent *)(fs->sector + n->ent_offset);
    d->size = n->vn.type == VDIR ? 0 : (uint32_t)n->vn.size;
    d->cluster_lo = n->first_cluster & 0xFFFF;
    d->cluster_hi = n->first_cluster >> 16;
    d->attr |= ATTR_ARCHIVE;
    return block_write(fs->bd, n->ent_sector, 1, fs->sector);
}

// --- file operations ---------------------------------------------------------------------

static int64_t fat_read(struct vnode *vn, void *buf, uint64_t len, uint64_t off) {
    struct fatnode *n = vn->data;
    struct fatfs *fs = n->fs;
    if (off >= vn->size) return 0;
    if (len > vn->size - off) len = vn->size - off;
    uint64_t f = spin_lock(&fs->lock);
    uint64_t done = 0;
    uint32_t c;
    int err = chain_seek(fs, &n->first_cluster, off, false, &c);
    while (!err && done < len) {
        uint64_t pos = off + done;
        uint64_t in_cluster = pos % fs->cluster_bytes;
        uint64_t lba = cluster_sector(fs, c) + in_cluster / 512;
        uint64_t in_sector = pos % 512;
        uint64_t chunk = 512 - in_sector;
        if (chunk > len - done) chunk = len - done;
        if (in_sector == 0 && chunk == 512) {
            // read as many whole sectors as are left in this cluster at once
            uint64_t secs = (fs->cluster_bytes - in_cluster) / 512;
            if (secs > (len - done) / 512) secs = (len - done) / 512;
            err = block_read(fs->bd, lba, secs, (uint8_t *)buf + done);
            chunk = secs * 512;
        } else {
            err = block_read(fs->bd, lba, 1, fs->sector);
            if (!err) memcpy((uint8_t *)buf + done, fs->sector + in_sector, chunk);
        }
        done += chunk;
        if (!err && done < len && (off + done) % fs->cluster_bytes == 0) {
            uint32_t next;
            err = fat_get(fs, c, &next);
            if (!err && is_eoc(fs, next)) err = -EIO;
            c = next;
        }
    }
    spin_unlock(&fs->lock, f);
    return err && !done ? err : (int64_t)done;
}

static int64_t fat_write(struct vnode *vn, const void *buf, uint64_t len, uint64_t off) {
    struct fatnode *n = vn->data;
    struct fatfs *fs = n->fs;
    if (off + len > 0xFFFFFFFFULL) return -EFBIG;
    uint64_t f = spin_lock(&fs->lock);
    uint64_t done = 0;
    int err = 0;
    // a write past the end fills the gap with zeros: extend the chain first
    while (!err && done < len) {
        uint64_t pos = off + done;
        uint32_t c;
        err = chain_seek(fs, &n->first_cluster, pos, true, &c);
        if (err) break;
        uint64_t lba = cluster_sector(fs, c) + (pos % fs->cluster_bytes) / 512;
        uint64_t in_sector = pos % 512;
        uint64_t chunk = 512 - in_sector;
        if (chunk > len - done) chunk = len - done;
        if (chunk < 512) err = block_read(fs->bd, lba, 1, fs->sector);
        if (!err) {
            memcpy(fs->sector + in_sector, (const uint8_t *)buf + done, chunk);
            err = block_write(fs->bd, lba, 1, fs->sector);
        }
        if (!err) done += chunk;
    }
    if (off + done > vn->size) vn->size = off + done;
    int uerr = update_entry(n);
    spin_unlock(&fs->lock, f);
    if (!err) err = uerr;
    return err && !done ? err : (int64_t)done;
}

static int fat_truncate(struct vnode *vn, uint64_t size) {
    struct fatnode *n = vn->data;
    struct fatfs *fs = n->fs;
    if (size > vn->size) {
        // grow by writing zeros at the end
        static const uint8_t zeros[512];
        while (vn->size < size) {
            uint64_t chunk = size - vn->size < 512 ? size - vn->size : 512;
            int64_t r = fat_write(vn, zeros, chunk, vn->size);
            if (r < 0) return r;
        }
        return 0;
    }
    uint64_t f = spin_lock(&fs->lock);
    int err = 0;
    if (size == 0) {
        err = free_chain(fs, n->first_cluster);
        n->first_cluster = 0;
    } else {
        uint32_t last;
        err = chain_seek(fs, &n->first_cluster, size - 1, false, &last);
        uint32_t rest;
        if (!err) err = fat_get(fs, last, &rest);
        if (!err && !is_eoc(fs, rest)) {
            err = fat_set(fs, last, 0x0FFFFFFF);
            if (!err) err = free_chain(fs, rest);
        }
    }
    if (!err) {
        vn->size = size;
        err = update_entry(n);
    }
    spin_unlock(&fs->lock, f);
    return err;
}

// --- directory operations ---------------------------------------------------------------------

static struct vnode *fat_lookup(struct vnode *dirvn, const char *name) {
    struct fatnode *dir = dirvn->data;
    struct found fd;
    uint64_t f = spin_lock(&dir->fs->lock);
    struct fatnode *n = find(dir, name, &fd) > 0 ? get_node(dir->fs, dir, &fd) : 0;
    spin_unlock(&dir->fs->lock, f);
    return n ? &n->vn : 0;
}

static int fat_readdir(struct vnode *dirvn, uint64_t index, char *name, struct vnode **out) {
    struct fatnode *dir = dirvn->data;
    struct found fd;
    uint64_t f = spin_lock(&dir->fs->lock);
    uint32_t pos = 0;
    int r;
    uint64_t seen = 0;
    while ((r = next_entry(dir, &pos, &fd)) > 0) {
        if (!strcmp(fd.name, ".") || !strcmp(fd.name, "..")) continue;
        if (seen++ == index) break;
    }
    struct fatnode *n = r > 0 ? get_node(dir->fs, dir, &fd) : 0;
    spin_unlock(&dir->fs->lock, f);
    if (!n) return -1;
    memcpy(name, fd.name, strlen(fd.name) + 1);
    *out = &n->vn;
    return 0;
}

static bool valid_83_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr("!#$%&'()-@^_`{}~", c));
}

// Builds the 8.3 short name. Returns true if the long name fits it exactly
// (then no LFN entries are needed).
static bool make_short(const char *name, char out[11], int seq) {
    memset(out, ' ', 11);
    const char *dot = 0;
    for (const char *p = name; *p; p++)
        if (*p == '.') dot = p;
    if (dot == name) dot = 0;
    bool exact = seq == 0;
    int n = 0;
    for (const char *p = name; *p && p != dot; p++) {
        char c = *p >= 'a' && *p <= 'z' ? *p - 32 : *p;
        if (c != *p) exact = false; // lower case needs an LFN to be preserved
        if (!valid_83_char(c)) {
            exact = false;
            if (c == ' ' || c == '.') continue;
            c = '_';
        }
        if (n < 8) out[n++] = c;
        else exact = false;
    }
    if (dot) {
        int e = 0;
        for (const char *p = dot + 1; *p; p++) {
            char c = *p >= 'a' && *p <= 'z' ? *p - 32 : *p;
            if (c != *p || !valid_83_char(c)) exact = false;
            if (!valid_83_char(c)) c = '_';
            if (e < 3) out[8 + e++] = c;
            else exact = false;
        }
    }
    if (seq) { // NAME~N
        char tail[8];
        int t = snprintf(tail, sizeof(tail), "~%d", seq);
        int base = n < 8 - t ? n : 8 - t;
        memcpy(out + base, tail, t);
    }
    return exact;
}

static int add_entry(struct fatnode *dir, const char *name, uint8_t attr, uint32_t cluster, struct found *out) {
    struct fatfs *fs = dir->fs;
    char shortname[11];
    bool exact = make_short(name, shortname, 0);
    if (!exact) {
        // pick a free NAME~N
        for (int seq = 1;; seq++) {
            if (seq > 999) return -EEXIST;
            make_short(name, shortname, seq);
            uint32_t pos = 0;
            struct found fd;
            bool clash = false;
            int r;
            while ((r = next_entry(dir, &pos, &fd)) > 0)
                if (!memcmp(fd.ent.name, shortname, 11)) clash = true;
            if (r < 0) return r;
            if (!clash) break;
        }
    }
    int nlfn = exact ? 0 : (int)((strlen(name) + LFN_CHARS - 1) / LFN_CHARS);
    int need = nlfn + 1;

    // find `need` consecutive free slots (0xE5 or past the end marker)
    uint32_t run_start = 0, run = 0;
    for (uint32_t i = 0;; i++) {
        uint64_t s;
        uint32_t o;
        int err = dir_slot(dir, i, true, &s, &o);
        if (err) return err;
        if ((err = block_read(fs->bd, s, 1, fs->sector))) return err;
        uint8_t first = fs->sector[o];
        if (first == 0x00 || first == 0xE5) {
            if (!run) run_start = i;
            if (++run == (uint32_t)need) break;
        } else {
            run = 0;
        }
    }

    uint8_t sum = lfn_checksum(shortname);
    for (int k = 0; k < nlfn; k++) {
        int seq = nlfn - k; // entries are stored last-part first
        struct lfn l = {0};
        l.ord = seq | (k == 0 ? 0x40 : 0);
        l.attr = ATTR_LFN;
        l.checksum = sum;
        uint16_t chars[LFN_CHARS];
        size_t len = strlen(name);
        for (int i = 0; i < LFN_CHARS; i++) {
            size_t at = (seq - 1) * LFN_CHARS + i;
            chars[i] = at < len ? (uint8_t)name[at] : at == len ? 0 : 0xFFFF;
        }
        memcpy(l.name1, chars, 10);
        memcpy(l.name2, chars + 5, 12);
        memcpy(l.name3, chars + 11, 4);
        uint64_t s;
        uint32_t o;
        int err = dir_slot(dir, run_start + k, false, &s, &o);
        if (!err) err = write_raw(fs, s, o, &l);
        if (err) return err;
    }
    struct dirent d = {0};
    memcpy(d.name, shortname, 11);
    d.attr = attr;
    d.cluster_lo = cluster & 0xFFFF;
    d.cluster_hi = cluster >> 16;
    d.mdate = d.cdate = d.adate = ((2026 - 1980) << 9) | (1 << 5) | 1; // no real-time clock yet
    uint64_t s;
    uint32_t o;
    int err = dir_slot(dir, run_start + nlfn, false, &s, &o);
    if (!err) err = write_raw(fs, s, o, &d);
    if (err) return err;
    memcpy(out->name, name, strlen(name) + 1);
    out->ent = d;
    out->sector = s;
    out->offset = o;
    return 0;
}

static struct vnode *fat_create(struct vnode *dirvn, const char *name, enum vtype type) {
    struct fatnode *dir = dirvn->data;
    struct fatfs *fs = dir->fs;
    if (type != VREG && type != VDIR) return ERR_PTR(-EINVAL);
    if (!strcmp(name, ".") || !strcmp(name, "..")) return ERR_PTR(-EEXIST);
    uint64_t f = spin_lock(&fs->lock);
    struct found fd;
    int err = find(dir, name, &fd);
    if (err > 0) err = -EEXIST;
    uint32_t cluster = 0;
    if (!err && type == VDIR) {
        err = alloc_cluster(fs, 0, &cluster);
        if (!err) {
            // "." and ".." entries
            struct dirent dots[2] = {0};
            memset(dots[0].name, ' ', 11);
            memset(dots[1].name, ' ', 11);
            dots[0].name[0] = '.';
            dots[1].name[0] = dots[1].name[1] = '.';
            dots[0].attr = dots[1].attr = ATTR_DIR;
            dots[0].cluster_lo = cluster & 0xFFFF, dots[0].cluster_hi = cluster >> 16;
            uint32_t up = dir->is_root ? 0 : dir->first_cluster;
            dots[1].cluster_lo = up & 0xFFFF, dots[1].cluster_hi = up >> 16;
            err = write_raw(fs, cluster_sector(fs, cluster), 0, &dots[0]);
            if (!err) err = write_raw(fs, cluster_sector(fs, cluster), 32, &dots[1]);
        }
    }
    if (!err) err = add_entry(dir, name, type == VDIR ? ATTR_DIR : ATTR_ARCHIVE, cluster, &fd);
    struct fatnode *n = err ? 0 : get_node(fs, dir, &fd);
    if (err && cluster) free_chain(fs, cluster);
    spin_unlock(&fs->lock, f);
    if (err) return ERR_PTR(err);
    return n ? &n->vn : ERR_PTR(-ENOMEM);
}

static int fat_unlink(struct vnode *dirvn, const char *name) {
    struct fatnode *dir = dirvn->data;
    struct fatfs *fs = dir->fs;
    uint64_t f = spin_lock(&fs->lock);
    struct found fd;
    int err = find(dir, name, &fd);
    if (err == 0) err = -ENOENT;
    if (err > 0) {
        err = 0;
        uint32_t cluster = ((uint32_t)fd.ent.cluster_hi << 16) | fd.ent.cluster_lo;
        if (fd.ent.attr & ATTR_DIR) {
            struct fatnode tmp = {.fs = fs, .first_cluster = cluster};
            uint32_t pos = 0;
            struct found inner;
            int r;
            while ((r = next_entry(&tmp, &pos, &inner)) > 0)
                if (strcmp(inner.name, ".") && strcmp(inner.name, "..")) {
                    err = -ENOTEMPTY;
                    break;
                }
        }
        for (uint32_t i = fd.first_index; !err && i <= fd.index; i++) {
            uint64_t s;
            uint32_t o;
            err = dir_slot(dir, i, false, &s, &o);
            if (!err) err = block_read(fs->bd, s, 1, fs->sector);
            if (!err) {
                fs->sector[o] = 0xE5;
                err = block_write(fs->bd, s, 1, fs->sector);
            }
        }
        if (!err) err = free_chain(fs, cluster);
        // forget the cached vnode so the slot can be reused by a new file
        for (struct fatnode **pp = &fs->nodes; *pp; pp = &(*pp)->next)
            if ((*pp)->ent_sector == fd.sector && (*pp)->ent_offset == fd.offset) {
                (*pp)->ent_sector = ~0ULL; // detached; open files keep a harmless stale node
                break;
            }
    }
    spin_unlock(&fs->lock, f);
    return err;
}

static const struct vnode_ops fat_file_ops = {.read = fat_read, .write = fat_write, .truncate = fat_truncate};
static const struct vnode_ops fat_dir_ops = {
    .lookup = fat_lookup, .readdir = fat_readdir, .create = fat_create, .unlink = fat_unlink};

// --- mounting -------------------------------------------------------------------------------

struct vnode *fat_mount(struct blockdev *bd) {
    if (bd->sector_size != 512) return ERR_PTR(-EINVAL);
    uint8_t *buf = kmalloc(512);
    if (!buf) return ERR_PTR(-ENOMEM);
    int err = block_read(bd, 0, 1, buf);
    struct bpb b;
    memcpy(&b, buf, sizeof(b));
    bool sig = buf[510] == 0x55 && buf[511] == 0xAA;
    kfree(buf);
    if (err) return ERR_PTR(err);
    if (!sig || b.bytes_per_sector != 512 || !b.sectors_per_cluster || !b.num_fats || !b.reserved_sectors)
        return ERR_PTR(-EINVAL);

    struct fatfs *fs = kzalloc(sizeof(*fs));
    if (!fs) return ERR_PTR(-ENOMEM);
    fs->bd = bd;
    fs->spc = b.sectors_per_cluster;
    fs->cluster_bytes = fs->spc * 512;
    fs->nfats = b.num_fats;
    fs->fat_sectors = b.fat_size16 ? b.fat_size16 : b.fat_size32;
    fs->fat_start = b.reserved_sectors;
    fs->root16_start = fs->fat_start + (uint64_t)fs->nfats * fs->fat_sectors;
    fs->root16_sectors = (b.root_entries * DIRENT_SIZE + 511) / 512;
    fs->data_start = fs->root16_start + fs->root16_sectors;
    uint64_t total = b.total_sectors16 ? b.total_sectors16 : b.total_sectors32;
    if (total > bd->sectors || fs->data_start >= total) {
        kfree(fs);
        return ERR_PTR(-EINVAL);
    }
    fs->clusters = (total - fs->data_start) / fs->spc;
    if (fs->clusters < 4085) { // FAT12: floppies; not worth supporting
        kfree(fs);
        return ERR_PTR(-EINVAL);
    }
    fs->type = fs->clusters < 65525 ? 16 : 32;
    fs->root_cluster = fs->type == 32 ? b.root_cluster : 0;
    fs->sector = kmalloc(512);

    struct fatnode *root = kzalloc(sizeof(*root));
    root->fs = fs;
    root->is_root = true;
    root->first_cluster = fs->root_cluster;
    root->ent_sector = ~0ULL;
    root->vn.type = VDIR;
    root->vn.mode = 0755;
    root->vn.ino = vfs_next_ino();
    root->vn.ops = &fat_dir_ops;
    root->vn.data = root;
    kprintf("fat: %s: FAT%d, %u-byte clusters, %lu MiB\n", bd->name, fs->type, fs->cluster_bytes,
            (uint64_t)fs->clusters * fs->cluster_bytes >> 20);
    return &root->vn;
}
