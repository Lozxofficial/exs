// kernel32.dll (and the bits of ntdll, user32 and advapi32 console programs
// touch): files, console, memory, processes, threads and synchronization,
// on exs's system calls and pthreads.
#include "win.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TRUE 1
#define FALSE 0
#define INVALID_HANDLE ((HANDLE)(intptr_t)-1)

void set_last_error(DWORD e) {
    struct teb *t = teb_current();
    if (t) t->last_error = e;
}

DWORD errno_to_win(int e) {
    switch (e) {
    case 0: return ERROR_SUCCESS;
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES:
    case EPERM:
    case EROFS: return ERROR_ACCESS_DENIED;
    case EBADF: return ERROR_INVALID_HANDLE;
    case ENOMEM: return ERROR_NOT_ENOUGH_MEMORY;
    case EEXIST: return ERROR_FILE_EXISTS;
    case EINVAL: return ERROR_INVALID_PARAMETER;
    default: return ERROR_INVALID_FUNCTION;
    }
}

static DWORD fail_errno(void) {
    set_last_error(errno_to_win(errno));
    return 0;
}

// --- handles ---

enum { H_FREE, H_FILE, H_FIND, H_THREAD, H_EVENT, H_MUTEX, H_SEMAPHORE, H_HEAP };

struct find {
    DIR *dir;
    char dirpath[512];
    char pattern[256];
};

struct hobj {
    int type;
    int fd;
    struct find *find;
    // threads, events, mutexes, semaphores
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int signaled, manual, count, max;
    int owner, depth; // mutex
    DWORD exit_code;
    pthread_t thread;
};

#define MAX_HANDLES 1024
static struct hobj htab[MAX_HANDLES];
static pthread_mutex_t hlock = PTHREAD_MUTEX_INITIALIZER;

static HANDLE new_handle(int type) {
    pthread_mutex_lock(&hlock);
    for (int i = 3; i < MAX_HANDLES; i++)
        if (htab[i].type == H_FREE) {
            memset(&htab[i], 0, sizeof(htab[i]));
            htab[i].type = type;
            htab[i].fd = -1;
            pthread_mutex_init(&htab[i].lock, 0);
            pthread_cond_init(&htab[i].cond, 0);
            pthread_mutex_unlock(&hlock);
            return (HANDLE)(intptr_t)((i + 1) * 4);
        }
    pthread_mutex_unlock(&hlock);
    set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}

static struct hobj *hget(HANDLE h, int type) {
    intptr_t v = (intptr_t)h;
    if (v <= 0 || v % 4 || v / 4 > MAX_HANDLES) return 0;
    struct hobj *o = &htab[v / 4 - 1];
    if (o->type == H_FREE || (type && o->type != type)) return 0;
    return o;
}

int handle_fd(HANDLE h) {
    struct hobj *o = hget(h, H_FILE);
    return o ? o->fd : -1;
}

static HANDLE fd_handle(int fd) {
    HANDLE h = new_handle(H_FILE);
    if (h) hget(h, 0)->fd = fd;
    return h;
}

static void std_handles_init(void) {
    for (int i = 0; i < 3; i++) htab[i] = (struct hobj){.type = H_FILE, .fd = i};
}

static WINAPI HANDLE GetStdHandle(DWORD which) {
    int i = which == (DWORD)-10 ? 0 : which == (DWORD)-11 ? 1 : which == (DWORD)-12 ? 2 : -1;
    if (i < 0) return INVALID_HANDLE;
    return (HANDLE)(intptr_t)((i + 1) * 4);
}

static WINAPI BOOL SetStdHandle(DWORD which, HANDLE h) {
    int i = which == (DWORD)-10 ? 0 : which == (DWORD)-11 ? 1 : which == (DWORD)-12 ? 2 : -1;
    int fd = handle_fd(h);
    if (i < 0 || fd < 0) return FALSE;
    dup2(fd, i);
    return TRUE;
}

static WINAPI BOOL CloseHandle(HANDLE h) {
    struct hobj *o = hget(h, 0);
    if (!o) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if ((intptr_t)h <= 12) return TRUE; // the standard handles stay
    if (o->type == H_FILE) close(o->fd);
    if (o->type == H_FIND && o->find) {
        closedir(o->find->dir);
        free(o->find);
    }
    if (o->type == H_THREAD) pthread_detach(o->thread);
    o->type = H_FREE;
    return TRUE;
}

static WINAPI BOOL DuplicateHandle(HANDLE sp, HANDLE src, HANDLE tp, HANDLE *out, DWORD access, BOOL inherit,
                                   DWORD opts) {
    struct hobj *o = hget(src, 0);
    if (src == (HANDLE)(intptr_t)-2 || src == (HANDLE)(intptr_t)-1) {
        *out = src;
        return TRUE;
    }
    if (!o || o->type != H_FILE) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    int fd = dup(o->fd);
    if (fd < 0) return fail_errno();
    *out = fd_handle(fd);
    if (opts & 1) CloseHandle(src); // DUPLICATE_CLOSE_SOURCE
    return *out != 0;
}

// --- files ---

static void flush_for_fd(int fd);

static WINAPI BOOL WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *ov) {
    int fd = handle_fd(h);
    if (written) *written = 0;
    if (fd < 0) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    flush_for_fd(fd); // printf's buffered output comes first
    DWORD done = 0;
    while (done < n) {
        ssize_t r = write(fd, (const char *)buf + done, n - done);
        if (r < 0) {
            if (errno == EINTR) continue;
            return fail_errno();
        }
        done += r;
    }
    if (written) *written = done;
    return TRUE;
}

static WINAPI BOOL ReadFile(HANDLE h, void *buf, DWORD n, DWORD *got, void *ov) {
    int fd = handle_fd(h);
    if (got) *got = 0;
    if (fd < 0) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (fd <= 2) flush_for_fd(1);
    ssize_t r;
    do r = read(fd, buf, n);
    while (r < 0 && errno == EINTR);
    if (r < 0) return fail_errno();
    if (got) *got = r;
    return TRUE;
}

static int open_flags(DWORD access, DWORD disposition) {
    int fl = (access & 0x40000000) || (access & 0x10000000) ? ((access & 0x80000000) || (access & 0x10000000) ? O_RDWR : O_WRONLY)
                                                           : O_RDONLY;
    if (access & 2) fl = (fl == O_RDONLY) ? O_WRONLY : fl; // FILE_WRITE_DATA
    if ((access & 4) && fl == O_RDONLY) fl = O_WRONLY;      // FILE_APPEND_DATA
    switch (disposition) {
    case 1: fl |= O_CREAT | O_EXCL; break;  // CREATE_NEW
    case 2: fl |= O_CREAT | O_TRUNC; break; // CREATE_ALWAYS
    case 4: fl |= O_CREAT; break;           // OPEN_ALWAYS
    case 5: fl |= O_TRUNC; break;           // TRUNCATE_EXISTING
    default: break;                         // OPEN_EXISTING
    }
    return fl;
}

static WINAPI HANDLE CreateFileA(const char *name, DWORD acc, DWORD share, void *sa, DWORD disposition,
                                 DWORD attrs, HANDLE tmpl) {
    if (!strcmp(name, "CONOUT$")) return fd_handle(dup(1));
    if (!strcmp(name, "CONIN$")) return fd_handle(dup(0));
    if (!strcasecmp(name, "NUL")) name = "/dev/null";
    char *p = win_path(name);
    int existed = access(p, F_OK) == 0;
    int fd = open(p, open_flags(acc, disposition), 0644);
    free(p);
    if (fd < 0) {
        fail_errno();
        if (errno == EEXIST) set_last_error(ERROR_FILE_EXISTS);
        return INVALID_HANDLE;
    }
    HANDLE h = fd_handle(fd);
    // CREATE_ALWAYS and OPEN_ALWAYS say whether the file was there
    set_last_error((disposition == 2 || disposition == 4) && existed ? ERROR_ALREADY_EXISTS : 0);
    return h ? h : INVALID_HANDLE;
}

static WINAPI HANDLE CreateFileW(const wchar16 *name, DWORD access, DWORD share, void *sa, DWORD disposition,
                                 DWORD attrs, HANDLE tmpl) {
    char *n = w16_to_utf8(name, -1);
    HANDLE h = CreateFileA(n, access, share, sa, disposition, attrs, tmpl);
    free(n);
    return h;
}

static WINAPI DWORD SetFilePointer(HANDLE h, int32_t lo, int32_t *hi, DWORD method) {
    int fd = handle_fd(h);
    int64_t off = hi ? ((int64_t)*hi << 32) | (uint32_t)lo : lo;
    off_t r = lseek(fd, off, method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) {
        fail_errno();
        return 0xFFFFFFFF;
    }
    if (hi) *hi = (int32_t)(r >> 32);
    return (DWORD)r;
}

static WINAPI BOOL SetFilePointerEx(HANDLE h, int64_t off, int64_t *out, DWORD method) {
    off_t r = lseek(handle_fd(h), off, method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) return fail_errno();
    if (out) *out = r;
    return TRUE;
}

static WINAPI BOOL SetEndOfFile(HANDLE h) {
    int fd = handle_fd(h);
    off_t pos = lseek(fd, 0, SEEK_CUR);
    if (pos < 0 || ftruncate(fd, pos) < 0) return fail_errno();
    return TRUE;
}

static WINAPI DWORD GetFileSize(HANDLE h, DWORD *hi) {
    struct stat st;
    if (fstat(handle_fd(h), &st) < 0) {
        fail_errno();
        return 0xFFFFFFFF;
    }
    if (hi) *hi = (DWORD)((uint64_t)st.st_size >> 32);
    return (DWORD)st.st_size;
}

