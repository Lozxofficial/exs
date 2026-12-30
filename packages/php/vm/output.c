// Printing values: var_dump, print_r, var_export, and JSON.
#include "php.h"

static void pad(Buf *b, int n) {
    for (int i = 0; i < n; i++) buf_putc(b, ' ');
}

// visibility of a property, for var_dump/print_r: 0 public, F_PROTECTED, F_PRIVATE (+ declaring class)
static int prop_vis(Class *c, Str *name, Class **decl) {
    for (Class *k = c; k; k = k->parent) {
        for (int i = 0; i < k->nprops; i++) {
            if (str_eq(k->props[i].name, name) && !(k->props[i].flags & F_STATIC)) {
                *decl = k;
                return k->props[i].flags & (F_PROTECTED | F_PRIVATE);
            }
        }
    }
    *decl = c;
    return 0;
}

static bool is_list(Arr *a) {
    int64_t n = 0;
    ARR_FOREACH(a, i, bk) {
        if (bk->key || bk->ik != n) return false;
        n++;
    }
    return true;
}

// guards against printing a recursive structure forever
static void *seen[256];
static int nseen;
static bool enter(void *p) {
    for (int i = 0; i < nseen; i++)
        if (seen[i] == p) return false;
    if (nseen < 256) seen[nseen++] = p;
    return true;
}
static void leave(void) {
    if (nseen) nseen--;
}

void var_dump(VM *vm, Buf *b, Value v, int indent) {
    v = deref(v);
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: buf_puts(b, "NULL\n"); return;
    case T_BOOL: buf_puts(b, v.b ? "bool(true)\n" : "bool(false)\n"); return;
    case T_INT: buf_printf(b, "int(%lld)\n", (long long)v.i); return;
    case T_FLOAT:
        buf_puts(b, "float(");
        fmt_double(b, v.d, -1);
        buf_puts(b, ")\n");
        return;
    case T_STR:
        buf_printf(b, "string(%zu) \"", v.s->len);
        buf_put(b, v.s->data, v.s->len);
        buf_puts(b, "\"\n");
        return;
    case T_ARR: {
        if (!enter(v.a)) {
            buf_puts(b, "*RECURSION*\n");
            return;
        }
        buf_printf(b, "array(%u) {\n", v.a->count);
        ARR_FOREACH(v.a, i, bk) {
            pad(b, indent + 2);
            if (bk->key) {
                buf_puts(b, "[\"");
                buf_put(b, bk->key->data, bk->key->len);
                buf_puts(b, "\"]=>\n");
            } else
                buf_printf(b, "[%lld]=>\n", (long long)bk->ik);
            pad(b, indent + 2);
            var_dump(vm, b, bk->v, indent + 2);
        }
        pad(b, indent);
        buf_puts(b, "}\n");
        leave();
        return;
    }
    case T_OBJ: {
        Obj *o = v.o;
        if (o->cls->flags & C_ENUM) {
            Value *nm = arr_get_cs(o->props, "name");
            buf_printf(b, "enum(%s::%s)\n", o->cls->name->data, nm ? nm->s->data : "?");
            return;
        }
        if (!enter(o)) {
            buf_puts(b, "*RECURSION*\n");
            return;
        }
        Arr *p = o->props;
        buf_printf(b, "object(%s)#%u (%u) {\n", o->cls->name->data, o->id, o->fn ? 0 : p->count);
        if (!o->fn)
            ARR_FOREACH(p, i, bk) {
                pad(b, indent + 2);
                Class *decl;
                int vis = prop_vis(o->cls, bk->key, &decl);
                buf_putc(b, '[');
                buf_putc(b, '"');
                buf_put(b, bk->key->data, bk->key->len);
                buf_putc(b, '"');
                if (vis & F_PROTECTED) buf_puts(b, ":protected");
                else if (vis & F_PRIVATE) buf_printf(b, ":\"%s\":private", decl->name->data);
                buf_puts(b, "]=>\n");
                pad(b, indent + 2);
                if (bk->v.t == T_UNDEF) buf_puts(b, "uninitialized(mixed)\n");
                else var_dump(vm, b, bk->v, indent + 2);
            }
        pad(b, indent);
        buf_puts(b, "}\n");
        leave();
        return;
    }
    case T_RES: buf_printf(b, "resource(%d) of type (stream)\n", v.res->id); return;
    default: buf_puts(b, "NULL\n"); return;
    }
}

