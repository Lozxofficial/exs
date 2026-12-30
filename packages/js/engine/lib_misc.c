// Built-ins: Promise, Map, Set, WeakMap, WeakSet, WeakRef, generators,
// Date, timers, console, process and the small node-style modules.

#include <dirent.h>
#include <sys/stat.h>

// --- Promise ---

static Value this_promise(Value thisv, const char *m) {
    if (thisv.tag != T_OBJ || thisv.o->cls != CLS_PROMISE)
        return throw_error(E_TYPE, "Method Promise.prototype.%s called on incompatible receiver", m);
    return thisv;
}

static Value Promise_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    if (!IS_EMPTY(thisv)) return throw_error(E_TYPE, "Promise constructor cannot be invoked without 'new'");
    Value ex = ARG(0);
    if (!is_callable(ex)) {
        char *s = str_utf8(to_display(ex), NULL);
        Value e = throw_error(E_TYPE, "Promise resolver %s is not a function", s);
        free(s);
        return e;
    }
    Obj *p = promise_new_proto(nt_proto(R.PromiseProto));
    Value res, rej;
    make_resolving(p, &res, &rej);
    Value args[2] = {res, rej};
    Value r = call(ex, V_UNDEF, 2, args);
    if (IS_EXC(r)) {
        R.has_exc = false;
        Value e = R.exc;
        call(rej, V_UNDEF, 1, &e);
    }
    return V_OBJ(p);
}

static Value PromiseProto_then(Value thisv, int argc, Value *argv, Obj *self) {
    Value p = this_promise(thisv, "then");
    TRY(p);
    Obj *child = promise_new();
    promise_then(p.o, is_callable(ARG(0)) ? argv[0] : V_UNDEF, is_callable(ARG(1)) ? argv[1] : V_UNDEF, child);
    return V_OBJ(child);
}

static Value PromiseProto_catch(Value thisv, int argc, Value *argv, Obj *self) {
    Value args[2] = {V_UNDEF, ARG(0)};
    return call_method(thisv, K(A_then), 2, args);
}

static Value finally_thunk(Value thisv, int argc, Value *argv, Obj *self) {
    if (self->u.nat.magic) return throw_value(self->u.nat.data[0]);
    return self->u.nat.data[0];
}

static Value finally_reaction(Value thisv, int argc, Value *argv, Obj *self) {
    Value f = self->u.nat.data[0];
    Value r = call(f, V_UNDEF, 0, NULL);
    TRY(r);
    Value p = promise_resolved(r);
    TRY(p);
    Obj *thunk = native_new("", finally_thunk, 0, self->u.nat.magic);
    thunk->u.nat.data[0] = ARG(0);
    Obj *child = promise_new();
    promise_then(p.o, V_OBJ(thunk), V_UNDEF, child);
    return V_OBJ(child);
}

static Value PromiseProto_finally(Value thisv, int argc, Value *argv, Obj *self) {
    Value f = ARG(0);
    if (!is_callable(f)) {
        Value args[2] = {f, f};
        return call_method(thisv, K(A_then), 2, args);
    }
    Obj *a = native_new("", finally_reaction, 1, 0);
    a->u.nat.data[0] = f;
    Obj *b = native_new("", finally_reaction, 1, 1);
    b->u.nat.data[0] = f;
    Value args[2] = {V_OBJ(a), V_OBJ(b)};
    return call_method(thisv, K(A_then), 2, args);
}

static Value Promise_resolve(Value thisv, int argc, Value *argv, Obj *self) {
    if (self->u.nat.magic) {
        Obj *p = promise_new();
        promise_reject(p, ARG(0));
        return V_OBJ(p);
    }
    return promise_resolved(ARG(0));
}

static Value Promise_withResolvers(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *p = promise_new();
    Value res, rej;
    make_resolving(p, &res, &rej);
    Obj *o = obj_plain();
    obj_define(o, key_c("promise"), V_OBJ(p), PF_DEFAULT);
    obj_define(o, key_c("resolve"), res, PF_DEFAULT);
    obj_define(o, key_c("reject"), rej, PF_DEFAULT);
    return V_OBJ(o);
}

// The state of all/allSettled/any: [values, remaining, result promise]
enum { COMB_ALL, COMB_SETTLED_OK, COMB_SETTLED_ERR, COMB_ANY };

static void comb_done(Obj *st, int kind) {
    st->items[1].n -= 1;
    if (st->items[1].n > 0) return;
    Obj *res = st->items[2].o;
    if (kind == COMB_ANY) {
        Obj *e = make_error(E_AGGREGATE, str_c("All promises were rejected"));
        obj_define(e, K(A_errors), st->items[0], PF_HIDDEN);
        promise_reject(res, V_OBJ(e));
    } else
        promise_resolve(res, st->items[0]);
}

static Value comb_element(Value thisv, int argc, Value *argv, Obj *self) {
    if (IS_UNDEF(self->u.nat.data[1])) return V_UNDEF;
    Obj *st = self->u.nat.data[0].o;
    uint32_t i = (uint32_t)self->u.nat.data[1].n;
    self->u.nat.data[1] = V_UNDEF;
    int kind = self->u.nat.magic;
    Value v = ARG(0);
    Obj *values = st->items[0].o;
    if (kind == COMB_SETTLED_OK || kind == COMB_SETTLED_ERR) {
        Obj *o = obj_plain();
        obj_define(o, K(A_status), V_STR(kind == COMB_SETTLED_OK ? A_fulfilled : A_rejected), PF_DEFAULT);
        obj_define(o, K(kind == COMB_SETTLED_OK ? A_value : A_reason), v, PF_DEFAULT);
        v = V_OBJ(o);
    }
    values->items[i] = v;
    comb_done(st, kind);
    return V_UNDEF;
}

static Value Promise_combinator(Value thisv, int argc, Value *argv, Obj *self) {
    int mode = self->u.nat.magic; // 0 all 1 allSettled 2 any 3 race
    Obj *res = promise_new();
    Obj *list = array_new(0);
    Value r = spread_into(list, ARG(0));
    if (IS_EXC(r)) {
        R.has_exc = false;
        promise_reject(res, R.exc);
        return V_OBJ(res);
    }
    Obj *st = array_new(3);
    st->len = 3;
    Obj *values = array_new(list->len);
    values->len = list->len;
    for (uint32_t i = 0; i < list->len; i++) values->items[i] = V_UNDEF;
    st->items[0] = V_OBJ(values);
    st->items[1] = V_NUM(1);
    st->items[2] = V_OBJ(res);
    Value resf, rejf;
    make_resolving(res, &resf, &rejf);
    for (uint32_t i = 0; i < list->len; i++) {
        Value p = promise_resolved(list->items[i]);
        if (IS_EXC(p)) {
            R.has_exc = false;
            promise_reject(res, R.exc);
            return V_OBJ(res);
        }
        if (mode == 3) {
            promise_then(p.o, resf, rejf, NULL);
            continue;
        }
        st->items[1].n += 1;
        Value onf, onr;
        Obj *a, *b;
        switch (mode) {
        case 0:
            a = native_new("", comb_element, 1, COMB_ALL);
            a->u.nat.data[0] = V_OBJ(st);
            a->u.nat.data[1] = V_NUM(i);
            onf = V_OBJ(a);
            onr = rejf;
            break;
        case 1:
            a = native_new("", comb_element, 1, COMB_SETTLED_OK);
            b = native_new("", comb_element, 1, COMB_SETTLED_ERR);
            a->u.nat.data[0] = b->u.nat.data[0] = V_OBJ(st);
            a->u.nat.data[1] = b->u.nat.data[1] = V_NUM(i);
            onf = V_OBJ(a);
            onr = V_OBJ(b);
            break;
        default:
            b = native_new("", comb_element, 1, COMB_ANY);
            b->u.nat.data[0] = V_OBJ(st);
            b->u.nat.data[1] = V_NUM(i);
            onf = resf;
            onr = V_OBJ(b);
            break;
        }
        promise_then(p.o, onf, onr, NULL);
    }
    if (mode != 3) comb_done(st, mode == 2 ? COMB_ANY : COMB_ALL);
    return V_OBJ(res);
}

// --- Map and Set ---

static uint32_t val_hash(Value v) {
    switch (v.tag) {
    case T_STR: return str_hash(v.s);
    case T_NUM: {
        double d = v.n;
        if (d == 0) d = 0;
        if (d != d) return 7;
        uint64_t b;
        memcpy(&b, &d, 8);
        return (uint32_t)((b ^ (b >> 32)) * 2654435761u);
    }
    case T_BOOL: return v.b + 1;
    case T_UNDEF: return 11;
    case T_NULL: return 13;
    default: return (uint32_t)ptr_hash(v.h);
    }
}

static MapData *map_data(Obj *o) {
    if (!o->u.map) o->u.map = xcalloc(1, sizeof(MapData));
    return o->u.map;
}

static int32_t map_find(MapData *m, Value k) {
    if (!m->nbuckets) return -1;
    uint32_t h = val_hash(k) & (m->nbuckets - 1);
    for (int32_t i = m->buckets[h]; i >= 0; i = m->ents[i].next)
        if (!IS_EMPTY(m->ents[i].k) && same_value_zero(m->ents[i].k, k)) return i;
    return -1;
}

static void map_rehash(MapData *m) {
    for (uint32_t i = 0; i < m->nbuckets; i++) m->buckets[i] = -1;
    for (uint32_t i = 0; i < m->n; i++) {
        if (IS_EMPTY(m->ents[i].k)) continue;
        uint32_t h = val_hash(m->ents[i].k) & (m->nbuckets - 1);
        m->ents[i].next = m->buckets[h];
        m->buckets[h] = i;
    }
}

static void map_set(MapData *m, Value k, Value v) {
    if (k.tag == T_NUM && k.n == 0) k.n = 0;
    int32_t i = map_find(m, k);
    if (i >= 0) {
        m->ents[i].v = v;
        return;
    }
    if (m->n == m->cap) {
        if (m->live < m->n / 2 && m->n > 16) { // squeeze out the holes
            uint32_t j = 0;
            for (uint32_t x = 0; x < m->n; x++)
                if (!IS_EMPTY(m->ents[x].k)) m->ents[j++] = m->ents[x];
            m->n = j;
        } else {
            m->cap = m->cap ? m->cap * 2 : 8;
            m->ents = xrealloc(m->ents, m->cap * sizeof(MapEnt));
        }
        if (m->nbuckets < m->cap) {
            m->nbuckets = m->cap;
            m->buckets = xrealloc(m->buckets, m->nbuckets * sizeof(int32_t));
        }
        map_rehash(m);
    }
    uint32_t h = val_hash(k) & (m->nbuckets - 1);
    MapEnt *e = &m->ents[m->n];
    e->k = k;
    e->v = v;
    e->next = m->buckets[h];
    m->buckets[h] = m->n++;
    m->live++;
}

