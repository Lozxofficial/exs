// <stdio.h>: buffered streams over file descriptors.
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define F_READ 1
#define F_WRITE 2
#define F_EOF 4
#define F_ERR 8
#define F_OWNBUF 16
#define F_STATIC 32 // stdin/stdout/stderr: never freed

struct __file {
    int fd;
    int flags;
    int mode;           // _IOFBF, _IOLBF or _IONBF
    unsigned char *buf; // shared by reading and writing
    size_t size;
    size_t rpos, rend;  // unread bytes are buf[rpos..rend)
    size_t wlen;        // bytes waiting to be written
    int unget;          // pushed back character, or EOF
    struct __file *next;
};

static unsigned char stdin_buf[BUFSIZ], stdout_buf[BUFSIZ];
static FILE f_stdin = {0, F_READ | F_STATIC, _IOLBF, stdin_buf, BUFSIZ, 0, 0, 0, EOF, 0};
static FILE f_stdout = {1, F_WRITE | F_STATIC, _IOLBF, stdout_buf, BUFSIZ, 0, 0, 0, EOF, 0};
static FILE f_stderr = {2, F_WRITE | F_STATIC, _IONBF, 0, 0, 0, 0, 0, EOF, 0};
FILE *stdin = &f_stdin, *stdout = &f_stdout, *stderr = &f_stderr;
static FILE *open_files; // fopen()ed streams, for flushing at exit

static int write_all(int fd, const unsigned char *p, size_t n) {
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= w;
    }
    return 0;
}

static int flush_write(FILE *f) {
    if (!f->wlen) return 0;
    int r = write_all(f->fd, f->buf, f->wlen);
    f->wlen = 0;
    if (r < 0) f->flags |= F_ERR;
    return r;
}

int fflush(FILE *f) {
    if (!f) {
        int r = fflush(stdout) | fflush(stderr);
        for (FILE *o = open_files; o; o = o->next) r |= fflush(o);
        return r ? EOF : 0;
    }
    if (f->wlen) return flush_write(f) ? EOF : 0;
    if (f->rend > f->rpos) { // drop read-ahead so the fd offset matches the stream
        lseek(f->fd, -(off_t)(f->rend - f->rpos), SEEK_CUR);
        f->rpos = f->rend = 0;
    }
    return 0;
}

void __stdio_exit(void) { fflush(0); }

static int parse_mode(const char *mode, int *flags) {
    int o;
    switch (*mode) {
    case 'r': o = O_RDONLY, *flags = F_READ; break;
    case 'w': o = O_WRONLY | O_CREAT | O_TRUNC, *flags = F_WRITE; break;
    case 'a': o = O_WRONLY | O_CREAT | O_APPEND, *flags = F_WRITE; break;
    default: errno = EINVAL; return -1;
    }
    if (strchr(mode, '+')) {
        o = (o & ~O_ACCMODE) | O_RDWR;
        *flags = F_READ | F_WRITE;
    }
    if (strchr(mode, 'x')) o |= O_EXCL;
    if (strchr(mode, 'e')) o |= O_CLOEXEC;
    return o;
}

static FILE *new_file(int fd, int flags) {
    FILE *f = calloc(1, sizeof(FILE));
    if (!f) return 0;
    f->fd = fd;
    f->flags = flags;
    f->unget = EOF;
    f->mode = isatty(fd) ? _IOLBF : _IOFBF;
    f->next = open_files;
    open_files = f;
    return f;
}

FILE *fopen(const char *path, const char *mode) {
    int flags, o = parse_mode(mode, &flags);
    if (o < 0) return 0;
    int fd = open(path, o, 0644);
    if (fd < 0) return 0;
    FILE *f = new_file(fd, flags);
    if (!f) close(fd);
    return f;
}

FILE *fdopen(int fd, const char *mode) {
    int flags;
    if (parse_mode(mode, &flags) < 0) return 0;
    return new_file(fd, flags);
}

FILE *freopen(const char *path, const char *mode, FILE *f) {
    fflush(f);
    int flags, o = parse_mode(mode, &flags);
    if (o < 0) return 0;
    int fd = open(path, o, 0644);
    if (fd < 0) return 0;
    dup2(fd, f->fd);
    close(fd);
    f->flags = (f->flags & (F_STATIC | F_OWNBUF)) | flags;
    f->rpos = f->rend = f->wlen = 0;
    f->unget = EOF;
    return f;
}

