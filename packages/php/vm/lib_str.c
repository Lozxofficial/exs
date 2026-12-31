// Built-in functions: strings, formatting, hashing, regular expressions.
#include "lib.h"

double php_round(double value, int places);

#define SARG(name, i) Str *name = arg_str(vm, argc, argv, i)
#define SFREE(name) decref(v_str(name))

// --- sprintf ------------------------------------------------------------------------------------

static void pad_put(Buf *b, const char *s, size_t n, int width, bool left, char pad, bool num_sign) {
    size_t w = width > 0 ? (size_t)width : 0;
    if (n >= w) {
        buf_put(b, s, n);
        return;
    }
    size_t fill = w - n;
    if (left) {
        buf_put(b, s, n);
        for (size_t i = 0; i < fill; i++) buf_putc(b, pad == '0' ? ' ' : pad);
        // PHP pads with zeros on the right too when asked for '0' with '-'
        if (pad == '0') {
            b->len -= fill;
            for (size_t i = 0; i < fill; i++) buf_putc(b, '0');
        }
        return;
    }
    if (pad == '0' && num_sign && n && (s[0] == '-' || s[0] == '+')) {
        buf_putc(b, s[0]);
        for (size_t i = 0; i < fill; i++) buf_putc(b, '0');
        buf_put(b, s + 1, n - 1);
        return;
    }
    for (size_t i = 0; i < fill; i++) buf_putc(b, pad);
    buf_put(b, s, n);
}

// PHP's %e: at least one exponent digit, "1.5e+3"
static void fmt_exp(char *out, size_t n, double d, int prec, bool upper) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), upper ? "%.*E" : "%.*e", prec, d);
    char *e = strchr(tmp, upper ? 'E' : 'e');
    if (!e) {
        snprintf(out, n, "%s", tmp);
        return;
    }
    char sign = e[1];
    char *digits = e + 2;
    while (*digits == '0' && digits[1]) digits++;
    *e = 0;
    snprintf(out, n, "%s%c%c%s", tmp, upper ? 'E' : 'e', sign, digits);
}

Value php_sprintf(VM *vm, const char *fname, int argc, Value *argv) {
    Str *fmt = arg_str(vm, argc, argv, 0);
    Buf b = {0};
    int next = 1;
    const char *p = fmt->data, *end = p + fmt->len;
    while (p < end) {
        if (*p != '%') {
            const char *q = memchr(p, '%', end - p);
            if (!q) q = end;
            buf_put(&b, p, q - p);
            p = q;
            continue;
        }
        p++;
        if (p < end && *p == '%') {
            buf_putc(&b, '%');
            p++;
            continue;
        }
        int argn = -1;
        const char *save = p;
        int num = 0;
        while (p < end && isdigit((uint8_t)*p)) num = num * 10 + (*p++ - '0');
        if (p < end && *p == '$' && num > 0) {
            argn = num;
            p++;
        } else
            p = save;
        bool left = false, plus = false;
        char pad = ' ';
        for (;;) {
            if (p >= end) break;
            if (*p == '-') left = true, p++;
            else if (*p == '+') plus = true, p++;
            else if (*p == '0') pad = '0', p++;
            else if (*p == ' ') pad = ' ', p++;
            else if (*p == '\'' && p + 1 < end) pad = p[1], p += 2;
            else break;
        }
        int width = 0, prec = -1;
        while (p < end && isdigit((uint8_t)*p)) width = width * 10 + (*p++ - '0');
        if (p < end && *p == '.') {
            p++;
            prec = 0;
            while (p < end && isdigit((uint8_t)*p)) prec = prec * 10 + (*p++ - '0');
        }
        if (p < end && (*p == 'l' || *p == 'h')) p++;
        if (p >= end) {
            throw_error(vm, "ValueError", "Missing format specifier at end of string");
            free(b.s);
            SFREE(fmt);
            return v_null();
        }
        char spec = *p++;
        int ai = argn > 0 ? argn : next++;
        if (ai >= argc) {
            if (argn > 0)
                throw_error(vm, "ArgumentCountError", "%d arguments are required, %d given", ai + 1, argc);
            else
                throw_error(vm, "ArgumentCountError", "%d arguments are required, %d given", ai + 1, argc);
            free(b.s);
            SFREE(fmt);
            return v_null();
        }
        Value a = deref(argv[ai]);
        char tmp[600];
        switch (spec) {
        case 'd':
        case 'i': {
            int64_t v = to_int(a);
            int n = snprintf(tmp, sizeof(tmp), plus && v >= 0 ? "+%lld" : "%lld", (long long)v);
            pad_put(&b, tmp, n, width, left, pad, true);
            break;
        }
        case 'u': {
            int n = snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)to_int(a));
            pad_put(&b, tmp, n, width, left, pad, false);
            break;
        }
        case 'f':
        case 'F': {
            double v = to_float(a);
            int pr = prec < 0 ? 6 : prec > 53 ? 53 : prec;
            int n;
            if (isinf(v)) n = snprintf(tmp, sizeof(tmp), v < 0 ? "-INF" : (plus ? "+INF" : "INF"));
            else if (isnan(v)) n = snprintf(tmp, sizeof(tmp), "NaN");
            else n = snprintf(tmp, sizeof(tmp), plus && v >= 0 ? "+%.*f" : "%.*f", pr, php_round(v, pr) == 0 && signbit(v) ? 0.0 : v);
            pad_put(&b, tmp, n, width, left, pad, true);
            break;
        }
        case 'e':
        case 'E': {
            double v = to_float(a);
            fmt_exp(tmp + 1, sizeof(tmp) - 1, v, prec < 0 ? 6 : prec, spec == 'E');
            const char *s = tmp + 1;
            if (plus && v >= 0) {
                tmp[0] = '+';
                s = tmp;
            }
            pad_put(&b, s, strlen(s), width, left, pad, true);
            break;
        }
        case 'g':
        case 'G': {
            double v = to_float(a);
            int pr = prec < 0 ? 6 : prec == 0 ? 1 : prec;
            char t2[600];
            snprintf(t2, sizeof(t2), spec == 'g' ? "%.*g" : "%.*G", pr, v);
            // PHP writes exponents as e+N without leading zeros
            char *e = strpbrk(t2, "eE");
            if (e) {
                char *d = e + 2;
                while (*d == '0' && d[1]) memmove(d, d + 1, strlen(d));
                if (e[1] == '+') { e[1] = '+'; }
            }
            int n = snprintf(tmp, sizeof(tmp), plus && v >= 0 ? "+%s" : "%s", t2);
            pad_put(&b, tmp, n, width, left, pad, true);
            break;
        }
        case 's': {
            Str *s = vm_to_str(vm, a);
            if (vm->exception.t != T_UNDEF) {
                free(b.s);
                SFREE(fmt);
                return v_null();
            }
            size_t n = s->len;
            if (prec >= 0 && (size_t)prec < n) n = prec;
            pad_put(&b, s->data, n, width, left, pad, false);
            SFREE(s);
            break;
        }
        case 'x':
        case 'X':
        case 'o':
        case 'b': {
            uint64_t v = (uint64_t)to_int(a);
            int base = spec == 'o' ? 8 : spec == 'b' ? 2 : 16;
            char t2[70];
            int i = 69;
            t2[i] = 0;
            if (!v) t2[--i] = '0';
            while (v) {
                int dg = v % base;
                t2[--i] = dg < 10 ? '0' + dg : (spec == 'X' ? 'A' : 'a') + dg - 10;
                v /= base;
            }
            pad_put(&b, t2 + i, 69 - i, width, left, pad, false);
            break;
        }
        case 'c': buf_putc(&b, (char)to_int(a)); break;
        default:
            throw_error(vm, "ValueError", "Unknown format specifier \"%c\"", spec);
            free(b.s);
            SFREE(fmt);
            return v_null();
        }
    }
    SFREE(fmt);
    (void)fname;
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

// --- basics -------------------------------------------------------------------------------------

NATIVE(f_strlen) {
    Value v = ARG(0);
    if (v.t == T_STR) return v_int((int64_t)v.s->len);
    if (v.t == T_ARR || (v.t == T_OBJ && !v.o->cls->tostring)) {
        throw_error(vm, "TypeError", "strlen(): Argument #1 ($string) must be of type string, %s given", type_name(v));
        return v_null();
    }
    SARG(s, 0);
    int64_t n = (int64_t)s->len;
    SFREE(s);
    return v_int(n);
}

static Value map_chars(VM *vm, int argc, Value *argv, int (*fn)(int)) {
    SARG(s, 0);
    Str *r = str_new(s->data, s->len);
    for (size_t i = 0; i < r->len; i++) {
        uint8_t c = (uint8_t)r->data[i];
        if (c < 128) r->data[i] = (char)fn(c);
    }
    SFREE(s);
    return v_str(r);
}
NATIVE(f_strtolower) { return map_chars(vm, argc, argv, tolower); }
NATIVE(f_strtoupper) { return map_chars(vm, argc, argv, toupper); }
NATIVE(f_ucfirst) {
    SARG(s, 0);
    Str *r = str_new(s->data, s->len);
    if (r->len) r->data[0] = (char)toupper((uint8_t)r->data[0]);
    SFREE(s);
    return v_str(r);
}
NATIVE(f_lcfirst) {
    SARG(s, 0);
    Str *r = str_new(s->data, s->len);
    if (r->len) r->data[0] = (char)tolower((uint8_t)r->data[0]);
    SFREE(s);
    return v_str(r);
}
NATIVE(f_ucwords) {
    SARG(s, 0);
    Str *d = argc > 1 ? arg_str(vm, argc, argv, 1) : str_c(" \t\r\n\f\v");
    Str *r = str_new(s->data, s->len);
    bool start = true;
    for (size_t i = 0; i < r->len; i++) {
        if (start) r->data[i] = (char)toupper((uint8_t)r->data[i]);
        start = memchr(d->data, r->data[i], d->len) != NULL;
    }
    SFREE(s);
    SFREE(d);
    return v_str(r);
}

static void char_mask(Str *chars, bool mask[256]) {
    memset(mask, 0, 256);
    const uint8_t *c = (const uint8_t *)chars->data;
    size_t n = chars->len;
    for (size_t i = 0; i < n; i++) {
        if (i + 3 < n && c[i + 1] == '.' && c[i + 2] == '.') {
            for (int x = c[i]; x <= c[i + 3]; x++) mask[x] = true;
            i += 3;
        } else
            mask[c[i]] = true;
    }
}

