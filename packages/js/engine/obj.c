// Objects, properties, and the conversions between values.

#define ATOM_LIST \
    X(length) X(prototype) X(constructor) X(name) X(message) X(next) X(done) X(value) X(toString) X(valueOf) \
    X(then) X(stack) X(cause) X(lastIndex) X(index) X(input) X(groups) X(callee) X(raw) X(join) X(toJSON) \
    X(errors) X(get) X(set) X(enumerable) X(writable) X(configurable) X(return) X(throw) X(__proto__) \
    X(default) X(undefined) X(null) X(object) X(function) X(number) X(string) X(boolean) X(symbol) \
    X(bigint) X(empty) X(true) X(false) X(NaN) X(Infinity) X(indices) X(source) X(flags) X(size) X(status) \
    X(reason) X(fulfilled) X(rejected) X(description) X(anonymous) X(key) X(async)
#define X(n) static Str *A_##n;
ATOM_LIST
#undef X

static void atoms_init(void) {
#define X(n) A_##n = intern_c(#n);
    ATOM_LIST
#undef X
    A_empty = intern_c("");
    for (int i = 0; i < 256; i++) {
        char b[8];
        snprintf(b, sizeof(b), "%d", i);
        small_ints[i] = intern_c(b);
    }
}

static void mark_atoms(void) {
#define X(n) if (A_##n) mark_h(&A_##n->h);
    ATOM_LIST
#undef X
    for (int i = 0; i < 256; i++)
        if (small_ints[i]) mark_h(&small_ints[i]->h);
    for (size_t i = 0; i < sizeof(kw_atoms) / sizeof(*kw_atoms); i++)
        if (kw_atoms[i]) mark_h(&kw_atoms[i]->h);
}

static inline Key K(Str *s) { return &s->h; }
static Key key_c(const char *s) { return K(intern_c(s)); }
static Str *key_str(Key k) { return k->type == GC_STR ? (Str *)k : NULL; }

static bool is_array_index_key(Key k, uint32_t *i) {
    if (k->type != GC_STR) return false;
    return str_is_index((Str *)k, i);
}

// --- objects ---

static Obj *obj_new(Obj *proto, int cls) {
    Obj *o = gc_alloc(sizeof(Obj), GC_OBJ);
    o->proto = proto;
    o->cls = cls;
    o->extensible = 1;
    return o;
}

static Obj *obj_plain(void) { return obj_new(R.ObjectProto, CLS_OBJECT); }

static Obj *array_new(uint32_t n) {
    Obj *a = obj_new(R.ArrayProto, CLS_ARRAY);
    if (n) {
        a->items = xmalloc(n * sizeof(Value));
        a->cap = n;
        R.bytes += n * sizeof(Value);
    }
    return a;
}

static void array_reserve(Obj *a, uint32_t n) {
    if (n <= a->cap) return;
    uint32_t nc = a->cap ? a->cap * 2 : 8;
    while (nc < n) nc *= 2;
    a->items = xrealloc(a->items, (size_t)nc * sizeof(Value));
    R.bytes += (size_t)(nc - a->cap) * sizeof(Value);
    a->cap = nc;
}

static void array_push(Obj *a, Value v) {
    array_reserve(a, a->len + 1);
    a->items[a->len++] = v;
}

static void array_set_len(Obj *a, uint32_t n) {
    if (n > a->len) {
        array_reserve(a, n);
        for (uint32_t i = a->len; i < n; i++) a->items[i] = V_EMPTY;
    }
    a->len = n;
}

static inline size_t key_hash(Key k) { return ptr_hash(k); }

static void idx_rebuild(Obj *o) {
    free(o->idx);
    uint32_t cap = 16;
    while (cap < o->nprops * 2) cap *= 2;
    o->idx = xcalloc(cap, sizeof(int32_t));
    o->idxcap = cap;
    for (uint32_t i = 0; i < o->nprops; i++) {
        size_t j = key_hash(o->props[i].key) & (cap - 1);
        while (o->idx[j]) j = (j + 1) & (cap - 1);
        o->idx[j] = i + 1;
    }
}

