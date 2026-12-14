// recover: get deleted files back.
//
//   recover list [-d] SOURCE                the deleted files on a FAT volume
//   recover undelete [-a] [-d] SOURCE DIR [NAME...]   restore them into DIR
//   recover carve [-F] [-t TYPES] SOURCE DIR     find files by their signatures
//
// SOURCE is a disk, a partition or an image file: sata1p1, /dev/nvme0,
// /mnt/usb/disk.img. recover only ever reads it, and refuses to write into a
// DIR that is on the disk being recovered, where the files written could land
// on the very clusters that still hold the deleted ones.
//
// undelete works like the classic FAT undelete tools: deleting a file on FAT
// marks its directory entry with 0xE5 and frees its clusters in the table, but
// the entry keeps the size and the first cluster, the long name stays in the
// slots before it, and the data stays on the disk until a new file is given
// those clusters. The data is read from the first cluster on through the
// clusters that are still free, which is where FAT puts a file's clusters.
//
// carve works like PhotoRec: it reads the raw disk sector by sector looking
// for the start of a known file type and works out where the file ends from
// its own structure (PNG chunks, JPEG segments, ELF headers, the ZIP central
// directory, ...). That finds files even when the filesystem is gone or was
// reformatted. -F looks only at free space on a FAT volume, so live files are
// not found again.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SECTOR 512
#define WIN_SIZE (256 * 1024)
#define MAX_DEPTH 24
#define MAX_LFN 20

// --- reading the source ---------------------------------------------------------------

static int src_fd = -1;
static unsigned long long src_size;
static const char *src_name;

static int read_at(unsigned long long off, void *buf, size_t len) {
    if (off >= src_size || len > src_size - off) return -1;
    if (lseek(src_fd, (off_t)off, SEEK_SET) < 0) return -1;
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(src_fd, (char *)buf + got, len - got);
        if (r <= 0) return -1;
        got += r;
    }
    return 0;
}

// A window over the source, so the file parsers can look at a few bytes at a
// time without a system call each.
static uint8_t *win;
static unsigned long long win_off;
static size_t win_len;

// Pointer to bytes [off, off+n) of the source (n <= 4096), or 0 past its end.
static const uint8_t *at(unsigned long long off, size_t n) {
    if (off + n > src_size) return 0;
    if (off >= win_off && off + n <= win_off + win_len) return win + (off - win_off);
    unsigned long long start = off & ~(unsigned long long)(SECTOR - 1);
    size_t len = src_size - start < WIN_SIZE ? src_size - start : WIN_SIZE;
    if (read_at(start, win, len)) {
        win_len = 0;
        return 0;
    }
    win_off = start, win_len = len;
    return win + (off - start);
}

static unsigned le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned long long le64(const uint8_t *p) { return le32(p) | (unsigned long long)le32(p + 4) << 32; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// --- disks, mounts and paths (as clone does it) -----------------------------------------

struct source {
    char path[256];
    const char *name; // the disk name, for a block device
    int is_disk;
};

// "nvme0" -> "/dev/nvme0" when there is such a device; anything else is a path.
static int resolve(const char *arg, struct source *s) {
    struct stat st;
    snprintf(s->path, sizeof(s->path), "%s", arg);
    if (!strchr(arg, '/')) {
        char dev[256];
        snprintf(dev, sizeof(dev), "/dev/%s", arg);
        if (!stat(dev, &st) && S_ISBLK(st.st_mode)) snprintf(s->path, sizeof(s->path), "%s", dev);
    }
    if (stat(s->path, &st)) return -1;
    s->is_disk = S_ISBLK(st.st_mode);
    const char *slash = strrchr(s->path, '/');
    s->name = slash ? slash + 1 : s->path;
    return 0;
}

// Whether partition `part` is on disk `disk` (sata1p2 on sata1).
static int is_part_of(const char *part, const char *disk) {
    size_t n = strlen(disk);
    return !strncmp(part, disk, n) && part[n] == 'p' && part[n + 1] >= '0' && part[n + 1] <= '9';
}

static int overlaps(const char *a, const char *b) {
    return !strcmp(a, b) || is_part_of(a, b) || is_part_of(b, a);
}

// The device a directory is stored on (the source of the longest mount point
// holding it, "" when it is in memory), found from the deepest part of the
// path that already exists, so nothing has to be created first.
static void device_of_dir(const char *path, char *dev, size_t len) {
    char dir[512], abs[4096]; // realpath() may fill up to PATH_MAX
    struct stat st;
    snprintf(dir, sizeof(dir), "%s", path);
    dev[0] = 0;
    while (stat(dir, &st)) {
        char *slash = strrchr(dir, '/');
        if (!slash) {
            snprintf(dir, sizeof(dir), ".");
            break;
        }
        *(slash == dir ? slash + 1 : slash) = 0;
    }
    if (!realpath(dir, abs)) return;
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return;
    char line[512];
    size_t best = 0;
    while (fgets(line, sizeof(line), f)) {
        char s[128], p[256];
        if (sscanf(line, "%127s %255s", s, p) != 2) continue;
        size_t n = strlen(p);
        int under = !strcmp(p, "/") || (!strncmp(abs, p, n) && (abs[n] == '/' || !abs[n]));
        if (under && n >= best) {
            best = n;
            snprintf(dev, len, "%s", s);
        }
    }
    fclose(f);
}

// Where a disk or partition is mounted, or 0.
static const char *mounted_at(const char *name) {
    static char where[256];
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    char line[512];
    const char *found = 0;
    while (!found && fgets(line, sizeof(line), f)) {
        char s[128], p[256];
        if (sscanf(line, "%127s %255s", s, p) == 2 && !strcmp(s, name)) {
            snprintf(where, sizeof(where), "%s", p);
            found = where;
        }
    }
    fclose(f);
    return found;
}

// Refuses an output directory on the disk being recovered.
static int check_output(const struct source *src, const char *dir) {
    char dev[128];
    device_of_dir(dir, dev, sizeof(dev));
    if (src->is_disk && dev[0] && overlaps(dev, src->name)) {
        fprintf(stderr,
                "recover: %s is on %s, the disk being recovered: writing there could overwrite the deleted\n"
                "files. Put the recovered files on another disk.\n",
                dir, dev);
        return -1;
    }
    return 0;
}

static int mkdirs(const char *path) {
    char p[512];
    snprintf(p, sizeof(p), "%s", path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(p, 0755) && errno != EEXIST) return -1;
        *s = '/';
    }
    if (mkdir(p, 0755) && errno != EEXIST) return -1;
    return 0;
}

