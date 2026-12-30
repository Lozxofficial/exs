// Strings: slicing, repr, joining, and formatting (%, str.format, f-strings
// and the format spec mini-language).
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "names.h"

Obj *str_concat(Obj *a, Obj *b) {
    StrObj *x = S(a), *y = S(b);
    StrObj *r = gc_alloc(&str_type, sizeof(StrObj) + x->len + y->len + 1);
    memcpy(r->s, x->s, x->len);
    memcpy(r->s + x->len, y->s, y->len);
    r->len = x->len + y->len;
    r->s[r->len] = 0;
    r->clen = x->clen + y->clen;
    r->hash = -1;
    return (Obj *)r;
}

int64_t str_cp_offset(Obj *o, int64_t i) {
    StrObj *s = S(o);
    if (s->len == s->clen) return i;
    int64_t pos = 0;
    for (int64_t k = 0; k < i && pos < s->len; k++) utf8_decode(s->s, s->len, &pos);
    return pos;
}

Obj *str_index(Obj *o, int64_t i) {
    StrObj *s = S(o);
    int64_t a = str_cp_offset(o, i), b = a;
    utf8_decode(s->s, s->len, &b);
    return new_str(s->s + a, b - a);
}

Obj *str_slice(Obj *o, int64_t start, int64_t stop, int64_t step) {
    StrObj *s = S(o);
    if (step == 1) {
        if (stop <= start) return new_str("", 0);
        int64_t a = str_cp_offset(o, start);
        int64_t b = s->len == s->clen ? stop : a + str_cp_offset(new_str(s->s + a, s->len - a), stop - start);
        return new_str(s->s + a, b - a);
    }
    Buf out = {0};
    if (s->len == s->clen) {
        if (step > 0)
            for (int64_t i = start; i < stop; i += step) buf_addc(&out, s->s[i]);
        else
            for (int64_t i = start; i > stop; i += step) buf_addc(&out, s->s[i]);
        return buf_str(&out);
    }
    // index the code points first
    int64_t *offs = xmalloc((s->clen + 1) * sizeof(int64_t));
    int64_t pos = 0;
    for (int64_t k = 0; k < s->clen; k++) {
        offs[k] = pos;
        utf8_decode(s->s, s->len, &pos);
    }
    offs[s->clen] = s->len;
    if (step > 0)
        for (int64_t i = start; i < stop; i += step) buf_add(&out, s->s + offs[i], offs[i + 1] - offs[i]);
    else
        for (int64_t i = start; i > stop; i += step) buf_add(&out, s->s + offs[i], offs[i + 1] - offs[i]);
    free(offs);
    return buf_str(&out);
}

static int printable(uint32_t c) {
    if (c < 0x20 || c == 0x7f) return 0;
    if (c >= 0x80 && c < 0xa0) return 0;
    if (c == 0xad) return 0;
    if (c >= 0xd800 && c < 0xe000) return 0;
    if (c == 0x2028 || c == 0x2029) return 0;
    return 1;
}

static void repr_body(Buf *b, const char *s, int64_t len, char q, int ascii) {
    int64_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            i++;
            if (c == (unsigned char)q || c == '\\') {
                buf_addc(b, '\\');
                buf_addc(b, (char)c);
            } else if (c == '\n') buf_adds(b, "\\n");
            else if (c == '\r') buf_adds(b, "\\r");
            else if (c == '\t') buf_adds(b, "\\t");
            else if (c < 0x20 || c == 0x7f) buf_addf(b, "\\x%02x", c);
            else buf_addc(b, (char)c);
            continue;
        }
        int64_t st = i;
        uint32_t cp = utf8_decode(s, len, &i);
        if (!ascii && printable(cp)) buf_add(b, s + st, i - st);
        else if (cp < 0x100) buf_addf(b, "\\x%02x", cp);
        else if (cp < 0x10000) buf_addf(b, "\\u%04x", cp);
        else buf_addf(b, "\\U%08x", cp);
    }
}

Obj *str_repr(Obj *o) {
    StrObj *s = S(o);
    char q = '\'';
    if (memchr(s->s, '\'', s->len) && !memchr(s->s, '"', s->len)) q = '"';
    Buf b = {0};
    buf_addc(&b, q);
    repr_body(&b, s->s, s->len, q, 0);
    buf_addc(&b, q);
    return buf_str(&b);
}