static Value do_trim(VM *vm, int argc, Value *argv, int which) {
    SARG(s, 0);
    bool mask[256];
    Str *chars = argc > 1 ? arg_str(vm, argc, argv, 1) : str_new(" \t\n\r\v\0", 6);
    char_mask(chars, mask);
    SFREE(chars);
    size_t a = 0, z = s->len;
    if (which & 1)
        while (a < z && mask[(uint8_t)s->data[a]]) a++;
    if (which & 2)
        while (z > a && mask[(uint8_t)s->data[z - 1]]) z--;
    Str *r = str_new(s->data + a, z - a);
    SFREE(s);
    return v_str(r);
}
NATIVE(f_trim) { return do_trim(vm, argc, argv, 3); }
NATIVE(f_ltrim) { return do_trim(vm, argc, argv, 1); }
NATIVE(f_rtrim) { return do_trim(vm, argc, argv, 2); }

NATIVE(f_str_repeat) {
    SARG(s, 0);
    int64_t n = arg_int(argc, argv, 1, 0);
    if (n < 0) {
        SFREE(s);
        throw_error(vm, "ValueError", "str_repeat(): Argument #2 ($times) must be greater than or equal to 0");
        return v_null();
    }
    Str *r = str_alloc(s->len * n);
    for (int64_t i = 0; i < n; i++) memcpy(r->data + i * s->len, s->data, s->len);
    r->data[r->len] = 0;
    SFREE(s);
    return v_str(r);
}

NATIVE(f_str_pad) {
    SARG(s, 0);
    int64_t len = arg_int(argc, argv, 1, 0);
    Str *pad = argc > 2 ? arg_str(vm, argc, argv, 2) : str_c(" ");
    int64_t type = arg_int(argc, argv, 3, 1); // STR_PAD_RIGHT
    if (len <= (int64_t)s->len || !pad->len) {
        SFREE(pad);
        return v_str(s);
    }
    size_t fill = len - s->len, l = type == 0 ? fill : type == 2 ? fill / 2 : 0, r = fill - l;
    Buf b = {0};
    for (size_t i = 0; i < l; i++) buf_putc(&b, pad->data[i % pad->len]);
    buf_put(&b, s->data, s->len);
    for (size_t i = 0; i < r; i++) buf_putc(&b, pad->data[i % pad->len]);
    SFREE(s);
    SFREE(pad);
    return v_str(buf_str(&b));
}

NATIVE(f_str_split) {
    SARG(s, 0);
    int64_t n = arg_int(argc, argv, 1, 1);
    if (n < 1) {
        SFREE(s);
        throw_error(vm, "ValueError", "str_split(): Argument #2 ($length) must be greater than 0");
        return v_null();
    }
    Arr *a = arr_new(s->len / n + 1);
    if (!s->len) arr_push(a, v_strc(""));
    for (size_t i = 0; i < s->len; i += n) arr_push(a, v_str(str_new(s->data + i, (size_t)n < s->len - i ? (size_t)n : s->len - i)));
    SFREE(s);
    return v_arr(a);
}

NATIVE(f_strrev) {
    SARG(s, 0);
    Str *r = str_alloc(s->len);
    for (size_t i = 0; i < s->len; i++) r->data[i] = s->data[s->len - 1 - i];
    r->data[s->len] = 0;
    SFREE(s);
    return v_str(r);
}

static const char *memfind(const char *h, size_t hn, const char *n, size_t nn, bool icase) {
    if (nn == 0) return h;
    if (nn > hn) return NULL;
    for (size_t i = 0; i + nn <= hn; i++) {
        if (icase ? !strncasecmp(h + i, n, nn) : (h[i] == n[0] && !memcmp(h + i, n, nn))) return h + i;
    }
    return NULL;
}
static const char *memrfind(const char *h, size_t hn, const char *n, size_t nn, bool icase) {
    if (nn > hn) return NULL;
    for (size_t i = hn - nn + 1; i-- > 0;)
        if (icase ? !strncasecmp(h + i, n, nn) : !memcmp(h + i, n, nn)) return h + i;
    return NULL;
}

static Value do_strpos(VM *vm, int argc, Value *argv, bool icase, bool rev, const char *fn) {
    SARG(h, 0);
    SARG(n, 1);
    int64_t off = arg_int(argc, argv, 2, 0);
    Value r = v_bool(false);
    if (off < 0) off += h->len;
    if (off < 0 || off > (int64_t)h->len) {
        throw_error(vm, "ValueError", "%s(): Argument #3 ($offset) must be contained in argument #1 ($haystack)", fn);
        SFREE(h);
        SFREE(n);
        return v_null();
    }
    const char *p;
    if (rev) {
        int64_t o = arg_int(argc, argv, 2, 0);
        if (o >= 0) {
            p = memrfind(h->data + o, h->len - o, n->data, n->len, icase);
        } else {
            size_t lim = h->len + o + n->len;
            if (lim > h->len) lim = h->len;
            p = memrfind(h->data, lim, n->data, n->len, icase);
        }
    } else
        p = memfind(h->data + off, h->len - off, n->data, n->len, icase);
    if (p) r = v_int(p - h->data);
    SFREE(h);
    SFREE(n);
    return r;
}
NATIVE(f_strpos) { return do_strpos(vm, argc, argv, false, false, "strpos"); }
NATIVE(f_stripos) { return do_strpos(vm, argc, argv, true, false, "stripos"); }
NATIVE(f_strrpos) { return do_strpos(vm, argc, argv, false, true, "strrpos"); }
NATIVE(f_strripos) { return do_strpos(vm, argc, argv, true, true, "strripos"); }

NATIVE(f_str_contains) {
    SARG(h, 0);
    SARG(n, 1);
    bool r = memfind(h->data, h->len, n->data, n->len, false) != NULL;
    SFREE(h);
    SFREE(n);
    return v_bool(r);
}
NATIVE(f_str_starts_with) {
    SARG(h, 0);
    SARG(n, 1);
    bool r = n->len <= h->len && !memcmp(h->data, n->data, n->len);
    SFREE(h);
    SFREE(n);
    return v_bool(r);
}
NATIVE(f_str_ends_with) {
    SARG(h, 0);
    SARG(n, 1);
    bool r = n->len <= h->len && !memcmp(h->data + h->len - n->len, n->data, n->len);
    SFREE(h);
    SFREE(n);
    return v_bool(r);
}

// clamps PHP's (offset, length) to a range of a string of length n
static bool sub_range(int64_t n, int64_t off, bool has_len, int64_t len, int64_t *a, int64_t *z) {
    if (off < 0) off = off + n < 0 ? 0 : off + n;
    if (off > n) off = n;
    int64_t e = n;
    if (has_len) e = len < 0 ? n + len : off + len;
    if (e > n) e = n;
    if (e < off) e = off;
    *a = off;
    *z = e;
    return true;
}

NATIVE(f_substr) {
    SARG(s, 0);
    int64_t a, z;
    sub_range(s->len, arg_int(argc, argv, 1, 0), HAS(2), arg_int(argc, argv, 2, 0), &a, &z);
    Str *r = str_new(s->data + a, z - a);
    SFREE(s);
    return v_str(r);
}

NATIVE(f_substr_count) {
    SARG(h, 0);
    SARG(n, 1);
    if (!n->len) {
        SFREE(h);
        SFREE(n);
        throw_error(vm, "ValueError", "substr_count(): Argument #2 ($needle) cannot be empty");
        return v_null();
    }
    int64_t c = 0;
    const char *p = h->data, *e = h->data + h->len;
    while ((p = memfind(p, e - p, n->data, n->len, false))) {
        c++;
        p += n->len;
    }
    SFREE(h);
    SFREE(n);
    return v_int(c);
}