static int write_all(int fd, const void *buf, size_t len) {
    size_t put = 0;
    while (put < len) {
        ssize_t w = write(fd, (const char *)buf + put, len - put);
        if (w <= 0) return -1;
        put += w;
    }
    return 0;
}

// Creates a new file at `want`, or at want.1, want.2, ... when that is taken.
// The name used is left in `out`.
static int create_new(const char *want, char *out, size_t len) {
    struct stat st;
    snprintf(out, len, "%s", want);
    for (int n = 1; !stat(out, &st) && n < 1000; n++) snprintf(out, len, "%s.%d", want, n);
    return open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

// `*` and `?` wildcards.
static int glob_match(const char *p, const char *s) {
    for (; *p; p++, s++) {
        if (*p == '*') {
            for (; *s; s++)
                if (glob_match(p + 1, s)) return 1;
            return glob_match(p + 1, s);
        }
        if (!*s || (*p != '?' && *p != *s)) return 0;
    }
    return !*s;
}

// --- the FAT volume -------------------------------------------------------------------

struct fat {
    unsigned long long base; // byte offset of the volume in the source
    int type;                // 16 or 32
    uint32_t cluster_bytes;
    unsigned long long fat_start, data_start, root16_start; // bytes from base
    uint32_t root16_bytes;
    uint32_t clusters, root_cluster;
    char label[12];
} vol;

static int looks_fat(const uint8_t *b) {
    unsigned bps = le16(b + 11), spc = b[13], nfats = b[16], reserved = le16(b + 14);
    unsigned fat16 = le16(b + 22);
    uint32_t fat32 = le32(b + 36);
    return b[510] == 0x55 && b[511] == 0xAA && bps == 512 && spc && !(spc & (spc - 1)) && nfats >= 1 &&
           nfats <= 2 && reserved && (fat16 || fat32) && (b[0] == 0xEB || b[0] == 0xE9);
}

static int open_fat(unsigned long long base) {
    uint8_t b[SECTOR];
    if (read_at(base, b, SECTOR) || !looks_fat(b)) return -1;
    unsigned spc = b[13], nfats = b[16], reserved = le16(b + 14), root_entries = le16(b + 17);
    uint32_t fat_sectors = le16(b + 22) ? le16(b + 22) : le32(b + 36);
    unsigned long long total = le16(b + 19) ? le16(b + 19) : le32(b + 32);
    vol.base = base;
    vol.cluster_bytes = spc * SECTOR;
    vol.fat_start = (unsigned long long)reserved * SECTOR;
    vol.root16_start = vol.fat_start + (unsigned long long)nfats * fat_sectors * SECTOR;
    vol.root16_bytes = (root_entries * 32 + SECTOR - 1) / SECTOR * SECTOR;
    vol.data_start = vol.root16_start + vol.root16_bytes;
    if (total * SECTOR <= vol.data_start) return -1;
    vol.clusters = (total * SECTOR - vol.data_start) / vol.cluster_bytes;
    if (vol.clusters < 4085) return -1; // FAT12
    vol.type = vol.clusters < 65525 ? 16 : 32;
    vol.root_cluster = vol.type == 32 ? le32(b + 44) : 0;
    memcpy(vol.label, b + (vol.type == 32 ? 71 : 43), 11);
    vol.label[11] = 0;
    for (int i = 10; i >= 0 && vol.label[i] == ' '; i--) vol.label[i] = 0;
    return 0;
}

// Finds the FAT volume: at the start of the source, or on one of its
// partitions (MBR or GPT), for a whole disk or a disk image. `part` picks a
// partition when there are several (0: the only one).
static int find_fat(int part) {
    if (!part && !open_fat(0)) return 0;
    unsigned long long starts[16];
    int n = 0;
    uint8_t b[SECTOR];
    if (!read_at(SECTOR, b, SECTOR) && !memcmp(b, "EFI PART", 8)) {
        unsigned long long lba = le64(b + 72);
        uint32_t count = le32(b + 80), size = le32(b + 84);
        if (size < 128 || size > SECTOR) count = 0;
        for (uint32_t i = 0; i < count && i < 128 && n < 16; i++) {
            uint8_t e[SECTOR];
            if (read_at(lba * SECTOR + (unsigned long long)i * size, e, size)) break;
            static const uint8_t zero[16];
            if (!memcmp(e, zero, 16)) continue;
            starts[n++] = le64(e + 32) * SECTOR;
        }
    } else if (!read_at(0, b, SECTOR) && b[510] == 0x55 && b[511] == 0xAA) {
        for (int i = 0; i < 4; i++) {
            const uint8_t *e = b + 0x1BE + i * 16;
            if (e[4] && e[4] != 0xEE) starts[n++] = (unsigned long long)le32(e + 8) * SECTOR;
        }
    }
    if (part) {
        if (part > n || open_fat(starts[part - 1])) {
            fprintf(stderr, "recover: %s has no FAT volume on partition %d\n", src_name, part);
            return -1;
        }
        return 0;
    }
    int fats = 0, which = 0;
    for (int i = 0; i < n; i++)
        if (!open_fat(starts[i])) fats++, which = i;
    if (fats == 1) {
        open_fat(starts[which]);
        printf("recover: using partition %d of %s\n", which + 1, src_name);
        return 0;
    }
    if (fats > 1)
        fprintf(stderr, "recover: %s has %d FAT partitions; pick one with -p N or name it (%sp1)\n", src_name,
                fats, src_name);
    else
        fprintf(stderr, "recover: %s holds no FAT volume (recover carve finds files on any disk)\n", src_name);
    return -1;
}

static int valid_cluster(uint32_t c) { return c >= 2 && c < vol.clusters + 2; }

static unsigned long long cluster_off(uint32_t c) {
    return vol.base + vol.data_start + (unsigned long long)(c - 2) * vol.cluster_bytes;
}

// The FAT entry for cluster c (0 = free), or ~0 when it cannot be read.
static uint32_t fat_entry(uint32_t c) {
    static uint8_t sec[SECTOR];
    static unsigned long long cached = ~0ULL;
    unsigned long long off = (unsigned long long)c * (vol.type == 32 ? 4 : 2);
    unsigned long long s = vol.base + vol.fat_start + off / SECTOR * SECTOR;
    if (s != cached) {
        if (read_at(s, sec, SECTOR)) return ~0u;
        cached = s;
    }
    return vol.type == 32 ? le32(sec + off % SECTOR) & 0x0FFFFFFF : le16(sec + off % SECTOR);
}

static int is_end(uint32_t v) { return v >= (vol.type == 32 ? 0x0FFFFFF8u : 0xFFF8u) || v < 2; }

// --- deleted files ----------------------------------------------------------------------

enum state { OK, EMPTY, PARTIAL, OVERWRITTEN, LOST };
static const char *state_text[] = {"ok", "ok", "partial", "overwritten", "lost"};

struct deleted {
    char path[384];
    unsigned long long size;
    uint32_t cluster;
    uint16_t mdate, mtime;
    int is_dir;
    enum state state;
};

static struct deleted *found;
static int nfound, capfound;

// The first cluster and size of each live file: a deleted entry with the
// same is what a rename or move left behind, not a deleted file.
struct live {
    uint32_t cluster, size;
};
static struct live *live;
static int nlive, caplive;

static void add_live(uint32_t c, uint32_t size) {
    if (nlive == caplive) {
        caplive = caplive ? caplive * 2 : 256;
        struct live *l = realloc(live, caplive * sizeof(*l));
        if (!l) return;
        live = l;
    }
    live[nlive].cluster = c;
    live[nlive++].size = size;
}

static int cmp_live(const void *a, const void *b) {
    const struct live *x = a, *y = b;
    if (x->cluster != y->cluster) return x->cluster < y->cluster ? -1 : 1;
    return x->size < y->size ? -1 : x->size > y->size;
}

static void drop_renamed(void) {
    qsort(live, nlive, sizeof(*live), cmp_live);
    int kept = 0;
    for (int i = 0; i < nfound; i++) {
        struct live key = {found[i].cluster, (uint32_t)found[i].size};
        if (found[i].state == OVERWRITTEN && nlive && bsearch(&key, live, nlive, sizeof(*live), cmp_live)) continue;
        found[kept++] = found[i];
    }
    nfound = kept;
}

// Whether the clusters of a deleted file are there to read: the first one
// must still be free, and so must enough clusters after it.
static enum state judge(const struct deleted *d) {
    if (d->is_dir) return valid_cluster(d->cluster) && !fat_entry(d->cluster) ? OK : OVERWRITTEN;
    if (!d->size) return EMPTY;
    if (!valid_cluster(d->cluster)) return LOST;
    if (fat_entry(d->cluster)) return OVERWRITTEN;
    unsigned long long need = (d->size + vol.cluster_bytes - 1) / vol.cluster_bytes;
    for (uint32_t c = d->cluster; need && valid_cluster(c); c++)
        if (!fat_entry(c)) need--;
    return need ? PARTIAL : OK;
}

// Reads a directory into memory: the FAT16 root, a live directory's chain,
// or the first cluster of a deleted one. Returns the number of entries.
static uint8_t *load_dir(uint32_t cluster, int deleted, int *entries) {
    size_t len = 0, cap = 0;
    uint8_t *buf = 0;
    if (!cluster) { // FAT16 root
        buf = malloc(vol.root16_bytes);
        if (!buf || read_at(vol.base + vol.root16_start, buf, vol.root16_bytes)) {
            free(buf);
            return 0;
        }
        *entries = vol.root16_bytes / 32;
        return buf;
    }
    for (uint32_t n = 0; valid_cluster(cluster) && n < 65536 * 32 / vol.cluster_bytes; n++) {
        if (len + vol.cluster_bytes > cap) {
            cap = cap ? cap * 2 : vol.cluster_bytes * 4;
            uint8_t *b = realloc(buf, cap);
            if (!b) break;
            buf = b;
        }
        if (read_at(cluster_off(cluster), buf + len, vol.cluster_bytes)) break;
        len += vol.cluster_bytes;
        if (deleted) break;
        uint32_t next = fat_entry(cluster);
        if (is_end(next)) break;
        cluster = next;
    }
    *entries = len / 32;
    return buf;
}

static uint8_t lfn_checksum(const uint8_t *shortname) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = ((sum & 1) << 7) + (sum >> 1) + shortname[i];
    return sum;
}

