// exs Lua: the table and math libraries.
#include "lua.h"

#include <math.h>
#include <string.h>
#include <time.h>

#define ARG(i) lua_arg(L, i)
#define NARGS lua_gettop(L)

// --- table -----------------------------------------------------------------------------------

static void geti(lua_State *L, const Value *t, lua_Integer i, Value *out) {
    if (t->t == T_TABLE && !tabv(t)->meta) {
        *out = *tab_getint(tabv(t), i);
        return;
    }
    Value k;
    setint(&k, i);
    vm_gettable(L, t, &k, out);
}

static void seti(lua_State *L, const Value *t, lua_Integer i, const Value *v) {
    if (t->t == T_TABLE && !tabv(t)->meta) {
        tab_setint(L, tabv(t), i, v);
        return;
    }
    Value k;
    setint(&k, i);
    vm_settable(L, t, &k, v);
}

static lua_Integer len_of(lua_State *L, const Value *t) {
    if (t->t == T_TABLE && !tabv(t)->meta) return tab_len(tabv(t));
    Value r;
    vm_len(L, t, &r);
    if (r.t != T_INT) lib_error(L, "object length is not an integer");
    return r.u.i;
}

static void check_tablike(lua_State *L, int arg) {
    Value *v = ARG(arg);
    if (v && v->t == T_TABLE) return;
    if (v && (get_tm(L, v, TM_INDEX) || get_tm(L, v, TM_LEN))) return;
    type_error(L, arg, "table");
}

static int t_insert(lua_State *L) {
    check_tablike(L, 1);
    Value t = *ARG(1);
    lua_Integer e = len_of(L, &t) + 1;
    switch (NARGS) {
    case 2: {
        Value v = *ARG(2);
        seti(L, &t, e, &v);
        return 0;
    }
    case 3: {
        lua_Integer pos = check_int(L, 2);
        if ((lua_Unsigned)pos - 1u >= (lua_Unsigned)e) arg_error(L, 2, "position out of bounds");
        for (lua_Integer i = e; i > pos; i--) {
            Value v;
            geti(L, &t, i - 1, &v);
            seti(L, &t, i, &v);
        }
        Value v = *ARG(3);
        seti(L, &t, pos, &v);
        return 0;
    }
    default: lib_error(L, "wrong number of arguments to 'insert'");
    }
}

static int t_remove(lua_State *L) {
    check_tablike(L, 1);
    Value t = *ARG(1);
    lua_Integer size = len_of(L, &t);
    lua_Integer pos = opt_int(L, 2, size);
    if (NARGS >= 2 && pos != size && (lua_Unsigned)pos - 1u > (lua_Unsigned)size)
        arg_error(L, 2, "position out of bounds");
    Value v;
    geti(L, &t, pos, &v);
    lua_pushvalue_v(L, &v);
    for (; pos < size; pos++) {
        Value x;
        geti(L, &t, pos + 1, &x);
        seti(L, &t, pos, &x);
    }
    Value nil;
    setnil(&nil);
    seti(L, &t, pos, &nil);
    return 1;
}

static int t_concat(lua_State *L) {
    check_tablike(L, 1);
    Value t = *ARG(1);
    size_t lsep;
    const char *sep = opt_lstr(L, 2, "", &lsep);
    lua_Integer i = opt_int(L, 3, 1);
    lua_Integer last = NARGS >= 4 && ARG(4)->t != T_NIL ? check_int(L, 4) : len_of(L, &t);
    Buf b = {0};
    for (; i <= last; i++) {
        Value v;
        geti(L, &t, i, &v);
        if (v.t == T_STR || isnum(&v)) {
            String *s = tostring_basic(L, &v);
            buf_add(&b, s->s, s->len);
        } else {
            buf_free(&b);
            lib_error(L, "invalid value (at index %lld) in table for 'concat'", (long long)i);
        }
        if (i != last) buf_add(&b, sep, lsep);
        if (i == INT64_MAX) break;
    }
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    return 1;
}

static int t_pack(lua_State *L) {
    int n = NARGS;
    Table *t = tab_new(L, n, 1);
    for (int i = 1; i <= n; i++) tab_setint(L, t, i, ARG(i));
    Value nv;
    setint(&nv, n);
    set_field(L, t, "n", &nv);
    Value tv;
    settab(&tv, t);
    lua_pushvalue_v(L, &tv);
    return 1;
}

static int t_unpack(lua_State *L) {
    Value t = *ARG(1);
    lua_Integer i = opt_int(L, 2, 1);
    lua_Integer e = NARGS >= 3 && ARG(3)->t != T_NIL ? check_int(L, 3) : len_of(L, &t);
    if (i > e) return 0;
    lua_Unsigned n = (lua_Unsigned)e - (lua_Unsigned)i;
    if (n >= 1000000) lib_error(L, "too many results to unpack");
    stack_ensure(L, (int)n + 1);
    for (; i <= e; i++) {
        Value v;
        geti(L, &t, i, &v);
        lua_pushvalue_v(L, &v);
        if (i == INT64_MAX) break;
    }
    return (int)n + 1;
}