static bool map_delete(MapData *m, Value k) {
    int32_t i = map_find(m, k);
    if (i < 0) return false;
    m->ents[i].k = V_EMPTY;
    m->ents[i].v = V_UNDEF;
    m->live--;
    return true;
}

static void map_clear(MapData *m) {
    for (uint32_t i = 0; i < m->n; i++) m->ents[i].k = V_EMPTY, m->ents[i].v = V_UNDEF;
    m->live = 0;
    m->n = 0;
    for (uint32_t i = 0; i < m->nbuckets; i++) m->buckets[i] = -1;
}

static const char *const coll_names[] = {"Map", "Set", "WeakMap", "WeakSet"};

static Value this_coll(Value thisv, int cls, const char *m) {
    if (thisv.tag != T_OBJ || thisv.o->cls != cls)
        return throw_error(E_TYPE, "Method %s.prototype.%s called on incompatible receiver", coll_names[cls - CLS_MAP], m);
    map_data(thisv.o);
    return thisv;
}

static Value Coll_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    int cls = self->u.nat.magic & 0xFF;
    if (!IS_EMPTY(thisv)) return throw_error(E_TYPE, "Constructor %s requires 'new'", coll_names[cls - CLS_MAP]);
    Obj *protos[] = {R.MapProto, R.SetProto, R.WeakMapProto, R.WeakSetProto};
    Obj *o = obj_new(nt_proto(protos[cls - CLS_MAP]), cls);
    MapData *m = map_data(o);
    Value src = ARG(0);
    if (IS_NULLISH(src)) return V_OBJ(o);
    Obj *list = array_new(0);
    Value r = spread_into(list, src);
    TRY(r);
    bool is_map = cls == CLS_MAP || cls == CLS_WEAKMAP;
    bool weak = cls >= CLS_WEAKMAP;
    for (uint32_t i = 0; i < list->len; i++) {
        Value e = list->items[i];
        Value k = e, v = V_UNDEF;
        if (is_map) {
            if (e.tag != T_OBJ) {
                char *s = str_utf8(to_display(e), NULL);
                Value x = throw_error(E_TYPE, "Iterator value %s is not an entry object", s);
                free(s);
                return x;
            }
            k = get_index(e, 0);
            TRY(k);
            v = get_index(e, 1);
            TRY(v);
        }
        if (weak && k.tag != T_OBJ) return throw_error(E_TYPE, "Invalid value used %s", is_map ? "as weak map key" : "in weak set");
        map_set(m, k, v);
    }
    return V_OBJ(o);
}

static Value MapProto_get(Value thisv, int argc, Value *argv, Obj *self) {
    int cls = self->u.nat.magic;
    Value t = this_coll(thisv, cls, "get");
    TRY(t);
    int32_t i = map_find(t.o->u.map, ARG(0));
    return i < 0 ? V_UNDEF : t.o->u.map->ents[i].v;
}

static Value MapProto_set(Value thisv, int argc, Value *argv, Obj *self) {
    int cls = self->u.nat.magic;
    Value t = this_coll(thisv, cls, cls == CLS_MAP || cls == CLS_WEAKMAP ? "set" : "add");
    TRY(t);
    if (cls >= CLS_WEAKMAP && ARG(0).tag != T_OBJ)
        return throw_error(E_TYPE, "Invalid value used %s", cls == CLS_WEAKMAP ? "as weak map key" : "in weak set");
    map_set(t.o->u.map, ARG(0), cls == CLS_MAP || cls == CLS_WEAKMAP ? ARG(1) : V_UNDEF);
    return thisv;
}

static Value MapProto_has(Value thisv, int argc, Value *argv, Obj *self) {
    Value t = this_coll(thisv, self->u.nat.magic, "has");
    TRY(t);
    return V_BOOL(map_find(t.o->u.map, ARG(0)) >= 0);
}

static Value MapProto_delete(Value thisv, int argc, Value *argv, Obj *self) {
    Value t = this_coll(thisv, self->u.nat.magic, "delete");
    TRY(t);
    return V_BOOL(map_delete(t.o->u.map, ARG(0)));
}

static Value MapProto_clear(Value thisv, int argc, Value *argv, Obj *self) {
    Value t = this_coll(thisv, self->u.nat.magic, "clear");
    TRY(t);
    map_clear(t.o->u.map);
    return V_UNDEF;
}

static Value MapProto_size(Value thisv, int argc, Value *argv, Obj *self) {
    Value t = this_coll(thisv, self->u.nat.magic, "size");
    TRY(t);
    return V_NUM(t.o->u.map->live);
}

static Value MapProto_forEach(Value thisv, int argc, Value *argv, Obj *self) {
    int cls = self->u.nat.magic;
    Value t = this_coll(thisv, cls, "forEach");
    TRY(t);
    Value fn = ARG(0);
    if (!is_callable(fn)) return throw_error(E_TYPE, "%s is not a function", "callback");
    MapData *m = t.o->u.map;
    for (uint32_t i = 0; i < m->n; i++) {
        if (IS_EMPTY(m->ents[i].k)) continue;
        Value k = m->ents[i].k;
        Value args[3] = {cls == CLS_MAP ? m->ents[i].v : k, k, thisv};
        Value r = call(fn, ARG(1), 3, args);
        TRY(r);
    }
    return V_UNDEF;
}

static Value MapProto_iter(Value thisv, int argc, Value *argv, Obj *self) {
    int kind = self->u.nat.magic;
    bool set = kind == ITER_SET_VALUES || kind == ITER_SET_ENTRIES;
    Value t = this_coll(thisv, set ? CLS_SET : CLS_MAP, "entries");
    TRY(t);
    return V_OBJ(iter_new(set ? R.SetIterProto : R.MapIterProto, thisv, kind));
}

static Value Map_groupBy(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *list = array_new(0);
    Value r = spread_into(list, ARG(0));
    TRY(r);
    Value fn = ARG(1);
    if (!is_callable(fn)) return throw_error(E_TYPE, "%s is not a function", "callback");
    Obj *o = obj_new(R.MapProto, CLS_MAP);
    MapData *m = map_data(o);
    for (uint32_t i = 0; i < list->len; i++) {
        Value args[2] = {list->items[i], V_NUM(i)};
        Value k = call(fn, V_UNDEF, 2, args);
        TRY(k);
        int32_t at = map_find(m, k);
        Obj *g;
        if (at < 0) {
            g = array_new(0);
            map_set(m, k, V_OBJ(g));
        } else
            g = m->ents[at].v.o;
        array_push(g, list->items[i]);
    }
    return V_OBJ(o);
}

// Set methods with another set-like: its values as a list
static Value set_like_values(Value other, Obj *out) {
    if (other.tag == T_OBJ && (other.o->cls == CLS_SET || other.o->cls == CLS_MAP)) {
        MapData *m = map_data(other.o);
        for (uint32_t i = 0; i < m->n; i++)
            if (!IS_EMPTY(m->ents[i].k)) array_push(out, m->ents[i].k);
        return V_UNDEF;
    }
    if (other.tag != T_OBJ) return throw_error(E_TYPE, "The \"other\" argument must be set-like");
    Value keys = call_method(other, key_c("keys"), 0, NULL);
    TRY(keys);
    Value next = get(keys, K(A_next));
    TRY(next);
    for (;;) {
        bool done;
        Value v = iter_step(keys, next, &done);
        TRY(v);
        if (done) break;
        array_push(out, v);
    }
    return V_UNDEF;
}

static Value SetProto_algebra(Value thisv, int argc, Value *argv, Obj *self) {
    int op = self->u.nat.magic; // 0 union 1 intersection 2 difference 3 symmetricDifference
                                // 4 isSubsetOf 5 isSupersetOf 6 isDisjointFrom
    Value t = this_coll(thisv, CLS_SET, "union");
    TRY(t);
    MapData *m = t.o->u.map;
    Obj *ov = array_new(0);
    Value r = set_like_values(ARG(0), ov);
    TRY(r);
    Obj *otmp = obj_new(R.SetProto, CLS_SET);
    MapData *om = map_data(otmp);
    for (uint32_t i = 0; i < ov->len; i++) map_set(om, ov->items[i], V_UNDEF);
    if (op >= 4) {
        if (op == 4) {
            for (uint32_t i = 0; i < m->n; i++)
                if (!IS_EMPTY(m->ents[i].k) && map_find(om, m->ents[i].k) < 0) return V_FALSE;
            return V_TRUE;
        }
        if (op == 5) {
            for (uint32_t i = 0; i < ov->len; i++)
                if (map_find(m, ov->items[i]) < 0) return V_FALSE;
            return V_TRUE;
        }
        for (uint32_t i = 0; i < ov->len; i++)
            if (map_find(m, ov->items[i]) >= 0) return V_FALSE;
        return V_TRUE;
    }
    Obj *res = obj_new(R.SetProto, CLS_SET);
    MapData *rm = map_data(res);
    for (uint32_t i = 0; i < m->n; i++) {
        Value k = m->ents[i].k;
        if (IS_EMPTY(k)) continue;
        bool in_other = map_find(om, k) >= 0;
        if (op == 0 || (op == 1 && in_other) || ((op == 2 || op == 3) && !in_other)) map_set(rm, k, V_UNDEF);
    }
    if (op == 0 || op == 3)
        for (uint32_t i = 0; i < ov->len; i++)
            if (op == 0 || map_find(m, ov->items[i]) < 0) map_set(rm, ov->items[i], V_UNDEF);
    return V_OBJ(res);
}

static Value WeakRef_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    if (!IS_EMPTY(thisv)) return throw_error(E_TYPE, "Constructor WeakRef requires 'new'");
    if (ARG(0).tag != T_OBJ) return throw_error(E_TYPE, "WeakRef: invalid target");
    Obj *o = obj_new(nt_proto((Obj *)self->u.nat.data[0].o), CLS_OBJECT);
    obj_define(o, key_c("__target__"), argv[0], PF_WRITE);
    return V_OBJ(o);
}

static Value WeakRef_deref(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag != T_OBJ) return V_UNDEF;
    Prop *p = obj_find(thisv.o, key_c("__target__"));
    return p ? p->v : V_UNDEF;
}

static Value FinReg_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    return V_OBJ(obj_new(nt_proto((Obj *)self->u.nat.data[0].o), CLS_OBJECT));
}
static Value return_undef(Value thisv, int argc, Value *argv, Obj *self) { return V_UNDEF; }
static Value return_false(Value thisv, int argc, Value *argv, Obj *self) { return V_FALSE; }

