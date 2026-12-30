// Built-ins: String and RegExp.

static Value this_str(Value thisv, const char *name) {
    if (thisv.tag == T_STR) return thisv;
    if (IS_NULLISH(thisv)) return throw_error(E_TYPE, "String.prototype.%s called on null or undefined", name);
    return to_string(thisv);
}

#define THIS_STR(var, name) \
    Value var##_v = this_str(thisv, name); \
    TRY(var##_v); \
    Str *var = var##_v.s;

static Value String_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    Str *s = A_empty;
    if (argc) {
        if (argv[0].tag == T_SYM && !IS_EMPTY(thisv)) s = key_display(&argv[0].y->h);
        else {
            ARG_STR(x, 0);
            s = x;
        }
    }
    if (!IS_EMPTY(thisv)) return V_STR(s);
    Obj *o = obj_new(nt_proto(R.StringProto), CLS_STRING);
    o->u.prim = V_STR(s);
    return V_OBJ(o);
}

static Value String_fromCharCode(Value thisv, int argc, Value *argv, Obj *self) {
    bool cp = self->u.nat.magic;
    SB b;
    sb_init(&b);
    for (int i = 0; i < argc; i++) {
        bool e = false;
        double d = to_num_d(argv[i], &e);
        if (e) {
            sb_free(&b);
            return V_EXC;
        }
        if (cp) {
            if (d != trunc(d) || d < 0 || d > 0x10FFFF) {
                sb_free(&b);
                return throw_error(E_RANGE, "Invalid code point %s", "");
            }
            sb_ch(&b, (uint32_t)d);
        } else {
            uint16_t c = (uint16_t)to_uint32(d);
            sb_u16(&b, &c, 1);
        }
    }
    return V_STR(sb_done(&b));
}

static Value String_raw(Value thisv, int argc, Value *argv, Obj *self) {
    Value strs = ARG(0);
    Value raw = get(strs, K(A_raw));
    TRY(raw);
    uint32_t len;
    Value r = get_length(raw, &len);
    TRY(r);
    SB b;
    sb_init(&b);
    for (uint32_t i = 0; i < len; i++) {
        Value s = get_index(raw, i);
        if (!IS_EXC(s)) s = to_string(s);
        if (IS_EXC(s)) {
            sb_free(&b);
            return s;
        }
        sb_str(&b, s.s);
        if (i + 1 < len && (int)i + 1 < argc) {
            Value x = to_string(argv[i + 1]);
            if (IS_EXC(x)) {
                sb_free(&b);
                return x;
            }
            sb_str(&b, x.s);
        }
    }
    return V_STR(sb_done(&b));
}

static Value StringProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag == T_STR) return thisv;
    if (thisv.tag == T_OBJ && thisv.o->cls == CLS_STRING) return thisv.o->u.prim;
    return throw_error(E_TYPE, "String.prototype.toString requires that 'this' be a String");
}

static Value StringProto_charAt(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "charAt");
    ARG_NUM(d, 0);
    d = to_integer(d);
    int mode = self->u.nat.magic; // 0 charAt 1 charCodeAt 2 codePointAt 3 at
    if (mode == 3 && d < 0) d += s->len;
    if (d < 0 || d >= s->len) return mode == 0 ? V_STR(A_empty) : mode == 1 ? V_NUM(NAN) : V_UNDEF;
    uint32_t i = (uint32_t)d;
    switch (mode) {
    case 1: return V_NUM(s->c[i]);
    case 2: {
        uint32_t c = s->c[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s->len && s->c[i + 1] >= 0xDC00 && s->c[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s->c[i + 1] - 0xDC00);
        return V_NUM(c);
    }
    default: return str_char_at(s, i);
    }
}

static int64_t str_index_of(Str *s, Str *t, int64_t from) {
    if (t->len == 0) return from <= s->len ? from : s->len;
    if (t->len > s->len) return -1;
    for (int64_t i = from; i + t->len <= s->len; i++)
        if (s->c[i] == t->c[0] && !memcmp(s->c + i, t->c, t->len * 2)) return i;
    return -1;
}