Obj *ascii_repr(Obj *o) {
    Obj *r = repr(o);
    if (!r) return NULL;
    Buf b = {0};
    // re-escape anything non-ASCII
    StrObj *s = S(r);
    int64_t i = 0;
    while (i < s->len) {
        unsigned char c = (unsigned char)s->s[i];
        if (c < 0x80) {
            buf_addc(&b, (char)c);
            i++;
            continue;
        }
        uint32_t cp = utf8_decode(s->s, s->len, &i);
        if (cp < 0x100) buf_addf(&b, "\\x%02x", cp);
        else if (cp < 0x10000) buf_addf(&b, "\\u%04x", cp);
        else buf_addf(&b, "\\U%08x", cp);
    }
    return buf_str(&b);
}

Obj *bytes_repr(Obj *o) {
    int ba = IS(o, bytearray);
    unsigned char *s = ba ? ((ByteArrayObj *)o)->s : ((BytesObj *)o)->s;
    int64_t n = ba ? ((ByteArrayObj *)o)->len : ((BytesObj *)o)->len;
    char q = '\'';
    if (memchr(s, '\'', n) && !memchr(s, '"', n)) q = '"';
    Buf b = {0};
    if (ba) buf_adds(&b, "bytearray(");
    buf_addc(&b, 'b');
    buf_addc(&b, q);
    for (int64_t i = 0; i < n; i++) {
        unsigned char c = s[i];
        if (c == (unsigned char)q || c == '\\') {
            buf_addc(&b, '\\');
            buf_addc(&b, (char)c);
        } else if (c == '\n') buf_adds(&b, "\\n");
        else if (c == '\r') buf_adds(&b, "\\r");
        else if (c == '\t') buf_adds(&b, "\\t");
        else if (c < 0x20 || c >= 0x7f) buf_addf(&b, "\\x%02x", c);
        else buf_addc(&b, (char)c);
    }
    buf_addc(&b, q);
    if (ba) buf_addc(&b, ')');
    return buf_str(&b);
}

Obj *str_join(Obj *sep, Obj *items) {
    Obj *l = list_from_iter(items);
    if (!l) return NULL;
    Buf b = {0};
    for (int64_t i = 0; i < L(l)->n; i++) {
        Obj *x = L(l)->items[i];
        if (!IS(x, str)) {
            buf_free(&b);
            return raise(TypeError, "sequence item %ld: expected str instance, %s found", (long)i, type_name(x));
        }
        if (i) buf_addobj(&b, sep);
        buf_addobj(&b, x);
    }
    return buf_str(&b);
}

// --- the format spec mini-language ---

typedef struct {
    char fill[5];
    int filllen;
    char align;     // < > ^ = or 0
    char sign;      // + - space or 0
    int alt, zero, width, prec;
    char grouping;  // , _ or 0
    char type;
} Spec;

static int parse_spec(Obj *specobj, Spec *sp) {
    const char *s = S(specobj)->s;
    int64_t n = S(specobj)->len;
    memset(sp, 0, sizeof *sp);
    sp->width = -1;
    sp->prec = -1;
    int64_t i = 0;
    // fill and align: the fill may be any character
    if (n >= 1) {
        int64_t j = 0;
        utf8_decode(s, n, &j);
        if (j < n && strchr("<>^=", s[j])) {
            memcpy(sp->fill, s, j);
            sp->filllen = (int)j;
            sp->align = s[j];
            i = j + 1;
        } else if (strchr("<>^=", s[0])) {
            sp->align = s[0];
            i = 1;
        }
    }
    if (i < n && strchr("+- ", s[i])) sp->sign = s[i++];
    if (i < n && s[i] == 'z') i++;
    if (i < n && s[i] == '#') {
        sp->alt = 1;
        i++;
    }
    if (i < n && s[i] == '0') {
        sp->zero = 1;
        i++;
    }
    if (i < n && isdigit((unsigned char)s[i])) {
        sp->width = 0;
        while (i < n && isdigit((unsigned char)s[i])) sp->width = sp->width * 10 + (s[i++] - '0');
    }
    if (i < n && (s[i] == ',' || s[i] == '_')) sp->grouping = s[i++];
    if (i < n && s[i] == '.') {
        i++;
        if (i >= n || !isdigit((unsigned char)s[i])) return raise_i(ValueError, "Format specifier missing precision");
        sp->prec = 0;
        while (i < n && isdigit((unsigned char)s[i])) sp->prec = sp->prec * 10 + (s[i++] - '0');
    }
    if (i < n) sp->type = s[i++];
    if (i < n) return raise_i(ValueError, "Invalid format specifier '%s' for object", s);
    if (sp->zero && !sp->align) {
        sp->align = '=';
        if (!sp->filllen) {
            sp->fill[0] = '0';
            sp->filllen = 1;
        }
    }
    if (!sp->filllen) {
        sp->fill[0] = ' ';
        sp->filllen = 1;
    }
    return 0;
}

