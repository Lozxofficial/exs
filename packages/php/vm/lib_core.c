// Built-in functions: output, types, math, classes, and the runtime.
#include "lib.h"
#include <time.h>
#include <unistd.h>

bool arg_array(VM *vm, const char *fn, int argc, Value *argv, int i, Arr **out) {
    Value v = ARG(i);
    if (v.t != T_ARR) {
        throw_error(vm, "TypeError", "%s(): Argument #%d must be of type array, %s given", fn, i + 1, type_name(v));
        return false;
    }
    *out = v.a;
    return true;
}

// --- output -------------------------------------------------------------------------------------

NATIVE(f_var_dump) {
    for (int i = 0; i < argc; i++) {
        Buf b = {0};
        var_dump(vm, &b, argv[i], 0);
        out_write(vm, b.s, b.len);
        free(b.s);
    }
    return v_null();
}

NATIVE(f_print_r) {
    Buf b = {0};
    print_r(vm, &b, ARG(0), 0);
    if (arg_bool(argc, argv, 1, false)) return v_str(buf_str(&b));
    out_write(vm, b.s ? b.s : "", b.len);
    free(b.s);
    return v_bool(true);
}

NATIVE(f_var_export) {
    Buf b = {0};
    var_export(vm, &b, ARG(0), 0);
    if (arg_bool(argc, argv, 1, false)) return v_str(buf_str(&b));
    out_write(vm, b.s ? b.s : "", b.len);
    free(b.s);
    return v_null();
}

static int json_error;

NATIVE(f_json_encode) {
    Buf b = {0};
    int flags = (int)arg_int(argc, argv, 1, 0);
    bool ok = json_encode(vm, &b, ARG(0), flags, 0);
    if (vm->exception.t != T_UNDEF) {
        free(b.s);
        return v_null();
    }
    json_error = ok ? 0 : 7;
    if (!ok && !(flags & 512)) {
        free(b.s);
        if (flags & 4194304) throw_error(vm, "JsonException", "Inf and NaN cannot be JSON encoded");
        return v_bool(false);
    }
    return v_str(buf_str(&b));
}

NATIVE(f_json_decode) {
    Str *s = arg_str(vm, argc, argv, 0);
    bool assoc = arg_bool(argc, argv, 1, false);
    int flags = (int)arg_int(argc, argv, 3, 0);
    if (flags & 1) assoc = true; // JSON_OBJECT_AS_ARRAY
    bool ok;
    Value r = json_decode(vm, s->data, s->len, assoc, &ok);
    decref(v_str(s));
    json_error = ok ? 0 : 4;
    if (!ok && (flags & 4194304)) throw_error(vm, "JsonException", "Syntax error");
    return r;
}

NATIVE(f_json_last_error) { return v_int(json_error); }
NATIVE(f_json_last_error_msg) {
    return v_strc(json_error == 0 ? "No error" : json_error == 4 ? "Syntax error" : "Inf and NaN cannot be JSON encoded");
}

NATIVE(f_ob_start) {
    if (vm->nob == vm->capob) {
        vm->capob = vm->capob ? vm->capob * 2 : 4;
        vm->ob = xrealloc(vm->ob, sizeof(OutBuf) * vm->capob);
    }
    vm->ob[vm->nob++] = (OutBuf){0};
    return v_bool(true);
}

static Value ob_take(VM *vm, bool flush) {
    if (!vm->nob) return v_bool(false);
    OutBuf b = vm->ob[--vm->nob];
    Value r = v_str(str_new(b.s ? b.s : "", b.len));
    if (flush) out_write(vm, b.s ? b.s : "", b.len);
    free(b.s);
    return r;
}

NATIVE(f_ob_get_clean) { return ob_take(vm, false); }
NATIVE(f_ob_end_clean) {
    Value r = ob_take(vm, false);
    bool ok = r.t == T_STR;
    decref(r);
    return v_bool(ok);
}
NATIVE(f_ob_end_flush) {
    Value r = ob_take(vm, true);
    bool ok = r.t == T_STR;
    decref(r);
    return v_bool(ok);
}
NATIVE(f_ob_get_flush) { return ob_take(vm, true); }
NATIVE(f_ob_get_contents) {
    if (!vm->nob) return v_bool(false);
    OutBuf *b = &vm->ob[vm->nob - 1];
    return v_str(str_new(b->s ? b->s : "", b->len));
}
NATIVE(f_ob_get_level) { return v_int(vm->nob); }
NATIVE(f_ob_get_length) { return vm->nob ? v_int((int64_t)vm->ob[vm->nob - 1].len) : v_bool(false); }
NATIVE(f_flush) {
    if (!vm->nob) out_flush(vm);
    return v_null();
}

NATIVE(f_printf) {
    Value s = php_sprintf(vm, "printf", argc, argv);
    if (s.t != T_STR) return s;
    out_str(vm, s.s);
    int64_t n = (int64_t)s.s->len;
    decref(s);
    return v_int(n);
}

NATIVE(f_sprintf) { return php_sprintf(vm, "sprintf", argc, argv); }

static Value vformat(VM *vm, int argc, Value *argv, const char *name) {
    Value a = ARG(1);
    int n = a.t == T_ARR ? (int)a.a->count : 0;
    Value *args = xmalloc(sizeof(Value) * (n + 1));
    args[0] = ARG(0);
    int k = 1;
    if (a.t == T_ARR) ARR_FOREACH(a.a, i, bk) args[k++] = bk->v;
    Value r = php_sprintf(vm, name, k, args);
    free(args);
    return r;
}

NATIVE(f_vsprintf) { return vformat(vm, argc, argv, "vsprintf"); }
NATIVE(f_vprintf) {
    Value s = vformat(vm, argc, argv, "vprintf");
    if (s.t != T_STR) return s;
    out_str(vm, s.s);
    int64_t n = (int64_t)s.s->len;
    decref(s);
    return v_int(n);
}

// --- types --------------------------------------------------------------------------------------

