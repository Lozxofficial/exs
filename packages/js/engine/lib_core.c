// Built-ins: Object, Function, Symbol, Boolean, Number, Math, Errors and
// the global functions.

#define ARG(i) ((i) < argc ? argv[i] : V_UNDEF)
#define CTOR_BIT 0x10000

static Obj *native_new(const char *name, NativeFn fn, int length, int magic) {
    Obj *o = obj_new(R.FunctionProto, CLS_NATIVE);
    o->u.nat.fn = fn;
    o->u.nat.magic = magic;
    o->u.nat.data[0] = o->u.nat.data[1] = V_UNDEF;
    obj_add(o, K(A_length), PF_CONF)->v = V_NUM(length);
    obj_add(o, K(A_name), PF_CONF)->v = V_STR(intern_c(name));
    return o;
}

static Obj *defn_m(Obj *o, const char *name, NativeFn fn, int length, int magic) {
    Obj *f = native_new(name, fn, length, magic);
    obj_define(o, key_c(name), V_OBJ(f), PF_HIDDEN);
    return f;
}
static Obj *defn(Obj *o, const char *name, NativeFn fn, int length) { return defn_m(o, name, fn, length, 0); }

static Obj *defn_sym(Obj *o, Sym *y, const char *name, NativeFn fn, int length, int magic) {
    Obj *f = native_new(name, fn, length, magic);
    obj_define(o, &y->h, V_OBJ(f), PF_HIDDEN);
    return f;
}

static void defv(Obj *o, const char *name, Value v) { obj_define(o, key_c(name), v, PF_HIDDEN); }
static void defconst(Obj *o, const char *name, Value v) { obj_define(o, key_c(name), v, 0); }

static void def_getter(Obj *o, const char *name, NativeFn fn, int magic) {
    char buf[64];
    snprintf(buf, sizeof(buf), "get %s", name);
    Obj *g = native_new(buf, fn, 0, magic);
    obj_define_accessor(o, key_c(name), V_OBJ(g), V_UNDEF, PF_CONF);
}

static Obj *defctor(const char *name, NativeFn fn, int length, Obj *proto, int magic) {
    Obj *c = native_new(name, fn, length, magic | CTOR_BIT);
    if (proto) {
        obj_define(c, K(A_prototype), V_OBJ(proto), 0);
        obj_define(proto, K(A_constructor), V_OBJ(c), PF_HIDDEN);
    }
    obj_define(R.global, key_c(name), V_OBJ(c), PF_HIDDEN);
    return c;
}

// The prototype for an object made by `new` on a native constructor:
// new.target's prototype (for subclasses), else the fallback.
static Obj *nt_proto(Obj *fallback) {
    Value nt = R.newtarget;
    if (nt.tag == T_OBJ) {
        Value p = get(nt, K(A_prototype));
        if (!IS_EXC(p) && p.tag == T_OBJ) return p.o;
        R.has_exc = false;
    }
    return fallback;
}

static Str *arg_str(Value v, bool *err) {
    Value s = to_string(v);
    if (IS_EXC(s)) {
        *err = true;
        return A_empty;
    }
    return s.s;
}

#define ARG_STR(var, i) \
    Str *var; \
    { \
        bool _e = false; \
        var = arg_str(ARG(i), &_e); \
        if (_e) return V_EXC; \
    }
#define ARG_NUM(var, i) \
    double var; \
    { \
        bool _e = false; \
        var = to_num_d(ARG(i), &_e); \
        if (_e) return V_EXC; \
    }

static Value this_obj(Value thisv, const char *method) {
    if (IS_NULLISH(thisv)) return throw_error(E_TYPE, "%s called on null or undefined", method);
    return to_object(thisv);
}

// --- Object ---

static Value Object_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    Value v = ARG(0);
    if (IS_EMPTY(thisv) && R.newtarget.tag == T_OBJ && R.newtarget.o != R.Object) return V_OBJ(obj_new(nt_proto(R.ObjectProto), CLS_OBJECT));
    if (IS_NULLISH(v)) return V_OBJ(obj_plain());
    return to_object(v);
}

static Value Object_keys(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = to_object(ARG(0));
    TRY(o);
    Value *ks;
    uint32_t n;
    own_keys(o.o, &ks, &n, false, true, true);
    Obj *a = array_new(n);
    int mode = self->u.nat.magic; // 0 keys, 1 values, 2 entries
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        Value key = ks[i];
        if (mode == 0) {
            a->items[k++] = key;
            continue;
        }
        Value v = get(o, to_key(key));
        if (IS_EXC(v)) {
            free(ks);
            return v;
        }
        if (mode == 1) a->items[k++] = v;
        else {
            Obj *e = array_new(2);
            e->items[0] = key;
            e->items[1] = v;
            e->len = 2;
            a->items[k++] = V_OBJ(e);
        }
    }
    a->len = k;
    free(ks);
    return V_OBJ(a);
}

static Value Object_assign(Value thisv, int argc, Value *argv, Obj *self) {
    Value t = to_object(ARG(0));
    TRY(t);
    for (int i = 1; i < argc; i++) {
        Value src = argv[i];
        if (IS_NULLISH(src)) continue;
        Value so = to_object(src);
        TRY(so);
        Value *ks;
        uint32_t n;
        own_keys(so.o, &ks, &n, true, true, true);
        for (uint32_t j = 0; j < n; j++) {
            Key k = to_key(ks[j]);
            Value v = get(so, k);
            if (IS_EXC(v) || IS_EXC(set(t, k, v))) {
                free(ks);
                return V_EXC;
            }
        }
        free(ks);
    }
    return t;
}

static Value define_props(Obj *o, Value props);

static Value Object_create(Value thisv, int argc, Value *argv, Obj *self) {
    Value p = ARG(0);
    if (p.tag != T_OBJ && p.tag != T_NULL) return throw_error(E_TYPE, "Object prototype may only be an Object or null");
    Obj *o = obj_new(p.tag == T_OBJ ? p.o : NULL, CLS_OBJECT);
    if (argc > 1 && !IS_UNDEF(argv[1])) {
        Value r = define_props(o, argv[1]);
        TRY(r);
    }
    return V_OBJ(o);
}

static Value Object_getPrototypeOf(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = to_object(ARG(0));
    TRY(o);
    return o.o->proto ? V_OBJ(o.o->proto) : V_NULL;
}

static Value Object_setPrototypeOf(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = ARG(0), p = ARG(1);
    if (p.tag != T_OBJ && p.tag != T_NULL) return throw_error(E_TYPE, "Object prototype may only be an Object or null");
    if (o.tag != T_OBJ) return o;
    for (Obj *q = p.tag == T_OBJ ? p.o : NULL; q; q = q->proto)
        if (q == o.o) return throw_error(E_TYPE, "Cyclic __proto__ value");
    o.o->proto = p.tag == T_OBJ ? p.o : NULL;
    return o;
}

static Value Object_freeze(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = ARG(0);
    if (o.tag != T_OBJ) return o;
    int mode = self->u.nat.magic; // 0 freeze, 1 seal, 2 preventExtensions
    o.o->extensible = 0;
    if (mode <= 1) {
        for (uint32_t i = 0; i < o.o->nprops; i++) {
            o.o->props[i].flags &= ~PF_CONF;
            if (mode == 0 && !(o.o->props[i].flags & PF_ACCESSOR)) o.o->props[i].flags &= ~PF_WRITE;
        }
        if (mode == 0) o.o->frozen = 1;
        else if (o.o->cls == CLS_ARRAY) o.o->frozen = 2;
    }
    return o;
}

static Value Object_isFrozen(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = ARG(0);
    if (o.tag != T_OBJ) return V_TRUE;
    int mode = self->u.nat.magic;
    if (mode == 2) return V_BOOL(o.o->extensible);
    if (o.o->extensible) return V_FALSE;
    if (o.o->len && !o.o->frozen) return V_FALSE;
    for (uint32_t i = 0; i < o.o->nprops; i++) {
        Prop *p = &o.o->props[i];
        if (p->flags & PF_CONF) return V_FALSE;
        if (mode == 0 && !(p->flags & PF_ACCESSOR) && (p->flags & PF_WRITE)) return V_FALSE;
    }
    return V_TRUE;
}

