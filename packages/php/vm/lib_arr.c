// Built-in functions: arrays and sorting.
#include "lib.h"

int natcmp(const char *a, const char *b, bool icase);
int64_t php_rand_range(VM *vm, int64_t lo, int64_t hi);

#define AARG(name, i, fn)                                         \
    Arr *name;                                                    \
    if (!arg_array(vm, fn, argc, argv, i, &name)) return v_null()

static Value key_of(Bucket *bk) {
    if (bk->key) {
        bk->key->rc++;
        return v_str(bk->key);
    }
    return v_int(bk->ik);
}

// the array in a by-reference argument, ready to be changed
static Arr *ref_arr(VM *vm, Value *argv, int argc, int i, const char *fn) {
    if (i >= argc) return NULL;
    Value *t = ref_target(argv, i);
    if (t->t != T_ARR) {
        throw_error(vm, "TypeError", "%s(): Argument #%d ($array) must be of type array, %s given", fn, i + 1, type_name(*t));
        return NULL;
    }
    return arr_sep(t);
}

static Value ref_of(Value *slot) {
    if (slot->t != T_REF) {
        Ref *r = xmalloc(sizeof(Ref));
        r->rc = 1;
        r->v = slot->t == T_UNDEF ? v_null() : *slot;
        slot->t = T_REF;
        slot->r = r;
    }
    slot->r->rc++;
    return *slot;
}
static void unref_if_alone(Value *slot) {
    if (slot->t == T_REF && slot->r->rc == 1) {
        Ref *r = slot->r;
        *slot = r->v;
        free(r);
    }
}

// --- counting and keys --------------------------------------------------------------------------

static int64_t count_rec(Arr *a) {
    int64_t n = a->count;
    ARR_FOREACH(a, i, bk) {
        Value v = deref(bk->v);
        if (v.t == T_ARR) n += count_rec(v.a);
    }
    return n;
}

NATIVE(f_count) {
    Value v = ARG(0);
    if (v.t == T_ARR) return v_int(arg_int(argc, argv, 1, 0) ? count_rec(v.a) : v.a->count);
    if (v.t == T_OBJ && class_is(v.o->cls, vm->countable)) {
        Value r;
        if (!vm_call_method(vm, v, "count", 0, NULL, &r)) return v_null();
        int64_t n = to_int(r);
        decref(r);
        return v_int(n);
    }
    throw_error(vm, "TypeError", "count(): Argument #1 ($value) must be of type Countable|array, %s given", type_name(v));
    return v_null();
}

NATIVE(f_array_keys) {
    AARG(a, 0, "array_keys");
    Arr *out = arr_new(a->count);
    bool filter = argc > 1;
    bool strict = arg_bool(argc, argv, 2, false);
    ARR_FOREACH(a, i, bk) {
        if (filter && !(strict ? strict_eq(deref(bk->v), ARG(1)) : loose_eq(deref(bk->v), ARG(1)))) continue;
        arr_push(out, key_of(bk));
    }
    return v_arr(out);
}

NATIVE(f_array_values) {
    AARG(a, 0, "array_values");
    Arr *out = arr_new(a->count);
    ARR_FOREACH(a, i, bk) arr_push(out, copy_val(bk->v));
    return v_arr(out);
}

static void merge_into(Arr *out, Arr *a) {
    ARR_FOREACH(a, i, bk) {
        if (bk->key) arr_set_str(out, bk->key, copy_val(bk->v));
        else arr_push(out, copy_val(bk->v));
    }
}

NATIVE(f_array_merge) {
    Arr *out = arr_new(8);
    for (int i = 0; i < argc; i++) {
        Arr *a;
        if (!arg_array(vm, "array_merge", argc, argv, i, &a)) {
            decref(v_arr(out));
            return v_null();
        }
        merge_into(out, a);
    }
    return v_arr(out);
}

static void merge_rec(Arr *out, Arr *a) {
    ARR_FOREACH(a, i, bk) {
        if (!bk->key) {
            arr_push(out, copy_val(bk->v));
            continue;
        }
        Value *ex = arr_get_str(out, bk->key);
        if (!ex) {
            arr_set_str(out, bk->key, copy_val(bk->v));
            continue;
        }
        Value e = deref(*ex);
        Arr *m;
        if (e.t == T_ARR) {
            Value nv = copy_val(e);
            m = arr_sep(&nv);
            arr_set_str(out, bk->key, nv);
            m = arr_get_str(out, bk->key)->a;
        } else {
            m = arr_new(2);
            arr_push(m, copy_val(e));
            arr_set_str(out, bk->key, v_arr(m));
        }
        Value v = deref(bk->v);
        if (v.t == T_ARR) merge_rec(m, v.a);
        else arr_push(m, copy_val(v));
    }
}

NATIVE(f_array_merge_recursive) {
    Arr *out = arr_new(8);
    for (int i = 0; i < argc; i++) {
        Arr *a;
        if (!arg_array(vm, "array_merge_recursive", argc, argv, i, &a)) {
            decref(v_arr(out));
            return v_null();
        }
        merge_rec(out, a);
    }
    return v_arr(out);
}

NATIVE(f_array_replace) {
    Arr *out = NULL;
    for (int i = 0; i < argc; i++) {
        Arr *a;
        if (!arg_array(vm, "array_replace", argc, argv, i, &a)) {
            if (out) decref(v_arr(out));
            return v_null();
        }
        if (!out) {
            out = arr_dup(a);
            continue;
        }
        ARR_FOREACH(a, j, bk) {
            Value k = key_of(bk);
            arr_set(out, k, copy_val(bk->v));
            decref(k);
        }
    }
    return v_arr(out ? out : arr_new(0));
}