NATIVE(f_gettype) { return v_strc(type_name_dbg(ARG(0))); }
NATIVE(f_get_debug_type) {
    Value v = ARG(0);
    if (v.t == T_OBJ) return v_str((v.o->cls->name->rc++, v.o->cls->name));
    return v_strc(type_name(v));
}
NATIVE(f_is_int) { return v_bool(ARG(0).t == T_INT); }
NATIVE(f_is_float) { return v_bool(ARG(0).t == T_FLOAT); }
NATIVE(f_is_string) { return v_bool(ARG(0).t == T_STR); }
NATIVE(f_is_bool) { return v_bool(ARG(0).t == T_BOOL); }
NATIVE(f_is_array) { return v_bool(ARG(0).t == T_ARR); }
NATIVE(f_is_object) { return v_bool(ARG(0).t == T_OBJ); }
NATIVE(f_is_null) { Value v = ARG(0); return v_bool(v.t == T_NULL || v.t == T_UNDEF); }
NATIVE(f_is_resource) { return v_bool(ARG(0).t == T_RES); }
NATIVE(f_is_scalar) {
    Value v = ARG(0);
    return v_bool(v.t == T_INT || v.t == T_FLOAT || v.t == T_STR || v.t == T_BOOL);
}
NATIVE(f_is_numeric) {
    Value v = ARG(0);
    if (v.t == T_INT || v.t == T_FLOAT) return v_bool(true);
    if (v.t != T_STR) return v_bool(false);
    int64_t i;
    double d;
    // trailing whitespace is allowed, leading too
    return v_bool(numeric_str(v.s->data, v.s->len, &i, &d, false) != 0);
}
NATIVE(f_is_callable) { return v_bool(callable_ok(vm, ARG(0))); }
NATIVE(f_is_iterable) {
    Value v = ARG(0);
    return v_bool(v.t == T_ARR || (v.t == T_OBJ && (class_is(v.o->cls, vm->iterator_class) ||
                                                    class_is(v.o->cls, vm->aggregate_class) ||
                                                    v.o->cls == vm->generator_class)));
}
NATIVE(f_is_countable) {
    Value v = ARG(0);
    return v_bool(v.t == T_ARR || (v.t == T_OBJ && class_is(v.o->cls, vm->countable)));
}
NATIVE(f_intval) {
    Value v = ARG(0);
    int64_t base = arg_int(argc, argv, 1, 10);
    if (v.t == T_STR && base != 10) {
        const char *s = v.s->data;
        while (isspace((uint8_t)*s)) s++;
        bool neg = *s == '-';
        if (*s == '-' || *s == '+') s++;
        if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        else if (base == 8 && s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) s += 2;
        else if (base == 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) s += 2;
        else if (base == 0) {
            if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) base = 16, s += 2;
            else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) base = 2, s += 2;
            else if (s[0] == '0') base = 8;
            else base = 10;
        }
        int64_t r = strtoll(s, NULL, (int)base);
        return v_int(neg ? -r : r);
    }
    return v_int(to_int(v));
}
NATIVE(f_floatval) { return v_float(to_float(ARG(0))); }
NATIVE(f_boolval) { return v_bool(to_bool(ARG(0))); }
NATIVE(f_strval) { return v_str(arg_str(vm, argc, argv, 0)); }
NATIVE(f_settype) {
    Value *t = ref_target(argv, 0);
    Str *ty = arg_str(vm, argc, argv, 1);
    Value nv;
    const char *s = ty->data;
    if (!strcmp(s, "int") || !strcmp(s, "integer")) nv = v_int(to_int(*t));
    else if (!strcmp(s, "float") || !strcmp(s, "double")) nv = v_float(to_float(*t));
    else if (!strcmp(s, "string")) nv = v_str(vm_to_str(vm, *t));
    else if (!strcmp(s, "bool") || !strcmp(s, "boolean")) nv = v_bool(to_bool(*t));
    else if (!strcmp(s, "array")) {
        if (t->t == T_ARR) nv = copy_val(*t);
        else {
            Arr *a = arr_new(1);
            if (t->t != T_NULL && t->t != T_UNDEF) arr_push(a, copy_val(*t));
            nv = v_arr(a);
        }
    } else if (!strcmp(s, "null")) nv = v_null();
    else {
        decref(v_str(ty));
        return v_bool(false);
    }
    decref(v_str(ty));
    Value old = *t;
    *t = nv;
    decref(old);
    return v_bool(true);
}

// --- math ---------------------------------------------------------------------------------------

static Value num_arg(VM *vm, int argc, Value *argv, int i, const char *fn) {
    Value v = ARG(i);
    if (v.t == T_INT || v.t == T_FLOAT) return v;
    if (v.t == T_STR) {
        int64_t n;
        double d;
        int r = numeric_str(v.s->data, v.s->len, &n, &d, false);
        if (r == 1) return v_int(n);
        if (r == 2) return v_float(d);
        throw_error(vm, "TypeError", "%s(): Argument #%d ($num) must be of type int|float, string given", fn, i + 1);
        return v_int(0);
    }
    if (v.t == T_BOOL || v.t == T_NULL) return v_int(to_int(v));
    throw_error(vm, "TypeError", "%s(): Argument #%d ($num) must be of type int|float, %s given", fn, i + 1, type_name(v));
    return v_int(0);
}

NATIVE(f_abs) {
    Value v = num_arg(vm, argc, argv, 0, "abs");
    if (v.t == T_INT) return v.i == INT64_MIN ? v_float(-(double)v.i) : v_int(v.i < 0 ? -v.i : v.i);
    return v_float(fabs(v.d));
}
NATIVE(f_ceil) { return v_float(ceil(to_float(num_arg(vm, argc, argv, 0, "ceil")))); }
NATIVE(f_floor) { return v_float(floor(to_float(num_arg(vm, argc, argv, 0, "floor")))); }

double php_round(double value, int places) {
    if (isnan(value) || isinf(value)) return value;
    double f = pow(10.0, places < 0 ? -places : places);
    double tmp = places >= 0 ? value * f : value / f;
    if (isinf(tmp)) return value;
    // pre-round to 15 significant digits so 1.005 * 100 = 100.49999... rounds as 100.5
    char buf[40];
    snprintf(buf, sizeof(buf), "%.15e", tmp);
    double pre = strtod(buf, NULL);
    double r = pre >= 0 ? floor(pre + 0.5) : ceil(pre - 0.5);
    r = places >= 0 ? r / f : r * f;
    // make the result exact in decimal where possible
    if (places > 0 && places < 15) {
        snprintf(buf, sizeof(buf), "%.*f", places, r);
        r = strtod(buf, NULL);
    }
    return r;
}

NATIVE(f_round) {
    Value v = num_arg(vm, argc, argv, 0, "round");
    int places = (int)arg_int(argc, argv, 1, 0);
    if (v.t == T_INT && places >= 0) return v_float((double)v.i);
    return v_float(php_round(to_float(v), places));
}
NATIVE(f_sqrt) { return v_float(sqrt(to_float(ARG(0)))); }
NATIVE(f_pow) {
    Value r;
    Value b = num_arg(vm, argc, argv, 0, "pow"), e = num_arg(vm, argc, argv, 1, "pow");
    if (b.t == T_INT && e.t == T_INT && e.i >= 0) {
        int64_t acc = 1, base = b.i, x = e.i;
        bool over = false;
        while (x > 0) {
            if ((x & 1) && __builtin_mul_overflow(acc, base, &acc)) { over = true; break; }
            x >>= 1;
            if (x && __builtin_mul_overflow(base, base, &base)) { over = true; break; }
        }
        if (!over) return v_int(acc);
    }
    r = v_float(pow(to_float(b), to_float(e)));
    return r;
}
NATIVE(f_intdiv) {
    int64_t a = arg_int(argc, argv, 0, 0), b = arg_int(argc, argv, 1, 1);
    if (b == 0) {
        throw_error(vm, "DivisionByZeroError", "Division by zero");
        return v_null();
    }
    if (a == INT64_MIN && b == -1) {
        throw_error(vm, "ArithmeticError", "Division of PHP_INT_MIN by -1 is not an integer");
        return v_null();
    }
    return v_int(a / b);
}
NATIVE(f_fmod) { return v_float(fmod(arg_float(argc, argv, 0, 0), arg_float(argc, argv, 1, 1))); }
NATIVE(f_fdiv) { return v_float(arg_float(argc, argv, 0, 0) / arg_float(argc, argv, 1, 1)); }
NATIVE(f_pi) { return v_float(M_PI); }
#define MATH1(name, fn) NATIVE(name) { return v_float(fn(to_float(ARG(0)))); }
MATH1(f_sin, sin) MATH1(f_cos, cos) MATH1(f_tan, tan) MATH1(f_asin, asin) MATH1(f_acos, acos) MATH1(f_atan, atan)
MATH1(f_exp, exp) MATH1(f_log10, log10) MATH1(f_log2, log2) MATH1(f_sinh, sinh) MATH1(f_cosh, cosh)
MATH1(f_tanh, tanh) MATH1(f_expm1, expm1) MATH1(f_log1p, log1p)
NATIVE(f_log) {
    double x = to_float(ARG(0));
    if (argc > 1) return v_float(log(x) / log(to_float(ARG(1))));
    return v_float(log(x));
}
NATIVE(f_atan2) { return v_float(atan2(to_float(ARG(0)), to_float(ARG(1)))); }
NATIVE(f_hypot) { return v_float(hypot(to_float(ARG(0)), to_float(ARG(1)))); }
NATIVE(f_deg2rad) { return v_float(to_float(ARG(0)) * M_PI / 180); }
NATIVE(f_rad2deg) { return v_float(to_float(ARG(0)) * 180 / M_PI); }
NATIVE(f_is_nan) { return v_bool(isnan(to_float(ARG(0)))); }
NATIVE(f_is_infinite) { return v_bool(isinf(to_float(ARG(0)))); }
NATIVE(f_is_finite) { return v_bool(isfinite(to_float(ARG(0)))); }

