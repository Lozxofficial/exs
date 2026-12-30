// exs Lua: the io, os and utf8 libraries.
#include "lua.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ARG(i) lua_arg(L, i)
#define NARGS lua_gettop(L)

// --- files -----------------------------------------------------------------------------------

typedef struct LFile {
    FILE *f;
    int closed;
    int isstd;
} LFile;

static Table *file_meta;   // set at open (kept alive in the registry)
static Value io_in, io_out; // default input/output (registry keeps them alive too)

static void file_fin(void *p) {
    LFile *lf = p;
    if (!lf->closed && !lf->isstd && lf->f) fclose(lf->f);
    lf->closed = 1;
}

static Value new_file(lua_State *L, FILE *f, int isstd) {
    Udata *u = udata_new(L, sizeof(LFile));
    LFile *lf = (LFile *)u->data;
    lf->f = f;
    lf->closed = 0;
    lf->isstd = isstd;
    u->meta = file_meta;
    u->fin = file_fin;
    Value v;
    setgc(&v, T_UDATA, u);
    return v;
}

static LFile *to_file(lua_State *L, int arg) {
    Value *v = ARG(arg);
    if (!v || v->t != T_UDATA || udv(v)->meta != file_meta) type_error(L, arg, "FILE*");
    return (LFile *)udv(v)->data;
}

static LFile *check_file(lua_State *L, int arg) {
    LFile *lf = to_file(L, arg);
    if (lf->closed) lib_error(L, "attempt to use a closed file");
    return lf;
}

static int file_result(lua_State *L, int ok, const char *fname) {
    if (ok) {
        lua_pushbool(L, 1);
        return 1;
    }
    int en = errno;
    lua_pushnil(L);
    if (fname) lua_pushfstr(L, "%s: %s", fname, strerror(en));
    else lua_pushstr(L, strerror(en));
    lua_pushint(L, en);
    return 3;
}

static int read_number(lua_State *L, FILE *f) {
    char buf[201];
    int n = 0, c;
    do c = fgetc(f); while (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v');
    while (c != EOF && n < 200 && (strchr("0123456789+-.eExXpPabcdefABCDEF", c))) {
        buf[n++] = (char)c;
        c = fgetc(f);
    }
    if (c != EOF) ungetc(c, f);
    buf[n] = 0;
    Value v;
    if (str2number(buf, (size_t)n, &v)) {
        lua_pushvalue_v(L, &v);
        return 1;
    }
    lua_pushnil(L);
    return 0;
}

static int read_line(lua_State *L, FILE *f, int chop) {
    Buf b = {0};
    int c;
    while ((c = fgetc(f)) != EOF && c != '\n') buf_addc(&b, (char)c);
    if (c == '\n' && !chop) buf_addc(&b, '\n');
    int ok = c == '\n' || b.n > 0;
    if (ok) lua_pushlstr(L, b.s ? b.s : "", b.n);
    else lua_pushnil(L);
    buf_free(&b);
    return ok;
}

static void read_all(lua_State *L, FILE *f) {
    Buf b = {0};
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, n);
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
}

static int read_chars(lua_State *L, FILE *f, size_t n) {
    Buf b = {0};
    char tmp[4096];
    while (n > 0) {
        size_t want = n < sizeof tmp ? n : sizeof tmp;
        size_t got = fread(tmp, 1, want, f);
        if (got == 0) break;
        buf_add(&b, tmp, got);
        n -= got;
    }
    int ok = b.n > 0;
    if (ok) lua_pushlstr(L, b.s, b.n);
    else lua_pushnil(L);
    buf_free(&b);
    return ok;
}

// reads per the formats in args first..NARGS
static int g_read(lua_State *L, FILE *f, int first) {
    int nargs = NARGS - first + 1;
    clearerr(f);
    if (nargs <= 0) {
        read_line(L, f, 1);
        return 1;
    }
    int n, ok = 1;
    for (n = first; nargs-- && ok; n++) {
        Value *v = ARG(n);
        if (v->t == T_INT || v->t == T_FLT) {
            lua_Integer l = check_int(L, n);
            if (l == 0) {
                int c = fgetc(f);
                if (c != EOF) ungetc(c, f);
                if (c != EOF) lua_pushlstr(L, "", 0);
                else lua_pushnil(L);
                ok = c != EOF;
            } else ok = read_chars(L, f, (size_t)l);
        } else {
            const char *p = check_lstr(L, n, NULL);
            if (*p == '*') p++;
            switch (*p) {
            case 'n': ok = read_number(L, f); break;
            case 'l': ok = read_line(L, f, 1); break;
            case 'L': ok = read_line(L, f, 0); break;
            case 'a': read_all(L, f); ok = 1; break;
            default: arg_error(L, n, "invalid format");
            }
        }
    }
    if (ferror(f)) return file_result(L, 0, NULL);
    if (!ok) {
        L->top--;
        lua_pushnil(L);
    }
    return n - first;
}

