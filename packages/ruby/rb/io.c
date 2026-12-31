// IO, File, Dir, and the Kernel output functions (puts, print, p, gets...).
#include "ruby.h"
#include <dirent.h>
#include <sys/stat.h>

#define NARGS VALUE self, int argc, VALUE *argv, VALUE blk
#define UNUSED (void)argc, (void)argv, (void)blk

VALUE raise_errno(int e, const char *where, const char *path);
static VALUE cDir;

typedef struct {
    FILE *fp;
    bool readable, writable, closed, own, sync;
    long lineno;
} IOData;

static IOData *iod(VALUE io) { return (IOData *)RDATA(io)->ptr; }

static void io_free(void *p) {
    IOData *d = p;
    if (d->own && !d->closed && d->fp) fclose(d->fp);
    free(d);
}

static VALUE io_wrap(VALUE klass, FILE *fp, bool r, bool w, bool own) {
    VALUE o = obj_alloc(T_DATA, klass);
    IOData *d = calloc(1, sizeof *d);
    d->fp = fp, d->readable = r, d->writable = w, d->own = own;
    RDATA(o)->ptr = d;
    RDATA(o)->free = io_free;
    return o;
}

static bool is_io(VALUE v) { return IS_T(v, T_DATA) && obj_is_kind_of(v, cIO); }

void flush_stdout(void) { fflush(stdout); }

static VALUE io_check(VALUE io, bool write) {
    IOData *d = iod(io);
    if (d->closed) return rb_raise(cIOError, "closed stream");
    if (write && !d->writable) return rb_raise(cIOError, "not opened for writing");
    if (!write && !d->readable) return rb_raise(cIOError, "not opened for reading");
    return Qnil;
}

// writes a String (or anything, via to_s) to an IO or to an object with #write
VALUE io_write_str(VALUE io, VALUE s) {
    if (!STRING_P(s)) {
        s = obj_to_s(s);
        CK(s);
    }
    if (!is_io(io)) return funcall(io, intern("write"), 1, s);
    CK(io_check(io, true));
    IOData *d = iod(io);
    if (d->fp == stderr) fflush(stdout);
    fwrite(RSTR(s)->ptr, 1, RSTR(s)->len, d->fp);
    if (d->sync || d->fp == stderr) fflush(d->fp);
    return INT2FIX(RSTR(s)->len);
}

static VALUE puts_one(VALUE out, VALUE v, int depth) {
    if (ARRAY_P(v)) {
        if (depth > 64) return io_write_str(out, str_cstr("[...]\n"));
        if (!RARY(v)->len && depth == 0) return io_write_str(out, str_cstr("\n"));
        for (long i = 0; i < RARY(v)->len; i++) CK(puts_one(out, RARY(v)->ptr[i], depth + 1));
        return Qnil;
    }
    VALUE s;
    if (STRING_P(v)) s = v;
    else if (v == Qnil) s = str_new("", 0);
    else {
        VALUE a = HEAP_P(v) && !STRING_P(v) && TYPE_OF(v) != T_OBJECT ? Qnil : Qnil;
        (void)a;
        if (HEAP_P(v) && TYPE_OF(v) == T_OBJECT && respond_to(v, id_to_ary, true)) {
            VALUE ary = to_ary(v);
            CK(ary);
            if (ARRAY_P(ary)) return puts_one(out, ary, depth);
        }
        s = obj_to_s(v);
        CK(s);
        if (!STRING_P(s)) s = obj_inspect_default(v);
    }
    if (is_io(out)) {
        CK(io_check(out, true));
        IOData *d = iod(out);
        if (d->fp == stderr) fflush(stdout);
        fwrite(RSTR(s)->ptr, 1, RSTR(s)->len, d->fp);
        if (!RSTR(s)->len || RSTR(s)->ptr[RSTR(s)->len - 1] != '\n') fputc('\n', d->fp);
        if (d->sync || d->fp == stderr) fflush(d->fp);
        return Qnil;
    }
    VALUE line = str_dup(s);
    if (!RSTR(s)->len || RSTR(s)->ptr[RSTR(s)->len - 1] != '\n') str_cats(line, "\n");
    return funcall(out, intern("write"), 1, line);
}

static VALUE do_puts(VALUE out, int argc, VALUE *argv) {
    if (!argc) return io_write_str(out, str_cstr("\n")) == Qundef ? Qundef : Qnil;
    for (int i = 0; i < argc; i++) CK(puts_one(out, argv[i], 0));
    return Qnil;
}