static Value StringProto_indexOf(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "indexOf");
    int mode = self->u.nat.magic; // 0 indexOf 1 lastIndexOf 2 includes 3 startsWith 4 endsWith
    if (mode >= 2 && ARG(0).tag == T_OBJ && ARG(0).o->cls == CLS_REGEXP)
        return throw_error(E_TYPE, "First argument to String.prototype.%s must not be a regular expression",
                           mode == 2 ? "includes" : mode == 3 ? "startsWith" : "endsWith");
    ARG_STR(t, 0);
    if (mode == 1) {
        double from = s->len;
        if (argc > 1) {
            ARG_NUM(f, 1);
            if (f == f) from = to_integer(f);
        }
        if (from < 0) from = 0;
        if (from > s->len) from = s->len;
        for (int64_t i = (int64_t)from; i >= 0; i--)
            if (i + t->len <= s->len && !memcmp(s->c + i, t->c, t->len * 2)) return V_NUM(i);
        return V_NUM(-1);
    }
    if (mode == 4) {
        double end = s->len;
        if (argc > 1 && !IS_UNDEF(argv[1])) {
            ARG_NUM(e, 1);
            end = to_integer(e);
        }
        if (end < 0) end = 0;
        if (end > s->len) end = s->len;
        int64_t st = (int64_t)end - t->len;
        return V_BOOL(st >= 0 && !memcmp(s->c + st, t->c, t->len * 2));
    }
    ARG_NUM(f, 1);
    f = to_integer(f);
    if (f < 0) f = 0;
    if (f > s->len) f = s->len;
    if (mode == 3) return V_BOOL(f + t->len <= s->len && !memcmp(s->c + (uint32_t)f, t->c, t->len * 2));
    int64_t r = str_index_of(s, t, (int64_t)f);
    return mode == 2 ? V_BOOL(r >= 0) : V_NUM(r);
}

static Value StringProto_slice(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "slice");
    int mode = self->u.nat.magic; // 0 slice 1 substring 2 substr
    uint32_t len = s->len;
    ARG_NUM(a, 0);
    if (mode == 0) {
        double e = len;
        if (argc > 1 && !IS_UNDEF(argv[1])) {
            ARG_NUM(ee, 1);
            e = ee;
        }
        uint32_t from = (uint32_t)rel_index(a, len), to = (uint32_t)rel_index(e, len);
        return V_STR(str_sub(s, from, to > from ? to : from));
    }
    if (mode == 1) {
        double e = len;
        if (argc > 1 && !IS_UNDEF(argv[1])) {
            ARG_NUM(ee, 1);
            e = ee;
        }
        a = to_integer(a);
        e = to_integer(e);
        a = a < 0 ? 0 : a > len ? len : a;
        e = e < 0 ? 0 : e > len ? len : e;
        if (a > e) {
            double t = a;
            a = e;
            e = t;
        }
        return V_STR(str_sub(s, (uint32_t)a, (uint32_t)e));
    }
    double st = rel_index(a, len);
    double n = len - st;
    if (argc > 1 && !IS_UNDEF(argv[1])) {
        ARG_NUM(c, 1);
        c = to_integer(c);
        if (c < n) n = c;
    }
    if (n <= 0) return V_STR(A_empty);
    return V_STR(str_sub(s, (uint32_t)st, (uint32_t)(st + n)));
}

static uint32_t lower_char(uint32_t c) { return canon(c); }
static uint32_t upper_char(uint32_t c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 128) return c;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;
    if (c >= 0x430 && c <= 0x44F) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c;
}

static Value StringProto_case(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "toLowerCase");
    bool up = self->u.nat.magic;
    if (up)
        for (uint32_t i = 0; i < s->len; i++)
            if (s->c[i] == 0xDF) { // sharp s becomes SS
                SB b;
                sb_init(&b);
                for (uint32_t j = 0; j < s->len; j++) {
                    if (s->c[j] == 0xDF) sb_cstr(&b, "SS");
                    else sb_ch(&b, upper_char(s->c[j]));
                }
                return V_STR(sb_done(&b));
            }
    Str *r = str_new(s->len);
    bool changed = false;
    for (uint32_t i = 0; i < s->len; i++) {
        uint32_t c = s->c[i];
        r->c[i] = up ? upper_char(c) : lower_char(c);
        if (r->c[i] != c) changed = true;
    }
    if (!up) {
        // special: Latin capital letters A-grave..Thorn except multiply sign
        for (uint32_t i = 0; i < s->len; i++)
            if (s->c[i] == 0xD7) r->c[i] = 0xD7;
    }
    return V_STR(changed ? r : s);
}

static Value StringProto_trim(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "trim");
    int mode = self->u.nat.magic; // 0 both 1 start 2 end
    uint32_t a = 0, b = s->len;
    if (mode != 2)
        while (a < b && is_js_space(s->c[a])) a++;
    if (mode != 1)
        while (b > a && is_js_space(s->c[b - 1])) b--;
    return V_STR(str_sub(s, a, b));
}

static Value StringProto_pad(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "padStart");
    bool end = self->u.nat.magic;
    ARG_NUM(ml, 0);
    ml = to_integer(ml);
    Str *fill = intern_c(" ");
    if (argc > 1 && !IS_UNDEF(argv[1])) {
        ARG_STR(f, 1);
        fill = f;
    }
    if (ml <= s->len || !fill->len) return V_STR(s);
    if (ml > (1 << 29)) return throw_error(E_RANGE, "Invalid string length");
    uint32_t need = (uint32_t)ml - s->len;
    SB b;
    sb_init(&b);
    if (end) sb_str(&b, s);
    for (uint32_t i = 0; i < need; i++) sb_u16(&b, &fill->c[i % fill->len], 1);
    if (!end) sb_str(&b, s);
    return V_STR(sb_done(&b));
}