static Prop *obj_find(Obj *o, Key k) {
    if (o->idx) {
        size_t m = o->idxcap - 1, j = key_hash(k) & m;
        for (;;) {
            int32_t e = o->idx[j];
            if (!e) return NULL;
            if (o->props[e - 1].key == k) return &o->props[e - 1];
            j = (j + 1) & m;
        }
    }
    for (uint32_t i = 0; i < o->nprops; i++)
        if (o->props[i].key == k) return &o->props[i];
    return NULL;
}

static Prop *obj_add(Obj *o, Key k, int flags) {
    if (o->nprops == o->capprops) {
        o->capprops = o->capprops ? o->capprops * 2 : 4;
        o->props = xrealloc(o->props, o->capprops * sizeof(Prop));
        R.bytes += o->capprops / 2 * sizeof(Prop) + 16;
    }
    Prop *p = &o->props[o->nprops++];
    p->key = k;
    p->flags = flags;
    p->v = V_UNDEF;
    p->set = V_UNDEF;
    if (o->idx) {
        if (o->nprops * 2 > o->idxcap) idx_rebuild(o);
        else {
            size_t m = o->idxcap - 1, j = key_hash(k) & m;
            while (o->idx[j]) j = (j + 1) & m;
            o->idx[j] = o->nprops;
        }
    } else if (o->nprops > 8)
        idx_rebuild(o);
    return p;
}

// Functions get name, length and prototype when first asked for.
static Prop *fn_materialize(Obj *o, Key k);

static inline Prop *obj_find_own(Obj *o, Key k) {
    Prop *p = obj_find(o, k);
    if (!p && (o->cls == CLS_FUNCTION || o->cls == CLS_BOUND)) p = fn_materialize(o, k);
    return p;
}

static bool obj_define(Obj *o, Key k, Value v, int flags) {
    uint32_t i;
    if ((o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) && is_array_index_key(k, &i) && flags == PF_DEFAULT) {
        if (i < o->len) {
            o->items[i] = v;
            return true;
        }
        if (i < o->len + 1000000u) {
            array_set_len(o, i + 1);
            o->items[i] = v;
            return true;
        }
    }
    if (o->cls == CLS_ARRAY && K(A_length) == k) {
        Value n = to_number(v);
        if (IS_EXC(n)) return false;
        array_set_len(o, (uint32_t)n.n);
        return true;
    }
    Prop *p = obj_find_own(o, k);
    if (!p) p = obj_add(o, k, flags);
    p->flags = flags;
    p->v = v;
    p->set = V_UNDEF;
    return true;
}

static void obj_define_accessor(Obj *o, Key k, Value g, Value s, int flags) {
    Prop *p = obj_find_own(o, k);
    if (!p) p = obj_add(o, k, flags | PF_ACCESSOR);
    else if (!(p->flags & PF_ACCESSOR)) {
        p->v = V_UNDEF;
        p->set = V_UNDEF;
    }
    p->flags = (flags & ~PF_WRITE) | PF_ACCESSOR;
    if (!IS_EMPTY(g)) p->v = g;
    if (!IS_EMPTY(s)) p->set = s;
}

static bool obj_delete(Obj *o, Key k) {
    uint32_t i;
    if ((o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) && is_array_index_key(k, &i)) {
        if (o->frozen) return false;
        if (i < o->len) {
            if (i == o->len - 1 && o->cls == CLS_ARGUMENTS) {
            }
            o->items[i] = V_EMPTY;
        }
        return true;
    }
    Prop *p = obj_find_own(o, k);
    if (!p) return true;
    if (!(p->flags & PF_CONF)) return false;
    uint32_t at = p - o->props;
    memmove(o->props + at, o->props + at + 1, (o->nprops - at - 1) * sizeof(Prop));
    o->nprops--;
    if (o->idx) idx_rebuild(o);
    return true;
}

// The property k along the prototype chain.
static Prop *obj_lookup(Obj *o, Key k, Obj **owner) {
    for (; o; o = o->proto) {
        Prop *p = obj_find_own(o, k);
        if (p) {
            if (owner) *owner = o;
            return p;
        }
    }
    return NULL;
}