void print_r(VM *vm, Buf *b, Value v, int indent) {
    v = deref(v);
    switch (v.t) {
    case T_ARR:
    case T_OBJ: {
        Arr *a;
        if (v.t == T_ARR) {
            a = v.a;
            if (!enter(a)) {
                buf_puts(b, "Array\n *RECURSION*");
                return;
            }
            buf_puts(b, "Array\n");
        } else {
            if (v.o->cls->flags & C_ENUM) {
                Value *nm = arr_get_cs(v.o->props, "name");
                buf_printf(b, "%s Enum", v.o->cls->name->data);
                if (v.o->cls->backed) {
                    Value *val = arr_get_cs(v.o->props, "value");
                    buf_puts(b, ":");
                    buf_puts(b, val && deref(*val).t == T_INT ? "int" : "string");
                }
                buf_puts(b, "\n");
                pad(b, indent);
                buf_puts(b, "(\n");
                pad(b, indent + 4);
                buf_printf(b, "[name] => %s\n", nm ? nm->s->data : "");
                if (v.o->cls->backed) {
                    Value *val = arr_get_cs(v.o->props, "value");
                    pad(b, indent + 4);
                    buf_puts(b, "[value] => ");
                    if (val) print_r(vm, b, *val, indent + 8);
                    buf_puts(b, "\n");
                }
                pad(b, indent);
                buf_puts(b, ")\n");
                return;
            }
            a = v.o->fn ? NULL : v.o->props;
            if (!enter(v.o)) {
                buf_printf(b, "%s Object\n *RECURSION*", v.o->cls->name->data);
                return;
            }
            buf_printf(b, "%s Object\n", v.o->cls->name->data);
        }
        pad(b, indent);
        buf_puts(b, "(\n");
        if (a)
            ARR_FOREACH(a, i, bk) {
                pad(b, indent + 4);
                buf_putc(b, '[');
                if (bk->key) {
                    buf_put(b, bk->key->data, bk->key->len);
                    if (v.t == T_OBJ) {
                        Class *decl;
                        int vis = prop_vis(v.o->cls, bk->key, &decl);
                        if (vis & F_PROTECTED) buf_puts(b, ":protected");
                        else if (vis & F_PRIVATE) buf_printf(b, ":%s:private", decl->name->data);
                    }
                } else
                    buf_printf(b, "%lld", (long long)bk->ik);
                buf_puts(b, "] => ");
                print_r(vm, b, bk->v, indent + 8);
                buf_putc(b, '\n');
            }
        pad(b, indent);
        buf_puts(b, ")\n");
        leave();
        return;
    }
    default: {
        Str *s = vm_to_str(vm, v);
        buf_put(b, s->data, s->len);
        decref(v_str(s));
    }
    }
}

static void export_str(Buf *b, Str *s) {
    buf_putc(b, '\'');
    for (size_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        if (c == '\'' || c == '\\') buf_putc(b, '\\');
        if (c == 0) {
            buf_puts(b, "' . \"\\0\" . '");
            continue;
        }
        buf_putc(b, c);
    }
    buf_putc(b, '\'');
}

