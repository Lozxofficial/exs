// Built-ins: Array and its iterators.

static Value this_array_like(Value thisv, uint32_t *len, const char *name) {
    Value o = this_obj(thisv, name);
    TRY(o);
    Value r = get_length(o, len);
    TRY(r);
    return o;
}

static bool is_fast_array(Value o) { return o.tag == T_OBJ && o.o->cls == CLS_ARRAY && o.o->proto == R.ArrayProto; }

static Value Array_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *a = array_new(0);
    if (IS_EMPTY(thisv)) a->proto = nt_proto(R.ArrayProto);
    if (argc == 1 && argv[0].tag == T_NUM) {
        double d = argv[0].n;
        if (d < 0 || d != (uint32_t)d) return throw_error(E_RANGE, "Invalid array length");
        if (d > 100000000) return throw_error(E_RANGE, "Invalid array length");
        array_set_len(a, (uint32_t)d);
        return V_OBJ(a);
    }
    array_reserve(a, argc);
    for (int i = 0; i < argc; i++) a->items[i] = argv[i];
    a->len = argc;
    return V_OBJ(a);
}

static Value Array_isArray(Value thisv, int argc, Value *argv, Obj *self) {
    return V_BOOL(ARG(0).tag == T_OBJ && ARG(0).o->cls == CLS_ARRAY);
}

static Value Array_of(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *a = array_new(argc);
    for (int i = 0; i < argc; i++) a->items[i] = argv[i];
    a->len = argc;
    return V_OBJ(a);
}

static Value Array_from(Value thisv, int argc, Value *argv, Obj *self) {
    Value src = ARG(0), fn = ARG(1), thisArg = ARG(2);
    bool map = !IS_UNDEF(fn);
    if (map && !is_callable(fn)) return throw_error(E_TYPE, "%s is not a function", "mapFn");
    if (IS_NULLISH(src)) return throw_error(E_TYPE, "%s is not iterable", "undefined");
    Obj *a = array_new(0);
    if (is_constructor(thisv) && thisv.o != R.Array) {
        Value r = construct(thisv, 0, NULL, thisv);
        TRY(r);
        if (r.tag == T_OBJ && r.o->cls == CLS_ARRAY) a = r.o;
    }
    Value itf = get(src, &R.sym_iterator->h);
    TRY(itf);
    if (!IS_NULLISH(itf)) {
        Value next;
        Value it = get_iterator_pair(src, &next, false);
        TRY(it);
        for (double i = 0;; i++) {
            bool done;
            Value v = iter_step(it, next, &done);
            TRY(v);
            if (done) break;
            if (map) {
                Value args[2] = {v, V_NUM(i)};
                v = call(fn, thisArg, 2, args);
                if (IS_EXC(v)) {
                    iter_close(it);
                    return v;
                }
            }
            array_push(a, v);
        }
        return V_OBJ(a);
    }
    Value o = to_object(src);
    TRY(o);
    uint32_t len;
    Value r = get_length(o, &len);
    TRY(r);
    for (uint32_t i = 0; i < len; i++) {
        Value v = get_index(o, i);
        TRY(v);
        if (map) {
            Value args[2] = {v, V_NUM(i)};
            v = call(fn, thisArg, 2, args);
            TRY(v);
        }
        array_push(a, v);
    }
    return V_OBJ(a);
}

static Value ArrayProto_push(Value thisv, int argc, Value *argv, Obj *self) {
    if (is_fast_array(thisv) && thisv.o->extensible) {
        Obj *a = thisv.o;
        array_reserve(a, a->len + argc);
        for (int i = 0; i < argc; i++) a->items[a->len++] = argv[i];
        return V_NUM(a->len);
    }
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.push");
    TRY(o);
    if (o.tag == T_OBJ && o.o->frozen) return throw_error(E_TYPE, "Cannot add property %u, object is not extensible", len);
    for (int i = 0; i < argc; i++) {
        Value r = set_index(o, len + i, argv[i]);
        TRY(r);
    }
    Value r = set(o, K(A_length), V_NUM((double)len + argc));
    TRY(r);
    return V_NUM((double)len + argc);
}

