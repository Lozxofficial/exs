// Printing values the way Node's util.inspect does (console.log uses it),
// so programs print the same here as under Node.

typedef struct ICtx {
    int depth;        // how deep to go before [Object]
    int indent;       // indentationLvl
    int current_depth;
    Obj **seen;
    uint32_t nseen, capseen;
    Obj **circ; // circular targets, index = position + 1
    uint32_t ncirc, capcirc;
} ICtx;

typedef struct SList {
    Str **v;
    uint32_t n, cap;
} SList;

static void sl_push(SList *l, Str *s) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->v = xrealloc(l->v, l->cap * sizeof(Str *));
    }
    l->v[l->n++] = s;
}

static Str *fmt_value(ICtx *c, Value v, int rt);

static Str *cat(const char *a, Str *s, const char *b) {
    SB sb;
    sb_init(&sb);
    if (a) sb_cstr(&sb, a);
    if (s) sb_str(&sb, s);
    if (b) sb_cstr(&sb, b);
    return sb_done(&sb);
}

static bool str_has(Str *s, uint16_t ch) {
    for (uint32_t i = 0; i < s->len; i++)
        if (s->c[i] == ch) return true;
    return false;
}

static Str *str_escape(Str *s) {
    uint16_t q = '\'';
    if (str_has(s, '\'')) {
        if (!str_has(s, '"')) q = '"';
        else if (!str_has(s, '`')) {
            bool dollar_brace = false;
            for (uint32_t i = 0; i + 1 < s->len; i++)
                if (s->c[i] == '$' && s->c[i + 1] == '{') dollar_brace = true;
            if (!dollar_brace) q = '`';
        }
    }
    SB b;
    sb_init(&b);
    sb_u16(&b, &q, 1);
    for (uint32_t i = 0; i < s->len; i++) {
        uint16_t ch = s->c[i];
        char buf[12];
        if (ch == q || ch == '\\') {
            sb_ch(&b, '\\');
            sb_u16(&b, &ch, 1);
        } else if (ch == '\n') sb_cstr(&b, "\\n");
        else if (ch == '\t') sb_cstr(&b, "\\t");
        else if (ch == '\b') sb_cstr(&b, "\\b");
        else if (ch == '\f') sb_cstr(&b, "\\f");
        else if (ch == '\r') sb_cstr(&b, "\\r");
        else if (ch < 0x20 || (ch >= 0x7f && ch <= 0x9f)) {
            snprintf(buf, sizeof(buf), "\\x%02X", ch);
            sb_cstr(&b, buf);
        } else if (ch >= 0xD800 && ch < 0xE000) {
            bool paired = (ch < 0xDC00 && i + 1 < s->len && s->c[i + 1] >= 0xDC00 && s->c[i + 1] < 0xE000);
            if (paired) {
                sb_u16(&b, s->c + i, 2);
                i++;
            } else {
                snprintf(buf, sizeof(buf), "\\u%04X", ch);
                sb_cstr(&b, buf);
            }
        } else
            sb_u16(&b, &ch, 1);
    }
    sb_u16(&b, &q, 1);
    return sb_done(&b);
}

static Str *sym_string(Sym *y) {
    SB b;
    sb_init(&b);
    sb_cstr(&b, "Symbol(");
    if (y->desc) sb_str(&b, y->desc);
    sb_cstr(&b, ")");
    return sb_done(&b);
}

static Str *fmt_number(double d) {
    if (d == 0 && signbit(d)) return intern_c("-0");
    return num_to_str(d);
}