static bool has_key(Obj *o, Key k) {
    uint32_t i;
    for (; o; o = o->proto) {
        if ((o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) && is_array_index_key(k, &i)) {
            if (i < o->len && !IS_EMPTY(o->items[i])) return true;
        } else if (o->cls == CLS_ARRAY && k == K(A_length))
            return true;
        if (o->cls == CLS_STRING) {
            if (k == K(A_length)) return true;
            if (is_array_index_key(k, &i) && i < o->u.prim.s->len) return true;
        }
        if (obj_find_own(o, k)) return true;
    }
    return false;
}

static Value str_char_at(Str *s, uint32_t i) {
    if (s->c[i] < 128) return V_STR(intern_u16(s->c + i, 1));
    Str *r = str_new(1);
    r->c[0] = s->c[i];
    return V_STR(r);
}

static Value get_from(Obj *o, Key k, Value receiver) {
    uint32_t i;
    for (; o; o = o->proto) {
        switch (o->cls) {
        case CLS_ARRAY:
        case CLS_ARGUMENTS:
            if (is_array_index_key(k, &i)) {
                if (i < o->len && !IS_EMPTY(o->items[i])) return o->items[i];
                goto props;
            }
            if (o->cls == CLS_ARRAY && k == K(A_length)) return V_NUM(o->len);
            if (o->cls == CLS_ARGUMENTS && k == K(A_length) && !obj_find(o, k)) return V_NUM(o->len);
            break;
        case CLS_STRING:
            if (k == K(A_length)) return V_NUM(o->u.prim.s->len);
            if (is_array_index_key(k, &i) && i < o->u.prim.s->len) return str_char_at(o->u.prim.s, i);
            break;
        }
    props:;
        Prop *p = obj_find_own(o, k);
        if (p) {
            if (p->flags & PF_ACCESSOR) {
                if (!is_callable(p->v)) return V_UNDEF;
                return call(p->v, receiver, 0, NULL);
            }
            return p->v;
        }
    }
    return V_UNDEF;
}

static Str *key_display(Key k) {
    if (k->type == GC_STR) return (Str *)k;
    Sym *y = (Sym *)k;
    SB b;
    sb_init(&b);
    sb_cstr(&b, "Symbol(");
    if (y->desc) sb_str(&b, y->desc);
    sb_cstr(&b, ")");
    return sb_done(&b);
}

static Value get(Value obj, Key k) {
    switch (obj.tag) {
    case T_OBJ: return get_from(obj.o, k, obj);
    case T_STR: {
        uint32_t i;
        if (k == K(A_length)) return V_NUM(obj.s->len);
        if (is_array_index_key(k, &i)) {
            if (i < obj.s->len) return str_char_at(obj.s, i);
            return V_UNDEF;
        }
        return get_from(R.StringProto, k, obj);
    }
    case T_NUM: return get_from(R.NumberProto, k, obj);
    case T_BOOL: return get_from(R.BooleanProto, k, obj);
    case T_SYM: return get_from(R.SymbolProto, k, obj);
    default: {
        char *ks = str_utf8(key_display(k), NULL);
        Value e = throw_error(E_TYPE, "Cannot read properties of %s (reading '%s')", obj.tag == T_NULL ? "null" : "undefined", ks);
        free(ks);
        return e;
    }
    }
}

// Strict-mode code throws when an assignment does nothing.
static bool strict_set;
static Value set_failed(Obj *o, Key k, Value v, int why) {
    if (!strict_set) return v;
    char *ks = str_utf8(key_display(k), NULL);
    Value e;
    if (why == 0) e = throw_error(E_TYPE, "Cannot assign to read only property '%s' of object '%s'", ks, o->cls == CLS_ARRAY ? "[object Array]" : "#<Object>");
    else if (why == 1) e = throw_error(E_TYPE, "Cannot set property %s of %s which has only a getter", ks, "#<Object>");
    else e = throw_error(E_TYPE, "Cannot add property %s, object is not extensible", ks);
    free(ks);
    return e;
}

