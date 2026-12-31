// Built-in functions: files, directories, paths, time, and the process.
#include "lib.h"
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define SARG(name, i) Str *name = arg_str(vm, argc, argv, i)
#define SFREE(name) decref(v_str(name))

static int next_res_id = 4;

static Value res_new(FILE *f, bool is_dir, void *dir) {
    Res *r = xcalloc(1, sizeof(Res));
    r->rc = 1;
    r->id = f == stdin ? 1 : f == stdout ? 2 : f == stderr ? 3 : next_res_id++;
    r->f = f;
    r->is_dir = is_dir;
    r->dir = dir;
    Value v;
    v.t = T_RES;
    v.res = r;
    return v;
}

static Res *res_arg(VM *vm, int argc, Value *argv, int i, const char *fn) {
    Value v = ARG(i);
    if (v.t != T_RES) {
        throw_error(vm, "TypeError", "%s(): Argument #%d ($stream) must be of type resource, %s given", fn, i + 1, type_name(v));
        return NULL;
    }
    if (v.res->closed) {
        throw_error(vm, "TypeError", "%s(): supplied resource is not a valid stream resource", fn);
        return NULL;
    }
    return v.res;
}

// --- streams ------------------------------------------------------------------------------------

NATIVE(f_fopen) {
    SARG(path, 0);
    SARG(mode, 1);
    FILE *f;
    if (!strcmp(path->data, "php://stdin")) f = stdin;
    else if (!strcmp(path->data, "php://stdout") || !strcmp(path->data, "php://output")) f = stdout;
    else if (!strcmp(path->data, "php://stderr")) f = stderr;
    else if (!strcmp(path->data, "php://memory") || !strcmp(path->data, "php://temp")) f = tmpfile();
    else {
        char m[8];
        snprintf(m, sizeof(m), "%s", mode->data);
        // "rb"/"wt": exs has no text mode; drop t
        char *t = strchr(m, 't');
        if (t) memmove(t, t + 1, strlen(t));
        if (m[0] == 'x') {
            struct stat st;
            if (!stat(path->data, &st)) {
                php_warning(vm, "fopen(%s): Failed to open stream: File exists", path->data);
                SFREE(path);
                SFREE(mode);
                return v_bool(false);
            }
            m[0] = 'w';
        } else if (m[0] == 'c') {
            FILE *probe = fopen(path->data, "r+");
            if (probe) fclose(probe);
            m[0] = probe ? 'r' : 'w';
            if (!strchr(m, '+')) strcat(m, "+");
        }
        f = fopen(path->data, m);
    }
    if (!f) {
        php_warning(vm, "fopen(%s): Failed to open stream: %s", path->data, strerror(errno));
        SFREE(path);
        SFREE(mode);
        return v_bool(false);
    }
    SFREE(path);
    SFREE(mode);
    if (f == stdout) out_flush(vm);
    return res_new(f, false, NULL);
}

NATIVE(f_fclose) {
    Res *r = res_arg(vm, argc, argv, 0, "fclose");
    if (!r) return v_null();
    if (r->f && r->f != stdin && r->f != stdout && r->f != stderr) fclose(r->f);
    r->closed = true;
    return v_bool(true);
}

static void stream_write(VM *vm, Res *r, const char *s, size_t n) {
    if (r->f == stdout) {
        out_flush(vm);
        fwrite(s, 1, n, stdout);
        fflush(stdout);
    } else if (r->f == stderr) {
        out_flush(vm);
        fwrite(s, 1, n, stderr);
    } else
        fwrite(s, 1, n, r->f);
}

NATIVE(f_fwrite) {
    Res *r = res_arg(vm, argc, argv, 0, "fwrite");
    if (!r) return v_null();
    SARG(s, 1);
    size_t n = s->len;
    if (argc > 2 && HAS(2) && (size_t)arg_int(argc, argv, 2, 0) < n) n = (size_t)arg_int(argc, argv, 2, 0);
    stream_write(vm, r, s->data, n);
    SFREE(s);
    return v_int((int64_t)n);
}

NATIVE(f_fprintf) {
    Res *r = res_arg(vm, argc, argv, 0, "fprintf");
    if (!r) return v_null();
    Value s = php_sprintf(vm, "fprintf", argc - 1, argv + 1);
    if (s.t != T_STR) return s;
    stream_write(vm, r, s.s->data, s.s->len);
    int64_t n = (int64_t)s.s->len;
    decref(s);
    return v_int(n);
}

NATIVE(f_fgets) {
    Res *r = res_arg(vm, argc, argv, 0, "fgets");
    if (!r) return v_null();
    if (r->f == stdin) out_flush(vm);
    int64_t max = HAS(1) ? arg_int(argc, argv, 1, 0) - 1 : -1;
    Buf b = {0};
    int c;
    while ((max < 0 || (int64_t)b.len < max) && (c = fgetc(r->f)) != EOF) {
        buf_putc(&b, (char)c);
        if (c == '\n') break;
    }
    if (!b.len) {
        free(b.s);
        return v_bool(false);
    }
    return v_str(buf_str(&b));
}

NATIVE(f_fgetc) {
    Res *r = res_arg(vm, argc, argv, 0, "fgetc");
    if (!r) return v_null();
    if (r->f == stdin) out_flush(vm);
    int c = fgetc(r->f);
    if (c == EOF) return v_bool(false);
    char ch = (char)c;
    return v_str(str_new(&ch, 1));
}