void var_export(VM *vm, Buf *b, Value v, int indent) {
    v = deref(v);
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: buf_puts(b, "NULL"); return;
    case T_BOOL: buf_puts(b, v.b ? "true" : "false"); return;
    case T_INT:
        if (v.i == INT64_MIN) buf_puts(b, "-9223372036854775807-1");
        else buf_printf(b, "%lld", (long long)v.i);
        return;
    case T_FLOAT: {
        size_t start = b->len;
        fmt_double(b, v.d, 17 > 0 ? -1 : 17);
        bool dot = false;
        for (size_t i = start; i < b->len; i++)
            if (b->s[i] == '.' || b->s[i] == 'E' || b->s[i] == 'N' || b->s[i] == 'I') dot = true;
        if (!dot) buf_puts(b, ".0");
        return;
    }
    case T_STR: export_str(b, v.s); return;
    case T_ARR:
        if (!enter(v.a)) {
            buf_puts(b, "NULL");
            return;
        }
        buf_puts(b, "array (\n");
        ARR_FOREACH(v.a, i, bk) {
            pad(b, indent + 2);
            if (bk->key) export_str(b, bk->key);
            else buf_printf(b, "%lld", (long long)bk->ik);
            buf_puts(b, " => ");
            Value d = deref(bk->v);
            if (d.t == T_ARR || (d.t == T_OBJ && !(d.o->cls->flags & C_ENUM))) {
                buf_putc(b, '\n');
                pad(b, indent + 2);
            }
            var_export(vm, b, bk->v, indent + 2);
            buf_puts(b, ",\n");
        }
        pad(b, indent);
        buf_putc(b, ')');
        leave();
        return;
    case T_OBJ: {
        Obj *o = v.o;
        if (o->cls->flags & C_ENUM) {
            Value *nm = arr_get_cs(o->props, "name");
            buf_printf(b, "\\%s::%s", o->cls->name->data, nm ? nm->s->data : "");
            return;
        }
        if (!enter(o)) {
            buf_puts(b, "NULL");
            return;
        }
        bool std = o->cls == vm->stdclass;
        if (std) buf_puts(b, "(object) array(\n");
        else buf_printf(b, "\\%s::__set_state(array(\n", o->cls->name->data);
        if (!o->fn)
            ARR_FOREACH(o->props, i, bk) {
                pad(b, indent + 3);
                export_str(b, bk->key);
                buf_puts(b, " => ");
                Value d = deref(bk->v);
                if (d.t == T_ARR || (d.t == T_OBJ && !(d.o->cls->flags & C_ENUM))) {
                    buf_putc(b, '\n');
                    pad(b, indent + 2);
                }
                var_export(vm, b, bk->v, indent + 2);
                buf_puts(b, ",\n");
            }
        pad(b, indent);
        buf_puts(b, std ? ")" : "))");
        leave();
        return;
    }
    default: buf_puts(b, "NULL"); return;
    }
}

// --- JSON ---------------------------------------------------------------------------------------

#define JSON_HEX_TAG 1
#define JSON_HEX_AMP 2
#define JSON_HEX_APOS 4
#define JSON_HEX_QUOT 8
#define JSON_FORCE_OBJECT 16
#define JSON_NUMERIC_CHECK 32
#define JSON_UNESCAPED_SLASHES 64
#define JSON_PRETTY_PRINT 128
#define JSON_UNESCAPED_UNICODE 256
#define JSON_PARTIAL_OUTPUT_ON_ERROR 512
#define JSON_PRESERVE_ZERO_FRACTION 1024