static Value set_on(Obj *o, Key k, Value v, Value receiver) {
    uint32_t i;
    if (o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) {
        if (is_array_index_key(k, &i)) {
            if (o->frozen) return set_failed(o, k, v, 0);
            if (i < o->len) {
                if (!IS_EMPTY(o->items[i])) {
                    o->items[i] = v;
                    return v;
                }
            } else if (i == o->len && o->extensible) {
                if (o->proto == R.ArrayProto || o->cls == CLS_ARGUMENTS) {
                    array_push(o, v);
                    return v;
                }
            }
            // a hole or past the end: check the prototypes for setters
            Obj *owner;
            Prop *p = o->proto ? obj_lookup(o->proto, k, &owner) : NULL;
            if (p && (p->flags & PF_ACCESSOR)) {
                if (is_callable(p->set)) {
                    Value r = call(p->set, receiver, 1, &v);
                    TRY(r);
                }
                return v;
            }
            if (!o->extensible) return set_failed(o, k, v, 2);
            if (i < o->len + 10000000u) {
                if (i >= o->len) array_set_len(o, i + 1);
                o->items[i] = v;
                return v;
            }
        } else if (k == K(A_length) && o->cls == CLS_ARRAY) {
            if (o->frozen) return v;
            Value n = to_number(v);
            TRY(n);
            double d = n.n;
            if (d < 0 || d != floor(d) || d > 4294967295.0) return throw_error(E_RANGE, "Invalid array length");
            array_set_len(o, (uint32_t)d);
            return v;
        }
    } else if (o->cls == CLS_STRING && (k == K(A_length) || (is_array_index_key(k, &i) && i < o->u.prim.s->len)))
        return v;
    Prop *p = obj_find_own(o, k);
    if (p) {
        if (p->flags & PF_ACCESSOR) {
            if (is_callable(p->set)) {
                Value r = call(p->set, receiver, 1, &v);
                TRY(r);
                return v;
            }
            return set_failed(o, k, v, 1);
        }
        if (p->flags & PF_WRITE) p->v = v;
        else return set_failed(o, k, v, 0);
        return v;
    }
    for (Obj *q = o->proto; q; q = q->proto) {
        Prop *pp = obj_find_own(q, k);
        if (pp) {
            if (pp->flags & PF_ACCESSOR) {
                if (is_callable(pp->set)) {
                    Value r = call(pp->set, receiver, 1, &v);
                    TRY(r);
                    return v;
                }
                return set_failed(o, k, v, 1);
            }
            if (!(pp->flags & PF_WRITE)) return set_failed(o, k, v, 0);
            break;
        }
    }
    if (!o->extensible) return set_failed(o, k, v, 2);
    obj_add(o, k, PF_DEFAULT)->v = v;
    return v;
}

static Value set(Value obj, Key k, Value v) {
    if (obj.tag == T_OBJ) return set_on(obj.o, k, v, obj);
    if (obj.tag <= T_NULL) {
        char *ks = str_utf8(key_display(k), NULL);
        Value e = throw_error(E_TYPE, "Cannot set properties of %s (setting '%s')", obj.tag == T_NULL ? "null" : "undefined", ks);
        free(ks);
        return e;
    }
    // primitives: only setters on the prototype do anything
    Obj *proto = obj.tag == T_STR ? R.StringProto : obj.tag == T_NUM ? R.NumberProto : obj.tag == T_BOOL ? R.BooleanProto : R.SymbolProto;
    Prop *p = obj_lookup(proto, k, NULL);
    if (p && (p->flags & PF_ACCESSOR) && is_callable(p->set)) {
        Value r = call(p->set, obj, 1, &v);
        TRY(r);
    }
    return v;
}