static Value minmax(VM *vm, int argc, Value *argv, int sign, const char *fn) {
    Value *items = argv;
    int n = argc;
    Value *tmp = NULL;
    if (argc == 1) {
        Value a = ARG(0);
        if (a.t != T_ARR) {
            throw_error(vm, "TypeError", "%s(): Argument #1 ($value) must be of type array, %s given", fn, type_name(a));
            return v_null();
        }
        if (!a.a->count) {
            throw_error(vm, "ValueError", "%s(): Argument #1 ($value) must contain at least one element", fn);
            return v_null();
        }
        tmp = xmalloc(sizeof(Value) * a.a->count);
        n = 0;
        ARR_FOREACH(a.a, i, bk) tmp[n++] = bk->v;
        items = tmp;
    }
    if (!n) {
        throw_error(vm, "ArgumentCountError", "%s() expects at least 1 argument, 0 given", fn);
        return v_null();
    }
    Value best = items[0];
    for (int i = 1; i < n; i++) {
        int c = compare(items[i], best);
        if (sign < 0 ? c == -1 : c == 1) best = items[i];
    }
    Value r = copy_val(best);
    free(tmp);
    return r;
}
NATIVE(f_max) { return minmax(vm, argc, argv, 1, "max"); }
NATIVE(f_min) { return minmax(vm, argc, argv, -1, "min"); }

static uint64_t rng_next(VM *vm) {
    if (!vm->rng_seeded) {
        vm->rng[0] = (uint64_t)time(NULL) * 6364136223846793005ULL ^ (uint64_t)(uintptr_t)vm;
        vm->rng[1] = 0x9E3779B97F4A7C15ULL ^ (uint64_t)clock();
        vm->rng_seeded = true;
    }
    uint64_t s1 = vm->rng[0];
    const uint64_t s0 = vm->rng[1];
    uint64_t result = s0 + s1;
    vm->rng[0] = s0;
    s1 ^= s1 << 23;
    vm->rng[1] = s1 ^ s0 ^ (s1 >> 18) ^ (s0 >> 5);
    return result;
}

int64_t php_rand_range(VM *vm, int64_t lo, int64_t hi) {
    if (hi < lo) {
        int64_t t = lo;
        lo = hi;
        hi = t;
    }
    uint64_t span = (uint64_t)(hi - lo) + 1;
    if (span == 0) return (int64_t)rng_next(vm);
    return lo + (int64_t)(rng_next(vm) % span);
}

NATIVE(f_rand) {
    if (argc >= 2) return v_int(php_rand_range(vm, to_int(ARG(0)), to_int(ARG(1))));
    return v_int(php_rand_range(vm, 0, 2147483647));
}
NATIVE(f_random_int) {
    int64_t lo = to_int(ARG(0)), hi = to_int(ARG(1));
    if (lo > hi) {
        throw_error(vm, "ValueError", "random_int(): Argument #1 ($min) must be less than or equal to argument #2 ($max)");
        return v_null();
    }
    return v_int(php_rand_range(vm, lo, hi));
}
NATIVE(f_mt_srand) {
    uint64_t seed = argc ? (uint64_t)to_int(ARG(0)) : (uint64_t)time(NULL);
    vm->rng[0] = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    vm->rng[1] = (seed ^ 0x9E3779B97F4A7C15ULL) * 0xBF58476D1CE4E5B9ULL + 1;
    vm->rng_seeded = true;
    return v_null();
}
NATIVE(f_getrandmax) { return v_int(2147483647); }
NATIVE(f_lcg_value) { return v_float((double)(rng_next(vm) >> 11) / 9007199254740992.0); }

static Value base_to_dec(Str *s, int base) {
    uint64_t v = 0;
    double dv = 0;
    bool over = false;
    for (size_t i = 0; i < s->len; i++) {
        int c = tolower((uint8_t)s->data[i]);
        int d = isdigit(c) ? c - '0' : (c >= 'a' && c <= 'z') ? c - 'a' + 10 : 99;
        if (d >= base) continue;
        dv = dv * base + d;
        if (!over && v > (UINT64_MAX - d) / base) over = true;
        v = v * base + d;
    }
    if (over || v > INT64_MAX) return v_float(dv);
    return v_int((int64_t)v);
}

static Str *dec_to_base(uint64_t v, int base) {
    char buf[70];
    int i = 69;
    buf[i] = 0;
    if (!v) buf[--i] = '0';
    while (v) {
        int d = v % base;
        buf[--i] = d < 10 ? '0' + d : 'a' + d - 10;
        v /= base;
    }
    return str_c(buf + i);
}

NATIVE(f_bindec) { Str *s = arg_str(vm, argc, argv, 0); Value r = base_to_dec(s, 2); decref(v_str(s)); return r; }
NATIVE(f_hexdec) { Str *s = arg_str(vm, argc, argv, 0); Value r = base_to_dec(s, 16); decref(v_str(s)); return r; }
NATIVE(f_octdec) { Str *s = arg_str(vm, argc, argv, 0); Value r = base_to_dec(s, 8); decref(v_str(s)); return r; }
NATIVE(f_decbin) { return v_str(dec_to_base((uint64_t)arg_int(argc, argv, 0, 0), 2)); }
NATIVE(f_dechex) { return v_str(dec_to_base((uint64_t)arg_int(argc, argv, 0, 0), 16)); }
NATIVE(f_decoct) { return v_str(dec_to_base((uint64_t)arg_int(argc, argv, 0, 0), 8)); }
NATIVE(f_base_convert) {
    Str *s = arg_str(vm, argc, argv, 0);
    int from = (int)arg_int(argc, argv, 1, 10), to = (int)arg_int(argc, argv, 2, 10);
    Value v = base_to_dec(s, from);
    decref(v_str(s));
    return v_str(dec_to_base(v.t == T_INT ? (uint64_t)v.i : (uint64_t)v.d, to));
}

// --- classes and objects ------------------------------------------------------------------------

NATIVE(f_get_class) {
    Value v = ARG(0);
    if (argc == 0) {
        Frame *f = vm->frame->prev;
        if (f && f->fn->scope) return v_str((f->fn->scope->name->rc++, f->fn->scope->name));
        return v_bool(false);
    }
    if (v.t != T_OBJ) {
        throw_error(vm, "TypeError", "get_class(): Argument #1 ($object) must be of type object, %s given", type_name(v));
        return v_null();
    }
    return v_str((v.o->cls->name->rc++, v.o->cls->name));
}

static Class *class_arg(VM *vm, Value v) {
    if (v.t == T_OBJ) return v.o->cls;
    if (v.t == T_STR) {
        Class *c = class_find(vm, v.s, true);
        if (c) class_init(vm, c);
        return c;
    }
    return NULL;
}

NATIVE(f_get_parent_class) {
    Class *c = argc ? class_arg(vm, ARG(0)) : (vm->frame->prev ? vm->frame->prev->fn->scope : NULL);
    if (!c || !c->parent) return v_bool(false);
    return v_str((c->parent->name->rc++, c->parent->name));
}