static int t_move(lua_State *L) {
    Value a1 = *ARG(1);
    lua_Integer f = check_int(L, 2), e = check_int(L, 3), t = check_int(L, 4);
    Value tt = NARGS >= 5 && ARG(5)->t != T_NIL ? *ARG(5) : a1;
    check_tablike(L, 1);
    if (e >= f) {
        if (!(f > 0 || e < INT64_MAX + f)) arg_error(L, 3, "too many elements to move");
        if (t > INT64_MAX - (e - f)) arg_error(L, 4, "destination wrap around");
        if (t > e || t <= f || (NARGS >= 5 && !vm_rawequal(&a1, &tt))) {
            for (lua_Integer i = 0; i <= e - f; i++) {
                Value v;
                geti(L, &a1, f + i, &v);
                seti(L, &tt, t + i, &v);
            }
        } else {
            for (lua_Integer i = e - f; i >= 0; i--) {
                Value v;
                geti(L, &a1, f + i, &v);
                seti(L, &tt, t + i, &v);
            }
        }
    }
    lua_pushvalue_v(L, &tt);
    return 1;
}

// sort: the elements are copied into a scratch table on the stack, sorted there, and copied back
typedef struct SortState {
    lua_State *L;
    Value *a; // 1-based view, refreshed after each comparison (the scratch table doesn't move)
    Value cmp;
    int hascmp;
} SortState;

static int sort_lt(SortState *ss, const Value *x, const Value *y) {
    lua_State *L = ss->L;
    if (!ss->hascmp) return vm_lessthan(L, x, y);
    int func = L->top;
    lua_pushvalue_v(L, &ss->cmp);
    lua_pushvalue_v(L, x);
    lua_pushvalue_v(L, y);
    vm_call(L, func, 1);
    int r = !isfalse(&S(func));
    L->top = func;
    return r;
}

static void auxsort(SortState *ss, lua_Integer lo, lua_Integer up) {
    lua_State *L = ss->L;
    Value *a = ss->a;
    while (lo < up) {
        if (sort_lt(ss, &a[up], &a[lo])) {
            Value t = a[lo];
            a[lo] = a[up];
            a[up] = t;
        }
        if (up - lo == 1) break;
        lua_Integer p = lo + (up - lo) / 2;
        if (sort_lt(ss, &a[p], &a[lo])) {
            Value t = a[p];
            a[p] = a[lo];
            a[lo] = t;
        } else if (sort_lt(ss, &a[up], &a[p])) {
            Value t = a[p];
            a[p] = a[up];
            a[up] = t;
        }
        if (up - lo == 2) break;
        Value pivot = a[p];
        // move pivot to up-1
        Value t = a[p];
        a[p] = a[up - 1];
        a[up - 1] = t;
        lua_Integer i = lo, j = up - 1;
        for (;;) {
            while (sort_lt(ss, &a[++i], &pivot))
                if (i == up - 1) lib_error(L, "invalid order function for sorting");
            while (sort_lt(ss, &pivot, &a[--j]))
                if (j < lo) lib_error(L, "invalid order function for sorting");
            if (j < i) break;
            Value x = a[i];
            a[i] = a[j];
            a[j] = x;
        }
        Value x = a[up - 1];
        a[up - 1] = a[i];
        a[i] = x;
        if (i - lo < up - i) {
            auxsort(ss, lo, i - 1);
            lo = i + 1;
        } else {
            auxsort(ss, i + 1, up);
            up = i - 1;
        }
    }
}

static int t_sort(lua_State *L) {
    check_tablike(L, 1);
    Value t = *ARG(1);
    lua_Integer n = len_of(L, &t);
    if (n > 1) {
        if (n >= INT32_MAX) arg_error(L, 1, "array too big");
        SortState ss;
        ss.L = L;
        ss.hascmp = NARGS >= 2 && ARG(2)->t != T_NIL;
        if (ss.hascmp) {
            Value *c = ARG(2);
            if (c->t != T_LFUNC && c->t != T_CFUNC) type_error(L, 2, "function");
            ss.cmp = *c;
        }
        Table *scratch = tab_new(L, (int)n + 1, 0);
        Value sv;
        settab(&sv, scratch);
        lua_pushvalue_v(L, &sv);
        for (lua_Integer i = 1; i <= n; i++) {
            Value v;
            geti(L, &t, i, &v);
            scratch->arr[i - 1] = v;
        }
        ss.a = scratch->arr - 1;
        auxsort(&ss, 1, n);
        for (lua_Integer i = 1; i <= n; i++) seti(L, &t, i, &scratch->arr[i - 1]);
    }
    return 0;
}