static Str *fmt_primitive(ICtx *c, Value v) {
    switch (v.tag) {
    case T_UNDEF: return A_undefined;
    case T_NULL: return A_null;
    case T_BOOL: return v.b ? A_true : A_false;
    case T_NUM: return fmt_number(v.n);
    case T_SYM: return sym_string(v.y);
    case T_STR: {
        Str *s = v.s;
        if (s->len > 16 && (int)s->len > 80 - c->indent - 4) {
            // one piece per line, joined with +
            SB b;
            sb_init(&b);
            uint32_t st = 0;
            bool first = true;
            for (uint32_t i = 0; i <= s->len; i++) {
                if (i == s->len || s->c[i] == '\n') {
                    uint32_t en = i < s->len ? i + 1 : i;
                    if (en == st) break;
                    if (!first) {
                        sb_cstr(&b, " +\n");
                        for (int k = 0; k < c->indent + 2; k++) sb_ch(&b, ' ');
                    }
                    sb_str(&b, str_escape(str_sub(s, st, en)));
                    first = false;
                    st = en;
                }
            }
            return sb_done(&b);
        }
        return str_escape(s);
    }
    default: return A_empty;
    }
}

static bool is_ident_key(Str *s) {
    if (!s->len) return false;
    for (uint32_t i = 0; i < s->len; i++) {
        uint16_t ch = s->c[i];
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || (i && ch >= '0' && ch <= '9');
        if (!ok) return false;
    }
    return true;
}

// The name of the nearest constructor on the prototype chain, or NULL
// for objects without a prototype.
static Str *ctor_name(Obj *o, bool *null_proto) {
    *null_proto = false;
    if (!o->proto && o != R.ObjectProto) {
        *null_proto = true;
        return NULL;
    }
    for (Obj *p = o; p; p = p->proto) {
        Prop *cp = obj_find(p, K(A_constructor));
        if (cp && !(cp->flags & PF_ACCESSOR) && cp->v.tag == T_OBJ && is_callable(cp->v)) {
            Str *n = func_name_of(cp->v.o);
            if (n->len) return n;
        }
    }
    return NULL;
}

static Str *tag_of(Obj *o) {
    for (Obj *p = o; p; p = p->proto) {
        Prop *tp = obj_find(p, &R.sym_toStringTag->h);
        if (tp) {
            if (!(tp->flags & PF_ACCESSOR) && tp->v.tag == T_STR) return tp->v.s;
            return A_empty;
        }
    }
    return A_empty;
}

// Node's getPrefix: "Foo(2) [Tag] "
static Str *get_prefix(Str *ctor, bool null_proto, Str *tag, const char *fallback, const char *size) {
    SB b;
    sb_init(&b);
    if (null_proto || !ctor) {
        sb_cstr(&b, "[");
        sb_cstr(&b, fallback);
        sb_cstr(&b, size);
        sb_cstr(&b, ": null prototype] ");
        if (tag->len && !(str_eq(tag, intern_c(fallback)))) {
            sb_cstr(&b, "[");
            sb_str(&b, tag);
            sb_cstr(&b, "] ");
        }
        return sb_done(&b);
    }
    sb_str(&b, ctor);
    sb_cstr(&b, size);
    sb_cstr(&b, " ");
    if (tag->len && !str_eq(tag, ctor)) {
        sb_cstr(&b, "[");
        sb_str(&b, tag);
        sb_cstr(&b, "] ");
    }
    return sb_done(&b);
}

static Str *fmt_key(Key k, bool enumerable) {
    if (k->type == GC_SYM) return cat("[", sym_string((Sym *)k), "]");
    Str *s = (Str *)k;
    if (str_eq(s, A___proto__)) return intern_c("['__proto__']");
    if (!enumerable) return cat("[", s, "]");
    if (is_ident_key(s)) return s;
    return str_escape(s);
}

static Str *fmt_property(ICtx *c, Obj *o, Key k, int rt, bool array_type) {
    Prop *p = obj_find(o, k);
    Str *s;
    if (!p) s = A_undefined;
    else if (p->flags & PF_ACCESSOR) {
        bool g = !IS_UNDEF(p->v), st = !IS_UNDEF(p->set);
        s = intern_c(g && st ? "[Getter/Setter]" : g ? "[Getter]" : st ? "[Setter]" : "undefined");
    } else {
        c->indent += 2;
        s = fmt_value(c, p->v, rt);
        c->indent -= 2;
    }
    if (array_type) return s;
    SB b;
    sb_init(&b);
    sb_str(&b, fmt_key(k, !p || (p->flags & PF_ENUM)));
    sb_cstr(&b, ": ");
    sb_str(&b, s);
    return sb_done(&b);
}