// --- generators ---

static Value GenProto_resume(Value thisv, int argc, Value *argv, Obj *self) {
    int mode = self->u.nat.magic;
    if (thisv.tag != T_OBJ || thisv.o->cls != CLS_GENERATOR || thisv.o->u.gen->async)
        return throw_error(E_TYPE, "%s method called on incompatible receiver", mode == 0 ? "next" : mode == 1 ? "throw" : "return");
    int outcome;
    Value r = gen_resume(thisv.o, mode, ARG(0), &outcome);
    TRY(r);
    return make_iter_result(r, outcome == SUSP_NONE);
}

static Value AsyncGenProto_resume(Value thisv, int argc, Value *argv, Obj *self) {
    return asyncgen_enqueue(thisv, self->u.nat.magic, ARG(0));
}

// --- Date ---

static double days_from_civil(double y, double m, double d) {
    // m: 0-11, may be out of range
    y += floor(m / 12);
    m = fmod(m, 12);
    if (m < 0) m += 12;
    double yy = m < 2 ? y - 1 : y;
    double era = floor(yy / 400);
    double yoe = yy - era * 400;
    double mp = m < 2 ? m + 10 : m - 2;
    double doy = floor((153 * mp + 2) / 5);
    double doe = yoe * 365 + floor(yoe / 4) - floor(yoe / 100) + doy;
    return era * 146097 + doe - 719468 + d - 1;
}

typedef struct Civil {
    int year, month, day, wday, hour, min, sec, ms;
} Civil;

static Civil civil_from_time(double t) {
    Civil c;
    double days = floor(t / 86400000.0);
    double msday = t - days * 86400000.0;
    c.wday = (int)fmod(fmod(days + 4, 7) + 7, 7);
    double z = days + 719468;
    double era = floor(z / 146097);
    double doe = z - era * 146097;
    double yoe = floor((doe - floor(doe / 1460) + floor(doe / 36524) - floor(doe / 146096)) / 365);
    double y = yoe + era * 400;
    double doy = doe - (365 * yoe + floor(yoe / 4) - floor(yoe / 100));
    double mp = floor((5 * doy + 2) / 153);
    c.day = (int)(doy - floor((153 * mp + 2) / 5) + 1);
    c.month = (int)(mp < 10 ? mp + 2 : mp - 10);
    c.year = (int)(c.month < 2 ? y + 1 : y);
    c.hour = (int)(msday / 3600000);
    c.min = (int)fmod(floor(msday / 60000), 60);
    c.sec = (int)fmod(floor(msday / 1000), 60);
    c.ms = (int)fmod(msday, 1000);
    return c;
}

static double make_time(double y, double mo, double d, double h, double mi, double s, double ms) {
    if (!isfinite(y) || !isfinite(mo) || !isfinite(d) || !isfinite(h) || !isfinite(mi) || !isfinite(s) || !isfinite(ms)) return NAN;
    double days = days_from_civil(trunc(y), trunc(mo), trunc(d));
    return days * 86400000.0 + trunc(h) * 3600000.0 + trunc(mi) * 60000.0 + trunc(s) * 1000.0 + trunc(ms);
}

static double time_clip(double t) {
    if (!isfinite(t) || fabs(t) > 8.64e15) return NAN;
    return trunc(t) + 0.0;
}

static double date_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return floor(ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6);
}

static const char *const wday_names[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *const month_names[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static int match_month(const char *s, size_t n) {
    static const char *const full[] = {"january", "february", "march", "april", "may", "june", "july", "august",
                                       "september", "october", "november", "december"};
    if (n < 3) return -1;
    for (int i = 0; i < 12; i++) {
        if (n > strlen(full[i])) continue;
        bool ok = true;
        for (size_t k = 0; k < n && ok; k++)
            if (tolower((unsigned char)s[k]) != full[i][k]) ok = false;
        if (ok) return i;
    }
    return -1;
}

static int digits(const char *s, int n, int *out) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (!isdigit((unsigned char)s[i])) return 0;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return 1;
}

// ISO 8601 (the Date Time String Format), then the forms toString and
// toUTCString write, and the usual "Month D, YYYY HH:MM:SS" ones.
static double date_parse(const char *s) {
    while (*s == ' ') s++;
    size_t n = strlen(s);
    // ISO
    {
        const char *p = s;
        int sign = 1, year, mon = 1, day = 1, h = 0, mi = 0, sec = 0, ms = 0;
        bool ok = false, has_time = false, utc = false;
        int off = 0;
        if ((*p == '+' || *p == '-') && digits(p + 1, 6, &year)) {
            sign = *p == '-' ? -1 : 1;
            p += 7;
            ok = true;
        } else if (digits(p, 4, &year) && !isdigit((unsigned char)p[4])) {
            p += 4;
            ok = true;
        }
        if (ok) {
            year *= sign;
            if (*p == '-') {
                if (!digits(p + 1, 2, &mon)) goto loose;
                p += 3;
                if (*p == '-') {
                    if (!digits(p + 1, 2, &day)) goto loose;
                    p += 3;
                }
            }
            if (*p == 'T' || *p == 't' || (*p == ' ' && isdigit((unsigned char)p[1]))) {
                if (!digits(p + 1, 2, &h) || p[3] != ':' || !digits(p + 4, 2, &mi)) goto loose;
                p += 6;
                has_time = true;
                if (*p == ':') {
                    if (!digits(p + 1, 2, &sec)) goto loose;
                    p += 3;
                    if (*p == '.' || *p == ',') {
                        p++;
                        int nd = 0;
                        ms = 0;
                        while (isdigit((unsigned char)*p)) {
                            if (nd < 3) ms = ms * 10 + (*p - '0');
                            nd++;
                            p++;
                        }
                        while (nd < 3) ms *= 10, nd++;
                    }
                }
                if (*p == 'Z' || *p == 'z') {
                    utc = true;
                    p++;
                } else if (*p == '+' || *p == '-') {
                    int oh, om;
                    int sg = *p == '-' ? -1 : 1;
                    if (!digits(p + 1, 2, &oh)) goto loose;
                    p += 3;
                    if (*p == ':') p++;
                    if (!digits(p, 2, &om)) goto loose;
                    p += 2;
                    off = sg * (oh * 60 + om);
                    utc = true;
                }
            }
            (void)utc;
            (void)has_time;
            if (*p) goto loose;
            if (mon < 1 || mon > 12 || day < 1 || day > 31 || h > 24 || mi > 59 || sec > 59) return NAN;
            if (h == 24 && (mi || sec || ms)) return NAN;
            return make_time(year, mon - 1, day, h, mi, sec, ms) - off * 60000.0;
        }
    }
loose:;
    // loose: words and numbers in any order
    int year = -1, mon = -1, day = -1, h = 0, mi = 0, sec = 0, ms = 0, off = 0;
    bool pm = false, am = false;
    const char *p = s;
    while (*p) {
        if (isspace((unsigned char)*p) || *p == ',') {
            p++;
            continue;
        }
        if (*p == '(') {
            while (*p && *p != ')') p++;
            if (*p) p++;
            continue;
        }
        if (isalpha((unsigned char)*p)) {
            const char *st = p;
            while (isalpha((unsigned char)*p)) p++;
            size_t len = p - st;
            int m = match_month(st, len);
            if (m >= 0) mon = m;
            else if (len == 2 && tolower((unsigned char)st[0]) == 'p' && tolower((unsigned char)st[1]) == 'm') pm = true;
            else if (len == 2 && tolower((unsigned char)st[0]) == 'a' && tolower((unsigned char)st[1]) == 'm') am = true;
            else if ((len == 3 && !strncasecmp(st, "GMT", 3)) || (len == 3 && !strncasecmp(st, "UTC", 3)) || (len == 1 && (*st == 'Z' || *st == 'z'))) {
                if (*p == '+' || *p == '-') {
                    int sg = *p == '-' ? -1 : 1;
                    p++;
                    int v = 0, nd = 0;
                    while (isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0'), nd++;
                    if (*p == ':') {
                        p++;
                        int m2 = 0;
                        while (isdigit((unsigned char)*p)) m2 = m2 * 10 + (*p++ - '0');
                        off = sg * (v * 60 + m2);
                    } else
                        off = sg * (nd <= 2 ? v * 60 : (v / 100) * 60 + v % 100);
                }
            } else {
                bool wd = false;
                for (int i = 0; i < 7; i++)
                    if (len >= 3 && !strncasecmp(st, wday_names[i], 3)) wd = true;
                if (!wd) return NAN;
            }
            continue;
        }
        if (isdigit((unsigned char)*p) || ((*p == '+' || *p == '-') && isdigit((unsigned char)p[1]))) {
            int sg = 1;
            if (*p == '+' || *p == '-') {
                sg = *p == '-' ? -1 : 1;
                p++;
            }
            const char *st = p;
            long v = 0;
            while (isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0');
            size_t len = p - st;
            if (*p == ':') { // time
                h = (int)v;
                p++;
                mi = (int)strtol(p, (char **)&p, 10);
                if (*p == ':') {
                    p++;
                    sec = (int)strtol(p, (char **)&p, 10);
                    if (*p == '.') {
                        p++;
                        int nd = 0;
                        ms = 0;
                        while (isdigit((unsigned char)*p)) {
                            if (nd < 3) ms = ms * 10 + (*p - '0');
                            nd++;
                            p++;
                        }
                        while (nd > 0 && nd < 3) ms *= 10, nd++;
                    }
                }
                continue;
            }
            if (*p == '/' ) { // M/D/Y
                mon = (int)v - 1;
                p++;
                day = (int)strtol(p, (char **)&p, 10);
                if (*p == '/') {
                    p++;
                    year = (int)strtol(p, (char **)&p, 10);
                }
                continue;
            }
            if (*p == '-' && len <= 4 && year < 0 && len == 4) { // YYYY-MM-DD with a space time
                year = (int)v;
                p++;
                mon = (int)strtol(p, (char **)&p, 10) - 1;
                if (*p == '-') {
                    p++;
                    day = (int)strtol(p, (char **)&p, 10);
                }
                continue;
            }
            if (sg < 0 || len >= 3 || day >= 0) year = sg * (int)v;
            else day = (int)v;
            continue;
        }
        return NAN;
    }
    if (year < 0 || mon < 0) return NAN;
    if (day < 0) day = 1;
    if (year < 50 && year >= 0) year += 2000;
    else if (year < 100 && year >= 0) year += 1900;
    if (pm && h < 12) h += 12;
    if (am && h == 12) h = 0;
    return make_time(year, mon, day, h, mi, sec, ms) - off * 60000.0;
}

static Value this_date(Value thisv) {
    if (thisv.tag != T_OBJ || thisv.o->cls != CLS_DATE) return throw_error(E_TYPE, "this is not a Date object.");
    return thisv;
}

static Str *date_iso(double t) {
    Civil c = civil_from_time(t);
    char buf[64];
    if (c.year >= 0 && c.year <= 9999)
        snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", c.year, c.month + 1, c.day, c.hour, c.min, c.sec, c.ms);
    else
        snprintf(buf, sizeof(buf), "%c%06d-%02d-%02dT%02d:%02d:%02d.%03dZ", c.year < 0 ? '-' : '+', abs(c.year), c.month + 1, c.day,
                 c.hour, c.min, c.sec, c.ms);
    return str_c(buf);
}

static void year_str(char *buf, size_t n, int y) {
    if (y < 0) snprintf(buf, n, "-%06d", -y);
    else snprintf(buf, n, "%04d", y);
}

static Str *date_string(double t, int kind) {
    // 0 toString 1 toDateString 2 toTimeString 3 toUTCString 4 locale both 5 locale date 6 locale time
    if (t != t) return str_c("Invalid Date");
    Civil c = civil_from_time(t);
    char buf[128], ys[16];
    year_str(ys, sizeof(ys), c.year);
    const char *tz = "GMT+0000 (Coordinated Universal Time)";
    switch (kind) {
    case 0: snprintf(buf, sizeof(buf), "%s %s %02d %s %02d:%02d:%02d %s", wday_names[c.wday], month_names[c.month], c.day, ys, c.hour, c.min, c.sec, tz); break;
    case 1: snprintf(buf, sizeof(buf), "%s %s %02d %s", wday_names[c.wday], month_names[c.month], c.day, ys); break;
    case 2: snprintf(buf, sizeof(buf), "%02d:%02d:%02d %s", c.hour, c.min, c.sec, tz); break;
    case 3: snprintf(buf, sizeof(buf), "%s, %02d %s %s %02d:%02d:%02d GMT", wday_names[c.wday], c.day, month_names[c.month], ys, c.hour, c.min, c.sec); break;
    default: {
        char d[40], tm[40];
        snprintf(d, sizeof(d), "%d/%d/%d", c.month + 1, c.day, c.year);
        int h12 = c.hour % 12 ? c.hour % 12 : 12;
        snprintf(tm, sizeof(tm), "%d:%02d:%02d %s", h12, c.min, c.sec, c.hour < 12 ? "AM" : "PM");
        if (kind == 4) snprintf(buf, sizeof(buf), "%s, %s", d, tm);
        else snprintf(buf, sizeof(buf), "%s", kind == 5 ? d : tm);
    }
    }
    return str_c(buf);
}

static Value Date_ctor(Value thisv, int argc, Value *argv, Obj *self) {
    if (!IS_EMPTY(thisv)) return V_STR(date_string(date_now(), 0));
    double t;
    if (argc == 0) t = date_now();
    else if (argc == 1) {
        Value v = argv[0];
        if (v.tag == T_OBJ && v.o->cls == CLS_DATE) t = v.o->u.prim.n;
        else {
            v = to_primitive(v, 0);
            TRY(v);
            if (v.tag == T_STR) {
                char *s = str_utf8(v.s, NULL);
                t = date_parse(s);
                free(s);
            } else {
                Value n = to_number(v);
                TRY(n);
                t = n.n;
            }
        }
        t = time_clip(t);
    } else {
        double f[7] = {0, 0, 1, 0, 0, 0, 0};
        for (int i = 0; i < argc && i < 7; i++) {
            bool e = false;
            f[i] = to_num_d(argv[i], &e);
            if (e) return V_EXC;
        }
        if (f[0] == f[0]) {
            double yi = trunc(f[0]);
            if (yi >= 0 && yi <= 99) f[0] = 1900 + yi;
        }
        t = time_clip(make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6]));
    }
    Obj *o = obj_new(nt_proto(R.DateProto), CLS_DATE);
    o->u.prim = V_NUM(t);
    return V_OBJ(o);
}

static Value Date_now(Value thisv, int argc, Value *argv, Obj *self) { return V_NUM(date_now()); }

static Value Date_parse(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    char *u = str_utf8(s, NULL);
    double t = time_clip(date_parse(u));
    free(u);
    return V_NUM(t);
}

static Value Date_UTC(Value thisv, int argc, Value *argv, Obj *self) {
    double f[7] = {NAN, 0, 1, 0, 0, 0, 0};
    for (int i = 0; i < argc && i < 7; i++) {
        bool e = false;
        f[i] = to_num_d(argv[i], &e);
        if (e) return V_EXC;
    }
    if (f[0] == f[0]) {
        double yi = trunc(f[0]);
        if (yi >= 0 && yi <= 99) f[0] = 1900 + yi;
    }
    return V_NUM(time_clip(make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6])));
}