NATIVE(f_fread) {
    Res *r = res_arg(vm, argc, argv, 0, "fread");
    if (!r) return v_null();
    int64_t n = arg_int(argc, argv, 1, 0);
    if (n <= 0) {
        throw_error(vm, "ValueError", "fread(): Argument #2 ($length) must be greater than 0");
        return v_null();
    }
    if (r->f == stdin) out_flush(vm);
    Str *s = str_alloc(n);
    size_t got = fread(s->data, 1, n, r->f);
    Str *out = str_new(s->data, got);
    free(s);
    return v_str(out);
}

NATIVE(f_feof) {
    Res *r = res_arg(vm, argc, argv, 0, "feof");
    if (!r) return v_null();
    int c = fgetc(r->f);
    if (c == EOF) return v_bool(true);
    ungetc(c, r->f);
    return v_bool(false);
}
NATIVE(f_fflush) {
    Res *r = res_arg(vm, argc, argv, 0, "fflush");
    if (!r) return v_null();
    if (r->f == stdout) out_flush(vm);
    fflush(r->f);
    return v_bool(true);
}
NATIVE(f_ftell) {
    Res *r = res_arg(vm, argc, argv, 0, "ftell");
    if (!r) return v_null();
    return v_int(ftell(r->f));
}
NATIVE(f_fseek) {
    Res *r = res_arg(vm, argc, argv, 0, "fseek");
    if (!r) return v_null();
    return v_int(fseek(r->f, (long)arg_int(argc, argv, 1, 0), (int)arg_int(argc, argv, 2, SEEK_SET)) ? -1 : 0);
}
NATIVE(f_rewind) {
    Res *r = res_arg(vm, argc, argv, 0, "rewind");
    if (!r) return v_null();
    rewind(r->f);
    return v_bool(true);
}
NATIVE(f_ftruncate) { return v_bool(false); }
NATIVE(f_stream_get_contents) {
    Res *r = res_arg(vm, argc, argv, 0, "stream_get_contents");
    if (!r) return v_null();
    if (r->f == stdin) out_flush(vm);
    Buf b = {0};
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), r->f)) > 0) buf_put(&b, tmp, n);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}
NATIVE(f_fgetcsv) {
    Res *r = res_arg(vm, argc, argv, 0, "fgetcsv");
    if (!r) return v_null();
    char sep = ',';
    if (argc > 2) {
        Str *s = arg_str(vm, argc, argv, 2);
        if (s->len) sep = s->data[0];
        SFREE(s);
    }
    int c = fgetc(r->f);
    if (c == EOF) return v_bool(false);
    Arr *a = arr_new(4);
    Buf f = {0};
    bool quoted = false;
    for (;;) {
        if (c == EOF || (!quoted && c == '\n')) {
            if (f.len && f.s[f.len - 1] == '\r' && !quoted) f.len--;
            arr_push(a, v_str(f.s ? buf_str(&f) : str_c("")));
            break;
        }
        if (quoted) {
            if (c == '"') {
                int d = fgetc(r->f);
                if (d == '"') buf_putc(&f, '"');
                else {
                    quoted = false;
                    c = d;
                    continue;
                }
            } else
                buf_putc(&f, (char)c);
        } else if (c == '"' && f.len == 0)
            quoted = true;
        else if (c == sep) {
            arr_push(a, v_str(f.s ? buf_str(&f) : str_c("")));
            f = (Buf){0};
        } else
            buf_putc(&f, (char)c);
        c = fgetc(r->f);
    }
    return v_arr(a);
}
NATIVE(f_fputcsv) {
    Res *r = res_arg(vm, argc, argv, 0, "fputcsv");
    if (!r) return v_null();
    Value a = ARG(1);
    if (a.t != T_ARR) return v_bool(false);
    Buf b = {0};
    bool first = true;
    ARR_FOREACH(a.a, i, bk) {
        if (!first) buf_putc(&b, ',');
        first = false;
        Str *s = vm_to_str(vm, bk->v);
        bool q = strpbrk(s->data, ",\"\n\r\t ") != NULL;
        if (q) buf_putc(&b, '"');
        for (size_t k = 0; k < s->len; k++) {
            if (s->data[k] == '"') buf_putc(&b, '"');
            buf_putc(&b, s->data[k]);
        }
        if (q) buf_putc(&b, '"');
        SFREE(s);
    }
    buf_putc(&b, '\n');
    stream_write(vm, r, b.s, b.len);
    int64_t n = (int64_t)b.len;
    free(b.s);
    return v_int(n);
}

NATIVE(f_readline) {
    if (argc) {
        SARG(p, 0);
        out_str(vm, p);
        SFREE(p);
    }
    out_flush(vm);
    fflush(stdout);
    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, stdin);
    if (n < 0) {
        free(line);
        return v_bool(false);
    }
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
    Value r = v_str(str_new(line, n));
    free(line);
    return r;
}
NATIVE(f_noop_true) { return v_bool(true); }

// --- whole files --------------------------------------------------------------------------------

static bool read_all(const char *path, Buf *b) {
    FILE *f = !strcmp(path, "php://stdin") ? stdin : fopen(path, "rb");
    if (!f) return false;
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) buf_put(b, tmp, n);
    if (f != stdin) fclose(f);
    return true;
}

