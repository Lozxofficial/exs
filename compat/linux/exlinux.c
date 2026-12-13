// exlinux: runs a Linux program on exs, with the Linux system it came from.
//
// exs's kernel speaks Linux's system calls and loads Linux ELF programs
// itself, so a statically linked Linux program needs nothing. A dynamically
// linked one needs its ld.so and shared libraries, which live in a Linux
// root (a copy of a Linux system's /lib, /usr/lib...): exlinux points /lib64
// and /lib at that root, sets LD_LIBRARY_PATH and PATH to look there, finds
// the program in the root's bin directories, and starts it. Windows
// programs are handed to exwin.
//
//   exlinux [-r ROOT] program [arguments...]
//   exlinux --info program
//   exlinux --set-root ROOT      remember ROOT in /etc/exlinux/root
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROOT_FILE "/etc/exlinux/root"

static void usage(void) {
    fprintf(stderr,
            "usage: exlinux [-r ROOT] program [arguments...]\n"
            "       exlinux --info program\n"
            "       exlinux --set-root ROOT\n"
            "Runs a Linux program; ROOT is a Linux system's files (its lib64, lib, usr/lib)\n"
            "for dynamically linked programs. Without -r: $EXLINUX_ROOT, then " ROOT_FILE ".\n");
    exit(2);
}

enum kind { K_MISSING, K_UNKNOWN, K_STATIC, K_DYNAMIC, K_ELF32, K_OTHER_ARCH, K_SCRIPT, K_WINDOWS };

static enum kind classify(const char *path, char *interp, size_t max) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return K_MISSING;
    static uint8_t h[65536];
    ssize_t n = read(fd, h, sizeof(h));
    close(fd);
    interp[0] = 0;
    if (n >= 2 && h[0] == '#' && h[1] == '!') return K_SCRIPT;
    if (n >= 2 && h[0] == 'M' && h[1] == 'Z') return K_WINDOWS;
    if (n < 64 || memcmp(h, "\177ELF", 4)) return K_UNKNOWN;
    if (h[4] != 2) return K_ELF32;
    uint16_t machine = h[18] | h[19] << 8;
    if (machine != 62) return K_OTHER_ARCH;
    uint64_t phoff;
    memcpy(&phoff, h + 32, 8);
    uint16_t phentsize = h[54] | h[55] << 8, phnum = h[56] | h[57] << 8;
    for (int i = 0; i < phnum; i++) {
        uint64_t off = phoff + (uint64_t)i * phentsize;
        if (off + 56 > (uint64_t)n) break;
        uint32_t type;
        uint64_t o, sz;
        memcpy(&type, h + off, 4);
        memcpy(&o, h + off + 8, 8);
        memcpy(&sz, h + off + 32, 8);
        if (type == 3) { // PT_INTERP
            if (o + sz > (uint64_t)n || sz >= max) return K_DYNAMIC;
            memcpy(interp, h + o, sz);
            interp[sz] = 0;
            return K_DYNAMIC;
        }
    }
    return K_STATIC;
}

static const char *root_dir(const char *given) {
    if (given) return given;
    const char *e = getenv("EXLINUX_ROOT");
    if (e && *e) return e;
    static char buf[512];
    FILE *f = fopen(ROOT_FILE, "r");
    if (!f) return 0;
    if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
    fclose(f);
    buf[strcspn(buf, "\n")] = 0;
    return buf[0] ? buf : 0;
}

// /lib64 -> ROOT/lib64 (and /lib): replaces a link to another root, leaves a
// real directory alone
static int link_dir(const char *root, const char *name) {
    char target[600], link[64], cur[600];
    snprintf(target, sizeof(target), "%s/%s", root, name);
    snprintf(link, sizeof(link), "/%s", name);
    struct stat st;
    if (stat(target, &st) < 0 || !S_ISDIR(st.st_mode)) return 0; // the root has no such directory
    ssize_t n = readlink(link, cur, sizeof(cur) - 1);
    if (n >= 0) {
        cur[n] = 0;
        if (!strcmp(cur, target)) return 0;
        unlink(link);
    } else if (lstat(link, &st) == 0) {
        fprintf(stderr, "exlinux: %s is a directory of its own; leaving it as it is\n", link);
        return 0;
    }
    if (symlink(target, link) < 0) {
        fprintf(stderr, "exlinux: cannot link %s to %s: %s\n", link, target, strerror(errno));
        return -1;
    }
    return 0;
}

static void prepend_env(const char *var, const char *dirs) {
    const char *old = getenv(var);
    char *v = malloc(strlen(dirs) + (old ? strlen(old) : 0) + 2);
    if (!v) return;
    strcpy(v, dirs);
    if (old && *old) {
        strcat(v, ":");
        strcat(v, old);
    }
    setenv(var, v, 1);
    free(v);
}