static int g_write(lua_State *L, FILE *f, int first, const Value *self) {
    int n = NARGS;
    int status = 1;
    for (int i = first; i <= n; i++) {
        Value *v = ARG(i);
        if (v->t == T_INT || v->t == T_FLT) {
            char b[64];
            int len = v->t == T_INT ? num2str(v, b) : snprintf(b, sizeof b, "%.14g", v->u.n);
            status = status && fwrite(b, 1, (size_t)len, f) == (size_t)len;
        } else {
            size_t l;
            const char *s = check_lstr(L, i, &l);
            status = status && fwrite(s, 1, l, f) == l;
        }
    }
    if (status) {
        lua_pushvalue_v(L, self);
        return 1;
    }
    return file_result(L, 0, NULL);
}

static FILE *default_file(lua_State *L, Value *which, const char *what) {
    LFile *lf = (LFile *)udv(which)->data;
    if (lf->closed) lib_error(L, "default %s file is closed", what);
    return lf->f;
}

static int io_write(lua_State *L) { return g_write(L, default_file(L, &io_out, "output"), 1, &io_out); }
static int io_read(lua_State *L) { return g_read(L, default_file(L, &io_in, "input"), 1); }

static int f_write(lua_State *L) {
    LFile *lf = check_file(L, 1);
    Value self = *ARG(1);
    return g_write(L, lf->f, 2, &self);
}
static int f_read(lua_State *L) { return g_read(L, check_file(L, 1)->f, 2); }

static int f_close(lua_State *L) {
    LFile *lf = NARGS >= 1 ? check_file(L, 1) : (LFile *)udv(&io_out)->data;
    if (lf->isstd) {
        lua_pushnil(L);
        lua_pushstr(L, "cannot close standard file");
        return 2;
    }
    int ok = fclose(lf->f) == 0;
    lf->closed = 1;
    return file_result(L, ok, NULL);
}

static int f_flush(lua_State *L) {
    LFile *lf = check_file(L, 1);
    return file_result(L, fflush(lf->f) == 0, NULL);
}

static int io_flush(lua_State *L) { return file_result(L, fflush(default_file(L, &io_out, "output")) == 0, NULL); }

static int f_seek(lua_State *L) {
    static const char *const modes[] = {"set", "cur", "end", NULL};
    static const int whence[] = {SEEK_SET, SEEK_CUR, SEEK_END};
    LFile *lf = check_file(L, 1);
    int op = check_option(L, 2, "cur", modes);
    lua_Integer off = opt_int(L, 3, 0);
    if (fseek(lf->f, (long)off, whence[op]) != 0) return file_result(L, 0, NULL);
    lua_pushint(L, (lua_Integer)ftell(lf->f));
    return 1;
}

static int f_setvbuf(lua_State *L) {
    check_file(L, 1);
    lua_pushbool(L, 1);
    return 1;
}

static int f_tostring(lua_State *L) {
    LFile *lf = to_file(L, 1);
    if (lf->closed) lua_pushstr(L, "file (closed)");
    else lua_pushfstr(L, "file (%p)", (void *)lf);
    return 1;
}

static int lines_aux(lua_State *L) {
    // upvalues: file, close-at-eof flag, formats...
    Value fv = *lua_upv(L, 0);
    LFile *lf = (LFile *)udv(&fv)->data;
    if (lf->closed) lib_error(L, "file is already closed");
    CClosure *self = cclv(&S(L->ci[L->nci - 1].func));
    int nfmt = self->nup - 2;
    lua_settop(L, 0);
    for (int i = 0; i < nfmt; i++) lua_pushvalue_v(L, &self->up[2 + i]);
    int n = g_read(L, lf->f, 1);
    if (!isfalse(&S(L->top - n))) return n;
    if (!isfalse(lua_upv(L, 1))) {
        fclose(lf->f);
        lf->closed = 1;
    }
    return n;
}

