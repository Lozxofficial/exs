// String and Symbol. Strings are byte buffers; methods that count characters
// read them as UTF-8.
#include "ruby.h"

#define NARGS VALUE self, int argc, VALUE *argv, VALUE blk
#define UNUSED (void)argc, (void)argv, (void)blk

// RBasic.aux of a string: 0 unknown, 1 ASCII only, 2 has multibyte characters
static inline void str_modified(VALUE s) { RBASIC(s)->aux = 0; }

static bool is_ascii(VALUE s) {
    if (RBASIC(s)->aux == 1) return true;
    if (RBASIC(s)->aux == 2) return false;
    const unsigned char *p = (const unsigned char *)RSTR(s)->ptr;
    for (long i = 0; i < RSTR(s)->len; i++)
        if (p[i] >= 0x80) {
            RBASIC(s)->aux = 2;
            return false;
        }
    RBASIC(s)->aux = 1;
    return true;
}

static void str_reserve(VALUE s, long cap) {
    RString *r = RSTR(s);
    if (cap + 1 > r->cap) {
        long nc = r->cap ? r->cap : 16;
        while (nc < cap + 1) nc *= 2;
        r->ptr = xrealloc(r->ptr, nc);
        r->cap = nc;
    }
}

VALUE str_buf(long cap) {
    VALUE s = obj_alloc(T_STRING, cString);
    RSTR(s)->ptr = xmalloc(cap + 1);
    RSTR(s)->cap = cap + 1;
    RSTR(s)->ptr[0] = 0;
    return s;
}

VALUE str_new(const char *p, long n) {
    // copy first: p may point into another object that only this call keeps
    // alive, and allocating the String can collect it
    char *buf = xmalloc(n + 1);
    if (n) memcpy(buf, p, n);
    buf[n] = 0;
    VALUE s = obj_alloc(T_STRING, cString);
    RSTR(s)->ptr = buf;
    RSTR(s)->cap = n + 1;
    RSTR(s)->len = n;
    return s;
}

VALUE str_cstr(const char *s) { return str_new(s, strlen(s)); }

VALUE str_fmt(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < (int)sizeof buf) return str_new(buf, n);
    char *big = xmalloc(n + 1);
    va_start(ap, fmt);
    vsnprintf(big, n + 1, fmt, ap);
    va_end(ap);
    VALUE s = str_new(big, n);
    free(big);
    return s;
}

void str_cat(VALUE s, const char *p, long n) {
    str_reserve(s, RSTR(s)->len + n);
    memmove(RSTR(s)->ptr + RSTR(s)->len, p, n);
    RSTR(s)->len += n;
    RSTR(s)->ptr[RSTR(s)->len] = 0;
    str_modified(s);
}

void str_cats(VALUE s, const char *p) { str_cat(s, p, strlen(p)); }
void str_append(VALUE s, VALUE t) {
    long n = RSTR(t)->len;
    str_reserve(s, RSTR(s)->len + n);
    memcpy(RSTR(s)->ptr + RSTR(s)->len, RSTR(t)->ptr, n);
    RSTR(s)->len += n;
    RSTR(s)->ptr[RSTR(s)->len] = 0;
    str_modified(s);
}

VALUE str_dup(VALUE s) {
    VALUE d = str_new(RSTR(s)->ptr, RSTR(s)->len);
    return d;
}

char *str_cz(VALUE s) {
    if (!RSTR(s)->ptr) str_reserve(s, 0), RSTR(s)->ptr[0] = 0;
    return RSTR(s)->ptr;
}