static Key to_key(Value v) {
    switch (v.tag) {
    case T_STR: return K(intern_str(v.s));
    case T_SYM: return &v.y->h;
    case T_NUM: {
        double d = v.n;
        if (d >= 0 && d < 4294967295.0 && d == (uint32_t)d) return K(str_from_index((uint32_t)d));
        return K(intern_str(num_to_str(d)));
    }
    case T_UNDEF: return K(A_undefined);
    case T_NULL: return K(A_null);
    case T_BOOL: return K(v.b ? A_true : A_false);
    case T_OBJ: {
        Value p = to_primitive(v, 2);
        if (IS_EXC(p)) return NULL;
        return to_key(p);
    }
    }
    return K(A_undefined);
}

static Value get_index(Value obj, uint32_t i) {
    if (obj.tag == T_OBJ) {
        Obj *o = obj.o;
        if ((o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) && i < o->len && !IS_EMPTY(o->items[i])) return o->items[i];
    } else if (obj.tag == T_STR && i < obj.s->len)
        return str_char_at(obj.s, i);
    return get(obj, K(str_from_index(i)));
}

static Value set_index(Value obj, uint32_t i, Value v) {
    if (obj.tag == T_OBJ) {
        Obj *o = obj.o;
        if (o->cls == CLS_ARRAY && !o->frozen) {
            if (i < o->len && !IS_EMPTY(o->items[i])) {
                o->items[i] = v;
                return v;
            }
            if (i == o->len && o->extensible && o->proto == R.ArrayProto) {
                array_push(o, v);
                return v;
            }
        }
    }
    return set(obj, K(str_from_index(i)), v);
}

static Value get_v(Value obj, Value key) {
    if (key.tag == T_NUM && obj.tag == T_OBJ) {
        Obj *o = obj.o;
        double d = key.n;
        if ((o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) && d >= 0 && d < o->len && d == (uint32_t)d) {
            Value v = o->items[(uint32_t)d];
            if (!IS_EMPTY(v)) return v;
        }
    } else if (key.tag == T_NUM && obj.tag == T_STR) {
        double d = key.n;
        if (d >= 0 && d < obj.s->len && d == (uint32_t)d) return str_char_at(obj.s, (uint32_t)d);
    }
    if (obj.tag <= T_NULL) {
        Value ks = to_string(key);
        TRY(ks);
        char *k = str_utf8(ks.s, NULL);
        Value e = throw_error(E_TYPE, "Cannot read properties of %s (reading '%s')", obj.tag == T_NULL ? "null" : "undefined", k);
        free(k);
        return e;
    }
    Key k = to_key(key);
    if (!k) return V_EXC;
    return get(obj, k);
}

static Value set_v(Value obj, Value key, Value v) {
    if (key.tag == T_NUM && obj.tag == T_OBJ) {
        double d = key.n;
        if (d >= 0 && d < 4294967295.0 && d == (uint32_t)d) return set_index(obj, (uint32_t)d, v);
    }
    if (obj.tag <= T_NULL) {
        Value ks = to_string(key);
        TRY(ks);
        char *k = str_utf8(ks.s, NULL);
        Value e = throw_error(E_TYPE, "Cannot set properties of %s (setting '%s')", obj.tag == T_NULL ? "null" : "undefined", k);
        free(k);
        return e;
    }
    Key k = to_key(key);
    if (!k) return V_EXC;
    return set(obj, k, v);
}

static Value has_v(Value obj, Value key) {
    if (obj.tag != T_OBJ) {
        Value s = to_display(key) ? V_STR(to_display(key)) : V_UNDEF;
        char *k = str_utf8(s.s, NULL);
        Str *d = to_display(obj);
        char *o = str_utf8(d, NULL);
        Value e = throw_error(E_TYPE, "Cannot use 'in' operator to search for '%s' in %s", k, o);
        free(k);
        free(o);
        return e;
    }
    Key k = to_key(key);
    if (!k) return V_EXC;
    return V_BOOL(has_key(obj.o, k));
}

static Value delete_v(Value obj, Value key) {
    if (obj.tag <= T_NULL) return throw_error(E_TYPE, "Cannot convert undefined or null to object");
    if (obj.tag != T_OBJ) return V_TRUE;
    Key k = to_key(key);
    if (!k) return V_EXC;
    if (obj.o->frozen) return V_FALSE;
    return V_BOOL(obj_delete(obj.o, k));
}

