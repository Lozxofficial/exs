// The writer: write/1, writeq/1, print/1, write_canonical/1.
#include "pl.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

void format_big(Buf *b, term t);

void format_float(Buf *b, double d) {
    if (isnan(d)) {
        buf_adds(b, "nan");
        return;
    }
    if (isinf(d)) {
        buf_adds(b, d < 0 ? "-inf" : "inf");
        return;
    }
    char tmp[64];
    for (int prec = 15; prec <= 17; prec++) {
        snprintf(tmp, sizeof tmp, "%.*g", prec, d);
        if (strtod(tmp, NULL) == d) break;
    }
    // 1e+22 -> 1.0e22, 5 -> 5.0
    char out[80];
    size_t o = 0;
    char *e = strchr(tmp, 'e');
    size_t mant = e ? (size_t)(e - tmp) : strlen(tmp);
    memcpy(out, tmp, mant);
    o = mant;
    if (!memchr(tmp, '.', mant)) {
        memcpy(out + o, ".0", 2);
        o += 2;
    }
    if (e) {
        out[o++] = 'e';
        const char *p = e + 1;
        if (*p == '+') p++;
        if (*p == '-') out[o++] = *p++;
        while (*p == '0' && p[1]) p++;
        while (*p) out[o++] = *p++;
    }
    out[o] = 0;
    buf_adds(b, out);
}

static bool w_symch(int c) { return c > 0 && strchr("+-*/\\^<>=~:.?@#&$", c) != NULL; }
static bool is_alnumch(int c) { return c == '_' || isalnum(c) || c >= 0x80; }

// does an atom need quotes to read back?
static bool atom_needs_quotes(const char *s, size_t n) {
    if (!n) return true;
    if ((n == 2 && (!strcmp(s, "[]") || !strcmp(s, "{}"))) || (n == 1 && (*s == '!' || *s == ';'))) return false;
    if (islower((uint8_t)s[0])) {
        for (size_t i = 1; i < n; i++)
            if (!is_alnumch((uint8_t)s[i])) return true;
        return false;
    }
    if (w_symch((uint8_t)s[0])) {
        for (size_t i = 0; i < n; i++)
            if (!w_symch((uint8_t)s[i])) return true;
        return false;
    }
    return true;
}

static void add_token(Buf *b, const char *s, size_t n) {
    if (b->len && n) {
        int last = (uint8_t)b->s[b->len - 1], first = (uint8_t)s[0];
        if ((is_alnumch(last) && is_alnumch(first)) || (w_symch(last) && w_symch(first)) ||
            (last == ',' && 0))
            buf_addc(b, ' ');
    }
    buf_add(b, s, n);
}

static void quote_text(Buf *b, const char *s, size_t n, char q) {
    buf_addc(b, q);
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        switch (c) {
        case '\\': buf_adds(b, "\\\\"); break;
        case '\n': buf_adds(b, "\\n"); break;
        case '\t': buf_adds(b, "\\t"); break;
        case '\r': buf_adds(b, "\\r"); break;
        case 7: buf_adds(b, "\\a"); break;
        case 8: buf_adds(b, "\\b"); break;
        case 12: buf_adds(b, "\\f"); break;
        case 11: buf_adds(b, "\\v"); break;
        case 0: buf_adds(b, "\\0\\"); break;
        default:
            if (c == (uint8_t)q) {
                buf_addc(b, '\\');
                buf_addc(b, q);
            } else if (c < 32 || c == 127)
                buf_printf(b, "\\x%x\\", c);
            else
                buf_addc(b, c);
        }
    }
    buf_addc(b, q);
}

static void write_atom(Buf *b, uint32_t a, int flags) {
    Atom *at = &atoms[a];
    if ((flags & W_QUOTED) && atom_needs_quotes(at->name, at->len)) {
        Buf t = {0};
        quote_text(&t, at->name, at->len, '\'');
        add_token(b, t.s, t.len);
        free(t.s);
    } else
        add_token(b, at->name, at->len);
}