NATIVE(f_file_get_contents) {
    SARG(path, 0);
    if (!strcmp(path->data, "php://stdin")) out_flush(vm);
    Buf b = {0};
    if (!read_all(path->data, &b)) {
        php_warning(vm, "file_get_contents(%s): Failed to open stream: No such file or directory", path->data);
        SFREE(path);
        return v_bool(false);
    }
    SFREE(path);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_file_put_contents) {
    SARG(path, 0);
    Value d = ARG(1);
    int64_t flags = arg_int(argc, argv, 2, 0);
    Buf b = {0};
    if (d.t == T_ARR) {
        ARR_FOREACH(d.a, i, bk) {
            Str *s = vm_to_str(vm, bk->v);
            buf_put(&b, s->data, s->len);
            SFREE(s);
        }
    } else {
        Str *s = vm_to_str(vm, d);
        buf_put(&b, s->data, s->len);
        SFREE(s);
    }
    FILE *f = fopen(path->data, (flags & 8) ? "ab" : "wb");
    if (!f) {
        php_warning(vm, "file_put_contents(%s): Failed to open stream: %s", path->data, strerror(errno));
        SFREE(path);
        free(b.s);
        return v_bool(false);
    }
    fwrite(b.s ? b.s : "", 1, b.len, f);
    fclose(f);
    SFREE(path);
    free(b.s);
    return v_int((int64_t)b.len);
}

NATIVE(f_file) {
    SARG(path, 0);
    int64_t flags = arg_int(argc, argv, 1, 0);
    Buf b = {0};
    if (!read_all(path->data, &b)) {
        php_warning(vm, "file(%s): Failed to open stream: No such file or directory", path->data);
        SFREE(path);
        return v_bool(false);
    }
    SFREE(path);
    Arr *a = arr_new(16);
    size_t i = 0;
    while (i < b.len) {
        size_t j = i;
        while (j < b.len && b.s[j] != '\n') j++;
        size_t end = j < b.len ? j + 1 : j;
        size_t len = (flags & 2) ? j - i : end - i;
        if ((flags & 2) && len && b.s[i + len - 1] == '\r') len--;
        if (!((flags & 4) && len == 0)) arr_push(a, v_str(str_new(b.s + i, len)));
        i = end;
    }
    free(b.s);
    return v_arr(a);
}

static bool stat_path(VM *vm, int argc, Value *argv, struct stat *st) {
    SARG(path, 0);
    bool ok = stat(path->data, st) == 0;
    SFREE(path);
    return ok;
}
NATIVE(f_file_exists) {
    struct stat st;
    return v_bool(stat_path(vm, argc, argv, &st));
}
NATIVE(f_is_file) {
    struct stat st;
    return v_bool(stat_path(vm, argc, argv, &st) && !S_ISDIR(st.st_mode));
}
NATIVE(f_is_dir) {
    struct stat st;
    return v_bool(stat_path(vm, argc, argv, &st) && S_ISDIR(st.st_mode));
}
NATIVE(f_filesize) {
    struct stat st;
    if (!stat_path(vm, argc, argv, &st)) {
        php_warning(vm, "filesize(): stat failed");
        return v_bool(false);
    }
    return v_int((int64_t)st.st_size);
}
NATIVE(f_filemtime) {
    struct stat st;
    if (!stat_path(vm, argc, argv, &st)) return v_bool(false);
    return v_int((int64_t)st.st_mtime);
}
NATIVE(f_unlink) {
    SARG(path, 0);
    bool ok = unlink(path->data) == 0;
    if (!ok) php_warning(vm, "unlink(%s): %s", path->data, strerror(errno));
    SFREE(path);
    return v_bool(ok);
}
static int mkdir_p(char *p) {
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0777);
            *s = '/';
        }
    return mkdir(p, 0777);
}
NATIVE(f_mkdir) {
    SARG(path, 0);
    bool rec = arg_bool(argc, argv, 2, false);
    int r = rec ? mkdir_p(path->data) : mkdir(path->data, 0777);
    if (r) php_warning(vm, "mkdir(): %s", strerror(errno));
    SFREE(path);
    return v_bool(r == 0);
}
NATIVE(f_rmdir) {
    SARG(path, 0);
    bool ok = rmdir(path->data) == 0;
    SFREE(path);
    return v_bool(ok);
}
NATIVE(f_rename) {
    SARG(a, 0);
    SARG(b, 1);
    bool ok = rename(a->data, b->data) == 0;
    SFREE(a);
    SFREE(b);
    return v_bool(ok);
}
NATIVE(f_copy) {
    SARG(a, 0);
    SARG(b, 1);
    Buf buf = {0};
    bool ok = read_all(a->data, &buf);
    if (ok) {
        FILE *f = fopen(b->data, "wb");
        ok = f != NULL;
        if (f) {
            fwrite(buf.s ? buf.s : "", 1, buf.len, f);
            fclose(f);
        }
    }
    free(buf.s);
    SFREE(a);
    SFREE(b);
    return v_bool(ok);
}
NATIVE(f_touch) {
    SARG(path, 0);
    FILE *f = fopen(path->data, "ab");
    if (f) fclose(f);
    SFREE(path);
    return v_bool(f != NULL);
}
NATIVE(f_scandir) {
    SARG(path, 0);
    DIR *d = opendir(path->data);
    if (!d) {
        php_warning(vm, "scandir(%s): Failed to open directory: No such file or directory", path->data);
        SFREE(path);
        return v_bool(false);
    }
    SFREE(path);
    Arr *a = arr_new(16);
    struct dirent *e;
    bool dot = false, dotdot = false;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".")) dot = true;
        if (!strcmp(e->d_name, "..")) dotdot = true;
        arr_push(a, v_strc(e->d_name));
    }
    closedir(d);
    if (!dot) arr_push(a, v_strc("."));
    if (!dotdot) arr_push(a, v_strc(".."));
    Value args[2] = {v_arr(a), v_int(2)};
    Value ref;
    Ref *r = xmalloc(sizeof(Ref));
    r->rc = 1;
    r->v = args[0];
    ref.t = T_REF;
    ref.r = r;
    args[0] = ref;
    Value *sortf = arr_get_cs(vm->functions, arg_int(argc, argv, 1, 0) ? "rsort" : "sort");
    if (sortf) ((Func *)sortf->p)->native(vm, 2, args);
    Value out = copy_val(r->v);
    decref(ref);
    return out;
}
NATIVE(f_opendir) {
    SARG(path, 0);
    DIR *d = opendir(path->data);
    SFREE(path);
    if (!d) return v_bool(false);
    return res_new(NULL, true, d);
}
NATIVE(f_readdir) {
    Value v = ARG(0);
    if (v.t != T_RES || !v.res->is_dir || v.res->closed) return v_bool(false);
    struct dirent *e = readdir(v.res->dir);
    return e ? v_strc(e->d_name) : v_bool(false);
}
NATIVE(f_closedir) {
    Value v = ARG(0);
    if (v.t == T_RES && v.res->is_dir && !v.res->closed) {
        closedir(v.res->dir);
        v.res->closed = true;
    }
    return v_null();
}