static Value get_length(Value o, uint32_t *len) {
    if (o.tag == T_OBJ && o.o->cls == CLS_ARRAY) {
        *len = o.o->len;
        return V_UNDEF;
    }
    Value l = get(o, K(A_length));
    TRY(l);
    bool err = false;
    double d = to_num_d(l, &err);
    if (err) return V_EXC;
    d = to_integer(d);
    *len = d <= 0 ? 0 : d >= 4294967295.0 ? 4294967295u : (uint32_t)d;
    return V_UNDEF;
}

static int cmp_index_keys(const void *a, const void *b) {
    uint32_t x, y;
    str_is_index((Str *)((const Value *)a)->h, &x);
    str_is_index((Str *)((const Value *)b)->h, &y);
    return x < y ? -1 : x > y;
}

// Own property keys in spec order: indices, strings, symbols.
static void own_keys(Obj *o, Value **out, uint32_t *n, bool syms, bool strs, bool only_enum) {
    uint32_t cap = o->nprops + o->len + 4, cnt = 0;
    if (o->cls == CLS_STRING) cap += o->u.prim.s->len;
    Value *ks = xmalloc(cap * sizeof(Value));
    if (strs) {
        if (o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS)
            for (uint32_t i = 0; i < o->len; i++)
                if (!IS_EMPTY(o->items[i])) ks[cnt++] = V_STR(str_from_index(i));
        if (o->cls == CLS_STRING)
            for (uint32_t i = 0; i < o->u.prim.s->len; i++) ks[cnt++] = V_STR(str_from_index(i));
        uint32_t first = cnt;
        for (uint32_t i = 0; i < o->nprops; i++) {
            Prop *p = &o->props[i];
            uint32_t ix;
            if (p->key->type == GC_STR && str_is_index((Str *)p->key, &ix) && (!only_enum || p->flags & PF_ENUM))
                ks[cnt++] = V_STR((Str *)p->key);
        }
        if (cnt - first > 1) qsort(ks + first, cnt - first, sizeof(Value), cmp_index_keys);
        for (uint32_t i = 0; i < o->nprops; i++) {
            Prop *p = &o->props[i];
            uint32_t ix;
            if (p->key->type == GC_STR && !str_is_index((Str *)p->key, &ix) && (!only_enum || p->flags & PF_ENUM)) {
                if (((Str *)p->key)->len && ((Str *)p->key)->c[0] == '#' && !(p->flags & PF_ENUM)) continue;
                ks[cnt++] = V_STR((Str *)p->key);
            }
        }
        if (!only_enum && (o->cls == CLS_ARRAY || o->cls == CLS_STRING)) ks[cnt++] = V_STR(A_length);
    }
    if (syms)
        for (uint32_t i = 0; i < o->nprops; i++) {
            Prop *p = &o->props[i];
            if (p->key->type == GC_SYM && (!only_enum || p->flags & PF_ENUM)) ks[cnt++] = V_SYM((Sym *)p->key);
        }
    *out = ks;
    *n = cnt;
}

// --- conversions ---

static bool truthy(Value v) {
    switch (v.tag) {
    case T_BOOL: return v.b;
    case T_NUM: return v.n == v.n && v.n != 0;
    case T_STR: return v.s->len != 0;
    case T_OBJ: case T_SYM: return true;
    default: return false;
    }
}

static Value to_primitive(Value v, int hint) {
    if (v.tag != T_OBJ) return v;
    Value ex = get(v, &R.sym_toPrimitive->h);
    TRY(ex);
    if (!IS_NULLISH(ex)) {
        Value h = V_STR(hint == 0 ? A_default : hint == 1 ? A_number : A_string);
        Value r = call(ex, v, 1, &h);
        TRY(r);
        if (r.tag == T_OBJ) return throw_error(E_TYPE, "Cannot convert object to primitive value");
        return r;
    }
    Str *order[2] = {A_valueOf, A_toString};
    if (hint == 2) {
        order[0] = A_toString;
        order[1] = A_valueOf;
    }
    for (int i = 0; i < 2; i++) {
        Value f = get(v, K(order[i]));
        TRY(f);
        if (is_callable(f)) {
            Value r = call(f, v, 0, NULL);
            TRY(r);
            if (r.tag != T_OBJ) return r;
        }
    }
    return throw_error(E_TYPE, "Cannot convert object to primitive value");
}