static Value to_descriptor_obj(Obj *o, Key k) {
    uint32_t i;
    Value v;
    int flags;
    Value getter = V_UNDEF, setter = V_UNDEF;
    if ((o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) && is_array_index_key(k, &i)) {
        if (i >= o->len || IS_EMPTY(o->items[i])) goto props;
        v = o->items[i];
        flags = o->frozen ? PF_ENUM : PF_DEFAULT;
    } else if (o->cls == CLS_ARRAY && k == K(A_length)) {
        v = V_NUM(o->len);
        flags = o->frozen ? 0 : PF_WRITE;
    } else if (o->cls == CLS_STRING && (k == K(A_length) || (is_array_index_key(k, &i) && i < o->u.prim.s->len))) {
        v = get(V_OBJ(o), k);
        flags = k == K(A_length) ? 0 : PF_ENUM;
    } else {
    props:;
        Prop *p = obj_find_own(o, k);
        if (!p) return V_UNDEF;
        flags = p->flags;
        if (flags & PF_ACCESSOR) {
            getter = p->v;
            setter = p->set;
        }
        v = p->v;
    }
    Obj *d = obj_plain();
    if (flags & PF_ACCESSOR) {
        obj_define(d, K(A_get), getter, PF_DEFAULT);
        obj_define(d, K(A_set), setter, PF_DEFAULT);
    } else {
        obj_define(d, K(A_value), v, PF_DEFAULT);
        obj_define(d, K(A_writable), V_BOOL(flags & PF_WRITE), PF_DEFAULT);
    }
    obj_define(d, K(A_enumerable), V_BOOL(flags & PF_ENUM), PF_DEFAULT);
    obj_define(d, K(A_configurable), V_BOOL(flags & PF_CONF), PF_DEFAULT);
    return V_OBJ(d);
}

static Value Object_getOwnPropertyDescriptor(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = to_object(ARG(0));
    TRY(o);
    Key k = to_key(ARG(1));
    if (!k) return V_EXC;
    return to_descriptor_obj(o.o, k);
}

static Value Object_getOwnPropertyDescriptors(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = to_object(ARG(0));
    TRY(o);
    Value *ks;
    uint32_t n;
    own_keys(o.o, &ks, &n, true, true, false);
    Obj *r = obj_plain();
    for (uint32_t i = 0; i < n; i++) {
        Key k = to_key(ks[i]);
        obj_define(r, k, to_descriptor_obj(o.o, k), PF_DEFAULT);
    }
    free(ks);
    return V_OBJ(r);
}

static Value define_one(Obj *o, Key k, Value desc) {
    if (desc.tag != T_OBJ) return throw_error(E_TYPE, "Property description must be an object");
    Prop *existing = obj_find_own(o, k);
    int flags = existing ? existing->flags : 0;
    uint32_t idx;
    bool is_index = (o->cls == CLS_ARRAY) && is_array_index_key(k, &idx);
    if (is_index && !existing && idx < o->len && !IS_EMPTY(o->items[idx])) flags = PF_DEFAULT;
#define FLAG(atom, bit) \
    if (has_key(desc.o, K(atom))) { \
        Value x = get(desc, K(atom)); \
        TRY(x); \
        if (truthy(x)) flags |= bit; \
        else flags &= ~bit; \
    }
    FLAG(A_enumerable, PF_ENUM)
    FLAG(A_configurable, PF_CONF)
    bool has_get = has_key(desc.o, K(A_get)), has_set = has_key(desc.o, K(A_set));
    if (has_get || has_set) {
        Value g = has_get ? get(desc, K(A_get)) : V_EMPTY;
        TRY(g);
        Value s = has_set ? get(desc, K(A_set)) : V_EMPTY;
        TRY(s);
        if ((has_get && !IS_UNDEF(g) && !is_callable(g)) || (has_set && !IS_UNDEF(s) && !is_callable(s)))
            return throw_error(E_TYPE, "Getter must be a function");
        if (is_index && idx < o->len) {
            o->items[idx] = V_EMPTY;
            if (idx == o->len - 1) o->len--;
        }
        obj_define_accessor(o, k, g, s, flags);
        return V_UNDEF;
    }
    FLAG(A_writable, PF_WRITE)
#undef FLAG
    Value v = existing && !(existing->flags & PF_ACCESSOR) ? existing->v : V_UNDEF;
    if (is_index && !existing && idx < o->len && !IS_EMPTY(o->items[idx])) v = o->items[idx];
    if (has_key(desc.o, K(A_value))) {
        v = get(desc, K(A_value));
        TRY(v);
    }
    if (o->cls == CLS_ARRAY && k == K(A_length)) {
        Value n = to_number(v);
        TRY(n);
        array_set_len(o, (uint32_t)n.n);
        if (!(flags & PF_WRITE)) o->frozen = 1;
        return V_UNDEF;
    }
    if (is_index && flags == PF_DEFAULT) {
        obj_define(o, k, v, PF_DEFAULT);
        return V_UNDEF;
    }
    if (is_index && idx < o->len) { // non-default flags: move it out of the elements
        o->items[idx] = V_EMPTY;
    }
    if (existing && (existing->flags & PF_ACCESSOR)) {
        existing->flags = flags & ~PF_ACCESSOR;
        existing->v = v;
        existing->set = V_UNDEF;
        return V_UNDEF;
    }
    if (is_index) {
        Prop *p = obj_add(o, k, flags);
        p->v = v;
        if (idx >= o->len) array_set_len(o, idx + 1);
        return V_UNDEF;
    }
    obj_define(o, k, v, flags);
    return V_UNDEF;
}

static Value Object_defineProperty(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = ARG(0);
    if (o.tag != T_OBJ) return throw_error(E_TYPE, "Object.defineProperty called on non-object");
    Key k = to_key(ARG(1));
    if (!k) return V_EXC;
    Value r = define_one(o.o, k, ARG(2));
    TRY(r);
    return o;
}

static Value define_props(Obj *o, Value props) {
    Value p = to_object(props);
    TRY(p);
    Value *ks;
    uint32_t n;
    own_keys(p.o, &ks, &n, true, true, true);
    for (uint32_t i = 0; i < n; i++) {
        Key k = to_key(ks[i]);
        Value d = get(p, k);
        if (IS_EXC(d) || IS_EXC(define_one(o, k, d))) {
            free(ks);
            return V_EXC;
        }
    }
    free(ks);
    return V_UNDEF;
}

static Value Object_defineProperties(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = ARG(0);
    if (o.tag != T_OBJ) return throw_error(E_TYPE, "Object.defineProperties called on non-object");
    Value r = define_props(o.o, ARG(1));
    TRY(r);
    return o;
}

static Value Object_getOwnPropertyNames(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = to_object(ARG(0));
    TRY(o);
    Value *ks;
    uint32_t n;
    bool syms = self->u.nat.magic == 1;
    own_keys(o.o, &ks, &n, syms, !syms, false);
    if (!syms && o.o->cls == CLS_FUNCTION) { // make sure name/length show
        obj_find_own(o.o, K(A_length));
        obj_find_own(o.o, K(A_name));
        obj_find_own(o.o, K(A_prototype));
        free(ks);
        own_keys(o.o, &ks, &n, syms, !syms, false);
    }
    Obj *a = array_new(n);
    memcpy(a->items, ks, n * sizeof(Value));
    a->len = n;
    free(ks);
    return V_OBJ(a);
}

static Value Object_fromEntries(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *o = obj_plain();
    Value next;
    Value it = get_iterator_pair(ARG(0), &next, false);
    TRY(it);
    for (;;) {
        bool done;
        Value e = iter_step(it, next, &done);
        TRY(e);
        if (done) break;
        Value k = get_index(e, 0);
        TRY(k);
        Value v = get_index(e, 1);
        TRY(v);
        Key key = to_key(k);
        if (!key) return V_EXC;
        obj_define(o, key, v, PF_DEFAULT);
    }
    return V_OBJ(o);
}

static Value Object_is(Value thisv, int argc, Value *argv, Obj *self) { return V_BOOL(same_value(ARG(0), ARG(1))); }

