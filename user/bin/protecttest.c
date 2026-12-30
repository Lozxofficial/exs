// protecttest: checks that the built-in apps in /apps can be read and run but
// not changed. Every call that would write to, cut short, remove, rename,
// replace or add something there must fail with EPERM and leave it as it was,
// while the same calls go on working outside /apps.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define APP "/apps/files"
#define TMP "/protecttest.tmp"

static int failures;

// System calls libc has no function for (Linux numbers).
#define SYS_fchmod 91
#define SYS_utimensat 280
#define AT_FDCWD (-100)
static int raw(long n, long a, long b, long c, long d) {
    long r;
#if defined(__aarch64__)
    register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c,
                  x3 __asm__("x3") = d;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    r = x0;
#else
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
#endif
    if (r < 0) {
        errno = (int)-r;
        return -1;
    }
    return (int)r;
}

// A call that must be refused: -1 with errno EPERM.
static void refused(const char *what, int r) {
    int e = errno;
    if (r >= 0) {
        printf("protecttest: FAILED: %s was allowed\n", what);
        failures++;
        if (r > 2) close(r); // an open() that should not have worked
    } else if (e != EPERM) {
        printf("protecttest: FAILED: %s: %s (expected: %s)\n", what, strerror(e), strerror(EPERM));
        failures++;
    }
}

static void works(const char *what, int ok) {
    if (ok) return;
    printf("protecttest: FAILED: %s: %s\n", what, strerror(errno));
    failures++;
}

// Size and a checksum of a file's bytes; false if it can't be read.
static int fingerprint(const char *path, long *size, unsigned long *sum) {
    static unsigned char buf[65536];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    *size = 0;
    *sum = 5381;
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < n; i++) *sum = *sum * 33 + buf[i];
        *size += n;
    }
    close(fd);
    return n == 0;
}

int main(void) {
    struct stat dir, app;
    long size, size_after;
    unsigned long sum, sum_after;
    works("stat /apps", stat("/apps", &dir) == 0 && S_ISDIR(dir.st_mode));
    works("stat " APP, stat(APP, &app) == 0 && S_ISREG(app.st_mode) && app.st_size > 0);
    works("/apps and its apps have no write permission", !(dir.st_mode & 0222) && !(app.st_mode & 0222));
    works("read " APP, fingerprint(APP, &size, &sum));

    // writing and cutting short
    refused("open for writing", open(APP, O_WRONLY));
    refused("open for reading and writing", open(APP, O_RDWR));
    refused("open for appending", open(APP, O_WRONLY | O_APPEND));
    refused("open with O_TRUNC", open(APP, O_RDONLY | O_TRUNC));
    refused("open with O_CREAT for writing", open(APP, O_WRONLY | O_CREAT | O_TRUNC, 0644));
    refused("truncate", truncate(APP, 0));
    refused("chmod of an app", chmod(APP, 0));
    refused("chmod of /apps", chmod("/apps", 0777));
    int app_fd = open(APP, O_RDONLY);
    works("open " APP " for reading", app_fd >= 0);
    refused("fchmod of an open app", raw(SYS_fchmod, app_fd, 0777, 0, 0));
    refused("futimens of an open app", raw(SYS_utimensat, app_fd, 0, 0, 0));
    refused("utimensat of an app", raw(SYS_utimensat, AT_FDCWD, (long)APP, 0, 0));
    if (app_fd >= 0) close(app_fd);

    // removing
    refused("unlink", unlink(APP));
    refused("unlink of the list", unlink("/apps/.list"));
    refused("rmdir of /apps", rmdir("/apps"));

    // renaming: out, within, the folder itself, and onto or into it
    refused("rename out of /apps", rename(APP, "/files-moved"));
    refused("rename within /apps", rename(APP, "/apps/files-renamed"));
    refused("rename of /apps", rename("/apps", "/apps-moved"));
    int fd = open(TMP, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    works("create a file outside /apps", fd >= 0 && write(fd, "x", 1) == 1);
    if (fd >= 0) close(fd);
    refused("rename onto an app", rename(TMP, APP));
    refused("rename into /apps", rename(TMP, "/apps/added"));

    // adding
    refused("create a file in /apps", open("/apps/added", O_WRONLY | O_CREAT, 0644));
    refused("mkdir in /apps", mkdir("/apps/added", 0755));

    // the same by relative paths
    works("chdir /apps", chdir("/apps") == 0);
    refused("unlink by a relative path", unlink("files"));
    refused("rename by relative paths", rename("files", "../files-moved"));
    refused("create by a relative path", open("added", O_WRONLY | O_CREAT, 0644));
    refused("rmdir of /apps from inside", rmdir("../apps"));
    works("chdir /", chdir("/") == 0);

    // nothing changed, and the app can still be read and run
    works("read " APP " again", fingerprint(APP, &size_after, &sum_after));
    works(APP " is unchanged", size_after == size && sum_after == sum && size == app.st_size);
    struct stat after;
    works(APP " keeps its permissions and date",
          stat(APP, &after) == 0 && after.st_mode == app.st_mode && after.st_mtime == app.st_mtime);
    works(APP " can be run", access(APP, X_OK) == 0);
    works("nothing was added", access("/apps/added", F_OK) < 0 && access("/files-moved", F_OK) < 0);

    // and outside /apps everything works as before
    works("chmod outside /apps", chmod(TMP, 0600) == 0);
    works("truncate outside /apps", truncate(TMP, 0) == 0);
    works("rename outside /apps", rename(TMP, TMP "2") == 0);
    works("unlink outside /apps", unlink(TMP "2") == 0);

    if (failures) {
        printf("protecttest: %d failed\n", failures);
        return 1;
    }
    printf("protecttest: all passed\n");
    return 0;
}
