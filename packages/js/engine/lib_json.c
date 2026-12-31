// Built-ins: JSON.

typedef struct JP {
    const uint16_t *c;
    uint32_t n, i;
} JP;

static void jp_ws(JP *p) {
    while (p->i < p->n && (p->c[p->i] == ' ' || p->c[p->i] == '\t' || p->c[p->i] == '\n' || p->c[p->i] == '\r')) p->i++;
}

static Value jp_error(JP *p) {
    if (p->i >= p->n) return throw_error(E_SYNTAX, "Unexpected end of JSON input");
    Str *src = str_new(p->n);
    memcpy(src->c, p->c, p->n * 2);
    Str *t = str_new(1);
    t->c[0] = p->c[p->i];
    char *ts = str_utf8(t, NULL), *ss;
    Value e;
    if (p->n <= 30) {
        ss = str_utf8(src, NULL);
        e = throw_error(E_SYNTAX, "Unexpected token '%s', \"%s\" is not valid JSON", ts, ss);
    } else {
        uint32_t a = p->i > 10 ? p->i - 10 : 0, b = p->i + 10 < p->n ? p->i + 10 : p->n;
        ss = str_utf8(str_sub(src, a, b), NULL);
        e = throw_error(E_SYNTAX, "Unexpected token '%s', %s\"%s\"%s is not valid JSON", ts, a ? "\"..." : "", ss, b < p->n ? "...\"" : "");
    }
    free(ts);
    free(ss);
    return e;
}

static Value jp_value(JP *p, int depth);

static Value jp_expected(JP *p, const char *what) {
    uint32_t line = 1, col = 1;
    for (uint32_t i = 0; i < p->i && i < p->n; i++) {
        if (p->c[i] == '\n') line++, col = 1;
        else col++;
    }
    if (p->i >= p->n && strncmp(what, "property", 8)) return throw_error(E_SYNTAX, "Unexpected end of JSON input");
    return throw_error(E_SYNTAX, "Expected %s in JSON at position %u (line %u column %u)", what, p->i, line, col);
}

static Value jp_string(JP *p) {
    p->i++; // "
    SB b;
    sb_init(&b);
    for (;;) {
        if (p->i >= p->n) {
            sb_free(&b);
            return throw_error(E_SYNTAX, "Unterminated string in JSON at position %u", p->i);
        }
        uint16_t c = p->c[p->i++];
        if (c == '"') break;
        if (c < 0x20) {
            sb_free(&b);
            return throw_error(E_SYNTAX, "Bad control character in string literal in JSON at position %u", p->i - 1);
        }
        if (c != '\\') {
            sb_u16(&b, &c, 1);
            continue;
        }
        if (p->i >= p->n) break;
        uint16_t e = p->c[p->i++];
        switch (e) {
        case '"': case '\\': case '/': sb_u16(&b, &e, 1); break;
        case 'b': sb_ch(&b, 8); break;
        case 'f': sb_ch(&b, 12); break;
        case 'n': sb_ch(&b, 10); break;
        case 'r': sb_ch(&b, 13); break;
        case 't': sb_ch(&b, 9); break;
        case 'u': {
            uint16_t v = 0;
            for (int k = 0; k < 4; k++) {
                int h = p->i < p->n ? hexv(p->c[p->i]) : -1;
                if (h < 0) {
                    sb_free(&b);
                    return throw_error(E_SYNTAX, "Bad Unicode escape in JSON at position %u", p->i);
                }
                v = v * 16 + h;
                p->i++;
            }
            sb_u16(&b, &v, 1);
            break;
        }
        default:
            sb_free(&b);
            p->i--;
            return throw_error(E_SYNTAX, "Bad escaped character in JSON at position %u", p->i);
        }
    }
    return V_STR(sb_done(&b));
}