enum { DF_YEAR, DF_MONTH, DF_DATE, DF_DAY, DF_HOURS, DF_MIN, DF_SEC, DF_MS, DF_TIME, DF_TZ, DF_YEAR2 };

static Value DateProto_get(Value thisv, int argc, Value *argv, Obj *self) {
    Value d = this_date(thisv);
    TRY(d);
    double t = d.o->u.prim.n;
    int f = self->u.nat.magic;
    if (f == DF_TIME) return V_NUM(t);
    if (t != t) return V_NUM(NAN);
    if (f == DF_TZ) return V_NUM(0);
    Civil c = civil_from_time(t);
    switch (f) {
    case DF_YEAR: return V_NUM(c.year);
    case DF_YEAR2: return V_NUM(c.year - 1900);
    case DF_MONTH: return V_NUM(c.month);
    case DF_DATE: return V_NUM(c.day);
    case DF_DAY: return V_NUM(c.wday);
    case DF_HOURS: return V_NUM(c.hour);
    case DF_MIN: return V_NUM(c.min);
    case DF_SEC: return V_NUM(c.sec);
    default: return V_NUM(c.ms);
    }
}

// setX(...): magic is the first field it sets; later arguments set the
// following fields (setHours(h, m, s, ms)).
static Value DateProto_set(Value thisv, int argc, Value *argv, Obj *self) {
    Value d = this_date(thisv);
    TRY(d);
    int f = self->u.nat.magic;
    double t = d.o->u.prim.n;
    if (f == DF_TIME) {
        ARG_NUM(n, 0);
        d.o->u.prim = V_NUM(time_clip(n));
        return d.o->u.prim;
    }
    double args[4];
    int n = argc < 1 ? 1 : argc;
    for (int i = 0; i < 4; i++) {
        if (i < argc) {
            bool e = false;
            args[i] = to_num_d(argv[i], &e);
            if (e) return V_EXC;
        } else
            args[i] = NAN;
    }
    if (t != t) {
        if (f != DF_YEAR) return V_NUM(NAN);
        t = 0;
    }
    Civil c = civil_from_time(t);
    double v[7] = {c.year, c.month, c.day, c.hour, c.min, c.sec, c.ms};
    int start;
    switch (f) {
    case DF_YEAR: start = 0; if (n > 3) n = 3; break;
    case DF_MONTH: start = 1; if (n > 2) n = 2; break;
    case DF_DATE: start = 2; n = 1; break;
    case DF_HOURS: start = 3; if (n > 4) n = 4; break;
    case DF_MIN: start = 4; if (n > 3) n = 3; break;
    case DF_SEC: start = 5; if (n > 2) n = 2; break;
    default: start = 6; n = 1; break;
    }
    for (int i = 0; i < n; i++) v[start + i] = args[i];
    double nt = time_clip(make_time(v[0], v[1], v[2], v[3], v[4], v[5], v[6]));
    d.o->u.prim = V_NUM(nt);
    return V_NUM(nt);
}

static Value DateProto_str(Value thisv, int argc, Value *argv, Obj *self) {
    Value d = this_date(thisv);
    TRY(d);
    return V_STR(date_string(d.o->u.prim.n, self->u.nat.magic));
}

static Value DateProto_toISOString(Value thisv, int argc, Value *argv, Obj *self) {
    Value d = this_date(thisv);
    TRY(d);
    double t = d.o->u.prim.n;
    if (t != t) return throw_error(E_RANGE, "Invalid time value");
    return V_STR(date_iso(t));
}

static Value DateProto_toJSON(Value thisv, int argc, Value *argv, Obj *self) {
    Value p = to_primitive(thisv, 1);
    TRY(p);
    if (p.tag == T_NUM && !isfinite(p.n)) return V_NULL;
    return call_method(thisv, key_c("toISOString"), 0, NULL);
}

static Value DateProto_toPrimitive(Value thisv, int argc, Value *argv, Obj *self) {
    if (thisv.tag != T_OBJ) return throw_error(E_TYPE, "Date.prototype[Symbol.toPrimitive] called on non-object");
    Value hint = ARG(0);
    bool num = hint.tag == T_STR && str_eq(hint.s, A_number);
    const char *order[2] = {num ? "valueOf" : "toString", num ? "toString" : "valueOf"};
    for (int i = 0; i < 2; i++) {
        Value m = get(thisv, key_c(order[i]));
        TRY(m);
        if (is_callable(m)) {
            Value r = call(m, thisv, 0, NULL);
            TRY(r);
            if (r.tag != T_OBJ) return r;
        }
    }
    return throw_error(E_TYPE, "Cannot convert object to primitive value");
}

// --- timers ---

static Value timer_add(int argc, Value *argv, bool repeat, bool immediate) {
    Value fn = ARG(0);
    if (!is_callable(fn)) return throw_error(E_TYPE, "The \"callback\" argument must be of type function");
    double delay = 0;
    int first = immediate ? 1 : 2;
    if (!immediate && argc > 1) {
        bool e = false;
        delay = to_num_d(argv[1], &e);
        if (e) return V_EXC;
        if (!(delay >= 1) || delay > 2147483647) delay = 1;
    } else if (!immediate)
        delay = 1;
    if (R.ntimers == R.captimers) {
        R.captimers = R.captimers ? R.captimers * 2 : 16;
        R.timers = xrealloc(R.timers, R.captimers * sizeof(Timer));
    }
    Timer *t = &R.timers[R.ntimers++];
    memset(t, 0, sizeof(*t));
    t->when = now_ms() + delay;
    t->id = ++R.timerid;
    t->seq = R.timerseq++;
    t->interval = repeat ? delay : -1;
    t->fn = fn;
    t->argc = argc > first ? argc - first : 0;
    t->args = xmalloc((t->argc + 1) * sizeof(Value));
    for (int i = 0; i < t->argc; i++) t->args[i] = argv[first + i];
    return V_NUM(t->id);
}