// "README  TXT" -> "README.TXT", or "readme.txt" when the entry's case bits
// say the name (0x08) or the extension (0x10) is in lower case, as Windows and
// mtools store short lower-case names without a long name.
static void short_name(const uint8_t *e, char first, char *out) {
    int n = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) {
        char c = i ? (char)e[i] : first;
        out[n++] = (e[12] & 0x08) && c >= 'A' && c <= 'Z' ? c + 32 : c;
    }
    if (e[8] != ' ') {
        out[n++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++)
            out[n++] = (e[12] & 0x10) && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : (char)e[i];
    }
    out[n] = 0;
}

static void add_found(const struct deleted *d) {
    if (nfound == capfound) {
        capfound = capfound ? capfound * 2 : 64;
        struct deleted *f = realloc(found, capfound * sizeof(*f));
        if (!f) return;
        found = f;
    }
    found[nfound] = *d;
    found[nfound].state = judge(d);
    nfound++;
}

// The directories looked at so far, by first cluster, to name and to skip
// the folders that -d finds.
struct seen {
    uint32_t cluster;
    char path[384];
};
static struct seen *seen;
static int nseen, capseen;

static const char *seen_path(uint32_t cluster) {
    for (int i = 0; i < nseen; i++)
        if (seen[i].cluster == cluster) return seen[i].path;
    return 0;
}