NATIVE(f_array_combine) {
    AARG(k, 0, "array_combine");
    AARG(v, 1, "array_combine");
    if (k->count != v->count) {
        throw_error(vm, "ValueError", "array_combine(): Argument #1 ($keys) and argument #2 ($values) must have the same number of elements");
        return v_null();
    }
    Arr *out = arr_new(k->count);
    uint32_t j = 0;
    ARR_FOREACH(k, i, bk) {
        j = arr_next_live(v, j);
        Value key;
        Value kk = deref(bk->v);
        if (!key_normalize(kk, &key)) {
            Str *s = vm_to_str(vm, kk);
            key = v_str(s);
        }
        arr_set(out, key, copy_val(v->b[j].v));
        decref(key);
        j++;
    }
    return v_arr(out);
}

NATIVE(f_array_flip) {
    AARG(a, 0, "array_flip");
    Arr *out = arr_new(a->count);
    ARR_FOREACH(a, i, bk) {
        Value v = deref(bk->v);
        if (v.t != T_INT && v.t != T_STR) {
            php_warning(vm, "array_flip(): Can only flip string and integer values, entry skipped");
            continue;
        }
        Value k;
        key_normalize(v, &k);
        arr_set(out, k, key_of(bk));
        decref(k);
    }
    return v_arr(out);
}

NATIVE(f_array_reverse) {
    AARG(a, 0, "array_reverse");
    bool pk = arg_bool(argc, argv, 1, false);
    Arr *out = arr_new(a->count);
    for (uint32_t i = a->used; i-- > 0;) {
        Bucket *bk = &a->b[i];
        if (bk->v.t == T_UNDEF) continue;
        if (bk->key) arr_set_str(out, bk->key, copy_val(bk->v));
        else if (pk) arr_set_int(out, bk->ik, copy_val(bk->v));
        else arr_push(out, copy_val(bk->v));
    }
    return v_arr(out);
}

static void slice_range(int64_t n, int64_t off, bool has_len, int64_t len, int64_t *a, int64_t *z) {
    if (off < 0) off = off + n < 0 ? 0 : off + n;
    if (off > n) off = n;
    int64_t e = n;
    if (has_len) e = len < 0 ? n + len : off + len;
    if (e > n) e = n;
    if (e < off) e = off;
    *a = off;
    *z = e;
}

NATIVE(f_array_slice) {
    AARG(a, 0, "array_slice");
    int64_t s, e;
    slice_range(a->count, arg_int(argc, argv, 1, 0), HAS(2), arg_int(argc, argv, 2, 0), &s, &e);
    bool pk = arg_bool(argc, argv, 3, false);
    Arr *out = arr_new(e - s);
    int64_t idx = 0;
    ARR_FOREACH(a, i, bk) {
        if (idx >= s && idx < e) {
            if (bk->key) arr_set_str(out, bk->key, copy_val(bk->v));
            else if (pk) arr_set_int(out, bk->ik, copy_val(bk->v));
            else arr_push(out, copy_val(bk->v));
        }
        idx++;
    }
    return v_arr(out);
}

NATIVE(f_array_splice) {
    Arr *a = ref_arr(vm, argv, argc, 0, "array_splice");
    if (!a) return v_null();
    int64_t s, e;
    slice_range(a->count, arg_int(argc, argv, 1, 0), HAS(2), arg_int(argc, argv, 2, 0), &s, &e);
    Arr *removed = arr_new(e - s), *out = arr_new(a->count);
    Value rep = ARG(3);
    int64_t idx = 0;
    bool inserted = false;
    ARR_FOREACH(a, i, bk) {
        if (idx == s && !inserted) {
            inserted = true;
            if (rep.t == T_ARR) ARR_FOREACH(rep.a, j, rb) arr_push(out, copy_val(rb->v));
            else if (argc > 3 && rep.t != T_NULL) arr_push(out, copy_val(rep));
        }
        if (idx >= s && idx < e) arr_push(removed, copy_val(bk->v));
        else if (bk->key) arr_set_str(out, bk->key, (incref(bk->v), bk->v));
        else arr_push(out, (incref(bk->v), bk->v));
        idx++;
    }
    if (!inserted) {
        if (rep.t == T_ARR) ARR_FOREACH(rep.a, j, rb) arr_push(out, copy_val(rb->v));
        else if (argc > 3 && rep.t != T_NULL) arr_push(out, copy_val(rep));
    }
    Value *t = ref_target(argv, 0);
    decref(*t);
    *t = v_arr(out);
    return v_arr(removed);
}

// --- callbacks ----------------------------------------------------------------------------------