uint64_t str_hash(VALUE s) {
    uint64_t h = 1469598103934665603ULL;
    const unsigned char *p = (const unsigned char *)RSTR(s)->ptr;
    for (long i = 0; i < RSTR(s)->len; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

bool str_eq(VALUE a, VALUE b) {
    return RSTR(a)->len == RSTR(b)->len && !memcmp(RSTR(a)->ptr, RSTR(b)->ptr, RSTR(a)->len);
}

static void set_str(VALUE s, const char *p, long n) {
    char *np = xmalloc(n + 1);
    memcpy(np, p, n);
    np[n] = 0;
    free(RSTR(s)->ptr);
    RSTR(s)->ptr = np;
    RSTR(s)->len = n;
    RSTR(s)->cap = n + 1;
    str_modified(s);
}

static void replace_with(VALUE s, VALUE t) {
    if (s == t) return;
    set_str(s, RSTR(t)->ptr, RSTR(t)->len);
}

// --- UTF-8 ---
static inline int u8len(unsigned char c) {
    if (c < 0x80) return 1;
    if (c >= 0xF0) return 4;
    if (c >= 0xE0) return 3;
    if (c >= 0xC0) return 2;
    return 1;
}

long utf8_len(const char *p, long n) {
    long c = 0;
    for (long i = 0; i < n; c++) {
        int k = u8len((unsigned char)p[i]);
        i += k;
    }
    return c;
}

long utf8_offset(const char *p, long n, long ci) {
    long i = 0;
    while (ci > 0 && i < n) {
        i += u8len((unsigned char)p[i]);
        ci--;
    }
    if (ci > 0) return -1;
    return i > n ? n : i;
}

static long str_clen(VALUE s) { return is_ascii(s) ? RSTR(s)->len : utf8_len(RSTR(s)->ptr, RSTR(s)->len); }

// byte offset of character ci (0 <= ci <= clen)
static long coff(VALUE s, long ci) {
    if (is_ascii(s)) return ci;
    return utf8_offset(RSTR(s)->ptr, RSTR(s)->len, ci);
}

// a substring by characters; Qnil if out of range
static VALUE substr(VALUE s, long beg, long len) {
    long clen = str_clen(s);
    if (beg < 0) beg += clen;
    if (beg < 0 || beg > clen || len < 0) return Qnil;
    if (beg + len > clen) len = clen - beg;
    long b = coff(s, beg), e = coff(s, beg + len);
    VALUE r = str_new(RSTR(s)->ptr + b, e - b);
    return r;
}

VALUE obj_to_s(VALUE v) {
    if (STRING_P(v)) return v;
    if (FIXNUM_P(v)) return num_to_s(v, 10);
    if (SYMBOL_P(v)) return str_new(id_name(SYM2ID(v)), id_len(SYM2ID(v)));
    if (v == Qnil) return str_new("", 0);
    return funcall(v, id_to_s, 0);
}

VALUE obj_inspect(VALUE v) {
    if (STRING_P(v) && class_of(v) == cString) return str_inspect(v);
    if (FIXNUM_P(v)) return num_to_s(v, 10);
    if (SYMBOL_P(v)) return sym_inspect(SYM2ID(v));
    if (v == Qnil) return str_cstr("nil");
    if (v == Qtrue) return str_cstr("true");
    if (v == Qfalse) return str_cstr("false");
    VALUE r = funcall(v, id_inspect, 0);
    if (r != Qundef && !STRING_P(r)) r = obj_to_s(r);
    return r;
}

VALUE to_str(VALUE v) {
    if (STRING_P(v)) return v;
    if (HEAP_P(v) && respond_to(v, id_to_str, true)) return funcall(v, id_to_str, 0);
    if (v == Qnil) return rb_raise(cTypeError, "no implicit conversion of nil into String");
    if (FIXNUM_P(v) || BIGNUM_P(v)) return rb_raise(cTypeError, "no implicit conversion of Integer into String");
    return rb_raise(cTypeError, "no implicit conversion of %s into String", obj_cname(v));
}

static void inspect_into(VALUE out, const char *p, long n, char q) {
    str_cat(out, &q, 1);
    for (long i = 0; i < n; i++) {
        unsigned char c = p[i];
        switch (c) {
        case '"': str_cats(out, q == '"' ? "\\\"" : "\""); break;
        case '\\': str_cats(out, "\\\\"); break;
        case '\n': str_cats(out, "\\n"); break;
        case '\t': str_cats(out, "\\t"); break;
        case '\r': str_cats(out, "\\r"); break;
        case 27: str_cats(out, "\\e"); break;
        case 0: str_cats(out, "\\0"); break;
        case 7: str_cats(out, "\\a"); break;
        case 8: str_cats(out, "\\b"); break;
        case 11: str_cats(out, "\\v"); break;
        case 12: str_cats(out, "\\f"); break;
        case '#':
            if (i + 1 < n && (p[i + 1] == '{' || p[i + 1] == '$' || p[i + 1] == '@')) str_cats(out, "\\#");
            else str_cat(out, "#", 1);
            break;
        default:
            if (c < 0x20 || c == 0x7f) {
                char buf[8];
                snprintf(buf, sizeof buf, "\\x%02X", c);
                str_cats(out, buf);
            } else str_cat(out, (const char *)&c, 1);
        }
    }
    str_cat(out, &q, 1);
}

VALUE str_inspect(VALUE s) {
    VALUE out = str_buf(RSTR(s)->len + 2);
    inspect_into(out, RSTR(s)->ptr, RSTR(s)->len, '"');
    return out;
}

bool sym_has_name_chars(const char *s, long n) {
    if (n == 0) return false;
    static const char *ops[] = {"[]=", "[]", "<=>", "===", "==", "=~", "!=", "!~", "**", "+@", "-@", "<<", ">>", "<=",
                                ">=", "+", "-", "*", "/", "%", "<", ">", "!", "&", "|", "^", "~", 0};
    for (int i = 0; ops[i]; i++)
        if ((long)strlen(ops[i]) == n && !memcmp(ops[i], s, n)) return true;
    long i = 0;
    if (s[0] == '@') {
        i = 1;
        if (n > 1 && s[1] == '@') i = 2;
    } else if (s[0] == '$') i = 1;
    if (i >= n) return false;
    if (!(isalpha((unsigned char)s[i]) || s[i] == '_' || (unsigned char)s[i] >= 0x80)) return false;
    for (; i < n; i++) {
        unsigned char c = s[i];
        if (isalnum(c) || c == '_' || c >= 0x80) continue;
        if (i == n - 1 && (c == '?' || c == '!' || c == '=') && s[0] != '@' && s[0] != '$') continue;
        return false;
    }
    return true;
}

VALUE sym_inspect(ID id) {
    const char *s = id_name(id);
    long n = id_len(id);
    VALUE out = str_new(":", 1);
    if (sym_has_name_chars(s, n)) str_cat(out, s, n);
    else inspect_into(out, s, n, '"');
    return out;
}

// --- sprintf ---
static void pad_into(VALUE out, const char *s, long n, int width, bool left, char padc) {
    long clen = utf8_len(s, n);
    if (!left && padc == '0' && (s[0] == '-' || s[0] == '+' || s[0] == ' ') && width > clen) {
        str_cat(out, s, 1);
        for (long i = clen; i < width; i++) str_cat(out, "0", 1);
        str_cat(out, s + 1, n - 1);
        return;
    }
    if (!left)
        for (long i = clen; i < width; i++) str_cat(out, &padc, 1);
    str_cat(out, s, n);
    if (left)
        for (long i = clen; i < width; i++) str_cat(out, " ", 1);
}

VALUE str_format(int argc, VALUE *argv) {
    if (argc < 1) return rb_raise(cArgumentError, "too few arguments");
    VALUE fs = to_str(argv[0]);
    CK(fs);
    const char *f = RSTR(fs)->ptr;
    long fn = RSTR(fs)->len;
    VALUE out = str_buf(fn + 16);
    int ai = 1;
    VALUE hash = argc > 1 && HASH_P(argv[argc - 1]) ? argv[argc - 1] : Qnil;
    for (long i = 0; i < fn; i++) {
        if (f[i] != '%') {
            str_cat(out, f + i, 1);
            continue;
        }
        i++;
        if (i >= fn) break;
        if (f[i] == '%') {
            str_cat(out, "%", 1);
            continue;
        }
        bool left = false, plus = false, space = false, zero = false, alt = false;
        int width = 0, prec = -1;
        VALUE arg = Qundef;
        for (;; i++) {
            if (f[i] == '-') left = true;
            else if (f[i] == '+') plus = true;
            else if (f[i] == ' ') space = true;
            else if (f[i] == '0') zero = true;
            else if (f[i] == '#') alt = true;
            else break;
        }
        if (f[i] == '<' || f[i] == '{') {
            char close = f[i] == '<' ? '>' : '}';
            long s = ++i;
            while (i < fn && f[i] != close) i++;
            if (hash == Qnil) return rb_raise(cArgumentError, "one hash required");
            VALUE key = ID2SYM(intern2(f + s, i - s));
            if (!hash_lookup(hash, key, &arg)) return rb_raise(cKeyError, "key<%.*s> not found", (int)(i - s), f + s);
            if (close == '}') {
                VALUE str = obj_to_s(arg);
                CK(str);
                str_append(out, str);
                continue;
            }
            i++;
            for (;; i++) {
                if (f[i] == '-') left = true;
                else if (f[i] == '+') plus = true;
                else if (f[i] == ' ') space = true;
                else if (f[i] == '0') zero = true;
                else break;
            }
        }
        if (f[i] == '*') {
            width = (int)FIX2LONG(argv[ai++]);
            if (width < 0) left = true, width = -width;
            i++;
        } else
            while (i < fn && isdigit((unsigned char)f[i])) width = width * 10 + f[i++] - '0';
        if (f[i] == '.') {
            i++;
            prec = 0;
            if (f[i] == '*') {
                prec = (int)FIX2LONG(argv[ai++]);
                i++;
            } else
                while (i < fn && isdigit((unsigned char)f[i])) prec = prec * 10 + f[i++] - '0';
        }
        char conv = f[i];
        if (arg == Qundef) {
            if (ai >= argc) return rb_raise(cArgumentError, "too few arguments");
            arg = argv[ai++];
        }
        char padc = zero && !left ? '0' : ' ';
        char buf[512];
        switch (conv) {
        case 'd': case 'i': case 'u': {
            VALUE n = arg;
            if (FLOAT_P(n)) n = dbl_to_int(floor(FLOATV(n)));
            else if (STRING_P(n)) n = funcall(n, id_to_i, 0);
            else if (n == Qnil) return rb_raise(cTypeError, "can't convert nil into Integer");
            CK(n);
            if (!INTEGER_P(n)) return rb_raise(cTypeError, "can't convert %s into Integer", obj_cname(n));
            VALUE s = num_to_s(n, 10);
            const char *p = str_cz(s);
            long len = RSTR(s)->len;
            char tmp[600];
            long tn = 0;
            bool neg = p[0] == '-';
            if (neg) tmp[tn++] = '-', p++, len--;
            else if (plus) tmp[tn++] = '+';
            else if (space) tmp[tn++] = ' ';
            if (prec >= 0)
                for (long k = len; k < prec; k++) tmp[tn++] = '0';
            if (len > 500) {
                VALUE big = str_new(tmp, tn);
                str_cat(big, p, len);
                pad_into(out, RSTR(big)->ptr, RSTR(big)->len, width, left, prec >= 0 ? ' ' : padc);
                break;
            }
            memcpy(tmp + tn, p, len);
            tn += len;
            pad_into(out, tmp, tn, width, left, prec >= 0 ? ' ' : padc);
            break;
        }
        case 'f': case 'e': case 'E': case 'g': case 'G': case 'a': {
            double d;
            if (!num_coerce_dbl(arg, &d)) {
                if (STRING_P(arg)) d = strtod(str_cz(arg), 0);
                else return rb_raise(cTypeError, "can't convert %s into Float", obj_cname(arg));
            }
            char fmt[16];
            int k = 0;
            fmt[k++] = '%';
            if (plus) fmt[k++] = '+';
            if (space) fmt[k++] = ' ';
            if (alt) fmt[k++] = '#';
            fmt[k++] = '.';
            fmt[k++] = '*';
            fmt[k++] = conv;
            fmt[k] = 0;
            if (isinf(d) || isnan(d)) {
                const char *t = isnan(d) ? "NaN" : d < 0 ? "-Inf" : plus ? "+Inf" : "Inf";
                pad_into(out, t, strlen(t), width, left, ' ');
                break;
            }
            int n = snprintf(buf, sizeof buf, fmt, prec < 0 ? 6 : prec, d);
            pad_into(out, buf, n, width, left, padc);
            break;
        }
        case 'x': case 'X': case 'o': case 'b': case 'B': {
            VALUE n = arg;
            if (FLOAT_P(n)) n = dbl_to_int(FLOATV(n));
            if (!INTEGER_P(n)) return rb_raise(cTypeError, "can't convert %s into Integer", obj_cname(n));
            int base = conv == 'o' ? 8 : (conv == 'b' || conv == 'B') ? 2 : 16;
            VALUE s = num_to_s(n, base);
            char *p = str_cz(s);
            if (conv == 'X')
                for (char *q = p; *q; q++) *q = toupper((unsigned char)*q);
            VALUE t = str_new("", 0);
            bool neg = *p == '-';
            if (neg) str_cat(t, "-", 1), p++;
            else if (plus) str_cat(t, "+", 1);
            if (alt) str_cats(t, conv == 'x' ? "0x" : conv == 'X' ? "0X" : conv == 'o' ? "0" : conv == 'b' ? "0b" : "0B");
            if (prec >= 0)
                for (long k = strlen(p); k < prec; k++) str_cat(t, "0", 1);
            str_cats(t, p);
            pad_into(out, RSTR(t)->ptr, RSTR(t)->len, width, left, prec >= 0 ? ' ' : padc);
            break;
        }
        case 's': case 'p': {
            VALUE s = conv == 's' ? obj_to_s(arg) : obj_inspect(arg);
            CK(s);
            long n = RSTR(s)->len;
            if (prec >= 0) {
                long b = utf8_offset(RSTR(s)->ptr, n, prec);
                if (b >= 0 && b < n) n = b;
            }
            pad_into(out, RSTR(s)->ptr, n, width, left, ' ');
            break;
        }
        case 'c': {
            VALUE s = STRING_P(arg) ? substr(arg, 0, 1) : funcall(arg, intern("chr"), 0);
            CK(s);
            pad_into(out, RSTR(s)->ptr, RSTR(s)->len, width, left, ' ');
            break;
        }
        default: return rb_raise(cArgumentError, "malformed format string - %%%c", conv);
        }
    }
    return out;
}

// --- String methods ---
static VALUE frozen_check(VALUE s) {
    if (RBASIC(s)->flags & FL_FROZEN) return rb_raise(cFrozenError, "can't modify frozen String: %s", str_cz(str_inspect(s)));
    return Qnil;
}
#define MODIFY(s) CK(frozen_check(s))

static VALUE s_new(NARGS) {
    (void)blk;
    VALUE s = str_new("", 0);
    RBASIC(s)->klass = self;
    if (argc && STRING_P(argv[0])) replace_with(s, argv[0]);
    return s;
}

static VALUE s_initialize(NARGS) {
    (void)blk;
    if (argc && STRING_P(argv[0])) replace_with(self, argv[0]);
    return Qnil;
}

static VALUE s_plus(NARGS) {
    UNUSED;
    VALUE t = to_str(argv[0]);
    CK(t);
    VALUE r = str_buf(RSTR(self)->len + RSTR(t)->len);
    str_append(r, self);
    str_append(r, t);
    return r;
}

static VALUE s_mul(NARGS) {
    UNUSED;
    long n;
    if (!to_long(argv[0], &n)) return Qundef;
    if (n < 0) return rb_raise(cArgumentError, "negative argument");
    VALUE r = str_buf(RSTR(self)->len * n);
    for (long i = 0; i < n; i++) str_append(r, self);
    return r;
}

static VALUE s_mod(NARGS) {
    UNUSED;
    VALUE args = ARRAY_P(argv[0]) ? argv[0] : ary_from(1, argv);
    long n = RARY(args)->len;
    VALUE *v = xmalloc((n + 1) * sizeof(VALUE));
    v[0] = self;
    memcpy(v + 1, RARY(args)->ptr, n * sizeof(VALUE));
    VALUE r = str_format((int)n + 1, v);
    free(v);
    return r;
}

static VALUE s_eq(NARGS) {
    UNUSED;
    VALUE o = argv[0];
    if (!STRING_P(o)) {
        if (HEAP_P(o) && respond_to(o, id_to_str, false)) return funcall(o, id_eq, 1, self);
        return Qfalse;
    }
    return BOOL(str_eq(self, o));
}

static VALUE s_cmp(NARGS) {
    UNUSED;
    VALUE o = argv[0];
    if (!STRING_P(o)) return Qnil;
    long n = RSTR(self)->len < RSTR(o)->len ? RSTR(self)->len : RSTR(o)->len;
    int c = memcmp(RSTR(self)->ptr, RSTR(o)->ptr, n);
    if (c == 0) c = (RSTR(self)->len > RSTR(o)->len) - (RSTR(self)->len < RSTR(o)->len);
    return INT2FIX(c < 0 ? -1 : c > 0);
}

static VALUE s_hash(NARGS) { UNUSED; return INT2FIX((intptr_t)(str_hash(self) >> 3)); }
static VALUE s_length(NARGS) { UNUSED; return INT2FIX(str_clen(self)); }
static VALUE s_bytesize(NARGS) { UNUSED; return INT2FIX(RSTR(self)->len); }
static VALUE s_to_s(NARGS) {
    UNUSED;
    if (class_of(self) != cString) return str_dup(self);
    return self;
}
static VALUE s_to_sym(NARGS) { UNUSED; return ID2SYM(intern2(RSTR(self)->ptr, RSTR(self)->len)); }
static VALUE s_inspect(NARGS) { UNUSED; return str_inspect(self); }
static VALUE s_empty(NARGS) { UNUSED; return BOOL(RSTR(self)->len == 0); }

static VALUE s_to_i(NARGS) {
    (void)blk;
    int base = argc ? (int)FIX2LONG(argv[0]) : 10;
    const char *p = str_cz(self);
    while (isspace((unsigned char)*p)) p++;
    const char *start = p;
    if (*p == '-' || *p == '+') p++;
    if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    if (base == 2 && p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) p += 2;
    if (base == 8 && p[0] == '0' && (p[1] == 'o' || p[1] == 'O')) p += 2;
    VALUE b = str_new(start, (start[0] == '-' || start[0] == '+') ? 1 : 0);
    for (; *p; p++) {
        int c = tolower((unsigned char)*p), d;
        if (c == '_' && p[1] && p[1] != '_') continue;
        if (isdigit(c)) d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else break;
        if (d >= base) break;
        str_cat(b, p, 1);
    }
    return big_parse(RSTR(b)->ptr, RSTR(b)->len, base);
}

static VALUE s_to_f(NARGS) {
    UNUSED;
    VALUE c = str_new("", 0);
    for (const char *p = str_cz(self); *p; p++)
        if (*p != '_') str_cat(c, p, 1);
    return flo_new(strtod(str_cz(c), 0));
}

static VALUE s_hex(NARGS) {
    UNUSED;
    VALUE b = INT2FIX(16);
    return s_to_i(self, 1, &b, Qnil);
}
static VALUE s_oct(NARGS) {
    UNUSED;
    VALUE b = INT2FIX(8);
    return s_to_i(self, 1, &b, Qnil);
}

static VALUE str_aref(VALUE self, int argc, VALUE *argv) {
    VALUE a = argv[0];
    if (argc == 2) {
        if (IS_T(a, T_REGEXP)) {
            VALUE m = reg_match_at(a, self, 0, true);
            CK(m);
            if (m == Qnil) return Qnil;
            if (SYMBOL_P(argv[1]) || STRING_P(argv[1])) return funcall(m, id_aref, 1, argv[1]);
            return match_group(m, (int)FIX2LONG(argv[1]));
        }
        long b, l;
        if (!to_long(a, &b) || !to_long(argv[1], &l)) return Qundef;
        return substr(self, b, l);
    }
    if (FIXNUM_P(a)) {
        long i = FIX2LONG(a), clen = str_clen(self);
        if (i < 0) i += clen;
        if (i < 0 || i >= clen) return Qnil;
        return substr(self, i, 1);
    }
    if (RANGE_P(a)) {
        long beg, cnt;
        if (!range_bounds(a, str_clen(self), &beg, &cnt)) return Qnil;
        return substr(self, beg, cnt);
    }
    if (STRING_P(a)) {
        if (memmem(RSTR(self)->ptr, RSTR(self)->len, RSTR(a)->ptr, RSTR(a)->len) || RSTR(a)->len == 0) return str_dup(a);
        return Qnil;
    }
    if (IS_T(a, T_REGEXP)) {
        VALUE m = reg_match_at(a, self, 0, true);
        CK(m);
        return m == Qnil ? Qnil : match_group(m, 0);
    }
    if (FLOAT_P(a)) {
        VALUE i = INT2FIX((long)FLOATV(a));
        return str_aref(self, 1, &i);
    }
    return rb_raise(cTypeError, "no implicit conversion of %s into Integer", obj_cname(a));
}

static VALUE s_aref(NARGS) { (void)blk; return str_aref(self, argc, argv); }

static void splice(VALUE s, long bb, long be, VALUE rep) {
    // replace bytes [bb, be) with rep
    long n = RSTR(s)->len, rn = RSTR(rep)->len;
    char *np = xmalloc(n - (be - bb) + rn + 1);
    memcpy(np, RSTR(s)->ptr, bb);
    memcpy(np + bb, RSTR(rep)->ptr, rn);
    memcpy(np + bb + rn, RSTR(s)->ptr + be, n - be);
    long nn = n - (be - bb) + rn;
    np[nn] = 0;
    free(RSTR(s)->ptr);
    RSTR(s)->ptr = np;
    RSTR(s)->len = nn;
    RSTR(s)->cap = nn + 1;
    str_modified(s);
}

static VALUE s_aset(NARGS) {
    (void)blk;
    MODIFY(self);
    VALUE val = to_str(argv[argc - 1]);
    CK(val);
    VALUE a = argv[0];
    long clen = str_clen(self), beg, cnt;
    if (argc == 3) {
        if (!to_long(a, &beg) || !to_long(argv[1], &cnt)) return Qundef;
        if (beg < 0) beg += clen;
        if (beg < 0 || beg > clen) return rb_raise(cIndexError, "index %ld out of string", FIX2LONG(a));
        if (beg + cnt > clen) cnt = clen - beg;
    } else if (FIXNUM_P(a)) {
        beg = FIX2LONG(a);
        if (beg < 0) beg += clen;
        if (beg < 0 || beg >= clen) return rb_raise(cIndexError, "index %ld out of string", FIX2LONG(a));
        cnt = 1;
    } else if (RANGE_P(a)) {
        if (!range_bounds(a, clen, &beg, &cnt)) return rb_raise(cRangeError, "range out of string");
    } else if (STRING_P(a)) {
        char *p = memmem(RSTR(self)->ptr, RSTR(self)->len, RSTR(a)->ptr, RSTR(a)->len);
        if (!p) return rb_raise(cIndexError, "string not matched");
        long bb = p - RSTR(self)->ptr;
        splice(self, bb, bb + RSTR(a)->len, val);
        return argv[argc - 1];
    } else if (IS_T(a, T_REGEXP)) {
        VALUE m = reg_match_at(a, self, 0, false);
        CK(m);
        if (m == Qnil) return rb_raise(cIndexError, "regexp not matched");
        splice(self, RMATCH(m)->caps[0], RMATCH(m)->caps[1], val);
        return argv[argc - 1];
    } else return rb_raise(cTypeError, "no implicit conversion into Integer");
    splice(self, coff(self, beg), coff(self, beg + cnt), val);
    return argv[argc - 1];
}

static VALUE s_slice_bang(NARGS) {
    (void)blk;
    MODIFY(self);
    VALUE r = str_aref(self, argc, argv);
    CK(r);
    if (r == Qnil) return Qnil;
    VALUE args[3] = {argv[0], argc > 1 ? argv[1] : str_new("", 0), str_new("", 0)};
    if (argc == 1) {
        args[1] = str_new("", 0);
        s_aset(self, 2, args, Qnil);
    } else s_aset(self, 3, args, Qnil);
    return r;
}

// Unicode case mapping for Latin-1, Latin Extended-A, Greek and Cyrillic
static uint32_t cp_upper(uint32_t c) {
    if (c < 128) return toupper((int)c);
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 0x20;
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c <= 0x17F && c != 0x131 && c != 0x138 && c != 0x149) {
        bool odd_lower = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
        if (odd_lower) return (c & 1) ? c : c - 1;
        return (c & 1) ? c - 1 : c;
    }
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 0x20;
    if (c >= 0x430 && c <= 0x44F) return c - 0x20;
    if (c >= 0x450 && c <= 0x45F) return c - 0x50;
    return c;
}

static uint32_t cp_lower(uint32_t c) {
    if (c < 128) return tolower((int)c);
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 0x20;
    if (c == 0x178) return 0xFF;
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x138 && c != 0x149) {
        bool odd_lower = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
        if (odd_lower) return (c & 1) ? c + 1 : c;
        return (c & 1) ? c : c + 1;
    }
    if (c >= 0x391 && c <= 0x3A9) return c + 0x20;
    if (c >= 0x410 && c <= 0x42F) return c + 0x20;
    if (c >= 0x400 && c <= 0x40F) return c + 0x50;
    return c;
}