static int make_lines(lua_State *L, Value *file, int toclose, int firstfmt) {
    int nfmt = NARGS - firstfmt + 1;
    if (nfmt < 0) nfmt = 0;
    if (nfmt > 250) arg_error(L, firstfmt + 250, "too many arguments");
    Value fv = *file;
    int base = L->top;
    lua_pushvalue_v(L, &fv);
    lua_pushbool(L, toclose);
    for (int i = 0; i < nfmt; i++) lua_pushvalue_v(L, ARG(firstfmt + i));
    (void)base;
    lua_pushcfn(L, lines_aux, "lines", 2 + nfmt);
    if (toclose) {
        lua_pushnil(L);
        lua_pushnil(L);
        lua_pushvalue_v(L, &fv);
        return 4;
    }
    return 1;
}

static int f_lines(lua_State *L) {
    check_file(L, 1);
    Value fv = *ARG(1);
    return make_lines(L, &fv, 0, 2);
}

static int io_open(lua_State *L) {
    const char *name = check_lstr(L, 1, NULL);
    const char *mode = opt_lstr(L, 2, "r", NULL);
    const char *m = mode;
    if (!(*m == 'r' || *m == 'w' || *m == 'a') || (m[1] == '+' ? (m++, 0) : 0) ||
        strspn(m + 1, "b") != strlen(m + 1))
        arg_error(L, 2, "invalid mode");
    FILE *f = fopen(name, mode);
    if (!f) return file_result(L, 0, name);
    Value v = new_file(L, f, 0);
    lua_pushvalue_v(L, &v);
    return 1;
}

static int io_lines(lua_State *L) {
    if (NARGS < 1 || ARG(1)->t == T_NIL) {
        lua_settop(L, 1);
        return make_lines(L, &io_in, 0, 2);
    }
    const char *name = check_lstr(L, 1, NULL);
    FILE *f = fopen(name, "r");
    if (!f) lib_error(L, "%s: %s", name, strerror(errno));
    Value v = new_file(L, f, 0);
    lua_pushvalue_v(L, &v); // keep it reachable
    return make_lines(L, &v, 1, 2);
}

static int g_iofile(lua_State *L, Value *which, const char *mode) {
    Value *a = ARG(1);
    if (a && a->t != T_NIL) {
        if (a->t == T_STR) {
            FILE *f = fopen(strv(a)->s, mode);
            if (!f) lib_error(L, "cannot open file '%s' (%s)", strv(a)->s, strerror(errno));
            *which = new_file(L, f, 0);
        } else {
            to_file(L, 1);
            *which = *a;
        }
        set_field(L, L->G->registry, mode[0] == 'r' ? "_IO_input" : "_IO_output", which);
    }
    lua_pushvalue_v(L, which);
    return 1;
}

static int io_input(lua_State *L) { return g_iofile(L, &io_in, "r"); }
static int io_output(lua_State *L) { return g_iofile(L, &io_out, "w"); }

static int io_type(lua_State *L) {
    check_any(L, 1);
    Value *v = ARG(1);
    if (v->t != T_UDATA || udv(v)->meta != file_meta) lua_pushnil(L);
    else lua_pushstr(L, ((LFile *)udv(v)->data)->closed ? "closed file" : "file");
    return 1;
}

static int io_close(lua_State *L) {
    if (NARGS < 1) {
        lua_pushvalue_v(L, &io_out);
        LFile *lf = (LFile *)udv(&io_out)->data;
        if (lf->isstd) {
            lua_pushnil(L);
            lua_pushstr(L, "cannot close standard file");
            return 2;
        }
    }
    return f_close(L);
}

void open_io(lua_State *L) {
    static const struct LReg funcs[] = {
        {"write", io_write}, {"read", io_read}, {"open", io_open}, {"lines", io_lines},
        {"close", io_close}, {"flush", io_flush}, {"input", io_input}, {"output", io_output},
        {"type", io_type}, {NULL, NULL},
    };
    static const struct LReg methods[] = {
        {"write", f_write}, {"read", f_read}, {"close", f_close}, {"flush", f_flush},
        {"seek", f_seek}, {"lines", f_lines}, {"setvbuf", f_setvbuf}, {NULL, NULL},
    };
    Table *io = new_lib(L, "io", funcs);
    file_meta = tab_new(L, 0, 8);
    Value v;
    settab(&v, file_meta);
    set_field(L, L->G->registry, "FILE*", &v);
    Table *idx = tab_new(L, 0, 8);
    set_funcs(L, idx, methods);
    settab(&v, idx);
    set_field(L, file_meta, "__index", &v);
    setstr(&v, str_newz(L, "FILE*"));
    set_field(L, file_meta, "__name", &v);
    setgc(&v, T_CFUNC, cclosure_new(L, f_tostring, "tostring", 0));
    set_field(L, file_meta, "__tostring", &v);
    setgc(&v, T_CFUNC, cclosure_new(L, f_close, "close", 0));
    set_field(L, file_meta, "__close", &v);
    v = new_file(L, stdin, 1);
    set_field(L, io, "stdin", &v);
    io_in = v;
    set_field(L, L->G->registry, "_IO_input", &v);
    v = new_file(L, stdout, 1);
    set_field(L, io, "stdout", &v);
    io_out = v;
    set_field(L, L->G->registry, "_IO_output", &v);
    v = new_file(L, stderr, 1);
    set_field(L, io, "stderr", &v);
}