// body is digits (no sign); sign is "-", "+", " " or ""
static Obj *pad(Spec *sp, const char *sign, const char *prefix, const char *body, int64_t bodylen, char default_align) {
    int64_t blen = utf8_count(body, bodylen);
    int64_t len = (int64_t)strlen(sign) + (int64_t)strlen(prefix) + blen;
    char align = sp->align ? sp->align : default_align;
    int64_t padn = sp->width > len ? sp->width - len : 0;
    Buf b = {0};
    int64_t left = 0, right = 0, mid = 0;
    if (align == '<') right = padn;
    else if (align == '>') left = padn;
    else if (align == '^') {
        left = padn / 2;
        right = padn - left;
    } else mid = padn;
    for (int64_t i = 0; i < left; i++) buf_add(&b, sp->fill, sp->filllen);
    buf_adds(&b, sign);
    buf_adds(&b, prefix);
    for (int64_t i = 0; i < mid; i++) buf_add(&b, sp->fill, sp->filllen);
    buf_add(&b, body, bodylen);
    for (int64_t i = 0; i < right; i++) buf_add(&b, sp->fill, sp->filllen);
    return buf_str(&b);
}

static void group_digits(Buf *out, const char *d, int64_t n, char sep, int every) {
    // d: the integer digits
    int64_t first = n % every;
    if (!first) first = every;
    buf_add(out, d, first);
    for (int64_t i = first; i < n; i += every) {
        buf_addc(out, sep);
        buf_add(out, d + i, every);
    }
}

static Obj *format_int(Obj *v, Spec *sp) {
    char type = sp->type ? sp->type : 'd';
    if (type == 'c') {
        int err = 0;
        int64_t c = index_of(v, &err);
        if (err) return NULL;
        char u[4];
        int n;
        utf8_encode((uint32_t)c, u, &n);
        return pad(sp, "", "", u, n, '<');
    }
    if (strchr("eEfFgG%", type)) {
        int of;
        double d = int_to_double(v, &of);
        if (of) return raise(OverflowError, "int too large to convert to float");
        Obj *fv = new_float(d);
        (void)fv;
        Spec s2 = *sp;
        extern Obj *format_float_spec(double v, Spec *sp);
        return format_float_spec(d, &s2);
    }
    int base = type == 'x' || type == 'X' ? 16 : type == 'o' ? 8 : type == 'b' ? 2 : type == 'd' || type == 'n' ? 10 : 0;
    if (!base) return raise(ValueError, "Unknown format code '%c' for object of type 'int'", type);
    if (sp->prec >= 0) return raise(ValueError, "Precision not allowed in integer format specifier");
    int neg = int_sign(v) < 0;
    Obj *a = neg ? int_neg(v) : v;
    Obj *r = int_repr(a, base);
    const char *digits = S(r)->s;
    if (base != 10) digits += 2;
    Buf body = {0};
    if (sp->grouping) group_digits(&body, digits, (int64_t)strlen(digits), sp->grouping, base == 10 ? 3 : 4);
    else buf_adds(&body, digits);
    if (type == 'X')
        for (int64_t i = 0; i < body.len; i++) body.s[i] = (char)toupper((unsigned char)body.s[i]);
    const char *prefix = "";
    if (sp->alt) prefix = base == 16 ? (type == 'X' ? "0X" : "0x") : base == 8 ? "0o" : base == 2 ? "0b" : "";
    const char *sign = neg ? "-" : sp->sign == '+' ? "+" : sp->sign == ' ' ? " " : "";
    // zero padding with grouping puts separators in the padding too
    if (sp->align == '=' && sp->grouping && sp->fill[0] == '0' && sp->width > 0) {
        int64_t want = sp->width - (int64_t)strlen(sign) - (int64_t)strlen(prefix);
        Buf raw = {0};
        buf_adds(&raw, digits);
        while (1) {
            Buf g = {0};
            group_digits(&g, raw.s, raw.len, sp->grouping, base == 10 ? 3 : 4);
            if (g.len >= want) {
                buf_free(&body);
                body = g;
                break;
            }
            buf_free(&g);
            Buf t = {0};
            buf_addc(&t, '0');
            buf_add(&t, raw.s, raw.len);
            buf_free(&raw);
            raw = t;
        }
        buf_free(&raw);
    }
    Obj *res = pad(sp, sign, prefix, body.s ? body.s : "", body.len, '>');
    buf_free(&body);
    return res;
}