static void scan_dir(uint32_t cluster, const char *path, int deleted, int depth) {
    if (depth > MAX_DEPTH || (cluster && seen_path(cluster))) return;
    if (nseen == capseen) {
        capseen = capseen ? capseen * 2 : 64;
        struct seen *s = realloc(seen, capseen * sizeof(*s));
        if (!s) return;
        seen = s;
    }
    seen[nseen].cluster = cluster;
    snprintf(seen[nseen++].path, sizeof(seen[0].path), "%s", path);
    int entries = 0;
    uint8_t *buf = load_dir(cluster, deleted, &entries);
    if (!buf) return;
    const uint8_t *lfn[MAX_LFN];
    int nlfn = 0;
    for (int i = 0; i < entries; i++) {
        const uint8_t *e = buf + i * 32;
        if (e[0] == 0) break; // nothing was ever stored past here
        if (e[11] == 0x0F) {  // a piece of a long name
            if (e[0] != 0xE5 && (e[0] & 0x40)) nlfn = 0;
            if (nlfn < MAX_LFN) lfn[nlfn++] = e;
            continue;
        }
        int was_deleted = deleted || e[0] == 0xE5;
        int skip = (e[11] & 0x08) || e[0] == '.';
        char name[MAX_LFN * 13 + 1];
        // the long name, if its pieces belong to this entry: the checksum covers
        // the short name, whose first letter a deleted entry has lost
        int have_long = 0;
        uint8_t sn[11];
        memcpy(sn, e, 11);
        if (nlfn) {
            uint8_t want = lfn[nlfn - 1][13];
            if (e[0] != 0xE5) have_long = lfn_checksum(sn) == want;
            else
                for (int c = 0x20; c < 0x7F && !have_long; c++) {
                    sn[0] = c;
                    have_long = lfn_checksum(sn) == want;
                }
            for (int k = 1; k < nlfn; k++) have_long &= lfn[k][13] == want;
        }
        if (have_long) {
            int n = 0, done = 0;
            static const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
            for (int k = nlfn - 1; k >= 0 && !done; k--) // the first piece is the nearest
                for (int j = 0; j < 13; j++) {
                    unsigned ch = le16(lfn[k] + pos[j]);
                    if (!ch || ch == 0xFFFF) {
                        done = 1;
                        break;
                    }
                    name[n++] = ch < 0x80 ? (char)ch : '_';
                }
            name[n] = 0;
        } else {
            // a deleted short name's first letter is gone: _ stands in for it
            short_name(e, e[0] == 0xE5 ? '_' : (e[0] == 0x05 ? (char)0xE5 : (char)e[0]), name);
        }
        nlfn = 0;
        if (skip || !name[0]) continue;
        for (char *p = name; *p; p++)
            if (*p == '/') *p = '_';
        char full[384];
        snprintf(full, sizeof(full), "%s/%s", path, name);
        uint32_t first = (vol.type == 32 ? (uint32_t)le16(e + 20) << 16 : 0) | le16(e + 26);
        int is_dir = e[11] & 0x10;
        if (was_deleted) {
            struct deleted d = {.size = is_dir ? 0 : le32(e + 28), .cluster = first, .mdate = le16(e + 24),
                                .mtime = le16(e + 22), .is_dir = is_dir};
            snprintf(d.path, sizeof(d.path), "%s", full);
            add_found(&d);
            if (is_dir && valid_cluster(first) && !fat_entry(first)) scan_dir(first, full, 1, depth + 1);
        } else if (is_dir && valid_cluster(first)) {
            add_live(first, 0);
            scan_dir(first, full, 0, depth + 1);
        } else if (valid_cluster(first)) {
            add_live(first, le32(e + 28));
        }
    }
    free(buf);
}

// -d: deleted folders whose own entries were reused by newer files are no
// longer reachable from the root, but their clusters still start with the "."
// and ".." entries. Every free cluster is read to find them; each is named
// after its parent folder when that is known: /docs/lost-folder-1234.
static void find_lost_folders(void) {
    for (uint32_t c = 2; valid_cluster(c); c++) {
        if (fat_entry(c) || seen_path(c)) continue;
        const uint8_t *e = at(cluster_off(c), 64);
        if (!e || memcmp(e, ".          ", 11) || memcmp(e + 32, "..         ", 11) || !(e[11] & 0x10) ||
            !(e[43] & 0x10))
            continue;
        uint32_t self = (vol.type == 32 ? (uint32_t)le16(e + 20) << 16 : 0) | le16(e + 26);
        uint32_t up = (vol.type == 32 ? (uint32_t)le16(e + 52) << 16 : 0) | le16(e + 58);
        if (self != c) continue;
        if (vol.type == 32 && up == vol.root_cluster) up = 0;
        const char *parent = up ? seen_path(up) : "";
        char path[384];
        snprintf(path, sizeof(path), "%s/lost-folder-%u", parent ? parent : "", c);
        struct deleted d = {.cluster = c, .is_dir = 1};
        snprintf(d.path, sizeof(d.path), "%s", path);
        add_found(&d);
        scan_dir(c, path, 1, 1);
    }
}

static void scan_volume(int deep) {
    scan_dir(vol.type == 32 ? vol.root_cluster : 0, "", 0, 0);
    if (deep) find_lost_folders();
    drop_renamed();
}

