// Strings, regular expression functions, formatting and input/output.
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include "r.h"

static int lgl_arg(Obj *a, int def) { if (!a) return def; int v = as_lgl1(a); return v == NA_LGL ? def : v; }

// the text of each element, as paste and cat see it
static Obj *as_text(Obj *x) {
    if (x->type == T_SYM) return mk_str(x->sym.name);
    if (x->type == T_LANG) { char *d = deparse_str(x); Obj *r = mk_str(d); free(d); return r; }
    if (x->type == T_CLOS || x->type == T_ENV || x->type == T_BUILTIN) rerror(R_Nil, "cannot coerce type '%s' to vector of type 'character'", type_name(x));
    return as_char_vec(x);
}

// --- paste ---
static Obj *paste_impl(Obj *call, int argc, Obj **argv, Obj **names, const char *sep, Obj *collapse) {
    int n = 0;
    Obj *vals[argc ? argc : 1];
    int64_t maxlen = 0;
    for (int i = 0; i < argc; i++) {
        Obj *t = as_text(argv[i]);
        protect(t);
        vals[n++] = t;
        if (LEN(t) > maxlen) maxlen = LEN(t);
    }
    int keep = 0;
    for (int i = 0; i < n; i++) if (LEN(vals[i]) > 0) vals[keep++] = vals[i];
    Obj *r = alloc_vec(T_STR, keep ? maxlen : 0);
    protect(r);
    size_t seplen = strlen(sep);
    Buf b = {0};
    for (int64_t k = 0; k < LEN(r); k++) {
        b.n = 0;
        for (int i = 0; i < keep; i++) {
            if (i) buf_add(&b, sep, seplen);
            Obj *c = OBJS(vals[i])[k % LEN(vals[i])];
            buf_add(&b, CS(c), (size_t)c->c.len);
        }
        OBJS(r)[k] = mk_charn(b.s ? b.s : "", (int64_t)b.n);
    }
    if (collapse && collapse != R_Nil) {
        const char *cs = as_cstr1(collapse);
        size_t cl = strlen(cs);
        b.n = 0;
        buf_add(&b, "", 0);
        for (int64_t k = 0; k < LEN(r); k++) {
            if (k) buf_add(&b, cs, cl);
            buf_add(&b, CS(OBJS(r)[k]), (size_t)OBJS(r)[k]->c.len);
        }
        Obj *one = mk_strobj(mk_charn(b.s, (int64_t)b.n));
        buf_free(&b);
        unprotect(n + 1);
        return one;
    }
    buf_free(&b);
    unprotect(n + 1);
    return r;
}

static Obj *paste_bi(Obj *call, int argc, Obj **argv, Obj **names, const char *defsep) {
    const char *sep = defsep;
    Obj *collapse = NULL;
    Obj *av[argc ? argc : 1];
    int k = 0;
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "sep") && defsep[0]) { sep = as_cstr1(argv[i]); continue; }
        if (nm && !strcmp(nm, "collapse")) { collapse = argv[i]; continue; }
        if (nm && !strcmp(nm, "recycle0")) continue;
        av[k++] = argv[i];
    }
    return paste_impl(call, k, av, NULL, sep, collapse);
}
BI(bi_paste) { return paste_bi(call, argc, argv, names, " "); }
BI(bi_paste0) { return paste_bi(call, argc, argv, names, ""); }

// --- cat ---
typedef struct Conn {
    int fd;
    char *path;
    int is_open;
    char *rbuf;
    size_t rn, rpos;
    int eof;
    int writing;
} Conn;
static Conn conns[64];
static int nconns = 3;

static int conn_id(Obj *x) {
    if (x->type == T_INT && inherits(x, "connection")) return INTS(x)[0];
    return -1;
}

static Obj *mk_conn(int id, const char *cls) {
    Obj *r = mk_int(id);
    protect(r);
    Obj *c = alloc_vec(T_STR, 2);
    OBJS(c)[0] = mk_char(cls);
    OBJS(c)[1] = mk_char("connection");
    setattr(r, S_class, c);
    unprotect(1);
    return r;
}

static void conn_write(int id, const char *s, size_t n) {
    if (id == 1) { char *t = xmalloc(n + 1); memcpy(t, s, n); t[n] = 0; out_str(t); free(t); return; }
    if (id == 2) { out_flush(); char *t = xmalloc(n + 1); memcpy(t, s, n); t[n] = 0; out_err(t); free(t); return; }
    if (id <= 0 || id >= nconns || conns[id].fd < 0) rerror(R_Nil, "invalid connection");
    size_t off = 0;
    while (off < n) { ssize_t w = write(conns[id].fd, s + off, n - off); if (w <= 0) break; off += (size_t)w; }
}

static int open_for_write(const char *path, int append) {
    int fd = open(path, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0644);
    if (fd < 0) rerror(R_Nil, "cannot open file '%s': No such file or directory", path);
    return fd;
}

static void cat_item(Buf *b, Obj *x, int64_t i) {
    switch (x->type) {
    case T_LGL: buf_puts(b, LGLS(x)[i] == NA_LGL ? "NA" : LGLS(x)[i] ? "TRUE" : "FALSE"); break;
    case T_INT: if (INTS(x)[i] == NA_INT) buf_puts(b, "NA"); else buf_printf(b, "%d", INTS(x)[i]); break;
    case T_DBL: { char t[64]; fmt_dbl(t, DBLS(x)[i], opt_digits); buf_puts(b, t); break; }
    case T_STR: buf_add(b, CS(OBJS(x)[i]), (size_t)OBJS(x)[i]->c.len); break;
    default: break;
    }
}

BI(bi_cat) {
    const char *sep = " ";
    int fill = 0, append = 0, fill_width = 0;
    Obj *file = NULL;
    Obj *av[argc ? argc : 1];
    int k = 0;
    for (int i = 0; i < argc; i++) {
        const char *nm = names && names[i] ? names[i]->sym.name : NULL;
        if (nm && !strcmp(nm, "sep")) { sep = as_cstr1(argv[i]); continue; }
        if (nm && !strcmp(nm, "fill")) {
            if (argv[i]->type == T_LGL) fill = lgl_arg(argv[i], 0);
            else { fill_width = as_int1(argv[i]); fill = fill_width > 0; }
            continue;
        }
        if (nm && !strcmp(nm, "file")) { file = argv[i]; continue; }
        if (nm && !strcmp(nm, "append")) { append = lgl_arg(argv[i], 0); continue; }
        if (nm && !strcmp(nm, "labels")) continue;
        av[k++] = argv[i];
    }
    Buf b = {0};
    buf_puts(&b, "");
    int first = 1;
    int fillw = fill ? (fill_width > 0 ? fill_width : opt_width) : 0;
    size_t linestart = 0;
#define CAT_SEP() do { if (!first) { buf_puts(&b, sep); } } while (0)
#define CAT_ITEM(stmt) do { \
        CAT_SEP(); \
        size_t before = b.n; \
        stmt; \
        if (fillw && !first && (int)(b.n - linestart) + (int)strlen(sep) > fillw) { \
            char *tmp = xmalloc(b.n - before + 1); memcpy(tmp, b.s + before, b.n - before); tmp[b.n - before] = 0; \
            b.n = before; buf_puts(&b, "\n"); linestart = b.n; buf_puts(&b, tmp); free(tmp); \
        } \
        first = 0; \
    } while (0)
    for (int i = 0; i < k; i++) {
        Obj *x = av[i];
        if (x == R_Nil) continue;
        if (x->type == T_LIST) {
            for (int64_t j = 0; j < LEN(x); j++) {
                Obj *e = OBJS(x)[j];
                if (!is_atomic(e) || LEN(e) != 1) rerror(call, "argument %d (type 'list') cannot be handled by 'cat'", i + 1);
                CAT_ITEM(cat_item(&b, e, 0));
            }
            continue;
        }
        if (inherits(x, "factor")) { x = coerce_vec(x, T_INT); }
        if (x->type == T_SYM) { CAT_ITEM(buf_puts(&b, x->sym.name)); continue; }
        if (x->type == T_LANG) { char *d = deparse_str(x); CAT_ITEM(buf_puts(&b, d)); free(d); continue; }
        if (!is_atomic(x)) rerror(call, "argument %d (type '%s') cannot be handled by 'cat'", i + 1, type_name(x));
        for (int64_t j = 0; j < LEN(x); j++) CAT_ITEM(cat_item(&b, x, j));
    }
    if (fill && (b.n == 0 || b.s[b.n - 1] != '\n')) buf_puts(&b, "\n");
    if (file && file->type == T_STR && CS(OBJS(file)[0])[0]) {
        int fd = open_for_write(CS(OBJS(file)[0]), append);
        size_t off = 0;
        while (off < b.n) { ssize_t w = write(fd, b.s + off, b.n - off); if (w <= 0) break; off += (size_t)w; }
        close(fd);
    } else if (file && conn_id(file) >= 0) conn_write(conn_id(file), b.s, b.n);
    else out_str(b.s);
    buf_free(&b);
    R_Visible = 0;
    return R_Nil;
}