NATIVE(f_substr_replace) {
    SARG(s, 0);
    SARG(rep, 1);
    int64_t a, z;
    sub_range(s->len, arg_int(argc, argv, 2, 0), HAS(3), arg_int(argc, argv, 3, 0), &a, &z);
    Buf b = {0};
    buf_put(&b, s->data, a);
    buf_put(&b, rep->data, rep->len);
    buf_put(&b, s->data + z, s->len - z);
    SFREE(s);
    SFREE(rep);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

static Str *replace_one(Str *s, Str *from, Str *to, bool icase, int64_t *count) {
    if (!from->len) {
        s->rc++;
        return s;
    }
    Buf b = {0};
    const char *p = s->data, *e = s->data + s->len;
    const char *q;
    bool any = false;
    while ((q = memfind(p, e - p, from->data, from->len, icase))) {
        buf_put(&b, p, q - p);
        buf_put(&b, to->data, to->len);
        p = q + from->len;
        (*count)++;
        any = true;
    }
    if (!any) {
        s->rc++;
        return s;
    }
    buf_put(&b, p, e - p);
    if (!b.s) return str_c("");
    return buf_str(&b);
}

static Str *replace_in(VM *vm, Value search, Value replace, Str *subject, bool icase, int64_t *count) {
    subject->rc++;
    Str *cur = subject;
    if (search.t == T_ARR) {
        uint32_t ri = 0;
        ARR_FOREACH(search.a, i, bk) {
            Str *from = vm_to_str(vm, bk->v);
            Str *to;
            if (replace.t == T_ARR) {
                ri = arr_next_live(replace.a, ri);
                if (ri < replace.a->used) {
                    to = vm_to_str(vm, replace.a->b[ri].v);
                    ri++;
                } else
                    to = str_c("");
            } else
                to = vm_to_str(vm, replace);
            Str *n = replace_one(cur, from, to, icase, count);
            SFREE(cur);
            cur = n;
            SFREE(from);
            SFREE(to);
        }
        return cur;
    }
    Str *from = vm_to_str(vm, search), *to = vm_to_str(vm, replace);
    Str *n = replace_one(cur, from, to, icase, count);
    SFREE(cur);
    SFREE(from);
    SFREE(to);
    return n;
}

static Value do_str_replace(VM *vm, int argc, Value *argv, bool icase) {
    Value search = ARG(0), replace = ARG(1), subject = ARG(2);
    int64_t count = 0;
    Value r;
    if (subject.t == T_ARR) {
        Arr *out = arr_new(subject.a->count);
        ARR_FOREACH(subject.a, i, bk) {
            Value k = arr_key_at(subject.a, i);
            Value v = deref(bk->v);
            if (v.t == T_ARR) arr_set(out, k, copy_val(v));
            else {
                Str *s = vm_to_str(vm, v);
                arr_set(out, k, v_str(replace_in(vm, search, replace, s, icase, &count)));
                SFREE(s);
            }
            decref(k);
        }
        r = v_arr(out);
    } else {
        Str *s = vm_to_str(vm, subject);
        r = v_str(replace_in(vm, search, replace, s, icase, &count));
        SFREE(s);
    }
    if (argc > 3) {
        Value *t = ref_target(argv, 3);
        decref(*t);
        *t = v_int(count);
    }
    return r;
}
NATIVE(f_str_replace) { return do_str_replace(vm, argc, argv, false); }
NATIVE(f_str_ireplace) { return do_str_replace(vm, argc, argv, true); }

NATIVE(f_implode) {
    Value sep = ARG(0), arr = ARG(1);
    if (argc == 1) {
        arr = sep;
        sep = v_null();
    }
    if (sep.t == T_ARR && arr.t != T_ARR) {
        Value t = sep;
        sep = arr;
        arr = t;
    }
    if (arr.t != T_ARR) {
        throw_error(vm, "TypeError", "implode(): Argument #2 ($array) must be of type ?array, %s given", type_name(arr));
        return v_null();
    }
    Str *s = sep.t == T_NULL ? str_c("") : vm_to_str(vm, sep);
    Buf b = {0};
    bool first = true;
    ARR_FOREACH(arr.a, i, bk) {
        if (!first) buf_put(&b, s->data, s->len);
        first = false;
        Str *x = vm_to_str(vm, bk->v);
        buf_put(&b, x->data, x->len);
        SFREE(x);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_explode) {
    SARG(sep, 0);
    SARG(s, 1);
    int64_t limit = argc > 2 ? arg_int(argc, argv, 2, 0) : INT64_MAX;
    if (!sep->len) {
        SFREE(sep);
        SFREE(s);
        throw_error(vm, "ValueError", "explode(): Argument #1 ($separator) cannot be empty");
        return v_null();
    }
    Arr *a = arr_new(4);
    const char *p = s->data, *e = s->data + s->len, *q;
    while ((limit <= 0 || (int64_t)a->count < limit - 1) && (q = memfind(p, e - p, sep->data, sep->len, false))) {
        arr_push(a, v_str(str_new(p, q - p)));
        p = q + sep->len;
    }
    arr_push(a, v_str(str_new(p, e - p)));
    if (limit < 0) {
        int64_t drop = -limit;
        Arr *b = arr_new(a->count);
        int64_t keep = (int64_t)a->count - drop;
        int64_t k = 0;
        ARR_FOREACH(a, i, bk) if (k++ < keep) arr_push(b, copy_val(bk->v));
        decref(v_arr(a));
        a = b;
    }
    SFREE(sep);
    SFREE(s);
    return v_arr(a);
}

NATIVE(f_nl2br) {
    SARG(s, 0);
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        if (c == '\r' && i + 1 < s->len && s->data[i + 1] == '\n') {
            buf_puts(&b, "<br />\r\n");
            i++;
        } else if (c == '\n' || c == '\r') {
            buf_puts(&b, "<br />");
            buf_putc(&b, c);
        } else
            buf_putc(&b, c);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_htmlspecialchars) {
    SARG(s, 0);
    int64_t flags = arg_int(argc, argv, 1, 3 | 8); // ENT_QUOTES | ENT_SUBSTITUTE
    bool dbl = arg_bool(argc, argv, 3, true);
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        switch (c) {
        case '&':
            if (!dbl) {
                size_t j = i + 1;
                while (j < s->len && j - i < 10 && (isalnum((uint8_t)s->data[j]) || s->data[j] == '#')) j++;
                if (j < s->len && s->data[j] == ';' && j > i + 1) {
                    buf_putc(&b, '&');
                    break;
                }
            }
            buf_puts(&b, "&amp;");
            break;
        case '<': buf_puts(&b, "&lt;"); break;
        case '>': buf_puts(&b, "&gt;"); break;
        case '"':
            if (flags & 2) buf_puts(&b, "&quot;");
            else buf_putc(&b, c);
            break;
        case '\'':
            if ((flags & 3) == 3) buf_puts(&b, "&#039;");
            else buf_putc(&b, c);
            break;
        default: buf_putc(&b, c);
        }
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_html_entity_decode) {
    SARG(s, 0);
    static const struct {
        const char *e, *r;
    } ents[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#039;", "'"}, {"&#39;", "'"},
                {"&apos;", "'"}, {"&nbsp;", "\xc2\xa0"}, {"&copy;", "\xc2\xa9"}, {NULL, NULL}};
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        if (s->data[i] == '&') {
            bool done = false;
            for (int k = 0; ents[k].e; k++) {
                size_t n = strlen(ents[k].e);
                if (i + n <= s->len && !memcmp(s->data + i, ents[k].e, n)) {
                    buf_puts(&b, ents[k].r);
                    i += n - 1;
                    done = true;
                    break;
                }
            }
            if (done) continue;
        }
        buf_putc(&b, s->data[i]);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_strip_tags) {
    SARG(s, 0);
    Buf b = {0};
    bool in = false;
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        if (c == '<') in = true;
        else if (c == '>' && in) in = false;
        else if (!in) buf_putc(&b, c);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_addslashes) {
    SARG(s, 0);
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        if (c == '\'' || c == '"' || c == '\\') buf_putc(&b, '\\');
        if (c == 0) {
            buf_puts(&b, "\\0");
            continue;
        }
        buf_putc(&b, c);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}
NATIVE(f_stripslashes) {
    SARG(s, 0);
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        if (s->data[i] == '\\' && i + 1 < s->len) {
            i++;
            buf_putc(&b, s->data[i] == '0' ? 0 : s->data[i]);
        } else if (s->data[i] != '\\')
            buf_putc(&b, s->data[i]);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_chr) {
    char c = (char)(arg_int(argc, argv, 0, 0) & 255);
    return v_str(str_new(&c, 1));
}
NATIVE(f_ord) {
    SARG(s, 0);
    int r = s->len ? (uint8_t)s->data[0] : 0;
    SFREE(s);
    return v_int(r);
}

NATIVE(f_wordwrap) {
    SARG(s, 0);
    int64_t width = arg_int(argc, argv, 1, 75);
    Str *brk = argc > 2 ? arg_str(vm, argc, argv, 2) : str_c("\n");
    bool cut = arg_bool(argc, argv, 3, false);
    Buf b = {0};
    size_t line_start = 0, last_space = (size_t)-1;
    // the classic algorithm: break at the last space before width
    Buf cur = {0};
    (void)line_start;
    (void)last_space;
    size_t i = 0;
    size_t linelen = 0;
    while (i < s->len) {
        // read a word
        size_t j = i;
        while (j < s->len && s->data[j] != ' ' && !(brk->len && !memcmp(s->data + j, brk->data, brk->len < s->len - j ? brk->len : s->len - j) && s->len - j >= brk->len)) j++;
        size_t wl = j - i;
        if (linelen && linelen + 1 + wl > (size_t)width) {
            buf_put(&b, brk->data, brk->len);
            linelen = 0;
        } else if (linelen) {
            buf_putc(&b, ' ');
            linelen++;
        }
        const char *w = s->data + i;
        while (cut && wl > (size_t)width && width > 0) {
            if (linelen) {
                buf_put(&b, brk->data, brk->len);
                linelen = 0;
            }
            buf_put(&b, w, width);
            buf_put(&b, brk->data, brk->len);
            w += width;
            wl -= width;
        }
        buf_put(&b, w, wl);
        linelen += wl;
        if (j < s->len && s->data[j] == ' ') j++;
        else if (j < s->len) {
            buf_put(&b, brk->data, brk->len);
            j += brk->len;
            linelen = 0;
        }
        i = j;
        if (i == s->len && s->len && s->data[s->len - 1] == ' ') buf_putc(&b, ' ');
    }
    free(cur.s);
    SFREE(s);
    SFREE(brk);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_chunk_split) {
    SARG(s, 0);
    int64_t n = arg_int(argc, argv, 1, 76);
    Str *end = argc > 2 ? arg_str(vm, argc, argv, 2) : str_c("\r\n");
    Buf b = {0};
    for (size_t i = 0; i < s->len; i += n) {
        buf_put(&b, s->data + i, (size_t)n < s->len - i ? (size_t)n : s->len - i);
        buf_put(&b, end->data, end->len);
    }
    SFREE(s);
    SFREE(end);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

static int sgn(int c) { return c < 0 ? -1 : c > 0; }
NATIVE(f_strcmp) {
    SARG(a, 0);
    SARG(b, 1);
    size_t n = a->len < b->len ? a->len : b->len;
    int c = memcmp(a->data, b->data, n);
    if (!c) c = a->len < b->len ? -1 : a->len > b->len;
    SFREE(a);
    SFREE(b);
    return v_int(sgn(c));
}
NATIVE(f_strcasecmp) {
    SARG(a, 0);
    SARG(b, 1);
    int c = strcasecmp(a->data, b->data);
    SFREE(a);
    SFREE(b);
    return v_int(sgn(c));
}
NATIVE(f_strncmp) {
    SARG(a, 0);
    SARG(b, 1);
    size_t n = (size_t)arg_int(argc, argv, 2, 0);
    int c = strncmp(a->data, b->data, n);
    SFREE(a);
    SFREE(b);
    return v_int(sgn(c));
}
NATIVE(f_strncasecmp) {
    SARG(a, 0);
    SARG(b, 1);
    int c = strncasecmp(a->data, b->data, (size_t)arg_int(argc, argv, 2, 0));
    SFREE(a);
    SFREE(b);
    return v_int(sgn(c));
}

int natcmp(const char *a, const char *b, bool icase) {
    for (;;) {
        while (isspace((uint8_t)*a)) a++;
        while (isspace((uint8_t)*b)) b++;
        if (!*a || !*b) return *a ? 1 : *b ? -1 : 0;
        if (isdigit((uint8_t)*a) && isdigit((uint8_t)*b)) {
            while (*a == '0' && isdigit((uint8_t)a[1])) a++;
            while (*b == '0' && isdigit((uint8_t)b[1])) b++;
            const char *ea = a, *eb = b;
            while (isdigit((uint8_t)*ea)) ea++;
            while (isdigit((uint8_t)*eb)) eb++;
            if (ea - a != eb - b) return ea - a < eb - b ? -1 : 1;
            int c = strncmp(a, b, ea - a);
            if (c) return sgn(c);
            a = ea;
            b = eb;
            continue;
        }
        int ca = (uint8_t)*a, cb = (uint8_t)*b;
        if (icase) ca = tolower(ca), cb = tolower(cb);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++;
        b++;
    }
}
NATIVE(f_strnatcmp) {
    SARG(a, 0);
    SARG(b, 1);
    int c = natcmp(a->data, b->data, false);
    SFREE(a);
    SFREE(b);
    return v_int(c);
}
NATIVE(f_strnatcasecmp) {
    SARG(a, 0);
    SARG(b, 1);
    int c = natcmp(a->data, b->data, true);
    SFREE(a);
    SFREE(b);
    return v_int(c);
}

NATIVE(f_str_word_count) {
    SARG(s, 0);
    int64_t fmt = arg_int(argc, argv, 1, 0);
    Arr *a = fmt ? arr_new(4) : NULL;
    int64_t n = 0;
    size_t i = 0;
    while (i < s->len) {
        while (i < s->len && !(isalpha((uint8_t)s->data[i]) || s->data[i] == '\'' || s->data[i] == '-')) i++;
        size_t st = i;
        while (i < s->len && (isalpha((uint8_t)s->data[i]) || s->data[i] == '\'' || s->data[i] == '-')) i++;
        if (i > st) {
            if (a) {
                if (fmt == 2) arr_set_int(a, st, v_str(str_new(s->data + st, i - st)));
                else arr_push(a, v_str(str_new(s->data + st, i - st)));
            }
            n++;
        }
    }
    SFREE(s);
    return a ? v_arr(a) : v_int(n);
}

NATIVE(f_strstr) {
    SARG(h, 0);
    SARG(n, 1);
    bool before = arg_bool(argc, argv, 2, false);
    const char *p = memfind(h->data, h->len, n->data, n->len, false);
    Value r = !p ? v_bool(false) : before ? v_str(str_new(h->data, p - h->data)) : v_str(str_new(p, h->data + h->len - p));
    SFREE(h);
    SFREE(n);
    return r;
}
NATIVE(f_stristr) {
    SARG(h, 0);
    SARG(n, 1);
    bool before = arg_bool(argc, argv, 2, false);
    const char *p = memfind(h->data, h->len, n->data, n->len, true);
    Value r = !p ? v_bool(false) : before ? v_str(str_new(h->data, p - h->data)) : v_str(str_new(p, h->data + h->len - p));
    SFREE(h);
    SFREE(n);
    return r;
}
NATIVE(f_strrchr) {
    SARG(h, 0);
    SARG(n, 1);
    const char *p = n->len ? memrfind(h->data, h->len, n->data, 1, false) : NULL;
    Value r = p ? v_str(str_new(p, h->data + h->len - p)) : v_bool(false);
    SFREE(h);
    SFREE(n);
    return r;
}

NATIVE(f_strtr) {
    SARG(s, 0);
    if (argc == 2) {
        Value m = ARG(1);
        if (m.t != T_ARR) {
            SFREE(s);
            return v_null();
        }
        int n = (int)m.a->count;
        Str **from = xmalloc(sizeof(Str *) * (n + 1)), **to = xmalloc(sizeof(Str *) * (n + 1));
        int k = 0;
        ARR_FOREACH(m.a, i, bk) {
            Value key = arr_key_at(m.a, i);
            from[k] = vm_to_str(vm, key);
            decref(key);
            to[k] = vm_to_str(vm, bk->v);
            if (!from[k]->len) {
                SFREE(from[k]);
                SFREE(to[k]);
                continue;
            }
            k++;
        }
        Buf b = {0};
        for (size_t i = 0; i < s->len;) {
            int best = -1;
            for (int j = 0; j < k; j++)
                if (from[j]->len <= s->len - i && !memcmp(s->data + i, from[j]->data, from[j]->len) &&
                    (best < 0 || from[j]->len > from[best]->len))
                    best = j;
            if (best >= 0) {
                buf_put(&b, to[best]->data, to[best]->len);
                i += from[best]->len;
            } else
                buf_putc(&b, s->data[i++]);
        }
        for (int j = 0; j < k; j++) SFREE(from[j]), SFREE(to[j]);
        free(from);
        free(to);
        SFREE(s);
        if (!b.s) return v_strc("");
        return v_str(buf_str(&b));
    }
    SARG(from, 1);
    SARG(to, 2);
    size_t n = from->len < to->len ? from->len : to->len;
    Str *r = str_new(s->data, s->len);
    for (size_t i = 0; i < r->len; i++) {
        for (size_t j = n; j-- > 0;)
            if (r->data[i] == from->data[j]) {
                r->data[i] = to->data[j];
                break;
            }
    }
    SFREE(s);
    SFREE(from);
    SFREE(to);
    return v_str(r);
}

static int sim(const char *a, size_t an, const char *b, size_t bn) {
    size_t best = 0, pa = 0, pb = 0;
    for (size_t i = 0; i < an; i++)
        for (size_t j = 0; j < bn; j++) {
            size_t k = 0;
            while (i + k < an && j + k < bn && a[i + k] == b[j + k]) k++;
            if (k > best) best = k, pa = i, pb = j;
        }
    if (!best) return 0;
    return (int)best + sim(a, pa, b, pb) + sim(a + pa + best, an - pa - best, b + pb + best, bn - pb - best);
}
NATIVE(f_similar_text) {
    SARG(a, 0);
    SARG(b, 1);
    int s = sim(a->data, a->len, b->data, b->len);
    if (argc > 2) {
        Value *t = ref_target(argv, 2);
        decref(*t);
        *t = v_float(a->len + b->len ? s * 2.0 * 100.0 / (a->len + b->len) : 0);
    }
    SFREE(a);
    SFREE(b);
    return v_int(s);
}
NATIVE(f_levenshtein) {
    SARG(a, 0);
    SARG(b, 1);
    size_t n = b->len;
    int *row = xmalloc(sizeof(int) * (n + 1));
    for (size_t j = 0; j <= n; j++) row[j] = (int)j;
    for (size_t i = 1; i <= a->len; i++) {
        int prev = row[0];
        row[0] = (int)i;
        for (size_t j = 1; j <= n; j++) {
            int t = row[j];
            int c = prev + (a->data[i - 1] != b->data[j - 1]);
            if (row[j] + 1 < c) c = row[j] + 1;
            if (row[j - 1] + 1 < c) c = row[j - 1] + 1;
            row[j] = c;
            prev = t;
        }
    }
    int r = row[n];
    free(row);
    SFREE(a);
    SFREE(b);
    return v_int(r);
}
NATIVE(f_soundex) {
    SARG(s, 0);
    static const char *codes = "01230120022455012623010202";
    char out[5] = "0000";
    int k = 0;
    char last = 0;
    for (size_t i = 0; i < s->len && k < 4; i++) {
        int c = toupper((uint8_t)s->data[i]);
        if (c < 'A' || c > 'Z') continue;
        char code = codes[c - 'A'];
        if (!k) {
            out[k++] = (char)c;
            last = code;
        } else if (code != last) {
            if (code != '0') out[k++] = code;
            if (c != 'H' && c != 'W') last = code;
        }
    }
    SFREE(s);
    if (!k) return v_strc("");
    return v_strc(out);
}

NATIVE(f_number_format) {
    double d = arg_float(argc, argv, 0, 0);
    int dec = (int)arg_int(argc, argv, 1, 0);
    Str *dp = argc > 2 ? arg_str(vm, argc, argv, 2) : str_c(".");
    Str *ts = argc > 3 ? arg_str(vm, argc, argv, 3) : str_c(",");
    if (dec < 0) dec = 0;
    d = php_round(d, dec);
    char tmp[400];
    snprintf(tmp, sizeof(tmp), "%.*f", dec, fabs(d));
    char *dot = strchr(tmp, '.');
    size_t ilen = dot ? (size_t)(dot - tmp) : strlen(tmp);
    Buf b = {0};
    bool neg = d < 0;
    if (neg) {
        // -0.00 prints as 0.00
        bool zero = true;
        for (char *c = tmp; *c; c++)
            if (*c >= '1' && *c <= '9') zero = false;
        if (!zero) buf_putc(&b, '-');
    }
    for (size_t i = 0; i < ilen; i++) {
        if (i && (ilen - i) % 3 == 0) buf_put(&b, ts->data, ts->len);
        buf_putc(&b, tmp[i]);
    }
    if (dot && dec > 0) {
        buf_put(&b, dp->data, dp->len);
        buf_puts(&b, dot + 1);
    }
    SFREE(dp);
    SFREE(ts);
    return v_str(buf_str(&b));
}

// --- hashing and encoding ----------------------------------------------------------------------

static const uint32_t md5_k[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
static const int md5_r[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9,
                              14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
#define ROL(x, c) (((x) << (c)) | ((x) >> (32 - (c))))

static void md5(const uint8_t *msg, size_t len, uint8_t out[16]) {
    uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476;
    size_t n = ((len + 8) / 64 + 1) * 64;
    uint8_t *m = xcalloc(n, 1);
    memcpy(m, msg, len);
    m[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    memcpy(m + n - 8, &bits, 8);
    for (size_t off = 0; off < n; off += 64) {
        uint32_t w[16];
        memcpy(w, m + off, 64);
        uint32_t a = h0, b = h1, c = h2, d = h3;
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) f = (b & c) | (~b & d), g = i;
            else if (i < 32) f = (d & b) | (~d & c), g = (5 * i + 1) % 16;
            else if (i < 48) f = b ^ c ^ d, g = (3 * i + 5) % 16;
            else f = c ^ (b | ~d), g = (7 * i) % 16;
            uint32_t t = d;
            d = c;
            c = b;
            b = b + ROL(a + f + md5_k[i] + w[g], md5_r[i]);
            a = t;
        }
        h0 += a, h1 += b, h2 += c, h3 += d;
    }
    free(m);
    memcpy(out, &h0, 4);
    memcpy(out + 4, &h1, 4);
    memcpy(out + 8, &h2, 4);
    memcpy(out + 12, &h3, 4);
}

static void sha1(const uint8_t *msg, size_t len, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    size_t n = ((len + 8) / 64 + 1) * 64;
    uint8_t *m = xcalloc(n, 1);
    memcpy(m, msg, len);
    m[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) m[n - 1 - i] = (uint8_t)(bits >> (8 * i));
    for (size_t off = 0; off < n; off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)m[off + 4 * i] << 24 | (uint32_t)m[off + 4 * i + 1] << 16 | (uint32_t)m[off + 4 * i + 2] << 8 | m[off + 4 * i + 3];
        for (int i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
            else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
            else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
            else f = b ^ c ^ d, k = 0xCA62C1D6;
            uint32_t t = ROL(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = ROL(b, 30);
            b = a;
            a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    free(m);
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 4; j++) out[4 * i + j] = (uint8_t)(h[i] >> (24 - 8 * j));
}

static Value hex_or_raw(const uint8_t *d, size_t n, bool raw) {
    if (raw) return v_str(str_new((const char *)d, n));
    Str *s = str_alloc(n * 2);
    for (size_t i = 0; i < n; i++) sprintf(s->data + 2 * i, "%02x", d[i]);
    return v_str(s);
}
NATIVE(f_md5) {
    SARG(s, 0);
    uint8_t d[16];
    md5((const uint8_t *)s->data, s->len, d);
    SFREE(s);
    return hex_or_raw(d, 16, arg_bool(argc, argv, 1, false));
}
NATIVE(f_sha1) {
    SARG(s, 0);
    uint8_t d[20];
    sha1((const uint8_t *)s->data, s->len, d);
    SFREE(s);
    return hex_or_raw(d, 20, arg_bool(argc, argv, 1, false));
}
static uint32_t crc32_of(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320 : c >> 1;
    }
    return ~c;
}
NATIVE(f_crc32) {
    SARG(s, 0);
    uint32_t c = crc32_of((const uint8_t *)s->data, s->len);
    SFREE(s);
    return v_int(c);
}
NATIVE(f_hash) {
    SARG(algo, 0);
    SARG(s, 1);
    bool raw = arg_bool(argc, argv, 2, false);
    Value r;
    if (!strcasecmp(algo->data, "md5")) {
        uint8_t d[16];
        md5((const uint8_t *)s->data, s->len, d);
        r = hex_or_raw(d, 16, raw);
    } else if (!strcasecmp(algo->data, "sha1")) {
        uint8_t d[20];
        sha1((const uint8_t *)s->data, s->len, d);
        r = hex_or_raw(d, 20, raw);
    } else if (!strcasecmp(algo->data, "crc32b")) {
        uint32_t c = crc32_of((const uint8_t *)s->data, s->len);
        uint8_t d[4] = {(uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c};
        r = hex_or_raw(d, 4, raw);
    } else {
        throw_error(vm, "ValueError", "hash(): Argument #1 ($algo) must be a valid hashing algorithm");
        r = v_null();
    }
    SFREE(algo);
    SFREE(s);
    return r;
}
NATIVE(f_hash_algos) {
    Arr *a = arr_new(3);
    arr_push(a, v_strc("md5"));
    arr_push(a, v_strc("sha1"));
    arr_push(a, v_strc("crc32b"));
    return v_arr(a);
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
NATIVE(f_base64_encode) {
    SARG(s, 0);
    Buf b = {0};
    const uint8_t *p = (const uint8_t *)s->data;
    for (size_t i = 0; i < s->len; i += 3) {
        uint32_t v = p[i] << 16 | (i + 1 < s->len ? p[i + 1] << 8 : 0) | (i + 2 < s->len ? p[i + 2] : 0);
        buf_putc(&b, b64[v >> 18]);
        buf_putc(&b, b64[(v >> 12) & 63]);
        buf_putc(&b, i + 1 < s->len ? b64[(v >> 6) & 63] : '=');
        buf_putc(&b, i + 2 < s->len ? b64[v & 63] : '=');
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}
NATIVE(f_base64_decode) {
    SARG(s, 0);
    Buf b = {0};
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        const char *q = c ? strchr(b64, c) : NULL;
        int v = c == '-' ? 62 : c == '_' ? 63 : q ? (int)(q - b64) : -1;
        if (v < 0) continue;
        acc = acc << 6 | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            buf_putc(&b, (char)(acc >> bits));
        }
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}
NATIVE(f_bin2hex) {
    SARG(s, 0);
    Value r = hex_or_raw((const uint8_t *)s->data, s->len, false);
    SFREE(s);
    return r;
}
NATIVE(f_hex2bin) {
    SARG(s, 0);
    if (s->len % 2) {
        SFREE(s);
        php_warning(vm, "hex2bin(): Hexadecimal input string must have an even length");
        return v_bool(false);
    }
    Str *r = str_alloc(s->len / 2);
    for (size_t i = 0; i < s->len / 2; i++) {
        unsigned v;
        sscanf(s->data + 2 * i, "%2x", &v);
        r->data[i] = (char)v;
    }
    r->data[r->len] = 0;
    SFREE(s);
    return v_str(r);
}
static Value urlenc(VM *vm, int argc, Value *argv, bool raw) {
    SARG(s, 0);
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        uint8_t c = (uint8_t)s->data[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || (raw && c == '~')) buf_putc(&b, (char)c);
        else if (c == ' ' && !raw) buf_putc(&b, '+');
        else buf_printf(&b, "%%%02X", c);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}
NATIVE(f_urlencode) { return urlenc(vm, argc, argv, false); }
NATIVE(f_rawurlencode) { return urlenc(vm, argc, argv, true); }
static Value urldec(VM *vm, int argc, Value *argv, bool raw) {
    SARG(s, 0);
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        if (c == '+' && !raw) buf_putc(&b, ' ');
        else if (c == '%' && i + 2 < s->len && isxdigit((uint8_t)s->data[i + 1]) && isxdigit((uint8_t)s->data[i + 2])) {
            unsigned v;
            sscanf(s->data + i + 1, "%2x", &v);
            buf_putc(&b, (char)v);
            i += 2;
        } else
            buf_putc(&b, c);
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}
NATIVE(f_urldecode) { return urldec(vm, argc, argv, false); }
NATIVE(f_rawurldecode) { return urldec(vm, argc, argv, true); }
NATIVE(f_http_build_query) {
    Value a = ARG(0);
    Buf b = {0};
    if (a.t == T_ARR) {
        ARR_FOREACH(a.a, i, bk) {
            Value k = arr_key_at(a.a, i);
            Value args[1];
            if (b.len) buf_putc(&b, '&');
            args[0] = k;
            Value ek = urlenc(vm, 1, args, false);
            args[0] = deref(bk->v);
            Value ev = urlenc(vm, 1, args, false);
            buf_put(&b, ek.s->data, ek.s->len);
            buf_putc(&b, '=');
            buf_put(&b, ev.s->data, ev.s->len);
            decref(ek);
            decref(ev);
            decref(k);
        }
    }
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_uniqid) {
    static uint64_t n;
    SARG(prefix, 0);
    Str *r = str_fmt("%s%013llx", prefix->data, (unsigned long long)(0x65f0000000000ULL + ++n * 1000 + (uint64_t)clock()));
    SFREE(prefix);
    return v_str(r);
}
NATIVE(f_str_shuffle) {
    SARG(s, 0);
    Str *r = str_new(s->data, s->len);
    extern int64_t php_rand_range(VM * vm, int64_t lo, int64_t hi);
    for (size_t i = r->len; i > 1; i--) {
        size_t j = (size_t)php_rand_range(vm, 0, i - 1);
        char t = r->data[i - 1];
        r->data[i - 1] = r->data[j];
        r->data[j] = t;
    }
    SFREE(s);
    return v_str(r);
}
NATIVE(f_count_chars) {
    SARG(s, 0);
    int64_t mode = arg_int(argc, argv, 1, 0);
    int64_t cnt[256] = {0};
    for (size_t i = 0; i < s->len; i++) cnt[(uint8_t)s->data[i]]++;
    SFREE(s);
    if (mode == 3) {
        Buf b = {0};
        for (int i = 0; i < 256; i++)
            if (cnt[i]) buf_putc(&b, (char)i);
        if (!b.s) return v_strc("");
        return v_str(buf_str(&b));
    }
    Arr *a = arr_new(16);
    for (int i = 0; i < 256; i++)
        if (mode == 0 || (mode == 1 && cnt[i]) || (mode == 2 && !cnt[i])) arr_set_int(a, i, v_int(cnt[i]));
    return v_arr(a);
}
NATIVE(f_ctype) { return v_null(); }
static Value ctype(VM *vm, int argc, Value *argv, int (*fn)(int)) {
    Value v = ARG(0);
    if (v.t != T_STR || !v.s->len) return v_bool(false);
    for (size_t i = 0; i < v.s->len; i++)
        if (!fn((uint8_t)v.s->data[i])) return v_bool(false);
    return v_bool(true);
}
NATIVE(f_ctype_digit) { return ctype(vm, argc, argv, isdigit); }
NATIVE(f_ctype_alpha) { return ctype(vm, argc, argv, isalpha); }
NATIVE(f_ctype_alnum) { return ctype(vm, argc, argv, isalnum); }
NATIVE(f_ctype_upper) { return ctype(vm, argc, argv, isupper); }
NATIVE(f_ctype_lower) { return ctype(vm, argc, argv, islower); }
NATIVE(f_ctype_space) { return ctype(vm, argc, argv, isspace); }
NATIVE(f_ctype_punct) { return ctype(vm, argc, argv, ispunct); }
NATIVE(f_ctype_xdigit) { return ctype(vm, argc, argv, isxdigit); }

// --- multibyte (UTF-8) ---------------------------------------------------------------------------

static size_t u8len(const char *s, size_t n) {
    size_t c = 0;
    for (size_t i = 0; i < n; i++)
        if (((uint8_t)s[i] & 0xC0) != 0x80) c++;
    return c;
}
// byte offset of the cp-th code point
static size_t u8off(const char *s, size_t n, size_t cp) {
    size_t i = 0, c = 0;
    while (i < n && c < cp) {
        i++;
        while (i < n && ((uint8_t)s[i] & 0xC0) == 0x80) i++;
        c++;
    }
    return i;
}
NATIVE(f_mb_strlen) {
    SARG(s, 0);
    size_t n = u8len(s->data, s->len);
    SFREE(s);
    return v_int((int64_t)n);
}
NATIVE(f_mb_substr) {
    SARG(s, 0);
    int64_t n = (int64_t)u8len(s->data, s->len), a, z;
    sub_range(n, arg_int(argc, argv, 1, 0), HAS(2), arg_int(argc, argv, 2, 0), &a, &z);
    size_t ba = u8off(s->data, s->len, a), bz = u8off(s->data, s->len, z);
    Str *r = str_new(s->data + ba, bz - ba);
    SFREE(s);
    return v_str(r);
}
NATIVE(f_mb_str_split) {
    SARG(s, 0);
    int64_t n = arg_int(argc, argv, 1, 1);
    if (n < 1) n = 1;
    Arr *a = arr_new(s->len);
    size_t i = 0;
    while (i < s->len) {
        size_t j = i + u8off(s->data + i, s->len - i, n);
        arr_push(a, v_str(str_new(s->data + i, j - i)));
        i = j;
    }
    SFREE(s);
    return v_arr(a);
}
static uint32_t u8dec(const uint8_t *s, size_t n, size_t *i) {
    uint32_t c = s[*i];
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) c &= (1 << (6 - extra)) - 1;
    (*i)++;
    while (extra-- && *i < n) c = c << 6 | (s[(*i)++] & 0x3F);
    return c;
}
static void u8enc(Buf *b, uint32_t c) {
    if (c < 0x80) buf_putc(b, (char)c);
    else if (c < 0x800) buf_putc(b, (char)(0xC0 | c >> 6)), buf_putc(b, (char)(0x80 | (c & 63)));
    else if (c < 0x10000)
        buf_putc(b, (char)(0xE0 | c >> 12)), buf_putc(b, (char)(0x80 | ((c >> 6) & 63))), buf_putc(b, (char)(0x80 | (c & 63)));
    else
        buf_putc(b, (char)(0xF0 | c >> 18)), buf_putc(b, (char)(0x80 | ((c >> 12) & 63))),
            buf_putc(b, (char)(0x80 | ((c >> 6) & 63))), buf_putc(b, (char)(0x80 | (c & 63)));
}
static uint32_t ucase(uint32_t c, bool up) {
    if (c < 128) return up ? (uint32_t)toupper((int)c) : (uint32_t)tolower((int)c);
    // Latin-1, Greek, Cyrillic
    if (up) {
        if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 32;
        if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;
        if (c >= 0x430 && c <= 0x44F) return c - 32;
        if (c >= 0x450 && c <= 0x45F) return c - 80;
    } else {
        if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 32;
        if (c >= 0x391 && c <= 0x3A9) return c + 32;
        if (c >= 0x410 && c <= 0x42F) return c + 32;
        if (c >= 0x400 && c <= 0x40F) return c + 80;
    }
    return c;
}
static Value mb_case(VM *vm, int argc, Value *argv, bool up) {
    SARG(s, 0);
    Buf b = {0};
    size_t i = 0;
    while (i < s->len) u8enc(&b, ucase(u8dec((const uint8_t *)s->data, s->len, &i), up));
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}
NATIVE(f_mb_strtoupper) { return mb_case(vm, argc, argv, true); }
NATIVE(f_mb_strtolower) { return mb_case(vm, argc, argv, false); }
NATIVE(f_mb_strpos) {
    SARG(h, 0);
    SARG(n, 1);
    int64_t off = arg_int(argc, argv, 2, 0);
    size_t bo = u8off(h->data, h->len, off);
    const char *p = memfind(h->data + bo, h->len - bo, n->data, n->len, false);
    Value r = p ? v_int((int64_t)u8len(h->data, p - h->data)) : v_bool(false);
    SFREE(h);
    SFREE(n);
    return r;
}
NATIVE(f_mb_str_pad) {
    SARG(s, 0);
    int64_t len = arg_int(argc, argv, 1, 0);
    Str *pad = argc > 2 ? arg_str(vm, argc, argv, 2) : str_c(" ");
    int64_t type = arg_int(argc, argv, 3, 1);
    int64_t cur = (int64_t)u8len(s->data, s->len);
    if (len <= cur || !pad->len) {
        SFREE(pad);
        return v_str(s);
    }
    size_t pn = u8len(pad->data, pad->len);
    size_t fill = len - cur, l = type == 0 ? fill : type == 2 ? fill / 2 : 0, r = fill - l;
    Buf b = {0};
    for (size_t i = 0; i < l; i++) {
        size_t a = u8off(pad->data, pad->len, i % pn), z = u8off(pad->data, pad->len, i % pn + 1);
        buf_put(&b, pad->data + a, z - a);
    }
    buf_put(&b, s->data, s->len);
    for (size_t i = 0; i < r; i++) {
        size_t a = u8off(pad->data, pad->len, i % pn), z = u8off(pad->data, pad->len, i % pn + 1);
        buf_put(&b, pad->data + a, z - a);
    }
    SFREE(s);
    SFREE(pad);
    return v_str(buf_str(&b));
}
NATIVE(f_mb_strrev) { return v_null(); }
NATIVE(f_mb_strwidth) {
    SARG(s, 0);
    size_t i = 0;
    int64_t w = 0;
    while (i < s->len) {
        uint32_t c = u8dec((const uint8_t *)s->data, s->len, &i);
        w += (c >= 0x1100 && (c <= 0x115F || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
                              (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFF60) || (c >= 0x1F300 && c <= 0x1FAFF))) ? 2 : 1;
    }
    SFREE(s);
    return v_int(w);
}
NATIVE(f_mb_internal_encoding) { return argc ? v_bool(true) : v_strc("UTF-8"); }
NATIVE(f_mb_chr) {
    Buf b = {0};
    u8enc(&b, (uint32_t)arg_int(argc, argv, 0, 0));
    return v_str(buf_str(&b));
}
NATIVE(f_mb_ord) {
    SARG(s, 0);
    size_t i = 0;
    Value r = s->len ? v_int(u8dec((const uint8_t *)s->data, s->len, &i)) : v_bool(false);
    SFREE(s);
    return r;
}
NATIVE(f_utf8_identity) { return v_str(arg_str(vm, argc, argv, 0)); }
NATIVE(f_mb_convert_case) {
    SARG(s, 0);
    int64_t mode = arg_int(argc, argv, 1, 0);
    Buf b = {0};
    size_t i = 0;
    bool start = true;
    while (i < s->len) {
        uint32_t c = u8dec((const uint8_t *)s->data, s->len, &i);
        uint32_t o = mode == 0 ? ucase(c, true) : mode == 1 ? ucase(c, false) : ucase(c, start);
        if (mode == 2 && !start) o = ucase(c, false);
        u8enc(&b, o);
        start = c == ' ' || c == '\t' || c == '\n' || c == '-';
    }
    SFREE(s);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

// --- regular expressions --------------------------------------------------------------------------

#define MAXG 64

static Regex *pattern(VM *vm, Value p) {
    Str *s = vm_to_str(vm, p);
    Regex *re = re_cached(vm, s);
    SFREE(s);
    return re;
}

static Arr *match_array(Regex *re, Str *s, int *caps, int64_t flags, bool trim_unmatched) {
    int ng = re_ngroups(re);
    Arr *m = arr_new(ng);
    int last = ng - 1;
    if (trim_unmatched)
        while (last > 0 && caps[2 * last] < 0) last--;
    for (int g = 0; g <= last; g++) {
        Value v;
        if (caps[2 * g] < 0) v = (flags & 512) ? v_null() : v_strc(""); // PREG_UNMATCHED_AS_NULL
        else v = v_str(str_new(s->data + caps[2 * g], caps[2 * g + 1] - caps[2 * g]));
        if (flags & 256) { // PREG_OFFSET_CAPTURE
            Arr *pair = arr_new(2);
            arr_push(pair, v);
            arr_push(pair, v_int(caps[2 * g]));
            v = v_arr(pair);
        }
        const char *name = re_group_name(re, g);
        if (name) arr_set_cs(m, name, copy_val(v));
        arr_set_int(m, g, v);
    }
    return m;
}

static int do_match(VM *vm, Regex *re, Str *s, size_t start, int *caps) {
    int r = re_match(re, s->data, s->len, start, caps);
    if (r < 0) {
        php_warning(vm, "preg_match(): Backtrack limit exhausted");
    }
    return r;
}

NATIVE(f_preg_match) {
    Regex *re = pattern(vm, ARG(0));
    if (!re) return v_bool(false);
    SARG(s, 1);
    int64_t flags = arg_int(argc, argv, 3, 0), off = arg_int(argc, argv, 4, 0);
    int ng = re_ngroups(re);
    int *caps = xmalloc(sizeof(int) * 2 * ng);
    if (off < 0) off += s->len;
    if (off < 0) off = 0;
    int r = (size_t)off <= s->len ? do_match(vm, re, s, off, caps) : 0;
    if (argc > 2) {
        Value *t = ref_target(argv, 2);
        decref(*t);
        *t = r == 1 ? v_arr(match_array(re, s, caps, flags, !(flags & 512))) : v_arr(arr_new(0));
    }
    free(caps);
    SFREE(s);
    return r < 0 ? v_bool(false) : v_int(r);
}

NATIVE(f_preg_match_all) {
    Regex *re = pattern(vm, ARG(0));
    if (!re) return v_bool(false);
    SARG(s, 1);
    int64_t flags = arg_int(argc, argv, 3, 1); // PREG_PATTERN_ORDER
    if (!(flags & 3)) flags |= 1;
    int ng = re_ngroups(re);
    int *caps = xmalloc(sizeof(int) * 2 * ng);
    Arr *res = arr_new(ng);
    if (flags & 1) {
        for (int g = 0; g < ng; g++) {
            const char *name = re_group_name(re, g);
            if (name) arr_set_cs(res, name, v_arr(arr_new(4)));
            arr_set_int(res, g, v_arr(arr_new(4)));
        }
    }
    int64_t count = 0;
    size_t pos = 0;
    while (pos <= s->len) {
        int r = do_match(vm, re, s, pos, caps);
        if (r != 1) break;
        count++;
        if (flags & 1) {
            for (int g = 0; g < ng; g++) {
                Value v = caps[2 * g] < 0 ? ((flags & 512) ? v_null() : v_strc(""))
                                          : v_str(str_new(s->data + caps[2 * g], caps[2 * g + 1] - caps[2 * g]));
                if (flags & 256) {
                    Arr *pair = arr_new(2);
                    arr_push(pair, v);
                    arr_push(pair, v_int(caps[2 * g]));
                    v = v_arr(pair);
                }
                const char *name = re_group_name(re, g);
                if (name) arr_push(arr_sep(arr_get_cs(res, name)), copy_val(v));
                arr_push(arr_sep(arr_get_int(res, g)), v);
            }
        } else
            arr_push(res, v_arr(match_array(re, s, caps, flags, false)));
        pos = caps[1] > caps[0] ? (size_t)caps[1] : (size_t)caps[1] + 1;
    }
    if (argc > 2) {
        Value *t = ref_target(argv, 2);
        decref(*t);
        *t = v_arr(res);
    } else
        decref(v_arr(res));
    free(caps);
    SFREE(s);
    return v_int(count);
}

// expands $1, \1, ${1} in a replacement
static void expand_repl(Buf *b, Str *rep, Str *s, int *caps, int ng) {
    for (size_t i = 0; i < rep->len; i++) {
        char c = rep->data[i];
        if ((c == '$' || c == '\\') && i + 1 < rep->len) {
            size_t j = i + 1;
            bool brace = c == '$' && rep->data[j] == '{';
            if (brace) j++;
            if (j < rep->len && isdigit((uint8_t)rep->data[j])) {
                int g = rep->data[j++] - '0';
                if (j < rep->len && isdigit((uint8_t)rep->data[j]) && g * 10 + rep->data[j] - '0' < ng) g = g * 10 + rep->data[j++] - '0';
                if (brace) {
                    if (j < rep->len && rep->data[j] == '}') j++;
                }
                if (g < ng && caps[2 * g] >= 0) buf_put(b, s->data + caps[2 * g], caps[2 * g + 1] - caps[2 * g]);
                i = j - 1;
                continue;
            }
            if (c == '\\' && rep->data[j] == '\\') {
                buf_putc(b, '\\');
                i = j;
                continue;
            }
        }
        buf_putc(b, c);
    }
}

// one pattern over one subject; repl is a string or (callback non-null) a callable
static Str *preg_replace_one(VM *vm, Regex *re, Str *s, Str *rep, Value callback, int64_t limit, int64_t *count, int64_t flags) {
    int ng = re_ngroups(re);
    int *caps = xmalloc(sizeof(int) * 2 * ng);
    Buf b = {0};
    size_t pos = 0, copied = 0;
    int64_t n = 0;
    while (pos <= s->len && (limit < 0 || n < limit)) {
        int r = do_match(vm, re, s, pos, caps);
        if (r != 1) break;
        buf_put(&b, s->data + copied, caps[0] - copied);
        if (callback.t != T_UNDEF) {
            Value m = v_arr(match_array(re, s, caps, flags, true));
            Value out;
            if (!vm_call(vm, callback, 1, &m, &out)) {
                decref(m);
                free(caps);
                free(b.s);
                return NULL;
            }
            decref(m);
            Str *os = vm_to_str(vm, out);
            buf_put(&b, os->data, os->len);
            SFREE(os);
            decref(out);
        } else
            expand_repl(&b, rep, s, caps, ng);
        n++;
        copied = caps[1];
        if (caps[1] == caps[0]) {
            if ((size_t)caps[1] < s->len) buf_putc(&b, s->data[caps[1]]);
            copied = caps[1] + 1;
            pos = caps[1] + 1;
        } else
            pos = caps[1];
    }
    if (copied < s->len) buf_put(&b, s->data + copied, s->len - copied);
    *count += n;
    free(caps);
    if (!b.s) return str_c("");
    return buf_str(&b);
}

static Value preg_replace_impl(VM *vm, int argc, Value *argv, bool cb) {
    Value pat = ARG(0), rep = ARG(1), subj = ARG(2);
    int64_t limit = HAS(3) ? arg_int(argc, argv, 3, -1) : -1;
    int64_t count = 0;
    int64_t flags = cb ? arg_int(argc, argv, 5, 0) : 0;
    Value result;
    Arr *subjects = subj.t == T_ARR ? subj.a : NULL;
    Arr *out = subjects ? arr_new(subjects->count) : NULL;
    uint32_t n = subjects ? subjects->used : 1;
    result = v_null();
    for (uint32_t si = 0; si < n; si++) {
        Value sv = subjects ? subjects->b[si].v : subj;
        if (subjects && sv.t == T_UNDEF) continue;
        Str *cur = vm_to_str(vm, sv);
        bool failed = false;
        if (pat.t == T_ARR) {
            uint32_t ri = 0;
            ARR_FOREACH(pat.a, pi, pbk) {
                Regex *re = pattern(vm, pbk->v);
                if (!re) {
                    failed = true;
                    break;
                }
                Str *r = NULL;
                if (cb) r = preg_replace_one(vm, re, cur, NULL, rep, limit, &count, flags);
                else {
                    Str *rs;
                    if (rep.t == T_ARR) {
                        ri = arr_next_live(rep.a, ri);
                        rs = ri < rep.a->used ? vm_to_str(vm, rep.a->b[ri++].v) : str_c("");
                    } else
                        rs = vm_to_str(vm, rep);
                    r = preg_replace_one(vm, re, cur, rs, v_undef(), limit, &count, 0);
                    SFREE(rs);
                }
                SFREE(cur);
                cur = r;
                if (!cur) {
                    failed = true;
                    break;
                }
            }
        } else {
            Regex *re = pattern(vm, pat);
            Str *r = NULL;
            if (re) {
                if (cb) r = preg_replace_one(vm, re, cur, NULL, rep, limit, &count, flags);
                else {
                    Str *rs = vm_to_str(vm, rep);
                    r = preg_replace_one(vm, re, cur, rs, v_undef(), limit, &count, 0);
                    SFREE(rs);
                }
            }
            SFREE(cur);
            cur = r;
            if (!cur) failed = true;
        }
        if (failed) {
            if (cur) SFREE(cur);
            if (out) decref(v_arr(out));
            return v_null();
        }
        if (out) {
            Value k = arr_key_at(subjects, si);
            arr_set(out, k, v_str(cur));
            decref(k);
        } else
            result = v_str(cur);
    }
    if (argc > 4) {
        Value *t = ref_target(argv, 4);
        decref(*t);
        *t = v_int(count);
    }
    return out ? v_arr(out) : result;
}
NATIVE(f_preg_replace) { return preg_replace_impl(vm, argc, argv, false); }
NATIVE(f_preg_replace_callback) { return preg_replace_impl(vm, argc, argv, true); }

NATIVE(f_preg_split) {
    Regex *re = pattern(vm, ARG(0));
    if (!re) return v_bool(false);
    SARG(s, 1);
    int64_t limit = HAS(2) ? arg_int(argc, argv, 2, -1) : -1;
    if (limit == 0) limit = -1;
    int64_t flags = arg_int(argc, argv, 3, 0);
    bool no_empty = flags & 1, delim = flags & 2, offs = flags & 4;
    int ng = re_ngroups(re);
    int *caps = xmalloc(sizeof(int) * 2 * ng);
    Arr *a = arr_new(4);
    size_t pos = 0, last = 0;
#define PUSH_PIECE(st, en)                                                     \
    do {                                                                       \
        if (!(no_empty && (en) == (st))) {                                     \
            Value pv = v_str(str_new(s->data + (st), (en) - (st)));            \
            if (offs) {                                                        \
                Arr *pr = arr_new(2);                                          \
                arr_push(pr, pv);                                              \
                arr_push(pr, v_int(st));                                       \
                pv = v_arr(pr);                                                \
            }                                                                  \
            arr_push(a, pv);                                                   \
        }                                                                      \
    } while (0)
    while (pos <= s->len && (limit < 0 || (int64_t)a->count < limit - 1)) {
        int r = do_match(vm, re, s, pos, caps);
        if (r != 1) break;
        if (caps[1] == caps[0]) {
            if ((size_t)caps[0] >= s->len) break;
            if ((size_t)caps[0] == last) {
                // an empty match at the start of a piece: move on one character
                pos = caps[0] + 1;
                if (no_empty || caps[0] == 0) continue;
            }
        }
        PUSH_PIECE(last, (size_t)caps[0]);
        if (delim)
            for (int g = 1; g < ng; g++)
                if (caps[2 * g] >= 0 && !(no_empty && caps[2 * g + 1] == caps[2 * g])) PUSH_PIECE((size_t)caps[2 * g], (size_t)caps[2 * g + 1]);
        last = caps[1];
        pos = caps[1] > caps[0] ? (size_t)caps[1] : (size_t)caps[1] + 1;
    }
    PUSH_PIECE(last, s->len);
#undef PUSH_PIECE
    free(caps);
    SFREE(s);
    return v_arr(a);
}

NATIVE(f_preg_quote) {
    SARG(s, 0);
    Str *d = argc > 1 && HAS(1) ? arg_str(vm, argc, argv, 1) : NULL;
    Buf b = {0};
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        if (strchr(".\\+*?[^]$(){}=!<>|:-#/", c) && c && (c != '/' || (d && d->len && d->data[0] == '/')))
            buf_putc(&b, '\\');
        else if (d && d->len && c == d->data[0])
            buf_putc(&b, '\\');
        if (c == 0) {
            buf_puts(&b, "\\000");
            continue;
        }
        buf_putc(&b, c);
    }
    SFREE(s);
    if (d) SFREE(d);
    if (!b.s) return v_strc("");
    return v_str(buf_str(&b));
}

NATIVE(f_preg_grep) {
    Regex *re = pattern(vm, ARG(0));
    Value a = ARG(1);
    if (!re || a.t != T_ARR) return v_bool(false);
    bool invert = arg_int(argc, argv, 2, 0) & 1;
    int *caps = xmalloc(sizeof(int) * 2 * re_ngroups(re));
    Arr *out = arr_new(4);
    ARR_FOREACH(a.a, i, bk) {
        Str *s = vm_to_str(vm, bk->v);
        int r = re_match(re, s->data, s->len, 0, caps);
        if ((r == 1) != invert) {
            Value k = arr_key_at(a.a, i);
            arr_set(out, k, copy_val(bk->v));
            decref(k);
        }
        SFREE(s);
    }
    free(caps);
    return v_arr(out);
}
NATIVE(f_preg_last_error) { return v_int(0); }
NATIVE(f_preg_last_error_msg) { return v_strc("No error"); }

// --- serialize -------------------------------------------------------------------------------------

static void ser(VM *vm, Buf *b, Value v) {
    v = deref(v);
    switch (v.t) {
    case T_NULL:
    case T_UNDEF: buf_puts(b, "N;"); break;
    case T_BOOL: buf_printf(b, "b:%d;", v.b); break;
    case T_INT: buf_printf(b, "i:%lld;", (long long)v.i); break;
    case T_FLOAT:
        buf_puts(b, "d:");
        fmt_double(b, v.d, -1);
        buf_putc(b, ';');
        break;
    case T_STR:
        buf_printf(b, "s:%zu:\"", v.s->len);
        buf_put(b, v.s->data, v.s->len);
        buf_puts(b, "\";");
        break;
    case T_ARR:
    case T_OBJ: {
        Arr *a = v.t == T_ARR ? v.a : v.o->props;
        if (v.t == T_OBJ) buf_printf(b, "O:%zu:\"%s\":%u:{", v.o->cls->name->len, v.o->cls->name->data, a->count);
        else buf_printf(b, "a:%u:{", a->count);
        ARR_FOREACH(a, i, bk) {
            Value k = arr_key_at(a, i);
            ser(vm, b, k);
            decref(k);
            ser(vm, b, bk->v);
        }
        buf_putc(b, '}');
        break;
    }
    default: buf_puts(b, "N;");
    }
}
NATIVE(f_serialize) {
    Buf b = {0};
    ser(vm, &b, ARG(0));
    return v_str(buf_str(&b));
}

static bool unser(VM *vm, const char **pp, const char *e, Value *out) {
    const char *p = *pp;
    if (p >= e) return false;
    char t = *p;
    if (t == 'N') {
        *out = v_null();
        *pp = p + 2;
        return true;
    }
    if (p + 2 > e || p[1] != ':') return false;
    p += 2;
    switch (t) {
    case 'b':
    case 'i': {
        char *end;
        long long n = strtoll(p, &end, 10);
        *out = t == 'b' ? v_bool(n != 0) : v_int(n);
        *pp = end + 1;
        return true;
    }
    case 'd': {
        char *end;
        double d = strtod(p, &end);
        if (!strncmp(p, "INF", 3)) d = INFINITY, end = (char *)p + 3;
        else if (!strncmp(p, "-INF", 4)) d = -INFINITY, end = (char *)p + 4;
        else if (!strncmp(p, "NAN", 3)) d = NAN, end = (char *)p + 3;
        *out = v_float(d);
        *pp = end + 1;
        return true;
    }
    case 's': {
        char *end;
        size_t n = strtoul(p, &end, 10);
        p = end + 2;
        if (p + n + 2 > e) return false;
        *out = v_str(str_new(p, n));
        *pp = p + n + 2;
        return true;
    }
    case 'a':
    case 'O': {
        Class *cls = NULL;
        if (t == 'O') {
            char *end;
            size_t n = strtoul(p, &end, 10);
            p = end + 2;
            Str *cn = str_new(p, n);
            cls = class_find(vm, cn, true);
            SFREE(cn);
            p += n + 2;
            if (!cls) cls = vm->stdclass;
        }
        char *end;
        size_t n = strtoul(p, &end, 10);
        p = end + 2;
        Arr *a = arr_new(n);
        for (size_t i = 0; i < n; i++) {
            Value k, v;
            if (!unser(vm, &p, e, &k)) {
                decref(v_arr(a));
                return false;
            }
            if (!unser(vm, &p, e, &v)) {
                decref(k);
                decref(v_arr(a));
                return false;
            }
            arr_set(a, k, v);
            decref(k);
        }
        p++; // }
        if (cls) {
            class_init(vm, cls);
            Obj *o = obj_new(vm, cls);
            ARR_FOREACH(a, i, bk) {
                Value k = arr_key_at(a, i);
                arr_set(o->props, k, copy_val(bk->v));
                decref(k);
            }
            decref(v_arr(a));
            *out = v_obj(o);
        } else
            *out = v_arr(a);
        *pp = p;
        return true;
    }
    }
    return false;
}
NATIVE(f_unserialize) {
    SARG(s, 0);
    const char *p = s->data;
    Value r;
    if (!unser(vm, &p, s->data + s->len, &r)) r = v_bool(false);
    SFREE(s);
    return r;
}

// --- tables ---------------------------------------------------------------------------------------

static const NativeDef str_defs[] = {
    {"strlen", f_strlen}, {"strtolower", f_strtolower}, {"strtoupper", f_strtoupper}, {"ucfirst", f_ucfirst},
    {"lcfirst", f_lcfirst}, {"ucwords", f_ucwords}, {"trim", f_trim}, {"ltrim", f_ltrim}, {"rtrim", f_rtrim},
    {"chop", f_rtrim}, {"str_repeat", f_str_repeat}, {"str_pad", f_str_pad}, {"str_split", f_str_split},
    {"strrev", f_strrev}, {"strpos", f_strpos}, {"stripos", f_stripos}, {"strrpos", f_strrpos},
    {"strripos", f_strripos}, {"str_contains", f_str_contains}, {"str_starts_with", f_str_starts_with},
    {"str_ends_with", f_str_ends_with}, {"substr", f_substr}, {"substr_count", f_substr_count},
    {"substr_replace", f_substr_replace}, {"str_replace", f_str_replace, 8}, {"str_ireplace", f_str_ireplace, 8},
    {"implode", f_implode}, {"join", f_implode}, {"explode", f_explode}, {"nl2br", f_nl2br},
    {"htmlspecialchars", f_htmlspecialchars}, {"htmlentities", f_htmlspecialchars},
    {"html_entity_decode", f_html_entity_decode}, {"htmlspecialchars_decode", f_html_entity_decode},
    {"strip_tags", f_strip_tags}, {"addslashes", f_addslashes}, {"stripslashes", f_stripslashes}, {"chr", f_chr},
    {"ord", f_ord}, {"wordwrap", f_wordwrap}, {"chunk_split", f_chunk_split}, {"strcmp", f_strcmp},
    {"strcasecmp", f_strcasecmp}, {"strncmp", f_strncmp}, {"strncasecmp", f_strncasecmp}, {"strcoll", f_strcmp},
    {"strnatcmp", f_strnatcmp}, {"strnatcasecmp", f_strnatcasecmp}, {"str_word_count", f_str_word_count},
    {"strstr", f_strstr}, {"strchr", f_strstr}, {"stristr", f_stristr}, {"strrchr", f_strrchr}, {"strtr", f_strtr},
    {"similar_text", f_similar_text, 4}, {"levenshtein", f_levenshtein}, {"soundex", f_soundex},
    {"number_format", f_number_format}, {"md5", f_md5}, {"sha1", f_sha1}, {"crc32", f_crc32}, {"hash", f_hash},
    {"hash_algos", f_hash_algos}, {"base64_encode", f_base64_encode}, {"base64_decode", f_base64_decode},
    {"bin2hex", f_bin2hex}, {"hex2bin", f_hex2bin}, {"urlencode", f_urlencode}, {"rawurlencode", f_rawurlencode},
    {"urldecode", f_urldecode}, {"rawurldecode", f_rawurldecode}, {"http_build_query", f_http_build_query},
    {"uniqid", f_uniqid}, {"str_shuffle", f_str_shuffle}, {"count_chars", f_count_chars},
    {"ctype_digit", f_ctype_digit}, {"ctype_alpha", f_ctype_alpha}, {"ctype_alnum", f_ctype_alnum},
    {"ctype_upper", f_ctype_upper}, {"ctype_lower", f_ctype_lower}, {"ctype_space", f_ctype_space},
    {"ctype_punct", f_ctype_punct}, {"ctype_xdigit", f_ctype_xdigit}, {"mb_strlen", f_mb_strlen},
    {"mb_substr", f_mb_substr}, {"mb_str_split", f_mb_str_split}, {"mb_strtoupper", f_mb_strtoupper},
    {"mb_strtolower", f_mb_strtolower}, {"mb_strpos", f_mb_strpos}, {"mb_str_pad", f_mb_str_pad},
    {"mb_strwidth", f_mb_strwidth}, {"mb_internal_encoding", f_mb_internal_encoding}, {"mb_chr", f_mb_chr},
    {"mb_ord", f_mb_ord}, {"mb_convert_case", f_mb_convert_case}, {"utf8_encode", f_utf8_identity},
    {"utf8_decode", f_utf8_identity}, {"preg_match", f_preg_match, 4}, {"preg_match_all", f_preg_match_all, 4},
    {"preg_replace", f_preg_replace, 16}, {"preg_replace_callback", f_preg_replace_callback, 16},
    {"preg_split", f_preg_split}, {"preg_quote", f_preg_quote}, {"preg_grep", f_preg_grep},
    {"preg_last_error", f_preg_last_error}, {"preg_last_error_msg", f_preg_last_error_msg},
    {"serialize", f_serialize}, {"unserialize", f_unserialize}, {NULL, NULL},
};

void register_lib_str(VM *vm) {
    (void)f_ctype;
    (void)f_mb_strrev;
    register_table(vm, str_defs);
    define_const(vm, "STR_PAD_RIGHT", v_int(1));
    define_const(vm, "STR_PAD_LEFT", v_int(0));
    define_const(vm, "STR_PAD_BOTH", v_int(2));
    define_const(vm, "ENT_QUOTES", v_int(3));
    define_const(vm, "ENT_COMPAT", v_int(2));
    define_const(vm, "ENT_NOQUOTES", v_int(0));
    define_const(vm, "ENT_HTML401", v_int(0));
    define_const(vm, "ENT_HTML5", v_int(48));
    define_const(vm, "ENT_SUBSTITUTE", v_int(8));
    define_const(vm, "PREG_PATTERN_ORDER", v_int(1));
    define_const(vm, "PREG_SET_ORDER", v_int(2));
    define_const(vm, "PREG_OFFSET_CAPTURE", v_int(256));
    define_const(vm, "PREG_UNMATCHED_AS_NULL", v_int(512));
    define_const(vm, "PREG_SPLIT_NO_EMPTY", v_int(1));
    define_const(vm, "PREG_SPLIT_DELIM_CAPTURE", v_int(2));
    define_const(vm, "PREG_SPLIT_OFFSET_CAPTURE", v_int(4));
    define_const(vm, "PREG_GREP_INVERT", v_int(1));
    define_const(vm, "MB_CASE_UPPER", v_int(0));
    define_const(vm, "MB_CASE_LOWER", v_int(1));
    define_const(vm, "MB_CASE_TITLE", v_int(2));
}