static Value g_setTimeout(Value thisv, int argc, Value *argv, Obj *self) {
    int m = self->u.nat.magic;
    return timer_add(argc, argv, m == 1, m == 2);
}

static Value g_clearTimeout(Value thisv, int argc, Value *argv, Obj *self) {
    Value v = ARG(0);
    if (v.tag != T_NUM) return V_UNDEF;
    for (uint32_t i = 0; i < R.ntimers; i++)
        if (R.timers[i].id == (uint32_t)v.n) R.timers[i].cancelled = true;
    return V_UNDEF;
}

static Value g_queueMicrotask(Value thisv, int argc, Value *argv, Obj *self) {
    Value fn = ARG(0);
    if (!is_callable(fn)) return throw_error(E_TYPE, "The \"callback\" argument must be of type function");
    if (argc > 1 && self->u.nat.magic) { // process.nextTick(fn, ...args): bind the arguments
        Obj *b = obj_new(R.FunctionProto, CLS_BOUND);
        b->u.bound.target = fn;
        b->u.bound.thisv = V_UNDEF;
        b->u.bound.argc = argc - 1;
        b->u.bound.args = xmalloc((argc - 1) * sizeof(Value));
        memcpy(b->u.bound.args, argv + 1, (argc - 1) * sizeof(Value));
        fn = V_OBJ(b);
    }
    if (self->u.nat.magic) array_push(R.ticks, fn);
    else enqueue_job(fn, V_UNDEF, V_EMPTY, V_UNDEF, JOB_CALL);
    return V_UNDEF;
}

// --- output ---

static int group_indent;

static void write_out(FILE *f, Str *s, bool newline) {
    size_t n;
    char *u = str_utf8(s, &n);
    if (f == stderr) fflush(stdout);
    if (group_indent) {
        // indent every line
        const char *p = u;
        while (*p || p == u) {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            fprintf(f, "%*s", group_indent, "");
            fwrite(p, 1, len, f);
            if (!nl) break;
            fputc('\n', f);
            p = nl + 1;
        }
    } else
        fwrite(u, 1, n, f);
    if (newline) fputc('\n', f);
    free(u);
    if (f == stderr) fflush(stderr);
}

// util.format
static Value format_args(int argc, Value *argv, Str **out) {
    SB b;
    sb_init(&b);
    int i = 0;
    if (argc && argv[0].tag == T_STR) {
        Str *f = argv[0].s;
        i = 1;
        uint32_t last = 0;
        for (uint32_t k = 0; k + 1 < f->len; k++) {
            if (f->c[k] != '%') continue;
            uint16_t c = f->c[k + 1];
            if (c == '%') {
                sb_u16(&b, f->c + last, k - last);
                sb_ch(&b, '%');
                last = k + 2;
                k++;
                continue;
            }
            if (!strchr("sdifjoOc", c) || c == 0) continue;
            if (i >= argc) continue;
            sb_u16(&b, f->c + last, k - last);
            Value a = argv[i++];
            switch (c) {
            case 's':
                if (a.tag == T_STR) sb_str(&b, a.s);
                else if (a.tag == T_NUM && a.n == 0 && signbit(a.n)) sb_cstr(&b, "-0");
                else if (a.tag == T_OBJ) sb_str(&b, inspect(a, 1, false));
                else if (a.tag == T_SYM) sb_str(&b, inspect(a, 0, false));
                else sb_str(&b, to_display(a));
                break;
            case 'd': case 'i': {
                if (a.tag == T_OBJ) {
                    sb_cstr(&b, "NaN");
                    break;
                }
                bool e = false;
                double d = to_num_d(a, &e);
                if (e) {
                    R.has_exc = false;
                    d = NAN;
                }
                if (c == 'i') d = trunc(d);
                if (d == 0 && signbit(d)) sb_cstr(&b, "-0");
                else sb_str(&b, num_to_str(d));
                break;
            }
            case 'f': {
                bool e = false;
                double d = a.tag == T_SYM ? NAN : to_num_d(a, &e);
                if (e) {
                    R.has_exc = false;
                    d = NAN;
                }
                sb_str(&b, num_to_str(d));
                break;
            }
            case 'j': {
                Value s = JSON_stringify(V_UNDEF, 1, &a, NULL);
                if (IS_EXC(s)) {
                    R.has_exc = false;
                    sb_cstr(&b, "[Circular]");
                } else if (s.tag == T_STR)
                    sb_str(&b, s.s);
                else
                    sb_cstr(&b, "undefined");
                break;
            }
            case 'o': case 'O': sb_str(&b, inspect(a, c == 'o' ? 4 : 2, false)); break;
            case 'c': break;
            }
            last = k + 2;
            k++;
        }
        sb_u16(&b, f->c + last, f->len - last);
    }
    for (; i < argc; i++) {
        if (b.len || i) sb_ch(&b, ' ');
        if (argv[i].tag == T_STR) sb_str(&b, argv[i].s);
        else sb_str(&b, inspect(argv[i], 2, false));
    }
    *out = sb_done(&b);
    return V_UNDEF;
}

static Value console_log(Value thisv, int argc, Value *argv, Obj *self) {
    Str *s;
    format_args(argc, argv, &s);
    write_out(self->u.nat.magic ? stderr : stdout, s, true);
    return V_UNDEF;
}

static Value console_dir(Value thisv, int argc, Value *argv, Obj *self) {
    write_out(stdout, inspect(ARG(0), 2, false), true);
    return V_UNDEF;
}

static Value console_assert(Value thisv, int argc, Value *argv, Obj *self) {
    if (truthy(ARG(0))) return V_UNDEF;
    Str *s;
    if (argc > 1) {
        format_args(argc - 1, argv + 1, &s);
        SB b;
        sb_init(&b);
        sb_cstr(&b, "Assertion failed: ");
        sb_str(&b, s);
        s = sb_done(&b);
    } else
        s = str_c("Assertion failed");
    write_out(stderr, s, true);
    return V_UNDEF;
}

static Obj *console_counts, *console_timers;

static Str *label_of(int argc, Value *argv, bool *err) {
    if (!argc || IS_UNDEF(argv[0])) return intern_c("default");
    Value s = to_string(argv[0]);
    if (IS_EXC(s)) {
        *err = true;
        return NULL;
    }
    return intern_str(s.s);
}

static Value console_count(Value thisv, int argc, Value *argv, Obj *self) {
    bool err = false;
    Str *l = label_of(argc, argv, &err);
    if (err) return V_EXC;
    Prop *p = obj_find(console_counts, K(l));
    double n = 1;
    if (self->u.nat.magic) { // countReset
        if (p) p->v = V_NUM(0);
        return V_UNDEF;
    }
    if (p) n = p->v.n + 1;
    obj_define(console_counts, K(l), V_NUM(n), PF_DEFAULT);
    char buf[32];
    snprintf(buf, sizeof(buf), ": %.0f", n);
    SB b;
    sb_init(&b);
    sb_str(&b, l);
    sb_cstr(&b, buf);
    write_out(stdout, sb_done(&b), true);
    return V_UNDEF;
}

static Value console_time(Value thisv, int argc, Value *argv, Obj *self) {
    bool err = false;
    Str *l = label_of(argc, argv, &err);
    if (err) return V_EXC;
    int m = self->u.nat.magic; // 0 time 1 timeEnd 2 timeLog
    Prop *p = obj_find(console_timers, K(l));
    if (m == 0) {
        obj_define(console_timers, K(l), V_NUM(now_ms()), PF_DEFAULT);
        return V_UNDEF;
    }
    if (!p) return V_UNDEF;
    double ms = now_ms() - p->v.n;
    if (m == 1) obj_delete(console_timers, K(l));
    char buf[64];
    if (ms >= 1000) snprintf(buf, sizeof(buf), ": %.3fs", ms / 1000);
    else snprintf(buf, sizeof(buf), ": %.3fms", ms);
    SB b;
    sb_init(&b);
    sb_str(&b, l);
    sb_cstr(&b, buf);
    if (m == 2 && argc > 1) {
        Str *s;
        format_args(argc - 1, argv + 1, &s);
        sb_ch(&b, ' ');
        sb_str(&b, s);
    }
    write_out(stdout, sb_done(&b), true);
    return V_UNDEF;
}

static Value console_group(Value thisv, int argc, Value *argv, Obj *self) {
    if (self->u.nat.magic) {
        if (group_indent >= 2) group_indent -= 2;
        return V_UNDEF;
    }
    if (argc) console_log(thisv, argc, argv, self);
    group_indent += 2;
    return V_UNDEF;
}

// console.table for arrays/objects of rows
static Value console_table(Value thisv, int argc, Value *argv, Obj *self) {
    Value data = ARG(0);
    if (data.tag != T_OBJ) return console_log(thisv, argc, argv, self);
    Value *rows;
    uint32_t nrows;
    own_keys(data.o, &rows, &nrows, false, true, true);
    // columns: the union of the rows' keys, in order; "Values" for primitives
    Obj *cols = array_new(0);
    bool has_values = false;
    for (uint32_t i = 0; i < nrows; i++) {
        Value r = get_v(data, rows[i]);
        if (IS_EXC(r)) {
            free(rows);
            return r;
        }
        if (r.tag != T_OBJ) {
            has_values = true;
            continue;
        }
        Value *ks;
        uint32_t nk;
        own_keys(r.o, &ks, &nk, false, true, true);
        for (uint32_t k = 0; k < nk; k++) {
            bool dup = false;
            for (uint32_t c = 0; c < cols->len; c++)
                if (str_eq(cols->items[c].s, ks[k].s)) dup = true;
            if (!dup) array_push(cols, ks[k]);
        }
        free(ks);
    }
    uint32_t ncols = cols->len + 1 + has_values;
    Obj *cells = array_new(0); // (nrows+1) * ncols strings
    array_push(cells, V_STR(intern_c("(index)")));
    for (uint32_t c = 0; c < cols->len; c++) array_push(cells, cols->items[c]);
    if (has_values) array_push(cells, V_STR(intern_c("Values")));
    for (uint32_t i = 0; i < nrows; i++) {
        array_push(cells, V_STR(rows[i].s));
        Value r = get_v(data, rows[i]);
        for (uint32_t c = 0; c < cols->len; c++) {
            Str *s = A_empty;
            if (r.tag == T_OBJ && has_key(r.o, to_key(cols->items[c]))) {
                Value v = get_v(r, cols->items[c]);
                if (!IS_EXC(v)) s = inspect(v, 0, false);
                else R.has_exc = false;
            }
            array_push(cells, V_STR(s));
        }
        if (has_values) array_push(cells, V_STR(r.tag != T_OBJ ? inspect(r, 0, false) : A_empty));
    }
    free(rows);
    uint32_t *w = xcalloc(ncols, sizeof(uint32_t));
    for (uint32_t i = 0; i < cells->len; i++) {
        uint32_t l = cells->items[i].s->len + 2;
        if (l > w[i % ncols]) w[i % ncols] = l;
    }
    SB b;
    sb_init(&b);
    const char *corners[3][3] = {{"┌", "┬", "┐"}, {"├", "┼", "┤"}, {"└", "┴", "┘"}};
    for (int line = 0; line < 3; line++) {
        (void)line;
    }
#define RULE(k) \
    do { \
        sb_cstr(&b, corners[k][0]); \
        for (uint32_t c = 0; c < ncols; c++) { \
            for (uint32_t x = 0; x < w[c]; x++) sb_cstr(&b, "─"); \
            sb_cstr(&b, c + 1 < ncols ? corners[k][1] : corners[k][2]); \
        } \
        sb_ch(&b, '\n'); \
    } while (0)
    RULE(0);
    for (uint32_t r = 0; r <= nrows; r++) {
        sb_cstr(&b, "│");
        for (uint32_t c = 0; c < ncols; c++) {
            Str *s = cells->items[r * ncols + c].s;
            uint32_t pad = w[c] - s->len;
            sb_ch(&b, ' ');
            sb_str(&b, s);
            for (uint32_t x = 1; x < pad; x++) sb_ch(&b, ' ');
            sb_cstr(&b, "│");
        }
        sb_ch(&b, '\n');
        if (r == 0) RULE(1);
    }
    sb_cstr(&b, corners[2][0]);
    for (uint32_t c = 0; c < ncols; c++) {
        for (uint32_t x = 0; x < w[c]; x++) sb_cstr(&b, "─");
        sb_cstr(&b, c + 1 < ncols ? corners[2][1] : corners[2][2]);
    }
#undef RULE
    free(w);
    write_out(stdout, sb_done(&b), true);
    return V_UNDEF;
}

