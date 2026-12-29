// The methods of the built-in types: str, list, tuple, dict, set, int,
// float, bytes, range, files, generators, properties.
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "names.h"

#define M(name) static Obj *name(Obj *self, int argc, Obj **argv, Obj *kw)
#define ARGS(fname, lo, hi) if (check_args(fname, argc, lo, hi)) return NULL
extern Obj *new_bytearray(const void *s, int64_t n);
extern Obj *ascii_repr(Obj *o);
extern int list_extend(Obj *l, Obj *it);

static int64_t arg_int(Obj *o, int *err) { return index_of(o, err); }

// start/end arguments of find, count, startswith... (code points), clipped
static int get_range(int argc, Obj **argv, int first, int64_t len, int64_t *start, int64_t *end) {
    *start = 0;
    *end = len;
    int err = 0;
    if (argc > first && argv[first] != None) {
        *start = arg_int(argv[first], &err);
        if (err) return -1;
        if (*start < 0) *start += len;
        if (*start < 0) *start = 0;
    }
    if (argc > first + 1 && argv[first + 1] != None) {
        *end = arg_int(argv[first + 1], &err);
        if (err) return -1;
        if (*end < 0) *end += len;
        if (*end < 0) *end = 0;
    }
    if (*end > len) *end = len;
    return 0;
}

// --- str ---

static Obj *need_str(Obj *o, const char *what) {
    if (!IS(o, str)) return raise(TypeError, "%s arg must be None or str", what);
    return o;
}

// byte offset of the first occurrence at or after byte 'from', or -1
static int64_t bfind(Obj *s, Obj *sub, int64_t from, int64_t to) {
    if (S(sub)->len == 0) return from <= to ? from : -1;
    if (to - from < S(sub)->len) return -1;
    char *p = memmem(S(s)->s + from, to - from, S(sub)->s, S(sub)->len);
    return p ? p - S(s)->s : -1;
}

static int64_t brfind(Obj *s, Obj *sub, int64_t from, int64_t to) {
    int64_t n = S(sub)->len;
    if (to - from < n) return -1;
    for (int64_t i = to - n; i >= from; i--)
        if (!memcmp(S(s)->s + i, S(sub)->s, n)) return i;
    return -1;
}

static int64_t byte_to_cp(Obj *s, int64_t b) {
    if (S(s)->len == S(s)->clen) return b;
    return utf8_count(S(s)->s, b);
}

int64_t str_find(Obj *s, Obj *sub, int64_t start, int64_t end) {
    int64_t bs = str_cp_offset(s, start), be = str_cp_offset(s, end);
    int64_t r = bfind(s, sub, bs, be);
    return r < 0 ? -1 : byte_to_cp(s, r);
}

static Obj *find_impl(Obj *self, int argc, Obj **argv, int rev, int raise_missing, const char *name) {
    if (check_args(name, argc, 1, 3)) return NULL;
    if (!IS(argv[0], str)) return raise(TypeError, "must be str, not %s", type_name(argv[0]));
    int64_t start, end;
    if (get_range(argc, argv, 1, S(self)->clen, &start, &end)) return NULL;
    int64_t r = -1;
    if (start <= end) {
        int64_t bs = str_cp_offset(self, start), be = str_cp_offset(self, end);
        r = rev ? brfind(self, argv[0], bs, be) : bfind(self, argv[0], bs, be);
        if (r >= 0) r = byte_to_cp(self, r);
    }
    if (r < 0 && raise_missing) return raise(ValueError, "substring not found");
    return new_int(r);
}
M(str_find_m) { return find_impl(self, argc, argv, 0, 0, "find"); }
M(str_rfind) { return find_impl(self, argc, argv, 1, 0, "rfind"); }
M(str_index_m) { return find_impl(self, argc, argv, 0, 1, "index"); }
M(str_rindex) { return find_impl(self, argc, argv, 1, 1, "rindex"); }

M(str_count) {
    ARGS("count", 1, 3);
    if (!IS(argv[0], str)) return raise(TypeError, "must be str, not %s", type_name(argv[0]));
    int64_t start, end;
    if (get_range(argc, argv, 1, S(self)->clen, &start, &end)) return NULL;
    if (start > end) return new_int(0);
    int64_t bs = str_cp_offset(self, start), be = str_cp_offset(self, end);
    if (!S(argv[0])->len) return new_int(utf8_count(S(self)->s + bs, be - bs) + 1);
    int64_t n = 0, p = bs;
    while ((p = bfind(self, argv[0], p, be)) >= 0) {
        n++;
        p += S(argv[0])->len;
    }
    return new_int(n);
}

static Obj *starts_ends(Obj *self, int argc, Obj **argv, int ends, const char *name) {
    if (check_args(name, argc, 1, 3)) return NULL;
    int64_t start, end;
    if (get_range(argc, argv, 1, S(self)->clen, &start, &end)) return NULL;
    int64_t bs = str_cp_offset(self, start), be = str_cp_offset(self, end);
    Obj *p = argv[0];
    Obj **items = &p;
    int64_t n = 1;
    if (IS(p, tuple)) {
        items = T(p)->items;
        n = T(p)->n;
    }
    for (int64_t i = 0; i < n; i++) {
        Obj *x = items[i];
        if (!IS(x, str))
            return raise(TypeError, "%s first arg must be str or a tuple of str, not %s", name, type_name(x));
        int64_t xl = S(x)->len;
        if (start > S(self)->clen || be - bs < xl) continue;
        if (!ends ? !memcmp(S(self)->s + bs, S(x)->s, xl) : !memcmp(S(self)->s + be - xl, S(x)->s, xl)) return True;
    }
    return False;
}
M(str_startswith) { return starts_ends(self, argc, argv, 0, "startswith"); }
M(str_endswith) { return starts_ends(self, argc, argv, 1, "endswith"); }

static int is_ws(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == 0x1c || c == 0x1d || c == 0x1e || c == 0x1f; }

static Obj *split_impl(Obj *self, int argc, Obj **argv, Obj *kw, int rev) {
    Obj *sep = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "sep");
    Obj *ms = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "maxsplit");
    int64_t maxsplit = -1;
    int err = 0;
    if (ms) {
        maxsplit = arg_int(ms, &err);
        if (err) return NULL;
    }
    Obj *out = new_list(0);
    const char *s = S(self)->s;
    int64_t n = S(self)->len;
    if (!sep || sep == None) {
        if (!rev) {
            int64_t i = 0;
            while (1) {
                while (i < n && is_ws((unsigned char)s[i])) i++;
                if (i >= n) break;
                if (maxsplit == 0) {
                    int64_t e = n;
                    while (e > i && is_ws((unsigned char)s[e - 1])) e--;
                    list_append(out, new_str(s + i, e - i));
                    break;
                }
                int64_t j = i;
                while (j < n && !is_ws((unsigned char)s[j])) j++;
                list_append(out, new_str(s + i, j - i));
                if (maxsplit > 0) maxsplit--;
                i = j;
            }
        } else {
            int64_t i = n;
            while (1) {
                while (i > 0 && is_ws((unsigned char)s[i - 1])) i--;
                if (i <= 0) break;
                if (maxsplit == 0) {
                    int64_t b = 0;
                    while (b < i && is_ws((unsigned char)s[b])) b++;
                    list_insert(out, 0, new_str(s + b, i - b));
                    break;
                }
                int64_t j = i;
                while (j > 0 && !is_ws((unsigned char)s[j - 1])) j--;
                list_insert(out, 0, new_str(s + j, i - j));
                if (maxsplit > 0) maxsplit--;
                i = j;
            }
        }
        return out;
    }
    if (!need_str(sep, "sep")) return NULL;
    int64_t sl = S(sep)->len;
    if (!sl) return raise(ValueError, "empty separator");
    if (!rev) {
        int64_t i = 0;
        while (maxsplit != 0) {
            int64_t p = bfind(self, sep, i, n);
            if (p < 0) break;
            list_append(out, new_str(s + i, p - i));
            i = p + sl;
            if (maxsplit > 0) maxsplit--;
        }
        list_append(out, new_str(s + i, n - i));
    } else {
        int64_t e = n;
        while (maxsplit != 0) {
            int64_t p = brfind(self, sep, 0, e);
            if (p < 0) break;
            list_insert(out, 0, new_str(s + p + sl, e - p - sl));
            e = p;
            if (maxsplit > 0) maxsplit--;
        }
        list_insert(out, 0, new_str(s, e));
    }
    return out;
}
M(str_split) { return split_impl(self, argc, argv, kw, 0); }
M(str_rsplit) { return split_impl(self, argc, argv, kw, 1); }