static Value to_number(Value v) {
    switch (v.tag) {
    case T_NUM: return v;
    case T_UNDEF: return V_NUM(NAN);
    case T_NULL: return V_NUM(0);
    case T_BOOL: return V_NUM(v.b);
    case T_STR: return V_NUM(str_to_num(v.s));
    case T_SYM: return throw_error(E_TYPE, "Cannot convert a Symbol value to a number");
    case T_OBJ: {
        Value p = to_primitive(v, 1);
        TRY(p);
        return to_number(p);
    }
    }
    return V_NUM(NAN);
}

static double to_num_d(Value v, bool *err) {
    if (v.tag == T_NUM) return v.n;
    Value n = to_number(v);
    if (IS_EXC(n)) {
        *err = true;
        return 0;
    }
    return n.n;
}

static Value to_string(Value v) {
    switch (v.tag) {
    case T_STR: return v;
    case T_NUM: return V_STR(num_to_str(v.n));
    case T_UNDEF: return V_STR(A_undefined);
    case T_NULL: return V_STR(A_null);
    case T_BOOL: return V_STR(v.b ? A_true : A_false);
    case T_SYM: return throw_error(E_TYPE, "Cannot convert a Symbol value to a string");
    case T_OBJ: {
        Value p = to_primitive(v, 2);
        TRY(p);
        return to_string(p);
    }
    }
    return V_STR(A_empty);
}

static Value to_property_key(Value v) {
    if (v.tag == T_SYM || v.tag == T_STR) return v;
    if (v.tag == T_OBJ) {
        Value p = to_primitive(v, 2);
        TRY(p);
        return to_property_key(p);
    }
    return to_string(v);
}

static Value to_object(Value v) {
    Obj *o;
    switch (v.tag) {
    case T_OBJ: return v;
    case T_UNDEF: case T_NULL: return throw_error(E_TYPE, "Cannot convert undefined or null to object");
    case T_BOOL: o = obj_new(R.BooleanProto, CLS_BOOLEAN); break;
    case T_NUM: o = obj_new(R.NumberProto, CLS_NUMBER); break;
    case T_STR: o = obj_new(R.StringProto, CLS_STRING); break;
    case T_SYM: o = obj_new(R.SymbolProto, CLS_SYMBOL); break;
    default: return V_UNDEF;
    }
    o->u.prim = v;
    return V_OBJ(o);
}

static double to_integer(double d) {
    if (d != d) return 0;
    if (isinf(d)) return d;
    return trunc(d);
}