static void write_var_name(Buf *b, sint n) {
    char tmp[32];
    int i = (int)(n % 26);
    sint j = n / 26;
    if (j) snprintf(tmp, sizeof tmp, "%c%lld", 'A' + i, (long long)j);
    else snprintf(tmp, sizeof tmp, "%c", 'A' + i);
    add_token(b, tmp, strlen(tmp));
}

static void w(Buf *b, term t, int flags, int prec, int depth);

static void write_args(Buf *b, term t, int flags, int depth) {
    size_t i = VAL(t), n = functors[VAL(H[i])].arity;
    buf_addc(b, '(');
    for (size_t k = 1; k <= n; k++) {
        if (k > 1) buf_adds(b, flags & W_SPACING ? ", " : ",");
        w(b, H[i + k], flags, 999, depth + 1);
    }
    buf_addc(b, ')');
}

static void w(Buf *b, term t, int flags, int prec, int depth) {
    t = deref(t);
    switch (TAG(t)) {
    case TAG_REF: {
        char tmp[32];
        snprintf(tmp, sizeof tmp, "_%zu", VAL(t));
        add_token(b, tmp, strlen(tmp));
        return;
    }
    case TAG_INT: {
        char tmp[32];
        snprintf(tmp, sizeof tmp, "%lld", (long long)INTVAL(t));
        if (INTVAL(t) < 0 && b->len && b->s[b->len - 1] == '(' && 0) {}
        add_token(b, tmp, strlen(tmp));
        return;
    }
    case TAG_ATM: {
        uint32_t a = (uint32_t)VAL(t);
        if (a == VAL(a_nil)) {
            add_token(b, "[]", 2);
            return;
        }
        Op *o = op_get(a);
        bool paren = o && prec < 999 && (o->in > prec || o->pre > prec) && (o->in >= 1000 || o->pre >= 1000);
        if (paren) buf_addc(b, '(');
        write_atom(b, a, flags);
        if (paren) buf_addc(b, ')');
        return;
    }
    case TAG_BOX: {
        int k = HDR_KIND(H[VAL(t)]);
        Buf tmp = {0};
        if (k == BOX_FLT) format_float(&tmp, get_float(t));
        else if (k == BOX_BIG) format_big(&tmp, t);
        else {
            size_t n;
            const char *s = string_data(t, &n);
            if (flags & W_QUOTED) quote_text(&tmp, s, n, '"');
            else buf_add(&tmp, s, n);
        }
        if (tmp.len) add_token(b, tmp.s, tmp.len);
        free(tmp.s);
        return;
    }
    }
    // compound
    size_t i = VAL(t);
    uint32_t f = (uint32_t)VAL(H[i]);
    Functor *fn = &functors[f];
    if (depth > 10000) {
        buf_adds(b, "...");
        return;
    }
    if (f == f_dot && !(flags & W_NOLISTS)) {
        buf_addc(b, '[');
        w(b, H[i + 1], flags, 999, depth + 1);
        term tail = deref(H[i + 2]);
        size_t count = 0;
        while (TAG(tail) == TAG_STR && VAL(H[VAL(tail)]) == f_dot) {
            buf_adds(b, flags & W_SPACING ? ", " : ",");
            w(b, H[VAL(tail) + 1], flags, 999, depth + 1);
            tail = deref(H[VAL(tail) + 2]);
            if (++count > 10000000) break;
        }
        if (tail != a_nil) {
            buf_addc(b, '|');
            w(b, tail, flags, 999, depth + 1);
        }
        buf_addc(b, ']');
        return;
    }
    if ((flags & W_NUMBERVARS) && f == f_var) {
        term a = deref(H[i + 1]);
        if (TAG(a) == TAG_INT && INTVAL(a) >= 0) {
            write_var_name(b, INTVAL(a));
            return;
        }
        if (TAG(a) == TAG_ATM) {
            add_token(b, ANAME(a), atoms[VAL(a)].len);
            return;
        }
        if (is_string(a)) {
            size_t n;
            const char *s = string_data(a, &n);
            add_token(b, s, n);
            return;
        }
    }
    if (f == f_curly && !(flags & W_IGNORE_OPS)) {
        add_token(b, "{", 1);
        w(b, H[i + 1], flags, 1200, depth + 1);
        buf_addc(b, '}');
        return;
    }
    Op *o = (flags & W_IGNORE_OPS) ? NULL : op_get(fn->atom);
    if (o && fn->arity == 2 && o->in) {
        int p = o->in, lp = o->in_type == OP_YFX ? p : p - 1, rp = o->in_type == OP_XFY ? p : p - 1;
        bool open = p > prec;
        if (open) add_token(b, "(", 1);
        w(b, H[i + 1], flags, lp, depth + 1);
        Atom *a = &atoms[fn->atom];
        if (f == f_comma) buf_adds(b, ",");
        else if (is_alnumch((uint8_t)a->name[0])) {
            buf_addc(b, ' ');
            write_atom(b, fn->atom, flags);
            buf_addc(b, ' ');
        } else if (!strcmp(a->name, "|")) {
            buf_adds(b, "|");
        } else
            write_atom(b, fn->atom, flags);
        size_t before = b->len;
        w(b, H[i + 2], flags, rp, depth + 1);
        (void)before;
        if (open) buf_addc(b, ')');
        return;
    }
    if (o && fn->arity == 1 && o->pre && (fn->atom == VAL(a_minus) || fn->atom == VAL(a_plus)) &&
        is_number(deref(H[i + 1]))) {
        write_atom(b, fn->atom, flags); // -(1) is not the number -1
        write_args(b, t, flags, depth);
        return;
    }
    if (o && fn->arity == 1 && o->pre) {
        int p = o->pre, ap = o->pre_type == OP_FY ? p : p - 1;
        term a = deref(H[i + 1]);
        bool open = p > prec;
        if (open) add_token(b, "(", 1);
        write_atom(b, fn->atom, flags);
        // - 1 must not read back as the number -1; -(a) as a call
        bool space = is_number(a) && (fn->atom == VAL(a_minus) || fn->atom == VAL(a_plus));
        if (TAG(a) == TAG_ATM && op_get((uint32_t)VAL(a))) space = true;
        if (is_alnumch((uint8_t)atoms[fn->atom].name[0])) space = true;
        if (TAG(a) == TAG_STR) {
            Op *ao = op_get(atoms[functors[VAL(H[VAL(a)])].atom].len ? functors[VAL(H[VAL(a)])].atom : 0);
            if (ao && ((functors[VAL(H[VAL(a)])].arity == 2 && ao->in > ap) ||
                       (functors[VAL(H[VAL(a)])].arity == 1 && ao->pre > ap)))
                space = true; // it will be in parentheses: "- (a+b)" is not "-(a+b)" with a funct
        }
        if (space) buf_addc(b, ' ');
        w(b, a, flags, ap, depth + 1);
        if (open) buf_addc(b, ')');
        return;
    }
    if (o && fn->arity == 1 && o->post) {
        int p = o->post, ap = o->post_type == OP_YF ? p : p - 1;
        bool open = p > prec;
        if (open) add_token(b, "(", 1);
        w(b, H[i + 1], flags, ap, depth + 1);
        write_atom(b, fn->atom, flags);
        if (open) buf_addc(b, ')');
        return;
    }
    write_atom(b, fn->atom, flags);
    write_args(b, t, flags, depth);
}

void write_term(Buf *b, term t, int flags, int prec) { w(b, t, flags, prec, 0); }

void write_out(Stream *s, term t, int flags) {
    Buf b = {0};
    write_term(&b, t, flags, 1200);
    if (b.len) s_write(s, b.s, b.len);
    free(b.s);
}