static bool has_own(Obj *o, Key k) {
    uint32_t i;
    if ((o->cls == CLS_ARRAY || o->cls == CLS_ARGUMENTS) && is_array_index_key(k, &i))
        return (i < o->len && !IS_EMPTY(o->items[i])) || obj_find(o, k);
    if (o->cls == CLS_ARRAY && k == K(A_length)) return true;
    if (o->cls == CLS_STRING && (k == K(A_length) || (is_array_index_key(k, &i) && i < o->u.prim.s->len))) return true;
    return obj_find_own(o, k) != NULL;
}

static Value Object_hasOwn(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = to_object(ARG(0));
    TRY(o);
    Key k = to_key(ARG(1));
    if (!k) return V_EXC;
    return V_BOOL(has_own(o.o, k));
}

static Value Object_groupBy(Value thisv, int argc, Value *argv, Obj *self) {
    bool map = self->u.nat.magic == 1;
    Obj *res = map ? NULL : obj_new(NULL, CLS_OBJECT);
    Value resv = V_UNDEF;
    if (map) {
        Value ctor = get(V_OBJ(R.global), key_c("Map"));
        resv = construct(ctor, 0, NULL, ctor);
        TRY(resv);
    } else
        resv = V_OBJ(res);
    Value next;
    Value it = get_iterator_pair(ARG(0), &next, false);
    TRY(it);
    Value fn = ARG(1);
    for (double i = 0;; i++) {
        bool done;
        Value v = iter_step(it, next, &done);
        TRY(v);
        if (done) break;
        Value args[2] = {v, V_NUM(i)};
        Value k = call(fn, V_UNDEF, 2, args);
        TRY(k);
        Value group;
        if (map) {
            group = call_method(resv, K(A_get), 1, &k);
            TRY(group);
            if (IS_UNDEF(group)) {
                group = V_OBJ(array_new(0));
                Value a2[2] = {k, group};
                Value r = call_method(resv, K(A_set), 2, a2);
                TRY(r);
            }
        } else {
            Key key = to_key(k);
            if (!key) return V_EXC;
            Prop *p = obj_find(res, key);
            if (!p) {
                group = V_OBJ(array_new(0));
                obj_define(res, key, group, PF_DEFAULT);
            } else
                group = p->v;
        }
        array_push(group.o, v);
    }
    return resv;
}

static Value ObjectProto_hasOwnProperty(Value thisv, int argc, Value *argv, Obj *self) {
    Key k = to_key(ARG(0));
    if (!k) return V_EXC;
    Value o = this_obj(thisv, "Object.prototype.hasOwnProperty");
    TRY(o);
    return V_BOOL(has_own(o.o, k));
}

static Value ObjectProto_isPrototypeOf(Value thisv, int argc, Value *argv, Obj *self) {
    Value v = ARG(0);
    if (v.tag != T_OBJ || thisv.tag != T_OBJ) return V_FALSE;
    for (Obj *o = v.o->proto; o; o = o->proto)
        if (o == thisv.o) return V_TRUE;
    return V_FALSE;
}

static Value ObjectProto_propertyIsEnumerable(Value thisv, int argc, Value *argv, Obj *self) {
    Key k = to_key(ARG(0));
    if (!k) return V_EXC;
    Value o = this_obj(thisv, "Object.prototype.propertyIsEnumerable");
    TRY(o);
    Value d = to_descriptor_obj(o.o, k);
    if (d.tag != T_OBJ) return V_FALSE;
    return get(d, K(A_enumerable));
}

static Value ObjectProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    const char *tag;
    if (IS_UNDEF(thisv)) return V_STR(intern_c("[object Undefined]"));
    if (thisv.tag == T_NULL) return V_STR(intern_c("[object Null]"));
    Value o = to_object(thisv);
    TRY(o);
    switch (o.o->cls) {
    case CLS_ARRAY: tag = "Array"; break;
    case CLS_FUNCTION: case CLS_NATIVE: case CLS_BOUND: tag = "Function"; break;
    case CLS_ERROR: tag = "Error"; break;
    case CLS_BOOLEAN: tag = "Boolean"; break;
    case CLS_NUMBER: tag = "Number"; break;
    case CLS_STRING: tag = "String"; break;
    case CLS_DATE: tag = "Date"; break;
    case CLS_REGEXP: tag = "RegExp"; break;
    case CLS_ARGUMENTS: tag = "Arguments"; break;
    default: tag = "Object";
    }
    Value t = get(o, &R.sym_toStringTag->h);
    TRY(t);
    SB b;
    sb_init(&b);
    sb_cstr(&b, "[object ");
    if (t.tag == T_STR) sb_str(&b, t.s);
    else sb_cstr(&b, tag);
    sb_cstr(&b, "]");
    return V_STR(sb_done(&b));
}

static Value ObjectProto_toLocaleString(Value thisv, int argc, Value *argv, Obj *self) {
    return call_method(thisv, K(A_toString), 0, NULL);
}

static Value ObjectProto_valueOf(Value thisv, int argc, Value *argv, Obj *self) { return this_obj(thisv, "Object.prototype.valueOf"); }

static Value ObjectProto_proto_get(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = to_object(thisv);
    TRY(o);
    return o.o->proto ? V_OBJ(o.o->proto) : V_NULL;
}
static Value ObjectProto_proto_set(Value thisv, int argc, Value *argv, Obj *self) {
    Value p = ARG(0);
    if (thisv.tag != T_OBJ || (p.tag != T_OBJ && p.tag != T_NULL)) return V_UNDEF;
    thisv.o->proto = p.tag == T_OBJ ? p.o : NULL;
    return V_UNDEF;
}

// --- Function ---

static Value Function_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    SB b;
    sb_init(&b);
    sb_cstr(&b, self->u.nat.magic == 1 ? "(async function anonymous(" : "(function anonymous(");
    for (int i = 0; i + 1 < argc; i++) {
        Value s = to_string(argv[i]);
        if (IS_EXC(s)) {
            sb_free(&b);
            return s;
        }
        if (i) sb_cstr(&b, ",");
        sb_str(&b, s.s);
    }
    sb_cstr(&b, "\n) {\n");
    if (argc) {
        Value s = to_string(argv[argc - 1]);
        if (IS_EXC(s)) {
            sb_free(&b);
            return s;
        }
        sb_str(&b, s.s);
    }
    sb_cstr(&b, "\n})");
    Str *src = sb_done(&b);
    SB b3;
    sb_init(&b3);
    sb_cstr(&b3, "globalThis.__fn_result__ = ");
    sb_str(&b3, src);
    Str *s3 = sb_done(&b3);
    size_t n;
    char *u = str_utf8(s3, &n);
    char err[300];
    uint32_t line, col;
    Func *f = compile_script(u, n, "<anonymous>", false, err, sizeof(err), &line, &col);
    free(u);
    if (!f) return throw_error(E_SYNTAX, "%s", err);
    Value r = run_script(f);
    TRY(r);
    Value fn = get(V_OBJ(R.global), key_c("__fn_result__"));
    obj_delete(R.global, key_c("__fn_result__"));
    return fn;
}

static Value FunctionProto_call(Value thisv, int argc, Value *argv, Obj *self) {
    if (!is_callable(thisv)) return throw_error(E_TYPE, "Function.prototype.call called on non-function");
    return call(thisv, ARG(0), argc > 1 ? argc - 1 : 0, argv + 1);
}

static Value array_like_to_list(Value a, Value **out, uint32_t *n) {
    *out = NULL;
    *n = 0;
    if (IS_NULLISH(a)) return V_UNDEF;
    if (a.tag != T_OBJ) return throw_error(E_TYPE, "CreateListFromArrayLike called on non-object");
    uint32_t len;
    Value r = get_length(a, &len);
    TRY(r);
    Value *v = xmalloc((len + 1) * sizeof(Value));
    for (uint32_t i = 0; i < len; i++) {
        v[i] = get_index(a, i);
        if (IS_EXC(v[i])) {
            free(v);
            return V_EXC;
        }
    }
    *out = v;
    *n = len;
    return V_UNDEF;
}