int fclose(FILE *f) {
    int r = fflush(f);
    if (close(f->fd) < 0) r = EOF;
    if (f->flags & F_STATIC) return r;
    for (FILE **pp = &open_files; *pp; pp = &(*pp)->next)
        if (*pp == f) {
            *pp = f->next;
            break;
        }
    if (f->flags & F_OWNBUF) free(f->buf);
    free(f);
    return r;
}

int fileno(FILE *f) { return f->fd; }
int feof(FILE *f) { return !!(f->flags & F_EOF); }
int ferror(FILE *f) { return !!(f->flags & F_ERR); }
void clearerr(FILE *f) { f->flags &= ~(F_EOF | F_ERR); }

int setvbuf(FILE *f, char *buf, int mode, size_t size) {
    fflush(f);
    if (f->flags & F_OWNBUF) free(f->buf);
    f->flags &= ~F_OWNBUF;
    f->mode = mode;
    f->buf = mode == _IONBF ? 0 : (unsigned char *)buf;
    f->size = mode == _IONBF ? 0 : buf ? size : 0;
    return 0;
}

void setbuf(FILE *f, char *buf) { setvbuf(f, buf, buf ? _IOFBF : _IONBF, BUFSIZ); }

static int ensure_buf(FILE *f) {
    if (f->buf || f->mode == _IONBF) return 0;
    f->buf = malloc(BUFSIZ);
    if (!f->buf) {
        f->mode = _IONBF;
        return 0;
    }
    f->size = BUFSIZ;
    f->flags |= F_OWNBUF;
    return 0;
}

// --- writing ---

static int put_bytes(FILE *f, const void *data, size_t n) {
    const unsigned char *p = data;
    if (!(f->flags & F_WRITE)) {
        f->flags |= F_ERR;
        errno = EBADF;
        return -1;
    }
    if (f->rend > f->rpos) fflush(f); // switching from reading
    f->rpos = f->rend = 0;
    ensure_buf(f);
    if (f->mode == _IONBF || !f->buf) {
        if (write_all(f->fd, p, n) < 0) {
            f->flags |= F_ERR;
            return -1;
        }
        return 0;
    }
    if (n >= f->size) { // big write: flush and go direct
        if (flush_write(f) < 0 || write_all(f->fd, p, n) < 0) {
            f->flags |= F_ERR;
            return -1;
        }
        return 0;
    }
    if (f->wlen + n > f->size && flush_write(f) < 0) return -1;
    memcpy(f->buf + f->wlen, p, n);
    f->wlen += n;
    if (f->mode == _IOLBF && memchr(p, '\n', n)) return flush_write(f);
    return 0;
}

size_t fwrite(const void *buf, size_t size, size_t n, FILE *f) {
    if (!size || !n) return 0;
    return put_bytes(f, buf, size * n) < 0 ? 0 : n;
}

int fputc(int c, FILE *f) {
    unsigned char ch = c;
    return put_bytes(f, &ch, 1) < 0 ? EOF : ch;
}
int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }
int fputs(const char *s, FILE *f) { return put_bytes(f, s, strlen(s)) < 0 ? EOF : 0; }
int puts(const char *s) { return fputs(s, stdout) == EOF || fputc('\n', stdout) == EOF ? EOF : 0; }

// --- reading ---

static int fill(FILE *f) {
    if (!(f->flags & F_READ)) {
        f->flags |= F_ERR;
        errno = EBADF;
        return -1;
    }
    if (f->wlen && flush_write(f) < 0) return -1;
    // reading a terminal: whatever is waiting on stdout should show first
    if (f == stdin && stdout->wlen) flush_write(stdout);
    ensure_buf(f);
    unsigned char one;
    unsigned char *dst = f->buf ? f->buf : &one;
    size_t cap = f->buf ? f->size : 1;
    ssize_t n;
    while ((n = read(f->fd, dst, cap)) < 0 && errno == EINTR) {
    }
    if (n <= 0) {
        f->flags |= n < 0 ? F_ERR : F_EOF;
        return -1;
    }
    if (!f->buf) { // unbuffered: hand the byte back through unget
        f->unget = one;
        return 0;
    }
    f->rpos = 0;
    f->rend = n;
    return 0;
}

int fgetc(FILE *f) {
    if (f->unget != EOF) {
        int c = f->unget;
        f->unget = EOF;
        return c;
    }
    if (f->rpos >= f->rend) {
        if (fill(f) < 0) return EOF;
        if (f->unget != EOF) return fgetc(f);
    }
    return f->buf[f->rpos++];
}
int getc(FILE *f) { return fgetc(f); }
int getchar(void) { return fgetc(stdin); }

