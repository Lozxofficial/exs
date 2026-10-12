#include "ulib.h"

char **environ;
int errno;
static const char *progname = "?";

int main(int argc, char **argv);

void __ulib_start(uint64_t *sp) {
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    environ = argv + argc + 1;
    if (argc > 0) {
        progname = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    }
    exit(main(argc, argv));
}

// --- syscalls ---------------------------------------------------------------------

static inline int64_t sc(int64_t n, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f) {
    register int64_t r10 __asm__("r10") = d;
    register int64_t r8 __asm__("r8") = e;
    register int64_t r9 __asm__("r9") = f;
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}
#define SC0(n) sc(n, 0, 0, 0, 0, 0, 0)
#define SC1(n, a) sc(n, (int64_t)(a), 0, 0, 0, 0, 0)
#define SC2(n, a, b) sc(n, (int64_t)(a), (int64_t)(b), 0, 0, 0, 0)
#define SC3(n, a, b, c) sc(n, (int64_t)(a), (int64_t)(b), (int64_t)(c), 0, 0, 0)

static int64_t ret(int64_t r) {
    if (r < 0 && r > -4096) {
        errno = (int)-r;
        return -1;
    }
    return r;
}

ssize_t read(int fd, void *buf, size_t n) { return ret(SC3(0, fd, buf, n)); }
ssize_t write(int fd, const void *buf, size_t n) { return ret(SC3(1, fd, buf, n)); }
int open(const char *path, int flags, ...) { return ret(SC3(2, path, flags, 0644)); }
int close(int fd) { return ret(SC1(3, fd)); }
int stat(const char *path, struct stat *st) { return ret(SC2(4, path, st)); }
int fstat(int fd, struct stat *st) { return ret(SC2(5, fd, st)); }
int64_t lseek(int fd, int64_t off, int whence) { return ret(SC3(8, fd, off, whence)); }
int dup2(int oldfd, int newfd) { return ret(SC2(33, oldfd, newfd)); }
int ioctl(int fd, unsigned long req, void *arg) { return ret(SC3(16, fd, req, arg)); }
int tcgetattr(int fd, struct termios *t) { return ioctl(fd, TCGETS, t); }
int tcsetattr(int fd, int when, const struct termios *t) { return ioctl(fd, TCSETS + when, (void *)t); }
pid_t fork(void) { return ret(SC0(57)); }
int execve(const char *path, char *const argv[], char *const envp[]) { return ret(SC3(59, path, argv, envp)); }
pid_t waitpid(pid_t pid, int *status, int options) { return ret(sc(61, pid, (int64_t)status, options, 0, 0, 0)); }
_Noreturn void _exit(int code) {
    SC1(231, code);
    for (;;) {
    }
}
_Noreturn void exit(int code) { _exit(code); }
pid_t getpid(void) { return SC0(39); }
pid_t getppid(void) { return SC0(110); }
int chdir(const char *path) { return ret(SC1(80, path)); }
char *getcwd(char *buf, size_t size) { return ret(SC2(79, buf, size)) < 0 ? 0 : buf; }
int mkdir(const char *path, int mode) { return ret(SC2(83, path, mode)); }
int unlink(const char *path) { return ret(SC1(87, path)); }
int uname(struct utsname *u) { return ret(SC1(63, u)); }
int sysinfo(struct sysinfo *si) { return ret(SC1(99, si)); }
int getdents64(int fd, void *buf, size_t n) { return ret(SC3(217, fd, buf, n)); }
int proclist(struct procinfo *buf, int max) { return ret(SC2(1000, buf, max)); }
unsigned sleep(unsigned seconds) {
    int64_t ts[2] = {seconds, 0};
    SC2(35, ts, 0);
    return 0;
}

void *sbrk(intptr_t inc) {
    static uint64_t cur;
    if (!cur) cur = SC1(12, 0);
    uint64_t old = cur;
    uint64_t got = SC1(12, cur + inc);
    if (got != cur + inc) {
        errno = ENOMEM;
        return (void *)-1;
    }
    cur = got;
    return (void *)old;
}