static bool glob_match(const char *p, const char *s) {
    if (!*p) return !*s;
    if (*p == '*') return glob_match(p + 1, s) || (*s && glob_match(p, s + 1));
    if (*p == '?') return *s && glob_match(p + 1, s + 1);
    if (*p == '[') {
        const char *q = p + 1;
        bool neg = *q == '!' || *q == '^';
        if (neg) q++;
        bool m = false;
        while (*q && *q != ']') {
            if (q[1] == '-' && q[2] && q[2] != ']') {
                if (*s >= q[0] && *s <= q[2]) m = true;
                q += 3;
            } else {
                if (*s == *q) m = true;
                q++;
            }
        }
        if (!*q || !*s || m == neg) return false;
        return glob_match(q + 1, s + 1);
    }
    return *p == *s && glob_match(p + 1, s + 1);
}
NATIVE(f_glob) {
    SARG(pat, 0);
    char *slash = strrchr(pat->data, '/');
    char dir[1024];
    const char *base;
    if (slash) {
        snprintf(dir, sizeof(dir), "%.*s", (int)(slash - pat->data), pat->data);
        if (!dir[0]) strcpy(dir, "/");
        base = slash + 1;
    } else {
        strcpy(dir, ".");
        base = pat->data;
    }
    Arr *a = arr_new(8);
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' && base[0] != '.') continue;
            if (glob_match(base, e->d_name)) {
                if (slash) arr_push(a, v_str(str_fmt("%.*s/%s", (int)(slash - pat->data), pat->data, e->d_name)));
                else arr_push(a, v_strc(e->d_name));
            }
        }
        closedir(d);
    }
    SFREE(pat);
    Value args[1];
    Ref *r = xmalloc(sizeof(Ref));
    r->rc = 1;
    r->v = v_arr(a);
    args[0].t = T_REF;
    args[0].r = r;
    Value *sortf = arr_get_cs(vm->functions, "sort");
    if (sortf) ((Func *)sortf->p)->native(vm, 1, args);
    Value out = copy_val(r->v);
    decref(args[0]);
    return out;
}
NATIVE(f_getcwd) {
    char buf[4096];
    if (!getcwd(buf, sizeof(buf))) return v_bool(false);
    return v_strc(buf);
}
NATIVE(f_chdir) {
    SARG(p, 0);
    bool ok = chdir(p->data) == 0;
    SFREE(p);
    return v_bool(ok);
}
NATIVE(f_realpath) {
    SARG(p, 0);
    char buf[4096];
    char *r = realpath(p->data, buf);
    SFREE(p);
    return r ? v_strc(buf) : v_bool(false);
}
NATIVE(f_sys_get_temp_dir) { return v_strc("/tmp"); }
NATIVE(f_tempnam) {
    SARG(dir, 0);
    SARG(prefix, 1);
    static int n;
    Str *r = str_fmt("%s/%s%06d", dir->len ? dir->data : ".", prefix->data, ++n);
    FILE *f = fopen(r->data, "wb");
    if (f) fclose(f);
    SFREE(dir);
    SFREE(prefix);
    return v_str(r);
}

// --- paths --------------------------------------------------------------------------------------