static VALUE do_print(VALUE out, int argc, VALUE *argv) {
    for (int i = 0; i < argc; i++) CK(io_write_str(out, argv[i]));
    return Qnil;
}

static VALUE k_puts(NARGS) { (void)blk, (void)self; return do_puts(v_stdout, argc, argv); }
static VALUE k_print(NARGS) { (void)blk, (void)self; return do_print(v_stdout, argc, argv); }

static VALUE k_p(NARGS) {
    (void)blk, (void)self;
    for (int i = 0; i < argc; i++) {
        VALUE s = obj_inspect(argv[i]);
        CK(s);
        s = str_dup(s);
        str_cats(s, "\n");
        CK(io_write_str(v_stdout, s));
    }
    if (is_io(v_stdout)) fflush(iod(v_stdout)->fp);
    if (argc == 0) return Qnil;
    if (argc == 1) return argv[0];
    return ary_from(argc, argv);
}

static VALUE k_printf(NARGS) {
    (void)blk, (void)self;
    if (!argc) return Qnil;
    VALUE out = v_stdout;
    if (!STRING_P(argv[0])) {
        out = argv[0];
        argv++, argc--;
    }
    VALUE s = str_format(argc, argv);
    CK(s);
    CK(io_write_str(out, s));
    return Qnil;
}

static VALUE k_putc(NARGS) {
    UNUSED;
    (void)self;
    VALUE c = argv[0];
    char ch = FIXNUM_P(c) ? (char)FIX2LONG(c) : 0;
    VALUE s = FIXNUM_P(c) ? str_new(&ch, 1) : c;
    CK(io_write_str(v_stdout, STRING_P(s) && RSTR(s)->len > 1 ? str_new(RSTR(s)->ptr, 1) : s));
    return c;
}

static VALUE k_warn(NARGS) {
    (void)blk, (void)self;
    int n = argc;
    if (n && HASH_P(argv[n - 1])) n--;
    return do_puts(v_stderr, n, argv);
}

// --- reading ---
static VALUE read_line(VALUE io, VALUE sep, bool chomp) {
    CK(io_check(io, false));
    IOData *d = iod(io);
    if (d->fp == stdin) fflush(stdout);
    if (sep == Qnil) { // read everything
        VALUE s = str_new("", 0);
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, d->fp)) > 0) str_cat(s, buf, n);
        if (!RSTR(s)->len) return Qnil;
        return s;
    }
    const char *sp = RSTR(sep)->ptr;
    long sl = RSTR(sep)->len;
    bool para = sl == 0;
    if (para) sp = "\n\n", sl = 2;
    VALUE s = str_new("", 0);
    int c;
    if (para)
        while ((c = fgetc(d->fp)) == '\n') {
        }
    else c = fgetc(d->fp);
    if (c == EOF) return Qnil;
    for (; c != EOF; c = fgetc(d->fp)) {
        char ch = (char)c;
        str_cat(s, &ch, 1);
        if (RSTR(s)->len >= sl && ch == sp[sl - 1] && !memcmp(RSTR(s)->ptr + RSTR(s)->len - sl, sp, sl)) break;
    }
    d->lineno++;
    if (chomp && RSTR(s)->len >= sl && !memcmp(RSTR(s)->ptr + RSTR(s)->len - sl, sp, sl)) {
        RSTR(s)->len -= sl;
        if (sl == 1 && sp[0] == '\n' && RSTR(s)->len && RSTR(s)->ptr[RSTR(s)->len - 1] == '\r') RSTR(s)->len--;
        RSTR(s)->ptr[RSTR(s)->len] = 0;
    }
    return s;
}

static void line_args(int argc, VALUE *argv, VALUE *sep, bool *chomp) {
    *sep = str_cstr("\n");
    *chomp = false;
    for (int i = 0; i < argc; i++) {
        if (HASH_P(argv[i])) {
            VALUE v;
            if (hash_lookup(argv[i], SYM("chomp"), &v)) *chomp = RTEST(v);
        } else if (STRING_P(argv[i]) || argv[i] == Qnil) *sep = argv[i];
    }
}

static VALUE io_gets(NARGS) {
    (void)blk;
    VALUE sep;
    bool chomp;
    line_args(argc, argv, &sep, &chomp);
    VALUE s = read_line(self, sep, chomp);
    CK(s);
    VALUE g = intern("$_");
    tbl_set(globals, g, s);
    return s;
}

static VALUE k_gets(NARGS) {
    (void)self;
    if (is_io(v_stdin)) return io_gets(v_stdin, argc, argv, blk);
    return funcallv(v_stdin, intern("gets"), argc, argv, Qnil);
}