static Value StringProto_repeat(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "repeat");
    ARG_NUM(n, 0);
    n = to_integer(n);
    if (n < 0 || isinf(n)) return throw_error(E_RANGE, "Invalid count value: %s", isinf(n) ? "Infinity" : "-1");
    if (n * s->len > (1 << 29)) return throw_error(E_RANGE, "Invalid string length");
    Str *r = str_new((uint32_t)(n * s->len));
    for (uint32_t i = 0; i < (uint32_t)n; i++) memcpy(r->c + i * s->len, s->c, s->len * 2);
    return V_STR(r);
}

static Value StringProto_concat(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "concat");
    SB b;
    sb_init(&b);
    sb_str(&b, s);
    for (int i = 0; i < argc; i++) {
        Value x = to_string(argv[i]);
        if (IS_EXC(x)) {
            sb_free(&b);
            return x;
        }
        sb_str(&b, x.s);
    }
    return V_STR(sb_done(&b));
}

static Value StringProto_localeCompare(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "localeCompare");
    ARG_STR(t, 0);
    uint32_t n = s->len < t->len ? s->len : t->len;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = canon(s->c[i]), b = canon(t->c[i]);
        if (a != b) {
            // letters before punctuation is close enough; compare base forms
            bool la = isalnum(a), lb = isalnum(b);
            if (la != lb && a < 128 && b < 128) return V_NUM(la ? 1 : -1);
            return V_NUM(a < b ? -1 : 1);
        }
    }
    if (s->len != t->len) return V_NUM(s->len < t->len ? -1 : 1);
    for (uint32_t i = 0; i < n; i++)
        if (s->c[i] != t->c[i]) return V_NUM(s->c[i] > t->c[i] ? -1 : 1); // lower case first
    return V_NUM(0);
}

static Value StringProto_normalize(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "normalize");
    return V_STR(s);
}

static Value StringProto_iterator(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "[Symbol.iterator]");
    return V_OBJ(iter_new(R.StringIterProto, V_STR(s), ITER_STRING));
}

static Value StringProto_isWellFormed(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "isWellFormed");
    bool fix = self->u.nat.magic;
    Str *r = fix ? str_new(s->len) : NULL;
    bool ok = true;
    for (uint32_t i = 0; i < s->len; i++) {
        uint16_t c = s->c[i];
        bool bad = false;
        if (c >= 0xD800 && c < 0xDC00) {
            if (i + 1 < s->len && s->c[i + 1] >= 0xDC00 && s->c[i + 1] < 0xE000) {
                if (fix) {
                    r->c[i] = c;
                    r->c[i + 1] = s->c[i + 1];
                }
                i++;
                continue;
            }
            bad = true;
        } else if (c >= 0xDC00 && c < 0xE000)
            bad = true;
        if (bad) ok = false;
        if (fix) r->c[i] = bad ? 0xFFFD : c;
    }
    return fix ? V_STR(r) : V_BOOL(ok);
}

// --- RegExp ---

static int parse_flags(Str *f) {
    int fl = 0;
    for (uint32_t i = 0; i < f->len; i++) {
        int bit;
        switch (f->c[i]) {
        case 'g': bit = RE_G; break;
        case 'i': bit = RE_I; break;
        case 'm': bit = RE_M; break;
        case 's': bit = RE_S; break;
        case 'y': bit = RE_Y; break;
        case 'u': bit = RE_U; break;
        case 'v': bit = RE_U; break;
        case 'd': bit = RE_D; break;
        default: return -1;
        }
        if (fl & bit) return -1;
        fl |= bit;
    }
    return fl;
}

static Value regexp_create(Str *src, Str *flags, Obj *proto) {
    int fl = parse_flags(flags);
    if (fl < 0) {
        char *f = str_utf8(flags, NULL);
        Value e = throw_error(E_SYNTAX, "Invalid flags supplied to RegExp constructor '%s'", f);
        free(f);
        return e;
    }
    char err[200];
    Regex *re = regex_compile(src->c, src->len, fl, err, sizeof(err));
    if (!re) {
        char *s = str_utf8(src, NULL);
        Value e = throw_error(E_SYNTAX, "Invalid regular expression: /%s/: %s", s, err);
        free(s);
        return e;
    }
    Obj *o = obj_new(proto ? proto : R.RegExpProto, CLS_REGEXP);
    o->u.re.re = re;
    o->u.re.source = src->len ? src : intern_c("(?:)");
    o->u.re.flags = fl;
    obj_add(o, K(A_lastIndex), PF_WRITE)->v = V_NUM(0);
    return V_OBJ(o);
}