static bool below_break_length(SList *out, int start, Str *base) {
    int total = out->n + start;
    if (total + (int)out->n > 80) return false;
    for (uint32_t i = 0; i < out->n; i++) {
        total += out->v[i]->len;
        if (total > 80) return false;
    }
    return !base || !str_has(base, '\n');
}

static double dmin(double a, double b) { return a < b ? a : b; }
static double dmax(double a, double b) { return a > b ? a : b; }

static void group_array_elements(ICtx *c, SList *out, Obj *arr, bool has_more) {
    uint32_t total = 0, maxlen = 0, olen = out->n;
    if (has_more) olen--;
    uint32_t sep = 2;
    uint32_t *dlen = xmalloc((olen + 1) * sizeof(uint32_t));
    for (uint32_t i = 0; i < olen; i++) {
        uint32_t len = out->v[i]->len;
        dlen[i] = len;
        total += len + sep;
        if (maxlen < len) maxlen = len;
    }
    uint32_t actual_max = maxlen + sep;
    if (actual_max * 3 + c->indent < 80 && ((double)total / actual_max > 5 || maxlen <= 6)) {
        double bias = sqrt(actual_max - (double)total / out->n);
        double biased_max = dmax(actual_max - 3 - bias, 1);
        double cols = dmin(dmin(round(sqrt(2.5 * biased_max * olen) / biased_max), floor((80.0 - c->indent) / actual_max)), dmin(3 * 4, 15));
        if (cols <= 1) {
            free(dlen);
            return;
        }
        uint32_t columns = (uint32_t)cols;
        uint32_t *maxline = xmalloc(columns * sizeof(uint32_t));
        for (uint32_t i = 0; i < columns; i++) {
            uint32_t ll = 0;
            for (uint32_t j = i; j < out->n; j += columns)
                if (j < olen && dlen[j] > ll) ll = dlen[j];
            maxline[i] = ll + sep;
        }
        bool pad_start = arr != NULL;
        if (arr)
            for (uint32_t i = 0; i < arr->len && i < olen; i++)
                if (arr->items[i].tag != T_NUM) {
                    pad_start = false;
                    break;
                }
        SList tmp = {0};
        for (uint32_t i = 0; i < olen; i += columns) {
            uint32_t max = i + columns < olen ? i + columns : olen;
            SB b;
            sb_init(&b);
            uint32_t j = i;
            for (; j < max - 1; j++) {
                uint32_t w = dlen[j] + 2;
                uint32_t pad = maxline[j - i] > w ? maxline[j - i] - w : 0;
                if (pad_start)
                    for (uint32_t k = 0; k < pad; k++) sb_ch(&b, ' ');
                sb_str(&b, out->v[j]);
                sb_cstr(&b, ", ");
                if (!pad_start)
                    for (uint32_t k = 0; k < pad; k++) sb_ch(&b, ' ');
            }
            if (pad_start) {
                uint32_t want = maxline[j - i] - sep;
                for (uint32_t k = dlen[j]; k < want; k++) sb_ch(&b, ' ');
            }
            sb_str(&b, out->v[j]);
            sl_push(&tmp, sb_done(&b));
        }
        if (has_more) sl_push(&tmp, out->v[olen]);
        free(out->v);
        *out = tmp;
        free(maxline);
    }
    free(dlen);
}