static void json_str(Buf *b, const char *s, size_t n, int flags) {
    buf_putc(b, '"');
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        switch (c) {
        case '"':
            if (flags & JSON_HEX_QUOT) buf_puts(b, "\\u0022");
            else buf_puts(b, "\\\"");
            continue;
        case '\\': buf_puts(b, "\\\\"); continue;
        case '/':
            if (flags & JSON_UNESCAPED_SLASHES) buf_putc(b, '/');
            else buf_puts(b, "\\/");
            continue;
        case '\b': buf_puts(b, "\\b"); continue;
        case '\f': buf_puts(b, "\\f"); continue;
        case '\n': buf_puts(b, "\\n"); continue;
        case '\r': buf_puts(b, "\\r"); continue;
        case '\t': buf_puts(b, "\\t"); continue;
        case '<': if (flags & JSON_HEX_TAG) { buf_puts(b, "\\u003C"); continue; } break;
        case '>': if (flags & JSON_HEX_TAG) { buf_puts(b, "\\u003E"); continue; } break;
        case '&': if (flags & JSON_HEX_AMP) { buf_puts(b, "\\u0026"); continue; } break;
        case '\'': if (flags & JSON_HEX_APOS) { buf_puts(b, "\\u0027"); continue; } break;
        }
        if (c < 0x20) {
            buf_printf(b, "\\u%04x", c);
            continue;
        }
        if (c >= 0x80 && !(flags & JSON_UNESCAPED_UNICODE)) {
            uint32_t cp = 0;
            int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            cp = extra == 3 ? c & 7 : extra == 2 ? c & 15 : c & 31;
            for (int k = 0; k < extra && i + 1 < n; k++) cp = (cp << 6) | (s[++i] & 63);
            if (cp >= 0x10000) {
                cp -= 0x10000;
                buf_printf(b, "\\u%04x\\u%04x", 0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF));
            } else
                buf_printf(b, "\\u%04x", cp);
            continue;
        }
        buf_putc(b, (char)c);
    }
    buf_putc(b, '"');
}

static void nl(Buf *b, int flags, int depth) {
    if (!(flags & JSON_PRETTY_PRINT)) return;
    buf_putc(b, '\n');
    pad(b, depth * 4);
}

bool json_encode(VM *vm, Buf *b, Value v, int flags, int depth) {
    v = deref(v);
    if (depth > 512) return false;
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: buf_puts(b, "null"); return true;
    case T_BOOL: buf_puts(b, v.b ? "true" : "false"); return true;
    case T_INT: buf_printf(b, "%lld", (long long)v.i); return true;
    case T_FLOAT: {
        if (isnan(v.d) || isinf(v.d)) {
            buf_putc(b, '0');
            return false;
        }
        size_t start = b->len;
        fmt_double(b, v.d, -1);
        if (flags & JSON_PRESERVE_ZERO_FRACTION) {
            bool dot = false;
            for (size_t i = start; i < b->len; i++)
                if (b->s[i] == '.' || b->s[i] == 'E') dot = true;
            if (!dot) buf_puts(b, ".0");
        }
        // 1.0E+25 -> 1.0e+25
        for (size_t i = start; i < b->len; i++)
            if (b->s[i] == 'E') b->s[i] = 'e';
        return true;
    }
    case T_STR:
        if (flags & JSON_NUMERIC_CHECK) {
            int64_t i;
            double d;
            int r = numeric_str(v.s->data, v.s->len, &i, &d, false);
            if (r == 1) return json_encode(vm, b, v_int(i), flags, depth);
            if (r == 2) return json_encode(vm, b, v_float(d), flags, depth);
        }
        json_str(b, v.s->data, v.s->len, flags);
        return true;
    case T_ARR: {
        bool list = !(flags & JSON_FORCE_OBJECT) && is_list(v.a);
        if (!enter(v.a)) return false;
        if (!v.a->count) {
            buf_puts(b, list ? "[]" : "{}");
            leave();
            return true;
        }
        buf_putc(b, list ? '[' : '{');
        bool first = true, ok = true;
        ARR_FOREACH(v.a, i, bk) {
            if (!first) buf_putc(b, ',');
            first = false;
            nl(b, flags, depth + 1);
            if (!list) {
                if (bk->key) json_str(b, bk->key->data, bk->key->len, flags);
                else buf_printf(b, "\"%lld\"", (long long)bk->ik);
                buf_puts(b, flags & JSON_PRETTY_PRINT ? ": " : ":");
            }
            if (!json_encode(vm, b, bk->v, flags, depth + 1)) ok = false;
        }
        nl(b, flags, depth);
        buf_putc(b, list ? ']' : '}');
        leave();
        return ok;
    }
    case T_OBJ: {
        Obj *o = v.o;
        if (vm->jsonser && class_is(o->cls, vm->jsonser)) {
            Value r;
            if (!vm_call_method(vm, v, "jsonserialize", 0, NULL, &r)) return false;
            bool ok = json_encode(vm, b, r, flags, depth);
            decref(r);
            return ok;
        }
        if (o->cls->flags & C_ENUM) {
            Value *val = arr_get_cs(o->props, "value");
            if (val) return json_encode(vm, b, *val, flags, depth);
            return false;
        }
        if (!enter(o)) return false;
        Arr *p = o->props;
        // public properties only
        int n = 0;
        ARR_FOREACH(p, i, bk) {
            Class *decl;
            if (prop_vis(o->cls, bk->key, &decl)) continue;
            n++;
        }
        if (!n) {
            buf_puts(b, "{}");
            leave();
            return true;
        }
        buf_putc(b, '{');
        bool first = true, ok = true;
        ARR_FOREACH(p, i, bk) {
            Class *decl;
            if (prop_vis(o->cls, bk->key, &decl)) continue;
            if (!first) buf_putc(b, ',');
            first = false;
            nl(b, flags, depth + 1);
            json_str(b, bk->key->data, bk->key->len, flags);
            buf_puts(b, flags & JSON_PRETTY_PRINT ? ": " : ":");
            if (!json_encode(vm, b, bk->v, flags, depth + 1)) ok = false;
        }
        nl(b, flags, depth);
        buf_putc(b, '}');
        leave();
        return ok;
    }
    default: return false;
    }
}