static Value RegExp_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    Value p = ARG(0), f = ARG(1);
    Str *src, *flags = A_empty;
    if (p.tag == T_OBJ && p.o->cls == CLS_REGEXP) {
        src = p.o->u.re.source;
        if (IS_UNDEF(f)) {
            SB b;
            sb_init(&b);
            const char *order = "dgimsuy";
            int bits[] = {RE_D, RE_G, RE_I, RE_M, RE_S, RE_U, RE_Y};
            for (int i = 0; i < 7; i++)
                if (p.o->u.re.flags & bits[i]) sb_ch(&b, order[i]);
            flags = sb_done(&b);
        }
        if (!IS_EMPTY(thisv) && IS_UNDEF(f)) return p;
    } else if (IS_UNDEF(p))
        src = A_empty;
    else {
        ARG_STR(s, 0);
        src = s;
    }
    if (!IS_UNDEF(f)) {
        ARG_STR(fs, 1);
        flags = fs;
    }
    return regexp_create(src, flags, IS_EMPTY(thisv) ? nt_proto(R.RegExpProto) : R.RegExpProto);
}

static Value this_regexp(Value thisv, const char *name) {
    if (thisv.tag != T_OBJ || thisv.o->cls != CLS_REGEXP)
        return throw_error(E_TYPE, "RegExp.prototype.%s requires that 'this' be a RegExp object", name);
    return thisv;
}

static Value regexp_flag_getter(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag == T_OBJ && thisv.o == R.RegExpProto) return V_UNDEF;
    Value r = this_regexp(thisv, "flags");
    TRY(r);
    return V_BOOL(r.o->u.re.flags & self->u.nat.magic);
}

static Str *regexp_flags_str(int fl) {
    SB b;
    sb_init(&b);
    const char *order = "dgimsuy";
    int bits[] = {RE_D, RE_G, RE_I, RE_M, RE_S, RE_U, RE_Y};
    for (int i = 0; i < 7; i++)
        if (fl & bits[i]) sb_ch(&b, order[i]);
    return sb_done(&b);
}

static Value RegExpProto_flags(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag == T_OBJ && thisv.o == R.RegExpProto) return V_STR(A_empty);
    Value r = this_regexp(thisv, "flags");
    TRY(r);
    return V_STR(regexp_flags_str(r.o->u.re.flags));
}

static Value RegExpProto_source(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag == T_OBJ && thisv.o == R.RegExpProto) return V_STR(intern_c("(?:)"));
    Value r = this_regexp(thisv, "source");
    TRY(r);
    // escape / for display
    Str *s = r.o->u.re.source;
    SB b;
    sb_init(&b);
    bool in_class = false;
    for (uint32_t i = 0; i < s->len; i++) {
        uint16_t c = s->c[i];
        if (c == '\\' && i + 1 < s->len) {
            sb_u16(&b, s->c + i, 2);
            i++;
            continue;
        }
        if (c == '[') in_class = true;
        else if (c == ']') in_class = false;
        if (c == '/' && !in_class) sb_cstr(&b, "\\/");
        else if (c == '\n') sb_cstr(&b, "\\n");
        else sb_u16(&b, &c, 1);
    }
    return V_STR(sb_done(&b));
}

static Value RegExpProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    Value src = get(thisv, K(A_source));
    TRY(src);
    Value fl = get(thisv, K(A_flags));
    TRY(fl);
    Value s1 = to_string(src);
    TRY(s1);
    Value s2 = to_string(fl);
    TRY(s2);
    SB b;
    sb_init(&b);
    sb_cstr(&b, "/");
    sb_str(&b, s1.s);
    sb_cstr(&b, "/");
    sb_str(&b, s2.s);
    return V_STR(sb_done(&b));
}

