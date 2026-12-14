// clone [-y] [-v] source target: copy a whole disk or partition onto another,
// block for block, with progress. Either side can also be an image file, to
// save a disk to a file or put one back. clone -l lists the disks.
//
// A disk is named as its /dev node or just its name: sata1, /dev/nvme0p1.
// Before writing to a disk clone checks that it is not the source, does not
// overlap it, is not mounted and is large enough, then asks for "yes".
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BUF_SIZE (1024 * 1024)

struct side {
    char path[256];
    const char *name; // the disk name, for a block device
    int is_disk;
    int exists;
    unsigned long long size;
};

static unsigned long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// "nvme0" -> "/dev/nvme0" when there is such a device; anything else is a path.
static void resolve(const char *arg, struct side *s) {
    struct stat st;
    snprintf(s->path, sizeof(s->path), "%s", arg);
    if (!strchr(arg, '/')) {
        char dev[256];
        snprintf(dev, sizeof(dev), "/dev/%s", arg);
        if (!stat(dev, &st) && S_ISBLK(st.st_mode)) snprintf(s->path, sizeof(s->path), "%s", dev);
    }
    s->exists = !stat(s->path, &st);
    s->is_disk = s->exists && S_ISBLK(st.st_mode);
    s->size = s->exists ? (unsigned long long)st.st_size : 0;
    const char *slash = strrchr(s->path, '/');
    s->name = slash ? slash + 1 : s->path;
}

// Whether partition `part` is on disk `disk` (sata1p2 on sata1).
static int is_part_of(const char *part, const char *disk) {
    size_t n = strlen(disk);
    return !strncmp(part, disk, n) && part[n] == 'p' && part[n + 1] >= '0' && part[n + 1] <= '9';
}

static int overlaps(const char *a, const char *b) {
    return !strcmp(a, b) || is_part_of(a, b) || is_part_of(b, a);
}

// Where a disk, or a partition on it, is mounted, or 0.
static const char *mounted_at(const char *name, char *src, size_t srclen) {
    static char where[256];
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    char line[512];
    const char *found = 0;
    while (!found && fgets(line, sizeof(line), f)) {
        char s[128], p[256];
        if (sscanf(line, "%127s %255s", s, p) != 2) continue;
        if (overlaps(s, name)) {
            snprintf(where, sizeof(where), "%s", p);
            snprintf(src, srclen, "%s", s);
            found = where;
        }
    }
    fclose(f);
    return found;
}

// The device a file path is stored on: the source of the longest mount
// point that holds it ("" when it is in memory).
static void device_of_file(const char *path, char *dev, size_t len) {
    char abs[512], dir[512];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *(slash == dir ? slash + 1 : slash) = 0;
    else snprintf(dir, sizeof(dir), ".");
    dev[0] = 0;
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

static void size_text(unsigned long long bytes, char *out, size_t len) {
    if (bytes >= 10ULL << 30)
        snprintf(out, len, "%llu GiB", bytes >> 30);
    else if (bytes >= 1ULL << 20)
        snprintf(out, len, "%llu MiB", bytes >> 20);
    else
        snprintf(out, len, "%llu KiB", (bytes + 1023) >> 10);
}

static int list_disks(void) {
    DIR *d = opendir("/dev");
    if (!d) {
        fprintf(stderr, "clone: /dev: %s\n", strerror(errno));
        return 1;
    }
    char names[64][64];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 64) {
        char path[300];
        struct stat st;
        snprintf(path, sizeof(path), "/dev/%s", e->d_name);
        if (stat(path, &st) || !S_ISBLK(st.st_mode)) continue;
        snprintf(names[n++], sizeof(names[0]), "%s", e->d_name);
    }
    closedir(d);
    // sorted, so each disk's partitions follow it
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
            char t[64];
            memcpy(t, names[j], sizeof(t));
            memcpy(names[j], names[j - 1], sizeof(t));
            memcpy(names[j - 1], t, sizeof(t));
        }
    printf("%-12s %10s  %s\n", "DEVICE", "SIZE", "MOUNTED");
    for (int i = 0; i < n; i++) {
        char path[300], size[32], src[128];
        struct stat st;
        snprintf(path, sizeof(path), "/dev/%s", names[i]);
        if (stat(path, &st)) continue;
        size_text(st.st_size, size, sizeof(size));
        // only this device's own mount, not one of its partitions'
        const char *at = mounted_at(names[i], src, sizeof(src));
        printf("%-12s %10s  %s\n", names[i], size, at && !strcmp(src, names[i]) ? at : "");
    }
    return 0;
}