static void describe_volume(void) {
    printf("recover: %s: FAT%d \"%s\", %u-byte clusters\n", src_name, vol.type, vol.label, vol.cluster_bytes);
    const char *m = mounted_at(src_name);
    if (m) printf("recover: %s is mounted at %s: files saved there now can overwrite deleted ones\n", src_name, m);
}

static int cmd_list(int deep) {
    describe_volume();
    scan_volume(deep);
    if (!nfound) {
        printf("no deleted files found%s\n", deep ? "" : " (recover list -d looks harder)");
        return 0;
    }
    printf("%-11s %10s  %-16s  %s\n", "STATE", "SIZE", "MODIFIED", "NAME");
    int good = 0;
    for (int i = 0; i < nfound; i++) {
        struct deleted *d = &found[i];
        char when[32] = "-";
        if (d->mdate)
            snprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d", 1980 + (d->mdate >> 9), (d->mdate >> 5) & 15,
                     d->mdate & 31, d->mtime >> 11, (d->mtime >> 5) & 63);
        char size[32];
        if (d->is_dir) snprintf(size, sizeof(size), "dir");
        else snprintf(size, sizeof(size), "%llu", d->size);
        printf("%-11s %10s  %-16s  %s%s\n", state_text[d->state], size, when, d->path, d->is_dir ? "/" : "");
        good += d->state <= EMPTY;
    }
    printf("%d deleted, %d can be recovered\n", nfound, good);
    return 0;
}

static int wanted(const struct deleted *d, char **names, int nnames) {
    if (!nnames) return 1;
    const char *base = strrchr(d->path, '/') + 1;
    for (int i = 0; i < nnames; i++) {
        const char *p = names[i];
        if (glob_match(p, base) || glob_match(p, d->path) || (p[0] != '/' && glob_match(p, d->path + 1))) return 1;
        // a directory recovers what was in it
        size_t n = strlen(p);
        const char *q = d->path + (p[0] != '/');
        if (!strncmp(q, p, n) && q[n] == '/') return 1;
    }
    return 0;
}

// Copies a deleted file's data out: from its first cluster on, through the
// clusters still free (force: from its first cluster on, whatever is there).
static int restore(const struct deleted *d, const char *out, int force, unsigned long long *wrote) {
    char where[640];
    int fd = create_new(out, where, sizeof(where));
    if (fd < 0) return -1;
    uint8_t *buf = malloc(vol.cluster_bytes);
    if (!buf) {
        close(fd);
        return -1;
    }
    unsigned long long left = d->size;
    int err = 0;
    for (uint32_t c = d->cluster; left && valid_cluster(c) && !err; c++) {
        if (!force && c != d->cluster && fat_entry(c)) continue; // another file's: skip it
        size_t n = left < vol.cluster_bytes ? left : vol.cluster_bytes;
        if (read_at(cluster_off(c), buf, vol.cluster_bytes) || write_all(fd, buf, n)) err = -1;
        left -= n;
    }
    free(buf);
    if (close(fd)) err = -1;
    *wrote = d->size - left;
    return err;
}

static int cmd_undelete(const char *dir, char **names, int nnames, int force, int deep) {
    describe_volume();
    scan_volume(deep);
    int restored = 0, skipped = 0, matched = 0, failed = 0;
    for (int i = 0; i < nfound; i++) {
        struct deleted *d = &found[i];
        if (!wanted(d, names, nnames)) continue;
        matched++;
        char out[640];
        snprintf(out, sizeof(out), "%s%s", dir, d->path);
        if (d->is_dir) {
            if (mkdirs(out)) fprintf(stderr, "recover: %s: %s\n", out, strerror(errno));
            continue;
        }
        if (d->state > EMPTY && !force) {
            printf("skipped   %s: %s\n", d->path,
                   d->state == OVERWRITTEN ? "a newer file has its clusters (-a recovers what is there)"
                   : d->state == PARTIAL   ? "some of its clusters are in use again (-a recovers what is there)"
                                           : "its directory entry has no clusters");
            skipped++;
            continue;
        }
        char parent[640];
        snprintf(parent, sizeof(parent), "%s", out);
        *strrchr(parent, '/') = 0;
        unsigned long long wrote = 0;
        if (mkdirs(parent) || restore(d, out, force, &wrote)) {
            fprintf(stderr, "recover: writing %s: %s\n", out, strerror(errno));
            failed++;
            continue;
        }
        printf("recovered %s (%llu bytes)\n", d->path, wrote);
        restored++;
    }
    if (!matched) {
        printf(nnames ? "recover: no deleted file matches\n" : "recover: no deleted files found\n");
        return 1;
    }
    printf("recover: %d recovered into %s", restored, dir);
    if (skipped) printf(", %d skipped", skipped);
    if (failed) printf(", %d failed", failed);
    printf("\n");
    return failed ? 1 : 0;
}

// --- carving --------------------------------------------------------------------------

static unsigned long long max_size = 256ULL << 20;

// A known sector at `off`: the start of a file of another type, or a run
// of zeros. Where a file without a length ends is decided by these.
static int boundary(unsigned long long off);

// The end of the file whose bytes from `start` hold `marker` (len n) somewhere,
// scanning until a boundary sector: the end of the last marker found, or 0.
static unsigned long long last_marker(unsigned long long start, const char *marker, size_t n) {
    unsigned long long end = 0;
    for (unsigned long long p = start; p - start < max_size; p++) {
        if (p % SECTOR == 0 && p != start && boundary(p)) break;
        const uint8_t *b = at(p, n);
        if (!b) break;
        if (!memcmp(b, marker, n)) end = p + n;
    }
    return end;
}