static Str *path_base(const char *s, size_t n, const char *suffix) {
    while (n > 1 && s[n - 1] == '/') n--;
    size_t a = n;
    while (a > 0 && s[a - 1] != '/') a--;
    size_t len = n - a;
    if (suffix && *suffix) {
        size_t sl = strlen(suffix);
        if (sl < len && !memcmp(s + n - sl, suffix, sl)) len -= sl;
    }
    if (n == 1 && s[0] == '/') return str_c("");
    return str_new(s + a, len);
}
static Str *path_dir(const char *s, size_t n) {
    while (n > 1 && s[n - 1] == '/') n--;
    while (n > 0 && s[n - 1] != '/') n--;
    if (n == 0) return str_c(".");
    while (n > 1 && s[n - 1] == '/') n--;
    return str_new(s, n);
}
NATIVE(f_basename) {
    SARG(p, 0);
    Str *suf = argc > 1 ? arg_str(vm, argc, argv, 1) : NULL;
    Str *r = path_base(p->data, p->len, suf ? suf->data : NULL);
    SFREE(p);
    if (suf) SFREE(suf);
    return v_str(r);
}
NATIVE(f_dirname) {
    SARG(p, 0);
    int64_t levels = arg_int(argc, argv, 1, 1);
    Str *r = str_new(p->data, p->len);
    for (int64_t i = 0; i < levels; i++) {
        Str *n = path_dir(r->data, r->len);
        SFREE(r);
        r = n;
    }
    SFREE(p);
    return v_str(r);
}
NATIVE(f_pathinfo) {
    SARG(p, 0);
    Arr *a = arr_new(4);
    Str *dir = path_dir(p->data, p->len);
    if (memchr(p->data, '/', p->len)) arr_set_cs(a, "dirname", v_str(dir));
    else {
        SFREE(dir);
        arr_set_cs(a, "dirname", v_strc("."));
    }
    Str *base = path_base(p->data, p->len, NULL);
    arr_set_cs(a, "basename", v_str(base));
    base->rc++;
    const char *dot = strrchr(base->data, '.');
    if (dot) arr_set_cs(a, "extension", v_strc(dot + 1));
    arr_set_cs(a, "filename", v_str(dot ? str_new(base->data, dot - base->data) : (base->rc++, base)));
    SFREE(base);
    SFREE(p);
    if (argc > 1) {
        int64_t opt = arg_int(argc, argv, 1, 15);
        const char *k = opt == 1 ? "dirname" : opt == 2 ? "basename" : opt == 4 ? "extension" : "filename";
        Value *v = arr_get_cs(a, k);
        Value r = v ? copy_val(*v) : v_strc("");
        decref(v_arr(a));
        return r;
    }
    return v_arr(a);
}

// --- time ---------------------------------------------------------------------------------------

NATIVE(f_time) { return v_int((int64_t)time(NULL)); }
NATIVE(f_microtime) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    if (arg_bool(argc, argv, 0, false)) return v_float(tv.tv_sec + tv.tv_usec / 1e6);
    return v_str(str_fmt("%.8f %lld", tv.tv_usec / 1e6, (long long)tv.tv_sec));
}
NATIVE(f_hrtime) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    if (arg_bool(argc, argv, 0, false)) return v_int((int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec);
    Arr *a = arr_new(2);
    arr_push(a, v_int(ts.tv_sec));
    arr_push(a, v_int(ts.tv_nsec));
    return v_arr(a);
}

static const char *days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *months[] = {"January", "February", "March", "April", "May", "June", "July",
                               "August", "September", "October", "November", "December"};

static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int mdays(int y, int m) {
    static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 1 && leap(y) ? 29 : d[m];
}

// days since 1970-01-01 for a civil date (month 1-12)
static int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static void civil(int64_t t, struct tm *tm) {
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int64_t secs = t - days * 86400;
    tm->tm_hour = (int)(secs / 3600);
    tm->tm_min = (int)(secs / 60 % 60);
    tm->tm_sec = (int)(secs % 60);
    tm->tm_wday = (int)((days % 7 + 11) % 7);
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp + (mp < 10 ? 3 : -9);
    y += m <= 2;
    tm->tm_year = (int)(y - 1900);
    tm->tm_mon = (int)(m - 1);
    tm->tm_mday = (int)d;
    tm->tm_yday = (int)(days - days_from_civil(y, 1, 1));
}