static Value ArrayProto_pop(Value thisv, int argc, Value *argv, Obj *self) {
    if (is_fast_array(thisv) && !thisv.o->frozen) {
        Obj *a = thisv.o;
        if (!a->len) return V_UNDEF;
        Value v = a->items[--a->len];
        return IS_EMPTY(v) ? V_UNDEF : v;
    }
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.pop");
    TRY(o);
    if (!len) {
        Value r = set(o, K(A_length), V_NUM(0));
        TRY(r);
        return V_UNDEF;
    }
    Value v = get_index(o, len - 1);
    TRY(v);
    delete_v(o, V_NUM(len - 1));
    Value r = set(o, K(A_length), V_NUM(len - 1));
    TRY(r);
    return v;
}

static Value ArrayProto_shift(Value thisv, int argc, Value *argv, Obj *self) {
    if (is_fast_array(thisv) && !thisv.o->frozen) {
        Obj *a = thisv.o;
        if (!a->len) return V_UNDEF;
        Value v = a->items[0];
        memmove(a->items, a->items + 1, (a->len - 1) * sizeof(Value));
        a->len--;
        return IS_EMPTY(v) ? V_UNDEF : v;
    }
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.shift");
    TRY(o);
    if (!len) return V_UNDEF;
    Value first = get_index(o, 0);
    TRY(first);
    for (uint32_t i = 1; i < len; i++) {
        Value v = get_index(o, i);
        TRY(v);
        Value r = set_index(o, i - 1, v);
        TRY(r);
    }
    delete_v(o, V_NUM(len - 1));
    Value r = set(o, K(A_length), V_NUM(len - 1));
    TRY(r);
    return first;
}

static Value ArrayProto_unshift(Value thisv, int argc, Value *argv, Obj *self) {
    if (is_fast_array(thisv) && !thisv.o->frozen) {
        Obj *a = thisv.o;
        array_reserve(a, a->len + argc);
        memmove(a->items + argc, a->items, a->len * sizeof(Value));
        for (int i = 0; i < argc; i++) a->items[i] = argv[i];
        a->len += argc;
        return V_NUM(a->len);
    }
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.unshift");
    TRY(o);
    for (uint32_t i = len; i > 0; i--) {
        Value v = get_index(o, i - 1);
        TRY(v);
        Value r = set_index(o, i - 1 + argc, v);
        TRY(r);
    }
    for (int i = 0; i < argc; i++) {
        Value r = set_index(o, i, argv[i]);
        TRY(r);
    }
    Value r = set(o, K(A_length), V_NUM((double)len + argc));
    TRY(r);
    return V_NUM((double)len + argc);
}

static double rel_index(double d, uint32_t len) {
    d = to_integer(d);
    if (d < 0) {
        d += len;
        return d < 0 ? 0 : d;
    }
    return d > len ? len : d;
}

static Value ArrayProto_slice(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.slice");
    TRY(o);
    ARG_NUM(s, 0);
    double e = len;
    if (argc > 1 && !IS_UNDEF(argv[1])) {
        ARG_NUM(ee, 1);
        e = ee;
    }
    uint32_t from = (uint32_t)rel_index(s, len), to = (uint32_t)rel_index(e, len);
    Obj *a = array_new(to > from ? to - from : 0);
    if (o.o->cls == CLS_ARRAY || o.o->cls == CLS_ARGUMENTS) {
        for (uint32_t i = from; i < to; i++) a->items[a->len++] = i < o.o->len ? o.o->items[i] : V_EMPTY;
        return V_OBJ(a);
    }
    for (uint32_t i = from; i < to; i++) {
        Value v = has_key(o.o, K(str_from_index(i))) ? get_index(o, i) : V_EMPTY;
        TRY(v);
        a->items[a->len++] = v;
    }
    return V_OBJ(a);
}