Obj *format_float_spec(double v, Spec *sp) {
    char type = sp->type;
    int prec = sp->prec;
    Obj *body;
    int neg = signbit(v) && !isnan(v);
    double a = fabs(v);
    if (!type) {
        // like 'g' but always with a digit after the point, repr when no precision
        if (prec < 0) body = float_repr(a);
        else {
            body = format_float(a, 'g', prec ? prec : 1, 0);
            if (!isinf(a) && !isnan(a) && !strchr(S(body)->s, '.') && !strchr(S(body)->s, 'e'))
                body = str_concat(body, intern(".0"));
            else if (!isinf(a) && !isnan(a) && strchr(S(body)->s, 'e') && !strchr(S(body)->s, '.')) {
                // 1e+16 stays as it is
            }
        }
    } else if (type == '%') {
        body = format_float(a * 100, 'f', prec, sp->alt);
        body = str_concat(body, intern("%"));
    } else if (strchr("eEfFgG", type)) {
        body = format_float(a, type, prec, sp->alt);
        if (type == 'F') {
            for (int64_t i = 0; i < S(body)->len; i++) S(body)->s[i] = (char)toupper((unsigned char)S(body)->s[i]);
        }
    } else if (type == 'n') {
        body = format_float(a, 'g', prec, sp->alt);
    } else return raise(ValueError, "Unknown format code '%c' for object of type 'float'", type);
    const char *s = S(body)->s;
    Buf b = {0};
    if (sp->grouping) {
        const char *dot = s;
        while (*dot && isdigit((unsigned char)*dot)) dot++;
        group_digits(&b, s, dot - s, sp->grouping, 3);
        buf_adds(&b, dot);
    } else buf_adds(&b, s);
    const char *sign = neg ? "-" : sp->sign == '+' ? "+" : sp->sign == ' ' ? " " : "";
    Obj *r = pad(sp, sign, "", b.s ? b.s : "", b.len, '>');
    buf_free(&b);
    return r;
}

static Obj *format_str(Obj *v, Spec *sp) {
    if (sp->type && sp->type != 's') return raise(ValueError, "Unknown format code '%c' for object of type 'str'", sp->type);
    if (sp->sign) return raise(ValueError, "Sign not allowed in string format specifier");
    if (sp->align == '=') return raise(ValueError, "'=' alignment not allowed in string format specifier");
    StrObj *s = S(v);
    int64_t len = s->len;
    if (sp->prec >= 0 && sp->prec < s->clen) len = str_cp_offset(v, sp->prec);
    return pad(sp, "", "", s->s, len, '<');
}

Obj *format_builtin(Obj *o, Obj *spec);

Obj *format_obj(Obj *o, Obj *spec) {
    if (!IS(spec, str)) return raise(TypeError, "format spec must be a str");
    if (LAYOUT(o) == L_INSTANCE || is_subinst(o)) {
        int found;
        Obj *r = call_special(o, N(__format__), 1, &spec, &found);
        if (found) {
            if (r && !IS(r, str)) return raise(TypeError, "__format__ must return a str, not %s", type_name(r));
            return r;
        }
    }
    return format_builtin(o, spec);
}