M(str_splitlines) {
    Obj *ke = argc ? argv[0] : kwarg(argc, argv, kw, "keepends");
    int keep = ke ? truthy(ke) : 0;
    Obj *out = new_list(0);
    const char *s = S(self)->s;
    int64_t n = S(self)->len, i = 0;
    while (i < n) {
        int64_t j = i;
        while (j < n && s[j] != '\n' && s[j] != '\r' && s[j] != '\v' && s[j] != '\f' && s[j] != 0x1c && s[j] != 0x1d && s[j] != 0x1e) j++;
        int64_t e = j;
        if (j < n) {
            if (s[j] == '\r' && j + 1 < n && s[j + 1] == '\n') j += 2;
            else j++;
        }
        list_append(out, new_str(s + i, (keep ? j : e) - i));
        i = j;
    }
    return out;
}

static Obj *strip_impl(Obj *self, int argc, Obj **argv, int left, int right) {
    if (check_args("strip", argc, 0, 1)) return NULL;
    const char *s = S(self)->s;
    int64_t a = 0, b = S(self)->len;
    if (!argc || argv[0] == None) {
        if (left) while (a < b && is_ws((unsigned char)s[a])) a++;
        if (right) while (b > a && is_ws((unsigned char)s[b - 1])) b--;
    } else {
        if (!IS(argv[0], str)) return raise(TypeError, "strip arg must be None or str");
        Obj *chars = argv[0];
        if (S(chars)->len == S(chars)->clen) {
            if (left) while (a < b && memchr(S(chars)->s, s[a], S(chars)->len)) a++;
            if (right) while (b > a && memchr(S(chars)->s, s[b - 1], S(chars)->len)) b--;
        } else {
            // multi-byte characters: compare whole code points
            while (left && a < b) {
                int64_t k = a;
                utf8_decode(s, b, &k);
                if (!memmem(S(chars)->s, S(chars)->len, s + a, k - a)) break;
                a = k;
            }
            while (right && b > a) {
                int64_t k = b - 1;
                while (k > a && ((unsigned char)s[k] & 0xc0) == 0x80) k--;
                if (!memmem(S(chars)->s, S(chars)->len, s + k, b - k)) break;
                b = k;
            }
        }
    }
    if (a == 0 && b == S(self)->len) return self;
    return new_str(s + a, b - a);
}
M(str_strip) { return strip_impl(self, argc, argv, 1, 1); }
M(str_lstrip) { return strip_impl(self, argc, argv, 1, 0); }
M(str_rstrip) { return strip_impl(self, argc, argv, 0, 1); }

static Obj *map_chars(Obj *self, int mode) {
    // 0 upper, 1 lower, 2 swapcase (ASCII and Latin letters)
    Obj *r = new_str(S(self)->s, S(self)->len);
    char *s = S(r)->s;
    for (int64_t i = 0; i < S(r)->len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) {
            // Latin-1 letters and Greek/Cyrillic basic ranges in two-byte UTF-8
            if ((c == 0xc3) && i + 1 < S(r)->len) {
                unsigned char d = (unsigned char)s[i + 1];
                int up = d >= 0x80 && d <= 0x9e && d != 0x97, low = d >= 0xa0 && d <= 0xbe && d != 0xb7;
                if (mode == 0 && low) s[i + 1] = (char)(d - 0x20);
                else if (mode == 1 && up) s[i + 1] = (char)(d + 0x20);
                else if (mode == 2) s[i + 1] = (char)(up ? d + 0x20 : low ? d - 0x20 : d);
                i++;
            }
            continue;
        }
        if (mode == 0) s[i] = (char)toupper(c);
        else if (mode == 1) s[i] = (char)tolower(c);
        else s[i] = (char)(isupper(c) ? tolower(c) : islower(c) ? toupper(c) : c);
    }
    return r;
}
M(str_upper) { return map_chars(self, 0); }
M(str_lower) { return map_chars(self, 1); }
M(str_swapcase) { return map_chars(self, 2); }
M(str_casefold) { return map_chars(self, 1); }

M(str_capitalize) {
    Obj *r = map_chars(self, 1);
    if (S(r)->len && isalpha((unsigned char)S(r)->s[0])) S(r)->s[0] = (char)toupper((unsigned char)S(r)->s[0]);
    return r;
}

M(str_title) {
    Obj *r = new_str(S(self)->s, S(self)->len);
    char *s = S(r)->s;
    int prev = 0;
    for (int64_t i = 0; i < S(r)->len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalpha(c)) {
            s[i] = (char)(prev ? tolower(c) : toupper(c));
            prev = 1;
        } else prev = c >= 0x80;
    }
    return r;
}

M(str_replace) {
    ARGS("replace", 2, 3);
    if (!IS(argv[0], str) || !IS(argv[1], str)) return raise(TypeError, "replace() argument must be str");
    int64_t count = -1;
    int err = 0;
    Obj *c = argc > 2 ? argv[2] : kwarg(argc, argv, kw, "count");
    if (c) {
        count = arg_int(c, &err);
        if (err) return NULL;
    }
    Obj *old = argv[0], *new = argv[1];
    const char *s = S(self)->s;
    int64_t n = S(self)->len, ol = S(old)->len;
    Buf b = {0};
    if (!ol) {
        // insert between every character
        int64_t i = 0;
        if (count != 0) {
            buf_addobj(&b, new);
            if (count > 0) count--;
        }
        while (i < n) {
            int64_t st = i;
            utf8_decode(s, n, &i);
            buf_add(&b, s + st, i - st);
            if (count != 0 && i < n) {
                buf_addobj(&b, new);
                if (count > 0) count--;
            } else if (count != 0 && i == n) {
                buf_addobj(&b, new);
                if (count > 0) count--;
            }
        }
        return buf_str(&b);
    }
    int64_t i = 0;
    while (count != 0) {
        int64_t p = bfind(self, old, i, n);
        if (p < 0) break;
        buf_add(&b, s + i, p - i);
        buf_addobj(&b, new);
        i = p + ol;
        if (count > 0) count--;
    }
    buf_add(&b, s + i, n - i);
    return buf_str(&b);
}

M(str_join_m) {
    ARGS("join", 1, 1);
    return str_join(self, argv[0]);
}

static Obj *pad_impl(Obj *self, int argc, Obj **argv, int where, const char *name) {
    if (check_args(name, argc, 1, 2)) return NULL;
    int err = 0;
    int64_t w = arg_int(argv[0], &err);
    if (err) return NULL;
    const char *fill = " ";
    int64_t fl = 1;
    if (argc > 1) {
        if (!IS(argv[1], str) || S(argv[1])->clen != 1)
            return raise(TypeError, "The fill character must be exactly one character long");
        fill = S(argv[1])->s;
        fl = S(argv[1])->len;
    }
    int64_t n = S(self)->clen;
    if (w <= n) return self;
    int64_t total = w - n, left = where == 0 ? 0 : where == 1 ? total : total / 2 + ((total & w & 1) ? 1 : 0);
    if (where == 2) left = total / 2 + ((total % 2) && (n % 2) ? 1 : 0);
    int64_t right = total - left;
    if (where == 2) {
        // like CPython: the extra space goes left when the string's length is odd
        left = total / 2;
        if (total % 2 && w % 2) left++;
        right = total - left;
    }
    Buf b = {0};
    for (int64_t i = 0; i < left; i++) buf_add(&b, fill, fl);
    buf_addobj(&b, self);
    for (int64_t i = 0; i < right; i++) buf_add(&b, fill, fl);
    return buf_str(&b);
}
M(str_ljust) { return pad_impl(self, argc, argv, 0, "ljust"); }
M(str_rjust) { return pad_impl(self, argc, argv, 1, "rjust"); }
M(str_center) { return pad_impl(self, argc, argv, 2, "center"); }

M(str_zfill) {
    ARGS("zfill", 1, 1);
    int err = 0;
    int64_t w = arg_int(argv[0], &err);
    if (err) return NULL;
    int64_t n = S(self)->clen;
    if (w <= n) return self;
    Buf b = {0};
    const char *s = S(self)->s;
    int64_t start = 0;
    if (S(self)->len && (s[0] == '+' || s[0] == '-')) {
        buf_addc(&b, s[0]);
        start = 1;
    }
    for (int64_t i = 0; i < w - n; i++) buf_addc(&b, '0');
    buf_add(&b, s + start, S(self)->len - start);
    return buf_str(&b);
}