static unsigned long long png_len(unsigned long long s) {
    unsigned long long p = s + 8;
    for (int chunks = 0; chunks < 1 << 20; chunks++) {
        const uint8_t *b = at(p, 8);
        if (!b) return 0;
        uint32_t len = be32(b);
        for (int i = 4; i < 8; i++)
            if (!((b[i] | 0x20) >= 'a' && (b[i] | 0x20) <= 'z')) return 0;
        if (len > 0x7FFFFFFF) return 0;
        p += 12 + (unsigned long long)len;
        if (p - s > max_size) return 0;
        if (!memcmp(b + 4, "IEND", 4)) return p - s;
    }
    return 0;
}

static unsigned long long jpg_len(unsigned long long s) {
    unsigned long long p = s + 2;
    for (;;) {
        const uint8_t *b = at(p, 4);
        if (!b || b[0] != 0xFF || p - s > max_size) return 0;
        uint8_t m = b[1];
        if (m == 0xFF) { // fill byte
            p++;
            continue;
        }
        if (m == 0xD9) return p + 2 - s;
        if ((m >= 0xD0 && m <= 0xD7) || m == 0x01) {
            p += 2;
            continue;
        }
        p += 2 + (unsigned)(b[2] << 8 | b[3]);
        if (m != 0xDA) continue;
        // compressed data: runs to the next marker that is not a stuffed
        // 0xFF00 or a restart marker
        for (;;) {
            const uint8_t *c = at(p, 2);
            if (!c || p - s > max_size) return 0;
            if (c[0] == 0xFF && c[1] != 0 && !(c[1] >= 0xD0 && c[1] <= 0xD7)) break;
            p++;
        }
    }
}

static unsigned long long gif_sub_blocks(unsigned long long p, unsigned long long s) {
    for (;;) {
        const uint8_t *b = at(p, 1);
        if (!b || p - s > max_size) return 0;
        p += 1 + b[0];
        if (!b[0]) return p;
    }
}

static unsigned long long gif_len(unsigned long long s) {
    const uint8_t *h = at(s, 13);
    if (!h) return 0;
    unsigned long long p = s + 13;
    if (h[10] & 0x80) p += 3ULL << ((h[10] & 7) + 1);
    for (;;) {
        const uint8_t *b = at(p, 10);
        if (!b) return 0;
        if (b[0] == 0x3B) return p + 1 - s;
        if (b[0] == 0x21) p = gif_sub_blocks(p + 2, s);
        else if (b[0] == 0x2C) {
            p += 10;
            if (b[9] & 0x80) p += 3ULL << ((b[9] & 7) + 1);
            p = gif_sub_blocks(p + 1, s); // after the LZW code size
        } else
            return 0;
        if (!p) return 0;
    }
}

static unsigned long long bmp_len(unsigned long long s) {
    const uint8_t *b = at(s, 18);
    if (!b) return 0;
    uint32_t size = le32(b + 2), data = le32(b + 10), dib = le32(b + 14);
    if (le32(b + 6) || data < 26 || data >= size || size < 30) return 0;
    if (dib != 12 && dib != 40 && dib != 52 && dib != 56 && dib != 108 && dib != 124) return 0;
    return size;
}

static unsigned long long pdf_len(unsigned long long s) {
    unsigned long long end = last_marker(s, "%%EOF", 5);
    if (!end) return 0;
    for (int i = 0; i < 2; i++) { // the end of line after it
        const uint8_t *b = at(end, 1);
        if (b && (*b == '\r' || *b == '\n')) end++;
    }
    return end - s;
}

static unsigned long long zip_len(unsigned long long s) {
    // the end-of-central-directory record that points back at this start
    for (unsigned long long p = s + 4; p - s < max_size; p++) {
        const uint8_t *b = at(p, 22);
        if (!b) return 0;
        if (b[0] != 'P' || b[1] != 'K' || b[2] != 5 || b[3] != 6) continue;
        if (s + le32(b + 16) + le32(b + 12) == p) return p + 22 + le16(b + 20) - s;
    }
    return 0;
}

static unsigned long long elf_len(unsigned long long s) {
    const uint8_t *h = at(s, 64);
    if (!h || h[5] != 1) return 0; // little-endian only
    int is64 = h[4] == 2;
    if (!is64 && h[4] != 1) return 0;
    unsigned long long phoff = is64 ? le64(h + 32) : le32(h + 28), shoff = is64 ? le64(h + 40) : le32(h + 32);
    unsigned phent = le16(h + (is64 ? 54 : 42)), phnum = le16(h + (is64 ? 56 : 44));
    unsigned shent = le16(h + (is64 ? 58 : 46)), shnum = le16(h + (is64 ? 60 : 48));
    if ((phnum && phent < (is64 ? 56u : 32u)) || (shnum && shent < (is64 ? 64u : 40u))) return 0;
    if (phoff > max_size || shoff > max_size) return 0;
    unsigned long long end = is64 ? 64 : 52;
    if (phnum && phoff + (unsigned long long)phnum * phent > end) end = phoff + (unsigned long long)phnum * phent;
    if (shnum && shoff + (unsigned long long)shnum * shent > end) end = shoff + (unsigned long long)shnum * shent;
    for (unsigned i = 0; i < phnum; i++) {
        const uint8_t *p = at(s + phoff + (unsigned long long)i * phent, is64 ? 56 : 32);
        if (!p) return 0;
        unsigned long long off = is64 ? le64(p + 8) : le32(p + 4), len = is64 ? le64(p + 32) : le32(p + 16);
        if (off + len > end) end = off + len;
    }
    for (unsigned i = 0; i < shnum; i++) {
        const uint8_t *p = at(s + shoff + (unsigned long long)i * shent, is64 ? 64 : 40);
        if (!p) return 0;
        if (le32(p + 4) == 8) continue; // SHT_NOBITS (.bss) takes no room in the file
        unsigned long long off = is64 ? le64(p + 24) : le32(p + 16), len = is64 ? le64(p + 32) : le32(p + 20);
        if (off + len > end) end = off + len;
    }
    return end > max_size ? 0 : end;
}