// --- strings ---------------------------------------------------------------------

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) return 0;
    }
    return 0;
}
char *strcpy(char *d, const char *s) {
    char *r = d;
    while ((*d++ = *s++)) {
    }
    return r;
}
char *strchr(const char *s, int c) {
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return 0;
    }
}
char *strstr(const char *h, const char *n) {
    size_t len = strlen(n);
    for (; *h; h++)
        if (!strncmp(h, n, len)) return (char *)h;
    return len ? 0 : (char *)h;
}
char *strrchr(const char *s, int c) {
    const char *last = 0;
    for (;; s++) {
        if (*s == (char)c) last = s;
        if (!*s) return (char *)last;
    }
}
char *strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
void *memset(void *d, int c, size_t n) {
    unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *dp = d;
    const unsigned char *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    unsigned char *dp = d;
    const unsigned char *sp = s;
    if (dp < sp)
        while (n--) *dp++ = *sp++;
    else
        while (n--) dp[n] = sp[n];
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y) return *x - *y;
    return 0;
}
long atol(const char *s) {
    long v = 0, sign = 1;
    while (*s == ' ') s++;
    if (*s == '-') sign = -1, s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v * sign;
}
char *getenv(const char *name) {
    size_t n = strlen(name);
    for (char **e = environ; e && *e; e++)
        if (!strncmp(*e, name, n) && (*e)[n] == '=') return *e + n + 1;
    return 0;
}

const char *strerror(int err) {
    switch (err) {
    case 0: return "success";
    case 1: return "operation not permitted";
    case ENOENT: return "no such file or directory";
    case 7: return "argument list too long";
    case ENOEXEC: return "not an executable";
    case 9: return "bad file descriptor";
    case ECHILD: return "no child processes";
    case ENOMEM: return "out of memory";
    case 13: return "permission denied";
    case 14: return "bad address";
    case 16: return "device busy";
    case EEXIST: return "file exists";
    case ENOTDIR: return "not a directory";
    case EISDIR: return "is a directory";
    case EINVAL: return "invalid argument";
    case 24: return "too many open files";
    case 25: return "not a terminal";
    case 28: return "no space left";
    case 30: return "read-only filesystem";
    case 36: return "name too long";
    case 38: return "not implemented";
    case ENOTEMPTY: return "directory not empty";
    default: return "unknown error";
    }
}

// --- heap: first-fit free list over sbrk ---------------------------------------------

struct block {
    size_t size; // payload bytes
    struct block *next_free;
    size_t free;
    size_t _pad;
};

static struct block *free_list;

void *malloc(size_t n) {
    if (!n) n = 1;
    n = (n + 15) & ~(size_t)15;
    for (struct block **pp = &free_list; *pp; pp = &(*pp)->next_free) {
        struct block *b = *pp;
        if (b->size >= n) {
            if (b->size >= n + sizeof(struct block) + 32) { // split
                struct block *rest = (struct block *)((char *)(b + 1) + n);
                rest->size = b->size - n - sizeof(struct block);
                rest->free = 1;
                rest->next_free = b->next_free;
                b->size = n;
                *pp = rest;
            } else {
                *pp = b->next_free;
            }
            b->free = 0;
            return b + 1;
        }
    }
    size_t grow = n + sizeof(struct block);
    struct block *b = sbrk(grow < 65536 ? 65536 : grow);
    if (b == (void *)-1) return 0;
    b->size = (grow < 65536 ? 65536 : grow) - sizeof(struct block);
    b->free = 1;
    b->next_free = free_list;
    free_list = b;
    return malloc(n);
}

void *calloc(size_t a, size_t b) {
    void *p = malloc(a * b);
    if (p) memset(p, 0, a * b);
    return p;
}