NATIVE(f_array_map) {
    Value cb = ARG(0);
    if (argc < 2) {
        throw_error(vm, "ArgumentCountError", "array_map() expects at least 2 arguments, %d given", argc);
        return v_null();
    }
    if (argc == 2) {
        AARG(a, 1, "array_map");
        if (cb.t == T_NULL) return v_arr((a->rc++, a));
        Arr *out = arr_new(a->count);
        bool list = true;
        int64_t exp = 0;
        ARR_FOREACH(a, i, bk) if (bk->key || bk->ik != exp++) list = false;
        a->rc++;
        ARR_FOREACH(a, i, bk) {
            Value v = deref(bk->v), r;
            if (!vm_call(vm, cb, 1, &v, &r)) {
                decref(v_arr(out));
                decref(v_arr(a));
                return v_null();
            }
            if (bk->key) arr_set_str(out, bk->key, r);
            else if (list) arr_push(out, r);
            else arr_set_int(out, bk->ik, r);
        }
        decref(v_arr(a));
        return v_arr(out);
    }
    int n = argc - 1;
    uint32_t len = 0;
    for (int k = 0; k < n; k++) {
        Arr *a;
        if (!arg_array(vm, "array_map", argc, argv, k + 1, &a)) return v_null();
        if (a->count > len) len = a->count;
    }
    uint32_t *pos = xcalloc(n, sizeof(uint32_t));
    Value *args = xmalloc(sizeof(Value) * n);
    Arr *out = arr_new(len);
    for (uint32_t i = 0; i < len; i++) {
        for (int k = 0; k < n; k++) {
            Arr *a = ARG(k + 1).a;
            pos[k] = arr_next_live(a, pos[k]);
            args[k] = pos[k] < a->used ? deref(a->b[pos[k]++].v) : v_null();
        }
        Value r;
        if (cb.t == T_NULL) {
            Arr *t = arr_new(n);
            for (int k = 0; k < n; k++) arr_push(t, copy_val(args[k]));
            r = v_arr(t);
        } else if (!vm_call(vm, cb, n, args, &r)) {
            free(pos);
            free(args);
            decref(v_arr(out));
            return v_null();
        }
        arr_push(out, r);
    }
    free(pos);
    free(args);
    return v_arr(out);
}

NATIVE(f_array_filter) {
    AARG(a, 0, "array_filter");
    Value cb = ARG(1);
    int64_t mode = arg_int(argc, argv, 2, 0);
    Arr *out = arr_new(a->count);
    a->rc++;
    ARR_FOREACH(a, i, bk) {
        bool keep;
        if (cb.t == T_NULL) keep = to_bool(deref(bk->v));
        else {
            Value args[2], r;
            int n = 1;
            if (mode == 2) args[0] = key_of(bk); // ARRAY_FILTER_USE_KEY
            else if (mode == 1) args[0] = copy_val(bk->v), args[1] = key_of(bk), n = 2; // USE_BOTH
            else args[0] = copy_val(bk->v);
            bool ok = vm_call(vm, cb, n, args, &r);
            for (int k = 0; k < n; k++) decref(args[k]);
            if (!ok) {
                decref(v_arr(out));
                decref(v_arr(a));
                return v_null();
            }
            keep = to_bool(r);
            decref(r);
        }
        if (keep) {
            Value k = key_of(bk);
            arr_set(out, k, copy_val(bk->v));
            decref(k);
        }
    }
    decref(v_arr(a));
    return v_arr(out);
}

NATIVE(f_array_reduce) {
    AARG(a, 0, "array_reduce");
    Value acc = copy_val(ARG(2));
    a->rc++;
    ARR_FOREACH(a, i, bk) {
        Value args[2] = {acc, deref(bk->v)}, r;
        if (!vm_call(vm, ARG(1), 2, args, &r)) {
            decref(acc);
            decref(v_arr(a));
            return v_null();
        }
        decref(acc);
        acc = r;
    }
    decref(v_arr(a));
    return acc;
}

static bool walk(VM *vm, Value *slot, Value cb, bool rec, int argc, Value *argv) {
    Value *t = slot->t == T_REF ? &slot->r->v : slot;
    if (t->t != T_ARR) return true;
    Arr *a = arr_sep(t);
    for (uint32_t i = 0; i < a->used; i++) {
        if (a->b[i].v.t == T_UNDEF) continue;
        if (rec && deref(a->b[i].v).t == T_ARR) {
            if (!walk(vm, &a->b[i].v, cb, rec, argc, argv)) return false;
            a = t->a;
            continue;
        }
        Value args[3];
        args[0] = ref_of(&a->b[i].v);
        args[1] = key_of(&a->b[i]);
        int n = 2;
        if (argc > 2) args[2] = argv[2], n = 3;
        Value r;
        bool ok = vm_call(vm, cb, n, args, &r);
        decref(args[0]);
        decref(args[1]);
        a = t->a;
        if (i < a->used) unref_if_alone(&a->b[i].v);
        if (!ok) return false;
        decref(r);
    }
    return true;
}
NATIVE(f_array_walk) {
    if (!ref_arr(vm, argv, argc, 0, "array_walk")) return v_null();
    if (!walk(vm, ref_target(argv, 0), ARG(1), false, argc, argv)) return v_null();
    return v_bool(true);
}
NATIVE(f_array_walk_recursive) {
    if (!ref_arr(vm, argv, argc, 0, "array_walk_recursive")) return v_null();
    if (!walk(vm, ref_target(argv, 0), ARG(1), true, argc, argv)) return v_null();
    return v_bool(true);
}

NATIVE(f_usleep_dummy) { return v_null(); }

// --- searching ----------------------------------------------------------------------------------