// --- os --------------------------------------------------------------------------------------

static int os_time(lua_State *L) {
    Value *a = ARG(1);
    if (!a || a->t == T_NIL) {
        lua_pushint(L, (lua_Integer)time(NULL));
        return 1;
    }
    Table *t = check_tab(L, 1);
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    struct {
        const char *k;
        int *dst;
        int def, delta;
    } fields[] = {
        {"year", &tm.tm_year, -1, 1900}, {"month", &tm.tm_mon, -1, 1}, {"day", &tm.tm_mday, -1, 0},
        {"hour", &tm.tm_hour, 12, 0}, {"min", &tm.tm_min, 0, 0}, {"sec", &tm.tm_sec, 0, 0},
    };
    for (int i = 0; i < 6; i++) {
        const Value *v = tab_getstr(t, str_newz(L, fields[i].k));
        lua_Integer n;
        if (v->t == T_NIL) {
            if (fields[i].def < 0) lib_error(L, "field '%s' missing in date table", fields[i].k);
            n = fields[i].def;
        } else if (!tointeger_v(v, &n)) lib_error(L, "field '%s' is not an integer", fields[i].k);
        *fields[i].dst = (int)(n - fields[i].delta);
    }
    const Value *dst = tab_getstr(t, str_newz(L, "isdst"));
    tm.tm_isdst = dst->t == T_NIL ? -1 : !isfalse(dst);
    time_t r = mktime(&tm);
    lua_pushint(L, (lua_Integer)r);
    return 1;
}

static int os_clock(lua_State *L) {
    lua_pushnum(L, (lua_Number)clock() / (lua_Number)CLOCKS_PER_SEC);
    return 1;
}

static void set_int_field(lua_State *L, Table *t, const char *k, lua_Integer i) {
    Value v;
    setint(&v, i);
    set_field(L, t, k, &v);
}

static int os_date(lua_State *L) {
    const char *fmt = opt_lstr(L, 1, "%c", NULL);
    time_t t = NARGS >= 2 && ARG(2)->t != T_NIL ? (time_t)check_int(L, 2) : time(NULL);
    struct tm tmr, *tm;
    if (*fmt == '!') {
        tm = gmtime_r(&t, &tmr);
        fmt++;
    } else tm = localtime_r(&t, &tmr);
    if (!tm) lib_error(L, "date result cannot be represented in this installation");
    if (strncmp(fmt, "*t", 2) == 0) {
        Table *r = tab_new(L, 0, 9);
        Value rv;
        settab(&rv, r);
        lua_pushvalue_v(L, &rv);
        set_int_field(L, r, "year", tm->tm_year + 1900);
        set_int_field(L, r, "month", tm->tm_mon + 1);
        set_int_field(L, r, "day", tm->tm_mday);
        set_int_field(L, r, "hour", tm->tm_hour);
        set_int_field(L, r, "min", tm->tm_min);
        set_int_field(L, r, "sec", tm->tm_sec);
        set_int_field(L, r, "yday", tm->tm_yday + 1);
        set_int_field(L, r, "wday", tm->tm_wday + 1);
        Value b;
        setbool(&b, tm->tm_isdst > 0);
        set_field(L, r, "isdst", &b);
        return 1;
    }
    char out[1024];
    size_t n = strftime(out, sizeof out, fmt, tm);
    lua_pushlstr(L, out, n);
    return 1;
}

static int os_getenv(lua_State *L) {
    const char *v = getenv(check_lstr(L, 1, NULL));
    if (v) lua_pushstr(L, v);
    else lua_pushnil(L);
    return 1;
}