static Obj *class_test(Obj *self, int which) {
    StrObj *s = S(self);
    if (!s->len) return which == 7 ? True : False;
    int any_cased = 0;
    for (int64_t i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->s[i];
        if (c >= 0x80) {
            if (which == 9) return False;   // isascii
            if (which == 1 || which == 2) continue;   // letters beyond ASCII count as letters
            if (which == 4 || which == 5) continue;
            if (which == 7) continue;
            if (which == 8) continue;
            return False;
        }
        switch (which) {
        case 0: if (!isdigit(c)) return False; break;               // isdigit/isnumeric/isdecimal
        case 1: if (!isalpha(c)) return False; break;               // isalpha
        case 2: if (!isalnum(c)) return False; break;               // isalnum
        case 3: if (!is_ws(c)) return False; break;                 // isspace
        case 4: if (islower(c)) return False; if (isupper(c)) any_cased = 1; break;   // isupper
        case 5: if (isupper(c)) return False; if (islower(c)) any_cased = 1; break;   // islower
        case 6: if (!(isalnum(c) || c == '_') || (i == 0 && isdigit(c))) return False; break;  // isidentifier
        case 7: if (c < 0x20 || c == 0x7f) return False; break;     // isprintable
        case 9: break;
        }
    }
    if (which == 4 || which == 5) return py_bool(any_cased);
    return True;
}
M(str_isdigit) { return class_test(self, 0); }
M(str_isalpha) { return class_test(self, 1); }
M(str_isalnum) { return class_test(self, 2); }
M(str_isspace) { return class_test(self, 3); }
M(str_isupper) { return class_test(self, 4); }
M(str_islower) { return class_test(self, 5); }
M(str_isidentifier) {
    if (!S(self)->len) return False;
    return class_test(self, 6);
}
M(str_isprintable) { return class_test(self, 7); }
M(str_isascii) {
    for (int64_t i = 0; i < S(self)->len; i++)
        if ((unsigned char)S(self)->s[i] >= 0x80) return False;
    return True;
}
M(str_istitle) {
    StrObj *s = S(self);
    int prev = 0, any = 0;
    for (int64_t i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->s[i];
        if (isupper(c)) {
            if (prev) return False;
            prev = any = 1;
        } else if (islower(c)) {
            if (!prev) return False;
            prev = 1;
        } else prev = 0;
    }
    return py_bool(any);
}

M(str_format_m) { return str_format(self, argc, argv, kw); }

M(str_format_map) {
    ARGS("format_map", 1, 1);
    Obj *d = argv[0];
    if (!IS(d, dict)) return raise(TypeError, "format_map() needs a dict");
    int n = (int)D(d)->live;
    Obj **a = xmalloc((n + 1) * sizeof(Obj *));
    Obj *names = new_tuple(n);
    int64_t pos = 0, i = 0;
    Obj *k, *v;
    while (dict_next(d, &pos, &k, &v)) {
        T(names)->items[i] = k;
        a[i++] = v;
    }
    Obj *r = str_format(self, 0, a, names);
    free(a);
    return r;
}

M(str_encode) {
    Obj *enc = argc ? argv[0] : kwarg(argc, argv, kw, "encoding");
    if (enc && IS(enc, str)) {
        const char *e = S(enc)->s;
        if (!strcasecmp(e, "ascii") || !strcasecmp(e, "us-ascii")) {
            for (int64_t i = 0; i < S(self)->len; i++)
                if ((unsigned char)S(self)->s[i] >= 0x80) {
                    Obj *errors = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "errors");
                    if (errors && IS(errors, str) && (str_eqz(errors, "ignore") || str_eqz(errors, "replace"))) {
                        Buf b = {0};
                        int64_t k = 0;
                        while (k < S(self)->len) {
                            unsigned char c = (unsigned char)S(self)->s[k];
                            if (c < 0x80) {
                                buf_addc(&b, (char)c);
                                k++;
                            } else {
                                utf8_decode(S(self)->s, S(self)->len, &k);
                                if (str_eqz(errors, "replace")) buf_addc(&b, '?');
                            }
                        }
                        Obj *r = new_bytes(b.s ? b.s : "", b.len);
                        buf_free(&b);
                        return r;
                    }
                    return raise(UnicodeEncodeError, "'ascii' codec can't encode character in position %ld: ordinal not in range(128)", (long)byte_to_cp(self, i));
                }
        } else if (!strcasecmp(e, "latin-1") || !strcasecmp(e, "latin1") || !strcasecmp(e, "iso-8859-1")) {
            Buf b = {0};
            int64_t k = 0;
            while (k < S(self)->len) {
                uint32_t c = utf8_decode(S(self)->s, S(self)->len, &k);
                if (c > 255) {
                    buf_free(&b);
                    return raise(UnicodeEncodeError, "'latin-1' codec can't encode character");
                }
                buf_addc(&b, (char)c);
            }
            Obj *r = new_bytes(b.s ? b.s : "", b.len);
            buf_free(&b);
            return r;
        }
    }
    return new_bytes(S(self)->s, S(self)->len);
}

static Obj *partition_impl(Obj *self, Obj *sep, int rev) {
    if (!IS(sep, str)) return raise(TypeError, "must be str, not %s", type_name(sep));
    if (!S(sep)->len) return raise(ValueError, "empty separator");
    int64_t p = rev ? brfind(self, sep, 0, S(self)->len) : bfind(self, sep, 0, S(self)->len);
    if (p < 0) return rev ? tuple_pack(3, intern(""), intern(""), self) : tuple_pack(3, self, intern(""), intern(""));
    return tuple_pack(3, new_str(S(self)->s, p), sep, new_str(S(self)->s + p + S(sep)->len, S(self)->len - p - S(sep)->len));
}
M(str_partition) { ARGS("partition", 1, 1); return partition_impl(self, argv[0], 0); }
M(str_rpartition) { ARGS("rpartition", 1, 1); return partition_impl(self, argv[0], 1); }

M(str_expandtabs) {
    int64_t ts = 8;
    int err = 0;
    Obj *t = argc ? argv[0] : kwarg(argc, argv, kw, "tabsize");
    if (t) {
        ts = arg_int(t, &err);
        if (err) return NULL;
    }
    Buf b = {0};
    int64_t col = 0;
    for (int64_t i = 0; i < S(self)->len; i++) {
        char c = S(self)->s[i];
        if (c == '\t') {
            if (ts > 0) {
                int64_t n = ts - col % ts;
                for (int64_t k = 0; k < n; k++) buf_addc(&b, ' ');
                col += n;
            }
        } else {
            buf_addc(&b, c);
            if (c == '\n' || c == '\r') col = 0;
            else if (((unsigned char)c & 0xc0) != 0x80) col++;
        }
    }
    return buf_str(&b);
}

M(str_removeprefix) {
    ARGS("removeprefix", 1, 1);
    Obj *p = argv[0];
    if (!IS(p, str)) return raise(TypeError, "removeprefix() argument must be str");
    if (S(p)->len <= S(self)->len && !memcmp(S(self)->s, S(p)->s, S(p)->len))
        return new_str(S(self)->s + S(p)->len, S(self)->len - S(p)->len);
    return self;
}
M(str_removesuffix) {
    ARGS("removesuffix", 1, 1);
    Obj *p = argv[0];
    if (!IS(p, str)) return raise(TypeError, "removesuffix() argument must be str");
    if (S(p)->len && S(p)->len <= S(self)->len && !memcmp(S(self)->s + S(self)->len - S(p)->len, S(p)->s, S(p)->len))
        return new_str(S(self)->s, S(self)->len - S(p)->len);
    return self;
}

M(str_maketrans) {
    // str.maketrans(dict) or (from, to[, delete])
    Obj *d = new_dict();
    if (argc == 1) {
        if (!IS(argv[0], dict)) return raise(TypeError, "if you give only one argument to maketrans it must be a dict");
        int64_t pos = 0;
        Obj *k, *v;
        while (dict_next(argv[0], &pos, &k, &v)) {
            if (IS(k, str)) {
                int64_t i = 0;
                k = new_int(utf8_decode(S(k)->s, S(k)->len, &i));
            }
            dict_set(d, k, v);
        }
        return d;
    }
    if (argc < 2) return raise(TypeError, "maketrans() takes at least 1 argument");
    Obj *a = argv[0], *b = argv[1];
    if (S(a)->clen != S(b)->clen) return raise(ValueError, "the first two maketrans arguments must have equal length");
    int64_t i = 0, j = 0;
    while (i < S(a)->len) {
        uint32_t x = utf8_decode(S(a)->s, S(a)->len, &i);
        int64_t js = j;
        utf8_decode(S(b)->s, S(b)->len, &j);
        dict_set(d, new_int(x), new_str(S(b)->s + js, j - js));
    }
    if (argc > 2) {
        i = 0;
        while (i < S(argv[2])->len) dict_set(d, new_int(utf8_decode(S(argv[2])->s, S(argv[2])->len, &i)), None);
    }
    return d;
}

M(str_translate) {
    ARGS("translate", 1, 1);
    Buf b = {0};
    int64_t i = 0;
    while (i < S(self)->len) {
        int64_t st = i;
        uint32_t c = utf8_decode(S(self)->s, S(self)->len, &i);
        Obj *v = getitem(argv[0], new_int(c));
        if (!v) {
            if (exc_is(LookupError)) {
                clear_exc();
                buf_add(&b, S(self)->s + st, i - st);
                continue;
            }
            buf_free(&b);
            return NULL;
        }
        if (v == None) continue;
        if (is_int(v)) {
            char u[4];
            int n;
            utf8_encode((uint32_t)I(v)->v, u, &n);
            buf_add(&b, u, n);
        } else if (IS(v, str)) buf_addobj(&b, v);
        else {
            buf_free(&b);
            return raise(TypeError, "character mapping must return integer, None or str");
        }
    }
    return buf_str(&b);
}