static void progress(const char *what, unsigned long long done, unsigned long long total, unsigned long long start,
                     int tty, int last) {
    unsigned long long ms = now_ms() - start;
    unsigned long long rate = ms ? done * 10 / 1048576 * 1000 / ms : 0; // tenths of a MiB/s
    unsigned pct = total ? (unsigned)(done * 100 / total) : 100;
    int shift = total >= 1048576 ? 20 : 10; // MiB, or KiB for a small file
    printf("%s%s %3u%%  %llu/%llu %s  %llu.%llu MiB/s%s", tty ? "\r" : "", what, pct, done >> shift, total >> shift,
           shift == 20 ? "MiB" : "KiB", rate / 10, rate % 10, tty && !last ? "" : "\n");
    fflush(stdout);
}

static int full_read(int fd, char *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r < 0) return -1;
        if (r == 0) break;
        got += r;
    }
    return (int)got;
}

static int full_write(int fd, const char *buf, size_t len) {
    size_t put = 0;
    while (put < len) {
        ssize_t w = write(fd, buf + put, len - put);
        if (w <= 0) return -1;
        put += w;
    }
    return 0;
}

static void usage(void) {
    fprintf(stderr, "usage: clone [-y] [-v] source target\n"
                    "       clone -l\n"
                    "copies a disk or partition (or an image file) onto another, block for block\n"
                    "  -y  do not ask before overwriting the target\n"
                    "  -v  read both back afterwards and compare them\n"
                    "  -l  list the disks and partitions\n");
}