static Value FunctionProto_apply(Value thisv, int argc, Value *argv, Obj *self) {
    if (!is_callable(thisv)) return throw_error(E_TYPE, "Function.prototype.apply was called on non-function");
    Value *list;
    uint32_t n;
    Value r = array_like_to_list(ARG(1), &list, &n);
    TRY(r);
    r = call(thisv, ARG(0), n, list);
    free(list);
    return r;
}

static Value FunctionProto_bind(Value thisv, int argc, Value *argv, Obj *self) {
    if (!is_callable(thisv)) return throw_error(E_TYPE, "Bind must be called on a function");
    Obj *b = obj_new(thisv.o->proto, CLS_BOUND);
    b->u.bound.target = thisv;
    b->u.bound.thisv = ARG(0);
    b->u.bound.argc = argc > 1 ? argc - 1 : 0;
    b->u.bound.args = xmalloc((b->u.bound.argc + 1) * sizeof(Value));
    for (int i = 0; i < b->u.bound.argc; i++) b->u.bound.args[i] = argv[i + 1];
    return V_OBJ(b);
}

static Value FunctionProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag == T_OBJ && thisv.o->cls == CLS_FUNCTION) {
        Func *f = thisv.o->u.fn.func;
        if (f->source && f->end > f->start) {
            // the source range is in UTF-8 bytes of the original text
            size_t n;
            char *u = str_utf8(f->source, &n);
            Str *s = f->end <= n ? str_from_utf8(u + f->start, f->end - f->start) : A_empty;
            free(u);
            return V_STR(s);
        }
    }
    if (is_callable(thisv)) {
        SB b;
        sb_init(&b);
        sb_cstr(&b, "function ");
        sb_str(&b, func_name_of(thisv.o));
        sb_cstr(&b, "() { [native code] }");
        return V_STR(sb_done(&b));
    }
    return throw_error(E_TYPE, "Function.prototype.toString requires that 'this' be a Function");
}

static Value FunctionProto_hasInstance(Value thisv, int argc, Value *argv, Obj *self) {
    if (!is_callable(thisv)) return V_FALSE;
    Value b = thisv;
    while (b.o->cls == CLS_BOUND) b = b.o->u.bound.target;
    Value a = ARG(0);
    if (a.tag != T_OBJ) return V_FALSE;
    Value p = get(b, K(A_prototype));
    TRY(p);
    if (p.tag != T_OBJ) return V_FALSE;
    for (Obj *o = a.o->proto; o; o = o->proto)
        if (o == p.o) return V_TRUE;
    return V_FALSE;
}

static Value FunctionProto_empty(Value thisv, int argc, Value *argv, Obj *self) { return V_UNDEF; }

// --- Symbol ---

static Sym *sym_new(Str *desc) {
    Sym *y = gc_alloc(sizeof(Sym), GC_SYM);
    y->desc = desc;
    return y;
}

static Value Symbol_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    if (IS_EMPTY(thisv)) return throw_error(E_TYPE, "Symbol is not a constructor");
    Str *d = NULL;
    if (argc && !IS_UNDEF(argv[0])) {
        ARG_STR(s, 0);
        d = s;
    }
    return V_SYM(sym_new(d));
}

static Value Symbol_for(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    Key k = K(intern_str(s));
    Prop *p = obj_find(R.symregistry, k);
    if (p) return p->v;
    Value y = V_SYM(sym_new(intern_str(s)));
    obj_define(R.symregistry, k, y, PF_DEFAULT);
    return y;
}

static Value Symbol_keyFor(Value thisv, int argc, Value *argv, Obj *self) {
    Value y = ARG(0);
    if (y.tag != T_SYM) return throw_error(E_TYPE, "not a symbol");
    for (uint32_t i = 0; i < R.symregistry->nprops; i++)
        if (R.symregistry->props[i].v.y == y.y) return V_STR((Str *)R.symregistry->props[i].key);
    return V_UNDEF;
}

static Value this_sym(Value thisv) {
    if (thisv.tag == T_SYM) return thisv;
    if (thisv.tag == T_OBJ && thisv.o->cls == CLS_SYMBOL) return thisv.o->u.prim;
    return throw_error(E_TYPE, "not a symbol");
}

static Value SymbolProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    Value y = this_sym(thisv);
    TRY(y);
    return V_STR(key_display(&y.y->h));
}
static Value SymbolProto_description(Value thisv, int argc, Value *argv, Obj *self) {
    Value y = this_sym(thisv);
    TRY(y);
    return y.y->desc ? V_STR(y.y->desc) : V_UNDEF;
}
static Value SymbolProto_valueOf(Value thisv, int argc, Value *argv, Obj *self) { return this_sym(thisv); }

// --- Boolean ---

static Value Boolean_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    Value b = V_BOOL(truthy(ARG(0)));
    if (!IS_EMPTY(thisv)) return b;
    Obj *o = obj_new(nt_proto(R.BooleanProto), CLS_BOOLEAN);
    o->u.prim = b;
    return V_OBJ(o);
}
static Value this_bool(Value v) {
    if (v.tag == T_BOOL) return v;
    if (v.tag == T_OBJ && v.o->cls == CLS_BOOLEAN) return v.o->u.prim;
    return throw_error(E_TYPE, "Boolean.prototype.valueOf requires that 'this' be a Boolean");
}
static Value BooleanProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    Value b = this_bool(thisv);
    TRY(b);
    return V_STR(b.b ? A_true : A_false);
}
static Value BooleanProto_valueOf(Value thisv, int argc, Value *argv, Obj *self) { return this_bool(thisv); }

// --- Number ---

static Value Number_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    Value n = argc ? to_number(argv[0]) : V_NUM(0);
    TRY(n);
    if (!IS_EMPTY(thisv)) return n;
    Obj *o = obj_new(nt_proto(R.NumberProto), CLS_NUMBER);
    o->u.prim = n;
    return V_OBJ(o);
}

static Value Number_is(Value thisv, int argc, Value *argv, Obj *self) {
    Value v = ARG(0);
    if (v.tag != T_NUM) return V_FALSE;
    double d = v.n;
    switch (self->u.nat.magic) {
    case 0: return V_BOOL(isfinite(d) && d == trunc(d));                               // isInteger
    case 1: return V_BOOL(isfinite(d) && d == trunc(d) && fabs(d) <= 9007199254740991.0); // isSafeInteger
    case 2: return V_BOOL(isfinite(d));
    default: return V_BOOL(d != d);
    }
}

static Value this_num(Value v) {
    if (v.tag == T_NUM) return v;
    if (v.tag == T_OBJ && v.o->cls == CLS_NUMBER) return v.o->u.prim;
    return throw_error(E_TYPE, "Number.prototype.valueOf requires that 'this' be a Number");
}