void open_table(lua_State *L) {
    static const struct LReg funcs[] = {
        {"insert", t_insert}, {"remove", t_remove}, {"concat", t_concat}, {"pack", t_pack},
        {"unpack", t_unpack}, {"move", t_move}, {"sort", t_sort}, {NULL, NULL},
    };
    new_lib(L, "table", funcs);
}

// --- math ------------------------------------------------------------------------------------

static int push_flt_or_int(lua_State *L, lua_Number f) {
    lua_Integer i;
    if (flt_to_int(f, &i)) lua_pushint(L, i);
    else lua_pushnum(L, f);
    return 1;
}

static int m_abs(lua_State *L) {
    Value *v = ARG(1), n;
    if (!v || !tonumber_v(v, &n)) type_error(L, 1, "number");
    if (n.t == T_INT) lua_pushint(L, n.u.i < 0 ? (lua_Integer)(0u - (lua_Unsigned)n.u.i) : n.u.i);
    else lua_pushnum(L, fabs(n.u.n));
    return 1;
}

static int m_floor(lua_State *L) {
    Value *v = ARG(1), n;
    if (!v || !tonumber_v(v, &n)) type_error(L, 1, "number");
    if (n.t == T_INT) lua_pushint(L, n.u.i);
    else push_flt_or_int(L, floor(n.u.n));
    return 1;
}

static int m_ceil(lua_State *L) {
    Value *v = ARG(1), n;
    if (!v || !tonumber_v(v, &n)) type_error(L, 1, "number");
    if (n.t == T_INT) lua_pushint(L, n.u.i);
    else push_flt_or_int(L, ceil(n.u.n));
    return 1;
}

#define MATH1(name, fn) \
    static int name(lua_State *L) { \
        lua_pushnum(L, fn(check_num(L, 1))); \
        return 1; \
    }
MATH1(m_sqrt, sqrt)
MATH1(m_sin, sin)
MATH1(m_cos, cos)
MATH1(m_tan, tan)
MATH1(m_asin, asin)
MATH1(m_acos, acos)
MATH1(m_exp, exp)

static int m_atan(lua_State *L) {
    lua_pushnum(L, atan2(check_num(L, 1), opt_num(L, 2, 1)));
    return 1;
}

static int m_log(lua_State *L) {
    lua_Number x = check_num(L, 1);
    if (NARGS < 2 || ARG(2)->t == T_NIL) lua_pushnum(L, log(x));
    else {
        lua_Number b = check_num(L, 2);
        if (b == 2.0) lua_pushnum(L, log2(x));
        else if (b == 10.0) lua_pushnum(L, log10(x));
        else lua_pushnum(L, log(x) / log(b));
    }
    return 1;
}

static int m_fmod(lua_State *L) {
    Value *a = ARG(1), *b = ARG(2);
    if (a && b && a->t == T_INT && b->t == T_INT) {
        lua_Integer d = b->u.i;
        if ((lua_Unsigned)d + 1u <= 1u) {
            if (d == 0) arg_error(L, 2, "zero");
            lua_pushint(L, 0);
        } else lua_pushint(L, a->u.i % d);
    } else lua_pushnum(L, fmod(check_num(L, 1), check_num(L, 2)));
    return 1;
}

static int m_modf(lua_State *L) {
    Value *v = ARG(1);
    if (v && v->t == T_INT) {
        lua_pushnum(L, (lua_Number)v->u.i);
        lua_pushnum(L, 0);
        return 2;
    }
    lua_Number n = check_num(L, 1);
    lua_Number ip = (n < 0) ? ceil(n) : floor(n);
    lua_pushnum(L, ip);
    lua_pushnum(L, (n == ip) ? 0.0 : (n - ip));
    return 2;
}

static int m_tointeger(lua_State *L) {
    Value *v = ARG(1);
    lua_Integer i;
    if (v && (v->t == T_INT || v->t == T_FLT || v->t == T_STR) && tointeger_v(v, &i)) lua_pushint(L, i);
    else {
        check_any(L, 1);
        lua_pushnil(L);
    }
    return 1;
}

static int m_type(lua_State *L) {
    Value *v = ARG(1);
    check_any(L, 1);
    if (v->t == T_INT) lua_pushstr(L, "integer");
    else if (v->t == T_FLT) lua_pushstr(L, "float");
    else lua_pushnil(L);
    return 1;
}

static int m_ult(lua_State *L) {
    lua_pushbool(L, (lua_Unsigned)check_int(L, 1) < (lua_Unsigned)check_int(L, 2));
    return 1;
}