int main(int argc, char **argv) {
    int yes = 0, verify = 0, opt;
    while ((opt = getopt(argc, argv, "yvlh")) != -1) {
        switch (opt) {
        case 'y': yes = 1; break;
        case 'v': verify = 1; break;
        case 'l': return list_disks();
        default: usage(); return opt == 'h' ? 0 : 2;
        }
    }
    if (argc - optind != 2) {
        usage();
        return 2;
    }
    struct side src, dst;
    resolve(argv[optind], &src);
    resolve(argv[optind + 1], &dst);

    if (!src.exists) {
        fprintf(stderr, "clone: %s: no such disk or file (clone -l lists the disks)\n", argv[optind]);
        return 1;
    }
    if (!strcmp(src.path, dst.path) || (src.is_disk && dst.is_disk && !strcmp(src.name, dst.name))) {
        fprintf(stderr, "clone: %s and %s are the same\n", argv[optind], argv[optind + 1]);
        return 1;
    }
    if (src.is_disk && dst.is_disk && overlaps(src.name, dst.name)) {
        int dst_inside = is_part_of(dst.name, src.name);
        fprintf(stderr, "clone: %s is a partition of %s\n", dst_inside ? dst.name : src.name,
                dst_inside ? src.name : dst.name);
        return 1;
    }
    char msrc[128];
    const char *at;
    if (src.is_disk && !dst.is_disk) {
        device_of_file(dst.path, msrc, sizeof(msrc));
        if (msrc[0] && overlaps(msrc, src.name)) {
            fprintf(stderr, "clone: %s is on %s itself; put the image on another disk\n", dst.path, src.name);
            return 1;
        }
    }
    if (dst.is_disk && (at = mounted_at(dst.name, msrc, sizeof(msrc)))) {
        fprintf(stderr, "clone: %s is mounted at %s; cloning over it would corrupt it\n", msrc, at);
        return 1;
    }
    if (dst.is_disk && dst.size < src.size) {
        char a[32], b[32];
        size_text(src.size, a, sizeof(a));
        size_text(dst.size, b, sizeof(b));
        fprintf(stderr, "clone: %s (%s) is too small for %s (%s)\n", dst.name, b, src.name, a);
        return 1;
    }

    char total_text[32];
    size_text(src.size, total_text, sizeof(total_text));
    if (!yes && (dst.is_disk || dst.exists)) {
        char dsize[32];
        size_text(dst.size, dsize, sizeof(dsize));
        printf("clone: copy %s (%s) onto %s.\n", src.path, total_text, dst.path);
        printf("Everything on %s (%s) will be overwritten. Type yes to continue: ", dst.path, dsize);
        fflush(stdout);
        char answer[32];
        if (!fgets(answer, sizeof(answer), stdin)) answer[0] = 0;
        if (!isatty(0)) printf("%s", answer[0] ? answer : "\n"); // show what a pipe answered
        if (strcmp(answer, "yes\n") && strcmp(answer, "yes")) {
            printf("clone: cancelled, nothing was written\n");
            return 1;
        }
    }

    int in = open(src.path, O_RDONLY);
    if (in < 0) {
        fprintf(stderr, "clone: %s: %s\n", src.path, strerror(errno));
        return 1;
    }
    int out = open(dst.path, dst.is_disk ? O_WRONLY : O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        fprintf(stderr, "clone: %s: %s\n", dst.path, strerror(errno));
        return 1;
    }
    char *buf = malloc(BUF_SIZE), *buf2 = verify ? malloc(BUF_SIZE) : 0;
    if (!buf || (verify && !buf2)) {
        fprintf(stderr, "clone: out of memory\n");
        return 1;
    }

    int tty = isatty(1);
    unsigned long long done = 0, start = now_ms(), shown = start;
    while (done < src.size) {
        size_t want = src.size - done < BUF_SIZE ? src.size - done : BUF_SIZE;
        int got = full_read(in, buf, want);
        if (got <= 0) {
            fprintf(stderr, "\nclone: reading %s at byte %llu: %s\n", src.path, done,
                    got < 0 ? strerror(errno) : "unexpected end");
            return 1;
        }
        if (full_write(out, buf, got) < 0) {
            fprintf(stderr, "\nclone: writing %s at byte %llu: %s\n", dst.path, done, strerror(errno));
            return 1;
        }
        done += got;
        unsigned long long t = now_ms();
        if (tty && t - shown >= 250) {
            progress("copying", done, src.size, start, 1, 0);
            shown = t;
        } else if (!tty && t - shown >= 5000) { // logs and pipes get a line now and then
            progress("copying", done, src.size, start, 0, 0);
            shown = t;
        }
    }
    progress("copied ", done, src.size, start, tty, 1);
    close(out);

    if (verify) {
        int a = open(src.path, O_RDONLY), b = open(dst.path, O_RDONLY);
        if (a < 0 || b < 0) {
            fprintf(stderr, "clone: cannot reopen for verifying: %s\n", strerror(errno));
            return 1;
        }
        unsigned long long checked = 0, vstart = now_ms();
        shown = vstart;
        while (checked < src.size) {
            size_t want = src.size - checked < BUF_SIZE ? src.size - checked : BUF_SIZE;
            int ga = full_read(a, buf, want), gb = full_read(b, buf2, want);
            if (ga != (int)want || gb != (int)want) {
                fprintf(stderr, "\nclone: verify: cannot read at byte %llu\n", checked);
                return 1;
            }
            if (memcmp(buf, buf2, want)) {
                size_t i = 0;
                while (buf[i] == buf2[i]) i++;
                fprintf(stderr, "\nclone: verify FAILED: %s differs from %s at byte %llu\n", dst.path, src.path,
                        checked + i);
                return 1;
            }
            checked += want;
            unsigned long long t = now_ms();
            if (tty && t - shown >= 250) {
                progress("verifying", checked, src.size, vstart, 1, 0);
                shown = t;
            }
        }
        if (tty) printf("\r%-60s\r", "");
        printf("clone: verified, %s matches %s\n", dst.path, src.path);
    }
    if (dst.is_disk && !strchr(dst.name, 'p'))
        printf("clone: reboot to use the partitions on %s\n", dst.name);
    return 0;
}