// --- sprintf ---
BI(bi_sprintf) {
    if (argc < 1) rerror(call, "'fmt' argument missing");
    Obj *fmtv = as_char_vec(argv[0]);
    protect(fmtv);
    int nargs = argc - 1;
    Obj **args = argv + 1;
    int64_t n = LEN(fmtv);
    for (int i = 0; i < nargs; i++) {
        if (LEN(args[i]) == 0) { unprotect(1); return alloc_vec(T_STR, 0); }
        if (LEN(args[i]) > n) n = LEN(args[i]);
    }
    if (LEN(fmtv) == 0) { unprotect(1); return alloc_vec(T_STR, 0); }
    Obj *r = alloc_vec(T_STR, n);
    protect(r);
    Buf b = {0};
    for (int64_t k = 0; k < n; k++) {
        const char *f = CS(OBJS(fmtv)[k % LEN(fmtv)]);
        b.n = 0;
        buf_add(&b, "", 0);
        int argi = 0;
        for (const char *p = f; *p;) {
            if (*p != '%') { buf_add(&b, p, 1); p++; continue; }
            if (p[1] == '%') { buf_add(&b, "%", 1); p += 2; continue; }
            // parse the spec
            const char *s = p + 1;
            char spec[64];
            int sl = 0;
            spec[sl++] = '%';
            // n$ positional
            int pos = -1;
            const char *q = s;
            while (isdigit((unsigned char)*q)) q++;
            if (*q == '$') { pos = atoi(s) - 1; s = q + 1; }
            while (*s && strchr("-+ #0", *s) && sl < 60) spec[sl++] = *s++;
            if (*s == '*') {
                int w = as_int1(args[argi++ % (nargs ? nargs : 1)]);
                sl += snprintf(spec + sl, sizeof spec - (size_t)sl, "%d", w);
                s++;
            } else while (isdigit((unsigned char)*s) && sl < 60) spec[sl++] = *s++;
            if (*s == '.') {
                spec[sl++] = *s++;
                if (*s == '*') { int pr = as_int1(args[argi++ % (nargs ? nargs : 1)]); sl += snprintf(spec + sl, sizeof spec - (size_t)sl, "%d", pr); s++; }
                else while (isdigit((unsigned char)*s) && sl < 60) spec[sl++] = *s++;
            }
            char conv = *s;
            if (!conv || !strchr("dioxXfeEgGsaA", conv)) rerror(call, "unrecognised format specification '%s'", p);
            s++;
            int ai = pos >= 0 ? pos : argi++;
            if (ai >= nargs) rerror(call, "too few arguments");
            Obj *a = args[ai];
            int64_t j = k % LEN(a);
            char out[512];
            spec[sl] = 0;
            if (conv == 's') {
                Obj *t = a->type == T_STR ? a : NULL;
                const char *str;
                char tmp[64];
                if (t) str = CS(OBJS(t)[j]);
                else if (a->type == T_DBL) { fmt_dbl(tmp, DBLS(a)[j], 15); str = tmp; }
                else { Obj *c = elt_as_char(inherits(a, "factor") ? coerce_vec(a, T_STR) : a, j); str = CS(c); }
                spec[sl++] = 's';
                spec[sl] = 0;
                int need = snprintf(NULL, 0, spec, str);
                char *o = xmalloc((size_t)need + 1);
                snprintf(o, (size_t)need + 1, spec, str);
                buf_puts(&b, o);
                free(o);
            } else if (conv == 'd' || conv == 'i' || conv == 'o' || conv == 'x' || conv == 'X') {
                if (a->type == T_DBL) {
                    double d = DBLS(a)[j];
                    if (!isnan(d) && d != floor(d)) rerror(call, "invalid format '%s'; use format %%f, %%e, %%g or %%a for numeric objects", spec[0] ? (spec[sl] = conv, spec[sl + 1] = 0, spec) : "");
                }
                if (a->type == T_STR) rerror(call, "invalid format '%s%c'; use format %%s for character objects", spec, conv);
                double d = as_dbl1(vec_elt(a, j));
                if (isnan(d)) {
                    // NA keeps the width
                    char ws[64];
                    int w = 0;
                    for (int i = 1; i < sl; i++) if (isdigit((unsigned char)spec[i])) { w = atoi(spec + i); break; }
                    snprintf(ws, sizeof ws, "%*s", w, "NA");
                    buf_puts(&b, ws);
                } else {
                    spec[sl++] = 'l';
                    spec[sl++] = 'l';
                    spec[sl++] = conv;
                    spec[sl] = 0;
                    snprintf(out, sizeof out, spec, (long long)d);
                    buf_puts(&b, out);
                }
            } else {
                if (a->type == T_STR) rerror(call, "invalid format '%s%c'; use format %%s for character objects", spec, conv);
                double d = as_dbl1(vec_elt(a, j));
                if (isnan(d) || isinf(d)) {
                    const char *t = r_isna(d) ? "NA" : isnan(d) ? "NaN" : d > 0 ? "Inf" : "-Inf";
                    int w = 0, left = 0, plus = 0;
                    for (int i = 1; i < sl; i++) {
                        if (spec[i] == '-') left = 1;
                        else if (spec[i] == '+') plus = 1;
                        else if (isdigit((unsigned char)spec[i]) && spec[i] != '0') { w = atoi(spec + i); break; }
                        else if (spec[i] == '.') break;
                    }
                    char tt[16];
                    snprintf(tt, sizeof tt, "%s%s", plus && d > 0 && !isnan(d) ? "+" : "", t);
                    snprintf(out, sizeof out, left ? "%-*s" : "%*s", w, tt);
                } else {
                    spec[sl++] = conv;
                    spec[sl] = 0;
                    snprintf(out, sizeof out, spec, d);
                }
                buf_puts(&b, out);
            }
            p = s;
        }
        OBJS(r)[k] = mk_charn(b.s, (int64_t)b.n);
    }
    buf_free(&b);
    unprotect(2);
    return r;
}

// --- character functions ---
BI(bi_nchar) {
    const char *f[] = {"x", "type", "allowNA", "keepNA"};
    Obj *a[4];
    MATCH(f, a);
    Obj *x = a[0];
    const char *type = a[1] ? as_cstr1(a[1]) : "chars";
    int isna_x = x->type == T_LGL;
    Obj *s = as_char_vec(inherits(x, "factor") ? coerce_vec(x, T_STR) : x);
    protect(s);
    Obj *r = alloc_vec(T_INT, LEN(s));
    for (int64_t i = 0; i < LEN(s); i++) {
        Obj *c = OBJS(s)[i];
        if (c == R_NaString) { INTS(r)[i] = isna_x || type[0] == 'b' ? 2 : NA_INT; continue; }
        if (type[0] == 'b') INTS(r)[i] = (int)c->c.len;
        else if (type[0] == 'w') INTS(r)[i] = display_width(CS(c));
        else INTS(r)[i] = utf8_len(CS(c), c->c.len);
    }
    protect(r);
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil) setattr(r, S_dim, dim);
    unprotect(2);
    return r;
}

// byte offset of the k-th (0-based) character
static size_t char_off(const char *s, size_t len, int64_t k) {
    size_t i = 0;
    while (k > 0 && i < len) {
        int cp;
        i += (size_t)utf8_decode(s + i, &cp);
        k--;
    }
    return i;
}

static Obj *substr_one(Obj *c, int64_t start, int64_t stop) {
    if (c == R_NaString) return R_NaString;
    if (start < 1) start = 1;
    int64_t nch = utf8_len(CS(c), c->c.len);
    if (stop > nch) stop = nch;
    if (start > stop) return R_BlankString;
    size_t a = char_off(CS(c), (size_t)c->c.len, start - 1);
    size_t b = char_off(CS(c), (size_t)c->c.len, stop);
    return mk_charn(CS(c) + a, (int64_t)(b - a));
}

BI(bi_substr) {
    const char *f[] = {"x", "start", "stop"};
    Obj *a[3];
    MATCH(f, a);
    Obj *x = as_char_vec(a[0]);
    protect(x);
    Obj *st = coerce_vec(a[1], T_INT);
    protect(st);
    Obj *sp = coerce_vec(a[2], T_INT);
    protect(sp);
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        int s1 = INTS(st)[i % LEN(st)], s2 = INTS(sp)[i % LEN(sp)];
        OBJS(r)[i] = s1 == NA_INT || s2 == NA_INT ? R_NaString : substr_one(OBJS(x)[i], s1, s2);
    }
    copy_attrs(r, a[0]->type == T_STR ? a[0] : x);
    unprotect(4);
    return r;
}

BI(bi_substring) {
    const char *f[] = {"text", "first", "last"};
    Obj *a[3];
    MATCH(f, a);
    Obj *x = as_char_vec(a[0]);
    protect(x);
    Obj *st = coerce_vec(a[1], T_INT);
    protect(st);
    Obj *sp = a[2] ? coerce_vec(a[2], T_INT) : mk_int(1000000);
    protect(sp);
    int64_t n = LEN(x);
    if (LEN(st) > n) n = LEN(st);
    if (LEN(sp) > n) n = LEN(sp);
    if (LEN(x) == 0) n = 0;
    Obj *r = alloc_vec(T_STR, n);
    protect(r);
    for (int64_t i = 0; i < n; i++)
        OBJS(r)[i] = substr_one(OBJS(x)[i % LEN(x)], INTS(st)[i % LEN(st)], INTS(sp)[i % LEN(sp)]);
    unprotect(4);
    return r;
}

BI(bi_set_substr) {
    // substr(x, start, stop) <- value
    Obj *x = as_char_vec(argv[0]);
    protect(x);
    int s1 = as_int1(argv[1]), s2 = as_int1(argv[2]);
    Obj *v = as_char_vec(argv[argc - 1]);
    protect(v);
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        Obj *c = OBJS(x)[i];
        Obj *val = OBJS(v)[i % LEN(v)];
        int64_t nch = utf8_len(CS(c), c->c.len);
        int64_t e = s2 < nch ? s2 : nch;
        int64_t vl = utf8_len(CS(val), val->c.len);
        if (e - s1 + 1 > vl) e = s1 + vl - 1;
        if (s1 > e) { OBJS(r)[i] = c; continue; }
        size_t a = char_off(CS(c), (size_t)c->c.len, s1 - 1), b = char_off(CS(c), (size_t)c->c.len, e);
        size_t vb = char_off(CS(val), (size_t)val->c.len, e - s1 + 1);
        Buf bb = {0};
        buf_add(&bb, CS(c), a);
        buf_add(&bb, CS(val), vb);
        buf_add(&bb, CS(c) + b, (size_t)c->c.len - b);
        OBJS(r)[i] = mk_charn(bb.s, (int64_t)bb.n);
        buf_free(&bb);
    }
    copy_attrs(r, argv[0]);
    unprotect(3);
    return r;
}