static VALUE io_readline(NARGS) {
    VALUE s = io_gets(self, argc, argv, blk);
    CK(s);
    if (s == Qnil) return rb_raise(cEOFError, "end of file reached");
    return s;
}

static VALUE k_readline(NARGS) {
    (void)self;
    return io_readline(v_stdin, argc, argv, blk);
}

static VALUE io_readlines(NARGS) {
    (void)blk;
    VALUE sep;
    bool chomp;
    line_args(argc, argv, &sep, &chomp);
    VALUE a = ary_new();
    if (sep == Qnil) {
        VALUE s = read_line(self, Qnil, false);
        CK(s);
        if (s != Qnil) ary_push(a, s);
        return a;
    }
    for (;;) {
        VALUE s = read_line(self, sep, chomp);
        CK(s);
        if (s == Qnil) break;
        ary_push(a, s);
    }
    return a;
}

static VALUE k_readlines(NARGS) {
    (void)self;
    return io_readlines(v_stdin, argc, argv, blk);
}

static VALUE io_read(NARGS) {
    (void)blk;
    CK(io_check(self, false));
    IOData *d = iod(self);
    if (d->fp == stdin) fflush(stdout);
    if (argc && argv[0] != Qnil) {
        long n = FIX2LONG(argv[0]);
        VALUE s = str_buf(n);
        char *buf = xmalloc(n ? n : 1);
        size_t got = fread(buf, 1, n, d->fp);
        str_cat(s, buf, got);
        free(buf);
        if (!got && n) return Qnil;
        return s;
    }
    VALUE s = str_new("", 0);
    char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, d->fp)) > 0) str_cat(s, buf, got);
    return s;
}

static VALUE io_getc(NARGS) {
    UNUSED;
    CK(io_check(self, false));
    IOData *d = iod(self);
    int c = fgetc(d->fp);
    if (c == EOF) return Qnil;
    char buf[4] = {(char)c};
    int n = 1;
    int need = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
    while (n < need) {
        int x = fgetc(d->fp);
        if (x == EOF) break;
        buf[n++] = (char)x;
    }
    return str_new(buf, n);
}

static VALUE io_eof(NARGS) {
    UNUSED;
    CK(io_check(self, false));
    IOData *d = iod(self);
    int c = fgetc(d->fp);
    if (c == EOF) return Qtrue;
    ungetc(c, d->fp);
    return Qfalse;
}

static VALUE io_write(NARGS) {
    (void)blk;
    long n = 0;
    for (int i = 0; i < argc; i++) {
        VALUE r = io_write_str(self, argv[i]);
        CK(r);
        if (FIXNUM_P(r)) n += FIX2LONG(r);
    }
    return INT2FIX(n);
}

static VALUE io_puts(NARGS) { (void)blk; return do_puts(self, argc, argv); }
static VALUE io_print(NARGS) { (void)blk; return do_print(self, argc, argv); }

static VALUE io_lshift(NARGS) {
    UNUSED;
    CK(io_write_str(self, argv[0]));
    return self;
}

static VALUE io_printf(NARGS) {
    (void)blk;
    VALUE s = str_format(argc, argv);
    CK(s);
    CK(io_write_str(self, s));
    return Qnil;
}

static VALUE io_flush(NARGS) {
    UNUSED;
    if (!iod(self)->closed) fflush(iod(self)->fp);
    return self;
}

static VALUE io_sync(NARGS) { UNUSED; return BOOL(iod(self)->sync); }
static VALUE io_set_sync(NARGS) {
    UNUSED;
    iod(self)->sync = RTEST(argv[0]);
    if (iod(self)->sync) fflush(iod(self)->fp);
    return argv[0];
}
static VALUE io_fileno(NARGS) { UNUSED; return INT2FIX(fileno(iod(self)->fp)); }
static VALUE io_tty(NARGS) { UNUSED; return BOOL(!iod(self)->closed && isatty(fileno(iod(self)->fp))); }
static VALUE io_lineno(NARGS) { UNUSED; return INT2FIX(iod(self)->lineno); }

static VALUE io_close(NARGS) {
    UNUSED;
    IOData *d = iod(self);
    if (!d->closed) {
        if (d->own) fclose(d->fp);
        else fflush(d->fp);
        d->closed = true;
    }
    return Qnil;
}

static VALUE io_closed(NARGS) { UNUSED; return BOOL(iod(self)->closed); }

static VALUE io_rewind(NARGS) {
    UNUSED;
    CK(io_check(self, false));
    rewind(iod(self)->fp);
    iod(self)->lineno = 0;
    return INT2FIX(0);
}