static WINAPI BOOL GetFileSizeEx(HANDLE h, int64_t *size) {
    struct stat st;
    if (fstat(handle_fd(h), &st) < 0) return fail_errno();
    *size = st.st_size;
    return TRUE;
}

static WINAPI DWORD GetFileType(HANDLE h) {
    int fd = handle_fd(h);
    if (fd < 0) return 0;
    if (isatty(fd)) return 2; // FILE_TYPE_CHAR
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode)) return 3; // FILE_TYPE_PIPE
    return 1;                                                   // FILE_TYPE_DISK
}

static WINAPI BOOL FlushFileBuffers(HANDLE h) { return TRUE; }

static int64_t unix_to_filetime(time_t t, long ns) { return ((int64_t)t + 11644473600LL) * 10000000 + ns / 100; }

static DWORD attrs_of(const struct stat *st, const char *name) {
    DWORD a = S_ISDIR(st->st_mode) ? 0x10 : 0x20; // DIRECTORY or ARCHIVE
    if (name && name[0] == '.' && name[1] && name[1] != '.') a |= 2; // HIDDEN
    return a;
}

static WINAPI DWORD GetFileAttributesA(const char *name) {
    char *p = win_path(name);
    struct stat st;
    int r = stat(p, &st);
    free(p);
    if (r < 0) {
        fail_errno();
        return 0xFFFFFFFF;
    }
    return attrs_of(&st, 0);
}

static WINAPI DWORD GetFileAttributesW(const wchar16 *name) {
    char *n = w16_to_utf8(name, -1);
    DWORD r = GetFileAttributesA(n);
    free(n);
    return r;
}

static WINAPI BOOL DeleteFileA(const char *name) {
    char *p = win_path(name);
    int r = unlink(p);
    free(p);
    return r < 0 ? fail_errno() : TRUE;
}

static WINAPI BOOL DeleteFileW(const wchar16 *name) {
    char *n = w16_to_utf8(name, -1);
    BOOL r = DeleteFileA(n);
    free(n);
    return r;
}

static WINAPI BOOL CreateDirectoryA(const char *name, void *sa) {
    char *p = win_path(name);
    int r = mkdir(p, 0755);
    free(p);
    if (r < 0 && errno == EEXIST) {
        set_last_error(ERROR_ALREADY_EXISTS);
        return FALSE;
    }
    return r < 0 ? fail_errno() : TRUE;
}

static WINAPI BOOL CreateDirectoryW(const wchar16 *name, void *sa) {
    char *n = w16_to_utf8(name, -1);
    BOOL r = CreateDirectoryA(n, sa);
    free(n);
    return r;
}

static WINAPI BOOL RemoveDirectoryA(const char *name) {
    char *p = win_path(name);
    int r = rmdir(p);
    free(p);
    return r < 0 ? fail_errno() : TRUE;
}

static WINAPI BOOL MoveFileA(const char *from, const char *to) {
    char *a = win_path(from), *b = win_path(to);
    int r = rename(a, b);
    free(a);
    free(b);
    return r < 0 ? fail_errno() : TRUE;
}

static WINAPI BOOL MoveFileExA(const char *from, const char *to, DWORD flags) {
    if (!to) return DeleteFileA(from);
    return MoveFileA(from, to);
}

static WINAPI BOOL CopyFileA(const char *from, const char *to, BOOL fail_if_exists) {
    char *a = win_path(from), *b = win_path(to);
    int in = open(a, O_RDONLY), out = -1;
    if (in >= 0) out = open(b, O_WRONLY | O_CREAT | O_TRUNC | (fail_if_exists ? O_EXCL : 0), 0644);
    free(a);
    free(b);
    if (in < 0 || out < 0) {
        fail_errno();
        if (in >= 0) close(in);
        return FALSE;
    }
    char buf[4096];
    ssize_t n;
    while ((n = read(in, buf, sizeof(buf))) > 0) write(out, buf, n);
    close(in);
    close(out);
    return TRUE;
}

// FindFirstFile: a directory listing filtered by a pattern of * and ?
static int wild_match(const char *p, const char *s) {
    if (!*p) return !*s;
    if (*p == '*') return wild_match(p + 1, s) || (*s && wild_match(p, s + 1));
    if (!*s) return 0;
    char a = *p, b = *s;
    if (a >= 'A' && a <= 'Z') a += 32;
    if (b >= 'A' && b <= 'Z') b += 32;
    return (*p == '?' || a == b) && wild_match(p + 1, s + 1);
}

struct find_data_a { // WIN32_FIND_DATAA
    DWORD attrs;
    int64_t created, accessed, written;
    DWORD size_hi, size_lo, r0, r1;
    char name[260];
    char alt[14];
} __attribute__((packed, aligned(4)));

static int find_next(struct find *f, struct find_data_a *out) {
    struct dirent *e;
    while ((e = readdir(f->dir))) {
        if (!wild_match(f->pattern, e->d_name)) continue;
        char path[800];
        snprintf(path, sizeof(path), "%s/%s", f->dirpath, e->d_name);
        struct stat st;
        memset(out, 0, sizeof(*out));
        if (stat(path, &st) == 0) {
            out->attrs = attrs_of(&st, e->d_name);
            out->size_lo = (DWORD)st.st_size;
            out->size_hi = (DWORD)((uint64_t)st.st_size >> 32);
            out->written = out->accessed = out->created = unix_to_filetime(st.st_mtime, 0);
        } else {
            out->attrs = 0x20;
        }
        snprintf(out->name, sizeof(out->name), "%s", e->d_name);
        return 1;
    }
    return 0;
}

static WINAPI HANDLE FindFirstFileA(const char *spec, struct find_data_a *out) {
    char *p = win_path(spec);
    struct find *f = calloc(1, sizeof(*f));
    char *slash = strrchr(p, '/');
    if (slash) {
        *slash = 0;
        snprintf(f->dirpath, sizeof(f->dirpath), "%s", *p ? p : "/");
        snprintf(f->pattern, sizeof(f->pattern), "%s", slash + 1);
    } else {
        snprintf(f->dirpath, sizeof(f->dirpath), ".");
        snprintf(f->pattern, sizeof(f->pattern), "%s", p);
    }
    free(p);
    if (!strcmp(f->pattern, "*.*")) strcpy(f->pattern, "*");
    if (!(f->dir = opendir(f->dirpath))) {
        free(f);
        fail_errno();
        return INVALID_HANDLE;
    }
    if (!find_next(f, out)) {
        closedir(f->dir);
        free(f);
        set_last_error(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE;
    }
    HANDLE h = new_handle(H_FIND);
    hget(h, 0)->find = f;
    return h;
}

static WINAPI BOOL FindNextFileA(HANDLE h, struct find_data_a *out) {
    struct hobj *o = hget(h, H_FIND);
    if (!o) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (find_next(o->find, out)) return TRUE;
    set_last_error(ERROR_NO_MORE_FILES);
    return FALSE;
}

struct find_data_w {
    DWORD attrs;
    int64_t created, accessed, written;
    DWORD size_hi, size_lo, r0, r1;
    wchar16 name[260];
    wchar16 alt[14];
} __attribute__((packed, aligned(4)));

static void find_a_to_w(const struct find_data_a *a, struct find_data_w *w) {
    memset(w, 0, sizeof(*w));
    memcpy(w, a, offsetof(struct find_data_a, name));
    wchar16 *n = utf8_to_w16(a->name, -1);
    size_t len = w16len(n);
    if (len > 259) len = 259;
    memcpy(w->name, n, len * 2);
    free(n);
}

static WINAPI HANDLE FindFirstFileW(const wchar16 *spec, struct find_data_w *out) {
    char *s = w16_to_utf8(spec, -1);
    struct find_data_a a;
    HANDLE h = FindFirstFileA(s, &a);
    free(s);
    if (h != INVALID_HANDLE) find_a_to_w(&a, out);
    return h;
}

static WINAPI BOOL FindNextFileW(HANDLE h, struct find_data_w *out) {
    struct find_data_a a;
    if (!FindNextFileA(h, &a)) return FALSE;
    find_a_to_w(&a, out);
    return TRUE;
}

static WINAPI BOOL FindClose(HANDLE h) { return CloseHandle(h); }

// Paths handed to the program look like Windows ones: Z:\dir\file.
static DWORD to_win_path(const char *unix_path, char *buf, DWORD size) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "Z:%s", unix_path);
    for (char *c = tmp; *c; c++)
        if (*c == '/') *c = '\\';
    DWORD n = strlen(tmp);
    if (n + 1 > size) return n + 1;
    memcpy(buf, tmp, n + 1);
    return n;
}

static DWORD a_to_w_out(const char *s, DWORD n, wchar16 *buf, DWORD size) {
    wchar16 *w = utf8_to_w16(s, -1);
    DWORD len = w16len(w);
    if (len + 1 > size) {
        free(w);
        return len + 1;
    }
    memcpy(buf, w, (len + 1) * 2);
    free(w);
    return len;
}

static WINAPI DWORD GetCurrentDirectoryA(DWORD size, char *buf) {
    char cwd[1024];
    if (!getcwd(cwd, sizeof(cwd))) return fail_errno();
    return to_win_path(cwd, buf, size);
}

static WINAPI DWORD GetCurrentDirectoryW(DWORD size, wchar16 *buf) {
    char tmp[1100];
    DWORD n = GetCurrentDirectoryA(sizeof(tmp), tmp);
    if (!n) return 0;
    return a_to_w_out(tmp, n, buf, size);
}

static WINAPI BOOL SetCurrentDirectoryA(const char *dir) {
    char *p = win_path(dir);
    int r = chdir(p);
    free(p);
    return r < 0 ? fail_errno() : TRUE;
}

static WINAPI BOOL SetCurrentDirectoryW(const wchar16 *dir) {
    char *d = w16_to_utf8(dir, -1);
    BOOL r = SetCurrentDirectoryA(d);
    free(d);
    return r;
}

