// msvcrt.dll and the Universal CRT (ucrtbase.dll, api-ms-win-crt-*): the C
// library Windows programs built with MinGW or MSVC call. Most of it is exs's
// own C library behind a Microsoft-convention wrapper; what differs on
// Windows (32-bit long, UTF-16 wchar_t, FILE, printf's formats, startup) is
// done here.
#include "win.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// --- FILE ---

// msvcrt's FILE is 48 bytes that programs only pass around; the exs FILE
// behind one is kept in its _base field.
struct wfile {
    char *ptr;
    int cnt;
    FILE *f; // _base
    int flag;
    int fd; // _file
    int charbuf, bufsiz;
    char *tmpfname;
};
_Static_assert(sizeof(struct wfile) == 48, "msvcrt FILE");

// msvcrt has room for 20 streams in _iob; MinGW's _lock_file() tells them
// from the others by their address
static struct wfile iob[20];

// A FILE from fopen is msvcrt's _FILEX: the FILE, then a CRITICAL_SECTION
// MinGW's _lock_file() enters (all zeros: unlocked)
struct wfilex {
    struct wfile file;
    uint8_t lock[40];
};

static FILE *F(void *w) { return w ? ((struct wfile *)w)->f : 0; }

static struct wfile *wrap(FILE *f) {
    if (!f) return 0;
    struct wfilex *x = calloc(1, sizeof(*x));
    if (!x) return 0;
    struct wfile *w = &x->file;
    w->f = f;
    w->fd = fileno(f);
    return w;
}

void crt_flush_fd(int fd) {
    if (fd == 1) fflush(stdout);
    else if (fd == 2) fflush(stderr);
}

void crt_flush_all(void) {
    fflush(stdout);
    fflush(stderr);
}

static WINAPI struct wfile *w_iob_func(void) { return iob; }
static WINAPI struct wfile *w_acrt_iob_func(unsigned i) { return i < 3 ? &iob[i] : 0; }

static char *mode_of(const char *m) {
    // "rt", "wb", "r+b", "rb,ccs=UTF-8": exs's fopen wants r/w/a and +
    static __thread char out[8];
    int n = 0;
    for (; *m && *m != ',' && n < 6; m++)
        if (*m == 'r' || *m == 'w' || *m == 'a' || *m == '+') out[n++] = *m;
    out[n] = 0;
    return out;
}

static WINAPI struct wfile *w_fopen(const char *path, const char *mode) {
    char *p = win_path(path);
    FILE *f = fopen(p, mode_of(mode));
    free(p);
    return wrap(f);
}

static WINAPI struct wfile *w_wfopen(const wchar16 *path, const wchar16 *mode) {
    char *p = w16_to_utf8(path, -1), *m = w16_to_utf8(mode, -1);
    struct wfile *r = w_fopen(p, m);
    free(p);
    free(m);
    return r;
}

static WINAPI int w_fopen_s(struct wfile **out, const char *path, const char *mode) {
    *out = w_fopen(path, mode);
    return *out ? 0 : errno;
}

static WINAPI struct wfile *w_freopen(const char *path, const char *mode, struct wfile *w) {
    char *p = win_path(path);
    FILE *f = freopen(p, mode_of(mode), F(w));
    free(p);
    if (!f) return 0;
    w->f = f;
    w->fd = fileno(f);
    return w;
}

static WINAPI struct wfile *w_fdopen(int fd, const char *mode) { return wrap(fdopen(fd, mode_of(mode))); }

static WINAPI int w_fclose(struct wfile *w) {
    if (!w) return -1;
    int r = fclose(w->f);
    if (w < iob || w >= iob + 20) free(w);
    return r;
}

static WINAPI int w_fflush(struct wfile *w) { return w ? fflush(F(w)) : (crt_flush_all(), 0); }
static WINAPI size_t w_fwrite(const void *b, size_t s, size_t n, struct wfile *w) { return fwrite(b, s, n, F(w)); }
static WINAPI size_t w_fread(void *b, size_t s, size_t n, struct wfile *w) {
    if (w == &iob[0]) fflush(stdout);
    return fread(b, s, n, F(w));
}
static WINAPI int w_fputc(int c, struct wfile *w) { return fputc(c, F(w)); }
static WINAPI int w_fputs(const char *s, struct wfile *w) { return fputs(s, F(w)); }
static WINAPI int w_puts(const char *s) { return puts(s); }
static WINAPI int w_putchar(int c) { return putchar(c); }
static WINAPI int w_fgetc(struct wfile *w) {
    if (w == &iob[0]) fflush(stdout);
    return fgetc(F(w));
}
static WINAPI int w_getchar(void) {
    fflush(stdout);
    return getchar();
}
static WINAPI int w_ungetc(int c, struct wfile *w) { return ungetc(c, F(w)); }
static WINAPI char *w_fgets(char *s, int n, struct wfile *w) {
    if (w == &iob[0]) fflush(stdout);
    return fgets(s, n, F(w));
}
static WINAPI int w_fseek(struct wfile *w, int32_t off, int whence) { return fseek(F(w), off, whence); }
static WINAPI int w_fseeki64(struct wfile *w, int64_t off, int whence) { return fseeko(F(w), off, whence); }
static WINAPI int32_t w_ftell(struct wfile *w) { return (int32_t)ftell(F(w)); }
static WINAPI int64_t w_ftelli64(struct wfile *w) { return ftello(F(w)); }
static WINAPI void w_rewind(struct wfile *w) { rewind(F(w)); }
static WINAPI int w_feof(struct wfile *w) { return feof(F(w)); }
static WINAPI int w_ferror(struct wfile *w) { return ferror(F(w)); }
static WINAPI void w_clearerr(struct wfile *w) { clearerr(F(w)); }
static WINAPI int w_fileno(struct wfile *w) { return w ? fileno(F(w)) : -1; }
static WINAPI int w_setvbuf(struct wfile *w, char *b, int mode, size_t n) {
    // Windows: _IOFBF 0, _IOLBF 64, _IONBF 4
    return setvbuf(F(w), b, mode == 4 ? _IONBF : mode == 64 ? _IOLBF : _IOFBF, n);
}
static WINAPI void w_setbuf(struct wfile *w, char *b) { setbuf(F(w), b); }
static WINAPI struct wfile *w_tmpfile(void) { return wrap(tmpfile()); }
static WINAPI int w_remove(const char *p) {
    char *u = win_path(p);
    int r = remove(u);
    free(u);
    return r;
}
static WINAPI int w_rename(const char *a, const char *b) {
    char *x = win_path(a), *y = win_path(b);
    int r = rename(x, y);
    free(x);
    free(y);
    return r;
}
static WINAPI void w_perror(const char *s) {
    fflush(stdout);
    perror(s);
}
static WINAPI int w_setmode(int fd, int mode) { return 0x4000; } // _O_TEXT before, and no translation anyway
static WINAPI int w_isatty(int fd) { return isatty(fd); }
static WINAPI int w_lock_file(void *f) { return 0; }

// --- printf and scanf ---

static int out_file(struct wfile *w, struct outbuf *o) {
    int n = o->len;
    if (n && fwrite(o->buf, 1, n, F(w)) != (size_t)n) n = -1;
    free(o->buf);
    return n;
}

static WINAPI int w_vfprintf(struct wfile *w, const char *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    win_format(&o, fmt, ap, 0);
    return out_file(w, &o);
}