static Value ArrayProto_splice(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.splice");
    TRY(o);
    ARG_NUM(s, 0);
    uint32_t start = (uint32_t)rel_index(s, len);
    uint32_t del;
    if (argc == 0) del = 0;
    else if (argc == 1) del = len - start;
    else {
        ARG_NUM(dc, 1);
        dc = to_integer(dc);
        del = dc < 0 ? 0 : dc > len - start ? len - start : (uint32_t)dc;
    }
    uint32_t ins = argc > 2 ? argc - 2 : 0;
    Obj *removed = array_new(del);
    if (is_fast_array(o) && !o.o->frozen) {
        Obj *a = o.o;
        memcpy(removed->items, a->items + start, del * sizeof(Value));
        removed->len = del;
        uint32_t nl = len - del + ins;
        array_reserve(a, nl);
        memmove(a->items + start + ins, a->items + start + del, (len - start - del) * sizeof(Value));
        for (uint32_t i = 0; i < ins; i++) a->items[start + i] = argv[2 + i];
        a->len = nl;
        return V_OBJ(removed);
    }
    for (uint32_t i = 0; i < del; i++) {
        Value v = get_index(o, start + i);
        TRY(v);
        removed->items[removed->len++] = v;
    }
    if (ins < del) {
        for (uint32_t k = start; k < len - del; k++) {
            Value v = get_index(o, k + del);
            TRY(v);
            Value r = set_index(o, k + ins, v);
            TRY(r);
        }
        for (uint32_t k = len; k > len - del + ins; k--) delete_v(o, V_NUM(k - 1));
    } else if (ins > del) {
        for (uint32_t k = len - del; k > start; k--) {
            Value v = get_index(o, k + del - 1);
            TRY(v);
            Value r = set_index(o, k + ins - 1, v);
            TRY(r);
        }
    }
    for (uint32_t i = 0; i < ins; i++) {
        Value r = set_index(o, start + i, argv[2 + i]);
        TRY(r);
    }
    Value r = set(o, K(A_length), V_NUM((double)len - del + ins));
    TRY(r);
    return V_OBJ(removed);
}

static bool is_spreadable(Value v) {
    if (v.tag != T_OBJ) return false;
    Value s = get(v, &R.sym_isConcatSpreadable->h);
    if (!IS_UNDEF(s) && !IS_EXC(s)) return truthy(s);
    return v.o->cls == CLS_ARRAY;
}

static Value ArrayProto_concat(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = this_obj(thisv, "Array.prototype.concat");
    TRY(o);
    Obj *a = array_new(0);
    for (int i = -1; i < argc; i++) {
        Value v = i < 0 ? o : argv[i];
        if (is_spreadable(v)) {
            if (v.o->cls == CLS_ARRAY) {
                array_reserve(a, a->len + v.o->len);
                memcpy(a->items + a->len, v.o->items, v.o->len * sizeof(Value));
                a->len += v.o->len;
            } else {
                uint32_t len;
                Value r = get_length(v, &len);
                TRY(r);
                for (uint32_t j = 0; j < len; j++) {
                    Value x = get_index(v, j);
                    TRY(x);
                    array_push(a, x);
                }
            }
        } else
            array_push(a, v);
    }
    return V_OBJ(a);
}

static Value join_impl(Value o, uint32_t len, Str *sep) {
    SB b;
    sb_init(&b);
    for (uint32_t i = 0; i < len; i++) {
        if (i && sep->len) sb_str(&b, sep);
        Value v = get_index(o, i);
        if (IS_EXC(v)) {
            sb_free(&b);
            return v;
        }
        if (IS_NULLISH(v)) continue;
        Value s = to_string(v);
        if (IS_EXC(s)) {
            sb_free(&b);
            return s;
        }
        sb_str(&b, s.s);
    }
    return V_STR(sb_done(&b));
}

// arrays being joined, so that cycles print as ""
static Obj *joining[256];
static int njoining;

static Value ArrayProto_join(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.join");
    TRY(o);
    Str *sep = intern_c(",");
    if (argc && !IS_UNDEF(argv[0])) {
        ARG_STR(s, 0);
        sep = s;
    }
    for (int i = 0; i < njoining; i++)
        if (joining[i] == o.o) return V_STR(A_empty);
    if (njoining < 256) joining[njoining++] = o.o;
    Value r = join_impl(o, len, sep);
    njoining--;
    return r;
}