// The program: a path as given, else the root's bin directories, else PATH
static const char *find_program(const char *name, const char *root, char *buf, size_t max) {
    if (strchr(name, '/')) return name;
    static const char *dirs[] = {"usr/local/bin", "usr/bin", "bin", "usr/sbin", "sbin", "usr/games"};
    for (size_t i = 0; root && i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(buf, max, "%s/%s/%s", root, dirs[i], name);
        if (access(buf, F_OK) == 0) return buf;
    }
    const char *path = getenv("PATH");
    char list[1024];
    snprintf(list, sizeof(list), "%s", path ? path : "/bin:/usr/bin");
    for (char *d = strtok(list, ":"); d; d = strtok(0, ":")) {
        snprintf(buf, max, "%s/%s", d, name);
        if (access(buf, F_OK) == 0) return buf;
    }
    return 0;
}

static int info(const char *prog, const char *root) {
    char buf[600], interp[256];
    const char *path = find_program(prog, root, buf, sizeof(buf));
    if (!path) {
        fprintf(stderr, "exlinux: %s: not found\n", prog);
        return 1;
    }
    switch (classify(path, interp, sizeof(interp))) {
    case K_STATIC: printf("%s: static Linux x86-64 program (runs as it is)\n", path); break;
    case K_DYNAMIC: printf("%s: dynamically linked Linux x86-64 program, interpreter %s\n", path, interp); break;
    case K_SCRIPT: printf("%s: script\n", path); break;
    case K_WINDOWS: printf("%s: Windows program (runs under exwin)\n", path); break;
    case K_ELF32: printf("%s: 32-bit Linux program (not supported)\n", path); return 1;
    case K_OTHER_ARCH: printf("%s: Linux program for another CPU (not supported)\n", path); return 1;
    case K_MISSING: fprintf(stderr, "exlinux: %s: %s\n", path, strerror(errno)); return 1;
    default: printf("%s: not a program exlinux knows\n", path); return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *given_root = 0;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-r") && i + 1 < argc) given_root = argv[++i];
        else if (!strcmp(argv[i], "--info") && i + 1 < argc) return info(argv[i + 1], root_dir(given_root));
        else if (!strcmp(argv[i], "--set-root") && i + 1 < argc) {
            mkdir("/etc/exlinux", 0755);
            FILE *f = fopen(ROOT_FILE, "w");
            if (!f || fprintf(f, "%s\n", argv[i + 1]) < 0 || fclose(f)) {
                fprintf(stderr, "exlinux: cannot write %s\n", ROOT_FILE);
                return 1;
            }
            printf("exlinux: Linux root is %s\n", argv[i + 1]);
            return 0;
        } else usage();
    }
    if (i >= argc) usage();
    const char *root = root_dir(given_root);
    if (root) {
        struct stat st;
        if (stat(root, &st) < 0 || !S_ISDIR(st.st_mode)) {
            fprintf(stderr, "exlinux: %s: not a directory\n", root);
            return 126;
        }
    }

    char buf[600], interp[256];
    const char *path = find_program(argv[i], root, buf, sizeof(buf));
    if (!path) {
        fprintf(stderr, "exlinux: %s: not found%s\n", argv[i], root ? "" : " (no Linux root: use -r ROOT)");
        return 127;
    }
    switch (classify(path, interp, sizeof(interp))) {
    case K_MISSING: fprintf(stderr, "exlinux: %s: %s\n", path, strerror(errno)); return 127;
    case K_ELF32: fprintf(stderr, "exlinux: %s: 32-bit Linux programs are not supported\n", path); return 126;
    case K_OTHER_ARCH: fprintf(stderr, "exlinux: %s: built for another CPU, not x86-64\n", path); return 126;
    case K_UNKNOWN: fprintf(stderr, "exlinux: %s: not a Linux program\n", path); return 126;
    case K_WINDOWS: {
        // exwin program args...: argv[i - 1] is free to hold "exwin"
        argv[i] = (char *)path;
        argv[i - 1] = "exwin";
        execv("/usr/bin/exwin", argv + i - 1);
        fprintf(stderr, "exlinux: %s is a Windows program and exwin is missing\n", path);
        return 126;
    }
    case K_DYNAMIC:
        if (!root && access(interp, F_OK) < 0) {
            fprintf(stderr, "exlinux: %s needs %s and its libraries: give the Linux root with -r ROOT\n", path,
                    interp);
            return 126;
        }
        break;
    default: break;
    }

    if (root) {
        if (link_dir(root, "lib64") < 0 || link_dir(root, "lib") < 0) return 126;
        char dirs[2400];
        snprintf(dirs, sizeof(dirs), "%s/lib/x86_64-linux-gnu:%s/usr/lib/x86_64-linux-gnu:%s/lib64:%s/usr/lib64:%s/lib:%s/usr/lib",
                 root, root, root, root, root, root);
        prepend_env("LD_LIBRARY_PATH", dirs);
        snprintf(dirs, sizeof(dirs), "%s/usr/local/bin:%s/usr/bin:%s/bin", root, root, root);
        prepend_env("PATH", dirs);
        setenv("EXLINUX_ROOT", root, 1);
    }
    argv[i] = (char *)path;
    execv(path, argv + i);
    fprintf(stderr, "exlinux: %s: %s\n", path, strerror(errno));
    return 126;
}