NATIVE(f_in_array) {
    Value n = ARG(0);
    AARG(a, 1, "in_array");
    bool strict = arg_bool(argc, argv, 2, false);
    ARR_FOREACH(a, i, bk) if (strict ? strict_eq(deref(bk->v), n) : loose_eq(deref(bk->v), n)) return v_bool(true);
    return v_bool(false);
}
NATIVE(f_array_search) {
    Value n = ARG(0);
    AARG(a, 1, "array_search");
    bool strict = arg_bool(argc, argv, 2, false);
    ARR_FOREACH(a, i, bk) if (strict ? strict_eq(deref(bk->v), n) : loose_eq(deref(bk->v), n)) return key_of(bk);
    return v_bool(false);
}
NATIVE(f_array_key_exists) {
    Value k = ARG(0), a = ARG(1);
    if (a.t == T_OBJ) {
        Str *s = vm_to_str(vm, k);
        bool r = arr_get_str(a.o->props, s) != NULL;
        decref(v_str(s));
        return v_bool(r);
    }
    if (a.t != T_ARR) {
        throw_error(vm, "TypeError", "array_key_exists(): Argument #2 ($array) must be of type array, %s given", type_name(a));
        return v_null();
    }
    Value key;
    if (k.t == T_NULL) key = v_strc("");
    else if (!key_normalize(k, &key)) return v_bool(false);
    bool r = arr_get(a.a, key) != NULL;
    decref(key);
    return v_bool(r);
}
NATIVE(f_array_key_first) {
    AARG(a, 0, "array_key_first");
    uint32_t i = arr_next_live(a, 0);
    return i < a->used ? key_of(&a->b[i]) : v_null();
}
NATIVE(f_array_key_last) {
    AARG(a, 0, "array_key_last");
    for (uint32_t i = a->used; i-- > 0;)
        if (a->b[i].v.t != T_UNDEF) return key_of(&a->b[i]);
    return v_null();
}
NATIVE(f_array_is_list) {
    AARG(a, 0, "array_is_list");
    int64_t exp = 0;
    ARR_FOREACH(a, i, bk) if (bk->key || bk->ik != exp++) return v_bool(false);
    return v_bool(true);
}

NATIVE(f_array_unique) {
    AARG(a, 0, "array_unique");
    int64_t flags = arg_int(argc, argv, 1, 2);
    Arr *out = arr_new(a->count);
    ARR_FOREACH(a, i, bk) {
        Value v = deref(bk->v);
        bool dup = false;
        ARR_FOREACH(out, j, ob) {
            Value o = deref(ob->v);
            bool eq;
            if (flags == 2) { // SORT_STRING
                Str *x = vm_to_str(vm, v), *y = vm_to_str(vm, o);
                eq = str_eq(x, y);
                decref(v_str(x));
                decref(v_str(y));
            } else
                eq = loose_eq(v, o);
            if (eq) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            Value k = key_of(bk);
            arr_set(out, k, copy_val(v));
            decref(k);
        }
    }
    return v_arr(out);
}

NATIVE(f_array_count_values) {
    AARG(a, 0, "array_count_values");
    Arr *out = arr_new(a->count);
    ARR_FOREACH(a, i, bk) {
        Value v = deref(bk->v), k;
        if ((v.t != T_INT && v.t != T_STR) || !key_normalize(v, &k)) {
            php_warning(vm, "array_count_values(): Can only count string and integer values, entry skipped");
            continue;
        }
        Value *c = arr_get(out, k);
        if (c) c->i++;
        else arr_set(out, k, v_int(1));
        decref(k);
    }
    return v_arr(out);
}

NATIVE(f_array_fill) {
    int64_t start = arg_int(argc, argv, 0, 0), n = arg_int(argc, argv, 1, 0);
    if (n < 0) {
        throw_error(vm, "ValueError", "array_fill(): Argument #2 ($count) must be greater than or equal to 0");
        return v_null();
    }
    Arr *out = arr_new(n);
    for (int64_t i = 0; i < n; i++) arr_set_int(out, start + i, copy_val(ARG(2)));
    return v_arr(out);
}
NATIVE(f_array_fill_keys) {
    AARG(k, 0, "array_fill_keys");
    Arr *out = arr_new(k->count);
    ARR_FOREACH(k, i, bk) {
        Value key;
        if (!key_normalize(deref(bk->v), &key)) key = v_str(vm_to_str(vm, bk->v));
        arr_set(out, key, copy_val(ARG(1)));
        decref(key);
    }
    return v_arr(out);
}
NATIVE(f_array_pad) {
    AARG(a, 0, "array_pad");
    int64_t n = arg_int(argc, argv, 1, 0);
    int64_t absn = n < 0 ? -n : n;
    if (absn <= (int64_t)a->count) return v_arr((a->rc++, a));
    Arr *out = arr_new(absn);
    int64_t fill = absn - a->count;
    if (n < 0)
        for (int64_t i = 0; i < fill; i++) arr_push(out, copy_val(ARG(2)));
    merge_into(out, a);
    if (n > 0)
        for (int64_t i = 0; i < fill; i++) arr_push(out, copy_val(ARG(2)));
    return v_arr(out);
}
NATIVE(f_array_chunk) {
    AARG(a, 0, "array_chunk");
    int64_t n = arg_int(argc, argv, 1, 0);
    bool pk = arg_bool(argc, argv, 2, false);
    if (n < 1) {
        throw_error(vm, "ValueError", "array_chunk(): Argument #2 ($length) must be greater than 0");
        return v_null();
    }
    Arr *out = arr_new(a->count / n + 1), *cur = NULL;
    ARR_FOREACH(a, i, bk) {
        if (!cur) cur = arr_new(n);
        if (pk) {
            Value k = key_of(bk);
            arr_set(cur, k, copy_val(bk->v));
            decref(k);
        } else
            arr_push(cur, copy_val(bk->v));
        if ((int64_t)cur->count == n) {
            arr_push(out, v_arr(cur));
            cur = NULL;
        }
    }
    if (cur) arr_push(out, v_arr(cur));
    return v_arr(out);
}
NATIVE(f_array_column) {
    AARG(a, 0, "array_column");
    Value col = ARG(1), idx = ARG(2);
    Arr *out = arr_new(a->count);
    ARR_FOREACH(a, i, bk) {
        Value row = deref(bk->v);
        Value *v = NULL, *k = NULL;
        Value vv = v_undef();
        if (row.t == T_ARR) {
            if (col.t != T_NULL) {
                Value key;
                if (key_normalize(col, &key)) {
                    v = arr_get(row.a, key);
                    decref(key);
                }
            }
            if (idx.t != T_NULL) {
                Value key;
                if (key_normalize(idx, &key)) {
                    k = arr_get(row.a, key);
                    decref(key);
                }
            }
        } else if (row.t == T_OBJ) {
            if (col.t != T_NULL) {
                Str *s = vm_to_str(vm, col);
                v = arr_get_str(row.o->props, s);
                decref(v_str(s));
            }
            if (idx.t != T_NULL) {
                Str *s = vm_to_str(vm, idx);
                k = arr_get_str(row.o->props, s);
                decref(v_str(s));
            }
        } else
            continue;
        if (col.t == T_NULL) vv = copy_val(row);
        else if (v) vv = copy_val(*v);
        else continue;
        Value key;
        if (k && key_normalize(deref(*k), &key)) {
            arr_set(out, key, vv);
            decref(key);
        } else
            arr_push(out, vv);
    }
    return v_arr(out);
}