static Value ArrayProto_toString(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = this_obj(thisv, "Array.prototype.toString");
    TRY(o);
    Value j = get(o, K(A_join));
    TRY(j);
    if (!is_callable(j)) return ObjectProto_toString(thisv, 0, NULL, self);
    return call(j, o, 0, NULL);
}

static Value ArrayProto_reverse(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.reverse");
    TRY(o);
    if (o.o->cls == CLS_ARRAY && !o.o->frozen) {
        Obj *a = o.o;
        for (uint32_t i = 0, j = a->len ? a->len - 1 : 0; i < j; i++, j--) {
            Value t = a->items[i];
            a->items[i] = a->items[j];
            a->items[j] = t;
        }
        return o;
    }
    for (uint32_t i = 0, j = len ? len - 1 : 0; i < j; i++, j--) {
        Value x = get_index(o, i), y = get_index(o, j);
        TRY(x);
        TRY(y);
        Value r = set_index(o, i, y);
        TRY(r);
        r = set_index(o, j, x);
        TRY(r);
    }
    return o;
}

static Value ArrayProto_indexOf(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.indexOf");
    TRY(o);
    int mode = self->u.nat.magic; // 0 indexOf, 1 lastIndexOf, 2 includes
    Value x = ARG(0);
    if (!len) return mode == 2 ? V_FALSE : V_NUM(-1);
    if (mode == 1) {
        double from = len - 1.0;
        if (argc > 1) {
            ARG_NUM(f, 1);
            f = to_integer(f);
            from = f < 0 ? len + f : (f > len - 1.0 ? len - 1.0 : f);
        }
        for (double i = from; i >= 0; i--) {
            Value v = get_index(o, (uint32_t)i);
            TRY(v);
            if (strict_equals(v, x) && has_key(o.o, K(str_from_index((uint32_t)i)))) return V_NUM(i);
        }
        return V_NUM(-1);
    }
    double from = 0;
    if (argc > 1) {
        ARG_NUM(f, 1);
        f = to_integer(f);
        from = f < 0 ? (len + f < 0 ? 0 : len + f) : f;
    }
    for (double i = from; i < len; i++) {
        uint32_t k = (uint32_t)i;
        Value v;
        if (o.o->cls == CLS_ARRAY) v = k < o.o->len ? o.o->items[k] : V_EMPTY;
        else {
            v = get_index(o, k);
            TRY(v);
        }
        if (mode == 2) {
            if (IS_EMPTY(v)) v = V_UNDEF;
            if (same_value_zero(v, x)) return V_TRUE;
        } else if (!IS_EMPTY(v) && strict_equals(v, x))
            return V_NUM(i);
    }
    return mode == 2 ? V_FALSE : V_NUM(-1);
}

// forEach map filter some every find findIndex findLast findLastIndex
enum { AF_FOREACH, AF_MAP, AF_FILTER, AF_SOME, AF_EVERY, AF_FIND, AF_FINDINDEX, AF_FINDLAST, AF_FINDLASTINDEX, AF_FLATMAP };

static Value flat_into(Obj *dst, Value src, double depth);