// Runs the regexp on s honoring lastIndex for g/y. Returns null or the
// match array.
static Value regexp_exec_raw(Obj *rx, Str *s) {
    int fl = rx->u.re.flags;
    bool global = fl & (RE_G | RE_Y);
    double li = 0;
    if (global) {
        Value l = get(V_OBJ(rx), K(A_lastIndex));
        TRY(l);
        bool e = false;
        li = to_integer(to_num_d(l, &e));
        if (e) return V_EXC;
        if (li > s->len || li < 0) {
            Value r = set(V_OBJ(rx), K(A_lastIndex), V_NUM(0));
            TRY(r);
            return V_NULL;
        }
    }
    Regex *re = rx->u.re.re;
    int nc = regex_ncaps(re);
    int *caps = xmalloc((nc + 1) * 2 * sizeof(int));
    int r = regex_exec(re, s->c, s->len, (uint32_t)li, caps);
    if (r < 0) {
        free(caps);
        return throw_error(E_RANGE, "Maximum call stack size exceeded (regular expression too complex)");
    }
    if (!r) {
        free(caps);
        if (global) {
            Value x = set(V_OBJ(rx), K(A_lastIndex), V_NUM(0));
            TRY(x);
        }
        return V_NULL;
    }
    if (global) {
        Value x = set(V_OBJ(rx), K(A_lastIndex), V_NUM(caps[1]));
        if (IS_EXC(x)) {
            free(caps);
            return x;
        }
    }
    Obj *a = array_new(nc + 1);
    for (int i = 0; i <= nc; i++) {
        int st = caps[i * 2], en = caps[i * 2 + 1];
        a->items[i] = st >= 0 && en >= st ? V_STR(str_sub(s, st, en)) : V_UNDEF;
    }
    a->len = nc + 1;
    obj_define(a, K(A_index), V_NUM(caps[0]), PF_DEFAULT);
    obj_define(a, K(A_input), V_STR(s), PF_DEFAULT);
    Value groups = V_UNDEF;
    bool named = false;
    for (int i = 1; i <= nc; i++)
        if (regex_group_name(re, i)) named = true;
    if (named) {
        Obj *g = obj_new(NULL, CLS_OBJECT);
        for (int i = 1; i <= nc; i++) {
            Str *n = regex_group_name(re, i);
            if (n) obj_define(g, K(n), a->items[i], PF_DEFAULT);
        }
        groups = V_OBJ(g);
    }
    obj_define(a, K(A_groups), groups, PF_DEFAULT);
    if (fl & RE_D) {
        Obj *ind = array_new(nc + 1);
        for (int i = 0; i <= nc; i++) {
            int st = caps[i * 2], en = caps[i * 2 + 1];
            if (st >= 0 && en >= st) {
                Obj *p = array_new(2);
                p->items[0] = V_NUM(st);
                p->items[1] = V_NUM(en);
                p->len = 2;
                ind->items[i] = V_OBJ(p);
            } else
                ind->items[i] = V_UNDEF;
        }
        ind->len = nc + 1;
        obj_define(a, K(A_indices), V_OBJ(ind), PF_DEFAULT);
    }
    free(caps);
    return V_OBJ(a);
}

static Value RegExpProto_exec(Value thisv, int argc, Value *argv, Obj *self) {
    Value r = this_regexp(thisv, "exec");
    TRY(r);
    ARG_STR(s, 0);
    return regexp_exec_raw(r.o, s);
}

static Value RegExpProto_test(Value thisv, int argc, Value *argv, Obj *self) {
    Value r = this_regexp(thisv, "test");
    TRY(r);
    ARG_STR(s, 0);
    Value m = regexp_exec_raw(r.o, s);
    TRY(m);
    return V_BOOL(m.tag != T_NULL);
}

static bool is_regexp(Value v) { return v.tag == T_OBJ && v.o->cls == CLS_REGEXP; }

// --- String methods that take patterns ---

// GetSubstitution: $$ $& $` $' $n $nn $<name>
static void substitute(SB *b, Str *repl, Str *s, uint32_t pos, Str *matched, Value *caps, int ncaps, Value groups) {
    for (uint32_t i = 0; i < repl->len; i++) {
        uint16_t c = repl->c[i];
        if (c != '$' || i + 1 >= repl->len) {
            sb_u16(b, &c, 1);
            continue;
        }
        uint16_t d = repl->c[i + 1];
        if (d == '$') {
            sb_ch(b, '$');
            i++;
        } else if (d == '&') {
            sb_str(b, matched);
            i++;
        } else if (d == '`') {
            sb_u16(b, s->c, pos);
            i++;
        } else if (d == '\'') {
            uint32_t e = pos + matched->len;
            if (e < s->len) sb_u16(b, s->c + e, s->len - e);
            i++;
        } else if (d >= '0' && d <= '9') {
            int n = d - '0';
            int used = 1;
            if (i + 2 < repl->len && repl->c[i + 2] >= '0' && repl->c[i + 2] <= '9') {
                int n2 = n * 10 + (repl->c[i + 2] - '0');
                if (n2 >= 1 && n2 <= ncaps) {
                    n = n2;
                    used = 2;
                }
            }
            if (n >= 1 && n <= ncaps) {
                Value v = caps[n - 1];
                if (v.tag == T_STR) sb_str(b, v.s);
                i += used;
            } else
                sb_ch(b, '$');
        } else if (d == '<' && !IS_UNDEF(groups)) {
            uint32_t j = i + 2;
            while (j < repl->len && repl->c[j] != '>') j++;
            if (j >= repl->len) {
                sb_ch(b, '$');
                continue;
            }
            Str *name = intern_u16(repl->c + i + 2, j - i - 2);
            Value v = get(groups, K(name));
            if (v.tag == T_STR) sb_str(b, v.s);
            else if (!IS_UNDEF(v) && !IS_EXC(v)) {
                Value x = to_string(v);
                if (!IS_EXC(x)) sb_str(b, x.s);
            }
            i = j;
        } else
            sb_ch(b, '$');
    }
}