static bool val_eq_str(VM *vm, Value a, Value b) {
    Str *x = vm_to_str(vm, a), *y = vm_to_str(vm, b);
    bool r = str_eq(x, y);
    decref(v_str(x));
    decref(v_str(y));
    return r;
}

// diff/intersect: mode bit 1 compares keys, bit 2 compares values; intersect keeps matches
static Value set_op(VM *vm, int argc, Value *argv, int mode, bool intersect, const char *fn) {
    AARG(a, 0, fn);
    for (int k = 1; k < argc; k++) {
        Arr *o;
        if (!arg_array(vm, fn, argc, argv, k, &o)) return v_null();
    }
    Arr *out = arr_new(a->count);
    ARR_FOREACH(a, i, bk) {
        bool in_all = true, in_any = false;
        Value key = key_of(bk);
        for (int k = 1; k < argc; k++) {
            Arr *o = ARG(k).a;
            bool found = false;
            if (mode == 1) found = arr_get(o, key) != NULL;
            else if (mode == 3) {
                Value *ov = arr_get(o, key);
                found = ov && val_eq_str(vm, *ov, bk->v);
            } else
                ARR_FOREACH(o, j, ob) if (val_eq_str(vm, ob->v, bk->v)) {
                    found = true;
                    break;
                }
            if (found) in_any = true;
            else in_all = false;
        }
        if (intersect ? in_all : !in_any) arr_set(out, key, copy_val(bk->v));
        decref(key);
    }
    return v_arr(out);
}
NATIVE(f_array_diff) { return set_op(vm, argc, argv, 2, false, "array_diff"); }
NATIVE(f_array_diff_key) { return set_op(vm, argc, argv, 1, false, "array_diff_key"); }
NATIVE(f_array_diff_assoc) { return set_op(vm, argc, argv, 3, false, "array_diff_assoc"); }
NATIVE(f_array_intersect) { return set_op(vm, argc, argv, 2, true, "array_intersect"); }
NATIVE(f_array_intersect_key) { return set_op(vm, argc, argv, 1, true, "array_intersect_key"); }
NATIVE(f_array_intersect_assoc) { return set_op(vm, argc, argv, 3, true, "array_intersect_assoc"); }

static Value sum_prod(VM *vm, int argc, Value *argv, bool prod) {
    AARG(a, 0, prod ? "array_product" : "array_sum");
    Value acc = v_int(prod ? 1 : 0);
    ARR_FOREACH(a, i, bk) {
        Value v = deref(bk->v);
        if (v.t == T_ARR || v.t == T_OBJ) {
            php_warning(vm, "%s(): Addition is not supported on type %s", prod ? "array_product" : "array_sum", type_name(v));
            continue;
        }
        bool ok;
        Value n = to_number(v, &ok);
        if (acc.t == T_INT && n.t == T_INT) {
            int64_t r;
            if (prod ? !__builtin_mul_overflow(acc.i, n.i, &r) : !__builtin_add_overflow(acc.i, n.i, &r)) {
                acc.i = r;
                continue;
            }
        }
        double d = prod ? to_float(acc) * to_float(n) : to_float(acc) + to_float(n);
        acc = v_float(d);
    }
    return acc;
}
NATIVE(f_array_sum) { return sum_prod(vm, argc, argv, false); }
NATIVE(f_array_product) { return sum_prod(vm, argc, argv, true); }

// --- stack and queue ----------------------------------------------------------------------------

NATIVE(f_array_push) {
    Arr *a = ref_arr(vm, argv, argc, 0, "array_push");
    if (!a) return v_null();
    for (int i = 1; i < argc; i++) arr_push(a, copy_val(argv[i]));
    return v_int(a->count);
}
NATIVE(f_array_pop) {
    Arr *a = ref_arr(vm, argv, argc, 0, "array_pop");
    if (!a || !a->count) return v_null();
    uint32_t i = a->used;
    while (i-- > 0 && a->b[i].v.t == T_UNDEF) {}
    Value v = copy_val(a->b[i].v);
    Value k = key_of(&a->b[i]);
    arr_del(a, k);
    decref(k);
    // the next index goes back down
    int64_t mx = -1;
    ARR_FOREACH(a, j, bk) if (!bk->key && bk->ik > mx) mx = bk->ik;
    a->next_index = mx + 1;
    a->pos = 0;
    return v;
}
NATIVE(f_array_shift) {
    Arr *a = ref_arr(vm, argv, argc, 0, "array_shift");
    if (!a || !a->count) return v_null();
    uint32_t i = arr_next_live(a, 0);
    Value v = copy_val(a->b[i].v);
    Value k = key_of(&a->b[i]);
    arr_del(a, k);
    decref(k);
    arr_reindex(a);
    a->pos = 0;
    return v;
}
NATIVE(f_array_unshift) {
    Arr *a = ref_arr(vm, argv, argc, 0, "array_unshift");
    if (!a) return v_null();
    Arr *out = arr_new(a->count + argc);
    for (int i = 1; i < argc; i++) arr_push(out, copy_val(argv[i]));
    merge_into(out, a);
    Value *t = ref_target(argv, 0);
    decref(*t);
    *t = v_arr(out);
    return v_int(out->count);
}