static WINAPI int w_fprintf(struct wfile *w, const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vfprintf(w, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_vprintf(const char *fmt, __builtin_ms_va_list ap) { return w_vfprintf(&iob[1], fmt, ap); }

static WINAPI int w_printf(const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vfprintf(&iob[1], fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

// legacy: -1 and no terminating 0 when it doesn't fit; c99: the full length,
// cut short and terminated
static int out_buf(char *buf, size_t n, struct outbuf *o, int c99) {
    int len = o->len;
    if (!buf || !n) {
        free(o->buf);
        return c99 || !buf ? len : -1;
    }
    if ((size_t)len < n) {
        memcpy(buf, o->buf, len + 1);
    } else {
        memcpy(buf, o->buf, n);
        if (c99) buf[n - 1] = 0;
        else len = (size_t)len == n ? len : -1;
    }
    free(o->buf);
    return len;
}

static WINAPI int w_vsnprintf_legacy(char *buf, size_t n, const char *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    win_format(&o, fmt, ap, 0);
    return out_buf(buf, n, &o, 0);
}

static WINAPI int w_vsnprintf(char *buf, size_t n, const char *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    win_format(&o, fmt, ap, 0);
    return out_buf(buf, n, &o, 1);
}

static WINAPI int w_snprintf_legacy(char *buf, size_t n, const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vsnprintf_legacy(buf, n, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_snprintf(char *buf, size_t n, const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vsnprintf(buf, n, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_vsprintf(char *buf, const char *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    win_format(&o, fmt, ap, 0);
    return out_buf(buf, (size_t)-1 >> 1, &o, 1);
}

static WINAPI int w_sprintf(char *buf, const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vsprintf(buf, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_vscprintf(const char *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    int n = win_format(&o, fmt, ap, 0);
    free(o.buf);
    return n;
}

static WINAPI int w_scprintf(const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vscprintf(fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

// wide printf: the format and the result are UTF-16
static int wformat(struct outbuf *o, const wchar16 *fmt, __builtin_ms_va_list ap, int wide) {
    char *f = w16_to_utf8(fmt, -1);
    int r = win_format(o, f, ap, wide);
    free(f);
    return r;
}

static WINAPI int w_vfwprintf(struct wfile *w, const wchar16 *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    wformat(&o, fmt, ap, 1);
    wchar16 *u = utf8_to_w16(o.buf, o.len);
    int n = w16len(u);
    free(u);
    return out_file(w, &o) < 0 ? -1 : n;
}

static WINAPI int w_fwprintf(struct wfile *w, const wchar16 *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vfwprintf(w, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_wprintf(const wchar16 *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vfwprintf(&iob[1], fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_vwprintf(const wchar16 *fmt, __builtin_ms_va_list ap) { return w_vfwprintf(&iob[1], fmt, ap); }

static int wout_buf(wchar16 *buf, size_t n, struct outbuf *o, int c99) {
    wchar16 *u = utf8_to_w16(o->buf ? o->buf : "", o->len);
    free(o->buf);
    size_t len = w16len(u);
    int r = len;
    if (buf && n) {
        if (len < n) memcpy(buf, u, (len + 1) * 2);
        else {
            memcpy(buf, u, n * 2);
            if (c99) buf[n - 1] = 0;
            else r = len == n ? (int)len : -1;
        }
    } else if (buf) {
        r = c99 ? r : -1;
    }
    free(u);
    return r;
}

static WINAPI int w_vsnwprintf(wchar16 *buf, size_t n, const wchar16 *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    wformat(&o, fmt, ap, 1);
    return wout_buf(buf, n, &o, 0);
}

static WINAPI int w_snwprintf(wchar16 *buf, size_t n, const wchar16 *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vsnwprintf(buf, n, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_vswprintf(wchar16 *buf, size_t n, const wchar16 *fmt, __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    wformat(&o, fmt, ap, 1);
    return wout_buf(buf, n, &o, 1);
}

// msvcrt's old swprintf has no size
static WINAPI int w_swprintf_old(wchar16 *buf, const wchar16 *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vswprintf(buf, (size_t)-1 >> 2, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_fputws(const wchar16 *s, struct wfile *w) {
    char *a = w16_to_utf8(s, -1);
    int r = fputs(a, F(w));
    free(a);
    return r < 0 ? -1 : 0;
}

static WINAPI int w_fputwc(wchar16 c, struct wfile *w) {
    char *a = w16_to_utf8(&c, 1);
    fputs(a, F(w));
    free(a);
    return c;
}

static WINAPI int w_putwchar(wchar16 c) { return w_fputwc(c, &iob[1]); }

// the Universal CRT's printf entry points; options bit 1: C99 snprintf
// behavior, bit 2: legacy wide specifiers (%s in wprintf is wide)
static WINAPI int u_vfprintf(uint64_t opts, struct wfile *w, const char *fmt, void *loc, __builtin_ms_va_list ap) {
    return w_vfprintf(w, fmt, ap);
}

static WINAPI int u_vsprintf(uint64_t opts, char *buf, size_t n, const char *fmt, void *loc,
                             __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    win_format(&o, fmt, ap, 0);
    int r = out_buf(buf, n, &o, (opts & 2) != 0);
    if (r < 0 && buf && n && (opts & 1) == 0 && !(opts & 2)) buf[n - 1] = 0;
    return r;
}

static WINAPI int u_vsnprintf_s(uint64_t opts, char *buf, size_t size, size_t count, const char *fmt, void *loc,
                                __builtin_ms_va_list ap) {
    size_t n = count < size ? count + 1 : size;
    struct outbuf o = {0};
    win_format(&o, fmt, ap, 0);
    int r = out_buf(buf, n, &o, 0);
    if (r < 0 && n) buf[n - 1] = 0;
    return r;
}

static WINAPI int u_vfwprintf(uint64_t opts, struct wfile *w, const wchar16 *fmt, void *loc,
                              __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    wformat(&o, fmt, ap, (opts & 4) != 0);
    return out_file(w, &o);
}

static WINAPI int u_vswprintf(uint64_t opts, wchar16 *buf, size_t n, const wchar16 *fmt, void *loc,
                              __builtin_ms_va_list ap) {
    struct outbuf o = {0};
    wformat(&o, fmt, ap, (opts & 4) != 0);
    return wout_buf(buf, n, &o, (opts & 2) != 0);
}

// scanf

static int file_get(struct scan_src *s) { return fgetc(s->f); }
static void file_unget(struct scan_src *s, int c) { ungetc(c, s->f); }
static int str_get(struct scan_src *s) { return *s->s ? (unsigned char)*s->s++ : -1; }
static void str_unget(struct scan_src *s, int c) { s->s--; }

static WINAPI int w_vfscanf(struct wfile *w, const char *fmt, __builtin_ms_va_list ap) {
    if (w == &iob[0]) fflush(stdout);
    struct scan_src src = {file_get, file_unget, 0, F(w)};
    return win_scan(&src, fmt, ap);
}

static WINAPI int w_fscanf(struct wfile *w, const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vfscanf(w, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_scanf(const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vfscanf(&iob[0], fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int w_vsscanf(const char *s, const char *fmt, __builtin_ms_va_list ap) {
    struct scan_src src = {str_get, str_unget, s, 0};
    return win_scan(&src, fmt, ap);
}

static WINAPI int w_sscanf(const char *s, const char *fmt, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, fmt);
    int r = w_vsscanf(s, fmt, ap);
    __builtin_ms_va_end(ap);
    return r;
}

static WINAPI int u_vfscanf(uint64_t opts, struct wfile *w, const char *fmt, void *loc, __builtin_ms_va_list ap) {
    return w_vfscanf(w, fmt, ap);
}

static WINAPI int u_vsscanf(uint64_t opts, const char *s, size_t n, const char *fmt, void *loc,
                            __builtin_ms_va_list ap) {
    char *copy = strndup(s, n);
    int r = w_vsscanf(copy, fmt, ap);
    free(copy);
    return r;
}

// --- low-level I/O ---

static int oflags(int w) {
    // Windows _O_ flags: RDONLY 0, WRONLY 1, RDWR 2, APPEND 8, CREAT 0x100, TRUNC 0x200, EXCL 0x400
    int f = (w & 3) == 1 ? O_WRONLY : (w & 3) == 2 ? O_RDWR : O_RDONLY;
    if (w & 8) f |= O_APPEND;
    if (w & 0x100) f |= O_CREAT;
    if (w & 0x200) f |= O_TRUNC;
    if (w & 0x400) f |= O_EXCL;
    return f;
}

static WINAPI int w_open(const char *path, int flags, ...) {
    __builtin_ms_va_list ap;
    __builtin_ms_va_start(ap, flags);
    int mode = (flags & 0x100) ? __builtin_va_arg(ap, int) : 0;
    __builtin_ms_va_end(ap);
    char *p = win_path(path);
    int fd = open(p, oflags(flags), (mode & 0x80) ? 0644 : 0444);
    free(p);
    return fd;
}

static WINAPI int w_close(int fd) { return close(fd); }
static WINAPI int w_read(int fd, void *b, unsigned n) {
    if (fd == 0) fflush(stdout);
    return read(fd, b, n);
}
static WINAPI int w_write(int fd, const void *b, unsigned n) {
    crt_flush_fd(fd);
    return write(fd, b, n);
}
static WINAPI int32_t w_lseek(int fd, int32_t off, int wh) { return (int32_t)lseek(fd, off, wh); }
static WINAPI int64_t w_lseeki64(int fd, int64_t off, int wh) { return lseek(fd, off, wh); }
static WINAPI int w_dup(int fd) { return dup(fd); }
static WINAPI int w_dup2(int a, int b) { return dup2(a, b); }
static WINAPI int w_access(const char *path, int mode) {
    char *p = win_path(path);
    int r = access(p, mode & 6 ? (mode & 2 ? W_OK : 0) | (mode & 4 ? R_OK : 0) : F_OK);
    free(p);
    return r;
}
static WINAPI int w_unlink(const char *path) {
    char *p = win_path(path);
    int r = unlink(p);
    free(p);
    return r;
}
static WINAPI int w_mkdir(const char *path) {
    char *p = win_path(path);
    int r = mkdir(p, 0755);
    free(p);
    return r;
}
static WINAPI int w_rmdir(const char *path) {
    char *p = win_path(path);
    int r = rmdir(p);
    free(p);
    return r;
}
static WINAPI int w_chdir(const char *path) {
    char *p = win_path(path);
    int r = chdir(p);
    free(p);
    return r;
}
static WINAPI char *w_getcwd(char *buf, int n) {
    char cwd[1024];
    if (!getcwd(cwd, sizeof(cwd))) return 0;
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "Z:%s", cwd);
    for (char *c = tmp; *c; c++)
        if (*c == '/') *c = '\\';
    if (!buf) return strdup(tmp);
    if ((int)strlen(tmp) + 1 > n) {
        errno = ERANGE;
        return 0;
    }
    return strcpy(buf, tmp);
}
static WINAPI intptr_t w_get_osfhandle(int fd) { return fd >= 0 && fd < 3 ? (fd + 1) * 4 : -1; }
static WINAPI int w_open_osfhandle(intptr_t h, int flags) {
    int fd = handle_fd((HANDLE)h);
    return fd >= 0 ? dup(fd) : -1;
}

// struct _stat64: dev, ino(16), mode(16), nlink, uid, gid (16 each), rdev, size(64), times(64)
struct wstat64 {
    uint32_t dev;
    uint16_t ino, mode;
    int16_t nlink, uid, gid;
    uint16_t pad;
    uint32_t rdev;
    uint32_t pad2;
    int64_t size, atime, mtime, ctime;
};
_Static_assert(sizeof(struct wstat64) == 56, "_stat64");

struct wstat64i32 {
    uint32_t dev;
    uint16_t ino, mode;
    int16_t nlink, uid, gid;
    uint16_t pad;
    uint32_t rdev;
    int32_t size;
    int64_t atime, mtime, ctime;
};
_Static_assert(sizeof(struct wstat64i32) == 48, "_stat64i32");

static uint16_t wmode(mode_t m) {
    // _S_IFDIR 0x4000, _S_IFREG 0x8000, _S_IFCHR 0x2000; read 0x100, write 0x80, exec 0x40
    uint16_t r = S_ISDIR(m) ? 0x4000 : S_ISCHR(m) ? 0x2000 : 0x8000;
    r |= 0x100 | ((m & 0200) ? 0x80 : 0) | ((m & 0100) || S_ISDIR(m) ? 0x40 : 0);
    return r | (r & 0x1C0) >> 3 | (r & 0x1C0) >> 6;
}

static void fill_stat64(const struct stat *st, struct wstat64 *w) {
    memset(w, 0, sizeof(*w));
    w->mode = wmode(st->st_mode);
    w->nlink = st->st_nlink;
    w->size = st->st_size;
    w->atime = st->st_atime;
    w->mtime = st->st_mtime;
    w->ctime = st->st_ctime;
}

static WINAPI int w_stat64(const char *path, struct wstat64 *out) {
    char *p = win_path(path);
    struct stat st;
    int r = stat(p, &st);
    free(p);
    if (!r) fill_stat64(&st, out);
    return r;
}

static WINAPI int w_fstat64(int fd, struct wstat64 *out) {
    struct stat st;
    int r = fstat(fd, &st);
    if (!r) fill_stat64(&st, out);
    return r;
}

static void to_i32(const struct wstat64 *a, struct wstat64i32 *b) {
    memset(b, 0, sizeof(*b));
    b->mode = a->mode;
    b->nlink = a->nlink;
    b->size = (int32_t)a->size;
    b->atime = a->atime;
    b->mtime = a->mtime;
    b->ctime = a->ctime;
}

static WINAPI int w_stat64i32(const char *path, struct wstat64i32 *out) {
    struct wstat64 s;
    int r = w_stat64(path, &s);
    if (!r) to_i32(&s, out);
    return r;
}

static WINAPI int w_fstat64i32(int fd, struct wstat64i32 *out) {
    struct wstat64 s;
    int r = w_fstat64(fd, &s);
    if (!r) to_i32(&s, out);
    return r;
}

// --- startup and exit ---

typedef void(WINAPI *vfn)(void);
typedef int(WINAPI *ifn)(void);

static vfn *exit_fns;
static int n_exit_fns, cap_exit_fns;
static int exiting;

static int add_exit_fn(vfn f) {
    if (n_exit_fns == cap_exit_fns) {
        cap_exit_fns = cap_exit_fns ? cap_exit_fns * 2 : 32;
        exit_fns = realloc(exit_fns, cap_exit_fns * sizeof(vfn));
    }
    exit_fns[n_exit_fns++] = f;
    return 0;
}

static void run_exit_fns(void) {
    if (exiting) return;
    exiting = 1;
    while (n_exit_fns > 0) exit_fns[--n_exit_fns]();
}

void win_exit(int code) {
    run_exit_fns();
    crt_flush_all();
    exit(code & 0xFF);
}

static WINAPI void w_exit(int code) { win_exit(code); }
static WINAPI void w__exit(int code) {
    crt_flush_all();
    _exit(code & 0xFF);
}
static WINAPI void w_cexit(void) {
    run_exit_fns();
    crt_flush_all();
}
static WINAPI void w_c_exit(void) { crt_flush_all(); }
static WINAPI int w_atexit(vfn f) { return add_exit_fn(f); }
static WINAPI vfn w_onexit(vfn f) { return add_exit_fn(f) ? 0 : f; }
static WINAPI vfn w_dllonexit(vfn f, vfn **begin, vfn **end) { return w_onexit(f); }

static WINAPI void w_abort(void) {
    crt_flush_all();
    fprintf(stderr, "\nThis application has requested the Runtime to terminate it in an unusual way.\n");
    _exit(3);
}

static WINAPI void w_amsg_exit(int n) {
    crt_flush_all();
    fprintf(stderr, "runtime error R60%02d\n", n);
    _exit(255);
}

static WINAPI void w_assert(const char *msg, const char *file, unsigned line) {
    crt_flush_all();
    fprintf(stderr, "Assertion failed: %s, file %s, line %u\n", msg, file, line);
    w_abort();
}

static WINAPI void w_wassert(const wchar16 *msg, const wchar16 *file, unsigned line) {
    char *m = w16_to_utf8(msg, -1), *f = w16_to_utf8(file, -1);
    w_assert(m, f, line);
}

static WINAPI void w_initterm(vfn *a, vfn *b) {
    for (; a < b; a++)
        if (*a) (*a)();
}

static WINAPI int w_initterm_e(ifn *a, ifn *b) {
    for (; a < b; a++)
        if (*a) {
            int r = (*a)();
            if (r) return r;
        }
    return 0;
}

// argv, environment, and the globals startup code reads
static char **env_copy;
static wchar16 **wargv, **wenv;
static int fmode_v, commode_v;
static char *acmdln;
static wchar16 *wcmdln;
static int mb_cur_max_v = 1;

static WINAPI int w_getmainargs(int *argc, char ***argv, char ***env, int glob, void *si) {
    *argc = win_argc;
    *argv = win_argv;
    *env = env_copy;
    return 0;
}

static void make_wide_args(void) {
    if (wargv) return;
    wargv = calloc(win_argc + 1, sizeof(*wargv));
    for (int i = 0; i < win_argc; i++) wargv[i] = utf8_to_w16(win_argv[i], -1);
    int n = 0;
    while (env_copy[n]) n++;
    wenv = calloc(n + 1, sizeof(*wenv));
    for (int i = 0; i < n; i++) wenv[i] = utf8_to_w16(env_copy[i], -1);
}

static WINAPI int w_wgetmainargs(int *argc, wchar16 ***argv, wchar16 ***env, int glob, void *si) {
    make_wide_args();
    *argc = win_argc;
    *argv = wargv;
    *env = wenv;
    return 0;
}

static WINAPI void w_set_app_type(int t) {}
static WINAPI void w_setusermatherr(void *f) {}
static WINAPI int *w_p_fmode(void) { return &fmode_v; }
static WINAPI int *w_p_commode(void) { return &commode_v; }
static WINAPI int *w_p_argc(void) { return &win_argc; }
static WINAPI char ***w_p_argv(void) { return &win_argv; }
static WINAPI wchar16 ***w_p_wargv(void) {
    make_wide_args();
    return &wargv;
}
static WINAPI char ***w_p_environ(void) { return &env_copy; }
static WINAPI char **w_p_acmdln(void) { return &acmdln; }
static WINAPI wchar16 **w_p_wcmdln(void) { return &wcmdln; }
static WINAPI int w_set_fmode(int m) {
    fmode_v = m;
    return 0;
}
static WINAPI int w_get_fmode(int *m) {
    *m = fmode_v;
    return 0;
}
static WINAPI void w_lock(int n) {}
static WINAPI void w_unlock(int n) {}
static WINAPI int w_lc_codepage(void) { return 65001; }
static WINAPI int w_mb_cur_max_func(void) { return mb_cur_max_v; }
static WINAPI int w_lconv_init(void) { return 0; }
static WINAPI int *w_errno(void) { return &errno; }
static int doserrno_v;
static WINAPI int *w_doserrno(void) { return &doserrno_v; }
static WINAPI unsigned w_controlfp(unsigned v, unsigned mask) { return 0x9001F; }
static WINAPI int w_controlfp_s(unsigned *cur, unsigned v, unsigned mask) {
    if (cur) *cur = 0x9001F;
    return 0;
}
static WINAPI unsigned w_clearfp(void) { return 0; }
static WINAPI void w_fpreset(void) {}
static WINAPI int w_c_specific_handler(void *rec, void *frame, void *ctx, void *disp) { return 1; } // continue search
static WINAPI int w_xcpt_filter(unsigned code, void *ptrs) { return 0; }

// The Universal CRT's startup
static WINAPI int u_configure_argv(int mode) { return 0; }
static WINAPI int u_initialize_env(void) { return 0; }
static WINAPI char **u_initial_env(void) { return env_copy; }
static WINAPI wchar16 **u_initial_wenv(void) {
    make_wide_args();
    return wenv;
}
static WINAPI int u_seh_filter_exe(unsigned code, void *ptrs) { return 0; }
static WINAPI int u_set_new_mode(int m) { return 0; }
static WINAPI int u_configthreadlocale(int m) { return 1; }
static WINAPI void *u_set_invalid_parameter_handler(void *h) { return 0; }
static WINAPI void u_invalid_parameter_noinfo(void) {
    crt_flush_all();
    fprintf(stderr, "exwin: the C runtime was passed an invalid parameter\n");
    _exit(0xC0000417 & 0xFF);
}
static WINAPI void u_terminate(void) { w_abort(); }
static WINAPI int u_crt_atexit(vfn f) { return add_exit_fn(f); }

// _onexit_table_t: first, last, end
struct onexit_table {
    vfn *first, *last, *end;
};
static WINAPI int u_initialize_onexit_table(struct onexit_table *t) {
    t->first = t->last = t->end = 0;
    return 0;
}
static WINAPI int u_register_onexit_function(struct onexit_table *t, vfn f) {
    if (t->last == t->end) {
        size_t n = t->end - t->first, cap = n ? n * 2 : 16;
        vfn *p = realloc(t->first, cap * sizeof(vfn));
        if (!p) return -1;
        t->last = p + n;
        t->first = p;
        t->end = p + cap;
    }
    *t->last++ = f;
    return 0;
}
static WINAPI int u_execute_onexit_table(struct onexit_table *t) {
    while (t->last > t->first) (*--t->last)();
    free(t->first);
    t->first = t->last = t->end = 0;
    return 0;
}
static WINAPI void u_register_thread_local_exe_atexit_callback(void *cb) {}

// --- threads ---

typedef unsigned(WINAPI *thread_fn)(void *);
typedef HANDLE(WINAPI *create_thread_fn)(void *, size_t, thread_fn, void *, DWORD, DWORD *);

static WINAPI uintptr_t w_beginthreadex(void *sec, unsigned stack, thread_fn fn, void *arg, unsigned flags,
                                        unsigned *tid) {
    create_thread_fn ct = lookup_builtin("kernel32.dll", "CreateThread");
    return (uintptr_t)ct(sec, stack, fn, arg, flags, (DWORD *)tid);
}

static WINAPI void w_endthreadex(unsigned code) {
    void(WINAPI * et)(DWORD) = lookup_builtin("kernel32.dll", "ExitThread");
    et(code);
}

// --- signals ---

static vfn sig_handlers[32];

static void sig_dispatch(int sig) {
    int wsig = sig == SIGABRT ? 22 : sig;
    if (wsig < 32 && sig_handlers[wsig]) ((void(WINAPI *)(int))sig_handlers[wsig])(wsig);
}

static WINAPI void *w_signal(int wsig, void *h) {
    // Windows numbers: SIGINT 2, SIGILL 4, SIGFPE 8, SIGSEGV 11, SIGTERM 15, SIGABRT 22
    int sig = wsig == 22 ? SIGABRT : wsig;
    if (wsig < 0 || wsig >= 32) return (void *)-1;
    void *old = sig_handlers[wsig];
    if ((uintptr_t)h <= 1) {
        sig_handlers[wsig] = 0;
        signal(sig, h ? SIG_IGN : SIG_DFL);
    } else {
        sig_handlers[wsig] = (vfn)h;
        signal(sig, sig_dispatch);
    }
    return old;
}

static WINAPI int w_raise(int wsig) {
    crt_flush_all();
    return raise(wsig == 22 ? SIGABRT : wsig);
}

// --- memory ---

static WINAPI void *w_malloc(size_t n) { return malloc(n); }
static WINAPI void *w_calloc(size_t a, size_t b) { return calloc(a, b); }
static WINAPI void *w_realloc(void *p, size_t n) { return realloc(p, n); }
static WINAPI void w_free(void *p) { free(p); }
static WINAPI void *w_aligned_malloc(size_t n, size_t align) {
    void *p = 0;
    if (align < sizeof(void *)) align = sizeof(void *);
    return posix_memalign(&p, align, n) ? 0 : p;
}
static WINAPI void w_aligned_free(void *p) { free(p); }
static WINAPI void *w_expand(void *p, size_t n) { return 0; }

// --- strings and conversions ---

static WINAPI void *w_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
static WINAPI void *w_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
static WINAPI void *w_memset(void *d, int c, size_t n) { return memset(d, c, n); }
static WINAPI int w_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
static WINAPI void *w_memchr(const void *s, int c, size_t n) { return memchr(s, c, n); }
static WINAPI size_t w_strlen(const char *s) { return strlen(s); }
static WINAPI size_t w_strnlen(const char *s, size_t n) { return strnlen(s, n); }
static WINAPI char *w_strcpy(char *d, const char *s) { return strcpy(d, s); }
static WINAPI char *w_strncpy(char *d, const char *s, size_t n) { return strncpy(d, s, n); }
static WINAPI char *w_strcat(char *d, const char *s) { return strcat(d, s); }
static WINAPI char *w_strncat(char *d, const char *s, size_t n) { return strncat(d, s, n); }
static WINAPI int w_strcmp(const char *a, const char *b) { return strcmp(a, b); }
static WINAPI int w_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
static WINAPI int w_stricmp(const char *a, const char *b) { return strcasecmp(a, b); }
static WINAPI int w_strnicmp(const char *a, const char *b, size_t n) { return strncasecmp(a, b, n); }
static WINAPI int w_strcoll(const char *a, const char *b) { return strcmp(a, b); }
static WINAPI char *w_strchr(const char *s, int c) { return strchr(s, c); }
static WINAPI char *w_strrchr(const char *s, int c) { return strrchr(s, c); }
static WINAPI char *w_strstr(const char *a, const char *b) { return strstr(a, b); }
static WINAPI size_t w_strspn(const char *a, const char *b) { return strspn(a, b); }
static WINAPI size_t w_strcspn(const char *a, const char *b) { return strcspn(a, b); }
static WINAPI char *w_strpbrk(const char *a, const char *b) { return strpbrk(a, b); }
static WINAPI char *w_strtok(char *s, const char *d) { return strtok(s, d); }
static WINAPI char *w_strtok_s(char *s, const char *d, char **ctx) { return strtok_r(s, d, ctx); }
static WINAPI char *w_strdup(const char *s) { return s ? strdup(s) : 0; }
static WINAPI char *w_strerror(int e) { return strerror(e); }
static WINAPI size_t w_strxfrm(char *d, const char *s, size_t n) {
    size_t l = strlen(s);
    if (n) snprintf(d, n, "%s", s);
    return l;
}
static WINAPI char *w_strlwr(char *s) {
    for (char *p = s; *p; p++) *p = tolower((unsigned char)*p);
    return s;
}
static WINAPI char *w_strupr(char *s) {
    for (char *p = s; *p; p++) *p = toupper((unsigned char)*p);
    return s;
}
static WINAPI int w_strcpy_s(char *d, size_t n, const char *s) {
    if (!d || !s || strlen(s) >= n) {
        if (d && n) d[0] = 0;
        return EINVAL;
    }
    strcpy(d, s);
    return 0;
}
static WINAPI int w_strcat_s(char *d, size_t n, const char *s) {
    size_t l = strnlen(d, n);
    if (l + strlen(s) >= n) return EINVAL;
    strcpy(d + l, s);
    return 0;
}
static WINAPI int w_strncpy_s(char *d, size_t n, const char *s, size_t c) {
    size_t l = strnlen(s, c);
    if (l >= n) {
        if (n) d[0] = 0;
        return EINVAL;
    }
    memcpy(d, s, l);
    d[l] = 0;
    return 0;
}
static WINAPI int w_memcpy_s(void *d, size_t dn, const void *s, size_t n) {
    if (n > dn) return EINVAL;
    memcpy(d, s, n);
    return 0;
}

static WINAPI int w_atoi(const char *s) { return atoi(s); }
static WINAPI int32_t w_atol(const char *s) { return (int32_t)atol(s); }
static WINAPI long long w_atoll(const char *s) { return atoll(s); }
static WINAPI double w_atof(const char *s) { return atof(s); }
static WINAPI double w_strtod(const char *s, char **e) { return strtod(s, e); }
static WINAPI float w_strtof(const char *s, char **e) { return strtof(s, e); }
// Windows' long is 32 bits: strtol saturates there
static WINAPI int32_t w_strtol(const char *s, char **e, int b) {
    long long v = strtoll(s, e, b);
    if (v > 0x7FFFFFFF) errno = ERANGE, v = 0x7FFFFFFF;
    if (v < -0x80000000LL) errno = ERANGE, v = -0x80000000LL;
    return (int32_t)v;
}
static WINAPI uint32_t w_strtoul(const char *s, char **e, int b) {
    while (isspace((unsigned char)*s)) s++;
    int neg = *s == '-';
    unsigned long long v = strtoull(s, e, b);
    if (!neg && v > 0xFFFFFFFFull) errno = ERANGE, v = 0xFFFFFFFF;
    return (uint32_t)v;
}
static WINAPI long long w_strtoll(const char *s, char **e, int b) { return strtoll(s, e, b); }
static WINAPI unsigned long long w_strtoull(const char *s, char **e, int b) { return strtoull(s, e, b); }
static WINAPI int w_abs(int v) { return v < 0 ? -v : v; }
static WINAPI long long w_llabs(long long v) { return v < 0 ? -v : v; }
static WINAPI uint64_t w_div(int a, int b) {
    // div_t {quot, rem}: 8 bytes, returned in rax
    int q = a / b, r = a % b;
    return (uint32_t)q | (uint64_t)(uint32_t)r << 32;
}

static char *itoa_base(unsigned long long v, int neg, char *buf, int radix) {
    char tmp[72];
    int n = 0;
    if (radix < 2 || radix > 36) radix = 10;
    do tmp[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % radix];
    while (v /= radix);
    char *p = buf;
    if (neg) *p++ = '-';
    while (n) *p++ = tmp[--n];
    *p = 0;
    return buf;
}
static WINAPI char *w_itoa(int v, char *buf, int radix) {
    return radix == 10 && v < 0 ? itoa_base(-(long long)v, 1, buf, 10) : itoa_base((unsigned)v, 0, buf, radix);
}
static WINAPI char *w_i64toa(long long v, char *buf, int radix) {
    return radix == 10 && v < 0 ? itoa_base(-(unsigned long long)v, 1, buf, 10)
                                : itoa_base((unsigned long long)v, 0, buf, radix);
}
static WINAPI char *w_ultoa(uint32_t v, char *buf, int radix) { return itoa_base(v, 0, buf, radix); }
static WINAPI char *w_ui64toa(unsigned long long v, char *buf, int radix) { return itoa_base(v, 0, buf, radix); }

// rand: msvcrt's own generator, so seeded programs print what they do on Windows
static unsigned rand_state = 1;
static WINAPI void w_srand(unsigned s) { rand_state = s; }
static WINAPI int w_rand(void) {
    rand_state = rand_state * 214013 + 2531011;
    return (rand_state >> 16) & 0x7FFF;
}
static WINAPI int w_rand_s(unsigned *v) {
    BOOL(WINAPI * gen)(void *, DWORD) = lookup_builtin("advapi32.dll", "SystemFunction036");
    gen(v, 4);
    return 0;
}

typedef int(WINAPI *cmp_fn)(const void *, const void *);

static void swap_bytes(char *a, char *b, size_t n) {
    while (n--) {
        char t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

static void qsort_ms(char *base, size_t n, size_t sz, cmp_fn cmp) {
    while (n > 1) {
        if (n < 8) { // insertion sort
            for (size_t i = 1; i < n; i++)
                for (size_t j = i; j > 0 && cmp(base + (j - 1) * sz, base + j * sz) > 0; j--)
                    swap_bytes(base + (j - 1) * sz, base + j * sz, sz);
            return;
        }
        swap_bytes(base, base + (n / 2) * sz, sz); // middle element as pivot
        size_t last = 0;
        for (size_t i = 1; i < n; i++)
            if (cmp(base + i * sz, base) < 0) swap_bytes(base + ++last * sz, base + i * sz, sz);
        swap_bytes(base, base + last * sz, sz);
        // recurse into the smaller side, loop on the larger
        if (last < n - last - 1) {
            qsort_ms(base, last, sz, cmp);
            base += (last + 1) * sz;
            n -= last + 1;
        } else {
            qsort_ms(base + (last + 1) * sz, n - last - 1, sz, cmp);
            n = last;
        }
    }
}

static WINAPI void w_qsort(void *base, size_t n, size_t sz, cmp_fn cmp) { qsort_ms(base, n, sz, cmp); }

static WINAPI void *w_bsearch(const void *key, const void *base, size_t n, size_t sz, cmp_fn cmp) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        const char *p = (const char *)base + mid * sz;
        int c = cmp(key, p);
        if (!c) return (void *)p;
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return 0;
}

static WINAPI char *w_getenv(const char *n) { return getenv(n); }
static WINAPI int w_putenv(const char *s) {
    const char *eq = strchr(s, '=');
    if (!eq) return -1;
    char name[256];
    snprintf(name, sizeof(name), "%.*s", (int)(eq - s), s);
    if (eq[1]) setenv(name, eq + 1, 1);
    else unsetenv(name);
    return 0;
}
static WINAPI int w_system(const char *cmd) {
    crt_flush_all();
    return system(cmd);
}

// ctype: msvcrt's table, for the isxxx() macros that read it directly
#define C_UPPER 1
#define C_LOWER 2
#define C_DIGIT 4
#define C_SPACE 8
#define C_PUNCT 0x10
#define C_CNTRL 0x20
#define C_BLANK 0x40
#define C_HEX 0x80
#define C_ALPHA 0x100
static uint16_t ctype_tab[257];
static uint16_t *pctype = ctype_tab + 1;

static void ctype_init(void) {
    for (int c = 0; c < 256; c++) {
        uint16_t f = 0;
        if (c < 128) {
            if (isupper(c)) f |= C_UPPER | C_ALPHA;
            if (islower(c)) f |= C_LOWER | C_ALPHA;
            if (isdigit(c)) f |= C_DIGIT;
            if (isspace(c)) f |= C_SPACE;
            if (ispunct(c)) f |= C_PUNCT;
            if (iscntrl(c)) f |= C_CNTRL;
            if (c == ' ' || c == '\t') f |= C_BLANK;
            if (isxdigit(c)) f |= C_HEX;
        }
        ctype_tab[c + 1] = f;
    }
}

static WINAPI uint16_t *w_pctype_func(void) { return pctype; }
static WINAPI int w_isctype(int c, int mask) { return c >= -1 && c < 256 ? pctype[c] & mask : 0; }
#define CT(name)                                                                                                       \
    static WINAPI int w_##name(int c) { return c >= 0 && c < 256 ? name(c) : 0; }
CT(isalpha)
CT(isdigit)
CT(isalnum)
CT(isspace)
CT(isupper)
CT(islower)
CT(isxdigit)
CT(ispunct)
CT(isprint)
CT(isgraph)
CT(iscntrl)
CT(isblank)
static WINAPI int w_tolower(int c) { return tolower(c); }
static WINAPI int w_toupper(int c) { return toupper(c); }
static WINAPI int w_isascii(int c) { return (unsigned)c < 128; }

// wide strings (UTF-16)
static WINAPI size_t w_wcslen(const wchar16 *s) { return w16len(s); }
static WINAPI size_t w_wcsnlen(const wchar16 *s, size_t n) {
    size_t i = 0;
    while (i < n && s[i]) i++;
    return i;
}
static WINAPI wchar16 *w_wcscpy(wchar16 *d, const wchar16 *s) {
    wchar16 *r = d;
    while ((*d++ = *s++));
    return r;
}
static WINAPI wchar16 *w_wcsncpy(wchar16 *d, const wchar16 *s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
static WINAPI wchar16 *w_wcscat(wchar16 *d, const wchar16 *s) {
    w_wcscpy(d + w16len(d), s);
    return d;
}
static WINAPI int w_wcscmp(const wchar16 *a, const wchar16 *b) {
    while (*a && *a == *b) a++, b++;
    return (*a > *b) - (*a < *b);
}
static WINAPI int w_wcsncmp(const wchar16 *a, const wchar16 *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return (*a > *b) - (*a < *b);
        if (!*a) break;
    }
    return 0;
}
static wchar16 wlow(wchar16 c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static WINAPI int w_wcsicmp(const wchar16 *a, const wchar16 *b) {
    while (*a && wlow(*a) == wlow(*b)) a++, b++;
    return (wlow(*a) > wlow(*b)) - (wlow(*a) < wlow(*b));
}
static WINAPI wchar16 *w_wcschr(const wchar16 *s, wchar16 c) {
    for (;; s++) {
        if (*s == c) return (wchar16 *)s;
        if (!*s) return 0;
    }
}
static WINAPI wchar16 *w_wcsrchr(const wchar16 *s, wchar16 c) {
    const wchar16 *r = 0;
    for (;; s++) {
        if (*s == c) r = s;
        if (!*s) return (wchar16 *)r;
    }
}
static WINAPI wchar16 *w_wcsstr(const wchar16 *h, const wchar16 *n) {
    size_t l = w16len(n);
    for (; *h; h++)
        if (!memcmp(h, n, l * 2)) return (wchar16 *)h;
    return l ? 0 : (wchar16 *)h;
}
static WINAPI wchar16 *w_wcsdup(const wchar16 *s) {
    size_t n = (w16len(s) + 1) * 2;
    wchar16 *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
static WINAPI size_t w_wcstombs(char *d, const wchar16 *s, size_t n) {
    char *a = w16_to_utf8(s, -1);
    size_t l = strlen(a);
    if (d) {
        if (l >= n) l = n;
        memcpy(d, a, l);
        if (l < n) d[l] = 0;
    }
    free(a);
    return l;
}
static WINAPI size_t w_mbstowcs(wchar16 *d, const char *s, size_t n) {
    wchar16 *w = utf8_to_w16(s, -1);
    size_t l = w16len(w);
    if (d) {
        if (l >= n) l = n;
        memcpy(d, w, l * 2);
        if (l < n) d[l] = 0;
    }
    free(w);
    return l;
}
static WINAPI int w_mbtowc(wchar16 *d, const char *s, size_t n) {
    if (!s) return 0;
    if (!*s) {
        if (d) *d = 0;
        return 0;
    }
    if (d) *d = (unsigned char)*s;
    return 1;
}
static WINAPI int w_wctomb(char *d, wchar16 c) {
    if (!d) return 0;
    *d = c < 256 ? (char)c : '?';
    return 1;
}
static WINAPI int w_mblen(const char *s, size_t n) { return s && *s ? 1 : 0; }
static WINAPI size_t w_mbrtowc(wchar16 *d, const char *s, size_t n, void *st) {
    if (!s) return 0;
    if (d) *d = (unsigned char)*s;
    return *s ? 1 : 0;
}
static WINAPI size_t w_wcrtomb(char *d, wchar16 c, void *st) { return w_wctomb(d, c); }
static WINAPI wchar16 w_btowc(int c) { return c < 0 ? 0xFFFF : c; }
static WINAPI wchar16 w_towlower(wchar16 c) { return wlow(c); }
static WINAPI wchar16 w_towupper(wchar16 c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static WINAPI int w_iswspace(wchar16 c) { return c < 128 && isspace(c); }
static WINAPI int w_iswdigit(wchar16 c) { return c >= '0' && c <= '9'; }
static WINAPI int w_iswalpha(wchar16 c) { return c < 128 ? isalpha(c) : c >= 0xC0; }
static WINAPI int w_iswctype(wchar16 c, uint16_t mask) { return c < 256 ? pctype[c] & mask : 0; }
static WINAPI long long w_wcstoll(const wchar16 *s, wchar16 **e, int b) {
    char *a = w16_to_utf8(s, -1), *end;
    long long v = strtoll(a, &end, b);
    if (e) *e = (wchar16 *)s + (end - a); // ASCII digits: one unit each
    free(a);
    return v;
}
static WINAPI int32_t w_wcstol(const wchar16 *s, wchar16 **e, int b) { return (int32_t)w_wcstoll(s, e, b); }
static WINAPI double w_wcstod(const wchar16 *s, wchar16 **e) {
    char *a = w16_to_utf8(s, -1), *end;
    double v = strtod(a, &end);
    if (e) *e = (wchar16 *)s + (end - a);
    free(a);
    return v;
}
static WINAPI int w_wtoi(const wchar16 *s) { return (int)w_wcstoll(s, 0, 10); }

// --- locale ---

struct wlconv { // the char * fields of struct lconv, then the char ones
    char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol, *mon_decimal_point,
        *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes, n_sep_by_space, p_sign_posn,
        n_sign_posn;
    wchar16 *w[6];
};
static struct wlconv lconv_c = {".", "", "", "", "", "", "", "", "", "", 127, 127, 127, 127, 127, 127, 127, 127, {0}};
static WINAPI struct wlconv *w_localeconv(void) { return &lconv_c; }
static WINAPI char *w_setlocale(int cat, const char *loc) { return "C"; }
static WINAPI wchar16 *w_wsetlocale(int cat, const wchar16 *loc) {
    static wchar16 c[] = {'C', 0};
    return c;
}
static WINAPI void *w_create_locale(int cat, const char *loc) { return &lconv_c; }
static WINAPI void w_free_locale(void *l) {}

// --- time ---

struct wtm {
    int sec, min, hour, mday, mon, year, wday, yday, isdst;
};

static struct wtm *to_wtm(const struct tm *t) {
    static __thread struct wtm w;
    if (!t) return 0;
    w = (struct wtm){t->tm_sec, t->tm_min, t->tm_hour, t->tm_mday, t->tm_mon, t->tm_year, t->tm_wday, t->tm_yday, t->tm_isdst};
    return &w;
}

static void from_wtm(const struct wtm *w, struct tm *t) {
    memset(t, 0, sizeof(*t));
    t->tm_sec = w->sec, t->tm_min = w->min, t->tm_hour = w->hour, t->tm_mday = w->mday, t->tm_mon = w->mon;
    t->tm_year = w->year, t->tm_wday = w->wday, t->tm_yday = w->yday, t->tm_isdst = w->isdst;
}

static WINAPI int64_t w_time64(int64_t *t) {
    int64_t v = time(0);
    if (t) *t = v;
    return v;
}
static WINAPI int32_t w_time32(int32_t *t) {
    int32_t v = (int32_t)time(0);
    if (t) *t = v;
    return v;
}
static WINAPI int32_t w_clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    static int64_t start = -1;
    int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    if (start < 0) start = ms;
    return (int32_t)(ms - start); // CLOCKS_PER_SEC is 1000 on Windows
}
static WINAPI double w_difftime64(int64_t a, int64_t b) { return (double)(a - b); }
static WINAPI double w_difftime32(int32_t a, int32_t b) { return (double)(a - b); }
static WINAPI struct wtm *w_localtime64(const int64_t *t) {
    time_t v = *t;
    return to_wtm(localtime(&v));
}
static WINAPI struct wtm *w_localtime32(const int32_t *t) {
    time_t v = *t;
    return to_wtm(localtime(&v));
}
static WINAPI struct wtm *w_gmtime64(const int64_t *t) {
    time_t v = *t;
    return to_wtm(gmtime(&v));
}
static WINAPI struct wtm *w_gmtime32(const int32_t *t) {
    time_t v = *t;
    return to_wtm(gmtime(&v));
}
static WINAPI int w_localtime64_s(struct wtm *out, const int64_t *t) {
    *out = *w_localtime64(t);
    return 0;
}
static WINAPI int w_gmtime64_s(struct wtm *out, const int64_t *t) {
    *out = *w_gmtime64(t);
    return 0;
}
static WINAPI int64_t w_mktime64(struct wtm *w) {
    struct tm t;
    from_wtm(w, &t);
    int64_t r = mktime(&t);
    *w = *to_wtm(&t);
    return r;
}
static WINAPI int32_t w_mktime32(struct wtm *w) { return (int32_t)w_mktime64(w); }
static WINAPI size_t w_strftime(char *buf, size_t n, const char *fmt, const struct wtm *w) {
    struct tm t;
    from_wtm(w, &t);
    return strftime(buf, n, fmt, &t);
}
static WINAPI char *w_asctime(const struct wtm *w) {
    struct tm t;
    from_wtm(w, &t);
    return asctime(&t);
}
static WINAPI char *w_ctime64(const int64_t *t) {
    time_t v = *t;
    return ctime(&v);
}
static WINAPI char *w_ctime32(const int32_t *t) {
    time_t v = *t;
    return ctime(&v);
}

struct timeb64 {
    int64_t time;
    uint16_t ms;
    int16_t tz, dst;
};
static WINAPI void w_ftime64(struct timeb64 *tb) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    *tb = (struct timeb64){ts.tv_sec, ts.tv_nsec / 1000000, 0, 0};
}

static WINAPI void w_sleep(unsigned long ms) {
    crt_flush_all();
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, 0);
}

// --- math ---

#define M1(f)                                                                                                          \
    static WINAPI double w_##f(double x) { return f(x); }
#define M2(f)                                                                                                          \
    static WINAPI double w_##f(double x, double y) { return f(x, y); }
#define M1F(f)                                                                                                         \
    static WINAPI float w_##f(float x) { return f(x); }
M1(sin) M1(cos) M1(tan) M1(asin) M1(acos) M1(atan) M1(sinh) M1(cosh) M1(tanh) M1(exp) M1(log) M1(log10) M1(log2)
M1(sqrt) M1(floor) M1(ceil) M1(fabs) M1(round) M1(trunc) M1(cbrt) M1(expm1) M1(log1p) M1(asinh) M1(acosh) M1(atanh)
M2(atan2) M2(pow) M2(fmod) M2(hypot) M2(remainder) M2(nextafter)
M1F(sinf) M1F(cosf) M1F(sqrtf) M1F(floorf) M1F(ceilf) M1F(fabsf) M1F(expf) M1F(logf) M1F(tanf) M1F(roundf)
M1F(truncf)
static WINAPI float w_powf(float x, float y) { return powf(x, y); }
static WINAPI float w_atan2f(float x, float y) { return atan2f(x, y); }
static WINAPI float w_fmodf(float x, float y) { return fmodf(x, y); }
static WINAPI double w_ldexp(double x, int e) { return ldexp(x, e); }
static WINAPI double w_frexp(double x, int *e) { return frexp(x, e); }
static WINAPI double w_modf(double x, double *i) { return modf(x, i); }
static WINAPI double w_exp2(double x) { return exp(x * 0.69314718055994530942); }
static WINAPI double w_fmin(double a, double b) { return a < b ? a : b; }
static WINAPI double w_fmax(double a, double b) { return a > b ? a : b; }
static WINAPI int32_t w_lround(double x) { return (int32_t)round(x); }
static WINAPI long long w_llround(double x) { return (long long)round(x); }
static WINAPI double w_copysign(double x, double y) { return signbit(y) ? -fabs(x) : fabs(x); }
static WINAPI int w_finite(double x) { return isfinite(x); }
static WINAPI int w_isnan(double x) { return isnan(x); }
static WINAPI int w_fpclass(double x) { return isnan(x) ? 2 : isinf(x) ? (x < 0 ? 4 : 0x200) : 0x100; }
static WINAPI short w_dclass(double x) { return isnan(x) ? 2 : isinf(x) ? 1 : x == 0 ? 0 : -1; }
static WINAPI int w_dsign(double x) { return signbit(x) != 0; }

// --- set up before the program starts ---

extern void kernel32_start(void);

void crt_init(void) {
    ctype_init();
    iob[0] = (struct wfile){.f = stdin, .fd = 0};
    iob[1] = (struct wfile){.f = stdout, .fd = 1};
    iob[2] = (struct wfile){.f = stderr, .fd = 2};
    int n = 0;
    while (environ && environ[n]) n++;
    env_copy = calloc(n + 1, sizeof(char *));
    for (int i = 0; i < n; i++) env_copy[i] = environ[i];
    kernel32_start();
    char *(WINAPI * gcl)(void) = lookup_builtin("kernel32.dll", "GetCommandLineA");
    wchar16 *(WINAPI * gclw)(void) = lookup_builtin("kernel32.dll", "GetCommandLineW");
    acmdln = gcl();
    wcmdln = gclw();
}

extern void w_setjmp(void), w_longjmp(void);

#define X(name, fn) {name, (void *)fn}
// The functions msvcrt.dll and ucrtbase.dll both have
const struct export msvcrt_exports[] = {
    // startup and exit
    X("__getmainargs", w_getmainargs), X("__wgetmainargs", w_wgetmainargs), X("__set_app_type", w_set_app_type),
    X("__p__fmode", w_p_fmode), X("__p__commode", w_p_commode), X("__p___argc", w_p_argc),
    X("__p___argv", w_p_argv), X("__p___wargv", w_p_wargv), X("__p__environ", w_p_environ),
    X("__p__acmdln", w_p_acmdln), X("__p__wcmdln", w_p_wcmdln), X("_initterm", w_initterm),
    X("_initterm_e", w_initterm_e), X("_cexit", w_cexit), X("_c_exit", w_c_exit), X("_amsg_exit", w_amsg_exit),
    X("__setusermatherr", w_setusermatherr), X("_setusermatherr", w_setusermatherr), X("exit", w_exit),
    X("_exit", w__exit), X("_Exit", w__exit), X("abort", w_abort), X("atexit", w_atexit), X("_onexit", w_onexit),
    X("__dllonexit", w_dllonexit), X("_assert", w_assert), X("_wassert", w_wassert), X("_lock", w_lock),
    X("_unlock", w_unlock), X("__lconv_init", w_lconv_init), X("___lc_codepage_func", w_lc_codepage),
    X("___mb_cur_max_func", w_mb_cur_max_func), X("_errno", w_errno), X("__doserrno", w_doserrno),
    X("_controlfp", w_controlfp), X("_control87", w_controlfp), X("_controlfp_s", w_controlfp_s),
    X("_clearfp", w_clearfp), X("_statusfp", w_clearfp), X("_fpreset", w_fpreset), X("fesetround", w_clearfp),
    X("__C_specific_handler", w_c_specific_handler), X("_XcptFilter", w_xcpt_filter), X("_setjmp", w_setjmp),
    X("setjmp", w_setjmp), X("_setjmpex", w_setjmp), X("longjmp", w_longjmp), X("signal", w_signal),
    X("raise", w_raise), X("_set_fmode", w_set_fmode), X("_get_fmode", w_get_fmode),
    X("_beginthreadex", w_beginthreadex), X("_endthreadex", w_endthreadex),
    // data
    X("_fmode", &fmode_v), X("_commode", &commode_v), X("__initenv", &env_copy), X("_environ", &env_copy),
    X("__argc", &win_argc), X("__argv", &win_argv), X("_acmdln", &acmdln), X("_wcmdln", &wcmdln),
    X("_pctype", &pctype), X("__mb_cur_max", &mb_cur_max_v), X("_iob", iob),
    // stdio
    X("__iob_func", w_iob_func), X("__acrt_iob_func", w_acrt_iob_func), X("fopen", w_fopen), X("_wfopen", w_wfopen),
    X("fopen_s", w_fopen_s), X("freopen", w_freopen), X("_fdopen", w_fdopen), X("fclose", w_fclose),
    X("fflush", w_fflush), X("fwrite", w_fwrite), X("fread", w_fread), X("fputc", w_fputc), X("putc", w_fputc),
    X("_fputc_nolock", w_fputc), X("fputs", w_fputs), X("puts", w_puts), X("putchar", w_putchar),
    X("fgetc", w_fgetc), X("getc", w_fgetc), X("_fgetc_nolock", w_fgetc), X("getchar", w_getchar),
    X("ungetc", w_ungetc), X("fgets", w_fgets), X("fseek", w_fseek), X("_fseeki64", w_fseeki64),
    X("ftell", w_ftell), X("_ftelli64", w_ftelli64), X("rewind", w_rewind), X("feof", w_feof),
    X("ferror", w_ferror), X("clearerr", w_clearerr), X("_fileno", w_fileno), X("fileno", w_fileno),
    X("setvbuf", w_setvbuf), X("setbuf", w_setbuf), X("tmpfile", w_tmpfile), X("remove", w_remove),
    X("rename", w_rename), X("perror", w_perror), X("_setmode", w_setmode), X("_isatty", w_isatty),
    X("_lock_file", w_lock_file), X("_unlock_file", w_lock_file), X("printf", w_printf), X("fprintf", w_fprintf),
    X("vprintf", w_vprintf), X("vfprintf", w_vfprintf), X("sprintf", w_sprintf), X("vsprintf", w_vsprintf),
    X("_snprintf", w_snprintf_legacy), X("_vsnprintf", w_vsnprintf_legacy), X("snprintf", w_snprintf),
    X("vsnprintf", w_vsnprintf), X("_scprintf", w_scprintf), X("_vscprintf", w_vscprintf),
    X("wprintf", w_wprintf), X("vwprintf", w_vwprintf), X("fwprintf", w_fwprintf), X("vfwprintf", w_vfwprintf),
    X("_snwprintf", w_snwprintf), X("_vsnwprintf", w_vsnwprintf), X("swprintf", w_swprintf_old),
    X("_swprintf", w_swprintf_old), X("vswprintf", w_vswprintf), X("_vswprintf", w_vswprintf),
    X("fputws", w_fputws), X("fputwc", w_fputwc), X("putwc", w_fputwc), X("putwchar", w_putwchar),
    X("scanf", w_scanf), X("fscanf", w_fscanf), X("sscanf", w_sscanf), X("vfscanf", w_vfscanf),
    X("vsscanf", w_vsscanf),
    // io
    X("_open", w_open), X("_close", w_close), X("_read", w_read), X("_write", w_write), X("_lseek", w_lseek),
    X("_lseeki64", w_lseeki64), X("_dup", w_dup), X("_dup2", w_dup2), X("_access", w_access),
    X("_unlink", w_unlink), X("_mkdir", w_mkdir), X("_rmdir", w_rmdir), X("_chdir", w_chdir),
    X("_getcwd", w_getcwd), X("_get_osfhandle", w_get_osfhandle), X("_open_osfhandle", w_open_osfhandle),
    X("_stat64", w_stat64), X("_fstat64", w_fstat64), X("_stat64i32", w_stat64i32), X("_fstat64i32", w_fstat64i32),
    X("open", w_open), X("close", w_close), X("read", w_read), X("write", w_write), X("access", w_access),
    X("unlink", w_unlink), X("isatty", w_isatty), X("_sleep", w_sleep),
    // memory
    X("malloc", w_malloc), X("calloc", w_calloc), X("realloc", w_realloc), X("free", w_free),
    X("_aligned_malloc", w_aligned_malloc), X("_aligned_free", w_aligned_free), X("_expand", w_expand),
    // strings
    X("memcpy", w_memcpy), X("memmove", w_memmove), X("memset", w_memset), X("memcmp", w_memcmp),
    X("memchr", w_memchr), X("memcpy_s", w_memcpy_s), X("strlen", w_strlen), X("strnlen", w_strnlen),
    X("strcpy", w_strcpy), X("strncpy", w_strncpy), X("strcat", w_strcat), X("strncat", w_strncat),
    X("strcmp", w_strcmp), X("strncmp", w_strncmp), X("_stricmp", w_stricmp), X("_strnicmp", w_strnicmp),
    X("stricmp", w_stricmp), X("strnicmp", w_strnicmp), X("_strcmpi", w_stricmp), X("strcoll", w_strcoll),
    X("strchr", w_strchr), X("strrchr", w_strrchr), X("strstr", w_strstr), X("strspn", w_strspn),
    X("strcspn", w_strcspn), X("strpbrk", w_strpbrk), X("strtok", w_strtok), X("strtok_s", w_strtok_s),
    X("_strdup", w_strdup), X("strdup", w_strdup), X("strerror", w_strerror), X("strxfrm", w_strxfrm),
    X("_strlwr", w_strlwr), X("_strupr", w_strupr), X("strcpy_s", w_strcpy_s), X("strcat_s", w_strcat_s),
    X("strncpy_s", w_strncpy_s), X("atoi", w_atoi), X("atol", w_atol), X("atoll", w_atoll),
    X("_atoi64", w_atoll), X("atof", w_atof), X("strtod", w_strtod), X("strtof", w_strtof),
    X("strtol", w_strtol), X("strtoul", w_strtoul), X("strtoll", w_strtoll), X("strtoull", w_strtoull),
    X("_strtoi64", w_strtoll), X("_strtoui64", w_strtoull), X("abs", w_abs), X("labs", w_abs),
    X("llabs", w_llabs), X("_abs64", w_llabs), X("div", w_div), X("ldiv", w_div), X("_itoa", w_itoa),
    X("itoa", w_itoa), X("_ltoa", w_itoa), X("_i64toa", w_i64toa), X("_ultoa", w_ultoa), X("_ui64toa", w_ui64toa),
    X("rand", w_rand), X("srand", w_srand), X("rand_s", w_rand_s), X("qsort", w_qsort), X("bsearch", w_bsearch),
    X("getenv", w_getenv), X("_putenv", w_putenv), X("putenv", w_putenv), X("system", w_system),
    // ctype
    X("__pctype_func", w_pctype_func), X("_isctype", w_isctype), X("isalpha", w_isalpha), X("isdigit", w_isdigit),
    X("isalnum", w_isalnum), X("isspace", w_isspace), X("isupper", w_isupper), X("islower", w_islower),
    X("isxdigit", w_isxdigit), X("ispunct", w_ispunct), X("isprint", w_isprint), X("isgraph", w_isgraph),
    X("iscntrl", w_iscntrl), X("isblank", w_isblank), X("tolower", w_tolower), X("toupper", w_toupper),
    X("__isascii", w_isascii), X("isascii", w_isascii),
    // wide
    X("wcslen", w_wcslen), X("wcsnlen", w_wcsnlen), X("wcscpy", w_wcscpy), X("wcsncpy", w_wcsncpy),
    X("wcscat", w_wcscat), X("wcscmp", w_wcscmp), X("wcsncmp", w_wcsncmp), X("_wcsicmp", w_wcsicmp),
    X("wcschr", w_wcschr), X("wcsrchr", w_wcsrchr), X("wcsstr", w_wcsstr), X("_wcsdup", w_wcsdup),
    X("wcstombs", w_wcstombs), X("mbstowcs", w_mbstowcs), X("mbtowc", w_mbtowc), X("wctomb", w_wctomb),
    X("mblen", w_mblen), X("mbrtowc", w_mbrtowc), X("wcrtomb", w_wcrtomb), X("btowc", w_btowc),
    X("towlower", w_towlower), X("towupper", w_towupper), X("iswspace", w_iswspace), X("iswdigit", w_iswdigit),
    X("iswalpha", w_iswalpha), X("iswctype", w_iswctype), X("wcstol", w_wcstol), X("wcstoll", w_wcstoll),
    X("_wcstoi64", w_wcstoll), X("wcstod", w_wcstod), X("_wtoi", w_wtoi),
    // locale
    X("localeconv", w_localeconv), X("setlocale", w_setlocale), X("_wsetlocale", w_wsetlocale),
    X("_create_locale", w_create_locale), X("_free_locale", w_free_locale),
    // time
    X("time", w_time32), X("_time32", w_time32), X("_time64", w_time64), X("clock", w_clock),
    X("difftime", w_difftime32), X("_difftime32", w_difftime32), X("_difftime64", w_difftime64),
    X("localtime", w_localtime32), X("_localtime32", w_localtime32), X("_localtime64", w_localtime64),
    X("_localtime64_s", w_localtime64_s), X("gmtime", w_gmtime32), X("_gmtime32", w_gmtime32),
    X("_gmtime64", w_gmtime64), X("_gmtime64_s", w_gmtime64_s), X("mktime", w_mktime32),
    X("_mktime32", w_mktime32), X("_mktime64", w_mktime64), X("strftime", w_strftime), X("asctime", w_asctime),
    X("ctime", w_ctime32), X("_ctime32", w_ctime32), X("_ctime64", w_ctime64), X("_ftime64", w_ftime64),
    X("_ftime", w_ftime64),
    // math
    X("sin", w_sin), X("cos", w_cos), X("tan", w_tan), X("asin", w_asin), X("acos", w_acos), X("atan", w_atan),
    X("sinh", w_sinh), X("cosh", w_cosh), X("tanh", w_tanh), X("exp", w_exp), X("log", w_log),
    X("log10", w_log10), X("log2", w_log2), X("sqrt", w_sqrt), X("floor", w_floor), X("ceil", w_ceil),
    X("fabs", w_fabs), X("round", w_round), X("trunc", w_trunc), X("cbrt", w_cbrt), X("expm1", w_expm1),
    X("log1p", w_log1p), X("asinh", w_asinh), X("acosh", w_acosh), X("atanh", w_atanh), X("atan2", w_atan2),
    X("pow", w_pow), X("fmod", w_fmod), X("hypot", w_hypot), X("_hypot", w_hypot), X("remainder", w_remainder),
    X("nextafter", w_nextafter), X("_nextafter", w_nextafter), X("sinf", w_sinf), X("cosf", w_cosf),
    X("sqrtf", w_sqrtf), X("floorf", w_floorf), X("ceilf", w_ceilf), X("fabsf", w_fabsf), X("expf", w_expf),
    X("logf", w_logf), X("tanf", w_tanf), X("roundf", w_roundf), X("truncf", w_truncf), X("powf", w_powf),
    X("atan2f", w_atan2f), X("fmodf", w_fmodf), X("ldexp", w_ldexp), X("frexp", w_frexp), X("modf", w_modf),
    X("exp2", w_exp2), X("fmin", w_fmin), X("fmax", w_fmax), X("lround", w_lround), X("llround", w_llround),
    X("copysign", w_copysign), X("_copysign", w_copysign), X("_finite", w_finite), X("_isnan", w_isnan),
    X("_fpclass", w_fpclass), X("_dclass", w_dclass), X("_dsign", w_dsign),
    {0, 0}};

// The Universal CRT's own entry points (the rest are msvcrt's, above)
const struct export ucrt_exports[] = {
    X("__stdio_common_vfprintf", u_vfprintf), X("__stdio_common_vsprintf", u_vsprintf),
    X("__stdio_common_vsnprintf_s", u_vsnprintf_s), X("__stdio_common_vfwprintf", u_vfwprintf),
    X("__stdio_common_vswprintf", u_vswprintf), X("__stdio_common_vfscanf", u_vfscanf),
    X("__stdio_common_vsscanf", u_vsscanf), X("_configure_narrow_argv", u_configure_argv),
    X("_configure_wide_argv", u_configure_argv), X("_initialize_narrow_environment", u_initialize_env),
    X("_initialize_wide_environment", u_initialize_env), X("_get_initial_narrow_environment", u_initial_env),
    X("_get_initial_wide_environment", u_initial_wenv), X("_set_app_type", w_set_app_type),
    X("_seh_filter_exe", u_seh_filter_exe), X("_set_new_mode", u_set_new_mode),
    X("_configthreadlocale", u_configthreadlocale), X("_set_invalid_parameter_handler", u_set_invalid_parameter_handler),
    X("_invalid_parameter_noinfo", u_invalid_parameter_noinfo),
    X("_invalid_parameter_noinfo_noreturn", u_invalid_parameter_noinfo), X("terminate", u_terminate),
    X("_crt_atexit", u_crt_atexit), X("_crt_at_quick_exit", u_crt_atexit),
    X("_initialize_onexit_table", u_initialize_onexit_table), X("_register_onexit_function", u_register_onexit_function),
    X("_execute_onexit_table", u_execute_onexit_table),
    X("_register_thread_local_exe_atexit_callback", u_register_thread_local_exe_atexit_callback),
    X("__setusermatherr", w_setusermatherr), X("_errno", w_errno), X("__p___argc", w_p_argc),
    X("__p___argv", w_p_argv), X("__p___wargv", w_p_wargv), X("__p__environ", w_p_environ),
    X("_time64", w_time64), X("_set_fmode", w_set_fmode), X("__p__commode", w_p_commode),
    X("__p__fmode", w_p_fmode), X("__acrt_iob_func", w_acrt_iob_func), X("_cexit", w_cexit), X("_exit", w__exit),
    X("exit", w_exit), X("abort", w_abort), X("_initterm", w_initterm), X("_initterm_e", w_initterm_e),
    {0, 0}};