static Obj *map_chars(Obj *x0, int (*f)(int)) {
    Obj *x = as_char_vec(x0);
    protect(x);
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        Obj *c = OBJS(x)[i];
        if (c == R_NaString) { OBJS(r)[i] = R_NaString; continue; }
        Obj *d = mk_charn(CS(c), c->c.len);
        for (int64_t k = 0; k < d->c.len; k++) d->c.s[k] = (char)f((unsigned char)d->c.s[k]);
        OBJS(r)[i] = d;
    }
    if (x0->type == T_STR) copy_attrs(r, x0);
    unprotect(2);
    return r;
}
BI(bi_toupper) { return map_chars(argv[0], toupper); }
BI(bi_tolower) { return map_chars(argv[0], tolower); }
BI(bi_casefold) {
    int upper = 0;
    for (int i = 1; i < argc; i++) upper = lgl_arg(argv[i], 0);
    return map_chars(argv[0], upper ? toupper : tolower);
}

BI(bi_chartr) {
    const char *old = as_cstr1(argv[0]), *new = as_cstr1(argv[1]);
    Obj *x = as_char_vec(argv[2]);
    protect(x);
    size_t n = strlen(old);
    if (strlen(new) < n) rerror(call, "'old' is longer than 'new'");
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        Obj *c = OBJS(x)[i];
        if (c == R_NaString) { OBJS(r)[i] = c; continue; }
        Obj *d = mk_charn(CS(c), c->c.len);
        for (int64_t k = 0; k < d->c.len; k++) {
            const char *p = memchr(old, d->c.s[k], n);
            if (p) d->c.s[k] = new[p - old];
        }
        OBJS(r)[i] = d;
    }
    unprotect(2);
    return r;
}

static int is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
BI(bi_trimws) {
    const char *f[] = {"x", "which", "whitespace"};
    Obj *a[3];
    MATCH(f, a);
    const char *which = a[1] ? as_cstr1(a[1]) : "both";
    Obj *x = as_char_vec(a[0]);
    protect(x);
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        Obj *c = OBJS(x)[i];
        if (c == R_NaString) { OBJS(r)[i] = c; continue; }
        const char *s = CS(c);
        int64_t b = 0, e = c->c.len;
        if (strcmp(which, "right")) while (b < e && is_ws((unsigned char)s[b])) b++;
        if (strcmp(which, "left")) while (e > b && is_ws((unsigned char)s[e - 1])) e--;
        OBJS(r)[i] = mk_charn(s + b, e - b);
    }
    copy_attrs(r, a[0]);
    unprotect(2);
    return r;
}

static Obj *starts_ends(Obj *x0, Obj *p0, int ends) {
    Obj *x = as_char_vec(x0);
    protect(x);
    Obj *p = as_char_vec(p0);
    protect(p);
    int64_t n = LEN(x) > LEN(p) ? LEN(x) : LEN(p);
    if (!LEN(x) || !LEN(p)) n = 0;
    Obj *r = alloc_vec(T_LGL, n);
    for (int64_t i = 0; i < n; i++) {
        Obj *s = OBJS(x)[i % LEN(x)], *q = OBJS(p)[i % LEN(p)];
        if (s == R_NaString || q == R_NaString) { LGLS(r)[i] = NA_LGL; continue; }
        if (q->c.len > s->c.len) { LGLS(r)[i] = 0; continue; }
        LGLS(r)[i] = !memcmp(CS(s) + (ends ? s->c.len - q->c.len : 0), CS(q), (size_t)q->c.len);
    }
    unprotect(2);
    return r;
}
BI(bi_startsWith) { return starts_ends(argv[0], argv[1], 0); }
BI(bi_endsWith) { return starts_ends(argv[0], argv[1], 1); }

BI(bi_strrep) {
    Obj *x = as_char_vec(argv[0]);
    protect(x);
    Obj *t = coerce_vec(argv[1], T_INT);
    protect(t);
    int64_t n = LEN(x) > LEN(t) ? LEN(x) : LEN(t);
    Obj *r = alloc_vec(T_STR, n);
    protect(r);
    for (int64_t i = 0; i < n; i++) {
        Obj *c = OBJS(x)[i % LEN(x)];
        int k = INTS(t)[i % LEN(t)];
        if (c == R_NaString || k == NA_INT) { OBJS(r)[i] = R_NaString; continue; }
        if (k < 0) rerror(call, "invalid 'times' value");
        Buf b = {0};
        buf_add(&b, "", 0);
        for (int j = 0; j < k; j++) buf_add(&b, CS(c), (size_t)c->c.len);
        OBJS(r)[i] = mk_charn(b.s, (int64_t)b.n);
        buf_free(&b);
    }
    if (LEN(x) == n) { Obj *nm = getattr(argv[0], S_names); if (nm != R_Nil) setattr(r, S_names, nm); }
    unprotect(3);
    return r;
}

BI(bi_strtoi) {
    Obj *x = as_char_vec(argv[0]);
    protect(x);
    int base = argc > 1 ? as_int1(argv[1]) : 10;
    Obj *r = alloc_vec(T_INT, LEN(x));
    for (int64_t i = 0; i < LEN(x); i++) {
        Obj *c = OBJS(x)[i];
        if (c == R_NaString) { INTS(r)[i] = NA_INT; continue; }
        char *end;
        long v = strtol(CS(c), &end, base);
        INTS(r)[i] = *end || end == CS(c) || v > INT32_MAX || v < -INT32_MAX ? NA_INT : (int)v;
    }
    unprotect(1);
    return r;
}

BI(bi_utf8ToInt) {
    const char *s = as_cstr1(argv[0]);
    Obj *r = alloc_vec(T_INT, 0);
    protect(r);
    while (*s) {
        int cp;
        s += utf8_decode(s, &cp);
        int64_t n = LEN(r);
        vec_setlen(r, n + 1);
        INTS(r)[n] = cp;
    }
    unprotect(1);
    return r;
}
BI(bi_intToUtf8) {
    Obj *x = coerce_vec(argv[0], T_INT);
    protect(x);
    int multiple = argc > 1 && lgl_arg(argv[1], 0);
    Obj *r;
    if (multiple) {
        r = alloc_vec(T_STR, LEN(x));
        for (int64_t i = 0; i < LEN(x); i++) {
            char b[8];
            int n = utf8_encode(INTS(x)[i], b);
            OBJS(r)[i] = INTS(x)[i] == NA_INT ? R_NaString : mk_charn(b, n);
        }
    } else {
        Buf b = {0};
        buf_add(&b, "", 0);
        for (int64_t i = 0; i < LEN(x); i++) {
            char t[8];
            int n = utf8_encode(INTS(x)[i], t);
            buf_add(&b, t, (size_t)n);
        }
        r = mk_strobj(mk_charn(b.s, (int64_t)b.n));
        buf_free(&b);
    }
    unprotect(1);
    return r;
}

static Obj *quote_with(Obj *x0, const char *l, const char *r) {
    Obj *x = as_char_vec(x0);
    protect(x);
    Obj *res = alloc_vec(T_STR, LEN(x));
    protect(res);
    for (int64_t i = 0; i < LEN(x); i++) {
        Buf b = {0};
        buf_puts(&b, l);
        buf_puts(&b, CS(OBJS(x)[i]));
        buf_puts(&b, r);
        OBJS(res)[i] = mk_char(b.s);
        buf_free(&b);
    }
    unprotect(2);
    return res;
}
BI(bi_dQuote) { int fancy = argc < 2 || lgl_arg(argv[1], 1); return quote_with(argv[0], fancy ? "\u201c" : "\"", fancy ? "\u201d" : "\""); }
BI(bi_sQuote) { int fancy = argc < 2 || lgl_arg(argv[1], 1); return quote_with(argv[0], fancy ? "\u2018" : "'", fancy ? "\u2019" : "'"); }
BI(bi_shQuote) { return quote_with(argv[0], "'", "'"); }

// --- regular expressions ---
typedef struct { int icase, fixed, perl; } ReOpts;

static void re_opts(int argc, Obj **argv, Obj **names, ReOpts *o) {
    o->icase = o->fixed = o->perl = 0;
    for (int i = 0; i < argc; i++) {
        if (!names || !names[i]) continue;
        const char *n = names[i]->sym.name;
        if (!strcmp(n, "ignore.case")) o->icase = lgl_arg(argv[i], 0);
        else if (!strcmp(n, "fixed")) o->fixed = lgl_arg(argv[i], 0);
        else if (!strcmp(n, "perl")) o->perl = lgl_arg(argv[i], 0);
    }
}

static Regex *compile_or_die(Obj *call, const char *pat, ReOpts *o) {
    char err[256];
    Regex *re = regex_compile(pat, o->icase, o->fixed, o->perl, err, sizeof err);
    if (!re) rerror(call, "invalid regular expression '%s', reason '%s'", pat, err);
    return re;
}

static Obj *positional(int argc, Obj **argv, Obj **names, int k) {
    // the k-th argument not named ignore.case/fixed/perl/useBytes/value
    int j = 0;
    for (int i = 0; i < argc; i++) {
        if (names && names[i]) {
            const char *n = names[i]->sym.name;
            if (!strcmp(n, "ignore.case") || !strcmp(n, "fixed") || !strcmp(n, "perl") || !strcmp(n, "useBytes") ||
                !strcmp(n, "value") || !strcmp(n, "invert")) continue;
        }
        if (j++ == k) return argv[i];
    }
    return NULL;
}