Obj *format_builtin(Obj *o, Obj *spec) {
    if (!S(spec)->len) return str(o);
    Spec sp;
    if (parse_spec(spec, &sp)) return NULL;
    switch (LAYOUT(o)) {
    case L_BOOL:
        if (!sp.type) return format_str(o == True ? intern("True") : intern("False"), &sp);
        return format_int(new_int(o == True), &sp);
    case L_INT: return format_int(o, &sp);
    case L_FLOAT:
        if (sp.type && strchr("dxXobc", sp.type))
            return raise(ValueError, "Unknown format code '%c' for object of type 'float'", sp.type);
        return format_float_spec(((FloatObj *)o)->v, &sp);
    case L_STR: return format_str(o, &sp);
    default: {
        Obj *s = str(o);
        if (!s) return NULL;
        if (sp.type) return raise(TypeError, "unsupported format string passed to %s.__format__", type_name(o));
        return format_str(s, &sp);
    }
    }
}

Obj *format_spec(Obj *o, Obj *spec) { return format_obj(o, spec); }

// --- printf-style formatting: "%d" % x ---

Obj *str_mod(Obj *fmtobj, Obj *args) {
    const char *f = S(fmtobj)->s;
    int64_t n = S(fmtobj)->len;
    Obj **items;
    int64_t nitems, ai = 0;
    Obj *mapping = NULL;
    if (IS(args, tuple)) {
        items = T(args)->items;
        nitems = T(args)->n;
    } else {
        items = &args;
        nitems = 1;
        if (IS(args, dict) || (LAYOUT(args) == L_INSTANCE && type_lookup(TYPE(args), N(__getitem__)) &&
                               !IS(args, tuple)))
            mapping = args;
    }
    Buf b = {0};
    for (int64_t i = 0; i < n; i++) {
        if (f[i] != '%') {
            buf_addc(&b, f[i]);
            continue;
        }
        i++;
        if (i >= n) {
            buf_free(&b);
            return raise(ValueError, "incomplete format");
        }
        if (f[i] == '%') {
            buf_addc(&b, '%');
            continue;
        }
        Obj *arg = NULL;
        if (f[i] == '(') {
            int64_t j = i + 1, depth = 1;
            while (j < n && depth) {
                if (f[j] == '(') depth++;
                else if (f[j] == ')') depth--;
                j++;
            }
            if (!mapping) {
                buf_free(&b);
                return raise(TypeError, "format requires a mapping");
            }
            Obj *key = new_str(f + i + 1, j - i - 2);
            arg = getitem(mapping, key);
            if (!arg) {
                buf_free(&b);
                return NULL;
            }
            i = j;
        }
        Spec sp;
        memset(&sp, 0, sizeof sp);
        sp.width = -1;
        sp.prec = -1;
        sp.fill[0] = ' ';
        sp.filllen = 1;
        sp.align = '>';
        while (i < n && strchr("-+ #0", f[i])) {
            if (f[i] == '-') sp.align = '<';
            else if (f[i] == '+') sp.sign = '+';
            else if (f[i] == ' ') { if (!sp.sign) sp.sign = ' '; }
            else if (f[i] == '#') sp.alt = 1;
            else if (f[i] == '0') sp.zero = 1;
            i++;
        }
        if (i < n && f[i] == '*') {
            if (ai >= nitems) goto notenough;
            int err = 0;
            sp.width = (int)index_of(items[ai++], &err);
            if (err) { buf_free(&b); return NULL; }
            if (sp.width < 0) {
                sp.align = '<';
                sp.width = -sp.width;
            }
            i++;
        } else if (i < n && isdigit((unsigned char)f[i])) {
            sp.width = 0;
            while (i < n && isdigit((unsigned char)f[i])) sp.width = sp.width * 10 + (f[i++] - '0');
        }
        if (i < n && f[i] == '.') {
            i++;
            sp.prec = 0;
            if (i < n && f[i] == '*') {
                if (ai >= nitems) goto notenough;
                int err = 0;
                sp.prec = (int)index_of(items[ai++], &err);
                if (err) { buf_free(&b); return NULL; }
                i++;
            } else
                while (i < n && isdigit((unsigned char)f[i])) sp.prec = sp.prec * 10 + (f[i++] - '0');
        }
        while (i < n && strchr("hlL", f[i])) i++;
        if (i >= n) {
            buf_free(&b);
            return raise(ValueError, "incomplete format");
        }
        char c = f[i];
        if (!arg) {
            if (ai >= nitems) goto notenough;
            arg = items[ai++];
        }
        if (sp.zero && sp.align == '>' && strchr("diouxXeEfFgG", c)) {
            sp.align = '=';
            sp.fill[0] = '0';
        }
        Obj *piece;
        switch (c) {
        case 's': case 'r': case 'a': {
            Obj *s = c == 's' ? str(arg) : c == 'r' ? repr(arg) : ascii_repr(arg);
            if (!s) { buf_free(&b); return NULL; }
            sp.type = 0;
            if (sp.align == '=') sp.align = '>';
            sp.fill[0] = ' ';
            piece = format_str(s, &sp);
            break;
        }
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
            Obj *iv = arg;
            if (IS(arg, float)) iv = int_from_double(trunc(((FloatObj *)arg)->v));
            else if (!is_int(arg)) {
                buf_free(&b);
                return raise(TypeError, "%%%c format: %s is required, not %s", c, c == 'x' || c == 'X' || c == 'o' ? "an integer" : "a real number", type_name(arg));
            }
            if (IS(iv, bool)) iv = new_int(iv == True);
            sp.type = c == 'i' || c == 'u' ? 'd' : c;
            int prec = sp.prec;
            sp.prec = -1;
            piece = format_int(iv, &sp);
            if (piece && prec > 0) {
                // a precision is a minimum number of digits
                Obj *digits = int_repr(int_sign(iv) < 0 ? int_neg(iv) : iv, 10);
                if (S(digits)->len < prec && sp.type == 'd') {
                    Buf z = {0};
                    if (int_sign(iv) < 0) buf_addc(&z, '-');
                    for (int64_t k = S(digits)->len; k < prec; k++) buf_addc(&z, '0');
                    buf_addobj(&z, digits);
                    Obj *zs = buf_str(&z);
                    Spec s2 = sp;
                    s2.type = 0;
                    piece = format_str(zs, &s2);
                }
            }
            break;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': {
            double d;
            if (IS(arg, float)) d = ((FloatObj *)arg)->v;
            else if (is_int(arg)) {
                int of;
                d = int_to_double(IS(arg, bool) ? new_int(arg == True) : arg, &of);
            } else {
                buf_free(&b);
                return raise(TypeError, "must be real number, not %s", type_name(arg));
            }
            sp.type = c;
            if (sp.prec < 0) sp.prec = 6;
            piece = format_float_spec(d, &sp);
            break;
        }
        case 'c': {
            if (IS(arg, str)) piece = arg;
            else {
                int err = 0;
                int64_t cp = index_of(arg, &err);
                if (err) { buf_free(&b); return NULL; }
                char u[4];
                int un;
                utf8_encode((uint32_t)cp, u, &un);
                piece = new_str(u, un);
            }
            break;
        }
        default:
            buf_free(&b);
            return raise(ValueError, "unsupported format character '%c' (0x%x) at index %ld", c, c, (long)i);
        }
        if (!piece) {
            buf_free(&b);
            return NULL;
        }
        buf_addobj(&b, piece);
    }
    if (!mapping && ai < nitems && IS(args, tuple)) {
        buf_free(&b);
        return raise(TypeError, "not all arguments converted during string formatting");
    }
    if (!mapping && ai < nitems && !IS(args, tuple) && nitems == 1 && ai == 0) {
        buf_free(&b);
        return raise(TypeError, "not all arguments converted during string formatting");
    }
    return buf_str(&b);