static int32_t to_int32(double d) {
    if (d != d || isinf(d)) return 0;
    if (d >= -2147483648.0 && d <= 2147483647.0) return (int32_t)d;
    double m = fmod(trunc(d), 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (int32_t)(uint32_t)m;
}

static uint32_t to_uint32(double d) { return (uint32_t)to_int32(d); }

static bool strict_equals(Value a, Value b) {
    if (a.tag != b.tag) return false;
    switch (a.tag) {
    case T_UNDEF: case T_NULL: return true;
    case T_NUM: return a.n == b.n;
    case T_BOOL: return a.b == b.b;
    case T_STR: return str_eq(a.s, b.s);
    default: return a.h == b.h;
    }
}

static bool same_value_zero(Value a, Value b) {
    if (a.tag == T_NUM && b.tag == T_NUM && a.n != a.n && b.n != b.n) return true;
    return strict_equals(a, b);
}

static bool same_value(Value a, Value b) {
    if (a.tag == T_NUM && b.tag == T_NUM) {
        if (a.n != a.n && b.n != b.n) return true;
        if (a.n == 0 && b.n == 0) return signbit(a.n) == signbit(b.n);
        return a.n == b.n;
    }
    return strict_equals(a, b);
}

static Value loose_equals(Value a, Value b) {
    for (;;) {
        if (a.tag == b.tag) return V_BOOL(strict_equals(a, b));
        if (IS_NULLISH(a) && IS_NULLISH(b)) return V_TRUE;
        if (IS_NULLISH(a) || IS_NULLISH(b)) return V_FALSE;
        if (a.tag == T_NUM && b.tag == T_STR) return V_BOOL(a.n == str_to_num(b.s));
        if (a.tag == T_STR && b.tag == T_NUM) return V_BOOL(str_to_num(a.s) == b.n);
        if (a.tag == T_BOOL) {
            a = V_NUM(a.b);
            continue;
        }
        if (b.tag == T_BOOL) {
            b = V_NUM(b.b);
            continue;
        }
        if (b.tag == T_OBJ && a.tag != T_OBJ) {
            b = to_primitive(b, 0);
            TRY(b);
            continue;
        }
        if (a.tag == T_OBJ && b.tag != T_OBJ) {
            a = to_primitive(a, 0);
            TRY(a);
            continue;
        }
        return V_FALSE;
    }
}

static bool is_callable(Value v) {
    if (v.tag != T_OBJ) return false;
    int c = v.o->cls;
    return c == CLS_FUNCTION || c == CLS_NATIVE || c == CLS_BOUND;
}

static bool is_constructor(Value v) {
    if (v.tag != T_OBJ) return false;
    Obj *o = v.o;
    if (o->cls == CLS_FUNCTION) {
        int f = o->u.fn.func->flags;
        if (f & FN_CLASS) return true;
        return !(f & (FN_ARROW | FN_METHOD | FN_GENERATOR | FN_ASYNC));
    }
    if (o->cls == CLS_NATIVE) return (o->u.nat.magic & 0x10000) != 0; // constructors are marked
    if (o->cls == CLS_BOUND) return is_constructor(o->u.bound.target);
    return false;
}

static Str *type_of(Value v) {
    switch (v.tag) {
    case T_UNDEF: return A_undefined;
    case T_NULL: return A_object;
    case T_BOOL: return A_boolean;
    case T_NUM: return A_number;
    case T_STR: return A_string;
    case T_SYM: return A_symbol;
    case T_OBJ: return is_callable(v) ? A_function : A_object;
    }
    return A_undefined;
}

// String(v) for messages: never throws, never calls user code.
static Str *to_display(Value v) {
    switch (v.tag) {
    case T_OBJ:
        if (is_callable(v)) return intern_c("function");
        if (v.o->cls == CLS_ARRAY) return intern_c("array");
        return intern_c("#<Object>");
    case T_SYM: return key_display(&v.y->h);
    default: {
        Value s = to_string(v);
        return IS_EXC(s) ? A_empty : s.s;
    }
    }
}

// --- errors ---

static const char *const error_names[] = {"Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError",
                                          "EvalError", "URIError", "AggregateError"};

static Str *stack_trace(void);

static Obj *make_error(int type, Str *msg) {
    Obj *e = obj_new(R.errprotos[type], CLS_ERROR);
    if (msg) obj_define(e, K(A_message), V_STR(msg), PF_HIDDEN);
    SB b;
    sb_init(&b);
    sb_cstr(&b, error_names[type]);
    if (msg && msg->len) {
        sb_cstr(&b, ": ");
        sb_str(&b, msg);
    }
    sb_str(&b, stack_trace());
    obj_define(e, K(A_stack), V_STR(sb_done(&b)), PF_HIDDEN);
    return e;
}

static Value throw_value(Value v) {
    R.exc = v;
    R.has_exc = true;
    return V_EXC;
}

static Value throw_error(int type, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return throw_value(V_OBJ(make_error(type, str_c(buf))));
}

static Value make_iter_result(Value v, bool done) {
    Obj *o = obj_plain();
    obj_add(o, K(A_value), PF_DEFAULT)->v = v;
    obj_add(o, K(A_done), PF_DEFAULT)->v = V_BOOL(done);
    return V_OBJ(o);
}