static WINAPI DWORD GetFullPathNameA(const char *name, DWORD size, char *buf, char **filepart) {
    char *p = win_path(name), full[1024];
    if (p[0] == '/') snprintf(full, sizeof(full), "%s", p);
    else {
        char cwd[512];
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "/");
        snprintf(full, sizeof(full), "%s/%s", strcmp(cwd, "/") ? cwd : "", p);
    }
    free(p);
    DWORD n = to_win_path(full, buf, size);
    if (n < size && filepart) {
        char *b = strrchr(buf, '\\');
        *filepart = b ? b + 1 : buf;
    }
    return n;
}

static WINAPI DWORD GetTempPathA(DWORD size, char *buf) { return to_win_path("/tmp/", buf, size); }

static WINAPI DWORD GetModuleFileNameA(void *mod, char *buf, DWORD size) {
    struct module *m = module_from_handle(mod);
    if (!m) {
        set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    char full[1024];
    const char *path = m->path[0] ? m->path : m->name;
    if (path[0] != '/' && m->path[0]) {
        char cwd[512];
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "");
        snprintf(full, sizeof(full), "%s/%s", strcmp(cwd, "/") ? cwd : "", path);
    } else if (!m->path[0]) {
        snprintf(full, sizeof(full), "/windows/system32/%s", m->name);
    } else {
        snprintf(full, sizeof(full), "%s", path);
    }
    DWORD n = to_win_path(full, buf, size);
    if (n >= size) { // truncated, as Windows does
        if (size) {
            char tmp[1100];
            to_win_path(full, tmp, sizeof(tmp));
            memcpy(buf, tmp, size - 1);
            buf[size - 1] = 0;
        }
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return size;
    }
    return n;
}

static WINAPI DWORD GetModuleFileNameW(void *mod, wchar16 *buf, DWORD size) {
    char tmp[1100];
    DWORD n = GetModuleFileNameA(mod, tmp, sizeof(tmp));
    if (!n) return 0;
    DWORD r = a_to_w_out(tmp, n, buf, size);
    if (r >= size) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return size;
    }
    return r;
}

// --- console ---

static WINAPI BOOL GetConsoleMode(HANDLE h, DWORD *mode) {
    int fd = handle_fd(h);
    if (fd < 0 || !isatty(fd)) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    *mode = fd == 0 ? 0x7 : 0x3;
    return TRUE;
}

static WINAPI BOOL SetConsoleMode(HANDLE h, DWORD mode) { return TRUE; }

static WINAPI BOOL WriteConsoleA(HANDLE h, const char *buf, DWORD n, DWORD *written, void *r) {
    return WriteFile(h, buf, n, written, 0);
}

static WINAPI BOOL WriteConsoleW(HANDLE h, const wchar16 *buf, DWORD n, DWORD *written, void *r) {
    char *s = w16_to_utf8(buf, n);
    BOOL ok = WriteFile(h, s, strlen(s), 0, 0);
    free(s);
    if (written) *written = ok ? n : 0;
    return ok;
}

static WINAPI BOOL ReadConsoleA(HANDLE h, char *buf, DWORD n, DWORD *got, void *ctl) {
    return ReadFile(h, buf, n, got, 0);
}

static WINAPI BOOL ReadConsoleW(HANDLE h, wchar16 *buf, DWORD n, DWORD *got, void *ctl) {
    char tmp[1024];
    DWORD g = 0;
    if (!ReadFile(h, tmp, n < sizeof(tmp) ? n : sizeof(tmp), &g, 0)) return FALSE;
    wchar16 *w = utf8_to_w16(tmp, g);
    DWORD len = w16len(w);
    memcpy(buf, w, len * 2);
    free(w);
    if (got) *got = len;
    return TRUE;
}

static WINAPI DWORD GetConsoleCP(void) { return 65001; }
static WINAPI BOOL SetConsoleCP(DWORD cp) { return TRUE; }
static WINAPI BOOL SetConsoleTitleA(const char *t) { return TRUE; }
static WINAPI BOOL SetConsoleTitleW(const wchar16 *t) { return TRUE; }
static WINAPI void *GetConsoleWindow(void) { return 0; }
static WINAPI BOOL SetConsoleCtrlHandler(void *fn, BOOL add) { return TRUE; }
static WINAPI BOOL AllocConsole(void) { return TRUE; }
static WINAPI BOOL FreeConsole(void) { return TRUE; }
static WINAPI BOOL AttachConsole(DWORD pid) { return TRUE; }
static WINAPI BOOL FlushConsoleInputBuffer(HANDLE h) { return TRUE; }

struct screen_info { // CONSOLE_SCREEN_BUFFER_INFO
    int16_t size_x, size_y, cur_x, cur_y;
    uint16_t attrs;
    int16_t left, top, right, bottom;
    int16_t max_x, max_y;
};

static uint16_t console_attrs = 7;

static WINAPI BOOL GetConsoleScreenBufferInfo(HANDLE h, struct screen_info *i) {
    int fd = handle_fd(h);
    if (fd < 0 || !isatty(fd)) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    *i = (struct screen_info){80, 25, 0, 0, console_attrs, 0, 0, 79, 24, 80, 25};
    return TRUE;
}

// Console colors become ANSI escape codes, which exs's terminals understand.
static WINAPI BOOL SetConsoleTextAttribute(HANDLE h, uint16_t attrs) {
    static const int ansi[8] = {0, 4, 2, 6, 1, 5, 3, 7}; // Windows BGR bits -> ANSI RGB order
    int fd = handle_fd(h);
    if (fd < 0) return FALSE;
    console_attrs = attrs;
    char seq[32];
    int fg = ansi[attrs & 7] + ((attrs & 8) ? 90 : 30), bg = ansi[(attrs >> 4) & 7] + ((attrs & 0x80) ? 100 : 40);
    int n = attrs == 7 ? snprintf(seq, sizeof(seq), "\033[0m") : snprintf(seq, sizeof(seq), "\033[%d;%dm", fg, bg);
    flush_for_fd(fd);
    write(fd, seq, n);
    return TRUE;
}

static WINAPI BOOL SetConsoleCursorPosition(HANDLE h, uint32_t coord) {
    int fd = handle_fd(h);
    char seq[32];
    int n = snprintf(seq, sizeof(seq), "\033[%d;%dH", (int)(coord >> 16) + 1, (int)(coord & 0xFFFF) + 1);
    flush_for_fd(fd);
    write(fd, seq, n);
    return TRUE;
}

// --- memory ---

#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_RELEASE 0x8000

static int prot_of(DWORD p) {
    if (p & 0xF0) return PROT_READ | PROT_EXEC | ((p & 0xC0) ? PROT_WRITE : 0);
    if (p & 0x0C) return PROT_READ | PROT_WRITE;
    if (p & 0x02) return PROT_READ;
    return PROT_NONE;
}

// Reserved address space without memory behind it: exs maps pages when they
// are allocated, so a reservation is only a range nobody else gets, and
// committing maps that part of it.
struct region {
    uint64_t base, size;
};
static struct region regions[512];
static uint64_t reserve_next = 0x300000000000ull;
static pthread_mutex_t vlock = PTHREAD_MUTEX_INITIALIZER;

static struct region *region_of(uint64_t a) {
    for (int i = 0; i < 512; i++)
        if (regions[i].size && a >= regions[i].base && a < regions[i].base + regions[i].size) return &regions[i];
    return 0;
}