notenough:
    buf_free(&b);
    return raise(TypeError, "not enough arguments for format string");
}

// --- str.format ---

static Obj *field_value(const char *name, int64_t len, int argc, Obj **argv, Obj *kwnames, int *auto_idx) {
    // first part: an index or a keyword, then .attr and [key] parts
    int64_t i = 0;
    while (i < len && name[i] != '.' && name[i] != '[') i++;
    Obj *v;
    if (i == 0) {
        if (*auto_idx < 0) return raise(ValueError, "cannot switch from manual field specification to automatic field numbering");
        int k = (*auto_idx)++;
        if (k >= argc) return raise(IndexError, "Replacement index %d out of range for positional args tuple", k);
        v = argv[k];
    } else if (isdigit((unsigned char)name[0])) {
        if (*auto_idx > 0) return raise(ValueError, "cannot switch from automatic field numbering to manual field specification");
        *auto_idx = -1;
        int k = atoi(name);
        if (k >= argc) return raise(IndexError, "Replacement index %d out of range for positional args tuple", k);
        v = argv[k];
    } else {
        Obj *key = new_str(name, i);
        v = NULL;
        int nkw = kwnames ? (int)T(kwnames)->n : 0;
        for (int k = 0; k < nkw; k++)
            if (str_eq(T(kwnames)->items[k], key)) v = argv[argc + k];
        if (!v) return raise_obj(new_exception(KeyError, key));
    }
    while (i < len) {
        if (name[i] == '.') {
            int64_t j = ++i;
            while (j < len && name[j] != '.' && name[j] != '[') j++;
            v = getattr(v, intern_str(new_str(name + i, j - i)));
            if (!v) return NULL;
            i = j;
        } else if (name[i] == '[') {
            int64_t j = ++i;
            while (j < len && name[j] != ']') j++;
            Obj *key;
            int digits = j > i;
            for (int64_t k = i; k < j; k++)
                if (!isdigit((unsigned char)name[k])) digits = 0;
            if (digits) key = int_parse(name + i, j - i, 10);
            else key = new_str(name + i, j - i);
            v = getitem(v, key);
            if (!v) return NULL;
            i = j + 1;
        } else break;
    }
    return v;
}