NATIVE(f_get_object_vars) {
    Value v = ARG(0);
    if (v.t != T_OBJ) return v_null();
    Arr *out = arr_new(v.o->props->count);
    ARR_FOREACH(v.o->props, i, bk) arr_set_str(out, bk->key, copy_val(bk->v));
    return v_arr(out);
}

NATIVE(f_get_class_vars) {
    Class *c = class_arg(vm, ARG(0));
    if (!c) return v_bool(false);
    Arr *out = arr_new(c->defaults->count);
    ARR_FOREACH(c->defaults, i, bk) arr_set_str(out, bk->key, copy_val(bk->v));
    return v_arr(out);
}

NATIVE(f_get_class_methods) {
    Class *c = class_arg(vm, ARG(0));
    if (!c) return v_arr(arr_new(0));
    Arr *out = arr_new(c->methods->count);
    ARR_FOREACH(c->methods, i, bk) {
        Func *f = bk->v.p;
        f->name->rc++;
        arr_push(out, v_str(f->name));
    }
    return v_arr(out);
}

NATIVE(f_method_exists) {
    Class *c = class_arg(vm, ARG(0));
    if (!c) return v_bool(false);
    Str *m = arg_str(vm, argc, argv, 1);
    Str *l = str_lower(m);
    bool r = class_method(c, l) != NULL;
    decref(v_str(l));
    decref(v_str(m));
    return v_bool(r);
}

NATIVE(f_property_exists) {
    Value o = ARG(0);
    Class *c = class_arg(vm, o);
    if (!c) return v_bool(false);
    Str *p = arg_str(vm, argc, argv, 1);
    bool r = arr_get_str(c->defaults, p) || arr_get_str(c->sprops, p) || (o.t == T_OBJ && arr_get_str(o.o->props, p));
    for (Class *k = c; k && !r; k = k->parent)
        for (int i = 0; i < k->nprops; i++)
            if (str_eq(k->props[i].name, p)) r = true;
    decref(v_str(p));
    return v_bool(r);
}

static Value class_exists_kind(VM *vm, int argc, Value *argv, int kind) {
    Value v = ARG(0);
    if (v.t != T_STR) return v_bool(false);
    Class *c = class_find(vm, v.s, arg_bool(argc, argv, 1, true));
    if (!c) return v_bool(false);
    if (kind == 0) return v_bool(!(c->flags & (C_INTERFACE | C_TRAIT | C_ENUM)));
    if (kind == 1) return v_bool(c->flags & C_INTERFACE);
    if (kind == 2) return v_bool(c->flags & C_TRAIT);
    return v_bool(c->flags & C_ENUM);
}
NATIVE(f_class_exists) { return class_exists_kind(vm, argc, argv, 0); }
NATIVE(f_interface_exists) { return class_exists_kind(vm, argc, argv, 1); }
NATIVE(f_trait_exists) { return class_exists_kind(vm, argc, argv, 2); }
NATIVE(f_enum_exists) { return class_exists_kind(vm, argc, argv, 3); }
NATIVE(f_function_exists) {
    Value v = ARG(0);
    return v_bool(v.t == T_STR && func_find(vm, v.s));
}

NATIVE(f_is_a) {
    Value o = ARG(0);
    bool allow_str = arg_bool(argc, argv, 2, false);
    if (o.t != T_OBJ && !(allow_str && o.t == T_STR)) return v_bool(false);
    Class *c = class_arg(vm, o);
    Value cn = ARG(1);
    Class *of = cn.t == T_STR ? class_find(vm, cn.s, true) : NULL;
    return v_bool(c && of && class_is(c, of));
}
NATIVE(f_is_subclass_of) {
    Class *c = class_arg(vm, ARG(0));
    Value cn = ARG(1);
    Class *of = cn.t == T_STR ? class_find(vm, cn.s, true) : NULL;
    return v_bool(c && of && c != of && class_is(c, of));
}
NATIVE(f_class_implements) {
    Class *c = class_arg(vm, ARG(0));
    if (!c) return v_bool(false);
    Arr *out = arr_new(c->nifaces);
    for (int i = 0; i < c->nifaces; i++) {
        Str *n = c->ifaces[i]->name;
        n->rc++;
        arr_set_str(out, n, v_str(n));
        decref(v_str(n));
        n->rc++;
    }
    return v_arr(out);
}
NATIVE(f_spl_object_id) {
    Value v = ARG(0);
    return v_int(v.t == T_OBJ ? v.o->id : 0);
}
NATIVE(f_spl_object_hash) {
    Value v = ARG(0);
    return v_str(str_fmt("%032x", v.t == T_OBJ ? v.o->id : 0));
}
NATIVE(f_spl_autoload_register) {
    if (!argc) return v_bool(true);
    Value *al = arr_get_cs(vm->shutdown, "\x01autoload");
    if (!al) {
        arr_set_cs(vm->shutdown, "\x01autoload", v_arr(arr_new(2)));
        al = arr_get_cs(vm->shutdown, "\x01autoload");
    }
    arr_push(arr_sep(al), copy_val(ARG(0)));
    return v_bool(true);
}

NATIVE(f_iterator_to_array);
NATIVE(f_iterator_count);

typedef struct {
    Arr *out;
    bool keys;
    int64_t n;
} ItCtx;

static bool it_collect(VM *vm, Value k, Value v, void *p) {
    ItCtx *c = p;
    c->n++;
    if (!c->out) return true;
    if (c->keys) arr_set(c->out, k, copy_val(v));
    else arr_push(c->out, copy_val(v));
    return true;
}

NATIVE(f_iterator_to_array) {
    ItCtx c = {arr_new(8), arg_bool(argc, argv, 1, true), 0};
    if (ARG(0).t == T_ARR && !c.keys) {
        ARR_FOREACH(ARG(0).a, i, bk) arr_push(c.out, copy_val(bk->v));
        return v_arr(c.out);
    }
    if (!vm_iterate(vm, ARG(0), it_collect, &c)) {
        decref(v_arr(c.out));
        return v_null();
    }
    return v_arr(c.out);
}
NATIVE(f_iterator_count) {
    ItCtx c = {NULL, false, 0};
    vm_iterate(vm, ARG(0), it_collect, &c);
    return v_int(c.n);
}

// --- calling --------------------------------------------------------------------------------------

NATIVE(f_call_user_func) {
    Value r;
    if (!vm_call(vm, ARG(0), argc - 1, argv + 1, &r)) return v_null();
    return r;
}

NATIVE(f_call_user_func_array) {
    Value a = ARG(1);
    if (a.t != T_ARR) {
        throw_error(vm, "TypeError", "call_user_func_array(): Argument #2 ($args) must be of type array, %s given", type_name(a));
        return v_null();
    }
    int n = (int)a.a->count;
    Value *args = xmalloc(sizeof(Value) * (n + 1));
    int k = 0;
    ARR_FOREACH(a.a, i, bk) args[k++] = bk->v;
    Value r;
    bool ok = vm_call(vm, ARG(0), k, args, &r);
    free(args);
    return ok ? r : v_null();
}

NATIVE(f_func_get_args) { return v_arr(arr_new(0)); }