static Value ArrayProto_iterate(Value thisv, int argc, Value *argv, Obj *self) {
    static const char *const names[] = {"forEach", "map", "filter", "some", "every", "find", "findIndex", "findLast", "findLastIndex", "flatMap"};
    int mode = self->u.nat.magic;
    uint32_t len;
    Value o = this_array_like(thisv, &len, names[mode]);
    TRY(o);
    Value fn = ARG(0), t = ARG(1);
    if (!is_callable(fn)) {
        Str *d = to_display(fn);
        char *s = str_utf8(d, NULL);
        Value e = throw_error(E_TYPE, "%s is not a function", fn.tag == T_OBJ ? "object" : s);
        free(s);
        return e;
    }
    Obj *res = mode == AF_MAP ? array_new(len) : (mode == AF_FILTER || mode == AF_FLATMAP) ? array_new(0) : NULL;
    if (mode == AF_MAP) {
        for (uint32_t i = 0; i < len; i++) res->items[i] = V_EMPTY;
        res->len = len;
    }
    bool rev = mode == AF_FINDLAST || mode == AF_FINDLASTINDEX;
    bool skip_holes = mode != AF_FIND && mode != AF_FINDINDEX && !rev;
    for (uint32_t n = 0; n < len; n++) {
        uint32_t i = rev ? len - 1 - n : n;
        Value v;
        if (o.o->cls == CLS_ARRAY) {
            if (i >= o.o->len) {
                if (skip_holes) continue;
                v = V_UNDEF;
            } else {
                v = o.o->items[i];
                if (IS_EMPTY(v)) {
                    if (skip_holes && !has_key(o.o, K(str_from_index(i)))) continue;
                    v = get_index(o, i);
                    TRY(v);
                }
            }
        } else {
            if (skip_holes && !has_key(o.o, K(str_from_index(i)))) continue;
            v = get_index(o, i);
            TRY(v);
        }
        Value args[3] = {v, V_NUM(i), o};
        Value r = call(fn, t, 3, args);
        TRY(r);
        switch (mode) {
        case AF_MAP: res->items[i] = r; break;
        case AF_FILTER: if (truthy(r)) array_push(res, v); break;
        case AF_SOME: if (truthy(r)) return V_TRUE; break;
        case AF_EVERY: if (!truthy(r)) return V_FALSE; break;
        case AF_FIND: case AF_FINDLAST: if (truthy(r)) return v; break;
        case AF_FINDINDEX: case AF_FINDLASTINDEX: if (truthy(r)) return V_NUM(i); break;
        case AF_FLATMAP: {
            Value x = flat_into(res, r, 1);
            TRY(x);
            break;
        }
        }
    }
    switch (mode) {
    case AF_MAP: case AF_FILTER: case AF_FLATMAP: return V_OBJ(res);
    case AF_SOME: return V_FALSE;
    case AF_EVERY: return V_TRUE;
    case AF_FINDINDEX: case AF_FINDLASTINDEX: return V_NUM(-1);
    default: return V_UNDEF;
    }
}

static Value ArrayProto_reduce(Value thisv, int argc, Value *argv, Obj *self) {
    bool right = self->u.nat.magic;
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.reduce");
    TRY(o);
    Value fn = ARG(0);
    if (!is_callable(fn)) return throw_error(E_TYPE, "%s is not a function", "callback");
    uint32_t k = 0;
    Value acc;
    if (argc > 1) acc = argv[1];
    else {
        bool found = false;
        for (; k < len; k++) {
            uint32_t i = right ? len - 1 - k : k;
            if (has_key(o.o, K(str_from_index(i)))) {
                acc = get_index(o, i);
                TRY(acc);
                found = true;
                k++;
                break;
            }
        }
        if (!found) return throw_error(E_TYPE, "Reduce of empty array with no initial value");
    }
    for (; k < len; k++) {
        uint32_t i = right ? len - 1 - k : k;
        Value v;
        if (o.o->cls == CLS_ARRAY && i < o.o->len && !IS_EMPTY(o.o->items[i])) v = o.o->items[i];
        else {
            if (!has_key(o.o, K(str_from_index(i)))) continue;
            v = get_index(o, i);
            TRY(v);
        }
        Value args[4] = {acc, v, V_NUM(i), o};
        acc = call(fn, V_UNDEF, 4, args);
        TRY(acc);
    }
    return acc;
}

static Value flat_into(Obj *dst, Value src, double depth) {
    if (src.tag != T_OBJ || src.o->cls != CLS_ARRAY || depth < 0) {
        array_push(dst, src);
        return V_UNDEF;
    }
    if (depth < 1) {
        array_push(dst, src);
        return V_UNDEF;
    }
    Obj *a = src.o;
    for (uint32_t i = 0; i < a->len; i++) {
        Value v = a->items[i];
        if (IS_EMPTY(v)) continue;
        if (v.tag == T_OBJ && v.o->cls == CLS_ARRAY && depth >= 1) {
            Value r = flat_into(dst, v, depth - 1);
            TRY(r);
        } else
            array_push(dst, v);
    }
    return V_UNDEF;
}