static VALUE io_seek(NARGS) {
    (void)blk;
    fseek(iod(self)->fp, FIX2LONG(argv[0]), argc > 1 ? (int)FIX2LONG(argv[1]) : SEEK_SET);
    return INT2FIX(0);
}

static VALUE io_pos(NARGS) { UNUSED; return INT2FIX(ftell(iod(self)->fp)); }
static VALUE io_path(NARGS) { UNUSED; return ivar_get(self, intern("@path")); }

static VALUE io_inspect(NARGS) {
    UNUSED;
    VALUE p = ivar_get(self, intern("@path"));
    IOData *d = iod(self);
    const char *nm = d->fp == stdout ? "<STDOUT>" : d->fp == stderr ? "<STDERR>" : d->fp == stdin ? "<STDIN>" : 0;
    return str_fmt("#<%s:%s%s>", obj_cname(self), nm ? nm : STRING_P(p) ? str_cz(p) : "fd", d->closed ? " (closed)" : "");
}

// --- File ---
static VALUE path_arg(VALUE v) {
    if (STRING_P(v)) return v;
    if (is_io(v)) return ivar_get(v, intern("@path"));
    if (HEAP_P(v) && respond_to(v, intern("to_path"), true)) return funcall(v, intern("to_path"), 0);
    return to_str(v);
}

static VALUE file_open(VALUE klass, int argc, VALUE *argv) {
    VALUE path = path_arg(argv[0]);
    CK(path);
    const char *mode = "r";
    if (argc > 1 && STRING_P(argv[1])) mode = str_cz(argv[1]);
    else if (argc > 1 && HASH_P(argv[argc - 1])) {
        VALUE m;
        if (hash_lookup(argv[argc - 1], SYM("mode"), &m) && STRING_P(m)) mode = str_cz(m);
    }
    char m2[8];
    int k = 0;
    for (const char *p = mode; *p && k < 6; p++)
        if (*p != 'b' && *p != 't' && *p != ':') m2[k++] = *p;
        else if (*p == ':') break;
    m2[k] = 0;
    FILE *fp = fopen(str_cz(path), m2);
    if (!fp) return raise_errno(errno, "rb_sysopen", str_cz(path));
    bool r = m2[0] == 'r' || strchr(m2, '+');
    bool w = m2[0] != 'r' || strchr(m2, '+');
    VALUE f = io_wrap(klass, fp, r, w, true);
    ivar_set(f, intern("@path"), str_dup(path));
    return f;
}

static VALUE f_s_open(NARGS) {
    VALUE f = file_open(self, argc, argv);
    CK(f);
    if (blk == Qnil) return f;
    VALUE r = yield1(blk, f);
    IOData *d = iod(f);
    if (!d->closed) {
        fclose(d->fp);
        d->closed = true;
    }
    return r;
}

static VALUE f_s_new(NARGS) { (void)blk; return file_open(self, argc, argv); }

static VALUE f_s_read(NARGS) {
    (void)blk;
    VALUE f = file_open(cFile, 1, argv);
    CK(f);
    VALUE s = io_read(f, 0, 0, Qnil);
    fclose(iod(f)->fp);
    iod(f)->closed = true;
    (void)argc, (void)self;
    return s;
}

static VALUE f_s_readlines(NARGS) {
    (void)blk, (void)self;
    VALUE f = file_open(cFile, 1, argv);
    CK(f);
    VALUE a = io_readlines(f, argc - 1, argv + 1, Qnil);
    fclose(iod(f)->fp);
    iod(f)->closed = true;
    return a;
}

static VALUE f_s_write(NARGS) {
    (void)blk, (void)self;
    VALUE args[2] = {argv[0], str_cstr("w")};
    if (argc > 2 && HASH_P(argv[2])) {
        VALUE m;
        if (hash_lookup(argv[2], SYM("mode"), &m)) args[1] = m;
    }
    VALUE f = file_open(cFile, 2, args);
    CK(f);
    VALUE n = io_write_str(f, argv[1]);
    fclose(iod(f)->fp);
    iod(f)->closed = true;
    return n;
}

static bool do_stat(VALUE p, struct stat *st) {
    VALUE s = path_arg(p);
    if (s == Qundef) {
        unw.kind = U_NONE;
        return false;
    }
    return stat(str_cz(s), st) == 0;
}

static VALUE f_s_exist(NARGS) {
    UNUSED;
    (void)self;
    struct stat st;
    return BOOL(do_stat(argv[0], &st));
}