static int tar_header(const uint8_t *b) {
    if (memcmp(b + 257, "ustar", 5)) return 0;
    unsigned sum = 0, want = 0;
    for (int i = 0; i < 512; i++) sum += i >= 148 && i < 156 ? ' ' : b[i];
    for (int i = 148; i < 156 && b[i] >= '0' && b[i] <= '7'; i++) want = want * 8 + (b[i] - '0');
    return sum == want;
}

static unsigned long long tar_len(unsigned long long s) {
    unsigned long long p = s;
    for (;;) {
        const uint8_t *b = at(p, SECTOR);
        if (!b || p - s > max_size) return 0;
        int zero = 1;
        for (int i = 0; i < SECTOR && zero; i++) zero = !b[i];
        if (zero) return p + 2 * SECTOR - s; // the two empty blocks at the end
        if (!tar_header(b)) return p - s;   // no end blocks: stop after the last file
        unsigned long long size = 0;
        for (int i = 124; i < 136 && b[i] >= '0' && b[i] <= '7'; i++) size = size * 8 + (b[i] - '0');
        p += SECTOR + (size + SECTOR - 1) / SECTOR * SECTOR;
    }
}

static unsigned long long riff_len(unsigned long long s) {
    const uint8_t *b = at(s, 12);
    if (!b) return 0;
    if (memcmp(b + 8, "WAVE", 4) && memcmp(b + 8, "AVI ", 4) && memcmp(b + 8, "WEBP", 4)) return 0;
    unsigned long long n = le32(b + 4) + 8ULL;
    return n + (n & 1);
}

static unsigned long long sqlite_len(unsigned long long s) {
    const uint8_t *b = at(s, 100);
    if (!b) return 0;
    unsigned page = b[16] << 8 | b[17];
    if (page == 1) page = 65536;
    if (page < 512 || (page & (page - 1))) return 0;
    return (unsigned long long)page * be32(b + 28);
}

struct type {
    const char *name, *ext;
    const char *magic;
    size_t magic_len, magic_at;
    unsigned long long (*len)(unsigned long long start);
    const char *what;
    int on;
    unsigned count;
};

static struct type types[] = {
    {"jpg", "jpg", "\xFF\xD8\xFF", 3, 0, jpg_len, "JPEG pictures", 1, 0},
    {"png", "png", "\x89PNG\r\n\x1A\n", 8, 0, png_len, "PNG pictures", 1, 0},
    {"gif", "gif", "GIF8", 4, 0, gif_len, "GIF pictures", 1, 0},
    {"bmp", "bmp", "BM", 2, 0, bmp_len, "BMP pictures", 1, 0},
    {"pdf", "pdf", "%PDF-", 5, 0, pdf_len, "PDF documents", 1, 0},
    {"zip", "zip", "PK\x03\x04", 4, 0, zip_len, "ZIP archives (and .jar, .docx, .odt)", 1, 0},
    {"elf", "elf", "\x7F" "ELF", 4, 0, elf_len, "ELF programs and libraries", 1, 0},
    {"tar", "tar", "ustar", 5, 257, tar_len, "tar archives", 1, 0},
    {"riff", "riff", "RIFF", 4, 0, riff_len, "WAV sound, AVI video, WebP pictures", 1, 0},
    {"sqlite", "sqlite", "SQLite format 3", 16, 0, sqlite_len, "SQLite databases", 1, 0},
};
#define NTYPES (sizeof(types) / sizeof(types[0]))

static struct type *type_at(unsigned long long off) {
    const uint8_t *b = at(off, SECTOR);
    if (!b) return 0;
    for (unsigned i = 0; i < NTYPES; i++) {
        struct type *t = &types[i];
        if (!memcmp(b + t->magic_at, t->magic, t->magic_len)) {
            if (t == &types[7] && !tar_header(b)) continue;
            return t;
        }
    }
    return 0;
}

static int boundary(unsigned long long off) {
    if (type_at(off)) return 1;
    const uint8_t *b = at(off, SECTOR);
    if (!b) return 1;
    for (int i = 0; i < SECTOR; i++)
        if (b[i]) return 0;
    return 1;
}

static int pick_types(const char *list) {
    for (unsigned i = 0; i < NTYPES; i++) types[i].on = 0;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", list);
    for (char *t = strtok(buf, ","); t; t = strtok(0, ",")) {
        if (!strcmp(t, "jpeg")) t = "jpg";
        unsigned i = 0;
        while (i < NTYPES && strcmp(types[i].name, t)) i++;
        if (i == NTYPES) {
            fprintf(stderr, "recover: unknown file type %s (recover -h lists them)\n", t);
            return -1;
        }
        types[i].on = 1;
    }
    return 0;
}

static unsigned long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int save_carved(const char *dir, unsigned long long start, unsigned long long len, const struct type *t,
                       char *name, size_t namelen) {
    char want[600];
    snprintf(want, sizeof(want), "%s/f%08llu.%s", dir, start / SECTOR, t->ext);
    int fd = create_new(want, name, namelen);
    if (fd < 0) return -1;
    static uint8_t buf[64 * 1024];
    int err = 0;
    for (unsigned long long done = 0; done < len && !err;) {
        size_t n = len - done < sizeof(buf) ? len - done : sizeof(buf);
        if (read_at(start + done, buf, n) || write_all(fd, buf, n)) err = -1;
        done += n;
    }
    if (close(fd)) err = -1;
    return err;
}

// With -F: whether a sector of the FAT volume is in a free cluster.
static int in_free_space(unsigned long long off) {
    if (off < vol.base + vol.data_start) return 0;
    unsigned long long c = (off - vol.base - vol.data_start) / vol.cluster_bytes + 2;
    return c < vol.clusters + 2ULL && !fat_entry((uint32_t)c);
}