NATIVE(f_range) {
    Value s = ARG(0), e = ARG(1);
    Arr *out = arr_new(16);
    if (s.t == T_STR && e.t == T_STR && s.s->len >= 1 && e.s->len >= 1 && !isdigit((uint8_t)s.s->data[0]) &&
        !isdigit((uint8_t)e.s->data[0])) {
        int a = (uint8_t)s.s->data[0], b = (uint8_t)e.s->data[0];
        int step = argc > 2 ? (int)llabs(arg_int(argc, argv, 2, 1)) : 1;
        if (!step) step = 1;
        if (a <= b)
            for (int c = a; c <= b; c += step) arr_push(out, v_str(str_new((char[]){(char)c}, 1)));
        else
            for (int c = a; c >= b; c -= step) arr_push(out, v_str(str_new((char[]){(char)c}, 1)));
        return v_arr(out);
    }
    bool ok;
    Value sn = to_number(s, &ok), en = to_number(e, &ok);
    Value st = argc > 2 ? to_number(ARG(2), &ok) : v_int(1);
    bool fl = sn.t == T_FLOAT || en.t == T_FLOAT || st.t == T_FLOAT;
    if (fl) {
        double a = to_float(sn), b = to_float(en), d = fabs(to_float(st));
        if (d == 0) {
            throw_error(vm, "ValueError", "range(): Argument #3 ($step) cannot be 0");
            decref(v_arr(out));
            return v_null();
        }
        int64_t n = (int64_t)floor(fabs(b - a) / d + 1e-9);
        for (int64_t i = 0; i <= n; i++) arr_push(out, v_float(a <= b ? a + i * d : a - i * d));
        return v_arr(out);
    }
    int64_t a = sn.i, b = en.i, d = st.i < 0 ? -st.i : st.i;
    if (d == 0) {
        throw_error(vm, "ValueError", "range(): Argument #3 ($step) cannot be 0");
        decref(v_arr(out));
        return v_null();
    }
    if (a <= b)
        for (int64_t i = a; i <= b; i += d) {
            arr_push(out, v_int(i));
            if (i > INT64_MAX - d) break;
        }
    else
        for (int64_t i = a; i >= b; i -= d) {
            arr_push(out, v_int(i));
            if (i < INT64_MIN + d) break;
        }
    return v_arr(out);
}

// --- sorting ------------------------------------------------------------------------------------

typedef struct {
    VM *vm;
    Value cb;     // user comparison, or T_UNDEF
    int flags;    // SORT_*
    bool by_key;  // compare keys
    bool reverse;
    bool failed;
} SortCtx;

static int cmp_flags(VM *vm, Value a, Value b, int flags) {
    a = deref(a);
    b = deref(b);
    int base = flags & ~8;
    bool icase = flags & 8;
    if (base == 1) { // SORT_NUMERIC
        double x = to_float(a), y = to_float(b);
        return x < y ? -1 : x > y;
    }
    if (base == 2 || base == 6) { // SORT_STRING, SORT_NATURAL
        Str *x = vm_to_str(vm, a), *y = vm_to_str(vm, b);
        int c;
        if (base == 6) c = natcmp(x->data, y->data, icase);
        else if (icase) c = strcasecmp(x->data, y->data);
        else {
            size_t n = x->len < y->len ? x->len : y->len;
            c = memcmp(x->data, y->data, n);
            if (!c) c = x->len < y->len ? -1 : x->len > y->len;
        }
        decref(v_str(x));
        decref(v_str(y));
        return c < 0 ? -1 : c > 0;
    }
    return compare(a, b);
}

static int sort_cmp(SortCtx *c, Bucket *x, Bucket *y) {
    if (c->failed) return 0;
    Value a, b;
    if (c->by_key) {
        a = x->key ? v_str(x->key) : v_int(x->ik);
        b = y->key ? v_str(y->key) : v_int(y->ik);
    } else {
        a = deref(x->v);
        b = deref(y->v);
    }
    int r;
    if (c->cb.t != T_UNDEF) {
        Value args[2] = {a, b}, out;
        if (!vm_call(c->vm, c->cb, 2, args, &out)) {
            c->failed = true;
            return 0;
        }
        if (out.t == T_FLOAT) r = out.d < 0 ? -1 : out.d > 0;
        else if (out.t == T_BOOL) r = out.b ? 1 : 0;
        else r = (int)(to_int(out) < 0 ? -1 : to_int(out) > 0);
        decref(out);
    } else
        r = cmp_flags(c->vm, a, b, c->flags);
    return c->reverse ? -r : r;
}

static void msort(SortCtx *c, Bucket *v, Bucket *tmp, size_t n) {
    if (n < 2) return;
    if (n <= 8) { // insertion sort (stable)
        for (size_t i = 1; i < n; i++) {
            Bucket x = v[i];
            size_t j = i;
            while (j > 0 && sort_cmp(c, &v[j - 1], &x) > 0) {
                v[j] = v[j - 1];
                j--;
            }
            v[j] = x;
        }
        return;
    }
    size_t h = n / 2;
    msort(c, v, tmp, h);
    msort(c, v + h, tmp, n - h);
    if (sort_cmp(c, &v[h - 1], &v[h]) <= 0) return;
    memcpy(tmp, v, sizeof(Bucket) * h);
    size_t i = 0, j = h, k = 0;
    while (i < h && j < n) v[k++] = sort_cmp(c, &v[j], &tmp[i]) < 0 ? v[j++] : tmp[i++];
    while (i < h) v[k++] = tmp[i++];
}