static VALUE f_s_file_p(NARGS) {
    UNUSED;
    (void)self;
    struct stat st;
    return BOOL(do_stat(argv[0], &st) && S_ISREG(st.st_mode));
}

static VALUE f_s_dir_p(NARGS) {
    UNUSED;
    (void)self;
    struct stat st;
    return BOOL(do_stat(argv[0], &st) && S_ISDIR(st.st_mode));
}

static VALUE f_s_size(NARGS) {
    UNUSED;
    (void)self;
    struct stat st;
    if (!do_stat(argv[0], &st)) return raise_errno(errno, "rb_file_s_size", str_cz(path_arg(argv[0])));
    return INT2FIX(st.st_size);
}

static VALUE f_s_zero_p(NARGS) {
    UNUSED;
    (void)self;
    struct stat st;
    return BOOL(do_stat(argv[0], &st) && st.st_size == 0);
}

static VALUE f_s_mtime(NARGS) {
    UNUSED;
    (void)self;
    struct stat st;
    if (!do_stat(argv[0], &st)) return raise_errno(errno, "rb_file_s_mtime", str_cz(path_arg(argv[0])));
    return funcall(cTime, intern("at"), 1, INT2FIX(st.st_mtime));
}

static VALUE f_s_delete(NARGS) {
    (void)blk, (void)self;
    for (int i = 0; i < argc; i++) {
        VALUE p = path_arg(argv[i]);
        CK(p);
        if (unlink(str_cz(p)) != 0) return raise_errno(errno, "apply2files", str_cz(p));
    }
    return INT2FIX(argc);
}

static VALUE f_s_rename(NARGS) {
    UNUSED;
    (void)self;
    VALUE a = path_arg(argv[0]), b = path_arg(argv[1]);
    CK(a);
    CK(b);
    if (rename(str_cz(a), str_cz(b)) != 0) return raise_errno(errno, "rb_file_s_rename", str_cz(a));
    return INT2FIX(0);
}

static VALUE f_s_basename(NARGS) {
    (void)blk, (void)self;
    VALUE p = path_arg(argv[0]);
    CK(p);
    const char *s = str_cz(p);
    long n = strlen(s);
    while (n > 1 && s[n - 1] == '/') n--;
    long b = n;
    while (b > 0 && s[b - 1] != '/') b--;
    long len = n - b;
    if (argc > 1) {
        const char *suf = str_cz(argv[1]);
        if (!strcmp(suf, ".*")) {
            for (long i = len - 1; i > 0; i--)
                if (s[b + i] == '.') {
                    len = i;
                    break;
                }
        } else {
            long sl = strlen(suf);
            if (sl < len && !memcmp(s + b + len - sl, suf, sl)) len -= sl;
        }
    }
    return str_new(s + b, len);
}

static VALUE f_s_dirname(NARGS) {
    UNUSED;
    (void)self;
    VALUE p = path_arg(argv[0]);
    CK(p);
    const char *s = str_cz(p);
    long n = strlen(s);
    while (n > 1 && s[n - 1] == '/') n--;
    while (n > 0 && s[n - 1] != '/') n--;
    while (n > 1 && s[n - 1] == '/') n--;
    if (n == 0) return str_cstr(".");
    return str_new(s, n);
}

static VALUE f_s_extname(NARGS) {
    UNUSED;
    (void)self;
    VALUE p = path_arg(argv[0]);
    CK(p);
    const char *s = str_cz(p);
    const char *base = strrchr(s, '/');
    base = base ? base + 1 : s;
    const char *dot = strrchr(base, '.');
    if (!dot || dot == base || !dot[1]) return str_new("", 0);
    return str_cstr(dot);
}

static VALUE path_join_into(VALUE out, VALUE v, int depth) {
    if (ARRAY_P(v)) {
        if (depth > 32) return rb_raise(cArgumentError, "recursive array");
        for (long i = 0; i < RARY(v)->len; i++) CK(path_join_into(out, RARY(v)->ptr[i], depth + 1));
        return out;
    }
    VALUE s = path_arg(v);
    CK(s);
    if (RSTR(out)->len) {
        bool a = RSTR(out)->ptr[RSTR(out)->len - 1] == '/';
        bool b = RSTR(s)->len && RSTR(s)->ptr[0] == '/';
        if (a && b) RSTR(out)->len--;
        else if (!a && !b) str_cats(out, "/");
    }
    str_append(out, s);
    return out;
}

static VALUE f_s_join(NARGS) {
    (void)blk, (void)self;
    VALUE out = str_new("", 0);
    for (int i = 0; i < argc; i++) CK(path_join_into(out, argv[i], 0));
    return out;
}