NATIVE(f_define) {
    Str *name = arg_str(vm, argc, argv, 0);
    if (arr_get_str(vm->constants, name)) {
        php_warning(vm, "Constant %s already defined", name->data);
        decref(v_str(name));
        return v_bool(false);
    }
    arr_set_str(vm->constants, name, copy_val(ARG(1)));
    decref(v_str(name));
    return v_bool(true);
}
NATIVE(f_defined) {
    Str *name = arg_str(vm, argc, argv, 0);
    bool r = arr_get_str(vm->constants, name) != NULL;
    if (!r && strstr(name->data, "::")) {
        char *dc = strstr(name->data, "::");
        Str *cn = str_new(name->data, dc - name->data);
        Class *c = class_find(vm, cn, true);
        decref(v_str(cn));
        if (c && class_init(vm, c)) r = arr_get_cs(c->consts, dc + 2) != NULL;
    }
    decref(v_str(name));
    return v_bool(r);
}
NATIVE(f_constant) {
    Str *name = arg_str(vm, argc, argv, 0);
    Value *v = arr_get_str(vm->constants, name);
    Value r = v_null();
    if (v) r = copy_val(*v);
    else if (strstr(name->data, "::")) {
        char *dc = strstr(name->data, "::");
        Str *cn = str_new(name->data, dc - name->data);
        Class *c = class_find(vm, cn, true);
        decref(v_str(cn));
        Value *cv = c && class_init(vm, c) ? arr_get_cs(c->consts, dc + 2) : NULL;
        if (cv) r = copy_val(*cv);
        else throw_error(vm, "Error", "Undefined constant %s", name->data);
    } else
        throw_error(vm, "Error", "Undefined constant \"%s\"", name->data);
    decref(v_str(name));
    return r;
}

NATIVE(f_register_shutdown_function) {
    Value *fns = arr_get_cs(vm->shutdown, "\x01shutdown");
    if (!fns) {
        arr_set_cs(vm->shutdown, "\x01shutdown", v_arr(arr_new(2)));
        fns = arr_get_cs(vm->shutdown, "\x01shutdown");
    }
    arr_push(arr_sep(fns), copy_val(ARG(0)));
    return v_null();
}

NATIVE(f_set_error_handler) { return v_null(); }
NATIVE(f_set_exception_handler) {
    Value *old = arr_get_cs(vm->shutdown, "\x01exhandler");
    Value r = old ? copy_val(*old) : v_null();
    arr_set_cs(vm->shutdown, "\x01exhandler", copy_val(ARG(0)));
    return r;
}
NATIVE(f_restore_error_handler) { return v_bool(true); }
NATIVE(f_error_reporting) { return v_int(32767); }
NATIVE(f_ini_set) { return v_bool(false); }
NATIVE(f_ini_get) { return v_bool(false); }
NATIVE(f_set_time_limit) { return v_bool(true); }
NATIVE(f_trigger_error) {
    Str *m = arg_str(vm, argc, argv, 0);
    int64_t level = arg_int(argc, argv, 1, 1024);
    if (level == 256) {
        php_fatal(vm, "%s", m->data);
    }
    if (level == 512) php_warning(vm, "%s", m->data);
    else if (level == 8192 || level == 16384) php_deprecated(vm, "%s", m->data);
    else php_notice(vm, "%s", m->data);
    decref(v_str(m));
    return v_bool(true);
}
NATIVE(f_error_log) {
    Str *m = arg_str(vm, argc, argv, 0);
    fprintf(stderr, "%s\n", m->data);
    decref(v_str(m));
    return v_bool(true);
}
Str *throwable_trace(Obj *o);
void throwable_free(Obj *o);
NATIVE(f_exs_trace) {
    Value v = ARG(0);
    if (v.t != T_OBJ) return v_strc("#0 {main}");
    return v_str(throwable_trace(v.o));
}
NATIVE(f_assert) { return v_bool(true); }
NATIVE(f_memory_get_usage) { return v_int(2 * 1024 * 1024); }
NATIVE(f_gc_collect_cycles) { return v_int(0); }
NATIVE(f_php_sapi_name) { return v_strc("cli"); }
NATIVE(f_phpversion) { return v_strc(PHP_VERSION_STR); }
NATIVE(f_php_uname) {
    Str *m = argc ? arg_str(vm, argc, argv, 0) : str_c("a");
    const char *r = m->data[0] == 's' ? "exs" : m->data[0] == 'n' ? "exs" : m->data[0] == 'r' ? "1.0"
                  : m->data[0] == 'm' ? "x86_64" : m->data[0] == 'v' ? "exs" : "exs exs 1.0 exs x86_64";
    decref(v_str(m));
    return v_strc(r);
}
NATIVE(f_getenv) {
    if (!argc) {
        Arr *a = arr_new(4);
        return v_arr(a);
    }
    Str *n = arg_str(vm, argc, argv, 0);
    const char *v = getenv(n->data);
    decref(v_str(n));
    return v ? v_strc(v) : v_bool(false);
}
NATIVE(f_putenv) {
    Str *s = arg_str(vm, argc, argv, 0);
    char *eq = strchr(s->data, '=');
    if (eq) {
        *eq = 0;
        setenv(s->data, eq + 1, 1);
    }
    decref(v_str(s));
    return v_bool(true);
}
NATIVE(f_version_compare) {
    Str *a = arg_str(vm, argc, argv, 0), *b = arg_str(vm, argc, argv, 1);
    // compare dot-separated numeric parts
    const char *p = a->data, *q = b->data;
    int c = 0;
    while ((*p || *q) && !c) {
        long x = strtol(p, (char **)&p, 10), y = strtol(q, (char **)&q, 10);
        c = x < y ? -1 : x > y;
        while (*p && !isdigit((uint8_t)*p)) p++;
        while (*q && !isdigit((uint8_t)*q)) q++;
    }
    decref(v_str(a));
    decref(v_str(b));
    if (argc < 3) return v_int(c);
    Str *op = arg_str(vm, argc, argv, 2);
    const char *o = op->data;
    bool r = !strcmp(o, "<") || !strcmp(o, "lt") ? c < 0 : !strcmp(o, "<=") || !strcmp(o, "le") ? c <= 0
           : !strcmp(o, ">") || !strcmp(o, "gt") ? c > 0 : !strcmp(o, ">=") || !strcmp(o, "ge") ? c >= 0
           : !strcmp(o, "==") || !strcmp(o, "eq") ? c == 0 : c != 0;
    decref(v_str(op));
    return v_bool(r);
}
NATIVE(f_usleep) {
    struct timespec ts = {arg_int(argc, argv, 0, 0) / 1000000, (arg_int(argc, argv, 0, 0) % 1000000) * 1000};
    out_flush(vm);
    nanosleep(&ts, NULL);
    return v_null();
}
NATIVE(f_sleep) {
    out_flush(vm);
    struct timespec ts = {arg_int(argc, argv, 0, 0), 0};
    nanosleep(&ts, NULL);
    return v_int(0);
}
NATIVE(f_debug_print_backtrace) { return v_null(); }
NATIVE(f_debug_backtrace) { return v_arr(arr_new(0)); }
NATIVE(f_get_loaded_extensions) {
    Arr *a = arr_new(4);
    arr_push(a, v_strc("Core"));
    arr_push(a, v_strc("json"));
    arr_push(a, v_strc("pcre"));
    arr_push(a, v_strc("SPL"));
    return v_arr(a);
}
NATIVE(f_extension_loaded) {
    Str *s = arg_str(vm, argc, argv, 0);
    bool r = !strcasecmp(s->data, "json") || !strcasecmp(s->data, "pcre") || !strcasecmp(s->data, "core") ||
             !strcasecmp(s->data, "spl") || !strcasecmp(s->data, "mbstring");
    decref(v_str(s));
    return v_bool(r);
}

// --- classes written in PHP -----------------------------------------------------------------------