static Str *reduce_to_single(ICtx *c, SList *out, Str *base, const char *open, Str *open_s, const char *close,
                             bool array_type, int rt, Obj *arr, bool has_more) {
    uint32_t entries = out->n;
    if (array_type && entries > 6) group_array_elements(c, out, arr, has_more);
    SB b;
    sb_init(&b);
    Str *br0 = open_s ? open_s : intern_c(open);
    if (c->current_depth - rt < 3 && entries == out->n) {
        int start = out->n + c->indent + br0->len + (base ? base->len : 0) + 10;
        if (below_break_length(out, start, base)) {
            bool nl = false;
            for (uint32_t i = 0; i < out->n && !nl; i++)
                if (str_has(out->v[i], '\n')) nl = true;
            if (!nl) {
                if (base && base->len) {
                    sb_str(&b, base);
                    sb_ch(&b, ' ');
                }
                sb_str(&b, br0);
                sb_ch(&b, ' ');
                for (uint32_t i = 0; i < out->n; i++) {
                    if (i) sb_cstr(&b, ", ");
                    sb_str(&b, out->v[i]);
                }
                sb_ch(&b, ' ');
                sb_cstr(&b, close);
                return sb_done(&b);
            }
        }
    }
    if (base && base->len) {
        sb_str(&b, base);
        sb_ch(&b, ' ');
    }
    sb_str(&b, br0);
    for (uint32_t i = 0; i < out->n; i++) {
        sb_ch(&b, '\n');
        for (int k = 0; k < c->indent + 2; k++) sb_ch(&b, ' ');
        sb_str(&b, out->v[i]);
        if (i + 1 < out->n) sb_ch(&b, ',');
    }
    sb_ch(&b, '\n');
    for (int k = 0; k < c->indent; k++) sb_ch(&b, ' ');
    sb_cstr(&b, close);
    return sb_done(&b);
}

static Str *fn_base(Obj *o, Str *ctor, bool null_proto, Str *tag) {
    SB b;
    sb_init(&b);
    Obj *t = o;
    if (t->cls == CLS_FUNCTION && (t->u.fn.func->flags & FN_CLASS)) {
        Str *nm = func_name_of(o);
        Str *name = nm->len ? nm : NULL;
        sb_cstr(&b, "[class ");
        if (name) sb_str(&b, name);
        else sb_cstr(&b, "(anonymous)");
        if (ctor && !null_proto && !str_eq(ctor, intern_c("Function"))) {
            sb_cstr(&b, " [");
            sb_str(&b, ctor);
            sb_cstr(&b, "]");
        }
        if (o->proto && o->proto != R.FunctionProto) {
            Str *sup = func_name_of(o->proto);
            if (sup->len) {
                sb_cstr(&b, " extends ");
                sb_str(&b, sup);
            }
        } else if (!o->proto)
            sb_cstr(&b, " extends [null prototype]");
        sb_cstr(&b, "]");
        return sb_done(&b);
    }
    const char *type = "Function";
    if (t->cls == CLS_FUNCTION) {
        int fl = t->u.fn.func->flags;
        if ((fl & FN_ASYNC) && (fl & FN_GENERATOR)) type = "AsyncGeneratorFunction";
        else if (fl & FN_ASYNC) type = "AsyncFunction";
        else if (fl & FN_GENERATOR) type = "GeneratorFunction";
    }
    sb_cstr(&b, "[");
    sb_cstr(&b, type);
    if (null_proto) sb_cstr(&b, " (null prototype)");
    Str *name = func_name_of(o);
    if (!name->len) sb_cstr(&b, " (anonymous)");
    else {
        sb_cstr(&b, ": ");
        sb_str(&b, name);
    }
    sb_cstr(&b, "]");
    if (ctor && !str_eq(ctor, intern_c(type)) && !str_eq(ctor, intern_c("Function"))) {
        sb_ch(&b, ' ');
        sb_str(&b, ctor);
    }
    if (tag->len && (!ctor || !str_eq(tag, ctor))) {
        sb_cstr(&b, " [");
        sb_str(&b, tag);
        sb_cstr(&b, "]");
    }
    return sb_done(&b);
}