static Obj *named_arg(int argc, Obj **argv, Obj **names, const char *name) {
    for (int i = 0; i < argc; i++) if (names && names[i] && !strcmp(names[i]->sym.name, name)) return argv[i];
    return NULL;
}

static Obj *pattern_and_x(Obj *call, int argc, Obj **argv, Obj **names, Obj **x) {
    Obj *pat = named_arg(argc, argv, names, "pattern");
    *x = named_arg(argc, argv, names, "x");
    Obj *text = named_arg(argc, argv, names, "text");
    if (text) *x = text;
    int k = 0;
    if (!pat) pat = positional(argc, argv, names, k++);
    if (!*x) {
        int j = 0;
        for (int i = 0; i < argc; i++) {
            if (names && names[i]) continue;
            if (argv[i] == pat) { j++; continue; }
            if (j >= 1) { *x = argv[i]; break; }
            j++;
        }
    }
    if (!pat || !*x) rerror(call, "argument \"x\" is missing, with no default");
    return pat;
}

BI(bi_grepl) {
    ReOpts o;
    re_opts(argc, argv, names, &o);
    Obj *x;
    Obj *pat = pattern_and_x(call, argc, argv, names, &x);
    Regex *re = compile_or_die(call, as_cstr1(pat), &o);
    Obj *s = as_char_vec(inherits(x, "factor") ? coerce_vec(x, T_STR) : x);
    protect(s);
    Obj *r = alloc_vec(T_LGL, LEN(s));
    for (int64_t i = 0; i < LEN(s); i++) {
        Obj *c = OBJS(s)[i];
        size_t ms, me;
        LGLS(r)[i] = c == R_NaString ? 0 : regex_exec(re, CS(c), (size_t)c->c.len, 0, &ms, &me, NULL, NULL, 0);
    }
    regex_free(re);
    unprotect(1);
    return r;
}

BI(bi_grep) {
    ReOpts o;
    re_opts(argc, argv, names, &o);
    Obj *x;
    Obj *pat = pattern_and_x(call, argc, argv, names, &x);
    Obj *vv = named_arg(argc, argv, names, "value");
    Obj *inv = named_arg(argc, argv, names, "invert");
    int value = vv && lgl_arg(vv, 0), invert = inv && lgl_arg(inv, 0);
    Regex *re = compile_or_die(call, as_cstr1(pat), &o);
    Obj *s = as_char_vec(inherits(x, "factor") ? coerce_vec(x, T_STR) : x);
    protect(s);
    Obj *sel = alloc_vec(T_LGL, LEN(s));
    protect(sel);
    for (int64_t i = 0; i < LEN(s); i++) {
        Obj *c = OBJS(s)[i];
        size_t ms, me;
        int m = c != R_NaString && regex_exec(re, CS(c), (size_t)c->c.len, 0, &ms, &me, NULL, NULL, 0);
        LGLS(sel)[i] = m != invert;
    }
    regex_free(re);
    Obj *r;
    if (value) r = subset(s, 1, &sel, 1, call);
    else {
        int64_t cnt = 0;
        for (int64_t i = 0; i < LEN(sel); i++) cnt += LGLS(sel)[i];
        r = alloc_vec(T_INT, cnt);
        int64_t k = 0;
        for (int64_t i = 0; i < LEN(sel); i++) if (LGLS(sel)[i]) INTS(r)[k++] = (int)i + 1;
        Obj *nm = getattr(s, S_names);
        if (nm != R_Nil) {
            protect(r);
            Obj *rn = alloc_vec(T_STR, cnt);
            k = 0;
            for (int64_t i = 0; i < LEN(sel); i++) if (LGLS(sel)[i]) OBJS(rn)[k++] = OBJS(nm)[i];
            setattr(r, S_names, rn);
            unprotect(1);
        }
    }
    unprotect(2);
    return r;
}

// replacement text with \1..\9, \0 and (perl) \U \L \E
static void add_replacement(Buf *b, const char *rep, const char *s, size_t ms, size_t me, size_t *gs, size_t *ge, int ng, int fixed, int perl) {
    int mode = 0; // 1 upper, 2 lower
    for (const char *p = rep; *p; p++) {
        if (*p == '\\' && p[1] && !fixed) {
            p++;
            if (*p >= '0' && *p <= '9') {
                int g = *p - '0';
                size_t a, e;
                if (g == 0) { a = ms; e = me; }
                else if (g <= ng && gs[g - 1] != (size_t)-1) { a = gs[g - 1]; e = ge[g - 1]; }
                else continue;
                for (size_t k = a; k < e; k++) {
                    char ch = s[k];
                    if (mode == 1) ch = (char)toupper((unsigned char)ch);
                    else if (mode == 2) ch = (char)tolower((unsigned char)ch);
                    buf_add(b, &ch, 1);
                }
                continue;
            }
            if (perl && *p == 'U') { mode = 1; continue; }
            if (perl && *p == 'L') { mode = 2; continue; }
            if (perl && *p == 'E') { mode = 0; continue; }
            buf_add(b, p, 1);
            continue;
        }
        char ch = *p;
        if (mode == 1) ch = (char)toupper((unsigned char)ch);
        else if (mode == 2) ch = (char)tolower((unsigned char)ch);
        buf_add(b, &ch, 1);
    }
}

static Obj *sub_impl(Obj *call, int argc, Obj **argv, Obj **names, int global) {
    ReOpts o;
    re_opts(argc, argv, names, &o);
    Obj *pat = named_arg(argc, argv, names, "pattern");
    Obj *rep = named_arg(argc, argv, names, "replacement");
    Obj *x = named_arg(argc, argv, names, "x");
    Obj *pos[3];
    int np = 0;
    for (int i = 0; i < argc && np < 3; i++) if (!names || !names[i]) pos[np++] = argv[i];
    int k = 0;
    if (!pat) pat = k < np ? pos[k++] : NULL;
    if (!rep) rep = k < np ? pos[k++] : NULL;
    if (!x) x = k < np ? pos[k++] : NULL;
    if (!pat || !rep || !x) rerror(call, "argument is missing, with no default");
    Regex *re = compile_or_die(call, as_cstr1(pat), &o);
    int ng = regex_ngroups(re);
    const char *r = CS(OBJS(as_char_vec(rep))[0]);
    Obj *s = as_char_vec(inherits(x, "factor") ? coerce_vec(x, T_STR) : x);
    protect(s);
    Obj *res = alloc_vec(T_STR, LEN(s));
    protect(res);
    size_t gs[10], ge[10];
    for (int64_t i = 0; i < LEN(s); i++) {
        Obj *c = OBJS(s)[i];
        if (c == R_NaString) { OBJS(res)[i] = R_NaString; continue; }
        const char *str = CS(c);
        size_t len = (size_t)c->c.len, at = 0, ms, me;
        Buf b = {0};
        buf_add(&b, "", 0);
        int any = 0;
        while (at <= len && regex_exec(re, str, len, at, &ms, &me, gs, ge, ng < 10 ? ng : 9)) {
            any = 1;
            buf_add(&b, str + at, ms - at);
            add_replacement(&b, r, str, ms, me, gs, ge, ng < 10 ? ng : 9, o.fixed, o.perl);
            if (me == ms) {
                // an empty match: copy one character and go on
                if (ms < len) {
                    int cp;
                    int n = utf8_decode(str + ms, &cp);
                    buf_add(&b, str + ms, (size_t)n);
                    at = ms + (size_t)n;
                } else { at = len + 1; break; }
            } else at = me;
            if (!global) break;
        }
        if (at <= len) buf_add(&b, str + at, len - at);
        OBJS(res)[i] = any ? mk_charn(b.s, (int64_t)b.n) : c;
        buf_free(&b);
    }
    regex_free(re);
    if (x->type == T_STR) { Obj *nm = getattr(x, S_names); if (nm != R_Nil) setattr(res, S_names, nm); }
    unprotect(2);
    return res;
}
BI(bi_sub) { return sub_impl(call, argc, argv, names, 0); }
BI(bi_gsub) { return sub_impl(call, argc, argv, names, 1); }

static int all_ascii(const char *s) {
    for (; *s; s++) if ((unsigned char)*s >= 0x80) return 0;
    return 1;
}
static void add_match_attrs(Obj *r, Obj *s, Obj *pat) {
    int ascii = all_ascii(as_cstr1(pat));
    for (int64_t i = 0; i < LEN(s) && ascii; i++) if (OBJS(s)[i] != R_NaString) ascii = all_ascii(CS(OBJS(s)[i]));
    setattr(r, mk_sym("index.type"), mk_str("chars"));
    setattr(r, mk_sym("useBytes"), mk_lgl(ascii));
}

static int char_index(const char *s, size_t byte) { return utf8_len(s, (int64_t)byte); }

BI(bi_regexpr) {
    ReOpts o;
    re_opts(argc, argv, names, &o);
    Obj *x;
    Obj *pat = pattern_and_x(call, argc, argv, names, &x);
    Regex *re = compile_or_die(call, as_cstr1(pat), &o);
    Obj *s = as_char_vec(x);
    protect(s);
    Obj *r = alloc_vec(T_INT, LEN(s));
    protect(r);
    Obj *ml = alloc_vec(T_INT, LEN(s));
    protect(ml);
    for (int64_t i = 0; i < LEN(s); i++) {
        Obj *c = OBJS(s)[i];
        size_t ms, me;
        if (c == R_NaString) { INTS(r)[i] = NA_INT; INTS(ml)[i] = NA_INT; continue; }
        if (regex_exec(re, CS(c), (size_t)c->c.len, 0, &ms, &me, NULL, NULL, 0)) {
            INTS(r)[i] = char_index(CS(c), ms) + 1;
            INTS(ml)[i] = utf8_len(CS(c) + ms, (int64_t)(me - ms));
        } else { INTS(r)[i] = -1; INTS(ml)[i] = -1; }
    }
    regex_free(re);
    setattr(r, mk_sym("match.length"), ml);
    add_match_attrs(r, s, pat);
    unprotect(3);
    return r;
}