static Str *num_to_radix(double d, int radix) {
    if (radix == 10) return num_to_str(d);
    if (d != d) return intern_c("NaN");
    if (isinf(d)) return intern_c(d < 0 ? "-Infinity" : "Infinity");
    char buf[1200];
    int n = 0;
    bool neg = d < 0;
    if (neg) d = -d;
    double ip = floor(d), fp = d - ip;
    char ibuf[1100];
    int in = 0;
    if (ip == 0) ibuf[in++] = '0';
    while (ip > 0 && in < 1090) {
        double q = floor(ip / radix);
        int dg = (int)(ip - q * radix);
        ibuf[in++] = "0123456789abcdefghijklmnopqrstuvwxyz"[dg];
        ip = q;
    }
    if (neg) buf[n++] = '-';
    while (in) buf[n++] = ibuf[--in];
    if (fp > 0) {
        buf[n++] = '.';
        // digits until the value is exactly represented (up to 52 bits worth)
        double delta = 0.5 * (nextafter(d, INFINITY) - d);
        if (delta == 0) delta = 1e-300;
        int count = 0;
        do {
            fp *= radix;
            delta *= radix;
            int dg = (int)fp;
            fp -= dg;
            if (fp > 0.5 || (fp == 0.5 && (dg & 1))) {
                if (fp + delta > 1) {
                    // round up and stop
                    for (;;) {
                        dg++;
                        if (dg < radix) break;
                        dg = 0;
                    }
                    buf[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[dg];
                    break;
                }
            }
            buf[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[dg];
            count++;
        } while (fp >= delta && count < 1050);
    }
    buf[n] = 0;
    return str_c(buf);
}

static Value NumberProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    Value n = this_num(thisv);
    TRY(n);
    int radix = 10;
    if (argc && !IS_UNDEF(argv[0])) {
        ARG_NUM(r, 0);
        radix = (int)r;
        if (radix < 2 || radix > 36) return throw_error(E_RANGE, "toString() radix must be between 2 and 36");
    }
    return V_STR(num_to_radix(n.n, radix));
}

static Value NumberProto_toLocaleString(Value thisv, int argc, Value *argv, Obj *self) {
    Value n = this_num(thisv);
    TRY(n);
    double d = n.n;
    if (!isfinite(d)) return V_STR(num_to_str(d));
    // en-US: group thousands, at most 3 fraction digits
    char dg[1200];
    int k;
    bool neg = d < 0;
    if (neg) d = -d;
    char out[1300];
    int o = 0;
    if (neg) out[o++] = '-';
    if (d == 0) {
        out[o++] = '0';
        out[o] = 0;
        return V_STR(str_c(out));
    }
    int nd = exact_digits(d, 0, 3, dg, &k);
    if (nd < 0) nd = 0;
    // dg holds k integer digits then 3 fraction digits
    int intd = k > 0 ? k : 0;
    if (intd == 0) out[o++] = '0';
    for (int i = 0; i < intd; i++) {
        out[o++] = i < nd ? dg[i] : '0';
        if ((intd - i - 1) % 3 == 0 && i != intd - 1) out[o++] = ',';
    }
    char frac[8];
    int fn = 0;
    for (int i = 0; i < 3; i++) {
        int pos = intd + i;
        int idx = k < 0 ? pos + k : pos;
        (void)idx;
        int di = k >= 0 ? k + i : i + k;
        char c = (di >= 0 && di < nd) ? dg[di] : '0';
        if (k < 0 && i < -k) c = '0';
        else if (k < 0) c = (i + k >= 0 && i + k < nd) ? dg[i + k] : '0';
        frac[fn++] = c;
    }
    while (fn && frac[fn - 1] == '0') fn--;
    if (fn) {
        out[o++] = '.';
        memcpy(out + o, frac, fn);
        o += fn;
    }
    out[o] = 0;
    return V_STR(str_c(out));
}

static Value NumberProto_toFixed(Value thisv, int argc, Value *argv, Obj *self) {
    Value n = this_num(thisv);
    TRY(n);
    ARG_NUM(fd, 0);
    int f = (int)to_integer(fd);
    if (f < 0 || f > 100) return throw_error(E_RANGE, "toFixed() digits argument must be between 0 and 100");
    double d = n.n;
    if (d != d) return V_STR(intern_c("NaN"));
    if (fabs(d) >= 1e21) return V_STR(num_to_str(d));
    char dg[1300], out[1400];
    int o = 0, k;
    bool neg = d < 0;
    if (neg) d = -d;
    int nd = d == 0 ? -1 : exact_digits(d, 0, f, dg, &k);
    if (nd < 0) { // zero
        nd = 0;
        k = 0;
    }
    // value = 0.dg * 10^k with nd = k + f digits
    if (neg && nd > 0) {
        bool allzero = true;
        for (int i = 0; i < nd; i++)
            if (dg[i] != '0') allzero = false;
        if (!allzero) out[o++] = '-';
    }
    if (k <= 0) out[o++] = '0';
    else
        for (int i = 0; i < k; i++) out[o++] = i < nd ? dg[i] : '0';
    if (f) {
        out[o++] = '.';
        for (int i = 0; i < f; i++) {
            int di = k + i;
            out[o++] = di >= 0 && di < nd ? dg[di] : '0';
        }
    }
    out[o] = 0;
    return V_STR(str_c(out));
}

static Value NumberProto_toPrecision(Value thisv, int argc, Value *argv, Obj *self) {
    Value n = this_num(thisv);
    TRY(n);
    if (argc == 0 || IS_UNDEF(argv[0])) return V_STR(num_to_str(n.n));
    ARG_NUM(pd, 0);
    int p = (int)to_integer(pd);
    double d = n.n;
    if (!isfinite(d)) return V_STR(num_to_str(d));
    if (p < 1 || p > 100) return throw_error(E_RANGE, "toPrecision() argument must be between 1 and 100");
    char dg[200], out[300];
    int o = 0, k;
    if (d < 0) {
        out[o++] = '-';
        d = -d;
    }
    int e;
    if (d == 0) {
        memset(dg, '0', p);
        e = 0;
    } else {
        exact_digits(d, 1, p, dg, &k);
        e = k - 1;
    }
    if (e < -6 || e >= p) {
        out[o++] = dg[0];
        if (p > 1) {
            out[o++] = '.';
            memcpy(out + o, dg + 1, p - 1);
            o += p - 1;
        }
        o += sprintf(out + o, "e%c%d", e >= 0 ? '+' : '-', abs(e));
    } else if (e >= 0) {
        memcpy(out + o, dg, e + 1);
        o += e + 1;
        if (p > e + 1) {
            out[o++] = '.';
            memcpy(out + o, dg + e + 1, p - e - 1);
            o += p - e - 1;
        }
    } else {
        out[o++] = '0';
        out[o++] = '.';
        for (int i = 0; i < -e - 1; i++) out[o++] = '0';
        memcpy(out + o, dg, p);
        o += p;
    }
    out[o] = 0;
    return V_STR(str_c(out));
}

static Value NumberProto_toExponential(Value thisv, int argc, Value *argv, Obj *self) {
    Value n = this_num(thisv);
    TRY(n);
    double d = n.n;
    if (!isfinite(d)) return V_STR(num_to_str(d));
    char dg[200], out[300];
    int o = 0, k, p;
    bool auto_digits = argc == 0 || IS_UNDEF(argv[0]);
    if (!auto_digits) {
        ARG_NUM(fd, 0);
        int f = (int)to_integer(fd);
        if (f < 0 || f > 100) return throw_error(E_RANGE, "toExponential() argument must be between 0 and 100");
        p = f + 1;
    }
    if (d < 0) {
        out[o++] = '-';
        d = -d;
    }
    int e;
    if (d == 0) {
        if (auto_digits) p = 1;
        memset(dg, '0', p);
        e = 0;
    } else if (auto_digits) {
        p = shortest_digits(d, dg, &k);
        e = k - 1;
    } else {
        exact_digits(d, 1, p, dg, &k);
        e = k - 1;
    }
    out[o++] = dg[0];
    if (p > 1) {
        out[o++] = '.';
        memcpy(out + o, dg + 1, p - 1);
        o += p - 1;
    }
    o += sprintf(out + o, "e%c%d", e >= 0 ? '+' : '-', abs(e));
    out[o] = 0;
    return V_STR(str_c(out));
}

static Value NumberProto_valueOf(Value thisv, int argc, Value *argv, Obj *self) { return this_num(thisv); }

// --- global functions ---

static Value g_parseFloat(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    uint32_t i = 0;
    while (i < s->len && is_js_space(s->c[i])) i++;
    char buf[512];
    uint32_t n = 0;
    uint32_t st = i;
    if (i < s->len && (s->c[i] == '+' || s->c[i] == '-')) buf[n++] = s->c[i++];
    const char *inf = "Infinity";
    bool isinf_ = true;
    for (int j = 0; j < 8; j++)
        if (i + j >= s->len || s->c[i + j] != inf[j]) isinf_ = false;
    if (isinf_) return V_NUM(n && buf[0] == '-' ? -INFINITY : INFINITY);
    bool any = false, dot = false;
    while (i < s->len && n < 500) {
        uint16_t c = s->c[i];
        if (c >= '0' && c <= '9') any = true;
        else if (c == '.' && !dot) dot = true;
        else if ((c == 'e' || c == 'E') && any) {
            uint32_t j = i + 1;
            if (j < s->len && (s->c[j] == '+' || s->c[j] == '-')) j++;
            if (j < s->len && s->c[j] >= '0' && s->c[j] <= '9') {
                buf[n++] = 'e';
                for (uint32_t q = i + 1; q < j; q++) buf[n++] = s->c[q];
                i = j;
                while (i < s->len && s->c[i] >= '0' && s->c[i] <= '9' && n < 510) buf[n++] = s->c[i++];
            }
            break;
        } else
            break;
        buf[n++] = (char)c;
        i++;
    }
    (void)st;
    if (!any) return V_NUM(NAN);
    buf[n] = 0;
    bool neg = buf[0] == '-';
    const char *p = buf + (buf[0] == '-' || buf[0] == '+');
    double v = parse_number_exact(p, strlen(p));
    return V_NUM(neg ? -v : v);
}

static Value g_parseInt(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    ARG_NUM(rd, 1);
    int radix = to_int32(rd);
    uint32_t i = 0;
    while (i < s->len && is_js_space(s->c[i])) i++;
    bool neg = false;
    if (i < s->len && (s->c[i] == '+' || s->c[i] == '-')) neg = s->c[i++] == '-';
    bool strip = true;
    if (radix != 0) {
        if (radix < 2 || radix > 36) return V_NUM(NAN);
        if (radix != 16) strip = false;
    } else
        radix = 10;
    if (strip && i + 1 < s->len && s->c[i] == '0' && (s->c[i + 1] | 32) == 'x') {
        i += 2;
        radix = 16;
    }
    double v = 0;
    uint32_t start = i;
    char digits[400];
    int nd = 0;
    for (; i < s->len; i++) {
        uint16_t c = s->c[i];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if ((c | 32) >= 'a' && (c | 32) <= 'z') d = (c | 32) - 'a' + 10;
        else break;
        if (d >= radix) break;
        v = v * radix + d;
        if (nd < 399) digits[nd++] = c;
    }
    if (i == start) return V_NUM(NAN);
    if (radix == 10 && nd < 399) v = parse_number_exact(digits, nd);
    return V_NUM(neg ? -v : v);
}

static Value g_isNaN(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_NUM(d, 0);
    return V_BOOL(self->u.nat.magic ? isfinite(d) : d != d);
}

static int hexv(uint16_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 32;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static Value g_encodeURI(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    bool component = self->u.nat.magic;
    const char *keep = component ? "-_.!~*'()" : "-_.!~*'();/?:@&=+$,#";
    SB b;
    sb_init(&b);
    for (uint32_t i = 0; i < s->len; i++) {
        uint32_t c = s->c[i];
        if (c < 128 && (isalnum(c) || strchr(keep, c))) {
            sb_ch(&b, c);
            continue;
        }
        if (c >= 0xDC00 && c < 0xE000) {
            sb_free(&b);
            return throw_error(E_URI, "URI malformed");
        }
        if (c >= 0xD800 && c < 0xDC00) {
            if (i + 1 >= s->len || s->c[i + 1] < 0xDC00 || s->c[i + 1] >= 0xE000) {
                sb_free(&b);
                return throw_error(E_URI, "URI malformed");
            }
            c = 0x10000 + ((c - 0xD800) << 10) + (s->c[++i] - 0xDC00);
        }
        unsigned char u[4];
        int n;
        if (c < 0x80) u[0] = c, n = 1;
        else if (c < 0x800) u[0] = 0xC0 | c >> 6, u[1] = 0x80 | (c & 63), n = 2;
        else if (c < 0x10000) u[0] = 0xE0 | c >> 12, u[1] = 0x80 | (c >> 6 & 63), u[2] = 0x80 | (c & 63), n = 3;
        else u[0] = 0xF0 | c >> 18, u[1] = 0x80 | (c >> 12 & 63), u[2] = 0x80 | (c >> 6 & 63), u[3] = 0x80 | (c & 63), n = 4;
        for (int j = 0; j < n; j++) {
            char h[4];
            snprintf(h, sizeof(h), "%%%02X", u[j]);
            sb_cstr(&b, h);
        }
    }
    return V_STR(sb_done(&b));
}

static Value g_decodeURI(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    bool component = self->u.nat.magic;
    SB b;
    sb_init(&b);
    for (uint32_t i = 0; i < s->len; i++) {
        uint16_t c = s->c[i];
        if (c != '%') {
            sb_ch(&b, c);
            continue;
        }
        if (i + 2 >= s->len || hexv(s->c[i + 1]) < 0 || hexv(s->c[i + 2]) < 0) {
            sb_free(&b);
            return throw_error(E_URI, "URI malformed");
        }
        int byte = hexv(s->c[i + 1]) * 16 + hexv(s->c[i + 2]);
        uint32_t start = i;
        i += 2;
        if (byte < 0x80) {
            if (!component && strchr(";/?:@&=+$,#", byte)) {
                for (uint32_t j = start; j <= i; j++) sb_ch(&b, s->c[j]);
            } else
                sb_ch(&b, byte);
            continue;
        }
        int need = (byte & 0xE0) == 0xC0 ? 1 : (byte & 0xF0) == 0xE0 ? 2 : (byte & 0xF8) == 0xF0 ? 3 : -1;
        if (need < 0) {
            sb_free(&b);
            return throw_error(E_URI, "URI malformed");
        }
        uint32_t cp = byte & (0x3F >> need);
        for (int k = 0; k < need; k++) {
            if (i + 3 > s->len - 0 || s->c[i + 1] != '%' || hexv(s->c[i + 2]) < 0 || hexv(s->c[i + 3]) < 0) {
                sb_free(&b);
                return throw_error(E_URI, "URI malformed");
            }
            int cb = hexv(s->c[i + 2]) * 16 + hexv(s->c[i + 3]);
            if ((cb & 0xC0) != 0x80) {
                sb_free(&b);
                return throw_error(E_URI, "URI malformed");
            }
            cp = cp << 6 | (cb & 0x3F);
            i += 3;
        }
        sb_ch(&b, cp);
    }
    return V_STR(sb_done(&b));
}

// --- Error ---

static Value Error_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    int type = self->u.nat.magic & 0xFF;
    Obj *proto = R.errprotos[type];
    if (IS_EMPTY(thisv)) proto = nt_proto(proto);
    Obj *e = obj_new(proto, CLS_ERROR);
    int mi = type == E_AGGREGATE ? 1 : 0;
    Value msg = ARG(mi);
    if (!IS_UNDEF(msg)) {
        Value s = to_string(msg);
        TRY(s);
        obj_define(e, K(A_message), s, PF_HIDDEN);
    }
    Value opts = ARG(mi + 1);
    if (opts.tag == T_OBJ && has_key(opts.o, K(A_cause))) {
        Value c = get(opts, K(A_cause));
        TRY(c);
        obj_define(e, K(A_cause), c, PF_HIDDEN);
    }
    if (type == E_AGGREGATE) {
        Obj *errs = array_new(0);
        Value r = spread_into(errs, ARG(0));
        TRY(r);
        obj_define(e, K(A_errors), V_OBJ(errs), PF_HIDDEN);
    }
    // stack: "Name: message" plus where it was made
    Value name = get(V_OBJ(e), K(A_name));
    TRY(name);
    SB b;
    sb_init(&b);
    Value ns = to_string(name);
    if (IS_EXC(ns)) {
        R.has_exc = false;
        ns = V_STR(intern_c("Error"));
    }
    sb_str(&b, ns.s);
    Prop *m = obj_find(e, K(A_message));
    if (m && m->v.tag == T_STR && m->v.s->len) {
        sb_cstr(&b, ": ");
        sb_str(&b, m->v.s);
    }
    sb_str(&b, stack_trace());
    obj_define(e, K(A_stack), V_STR(sb_done(&b)), PF_HIDDEN);
    return V_OBJ(e);
}

static Value ErrorProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag != T_OBJ) return throw_error(E_TYPE, "Error.prototype.toString called on non-object");
    Value name = get(thisv, K(A_name));
    TRY(name);
    Value msg = get(thisv, K(A_message));
    TRY(msg);
    Value ns = IS_UNDEF(name) ? V_STR(intern_c("Error")) : to_string(name);
    TRY(ns);
    Value ms = IS_UNDEF(msg) ? V_STR(A_empty) : to_string(msg);
    TRY(ms);
    if (!ns.s->len) return ms;
    if (!ms.s->len) return ns;
    SB b;
    sb_init(&b);
    sb_str(&b, ns.s);
    sb_cstr(&b, ": ");
    sb_str(&b, ms.s);
    return V_STR(sb_done(&b));
}