void free(void *p) {
    if (!p) return;
    struct block *b = (struct block *)p - 1;
    b->free = 1;
    b->next_free = free_list;
    free_list = b;
}

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    struct block *b = (struct block *)p - 1;
    if (b->size >= n) return p;
    void *q = malloc(n);
    if (q) {
        memcpy(q, p, b->size);
        free(p);
    }
    return q;
}

// --- formatted output ---------------------------------------------------------------

struct out {
    char *buf;
    size_t size, len;
};

static void emit(struct out *o, char c) {
    if (o->len + 1 < o->size) o->buf[o->len] = c;
    o->len++;
}

static void emit_num(struct out *o, uint64_t v, int base, int upper, int neg, int width, int zero, int left) {
    char tmp[24];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    do {
        tmp[n++] = digits[v % base];
        v /= base;
    } while (v);
    int total = n + neg;
    if (neg && zero) emit(o, '-');
    if (!left)
        for (; total < width; total++) emit(o, zero ? '0' : ' ');
    if (neg && !zero) emit(o, '-');
    while (n) emit(o, tmp[--n]);
    if (left)
        for (; total < width; total++) emit(o, ' ');
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct out o = {buf, size, 0};
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            emit(&o, *fmt);
            continue;
        }
        fmt++;
        int left = 0, zero = 0, width = 0, lng = 0, prec = -1;
        for (;; fmt++) {
            if (*fmt == '-') left = 1;
            else if (*fmt == '0') zero = 1;
            else break;
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            prec = 0;
            for (fmt++; *fmt >= '0' && *fmt <= '9'; fmt++) prec = prec * 10 + (*fmt - '0');
        }
        while (*fmt == 'l' || *fmt == 'z') lng++, fmt++;
        switch (*fmt) {
        case 'd':
        case 'i': {
            int64_t v = lng ? va_arg(ap, int64_t) : va_arg(ap, int);
            emit_num(&o, v < 0 ? -(uint64_t)v : (uint64_t)v, 10, 0, v < 0, width, zero, left);
            break;
        }
        case 'u': emit_num(&o, lng ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 10, 0, 0, width, zero, left); break;
        case 'x':
        case 'X':
            emit_num(&o, lng ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 16, *fmt == 'X', 0, width, zero, left);
            break;
        case 'p':
            emit(&o, '0');
            emit(&o, 'x');
            emit_num(&o, (uint64_t)va_arg(ap, void *), 16, 0, 0, 0, 0, 0);
            break;
        case 'c': emit(&o, (char)va_arg(ap, int)); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = 0;
            while (s[len] && (prec < 0 || len < prec)) len++;
            if (!left)
                for (int i = len; i < width; i++) emit(&o, ' ');
            for (int i = 0; i < len; i++) emit(&o, s[i]);
            if (left)
                for (int i = len; i < width; i++) emit(&o, ' ');
            break;
        }
        case '%': emit(&o, '%'); break;
        case 0: fmt--; break;
        default:
            emit(&o, '%');
            emit(&o, *fmt);
        }
    }
    if (size) buf[o.len < size ? o.len : size - 1] = 0;
    return (int)o.len;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

static int vdprintf(int fd, const char *fmt, va_list ap) {
    char buf[1024];
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n < (int)sizeof(buf)) {
        va_end(ap2);
        return write(fd, buf, n);
    }
    char *big = malloc(n + 1);
    if (!big) {
        va_end(ap2);
        return write(fd, buf, sizeof(buf) - 1);
    }
    vsnprintf(big, n + 1, fmt, ap2);
    va_end(ap2);
    int r = write(fd, big, n);
    free(big);
    return r;
}

int dprintf(int fd, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vdprintf(fd, fmt, ap);
    va_end(ap);
    return n;
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vdprintf(1, fmt, ap);
    va_end(ap);
    return n;
}

int puts(const char *s) { return dprintf(1, "%s\n", s); }

void perror(const char *msg) { dprintf(2, "%s: %s: %s\n", progname, msg, strerror(errno)); }