static Value StringProto_replace(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "replace");
    bool all = self->u.nat.magic;
    Value pat = ARG(0), rep = ARG(1);
    bool fn = is_callable(rep);
    Str *repl = NULL;
    if (!fn) {
        ARG_STR(r, 1);
        repl = r;
    }
    SB b;
    sb_init(&b);
    if (is_regexp(pat)) {
        Obj *rx = pat.o;
        bool global = rx->u.re.flags & RE_G;
        if (all && !global) {
            sb_free(&b);
            return throw_error(E_TYPE, "replaceAll must be called with a global RegExp");
        }
        if (global) {
            Value x = set(pat, K(A_lastIndex), V_NUM(0));
            TRY(x);
        }
        uint32_t last = 0;
        for (;;) {
            Value m = regexp_exec_raw(rx, s);
            if (IS_EXC(m)) {
                sb_free(&b);
                return m;
            }
            if (m.tag == T_NULL) break;
            Obj *ma = m.o;
            Str *matched = ma->items[0].s;
            uint32_t pos = (uint32_t)get(m, K(A_index)).n;
            Value groups = get(m, K(A_groups));
            if (pos >= last) sb_u16(&b, s->c + last, pos - last);
            int nc = ma->len - 1;
            if (fn) {
                Value *args = xmalloc((nc + 4) * sizeof(Value));
                int k = 0;
                args[k++] = V_STR(matched);
                for (int i = 0; i < nc; i++) args[k++] = ma->items[i + 1];
                args[k++] = V_NUM(pos);
                args[k++] = V_STR(s);
                if (!IS_UNDEF(groups)) args[k++] = groups;
                Value r = call(rep, V_UNDEF, k, args);
                free(args);
                if (!IS_EXC(r)) r = to_string(r);
                if (IS_EXC(r)) {
                    sb_free(&b);
                    return r;
                }
                sb_str(&b, r.s);
            } else
                substitute(&b, repl, s, pos, matched, ma->items + 1, nc, groups);
            last = pos + matched->len;
            if (!global) break;
            if (!matched->len) { // don't loop on an empty match
                Value li = get(pat, K(A_lastIndex));
                double l = li.tag == T_NUM ? li.n : 0;
                uint32_t step = 1;
                if ((rx->u.re.flags & RE_U) && l < s->len && s->c[(uint32_t)l] >= 0xD800 && s->c[(uint32_t)l] < 0xDC00) step = 2;
                set(pat, K(A_lastIndex), V_NUM(l + step));
            }
        }
        if (last < s->len) sb_u16(&b, s->c + last, s->len - last);
        return V_STR(sb_done(&b));
    }
    ARG_STR(t, 0);
    uint32_t last = 0;
    int64_t pos = str_index_of(s, t, 0);
    if (pos < 0) {
        sb_free(&b);
        return V_STR(s);
    }
    while (pos >= 0) {
        sb_u16(&b, s->c + last, pos - last);
        if (fn) {
            Value args[3] = {V_STR(t), V_NUM(pos), V_STR(s)};
            Value r = call(rep, V_UNDEF, 3, args);
            if (!IS_EXC(r)) r = to_string(r);
            if (IS_EXC(r)) {
                sb_free(&b);
                return r;
            }
            sb_str(&b, r.s);
        } else
            substitute(&b, repl, s, pos, t, NULL, 0, V_UNDEF);
        last = pos + t->len;
        if (!all) break;
        pos = str_index_of(s, t, t->len ? last : last + 1);
        if (!t->len && last >= s->len) {
            if (last == s->len && pos < 0) break;
        }
    }
    if (last < s->len) sb_u16(&b, s->c + last, s->len - last);
    return V_STR(sb_done(&b));
}