static VALUE f_s_expand_path(NARGS) {
    (void)blk, (void)self;
    VALUE p = path_arg(argv[0]);
    CK(p);
    char buf[2048];
    const char *s = str_cz(p);
    if (s[0] == '~') {
        const char *home = getenv("HOME");
        snprintf(buf, sizeof buf, "%s%s", home ? home : "/", s + 1);
    } else if (s[0] == '/') snprintf(buf, sizeof buf, "%s", s);
    else {
        char cwd[1024];
        if (argc > 1) snprintf(cwd, sizeof cwd, "%s", str_cz(argv[1]));
        else if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "/");
        snprintf(buf, sizeof buf, "%s/%s", cwd, s);
    }
    // normalize . and ..
    char *parts[256];
    int np = 0;
    for (char *t = strtok(buf, "/"); t && np < 256; t = strtok(0, "/")) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) {
            if (np) np--;
            continue;
        }
        parts[np++] = t;
    }
    VALUE out = str_new("", 0);
    for (int i = 0; i < np; i++) {
        str_cats(out, "/");
        str_cats(out, parts[i]);
    }
    if (!np) str_cats(out, "/");
    return out;
}

static VALUE f_s_absolute_p(NARGS) {
    UNUSED;
    (void)self;
    VALUE p = path_arg(argv[0]);
    CK(p);
    return BOOL(RSTR(p)->len && RSTR(p)->ptr[0] == '/');
}

// --- Dir ---
static VALUE d_s_pwd(NARGS) {
    UNUSED;
    (void)self;
    char buf[1024];
    if (!getcwd(buf, sizeof buf)) return str_cstr("/");
    return str_cstr(buf);
}

static VALUE d_s_chdir(NARGS) {
    (void)self;
    const char *to = argc ? str_cz(argv[0]) : getenv("HOME");
    char old[1024];
    if (!getcwd(old, sizeof old)) old[0] = 0;
    if (!to || chdir(to) != 0) return raise_errno(errno, "dir_s_chdir", to ? to : "~");
    if (blk != Qnil) {
        VALUE r = yield1(blk, str_cstr(to));
        if (chdir(old) != 0) {
        }
        return r;
    }
    return INT2FIX(0);
}

static VALUE list_dir(const char *path, bool dots) {
    DIR *d = opendir(path);
    if (!d) return raise_errno(errno, "dir_initialize", path);
    VALUE a = ary_new();
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!dots && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))) continue;
        ary_push(a, str_cstr(e->d_name));
    }
    closedir(d);
    return a;
}

static VALUE d_s_entries(NARGS) { UNUSED; (void)self; return list_dir(str_cz(argv[0]), true); }
static VALUE d_s_children(NARGS) { UNUSED; (void)self; return list_dir(str_cz(argv[0]), false); }

static VALUE d_s_mkdir(NARGS) {
    UNUSED;
    (void)self;
    if (mkdir(str_cz(argv[0]), 0755) != 0) return raise_errno(errno, "dir_s_mkdir", str_cz(argv[0]));
    return INT2FIX(0);
}

static VALUE d_s_rmdir(NARGS) {
    UNUSED;
    (void)self;
    if (rmdir(str_cz(argv[0])) != 0) return raise_errno(errno, "dir_s_rmdir", str_cz(argv[0]));
    return INT2FIX(0);
}

static bool glob_match_rest(const char *p, const char *s);
static bool glob_match(const char *p, const char *s) {
    if (*s == '.' && *p != '.') return false;
    for (;;) {
        if (!*p) return !*s;
        if (*p == '*') {
            p++;
            for (const char *t = s;; t++) {
                if (glob_match_rest(p, t)) return true;
                if (!*t) return false;
            }
        }
        if (!*s) return false;
        if (*p == '?' || *p == *s) {
            p++, s++;
            continue;
        }
        if (*p == '{') { // {a,b}
            const char *close = strchr(p, '}');
            if (!close) return false;
            const char *opt = p + 1;
            while (opt < close) {
                const char *end = opt;
                while (end < close && *end != ',') end++;
                char buf[512];
                snprintf(buf, sizeof buf, "%.*s%s", (int)(end - opt), opt, close + 1);
                if (glob_match_rest(buf, s)) return true;
                opt = end + 1;
            }
            return false;
        }
        return false;
    }
}