static Str *error_base(ICtx *c, Obj *o) {
    Obj *owner;
    Prop *sp = obj_lookup(o, K(A_stack), &owner);
    Str *stack = NULL;
    if (sp && !(sp->flags & PF_ACCESSOR) && sp->v.tag == T_STR && sp->v.s->len) stack = sp->v.s;
    if (!stack) {
        Value s = ErrorProto_toString(V_OBJ(o), 0, NULL, NULL);
        if (IS_EXC(s)) {
            R.has_exc = false;
            s = V_STR(intern_c("Error"));
        }
        return cat("[", s.s, "]");
    }
    if (!c->indent) return stack;
    SB b;
    sb_init(&b);
    for (uint32_t i = 0; i < stack->len; i++) {
        sb_u16(&b, stack->c + i, 1);
        if (stack->c[i] == '\n')
            for (int k = 0; k < c->indent; k++) sb_ch(&b, ' ');
    }
    return sb_done(&b);
}

static Str *date_base(Obj *o) {
    double t = o->u.prim.n;
    if (t != t) return intern_c("Invalid Date");
    return date_iso(t);
}

static Str *fmt_object(ICtx *c, Obj *o, int rt) {
    bool null_proto;
    Str *ctor = ctor_name(o, &null_proto);
    Str *tag = tag_of(o);
    if (tag->len && ctor && str_eq(tag, ctor)) tag = A_empty;
    // the enumerable own keys (strings, then symbols), without indices for array-likes
    Value *ks, *ys;
    uint32_t nks, nys;
    own_keys(o, &ks, &nks, false, true, true);
    own_keys(o, &ys, &nys, true, false, true);
    bool arraylike = o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS || o->cls == CLS_STRING;
    SList keys = {0};
    Key *kk = xmalloc((nks + nys + 1) * sizeof(Key));
    uint32_t nk = 0;
    for (uint32_t i = 0; i < nks; i++) {
        uint32_t ix;
        if (arraylike && str_is_index(ks[i].s, &ix)) continue;
        kk[nk++] = &ks[i].s->h;
    }
    for (uint32_t i = 0; i < nys; i++) kk[nk++] = &ys[i].y->h;
    free(ks);
    free(ys);
    (void)keys;

    Str *base = NULL;
    const char *open = "{", *close = "}";
    Str *open_s = NULL;
    bool array_type = false;
    int kind = 0; // 0 plain 1 array 2 set 3 map 4 promise 5 weak
    char size[32] = "";
    Str *result = NULL;

    if (o->cls == CLS_ARRAY) {
        snprintf(size, sizeof(size), "(%u)", o->len);
        Str *prefix = (ctor && str_eq(ctor, intern_c("Array")) && !tag->len) ? A_empty : get_prefix(ctor, null_proto, tag, "Array", size);
        open_s = cat(NULL, prefix, "[");
        close = "]";
        array_type = true;
        kind = 1;
        if (o->len == 0 && nk == 0) result = cat(NULL, open_s, "]");
    } else if (o->cls == CLS_ARGUMENTS) {
        open = "[Arguments] [";
        close = "]";
        array_type = true;
        kind = 1;
        if (o->len == 0 && nk == 0) result = intern_c("[Arguments] []");
    } else if (o->cls == CLS_SET || o->cls == CLS_MAP) {
        bool set = o->cls == CLS_SET;
        uint32_t live = o->u.map ? o->u.map->live : 0;
        snprintf(size, sizeof(size), "(%u)", live);
        Str *prefix = get_prefix(ctor, null_proto, tag, set ? "Set" : "Map", size);
        open_s = cat(NULL, prefix, "{");
        kind = set ? 2 : 3;
        if (live == 0 && nk == 0) result = cat(NULL, prefix, "{}");
    } else if (is_callable(V_OBJ(o))) {
        base = fn_base(o, ctor, null_proto, tag);
        if (nk == 0) result = base;
    } else if (o->cls == CLS_REGEXP) {
        Value s = RegExpProto_toString(V_OBJ(o), 0, NULL, NULL);
        if (IS_EXC(s)) {
            R.has_exc = false;
            s = V_STR(intern_c("/(?:)/"));
        }
        base = s.s;
        Str *prefix = get_prefix(ctor, null_proto, tag, "RegExp", "");
        if (!str_eq(prefix, intern_c("RegExp "))) base = cat(NULL, prefix, NULL), base = str_concat(base, s.s);
        if (nk == 0) result = base;
    } else if (o->cls == CLS_DATE) {
        base = date_base(o);
        Str *prefix = get_prefix(ctor, null_proto, tag, "Date", "");
        if (!str_eq(prefix, intern_c("Date "))) base = str_concat(prefix, base);
        if (nk == 0) result = base;
    } else if (o->cls == CLS_ERROR) {
        base = error_base(c, o);
        if (nk == 0) result = base;
    } else if (o->cls == CLS_NUMBER || o->cls == CLS_STRING || o->cls == CLS_BOOLEAN || o->cls == CLS_SYMBOL) {
        const char *t = o->cls == CLS_NUMBER ? "Number" : o->cls == CLS_STRING ? "String" : o->cls == CLS_BOOLEAN ? "Boolean" : "Symbol";
        SB b;
        sb_init(&b);
        sb_cstr(&b, "[");
        sb_cstr(&b, t);
        if (ctor && strcmp(t, "Symbol") && !str_eq(ctor, intern_c(t))) {
            sb_cstr(&b, " (");
            sb_str(&b, ctor);
            sb_cstr(&b, ")");
        }
        sb_cstr(&b, ": ");
        ICtx c2 = *c;
        sb_str(&b, fmt_primitive(&c2, o->u.prim));
        sb_cstr(&b, "]");
        base = sb_done(&b);
        if (nk == 0) result = base;
    } else if (o->cls == CLS_PROMISE) {
        open_s = cat(NULL, get_prefix(ctor, null_proto, tag, "Promise", ""), "{");
        kind = 4;
    } else if (o->cls == CLS_WEAKMAP || o->cls == CLS_WEAKSET) {
        open_s = cat(NULL, get_prefix(ctor, null_proto, tag, o->cls == CLS_WEAKMAP ? "WeakMap" : "WeakSet", ""), "{");
        kind = 5;
    } else {
        if (ctor && str_eq(ctor, intern_c("Object")) && !tag->len) open = "{";
        else open_s = cat(NULL, get_prefix(ctor, null_proto, tag, "Object", ""), "{");
        if (nk == 0) result = open_s ? cat(NULL, open_s, "}") : intern_c("{}");
    }
    if (result) {
        free(kk);
        return result;
    }
    if (rt > c->depth) {
        free(kk);
        Str *n;
        if (o->cls == CLS_ARRAY) n = intern_c("Array");
        else if (ctor) n = ctor;
        else n = intern_c("Object");
        if (o->cls == CLS_ARRAY || ctor) {
            Str *p = get_prefix(ctor ? ctor : n, null_proto, tag, "Object", "");
            Str *trimmed = str_sub(p, 0, p->len - 1);
            if (null_proto) return trimmed;
            return cat("[", trimmed, "]");
        }
        return cat("[", n, "]");
    }
    rt++;
    if (c->nseen == c->capseen) {
        c->capseen = c->capseen ? c->capseen * 2 : 16;
        c->seen = xrealloc(c->seen, c->capseen * sizeof(Obj *));
    }
    c->seen[c->nseen++] = o;
    c->current_depth = rt;
    SList out = {0};
    bool has_more = false;
    switch (kind) {
    case 1: {
        uint32_t shown = 0;
        uint32_t i = 0;
        while (i < o->len && shown < 100) {
            if (IS_EMPTY(o->items[i])) {
                uint32_t j = i;
                while (j < o->len && IS_EMPTY(o->items[j])) j++;
                char buf[64];
                snprintf(buf, sizeof(buf), "<%u empty item%s>", j - i, j - i > 1 ? "s" : "");
                sl_push(&out, str_c(buf));
                i = j;
                shown++;
                continue;
            }
            c->indent += 2;
            sl_push(&out, fmt_value(c, o->items[i], rt));
            c->indent -= 2;
            i++;
            shown++;
        }
        if (i < o->len) {
            char buf[64];
            uint32_t rem = o->len - i;
            snprintf(buf, sizeof(buf), "... %u more item%s", rem, rem > 1 ? "s" : "");
            sl_push(&out, str_c(buf));
            has_more = true;
        }
        break;
    }
    case 2: case 3: {
        MapData *m = o->u.map;
        c->indent += 2;
        uint32_t shown = 0;
        for (uint32_t i = 0; m && i < m->n; i++) {
            if (IS_EMPTY(m->ents[i].k)) continue;
            if (shown++ >= 100) {
                char buf[64];
                snprintf(buf, sizeof(buf), "... %u more item%s", m->live - 100, m->live - 100 > 1 ? "s" : "");
                sl_push(&out, str_c(buf));
                break;
            }
            Str *k = fmt_value(c, m->ents[i].k, rt);
            if (kind == 3) {
                Str *v = fmt_value(c, m->ents[i].v, rt);
                SB b;
                sb_init(&b);
                sb_str(&b, k);
                sb_cstr(&b, " => ");
                sb_str(&b, v);
                k = sb_done(&b);
            }
            sl_push(&out, k);
        }
        c->indent -= 2;
        break;
    }
    case 4: {
        Promise *pr = o->u.promise;
        if (!pr->state) sl_push(&out, intern_c("<pending>"));
        else {
            c->indent += 2;
            Str *v = fmt_value(c, pr->result, rt);
            c->indent -= 2;
            sl_push(&out, pr->state == 2 ? cat("<rejected> ", v, NULL) : v);
        }
        break;
    }
    case 5: sl_push(&out, intern_c("<items unknown>")); break;
    }
    for (uint32_t i = 0; i < nk; i++) sl_push(&out, fmt_property(c, o, kk[i], rt, false));
    free(kk);
    c->nseen--;
    for (uint32_t i = 0; i < c->ncirc; i++)
        if (c->circ[i] == o) {
            char buf[32];
            snprintf(buf, sizeof(buf), "<ref *%u>", i + 1);
            base = base && base->len ? cat(buf, cat(" ", base, NULL), NULL) : str_c(buf);
            break;
        }
    Str *r = reduce_to_single(c, &out, base, open, open_s, close, array_type, rt, kind == 1 ? o : NULL, has_more);
    free(out.v);
    return r;
}