BI(bi_gregexpr) {
    ReOpts o;
    re_opts(argc, argv, names, &o);
    Obj *x;
    Obj *pat = pattern_and_x(call, argc, argv, names, &x);
    Regex *re = compile_or_die(call, as_cstr1(pat), &o);
    Obj *s = as_char_vec(x);
    protect(s);
    Obj *res = mk_list(LEN(s));
    protect(res);
    for (int64_t i = 0; i < LEN(s); i++) {
        Obj *c = OBJS(s)[i];
        Obj *r = alloc_vec(T_INT, 0);
        protect(r);
        Obj *ml = alloc_vec(T_INT, 0);
        protect(ml);
        if (c == R_NaString) { vec_setlen(r, 1); vec_setlen(ml, 1); }
        else {
            const char *str = CS(c);
            size_t len = (size_t)c->c.len, at = 0, ms, me;
            while (at <= len && regex_exec(re, str, len, at, &ms, &me, NULL, NULL, 0)) {
                int64_t n = LEN(r);
                vec_setlen(r, n + 1);
                vec_setlen(ml, n + 1);
                INTS(r)[n] = char_index(str, ms) + 1;
                INTS(ml)[n] = utf8_len(str + ms, (int64_t)(me - ms));
                if (me == ms) { if (ms >= len) break; int cp; at = ms + (size_t)utf8_decode(str + ms, &cp); }
                else at = me;
            }
            if (LEN(r) == 0) { vec_setlen(r, 1); vec_setlen(ml, 1); INTS(r)[0] = -1; INTS(ml)[0] = -1; }
        }
        setattr(r, mk_sym("match.length"), ml);
        add_match_attrs(r, s, pat);
        OBJS(res)[i] = r;
        unprotect(2);
    }
    regex_free(re);
    unprotect(2);
    return res;
}

BI(bi_regexec) {
    ReOpts o;
    re_opts(argc, argv, names, &o);
    Obj *x;
    Obj *pat = pattern_and_x(call, argc, argv, names, &x);
    Regex *re = compile_or_die(call, as_cstr1(pat), &o);
    int ng = regex_ngroups(re);
    Obj *s = as_char_vec(x);
    protect(s);
    Obj *res = mk_list(LEN(s));
    protect(res);
    size_t gs[32], ge[32];
    for (int64_t i = 0; i < LEN(s); i++) {
        Obj *c = OBJS(s)[i];
        size_t ms, me;
        Obj *r, *ml;
        if (c != R_NaString && regex_exec(re, CS(c), (size_t)c->c.len, 0, &ms, &me, gs, ge, ng < 32 ? ng : 31)) {
            r = alloc_vec(T_INT, ng + 1);
            protect(r);
            ml = alloc_vec(T_INT, ng + 1);
            INTS(r)[0] = char_index(CS(c), ms) + 1;
            INTS(ml)[0] = utf8_len(CS(c) + ms, (int64_t)(me - ms));
            for (int g = 0; g < ng && g < 31; g++) {
                if (gs[g] == (size_t)-1) { INTS(r)[g + 1] = 0; INTS(ml)[g + 1] = 0; continue; }
                INTS(r)[g + 1] = char_index(CS(c), gs[g]) + 1;
                INTS(ml)[g + 1] = utf8_len(CS(c) + gs[g], (int64_t)(ge[g] - gs[g]));
            }
        } else {
            r = mk_int(-1);
            protect(r);
            ml = mk_int(-1);
        }
        setattr(r, mk_sym("match.length"), ml);
        OBJS(res)[i] = r;
        unprotect(1);
    }
    regex_free(re);
    unprotect(2);
    return res;
}

static Obj *extract_matches(Obj *c, Obj *m) {
    Obj *ml = getattr(m, mk_sym("match.length"));
    int64_t cnt = 0;
    for (int64_t k = 0; k < LEN(m); k++) if (INTS(m)[k] > 0 || (INTS(m)[k] == 0 && 0)) cnt++;
    Obj *r = alloc_vec(T_STR, 0);
    protect(r);
    for (int64_t k = 0; k < LEN(m); k++) {
        int st = INTS(m)[k], l = INTS(ml)[k];
        if (st == NA_INT || st < 0) continue;
        int64_t n = LEN(r);
        vec_setlen(r, n + 1);
        if (st == 0) { OBJS(r)[n] = R_BlankString; continue; }
        OBJS(r)[n] = substr_one(c, st, st + l - 1);
    }
    (void)cnt;
    unprotect(1);
    return r;
}

BI(bi_regmatches) {
    Obj *x = as_char_vec(argv[0]);
    protect(x);
    Obj *m = argv[1];
    Obj *r;
    if (m->type == T_LIST) {
        r = mk_list(LEN(x));
        protect(r);
        for (int64_t i = 0; i < LEN(x); i++) OBJS(r)[i] = extract_matches(OBJS(x)[i], OBJS(m)[i]);
        unprotect(1);
    } else {
        Obj *ml = getattr(m, mk_sym("match.length"));
        r = alloc_vec(T_STR, 0);
        protect(r);
        for (int64_t i = 0; i < LEN(x); i++) {
            int st = INTS(m)[i];
            if (st == NA_INT || st < 0) continue;
            int64_t n = LEN(r);
            vec_setlen(r, n + 1);
            OBJS(r)[n] = substr_one(OBJS(x)[i], st, st + INTS(ml)[i] - 1);
        }
        unprotect(1);
    }
    unprotect(1);
    return r;
}

BI(bi_strsplit) {
    const char *f[] = {"x", "split", "fixed", "perl", "useBytes"};
    Obj *a[5];
    MATCH(f, a);
    ReOpts o = {0, lgl_arg(a[2], 0), lgl_arg(a[3], 0)};
    Obj *x = a[0];
    if (x->type != T_STR) rerror(call, "non-character argument");
    Obj *sp = a[1] ? as_char_vec(a[1]) : mk_str("");
    protect(sp);
    Obj *res = mk_list(LEN(x));
    protect(res);
    for (int64_t i = 0; i < LEN(x); i++) {
        Obj *c = OBJS(x)[i];
        Obj *r = alloc_vec(T_STR, 0);
        protect(r);
        const char *pat = LEN(sp) ? CS(OBJS(sp)[i % LEN(sp)]) : "";
        if (c == R_NaString) { vec_setlen(r, 1); OBJS(res)[i] = r; unprotect(1); continue; }
        const char *s = CS(c);
        size_t len = (size_t)c->c.len;
        if (!pat[0]) {
            for (size_t k = 0; k < len;) {
                int cp;
                int n = utf8_decode(s + k, &cp);
                int64_t m = LEN(r);
                vec_setlen(r, m + 1);
                OBJS(r)[m] = mk_charn(s + k, n);
                k += (size_t)n;
            }
        } else {
            Regex *re = compile_or_die(call, pat, &o);
            size_t at = 0, ms, me;
            while (at < len) {
                if (!regex_exec(re, s, len, at, &ms, &me, NULL, NULL, 0)) break;
                if (me == ms) {
                    // an empty match splits off one character
                    int cp;
                    int n = utf8_decode(s + at, &cp);
                    int64_t m = LEN(r);
                    vec_setlen(r, m + 1);
                    OBJS(r)[m] = mk_charn(s + at, n);
                    at += (size_t)n;
                    continue;
                }
                int64_t m = LEN(r);
                vec_setlen(r, m + 1);
                OBJS(r)[m] = mk_charn(s + at, (int64_t)(ms - at));
                at = me;
            }
            if (at < len) {
                int64_t m = LEN(r);
                vec_setlen(r, m + 1);
                OBJS(r)[m] = mk_charn(s + at, (int64_t)(len - at));
            }
            regex_free(re);
        }
        OBJS(res)[i] = r;
        unprotect(1);
    }
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(res, S_names, nm);
    unprotect(2);
    return res;
}

// --- format ---
static void insert_big_mark(Buf *out, const char *s, const char *mark) {
    const char *p = s;
    while (*p == ' ') { buf_add(out, p, 1); p++; }
    if (*p == '-') { buf_add(out, p, 1); p++; }
    const char *digits = p;
    while (isdigit((unsigned char)*p)) p++;
    int nd = (int)(p - digits);
    for (int i = 0; i < nd; i++) {
        buf_add(out, digits + i, 1);
        int left = nd - i - 1;
        if (left > 0 && left % 3 == 0) buf_puts(out, mark);
    }
    buf_puts(out, p);
}