static Value g_print(Value thisv, int argc, Value *argv, Obj *self) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < argc; i++) {
        if (i) sb_ch(&b, ' ');
        Value s = to_string(argv[i]);
        if (IS_EXC(s)) {
            sb_free(&b);
            return s;
        }
        sb_str(&b, s.s);
    }
    write_out(stdout, sb_done(&b), true);
    return V_UNDEF;
}

// --- input ---

static Str *read_line_stdin(bool *eof) {
    fflush(stdout);
    size_t cap = 256, n = 0;
    char *buf = xmalloc(cap);
    int c;
    *eof = false;
    while ((c = getchar()) != EOF && c != '\n') {
        if (n + 1 >= cap) buf = xrealloc(buf, cap *= 2);
        buf[n++] = (char)c;
    }
    if (c == EOF && n == 0) {
        free(buf);
        *eof = true;
        return NULL;
    }
    if (n && buf[n - 1] == '\r') n--;
    Str *s = str_from_utf8(buf, n);
    free(buf);
    return s;
}

static Value g_readline(Value thisv, int argc, Value *argv, Obj *self) {
    if (argc && argv[0].tag == T_STR) write_out(stdout, argv[0].s, false);
    bool eof;
    Str *s = read_line_stdin(&eof);
    return eof ? V_NULL : V_STR(s);
}

static char *read_whole_fd(FILE *f, size_t *outn) {
    size_t cap = 4096, n = 0;
    char *buf = xmalloc(cap);
    size_t r;
    while ((r = fread(buf + n, 1, cap - n, f)) > 0) {
        n += r;
        if (n == cap) buf = xrealloc(buf, cap *= 2);
    }
    *outn = n;
    return buf;
}

// --- fs ---

static Value path_arg(Value v, char **out) {
    if (v.tag == T_NUM && v.n == 0) {
        *out = NULL;
        return V_UNDEF;
    }
    Value s = to_string(v);
    TRY(s);
    *out = str_utf8(s.s, NULL);
    return V_UNDEF;
}

static Value fs_error(const char *op, const char *path) {
    const char *code = errno == ENOENT ? "ENOENT" : errno == EACCES ? "EACCES" : errno == EEXIST ? "EEXIST" : errno == EISDIR ? "EISDIR" : errno == ENOTDIR ? "ENOTDIR" : "EIO";
    const char *what = errno == ENOENT ? "no such file or directory" : strerror(errno);
    char msg[600];
    snprintf(msg, sizeof(msg), "%s: %s, %s '%s'", code, what, op, path ? path : "");
    Obj *e = make_error(E_ERROR, str_c(msg));
    obj_define(e, key_c("code"), V_STR(intern_c(code)), PF_DEFAULT);
    obj_define(e, key_c("syscall"), V_STR(intern_c(op)), PF_DEFAULT);
    if (path) obj_define(e, key_c("path"), V_STR(str_c(path)), PF_DEFAULT);
    return throw_value(V_OBJ(e));
}

static Value fs_readFileSync(Value thisv, int argc, Value *argv, Obj *self) {
    char *path;
    Value r = path_arg(ARG(0), &path);
    TRY(r);
    FILE *f = path ? fopen(path, "rb") : stdin;
    if (!f) {
        Value e = fs_error("open", path);
        free(path);
        return e;
    }
    size_t n;
    char *data = read_whole_fd(f, &n);
    if (path) fclose(f);
    free(path);
    Str *s = str_from_utf8(data, n);
    free(data);
    return V_STR(s);
}

static Value fs_writeFileSync(Value thisv, int argc, Value *argv, Obj *self) {
    char *path;
    Value r = path_arg(ARG(0), &path);
    TRY(r);
    ARG_STR(data, 1);
    size_t n;
    char *u = str_utf8(data, &n);
    FILE *f = path ? fopen(path, self->u.nat.magic ? "ab" : "wb") : stdout;
    if (!f) {
        free(u);
        Value e = fs_error("open", path);
        free(path);
        return e;
    }
    fwrite(u, 1, n, f);
    if (path) fclose(f);
    else fflush(stdout);
    free(u);
    free(path);
    return V_UNDEF;
}

static Value fs_existsSync(Value thisv, int argc, Value *argv, Obj *self) {
    char *path;
    Value r = path_arg(ARG(0), &path);
    if (IS_EXC(r)) {
        R.has_exc = false;
        return V_FALSE;
    }
    struct stat st;
    bool ok = path && stat(path, &st) == 0;
    free(path);
    return V_BOOL(ok);
}

static Value fs_readdirSync(Value thisv, int argc, Value *argv, Obj *self) {
    char *path;
    Value r = path_arg(ARG(0), &path);
    TRY(r);
    DIR *d = opendir(path ? path : ".");
    if (!d) {
        Value e = fs_error("scandir", path);
        free(path);
        return e;
    }
    Obj *a = array_new(0);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        array_push(a, V_STR(str_c(e->d_name)));
    }
    closedir(d);
    free(path);
    Value sv = V_OBJ(a);
    return call_method(sv, key_c("sort"), 0, NULL);
}

static Value fs_simple(Value thisv, int argc, Value *argv, Obj *self) {
    char *path;
    Value r = path_arg(ARG(0), &path);
    TRY(r);
    int m = self->u.nat.magic, rc;
    const char *op;
    switch (m) {
    case 0: rc = mkdir(path, 0755); op = "mkdir";
        if (rc && errno == EEXIST && ARG(1).tag == T_OBJ) rc = 0;
        break;
    case 1: rc = unlink(path); op = "unlink"; break;
    case 2: rc = rmdir(path); op = "rmdir"; break;
    default: {
        ARG_STR(to, 1);
        char *t = str_utf8(to, NULL);
        rc = rename(path, t);
        free(t);
        op = "rename";
    }
    }
    if (rc) {
        Value e = fs_error(op, path);
        free(path);
        return e;
    }
    free(path);
    return V_UNDEF;
}

static Value stat_isfile(Value thisv, int argc, Value *argv, Obj *self) {
    Value m = get(thisv, key_c("mode"));
    TRY(m);
    int mode = (int)to_integer(m.tag == T_NUM ? m.n : 0);
    return V_BOOL(self->u.nat.magic ? S_ISDIR(mode) : S_ISREG(mode));
}

static Obj *stat_proto;

static Value fs_statSync(Value thisv, int argc, Value *argv, Obj *self) {
    char *path;
    Value r = path_arg(ARG(0), &path);
    TRY(r);
    struct stat st;
    if (stat(path, &st)) {
        Value e = fs_error("stat", path);
        free(path);
        return e;
    }
    free(path);
    Obj *o = obj_new(stat_proto, CLS_OBJECT);
    obj_define(o, key_c("size"), V_NUM((double)st.st_size), PF_DEFAULT);
    obj_define(o, key_c("mode"), V_NUM(st.st_mode), PF_DEFAULT);
    obj_define(o, key_c("mtimeMs"), V_NUM((double)st.st_mtime * 1000), PF_DEFAULT);
    return V_OBJ(o);
}

// --- process ---

static Value process_exit(Value thisv, int argc, Value *argv, Obj *self) {
    int code = R.exit_code;
    if (argc && !IS_UNDEF(argv[0])) {
        ARG_NUM(c, 0);
        code = (int)c;
    } else {
        Value ec = get(thisv, key_c("exitCode"));
        if (ec.tag == T_NUM) code = (int)ec.n;
    }
    fflush(stdout);
    fflush(stderr);
    exit(code);
}

static Value process_write(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(s, 0);
    write_out(self->u.nat.magic ? stderr : stdout, s, false);
    return V_TRUE;
}

static Value process_cwd(Value thisv, int argc, Value *argv, Obj *self) {
    char buf[1024];
    if (!getcwd(buf, sizeof(buf))) strcpy(buf, "/");
    return V_STR(str_c(buf));
}

static Value process_uptime(Value thisv, int argc, Value *argv, Obj *self) {
    double ms = now_ms() - R.start_ms;
    if (self->u.nat.magic) { // hrtime([prev])
        double ns = ms * 1e6;
        Obj *a = array_new(2);
        a->len = 2;
        double s = floor(ns / 1e9);
        a->items[0] = V_NUM(s);
        a->items[1] = V_NUM(floor(ns - s * 1e9));
        Value prev = ARG(0);
        if (prev.tag == T_OBJ && prev.o->cls == CLS_ARRAY && prev.o->len == 2) {
            double ps = prev.o->items[0].n, pn = prev.o->items[1].n;
            double ds = a->items[0].n - ps, dn = a->items[1].n - pn;
            if (dn < 0) ds -= 1, dn += 1e9;
            a->items[0] = V_NUM(ds);
            a->items[1] = V_NUM(dn);
        }
        return V_OBJ(a);
    }
    return V_NUM(ms / 1000);
}