static Value Error_captureStackTrace(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = ARG(0);
    if (o.tag != T_OBJ) return V_UNDEF;
    Value s = call_method(o, K(A_toString), 0, NULL);
    if (IS_EXC(s)) {
        R.has_exc = false;
        return V_UNDEF;
    }
    SB b;
    sb_init(&b);
    if (s.tag == T_STR) sb_str(&b, s.s);
    sb_str(&b, stack_trace());
    obj_define(o.o, K(A_stack), V_STR(sb_done(&b)), PF_HIDDEN);
    return V_UNDEF;
}

// --- Math ---

static uint64_t rng_state;

static double rng_next(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return (x >> 11) * (1.0 / 9007199254740992.0);
}

static Value Math_fn1(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_NUM(x, 0);
    double r;
    switch (self->u.nat.magic) {
    case 0: r = fabs(x); break;
    case 1: r = acos(x); break;
    case 2: r = acosh(x); break;
    case 3: r = asin(x); break;
    case 4: r = asinh(x); break;
    case 5: r = atan(x); break;
    case 6: r = atanh(x); break;
    case 7: r = cbrt(x); break;
    case 8: r = ceil(x); break;
    case 9: r = cos(x); break;
    case 10: r = cosh(x); break;
    case 11: r = exp(x); break;
    case 12: r = expm1(x); break;
    case 13: r = floor(x); break;
    case 14: r = (double)(float)x; break;
    case 15: r = log(x); break;
    case 16: r = log1p(x); break;
    case 17: r = log10(x); break;
    case 18: r = log2(x); break;
    case 19: // round: half up
        if (!isfinite(x) || x == 0) r = x;
        else if (x > 0 && x < 0.5) r = 0;
        else if (x < 0 && x >= -0.5) r = -0.0;
        else r = floor(x + 0.5);
        break;
    case 20: r = x != x ? x : x > 0 ? 1 : x < 0 ? -1 : x; break;
    case 21: r = sin(x); break;
    case 22: r = sinh(x); break;
    case 23: r = sqrt(x); break;
    case 24: r = tan(x); break;
    case 25: r = tanh(x); break;
    case 26: r = trunc(x); break;
    case 27: { // clz32
        uint32_t u = to_uint32(x);
        int n = 0;
        if (!u) n = 32;
        else
            while (!(u & 0x80000000u)) u <<= 1, n++;
        r = n;
        break;
    }
    default: r = NAN;
    }
    return V_NUM(r);
}