static Str *fmt_value(ICtx *c, Value v, int rt) {
    if (v.tag != T_OBJ) return fmt_primitive(c, v);
    Obj *o = v.o;
    for (uint32_t i = 0; i < c->nseen; i++)
        if (c->seen[i] == o) {
            uint32_t idx = 0;
            for (uint32_t k = 0; k < c->ncirc; k++)
                if (c->circ[k] == o) idx = k + 1;
            if (!idx) {
                if (c->ncirc == c->capcirc) {
                    c->capcirc = c->capcirc ? c->capcirc * 2 : 4;
                    c->circ = xrealloc(c->circ, c->capcirc * sizeof(Obj *));
                }
                c->circ[c->ncirc++] = o;
                idx = c->ncirc;
            }
            char buf[32];
            snprintf(buf, sizeof(buf), "[Circular *%u]", idx);
            return str_c(buf);
        }
    return fmt_object(c, o, rt);
}

static Str *inspect(Value v, int depth, bool colors) {
    (void)colors;
    ICtx c = {0};
    c.depth = depth;
    Str *s = fmt_value(&c, v, 0);
    free(c.seen);
    free(c.circ);
    return s;
}

static void print_uncaught(Value e) {
    fflush(stdout);
    Str *s;
    if (e.tag == T_OBJ && e.o->cls == CLS_ERROR) {
        ICtx c = {0};
        c.depth = 2;
        s = fmt_value(&c, e, 0);
        free(c.seen);
        free(c.circ);
        if (R.repl) s = cat("Uncaught ", s, NULL);
    } else
        s = cat("Uncaught ", inspect(e, 2, false), NULL);
    char *u = str_utf8(s, NULL);
    fprintf(stderr, "%s\n", u);
    free(u);
    fflush(stderr);
}