static Value jp_value(JP *p, int depth) {
    if (depth > 5000) return throw_error(E_RANGE, "Maximum call stack size exceeded");
    jp_ws(p);
    if (p->i >= p->n) return jp_error(p);
    uint16_t c = p->c[p->i];
    if (c == '"') return jp_string(p);
    if (c == '{') {
        p->i++;
        Obj *o = obj_plain();
        jp_ws(p);
        if (p->i < p->n && p->c[p->i] == '}') {
            p->i++;
            return V_OBJ(o);
        }
        for (;;) {
            jp_ws(p);
            if (p->i >= p->n || p->c[p->i] != '"') return jp_expected(p, "property name or '}'");
            Value k = jp_string(p);
            TRY(k);
            jp_ws(p);
            if (p->i >= p->n || p->c[p->i] != ':') return jp_expected(p, "':' after property name");
            p->i++;
            Value v = jp_value(p, depth + 1);
            TRY(v);
            Key key = to_key(k);
            obj_define(o, key, v, PF_DEFAULT);
            jp_ws(p);
            if (p->i < p->n && p->c[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->c[p->i] == '}') {
                p->i++;
                return V_OBJ(o);
            }
            return jp_expected(p, "',' or '}' after property value");
        }
    }
    if (c == '[') {
        p->i++;
        Obj *a = array_new(0);
        jp_ws(p);
        if (p->i < p->n && p->c[p->i] == ']') {
            p->i++;
            return V_OBJ(a);
        }
        for (;;) {
            Value v = jp_value(p, depth + 1);
            TRY(v);
            array_push(a, v);
            jp_ws(p);
            if (p->i < p->n && p->c[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->c[p->i] == ']') {
                p->i++;
                return V_OBJ(a);
            }
            return jp_expected(p, "',' or ']' after array element");
        }
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        uint32_t st = p->i;
        if (p->c[p->i] == '-') p->i++;
        if (p->i >= p->n || p->c[p->i] < '0' || p->c[p->i] > '9') return jp_error(p);
        if (p->c[p->i] == '0') p->i++;
        else
            while (p->i < p->n && p->c[p->i] >= '0' && p->c[p->i] <= '9') p->i++;
        if (p->i < p->n && p->c[p->i] == '.') {
            p->i++;
            if (p->i >= p->n || p->c[p->i] < '0' || p->c[p->i] > '9') return jp_error(p);
            while (p->i < p->n && p->c[p->i] >= '0' && p->c[p->i] <= '9') p->i++;
        }
        if (p->i < p->n && (p->c[p->i] == 'e' || p->c[p->i] == 'E')) {
            p->i++;
            if (p->i < p->n && (p->c[p->i] == '+' || p->c[p->i] == '-')) p->i++;
            if (p->i >= p->n || p->c[p->i] < '0' || p->c[p->i] > '9') return jp_error(p);
            while (p->i < p->n && p->c[p->i] >= '0' && p->c[p->i] <= '9') p->i++;
        }
        char buf[400];
        uint32_t len = p->i - st;
        if (len >= sizeof(buf)) len = sizeof(buf) - 1;
        for (uint32_t k = 0; k < len; k++) buf[k] = (char)p->c[st + k];
        buf[len] = 0;
        return V_NUM(parse_number_exact(buf, len));
    }
    static const char *const words[] = {"true", "false", "null"};
    for (int w = 0; w < 3; w++) {
        size_t l = strlen(words[w]);
        bool ok = p->i + l <= p->n;
        for (size_t k = 0; ok && k < l; k++)
            if (p->c[p->i + k] != words[w][k]) ok = false;
        if (ok) {
            p->i += l;
            return w == 0 ? V_TRUE : w == 1 ? V_FALSE : V_NULL;
        }
    }
    return jp_error(p);
}

static Value json_revive(Value holder, Key k, Value reviver) {
    Value v = get(holder, k);
    TRY(v);
    if (v.tag == T_OBJ) {
        if (v.o->cls == CLS_ARRAY) {
            uint32_t len = v.o->len;
            for (uint32_t i = 0; i < len; i++) {
                Key ik = to_key(V_NUM(i));
                Value nv = json_revive(v, ik, reviver);
                TRY(nv);
                if (IS_UNDEF(nv)) delete_v(v, V_NUM(i));
                else set_index(v, i, nv);
            }
        } else {
            Value *keys;
            uint32_t n;
            own_keys(v.o, &keys, &n, false, true, true);
            for (uint32_t i = 0; i < n; i++) {
                Key kk = to_key(keys[i]);
                Value nv = json_revive(v, kk, reviver);
                if (IS_EXC(nv)) {
                    free(keys);
                    return nv;
                }
                if (IS_UNDEF(nv)) obj_delete(v.o, kk);
                else obj_define(v.o, kk, nv, PF_DEFAULT);
            }
            free(keys);
        }
    }
    Value args[2] = {V_STR(key_str(k) ? key_str(k) : A_empty), v};
    return call(reviver, holder, 2, args);
}

static Value JSON_parse(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    JP p = {s->c, s->len, 0};
    Value v = jp_value(&p, 0);
    TRY(v);
    jp_ws(&p);
    if (p.i < p.n) {
        char ch[8];
        uint16_t c = p.c[p.i];
        snprintf(ch, sizeof(ch), "%c", c < 128 ? c : '?');
        return throw_error(E_SYNTAX, "Unexpected non-whitespace character after JSON at position %u", p.i);
    }
    if (is_callable(ARG(1))) {
        Obj *root = obj_plain();
        obj_define(root, K(A_empty), v, PF_DEFAULT);
        return json_revive(V_OBJ(root), K(A_empty), argv[1]);
    }
    return v;
}

// --- stringify ---

typedef struct JS {
    SB b;
    Value replacer;  // function or undefined
    Value *allow;    // property list
    uint32_t nallow;
    Str *gap;
    SB indent;
    Obj **stack;
    uint32_t depth, cap;
} JSW;

static void json_quote(SB *b, Str *s) {
    sb_ch(b, '"');
    for (uint32_t i = 0; i < s->len; i++) {
        uint16_t c = s->c[i];
        switch (c) {
        case '"': sb_cstr(b, "\\\""); break;
        case '\\': sb_cstr(b, "\\\\"); break;
        case '\b': sb_cstr(b, "\\b"); break;
        case '\f': sb_cstr(b, "\\f"); break;
        case '\n': sb_cstr(b, "\\n"); break;
        case '\r': sb_cstr(b, "\\r"); break;
        case '\t': sb_cstr(b, "\\t"); break;
        default:
            if (c < 0x20 || (c >= 0xD800 && c < 0xE000 && !(c < 0xDC00 && i + 1 < s->len && s->c[i + 1] >= 0xDC00 && s->c[i + 1] < 0xE000) && !(c >= 0xDC00 && i > 0 && s->c[i - 1] >= 0xD800 && s->c[i - 1] < 0xDC00))) {
                char buf[8];
                snprintf(buf, sizeof(buf), "\\u%04x", c);
                sb_cstr(b, buf);
            } else
                sb_u16(b, &c, 1);
        }
    }
    sb_ch(b, '"');
}

// Writes the value of holder[key]; returns UNDEF (nothing written) or
// TRUE (written) or EXC.
static Value json_str(JSW *w, Value holder, Value key, Value v) {
    if (v.tag == T_OBJ) {
        Value tj = get(v, K(A_toJSON));
        TRY(tj);
        if (is_callable(tj)) {
            v = call(tj, v, 1, &key);
            TRY(v);
        }
    }
    if (!IS_UNDEF(w->replacer)) {
        Value args[2] = {key, v};
        v = call(w->replacer, holder, 2, args);
        TRY(v);
    }
    if (v.tag == T_OBJ) {
        switch (v.o->cls) {
        case CLS_NUMBER: v = to_number(v); TRY(v); break;
        case CLS_STRING: v = to_string(v); TRY(v); break;
        case CLS_BOOLEAN: v = v.o->u.prim; break;
        }
    }
    switch (v.tag) {
    case T_NULL: sb_cstr(&w->b, "null"); return V_TRUE;
    case T_BOOL: sb_cstr(&w->b, v.b ? "true" : "false"); return V_TRUE;
    case T_STR: json_quote(&w->b, v.s); return V_TRUE;
    case T_NUM:
        if (!isfinite(v.n)) sb_cstr(&w->b, "null");
        else sb_str(&w->b, num_to_str(v.n));
        return V_TRUE;
    case T_OBJ: break;
    default: return V_UNDEF;
    }
    if (is_callable(v)) return V_UNDEF;
    Obj *o = v.o;
    for (uint32_t i = 0; i < w->depth; i++)
        if (w->stack[i] == o) return throw_error(E_TYPE, "Converting circular structure to JSON");
    if (w->depth == w->cap) {
        w->cap = w->cap ? w->cap * 2 : 16;
        w->stack = xrealloc(w->stack, w->cap * sizeof(Obj *));
    }
    if (w->depth > 3000) return throw_error(E_RANGE, "Maximum call stack size exceeded");
    w->stack[w->depth++] = o;
    uint32_t saved_indent = w->indent.len;
    sb_str(&w->indent, w->gap);
    bool pretty = w->gap->len > 0;
    Value result = V_TRUE;
    if (o->cls == CLS_ARRAY) {
        uint32_t len;
        Value r = get_length(v, &len);
        if (IS_EXC(r)) {
            result = r;
            goto out;
        }
        sb_ch(&w->b, '[');
        for (uint32_t i = 0; i < len; i++) {
            if (i) sb_ch(&w->b, ',');
            if (pretty) {
                sb_ch(&w->b, '\n');
                sb_u16(&w->b, w->indent.c, w->indent.len);
            }
            Value e = get_index(v, i);
            if (IS_EXC(e)) {
                result = e;
                goto out;
            }
            Value r2 = json_str(w, v, V_STR(str_from_index(i)), e);
            if (IS_EXC(r2)) {
                result = r2;
                goto out;
            }
            if (IS_UNDEF(r2)) sb_cstr(&w->b, "null");
        }
        if (pretty && len) {
            sb_ch(&w->b, '\n');
            sb_u16(&w->b, w->indent.c, saved_indent);
        }
        sb_ch(&w->b, ']');
    } else {
        Value *keys;
        uint32_t n;
        if (w->allow) {
            keys = xmalloc((w->nallow + 1) * sizeof(Value));
            memcpy(keys, w->allow, w->nallow * sizeof(Value));
            n = w->nallow;
        } else
            own_keys(o, &keys, &n, false, true, true);
        sb_ch(&w->b, '{');
        bool any = false;
        for (uint32_t i = 0; i < n; i++) {
            Key k = to_key(keys[i]);
            Value e = get(v, k);
            if (IS_EXC(e)) {
                free(keys);
                result = e;
                goto out;
            }
            uint32_t mark = w->b.len;
            if (any) sb_ch(&w->b, ',');
            if (pretty) {
                sb_ch(&w->b, '\n');
                sb_u16(&w->b, w->indent.c, w->indent.len);
            }
            json_quote(&w->b, key_str(k));
            sb_ch(&w->b, ':');
            if (pretty) sb_ch(&w->b, ' ');
            Value r2 = json_str(w, v, keys[i], e);
            if (IS_EXC(r2)) {
                free(keys);
                result = r2;
                goto out;
            }
            if (IS_UNDEF(r2)) w->b.len = mark;
            else any = true;
        }
        free(keys);
        if (pretty && any) {
            sb_ch(&w->b, '\n');
            sb_u16(&w->b, w->indent.c, saved_indent);
        }
        sb_ch(&w->b, '}');
    }
out:
    w->indent.len = saved_indent;
    w->depth--;
    return result;
}

static Value JSON_stringify(Value thisv, int argc, Value *argv, Obj *self) {
    JSW w;
    memset(&w, 0, sizeof(w));
    sb_init(&w.b);
    sb_init(&w.indent);
    w.replacer = V_UNDEF;
    w.gap = A_empty;
    Value rep = ARG(1);
    Obj *allow_list = NULL;
    if (is_callable(rep)) w.replacer = rep;
    else if (rep.tag == T_OBJ && rep.o->cls == CLS_ARRAY) {
        allow_list = array_new(0);
        for (uint32_t i = 0; i < rep.o->len; i++) {
            Value e = rep.o->items[i];
            if (e.tag == T_OBJ && (e.o->cls == CLS_NUMBER || e.o->cls == CLS_STRING)) e = to_string(e);
            else if (e.tag == T_NUM) e = to_string(e);
            if (IS_EXC(e)) return e;
            if (e.tag != T_STR) continue;
            bool dup = false;
            for (uint32_t j = 0; j < allow_list->len; j++)
                if (str_eq(allow_list->items[j].s, e.s)) dup = true;
            if (!dup) array_push(allow_list, e);
        }
        w.allow = allow_list->items;
        w.nallow = allow_list->len;
    }
    Value sp = ARG(2);
    if (sp.tag == T_OBJ && sp.o->cls == CLS_NUMBER) sp = sp.o->u.prim;
    if (sp.tag == T_OBJ && sp.o->cls == CLS_STRING) sp = sp.o->u.prim;
    if (sp.tag == T_NUM) {
        int n = (int)to_integer(sp.n);
        if (n > 10) n = 10;
        char buf[12];
        memset(buf, ' ', sizeof(buf));
        buf[n > 0 ? n : 0] = 0;
        w.gap = intern_c(buf);
    } else if (sp.tag == T_STR)
        w.gap = sp.s->len > 10 ? str_sub(sp.s, 0, 10) : sp.s;
    Obj *wrapper = obj_plain();
    obj_define(wrapper, K(A_empty), ARG(0), PF_DEFAULT);
    Value r = json_str(&w, V_OBJ(wrapper), V_STR(A_empty), ARG(0));
    free(w.stack);
    sb_free(&w.indent);
    if (IS_EXC(r) || IS_UNDEF(r)) {
        sb_free(&w.b);
        return r;
    }
    (void)allow_list;
    return V_STR(sb_done(&w.b));
}

static void init_json(void) {
    Obj *J = obj_plain();
    defv(R.global, "JSON", V_OBJ(J));
    defn(J, "parse", JSON_parse, 2);
    defn(J, "stringify", JSON_stringify, 3);
    obj_define(J, &R.sym_toStringTag->h, V_STR(intern_c("JSON")), PF_CONF);
}
