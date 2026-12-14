// lsblk [-f] [-l] [-d] [-b] [-n] [device...]: list the disks and their
// partitions as a tree, like Linux's lsblk: name, size, type and where each
// is mounted. -f shows the filesystem instead: its type, label and serial
// number (UUID), read from the boot sector.
//
// Disks are the block nodes in /dev; a partition is named after its disk
// with p and a number (sata1p1 on sata1). A device is named as its /dev node
// or just its name: sata1, /dev/nvme0.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_DEVS 64

struct dev {
    char name[64];
    unsigned long long size;
    int part;   // a partition, not a whole disk
    int parent; // the disk of a partition, or -1
    char mount[256];
    char fstype[16], label[16], uuid[16];
};

static struct dev devs[MAX_DEVS];
static int ndevs;

// Whether partition `part` is on disk `disk` (sata1p2 on sata1).
static int is_part_of(const char *part, const char *disk) {
    size_t n = strlen(disk);
    if (strncmp(part, disk, n) || part[n] != 'p' || !part[n + 1]) return 0;
    for (const char *c = part + n + 1; *c; c++)
        if (*c < '0' || *c > '9') return 0;
    return 1;
}

// Names in order, with numbers compared as numbers: sata1p2 before sata1p10.
static int name_cmp(const char *a, const char *b) {
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
            if (x != y) return x < y ? -1 : 1;
            continue;
        }
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        a++, b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

// The mount point of exactly this device, from /proc/mounts.
static void find_mount(struct dev *d) {
    d->mount[0] = 0;
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char s[128], p[256], t[32];
        int got = sscanf(line, "%127s %255s %31s", s, p, t);
        if (got < 2 || strcmp(s, d->name)) continue;
        snprintf(d->mount, sizeof(d->mount), "%s", p);
        if (got == 3 && !d->fstype[0]) snprintf(d->fstype, sizeof(d->fstype), "%s", t);
        break;
    }
    fclose(f);
}

// A FAT label, without the padding; "NO NAME" means none.
static void copy_label(char *out, const unsigned char *in) {
    int n = 11;
    while (n > 0 && in[n - 1] == ' ') n--;
    memcpy(out, in, n);
    out[n] = 0;
    if (!strcmp(out, "NO NAME")) out[0] = 0;
}

// The filesystem on a device, from its boot sector (FAT12/16/32).
static void probe_fs(struct dev *d) {
    char path[300];
    unsigned char b[512];
    snprintf(path, sizeof(path), "/dev/%s", d->name);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    ssize_t got = read(fd, b, sizeof(b));
    close(fd);
    if (got != (ssize_t)sizeof(b) || b[510] != 0x55 || b[511] != 0xAA) return;
    unsigned bps = b[11] | b[12] << 8;
    if (bps < 512 || bps > 4096 || (bps & (bps - 1)) || !b[13]) return; // not a FAT boot sector
    const unsigned char *serial, *label;
    if (!memcmp(b + 82, "FAT32", 5) && b[66] == 0x29) {
        serial = b + 67, label = b + 71;
    } else if (!memcmp(b + 54, "FAT", 3) && b[38] == 0x29) {
        serial = b + 39, label = b + 43;
    } else {
        return;
    }
    snprintf(d->fstype, sizeof(d->fstype), "vfat");
    copy_label(d->label, label);
    snprintf(d->uuid, sizeof(d->uuid), "%02X%02X-%02X%02X", serial[3], serial[2], serial[1], serial[0]);
}

static int load_devs(void) {
    DIR *dir = opendir("/dev");
    if (!dir) {
        fprintf(stderr, "lsblk: /dev: %s\n", strerror(errno));
        return -1;
    }
    struct dirent *e;
    while ((e = readdir(dir)) && ndevs < MAX_DEVS) {
        char path[300];
        struct stat st;
        snprintf(path, sizeof(path), "/dev/%s", e->d_name);
        if (stat(path, &st) || !S_ISBLK(st.st_mode)) continue;
        struct dev *d = &devs[ndevs++];
        memset(d, 0, sizeof(*d));
        snprintf(d->name, sizeof(d->name), "%s", e->d_name);
        d->size = (unsigned long long)st.st_size;
    }
    closedir(dir);
    for (int i = 1; i < ndevs; i++)
        for (int j = i; j > 0 && name_cmp(devs[j - 1].name, devs[j].name) > 0; j--) {
            struct dev t = devs[j];
            devs[j] = devs[j - 1];
            devs[j - 1] = t;
        }
    for (int i = 0; i < ndevs; i++) {
        devs[i].parent = -1;
        for (int j = 0; j < ndevs; j++)
            if (j != i && is_part_of(devs[i].name, devs[j].name)) {
                devs[i].part = 1;
                devs[i].parent = j;
            }
    }
    return 0;
}