BI(bi_format) {
    const char *f[] = {"x", "trim", "digits", "nsmall", "justify", "width", "na.encode", "scientific", "big.mark", "..."};
    Obj *a[10];
    MATCH(f, a);
    Obj *x = a[0] ? a[0] : R_Nil;
    int trim = lgl_arg(a[1], 0);
    int digits = a[2] && a[2] != R_Nil ? as_int1(a[2]) : opt_digits;
    int nsmall = a[3] ? as_int1(a[3]) : 0;
    const char *just = a[4] ? as_cstr1(a[4]) : "left";
    int justify = !strcmp(just, "right") ? 1 : !strcmp(just, "centre") ? 2 : !strcmp(just, "none") ? 3 : 0;
    int width = a[5] && a[5] != R_Nil ? as_int1(a[5]) : 0;
    const char *bigmark = a[8] ? as_cstr1(a[8]) : "";
    int sci = -1;
    if (a[7] && a[7]->type == T_LGL && LGLS(a[7])[0] != NA_LGL) sci = LGLS(a[7])[0];
    if (x == R_Nil) return alloc_vec(T_STR, 0);
    if (x->type == T_LIST) {
        Obj *r = alloc_vec(T_STR, LEN(x));
        protect(r);
        for (int64_t i = 0; i < LEN(x); i++) {
            Obj *e = OBJS(x)[i];
            Obj *fe = is_atomic(e) ? format_vec(e, 1, digits, nsmall, 0, 0, 1, 0) : as_char_vec(e);
            protect(fe);
            Obj *pc = paste_impl(call, 1, &fe, NULL, " ", mk_str(", "));
            OBJS(r)[i] = OBJS(pc)[0];
            unprotect(1);
        }
        Obj *nm = getattr(x, S_names);
        if (nm != R_Nil) setattr(r, S_names, nm);
        unprotect(1);
        return r;
    }
    if (inherits(x, "factor")) x = coerce_vec(x, T_STR);
    protect(x);
    if (!is_atomic(x)) {
        Obj *d = deparse_lines(x);
        unprotect(1);
        return d;
    }
    int saved = opt_scipen;
    if (sci == 1) opt_scipen = -100;
    else if (sci == 0) opt_scipen = 100;
    Obj *r = format_vec(x, trim, digits, nsmall, width, justify, 1, 0);
    opt_scipen = saved;
    protect(r);
    if (bigmark[0] && (x->type == T_DBL || x->type == T_INT)) {
        int w = 0;
        for (int64_t i = 0; i < LEN(r); i++) {
            Buf b = {0};
            const char *s = CS(OBJS(r)[i]);
            while (*s == ' ') s++;
            insert_big_mark(&b, s, bigmark);
            OBJS(r)[i] = mk_char(b.s);
            buf_free(&b);
            int dw = display_width(CS(OBJS(r)[i]));
            if (dw > w) w = dw;
        }
        if (!trim)
            for (int64_t i = 0; i < LEN(r); i++) {
                char tmp[512];
                snprintf(tmp, sizeof tmp, "%*s", w, CS(OBJS(r)[i]));
                OBJS(r)[i] = mk_char(tmp);
            }
    }
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    Obj *dim = getattr(x, S_dim);
    if (dim != R_Nil) { setattr(r, S_dim, dim); setattr(r, S_dimnames, getattr(x, S_dimnames)); }
    unprotect(2);
    return r;
}

BI(bi_formatC) {
    const char *f[] = {"x", "width", "digits", "format", "flag", "mode", "big.mark"};
    Obj *a[7];
    MATCH(f, a);
    Obj *x = a[0];
    int width = a[1] ? as_int1(a[1]) : 0;
    int digits = a[2] && a[2] != R_Nil ? as_int1(a[2]) : -1;
    const char *flag = a[4] ? as_cstr1(a[4]) : "";
    const char *bigmark = a[6] ? as_cstr1(a[6]) : "";
    const char *fmt = a[3] ? as_cstr1(a[3]) : x->type == T_DBL ? "g" : x->type == T_STR ? "s" : "d";
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        char spec[32], out[512];
        int sl = 0;
        spec[sl++] = '%';
        for (const char *p = flag; *p && sl < 10; p++) spec[sl++] = *p;
        if (width) sl += snprintf(spec + sl, sizeof spec - (size_t)sl, "%d", width);
        if (!strcmp(fmt, "s")) {
            spec[sl++] = 's';
            spec[sl] = 0;
            snprintf(out, sizeof out, spec, CS(elt_as_char(x, i)));
        } else if (!strcmp(fmt, "d")) {
            spec[sl++] = 'l'; spec[sl++] = 'l'; spec[sl++] = 'd';
            spec[sl] = 0;
            double d = as_dbl1(vec_elt(x, i));
            if (isnan(d)) snprintf(out, sizeof out, "%*s", width, "NA");
            else snprintf(out, sizeof out, spec, (long long)round(d));
        } else {
            if (digits >= 0) sl += snprintf(spec + sl, sizeof spec - (size_t)sl, ".%d", digits);
            spec[sl++] = fmt[0];
            spec[sl] = 0;
            double d = as_dbl1(vec_elt(x, i));
            if (isnan(d)) snprintf(out, sizeof out, "%*s", width, "NA");
            else snprintf(out, sizeof out, spec, d);
        }
        if (bigmark[0]) {
            Buf b = {0};
            insert_big_mark(&b, out, bigmark);
            snprintf(out, sizeof out, "%s", b.s);
            buf_free(&b);
        }
        OBJS(r)[i] = mk_char(out);
    }
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(r, S_names, nm);
    unprotect(1);
    return r;
}

BI(bi_prettyNum) {
    Obj *x = argv[0];
    Obj *bm = named_arg(argc, argv, names, "big.mark");
    const char *mark = bm ? as_cstr1(bm) : "";
    Obj *s = x->type == T_STR ? x : format_vec(x, 1, opt_digits, 0, 0, 0, 1, 0);
    protect(s);
    if (x->type != T_STR) {
        // each number on its own, like as.character with 7 digits
        for (int64_t i = 0; i < LEN(x); i++) {
            char t[64];
            if (x->type == T_DBL) fmt_dbl(t, DBLS(x)[i], opt_digits);
            else snprintf(t, sizeof t, "%d", INTS(x)[i]);
            OBJS(s)[i] = mk_char(t);
        }
    }
    Obj *r = alloc_vec(T_STR, LEN(s));
    protect(r);
    for (int64_t i = 0; i < LEN(s); i++) {
        Buf b = {0};
        if (mark[0]) insert_big_mark(&b, CS(OBJS(s)[i]), mark);
        else buf_puts(&b, CS(OBJS(s)[i]));
        OBJS(r)[i] = mk_char(b.s ? b.s : "");
        buf_free(&b);
    }
    unprotect(2);
    return r;
}

BI(bi_format_posixct) {
    Obj *x = argv[0];
    Obj *fm = named_arg(argc, argv, names, "format");
    if (!fm && argc > 1 && (!names || !names[1])) fm = argv[1];
    const char *fmt = fm ? as_cstr1(fm) : "%Y-%m-%d %H:%M:%S";
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        double d = as_dbl1(vec_elt(x, i));
        time_t t = (time_t)floor(d);
        struct tm *tm = gmtime(&t);
        char buf[256];
        if (inherits(x, "Date")) { t = (time_t)(d * 86400); tm = gmtime(&t); if (!fm) fmt = "%Y-%m-%d"; }
        strftime(buf, sizeof buf, fmt, tm);
        OBJS(r)[i] = mk_char(buf);
    }
    unprotect(1);
    return r;
}

BI(bi_Sys_Date) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    Obj *r = mk_dbl(floor((double)ts.tv_sec / 86400.0));
    protect(r);
    setattr(r, S_class, mk_str("Date"));
    unprotect(1);
    return r;
}

// --- connections and files ---
BI(bi_stdin) { return mk_conn(0, "terminal"); }
BI(bi_stdout) { return mk_conn(1, "terminal"); }
BI(bi_stderr) { return mk_conn(2, "terminal"); }

BI(bi_file) {
    const char *f[] = {"description", "open", "blocking", "encoding"};
    Obj *a[4];
    MATCH(f, a);
    const char *path = a[0] ? as_cstr1(a[0]) : "";
    const char *mode = a[1] ? as_cstr1(a[1]) : "";
    if (!strcmp(path, "stdin")) return mk_conn(0, "file");
    if (nconns >= 64) rerror(call, "all connections are in use");
    int id = nconns++;
    conns[id].path = xstrdup(path);
    conns[id].fd = -1;
    conns[id].rbuf = NULL;
    conns[id].rn = conns[id].rpos = 0;
    if (mode[0] == 'w' || mode[0] == 'a') {
        conns[id].fd = open_for_write(path, mode[0] == 'a');
        conns[id].writing = 1;
    }
    return mk_conn(id, "file");
}

BI(bi_close) {
    int id = conn_id(argv[0]);
    if (id > 2 && id < nconns) {
        if (conns[id].fd >= 0) close(conns[id].fd);
        conns[id].fd = -1;
        free(conns[id].rbuf);
        conns[id].rbuf = NULL;
    }
    R_Visible = 0;
    return R_Nil;
}

char *read_file(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    Buf b = {0};
    char tmp[8192];
    for (;;) {
        ssize_t n = read(fd, tmp, sizeof tmp);
        if (n <= 0) break;
        buf_add(&b, tmp, (size_t)n);
    }
    close(fd);
    if (!b.s) buf_add(&b, "", 0);
    *len = b.n;
    return b.s;
}

// stdin is read in pieces so interactive input works line by line
static char *stdin_buf;
static size_t stdin_n, stdin_pos;
static int stdin_eof;

static int stdin_fill(void) {
    if (stdin_eof) return 0;
    char tmp[4096];
    out_flush();
    ssize_t n = read(0, tmp, sizeof tmp);
    if (n <= 0) { stdin_eof = 1; return 0; }
    if (stdin_pos > 0) {
        memmove(stdin_buf, stdin_buf + stdin_pos, stdin_n - stdin_pos);
        stdin_n -= stdin_pos;
        stdin_pos = 0;
    }
    stdin_buf = xrealloc(stdin_buf, stdin_n + (size_t)n + 1);
    memcpy(stdin_buf + stdin_n, tmp, (size_t)n);
    stdin_n += (size_t)n;
    return 1;
}

// one line from stdin (without the newline); NULL at end of input
char *stdin_line(size_t *len) {
    for (;;) {
        char *nl = stdin_n > stdin_pos ? memchr(stdin_buf + stdin_pos, '\n', stdin_n - stdin_pos) : NULL;
        if (nl) {
            size_t n = (size_t)(nl - (stdin_buf + stdin_pos));
            char *s = xmalloc(n + 1);
            memcpy(s, stdin_buf + stdin_pos, n);
            s[n] = 0;
            if (n && s[n - 1] == '\r') s[--n] = 0;
            stdin_pos += n + 1 + (s[n] ? 0 : 0);
            stdin_pos = (size_t)(nl - stdin_buf) + 1;
            *len = n;
            return s;
        }
        if (!stdin_fill()) {
            if (stdin_n > stdin_pos) {
                size_t n = stdin_n - stdin_pos;
                char *s = xmalloc(n + 1);
                memcpy(s, stdin_buf + stdin_pos, n);
                s[n] = 0;
                stdin_pos = stdin_n;
                *len = n;
                return s;
            }
            return NULL;
        }
    }
}