// sorts the array in argument 0; keep: keep keys; by_key; cb: user comparison
static Value do_sort(VM *vm, int argc, Value *argv, const char *fn, bool keep, bool by_key, bool reverse, Value cb) {
    Arr *a = ref_arr(vm, argv, argc, 0, fn);
    if (!a) return v_null();
    size_t n = a->count;
    Bucket *v = xmalloc(sizeof(Bucket) * (n + 1)), *tmp = xmalloc(sizeof(Bucket) * (n / 2 + 1));
    size_t k = 0;
    ARR_FOREACH(a, i, bk) {
        v[k] = *bk;
        incref(v[k].v);
        if (v[k].key) v[k].key->rc++;
        k++;
    }
    SortCtx c = {vm, cb, cb.t == T_UNDEF ? (int)arg_int(argc, argv, 1, 0) : 0, by_key, reverse, false};
    msort(&c, v, tmp, n);
    free(tmp);
    if (c.failed) {
        for (size_t i = 0; i < n; i++) {
            decref(v[i].v);
            if (v[i].key) decref(v_str(v[i].key));
        }
        free(v);
        return v_null();
    }
    Arr *out = arr_new(n);
    for (size_t i = 0; i < n; i++) {
        if (keep) {
            if (v[i].key) {
                arr_set_str(out, v[i].key, v[i].v);
                decref(v_str(v[i].key));
            } else
                arr_set_int(out, v[i].ik, v[i].v);
        } else {
            arr_push(out, v[i].v);
            if (v[i].key) decref(v_str(v[i].key));
        }
    }
    free(v);
    Value *t = ref_target(argv, 0);
    decref(*t);
    *t = v_arr(out);
    return v_bool(true);
}

NATIVE(f_sort) { return do_sort(vm, argc, argv, "sort", false, false, false, v_undef()); }
NATIVE(f_rsort) { return do_sort(vm, argc, argv, "rsort", false, false, true, v_undef()); }
NATIVE(f_usort) { return do_sort(vm, argc, argv, "usort", false, false, false, ARG(1)); }
NATIVE(f_asort) { return do_sort(vm, argc, argv, "asort", true, false, false, v_undef()); }
NATIVE(f_arsort) { return do_sort(vm, argc, argv, "arsort", true, false, true, v_undef()); }
NATIVE(f_uasort) { return do_sort(vm, argc, argv, "uasort", true, false, false, ARG(1)); }
NATIVE(f_ksort) { return do_sort(vm, argc, argv, "ksort", true, true, false, v_undef()); }
NATIVE(f_krsort) { return do_sort(vm, argc, argv, "krsort", true, true, true, v_undef()); }
NATIVE(f_uksort) { return do_sort(vm, argc, argv, "uksort", true, true, false, ARG(1)); }
NATIVE(f_natsort) {
    Value args[2] = {argv[0], v_int(6)};
    return do_sort(vm, 2, args, "natsort", true, false, false, v_undef());
}
NATIVE(f_natcasesort) {
    Value args[2] = {argv[0], v_int(14)};
    return do_sort(vm, 2, args, "natcasesort", true, false, false, v_undef());
}

NATIVE(f_shuffle) {
    Arr *a = ref_arr(vm, argv, argc, 0, "shuffle");
    if (!a) return v_null();
    size_t n = a->count;
    Value *v = xmalloc(sizeof(Value) * (n + 1));
    size_t k = 0;
    ARR_FOREACH(a, i, bk) v[k++] = copy_val(bk->v);
    for (size_t i = n; i > 1; i--) {
        size_t j = (size_t)php_rand_range(vm, 0, i - 1);
        Value t = v[i - 1];
        v[i - 1] = v[j];
        v[j] = t;
    }
    Arr *out = arr_new(n);
    for (size_t i = 0; i < n; i++) arr_push(out, v[i]);
    free(v);
    Value *t = ref_target(argv, 0);
    decref(*t);
    *t = v_arr(out);
    return v_bool(true);
}

NATIVE(f_array_rand) {
    AARG(a, 0, "array_rand");
    int64_t n = arg_int(argc, argv, 1, 1);
    if (!a->count || n < 1 || n > (int64_t)a->count) {
        throw_error(vm, "ValueError", "array_rand(): Argument #2 ($num) must be between 1 and the number of elements in argument #1 ($array)");
        return v_null();
    }
    if (n == 1) {
        int64_t pick = php_rand_range(vm, 0, a->count - 1), idx = 0;
        ARR_FOREACH(a, i, bk) if (idx++ == pick) return key_of(bk);
    }
    // choose n keys keeping order
    Arr *out = arr_new(n);
    int64_t left = a->count, need = n;
    ARR_FOREACH(a, i, bk) {
        if (php_rand_range(vm, 0, left - 1) < need) {
            arr_push(out, key_of(bk));
            need--;
        }
        left--;
    }
    return v_arr(out);
}

NATIVE(f_array_multisort) {
    // the common case: one array
    return do_sort(vm, 1, argv, "array_multisort", false, false, false, v_undef());
}

// --- the internal pointer -----------------------------------------------------------------------

