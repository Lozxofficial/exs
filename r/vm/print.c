// Formatting numbers and strings, printing values the way R does, and deparsing.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <ctype.h>
#include "r.h"

int opt_digits = 7, opt_scipen = 0, opt_width = 80;

// --- buffers and output ---
void buf_add(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        if (b->cap < 64) b->cap = 64;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
void buf_puts(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < (int)sizeof tmp) { buf_add(b, tmp, (size_t)n); return; }
    char *big = xmalloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    buf_add(b, big, (size_t)n);
    free(big);
}
void buf_free(Buf *b) { free(b->s); b->s = NULL; b->n = b->cap = 0; }

// output goes through a sink stack (capture.output, sink) or stdout
Buf *out_capture;
static char obuf[8192];
static size_t on;

void out_flush(void) {
    if (on) {
        size_t off = 0;
        while (off < on) {
            ssize_t w = write(1, obuf + off, on - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        on = 0;
    }
}
static void out_n(const char *s, size_t n) {
    if (out_capture) { buf_add(out_capture, s, n); return; }
    if (on + n > sizeof obuf) out_flush();
    if (n > sizeof obuf) {
        size_t off = 0;
        while (off < n) { ssize_t w = write(1, s + off, n - off); if (w <= 0) break; off += (size_t)w; }
        return;
    }
    memcpy(obuf + on, s, n);
    on += n;
}
void out_str(const char *s) { out_n(s, strlen(s)); }
static void outf(const char *fmt, ...) {
    char tmp[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof tmp) n = sizeof tmp - 1;
    out_n(tmp, (size_t)n);
}
static void out_spaces(int n) { while (n-- > 0) out_n(" ", 1); }
void out_err(const char *s) {
    out_flush();
    size_t n = strlen(s), off = 0;
    while (off < n) { ssize_t w = write(2, s + off, n - off); if (w <= 0) break; off += (size_t)w; }
}

int print_digits(void) { return opt_digits; }

// --- numbers ---
#define KP_MAX 22
static const long double tbl[KP_MAX + 1] = {
    1e0L, 1e1L, 1e2L, 1e3L, 1e4L, 1e5L, 1e6L, 1e7L, 1e8L, 1e9L, 1e10L, 1e11L, 1e12L, 1e13L, 1e14L,
    1e15L, 1e16L, 1e17L, 1e18L, 1e19L, 1e20L, 1e21L, 1e22L};

static long double pow10l_(int k) {
    long double r = 1;
    long double b = 10;
    int neg = k < 0;
    if (neg) k = -k;
    while (k) { if (k & 1) r *= b; b *= b; k >>= 1; }
    return neg ? 1 / r : r;
}

static long double floorl_(long double x) {
    if (x >= 9.2e18L || x <= -9.2e18L) return x;
    long long i = (long long)x;
    if ((long double)i > x) i--;
    return (long double)i;
}

static long double nearbyintl_(long double x) {
    long double f = floorl_(x);
    long double d = x - f;
    if (d > 0.5L) return f + 1;
    if (d < 0.5L) return f;
    long long i = (long long)f;
    return (i & 1) ? f + 1 : f;
}

static void scientific(double x, int *neg, int *kpower, int *nsig, int *roundingwidens, int R) {
    if (x == 0.0) {
        *kpower = 0;
        *nsig = 1;
        *neg = signbit(x) ? 1 : 0;
        *neg = 0;
        *roundingwidens = 0;
        return;
    }
    double alpha;
    if (x < 0) { *neg = 1; alpha = -x; } else { *neg = 0; alpha = x; }
    long double r = alpha;
    int kp = (int)floor(log10(alpha)) - R + 1;
    long double r_prec = r;
    if (kp > 0) r_prec /= pow10l_(kp);
    else if (kp < 0) {
        if (kp < -300) r_prec = (r * 1e303L) / pow10l_(kp + 303);
        else r_prec *= pow10l_(-kp);
    }
    if (r_prec < tbl[R - 1]) { r_prec *= 10.0L; kp--; }
    long double a = nearbyintl_(r_prec);
    *nsig = R;
    for (int j = 1; j <= R; j++) {
        a /= 10.0L;
        if (a == floorl_(a)) (*nsig)--;
        else break;
    }
    if (*nsig == 0 && R > 0) { *nsig = 1; kp += 1; }
    *kpower = kp + R - 1;
    int rgt = R - *kpower;
    rgt = rgt < 0 ? 0 : rgt > KP_MAX ? KP_MAX : rgt;
    double fuzz = 0.5 / (double)tbl[rgt];
    *roundingwidens = *kpower > 0 && *kpower <= KP_MAX && alpha < (double)tbl[*kpower] - fuzz;
}

void format_real(double *x, int64_t n, int digits, int nsmall, int *w, int *d, int *e) {
    int naflag = 0, nanflag = 0, posinf = 0, neginf = 0, neg = 0;
    int mxl = INT32_MIN, rgt = INT32_MIN, mxsl = INT32_MIN, mxns = INT32_MIN, mnl = INT32_MAX;
    if (digits < 1) digits = 1;
    if (digits > 22) digits = 22;
    for (int64_t i = 0; i < n; i++) {
        double v = x[i];
        if (!isfinite(v)) {
            if (r_isna(v)) naflag = 1;
            else if (isnan(v)) nanflag = 1;
            else if (v > 0) posinf = 1;
            else neginf = 1;
            continue;
        }
        int sneg, kpower, nsig, rw;
        scientific(v, &sneg, &kpower, &nsig, &rw, digits);
        int left = kpower + 1;
        if (rw) left--;
        int sleft = sneg + ((left <= 0) ? 1 : left);
        int right = nsig - left;
        if (sneg) neg = 1;
        if (right > rgt) rgt = right;
        if (left > mxl) mxl = left;
        if (left < mnl) mnl = left;
        if (sleft > mxsl) mxsl = sleft;
        if (nsig > mxns) mxns = nsig;
    }
    if (mxl < 0) mxsl = 1 + neg;
    if (rgt < 0) rgt = 0;
    int wF = mxsl + rgt + (rgt != 0);
    *e = (mxl > 100 || mnl <= -99) ? 2 : 1;
    if (mxns != INT32_MIN) {
        *d = mxns - 1;
        *w = neg + (*d > 0) + *d + 4 + *e;
        if (wF <= *w + opt_scipen) {
            *e = 0;
            if (nsmall > rgt) { rgt = nsmall; wF = mxsl + rgt + (rgt != 0); }
            *d = rgt;
            *w = wF;
        }
    } else {
        *w = 0; *d = 0; *e = 0;
    }
    if (naflag && *w < 2) *w = 2;
    if (nanflag && *w < 3) *w = 3;
    if (posinf && *w < 3) *w = 3;
    if (neginf && *w < 4) *w = 4;
}

void encode_real(char *buf, double x, int w, int d, int e, const char *dec) {
    (void)dec;
    if (r_isna(x)) { snprintf(buf, 64, "%*s", w, "NA"); return; }
    if (isnan(x)) { snprintf(buf, 64, "%*s", w, "NaN"); return; }
    if (isinf(x)) { snprintf(buf, 64, "%*s", w, x > 0 ? "Inf" : "-Inf"); return; }
    if (x == 0) x = 0; // no "-0"
    if (e) {
        char tmp[64];
        if (d) snprintf(tmp, sizeof tmp, "%#.*e", d, x);
        else snprintf(tmp, sizeof tmp, "%.*e", d, x);
        snprintf(buf, 64, "%*s", w, tmp);
    } else {
        snprintf(buf, 400, "%*.*f", w, d, x);
    }
}

static int int_width(int x) {
    if (x == NA_INT) return 2;
    char b[16];
    return snprintf(b, sizeof b, "%d", x);
}

// --- strings ---
int display_width(const char *s) {
    int w = 0;
    while (*s) {
        int cp;
        s += utf8_decode(s, &cp);
        if (cp >= 0x1100 && ((cp <= 0x115f) || (cp >= 0x2e80 && cp <= 0xa4cf) || (cp >= 0xac00 && cp <= 0xd7a3) ||
                             (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0xfe30 && cp <= 0xfe4f) ||
                             (cp >= 0xff00 && cp <= 0xff60) || (cp >= 0xffe0 && cp <= 0xffe6) ||
                             (cp >= 0x1f300 && cp <= 0x1faff)))
            w += 2;
        else w += 1;
    }
    return w;
}

// the printed form of a string: quoted with escapes, or as it is
static void escape_into(Buf *b, const char *s, int quote) {
    if (quote) buf_add(b, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned c = *p;
        if (quote) {
            switch (c) {
            case '\n': buf_puts(b, "\\n"); continue;
            case '\t': buf_puts(b, "\\t"); continue;
            case '\r': buf_puts(b, "\\r"); continue;
            case '\\': buf_puts(b, "\\\\"); continue;
            case '"': buf_puts(b, "\\\""); continue;
            case 7: buf_puts(b, "\\a"); continue;
            case 8: buf_puts(b, "\\b"); continue;
            case 12: buf_puts(b, "\\f"); continue;
            case 11: buf_puts(b, "\\v"); continue;
            case 0: continue;
            }
            if (c < 32 || c == 127) { buf_printf(b, "\\%03o", c); continue; }
        }
        char ch = (char)c;
        buf_add(b, &ch, 1);
    }
    if (quote) buf_add(b, "\"", 1);
}

static char *encode_str(Obj *ch, int quote, int na_quote) {
    Buf b = {0};
    if (ch == R_NaString) buf_puts(&b, quote && !na_quote ? "NA" : quote ? "NA" : "<NA>");
    else escape_into(&b, CS(ch), quote);
    if (!b.s) buf_puts(&b, "");
    return b.s;
}

int valid_name(const char *s) {
    if (!*s) return 0;
    const unsigned char *p = (const unsigned char *)s;
    if (!(isalpha(*p) || *p == '.' || *p >= 0x80)) return 0;
    if (*p == '.' && p[1] >= '0' && p[1] <= '9') return 0;
    for (p++; *p; p++) if (!(isalnum(*p) || *p == '.' || *p == '_' || *p >= 0x80)) return 0;
    static const char *reserved[] = {"if", "else", "repeat", "while", "function", "for", "next", "break", "TRUE",
                                     "FALSE", "NULL", "Inf", "NaN", "NA", "NA_integer_", "NA_real_", "NA_character_", "in"};
    for (int i = 0; i < ARRLEN(reserved); i++) if (!strcmp(s, reserved[i])) return 0;
    return 1;
}

// --- formatting a whole vector into strings of a common width ---
typedef struct {
    char **s;
    int n;
    int w;
} Fmt;

static void fmt_free(Fmt *f) {
    for (int i = 0; i < f->n; i++) free(f->s[i]);
    free(f->s);
}

static char *dupstr(const char *s) { return xstrdup(s); }

// format the elements [from, from+n) of an atomic vector (common width)
static Fmt fmt_atomic(Obj *x, int64_t from, int64_t n, int quote, int digits, int na_angle) {
    Fmt f;
    f.n = (int)n;
    f.s = xmalloc(sizeof(char *) * (size_t)(n ? n : 1));
    f.w = 0;
    char buf[512];
    switch (x->type) {
    case T_LGL:
        for (int64_t i = 0; i < n; i++) {
            int v = LGLS(x)[from + i];
            f.s[i] = dupstr(v == NA_LGL ? "NA" : v ? "TRUE" : "FALSE");
        }
        break;
    case T_INT:
        for (int64_t i = 0; i < n; i++) {
            int v = INTS(x)[from + i];
            if (v == NA_INT) f.s[i] = dupstr("NA");
            else { snprintf(buf, sizeof buf, "%d", v); f.s[i] = dupstr(buf); }
        }
        break;
    case T_DBL: {
        int w, d, e;
        format_real(DBLS(x) + from, n, digits, 0, &w, &d, &e);
        for (int64_t i = 0; i < n; i++) {
            encode_real(buf, DBLS(x)[from + i], 0, d, e, ".");
            f.s[i] = dupstr(buf);
        }
        break;
    }
    case T_STR:
        for (int64_t i = 0; i < n; i++) {
            Obj *c = OBJS(x)[from + i];
            if (c == R_NaString) f.s[i] = dupstr(quote ? "NA" : na_angle ? "<NA>" : "NA");
            else f.s[i] = encode_str(c, quote, 1);
        }
        break;
    default:
        for (int64_t i = 0; i < n; i++) f.s[i] = dupstr("?");
    }
    for (int i = 0; i < f.n; i++) {
        int w = display_width(f.s[i]);
        if (w > f.w) f.w = w;
    }
    return f;
}

static void out_padded(const char *s, int w, int right) {
    int dw = display_width(s);
    if (right) out_spaces(w - dw);
    out_str(s);
    if (!right) out_spaces(w - dw);
}

static void print_attributes(Obj *x, Obj *env, int skip_class);

static void print_atomic_vector(Obj *x, int quote, int digits, int na_angle) {
    int64_t n = LEN(x);
    Obj *names = getattr(x, S_names);
    if (n == 0) {
        const char *t = x->type == T_LGL ? "logical(0)" : x->type == T_INT ? "integer(0)" :
                        x->type == T_DBL ? "numeric(0)" : "character(0)";
        if (names != R_Nil) out_str("named ");
        out_str(t);
        out_str("\n");
        return;
    }
    int right = x->type != T_STR || !quote;
    if (x->type == T_STR) right = 0;
    Fmt f = fmt_atomic(x, 0, n, quote, digits, na_angle);
    if (names != R_Nil) {
        Fmt nf = fmt_atomic(names, 0, n, 0, digits, 1);
        int w = f.w > nf.w ? f.w : nf.w;
        int perline = opt_width / (w + 1);
        if (perline < 1) perline = 1;
        for (int64_t i = 0; i < n; i += perline) {
            int64_t end = i + perline < n ? i + perline : n;
            for (int64_t k = i; k < end; k++) { out_padded(nf.s[k], w, 1); out_str(" "); }
            out_str("\n");
            for (int64_t k = i; k < end; k++) { out_padded(f.s[k], w, 1); out_str(" "); }
            out_str("\n");
        }
        fmt_free(&nf);
    } else {
        char lab[32];
        int labw = snprintf(lab, sizeof lab, "[%lld]", (long long)n);
        int perline = (opt_width - labw) / (f.w + 1);
        if (perline < 1) perline = 1;
        for (int64_t i = 0; i < n; i += perline) {
            snprintf(lab, sizeof lab, "[%lld]", (long long)i + 1);
            out_padded(lab, labw, 1);
            int64_t end = i + perline < n ? i + perline : n;
            for (int64_t k = i; k < end; k++) {
                out_str(" ");
                out_padded(f.s[k], f.w, right);
            }
            out_str("\n");
        }
    }
    fmt_free(&f);
}

static Obj *dimnames_part(Obj *x, int k) {
    Obj *dn = getattr(x, S_dimnames);
    if (dn == R_Nil || LEN(dn) <= k) return R_Nil;
    return OBJS(dn)[k];
}

static void print_matrix(Obj *x, int quote, int digits) {
    Obj *dim = getattr(x, S_dim);
    int nr = INTS(dim)[0], nc = INTS(dim)[1];
    Obj *rn = dimnames_part(x, 0), *cn = dimnames_part(x, 1);
    if (nc == 0 || (nr == 0 && cn == R_Nil && nc == 0)) {
        outf("<%d x %d matrix>\n", nr, nc);
        return;
    }
    if (nr == 0) {
        Buf hb = {0};
        buf_puts(&hb, "    ");
        for (int j = 0; j < nc; j++) {
            if (cn != R_Nil) buf_printf(&hb, " %s", CS(OBJS(cn)[j]));
            else buf_printf(&hb, " [,%d]", j + 1);
        }
        buf_puts(&hb, "\n");
        out_str(hb.s);
        buf_free(&hb);
        return;
    }
    char lab[64];
    // row labels
    char **rl = xmalloc(sizeof(char *) * (size_t)nr);
    int rlw = 0;
    for (int i = 0; i < nr; i++) {
        if (rn != R_Nil) rl[i] = encode_str(OBJS(rn)[i], 0, 0);
        else { snprintf(lab, sizeof lab, "[%d,]", i + 1); rl[i] = dupstr(lab); }
        int w = display_width(rl[i]);
        if (w > rlw) rlw = w;
    }
    int isstr = x->type == T_STR;
    Fmt *cols = xmalloc(sizeof(Fmt) * (size_t)nc);
    char **cl = xmalloc(sizeof(char *) * (size_t)nc);
    int *cw = xmalloc(sizeof(int) * (size_t)nc);
    for (int j = 0; j < nc; j++) {
        if (x->type == T_LIST) {
            cols[j].n = nr;
            cols[j].s = xmalloc(sizeof(char *) * (size_t)nr);
            cols[j].w = 0;
            for (int i = 0; i < nr; i++) {
                Obj *e = OBJS(x)[(int64_t)j * nr + i];
                char b[64];
                if (is_atomic(e) && LEN(e) == 1) {
                    Fmt ef = fmt_atomic(e, 0, 1, quote, digits, 0);
                    const char *t = ef.s[0];
                    while (*t == ' ') t++;
                    cols[j].s[i] = dupstr(t);
                    fmt_free(&ef);
                } else if (e == R_Nil) {
                    cols[j].s[i] = dupstr("NULL");
                } else {
                    snprintf(b, sizeof b, "%s,%lld", e->type == T_DBL ? "numeric" : type_name(e), (long long)r_length(e));
                    cols[j].s[i] = dupstr(b);
                }
                int w = display_width(cols[j].s[i]);
                if (w > cols[j].w) cols[j].w = w;
            }
        } else cols[j] = fmt_atomic(x, (int64_t)j * nr, nr, quote, digits, 0);
        if (cn != R_Nil) cl[j] = encode_str(OBJS(cn)[j], 0, 0);
        else { snprintf(lab, sizeof lab, "[,%d]", j + 1); cl[j] = dupstr(lab); }
        cw[j] = cols[j].w;
        int lw = display_width(cl[j]);
        if (lw > cw[j]) cw[j] = lw;
    }
    int j0 = 0;
    while (j0 < nc) {
        int width = rlw, j1 = j0;
        while (j1 < nc && (j1 == j0 || width + 1 + cw[j1] <= opt_width)) { width += 1 + cw[j1]; j1++; }
        out_spaces(rlw);
        for (int j = j0; j < j1; j++) {
            out_str(" ");
            out_padded(cl[j], cw[j], !isstr && x->type != T_LIST);
        }
        out_str("\n");
        for (int i = 0; i < nr; i++) {
            out_padded(rl[i], rlw, 0);
            for (int j = j0; j < j1; j++) {
                out_str(" ");
                out_padded(cols[j].s[i], cw[j], !isstr && x->type != T_LIST);
            }
            out_str("\n");
        }
        j0 = j1;
    }
    for (int i = 0; i < nr; i++) free(rl[i]);
    for (int j = 0; j < nc; j++) { fmt_free(&cols[j]); free(cl[j]); }
    free(rl); free(cols); free(cl); free(cw);
}

static void print_factor(Obj *x) {
    Obj *lv = getattr(x, S_levels);
    int64_t n = LEN(x);
    Obj *s = alloc_vec(T_STR, n);
    protect(s);
    for (int64_t i = 0; i < n; i++) {
        int k = INTS(x)[i];
        OBJS(s)[i] = k == NA_INT || lv == R_Nil || k < 1 || k > LEN(lv) ? R_NaString : OBJS(lv)[k - 1];
    }
    Obj *nm = getattr(x, S_names);
    if (nm != R_Nil) setattr(s, S_names, nm);
    if (n == 0) out_str("factor(0)\n");
    else print_atomic_vector(s, 0, 7, 1);
    unprotect(1);
    // Levels: a b c (wrapped to the width)
    Buf b = {0};
    int ordered = inherits(x, "ordered");
    buf_puts(&b, "Levels:");
    int64_t nl = lv == R_Nil ? 0 : LEN(lv);
    int width = 7;
    for (int64_t i = 0; i < nl; i++) {
        const char *l = CS(OBJS(lv)[i]);
        int w = display_width(l) + (ordered && i ? 3 : 1);
        if (width + w > opt_width) { buf_puts(&b, "\n"); width = 0; }
        buf_puts(&b, i && ordered ? " < " : " ");
        buf_puts(&b, l);
        width += w;
    }
    buf_puts(&b, "\n");
    out_str(b.s);
    buf_free(&b);
}

static void print_list(Obj *x, const char *prefix, Obj *env) {
    int64_t n = LEN(x);
    Obj *names = getattr(x, S_names);
    if (n == 0) {
        if (prefix[0]) out_str("list()\n");
        else out_str(names != R_Nil ? "named list()\n" : "list()\n");
        return;
    }
    for (int64_t i = 0; i < n; i++) {
        Buf tag = {0};
        buf_puts(&tag, prefix);
        const char *nm = names != R_Nil ? CS(OBJS(names)[i]) : "";
        if (names != R_Nil && OBJS(names)[i] != R_NaString && nm[0]) {
            if (valid_name(nm)) buf_printf(&tag, "$%s", nm);
            else buf_printf(&tag, "$`%s`", nm);
        } else buf_printf(&tag, "[[%lld]]", (long long)i + 1);
        out_str(tag.s);
        out_str("\n");
        Obj *e = OBJS(x)[i];
        if (e->type == T_LIST && get_class(e) == R_Nil && getattr(e, S_dim) == R_Nil) print_list(e, tag.s, env);
        else print_value(e, env);
        buf_free(&tag);
        out_str("\n");
    }
}

static void print_closure(Obj *f) {
    Obj *d = deparse_lines(f);
    for (int64_t i = 0; i < LEN(d); i++) { out_str(CS(OBJS(d)[i])); out_str("\n"); }
}

void print_default_digits(Obj *x, Obj *env, int digits, int quote);
void print_default_digits(Obj *x, Obj *env, int digits, int quote) {
    switch (x->type) {
    case T_NULL: out_str("NULL\n"); return;
    case T_LGL: case T_INT: case T_DBL: case T_STR: {
        Obj *dim = getattr(x, S_dim);
        if (inherits(x, "factor")) { print_factor(x); return; }
        Obj *dn1 = dim != R_Nil && LEN(dim) == 1 ? getattr(x, S_dimnames) : R_Nil;
        if (dim != R_Nil && LEN(dim) == 2) print_matrix(x, quote, digits);
        else if (dn1 != R_Nil && OBJS(dn1)[0] != R_Nil) {
            Obj *y = shallow_dup(x);
            protect(y);
            y->attr = R_Nil;
            setattr(y, S_names, OBJS(dn1)[0]);
            Obj *dnn = getattr(dn1, S_names);
            if (dnn != R_Nil) { out_str(CS(OBJS(dnn)[0])); out_str("\n"); }
            print_atomic_vector(y, quote, digits, 0);
            unprotect(1);
        } else print_atomic_vector(x, quote, digits, 0);
        print_attributes(x, env, 0);
        return;
    }
    case T_LIST: {
        Obj *dim = getattr(x, S_dim);
        if (dim != R_Nil && LEN(dim) == 2) print_matrix(x, quote, digits);
        else print_list(x, "", env);
        print_attributes(x, env, 0);
        return;
    }
    case T_SYM: out_str(x == R_Missing ? "" : x->sym.name); out_str("\n"); return;
    case T_LANG: {
        Obj *d = deparse_lines(x);
        for (int64_t i = 0; i < LEN(d); i++) { out_str(CS(OBJS(d)[i])); out_str("\n"); }
        return;
    }
    case T_CLOS: print_closure(x); return;
    case T_BUILTIN: outf("function (...) .Primitive(\"%s\")\n", x->bi.name); return;
    case T_ENV:
        if (x == R_Global) out_str("<environment: R_GlobalEnv>\n");
        else if (x == R_Base) out_str("<environment: base>\n");
        else if (x == R_Empty) out_str("<environment: R_EmptyEnv>\n");
        else outf("<environment: %p>\n", (void *)x);
        return;
    default: outf("<%s>\n", type_name(x)); return;
    }
}

void print_default(Obj *x, Obj *env) { print_default_digits(x, env, opt_digits, 1); }

static void print_attributes(Obj *x, Obj *env, int skip_class) {
    Obj *a = x->attr;
    if (!a) return;
    for (int64_t i = 0; i + 1 < LEN(a); i += 2) {
        Obj *t = OBJS(a)[i];
        if (t == S_names || t == S_dim || t == S_dimnames || t == S_srcref) continue;
        if (t == S_levels && inherits(x, "factor")) continue;
        if (t == S_class && (skip_class || inherits(x, "factor"))) continue;
        if (t == S_comment) continue;
        outf("attr(,\"%s\")\n", t->sym.name);
        print_value(OBJS(a)[i + 1], env);
    }
}

void print_value(Obj *x, Obj *env) {
    if (x->attr && get_class(x) != R_Nil) {
        Obj *pf = find_fun_opt(mk_sym("print"), R_Global);
        if (pf) {
            Obj *argv[1] = {x};
            Obj *call = lang2(mk_sym("print"), mk_sym("x"));
            protect(call);
            apply_fn(pf, call, 1, argv, NULL, env ? env : R_Global);
            unprotect(1);
            return;
        }
    }
    print_default(x, env);
}

// format(): strings of a common width
Obj *format_vec(Obj *x, int trim, int digits, int nsmall, int width, int justify, int na_encode, int quote) {
    int64_t n = LEN(x);
    Obj *r = alloc_vec(T_STR, n);
    protect(r);
    char **s = xmalloc(sizeof(char *) * (size_t)(n ? n : 1));
    int w = 0;
    char buf[512];
    if (x->type == T_DBL) {
        int fw, d, e;
        format_real(DBLS(x), n, digits, nsmall, &fw, &d, &e);
        for (int64_t i = 0; i < n; i++) { encode_real(buf, DBLS(x)[i], 0, d, e, "."); s[i] = dupstr(buf); }
    } else if (x->type == T_STR) {
        for (int64_t i = 0; i < n; i++) {
            Obj *c = OBJS(x)[i];
            if (c == R_NaString) s[i] = dupstr(na_encode ? "NA" : "NA");
            else s[i] = encode_str(c, quote, 1);
        }
    } else {
        Fmt f = fmt_atomic(x, 0, n, 0, digits, 0);
        for (int64_t i = 0; i < n; i++) s[i] = f.s[i];
        free(f.s);
    }
    for (int64_t i = 0; i < n; i++) { int dw = display_width(s[i]); if (dw > w) w = dw; }
    if (width > w) w = width;
    for (int64_t i = 0; i < n; i++) {
        Buf b = {0};
        int dw = display_width(s[i]);
        int pad = trim ? 0 : w - dw;
        int right = x->type != T_STR ? 1 : justify == 1;
        if (x->type == T_STR && justify == 2) {
            int l = pad / 2;
            for (int k = 0; k < l; k++) buf_add(&b, " ", 1);
            buf_puts(&b, s[i]);
            for (int k = 0; k < pad - l; k++) buf_add(&b, " ", 1);
        } else if (x->type == T_STR && justify == 3) {
            buf_puts(&b, s[i]);
        } else {
            if (right) for (int k = 0; k < pad; k++) buf_add(&b, " ", 1);
            buf_puts(&b, s[i]);
            if (!right) for (int k = 0; k < pad; k++) buf_add(&b, " ", 1);
        }
        OBJS(r)[i] = mk_char(b.s ? b.s : "");
        buf_free(&b);
        free(s[i]);
    }
    free(s);
    unprotect(1);
    return r;
}

const char *quote_string(Obj *ch, int quote, char *tmp, size_t tmpsz, char **heap) {
    char *s = encode_str(ch, quote, 1);
    if (strlen(s) < tmpsz) { strcpy(tmp, s); free(s); *heap = NULL; return tmp; }
    *heap = s;
    return s;
}

// --- deparse ---
static int prec_of(const char *op, int unary) {
    if (unary) {
        if (!strcmp(op, "-") || !strcmp(op, "+")) return 14;
        if (!strcmp(op, "!")) return 8;
        if (!strcmp(op, "~")) return 5;
        return 0;
    }
    if (!strcmp(op, "?")) return 1;
    if (!strcmp(op, "=") || !strcmp(op, "<-") || !strcmp(op, "<<-")) return 3;
    if (!strcmp(op, "~")) return 5;
    if (!strcmp(op, "||") || !strcmp(op, "|")) return 6;
    if (!strcmp(op, "&&") || !strcmp(op, "&")) return 7;
    if (!strcmp(op, "==") || !strcmp(op, "!=") || !strcmp(op, "<") || !strcmp(op, ">") ||
        !strcmp(op, "<=") || !strcmp(op, ">=")) return 9;
    if (!strcmp(op, "+") || !strcmp(op, "-")) return 10;
    if (!strcmp(op, "*") || !strcmp(op, "/")) return 11;
    if (op[0] == '%' && op[strlen(op) - 1] == '%' && strlen(op) >= 2) return 12;
    if (!strcmp(op, ":")) return 13;
    if (!strcmp(op, "^")) return 15;
    if (!strcmp(op, "$") || !strcmp(op, "@")) return 16;
    if (!strcmp(op, "::") || !strcmp(op, ":::")) return 17;
    return 0;
}

static void indent_to(Buf *b, int indent) { for (int i = 0; i < indent; i++) buf_puts(b, "    "); }

static void deparse_sym(Buf *b, Obj *s) {
    if (valid_name(s->sym.name) || !strcmp(s->sym.name, "...") || s == R_Missing) buf_puts(b, s->sym.name);
    else buf_printf(b, "`%s`", s->sym.name);
}

static void deparse_dbl(Buf *b, double x) {
    char buf[64];
    if (r_isna(x)) { buf_puts(b, "NA"); return; }
    fmt_dbl(buf, x, 15);
    buf_puts(b, buf);
}

static void deparse_vec(Buf *b, Obj *x) {
    int64_t n = LEN(x);
    Obj *nm = getattr(x, S_names);
    if (n == 0) {
        buf_puts(b, x->type == T_LGL ? "logical(0)" : x->type == T_INT ? "integer(0)" : x->type == T_DBL ? "numeric(0)" :
                    x->type == T_STR ? "character(0)" : "list()");
        return;
    }
    // 1:n
    if (x->type == T_INT && n > 1 && nm == R_Nil) {
        int seq = 1;
        for (int64_t i = 1; i < n; i++) if (INTS(x)[i] == NA_INT || INTS(x)[i] != INTS(x)[i - 1] + 1) seq = 0;
        if (seq && INTS(x)[0] != NA_INT) { buf_printf(b, "%d:%d", INTS(x)[0], INTS(x)[n - 1]); return; }
    }
    int wrap = n > 1 || nm != R_Nil || x->type == T_LIST;
    if (wrap) buf_puts(b, x->type == T_LIST ? "list(" : "c(");
    for (int64_t i = 0; i < n; i++) {
        if (i) buf_puts(b, ", ");
        if (nm != R_Nil && CS(OBJS(nm)[i])[0]) {
            const char *s = CS(OBJS(nm)[i]);
            if (valid_name(s)) buf_puts(b, s); else buf_printf(b, "`%s`", s);
            buf_puts(b, " = ");
        }
        switch (x->type) {
        case T_LGL: buf_puts(b, LGLS(x)[i] == NA_LGL ? "NA" : LGLS(x)[i] ? "TRUE" : "FALSE"); break;
        case T_INT:
            if (INTS(x)[i] == NA_INT) buf_puts(b, "NA"); else buf_printf(b, "%dL", INTS(x)[i]);
            break;
        case T_DBL: deparse_dbl(b, DBLS(x)[i]); break;
        case T_STR:
            if (OBJS(x)[i] == R_NaString) buf_puts(b, "NA");
            else escape_into(b, CS(OBJS(x)[i]), 1);
            break;
        case T_LIST: deparse_to(b, OBJS(x)[i], 0); break;
        default: break;
        }
    }
    if (wrap) buf_puts(b, ")");
}

static void deparse_args(Buf *b, Obj *e, int from, int indent) {
    for (int64_t i = from; i < LEN(e); i++) {
        if (i > from) buf_puts(b, ", ");
        if (e->v.tags && e->v.tags[i]) {
            deparse_sym(b, e->v.tags[i]);
            buf_puts(b, " = ");
        }
        deparse_to(b, OBJS(e)[i], indent);
    }
}

static void deparse_formals(Buf *b, Obj *formals) {
    Obj *nm = getattr(formals, S_names);
    for (int64_t i = 0; i < LEN(formals); i++) {
        if (i) buf_puts(b, ", ");
        buf_puts(b, CS(OBJS(nm)[i]));
        if (OBJS(formals)[i] != R_Missing) {
            buf_puts(b, " = ");
            deparse_to(b, OBJS(formals)[i], 0);
        }
    }
}

static int dp_incurly;
void deparse_to(Buf *b, Obj *e, int indent) {
    switch (e->type) {
    case T_NULL: buf_puts(b, "NULL"); return;
    case T_SYM: deparse_sym(b, e); return;
    case T_LGL: case T_INT: case T_DBL: case T_STR: case T_LIST: {
        Obj *cls = get_class(e);
        if (cls != R_Nil && inherits(e, "factor")) {
            buf_puts(b, "structure(");
            Obj *s = shallow_dup(e);
            s->attr = NULL;
            deparse_vec(b, s);
            buf_puts(b, ", levels = ");
            deparse_vec(b, getattr(e, S_levels));
            buf_puts(b, ", class = \"factor\")");
            return;
        }
        deparse_vec(b, e);
        return;
    }
    case T_CLOS:
        buf_puts(b, "function (");
        deparse_formals(b, e->clo.formals);
        buf_puts(b, ") ");
        deparse_to(b, e->clo.body, indent);
        return;
    case T_ENV: buf_puts(b, "<environment>"); return;
    case T_BUILTIN: buf_printf(b, ".Primitive(\"%s\")", e->bi.name); return;
    case T_LANG: break;
    default: buf_printf(b, "<%s>", type_name(e)); return;
    }
    Obj *f = OBJS(e)[0];
    int n = (int)LEN(e) - 1;
    if (f->type == T_SYM) {
        const char *op = f->sym.name;
        if (f == S_brace) {
            buf_puts(b, "{\n");
            int saved_curly = dp_incurly;
            dp_incurly = 1;
            for (int i = 1; i <= n; i++) {
                indent_to(b, indent + 1);
                deparse_to(b, OBJS(e)[i], indent + 1);
                buf_puts(b, "\n");
            }
            dp_incurly = saved_curly;
            indent_to(b, indent);
            buf_puts(b, "}");
            return;
        }
        if (f == S_paren && n == 1) { buf_puts(b, "("); deparse_to(b, OBJS(e)[1], indent); buf_puts(b, ")"); return; }
        if (f == S_function) {
            buf_puts(b, "function(");
            deparse_formals(b, OBJS(e)[1]);
            buf_puts(b, ") ");
            deparse_to(b, OBJS(e)[2], indent);
            return;
        }
        if (f == S_if && (n == 2 || n == 3)) {
            buf_puts(b, "if (");
            deparse_to(b, OBJS(e)[1], indent);
            buf_puts(b, ") ");
            deparse_to(b, OBJS(e)[2], indent);
            if (n == 3) {
                if (dp_incurly) { buf_puts(b, "\n"); indent_to(b, indent); buf_puts(b, "else "); }
                else buf_puts(b, " else ");
                deparse_to(b, OBJS(e)[3], indent);
            }
            return;
        }
        if (f == S_for && n == 3) {
            buf_puts(b, "for (");
            deparse_to(b, OBJS(e)[1], indent);
            buf_puts(b, " in ");
            deparse_to(b, OBJS(e)[2], indent);
            buf_puts(b, ") ");
            deparse_to(b, OBJS(e)[3], indent);
            return;
        }
        if (f == S_while && n == 2) {
            buf_puts(b, "while (");
            deparse_to(b, OBJS(e)[1], indent);
            buf_puts(b, ") ");
            deparse_to(b, OBJS(e)[2], indent);
            return;
        }
        if (f == S_repeat && n == 1) { buf_puts(b, "repeat "); deparse_to(b, OBJS(e)[1], indent); return; }
        if ((f == S_break || f == S_next) && n == 0) { buf_puts(b, op); return; }
        if ((f == S_bracket || f == S_bracket2) && n >= 1) {
            deparse_to(b, OBJS(e)[1], indent);
            buf_puts(b, f == S_bracket ? "[" : "[[");
            deparse_args(b, e, 2, indent);
            buf_puts(b, f == S_bracket ? "]" : "]]");
            return;
        }
        int p = prec_of(op, n == 1);
        if (n == 2 && p && !(e->v.tags && (e->v.tags[1] || e->v.tags[2]))) {
            Obj *l = OBJS(e)[1], *r = OBJS(e)[2];
            int lp = 100, rp = 100;
            if (l->type == T_LANG && OBJS(l)[0]->type == T_SYM) {
                int k = (int)LEN(l) - 1;
                if (k == 2 || k == 1) lp = prec_of(OBJS(l)[0]->sym.name, k == 1) ?: 100;
            }
            if (r->type == T_LANG && OBJS(r)[0]->type == T_SYM) {
                int k = (int)LEN(r) - 1;
                if (k == 2 || k == 1) rp = prec_of(OBJS(r)[0]->sym.name, k == 1) ?: 100;
            }
            int lpar = lp < p || (lp == p && !strcmp(op, "^"));
            int rpar = rp < p || (rp == p && strcmp(op, "^") && strcmp(op, "<-") && strcmp(op, "="));
            int tight = !strcmp(op, "^") || !strcmp(op, ":") || !strcmp(op, "$") || !strcmp(op, "@") ||
                        !strcmp(op, "::") || !strcmp(op, ":::");
            if (lpar) buf_puts(b, "(");
            deparse_to(b, l, indent);
            if (lpar) buf_puts(b, ")");
            buf_puts(b, tight ? op : "");
            if (!tight) buf_printf(b, " %s ", op);
            if (rpar) buf_puts(b, "(");
            if ((!strcmp(op, "$") || !strcmp(op, "@")) && r->type == T_STR && LEN(r) == 1) {
                const char *s = CS(OBJS(r)[0]);
                if (valid_name(s)) buf_puts(b, s); else buf_printf(b, "`%s`", s);
            } else deparse_to(b, r, indent);
            if (rpar) buf_puts(b, ")");
            return;
        }
        if (n == 1 && p && !(e->v.tags && e->v.tags[1])) {
            Obj *a = OBJS(e)[1];
            int ap = 100;
            if (a->type == T_LANG && OBJS(a)[0]->type == T_SYM) {
                int k = (int)LEN(a) - 1;
                if (k == 2) ap = prec_of(OBJS(a)[0]->sym.name, 0) ?: 100;
            }
            buf_puts(b, op);
            if (ap < p) buf_puts(b, "(");
            deparse_to(b, a, indent);
            if (ap < p) buf_puts(b, ")");
            return;
        }
        deparse_sym(b, f);
    } else if (f->type == T_LANG && OBJS(f)[0] == S_function) {
        buf_puts(b, "(");
        deparse_to(b, f, indent);
        buf_puts(b, ")");
    } else deparse_to(b, f, indent);
    buf_puts(b, "(");
    deparse_args(b, e, 1, indent);
    buf_puts(b, ")");
}

char *deparse_str(Obj *e) {
    Buf b = {0};
    deparse_to(&b, e, 0);
    if (!b.s) return xstrdup("");
    return b.s;
}

Obj *deparse_lines(Obj *e) {
    char *s;
    if (e->type == T_CLOS) {
        Buf b = {0};
        buf_puts(&b, "function (");
        deparse_formals(&b, e->clo.formals);
        buf_puts(&b, ") \n");
        deparse_to(&b, e->clo.body, 0);
        s = b.s;
    } else s = deparse_str(e);
    int n = 1;
    for (char *p = s; *p; p++) if (*p == '\n') n++;
    Obj *r = alloc_vec(T_STR, n);
    protect(r);
    char *p = s;
    for (int i = 0; i < n; i++) {
        char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        OBJS(r)[i] = mk_charn(p, (int64_t)len);
        p += len + (nl ? 1 : 0);
    }
    unprotect(1);
    free(s);
    return r;
}