static Value Math_fn2(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_NUM(x, 0);
    ARG_NUM(y, 1);
    switch (self->u.nat.magic) {
    case 0: return V_NUM(atan2(x, y));
    case 1: return V_NUM(js_pow(x, y));
    case 2: return V_NUM((int32_t)((uint32_t)to_int32(x) * (uint32_t)to_int32(y)));
    }
    return V_NUM(NAN);
}

static Value Math_minmax(Value thisv, int argc, Value *argv, Obj *self) {
    bool is_max = self->u.nat.magic;
    double r = is_max ? -INFINITY : INFINITY;
    bool nan = false;
    for (int i = 0; i < argc; i++) {
        bool e = false;
        double d = to_num_d(argv[i], &e);
        if (e) return V_EXC;
        if (d != d) nan = true;
        if (is_max ? (d > r || (d == 0 && r == 0 && !signbit(d))) : (d < r || (d == 0 && r == 0 && signbit(d)))) r = d;
    }
    return V_NUM(nan ? NAN : r);
}

static Value Math_hypot(Value thisv, int argc, Value *argv, Obj *self) {
    double s = 0;
    bool inf = false, nan = false;
    for (int i = 0; i < argc; i++) {
        bool e = false;
        double d = to_num_d(argv[i], &e);
        if (e) return V_EXC;
        if (isinf(d)) inf = true;
        else if (d != d) nan = true;
        else s += d * d;
    }
    if (inf) return V_NUM(INFINITY);
    if (nan) return V_NUM(NAN);
    return V_NUM(sqrt(s));
}

static Value Math_random(Value thisv, int argc, Value *argv, Obj *self) { return V_NUM(rng_next()); }

// --- setup ---

static const char *const math1[] = {"abs", "acos", "acosh", "asin", "asinh", "atan", "atanh", "cbrt", "ceil",
                                     "cos", "cosh", "exp", "expm1", "floor", "fround", "log", "log1p", "log10",
                                     "log2", "round", "sign", "sin", "sinh", "sqrt", "tan", "tanh", "trunc", "clz32"};

static Obj *make_proto(Obj *parent, int cls) { return obj_new(parent, cls); }