static const char *prelude =
    "<?php\n"
    "interface Traversable {}\n"
    "interface Iterator extends Traversable { function current(): mixed; function key(): mixed; function next(): void; function rewind(): void; function valid(): bool; }\n"
    "interface IteratorAggregate extends Traversable { function getIterator(): Iterator; }\n"
    "interface ArrayAccess { function offsetExists($o): bool; function offsetGet($o): mixed; function offsetSet($o, $v): void; function offsetUnset($o): void; }\n"
    "interface Countable { function count(): int; }\n"
    "interface Stringable {}\n"
    "interface JsonSerializable { function jsonSerialize(): mixed; }\n"
    "interface UnitEnum {}\n"
    "interface BackedEnum extends UnitEnum {}\n"
    "interface Throwable extends Stringable {}\n"
    "final class Closure {}\n"
    "final class Generator implements Iterator { function current(): mixed {} function key(): mixed {} function next(): void {} function rewind(): void {} function valid(): bool {} }\n"
    "class stdClass {}\n"
    "class Exception implements Throwable {\n"
    "  protected $message = ''; protected $code = 0; protected string $file = ''; protected int $line = 0; protected ?Throwable $previous = null;\n"
    "  public function __construct($message = '', $code = 0, $previous = null) { $this->message = $message; $this->code = $code; $this->previous = $previous; }\n"
    "  public function getMessage(): string { return $this->message; }\n"
    "  public function getCode() { return $this->code; }\n"
    "  public function getPrevious(): ?Throwable { return $this->previous; }\n"
    "  public function getFile(): string { return $this->file; }\n"
    "  public function getLine(): int { return $this->line; }\n"
    "  public function getTrace(): array { return []; }\n"
    "  public function getTraceAsString(): string { return __exs_trace($this); }\n"
    "  public function __toString(): string { return get_class($this) . ': ' . $this->message . ' in ' . $this->file . ':' . $this->line . \"\\nStack trace:\\n\" . __exs_trace($this); }\n"
    "}\n"
    "class Error implements Throwable {\n"
    "  protected $message = ''; protected $code = 0; protected string $file = ''; protected int $line = 0; protected ?Throwable $previous = null;\n"
    "  public function __construct($message = '', $code = 0, $previous = null) { $this->message = $message; $this->code = $code; $this->previous = $previous; }\n"
    "  public function getMessage(): string { return $this->message; }\n"
    "  public function getCode() { return $this->code; }\n"
    "  public function getPrevious(): ?Throwable { return $this->previous; }\n"
    "  public function getFile(): string { return $this->file; }\n"
    "  public function getLine(): int { return $this->line; }\n"
    "  public function getTrace(): array { return []; }\n"
    "  public function getTraceAsString(): string { return __exs_trace($this); }\n"
    "  public function __toString(): string { return get_class($this) . ': ' . $this->message . ' in ' . $this->file . ':' . $this->line . \"\\nStack trace:\\n\" . __exs_trace($this); }\n"
    "}\n"
    "class ErrorException extends Exception {}\n"
    "class TypeError extends Error {}\n"
    "class ValueError extends Error {}\n"
    "class ArithmeticError extends Error {}\n"
    "class DivisionByZeroError extends ArithmeticError {}\n"
    "class ArgumentCountError extends TypeError {}\n"
    "class AssertionError extends Error {}\n"
    "class UnhandledMatchError extends Error {}\n"
    "class ParseError extends Error {}\n"
    "class RuntimeException extends Exception {}\n"
    "class LogicException extends Exception {}\n"
    "class InvalidArgumentException extends LogicException {}\n"
    "class DomainException extends LogicException {}\n"
    "class LengthException extends LogicException {}\n"
    "class OutOfRangeException extends LogicException {}\n"
    "class BadFunctionCallException extends LogicException {}\n"
    "class BadMethodCallException extends BadFunctionCallException {}\n"
    "class OutOfBoundsException extends RuntimeException {}\n"
    "class RangeException extends RuntimeException {}\n"
    "class OverflowException extends RuntimeException {}\n"
    "class UnderflowException extends RuntimeException {}\n"
    "class UnexpectedValueException extends RuntimeException {}\n"
    "class JsonException extends Exception {}\n"
    "class ArrayIterator implements Iterator, Countable, ArrayAccess {\n"
    "  private $__a; private $__k; private $__i = 0;\n"
    "  public function __construct($array = []) { $this->__a = $array; $this->__k = array_keys($array); }\n"
    "  public function current(): mixed { return $this->__a[$this->__k[$this->__i]]; }\n"
    "  public function key(): mixed { return $this->__k[$this->__i]; }\n"
    "  public function next(): void { $this->__i++; }\n"
    "  public function rewind(): void { $this->__k = array_keys($this->__a); $this->__i = 0; }\n"
    "  public function valid(): bool { return $this->__i < count($this->__k); }\n"
    "  public function count(): int { return count($this->__a); }\n"
    "  public function offsetExists($o): bool { return isset($this->__a[$o]); }\n"
    "  public function offsetGet($o): mixed { return $this->__a[$o]; }\n"
    "  public function offsetSet($o, $v): void { if ($o === null) { $this->__a[] = $v; } else { $this->__a[$o] = $v; } }\n"
    "  public function offsetUnset($o): void { unset($this->__a[$o]); }\n"
    "  public function getArrayCopy() { return $this->__a; }\n"
    "}\n"
    "class ArrayObject implements IteratorAggregate, Countable, ArrayAccess {\n"
    "  private $storage;\n"
    "  public function __construct($array = []) { $this->storage = $array; }\n"
    "  public function getIterator(): Iterator { return new ArrayIterator($this->storage); }\n"
    "  public function count(): int { return count($this->storage); }\n"
    "  public function offsetExists($o): bool { return isset($this->storage[$o]); }\n"
    "  public function offsetGet($o): mixed { return $this->storage[$o]; }\n"
    "  public function offsetSet($o, $v): void { if ($o === null) { $this->storage[] = $v; } else { $this->storage[$o] = $v; } }\n"
    "  public function offsetUnset($o): void { unset($this->storage[$o]); }\n"
    "  public function getArrayCopy() { return $this->storage; }\n"
    "  public function append($v) { $this->storage[] = $v; }\n"
    "}\n"
    "class SplStack implements Countable, IteratorAggregate {\n"
    "  protected $d = [];\n"
    "  public function push($v) { $this->d[] = $v; }\n"
    "  public function pop() { if (!$this->d) throw new RuntimeException(\"Can't pop from an empty datastructure\"); return array_pop($this->d); }\n"
    "  public function top() { if (!$this->d) throw new RuntimeException(\"Can't peek at an empty datastructure\"); return $this->d[count($this->d) - 1]; }\n"
    "  public function isEmpty() { return !$this->d; }\n"
    "  public function count(): int { return count($this->d); }\n"
    "  public function toArray() { return $this->d; }\n"
    "  public function getIterator(): Iterator { return new ArrayIterator(array_reverse($this->d)); }\n"
    "}\n"
    "class SplQueue implements Countable, IteratorAggregate {\n"
    "  protected $d = [];\n"
    "  public function enqueue($v) { $this->d[] = $v; }\n"
    "  public function push($v) { $this->d[] = $v; }\n"
    "  public function dequeue() { if (!$this->d) throw new RuntimeException(\"Can't shift from an empty datastructure\"); return array_shift($this->d); }\n"
    "  public function isEmpty() { return !$this->d; }\n"
    "  public function count(): int { return count($this->d); }\n"
    "  public function toArray() { return $this->d; }\n"
    "  public function getIterator(): Iterator { return new ArrayIterator($this->d); }\n"
    "}\n"
    "class SplObjectStorage implements Countable, IteratorAggregate {\n"
    "  private $o = []; private $dt = [];\n"
    "  public function attach($obj, $inf = null) { $h = spl_object_id($obj); $this->o[$h] = $obj; $this->dt[$h] = $inf; }\n"
    "  public function detach($obj) { $h = spl_object_id($obj); unset($this->o[$h], $this->dt[$h]); }\n"
    "  public function contains($obj) { return isset($this->o[spl_object_id($obj)]); }\n"
    "  public function count(): int { return count($this->o); }\n"
    "  public function getIterator(): Iterator { return new ArrayIterator(array_values($this->o)); }\n"
    "  public function offsetGet($obj) { return $this->dt[spl_object_id($obj)] ?? null; }\n"
    "}\n"
    "abstract class SplHeap implements Countable {\n"
    "  private $h = [];\n"
    "  abstract protected function compare($a, $b);\n"
    "  public function insert($v) { $this->h[] = $v; usort($this->h, fn($a, $b) => $this->compare($b, $a)); }\n"
    "  public function extract() { return array_shift($this->h); }\n"
    "  public function top() { return $this->h[0]; }\n"
    "  public function isEmpty() { return !$this->h; }\n"
    "  public function valid() { return (bool)$this->h; }\n"
    "  public function count(): int { return count($this->h); }\n"
    "}\n"
    "class SplMinHeap extends SplHeap { protected function compare($a, $b) { return $b <=> $a; } }\n"
    "class SplMaxHeap extends SplHeap { protected function compare($a, $b) { return $a <=> $b; } }\n"
    "class SplPriorityQueue implements Countable {\n"
    "  private $h = []; private $n = PHP_INT_MAX;\n"
    "  public function insert($v, $p) { $this->h[] = [$p, $this->n--, $v]; rsort($this->h); }\n"
    "  public function extract() { $e = array_shift($this->h); return $e[2]; }\n"
    "  public function top() { return $this->h[0][2]; }\n"
    "  public function isEmpty() { return !$this->h; }\n"
    "  public function valid() { return (bool)$this->h; }\n"
    "  public function count(): int { return count($this->h); }\n"
    "}\n"
    "final class WeakMap implements Countable { private $m = []; public function count(): int { return count($this->m); } }\n";