static Value ArrayProto_flat(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = this_obj(thisv, "Array.prototype.flat");
    TRY(o);
    double depth = 1;
    if (argc && !IS_UNDEF(argv[0])) {
        ARG_NUM(d, 0);
        depth = to_integer(d);
    }
    Obj *res = array_new(0);
    if (o.o->cls != CLS_ARRAY) return V_OBJ(res);
    Value r = flat_into(res, o, depth + 1);
    TRY(r);
    // flat_into on the array itself adds one level
    return V_OBJ(res);
}

static Value ArrayProto_fill(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.fill");
    TRY(o);
    ARG_NUM(s, 1);
    double e = len;
    if (argc > 2 && !IS_UNDEF(argv[2])) {
        ARG_NUM(ee, 2);
        e = ee;
    }
    uint32_t from = (uint32_t)rel_index(s, len), to = (uint32_t)rel_index(e, len);
    if (o.o->frozen) return throw_error(E_TYPE, "Cannot assign to read only property '0' of object");
    for (uint32_t i = from; i < to; i++) {
        Value r = set_index(o, i, ARG(0));
        TRY(r);
    }
    return o;
}

static Value ArrayProto_copyWithin(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.copyWithin");
    TRY(o);
    ARG_NUM(t, 0);
    ARG_NUM(s, 1);
    double e = len;
    if (argc > 2 && !IS_UNDEF(argv[2])) {
        ARG_NUM(ee, 2);
        e = ee;
    }
    uint32_t to = (uint32_t)rel_index(t, len), from = (uint32_t)rel_index(s, len), end = (uint32_t)rel_index(e, len);
    int64_t count = (int64_t)end - from;
    if ((int64_t)len - to < count) count = len - to;
    if (count <= 0) return o;
    Value *tmp = xmalloc(count * sizeof(Value));
    for (int64_t i = 0; i < count; i++) tmp[i] = get_index(o, from + i);
    for (int64_t i = 0; i < count; i++) set_index(o, to + i, tmp[i]);
    free(tmp);
    return o;
}

static Value ArrayProto_at(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.at");
    TRY(o);
    ARG_NUM(d, 0);
    d = to_integer(d);
    if (d < 0) d += len;
    if (d < 0 || d >= len) return V_UNDEF;
    return get_index(o, (uint32_t)d);
}

// --- sort ---

static Value sort_cmp_fn;
static bool sort_failed;

static int sort_compare(Value a, Value b) {
    if (sort_failed) return 0;
    if (IS_UNDEF(a)) return IS_UNDEF(b) ? 0 : 1;
    if (IS_UNDEF(b)) return -1;
    if (!IS_UNDEF(sort_cmp_fn)) {
        Value args[2] = {a, b};
        Value r = call(sort_cmp_fn, V_UNDEF, 2, args);
        if (IS_EXC(r)) {
            sort_failed = true;
            return 0;
        }
        bool e = false;
        double d = to_num_d(r, &e);
        if (e) {
            sort_failed = true;
            return 0;
        }
        return d < 0 ? -1 : d > 0 ? 1 : 0;
    }
    if (a.tag == T_NUM && b.tag == T_NUM && a.n == (int32_t)a.n && b.n == (int32_t)b.n && a.n >= 0 && b.n >= 0) {
        // compare as strings without making them
        char x[16], y[16];
        snprintf(x, sizeof(x), "%d", (int)a.n);
        snprintf(y, sizeof(y), "%d", (int)b.n);
        return strcmp(x, y);
    }
    Value x = to_string(a), y = to_string(b);
    if (IS_EXC(x) || IS_EXC(y)) {
        sort_failed = true;
        return 0;
    }
    return str_cmp(x.s, y.s);
}

static void merge_sort(Value *a, Value *tmp, uint32_t n) {
    if (n < 2) return;
    if (n <= 8) { // insertion sort
        for (uint32_t i = 1; i < n; i++) {
            Value v = a[i];
            uint32_t j = i;
            while (j > 0 && sort_compare(a[j - 1], v) > 0) {
                a[j] = a[j - 1];
                j--;
            }
            a[j] = v;
        }
        return;
    }
    uint32_t m = n / 2;
    merge_sort(a, tmp, m);
    merge_sort(a + m, tmp, n - m);
    if (sort_compare(a[m - 1], a[m]) <= 0) return;
    memcpy(tmp, a, m * sizeof(Value));
    uint32_t i = 0, j = m, k = 0;
    while (i < m && j < n) {
        if (sort_compare(a[j], tmp[i]) < 0) a[k++] = a[j++];
        else a[k++] = tmp[i++];
    }
    while (i < m) a[k++] = tmp[i++];
}