static void put_cp(VALUE s, uint32_t cp) {
    char b[4];
    int n;
    if (cp < 0x80) b[0] = cp, n = 1;
    else if (cp < 0x800) b[0] = 0xC0 | (cp >> 6), b[1] = 0x80 | (cp & 0x3F), n = 2;
    else if (cp < 0x10000) b[0] = 0xE0 | (cp >> 12), b[1] = 0x80 | ((cp >> 6) & 0x3F), b[2] = 0x80 | (cp & 0x3F), n = 3;
    else b[0] = 0xF0 | (cp >> 18), b[1] = 0x80 | ((cp >> 12) & 0x3F), b[2] = 0x80 | ((cp >> 6) & 0x3F), b[3] = 0x80 | (cp & 0x3F), n = 4;
    str_cat(s, b, n);
}

static VALUE case_map(VALUE self, int mode) {
    // 0 up, 1 down, 2 capitalize, 3 swap
    const char *p = RSTR(self)->ptr;
    long n = RSTR(self)->len;
    VALUE r = str_buf(n);
    long i = 0;
    bool first = true;
    while (i < n) {
        unsigned char c = p[i];
        uint32_t cp = c;
        long k = 1;
        if (c >= 0xC0) {
            int need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            if (i + need <= n) {
                cp = c & (0x7F >> need);
                for (int j = 1; j < need; j++) cp = (cp << 6) | (p[i + j] & 0x3F);
                k = need;
            }
        }
        if (c >= 0x80 && k == 1) {
            str_cat(r, p + i, 1);
            i++;
            first = false;
            continue;
        }
        uint32_t o;
        switch (mode) {
        case 0: o = cp_upper(cp); break;
        case 1: o = cp_lower(cp); break;
        case 2: o = first ? cp_upper(cp) : cp_lower(cp); break;
        default: o = cp_upper(cp) != cp ? cp_upper(cp) : cp_lower(cp); break;
        }
        put_cp(r, o);
        i += k;
        first = false;
    }
    return r;
}