static int os_exit(lua_State *L) {
    Value *a = ARG(1);
    int status = EXIT_SUCCESS;
    if (a && a->t == T_BOOL) status = a->u.b ? EXIT_SUCCESS : EXIT_FAILURE;
    else if (a && a->t != T_NIL) status = (int)check_int(L, 1);
    fflush(stdout);
    fflush(stderr);
    exit(status);
}

static int os_remove(lua_State *L) {
    const char *f = check_lstr(L, 1, NULL);
    return file_result(L, remove(f) == 0, f);
}

static int os_rename(lua_State *L) {
    const char *a = check_lstr(L, 1, NULL), *b = check_lstr(L, 2, NULL);
    return file_result(L, rename(a, b) == 0, a);
}

static int os_difftime(lua_State *L) {
    lua_pushnum(L, difftime((time_t)check_int(L, 1), (time_t)opt_int(L, 2, 0)));
    return 1;
}

static int os_tmpname(lua_State *L) {
    static int counter;
    char name[64];
    snprintf(name, sizeof name, "/usr/lua_%d_%d", (int)time(NULL), counter++);
    lua_pushstr(L, name);
    return 1;
}

static int os_execute(lua_State *L) {
    const char *cmd = opt_lstr(L, 1, NULL, NULL);
    if (!cmd) {
        lua_pushbool(L, 1);
        return 1;
    }
    fflush(stdout);
    int st = system(cmd);
    if (st == -1) return file_result(L, 0, NULL);
    int code = (st >> 8) & 0xff;
    if (code == 0) lua_pushbool(L, 1);
    else lua_pushnil(L);
    lua_pushstr(L, "exit");
    lua_pushint(L, code);
    return 3;
}

void open_os(lua_State *L) {
    static const struct LReg funcs[] = {
        {"time", os_time}, {"clock", os_clock}, {"date", os_date}, {"getenv", os_getenv},
        {"exit", os_exit}, {"remove", os_remove}, {"rename", os_rename}, {"difftime", os_difftime},
        {"tmpname", os_tmpname}, {"execute", os_execute}, {NULL, NULL},
    };
    new_lib(L, "os", funcs);
}

// --- utf8 ------------------------------------------------------------------------------------

#define MAXUTF 0x7FFFFFFFu

lua_Integer posrelat_u(lua_Integer pos, size_t len);

static const char *utf8_decode(const char *s, uint32_t *val, int strict) {
    static const uint32_t limits[] = {~(uint32_t)0, 0x80, 0x800, 0x10000u, 0x200000u, 0x4000000u};
    unsigned int c = (unsigned char)s[0];
    uint32_t res = 0;
    if (c < 0x80) res = c;
    else {
        int count = 0;
        for (; c & 0x40; c <<= 1) {
            unsigned int cc = (unsigned char)s[++count];
            if ((cc & 0xC0) != 0x80) return NULL;
            res = (res << 6) | (cc & 0x3F);
        }
        res |= ((uint32_t)(c & 0x7F) << (count * 5));
        if (count > 5 || res > MAXUTF || res < limits[count]) return NULL;
        s += count;
    }
    if (strict) {
        if (res > 0x10FFFFu || (0xD800u <= res && res <= 0xDFFFu)) return NULL;
    }
    if (val) *val = res;
    return s + 1;
}

static int u_len(lua_State *L) {
    size_t len;
    const char *s = check_lstr(L, 1, &len);
    lua_Integer posi = (lua_Integer)posrelat_u(opt_int(L, 2, 1), len);
    lua_Integer posj = (lua_Integer)posrelat_u(opt_int(L, 3, -1), len);
    int lax = NARGS >= 4 && !isfalse(ARG(4));
    if (!(1 <= posi && --posi <= (lua_Integer)len)) arg_error(L, 2, "initial position out of bounds");
    if (!(--posj < (lua_Integer)len)) arg_error(L, 3, "final position out of bounds");
    lua_Integer n = 0;
    while (posi <= posj) {
        const char *s1 = utf8_decode(s + posi, NULL, !lax);
        if (s1 == NULL) {
            lua_pushnil(L);
            lua_pushint(L, posi + 1);
            return 2;
        }
        posi = s1 - s;
        n++;
    }
    lua_pushint(L, n);
    return 1;
}

lua_Integer posrelat_u(lua_Integer pos, size_t len) {
    if (pos >= 0) return pos;
    if (0u - (size_t)pos > len) return 0;
    return (lua_Integer)len + pos + 1;
}