static Value StringProto_split(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "split");
    Value sep = ARG(0);
    uint32_t lim = UINT32_MAX;
    if (argc > 1 && !IS_UNDEF(argv[1])) {
        ARG_NUM(l, 1);
        lim = to_uint32(l);
    }
    Obj *a = array_new(0);
    if (!lim) return V_OBJ(a);
    if (IS_UNDEF(sep)) {
        array_push(a, V_STR(s));
        return V_OBJ(a);
    }
    if (is_regexp(sep)) {
        Obj *rx = sep.o;
        Regex *re = rx->u.re.re;
        int nc = regex_ncaps(re);
        int *caps = xmalloc((nc + 1) * 2 * sizeof(int));
        int saved = re->flags;
        re->flags |= RE_Y;
        if (!s->len) {
            int r = regex_exec(re, s->c, 0, 0, caps);
            re->flags = saved;
            free(caps);
            if (!r) array_push(a, V_STR(s));
            return V_OBJ(a);
        }
        uint32_t p = 0, q = 0;
        while (q < s->len) {
            int r = regex_exec(re, s->c, s->len, q, caps);
            if (r < 0) {
                re->flags = saved;
                free(caps);
                return throw_error(E_RANGE, "regular expression too complex");
            }
            if (!r || (uint32_t)caps[1] == p || caps[1] > (int)s->len) {
                q++;
                continue;
            }
            array_push(a, V_STR(str_sub(s, p, q)));
            if (a->len >= lim) break;
            for (int i = 1; i <= nc; i++) {
                int st = caps[i * 2], en = caps[i * 2 + 1];
                array_push(a, st >= 0 ? V_STR(str_sub(s, st, en)) : V_UNDEF);
                if (a->len >= lim) break;
            }
            if (a->len >= lim) break;
            p = q = caps[1];
        }
        re->flags = saved;
        free(caps);
        if (a->len < lim) array_push(a, V_STR(str_sub(s, p, s->len)));
        return V_OBJ(a);
    }
    ARG_STR(t, 0);
    if (!t->len) {
        for (uint32_t i = 0; i < s->len && a->len < lim; i++) array_push(a, str_char_at(s, i));
        return V_OBJ(a);
    }
    uint32_t last = 0;
    for (;;) {
        int64_t pos = str_index_of(s, t, last);
        if (pos < 0) break;
        array_push(a, V_STR(str_sub(s, last, pos)));
        if (a->len >= lim) return V_OBJ(a);
        last = pos + t->len;
    }
    array_push(a, V_STR(str_sub(s, last, s->len)));
    return V_OBJ(a);
}

static Value to_regexp(Value v, const char *flags) {
    if (is_regexp(v)) return v;
    Str *src = A_empty;
    if (!IS_UNDEF(v)) {
        Value s = to_string(v);
        TRY(s);
        src = s.s;
    }
    return regexp_create(src, intern_c(flags), NULL);
}

static Value StringProto_match(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "match");
    Value rv = to_regexp(ARG(0), "");
    TRY(rv);
    Obj *rx = rv.o;
    if (!(rx->u.re.flags & RE_G)) return regexp_exec_raw(rx, s);
    Value x = set(rv, K(A_lastIndex), V_NUM(0));
    TRY(x);
    Obj *a = array_new(0);
    for (;;) {
        Value m = regexp_exec_raw(rx, s);
        TRY(m);
        if (m.tag == T_NULL) break;
        Str *ms = m.o->items[0].s;
        array_push(a, V_STR(ms));
        if (!ms->len) {
            Value li = get(rv, K(A_lastIndex));
            set(rv, K(A_lastIndex), V_NUM((li.tag == T_NUM ? li.n : 0) + 1));
        }
    }
    return a->len ? V_OBJ(a) : V_NULL;
}

static Value StringProto_search(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "search");
    Value rv = to_regexp(ARG(0), "");
    TRY(rv);
    Regex *re = rv.o->u.re.re;
    int nc = regex_ncaps(re);
    int *caps = xmalloc((nc + 1) * 2 * sizeof(int));
    int r = regex_exec(re, s->c, s->len, 0, caps);
    int pos = r > 0 ? caps[0] : -1;
    free(caps);
    return V_NUM(pos);
}

// matchAll: an iterator over exec results
static Value MatchAll_next(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag != T_OBJ || thisv.o->cls != CLS_ITER) return throw_error(E_TYPE, "not a RegExp String Iterator");
    Obj *it = thisv.o;
    if (IS_UNDEF(it->u.it.obj)) return make_iter_result(V_UNDEF, true);
    Obj *pair = it->u.it.obj.o; // [regexp, string]
    Value rx = pair->items[0];
    Str *s = pair->items[1].s;
    Value m = regexp_exec_raw(rx.o, s);
    TRY(m);
    if (m.tag == T_NULL) {
        it->u.it.obj = V_UNDEF;
        return make_iter_result(V_UNDEF, true);
    }
    if (!(rx.o->u.re.flags & RE_G)) it->u.it.obj = V_UNDEF;
    else if (!m.o->items[0].s->len) {
        Value li = get(rx, K(A_lastIndex));
        set(rx, K(A_lastIndex), V_NUM((li.tag == T_NUM ? li.n : 0) + 1));
    }
    return make_iter_result(m, false);
}

static Value StringProto_matchAll(Value thisv, int argc, Value *argv, Obj *self) {
    THIS_STR(s, "matchAll");
    Value p = ARG(0);
    if (is_regexp(p) && !(p.o->u.re.flags & RE_G))
        return throw_error(E_TYPE, "String.prototype.matchAll called with a non-global RegExp argument");
    Value rv = to_regexp(p, "g");
    TRY(rv);
    // a copy, so the caller's lastIndex is left alone
    Value copy = regexp_create(rv.o->u.re.source, regexp_flags_str(rv.o->u.re.flags), NULL);
    TRY(copy);
    Value li = get(rv, K(A_lastIndex));
    TRY(li);
    set(copy, K(A_lastIndex), li);
    Obj *pair = array_new(2);
    pair->items[0] = copy;
    pair->items[1] = V_STR(s);
    pair->len = 2;
    Obj *it = iter_new(R.RegExpIterProto, V_OBJ(pair), ITER_REGEXP_ALL);
    return V_OBJ(it);
}