static Obj *lines_of_text(const char *s, size_t len, int64_t nmax) {
    Obj *r = alloc_vec(T_STR, 0);
    protect(r);
    size_t at = 0;
    while (at < len && (nmax < 0 || LEN(r) < nmax)) {
        const char *nl = memchr(s + at, '\n', len - at);
        size_t e = nl ? (size_t)(nl - s) : len;
        size_t ee = e;
        if (ee > at && s[ee - 1] == '\r') ee--;
        int64_t n = LEN(r);
        vec_setlen(r, n + 1);
        OBJS(r)[n] = mk_charn(s + at, (int64_t)(ee - at));
        at = e + 1;
    }
    unprotect(1);
    return r;
}

BI(bi_readLines) {
    const char *f[] = {"con", "n", "ok", "warn", "encoding", "skipNul"};
    Obj *a[6];
    MATCH(f, a);
    int64_t nmax = a[1] ? (int64_t)as_dbl1(a[1]) : -1;
    Obj *con = a[0] ? a[0] : mk_conn(0, "terminal");
    int id = conn_id(con);
    if (con->type == T_STR) {
        const char *path = CS(OBJS(con)[0]);
        if (!strcmp(path, "stdin")) id = 0;
        else {
            size_t len;
            char *s = read_file(path, &len);
            if (!s) {
                rwarning(call, "cannot open file '%s': No such file or directory", path);
                rerror(call, "cannot open the connection");
            }
            Obj *r = lines_of_text(s, len, nmax);
            free(s);
            return r;
        }
    }
    if (id == 0) {
        Obj *r = alloc_vec(T_STR, 0);
        protect(r);
        while (nmax < 0 || LEN(r) < nmax) {
            size_t len;
            char *s = stdin_line(&len);
            if (!s) break;
            int64_t n = LEN(r);
            vec_setlen(r, n + 1);
            OBJS(r)[n] = mk_charn(s, (int64_t)len);
            free(s);
        }
        unprotect(1);
        return r;
    }
    if (id > 2 && id < nconns) {
        Conn *c = &conns[id];
        if (!c->rbuf) {
            size_t len;
            c->rbuf = read_file(c->path, &len);
            if (!c->rbuf) rerror(call, "cannot open the connection");
            c->rn = len;
            c->rpos = 0;
        }
        Obj *r = lines_of_text(c->rbuf + c->rpos, c->rn - c->rpos, nmax);
        // advance past the lines read
        size_t at = c->rpos;
        for (int64_t k = 0; k < LEN(r) && at < c->rn; k++) {
            const char *nl = memchr(c->rbuf + at, '\n', c->rn - at);
            at = nl ? (size_t)(nl - c->rbuf) + 1 : c->rn;
        }
        c->rpos = at;
        return r;
    }
    rerror(call, "invalid connection");
}

BI(bi_readline) {
    const char *prompt = argc > 0 ? as_cstr1(argv[0]) : "";
    out_str(prompt);
    if (!R_Interactive) { out_str("\n"); return mk_str(""); }
    out_flush();
    size_t len;
    char *s = stdin_line(&len);
    if (!s) return mk_str("");
    Obj *r = mk_str(s);
    free(s);
    return r;
}

BI(bi_writeLines) {
    const char *f[] = {"text", "con", "sep", "useBytes"};
    Obj *a[4];
    MATCH(f, a);
    Obj *t = a[0] ? as_char_vec(a[0]) : alloc_vec(T_STR, 0);
    protect(t);
    const char *sep = a[2] ? as_cstr1(a[2]) : "\n";
    Buf b = {0};
    buf_add(&b, "", 0);
    for (int64_t i = 0; i < LEN(t); i++) { buf_puts(&b, CS(OBJS(t)[i])); buf_puts(&b, sep); }
    Obj *con = a[1];
    if (con && con->type == T_STR) {
        int fd = open_for_write(CS(OBJS(con)[0]), 0);
        size_t off = 0;
        while (off < b.n) { ssize_t w = write(fd, b.s + off, b.n - off); if (w <= 0) break; off += (size_t)w; }
        close(fd);
    } else if (con && conn_id(con) >= 0) {
        int id = conn_id(con);
        if (id > 2 && conns[id].fd < 0) {
            conns[id].fd = open_for_write(conns[id].path, 0);
            conns[id].writing = 1;
        }
        conn_write(id, b.s, b.n);
    } else out_str(b.s);
    buf_free(&b);
    unprotect(1);
    R_Visible = 0;
    return R_Nil;
}

BI(bi_scan) {
    const char *f[] = {"file", "what", "nmax", "n", "sep", "quote", "dec", "skip", "nlines", "na.strings", "flush", "fill", "strip.white", "quiet"};
    Obj *a[14];
    MATCH(f, a);
    Obj *what = a[1] ? a[1] : mk_dbl(0);
    int64_t nmax = a[3] ? (int64_t)as_dbl1(a[3]) : a[2] ? (int64_t)as_dbl1(a[2]) : -1;
    int quiet = lgl_arg(a[13], 0);
    const char *sep = a[4] ? as_cstr1(a[4]) : "";
    Buf text = {0};
    buf_add(&text, "", 0);
    Obj *file = a[0];
    if (file && file->type == T_STR && CS(OBJS(file)[0])[0] && strcmp(CS(OBJS(file)[0]), "stdin")) {
        size_t len;
        char *s = read_file(CS(OBJS(file)[0]), &len);
        if (!s) rerror(call, "cannot open file '%s': No such file or directory", CS(OBJS(file)[0]));
        buf_add(&text, s, len);
        free(s);
    } else {
        // stdin, line by line until enough items or the end
        for (;;) {
            size_t len;
            char *s = stdin_line(&len);
            if (!s) break;
            buf_add(&text, s, len);
            buf_add(&text, "\n", 1);
            free(s);
            if (nmax >= 0) {
                int64_t cnt = 0;
                int in = 0;
                for (size_t i = 0; i < text.n; i++) {
                    int ws = sep[0] ? text.s[i] == sep[0] || text.s[i] == '\n' : isspace((unsigned char)text.s[i]);
                    if (!ws && !in) { cnt++; in = 1; } else if (ws) in = 0;
                }
                if (cnt >= nmax) break;
            }
        }
    }
    Obj *items = alloc_vec(T_STR, 0);
    protect(items);
    size_t i = 0;
    while (i < text.n && (nmax < 0 || LEN(items) < nmax)) {
        if (sep[0]) {
            size_t st = i;
            while (i < text.n && text.s[i] != sep[0] && text.s[i] != '\n') i++;
            int64_t n = LEN(items);
            vec_setlen(items, n + 1);
            size_t a2 = st, e2 = i;
            while (a2 < e2 && text.s[a2] == ' ') a2++;
            while (e2 > a2 && text.s[e2 - 1] == ' ') e2--;
            OBJS(items)[n] = mk_charn(text.s + a2, (int64_t)(e2 - a2));
            if (i < text.n && text.s[i] == '\n' && i + 1 >= text.n) break;
            i++;
            continue;
        }
        while (i < text.n && isspace((unsigned char)text.s[i])) i++;
        if (i >= text.n) break;
        size_t st = i;
        if (text.s[i] == '"' || text.s[i] == '\'') {
            char q = text.s[i++];
            st = i;
            while (i < text.n && text.s[i] != q) i++;
            int64_t n = LEN(items);
            vec_setlen(items, n + 1);
            OBJS(items)[n] = mk_charn(text.s + st, (int64_t)(i - st));
            i++;
            continue;
        }
        while (i < text.n && !isspace((unsigned char)text.s[i])) i++;
        int64_t n = LEN(items);
        vec_setlen(items, n + 1);
        OBJS(items)[n] = mk_charn(text.s + st, (int64_t)(i - st));
    }
    buf_free(&text);
    Obj *r = what->type == T_STR ? items : coerce_vec(items, what->type == T_LIST ? T_STR : what->type);
    if (!quiet) {
        char msg[64];
        snprintf(msg, sizeof msg, "Read %lld item%s\n", (long long)LEN(r), LEN(r) == 1 ? "" : "s");
        out_err(msg);
    }
    unprotect(1);
    return r;
}