M(str_getnewargs) { return tuple_pack(1, self); }

// --- list ---

M(list_append_m) {
    ARGS("append", 1, 1);
    list_append(self, argv[0]);
    return None;
}
M(list_extend_m) {
    ARGS("extend", 1, 1);
    if (list_extend(self, argv[0])) return NULL;
    return None;
}
M(list_insert_m) {
    ARGS("insert", 2, 2);
    int err = 0;
    int64_t i = arg_int(argv[0], &err);
    if (err) return NULL;
    list_insert(self, i, argv[1]);
    return None;
}
M(list_pop) {
    ARGS("pop", 0, 1);
    ListObj *l = L(self);
    if (!l->n) return raise(IndexError, "pop from empty list");
    int64_t i = l->n - 1;
    if (argc) {
        int err = 0;
        i = arg_int(argv[0], &err);
        if (err) return NULL;
        if (i < 0) i += l->n;
        if (i < 0 || i >= l->n) return raise(IndexError, "pop index out of range");
    }
    Obj *v = l->items[i];
    memmove(l->items + i, l->items + i + 1, (l->n - i - 1) * sizeof(Obj *));
    l->n--;
    return v;
}
M(list_remove) {
    ARGS("remove", 1, 1);
    ListObj *l = L(self);
    for (int64_t i = 0; i < l->n; i++) {
        int r = eq(l->items[i], argv[0]);
        if (r < 0) return NULL;
        if (r) {
            memmove(l->items + i, l->items + i + 1, (l->n - i - 1) * sizeof(Obj *));
            l->n--;
            return None;
        }
    }
    return raise(ValueError, "list.remove(x): x not in list");
}
static Obj *seq_index(Obj *self, Obj **items, int64_t n, int argc, Obj **argv, const char *what) {
    if (check_args("index", argc, 1, 3)) return NULL;
    int64_t start, end;
    if (get_range(argc, argv, 1, n, &start, &end)) return NULL;
    for (int64_t i = start; i < end && i < n; i++) {
        int r = eq(items[i], argv[0]);
        if (r < 0) return NULL;
        if (r) return new_int(i);
    }
    if (!strcmp(what, "list")) {
        Obj *rr = repr(argv[0]);
        if (!rr) return NULL;
        return raise(ValueError, "%s is not in list", S(rr)->s);
    }
    return raise(ValueError, "%s.index(x): x not in %s", what, what);
}
M(list_index) { return seq_index(self, L(self)->items, L(self)->n, argc, argv, "list"); }
static Obj *seq_count(Obj **items, int64_t n, Obj *x) {
    int64_t c = 0;
    for (int64_t i = 0; i < n; i++) {
        int r = eq(items[i], x);
        if (r < 0) return NULL;
        c += r;
    }
    return new_int(c);
}
M(list_count) { ARGS("count", 1, 1); return seq_count(L(self)->items, L(self)->n, argv[0]); }
M(list_reverse) {
    ListObj *l = L(self);
    for (int64_t i = 0, j = l->n - 1; i < j; i++, j--) {
        Obj *t = l->items[i];
        l->items[i] = l->items[j];
        l->items[j] = t;
    }
    return None;
}
M(list_copy) { return list_from_iter(self); }
M(list_clear) {
    L(self)->n = 0;
    return None;
}

// a stable merge sort; keys (if any) sorted alongside
static int merge_sort(Obj **a, Obj **k, Obj **ta, Obj **tk, int64_t n, int reverse) {
    if (n < 2) return 0;
    if (n <= 8) {
        // insertion sort
        for (int64_t i = 1; i < n; i++) {
            Obj *x = a[i], *xk = k[i];
            int64_t j = i - 1;
            while (j >= 0) {
                int c = reverse ? lt(k[j], xk) : lt(xk, k[j]);
                if (c < 0) return -1;
                if (!c) break;
                a[j + 1] = a[j];
                k[j + 1] = k[j];
                j--;
            }
            a[j + 1] = x;
            k[j + 1] = xk;
        }
        return 0;
    }
    int64_t m = n / 2;
    if (merge_sort(a, k, ta, tk, m, reverse) || merge_sort(a + m, k + m, ta, tk, n - m, reverse)) return -1;
    memcpy(ta, a, m * sizeof(Obj *));
    memcpy(tk, k, m * sizeof(Obj *));
    int64_t i = 0, j = m, o = 0;
    while (i < m && j < n) {
        // take from the right only when strictly smaller (stability)
        int c = reverse ? lt(tk[i], k[j]) : lt(k[j], tk[i]);
        if (c < 0) {
            // put things back so nothing is lost
            while (i < m) {
                a[o] = ta[i];
                k[o++] = tk[i++];
            }
            return -1;
        }
        if (c) {
            a[o] = a[j];
            k[o++] = k[j++];
        } else {
            a[o] = ta[i];
            k[o++] = tk[i++];
        }
    }
    while (i < m) {
        a[o] = ta[i];
        k[o++] = tk[i++];
    }
    return 0;
}

int sorted_list(Obj *l, Obj *key, int reverse) {
    int64_t n = L(l)->n;
    if (n < 2) return 0;
    // the keys live in a list, so the collector sees them
    Obj *keys = new_list(n);
    for (int64_t i = 0; i < n; i++) {
        Obj *kv = key && key != None ? call1(key, L(l)->items[i]) : L(l)->items[i];
        if (!kv) return -1;
        L(keys)->items[i] = kv;
    }
    Obj *work = new_list(n), *tmp = new_list(n), *tmpk = new_list(n);
    memcpy(L(work)->items, L(l)->items, n * sizeof(Obj *));
    // the list looks empty while it's sorted
    L(l)->n = 0;
    int r = merge_sort(L(work)->items, L(keys)->items, L(tmp)->items, L(tmpk)->items, n, reverse);
    if (L(l)->n) {
        if (!r) r = raise_i(ValueError, "list modified during sort");
    }
    if (L(l)->cap < n) {
        L(l)->cap = n;
        L(l)->items = xrealloc(L(l)->items, n * sizeof(Obj *));
    }
    memcpy(L(l)->items, L(work)->items, n * sizeof(Obj *));
    L(l)->n = n;
    return r;
}

M(list_sort) {
    if (argc) return raise(TypeError, "sort() takes no positional arguments");
    Obj *key = kwarg(argc, argv, kw, "key");
    Obj *rev = kwarg(argc, argv, kw, "reverse");
    int r = rev ? truthy(rev) : 0;
    if (sorted_list(self, key, r)) return NULL;
    return None;
}

// --- tuple ---

M(tuple_index) { return seq_index(self, T(self)->items, T(self)->n, argc, argv, "tuple"); }
M(tuple_count) { ARGS("count", 1, 1); return seq_count(T(self)->items, T(self)->n, argv[0]); }

// --- dict ---

M(dict_get_m) {
    ARGS("get", 1, 2);
    Obj *v = dict_get(self, argv[0]);
    if (v) return v;
    if (vm.exc) return NULL;
    return argc > 1 ? argv[1] : None;
}
static Obj *view(Obj *d, int kind) {
    DictViewObj *v = gc_alloc(&dictview_type, sizeof(DictViewObj));
    v->dict = d;
    v->kind = kind;
    return (Obj *)v;
}
M(dict_keys) { return view(self, 0); }
M(dict_values) { return view(self, 1); }
M(dict_items) { return view(self, 2); }
M(dict_pop) {
    ARGS("pop", 1, 2);
    Obj *v = dict_get(self, argv[0]);
    if (!v) {
        if (vm.exc) return NULL;
        if (argc > 1) return argv[1];
        return raise_obj(new_exception(KeyError, argv[0]));
    }
    dict_del(self, argv[0]);
    return v;
}
M(dict_popitem) {
    DictObj *d = D(self);
    for (int64_t i = d->n - 1; i >= 0; i--)
        if (d->e[i].k) {
            Obj *k = d->e[i].k, *v = d->e[i].v;
            dict_del(self, k);
            return tuple_pack(2, k, v);
        }
    return raise(KeyError, "popitem(): dictionary is empty");
}
M(dict_setdefault) {
    ARGS("setdefault", 1, 2);
    Obj *v = dict_get(self, argv[0]);
    if (v) return v;
    if (vm.exc) return NULL;
    v = argc > 1 ? argv[1] : None;
    if (dict_set(self, argv[0], v)) return NULL;
    return v;
}
M(dict_update_m) {
    ARGS("update", 0, 1);
    if (argc && dict_update(self, argv[0])) return NULL;
    int nkw = kw ? (int)T(kw)->n : 0;
    for (int i = 0; i < nkw; i++) dict_set(self, T(kw)->items[i], argv[argc + i]);
    return None;
}
M(dict_copy_m) { return dict_copy(self); }
M(dict_clear) {
    DictObj *d = D(self);
    free(d->e);
    free(d->ix);
    d->e = NULL;
    d->ix = NULL;
    d->n = d->live = d->cap = d->isize = 0;
    return None;
}
M(dict_fromkeys) {
    // a classmethod: self is the class
    ARGS("fromkeys", 1, 2);
    Obj *d = new_dict();
    Obj *it = iter(argv[0]);
    if (!it) return NULL;
    Obj *k;
    while ((k = next(it)))
        if (dict_set(d, k, argc > 1 ? argv[1] : None)) return NULL;
    if (vm.exc) return NULL;
    return d;
}