static WINAPI void *VirtualAlloc(void *addr, size_t size, DWORD type, DWORD prot) {
    size = (size + 0xFFF) & ~(size_t)0xFFF;
    if (!size) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    pthread_mutex_lock(&vlock);
    void *r = 0;
    if (addr && region_of((uint64_t)addr)) { // committing part of a reservation
        uint64_t a = (uint64_t)addr & ~0xFFFull;
        r = mmap((void *)a, size, prot_of(prot) | PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (r == MAP_FAILED) r = 0;
        else r = addr;
    } else if (!(type & MEM_COMMIT)) { // a reservation only
        uint64_t a = addr ? (uint64_t)addr & ~0xFFFFull : reserve_next;
        if (!addr) reserve_next += (size + 0xFFFF) & ~0xFFFFull;
        for (int i = 0; i < 512; i++)
            if (!regions[i].size) {
                regions[i] = (struct region){a, size};
                r = (void *)a;
                break;
            }
    } else {
        r = mmap(0, size, prot_of(prot) | PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (r == MAP_FAILED) r = 0;
        else
            for (int i = 0; i < 512; i++)
                if (!regions[i].size) {
                    regions[i] = (struct region){(uint64_t)r, size};
                    break;
                }
    }
    pthread_mutex_unlock(&vlock);
    if (!r) set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return r;
}

static WINAPI BOOL VirtualFree(void *addr, size_t size, DWORD type) {
    pthread_mutex_lock(&vlock);
    struct region *rg = region_of((uint64_t)addr);
    if (type & MEM_RELEASE) {
        if (rg) {
            munmap((void *)rg->base, rg->size);
            rg->size = 0;
        }
    } else if (size) { // decommit: the pages go, the range stays reserved
        munmap(addr, size);
    }
    pthread_mutex_unlock(&vlock);
    return TRUE;
}

static WINAPI BOOL VirtualProtect(void *addr, size_t size, DWORD prot, DWORD *old) {
    if (old) *old = 0x40; // PAGE_EXECUTE_READWRITE: how exwin maps images
    uint64_t a = (uint64_t)addr & ~0xFFFull;
    size = ((uint64_t)addr + size - a + 0xFFF) & ~0xFFFull;
    if (prot & 0xF0) prot |= 0x40; // executable pages stay writable while being fixed up
    mprotect((void *)a, size, prot_of(prot) | PROT_READ);
    return TRUE;
}

struct mbi { // MEMORY_BASIC_INFORMATION
    void *base, *alloc_base;
    DWORD alloc_protect;
    DWORD pad0;
    size_t region_size;
    DWORD state, protect, type, pad1;
};

static WINAPI size_t VirtualQuery(const void *addr, struct mbi *out, size_t len) {
    if (len < sizeof(*out)) return 0;
    uint64_t a = (uint64_t)addr & ~0xFFFull;
    memset(out, 0, sizeof(*out));
    out->base = (void *)a;
    out->state = MEM_COMMIT;
    out->protect = out->alloc_protect = 0x40;
    out->region_size = 0x1000;
    out->type = 0x20000; // MEM_PRIVATE
    for (struct module *m = modules; m; m = m->next)
        if (!m->exports && a >= (uint64_t)m->base && a < (uint64_t)m->base + m->size) {
            out->alloc_base = m->base;
            out->region_size = (uint64_t)m->base + m->size - a;
            out->type = 0x1000000; // MEM_IMAGE
            return sizeof(*out);
        }
    struct region *rg = region_of(a);
    out->alloc_base = rg ? (void *)rg->base : (void *)a;
    if (rg) out->region_size = rg->base + rg->size - a;
    return sizeof(*out);
}

// heaps: HeapAlloc blocks carry their size, for HeapSize and HeapReAlloc
#define HEAP_ZERO_MEMORY 8
static char process_heap_tag;

static WINAPI HANDLE GetProcessHeap(void) { return &process_heap_tag; }
static WINAPI HANDLE HeapCreate(DWORD opts, size_t init, size_t max) { return &process_heap_tag; }
static WINAPI BOOL HeapDestroy(HANDLE h) { return TRUE; }

static WINAPI void *HeapAlloc(HANDLE heap, DWORD flags, size_t size) {
    size_t *p = (flags & HEAP_ZERO_MEMORY) ? calloc(1, size + 16) : malloc(size + 16);
    if (!p) {
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    p[0] = size;
    return p + 2;
}

static WINAPI BOOL HeapFree(HANDLE heap, DWORD flags, void *mem) {
    if (mem) free((size_t *)mem - 2);
    return TRUE;
}

static WINAPI size_t HeapSize(HANDLE heap, DWORD flags, const void *mem) { return ((const size_t *)mem)[-2]; }

static WINAPI void *HeapReAlloc(HANDLE heap, DWORD flags, void *mem, size_t size) {
    if (!mem) return HeapAlloc(heap, flags, size);
    size_t old = ((size_t *)mem)[-2];
    size_t *p = realloc((size_t *)mem - 2, size + 16);
    if (!p) {
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    if ((flags & HEAP_ZERO_MEMORY) && size > old) memset((char *)(p + 2) + old, 0, size - old);
    p[0] = size;
    return p + 2;
}

static WINAPI BOOL HeapValidate(HANDLE h, DWORD f, const void *m) { return TRUE; }
static WINAPI BOOL HeapSetInformation(HANDLE h, int c, void *i, size_t n) { return TRUE; }

static WINAPI void *LocalAlloc(DWORD flags, size_t size) { return HeapAlloc(0, (flags & 0x40) ? 8 : 0, size); }
static WINAPI void *LocalFree(void *mem) {
    HeapFree(0, 0, mem);
    return 0;
}
static WINAPI void *LocalReAlloc(void *mem, size_t size, DWORD flags) { return HeapReAlloc(0, (flags & 0x40) ? 8 : 0, mem, size); }
static WINAPI void *GlobalAlloc(DWORD flags, size_t size) { return LocalAlloc(flags, size); }
static WINAPI void *GlobalFree(void *mem) { return LocalFree(mem); }
static WINAPI void *GlobalLock(void *mem) { return mem; }
static WINAPI BOOL GlobalUnlock(void *mem) { return TRUE; }

// --- the process ---

static char *cmdline_a;
static wchar16 *cmdline_w;

static void build_cmdline(void) {
    struct outbuf o = {0};
    for (int i = 0; i < win_argc; i++) {
        if (i) ob_putc(&o, ' ');
        const char *a = win_argv[i];
        int quote = !*a || strpbrk(a, " \t\"");
        if (quote) ob_putc(&o, '"');
        for (; *a; a++) {
            if (*a == '"') ob_putc(&o, '\\');
            ob_putc(&o, *a);
        }
        if (quote) ob_putc(&o, '"');
    }
    if (!o.buf) ob_puts(&o, "", 0);
    cmdline_a = o.buf;
    cmdline_w = utf8_to_w16(cmdline_a, -1);
}

static WINAPI char *GetCommandLineA(void) { return cmdline_a; }
static WINAPI wchar16 *GetCommandLineW(void) { return cmdline_w; }

static WINAPI void ExitProcess(DWORD code) { win_exit((int)code); }

static WINAPI BOOL TerminateProcess(HANDLE h, DWORD code) {
    if (h == (HANDLE)(intptr_t)-1) win_exit((int)code);
    set_last_error(ERROR_ACCESS_DENIED);
    return FALSE;
}

static WINAPI HANDLE GetCurrentProcess(void) { return (HANDLE)(intptr_t)-1; }
static WINAPI HANDLE GetCurrentThread(void) { return (HANDLE)(intptr_t)-2; }
static WINAPI DWORD GetCurrentProcessId(void) { return getpid(); }
static WINAPI DWORD GetCurrentThreadId(void) {
    struct teb *t = teb_current();
    return t ? (DWORD)t->tid : 0;
}

static WINAPI BOOL GetExitCodeProcess(HANDLE h, DWORD *code) {
    *code = 259; // STILL_ACTIVE
    return TRUE;
}

static WINAPI DWORD GetLastError(void) {
    struct teb *t = teb_current();
    return t ? t->last_error : 0;
}
static WINAPI void SetLastError(DWORD e) { set_last_error(e); }
static WINAPI DWORD SetErrorMode(DWORD m) { return 0; }
static WINAPI DWORD GetErrorMode(void) { return 0; }

static WINAPI DWORD GetEnvironmentVariableA(const char *name, char *buf, DWORD size) {
    const char *v = getenv(name);
    if (!v) {
        set_last_error(ERROR_ENVVAR_NOT_FOUND);
        return 0;
    }
    DWORD n = strlen(v);
    if (n + 1 > size) return n + 1;
    memcpy(buf, v, n + 1);
    return n;
}

static WINAPI DWORD GetEnvironmentVariableW(const wchar16 *name, wchar16 *buf, DWORD size) {
    char *n = w16_to_utf8(name, -1);
    const char *v = getenv(n);
    free(n);
    if (!v) {
        set_last_error(ERROR_ENVVAR_NOT_FOUND);
        return 0;
    }
    return a_to_w_out(v, strlen(v), buf, size);
}

static WINAPI BOOL SetEnvironmentVariableA(const char *name, const char *value) {
    if (value) setenv(name, value, 1);
    else unsetenv(name);
    return TRUE;
}

static WINAPI BOOL SetEnvironmentVariableW(const wchar16 *name, const wchar16 *value) {
    char *n = w16_to_utf8(name, -1), *v = value ? w16_to_utf8(value, -1) : 0;
    SetEnvironmentVariableA(n, v);
    free(n);
    free(v);
    return TRUE;
}

// "A=1\0B=2\0\0"
static WINAPI char *GetEnvironmentStringsA(void) {
    struct outbuf o = {0};
    for (char **e = environ; e && *e; e++) ob_puts(&o, *e, strlen(*e) + 1);
    ob_putc(&o, 0);
    return o.buf;
}

static WINAPI wchar16 *GetEnvironmentStringsW(void) {
    char *a = GetEnvironmentStringsA();
    size_t n = 0;
    while (a[n] || a[n + 1]) n++;
    n += 2;
    wchar16 *w = malloc(n * 2);
    // each string on its own, as they are separated by zeros
    size_t wi = 0;
    for (size_t i = 0; i < n;) {
        size_t len = strlen(a + i);
        wchar16 *s = utf8_to_w16(a + i, len);
        size_t wl = w16len(s);
        w = realloc(w, (wi + wl + 2) * 2);
        memcpy(w + wi, s, (wl + 1) * 2);
        wi += wl + 1;
        free(s);
        i += len + 1;
        if (!len) break;
    }
    w[wi] = 0;
    free(a);
    return w;
}

static WINAPI BOOL FreeEnvironmentStringsA(char *p) {
    free(p);
    return TRUE;
}
static WINAPI BOOL FreeEnvironmentStringsW(wchar16 *p) {
    free(p);
    return TRUE;
}

static WINAPI DWORD ExpandEnvironmentStringsA(const char *src, char *dst, DWORD size) {
    struct outbuf o = {0};
    for (const char *s = src; *s; s++) {
        const char *end;
        if (*s == '%' && (end = strchr(s + 1, '%'))) {
            char name[256];
            snprintf(name, sizeof(name), "%.*s", (int)(end - s - 1), s + 1);
            const char *v = getenv(name);
            if (v) {
                ob_puts(&o, v, strlen(v));
                s = end;
                continue;
            }
        }
        ob_putc(&o, *s);
    }
    ob_putc(&o, 0);
    DWORD n = o.len;
    if (n <= size) memcpy(dst, o.buf, n);
    free(o.buf);
    return n;
}

struct startup_info { // STARTUPINFOA/W
    DWORD cb;
    void *reserved, *desktop, *title;
    DWORD x, y, xsize, ysize, xchars, ychars, fill, flags;
    uint16_t show, cb2;
    void *reserved2;
    HANDLE in, out, err;
};

static WINAPI void GetStartupInfoA(struct startup_info *si) {
    memset(si, 0, sizeof(*si));
    si->cb = sizeof(*si);
    si->in = GetStdHandle(-10);
    si->out = GetStdHandle(-11);
    si->err = GetStdHandle(-12);
}

static WINAPI void *GetModuleHandleA(const char *name) {
    if (!name) return main_module->base;
    struct module *m = find_module(name);
    if (!m && lookup_builtin(name, "")) m = load_library(name);
    if (!m) {
        char n[64];
        snprintf(n, sizeof(n), "%s", name);
        for (char *c = n; *c; c++) *c = (*c >= 'A' && *c <= 'Z') ? *c + 32 : *c;
        // built-in DLLs are "loaded" from the start, as on Windows
        if (strstr(n, "kernel32") || strstr(n, "ntdll") || strstr(n, "msvcrt") || strstr(n, "kernelbase") ||
            strstr(n, "ucrtbase"))
            m = load_library(name);
    }
    if (!m) {
        set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    return m->base;
}

static WINAPI void *GetModuleHandleW(const wchar16 *name) {
    if (!name) return main_module->base;
    char *n = w16_to_utf8(name, -1);
    void *r = GetModuleHandleA(n);
    free(n);
    return r;
}

static WINAPI BOOL GetModuleHandleExW(DWORD flags, const wchar16 *name, void **out) {
    if (flags & 4) { // FROM_ADDRESS
        for (struct module *m = modules; m; m = m->next)
            if (!m->exports && (uint64_t)name >= (uint64_t)m->base && (uint64_t)name < (uint64_t)m->base + m->size) {
                *out = m->base;
                return TRUE;
            }
        *out = main_module->base;
        return TRUE;
    }
    *out = GetModuleHandleW(name);
    return *out != 0;
}

static WINAPI void *LoadLibraryA(const char *name) {
    struct module *m = load_library(name);
    if (!m) {
        set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    attach_modules();
    return m->base;
}

static WINAPI void *LoadLibraryW(const wchar16 *name) {
    char *n = w16_to_utf8(name, -1);
    void *r = LoadLibraryA(n);
    free(n);
    return r;
}

static WINAPI void *LoadLibraryExA(const char *name, HANDLE f, DWORD flags) { return LoadLibraryA(name); }
static WINAPI void *LoadLibraryExW(const wchar16 *name, HANDLE f, DWORD flags) { return LoadLibraryW(name); }
static WINAPI BOOL FreeLibrary(void *m) { return TRUE; }

static WINAPI void *GetProcAddress(void *mod, const char *name) {
    struct module *m = module_from_handle(mod);
    void *p = 0;
    if (m) p = (uintptr_t)name < 0x10000 ? module_export(m, 0, (int)(uintptr_t)name) : module_export(m, name, 0);
    if (!p) set_last_error(ERROR_PROC_NOT_FOUND);
    return p;
}

// Windows 10 22H2, as far as programs asking can tell
struct os_version_a {
    DWORD size, major, minor, build, platform;
    char csd[128];
};

static WINAPI BOOL GetVersionExA(struct os_version_a *v) {
    v->major = 10;
    v->minor = 0;
    v->build = 19045;
    v->platform = 2;
    v->csd[0] = 0;
    return TRUE;
}

static WINAPI BOOL GetVersionExW(struct os_version_a *v) {
    v->major = 10;
    v->minor = 0;
    v->build = 19045;
    v->platform = 2;
    memset(v->csd, 0, 2);
    return TRUE;
}

static WINAPI DWORD GetVersion(void) { return 10 | (19045u << 16); }

struct system_info {
    uint16_t arch, reserved;
    DWORD page_size;
    void *min_addr, *max_addr;
    uint64_t cpu_mask;
    DWORD ncpu, cpu_type, granularity;
    uint16_t level, revision;
};

static WINAPI void GetSystemInfo(struct system_info *si) {
    memset(si, 0, sizeof(*si));
    si->arch = 9; // AMD64
    si->page_size = 4096;
    si->min_addr = (void *)0x10000;
    si->max_addr = (void *)0x7FFFFFFEFFFFull;
    si->cpu_mask = 1;
    si->ncpu = 1;
    si->cpu_type = 8664;
    si->granularity = 0x10000;
    si->level = 6;
}

static WINAPI BOOL IsProcessorFeaturePresent(DWORD f) {
    // the x86-64 baseline: SSE, SSE2, SSE3, cmpxchg16b, NX, RDTSC
    return f == 6 || f == 10 || f == 13 || f == 3 || f == 12 || f == 8 || f == 17;
}

static WINAPI BOOL IsDebuggerPresent(void) { return FALSE; }

static WINAPI void OutputDebugStringA(const char *s) {
    if (verbose) fprintf(stderr, "exwin debug: %s", s);
}

static WINAPI void OutputDebugStringW(const wchar16 *s) {
    if (!verbose) return;
    char *a = w16_to_utf8(s, -1);
    fprintf(stderr, "exwin debug: %s", a);
    free(a);
}

static WINAPI void *SetUnhandledExceptionFilter(void *f) { return 0; }
static WINAPI int32_t UnhandledExceptionFilter(void *e) { return 1; }

static WINAPI void RaiseException(DWORD code, DWORD flags, DWORD n, const uint64_t *args) {
    crt_flush_all();
    if (code == 0x406D1388) return; // MS_VC_EXCEPTION: a debugger naming a thread
    fprintf(stderr, "exwin: the program raised exception 0x%08X; structured exceptions are not supported yet\n",
            code);
    exit(128 + 6);
}

static WINAPI void RtlCaptureContext(void *ctx) { memset(ctx, 0, 1232); }
static WINAPI void *RtlLookupFunctionEntry(uint64_t pc, uint64_t *base, void *hist) {
    *base = 0;
    return 0;
}
static WINAPI void *RtlVirtualUnwind(DWORD t, uint64_t b, uint64_t pc, void *f, void *ctx, void **hd, uint64_t *est,
                                     void *nv) {
    return 0;
}
static WINAPI BOOL RtlAddFunctionTable(void *t, DWORD n, uint64_t b) { return TRUE; }
static WINAPI BOOL RtlDeleteFunctionTable(void *t) { return TRUE; }
static WINAPI void RtlUnwindEx(void *f, void *t, void *r, void *v, void *c, void *h) {
    crt_flush_all();
    fprintf(stderr, "exwin: the program unwound for an exception; C++/SEH exceptions are not supported yet\n");
    exit(128 + 6);
}

static WINAPI void *EncodePointer(void *p) { return p; }
static WINAPI void *DecodePointer(void *p) { return p; }

// --- time ---

static int64_t now_ns(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static WINAPI DWORD GetTickCount(void) { return (DWORD)(now_ns(CLOCK_MONOTONIC) / 1000000); }
static WINAPI uint64_t GetTickCount64(void) { return now_ns(CLOCK_MONOTONIC) / 1000000; }

static WINAPI BOOL QueryPerformanceCounter(int64_t *c) {
    *c = now_ns(CLOCK_MONOTONIC);
    return TRUE;
}

static WINAPI BOOL QueryPerformanceFrequency(int64_t *f) {
    *f = 1000000000;
    return TRUE;
}

static WINAPI void GetSystemTimeAsFileTime(int64_t *ft) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    *ft = unix_to_filetime(ts.tv_sec, ts.tv_nsec);
}

struct systemtime {
    uint16_t year, month, dow, day, hour, minute, second, ms;
};

static void fill_systemtime(struct systemtime *st, int local) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec;
    struct tm tm;
    if (local) localtime_r(&t, &tm);
    else gmtime_r(&t, &tm);
    *st = (struct systemtime){tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_wday, tm.tm_mday,
                              tm.tm_hour,        tm.tm_min,     tm.tm_sec,  ts.tv_nsec / 1000000};
}

static WINAPI void GetSystemTime(struct systemtime *st) { fill_systemtime(st, 0); }
static WINAPI void GetLocalTime(struct systemtime *st) { fill_systemtime(st, 1); }

static WINAPI BOOL FileTimeToSystemTime(const int64_t *ft, struct systemtime *st) {
    time_t t = *ft / 10000000 - 11644473600LL;
    struct tm tm;
    gmtime_r(&t, &tm);
    *st = (struct systemtime){tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_wday, tm.tm_mday,
                              tm.tm_hour,        tm.tm_min,     tm.tm_sec,  (*ft / 10000) % 1000};
    return TRUE;
}

static WINAPI BOOL FileTimeToLocalFileTime(const int64_t *in, int64_t *out) {
    *out = *in;
    return TRUE;
}

struct tz_info {
    int32_t bias;
    wchar16 std_name[32];
    struct systemtime std_date;
    int32_t std_bias;
    wchar16 dst_name[32];
    struct systemtime dst_date;
    int32_t dst_bias;
};

static WINAPI DWORD GetTimeZoneInformation(struct tz_info *tz) {
    memset(tz, 0, sizeof(*tz));
    static const char utc[] = "UTC";
    for (int i = 0; utc[i]; i++) tz->std_name[i] = tz->dst_name[i] = utc[i];
    return 0; // TIME_ZONE_ID_UNKNOWN
}

static WINAPI void Sleep(DWORD ms) {
    crt_flush_all();
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR);
}

static WINAPI DWORD SleepEx(DWORD ms, BOOL alertable) {
    Sleep(ms);
    return 0;
}

static WINAPI BOOL SwitchToThread(void) {
    sched_yield();
    return TRUE;
}

// --- thread-local and fiber-local storage slots ---

static uint64_t tls_used;
static pthread_mutex_t tls_lock = PTHREAD_MUTEX_INITIALIZER;

static WINAPI DWORD TlsAlloc(void) {
    pthread_mutex_lock(&tls_lock);
    for (int i = 0; i < TLS_SLOTS; i++)
        if (!(tls_used >> i & 1)) {
            tls_used |= 1ull << i;
            pthread_mutex_unlock(&tls_lock);
            return i;
        }
    pthread_mutex_unlock(&tls_lock);
    return 0xFFFFFFFF;
}

static WINAPI BOOL TlsFree(DWORD i) {
    if (i >= TLS_SLOTS) return FALSE;
    __atomic_and_fetch(&tls_used, ~(1ull << i), __ATOMIC_SEQ_CST);
    return TRUE;
}

static WINAPI void *TlsGetValue(DWORD i) {
    struct teb *t = teb_current();
    if (i >= TLS_SLOTS || !t) return 0;
    t->last_error = 0;
    return t->tls_slots[i];
}

static WINAPI BOOL TlsSetValue(DWORD i, void *v) {
    struct teb *t = teb_current();
    if (i >= TLS_SLOTS || !t) return FALSE;
    t->tls_slots[i] = v;
    return TRUE;
}

static WINAPI DWORD FlsAlloc(void *callback) { return TlsAlloc(); }

// --- critical sections, SRW locks, condition variables, InitOnce ---

struct crit { // CRITICAL_SECTION, 40 bytes
    void *debug;
    int32_t lock_count, recursion;
    void *owner;
    void *sem;
    uint64_t spin;
};

static void *self_id(void) { return (void *)(uintptr_t)GetCurrentThreadId(); }

static WINAPI void InitializeCriticalSection(struct crit *c) { memset(c, 0, sizeof(*c)); }
static WINAPI BOOL InitializeCriticalSectionAndSpinCount(struct crit *c, DWORD spin) {
    InitializeCriticalSection(c);
    return TRUE;
}
static WINAPI BOOL InitializeCriticalSectionEx(struct crit *c, DWORD spin, DWORD flags) {
    InitializeCriticalSection(c);
    return TRUE;
}
static WINAPI void DeleteCriticalSection(struct crit *c) {}

static WINAPI BOOL TryEnterCriticalSection(struct crit *c) {
    void *me = self_id();
    if (c->owner == me) {
        c->recursion++;
        return TRUE;
    }
    int32_t zero = 0;
    if (__atomic_compare_exchange_n(&c->lock_count, &zero, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        c->owner = me;
        c->recursion = 1;
        return TRUE;
    }
    return FALSE;
}

static WINAPI void EnterCriticalSection(struct crit *c) {
    while (!TryEnterCriticalSection(c)) sched_yield();
}

static WINAPI void LeaveCriticalSection(struct crit *c) {
    if (--c->recursion > 0) return;
    c->owner = 0;
    __atomic_store_n(&c->lock_count, 0, __ATOMIC_RELEASE);
}

// SRWLOCK: one pointer-sized word; -1 a writer, n > 0 readers
static WINAPI void InitializeSRWLock(int64_t *l) { *l = 0; }
static WINAPI BOOL TryAcquireSRWLockExclusive(int64_t *l) {
    int64_t z = 0;
    return __atomic_compare_exchange_n(l, &z, -1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static WINAPI void AcquireSRWLockExclusive(int64_t *l) {
    while (!TryAcquireSRWLockExclusive(l)) sched_yield();
}
static WINAPI void ReleaseSRWLockExclusive(int64_t *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }
static WINAPI BOOL TryAcquireSRWLockShared(int64_t *l) {
    int64_t v = __atomic_load_n(l, __ATOMIC_RELAXED);
    return v >= 0 && __atomic_compare_exchange_n(l, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static WINAPI void AcquireSRWLockShared(int64_t *l) {
    while (!TryAcquireSRWLockShared(l)) sched_yield();
}
static WINAPI void ReleaseSRWLockShared(int64_t *l) { __atomic_fetch_sub(l, 1, __ATOMIC_RELEASE); }

// CONDITION_VARIABLE: a sequence number that wakers bump
static WINAPI void InitializeConditionVariable(uint64_t *cv) { *cv = 0; }
static WINAPI void WakeConditionVariable(uint64_t *cv) { __atomic_fetch_add(cv, 1, __ATOMIC_RELEASE); }
static WINAPI void WakeAllConditionVariable(uint64_t *cv) { __atomic_fetch_add(cv, 1, __ATOMIC_RELEASE); }

static int wait_seq(uint64_t *cv, uint64_t seq, DWORD ms) {
    int64_t end = ms == 0xFFFFFFFF ? -1 : now_ns(CLOCK_MONOTONIC) + (int64_t)ms * 1000000;
    while (__atomic_load_n(cv, __ATOMIC_ACQUIRE) == seq) {
        if (end >= 0 && now_ns(CLOCK_MONOTONIC) >= end) return 0;
        struct timespec ts = {0, 200000};
        nanosleep(&ts, 0);
    }
    return 1;
}

static WINAPI BOOL SleepConditionVariableCS(uint64_t *cv, struct crit *c, DWORD ms) {
    uint64_t seq = __atomic_load_n(cv, __ATOMIC_ACQUIRE);
    int depth = c->recursion;
    c->recursion = 1;
    LeaveCriticalSection(c);
    int ok = wait_seq(cv, seq, ms);
    EnterCriticalSection(c);
    c->recursion = depth;
    if (!ok) set_last_error(1460); // ERROR_TIMEOUT
    return ok;
}

static WINAPI BOOL SleepConditionVariableSRW(uint64_t *cv, int64_t *l, DWORD ms, DWORD flags) {
    uint64_t seq = __atomic_load_n(cv, __ATOMIC_ACQUIRE);
    int shared = flags & 1;
    if (shared) ReleaseSRWLockShared(l);
    else ReleaseSRWLockExclusive(l);
    int ok = wait_seq(cv, seq, ms);
    if (shared) AcquireSRWLockShared(l);
    else AcquireSRWLockExclusive(l);
    if (!ok) set_last_error(1460);
    return ok;
}

typedef BOOL(WINAPI *init_once_fn)(void *, void *, void **);

// INIT_ONCE: 0 not run, 1 running, 2 done
static WINAPI BOOL InitOnceExecuteOnce(int64_t *once, init_once_fn fn, void *param, void **ctx) {
    for (;;) {
        int64_t v = 0;
        if (__atomic_compare_exchange_n(once, &v, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) {
            BOOL ok = fn(once, param, ctx);
            __atomic_store_n(once, ok ? 2 : 0, __ATOMIC_RELEASE);
            return ok;
        }
        if (v == 2) return TRUE;
        sched_yield();
    }
}

// --- threads ---

typedef DWORD(WINAPI *thread_fn)(void *);

struct thread_start {
    thread_fn fn;
    void *arg;
    HANDLE h;
};

static void *thread_main(void *p) {
    struct thread_start s = *(struct thread_start *)p;
    free(p);
    // the thread runs on pthread's stack; its TEB says roughly where that is
    char here;
    struct teb *t = teb_new(&here + 256, &here - (256 << 10));
    teb_set(t);
    tls_init_thread(t);
    for (struct module *m = modules; m; m = m->next)
        if (m->tls_callbacks)
            for (void(WINAPI * *cb)(void *, DWORD, void *) = (void *)m->tls_callbacks; *cb; cb++)
                (*cb)(m->base, 2, 0); // DLL_THREAD_ATTACH
    DWORD code = s.fn(s.arg);
    struct hobj *o = hget(s.h, H_THREAD);
    pthread_mutex_lock(&o->lock);
    o->exit_code = code;
    o->signaled = 1;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->lock);
    return 0;
}

static WINAPI HANDLE CreateThread(void *sa, size_t stack, thread_fn fn, void *arg, DWORD flags, DWORD *tid) {
    HANDLE h = new_handle(H_THREAD);
    if (!h) return 0;
    struct hobj *o = hget(h, 0);
    o->exit_code = 259; // STILL_ACTIVE
    struct thread_start *s = malloc(sizeof(*s));
    *s = (struct thread_start){fn, arg, h};
    if (pthread_create(&o->thread, 0, thread_main, s)) {
        free(s);
        o->type = H_FREE;
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    if (tid) *tid = 0;
    return h;
}

static WINAPI void ExitThread(DWORD code) {
    crt_flush_all();
    pthread_exit(0);
}

static WINAPI BOOL GetExitCodeThread(HANDLE h, DWORD *code) {
    struct hobj *o = hget(h, H_THREAD);
    if (!o) return FALSE;
    *code = o->exit_code;
    return TRUE;
}

static WINAPI BOOL SetThreadPriority(HANDLE h, int p) { return TRUE; }
static WINAPI int GetThreadPriority(HANDLE h) { return 0; }
static WINAPI HANDLE SetThreadDescription(HANDLE h, const wchar16 *d) { return 0; }
static WINAPI uint64_t SetThreadAffinityMask(HANDLE h, uint64_t m) { return 1; }

// --- events, mutexes, semaphores, waiting ---

static WINAPI HANDLE CreateEventA(void *sa, BOOL manual, BOOL initial, const char *name) {
    HANDLE h = new_handle(H_EVENT);
    if (h) {
        hget(h, 0)->manual = manual;
        hget(h, 0)->signaled = initial;
    }
    return h;
}
static WINAPI HANDLE CreateEventW(void *sa, BOOL manual, BOOL initial, const wchar16 *name) {
    return CreateEventA(sa, manual, initial, 0);
}
static WINAPI HANDLE CreateEventExW(void *sa, const wchar16 *name, DWORD flags, DWORD access) {
    return CreateEventA(sa, flags & 1, (flags & 2) != 0, 0);
}

static BOOL set_event(HANDLE h, int v) {
    struct hobj *o = hget(h, H_EVENT);
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    o->signaled = v;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}
static WINAPI BOOL SetEvent(HANDLE h) { return set_event(h, 1); }
static WINAPI BOOL ResetEvent(HANDLE h) { return set_event(h, 0); }

static WINAPI HANDLE CreateMutexA(void *sa, BOOL owned, const char *name) {
    HANDLE h = new_handle(H_MUTEX);
    if (h && owned) {
        hget(h, 0)->owner = GetCurrentThreadId();
        hget(h, 0)->depth = 1;
    }
    return h;
}
static WINAPI HANDLE CreateMutexW(void *sa, BOOL owned, const wchar16 *name) { return CreateMutexA(sa, owned, 0); }

static WINAPI BOOL ReleaseMutex(HANDLE h) {
    struct hobj *o = hget(h, H_MUTEX);
    if (!o || o->owner != (int)GetCurrentThreadId()) return FALSE;
    pthread_mutex_lock(&o->lock);
    if (--o->depth == 0) {
        o->owner = 0;
        pthread_cond_broadcast(&o->cond);
    }
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

static WINAPI HANDLE CreateSemaphoreA(void *sa, int32_t initial, int32_t max, const char *name) {
    HANDLE h = new_handle(H_SEMAPHORE);
    if (h) {
        hget(h, 0)->count = initial;
        hget(h, 0)->max = max;
    }
    return h;
}
static WINAPI HANDLE CreateSemaphoreW(void *sa, int32_t initial, int32_t max, const wchar16 *name) {
    return CreateSemaphoreA(sa, initial, max, 0);
}

static WINAPI BOOL ReleaseSemaphore(HANDLE h, int32_t n, int32_t *prev) {
    struct hobj *o = hget(h, H_SEMAPHORE);
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    if (prev) *prev = o->count;
    o->count += n;
    if (o->count > o->max) o->count = o->max;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

// Tries to take the object (with its lock held); 1 if it was signaled.
static int try_take(struct hobj *o) {
    switch (o->type) {
    case H_THREAD: return o->signaled;
    case H_EVENT:
        if (!o->signaled) return 0;
        if (!o->manual) o->signaled = 0;
        return 1;
    case H_MUTEX: {
        int me = GetCurrentThreadId();
        if (o->owner && o->owner != me) return 0;
        o->owner = me;
        o->depth++;
        return 1;
    }
    case H_SEMAPHORE:
        if (o->count <= 0) return 0;
        o->count--;
        return 1;
    default: return 1;
    }
}

#define WAIT_TIMEOUT 0x102
#define WAIT_FAILED 0xFFFFFFFF

static WINAPI DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    struct hobj *o = hget(h, 0);
    if (h == (HANDLE)(intptr_t)-1 || h == (HANDLE)(intptr_t)-2) return WAIT_TIMEOUT;
    if (!o) {
        set_last_error(ERROR_INVALID_HANDLE);
        return WAIT_FAILED;
    }
    if (o->type == H_FILE) return 0;
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += ms / 1000;
    end.tv_nsec += (ms % 1000) * 1000000L;
    if (end.tv_nsec >= 1000000000) end.tv_sec++, end.tv_nsec -= 1000000000;
    crt_flush_all();
    pthread_mutex_lock(&o->lock);
    DWORD r = 0;
    while (!try_take(o)) {
        if (ms == 0 || (ms != 0xFFFFFFFF && pthread_cond_timedwait(&o->cond, &o->lock, &end))) {
            r = WAIT_TIMEOUT;
            break;
        }
        if (ms == 0xFFFFFFFF) pthread_cond_wait(&o->cond, &o->lock);
    }
    pthread_mutex_unlock(&o->lock);
    if (o->type == H_THREAD && !r) pthread_join(o->thread, 0), o->thread = 0;
    return r;
}

static WINAPI DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable) { return WaitForSingleObject(h, ms); }

static WINAPI DWORD WaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD ms) {
    int64_t end = ms == 0xFFFFFFFF ? -1 : now_ns(CLOCK_MONOTONIC) + (int64_t)ms * 1000000;
    for (;;) {
        if (all) {
            DWORD i = 0;
            for (; i < n; i++)
                if (WaitForSingleObject(hs[i], end < 0 ? 0xFFFFFFFF : ms) != 0) break;
            if (i == n) return 0;
            return WAIT_TIMEOUT;
        }
        for (DWORD i = 0; i < n; i++)
            if (WaitForSingleObject(hs[i], 0) == 0) return i;
        if (end >= 0 && now_ns(CLOCK_MONOTONIC) >= end) return WAIT_TIMEOUT;
        struct timespec ts = {0, 500000};
        nanosleep(&ts, 0);
    }
}

// --- text: code pages are UTF-8 ---

static WINAPI int MultiByteToWideChar(DWORD cp, DWORD flags, const char *s, int n, wchar16 *out, int size) {
    if (n < 0) n = strlen(s) + 1;
    // UTF-16 units, a 0 inside the input counting as one too
    int len = 0;
    {
        const unsigned char *u = (const unsigned char *)s, *e = u + n;
        while (u < e) {
            unsigned c = *u;
            int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            len += c >= 0xF0 ? 2 : 1;
            u++;
            while (more-- && u < e && (*u & 0xC0) == 0x80) u++;
        }
    }
    if (size) {
        if (len > size) {
            set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        // convert piecewise around embedded zeros
        int k = 0;
        for (int i = 0; i < n;) {
            int seg = strnlen(s + i, n - i);
            wchar16 *p = utf8_to_w16(s + i, seg);
            int pl = w16len(p);
            memcpy(out + k, p, pl * 2);
            k += pl;
            free(p);
            i += seg;
            if (i < n) out[k++] = 0, i++;
        }
    }
    return len;
}

static WINAPI int WideCharToMultiByte(DWORD cp, DWORD flags, const wchar16 *w, int n, char *out, int size,
                                      const char *def, BOOL *used_def) {
    if (n < 0) n = w16len(w) + 1;
    if (used_def) *used_def = FALSE;
    struct outbuf o = {0};
    for (int i = 0; i < n;) {
        int seg = 0;
        while (i + seg < n && w[i + seg]) seg++;
        char *p = w16_to_utf8(w + i, seg);
        ob_puts(&o, p, strlen(p));
        free(p);
        i += seg;
        if (i < n) ob_putc(&o, 0), i++;
    }
    int len = o.len;
    if (size) {
        if (len > size) {
            free(o.buf);
            set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        memcpy(out, o.buf, len);
    }
    free(o.buf);
    return len;
}

static WINAPI DWORD GetACP(void) { return 65001; }
static WINAPI DWORD GetOEMCP(void) { return 65001; }
static WINAPI BOOL IsValidCodePage(DWORD cp) { return TRUE; }

struct cpinfo {
    DWORD max_char;
    uint8_t def_char[2];
    uint8_t lead[12];
};
static WINAPI BOOL GetCPInfo(DWORD cp, struct cpinfo *ci) {
    memset(ci, 0, sizeof(*ci));
    ci->max_char = 4;
    ci->def_char[0] = '?';
    return TRUE;
}
static WINAPI BOOL IsDBCSLeadByte(uint8_t c) { return FALSE; }
static WINAPI BOOL IsDBCSLeadByteEx(DWORD cp, uint8_t c) { return FALSE; }
static WINAPI DWORD GetUserDefaultLCID(void) { return 0x409; }
static WINAPI DWORD GetThreadLocale(void) { return 0x409; }
static WINAPI uint16_t GetUserDefaultLangID(void) { return 0x409; }
static WINAPI uint16_t GetUserDefaultUILanguage(void) { return 0x409; }

static WINAPI int lstrlenA(const char *s) { return s ? strlen(s) : 0; }
static WINAPI int lstrlenW(const wchar16 *s) { return s ? w16len(s) : 0; }
static WINAPI char *lstrcpyA(char *d, const char *s) { return strcpy(d, s); }
static WINAPI char *lstrcatA(char *d, const char *s) { return strcat(d, s); }
static WINAPI int lstrcmpA(const char *a, const char *b) { return strcmp(a, b); }
static WINAPI int lstrcmpiA(const char *a, const char *b) { return strcasecmp(a, b); }

static WINAPI DWORD FormatMessageA(DWORD flags, const void *src, DWORD id, DWORD lang, char *buf, DWORD size,
                                   void *args) {
    char msg[64];
    int n = snprintf(msg, sizeof(msg), "Error %u.\r\n", id);
    if (flags & 0x100) { // FORMAT_MESSAGE_ALLOCATE_BUFFER
        char *p = LocalAlloc(0, n + 1);
        memcpy(p, msg, n + 1);
        *(char **)buf = p;
        return n;
    }
    if ((DWORD)n + 1 > size) return 0;
    memcpy(buf, msg, n + 1);
    return n;
}

static WINAPI DWORD FormatMessageW(DWORD flags, const void *src, DWORD id, DWORD lang, wchar16 *buf, DWORD size,
                                   void *args) {
    char msg[64];
    int n = snprintf(msg, sizeof(msg), "Error %u.\r\n", id);
    wchar16 *w = utf8_to_w16(msg, n);
    if (flags & 0x100) {
        wchar16 *p = LocalAlloc(0, (n + 1) * 2);
        memcpy(p, w, (n + 1) * 2);
        *(wchar16 **)buf = p;
    } else if ((DWORD)n + 1 <= size) {
        memcpy(buf, w, (n + 1) * 2);
    } else {
        n = 0;
    }
    free(w);
    return n;
}

static WINAPI BOOL GetComputerNameA(char *buf, DWORD *size) {
    char h[256];
    if (gethostname(h, sizeof(h)) < 0) strcpy(h, "exs");
    DWORD n = strlen(h);
    if (n + 1 > *size) {
        *size = n + 1;
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    for (DWORD i = 0; i <= n; i++) buf[i] = h[i] >= 'a' && h[i] <= 'z' ? h[i] - 32 : h[i];
    *size = n;
    return TRUE;
}

static WINAPI BOOL GetUserNameA(char *buf, DWORD *size) {
    const char *u = getenv("USER");
    if (!u) u = "root";
    DWORD n = strlen(u) + 1;
    if (n > *size) {
        *size = n;
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, u, n);
    *size = n;
    return TRUE;
}

// user32: a message box goes to the console
static WINAPI int MessageBoxA(void *wnd, const char *text, const char *caption, DWORD type) {
    crt_flush_all();
    fprintf(stderr, "[%s] %s\n", caption ? caption : "Message", text ? text : "");
    return 1; // IDOK
}

static WINAPI int MessageBoxW(void *wnd, const wchar16 *text, const wchar16 *caption, DWORD type) {
    char *t = w16_to_utf8(text, -1), *c = caption ? w16_to_utf8(caption, -1) : 0;
    int r = MessageBoxA(wnd, t, c, type);
    free(t);
    free(c);
    return r;
}

// advapi32: the random numbers CRT startup and std::random_device want
static WINAPI BOOL SystemFunction036(void *buf, DWORD n) { // RtlGenRandom
    int fd = open("/dev/urandom", O_RDONLY);
    uint8_t *b = buf;
    if (fd >= 0) {
        ssize_t r = read(fd, b, n);
        close(fd);
        if (r == (ssize_t)n) return TRUE;
    }
    static uint64_t x = 88172645463325252ull;
    x ^= (uint64_t)now_ns(CLOCK_MONOTONIC);
    for (DWORD i = 0; i < n; i++) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        b[i] = x;
    }
    return TRUE;
}

// ntdll
static WINAPI int32_t RtlGetVersion(struct os_version_a *v) {
    GetVersionExW(v);
    return 0;
}
static WINAPI int32_t NtQueryInformationProcess(HANDLE h, int cls, void *buf, DWORD len, DWORD *ret) {
    return (int32_t)0xC0000003; // STATUS_INVALID_INFO_CLASS
}

// buffered stdio output from msvcrt.c, flushed before raw writes to the same fd
void crt_flush_fd(int fd);
static void flush_for_fd(int fd) { crt_flush_fd(fd); }

void kernel32_start(void) {
    std_handles_init();
    build_cmdline();
    the_peb.process_heap = GetProcessHeap();
}

#define E(f) {#f, (void *)f}
const struct export kernel32_exports[] = {
    E(AllocConsole), E(AttachConsole), E(CloseHandle), E(CopyFileA), E(CreateDirectoryA), E(CreateDirectoryW),
    E(CreateEventA), E(CreateEventExW), E(CreateEventW), E(CreateFileA), E(CreateFileW), E(CreateMutexA),
    E(CreateMutexW), E(CreateSemaphoreA), E(CreateSemaphoreW), E(CreateThread), E(DecodePointer),
    E(DeleteCriticalSection), E(DeleteFileA), E(DeleteFileW), E(DuplicateHandle), E(EncodePointer),
    E(EnterCriticalSection), E(ExitProcess), E(ExitThread), E(ExpandEnvironmentStringsA), E(FileTimeToLocalFileTime),
    E(FileTimeToSystemTime), E(FindClose), E(FindFirstFileA), E(FindFirstFileW), E(FindNextFileA), E(FindNextFileW),
    {"FlsAlloc", (void *)FlsAlloc}, {"FlsFree", (void *)TlsFree}, {"FlsGetValue", (void *)TlsGetValue},
    {"FlsSetValue", (void *)TlsSetValue}, E(FlushConsoleInputBuffer), E(FlushFileBuffers), E(FormatMessageA),
    E(FormatMessageW), E(FreeConsole), E(FreeEnvironmentStringsA), E(FreeEnvironmentStringsW), E(FreeLibrary),
    E(GetACP), E(GetCPInfo), E(GetCommandLineA), E(GetCommandLineW), E(GetComputerNameA), E(GetConsoleCP),
    {"GetConsoleOutputCP", (void *)GetConsoleCP}, E(GetConsoleMode), E(GetConsoleScreenBufferInfo),
    E(GetConsoleWindow), E(GetCurrentDirectoryA), E(GetCurrentDirectoryW), E(GetCurrentProcess),
    E(GetCurrentProcessId), E(GetCurrentThread), E(GetCurrentThreadId), {"GetEnvironmentStrings", (void *)GetEnvironmentStringsA},
    E(GetEnvironmentStringsA), E(GetEnvironmentStringsW), E(GetEnvironmentVariableA), E(GetEnvironmentVariableW),
    E(GetErrorMode), E(GetExitCodeProcess), E(GetExitCodeThread), E(GetFileAttributesA), E(GetFileAttributesW),
    E(GetFileSize), E(GetFileSizeEx), E(GetFileType), E(GetFullPathNameA), E(GetLastError), E(GetLocalTime),
    E(GetModuleFileNameA), E(GetModuleFileNameW), E(GetModuleHandleA), E(GetModuleHandleExW), E(GetModuleHandleW),
    {"GetNativeSystemInfo", (void *)GetSystemInfo}, E(GetOEMCP), E(GetProcAddress), E(GetProcessHeap),
    E(GetStartupInfoA), {"GetStartupInfoW", (void *)GetStartupInfoA}, E(GetStdHandle), E(GetSystemInfo),
    E(GetSystemTime), E(GetSystemTimeAsFileTime), {"GetSystemTimePreciseAsFileTime", (void *)GetSystemTimeAsFileTime},
    E(GetTempPathA), E(GetThreadLocale), E(GetThreadPriority), E(GetTickCount), E(GetTickCount64),
    E(GetTimeZoneInformation), E(GetUserDefaultLCID), E(GetUserDefaultLangID), E(GetUserDefaultUILanguage),
    E(GetVersion), E(GetVersionExA), E(GetVersionExW), E(GlobalAlloc), E(GlobalFree), E(GlobalLock),
    E(GlobalUnlock), E(HeapAlloc), E(HeapCreate), E(HeapDestroy), E(HeapFree), E(HeapReAlloc), E(HeapSetInformation),
    E(HeapSize), E(HeapValidate), E(InitOnceExecuteOnce), E(InitializeConditionVariable),
    E(InitializeCriticalSection), E(InitializeCriticalSectionAndSpinCount), E(InitializeCriticalSectionEx),
    E(InitializeSRWLock), E(IsDBCSLeadByte), E(IsDBCSLeadByteEx), E(IsDebuggerPresent), E(IsProcessorFeaturePresent),
    E(IsValidCodePage), E(LeaveCriticalSection), E(LoadLibraryA), E(LoadLibraryExA), E(LoadLibraryExW),
    E(LoadLibraryW), E(LocalAlloc), E(LocalFree), E(LocalReAlloc), E(MoveFileA), E(MoveFileExA),
    E(MultiByteToWideChar), E(OutputDebugStringA), E(OutputDebugStringW), E(QueryPerformanceCounter),
    E(QueryPerformanceFrequency), E(RaiseException), E(ReadConsoleA), E(ReadConsoleW), E(ReadFile), E(ReleaseMutex),
    E(ReleaseSemaphore), E(RemoveDirectoryA), E(ResetEvent), E(RtlAddFunctionTable), E(RtlCaptureContext),
    E(RtlDeleteFunctionTable), E(RtlLookupFunctionEntry), E(RtlUnwindEx), E(RtlVirtualUnwind),
    E(SetConsoleCP), E(SetConsoleCtrlHandler), E(SetConsoleCursorPosition), E(SetConsoleMode),
    {"SetConsoleOutputCP", (void *)SetConsoleCP}, E(SetConsoleTextAttribute), E(SetConsoleTitleA),
    E(SetConsoleTitleW), E(SetCurrentDirectoryA), E(SetCurrentDirectoryW), E(SetEndOfFile),
    E(SetEnvironmentVariableA), E(SetEnvironmentVariableW), E(SetErrorMode), E(SetEvent), E(SetFilePointer),
    E(SetFilePointerEx), E(SetLastError), E(SetStdHandle), E(SetThreadAffinityMask), E(SetThreadDescription),
    E(SetThreadPriority), E(SetUnhandledExceptionFilter), E(Sleep), E(SleepConditionVariableCS),
    E(SleepConditionVariableSRW), E(SleepEx), E(SwitchToThread), E(TerminateProcess), E(TlsAlloc), E(TlsFree),
    E(TlsGetValue), E(TlsSetValue), E(TryAcquireSRWLockExclusive), E(TryAcquireSRWLockShared),
    E(TryEnterCriticalSection), E(UnhandledExceptionFilter), E(VirtualAlloc), E(VirtualFree), E(VirtualProtect),
    E(VirtualQuery), E(WaitForMultipleObjects), E(WaitForSingleObject), E(WaitForSingleObjectEx),
    E(WakeAllConditionVariable), E(WakeConditionVariable), E(WideCharToMultiByte), E(WriteConsoleA),
    E(WriteConsoleW), E(WriteFile), E(lstrcatA), E(lstrcmpA), E(lstrcmpiA), E(lstrcpyA), E(lstrlenA), E(lstrlenW),
    E(AcquireSRWLockExclusive), E(AcquireSRWLockShared), E(ReleaseSRWLockExclusive), E(ReleaseSRWLockShared),
    {0, 0}};

const struct export ntdll_exports[] = {
    E(RtlGetVersion), E(NtQueryInformationProcess), E(RtlCaptureContext), E(RtlLookupFunctionEntry),
    E(RtlVirtualUnwind), E(RtlUnwindEx), E(RtlAddFunctionTable), E(RtlDeleteFunctionTable),
    {"RtlGenRandom", (void *)SystemFunction036}, {0, 0}};

const struct export user32_exports[] = {E(MessageBoxA), E(MessageBoxW), {0, 0}};

const struct export advapi32_exports[] = {E(SystemFunction036), E(GetUserNameA), {0, 0}};