typedef struct JP {
    const char *s;
    size_t n, i;
    bool assoc;
    bool err;
    int depth;
} JP;

static void jws(JP *p) {
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' || p->s[p->i] == '\r'))
        p->i++;
}

static int jhex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static Str *jstring(JP *p) {
    p->i++; // "
    Buf b = {0};
    while (p->i < p->n && p->s[p->i] != '"') {
        char c = p->s[p->i++];
        if ((uint8_t)c < 0x20) {
            p->err = true;
            break;
        }
        if (c != '\\') {
            buf_putc(&b, c);
            continue;
        }
        if (p->i >= p->n) break;
        char e = p->s[p->i++];
        switch (e) {
        case '"': buf_putc(&b, '"'); break;
        case '\\': buf_putc(&b, '\\'); break;
        case '/': buf_putc(&b, '/'); break;
        case 'b': buf_putc(&b, '\b'); break;
        case 'f': buf_putc(&b, '\f'); break;
        case 'n': buf_putc(&b, '\n'); break;
        case 'r': buf_putc(&b, '\r'); break;
        case 't': buf_putc(&b, '\t'); break;
        case 'u': {
            uint32_t cp = 0;
            for (int k = 0; k < 4; k++) {
                int h = p->i < p->n ? jhex(p->s[p->i++]) : -1;
                if (h < 0) {
                    p->err = true;
                    break;
                }
                cp = cp * 16 + h;
            }
            if (cp >= 0xD800 && cp < 0xDC00 && p->i + 6 <= p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                uint32_t lo = 0;
                for (int k = 0; k < 4; k++) lo = lo * 16 + jhex(p->s[p->i + 2 + k]);
                if (lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    p->i += 6;
                }
            }
            if (cp < 0x80) buf_putc(&b, cp);
            else if (cp < 0x800) {
                buf_putc(&b, 0xC0 | (cp >> 6));
                buf_putc(&b, 0x80 | (cp & 63));
            } else if (cp < 0x10000) {
                buf_putc(&b, 0xE0 | (cp >> 12));
                buf_putc(&b, 0x80 | ((cp >> 6) & 63));
                buf_putc(&b, 0x80 | (cp & 63));
            } else {
                buf_putc(&b, 0xF0 | (cp >> 18));
                buf_putc(&b, 0x80 | ((cp >> 12) & 63));
                buf_putc(&b, 0x80 | ((cp >> 6) & 63));
                buf_putc(&b, 0x80 | (cp & 63));
            }
            break;
        }
        default: p->err = true;
        }
    }
    if (p->i >= p->n) p->err = true;
    else p->i++;
    return buf_str(&b);
}

