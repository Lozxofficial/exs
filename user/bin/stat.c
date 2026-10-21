// stat path...: size, type, permissions and dates of files
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static const char *kind(mode_t m) {
    return S_ISDIR(m) ? "directory" : S_ISREG(m) ? "regular file" : S_ISCHR(m) ? "character device"
        : S_ISBLK(m) ? "block device" : S_ISFIFO(m) ? "fifo" : S_ISLNK(m) ? "symbolic link" : "other";
}

static void when(const char *label, time_t t) {
    char buf[32] = "-";
    if (t > 0) strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", localtime(&t));
    printf("%s: %s\n", label, buf);
}

int main(int argc, char **argv) {
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        struct stat st;
        if (stat(argv[i], &st) < 0) {
            fprintf(stderr, "stat: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        char perms[10];
        for (int b = 0; b < 9; b++) perms[b] = (st.st_mode >> (8 - b)) & 1 ? "rwxrwxrwx"[b] : '-';
        perms[9] = 0;
        printf("  File: %s\n  Size: %-12ld Blocks: %-8ld %s\n", argv[i], (long)st.st_size, (long)st.st_blocks,
               kind(st.st_mode));
        printf("Device: %-12lu Inode: %-9lu Links: %lu\n", (unsigned long)st.st_dev, (unsigned long)st.st_ino,
               (unsigned long)st.st_nlink);
        printf("Access: (%04o/%s)  Uid: %u  Gid: %u\n", (unsigned)(st.st_mode & 07777), perms,
               (unsigned)st.st_uid, (unsigned)st.st_gid);
        when("Modify", st.st_mtime);
        when("Change", st.st_ctime);
    }
    return rc;
}