// --- set ---

static Obj *to_set(Obj *o) {
    if (IS(o, set) || IS(o, frozenset)) return o;
    Obj *s = new_set(0);
    Obj *it = iter(o);
    if (!it) return NULL;
    Obj *k;
    while ((k = next(it)))
        if (set_add(s, k)) return NULL;
    if (vm.exc) return NULL;
    return s;
}
M(set_add_m) { ARGS("add", 1, 1); return set_add(self, argv[0]) ? NULL : None; }
M(set_remove) {
    ARGS("remove", 1, 1);
    int r = set_discard(self, argv[0]);
    if (r < 0) return NULL;
    if (!r) return raise_obj(new_exception(KeyError, argv[0]));
    return None;
}
M(set_discard_m) { ARGS("discard", 1, 1); return set_discard(self, argv[0]) < 0 ? NULL : None; }
M(set_pop) {
    int64_t pos = 0;
    Obj *k;
    if (!set_next(self, &pos, &k)) return raise(KeyError, "pop from an empty set");
    set_discard(self, k);
    return k;
}
M(set_clear) {
    SetObj *s = SET(self);
    free(s->t);
    s->t = xcalloc(8, sizeof(Entry));
    s->mask = 7;
    s->used = s->fill = 0;
    return None;
}
M(set_copy_m) { return set_copy(self, IS(self, frozenset)); }
static Obj *set_multi(Obj *self, int argc, Obj **argv, int op, int inplace) {
    Obj *r = inplace ? self : set_copy(self, IS(self, frozenset));
    for (int i = 0; i < argc; i++) {
        Obj *o = to_set(argv[i]);
        if (!o) return NULL;
        extern Obj *set_binop(Obj *a, Obj *b, int op, int inplace);
        r = set_binop(r, o, op, 1);
        if (!r) return NULL;
    }
    return inplace ? None : r;
}
M(set_union) { return set_multi(self, argc, argv, OP_OR, 0); }
M(set_intersection) { return set_multi(self, argc, argv, OP_AND, 0); }
M(set_difference) { return set_multi(self, argc, argv, OP_SUB, 0); }
M(set_symdiff) { ARGS("symmetric_difference", 1, 1); return set_multi(self, argc, argv, OP_XOR, 0); }
M(set_update) { return set_multi(self, argc, argv, OP_OR, 1); }
M(set_intersection_update) { return set_multi(self, argc, argv, OP_AND, 1); }
M(set_difference_update) { return set_multi(self, argc, argv, OP_SUB, 1); }
M(set_symdiff_update) { ARGS("symmetric_difference_update", 1, 1); return set_multi(self, argc, argv, OP_XOR, 1); }
M(set_issubset) {
    ARGS("issubset", 1, 1);
    Obj *o = to_set(argv[0]);
    if (!o) return NULL;
    return richcompare(self, o, CMP_LE);
}
M(set_issuperset) {
    ARGS("issuperset", 1, 1);
    Obj *o = to_set(argv[0]);
    if (!o) return NULL;
    return richcompare(self, o, CMP_GE);
}
M(set_isdisjoint) {
    ARGS("isdisjoint", 1, 1);
    Obj *o = to_set(argv[0]);
    if (!o) return NULL;
    int64_t pos = 0;
    Obj *k;
    while (set_next(self, &pos, &k)) {
        int r = set_contains(o, k);
        if (r < 0) return NULL;
        if (r) return False;
    }
    return True;
}

// --- int and float ---

M(int_bit_length_m) { return new_int(int_bit_length(IS(self, bool) ? new_int(self == True) : self)); }
M(int_bit_count) {
    Obj *v = IS(self, bool) ? new_int(self == True) : self;
    if (int_sign(v) < 0) v = int_neg(v);
    Obj *r = int_repr(v, 2);
    int64_t n = 0;
    for (int64_t i = 0; i < S(r)->len; i++) n += S(r)->s[i] == '1';
    return new_int(n);
}
M(int_conjugate) { return IS(self, bool) ? new_int(self == True) : self; }
M(int_as_integer_ratio) { return tuple_pack(2, IS(self, bool) ? new_int(self == True) : self, new_int(1)); }
M(int_is_integer) { return True; }
M(int_to_bytes) {
    Obj *len = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "length");
    Obj *order = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "byteorder");
    Obj *sig = kwarg(argc, argv, kw, "signed");
    int err = 0;
    int64_t n = len ? arg_int(len, &err) : 1;
    if (err) return NULL;
    int little = order && IS(order, str) && str_eqz(order, "little");
    int is_signed = sig ? truthy(sig) : 0;
    Obj *v = self;
    if (int_sign(v) < 0) {
        if (!is_signed) return raise(OverflowError, "can't convert negative int to unsigned");
        // two's complement: v + 256**n
        v = int_binop(v, int_binop(new_int(256), new_int(n), OP_POW), OP_ADD);
    }
    unsigned char *buf = xcalloc(n + 1, 1);
    Obj *x = v;
    for (int64_t i = 0; i < n; i++) {
        Obj *b = int_binop(x, new_int(256), OP_MOD);
        buf[little ? i : n - 1 - i] = (unsigned char)I(b)->v;
        x = int_binop(x, new_int(256), OP_FLOORDIV);
    }
    if (int_sign(x) != 0) {
        free(buf);
        return raise(OverflowError, "int too big to convert");
    }
    Obj *r = new_bytes(buf, n);
    free(buf);
    return r;
}
M(int_from_bytes) {
    // classmethod
    Obj *data = argc > 0 ? argv[0] : kwarg(argc, argv, kw, "bytes");
    Obj *order = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "byteorder");
    Obj *sig = kwarg(argc, argv, kw, "signed");
    if (!data) return raise(TypeError, "from_bytes() missing required argument 'bytes'");
    Obj *l = list_from_iter(data);
    if (!l) return NULL;
    int little = order && IS(order, str) && str_eqz(order, "little");
    Obj *v = new_int(0);
    int64_t n = L(l)->n;
    for (int64_t i = 0; i < n; i++) {
        Obj *b = L(l)->items[little ? n - 1 - i : i];
        v = int_binop(int_binop(v, new_int(256), OP_MUL), b, OP_ADD);
    }
    if (sig && truthy(sig) && n && I(L(l)->items[little ? n - 1 : 0])->v >= 128)
        v = int_binop(v, int_binop(new_int(256), new_int(n), OP_POW), OP_SUB);
    return v;
}
M(int_index) { return IS(self, bool) ? new_int(self == True) : self; }

M(float_is_integer) {
    double v = ((FloatObj *)self)->v;
    return py_bool(isfinite(v) && v == floor(v));
}
M(float_as_integer_ratio) {
    double v = ((FloatObj *)self)->v;
    if (isinf(v)) return raise(OverflowError, "cannot convert Infinity to integer ratio");
    if (isnan(v)) return raise(ValueError, "cannot convert NaN to integer ratio");
    int e;
    double m = frexp(v, &e);
    for (int i = 0; i < 300 && m != floor(m); i++) {
        m *= 2.0;
        e--;
    }
    Obj *num = int_from_double(m), *den = new_int(1);
    if (e > 0) num = int_binop(num, int_binop(new_int(2), new_int(e), OP_POW), OP_MUL);
    else den = int_binop(new_int(2), new_int(-e), OP_POW);
    return tuple_pack(2, num, den);
}
M(float_conjugate) { return self; }
M(float_hex) {
    double v = ((FloatObj *)self)->v;
    char buf[64];
    snprintf(buf, sizeof buf, "%a", v);
    return new_strz(buf);
}
M(float_fromhex) {
    ARGS("fromhex", 1, 1);
    if (!IS(argv[0], str)) return raise(TypeError, "fromhex() argument must be str");
    char *end;
    double v = strtod(S(argv[0])->s, &end);
    if (*end) return raise(ValueError, "invalid hexadecimal floating-point string");
    return new_float(v);
}

// --- bytes and bytearray ---

static unsigned char *bdata(Obj *o, int64_t *n) {
    if (IS(o, bytes)) {
        *n = ((BytesObj *)o)->len;
        return ((BytesObj *)o)->s;
    }
    *n = ((ByteArrayObj *)o)->len;
    return ((ByteArrayObj *)o)->s;
}