static Value sort_values(Obj *work, Value cmp) {
    Obj *tmp = array_new(work->len);
    Value save = sort_cmp_fn;
    bool save_failed = sort_failed;
    sort_cmp_fn = cmp;
    sort_failed = false;
    merge_sort(work->items, tmp->items, work->len);
    bool failed = sort_failed;
    sort_cmp_fn = save;
    sort_failed = save_failed;
    return failed ? V_EXC : V_UNDEF;
}

static Value ArrayProto_sort(Value thisv, int argc, Value *argv, Obj *self) {
    Value cmp = ARG(0);
    if (!IS_UNDEF(cmp) && !is_callable(cmp))
        return throw_error(E_TYPE, "The comparison function must be either a function or undefined");
    bool copy = self->u.nat.magic == 1;
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.sort");
    TRY(o);
    Obj *work = array_new(len);
    uint32_t holes = 0; (void)holes;
    for (uint32_t i = 0; i < len; i++) {
        Value v;
        if (o.o->cls == CLS_ARRAY && i < o.o->len) v = o.o->items[i];
        else {
            v = has_key(o.o, K(str_from_index(i))) ? get_index(o, i) : V_EMPTY;
            TRY(v);
        }
        if (IS_EMPTY(v)) {
            if (copy) v = V_UNDEF;
            else {
                holes++;
                continue;
            }
        }
        work->items[work->len++] = v;
    }
    Value r = sort_values(work, cmp);
    TRY(r);
    if (copy) return V_OBJ(work);
    for (uint32_t i = 0; i < work->len; i++) {
        r = set_index(o, i, work->items[i]);
        TRY(r);
    }
    for (uint32_t i = work->len; i < len; i++) delete_v(o, V_NUM(i));
    return o;
}

static Value ArrayProto_toReversed(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.toReversed");
    TRY(o);
    Obj *a = array_new(len);
    for (uint32_t i = 0; i < len; i++) {
        Value v = get_index(o, len - 1 - i);
        TRY(v);
        a->items[i] = v;
    }
    a->len = len;
    return V_OBJ(a);
}

static Value ArrayProto_with(Value thisv, int argc, Value *argv, Obj *self) {
    uint32_t len;
    Value o = this_array_like(thisv, &len, "Array.prototype.with");
    TRY(o);
    ARG_NUM(d, 0);
    d = to_integer(d);
    if (d < 0) d += len;
    if (d < 0 || d >= len) return throw_error(E_RANGE, "Invalid index : %g", d);
    Obj *a = array_new(len);
    for (uint32_t i = 0; i < len; i++) {
        Value v = i == (uint32_t)d ? ARG(1) : get_index(o, i);
        TRY(v);
        a->items[i] = v;
    }
    a->len = len;
    return V_OBJ(a);
}

static Value ArrayProto_toSpliced(Value thisv, int argc, Value *argv, Obj *self) {
    Value copy = ArrayProto_slice(thisv, 0, NULL, self);
    TRY(copy);
    for (uint32_t i = 0; i < copy.o->len; i++)
        if (IS_EMPTY(copy.o->items[i])) copy.o->items[i] = V_UNDEF;
    Value r = ArrayProto_splice(copy, argc, argv, self);
    TRY(r);
    return copy;
}

static Value ArrayProto_iter(Value thisv, int argc, Value *argv, Obj *self) {
    Value o = this_obj(thisv, "Array.prototype.values");
    TRY(o);
    return V_OBJ(iter_new(R.ArrayIterProto, o, self->u.nat.magic));
}