static bool glob_match_rest(const char *p, const char *s) {
    // like glob_match, without the leading-dot rule
    for (;;) {
        if (!*p) return !*s;
        if (*p == '*') {
            p++;
            for (const char *t = s;; t++) {
                if (glob_match_rest(p, t)) return true;
                if (!*t) return false;
            }
        }
        if (*p == '{') return glob_match(p, s) || false;
        if (!*s) return false;
        if (*p == '?' || *p == *s) {
            p++, s++;
            continue;
        }
        return false;
    }
}

static void glob_walk(VALUE out, const char *dir, const char *pat) {
    // pat: remaining pattern components separated by '/'
    const char *sl = strchr(pat, '/');
    char comp[512];
    long cl = sl ? sl - pat : (long)strlen(pat);
    snprintf(comp, sizeof comp, "%.*s", (int)cl, pat);
    const char *rest = sl ? sl + 1 : 0;
    if (!strcmp(comp, "**")) {
        // zero or more directories
        if (rest) glob_walk(out, dir, rest);
        DIR *d = opendir(*dir ? dir : ".");
        if (!d) return;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char sub[1024];
            snprintf(sub, sizeof sub, "%s%s%s", dir, *dir && dir[strlen(dir) - 1] != '/' ? "/" : "", e->d_name);
            struct stat st;
            if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) glob_walk(out, sub, pat);
        }
        closedir(d);
        return;
    }
    if (!strpbrk(comp, "*?{[")) {
        char sub[1024];
        snprintf(sub, sizeof sub, "%s%s%s", dir, *dir && dir[strlen(dir) - 1] != '/' ? "/" : "", comp);
        struct stat st;
        if (stat(sub, &st) != 0) return;
        if (rest) glob_walk(out, sub, rest);
        else ary_push(out, str_cstr(sub));
        return;
    }
    DIR *d = opendir(*dir ? dir : ".");
    if (!d) return;
    struct dirent *e;
    VALUE names = ary_new();
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && glob_match(comp, e->d_name))
            ary_push(names, str_cstr(e->d_name));
    closedir(d);
    ary_sort_bang(names, Qnil);
    for (long i = 0; i < RARY(names)->len; i++) {
        char sub[1024];
        snprintf(sub, sizeof sub, "%s%s%s", dir, *dir && dir[strlen(dir) - 1] != '/' ? "/" : "", str_cz(RARY(names)->ptr[i]));
        if (rest) {
            struct stat st;
            if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) glob_walk(out, sub, rest);
        } else ary_push(out, str_cstr(sub));
    }
}

static VALUE d_s_glob(NARGS) {
    (void)argc, (void)self;
    VALUE pats = ARRAY_P(argv[0]) ? argv[0] : ary_from(1, argv);
    VALUE out = ary_new();
    for (long i = 0; i < RARY(pats)->len; i++) {
        const char *p = str_cz(RARY(pats)->ptr[i]);
        if (p[0] == '/') glob_walk(out, "/", p + 1);
        else glob_walk(out, "", p);
    }
    if (blk != Qnil) {
        for (long i = 0; i < RARY(out)->len; i++) CK(yield1(blk, RARY(out)->ptr[i]));
        return Qnil;
    }
    return out;
}

static VALUE d_s_exist(NARGS) { return f_s_dir_p(self, argc, argv, blk); }