static void init_core(void) {
    R.ObjectProto = obj_new(NULL, CLS_OBJECT);
    R.FunctionProto = obj_new(R.ObjectProto, CLS_NATIVE);
    R.FunctionProto->u.nat.fn = FunctionProto_empty;
    R.global = obj_new(R.ObjectProto, CLS_OBJECT);
    R.ArrayProto = obj_new(R.ObjectProto, CLS_ARRAY);
    R.StringProto = obj_new(R.ObjectProto, CLS_STRING);
    R.StringProto->u.prim = V_STR(A_empty);
    R.NumberProto = obj_new(R.ObjectProto, CLS_NUMBER);
    R.NumberProto->u.prim = V_NUM(0);
    R.BooleanProto = obj_new(R.ObjectProto, CLS_BOOLEAN);
    R.BooleanProto->u.prim = V_FALSE;
    R.SymbolProto = obj_new(R.ObjectProto, CLS_OBJECT);
    R.symregistry = obj_new(NULL, CLS_OBJECT);
    R.retsig = obj_new(NULL, CLS_OBJECT);
    obj_add(R.FunctionProto, K(A_length), PF_CONF)->v = V_NUM(0);
    obj_add(R.FunctionProto, K(A_name), PF_CONF)->v = V_STR(A_empty);

    R.sym_iterator = sym_new(intern_c("Symbol.iterator"));
    R.sym_asyncIterator = sym_new(intern_c("Symbol.asyncIterator"));
    R.sym_hasInstance = sym_new(intern_c("Symbol.hasInstance"));
    R.sym_toStringTag = sym_new(intern_c("Symbol.toStringTag"));
    R.sym_toPrimitive = sym_new(intern_c("Symbol.toPrimitive"));
    R.sym_species = sym_new(intern_c("Symbol.species"));
    R.sym_isConcatSpreadable = sym_new(intern_c("Symbol.isConcatSpreadable"));

    Obj *g = R.global;
    defv(g, "globalThis", V_OBJ(g));
    defconst(g, "NaN", V_NUM(NAN));
    defconst(g, "Infinity", V_NUM(INFINITY));
    defconst(g, "undefined", V_UNDEF);

    // Object
    R.Object = defctor("Object", Object_ctor, 1, R.ObjectProto, 0);
    Obj *O = R.Object;
    defn_m(O, "keys", Object_keys, 1, 0);
    defn_m(O, "values", Object_keys, 1, 1);
    defn_m(O, "entries", Object_keys, 1, 2);
    defn(O, "assign", Object_assign, 2);
    defn(O, "create", Object_create, 2);
    defn(O, "getPrototypeOf", Object_getPrototypeOf, 1);
    defn(O, "setPrototypeOf", Object_setPrototypeOf, 2);
    defn_m(O, "freeze", Object_freeze, 1, 0);
    defn_m(O, "seal", Object_freeze, 1, 1);
    defn_m(O, "preventExtensions", Object_freeze, 1, 2);
    defn_m(O, "isFrozen", Object_isFrozen, 1, 0);
    defn_m(O, "isSealed", Object_isFrozen, 1, 1);
    defn_m(O, "isExtensible", Object_isFrozen, 1, 2);
    defn(O, "getOwnPropertyDescriptor", Object_getOwnPropertyDescriptor, 2);
    defn(O, "getOwnPropertyDescriptors", Object_getOwnPropertyDescriptors, 1);
    defn(O, "defineProperty", Object_defineProperty, 3);
    defn(O, "defineProperties", Object_defineProperties, 2);
    defn_m(O, "getOwnPropertyNames", Object_getOwnPropertyNames, 1, 0);
    defn_m(O, "getOwnPropertySymbols", Object_getOwnPropertyNames, 1, 1);
    defn(O, "fromEntries", Object_fromEntries, 1);
    defn(O, "is", Object_is, 2);
    defn(O, "hasOwn", Object_hasOwn, 2);
    defn_m(O, "groupBy", Object_groupBy, 2, 0);
    Obj *OP = R.ObjectProto;
    defn(OP, "hasOwnProperty", ObjectProto_hasOwnProperty, 1);
    defn(OP, "isPrototypeOf", ObjectProto_isPrototypeOf, 1);
    defn(OP, "propertyIsEnumerable", ObjectProto_propertyIsEnumerable, 1);
    defn(OP, "toString", ObjectProto_toString, 0);
    defn(OP, "toLocaleString", ObjectProto_toLocaleString, 0);
    defn(OP, "valueOf", ObjectProto_valueOf, 0);
    obj_define_accessor(OP, K(A___proto__), V_OBJ(native_new("get __proto__", ObjectProto_proto_get, 0, 0)),
                        V_OBJ(native_new("set __proto__", ObjectProto_proto_set, 1, 0)), PF_CONF);

    // Function
    R.Function = defctor("Function", Function_ctor, 1, R.FunctionProto, 0);
    Obj *FP = R.FunctionProto;
    defn(FP, "call", FunctionProto_call, 1);
    defn(FP, "apply", FunctionProto_apply, 2);
    defn(FP, "bind", FunctionProto_bind, 1);
    defn(FP, "toString", FunctionProto_toString, 0);
    defn_sym(FP, R.sym_hasInstance, "[Symbol.hasInstance]", FunctionProto_hasInstance, 1, 0x5151);

    // Symbol
    Obj *Sy = defctor("Symbol", Symbol_ctor, 0, R.SymbolProto, 0);
    defn(Sy, "for", Symbol_for, 1);
    defn(Sy, "keyFor", Symbol_keyFor, 1);
    defconst(Sy, "iterator", V_SYM(R.sym_iterator));
    defconst(Sy, "asyncIterator", V_SYM(R.sym_asyncIterator));
    defconst(Sy, "hasInstance", V_SYM(R.sym_hasInstance));
    defconst(Sy, "toStringTag", V_SYM(R.sym_toStringTag));
    defconst(Sy, "toPrimitive", V_SYM(R.sym_toPrimitive));
    defconst(Sy, "species", V_SYM(R.sym_species));
    defconst(Sy, "isConcatSpreadable", V_SYM(R.sym_isConcatSpreadable));
    defn(R.SymbolProto, "toString", SymbolProto_toString, 0);
    defn(R.SymbolProto, "valueOf", SymbolProto_valueOf, 0);
    def_getter(R.SymbolProto, "description", SymbolProto_description, 0);
    obj_define(R.SymbolProto, &R.sym_toStringTag->h, V_STR(intern_c("Symbol")), PF_CONF);

    // Boolean
    defctor("Boolean", Boolean_ctor, 1, R.BooleanProto, 0);
    defn(R.BooleanProto, "toString", BooleanProto_toString, 0);
    defn(R.BooleanProto, "valueOf", BooleanProto_valueOf, 0);

    // Number
    Obj *N = defctor("Number", Number_ctor, 1, R.NumberProto, 0);
    defn_m(N, "isInteger", Number_is, 1, 0);
    defn_m(N, "isSafeInteger", Number_is, 1, 1);
    defn_m(N, "isFinite", Number_is, 1, 2);
    defn_m(N, "isNaN", Number_is, 1, 3);
    defconst(N, "MAX_SAFE_INTEGER", V_NUM(9007199254740991.0));
    defconst(N, "MIN_SAFE_INTEGER", V_NUM(-9007199254740991.0));
    defconst(N, "EPSILON", V_NUM(2.220446049250313e-16));
    defconst(N, "MAX_VALUE", V_NUM(1.7976931348623157e308));
    defconst(N, "MIN_VALUE", V_NUM(5e-324));
    defconst(N, "POSITIVE_INFINITY", V_NUM(INFINITY));
    defconst(N, "NEGATIVE_INFINITY", V_NUM(-INFINITY));
    defconst(N, "NaN", V_NUM(NAN));
    Obj *NP = R.NumberProto;
    defn(NP, "toString", NumberProto_toString, 1);
    defn(NP, "toLocaleString", NumberProto_toLocaleString, 0);
    defn(NP, "toFixed", NumberProto_toFixed, 1);
    defn(NP, "toPrecision", NumberProto_toPrecision, 1);
    defn(NP, "toExponential", NumberProto_toExponential, 1);
    defn(NP, "valueOf", NumberProto_valueOf, 0);

    Obj *pf = defn(g, "parseFloat", g_parseFloat, 1);
    Obj *pi = defn(g, "parseInt", g_parseInt, 2);
    defv(N, "parseFloat", V_OBJ(pf));
    defv(N, "parseInt", V_OBJ(pi));
    defn_m(g, "isNaN", g_isNaN, 1, 0);
    defn_m(g, "isFinite", g_isNaN, 1, 1);
    defn_m(g, "encodeURIComponent", g_encodeURI, 1, 1);
    defn_m(g, "encodeURI", g_encodeURI, 1, 0);
    defn_m(g, "decodeURIComponent", g_decodeURI, 1, 1);
    defn_m(g, "decodeURI", g_decodeURI, 1, 0);

    // Errors
    R.ErrorProto = obj_new(R.ObjectProto, CLS_OBJECT);
    for (int i = 0; i < 8; i++) {
        Obj *p = i == 0 ? R.ErrorProto : obj_new(R.ErrorProto, CLS_OBJECT);
        R.errprotos[i] = p;
        Obj *c = defctor(error_names[i], Error_ctor, i == E_AGGREGATE ? 2 : 1, p, i);
        if (i) c->proto = R.errctors[0];
        R.errctors[i] = c;
        defv(p, "name", V_STR(intern_c(error_names[i])));
        defv(p, "message", V_STR(A_empty));
    }
    defn(R.ErrorProto, "toString", ErrorProto_toString, 0);
    defn(R.errctors[0], "captureStackTrace", Error_captureStackTrace, 1);

    // Math
    Obj *M = obj_plain();
    defv(g, "Math", V_OBJ(M));
    for (int i = 0; i < (int)(sizeof(math1) / sizeof(*math1)); i++) defn_m(M, math1[i], Math_fn1, 1, i);
    defn_m(M, "atan2", Math_fn2, 2, 0);
    defn_m(M, "pow", Math_fn2, 2, 1);
    defn_m(M, "imul", Math_fn2, 2, 2);
    defn_m(M, "max", Math_minmax, 2, 1);
    defn_m(M, "min", Math_minmax, 2, 0);
    defn(M, "hypot", Math_hypot, 2);
    defn(M, "random", Math_random, 0);
    defconst(M, "PI", V_NUM(3.141592653589793));
    defconst(M, "E", V_NUM(2.718281828459045));
    defconst(M, "LN2", V_NUM(0.6931471805599453));
    defconst(M, "LN10", V_NUM(2.302585092994046));
    defconst(M, "LOG2E", V_NUM(1.4426950408889634));
    defconst(M, "LOG10E", V_NUM(0.4342944819032518));
    defconst(M, "SQRT2", V_NUM(1.4142135623730951));
    defconst(M, "SQRT1_2", V_NUM(0.7071067811865476));
    obj_define(M, &R.sym_toStringTag->h, V_STR(intern_c("Math")), PF_CONF);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    rng_state = (uint64_t)ts.tv_nsec * 6364136223846793005ull + (uint64_t)ts.tv_sec + 1442695040888963407ull;
    if (!rng_state) rng_state = 88172645463325252ull;
    (void)make_proto;
}