static Obj *do_format(Obj *fmt, int argc, Obj **argv, Obj *kwnames, int *auto_idx, int depth) {
    if (depth > 2) return raise(ValueError, "Max string recursion exceeded");
    const char *f = S(fmt)->s;
    int64_t n = S(fmt)->len;
    Buf b = {0};
    for (int64_t i = 0; i < n; i++) {
        char c = f[i];
        if (c == '}') {
            if (i + 1 < n && f[i + 1] == '}') {
                buf_addc(&b, '}');
                i++;
                continue;
            }
            buf_free(&b);
            return raise(ValueError, "Single '}' encountered in format string");
        }
        if (c != '{') {
            buf_addc(&b, c);
            continue;
        }
        if (i + 1 < n && f[i + 1] == '{') {
            buf_addc(&b, '{');
            i++;
            continue;
        }
        // the field, up to the matching '}'
        int64_t j = i + 1, d = 1;
        while (j < n && d) {
            if (f[j] == '{') d++;
            else if (f[j] == '}') d--;
            if (d) j++;
        }
        if (j >= n) {
            buf_free(&b);
            return raise(ValueError, "Single '{' encountered in format string");
        }
        const char *field = f + i + 1;
        int64_t flen = j - i - 1;
        int64_t name_end = 0;
        int br = 0;
        while (name_end < flen) {
            char x = field[name_end];
            if (x == '[') br = 1;
            else if (x == ']') br = 0;
            else if (!br && (x == '!' || x == ':')) break;
            name_end++;
        }
        Obj *v = field_value(field, name_end, argc, argv, kwnames, auto_idx);
        if (!v) {
            buf_free(&b);
            return NULL;
        }
        int64_t k = name_end;
        if (k < flen && field[k] == '!') {
            char conv = k + 1 < flen ? field[k + 1] : 0;
            if (conv == 'r') v = repr(v);
            else if (conv == 's') v = str(v);
            else if (conv == 'a') v = ascii_repr(v);
            else {
                buf_free(&b);
                return raise(ValueError, "Unknown conversion specifier %c", conv ? conv : '?');
            }
            if (!v) {
                buf_free(&b);
                return NULL;
            }
            k += 2;
        }
        Obj *spec = intern("");
        if (k < flen && field[k] == ':') {
            spec = new_str(field + k + 1, flen - k - 1);
            if (strchr(S(spec)->s, '{')) {
                spec = do_format(spec, argc, argv, kwnames, auto_idx, depth + 1);
                if (!spec) {
                    buf_free(&b);
                    return NULL;
                }
            }
        }
        Obj *r = format_obj(v, spec);
        if (!r) {
            buf_free(&b);
            return NULL;
        }
        buf_addobj(&b, r);
        i = j;
    }
    return buf_str(&b);
}

Obj *str_format(Obj *fmt, int argc, Obj **argv, Obj *kwnames) {
    int auto_idx = 0;
    return do_format(fmt, argc, argv, kwnames, &auto_idx, 0);
}