void init_io(void) {
    cIO = class_new(cObject, "IO", 0);
    cFile = class_new(cIO, "File", 0);
    cDir = class_new(cObject, "Dir", 0);
    gc_register(&cIO);
    gc_register(&cFile);
    gc_register(&cDir);
    include_module(cIO, mEnumerable);
    VALUE c = cIO;
    defm(c, "write", io_write, 0, -1);
    defm(c, "puts", io_puts, 0, -1);
    defm(c, "print", io_print, 0, -1);
    defm(c, "printf", io_printf, 1, -1);
    defm(c, "<<", io_lshift, 1, 1);
    defm(c, "flush", io_flush, 0, 0);
    defm(c, "fsync", io_flush, 0, 0);
    defm(c, "sync", io_sync, 0, 0);
    defm(c, "sync=", io_set_sync, 1, 1);
    defm(c, "fileno", io_fileno, 0, 0);
    defm(c, "tty?", io_tty, 0, 0);
    defm(c, "isatty", io_tty, 0, 0);
    defm(c, "gets", io_gets, 0, 3);
    defm(c, "readline", io_readline, 0, 3);
    defm(c, "readlines", io_readlines, 0, 3);
    defm(c, "read", io_read, 0, 2);
    defm(c, "getc", io_getc, 0, 0);
    defm(c, "eof?", io_eof, 0, 0);
    defm(c, "eof", io_eof, 0, 0);
    defm(c, "close", io_close, 0, 0);
    defm(c, "closed?", io_closed, 0, 0);
    defm(c, "rewind", io_rewind, 0, 0);
    defm(c, "seek", io_seek, 1, 2);
    defm(c, "pos", io_pos, 0, 0);
    defm(c, "tell", io_pos, 0, 0);
    defm(c, "lineno", io_lineno, 0, 0);
    defm(c, "inspect", io_inspect, 0, 0);
    defconst(c, "SEEK_SET", INT2FIX(SEEK_SET));
    defconst(c, "SEEK_CUR", INT2FIX(SEEK_CUR));
    defconst(c, "SEEK_END", INT2FIX(SEEK_END));
    defm(cFile, "path", io_path, 0, 0);
    defm(cFile, "to_path", io_path, 0, 0);
    c = cFile;
    defs(c, "open", f_s_open, 1, 3);
    defs(c, "new", f_s_new, 1, 3);
    defs(c, "read", f_s_read, 1, 2);
    defs(c, "readlines", f_s_readlines, 1, 3);
    defs(c, "write", f_s_write, 2, 3);
    defs(c, "exist?", f_s_exist, 1, 1);
    defs(c, "file?", f_s_file_p, 1, 1);
    defs(c, "directory?", f_s_dir_p, 1, 1);
    defs(c, "readable?", f_s_exist, 1, 1);
    defs(c, "size", f_s_size, 1, 1);
    defs(c, "zero?", f_s_zero_p, 1, 1);
    defs(c, "empty?", f_s_zero_p, 1, 1);
    defs(c, "mtime", f_s_mtime, 1, 1);
    defs(c, "delete", f_s_delete, 0, -1);
    defs(c, "unlink", f_s_delete, 0, -1);
    defs(c, "rename", f_s_rename, 2, 2);
    defs(c, "basename", f_s_basename, 1, 2);
    defs(c, "dirname", f_s_dirname, 1, 2);
    defs(c, "extname", f_s_extname, 1, 1);
    defs(c, "join", f_s_join, 0, -1);
    defs(c, "expand_path", f_s_expand_path, 1, 2);
    defs(c, "absolute_path", f_s_expand_path, 1, 2);
    defs(c, "absolute_path?", f_s_absolute_p, 1, 1);
    defconst(c, "SEPARATOR", str_cstr("/"));
    defconst(c, "ALT_SEPARATOR", Qnil);
    defconst(c, "PATH_SEPARATOR", str_cstr(":"));
    c = cDir;
    defs(c, "pwd", d_s_pwd, 0, 0);
    defs(c, "getwd", d_s_pwd, 0, 0);
    defs(c, "chdir", d_s_chdir, 0, 1);
    defs(c, "entries", d_s_entries, 1, 1);
    defs(c, "children", d_s_children, 1, 1);
    defs(c, "mkdir", d_s_mkdir, 1, 2);
    defs(c, "rmdir", d_s_rmdir, 1, 1);
    defs(c, "delete", d_s_rmdir, 1, 1);
    defs(c, "glob", d_s_glob, 1, 2);
    defs(c, "[]", d_s_glob, 1, 1);
    defs(c, "exist?", d_s_exist, 1, 1);

    VALUE k = mKernel;
    defpriv(k, "puts", k_puts, 0, -1);
    defpriv(k, "print", k_print, 0, -1);
    defpriv(k, "p", k_p, 0, -1);
    defpriv(k, "pp", k_p, 0, -1);
    defpriv(k, "printf", k_printf, 0, -1);
    defpriv(k, "putc", k_putc, 1, 1);
    defpriv(k, "warn", k_warn, 0, -1);
    defpriv(k, "gets", k_gets, 0, 2);
    defpriv(k, "readline", k_readline, 0, 2);
    defpriv(k, "readlines", k_readlines, 0, 2);
    defpriv(k, "open", f_s_open, 1, 3);

    v_stdout = io_wrap(cIO, stdout, false, true, false);
    v_stderr = io_wrap(cIO, stderr, false, true, false);
    v_stdin = io_wrap(cIO, stdin, true, false, false);
    defconst(cObject, "STDOUT", v_stdout);
    defconst(cObject, "STDERR", v_stderr);
    defconst(cObject, "STDIN", v_stdin);
    set_gvar_c("$stdout", v_stdout);
    set_gvar_c("$stderr", v_stderr);
    set_gvar_c("$stdin", v_stdin);
    set_gvar_c("$>", v_stdout);
    set_gvar_c("$<", v_stdin);
}