M(bytes_decode) {
    int64_t n;
    unsigned char *s = bdata(self, &n);
    Obj *enc = argc ? argv[0] : kwarg(argc, argv, kw, "encoding");
    Obj *errors = argc > 1 ? argv[1] : kwarg(argc, argv, kw, "errors");
    int latin = enc && IS(enc, str) && (!strcasecmp(S(enc)->s, "latin-1") || !strcasecmp(S(enc)->s, "latin1") || !strcasecmp(S(enc)->s, "iso-8859-1"));
    int ascii = enc && IS(enc, str) && (!strcasecmp(S(enc)->s, "ascii"));
    int lenient = errors && IS(errors, str) && (str_eqz(errors, "replace") || str_eqz(errors, "ignore"));
    Buf b = {0};
    for (int64_t i = 0; i < n;) {
        unsigned char c = s[i];
        if (latin) {
            char u[4];
            int un;
            utf8_encode(c, u, &un);
            buf_add(&b, u, un);
            i++;
            continue;
        }
        if (c < 0x80) {
            buf_addc(&b, (char)c);
            i++;
            continue;
        }
        int len = c >= 0xf0 && c < 0xf8 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 ? 2 : 0;
        int ok = !ascii && len && i + len <= n;
        for (int k = 1; ok && k < len; k++)
            if ((s[i + k] & 0xc0) != 0x80) ok = 0;
        if (ok) {
            buf_add(&b, (char *)s + i, len);
            i += len;
            continue;
        }
        if (lenient) {
            if (str_eqz(errors, "replace")) buf_adds(&b, "\xef\xbf\xbd");
            i++;
            continue;
        }
        buf_free(&b);
        return raise(UnicodeDecodeError, "'%s' codec can't decode byte 0x%02x in position %ld: %s", ascii ? "ascii" : "utf-8",
                     c, (long)i, ascii ? "ordinal not in range(128)" : "invalid start byte");
    }
    return buf_str(&b);
}
M(bytes_hex) {
    int64_t n;
    unsigned char *s = bdata(self, &n);
    Buf b = {0};
    for (int64_t i = 0; i < n; i++) buf_addf(&b, "%02x", s[i]);
    return buf_str(&b);
}
M(bytes_fromhex) {
    ARGS("fromhex", 1, 1);
    if (!IS(argv[0], str)) return raise(TypeError, "fromhex() argument must be str");
    Buf b = {0};
    const char *s = S(argv[0])->s;
    for (int64_t i = 0; s[i];) {
        if (s[i] == ' ') {
            i++;
            continue;
        }
        if (!isxdigit((unsigned char)s[i]) || !isxdigit((unsigned char)s[i + 1])) {
            buf_free(&b);
            return raise(ValueError, "non-hexadecimal number found in fromhex() arg at position %ld", (long)i);
        }
        char t[3] = {s[i], s[i + 1], 0};
        buf_addc(&b, (char)strtol(t, NULL, 16));
        i += 2;
    }
    Obj *r = new_bytes(b.s ? b.s : "", b.len);
    buf_free(&b);
    return r;
}
// bytes methods that work like the str ones: through a str of the same bytes
static Obj *as_latin(Obj *o) {
    int64_t n;
    unsigned char *s = bdata(o, &n);
    // keep bytes as they are; only ASCII-meaningful methods use this
    return new_str((char *)s, n);
}
static Obj *back_bytes(Obj *self, Obj *r) {
    if (!r) return NULL;
    if (IS(r, str)) return IS(self, bytearray) ? new_bytearray(S(r)->s, S(r)->len) : new_bytes(S(r)->s, S(r)->len);
    if (IS(r, list)) {
        for (int64_t i = 0; i < L(r)->n; i++) L(r)->items[i] = back_bytes(self, L(r)->items[i]);
        return r;
    }
    if (IS(r, tuple)) {
        for (int64_t i = 0; i < T(r)->n; i++) T(r)->items[i] = back_bytes(self, T(r)->items[i]);
        return r;
    }
    return r;
}
static Obj **bytes_args(int argc, Obj **argv) {
    Obj **a = xmalloc((argc + 1) * sizeof(Obj *));
    for (int i = 0; i < argc; i++) a[i] = IS(argv[i], bytes) || IS(argv[i], bytearray) ? as_latin(argv[i]) : argv[i];
    return a;
}
#define BYTES_VIA_STR(name, fn) \
    M(name) { \
        Obj **a = bytes_args(argc, argv); \
        Obj *r = fn(as_latin(self), argc, a, kw); \
        free(a); \
        return back_bytes(self, r); \
    }
BYTES_VIA_STR(bytes_split, str_split)
BYTES_VIA_STR(bytes_rsplit, str_rsplit)
BYTES_VIA_STR(bytes_strip, str_strip)
BYTES_VIA_STR(bytes_lstrip, str_lstrip)
BYTES_VIA_STR(bytes_rstrip, str_rstrip)
BYTES_VIA_STR(bytes_replace, str_replace)
BYTES_VIA_STR(bytes_upper, str_upper)
BYTES_VIA_STR(bytes_lower, str_lower)
BYTES_VIA_STR(bytes_startswith, str_startswith)
BYTES_VIA_STR(bytes_endswith, str_endswith)
BYTES_VIA_STR(bytes_find, str_find_m)
BYTES_VIA_STR(bytes_rfind, str_rfind)
BYTES_VIA_STR(bytes_index, str_index_m)
BYTES_VIA_STR(bytes_count, str_count)
BYTES_VIA_STR(bytes_splitlines, str_splitlines)
BYTES_VIA_STR(bytes_partition, str_partition)
BYTES_VIA_STR(bytes_isdigit, str_isdigit)
BYTES_VIA_STR(bytes_isalpha, str_isalpha)
BYTES_VIA_STR(bytes_isspace, str_isspace)
M(bytes_join) {
    ARGS("join", 1, 1);
    Obj *l = list_from_iter(argv[0]);
    if (!l) return NULL;
    int64_t sn;
    unsigned char *sep = bdata(self, &sn);
    Buf b = {0};
    for (int64_t i = 0; i < L(l)->n; i++) {
        Obj *x = L(l)->items[i];
        if (!IS(x, bytes) && !IS(x, bytearray)) {
            buf_free(&b);
            return raise(TypeError, "sequence item %ld: expected a bytes-like object, %s found", (long)i, type_name(x));
        }
        if (i) buf_add(&b, (char *)sep, sn);
        int64_t xn;
        unsigned char *xs = bdata(x, &xn);
        buf_add(&b, (char *)xs, xn);
    }
    Obj *r = IS(self, bytearray) ? new_bytearray(b.s, b.len) : new_bytes(b.s ? b.s : "", b.len);
    buf_free(&b);
    return r;
}
M(bytearray_append) {
    ARGS("append", 1, 1);
    int err = 0;
    int64_t v = arg_int(argv[0], &err);
    if (err) return NULL;
    if (v < 0 || v > 255) return raise(ValueError, "byte must be in range(0, 256)");
    ByteArrayObj *b = (ByteArrayObj *)self;
    if (b->len == b->cap) {
        b->cap = b->cap * 2 + 8;
        b->s = xrealloc(b->s, b->cap);
    }
    b->s[b->len++] = (unsigned char)v;
    return None;
}
M(bytearray_extend) {
    ARGS("extend", 1, 1);
    Obj *l = list_from_iter(argv[0]);
    if (!l) return NULL;
    for (int64_t i = 0; i < L(l)->n; i++)
        if (!bytearray_append(self, 1, &L(l)->items[i], NULL)) return NULL;
    return None;
}
M(bytearray_pop) {
    ByteArrayObj *b = (ByteArrayObj *)self;
    if (!b->len) return raise(IndexError, "pop from empty bytearray");
    return new_int(b->s[--b->len]);
}
M(bytearray_clear) {
    ((ByteArrayObj *)self)->len = 0;
    return None;
}

// --- range ---

M(range_index) {
    ARGS("index", 1, 1);
    int r = contains(self, argv[0]);
    if (r < 0) return NULL;
    if (!r) {
        Obj *rr = repr(argv[0]);
        return raise(ValueError, "%s is not in range", rr ? S(rr)->s : "?");
    }
    RangeObj *g = (RangeObj *)self;
    return new_int((I(argv[0])->v - g->start) / g->step);
}
M(range_count) {
    ARGS("count", 1, 1);
    int r = contains(self, argv[0]);
    if (r < 0) return NULL;
    return new_int(r);
}

// --- files ---

static int file_check(FileObj *f, int want_read, int want_write) {
    if (f->closed || !f->f) return raise_i(ValueError, "I/O operation on closed file.");
    if (want_read && !f->readable) return raise_i(OSError, "not readable");
    if (want_write && !f->writable) return raise_i(OSError, "not writable");
    return 0;
}