static void utf8_push(Buf *b, uint32_t x) {
    char buf[8];
    int n = 1;
    if (x < 0x80) buf[7] = (char)x;
    else {
        unsigned int mfb = 0x3f;
        do {
            buf[8 - (n++)] = (char)(0x80 | (x & 0x3f));
            x >>= 6;
            mfb >>= 1;
        } while (x > mfb);
        buf[8 - n] = (char)((~mfb << 1) | x);
    }
    buf_add(b, buf + 8 - n, (size_t)n);
}

static int utf8_char_(lua_State *L) {
    int n = NARGS;
    Buf b = {0};
    for (int i = 1; i <= n; i++) {
        lua_Integer c = check_int(L, i);
        if ((lua_Unsigned)c > MAXUTF) {
            buf_free(&b);
            arg_error(L, i, "value out of range");
        }
        utf8_push(&b, (uint32_t)c);
    }
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    return 1;
}

static int u_codepoint(lua_State *L) {
    size_t len;
    const char *s = check_lstr(L, 1, &len);
    lua_Integer posi = posrelat_u(opt_int(L, 2, 1), len);
    lua_Integer pose = posrelat_u(opt_int(L, 3, posi), len);
    int lax = NARGS >= 4 && !isfalse(ARG(4));
    if (posi < 1) arg_error(L, 2, "out of bounds");
    if (pose > (lua_Integer)len) arg_error(L, 3, "out of bounds");
    if (posi > pose) return 0;
    int n = 0;
    const char *se = s + pose;
    for (s += posi - 1; s < se;) {
        uint32_t code;
        s = utf8_decode(s, &code, !lax);
        if (s == NULL) lib_error(L, "invalid UTF-8 code");
        lua_pushint(L, code);
        n++;
    }
    return n;
}

static int u_offset(lua_State *L) {
    size_t len;
    const char *s = check_lstr(L, 1, &len);
    lua_Integer n = check_int(L, 2);
    lua_Integer posi = (n >= 0) ? 1 : (lua_Integer)len + 1;
    posi = posrelat_u(opt_int(L, 3, posi), len);
    if (!(1 <= posi && --posi <= (lua_Integer)len)) arg_error(L, 3, "position out of bounds");
#define iscont(p) ((*(p) & 0xC0) == 0x80)
    if (n == 0) {
        while (posi > 0 && iscont(s + posi)) posi--;
    } else {
        if (iscont(s + posi)) lib_error(L, "initial position is a continuation byte");
        if (n < 0) {
            while (n < 0 && posi > 0) {
                do posi--; while (posi > 0 && iscont(s + posi));
                n++;
            }
        } else {
            n--;
            while (n > 0 && posi < (lua_Integer)len) {
                do posi++; while (iscont(s + posi));
                n--;
            }
        }
    }
    if (n == 0) lua_pushint(L, posi + 1);
    else lua_pushnil(L);
    return 1;
}

static int iter_aux(lua_State *L, int strict) {
    size_t len;
    const char *s = check_lstr(L, 1, &len);
    lua_Unsigned n = (lua_Unsigned)check_int(L, 2);
    if (n < len) {
        while (iscont(s + n)) n++;
    }
    if (n >= len) return 0;
    uint32_t code;
    const char *next = utf8_decode(s + n, &code, strict);
    if (next == NULL || iscont(next)) lib_error(L, "invalid UTF-8 code");
    lua_pushint(L, (lua_Integer)n + 1);
    lua_pushint(L, code);
    return 2;
}

static int iter_auxstrict(lua_State *L) { return iter_aux(L, 1); }
static int iter_auxlax(lua_State *L) { return iter_aux(L, 0); }

static int u_codes(lua_State *L) {
    int lax = NARGS >= 2 && !isfalse(ARG(2));
    const char *s = check_lstr(L, 1, NULL);
    if (iscont(s)) arg_error(L, 1, "invalid UTF-8 code");
    Value str = *ARG(1);
    lua_pushcfn(L, lax ? iter_auxlax : iter_auxstrict, "codes", 0);
    lua_pushvalue_v(L, &str);
    lua_pushint(L, 0);
    return 3;
}

void open_utf8(lua_State *L) {
    static const struct LReg funcs[] = {
        {"char", utf8_char_}, {"len", u_len}, {"codepoint", u_codepoint}, {"offset", u_offset},
        {"codes", u_codes}, {NULL, NULL},
    };
    Table *t = new_lib(L, "utf8", funcs);
    Value v;
    setstr(&v, str_new(L, "[\0-\x7F\xC2-\xFD][\x80-\xBF]*", 14));
    set_field(L, t, "charpattern", &v);
}