// %ArrayIteratorPrototype%.next and friends (all built-in iterators)
static Value Iter_next(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag != T_OBJ || thisv.o->cls != CLS_ITER) return throw_error(E_TYPE, "next method called on incompatible receiver");
    Value v;
    if (!native_iter_step(thisv.o, &v)) return make_iter_result(V_UNDEF, true);
    TRY(v);
    return make_iter_result(v, false);
}

static Value Iter_self(Value thisv, int argc, Value *argv, Obj *self) { return thisv; }

static void init_array(void) {
    R.Array = defctor("Array", Array_ctor, 1, R.ArrayProto, 0);
    Obj *A = R.Array, *AP = R.ArrayProto;
    defn(A, "isArray", Array_isArray, 1);
    defn(A, "of", Array_of, 0);
    defn(A, "from", Array_from, 1);
    defn(AP, "push", ArrayProto_push, 1);
    defn(AP, "pop", ArrayProto_pop, 0);
    defn(AP, "shift", ArrayProto_shift, 0);
    defn(AP, "unshift", ArrayProto_unshift, 1);
    defn(AP, "slice", ArrayProto_slice, 2);
    defn(AP, "splice", ArrayProto_splice, 2);
    defn(AP, "concat", ArrayProto_concat, 1);
    defn(AP, "join", ArrayProto_join, 1);
    defn(AP, "toString", ArrayProto_toString, 0);
    defn(AP, "toLocaleString", ArrayProto_toString, 0);
    defn(AP, "reverse", ArrayProto_reverse, 0);
    defn_m(AP, "indexOf", ArrayProto_indexOf, 1, 0);
    defn_m(AP, "lastIndexOf", ArrayProto_indexOf, 1, 1);
    defn_m(AP, "includes", ArrayProto_indexOf, 1, 2);
    static const char *const it[] = {"forEach", "map", "filter", "some", "every", "find", "findIndex", "findLast", "findLastIndex", "flatMap"};
    for (int i = 0; i < 10; i++) defn_m(AP, it[i], ArrayProto_iterate, 1, i);
    defn_m(AP, "reduce", ArrayProto_reduce, 1, 0);
    defn_m(AP, "reduceRight", ArrayProto_reduce, 1, 1);
    defn(AP, "flat", ArrayProto_flat, 0);
    defn(AP, "fill", ArrayProto_fill, 1);
    defn(AP, "copyWithin", ArrayProto_copyWithin, 2);
    defn(AP, "at", ArrayProto_at, 1);
    defn_m(AP, "sort", ArrayProto_sort, 1, 0);
    defn_m(AP, "toSorted", ArrayProto_sort, 1, 1);
    defn(AP, "toReversed", ArrayProto_toReversed, 0);
    defn(AP, "toSpliced", ArrayProto_toSpliced, 2);
    defn(AP, "with", ArrayProto_with, 2);
    R.array_values = defn_m(AP, "values", ArrayProto_iter, 0, ITER_ARRAY_VALUES);
    defn_m(AP, "keys", ArrayProto_iter, 0, ITER_ARRAY_KEYS);
    defn_m(AP, "entries", ArrayProto_iter, 0, ITER_ARRAY_ENTRIES);
    obj_define(AP, &R.sym_iterator->h, V_OBJ(R.array_values), PF_HIDDEN);

    R.IteratorProto = obj_plain();
    defn_sym(R.IteratorProto, R.sym_iterator, "[Symbol.iterator]", Iter_self, 0, 0);
    const char *tags[] = {"Array Iterator", "String Iterator", "Map Iterator", "Set Iterator", "RegExp String Iterator"};
    Obj **protos[] = {&R.ArrayIterProto, &R.StringIterProto, &R.MapIterProto, &R.SetIterProto, &R.RegExpIterProto};
    for (int i = 0; i < 5; i++) {
        *protos[i] = obj_new(R.IteratorProto, CLS_OBJECT);
        defn_m(*protos[i], "next", Iter_next, 0, 0x7777);
        obj_define(*protos[i], &R.sym_toStringTag->h, V_STR(intern_c(tags[i])), PF_CONF);
    }
    Obj *Iterator = defctor("Iterator", Iter_self, 0, R.IteratorProto, 0);
    (void)Iterator;
}