static Value perf_now(Value thisv, int argc, Value *argv, Obj *self) { return V_NUM(now_ms() - R.start_ms); }

static Value process_memoryUsage(Value thisv, int argc, Value *argv, Obj *self) {
    Obj *o = obj_plain();
    obj_define(o, key_c("rss"), V_NUM((double)R.bytes), PF_DEFAULT);
    obj_define(o, key_c("heapTotal"), V_NUM((double)R.threshold), PF_DEFAULT);
    obj_define(o, key_c("heapUsed"), V_NUM((double)R.bytes), PF_DEFAULT);
    return V_OBJ(o);
}

// process.on('exit', fn) etc. are kept so programs that use them run
static Obj *process_listeners;
static Value process_on(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(ev, 0);
    Key k = K(intern_str(ev));
    Prop *p = obj_find(process_listeners, k);
    Obj *list;
    if (p) list = p->v.o;
    else {
        list = array_new(0);
        obj_define(process_listeners, k, V_OBJ(list), PF_DEFAULT);
    }
    if (is_callable(ARG(1))) array_push(list, argv[1]);
    return thisv;
}

static void process_emit_exit(int code) {
    if (!process_listeners) return;
    Prop *p = obj_find(process_listeners, key_c("exit"));
    if (!p) return;
    Obj *list = p->v.o;
    Value c = V_NUM(code);
    for (uint32_t i = 0; i < list->len; i++) {
        Value r = call(list->items[i], V_UNDEF, 1, &c);
        if (IS_EXC(r)) {
            R.has_exc = false;
            print_uncaught(R.exc);
            exit(1);
        }
    }
}

// --- modules ---

static Obj *module_cache, *builtin_modules;

static char *path_join(const char *dir, const char *rel) {
    size_t a = strlen(dir), b = strlen(rel);
    char *r = xmalloc(a + b + 2);
    if (rel[0] == '/') {
        memcpy(r, rel, b + 1);
        return r;
    }
    memcpy(r, dir, a);
    r[a] = '/';
    memcpy(r + a + 1, rel, b + 1);
    return r;
}

// Collapses "." and ".." in an absolute or relative path, in place.
static void path_normalize(char *p) {
    char *parts[256];
    int n = 0;
    bool abs = p[0] == '/';
    char *copy = strdup(p);
    for (char *t = strtok(copy, "/"); t; t = strtok(NULL, "/")) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) {
            if (n && strcmp(parts[n - 1], "..")) n--;
            else if (!abs) parts[n++] = t;
            continue;
        }
        if (n < 256) parts[n++] = t;
    }
    char *o = p;
    if (abs) *o++ = '/';
    for (int i = 0; i < n; i++) {
        size_t l = strlen(parts[i]);
        memcpy(o, parts[i], l);
        o += l;
        if (i + 1 < n) *o++ = '/';
    }
    if (o == p) *o++ = '.';
    *o = 0;
    free(copy);
}

static char *dir_of(const char *file) {
    char *d = strdup(file);
    char *s = strrchr(d, '/');
    if (s == d) d[1] = 0;
    else if (s) *s = 0;
    else strcpy(d, ".");
    return d;
}

static Value make_require(const char *dir);

static Value load_module(const char *path) {
    Key ck = K(str_c(path)) ;
    ck = K(intern_str((Str *)ck));
    Prop *cached = obj_find(module_cache, ck);
    if (cached) return get(cached->v, key_c("exports"));
    FILE *f = fopen(path, "rb");
    if (!f) return V_EMPTY;
    size_t n;
    char *src = read_whole_fd(f, &n);
    fclose(f);
    Obj *module = obj_plain();
    Obj *exports = obj_plain();
    obj_define(module, key_c("exports"), V_OBJ(exports), PF_DEFAULT);
    obj_define(module, key_c("id"), V_STR(str_c(path)), PF_DEFAULT);
    obj_define(module_cache, ck, V_OBJ(module), PF_DEFAULT);
    size_t plen = strlen(path);
    if (plen > 5 && !strcmp(path + plen - 5, ".json")) {
        Value s = V_STR(str_from_utf8(src, n));
        free(src);
        Value v = JSON_parse(V_UNDEF, 1, &s, NULL);
        TRY(v);
        obj_define(module, key_c("exports"), v, PF_DEFAULT);
        return v;
    }
    const char *head = "globalThis.__module_fn__ = (function (exports, require, module, __filename, __dirname) {";
    size_t hl = strlen(head);
    char *wrapped = xmalloc(hl + n + 8);
    memcpy(wrapped, head, hl);
    size_t off = 0;
    if (n > 1 && src[0] == '#' && src[1] == '!') // keep the line, drop the #!
        while (off < n && src[off] != '\n') off++;
    memcpy(wrapped + hl, src + off, n - off);
    memcpy(wrapped + hl + n - off, "\n})", 4);
    free(src);
    char err[300];
    uint32_t line, col;
    Func *fn = compile_script(wrapped, hl + n - off + 3, path, false, err, sizeof(err), &line, &col);
    free(wrapped);
    if (!fn) {
        obj_delete(module_cache, ck);
        return throw_error(E_SYNTAX, "%s (%s:%u)", err, path, line);
    }
    Value r = run_script(fn);
    TRY(r);
    Value mf = get(V_OBJ(R.global), key_c("__module_fn__"));
    obj_delete(R.global, key_c("__module_fn__"));
    char *dir = dir_of(path);
    Value req = make_require(dir);
    Value args[5] = {V_OBJ(exports), req, V_OBJ(module), V_STR(str_c(path)), V_STR(str_c(dir))};
    free(dir);
    r = call(mf, V_OBJ(exports), 5, args);
    TRY(r);
    return get(V_OBJ(module), key_c("exports"));
}

static Value require_fn(Value thisv, int argc, Value *argv, Obj *self) {
    ARG_STR(name, 0);
    char *u = str_utf8(name, NULL);
    const char *bare = strncmp(u, "node:", 5) ? u : u + 5;
    Prop *b = obj_find(builtin_modules, key_c(bare));
    if (b) {
        free(u);
        return b->v;
    }
    if (u[0] == '.' || u[0] == '/') {
        char *dir = str_utf8(self->u.nat.data[0].s, NULL);
        char *full = path_join(dir, u);
        free(dir);
        path_normalize(full);
        static const char *const exts[] = {"", ".js", ".json", "/index.js"};
        for (int i = 0; i < 4; i++) {
            char *p = xmalloc(strlen(full) + 12);
            sprintf(p, "%s%s", full, exts[i]);
            struct stat st;
            if (stat(p, &st) == 0 && !S_ISDIR(st.st_mode)) {
                Value r = load_module(p);
                free(p);
                free(full);
                free(u);
                return r;
            }
            free(p);
        }
        free(full);
    }
    Value e = throw_error(E_ERROR, "Cannot find module '%s'", u);
    free(u);
    return e;
}

static Value make_require(const char *dir) {
    Obj *r = native_new("require", require_fn, 1, 0);
    r->u.nat.data[0] = V_STR(str_c(dir));
    obj_define(r, key_c("cache"), V_OBJ(module_cache), PF_DEFAULT);
    return V_OBJ(r);
}