static int minmax(lua_State *L, int ismax) {
    int n = NARGS;
    if (n < 1) arg_error(L, 1, "number expected");
    int best = 1;
    check_num(L, 1);
    for (int i = 2; i <= n; i++) {
        check_num(L, i);
        Value a = *ARG(i), b = *ARG(best);
        Value na, nb;
        tonumber_v(&a, &na);
        tonumber_v(&b, &nb);
        if (ismax ? vm_lessthan(L, &nb, &na) : vm_lessthan(L, &na, &nb)) best = i;
    }
    Value r;
    tonumber_v(ARG(best), &r);
    lua_pushvalue_v(L, &r);
    return 1;
}
static int m_max(lua_State *L) { return minmax(L, 1); }
static int m_min(lua_State *L) { return minmax(L, 0); }

// xoshiro256**, as Lua uses
static uint64_t rotl(uint64_t x, int n) { return (x << n) | (x >> (64 - n)); }
static uint64_t rstate[4];
static uint64_t next_rand(void) {
    uint64_t s0 = rstate[0], s1 = rstate[1], s2 = rstate[2] ^ s0, s3 = rstate[3] ^ s1;
    uint64_t res = rotl(s1 * 5, 7) * 9;
    s1 <<= 17;
    rstate[0] = s0 ^ s3;
    rstate[1] = s0 ^ s2;
    rstate[2] = s2 ^ s1;
    rstate[3] = rotl(s3, 45);
    (void)s1;
    return res;
}

static void set_seed(lua_Integer n1, lua_Integer n2) {
    rstate[0] = (uint64_t)n1;
    rstate[1] = 0xff;
    rstate[2] = (uint64_t)n2;
    rstate[3] = 0;
    for (int i = 0; i < 16; i++) next_rand();
}

static lua_Unsigned project(lua_Unsigned ran, lua_Unsigned n) {
    if ((n & (n + 1)) == 0) return ran & n;
    lua_Unsigned lim = n;
    lim |= (lim >> 1);
    lim |= (lim >> 2);
    lim |= (lim >> 4);
    lim |= (lim >> 8);
    lim |= (lim >> 16);
    lim |= (lim >> 32);
    while ((ran &= lim) > n) ran = next_rand();
    return ran;
}

static int m_random(lua_State *L) {
    uint64_t rv = next_rand();
    lua_Integer low, up;
    switch (NARGS) {
    case 0: lua_pushnum(L, (lua_Number)(rv >> 11) * (0.5 / ((uint64_t)1 << 52))); return 1;
    case 1:
        low = 1;
        up = check_int(L, 1);
        if (up == 0) {
            lua_pushint(L, (lua_Integer)rv);
            return 1;
        }
        break;
    case 2:
        low = check_int(L, 1);
        up = check_int(L, 2);
        break;
    default: lib_error(L, "wrong number of arguments");
    }
    if (low > up) arg_error(L, NARGS, "interval is empty");
    lua_pushint(L, (lua_Integer)(project(rv, (lua_Unsigned)up - (lua_Unsigned)low) + (lua_Unsigned)low));
    return 1;
}

static int m_randomseed(lua_State *L) {
    lua_Integer n1, n2;
    if (NARGS == 0) {
        n1 = (lua_Integer)time(NULL);
        n2 = (lua_Integer)(uintptr_t)L;
    } else {
        Value *v = ARG(1);
        if (v->t == T_FLT) n1 = (lua_Integer)v->u.n;
        else n1 = check_int(L, 1);
        n2 = opt_int(L, 2, 0);
    }
    set_seed(n1, n2);
    lua_pushint(L, n1);
    lua_pushint(L, n2);
    return 2;
}

void open_math(lua_State *L) {
    static const struct LReg funcs[] = {
        {"abs", m_abs}, {"floor", m_floor}, {"ceil", m_ceil}, {"sqrt", m_sqrt}, {"sin", m_sin},
        {"cos", m_cos}, {"tan", m_tan}, {"asin", m_asin}, {"acos", m_acos}, {"atan", m_atan},
        {"exp", m_exp}, {"log", m_log}, {"fmod", m_fmod}, {"modf", m_modf},
        {"tointeger", m_tointeger}, {"type", m_type}, {"ult", m_ult}, {"max", m_max}, {"min", m_min},
        {"random", m_random}, {"randomseed", m_randomseed}, {NULL, NULL},
    };
    Table *t = new_lib(L, "math", funcs);
    Value v;
    setflt(&v, 3.141592653589793238462643383279502884);
    set_field(L, t, "pi", &v);
    setflt(&v, HUGE_VAL);
    set_field(L, t, "huge", &v);
    setint(&v, INT64_MAX);
    set_field(L, t, "maxinteger", &v);
    setint(&v, INT64_MIN);
    set_field(L, t, "mininteger", &v);
    set_seed((lua_Integer)time(NULL), (lua_Integer)(uintptr_t)L);
}