BI(bi_file_exists) {
    Obj *r = alloc_vec(T_LGL, 0);
    protect(r);
    for (int i = 0; i < argc; i++) {
        Obj *x = as_char_vec(argv[i]);
        for (int64_t k = 0; k < LEN(x); k++) {
            struct stat st;
            int64_t n = LEN(r);
            vec_setlen(r, n + 1);
            LGLS(r)[n] = stat(CS(OBJS(x)[k]), &st) == 0;
        }
    }
    unprotect(1);
    return r;
}
BI(bi_file_remove) {
    Obj *r = alloc_vec(T_LGL, 0);
    protect(r);
    for (int i = 0; i < argc; i++) {
        if (names && names[i]) continue;
        Obj *x = as_char_vec(argv[i]);
        for (int64_t k = 0; k < LEN(x); k++) {
            int64_t n = LEN(r);
            vec_setlen(r, n + 1);
            LGLS(r)[n] = unlink(CS(OBJS(x)[k])) == 0;
        }
    }
    unprotect(1);
    return r;
}
BI(bi_dir_create) { return mk_lgl(mkdir(as_cstr1(argv[0]), 0755) == 0); }
BI(bi_getwd) { char b[4096]; if (!getcwd(b, sizeof b)) strcpy(b, "/"); return mk_str(b); }
BI(bi_setwd) {
    char b[4096];
    if (!getcwd(b, sizeof b)) strcpy(b, "/");
    if (chdir(as_cstr1(argv[0])) != 0) rerror(call, "cannot change working directory");
    R_Visible = 0;
    return mk_str(b);
}
BI(bi_basename) {
    Obj *x = as_char_vec(argv[0]);
    protect(x);
    Obj *r = alloc_vec(T_STR, LEN(x));
    for (int64_t i = 0; i < LEN(x); i++) {
        char *s = xstrdup(CS(OBJS(x)[i]));
        size_t n = strlen(s);
        while (n > 1 && s[n - 1] == '/') s[--n] = 0;
        char *p = strrchr(s, '/');
        OBJS(r)[i] = mk_char(p ? p + 1 : s);
        free(s);
    }
    unprotect(1);
    return r;
}
BI(bi_dirname) {
    Obj *x = as_char_vec(argv[0]);
    protect(x);
    Obj *r = alloc_vec(T_STR, LEN(x));
    for (int64_t i = 0; i < LEN(x); i++) {
        char *s = xstrdup(CS(OBJS(x)[i]));
        size_t n = strlen(s);
        while (n > 1 && s[n - 1] == '/') s[--n] = 0;
        char *p = strrchr(s, '/');
        if (!p) OBJS(r)[i] = mk_char(".");
        else if (p == s) OBJS(r)[i] = mk_char("/");
        else { *p = 0; OBJS(r)[i] = mk_char(s); }
        free(s);
    }
    unprotect(1);
    return r;
}
BI(bi_file_path) {
    Obj *av[argc ? argc : 1];
    int k = 0;
    const char *sep = "/";
    for (int i = 0; i < argc; i++) {
        if (names && names[i] && !strcmp(names[i]->sym.name, "fsep")) { sep = as_cstr1(argv[i]); continue; }
        av[k++] = argv[i];
    }
    return paste_impl(call, k, av, NULL, sep, NULL);
}
BI(bi_list_files) {
    const char *f[] = {"path", "pattern", "all.files", "full.names", "recursive", "ignore.case"};
    Obj *a[6];
    MATCH(f, a);
    const char *path = a[0] ? as_cstr1(a[0]) : ".";
    int full = lgl_arg(a[3], 0);
    Regex *re = NULL;
    if (a[1] && a[1] != R_Nil) {
        ReOpts o = {lgl_arg(a[5], 0), 0, 0};
        re = compile_or_die(call, as_cstr1(a[1]), &o);
    }
    Obj *r = alloc_vec(T_STR, 0);
    protect(r);
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' && !lgl_arg(a[2], 0)) continue;
            size_t ms, me;
            if (re && !regex_exec(re, e->d_name, strlen(e->d_name), 0, &ms, &me, NULL, NULL, 0)) continue;
            int64_t n = LEN(r);
            vec_setlen(r, n + 1);
            if (full) {
                Buf b = {0};
                buf_printf(&b, "%s/%s", path, e->d_name);
                OBJS(r)[n] = mk_char(b.s);
                buf_free(&b);
            } else OBJS(r)[n] = mk_char(e->d_name);
        }
        closedir(d);
    }
    regex_free(re);
    extern Obj *r_sort(Obj *, int);
    Obj *s = r_sort(r, 0);
    unprotect(1);
    return s;
}

BI(bi_sink_dummy) { R_Visible = 0; return R_Nil; }

extern Buf *out_capture;
BI(bi_capture_output) {
    Buf b = {0};
    Buf *saved = out_capture;
    out_capture = &b;
    buf_add(&b, "", 0);
    for (int i = 0; i < argc; i++) {
        if (names && names[i]) continue;
        R_Visible = 1;
        Obj *v = force(argv[i]);
        if (R_Visible) print_value(v, env);
    }
    out_capture = saved;
    // split into lines
    Obj *r = lines_of_text(b.s, b.n, -1);
    buf_free(&b);
    return r;
}


BI(bi_encodeString) {
    const char *f[] = {"x", "width", "quote", "na.encode", "justify"};
    Obj *a[5];
    MATCH(f, a);
    Obj *x = a[0];
    const char *q = a[2] ? as_cstr1(a[2]) : "";
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        char tmp[256], *heap;
        const char *s = quote_string(OBJS(x)[i], q[0] != 0, tmp, sizeof tmp, &heap);
        OBJS(r)[i] = mk_char(s);
        free(heap);
    }
    unprotect(1);
    return r;
}

BI(bi_make_names) {
    Obj *x = as_char_vec(argv[0]);
    protect(x);
    Obj *r = alloc_vec(T_STR, LEN(x));
    protect(r);
    for (int64_t i = 0; i < LEN(x); i++) {
        const char *s = CS(OBJS(x)[i]);
        Buf b = {0};
        if (!s[0] || isdigit((unsigned char)s[0]) || s[0] == '_' || (s[0] == '.' && isdigit((unsigned char)s[1]))) buf_puts(&b, "X");
        for (const char *p = s; *p; p++) {
            char c = isalnum((unsigned char)*p) || *p == '.' || *p == '_' || (unsigned char)*p >= 0x80 ? *p : '.';
            buf_add(&b, &c, 1);
        }
        if (!b.s) buf_puts(&b, "X");
        if (!valid_name(b.s)) buf_puts(&b, ".");
        OBJS(r)[i] = mk_char(b.s);
        buf_free(&b);
    }
    unprotect(2);
    return r;
}

void str_init(void) {
    def_builtin("paste", bi_paste, BI_EAGER);
    def_builtin("paste0", bi_paste0, BI_EAGER);
    def_builtin("cat", bi_cat, BI_EAGER);
    def_builtin("sprintf", bi_sprintf, BI_EAGER);
    def_builtin("gettextf", bi_sprintf, BI_EAGER);
    def_builtin("nchar", bi_nchar, BI_EAGER);
    def_builtin("substr", bi_substr, BI_EAGER);
    def_builtin("substring", bi_substring, BI_EAGER);
    def_builtin("substr<-", bi_set_substr, BI_EAGER);
    def_builtin("toupper", bi_toupper, BI_EAGER);
    def_builtin("tolower", bi_tolower, BI_EAGER);
    def_builtin("casefold", bi_casefold, BI_EAGER);
    def_builtin("chartr", bi_chartr, BI_EAGER);
    def_builtin("trimws", bi_trimws, BI_EAGER);
    def_builtin("startsWith", bi_startsWith, BI_EAGER);
    def_builtin("endsWith", bi_endsWith, BI_EAGER);
    def_builtin("strrep", bi_strrep, BI_EAGER);
    def_builtin("strtoi", bi_strtoi, BI_EAGER);
    def_builtin("utf8ToInt", bi_utf8ToInt, BI_EAGER);
    def_builtin("intToUtf8", bi_intToUtf8, BI_EAGER);
    def_builtin("dQuote", bi_dQuote, BI_EAGER);
    def_builtin("sQuote", bi_sQuote, BI_EAGER);
    def_builtin("shQuote", bi_shQuote, BI_EAGER);
    def_builtin("grepl", bi_grepl, BI_EAGER);
    def_builtin("grep", bi_grep, BI_EAGER);
    def_builtin("sub", bi_sub, BI_EAGER);
    def_builtin("gsub", bi_gsub, BI_EAGER);
    def_builtin("regexpr", bi_regexpr, BI_EAGER);
    def_builtin("gregexpr", bi_gregexpr, BI_EAGER);
    def_builtin("regexec", bi_regexec, BI_EAGER);
    def_builtin("regmatches", bi_regmatches, BI_EAGER);
    def_builtin("strsplit", bi_strsplit, BI_EAGER);
    def_builtin("format", bi_format, BI_EAGER | 16);
    def_builtin("format.default", bi_format, BI_EAGER);
    def_builtin("formatC", bi_formatC, BI_EAGER);
    def_builtin("prettyNum", bi_prettyNum, BI_EAGER);
    def_builtin("format.POSIXct", bi_format_posixct, BI_EAGER);
    def_builtin("format.Date", bi_format_posixct, BI_EAGER);
    def_builtin("Sys.Date", bi_Sys_Date, BI_EAGER);
    def_builtin("stdin", bi_stdin, BI_EAGER);
    def_builtin("stdout", bi_stdout, BI_EAGER);
    def_builtin("stderr", bi_stderr, BI_EAGER);
    def_builtin("file", bi_file, BI_EAGER);
    def_builtin("close", bi_close, BI_EAGER);
    def_builtin("readLines", bi_readLines, BI_EAGER);
    def_builtin("readline", bi_readline, BI_EAGER);
    def_builtin("writeLines", bi_writeLines, BI_EAGER);
    def_builtin("scan", bi_scan, BI_EAGER);
    def_builtin("file.exists", bi_file_exists, BI_EAGER);
    def_builtin("file.remove", bi_file_remove, BI_EAGER);
    def_builtin("unlink", bi_file_remove, BI_EAGER);
    def_builtin("dir.create", bi_dir_create, BI_EAGER);
    def_builtin("getwd", bi_getwd, BI_EAGER);
    def_builtin("setwd", bi_setwd, BI_EAGER);
    def_builtin("basename", bi_basename, BI_EAGER);
    def_builtin("dirname", bi_dirname, BI_EAGER);
    def_builtin("file.path", bi_file_path, BI_EAGER);
    def_builtin("list.files", bi_list_files, BI_EAGER);
    def_builtin("dir", bi_list_files, BI_EAGER);
    def_builtin("sink", bi_sink_dummy, BI_EAGER);
    def_builtin("flush", bi_sink_dummy, BI_EAGER);
    def_builtin("capture.output", bi_capture_output, BI_SPECIAL);
    def_builtin("encodeString", bi_encodeString, BI_EAGER);
    def_builtin("make.names", bi_make_names, BI_EAGER);
}