static void init_misc(void) {
    Obj *g = R.global;

    R.ticks = array_new(0);
    // Promise
    R.PromiseProto = obj_plain();
    R.Promise = defctor("Promise", Promise_ctor, 1, R.PromiseProto, 0);
    Obj *P = R.Promise, *PP = R.PromiseProto;
    defn(PP, "then", PromiseProto_then, 2);
    defn(PP, "catch", PromiseProto_catch, 1);
    defn(PP, "finally", PromiseProto_finally, 1);
    obj_define(PP, &R.sym_toStringTag->h, V_STR(intern_c("Promise")), PF_CONF);
    defn_m(P, "resolve", Promise_resolve, 1, 0);
    defn_m(P, "reject", Promise_resolve, 1, 1);
    defn_m(P, "all", Promise_combinator, 1, 0);
    defn_m(P, "allSettled", Promise_combinator, 1, 1);
    defn_m(P, "any", Promise_combinator, 1, 2);
    defn_m(P, "race", Promise_combinator, 1, 3);
    defn(P, "withResolvers", Promise_withResolvers, 0);

    // Map, Set, WeakMap, WeakSet
    Obj **protos[] = {&R.MapProto, &R.SetProto, &R.WeakMapProto, &R.WeakSetProto};
    for (int i = 0; i < 4; i++) {
        int cls = CLS_MAP + i;
        Obj *pr = *protos[i] = obj_plain();
        Obj *c = defctor(coll_names[i], Coll_ctor, 0, pr, cls);
        bool is_map = i == 0 || i == 2;
        if (is_map) {
            defn_m(pr, "get", MapProto_get, 1, cls);
            defn_m(pr, "set", MapProto_set, 2, cls);
        } else
            defn_m(pr, "add", MapProto_set, 1, cls);
        defn_m(pr, "has", MapProto_has, 1, cls);
        defn_m(pr, "delete", MapProto_delete, 1, cls);
        obj_define(pr, &R.sym_toStringTag->h, V_STR(intern_c(coll_names[i])), PF_CONF);
        if (i >= 2) continue;
        defn_m(pr, "clear", MapProto_clear, 0, cls);
        defn_m(pr, "forEach", MapProto_forEach, 1, cls);
        def_getter(pr, "size", MapProto_size, cls);
        if (i == 0) {
            defn_m(pr, "keys", MapProto_iter, 0, ITER_MAP_KEYS);
            defn_m(pr, "values", MapProto_iter, 0, ITER_MAP_VALUES);
            Obj *en = defn_m(pr, "entries", MapProto_iter, 0, ITER_MAP_ENTRIES);
            obj_define(pr, &R.sym_iterator->h, V_OBJ(en), PF_HIDDEN);
            defn(c, "groupBy", Map_groupBy, 2);
        } else {
            Obj *vals = defn_m(pr, "values", MapProto_iter, 0, ITER_SET_VALUES);
            defv(pr, "keys", V_OBJ(vals));
            defn_m(pr, "entries", MapProto_iter, 0, ITER_SET_ENTRIES);
            obj_define(pr, &R.sym_iterator->h, V_OBJ(vals), PF_HIDDEN);
            static const char *const alg[] = {"union", "intersection", "difference", "symmetricDifference",
                                              "isSubsetOf", "isSupersetOf", "isDisjointFrom"};
            for (int k = 0; k < 7; k++) defn_m(pr, alg[k], SetProto_algebra, 1, k);
        }
    }
    Obj *wrp = obj_plain();
    Obj *wr = defctor("WeakRef", WeakRef_ctor, 1, wrp, 0);
    wr->u.nat.data[0] = V_OBJ(wrp);
    defn(wrp, "deref", WeakRef_deref, 0);
    obj_define(wrp, &R.sym_toStringTag->h, V_STR(intern_c("WeakRef")), PF_CONF);
    Obj *frp = obj_plain();
    Obj *fr = defctor("FinalizationRegistry", FinReg_ctor, 1, frp, 0);
    fr->u.nat.data[0] = V_OBJ(frp);
    defn(frp, "register", return_undef, 2);
    defn(frp, "unregister", return_false, 1);

    // generators
    R.GeneratorProto = obj_new(R.IteratorProto, CLS_OBJECT);
    defn_m(R.GeneratorProto, "next", GenProto_resume, 1, 0);
    defn_m(R.GeneratorProto, "throw", GenProto_resume, 1, 1);
    defn_m(R.GeneratorProto, "return", GenProto_resume, 1, 2);
    obj_define(R.GeneratorProto, &R.sym_toStringTag->h, V_STR(intern_c("Generator")), PF_CONF);
    Obj *AsyncIterProto = obj_plain();
    defn_sym(AsyncIterProto, R.sym_asyncIterator, "[Symbol.asyncIterator]", Iter_self, 0, 0);
    R.AsyncGeneratorProto = obj_new(AsyncIterProto, CLS_OBJECT);
    defn_m(R.AsyncGeneratorProto, "next", AsyncGenProto_resume, 1, 0);
    defn_m(R.AsyncGeneratorProto, "throw", AsyncGenProto_resume, 1, 1);
    defn_m(R.AsyncGeneratorProto, "return", AsyncGenProto_resume, 1, 2);
    obj_define(R.AsyncGeneratorProto, &R.sym_toStringTag->h, V_STR(intern_c("AsyncGenerator")), PF_CONF);

    // Date
    R.DateProto = obj_plain();
    Obj *D = defctor("Date", Date_ctor, 7, R.DateProto, 0);
    defn(D, "now", Date_now, 0);
    defn(D, "parse", Date_parse, 1);
    defn(D, "UTC", Date_UTC, 7);
    Obj *DP = R.DateProto;
    static const char *const fields[] = {"FullYear", "Month", "Date", "Day", "Hours", "Minutes", "Seconds", "Milliseconds"};
    for (int i = 0; i < 8; i++) {
        char name[40];
        snprintf(name, sizeof(name), "get%s", fields[i]);
        defn_m(DP, name, DateProto_get, 0, i);
        snprintf(name, sizeof(name), "getUTC%s", fields[i]);
        defn_m(DP, name, DateProto_get, 0, i);
        if (i == DF_DAY) continue;
        static const int lens[] = {3, 2, 1, 0, 4, 3, 2, 1};
        snprintf(name, sizeof(name), "set%s", fields[i]);
        defn_m(DP, name, DateProto_set, lens[i], i);
        snprintf(name, sizeof(name), "setUTC%s", fields[i]);
        defn_m(DP, name, DateProto_set, lens[i], i);
    }
    defn_m(DP, "getTime", DateProto_get, 0, DF_TIME);
    defn_m(DP, "valueOf", DateProto_get, 0, DF_TIME);
    defn_m(DP, "getTimezoneOffset", DateProto_get, 0, DF_TZ);
    defn_m(DP, "getYear", DateProto_get, 0, DF_YEAR2);
    defn_m(DP, "setTime", DateProto_set, 1, DF_TIME);
    defn_m(DP, "toString", DateProto_str, 0, 0);
    defn_m(DP, "toDateString", DateProto_str, 0, 1);
    defn_m(DP, "toTimeString", DateProto_str, 0, 2);
    defn_m(DP, "toUTCString", DateProto_str, 0, 3);
    defn_m(DP, "toGMTString", DateProto_str, 0, 3);
    defn_m(DP, "toLocaleString", DateProto_str, 0, 4);
    defn_m(DP, "toLocaleDateString", DateProto_str, 0, 5);
    defn_m(DP, "toLocaleTimeString", DateProto_str, 0, 6);
    defn(DP, "toISOString", DateProto_toISOString, 0);
    defn(DP, "toJSON", DateProto_toJSON, 1);
    defn_sym(DP, R.sym_toPrimitive, "[Symbol.toPrimitive]", DateProto_toPrimitive, 1, 0);

    // timers
    defn_m(g, "setTimeout", g_setTimeout, 2, 0);
    defn_m(g, "setInterval", g_setTimeout, 2, 1);
    defn_m(g, "setImmediate", g_setTimeout, 1, 2);
    defn(g, "clearTimeout", g_clearTimeout, 1);
    defn(g, "clearInterval", g_clearTimeout, 1);
    defn(g, "clearImmediate", g_clearTimeout, 1);
    defn_m(g, "queueMicrotask", g_queueMicrotask, 1, 0);

    // console
    Obj *C = obj_plain();
    defv(g, "console", V_OBJ(C));
    console_counts = obj_new(NULL, CLS_OBJECT);
    console_timers = obj_new(NULL, CLS_OBJECT);
    defv(C, "__counts", V_OBJ(console_counts));
    defv(C, "__timers", V_OBJ(console_timers));
    defn_m(C, "log", console_log, 0, 0);
    defn_m(C, "info", console_log, 0, 0);
    defn_m(C, "debug", console_log, 0, 0);
    defn_m(C, "error", console_log, 0, 1);
    defn_m(C, "warn", console_log, 0, 1);
    defn_m(C, "trace", console_log, 0, 1);
    defn(C, "dir", console_dir, 0);
    defn(C, "assert", console_assert, 0);
    defn_m(C, "count", console_count, 0, 0);
    defn_m(C, "countReset", console_count, 0, 1);
    defn_m(C, "time", console_time, 0, 0);
    defn_m(C, "timeEnd", console_time, 0, 1);
    defn_m(C, "timeLog", console_time, 0, 2);
    defn_m(C, "group", console_group, 0, 0);
    defn_m(C, "groupCollapsed", console_group, 0, 0);
    defn_m(C, "groupEnd", console_group, 0, 1);
    defn(C, "table", console_table, 1);

    defn(g, "print", g_print, 0);
    defn(g, "readline", g_readline, 0);

    Obj *perf = obj_plain();
    defv(g, "performance", V_OBJ(perf));
    defn(perf, "now", perf_now, 0);

    // process
    Obj *pr = obj_plain();
    defv(g, "process", V_OBJ(pr));
    Obj *argv = array_new(0);
    for (int i = 0; i < R.argc; i++) array_push(argv, V_STR(str_c(R.argv[i])));
    obj_define(pr, key_c("argv"), V_OBJ(argv), PF_DEFAULT);
    Obj *env = obj_plain();
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq) continue;
        obj_define(env, K(intern_utf8(*e, eq - *e)), V_STR(str_c(eq + 1)), PF_DEFAULT);
    }
    obj_define(pr, key_c("env"), V_OBJ(env), PF_DEFAULT);
    obj_define(pr, key_c("platform"), V_STR(intern_c("exs")), PF_DEFAULT);
    obj_define(pr, key_c("version"), V_STR(intern_c("v" JS_VERSION)), PF_DEFAULT);
    Obj *versions = obj_plain();
    obj_define(versions, key_c("exs_js"), V_STR(intern_c(JS_VERSION)), PF_DEFAULT);
    obj_define(pr, key_c("versions"), V_OBJ(versions), PF_DEFAULT);
    obj_define(pr, key_c("pid"), V_NUM(getpid()), PF_DEFAULT);
    obj_define(pr, key_c("exitCode"), V_UNDEF, PF_DEFAULT);
    defn(pr, "exit", process_exit, 1);
    defn(pr, "cwd", process_cwd, 0);
    defn_m(pr, "uptime", process_uptime, 0, 0);
    defn_m(pr, "hrtime", process_uptime, 1, 1);
    defn(pr, "memoryUsage", process_memoryUsage, 0);
    defn_m(pr, "nextTick", g_queueMicrotask, 1, 1);
    process_listeners = obj_new(NULL, CLS_OBJECT);
    defv(pr, "__listeners", V_OBJ(process_listeners));
    defn(pr, "on", process_on, 2);
    defn(pr, "once", process_on, 2);
    Obj *so = obj_plain();
    defn_m(so, "write", process_write, 1, 0);
    obj_define(so, key_c("isTTY"), V_BOOL(isatty(1)), PF_DEFAULT);
    obj_define(pr, key_c("stdout"), V_OBJ(so), PF_DEFAULT);
    Obj *se = obj_plain();
    defn_m(se, "write", process_write, 1, 1);
    obj_define(pr, key_c("stderr"), V_OBJ(se), PF_DEFAULT);
    Obj *si = obj_plain();
    obj_define(si, key_c("fd"), V_NUM(0), PF_DEFAULT);
    obj_define(pr, key_c("stdin"), V_OBJ(si), PF_DEFAULT);

    // modules
    module_cache = obj_new(NULL, CLS_OBJECT);
    builtin_modules = obj_new(NULL, CLS_OBJECT);
    defv(g, "__modules", V_OBJ(builtin_modules));
    defv(g, "__module_cache", V_OBJ(module_cache));
    Obj *fs = obj_plain();
    defn(fs, "readFileSync", fs_readFileSync, 2);
    defn_m(fs, "writeFileSync", fs_writeFileSync, 2, 0);
    defn_m(fs, "appendFileSync", fs_writeFileSync, 2, 1);
    defn(fs, "existsSync", fs_existsSync, 1);
    defn(fs, "readdirSync", fs_readdirSync, 1);
    defn_m(fs, "mkdirSync", fs_simple, 2, 0);
    defn_m(fs, "unlinkSync", fs_simple, 1, 1);
    defn_m(fs, "rmdirSync", fs_simple, 1, 2);
    defn_m(fs, "renameSync", fs_simple, 2, 3);
    defn(fs, "statSync", fs_statSync, 1);
    stat_proto = obj_plain();
    defv(fs, "__stat_proto", V_OBJ(stat_proto));
    defn_m(stat_proto, "isFile", stat_isfile, 0, 0);
    defn_m(stat_proto, "isDirectory", stat_isfile, 0, 1);
    obj_define(builtin_modules, key_c("fs"), V_OBJ(fs), PF_DEFAULT);
    obj_define(builtin_modules, key_c("process"), V_OBJ(pr), PF_DEFAULT);
    Obj *perf_mod = obj_plain();
    obj_define(perf_mod, key_c("performance"), V_OBJ(perf), PF_DEFAULT);
    obj_define(builtin_modules, key_c("perf_hooks"), V_OBJ(perf_mod), PF_DEFAULT);
}