void register_lib_str(VM *vm);
void register_lib_arr(VM *vm);
void register_lib_file(VM *vm);

void register_table(VM *vm, const NativeDef *defs) {
    for (const NativeDef *d = defs; d->name; d++) {
        Func *f = native_func(d->name, d->fn);
        f->byref_mask = d->byref;
        f->byref_rest = d->rest;
        arr_set_cs(vm->functions, d->name, v_ptr(f));
    }
}

static const NativeDef core_defs[] = {
    {"var_dump", f_var_dump}, {"print_r", f_print_r}, {"var_export", f_var_export}, {"json_encode", f_json_encode},
    {"json_decode", f_json_decode}, {"json_last_error", f_json_last_error}, {"json_last_error_msg", f_json_last_error_msg},
    {"ob_start", f_ob_start}, {"ob_get_clean", f_ob_get_clean}, {"ob_end_clean", f_ob_end_clean},
    {"ob_end_flush", f_ob_end_flush}, {"ob_get_flush", f_ob_get_flush}, {"ob_get_contents", f_ob_get_contents},
    {"ob_get_level", f_ob_get_level}, {"ob_get_length", f_ob_get_length}, {"flush", f_flush},
    {"ob_flush", f_flush}, {"printf", f_printf}, {"sprintf", f_sprintf}, {"vsprintf", f_vsprintf},
    {"vprintf", f_vprintf}, {"gettype", f_gettype}, {"get_debug_type", f_get_debug_type}, {"is_int", f_is_int},
    {"is_integer", f_is_int}, {"is_long", f_is_int}, {"is_float", f_is_float}, {"is_double", f_is_float},
    {"is_string", f_is_string}, {"is_bool", f_is_bool}, {"is_array", f_is_array}, {"is_object", f_is_object},
    {"is_null", f_is_null}, {"is_resource", f_is_resource}, {"is_scalar", f_is_scalar}, {"is_numeric", f_is_numeric},
    {"is_callable", f_is_callable}, {"is_iterable", f_is_iterable}, {"is_countable", f_is_countable},
    {"intval", f_intval}, {"floatval", f_floatval}, {"doubleval", f_floatval}, {"boolval", f_boolval},
    {"strval", f_strval}, {"settype", f_settype, 1}, {"abs", f_abs}, {"ceil", f_ceil}, {"floor", f_floor},
    {"round", f_round}, {"sqrt", f_sqrt}, {"pow", f_pow}, {"intdiv", f_intdiv}, {"fmod", f_fmod}, {"fdiv", f_fdiv},
    {"pi", f_pi}, {"sin", f_sin}, {"cos", f_cos}, {"tan", f_tan}, {"asin", f_asin}, {"acos", f_acos},
    {"atan", f_atan}, {"atan2", f_atan2}, {"sinh", f_sinh}, {"cosh", f_cosh}, {"tanh", f_tanh}, {"exp", f_exp},
    {"expm1", f_expm1}, {"log", f_log}, {"log10", f_log10}, {"log2", f_log2}, {"log1p", f_log1p},
    {"hypot", f_hypot}, {"deg2rad", f_deg2rad}, {"rad2deg", f_rad2deg}, {"is_nan", f_is_nan},
    {"is_infinite", f_is_infinite}, {"is_finite", f_is_finite}, {"max", f_max}, {"min", f_min}, {"rand", f_rand},
    {"mt_rand", f_rand}, {"random_int", f_random_int}, {"mt_srand", f_mt_srand}, {"srand", f_mt_srand},
    {"getrandmax", f_getrandmax}, {"mt_getrandmax", f_getrandmax}, {"lcg_value", f_lcg_value},
    {"bindec", f_bindec}, {"hexdec", f_hexdec}, {"octdec", f_octdec}, {"decbin", f_decbin}, {"dechex", f_dechex},
    {"decoct", f_decoct}, {"base_convert", f_base_convert}, {"get_class", f_get_class},
    {"get_parent_class", f_get_parent_class}, {"get_object_vars", f_get_object_vars},
    {"get_class_vars", f_get_class_vars}, {"get_class_methods", f_get_class_methods},
    {"method_exists", f_method_exists}, {"property_exists", f_property_exists}, {"class_exists", f_class_exists},
    {"interface_exists", f_interface_exists}, {"trait_exists", f_trait_exists}, {"enum_exists", f_enum_exists},
    {"function_exists", f_function_exists}, {"is_a", f_is_a}, {"is_subclass_of", f_is_subclass_of},
    {"class_implements", f_class_implements}, {"spl_object_id", f_spl_object_id},
    {"spl_object_hash", f_spl_object_hash}, {"spl_autoload_register", f_spl_autoload_register},
    {"iterator_to_array", f_iterator_to_array}, {"iterator_count", f_iterator_count},
    {"call_user_func", f_call_user_func}, {"call_user_func_array", f_call_user_func_array},
    {"func_get_args", f_func_get_args}, {"define", f_define}, {"defined", f_defined}, {"constant", f_constant},
    {"register_shutdown_function", f_register_shutdown_function}, {"set_error_handler", f_set_error_handler},
    {"set_exception_handler", f_set_exception_handler}, {"restore_error_handler", f_restore_error_handler},
    {"restore_exception_handler", f_restore_error_handler}, {"error_reporting", f_error_reporting},
    {"ini_set", f_ini_set}, {"ini_get", f_ini_get}, {"set_time_limit", f_set_time_limit},
    {"trigger_error", f_trigger_error}, {"user_error", f_trigger_error}, {"error_log", f_error_log},
    {"assert", f_assert}, {"__exs_trace", f_exs_trace}, {"memory_get_usage", f_memory_get_usage}, {"memory_get_peak_usage", f_memory_get_usage},
    {"gc_collect_cycles", f_gc_collect_cycles}, {"php_sapi_name", f_php_sapi_name}, {"phpversion", f_phpversion},
    {"php_uname", f_php_uname}, {"getenv", f_getenv}, {"putenv", f_putenv}, {"version_compare", f_version_compare},
    {"usleep", f_usleep}, {"sleep", f_sleep}, {"debug_print_backtrace", f_debug_print_backtrace},
    {"debug_backtrace", f_debug_backtrace}, {"get_loaded_extensions", f_get_loaded_extensions},
    {"extension_loaded", f_extension_loaded}, {NULL, NULL},
};