static Str *format_date(const char *f, int64_t t) {
    struct tm tm;
    civil(t, &tm);
    int y = tm.tm_year + 1900;
    Buf b = {0};
    for (; *f; f++) {
        switch (*f) {
        case 'd': buf_printf(&b, "%02d", tm.tm_mday); break;
        case 'D': buf_put(&b, days[tm.tm_wday], 3); break;
        case 'j': buf_printf(&b, "%d", tm.tm_mday); break;
        case 'l': buf_puts(&b, days[tm.tm_wday]); break;
        case 'N': buf_printf(&b, "%d", tm.tm_wday ? tm.tm_wday : 7); break;
        case 'S': {
            int d = tm.tm_mday;
            buf_puts(&b, d % 10 == 1 && d != 11 ? "st" : d % 10 == 2 && d != 12 ? "nd" : d % 10 == 3 && d != 13 ? "rd" : "th");
            break;
        }
        case 'w': buf_printf(&b, "%d", tm.tm_wday); break;
        case 'z': buf_printf(&b, "%d", tm.tm_yday); break;
        case 'W': {
            int wd = tm.tm_wday ? tm.tm_wday : 7;
            int wk = (tm.tm_yday - wd + 10) / 7;
            if (wk < 1) wk = 52;
            else if (wk == 53 && (tm.tm_yday - wd + 10) - (leap(y) ? 366 : 365) >= 7 - 3) wk = 1;
            buf_printf(&b, "%02d", wk);
            break;
        }
        case 'F': buf_puts(&b, months[tm.tm_mon]); break;
        case 'm': buf_printf(&b, "%02d", tm.tm_mon + 1); break;
        case 'M': buf_put(&b, months[tm.tm_mon], 3); break;
        case 'n': buf_printf(&b, "%d", tm.tm_mon + 1); break;
        case 't': buf_printf(&b, "%d", mdays(y, tm.tm_mon)); break;
        case 'L': buf_printf(&b, "%d", leap(y)); break;
        case 'o':
        case 'Y': buf_printf(&b, "%d", y); break;
        case 'y': buf_printf(&b, "%02d", y % 100); break;
        case 'a': buf_puts(&b, tm.tm_hour < 12 ? "am" : "pm"); break;
        case 'A': buf_puts(&b, tm.tm_hour < 12 ? "AM" : "PM"); break;
        case 'g': buf_printf(&b, "%d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12); break;
        case 'G': buf_printf(&b, "%d", tm.tm_hour); break;
        case 'h': buf_printf(&b, "%02d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12); break;
        case 'H': buf_printf(&b, "%02d", tm.tm_hour); break;
        case 'i': buf_printf(&b, "%02d", tm.tm_min); break;
        case 's': buf_printf(&b, "%02d", tm.tm_sec); break;
        case 'u': buf_puts(&b, "000000"); break;
        case 'v': buf_puts(&b, "000"); break;
        case 'e': buf_puts(&b, "UTC"); break;
        case 'I': buf_putc(&b, '0'); break;
        case 'O': buf_puts(&b, "+0000"); break;
        case 'P': buf_puts(&b, "+00:00"); break;
        case 'p': buf_puts(&b, "Z"); break;
        case 'T': buf_puts(&b, "UTC"); break;
        case 'Z': buf_putc(&b, '0'); break;
        case 'c': {
            Str *s = format_date("Y-m-d\\TH:i:sP", t);
            buf_put(&b, s->data, s->len);
            SFREE(s);
            break;
        }
        case 'r': {
            Str *s = format_date("D, d M Y H:i:s O", t);
            buf_put(&b, s->data, s->len);
            SFREE(s);
            break;
        }
        case 'U': buf_printf(&b, "%lld", (long long)t); break;
        case '\\':
            if (f[1]) buf_putc(&b, *++f);
            break;
        default: buf_putc(&b, *f);
        }
    }
    if (!b.s) return str_c("");
    return buf_str(&b);
}

NATIVE(f_date) {
    SARG(f, 0);
    int64_t t = HAS(1) ? arg_int(argc, argv, 1, 0) : (int64_t)time(NULL);
    Str *r = format_date(f->data, t);
    SFREE(f);
    return v_str(r);
}

static int64_t make_time(int64_t h, int64_t mi, int64_t s, int64_t mo, int64_t d, int64_t y) {
    // normalize the month so mktime(0, 0, 0, 13, 1, 2024) works
    y += (mo - 1) >= 0 ? (mo - 1) / 12 : -((12 - mo) / 12);
    mo = ((mo - 1) % 12 + 12) % 12 + 1;
    return days_from_civil(y, mo, 1) * 86400 + (d - 1) * 86400 + h * 3600 + mi * 60 + s;
}

NATIVE(f_mktime) {
    struct tm now;
    civil((int64_t)time(NULL), &now);
    int64_t h = HAS(0) ? arg_int(argc, argv, 0, 0) : now.tm_hour;
    int64_t mi = HAS(1) ? arg_int(argc, argv, 1, 0) : now.tm_min;
    int64_t s = HAS(2) ? arg_int(argc, argv, 2, 0) : now.tm_sec;
    int64_t mo = HAS(3) ? arg_int(argc, argv, 3, 0) : now.tm_mon + 1;
    int64_t d = HAS(4) ? arg_int(argc, argv, 4, 0) : now.tm_mday;
    int64_t y = HAS(5) ? arg_int(argc, argv, 5, 0) : now.tm_year + 1900;
    if (HAS(5) && y >= 0 && y < 70) y += 2000;
    else if (HAS(5) && y >= 70 && y <= 100) y += 1900;
    return v_int(make_time(h, mi, s, mo, d, y));
}
NATIVE(f_checkdate) {
    int64_t m = arg_int(argc, argv, 0, 0), d = arg_int(argc, argv, 1, 0), y = arg_int(argc, argv, 2, 0);
    return v_bool(m >= 1 && m <= 12 && d >= 1 && y >= 1 && y <= 32767 && d <= mdays((int)y, (int)m - 1));
}

static int month_index(const char *s) {
    for (int i = 0; i < 12; i++)
        if (!strncasecmp(s, months[i], 3)) return i;
    return -1;
}

// a subset of strtotime: absolute dates and times, "now", "today", "tomorrow", "yesterday",
// "+N unit", "-N unit", "next/last unit", and "@timestamp"
static bool parse_time(const char *s, int64_t base, int64_t *out) {
    struct tm tm;
    civil(base, &tm);
    int64_t y = tm.tm_year + 1900, mo = tm.tm_mon + 1, d = tm.tm_mday, h = tm.tm_hour, mi = tm.tm_min, sec = tm.tm_sec;
    while (*s) {
        while (isspace((uint8_t)*s) || *s == ',') s++;
        if (!*s) break;
        int n, len = 0;
        int a, b, c;
        char word[32];
        if (*s == '@') {
            *out = strtoll(s + 1, NULL, 10);
            return true;
        }
        if (sscanf(s, "%4d-%2d-%2d%n", &a, &b, &c, &len) == 3 && len >= 8) {
            y = a, mo = b, d = c;
            h = mi = sec = 0;
            s += len;
            if (*s == 'T') s++;
            continue;
        }
        if (sscanf(s, "%2d/%2d/%4d%n", &a, &b, &c, &len) == 3) {
            mo = a, d = b, y = c;
            h = mi = sec = 0;
            s += len;
            continue;
        }
        if (sscanf(s, "%2d:%2d:%2d%n", &a, &b, &c, &len) == 3) {
            h = a, mi = b, sec = c;
            s += len;
            continue;
        }
        len = 0;
        if (sscanf(s, "%2d:%2d%n", &a, &b, &len) == 2 && len) {
            h = a, mi = b, sec = 0;
            s += len;
            continue;
        }
        len = 0;
        if (sscanf(s, "%d %31[a-zA-Z]%n", &n, word, &len) == 2 && len && (isdigit((uint8_t)*s) || *s == '+' || *s == '-')) {
            s += len;
            int mi_ = month_index(word);
            if (mi_ >= 0 && strlen(word) <= 9 && !strstr(word, "min") && isdigit((uint8_t)*(s - len))) {
                // "15 January 2024"
                d = n;
                mo = mi_ + 1;
                int yy;
                int l2 = 0;
                if (sscanf(s, " %d%n", &yy, &l2) == 1) {
                    y = yy;
                    s += l2;
                }
                h = mi = sec = 0;
                continue;
            }
            size_t wl = strlen(word);
            if (wl > 1 && word[wl - 1] == 's') word[wl - 1] = 0;
            if (!strcasecmp(word, "sec") || !strcasecmp(word, "second")) sec += n;
            else if (!strcasecmp(word, "min") || !strcasecmp(word, "minute")) mi += n;
            else if (!strcasecmp(word, "hour")) h += n;
            else if (!strcasecmp(word, "day")) d += n;
            else if (!strcasecmp(word, "week")) d += 7 * n;
            else if (!strcasecmp(word, "fortnight")) d += 14 * n;
            else if (!strcasecmp(word, "month")) mo += n;
            else if (!strcasecmp(word, "year")) y += n;
            else return false;
            continue;
        }
        len = 0;
        if (sscanf(s, "%31[a-zA-Z]%n", word, &len) == 1) {
            s += len;
            if (!strcasecmp(word, "now")) continue;
            if (!strcasecmp(word, "today") || !strcasecmp(word, "midnight")) {
                h = mi = sec = 0;
                continue;
            }
            if (!strcasecmp(word, "noon")) {
                h = 12, mi = sec = 0;
                continue;
            }
            if (!strcasecmp(word, "tomorrow")) {
                d++;
                h = mi = sec = 0;
                continue;
            }
            if (!strcasecmp(word, "yesterday")) {
                d--;
                h = mi = sec = 0;
                continue;
            }
            if (!strcasecmp(word, "next") || !strcasecmp(word, "last")) {
                int sign = !strcasecmp(word, "next") ? 1 : -1;
                char w2[32];
                int l2 = 0;
                if (sscanf(s, " %31[a-zA-Z]%n", w2, &l2) != 1) return false;
                s += l2;
                if (!strncasecmp(w2, "day", 3)) d += sign;
                else if (!strncasecmp(w2, "week", 4)) d += 7 * sign;
                else if (!strncasecmp(w2, "month", 5)) mo += sign;
                else if (!strncasecmp(w2, "year", 4)) y += sign;
                else {
                    int wd = -1;
                    for (int i = 0; i < 7; i++)
                        if (!strncasecmp(w2, days[i], 3)) wd = i;
                    if (wd < 0) return false;
                    int64_t t0 = make_time(0, 0, 0, mo, d, y);
                    struct tm t2;
                    civil(t0, &t2);
                    int diff = sign > 0 ? (wd - t2.tm_wday + 7) % 7 : -((t2.tm_wday - wd + 7) % 7);
                    if (!diff) diff = 7 * sign;
                    d += diff;
                    h = mi = sec = 0;
                }
                continue;
            }
            int m_ = month_index(word);
            if (m_ >= 0) {
                // "January 15, 2024"
                mo = m_ + 1;
                int dd, yy, l2 = 0;
                if (sscanf(s, " %d%n", &dd, &l2) == 1) {
                    d = dd;
                    s += l2;
                    while (*s == ',' || *s == ' ') s++;
                    l2 = 0;
                    if (sscanf(s, "%4d%n", &yy, &l2) == 1 && l2 == 4) {
                        y = yy;
                        s += l2;
                    }
                }
                h = mi = sec = 0;
                continue;
            }
            bool dayname = false;
            for (int i = 0; i < 7; i++)
                if (!strncasecmp(word, days[i], 3)) dayname = true;
            if (dayname) continue;
            if (!strcasecmp(word, "UTC") || !strcasecmp(word, "GMT") || !strcasecmp(word, "Z")) continue;
            return false;
        }
        return false;
    }
    // normalize day overflow through the month
    *out = make_time(h, mi, sec, mo, 1, y) + (d - 1) * 86400;
    // months with fewer days: PHP rolls over, which make_time + day offset does too
    return true;
}

NATIVE(f_strtotime) {
    SARG(s, 0);
    int64_t base = HAS(1) ? arg_int(argc, argv, 1, 0) : (int64_t)time(NULL);
    int64_t t;
    bool ok = parse_time(s->data, base, &t);
    SFREE(s);
    return ok ? v_int(t) : v_bool(false);
}
NATIVE(f_date_default_timezone_get) { return v_strc("UTC"); }
NATIVE(f_getdate) {
    int64_t t = HAS(0) ? arg_int(argc, argv, 0, 0) : (int64_t)time(NULL);
    struct tm tm;
    civil(t, &tm);
    Arr *a = arr_new(11);
    arr_set_cs(a, "seconds", v_int(tm.tm_sec));
    arr_set_cs(a, "minutes", v_int(tm.tm_min));
    arr_set_cs(a, "hours", v_int(tm.tm_hour));
    arr_set_cs(a, "mday", v_int(tm.tm_mday));
    arr_set_cs(a, "wday", v_int(tm.tm_wday));
    arr_set_cs(a, "mon", v_int(tm.tm_mon + 1));
    arr_set_cs(a, "year", v_int(tm.tm_year + 1900));
    arr_set_cs(a, "yday", v_int(tm.tm_yday));
    arr_set_cs(a, "weekday", v_strc(days[tm.tm_wday]));
    arr_set_cs(a, "month", v_strc(months[tm.tm_mon]));
    arr_set_int(a, 0, v_int(t));
    return v_arr(a);
}

// --- the process --------------------------------------------------------------------------------

NATIVE(f_system) {
    SARG(cmd, 0);
    out_flush(vm);
    fflush(stdout);
    int r = system(cmd->data);
    SFREE(cmd);
    if (argc > 1) {
        Value *t = ref_target(argv, 1);
        decref(*t);
        *t = v_int(r);
    }
    return v_strc("");
}
NATIVE(f_getmypid) { return v_int(getpid()); }
NATIVE(f_gethostname) { return v_strc("exs"); }

static const NativeDef file_defs[] = {
    {"fopen", f_fopen}, {"fclose", f_fclose}, {"fwrite", f_fwrite}, {"fputs", f_fwrite}, {"fprintf", f_fprintf},
    {"fgets", f_fgets}, {"fgetc", f_fgetc}, {"fread", f_fread}, {"feof", f_feof}, {"fflush", f_fflush},
    {"ftell", f_ftell}, {"fseek", f_fseek}, {"rewind", f_rewind}, {"ftruncate", f_ftruncate},
    {"stream_get_contents", f_stream_get_contents}, {"fgetcsv", f_fgetcsv}, {"fputcsv", f_fputcsv},
    {"readline", f_readline}, {"readline_add_history", f_noop_true}, {"file_get_contents", f_file_get_contents},
    {"file_put_contents", f_file_put_contents}, {"file", f_file}, {"file_exists", f_file_exists},
    {"is_file", f_is_file}, {"is_dir", f_is_dir}, {"is_readable", f_file_exists}, {"is_writable", f_file_exists},
    {"is_writeable", f_file_exists}, {"filesize", f_filesize}, {"filemtime", f_filemtime}, {"unlink", f_unlink},
    {"mkdir", f_mkdir}, {"rmdir", f_rmdir}, {"rename", f_rename}, {"copy", f_copy}, {"touch", f_touch},
    {"scandir", f_scandir}, {"opendir", f_opendir}, {"readdir", f_readdir}, {"closedir", f_closedir},
    {"glob", f_glob}, {"getcwd", f_getcwd}, {"chdir", f_chdir}, {"realpath", f_realpath},
    {"sys_get_temp_dir", f_sys_get_temp_dir}, {"tempnam", f_tempnam}, {"basename", f_basename},
    {"dirname", f_dirname}, {"pathinfo", f_pathinfo}, {"time", f_time}, {"microtime", f_microtime},
    {"hrtime", f_hrtime}, {"date", f_date}, {"gmdate", f_date}, {"mktime", f_mktime}, {"gmmktime", f_mktime},
    {"checkdate", f_checkdate}, {"strtotime", f_strtotime}, {"date_default_timezone_set", f_noop_true},
    {"date_default_timezone_get", f_date_default_timezone_get}, {"getdate", f_getdate}, {"system", f_system, 2},
    {"passthru", f_system, 2}, {"getmypid", f_getmypid}, {"gethostname", f_gethostname}, {NULL, NULL},
};

void register_lib_file(VM *vm) {
    register_table(vm, file_defs);
    define_const(vm, "STDIN", res_new(stdin, false, NULL));
    define_const(vm, "STDOUT", res_new(stdout, false, NULL));
    define_const(vm, "STDERR", res_new(stderr, false, NULL));
    define_const(vm, "FILE_USE_INCLUDE_PATH", v_int(1));
    define_const(vm, "FILE_IGNORE_NEW_LINES", v_int(2));
    define_const(vm, "FILE_SKIP_EMPTY_LINES", v_int(4));
    define_const(vm, "FILE_APPEND", v_int(8));
    define_const(vm, "LOCK_SH", v_int(1));
    define_const(vm, "LOCK_EX", v_int(2));
    define_const(vm, "LOCK_UN", v_int(3));
    define_const(vm, "SEEK_SET", v_int(0));
    define_const(vm, "SEEK_CUR", v_int(1));
    define_const(vm, "SEEK_END", v_int(2));
    define_const(vm, "PATHINFO_DIRNAME", v_int(1));
    define_const(vm, "PATHINFO_BASENAME", v_int(2));
    define_const(vm, "PATHINFO_EXTENSION", v_int(4));
    define_const(vm, "PATHINFO_FILENAME", v_int(8));
    define_const(vm, "SCANDIR_SORT_ASCENDING", v_int(0));
    define_const(vm, "SCANDIR_SORT_DESCENDING", v_int(1));
    define_const(vm, "DATE_ATOM", v_strc("Y-m-d\\TH:i:sP"));
    define_const(vm, "DATE_ISO8601", v_strc("Y-m-d\\TH:i:sO"));
    define_const(vm, "DATE_RFC2822", v_strc("D, d M Y H:i:s O"));
}