static VALUE bang_result(VALUE self, VALUE r) {
    if (str_eq(self, r)) return Qnil;
    replace_with(self, r);
    return self;
}

static VALUE s_upcase(NARGS) { UNUSED; return case_map(self, 0); }
static VALUE s_downcase(NARGS) { UNUSED; return case_map(self, 1); }
static VALUE s_capitalize(NARGS) { UNUSED; return case_map(self, 2); }
static VALUE s_swapcase(NARGS) { UNUSED; return case_map(self, 3); }
static VALUE s_upcase_b(NARGS) { UNUSED; MODIFY(self); return bang_result(self, case_map(self, 0)); }
static VALUE s_downcase_b(NARGS) { UNUSED; MODIFY(self); return bang_result(self, case_map(self, 1)); }
static VALUE s_capitalize_b(NARGS) { UNUSED; MODIFY(self); return bang_result(self, case_map(self, 2)); }
static VALUE s_swapcase_b(NARGS) { UNUSED; MODIFY(self); return bang_result(self, case_map(self, 3)); }

static inline bool sp(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v' || c == 0; }

static VALUE strip_mode(VALUE self, int mode) {
    long b = 0, e = RSTR(self)->len;
    const char *p = RSTR(self)->ptr;
    if (mode & 1)
        while (b < e && sp(p[b])) b++;
    if (mode & 2)
        while (e > b && sp(p[e - 1])) e--;
    return str_new(p + b, e - b);
}
static VALUE s_strip(NARGS) { UNUSED; return strip_mode(self, 3); }
static VALUE s_lstrip(NARGS) { UNUSED; return strip_mode(self, 1); }
static VALUE s_rstrip(NARGS) { UNUSED; return strip_mode(self, 2); }
static VALUE s_strip_b(NARGS) { UNUSED; MODIFY(self); return bang_result(self, strip_mode(self, 3)); }
static VALUE s_lstrip_b(NARGS) { UNUSED; MODIFY(self); return bang_result(self, strip_mode(self, 1)); }
static VALUE s_rstrip_b(NARGS) { UNUSED; MODIFY(self); return bang_result(self, strip_mode(self, 2)); }

static VALUE chomp(VALUE self, int argc, VALUE *argv) {
    long n = RSTR(self)->len;
    const char *p = RSTR(self)->ptr;
    if (argc && argv[0] != Qnil) {
        VALUE t = argv[0];
        long tn = RSTR(t)->len;
        if (tn == 0) {
            while (n > 0 && (p[n - 1] == '\n')) {
                n--;
                if (n > 0 && p[n - 1] == '\r') n--;
            }
            return str_new(p, n);
        }
        if (tn <= n && !memcmp(p + n - tn, RSTR(t)->ptr, tn)) return str_new(p, n - tn);
        return str_dup(self);
    }
    if (n > 0 && p[n - 1] == '\n') {
        n--;
        if (n > 0 && p[n - 1] == '\r') n--;
    } else if (n > 0 && p[n - 1] == '\r') n--;
    return str_new(p, n);
}
static VALUE s_chomp(NARGS) { (void)blk; return chomp(self, argc, argv); }
static VALUE s_chomp_b(NARGS) { (void)blk; MODIFY(self); return bang_result(self, chomp(self, argc, argv)); }

static VALUE s_chop(NARGS) {
    UNUSED;
    long n = RSTR(self)->len;
    if (n == 0) return str_new("", 0);
    if (n >= 2 && RSTR(self)->ptr[n - 1] == '\n' && RSTR(self)->ptr[n - 2] == '\r') return str_new(RSTR(self)->ptr, n - 2);
    long cl = str_clen(self);
    return substr(self, 0, cl - 1);
}
static VALUE s_chop_b(NARGS) { MODIFY(self); return bang_result(self, s_chop(self, argc, argv, blk)); }

static VALUE s_chr(NARGS) { UNUSED; return substr(self, 0, 1); }

static VALUE s_chars(NARGS) {
    UNUSED;
    VALUE out = ary_new();
    const char *p = RSTR(self)->ptr;
    long n = RSTR(self)->len;
    for (long i = 0; i < n;) {
        int k = u8len((unsigned char)p[i]);
        if (i + k > n) k = n - i;
        ary_push(out, str_new(p + i, k));
        p = RSTR(self)->ptr;
        i += k;
    }
    return out;
}

static VALUE s_bytes(NARGS) {
    UNUSED;
    VALUE out = ary_new();
    for (long i = 0; i < RSTR(self)->len; i++) ary_push(out, INT2FIX((unsigned char)RSTR(self)->ptr[i]));
    return out;
}

static VALUE s_lines(NARGS) {
    (void)blk;
    VALUE out = ary_new();
    bool ch = false;
    if (argc && HASH_P(argv[argc - 1])) {
        VALUE v;
        if (hash_lookup(argv[argc - 1], SYM("chomp"), &v)) ch = RTEST(v);
    }
    const char *p = RSTR(self)->ptr;
    long n = RSTR(self)->len, s = 0;
    for (long i = 0; i < n; i++)
        if (p[i] == '\n') {
            ary_push(out, str_new(RSTR(self)->ptr + s, i + 1 - s - (ch ? 1 : 0)));
            s = i + 1;
        }
    if (s < n) ary_push(out, str_new(RSTR(self)->ptr + s, n - s));
    return out;
}

static VALUE s_include(NARGS) {
    UNUSED;
    VALUE t = to_str(argv[0]);
    CK(t);
    if (RSTR(t)->len == 0) return Qtrue;
    return BOOL(memmem(RSTR(self)->ptr, RSTR(self)->len, RSTR(t)->ptr, RSTR(t)->len) != 0);
}

static VALUE s_start_with(NARGS) {
    (void)blk;
    for (int i = 0; i < argc; i++) {
        if (IS_T(argv[i], T_REGEXP)) {
            VALUE m = reg_match_at(argv[i], self, 0, true);
            CK(m);
            if (m != Qnil && RMATCH(m)->caps[0] == 0) return Qtrue;
            continue;
        }
        VALUE t = to_str(argv[i]);
        CK(t);
        if (RSTR(t)->len <= RSTR(self)->len && !memcmp(RSTR(self)->ptr, RSTR(t)->ptr, RSTR(t)->len)) return Qtrue;
    }
    return Qfalse;
}

static VALUE s_end_with(NARGS) {
    (void)blk;
    for (int i = 0; i < argc; i++) {
        VALUE t = to_str(argv[i]);
        CK(t);
        long n = RSTR(self)->len, tn = RSTR(t)->len;
        if (tn <= n && !memcmp(RSTR(self)->ptr + n - tn, RSTR(t)->ptr, tn)) return Qtrue;
    }
    return Qfalse;
}

static long byte_to_char(VALUE s, long b) { return is_ascii(s) ? b : utf8_len(RSTR(s)->ptr, b); }

static VALUE s_index(NARGS) {
    (void)blk;
    long start = 0, clen = str_clen(self);
    if (argc > 1) {
        start = FIX2LONG(argv[1]);
        if (start < 0) start += clen;
        if (start < 0 || start > clen) return Qnil;
    }
    long bs = coff(self, start);
    if (IS_T(argv[0], T_REGEXP)) {
        VALUE m = reg_match_at(argv[0], self, bs, true);
        CK(m);
        return m == Qnil ? Qnil : INT2FIX(byte_to_char(self, RMATCH(m)->caps[0]));
    }
    VALUE t = to_str(argv[0]);
    CK(t);
    if (RSTR(t)->len == 0) return INT2FIX(start);
    char *p = memmem(RSTR(self)->ptr + bs, RSTR(self)->len - bs, RSTR(t)->ptr, RSTR(t)->len);
    return p ? INT2FIX(byte_to_char(self, p - RSTR(self)->ptr)) : Qnil;
}

static VALUE s_rindex(NARGS) {
    (void)blk;
    long n = RSTR(self)->len;
    long clen = str_clen(self);
    long maxc = clen;
    if (argc > 1) {
        maxc = FIX2LONG(argv[1]);
        if (maxc < 0) maxc += clen;
        if (maxc < 0) return Qnil;
        if (maxc > clen) maxc = clen;
    }
    long maxb = coff(self, maxc);
    if (IS_T(argv[0], T_REGEXP)) {
        for (long b = maxb; b >= 0; b--) {
            VALUE m = reg_match_at(argv[0], self, b, true);
            CK(m);
            if (m != Qnil && RMATCH(m)->caps[0] == b) return INT2FIX(byte_to_char(self, b));
        }
        return Qnil;
    }
    VALUE t = to_str(argv[0]);
    CK(t);
    long tn = RSTR(t)->len;
    for (long b = maxb; b >= 0; b--)
        if (b + tn <= n && !memcmp(RSTR(self)->ptr + b, RSTR(t)->ptr, tn)) return INT2FIX(byte_to_char(self, b));
    return Qnil;
}

// expands \1, \0, \&, \k<name>, \\ in a sub/gsub replacement
static void expand_repl(VALUE out, VALUE rep, VALUE m) {
    const char *p = RSTR(rep)->ptr;
    long n = RSTR(rep)->len;
    for (long i = 0; i < n; i++) {
        if (p[i] == '\\' && i + 1 < n && m != Qnil) {
            char c = p[i + 1];
            if (isdigit((unsigned char)c)) {
                VALUE g = match_group(m, c - '0');
                if (g != Qnil) str_append(out, g);
                i++;
                continue;
            }
            if (c == '&') {
                str_append(out, match_group(m, 0));
                i++;
                continue;
            }
            if (c == 'k' && i + 2 < n && p[i + 2] == '<') {
                long s = i + 3, e = s;
                while (e < n && p[e] != '>') e++;
                VALUE g = funcall(m, id_aref, 1, str_new(p + s, e - s));
                if (g != Qundef && g != Qnil) str_append(out, g);
                if (g == Qundef) unw.kind = U_NONE;
                i = e;
                continue;
            }
            if (c == '\\') {
                str_cat(out, "\\", 1);
                i++;
                continue;
            }
        }
        str_cat(out, p + i, 1);
    }
}

static VALUE sub_common(VALUE self, int argc, VALUE *argv, VALUE blk, bool global) {
    VALUE pat = argv[0];
    VALUE rep = argc > 1 ? argv[1] : Qundef;
    if (rep == Qundef && blk == Qnil) return enum_for(self, global ? "gsub" : "sub", argc, argv);
    if (rep != Qundef && !HASH_P(rep)) {
        rep = to_str(rep);
        CK(rep);
    }
    volatile VALUE src = str_dup(self);
    VALUE out = str_buf(RSTR(src)->len);
    long pos = 0, n = RSTR(src)->len;
    bool any = false;
    if (!IS_T(pat, T_REGEXP)) {
        VALUE t = to_str(pat);
        CK(t);
        long tn = RSTR(t)->len;
        while (pos <= n) {
            char *p = tn ? memmem(RSTR(src)->ptr + pos, n - pos, RSTR(t)->ptr, tn) : RSTR(src)->ptr + pos;
            if (!p) break;
            long at = p - RSTR(src)->ptr;
            str_cat(out, RSTR(src)->ptr + pos, at - pos);
            VALUE matched = str_new(RSTR(src)->ptr + at, tn);
            if (rep == Qundef) {
                VALUE r = yield1(blk, matched);
                CK(r);
                r = obj_to_s(r);
                CK(r);
                str_append(out, r);
            } else if (HASH_P(rep)) {
                VALUE r = obj_to_s(hash_aref(rep, matched));
                CK(r);
                str_append(out, r);
            } else expand_repl(out, rep, Qnil);
            any = true;
            pos = at + tn;
            if (tn == 0) {
                if (pos < n) {
                    int k = u8len((unsigned char)RSTR(src)->ptr[pos]);
                    str_cat(out, RSTR(src)->ptr + pos, k);
                    pos += k;
                } else {
                    pos++;
                }
            }
            if (!global) break;
        }
        if (pos < n) str_cat(out, RSTR(src)->ptr + pos, n - pos);
        return any ? out : Qnil;
    }
    while (pos <= n) {
        VALUE m = reg_match_at(pat, src, pos, true);
        CK(m);
        if (m == Qnil) break;
        long b = RMATCH(m)->caps[0], e = RMATCH(m)->caps[1];
        str_cat(out, RSTR(src)->ptr + pos, b - pos);
        if (rep == Qundef) {
            VALUE r = yield1(blk, match_group(m, 0));
            CK(r);
            r = obj_to_s(r);
            CK(r);
            str_append(out, r);
            last_match = m;
        } else if (HASH_P(rep)) {
            VALUE r = obj_to_s(hash_aref(rep, match_group(m, 0)));
            CK(r);
            str_append(out, r);
        } else expand_repl(out, rep, m);
        any = true;
        pos = e;
        if (e == b) {
            if (pos < n) {
                int k = u8len((unsigned char)RSTR(src)->ptr[pos]);
                str_cat(out, RSTR(src)->ptr + pos, k);
                pos += k;
            } else pos++;
        }
        if (!global) break;
    }
    if (pos < n) str_cat(out, RSTR(src)->ptr + pos, n - pos);
    return any ? out : Qnil;
}

static VALUE s_sub(NARGS) {
    VALUE r = sub_common(self, argc, argv, blk, false);
    CK(r);
    return r == Qnil ? str_dup(self) : r;
}
static VALUE s_gsub(NARGS) {
    VALUE r = sub_common(self, argc, argv, blk, true);
    CK(r);
    return r == Qnil ? str_dup(self) : r;
}
static VALUE s_sub_b(NARGS) {
    MODIFY(self);
    VALUE r = sub_common(self, argc, argv, blk, false);
    CK(r);
    if (r == Qnil) return Qnil;
    replace_with(self, r);
    return self;
}
static VALUE s_gsub_b(NARGS) {
    MODIFY(self);
    VALUE r = sub_common(self, argc, argv, blk, true);
    CK(r);
    if (r == Qnil) return Qnil;
    replace_with(self, r);
    return self;
}

static VALUE s_replace(NARGS) {
    UNUSED;
    MODIFY(self);
    VALUE t = to_str(argv[0]);
    CK(t);
    replace_with(self, t);
    return self;
}

static VALUE s_reverse(NARGS) {
    UNUSED;
    long n = RSTR(self)->len;
    VALUE r = str_buf(n);
    const char *p = RSTR(self)->ptr;
    char *q = RSTR(r)->ptr;
    for (long i = 0; i < n;) {
        int k = u8len((unsigned char)p[i]);
        if (i + k > n) k = n - i;
        memcpy(q + n - i - k, p + i, k);
        i += k;
    }
    RSTR(r)->len = n;
    q[n] = 0;
    return r;
}
static VALUE s_reverse_b(NARGS) {
    MODIFY(self);
    replace_with(self, s_reverse(self, argc, argv, blk));
    return self;
}

static VALUE justify(VALUE self, int argc, VALUE *argv, int mode) {
    long w;
    if (!to_long(argv[0], &w)) return Qundef;
    VALUE pad = argc > 1 ? argv[1] : str_new(" ", 1);
    if (RSTR(pad)->len == 0) return rb_raise(cArgumentError, "zero width padding");
    long cl = str_clen(self);
    if (w <= cl) return str_dup(self);
    long total = w - cl, left = mode == 0 ? 0 : mode == 1 ? total : total / 2, right = total - left;
    long pl = str_clen(pad);
    VALUE r = str_new("", 0);
    for (long i = 0; i < left; i++) {
        VALUE c = substr(pad, i % pl, 1);
        str_append(r, c);
    }
    str_append(r, self);
    for (long i = 0; i < right; i++) {
        VALUE c = substr(pad, i % pl, 1);
        str_append(r, c);
    }
    return r;
}
static VALUE s_ljust(NARGS) { (void)blk; return justify(self, argc, argv, 0); }
static VALUE s_rjust(NARGS) { (void)blk; return justify(self, argc, argv, 1); }
static VALUE s_center(NARGS) { (void)blk; return justify(self, argc, argv, 2); }

// character sets for tr, delete, count, squeeze: "a-z", "^abc"
static void make_set(VALUE spec, bool set[256], bool *neg) {
    memset(set, 0, 256);
    const unsigned char *p = (const unsigned char *)RSTR(spec)->ptr;
    long n = RSTR(spec)->len, i = 0;
    *neg = false;
    if (n > 1 && p[0] == '^') *neg = true, i = 1;
    for (; i < n; i++) {
        unsigned char c = p[i];
        if (c == '\\' && i + 1 < n) {
            set[p[++i]] = true;
            continue;
        }
        if (i + 2 < n && p[i + 1] == '-') {
            for (int k = c; k <= p[i + 2]; k++) set[k] = true;
            i += 2;
        } else set[c] = true;
    }
}

static void expand_tr(VALUE spec, unsigned char *out, int *n) {
    const unsigned char *p = (const unsigned char *)RSTR(spec)->ptr;
    long len = RSTR(spec)->len;
    *n = 0;
    for (long i = 0; i < len && *n < 256; i++) {
        if (p[i] == '\\' && i + 1 < len) {
            out[(*n)++] = p[++i];
            continue;
        }
        if (i + 2 < len && p[i + 1] == '-') {
            for (int k = p[i]; k <= p[i + 2] && *n < 256; k++) out[(*n)++] = k;
            i += 2;
        } else out[(*n)++] = p[i];
    }
}

static VALUE s_tr(NARGS) {
    UNUSED;
    VALUE from = to_str(argv[0]), to = to_str(argv[1]);
    CK(from);
    CK(to);
    bool neg = RSTR(from)->len > 1 && RSTR(from)->ptr[0] == '^';
    unsigned char f[256], t[256];
    int fn, tn;
    int map[256];
    for (int i = 0; i < 256; i++) map[i] = -1;
    expand_tr(to, t, &tn);
    if (neg) {
        bool set[256], ng;
        make_set(from, set, &ng);
        for (int i = 0; i < 256; i++)
            if (!set[i]) map[i] = tn ? t[tn - 1] : -2;
    } else {
        expand_tr(from, f, &fn);
        for (int i = 0; i < fn; i++) map[f[i]] = tn ? t[i < tn ? i : tn - 1] : -2;
    }
    VALUE r = str_new("", 0);
    const unsigned char *p = (const unsigned char *)RSTR(self)->ptr;
    for (long i = 0; i < RSTR(self)->len; i++) {
        int m = map[p[i]];
        if (m == -2) continue;
        char c = m >= 0 ? (char)m : (char)p[i];
        str_cat(r, &c, 1);
    }
    return r;
}

static VALUE s_delete(NARGS) {
    UNUSED;
    bool set[256], neg;
    make_set(argv[0], set, &neg);
    VALUE r = str_new("", 0);
    const unsigned char *p = (const unsigned char *)RSTR(self)->ptr;
    for (long i = 0; i < RSTR(self)->len; i++)
        if (set[p[i]] == neg) str_cat(r, (const char *)p + i, 1);
    return r;
}

static VALUE s_squeeze(NARGS) {
    (void)blk;
    bool set[256], neg = false;
    if (argc) make_set(argv[0], set, &neg);
    VALUE r = str_new("", 0);
    const unsigned char *p = (const unsigned char *)RSTR(self)->ptr;
    for (long i = 0; i < RSTR(self)->len; i++) {
        if (i > 0 && p[i] == p[i - 1] && (!argc || set[p[i]] != neg)) continue;
        str_cat(r, (const char *)p + i, 1);
    }
    return r;
}

static VALUE s_count(NARGS) {
    UNUSED;
    bool set[256], neg;
    VALUE spec = to_str(argv[0]);
    CK(spec);
    make_set(spec, set, &neg);
    long c = 0;
    const unsigned char *p = (const unsigned char *)RSTR(self)->ptr;
    for (long i = 0; i < RSTR(self)->len; i++)
        if (set[p[i]] != neg) c++;
    return INT2FIX(c);
}

static VALUE s_concat(NARGS) {
    (void)blk;
    MODIFY(self);
    for (int i = 0; i < argc; i++) {
        VALUE t = argv[i];
        if (FIXNUM_P(t)) {
            t = funcall(t, intern("chr"), 0);
            CK(t);
        }
        t = to_str(t);
        CK(t);
        str_append(self, t);
    }
    return self;
}

static VALUE s_prepend(NARGS) {
    UNUSED;
    MODIFY(self);
    VALUE t = to_str(argv[0]);
    CK(t);
    VALUE r = str_dup(t);
    str_append(r, self);
    replace_with(self, r);
    return self;
}

static VALUE s_insert(NARGS) {
    UNUSED;
    MODIFY(self);
    long i = FIX2LONG(argv[0]), cl = str_clen(self);
    if (i < 0) i += cl + 1;
    if (i < 0 || i > cl) return rb_raise(cIndexError, "index %ld out of string", FIX2LONG(argv[0]));
    long b = coff(self, i);
    splice(self, b, b, argv[1]);
    return self;
}

static VALUE s_ord(NARGS) {
    UNUSED;
    const unsigned char *p = (const unsigned char *)RSTR(self)->ptr;
    long n = RSTR(self)->len;
    if (!n) return rb_raise(cArgumentError, "empty string");
    int k = u8len(p[0]);
    if (k == 1 || n < k) return INT2FIX(p[0]);
    long cp = p[0] & (0xFF >> (k + 1));
    for (int i = 1; i < k; i++) cp = (cp << 6) | (p[i] & 63);
    return INT2FIX(cp);
}

static VALUE s_sum(NARGS) {
    UNUSED;
    long s = 0;
    for (long i = 0; i < RSTR(self)->len; i++) s += (unsigned char)RSTR(self)->ptr[i];
    return INT2FIX(s & 0xFFFF);
}

static VALUE s_freeze(NARGS) {
    UNUSED;
    RBASIC(self)->flags |= FL_FROZEN;
    return self;
}

static VALUE s_uplus(NARGS) {
    UNUSED;
    return (RBASIC(self)->flags & FL_FROZEN) ? str_dup(self) : self;
}

static VALUE s_uminus(NARGS) {
    UNUSED;
    if (RBASIC(self)->flags & FL_FROZEN) return self;
    VALUE d = str_dup(self);
    RBASIC(d)->flags |= FL_FROZEN;
    return d;
}

static VALUE s_encoding(NARGS) {
    UNUSED;
    (void)self;
    VALUE e;
    if (const_get_at(cObject, intern("Encoding"), &e)) {
        VALUE u;
        if (const_get_at(e, intern("UTF_8"), &u)) return u;
    }
    return str_cstr("UTF-8");
}
static VALUE s_self(NARGS) { UNUSED; return self; }
static VALUE s_valid_encoding(NARGS) { UNUSED; (void)self; return Qtrue; }
static VALUE s_ascii_only(NARGS) { UNUSED; return BOOL(is_ascii(self)); }

static VALUE s_match_op(NARGS) {
    UNUSED;
    if (STRING_P(argv[0])) return rb_raise(cTypeError, "wrong argument type String (expected Regexp)");
    return funcall(argv[0], intern("=~"), 1, self);
}

static VALUE to_regexp(VALUE pat) {
    if (IS_T(pat, T_REGEXP)) return pat;
    VALUE s = to_str(pat);
    CK(s);
    return regexp_new(regexp_escape(s), 0);
}

static VALUE s_match(NARGS) {
    VALUE re = to_regexp(argv[0]);
    CK(re);
    long pos = argc > 1 ? FIX2LONG(argv[1]) : 0;
    VALUE m = reg_match_at(re, self, coff(self, pos < 0 ? pos + str_clen(self) : pos), true);
    CK(m);
    if (m != Qnil && blk != Qnil) return yield1(blk, m);
    return m;
}

static VALUE s_match_p(NARGS) {
    UNUSED;
    VALUE re = to_regexp(argv[0]);
    CK(re);
    VALUE m = reg_match_at(re, self, 0, false);
    CK(m);
    return BOOL(m != Qnil);
}

static VALUE s_scan(NARGS) {
    (void)argc;
    VALUE re = to_regexp(argv[0]);
    CK(re);
    VALUE out = ary_new();
    long pos = 0, n = RSTR(self)->len;
    while (pos <= n) {
        VALUE m = reg_match_at(re, self, pos, true);
        CK(m);
        if (m == Qnil) break;
        VALUE item;
        int ng = RMATCH(m)->n;
        if (ng > 1) {
            item = ary_new();
            for (int g = 1; g < ng; g++) ary_push(item, match_group(m, g));
        } else item = match_group(m, 0);
        long b = RMATCH(m)->caps[0], e = RMATCH(m)->caps[1];
        if (blk != Qnil) {
            CK(yield1(blk, item));
            last_match = m;
        } else ary_push(out, item);
        pos = e == b ? e + (e < n ? u8len((unsigned char)RSTR(self)->ptr[e]) : 1) : e;
    }
    return blk != Qnil ? self : out;
}

static VALUE s_split(NARGS) {
    (void)blk;
    VALUE pat = argc > 0 ? argv[0] : Qnil;
    long limit = argc > 1 ? FIX2LONG(argv[1]) : 0;
    VALUE out = ary_new();
    const char *p = RSTR(self)->ptr;
    long n = RSTR(self)->len;
    if (pat == Qnil || (STRING_P(pat) && RSTR(pat)->len == 1 && RSTR(pat)->ptr[0] == ' ')) {
        long i = 0;
        while (i < n) {
            while (i < n && sp(p[i]) && p[i]) i++;
            if (i >= n) break;
            if (limit > 0 && RARY(out)->len == limit - 1) {
                ary_push(out, str_new(RSTR(self)->ptr + i, n - i));
                i = n;
                break;
            }
            long s = i;
            while (i < n && !(sp(p[i]) && p[i])) i++;
            ary_push(out, str_new(RSTR(self)->ptr + s, i - s));
            p = RSTR(self)->ptr;
        }
        return out;
    }
    if (STRING_P(pat)) {
        long tn = RSTR(pat)->len, s = 0;
        if (tn == 0) {
            VALUE ch = s_chars(self, 0, 0, Qnil);
            if (limit > 0 && RARY(ch)->len > limit) {
                VALUE r = ary_new();
                for (long i = 0; i < limit - 1; i++) ary_push(r, RARY(ch)->ptr[i]);
                long b = coff(self, limit - 1);
                ary_push(r, str_new(RSTR(self)->ptr + b, n - b));
                return r;
            }
            return ch;
        }
        for (;;) {
            if (limit > 0 && RARY(out)->len == limit - 1) break;
            char *f = memmem(RSTR(self)->ptr + s, n - s, RSTR(pat)->ptr, tn);
            if (!f) break;
            long at = f - RSTR(self)->ptr;
            ary_push(out, str_new(RSTR(self)->ptr + s, at - s));
            s = at + tn;
        }
        ary_push(out, str_new(RSTR(self)->ptr + s, n - s));
    } else {
        VALUE re = pat;
        long s = 0, pos = 0;
        while (pos <= n) {
            if (limit > 0 && RARY(out)->len == limit - 1) break;
            VALUE m = reg_match_at(re, self, pos, false);
            CK(m);
            if (m == Qnil) break;
            long b = RMATCH(m)->caps[0], e = RMATCH(m)->caps[1];
            if (e == b) {
                if (b >= n) break;
                if (b == s) {
                    pos = b + u8len((unsigned char)RSTR(self)->ptr[b]);
                    if (b == 0 && s == 0) {
                        continue;
                    }
                    ary_push(out, str_new(RSTR(self)->ptr + s, pos - s));
                    s = pos;
                    continue;
                }
            }
            ary_push(out, str_new(RSTR(self)->ptr + s, b - s));
            for (int g = 1; g < RMATCH(m)->n; g++) {
                VALUE gv = match_group(m, g);
                if (gv != Qnil) ary_push(out, gv);
            }
            s = e;
            pos = e > b ? e : e + 1;
        }
        ary_push(out, str_new(RSTR(self)->ptr + s, n - s));
    }
    if (limit == 0)
        while (RARY(out)->len > 0 && RSTR(RARY(out)->ptr[RARY(out)->len - 1])->len == 0) RARY(out)->len--;
    return out;
}

VALUE str_succ(VALUE self) {
    VALUE r = str_dup(self);
    char *p = RSTR(r)->ptr;
    long n = RSTR(r)->len;
    if (n == 0) return r;
    // find the rightmost alphanumeric
    long i = n - 1;
    bool any_alnum = false;
    for (long k = 0; k < n; k++)
        if (isalnum((unsigned char)p[k])) any_alnum = true;
    if (!any_alnum) {
        p[n - 1]++;
        return r;
    }
    while (i >= 0 && !isalnum((unsigned char)p[i])) i--;
    for (;;) {
        char c = p[i];
        if (c == 'z') p[i] = 'a';
        else if (c == 'Z') p[i] = 'A';
        else if (c == '9') p[i] = '0';
        else {
            p[i]++;
            return r;
        }
        // carry
        long j = i - 1;
        while (j >= 0 && !isalnum((unsigned char)p[j])) j--;
        if (j < 0) {
            char ins = c == 'z' ? 'a' : c == 'Z' ? 'A' : '1';
            VALUE pre = str_new(&ins, 1);
            VALUE t = str_new(RSTR(r)->ptr, i);
            str_append(t, pre);
            str_cat(t, RSTR(r)->ptr + i, n - i);
            return t;
        }
        i = j;
    }
}

static VALUE s_succ(NARGS) { UNUSED; return str_succ(self); }

static VALUE s_casecmp(NARGS) {
    UNUSED;
    if (!STRING_P(argv[0])) return Qnil;
    VALUE a = case_map(self, 1), b = case_map(argv[0], 1);
    return s_cmp(a, 1, &b, Qnil);
}
static VALUE s_casecmp_p(NARGS) {
    UNUSED;
    if (!STRING_P(argv[0])) return Qnil;
    VALUE a = case_map(self, 1), b = case_map(argv[0], 1);
    return BOOL(str_eq(a, b));
}

static VALUE s_partition(NARGS) {
    UNUSED;
    if (IS_T(argv[0], T_REGEXP)) {
        VALUE m = reg_match_at(argv[0], self, 0, true);
        CK(m);
        if (m == Qnil) {
            VALUE r = ary_new();
            ary_push(r, str_dup(self));
            ary_push(r, str_new("", 0));
            ary_push(r, str_new("", 0));
            return r;
        }
        long b = RMATCH(m)->caps[0], e = RMATCH(m)->caps[1];
        VALUE r = ary_new();
        ary_push(r, str_new(RSTR(self)->ptr, b));
        ary_push(r, str_new(RSTR(self)->ptr + b, e - b));
        ary_push(r, str_new(RSTR(self)->ptr + e, RSTR(self)->len - e));
        return r;
    }
    VALUE t = to_str(argv[0]);
    CK(t);
    char *f = memmem(RSTR(self)->ptr, RSTR(self)->len, RSTR(t)->ptr, RSTR(t)->len);
    VALUE r = ary_new();
    if (!f) {
        ary_push(r, str_dup(self));
        ary_push(r, str_new("", 0));
        ary_push(r, str_new("", 0));
        return r;
    }
    long at = f - RSTR(self)->ptr;
    ary_push(r, str_new(RSTR(self)->ptr, at));
    ary_push(r, str_dup(t));
    ary_push(r, str_new(RSTR(self)->ptr + at + RSTR(t)->len, RSTR(self)->len - at - RSTR(t)->len));
    return r;
}

static VALUE s_rpartition(NARGS) {
    UNUSED;
    VALUE t = to_str(argv[0]);
    CK(t);
    long n = RSTR(self)->len, tn = RSTR(t)->len;
    VALUE r = ary_new();
    for (long b = n - tn; b >= 0; b--)
        if (!memcmp(RSTR(self)->ptr + b, RSTR(t)->ptr, tn)) {
            ary_push(r, str_new(RSTR(self)->ptr, b));
            ary_push(r, str_dup(t));
            ary_push(r, str_new(RSTR(self)->ptr + b + tn, n - b - tn));
            return r;
        }
    ary_push(r, str_new("", 0));
    ary_push(r, str_new("", 0));
    ary_push(r, str_dup(self));
    return r;
}

static VALUE s_delete_prefix(NARGS) {
    UNUSED;
    VALUE t = argv[0];
    if (RSTR(t)->len <= RSTR(self)->len && !memcmp(RSTR(self)->ptr, RSTR(t)->ptr, RSTR(t)->len))
        return str_new(RSTR(self)->ptr + RSTR(t)->len, RSTR(self)->len - RSTR(t)->len);
    return str_dup(self);
}
static VALUE s_delete_suffix(NARGS) {
    UNUSED;
    VALUE t = argv[0];
    long n = RSTR(self)->len, tn = RSTR(t)->len;
    if (tn <= n && !memcmp(RSTR(self)->ptr + n - tn, RSTR(t)->ptr, tn)) return str_new(RSTR(self)->ptr, n - tn);
    return str_dup(self);
}
static VALUE s_delete_prefix_b(NARGS) { MODIFY(self); return bang_result(self, s_delete_prefix(self, argc, argv, blk)); }
static VALUE s_delete_suffix_b(NARGS) { MODIFY(self); return bang_result(self, s_delete_suffix(self, argc, argv, blk)); }
static VALUE s_squeeze_b(NARGS) { MODIFY(self); return bang_result(self, s_squeeze(self, argc, argv, blk)); }
static VALUE s_tr_b(NARGS) { MODIFY(self); return bang_result(self, s_tr(self, argc, argv, blk)); }
static VALUE s_delete_b(NARGS) { MODIFY(self); return bang_result(self, s_delete(self, argc, argv, blk)); }

static VALUE s_getbyte(NARGS) {
    UNUSED;
    long i = FIX2LONG(argv[0]);
    if (i < 0) i += RSTR(self)->len;
    if (i < 0 || i >= RSTR(self)->len) return Qnil;
    return INT2FIX((unsigned char)RSTR(self)->ptr[i]);
}
static VALUE s_setbyte(NARGS) {
    UNUSED;
    MODIFY(self);
    long i = FIX2LONG(argv[0]);
    if (i < 0) i += RSTR(self)->len;
    if (i < 0 || i >= RSTR(self)->len) return rb_raise(cIndexError, "index out of string");
    RSTR(self)->ptr[i] = (char)FIX2LONG(argv[1]);
    str_modified(self);
    return argv[1];
}
static VALUE s_byteslice(NARGS) {
    (void)blk;
    long n = RSTR(self)->len, b, l = 1;
    if (RANGE_P(argv[0])) {
        if (!range_bounds(argv[0], n, &b, &l)) return Qnil;
    } else {
        b = FIX2LONG(argv[0]);
        if (argc > 1) l = FIX2LONG(argv[1]);
        if (b < 0) b += n;
    }
    if (b < 0 || b > n || l < 0) return Qnil;
    if (b + l > n) l = n - b;
    return str_new(RSTR(self)->ptr + b, l);
}

static VALUE s_each_char(NARGS) {
    UNUSED;
    if (blk == Qnil) return enum_for(self, "each_char", 0, 0);
    VALUE chars = s_chars(self, 0, 0, Qnil);
    for (long i = 0; i < RARY(chars)->len; i++) CK(yield1(blk, RARY(chars)->ptr[i]));
    return self;
}

static VALUE s_each_line(NARGS) {
    if (blk == Qnil) return enum_for(self, "each_line", argc, argv);
    VALUE lines = s_lines(self, argc, argv, Qnil);
    for (long i = 0; i < RARY(lines)->len; i++) CK(yield1(blk, RARY(lines)->ptr[i]));
    return self;
}

static VALUE s_each_byte(NARGS) {
    UNUSED;
    if (blk == Qnil) return enum_for(self, "each_byte", 0, 0);
    VALUE bytes = s_bytes(self, 0, 0, Qnil);
    for (long i = 0; i < RARY(bytes)->len; i++) CK(yield1(blk, RARY(bytes)->ptr[i]));
    return self;
}

static VALUE s_unpack1(NARGS) {
    UNUSED;
    const char *f = str_cz(argv[0]);
    if (f[0] == 'U') {
        VALUE r = s_ord(self, 0, 0, Qnil);
        return r;
    }
    if (f[0] == 'C' || f[0] == 'c') return RSTR(self)->len ? INT2FIX((unsigned char)RSTR(self)->ptr[0]) : Qnil;
    return rb_raise(cNotImplementedError, "unpack format %s", f);
}

static VALUE s_unpack(NARGS) {
    UNUSED;
    const char *f = str_cz(argv[0]);
    if (!strcmp(f, "U*")) {
        VALUE out = ary_new(), ch = s_chars(self, 0, 0, Qnil);
        for (long i = 0; i < RARY(ch)->len; i++) ary_push(out, s_ord(RARY(ch)->ptr[i], 0, 0, Qnil));
        return out;
    }
    if (!strcmp(f, "C*") || !strcmp(f, "c*")) return s_bytes(self, 0, 0, Qnil);
    return rb_raise(cNotImplementedError, "unpack format %s", f);
}

static VALUE s_crypt(NARGS) { UNUSED; (void)self; return rb_raise(cNotImplementedError, "crypt"); }

// --- Symbol ---
static VALUE y_to_s(NARGS) { UNUSED; return str_new(id_name(SYM2ID(self)), id_len(SYM2ID(self))); }
static VALUE y_inspect(NARGS) { UNUSED; return sym_inspect(SYM2ID(self)); }
static VALUE y_to_proc(NARGS) { UNUSED; return sym_to_proc(self); }
static VALUE y_length(NARGS) { UNUSED; return INT2FIX(utf8_len(id_name(SYM2ID(self)), id_len(SYM2ID(self)))); }
static VALUE y_cmp(NARGS) {
    UNUSED;
    if (!SYMBOL_P(argv[0])) return Qnil;
    VALUE a = y_to_s(self, 0, 0, Qnil), b = y_to_s(argv[0], 0, 0, Qnil);
    return s_cmp(a, 1, &b, Qnil);
}
static VALUE y_strop(VALUE self, CFunc f, int argc, VALUE *argv, bool to_sym) {
    VALUE s = y_to_s(self, 0, 0, Qnil);
    VALUE r = f(s, argc, argv, Qnil);
    CK(r);
    if (to_sym && STRING_P(r)) return ID2SYM(intern2(RSTR(r)->ptr, RSTR(r)->len));
    return r;
}
static VALUE y_upcase(NARGS) { (void)blk; return y_strop(self, s_upcase, argc, argv, true); }
static VALUE y_downcase(NARGS) { (void)blk; return y_strop(self, s_downcase, argc, argv, true); }
static VALUE y_capitalize(NARGS) { (void)blk; return y_strop(self, s_capitalize, argc, argv, true); }
static VALUE y_succ(NARGS) { (void)blk; return y_strop(self, s_succ, argc, argv, true); }
static VALUE y_aref(NARGS) { (void)blk; return y_strop(self, s_aref, argc, argv, false); }
static VALUE y_start_with(NARGS) { (void)blk; return y_strop(self, s_start_with, argc, argv, false); }
static VALUE y_end_with(NARGS) { (void)blk; return y_strop(self, s_end_with, argc, argv, false); }
static VALUE y_empty(NARGS) { UNUSED; return BOOL(id_len(SYM2ID(self)) == 0); }
static VALUE y_hash(NARGS) { UNUSED; return INT2FIX((intptr_t)(self >> 3) * 31); }
static VALUE y_all(NARGS) {
    UNUSED;
    (void)self;
    return ary_new();
}

void init_string(void) {
    cString = class_new(cObject, "String", 0);
    CX(cString)->itype = T_STRING;
    include_module(cString, mComparable);
    cSymbol = class_new(cObject, "Symbol", 0);
    include_module(cSymbol, mComparable);
    gc_register(&cString);
    gc_register(&cSymbol);
    VALUE c = cString;
    defs(c, "new", s_new, 0, 2);
    defpriv(c, "initialize", s_initialize, 0, 2);
    defm(c, "+", s_plus, 1, 1);
    defm(c, "*", s_mul, 1, 1);
    defm(c, "%", s_mod, 1, 1);
    defm(c, "==", s_eq, 1, 1);
    defm(c, "===", s_eq, 1, 1);
    defm(c, "eql?", s_eq, 1, 1);
    defm(c, "<=>", s_cmp, 1, 1);
    defm(c, "hash", s_hash, 0, 0);
    defm(c, "length", s_length, 0, 0);
    defm(c, "size", s_length, 0, 0);
    defm(c, "bytesize", s_bytesize, 0, 0);
    defm(c, "to_s", s_to_s, 0, 0);
    defm(c, "to_str", s_to_s, 0, 0);
    defm(c, "to_sym", s_to_sym, 0, 0);
    defm(c, "intern", s_to_sym, 0, 0);
    defm(c, "to_i", s_to_i, 0, 1);
    defm(c, "to_f", s_to_f, 0, 0);
    defm(c, "hex", s_hex, 0, 0);
    defm(c, "oct", s_oct, 0, 0);
    defm(c, "inspect", s_inspect, 0, 0);
    defm(c, "dump", s_inspect, 0, 0);
    defm(c, "empty?", s_empty, 0, 0);
    defm(c, "[]", s_aref, 1, 2);
    defm(c, "slice", s_aref, 1, 2);
    defm(c, "[]=", s_aset, 2, 3);
    defm(c, "slice!", s_slice_bang, 1, 2);
    defm(c, "upcase", s_upcase, 0, -1);
    defm(c, "downcase", s_downcase, 0, -1);
    defm(c, "capitalize", s_capitalize, 0, -1);
    defm(c, "swapcase", s_swapcase, 0, -1);
    defm(c, "upcase!", s_upcase_b, 0, -1);
    defm(c, "downcase!", s_downcase_b, 0, -1);
    defm(c, "capitalize!", s_capitalize_b, 0, -1);
    defm(c, "swapcase!", s_swapcase_b, 0, -1);
    defm(c, "strip", s_strip, 0, 0);
    defm(c, "lstrip", s_lstrip, 0, 0);
    defm(c, "rstrip", s_rstrip, 0, 0);
    defm(c, "strip!", s_strip_b, 0, 0);
    defm(c, "lstrip!", s_lstrip_b, 0, 0);
    defm(c, "rstrip!", s_rstrip_b, 0, 0);
    defm(c, "chomp", s_chomp, 0, 1);
    defm(c, "chomp!", s_chomp_b, 0, 1);
    defm(c, "chop", s_chop, 0, 0);
    defm(c, "chop!", s_chop_b, 0, 0);
    defm(c, "chr", s_chr, 0, 0);
    defm(c, "chars", s_chars, 0, 0);
    defm(c, "bytes", s_bytes, 0, 0);
    defm(c, "lines", s_lines, 0, 2);
    defm(c, "each_char", s_each_char, 0, 0);
    defm(c, "each_line", s_each_line, 0, 2);
    defm(c, "each_byte", s_each_byte, 0, 0);
    defm(c, "include?", s_include, 1, 1);
    defm(c, "start_with?", s_start_with, 0, -1);
    defm(c, "end_with?", s_end_with, 0, -1);
    defm(c, "index", s_index, 1, 2);
    defm(c, "rindex", s_rindex, 1, 2);
    defm(c, "sub", s_sub, 1, 2);
    defm(c, "gsub", s_gsub, 1, 2);
    defm(c, "sub!", s_sub_b, 1, 2);
    defm(c, "gsub!", s_gsub_b, 1, 2);
    defm(c, "replace", s_replace, 1, 1);
    defm(c, "reverse", s_reverse, 0, 0);
    defm(c, "reverse!", s_reverse_b, 0, 0);
    defm(c, "ljust", s_ljust, 1, 2);
    defm(c, "rjust", s_rjust, 1, 2);
    defm(c, "center", s_center, 1, 2);
    defm(c, "tr", s_tr, 2, 2);
    defm(c, "tr!", s_tr_b, 2, 2);
    defm(c, "tr_s", s_tr, 2, 2);
    defm(c, "delete", s_delete, 1, 1);
    defm(c, "delete!", s_delete_b, 1, 1);
    defm(c, "squeeze", s_squeeze, 0, 1);
    defm(c, "squeeze!", s_squeeze_b, 0, 1);
    defm(c, "count", s_count, 1, 1);
    defm(c, "<<", s_concat, 1, 1);
    defm(c, "concat", s_concat, 0, -1);
    defm(c, "prepend", s_prepend, 1, 1);
    defm(c, "insert", s_insert, 2, 2);
    defm(c, "ord", s_ord, 0, 0);
    defm(c, "sum", s_sum, 0, 1);
    defm(c, "freeze", s_freeze, 0, 0);
    defm(c, "+@", s_uplus, 0, 0);
    defm(c, "-@", s_uminus, 0, 0);
    defm(c, "dedup", s_uminus, 0, 0);
    defm(c, "encoding", s_encoding, 0, 0);
    defm(c, "force_encoding", s_self, 1, 1);
    defm(c, "encode", s_self, 0, -1);
    defm(c, "unicode_normalize", s_self, 0, 1);
    defm(c, "scrub", s_self, 0, 1);
    defm(c, "b", s_self, 0, 0);
    defm(c, "valid_encoding?", s_valid_encoding, 0, 0);
    defm(c, "ascii_only?", s_ascii_only, 0, 0);
    defm(c, "=~", s_match_op, 1, 1);
    defm(c, "match", s_match, 1, 2);
    defm(c, "match?", s_match_p, 1, 2);
    defm(c, "scan", s_scan, 1, 1);
    defm(c, "split", s_split, 0, 2);
    defm(c, "succ", s_succ, 0, 0);
    defm(c, "next", s_succ, 0, 0);
    defm(c, "casecmp", s_casecmp, 1, 1);
    defm(c, "casecmp?", s_casecmp_p, 1, 1);
    defm(c, "partition", s_partition, 1, 1);
    defm(c, "rpartition", s_rpartition, 1, 1);
    defm(c, "delete_prefix", s_delete_prefix, 1, 1);
    defm(c, "delete_suffix", s_delete_suffix, 1, 1);
    defm(c, "delete_prefix!", s_delete_prefix_b, 1, 1);
    defm(c, "delete_suffix!", s_delete_suffix_b, 1, 1);
    defm(c, "getbyte", s_getbyte, 1, 1);
    defm(c, "setbyte", s_setbyte, 2, 2);
    defm(c, "byteslice", s_byteslice, 1, 2);
    defm(c, "unpack1", s_unpack1, 1, 1);
    defm(c, "unpack", s_unpack, 1, 1);
    defm(c, "crypt", s_crypt, 1, 1);

    c = cSymbol;
    defm(c, "to_s", y_to_s, 0, 0);
    defm(c, "id2name", y_to_s, 0, 0);
    defm(c, "name", y_to_s, 0, 0);
    defm(c, "to_sym", s_self, 0, 0);
    defm(c, "inspect", y_inspect, 0, 0);
    defm(c, "to_proc", y_to_proc, 0, 0);
    defm(c, "length", y_length, 0, 0);
    defm(c, "size", y_length, 0, 0);
    defm(c, "<=>", y_cmp, 1, 1);
    defm(c, "upcase", y_upcase, 0, 0);
    defm(c, "downcase", y_downcase, 0, 0);
    defm(c, "capitalize", y_capitalize, 0, 0);
    defm(c, "succ", y_succ, 0, 0);
    defm(c, "[]", y_aref, 1, 2);
    defm(c, "start_with?", y_start_with, 0, -1);
    defm(c, "end_with?", y_end_with, 0, -1);
    defm(c, "empty?", y_empty, 0, 0);
    defm(c, "hash", y_hash, 0, 0);
    defs(c, "all_symbols", y_all, 0, 0);
}