static int cmd_carve(const char *dir, int free_only) {
    if (mkdirs(dir)) {
        fprintf(stderr, "recover: %s: %s\n", dir, strerror(errno));
        return 1;
    }
    unsigned long long start = 0, end = src_size;
    if (free_only) {
        start = vol.base + vol.data_start;
        end = cluster_off(vol.clusters + 2);
        if (end > src_size) end = src_size;
        printf("recover: looking at the free space of %s (FAT%d \"%s\")\n", src_name, vol.type, vol.label);
    }
    int tty = isatty(1), total = 0;
    unsigned long long t0 = now_ms(), shown = t0;
    for (unsigned long long p = start; p + SECTOR <= end;) {
        unsigned long long t = now_ms();
        if (t - shown >= (tty ? 250 : 5000)) {
            unsigned pct = (unsigned)((p - start) * 100 / (end - start));
            printf("%scarving %3u%%  %llu/%llu MiB  %d found%s", tty ? "\r" : "", pct, (p - start) >> 20,
                   (end - start) >> 20, total, tty ? "" : "\n");
            fflush(stdout);
            shown = t;
        }
        struct type *ty = free_only && !in_free_space(p) ? 0 : type_at(p);
        unsigned long long len = ty && ty->on ? ty->len(p) : 0;
        if (!len || len > max_size || p + len > src_size) {
            p += SECTOR;
            continue;
        }
        char name[640];
        if (save_carved(dir, p, len, ty, name, sizeof(name))) {
            fprintf(stderr, "%srecover: writing %s: %s\n", tty ? "\n" : "", name, strerror(errno));
            return 1;
        }
        if (tty) printf("\r%-60s\r", "");
        printf("found %-6s %10llu bytes at sector %llu -> %s\n", ty->name, len, p / SECTOR, name);
        ty->count++;
        total++;
        p += (len + SECTOR - 1) / SECTOR * SECTOR; // the next file starts after this one
    }
    if (tty) printf("\r%-60s\r", "");
    printf("recover: %d file%s carved into %s", total, total == 1 ? "" : "s", dir);
    const char *sep = ": ";
    for (unsigned i = 0; i < NTYPES; i++)
        if (types[i].count) {
            printf("%s%u %s", sep, types[i].count, types[i].name);
            sep = ", ";
        }
    printf("\n");
    return 0;
}

// --- main ------------------------------------------------------------------------------

static void usage(void) {
    fprintf(stderr,
            "usage: recover list [-d] [-p N] SOURCE\n"
            "       recover undelete [-a] [-d] [-p N] SOURCE DIR [NAME...]\n"
            "       recover carve [-F] [-t TYPES] [-m MiB] SOURCE DIR\n"
            "gets deleted files back from a disk, a partition or an image file (SOURCE),\n"
            "writing them into DIR on another disk; SOURCE is only ever read\n"
            "  list      the deleted files on a FAT volume, and whether each can be recovered\n"
            "  undelete  restores deleted files (all, or those NAMEs: a name, a path, a\n"
            "            directory or a pattern with * and ?) into DIR, keeping their folders\n"
            "    -a      also recover files whose clusters were reused, as they are now\n"
            "    -d      also look through free space for deleted folders whose names were\n"
            "            reused (slower: reads every free cluster)\n"
            "    -p N    the FAT volume on partition N of a disk image\n"
            "  carve     finds files by what they look like inside, even with no filesystem\n"
            "    -F      only in the free space of a FAT volume (skip the live files)\n"
            "    -t      the types to look for, comma separated (default all)\n"
            "    -m      the largest file to carve, in MiB (default 256)\n"
            "types:");
    for (unsigned i = 0; i < NTYPES; i++) fprintf(stderr, "%s %s", i ? "," : "", types[i].name);
    fprintf(stderr, "\n");
}

int main(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
        usage();
        return argc < 2 ? 2 : 0;
    }
    const char *cmd = argv[1];
    int is_list = !strcmp(cmd, "list"), is_undelete = !strcmp(cmd, "undelete"), is_carve = !strcmp(cmd, "carve");
    if (!is_list && !is_undelete && !is_carve) {
        fprintf(stderr, "recover: unknown command %s\n", cmd);
        usage();
        return 2;
    }
    int force = 0, part = 0, free_only = 0, deep = 0, opt;
    const char *type_list = 0;
    optind = 2;
    while ((opt = getopt(argc, argv, "adp:Ft:m:h")) != -1) {
        switch (opt) {
        case 'a': force = 1; break;
        case 'd': deep = 1; break;
        case 'p': part = atoi(optarg); break;
        case 'F': free_only = 1; break;
        case 't': type_list = optarg; break;
        case 'm': max_size = strtoull(optarg, 0, 10) << 20; break;
        default: usage(); return opt == 'h' ? 0 : 2;
        }
    }
    int need = is_list ? 1 : 2;
    if (argc - optind < need || (!is_undelete && argc - optind > need) || !max_size) {
        usage();
        return 2;
    }
    if (type_list && pick_types(type_list)) return 2;

    static struct source src; // src_name points into it
    if (resolve(argv[optind], &src)) {
        fprintf(stderr, "recover: %s: no such disk or file (clone -l lists the disks)\n", argv[optind]);
        return 1;
    }
    src_name = src.is_disk ? src.name : src.path;
    const char *dir = is_list ? 0 : argv[optind + 1];
    if (dir && check_output(&src, dir)) return 1;

    src_fd = open(src.path, O_RDONLY); // never anything else
    if (src_fd < 0) {
        fprintf(stderr, "recover: %s: %s\n", src.path, strerror(errno));
        return 1;
    }
    struct stat st;
    fstat(src_fd, &st);
    src_size = st.st_size;
    win = malloc(WIN_SIZE);
    if (!win) {
        fprintf(stderr, "recover: out of memory\n");
        return 1;
    }
    if (is_carve) {
        if (free_only && find_fat(part)) return 1;
        return cmd_carve(dir, free_only);
    }
    if (find_fat(part)) return 1;
    if (is_list) return cmd_list(deep);
    return cmd_undelete(dir, argv + optind + 2, argc - optind - 2, force, deep);
}