static void constants(VM *vm) {
    define_const(vm, "PHP_EOL", v_strc("\n"));
    define_const(vm, "PHP_INT_MAX", v_int(INT64_MAX));
    define_const(vm, "PHP_INT_MIN", v_int(INT64_MIN));
    define_const(vm, "PHP_INT_SIZE", v_int(8));
    define_const(vm, "PHP_FLOAT_EPSILON", v_float(2.220446049250313e-16));
    define_const(vm, "PHP_FLOAT_MAX", v_float(1.7976931348623157e308));
    define_const(vm, "PHP_FLOAT_MIN", v_float(2.2250738585072014e-308));
    define_const(vm, "PHP_FLOAT_DIG", v_int(15));
    define_const(vm, "PHP_VERSION", v_strc(PHP_VERSION_STR));
    define_const(vm, "PHP_MAJOR_VERSION", v_int(8));
    define_const(vm, "PHP_MINOR_VERSION", v_int(3));
    define_const(vm, "PHP_RELEASE_VERSION", v_int(0));
    define_const(vm, "PHP_VERSION_ID", v_int(80300));
    define_const(vm, "PHP_OS", v_strc("exs"));
    define_const(vm, "PHP_OS_FAMILY", v_strc("exs"));
    define_const(vm, "DIRECTORY_SEPARATOR", v_strc("/"));
    define_const(vm, "PATH_SEPARATOR", v_strc(":"));
    define_const(vm, "PHP_MAXPATHLEN", v_int(4096));
    define_const(vm, "NAN", v_float(NAN));
    define_const(vm, "INF", v_float(INFINITY));
    define_const(vm, "M_PI", v_float(M_PI));
    define_const(vm, "M_E", v_float(M_E));
    define_const(vm, "M_SQRT2", v_float(M_SQRT2));
    define_const(vm, "M_PI_2", v_float(M_PI_2));
    define_const(vm, "M_PI_4", v_float(0.78539816339744830962));
    define_const(vm, "M_1_PI", v_float(0.31830988618379067154));
    define_const(vm, "M_2_PI", v_float(0.63661977236758134308));
    define_const(vm, "M_LN2", v_float(M_LN2));
    define_const(vm, "M_LN10", v_float(M_LN10));
    define_const(vm, "M_LOG2E", v_float(1.4426950408889634074));
    define_const(vm, "M_LOG10E", v_float(0.43429448190325182765));
    define_const(vm, "M_SQRT1_2", v_float(0.70710678118654752440));
    define_const(vm, "PHP_ROUND_HALF_UP", v_int(1));
    define_const(vm, "PHP_ROUND_HALF_DOWN", v_int(2));
    define_const(vm, "PHP_ROUND_HALF_EVEN", v_int(3));
    define_const(vm, "PHP_ROUND_HALF_ODD", v_int(4));
    define_const(vm, "E_ERROR", v_int(1));
    define_const(vm, "E_WARNING", v_int(2));
    define_const(vm, "E_PARSE", v_int(4));
    define_const(vm, "E_NOTICE", v_int(8));
    define_const(vm, "E_USER_ERROR", v_int(256));
    define_const(vm, "E_USER_WARNING", v_int(512));
    define_const(vm, "E_USER_NOTICE", v_int(1024));
    define_const(vm, "E_DEPRECATED", v_int(8192));
    define_const(vm, "E_USER_DEPRECATED", v_int(16384));
    define_const(vm, "E_STRICT", v_int(2048));
    define_const(vm, "E_ALL", v_int(32767));
    define_const(vm, "JSON_HEX_TAG", v_int(1));
    define_const(vm, "JSON_HEX_AMP", v_int(2));
    define_const(vm, "JSON_HEX_APOS", v_int(4));
    define_const(vm, "JSON_HEX_QUOT", v_int(8));
    define_const(vm, "JSON_FORCE_OBJECT", v_int(16));
    define_const(vm, "JSON_NUMERIC_CHECK", v_int(32));
    define_const(vm, "JSON_UNESCAPED_SLASHES", v_int(64));
    define_const(vm, "JSON_PRETTY_PRINT", v_int(128));
    define_const(vm, "JSON_UNESCAPED_UNICODE", v_int(256));
    define_const(vm, "JSON_PARTIAL_OUTPUT_ON_ERROR", v_int(512));
    define_const(vm, "JSON_PRESERVE_ZERO_FRACTION", v_int(1024));
    define_const(vm, "JSON_THROW_ON_ERROR", v_int(4194304));
    define_const(vm, "JSON_OBJECT_AS_ARRAY", v_int(1));
    define_const(vm, "JSON_BIGINT_AS_STRING", v_int(2));
    define_const(vm, "JSON_INVALID_UTF8_IGNORE", v_int(1048576));
    define_const(vm, "JSON_INVALID_UTF8_SUBSTITUTE", v_int(2097152));
    define_const(vm, "JSON_UNESCAPED_LINE_TERMINATORS", v_int(2048));
    define_const(vm, "JSON_ERROR_NONE", v_int(0));
    define_const(vm, "JSON_ERROR_SYNTAX", v_int(4));
    define_const(vm, "PHP_FLOAT_EPSILON", v_float(2.220446049250313e-16));
}

void register_natives(VM *vm) {
    register_table(vm, core_defs);
    register_lib_str(vm);
    register_lib_arr(vm);
    register_lib_file(vm);
    constants(vm);
}

// compiles the classes written in PHP; called once the VM exists
void load_prelude(VM *vm) {
    char *err = NULL;
    Node *prog = parse_program(prelude, strlen(prelude), "prelude", &err);
    if (!prog) {
        fprintf(stderr, "php: prelude: %s\n", err);
        exit(255);
    }
    Func *f = compile_program(vm, prog, "prelude", &err);
    if (!f) {
        fprintf(stderr, "php: prelude: %s\n", err);
        exit(255);
    }
    vm->closure_class = class_findc(vm, "Closure");
    vm->generator_class = class_findc(vm, "Generator");
    vm->stdclass = class_findc(vm, "stdClass");
    vm->arrayaccess = class_findc(vm, "ArrayAccess");
    vm->iterator_class = class_findc(vm, "Iterator");
    vm->aggregate_class = class_findc(vm, "IteratorAggregate");
    vm->countable = class_findc(vm, "Countable");
    vm->throwable = class_findc(vm, "Throwable");
    vm->jsonser = class_findc(vm, "JsonSerializable");
    vm->stringable = class_findc(vm, "Stringable");
    vm->unitenum = class_findc(vm, "UnitEnum");
    vm->backedenum = class_findc(vm, "BackedEnum");
    // the generator's methods are native; drop the PHP placeholders
    Class *g = vm->generator_class;
    decref(v_arr(g->methods));
    g->methods = arr_new(2);
    extern void gen_free(Obj * o);
    g->free_native = gen_free;
    Class *ex = class_findc(vm, "Exception"), *er = class_findc(vm, "Error");
    ex->is_throwable = er->is_throwable = true;
    ex->free_native = er->free_native = throwable_free;
    // throwable flags are inherited at link time: link the built-in subclasses now
    ARR_FOREACH(vm->classes, i, bk) class_init(vm, bk->v.p);
}