static Obj *file_data(FileObj *f, const char *s, int64_t n) {
    return f->binary ? new_bytes(s, n) : new_str(s, n);
}

M(file_read) {
    FileObj *f = (FileObj *)self;
    if (file_check(f, 1, 0)) return NULL;
    int64_t want = -1;
    if (argc && argv[0] != None) {
        int err = 0;
        want = arg_int(argv[0], &err);
        if (err) return NULL;
    }
    Buf b = {0};
    if (want < 0) {
        char tmp[8192];
        size_t n;
        while ((n = fread(tmp, 1, sizeof tmp, f->f)) > 0) buf_add(&b, tmp, n);
    } else if (f->binary) {
        char *tmp = xmalloc(want + 1);
        size_t n = fread(tmp, 1, want, f->f);
        buf_add(&b, tmp, n);
        free(tmp);
    } else {
        // want characters
        for (int64_t k = 0; k < want; k++) {
            int c = fgetc(f->f);
            if (c == EOF) break;
            buf_addc(&b, (char)c);
            if (c >= 0xc0) {
                int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
                for (int j = 0; j < more; j++) {
                    int d = fgetc(f->f);
                    if (d == EOF) break;
                    buf_addc(&b, (char)d);
                }
            }
        }
    }
    Obj *r = file_data(f, b.s ? b.s : "", b.len);
    buf_free(&b);
    return r;
}

M(file_readline) {
    FileObj *f = (FileObj *)self;
    if (file_check(f, 1, 0)) return NULL;
    if (f->f == stdin) fflush(stdout);
    Buf b = {0};
    int c;
    while ((c = fgetc(f->f)) != EOF) {
        buf_addc(&b, (char)c);
        if (c == '\n') break;
    }
    Obj *r = file_data(f, b.s ? b.s : "", b.len);
    buf_free(&b);
    return r;
}

M(file_readlines) {
    Obj *l = new_list(0);
    while (1) {
        Obj *line = file_readline(self, 0, NULL, NULL);
        if (!line) return NULL;
        if (!length(line)) break;
        list_append(l, line);
    }
    return l;
}

M(file_write) {
    ARGS("write", 1, 1);
    FileObj *f = (FileObj *)self;
    if (file_check(f, 0, 1)) return NULL;
    Obj *d = argv[0];
    if (f->binary) {
        if (!IS(d, bytes) && !IS(d, bytearray)) return raise(TypeError, "a bytes-like object is required, not '%s'", type_name(d));
        int64_t n;
        unsigned char *s = bdata(d, &n);
        fwrite(s, 1, n, f->f);
        return new_int(n);
    }
    if (!IS(d, str)) return raise(TypeError, "write() argument must be str, not %s", type_name(d));
    fwrite(S(d)->s, 1, S(d)->len, f->f);
    if (f->f == stderr) fflush(stderr);
    return new_int(S(d)->clen);
}

M(file_writelines) {
    ARGS("writelines", 1, 1);
    Obj *it = iter(argv[0]);
    if (!it) return NULL;
    Obj *v;
    while ((v = next(it)))
        if (!file_write(self, 1, &v, NULL)) return NULL;
    return vm.exc ? NULL : None;
}

M(file_close) {
    FileObj *f = (FileObj *)self;
    if (!f->closed && f->f) {
        if (f->owned) fclose(f->f);
        else fflush(f->f);
    }
    f->closed = 1;
    return None;
}
M(file_flush) {
    FileObj *f = (FileObj *)self;
    if (!f->closed && f->f) fflush(f->f);
    return None;
}
M(file_enter) {
    FileObj *f = (FileObj *)self;
    if (f->closed) return raise(ValueError, "I/O operation on closed file.");
    return self;
}
M(file_exit) { return file_close(self, 0, NULL, NULL) ? False : NULL; }
M(file_seek) {
    ARGS("seek", 1, 2);
    FileObj *f = (FileObj *)self;
    if (file_check(f, 0, 0)) return NULL;
    int err = 0;
    int64_t off = arg_int(argv[0], &err);
    if (err) return NULL;
    int whence = argc > 1 ? (int)arg_int(argv[1], &err) : 0;
    if (fseek(f->f, off, whence == 1 ? SEEK_CUR : whence == 2 ? SEEK_END : SEEK_SET)) return raise(OSError, "seek failed");
    return new_int(ftell(f->f));
}
M(file_tell) {
    FileObj *f = (FileObj *)self;
    if (file_check(f, 0, 0)) return NULL;
    return new_int(ftell(f->f));
}
M(file_fileno) {
    FileObj *f = (FileObj *)self;
    if (file_check(f, 0, 0)) return NULL;
    return new_int(fileno(f->f));
}
M(file_isatty) { return False; }
M(file_readable) { return py_bool(((FileObj *)self)->readable); }
M(file_writable) { return py_bool(((FileObj *)self)->writable); }
M(file_iter) { return self; }
M(file_next) {
    Obj *l = file_readline(self, 0, NULL, NULL);
    if (!l) return NULL;
    if (!length(l)) return raise(StopIteration, "");
    return l;
}

// --- generators ---

M(gen_send_m) {
    ARGS("send", 1, 1);
    int y;
    Obj *r = gen_send((GenObj *)self, argv[0], &y);
    if (!r) return NULL;
    if (!y) return raise_obj(new_exception(StopIteration, r == None ? NULL : r));
    return r;
}
M(gen_next_m) {
    int y;
    Obj *r = gen_send((GenObj *)self, None, &y);
    if (!r) return NULL;
    if (!y) return raise_obj(new_exception(StopIteration, r == None ? NULL : r));
    return r;
}
M(gen_throw_m) {
    ARGS("throw", 1, 3);
    Obj *e = argv[0];
    if (is_type(e)) {
        e = argc > 1 && argv[1] != None ? call1(e, argv[1]) : call0(e);
        if (!e) return NULL;
    }
    if (!isinstance(e, BaseException)) return raise(TypeError, "exceptions must derive from BaseException");
    int y;
    Obj *r = gen_throw((GenObj *)self, e, &y);
    if (!r) return NULL;
    if (!y) return raise_obj(new_exception(StopIteration, r == None ? NULL : r));
    return r;
}
M(gen_close) {
    GenObj *g = (GenObj *)self;
    if (g->done || !g->frame) return None;
    if (g->frame->ip == 0) {
        g->done = 1;
        return None;
    }
    int y;
    Obj *r = gen_throw(g, new_exception(GeneratorExit, NULL), &y);
    if (r && y) return raise(RuntimeError, "generator ignored GeneratorExit");
    if (!r) {
        if (exc_is(GeneratorExit) || exc_is(StopIteration)) {
            clear_exc();
            return None;
        }
        return NULL;
    }
    return None;
}
M(gen_iter) { return self; }

// --- iterators ---

M(iter_iter) { return self; }
M(iter_next_m) {
    Obj *v = next(self);
    if (!v && !vm.exc) return raise(StopIteration, "");
    return v;
}
M(iter_length_hint) {
    IterObj *it = (IterObj *)self;
    if (it->kind == IT_LIST && it->src) return new_int(L(it->src)->n - it->i);
    if (it->kind == IT_RANGE) return new_int(it->n);
    return new_int(0);
}

// --- dict views ---

M(view_isdisjoint) {
    ARGS("isdisjoint", 1, 1);
    Obj *it = iter(argv[0]);
    if (!it) return NULL;
    Obj *v;
    while ((v = next(it))) {
        int r = contains(self, v);
        if (r < 0) return NULL;
        if (r) return False;
    }
    return vm.exc ? NULL : True;
}

// --- property, staticmethod, classmethod ---

static Obj *prop_copy(Obj *self, Obj *fget, Obj *fset, Obj *fdel) {
    PropertyObj *p = gc_alloc(&property_type, sizeof(PropertyObj));
    PropertyObj *o = (PropertyObj *)self;
    p->fget = fget ? fget : o->fget;
    p->fset = fset ? fset : o->fset;
    p->fdel = fdel ? fdel : o->fdel;
    p->doc = o->doc;
    return (Obj *)p;
}
M(prop_getter) { ARGS("getter", 1, 1); return prop_copy(self, argv[0], NULL, NULL); }
M(prop_setter) { ARGS("setter", 1, 1); return prop_copy(self, NULL, argv[0], NULL); }
M(prop_deleter) { ARGS("deleter", 1, 1); return prop_copy(self, NULL, NULL, argv[0]); }
M(prop_get) {
    ARGS("__get__", 1, 2);
    if (argv[0] == None) return self;
    PropertyObj *p = (PropertyObj *)self;
    if (!p->fget) return raise(AttributeError, "unreadable attribute");
    return call1(p->fget, argv[0]);
}
M(prop_set) {
    ARGS("__set__", 2, 2);
    PropertyObj *p = (PropertyObj *)self;
    if (!p->fset) return raise(AttributeError, "can't set attribute");
    return call2(p->fset, argv[0], argv[1]) ? None : NULL;
}
M(wrap_get) {
    ARGS("__get__", 1, 2);
    WrapObj *w = (WrapObj *)self;
    if (IS(self, staticmethod)) return w->f;
    Obj *cls = argc > 1 && argv[1] != None ? argv[1] : (Obj *)TYPE(argv[0]);
    return new_method(w->f, cls);
}
M(func_get) {
    ARGS("__get__", 1, 2);
    if (argv[0] == None) return self;
    return new_method(self, argv[0]);
}