static Arr *ptr_arr(Value *argv, int argc) {
    if (!argc) return NULL;
    Value v = deref(argv[0]);
    if (v.t == T_ARR) return v.a;
    if (v.t == T_OBJ) return v.o->props;
    return NULL;
}
NATIVE(f_current) {
    Arr *a = ptr_arr(argv, argc);
    if (!a) return v_bool(false);
    uint32_t i = arr_next_live(a, a->pos);
    return i < a->used ? copy_val(a->b[i].v) : v_bool(false);
}
NATIVE(f_key) {
    Arr *a = ptr_arr(argv, argc);
    if (!a) return v_null();
    uint32_t i = arr_next_live(a, a->pos);
    return i < a->used ? key_of(&a->b[i]) : v_null();
}
NATIVE(f_next) {
    Arr *a = ptr_arr(argv, argc);
    if (!a) return v_bool(false);
    uint32_t i = arr_next_live(a, a->pos);
    if (i < a->used) i = arr_next_live(a, i + 1);
    a->pos = i;
    return i < a->used ? copy_val(a->b[i].v) : v_bool(false);
}
NATIVE(f_prev) {
    Arr *a = ptr_arr(argv, argc);
    if (!a) return v_bool(false);
    uint32_t i = arr_next_live(a, a->pos);
    while (i-- > 0)
        if (a->b[i].v.t != T_UNDEF) {
            a->pos = i;
            return copy_val(a->b[i].v);
        }
    a->pos = a->used;
    return v_bool(false);
}
NATIVE(f_reset) {
    Arr *a = ptr_arr(argv, argc);
    if (!a) return v_bool(false);
    a->pos = arr_next_live(a, 0);
    return a->pos < a->used ? copy_val(a->b[a->pos].v) : v_bool(false);
}
NATIVE(f_end) {
    Arr *a = ptr_arr(argv, argc);
    if (!a) return v_bool(false);
    for (uint32_t i = a->used; i-- > 0;)
        if (a->b[i].v.t != T_UNDEF) {
            a->pos = i;
            return copy_val(a->b[i].v);
        }
    return v_bool(false);
}

static const NativeDef arr_defs[] = {
    {"count", f_count}, {"sizeof", f_count}, {"array_keys", f_array_keys}, {"array_values", f_array_values},
    {"array_merge", f_array_merge}, {"array_merge_recursive", f_array_merge_recursive},
    {"array_replace", f_array_replace}, {"array_combine", f_array_combine}, {"array_flip", f_array_flip},
    {"array_reverse", f_array_reverse}, {"array_slice", f_array_slice}, {"array_splice", f_array_splice, 1},
    {"array_map", f_array_map}, {"array_filter", f_array_filter}, {"array_reduce", f_array_reduce},
    {"array_walk", f_array_walk, 1}, {"array_walk_recursive", f_array_walk_recursive, 1}, {"in_array", f_in_array},
    {"array_search", f_array_search}, {"array_key_exists", f_array_key_exists}, {"key_exists", f_array_key_exists},
    {"array_key_first", f_array_key_first}, {"array_key_last", f_array_key_last}, {"array_is_list", f_array_is_list},
    {"array_unique", f_array_unique}, {"array_count_values", f_array_count_values}, {"array_fill", f_array_fill},
    {"array_fill_keys", f_array_fill_keys}, {"array_pad", f_array_pad}, {"array_chunk", f_array_chunk},
    {"array_column", f_array_column}, {"array_diff", f_array_diff}, {"array_diff_key", f_array_diff_key},
    {"array_diff_assoc", f_array_diff_assoc}, {"array_intersect", f_array_intersect},
    {"array_intersect_key", f_array_intersect_key}, {"array_intersect_assoc", f_array_intersect_assoc},
    {"array_sum", f_array_sum}, {"array_product", f_array_product}, {"array_push", f_array_push, 1},
    {"array_pop", f_array_pop, 1}, {"array_shift", f_array_shift, 1}, {"array_unshift", f_array_unshift, 1},
    {"range", f_range}, {"sort", f_sort, 1}, {"rsort", f_rsort, 1}, {"usort", f_usort, 1}, {"asort", f_asort, 1},
    {"arsort", f_arsort, 1}, {"uasort", f_uasort, 1}, {"ksort", f_ksort, 1}, {"krsort", f_krsort, 1},
    {"uksort", f_uksort, 1}, {"natsort", f_natsort, 1}, {"natcasesort", f_natcasesort, 1}, {"shuffle", f_shuffle, 1},
    {"array_rand", f_array_rand}, {"array_multisort", f_array_multisort, 1}, {"current", f_current},
    {"pos", f_current}, {"key", f_key}, {"next", f_next, 1}, {"prev", f_prev, 1}, {"reset", f_reset, 1},
    {"end", f_end, 1}, {NULL, NULL},
};

void register_lib_arr(VM *vm) {
    (void)f_usleep_dummy;
    register_table(vm, arr_defs);
    define_const(vm, "COUNT_NORMAL", v_int(0));
    define_const(vm, "COUNT_RECURSIVE", v_int(1));
    define_const(vm, "SORT_REGULAR", v_int(0));
    define_const(vm, "SORT_NUMERIC", v_int(1));
    define_const(vm, "SORT_STRING", v_int(2));
    define_const(vm, "SORT_LOCALE_STRING", v_int(5));
    define_const(vm, "SORT_NATURAL", v_int(6));
    define_const(vm, "SORT_FLAG_CASE", v_int(8));
    define_const(vm, "SORT_ASC", v_int(4));
    define_const(vm, "SORT_DESC", v_int(3));
    define_const(vm, "ARRAY_FILTER_USE_KEY", v_int(2));
    define_const(vm, "ARRAY_FILTER_USE_BOTH", v_int(1));
}