int ungetc(int c, FILE *f) {
    if (c == EOF || f->unget != EOF) return EOF;
    f->unget = (unsigned char)c;
    f->flags &= ~F_EOF;
    return (unsigned char)c;
}

size_t fread(void *buf, size_t size, size_t n, FILE *f) {
    if (!size || !n) return 0;
    unsigned char *p = buf;
    size_t want = size * n, got = 0;
    if (want && f->unget != EOF) {
        p[got++] = (unsigned char)f->unget;
        f->unget = EOF;
    }
    while (got < want) {
        if (f->rpos < f->rend) {
            size_t c = f->rend - f->rpos;
            if (c > want - got) c = want - got;
            memcpy(p + got, f->buf + f->rpos, c);
            f->rpos += c;
            got += c;
            continue;
        }
        if (want - got >= BUFSIZ && (f->flags & F_READ)) { // large read: skip the buffer
            if (f->wlen) flush_write(f);
            ssize_t r = read(f->fd, p + got, want - got);
            if (r <= 0) {
                f->flags |= r < 0 ? F_ERR : F_EOF;
                break;
            }
            got += r;
            continue;
        }
        if (fill(f) < 0) break;
        if (f->unget != EOF) {
            p[got++] = (unsigned char)f->unget;
            f->unget = EOF;
        }
    }
    return got / size;
}

char *fgets(char *s, int n, FILE *f) {
    if (n <= 0) return 0;
    int i = 0;
    while (i < n - 1) {
        int c = fgetc(f);
        if (c == EOF) break;
        s[i++] = c;
        if (c == '\n') break;
    }
    if (!i) return 0;
    s[i] = 0;
    return s;
}

ssize_t getdelim(char **line, size_t *cap, int delim, FILE *f) {
    if (!*line || !*cap) {
        *cap = 128;
        *line = malloc(*cap);
        if (!*line) return -1;
    }
    size_t len = 0;
    for (;;) {
        int c = fgetc(f);
        if (c == EOF) {
            if (!len) return -1;
            break;
        }
        if (len + 2 > *cap) {
            char *bigger = realloc(*line, *cap * 2);
            if (!bigger) return -1;
            *line = bigger;
            *cap *= 2;
        }
        (*line)[len++] = c;
        if (c == delim) break;
    }
    (*line)[len] = 0;
    return len;
}

ssize_t getline(char **line, size_t *cap, FILE *f) { return getdelim(line, cap, '\n', f); }

// --- positioning ---

int fseeko(FILE *f, off_t off, int whence) {
    if (f->wlen && flush_write(f) < 0) return -1;
    if (whence == SEEK_CUR) off -= (off_t)(f->rend - f->rpos) + (f->unget != EOF);
    f->rpos = f->rend = 0;
    f->unget = EOF;
    if (lseek(f->fd, off, whence) < 0) return -1;
    f->flags &= ~F_EOF;
    return 0;
}
int fseek(FILE *f, long off, int whence) { return fseeko(f, off, whence); }

off_t ftello(FILE *f) {
    off_t pos = lseek(f->fd, 0, SEEK_CUR);
    if (pos < 0) return -1;
    return pos - (off_t)(f->rend - f->rpos) - (f->unget != EOF) + (off_t)f->wlen;
}
long ftell(FILE *f) { return ftello(f); }
void rewind(FILE *f) {
    fseek(f, 0, SEEK_SET);
    clearerr(f);
}
int fgetpos(FILE *f, fpos_t *pos) {
    off_t p = ftello(f);
    if (p < 0) return -1;
    *pos = p;
    return 0;
}
int fsetpos(FILE *f, const fpos_t *pos) { return fseeko(f, *pos, SEEK_SET); }

// --- misc ---

extern const char *__progname;

void perror(const char *msg) {
    int err = errno;
    if (msg && *msg) fprintf(stderr, "%s: %s\n", msg, strerror(err));
    else fprintf(stderr, "%s\n", strerror(err));
}

int remove(const char *path) {
    if (unlink(path) == 0) return 0;
    if (errno == EISDIR) return rmdir(path);
    return -1;
}

FILE *tmpfile(void) {
    char name[] = "/tmp/tmpXXXXXX";
    mkdir("/tmp", 0777);
    int fd = mkstemp(name);
    if (fd < 0) return 0;
    unlink(name); // ramfs keeps the open file alive
    return fdopen(fd, "w+");
}