static void reg(Type *t, const char *name, CFunc fn) { add_method(t, name, fn); }

static void reg_classmethod(Type *t, const char *name, CFunc fn) {
    WrapObj *w = gc_alloc(&classmethod_type, sizeof(WrapObj));
    w->f = new_builtin(name, fn, NULL, 1);   // called with the class as self
    dict_set_str(t->dict, name, (Obj *)w);
}

static void reg_static(Type *t, const char *name, CFunc fn) {
    WrapObj *w = gc_alloc(&staticmethod_type, sizeof(WrapObj));
    w->f = new_builtin(name, fn, NULL, 0);
    dict_set_str(t->dict, name, (Obj *)w);
}

void methods_init(void) {
    Type *t = &str_type;
    reg(t, "find", str_find_m); reg(t, "rfind", str_rfind); reg(t, "index", str_index_m); reg(t, "rindex", str_rindex);
    reg(t, "count", str_count); reg(t, "startswith", str_startswith); reg(t, "endswith", str_endswith);
    reg(t, "split", str_split); reg(t, "rsplit", str_rsplit); reg(t, "splitlines", str_splitlines);
    reg(t, "strip", str_strip); reg(t, "lstrip", str_lstrip); reg(t, "rstrip", str_rstrip);
    reg(t, "upper", str_upper); reg(t, "lower", str_lower); reg(t, "swapcase", str_swapcase);
    reg(t, "casefold", str_casefold); reg(t, "capitalize", str_capitalize); reg(t, "title", str_title);
    reg(t, "replace", str_replace); reg(t, "join", str_join_m); reg(t, "ljust", str_ljust);
    reg(t, "rjust", str_rjust); reg(t, "center", str_center); reg(t, "zfill", str_zfill);
    reg(t, "isdigit", str_isdigit); reg(t, "isnumeric", str_isdigit); reg(t, "isdecimal", str_isdigit);
    reg(t, "isalpha", str_isalpha); reg(t, "isalnum", str_isalnum); reg(t, "isspace", str_isspace);
    reg(t, "isupper", str_isupper); reg(t, "islower", str_islower); reg(t, "isidentifier", str_isidentifier);
    reg(t, "isprintable", str_isprintable); reg(t, "isascii", str_isascii); reg(t, "istitle", str_istitle);
    reg(t, "format", str_format_m); reg(t, "format_map", str_format_map); reg(t, "encode", str_encode);
    reg(t, "partition", str_partition); reg(t, "rpartition", str_rpartition); reg(t, "expandtabs", str_expandtabs);
    reg(t, "removeprefix", str_removeprefix); reg(t, "removesuffix", str_removesuffix);
    reg(t, "translate", str_translate); reg(t, "__getnewargs__", str_getnewargs);
    reg_static(t, "maketrans", str_maketrans);

    t = &list_type;
    reg(t, "append", list_append_m); reg(t, "extend", list_extend_m); reg(t, "insert", list_insert_m);
    reg(t, "pop", list_pop); reg(t, "remove", list_remove); reg(t, "index", list_index); reg(t, "count", list_count);
    reg(t, "reverse", list_reverse); reg(t, "copy", list_copy); reg(t, "clear", list_clear); reg(t, "sort", list_sort);

    reg(&tuple_type, "index", tuple_index);
    reg(&tuple_type, "count", tuple_count);

    t = &dict_type;
    reg(t, "get", dict_get_m); reg(t, "keys", dict_keys); reg(t, "values", dict_values); reg(t, "items", dict_items);
    reg(t, "pop", dict_pop); reg(t, "popitem", dict_popitem); reg(t, "setdefault", dict_setdefault);
    reg(t, "update", dict_update_m); reg(t, "copy", dict_copy_m); reg(t, "clear", dict_clear);
    reg_classmethod(t, "fromkeys", dict_fromkeys);

    Type *sets[] = {&set_type, &frozenset_type};
    for (int i = 0; i < 2; i++) {
        t = sets[i];
        reg(t, "copy", set_copy_m); reg(t, "union", set_union); reg(t, "intersection", set_intersection);
        reg(t, "difference", set_difference); reg(t, "symmetric_difference", set_symdiff);
        reg(t, "issubset", set_issubset); reg(t, "issuperset", set_issuperset); reg(t, "isdisjoint", set_isdisjoint);
    }
    t = &set_type;
    reg(t, "add", set_add_m); reg(t, "remove", set_remove); reg(t, "discard", set_discard_m); reg(t, "pop", set_pop);
    reg(t, "clear", set_clear); reg(t, "update", set_update); reg(t, "intersection_update", set_intersection_update);
    reg(t, "difference_update", set_difference_update); reg(t, "symmetric_difference_update", set_symdiff_update);

    t = &int_type;
    reg(t, "bit_length", int_bit_length_m); reg(t, "bit_count", int_bit_count); reg(t, "conjugate", int_conjugate);
    reg(t, "as_integer_ratio", int_as_integer_ratio); reg(t, "is_integer", int_is_integer);
    reg(t, "to_bytes", int_to_bytes); reg(t, "__index__", int_index);
    reg_classmethod(t, "from_bytes", int_from_bytes);

    t = &float_type;
    reg(t, "is_integer", float_is_integer); reg(t, "as_integer_ratio", float_as_integer_ratio);
    reg(t, "conjugate", float_conjugate); reg(t, "hex", float_hex);
    reg_classmethod(t, "fromhex", float_fromhex);

    Type *bts[] = {&bytes_type, &bytearray_type};
    for (int i = 0; i < 2; i++) {
        t = bts[i];
        reg(t, "decode", bytes_decode); reg(t, "hex", bytes_hex); reg(t, "join", bytes_join);
        reg(t, "split", bytes_split); reg(t, "rsplit", bytes_rsplit); reg(t, "strip", bytes_strip);
        reg(t, "lstrip", bytes_lstrip); reg(t, "rstrip", bytes_rstrip); reg(t, "replace", bytes_replace);
        reg(t, "upper", bytes_upper); reg(t, "lower", bytes_lower); reg(t, "startswith", bytes_startswith);
        reg(t, "endswith", bytes_endswith); reg(t, "find", bytes_find); reg(t, "rfind", bytes_rfind);
        reg(t, "index", bytes_index); reg(t, "count", bytes_count); reg(t, "splitlines", bytes_splitlines);
        reg(t, "partition", bytes_partition); reg(t, "isdigit", bytes_isdigit); reg(t, "isalpha", bytes_isalpha);
        reg(t, "isspace", bytes_isspace);
        reg_classmethod(t, "fromhex", bytes_fromhex);
    }
    reg(&bytearray_type, "append", bytearray_append);
    reg(&bytearray_type, "extend", bytearray_extend);
    reg(&bytearray_type, "pop", bytearray_pop);
    reg(&bytearray_type, "clear", bytearray_clear);

    reg(&range_type, "index", range_index);
    reg(&range_type, "count", range_count);

    t = &file_type;
    reg(t, "read", file_read); reg(t, "readline", file_readline); reg(t, "readlines", file_readlines);
    reg(t, "write", file_write); reg(t, "writelines", file_writelines); reg(t, "close", file_close);
    reg(t, "flush", file_flush); reg(t, "__enter__", file_enter); reg(t, "__exit__", file_exit);
    reg(t, "seek", file_seek); reg(t, "tell", file_tell); reg(t, "fileno", file_fileno); reg(t, "isatty", file_isatty);
    reg(t, "readable", file_readable); reg(t, "writable", file_writable); reg(t, "__iter__", file_iter);
    reg(t, "__next__", file_next);

    t = &gen_type;
    reg(t, "send", gen_send_m); reg(t, "__next__", gen_next_m); reg(t, "throw", gen_throw_m);
    reg(t, "close", gen_close); reg(t, "__iter__", gen_iter);

    reg(&iter_type, "__iter__", iter_iter);
    reg(&iter_type, "__next__", iter_next_m);
    reg(&iter_type, "__length_hint__", iter_length_hint);
    reg(&dictview_type, "isdisjoint", view_isdisjoint);

    t = &property_type;
    reg(t, "getter", prop_getter); reg(t, "setter", prop_setter); reg(t, "deleter", prop_deleter);
    reg(t, "__get__", prop_get); reg(t, "__set__", prop_set);
    reg(&staticmethod_type, "__get__", wrap_get);
    reg(&classmethod_type, "__get__", wrap_get);
    reg(&func_type, "__get__", func_get);
}