static Value jvalue(VM *vm, JP *p) {
    jws(p);
    if (p->i >= p->n || p->depth > 512) {
        p->err = true;
        return v_null();
    }
    char c = p->s[p->i];
    if (c == '{') {
        p->i++;
        p->depth++;
        Arr *a = arr_new(4);
        jws(p);
        if (p->i < p->n && p->s[p->i] == '}') p->i++;
        else
            for (;;) {
                jws(p);
                if (p->i >= p->n || p->s[p->i] != '"') {
                    p->err = true;
                    break;
                }
                Str *k = jstring(p);
                jws(p);
                if (p->i >= p->n || p->s[p->i] != ':') {
                    decref(v_str(k));
                    p->err = true;
                    break;
                }
                p->i++;
                Value v = jvalue(vm, p);
                if (p->assoc) arr_set(a, v_str(k), v);
                else arr_set_str(a, k, v); // object properties keep string keys
                decref(v_str(k));
                if (p->err) break;
                jws(p);
                if (p->i < p->n && p->s[p->i] == ',') {
                    p->i++;
                    continue;
                }
                if (p->i < p->n && p->s[p->i] == '}') {
                    p->i++;
                    break;
                }
                p->err = true;
                break;
            }
        p->depth--;
        if (p->assoc) return v_arr(a);
        Obj *o = obj_new(vm, vm->stdclass);
        decref(v_arr(o->props));
        o->props = a;
        return v_obj(o);
    }
    if (c == '[') {
        p->i++;
        p->depth++;
        Arr *a = arr_new(4);
        jws(p);
        if (p->i < p->n && p->s[p->i] == ']') p->i++;
        else
            for (;;) {
                Value v = jvalue(vm, p);
                arr_push(a, v);
                if (p->err) break;
                jws(p);
                if (p->i < p->n && p->s[p->i] == ',') {
                    p->i++;
                    continue;
                }
                if (p->i < p->n && p->s[p->i] == ']') {
                    p->i++;
                    break;
                }
                p->err = true;
                break;
            }
        p->depth--;
        return v_arr(a);
    }
    if (c == '"') return v_str(jstring(p));
    if (!strncmp(p->s + p->i, "true", 4) && p->i + 4 <= p->n) {
        p->i += 4;
        return v_bool(true);
    }
    if (!strncmp(p->s + p->i, "false", 5) && p->i + 5 <= p->n) {
        p->i += 5;
        return v_bool(false);
    }
    if (!strncmp(p->s + p->i, "null", 4) && p->i + 4 <= p->n) {
        p->i += 4;
        return v_null();
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t st = p->i;
        if (p->s[p->i] == '-') p->i++;
        bool isf = false;
        while (p->i < p->n && ((p->s[p->i] >= '0' && p->s[p->i] <= '9') || p->s[p->i] == '.' || p->s[p->i] == 'e' ||
                               p->s[p->i] == 'E' || p->s[p->i] == '+' || p->s[p->i] == '-')) {
            if (p->s[p->i] == '.' || p->s[p->i] == 'e' || p->s[p->i] == 'E') isf = true;
            p->i++;
        }
        int64_t iv;
        double dv;
        int r = numeric_str(p->s + st, p->i - st, &iv, &dv, false);
        if (!r) {
            p->err = true;
            return v_null();
        }
        if (r == 1 && !isf) return v_int(iv);
        return v_float(r == 1 ? (double)iv : dv);
    }
    p->err = true;
    return v_null();
}

Value json_decode(VM *vm, const char *s, size_t n, bool assoc, bool *ok) {
    JP p = {s, n, 0, assoc, false, 0};
    Value v = jvalue(vm, &p);
    jws(&p);
    if (p.err || p.i != p.n) {
        decref(v);
        *ok = false;
        return v_null();
    }
    *ok = true;
    return v;
}