static void init_string(void) {
    Obj *S_ = defctor("String", String_ctor, 1, R.StringProto, 0);
    defn_m(S_, "fromCharCode", String_fromCharCode, 1, 0);
    defn_m(S_, "fromCodePoint", String_fromCharCode, 1, 1);
    defn(S_, "raw", String_raw, 1);
    Obj *SP = R.StringProto;
    defn(SP, "toString", StringProto_toString, 0);
    defn(SP, "valueOf", StringProto_toString, 0);
    defn_m(SP, "charAt", StringProto_charAt, 1, 0);
    defn_m(SP, "charCodeAt", StringProto_charAt, 1, 1);
    defn_m(SP, "codePointAt", StringProto_charAt, 1, 2);
    defn_m(SP, "at", StringProto_charAt, 1, 3);
    defn_m(SP, "indexOf", StringProto_indexOf, 1, 0);
    defn_m(SP, "lastIndexOf", StringProto_indexOf, 1, 1);
    defn_m(SP, "includes", StringProto_indexOf, 1, 2);
    defn_m(SP, "startsWith", StringProto_indexOf, 1, 3);
    defn_m(SP, "endsWith", StringProto_indexOf, 1, 4);
    defn_m(SP, "slice", StringProto_slice, 2, 0);
    defn_m(SP, "substring", StringProto_slice, 2, 1);
    defn_m(SP, "substr", StringProto_slice, 2, 2);
    defn_m(SP, "toLowerCase", StringProto_case, 0, 0);
    defn_m(SP, "toUpperCase", StringProto_case, 0, 1);
    defn_m(SP, "toLocaleLowerCase", StringProto_case, 0, 0);
    defn_m(SP, "toLocaleUpperCase", StringProto_case, 0, 1);
    defn_m(SP, "trim", StringProto_trim, 0, 0);
    defn_m(SP, "trimStart", StringProto_trim, 0, 1);
    defn_m(SP, "trimEnd", StringProto_trim, 0, 2);
    defn_m(SP, "trimLeft", StringProto_trim, 0, 1);
    defn_m(SP, "trimRight", StringProto_trim, 0, 2);
    defn_m(SP, "padStart", StringProto_pad, 2, 0);
    defn_m(SP, "padEnd", StringProto_pad, 2, 1);
    defn(SP, "repeat", StringProto_repeat, 1);
    defn(SP, "concat", StringProto_concat, 1);
    defn(SP, "localeCompare", StringProto_localeCompare, 1);
    defn(SP, "normalize", StringProto_normalize, 0);
    defn_m(SP, "replace", StringProto_replace, 2, 0);
    defn_m(SP, "replaceAll", StringProto_replace, 2, 1);
    defn(SP, "split", StringProto_split, 2);
    defn(SP, "match", StringProto_match, 1);
    defn(SP, "matchAll", StringProto_matchAll, 1);
    defn(SP, "search", StringProto_search, 1);
    defn_m(SP, "isWellFormed", StringProto_isWellFormed, 0, 0);
    defn_m(SP, "toWellFormed", StringProto_isWellFormed, 0, 1);
    defn_sym(SP, R.sym_iterator, "[Symbol.iterator]", StringProto_iterator, 0, 0);
    defn(R.RegExpIterProto, "next", MatchAll_next, 0);

    R.RegExpProto = obj_plain();
    defctor("RegExp", RegExp_ctor, 2, R.RegExpProto, 0);
    Obj *RP_ = R.RegExpProto;
    defn(RP_, "exec", RegExpProto_exec, 1);
    defn(RP_, "test", RegExpProto_test, 1);
    defn(RP_, "toString", RegExpProto_toString, 0);
    def_getter(RP_, "source", RegExpProto_source, 0);
    def_getter(RP_, "flags", RegExpProto_flags, 0);
    def_getter(RP_, "global", regexp_flag_getter, RE_G);
    def_getter(RP_, "ignoreCase", regexp_flag_getter, RE_I);
    def_getter(RP_, "multiline", regexp_flag_getter, RE_M);
    def_getter(RP_, "dotAll", regexp_flag_getter, RE_S);
    def_getter(RP_, "sticky", regexp_flag_getter, RE_Y);
    def_getter(RP_, "unicode", regexp_flag_getter, RE_U);
    def_getter(RP_, "hasIndices", regexp_flag_getter, RE_D);
}