// 64M, 1.5G, 512K: one decimal when it is not a whole number, as lsblk shows.
static void size_text(unsigned long long bytes, int raw, char *out, size_t len) {
    static const char units[] = "BKMGTP";
    if (raw) {
        snprintf(out, len, "%llu", bytes);
        return;
    }
    int u = 0;
    unsigned long long whole = bytes, scale = 1;
    while (whole >= 1024 && units[u + 1]) whole >>= 10, scale <<= 10, u++;
    unsigned long long tenths = (bytes - whole * scale) * 10 / scale;
    if (tenths)
        snprintf(out, len, "%llu.%llu%c", whole, tenths, units[u]);
    else
        snprintf(out, len, "%llu%c", whole, units[u]);
}

static int fs_cols, list_mode, raw_bytes;

// One row, without the spaces that pad empty columns at its end.
static void row(const char *name, const char *a, const char *b, const char *c, const char *mount) {
    char line[512];
    if (fs_cols)
        snprintf(line, sizeof(line), "%-14s %-6s %-11s %-9s %s", name, a, b, c, mount);
    else
        snprintf(line, sizeof(line), "%-14s %7s %-4s %s", name, a, b, mount);
    size_t n = strlen(line);
    while (n > 0 && line[n - 1] == ' ') line[--n] = 0;
    puts(line);
}

static void print_header(void) {
    if (fs_cols)
        row("NAME", "FSTYPE", "LABEL", "UUID", "MOUNTPOINT");
    else
        row("NAME", "SIZE", "TYPE", "", "MOUNTPOINT");
}

static void print_dev(const struct dev *d, const char *prefix) {
    char name[96];
    snprintf(name, sizeof(name), "%s%s", prefix, d->name);
    if (fs_cols) {
        row(name, d->fstype, d->label, d->uuid, d->mount);
    } else {
        char size[32];
        size_text(d->size, raw_bytes, size, sizeof(size));
        row(name, size, d->part ? "part" : "disk", "", d->mount);
    }
}

// A disk, then its partitions under it as a tree (|- and `- as lsblk -i draws them).
static void print_disk(int i, int disks_only) {
    print_dev(&devs[i], "");
    if (disks_only) return;
    int last = -1;
    for (int j = 0; j < ndevs; j++)
        if (devs[j].parent == i) last = j;
    for (int j = 0; j < ndevs; j++)
        if (devs[j].parent == i) print_dev(&devs[j], list_mode ? "" : j == last ? "`-" : "|-");
}

static int find_dev(const char *arg) {
    const char *name = !strncmp(arg, "/dev/", 5) ? arg + 5 : arg;
    for (int i = 0; i < ndevs; i++)
        if (!strcmp(devs[i].name, name)) return i;
    return -1;
}

static void usage(void) {
    fprintf(stderr, "usage: lsblk [-f] [-l] [-d] [-b] [-n] [device...]\n"
                    "lists the disks and their partitions, with size, type and mount point\n"
                    "  -f  show the filesystems: type, label and UUID\n"
                    "  -l  a plain list instead of a tree\n"
                    "  -d  only the disks, not their partitions\n"
                    "  -b  sizes in bytes\n"
                    "  -n  no header line\n");
}

int main(int argc, char **argv) {
    int disks_only = 0, no_header = 0, opt;
    while ((opt = getopt(argc, argv, "fldbnh")) != -1) {
        switch (opt) {
        case 'f': fs_cols = 1; break;
        case 'l': list_mode = 1; break;
        case 'd': disks_only = 1; break;
        case 'b': raw_bytes = 1; break;
        case 'n': no_header = 1; break;
        default: usage(); return opt == 'h' ? 0 : 2;
        }
    }
    if (load_devs()) return 1;
    for (int i = 0; i < ndevs; i++) {
        if (fs_cols) probe_fs(&devs[i]);
        find_mount(&devs[i]);
    }
    int status = 0;
    if (!no_header) print_header();
    if (optind == argc) {
        for (int i = 0; i < ndevs; i++)
            if (!devs[i].part) print_disk(i, disks_only);
        return 0;
    }
    for (int a = optind; a < argc; a++) {
        int i = find_dev(argv[a]);
        if (i < 0) {
            fprintf(stderr, "lsblk: %s: not a block device\n", argv[a]);
            status = 1;
            continue;
        }
        if (devs[i].part)
            print_dev(&devs[i], "");
        else
            print_disk(i, disks_only);
    }
    return status;
}
