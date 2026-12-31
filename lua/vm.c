// exs Lua: the virtual machine. Runs the stack-machine bytecode from compile.c, and holds
// the language's semantics: conversions, metamethods, calls, errors and coroutines.
//
// Calls from Lua to Lua don't use the C stack: they push a CallInfo and the loop in execute()
// carries on in the new frame. pcall, xpcall and coroutine.yield called from Lua are run by
// the loop itself too, so a coroutine can yield from inside a pcall.
#include "lua.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

const char *const opnames[] = {
#define X(n) #n,
    OPCODES(X)
#undef X
};

// --- errors ----------------------------------------------------------------------------------

_Noreturn void lua_throw(lua_State *L, int status) {
    if (status == ST_ERRMEM) {
        if (L->top >= L->stacksize) L->top = L->stacksize - 1;
        setstr(&S(L->top), L->G->memerr);
        L->top++;
    }
    if (!L->errjmp) {
        Value *v = &S(L->top - 1);
        fprintf(stderr, "lua: PANIC: unprotected error: %s\n", v->t == T_STR ? strv(v)->s : "?");
        exit(1);
    }
    L->errjmp->status = status;
    longjmp(L->errjmp->b, 1);
}

int current_line(lua_State *L, CallInfo *ci) {
    if (!(ci->flags & CI_LUA)) return -1;
    Proto *p = lclv(&S(ci->func))->p;
    int pc = ci->pc - 1;
    if (pc < 0) pc = 0;
    return pc < p->ncode ? p->lines[pc] : p->lastline;
}

static void where_ci(lua_State *L, CallInfo *ci, char *buf, size_t n) {
    buf[0] = 0;
    if (ci && (ci->flags & CI_LUA)) {
        char id[80];
        chunk_id(id, lclv(&S(ci->func))->p->source->s, sizeof id);
        snprintf(buf, n, "%s:%d: ", id, current_line(L, ci));
    }
}

void push_where(lua_State *L, int level, char *buf, size_t n) {
    int idx = L->nci - 1 - level;
    where_ci(L, idx >= 1 || (idx == 0 && (L->ci[0].flags & CI_LUA)) ? &L->ci[idx] : NULL, buf, n);
}

_Noreturn void rt_error(lua_State *L, const char *fmt, ...) {
    char msg[512], where[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    where_ci(L, &L->ci[L->nci - 1], where, sizeof where);
    stack_ensure(L, 1);
    lua_pushfstr(L, "%s%s", where, msg);
    lua_throw(L, ST_ERRRUN);
}

static const char *const tnames[] = {"nil", "boolean", "number", "number", "string", "table",
                                     "function", "function", "userdata", "thread", "proto", "upvalue"};

const char *typename_of(int t) { return tnames[t]; }

const char *objtypename(lua_State *L, const Value *v) {
    Table *mt = NULL;
    if (v->t == T_TABLE) mt = tabv(v)->meta;
    else if (v->t == T_UDATA) mt = udv(v)->meta;
    if (mt) {
        const Value *n = tab_getstr(mt, L->G->tmname[TM_NAME]);
        if (n->t == T_STR) return strv(n)->s;
    }
    return tnames[v->t];
}

// " (global 'x')" for operand `which` of the running instruction
static void varinfo(lua_State *L, int which, char *buf, size_t n) {
    buf[0] = 0;
    CallInfo *ci = &L->ci[L->nci - 1];
    if (!(ci->flags & CI_LUA)) return;
    Proto *p = lclv(&S(ci->func))->p;
    int pc = ci->pc - 1;
    if (pc < 0 || pc >= p->ncode) return;
    int32_t nm = p->names[2 * pc + which];
    if (nm < 0) return;
    int kind = (int)((uint32_t)nm >> 24), k = nm & 0xffffff;
    if (k >= p->nk || p->k[k].t != T_STR) return;
    static const char *const kinds[] = {"", "global", "local", "field", "method", "upvalue", "constant"};
    snprintf(buf, n, " (%s '%s')", kinds[kind], strv(&p->k[k])->s);
}

static _Noreturn void typeerror_at(lua_State *L, const Value *v, const char *op, int which) {
    char info[160];
    varinfo(L, which, info, sizeof info);
    rt_error(L, "attempt to %s a %s value%s", op, objtypename(L, v), info);
}

_Noreturn void rt_typeerror(lua_State *L, const Value *v, const char *op) { typeerror_at(L, v, op, 0); }

// --- conversions -----------------------------------------------------------------------------

int flt_to_int(lua_Number n, lua_Integer *out) {
    if (n != n) return 0;
    if (n >= -9223372036854775808.0 && n < 9223372036854775808.0) {
        lua_Integer i = (lua_Integer)n;
        if ((lua_Number)i == n) {
            *out = i;
            return 1;
        }
    }
    return 0;
}

static int is_sp(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

static int hexdig(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int str2number(const char *s, size_t len, Value *out) {
    const char *p = s, *e = s + len;
    while (p < e && is_sp((unsigned char)*p)) p++;
    while (e > p && is_sp((unsigned char)e[-1])) e--;
    if (p == e) return 0;
    int neg = 0;
    const char *start = p;
    if (*p == '-' || *p == '+') {
        neg = *p == '-';
        p++;
    }
    if (p + 1 < e && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        lua_Unsigned iv = 0;
        double m = 0;
        int exp = 0, any = 0, dot = 0, isflt = 0;
        for (; p < e; p++) {
            if (*p == '.') {
                if (dot) return 0;
                dot = 1;
                isflt = 1;
                continue;
            }
            int d = hexdig((unsigned char)*p);
            if (d < 0) break;
            iv = iv * 16 + (lua_Unsigned)d;
            m = m * 16 + d;
            if (dot) exp -= 4;
            any = 1;
        }
        if (!any) return 0;
        if (p < e && (*p == 'p' || *p == 'P')) {
            isflt = 1;
            p++;
            int eneg = 0, ev = 0, ed = 0;
            if (p < e && (*p == '+' || *p == '-')) eneg = *p++ == '-';
            while (p < e && *p >= '0' && *p <= '9') {
                if (ev < 100000) ev = ev * 10 + (*p - '0');
                p++;
                ed = 1;
            }
            if (!ed) return 0;
            exp += eneg ? -ev : ev;
        }
        if (p != e) return 0;
        if (isflt) setflt(out, (neg ? -1 : 1) * ldexp(m, exp));
        else setint(out, (lua_Integer)(neg ? 0u - iv : iv));
        return 1;
    }
    // decimal
    int isflt = 0, any = 0;
    const char *q = p;
    while (q < e && *q >= '0' && *q <= '9') q++, any = 1;
    if (q < e && *q == '.') {
        isflt = 1;
        q++;
        while (q < e && *q >= '0' && *q <= '9') q++, any = 1;
    }
    if (!any) return 0;
    if (q < e && (*q == 'e' || *q == 'E')) {
        isflt = 1;
        q++;
        if (q < e && (*q == '+' || *q == '-')) q++;
        if (q >= e || !(*q >= '0' && *q <= '9')) return 0;
        while (q < e && *q >= '0' && *q <= '9') q++;
    }
    if (q != e) return 0;
    if (!isflt) {
        lua_Unsigned v = 0;
        int overflow = 0;
        for (const char *r = p; r < e; r++) {
            int d = *r - '0';
            if (v >= 922337203685477580ULL && (v > 922337203685477580ULL || d > 7 + neg)) {
                overflow = 1;
                break;
            }
            v = v * 10 + (lua_Unsigned)d;
        }
        if (!overflow) {
            setint(out, neg ? (lua_Integer)(0u - v) : (lua_Integer)v);
            return 1;
        }
    }
    char tmp[256];
    size_t n = (size_t)(e - start);
    if (n >= sizeof tmp) return 0;
    memcpy(tmp, start, n);
    tmp[n] = 0;
    char *end;
    double d = strtod(tmp, &end);
    if (*end) return 0;
    setflt(out, d);
    return 1;
}

int num2str(const Value *v, char *buf) {
    if (v->t == T_INT) return sprintf(buf, "%lld", (long long)v->u.i);
    double n = v->u.n;
    if (n != n) return sprintf(buf, "%s", signbit(n) ? "-nan" : "nan");
    if (isinf(n)) return sprintf(buf, "%s", n < 0 ? "-inf" : "inf");
    int len = snprintf(buf, 64, "%.14g", n);
    if (buf[strspn(buf, "-0123456789")] == 0) {
        buf[len++] = '.';
        buf[len++] = '0';
        buf[len] = 0;
    }
    return len;
}

String *tostring_basic(lua_State *L, const Value *v) {
    if (v->t == T_STR) return strv(v);
    char b[64];
    int n = num2str(v, b);
    return str_new(L, b, (size_t)n);
}

int tonumber_v(const Value *v, Value *out) {
    if (isnum(v)) {
        *out = *v;
        return 1;
    }
    if (v->t == T_STR) return str2number(strv(v)->s, strv(v)->len, out);
    return 0;
}

int tointeger_v(const Value *v, lua_Integer *out) {
    Value n;
    if (!tonumber_v(v, &n)) return 0;
    if (n.t == T_INT) {
        *out = n.u.i;
        return 1;
    }
    return flt_to_int(n.u.n, out);
}

static lua_Number tofl(const Value *v) { return v->t == T_INT ? (lua_Number)v->u.i : v->u.n; }

// --- metamethods -----------------------------------------------------------------------------

const Value *get_tm(lua_State *L, const Value *o, int ev) {
    Table *mt;
    switch (o->t) {
    case T_TABLE: mt = tabv(o)->meta; break;
    case T_UDATA: mt = udv(o)->meta; break;
    case T_STR: mt = L->G->strmeta; break;
    default: mt = NULL;
    }
    if (!mt) return NULL;
    if (ev <= TM_EQ && (mt->flags & (1u << ev))) return NULL;
    const Value *tm = tab_getstr(mt, L->G->tmname[ev]);
    if (tm->t == T_NIL) {
        if (ev <= TM_EQ) mt->flags |= (uint8_t)(1u << ev);
        return NULL;
    }
    return tm;
}

// calls f(a, b) and stores one result in *out (if out)
static void call_tm(lua_State *L, const Value *f, const Value *a, const Value *b, Value *out) {
    Value fv = *f, av = *a, bv = *b;
    stack_ensure(L, 3);
    int func = L->top;
    S(L->top++) = fv;
    S(L->top++) = av;
    S(L->top++) = bv;
    vm_call(L, func, out ? 1 : 0);
    if (out) *out = S(func);
    L->top = func;
}

void vm_gettable(lua_State *L, const Value *t0, const Value *k0, Value *out) {
    Value t = *t0, k = *k0;
    for (int loop = 0; loop < 2000; loop++) {
        const Value *tm;
        if (t.t == T_TABLE) {
            const Value *v = tab_get(tabv(&t), &k);
            if (v->t != T_NIL) {
                *out = *v;
                return;
            }
            tm = get_tm(L, &t, TM_INDEX);
            if (!tm) {
                setnil(out);
                return;
            }
        } else {
            tm = get_tm(L, &t, TM_INDEX);
            if (!tm) {
                if (L->ci[L->nci - 1].flags & CI_LUA) {
                    // an index with a constant key names the key as a field
                    char info[160];
                    varinfo(L, 0, info, sizeof info);
                    if (!info[0] && k.t == T_STR && t0 == k0) info[0] = 0;
                    rt_error(L, "attempt to index a %s value%s", objtypename(L, &t), info);
                }
                rt_error(L, "attempt to index a %s value", objtypename(L, &t));
            }
        }
        if (tm->t == T_LFUNC || tm->t == T_CFUNC) {
            call_tm(L, tm, &t, &k, out);
            return;
        }
        t = *tm;
    }
    rt_error(L, "'__index' chain too long; possible loop");
}

void vm_settable(lua_State *L, const Value *t0, const Value *k0, const Value *v0) {
    Value t = *t0, k = *k0, v = *v0;
    for (int loop = 0; loop < 2000; loop++) {
        const Value *tm;
        if (t.t == T_TABLE) {
            Table *h = tabv(&t);
            const Value *old = tab_get(h, &k);
            if (old->t != T_NIL || !(tm = get_tm(L, &t, TM_NEWINDEX))) {
                if (k.t == T_NIL) rt_error(L, "index is nil");
                if (k.t == T_FLT && k.u.n != k.u.n) rt_error(L, "index is NaN");
                tab_set(L, h, &k, &v);
                return;
            }
        } else {
            tm = get_tm(L, &t, TM_NEWINDEX);
            if (!tm) rt_typeerror(L, &t, "index");
        }
        if (tm->t == T_LFUNC || tm->t == T_CFUNC) {
            Value fv = *tm;
            stack_ensure(L, 4);
            int func = L->top;
            S(L->top++) = fv;
            S(L->top++) = t;
            S(L->top++) = k;
            S(L->top++) = v;
            vm_call(L, func, 0);
            L->top = func;
            return;
        }
        t = *tm;
    }
    rt_error(L, "'__newindex' chain too long; possible loop");
}

// --- comparison ------------------------------------------------------------------------------

int vm_rawequal(const Value *a, const Value *b) {
    if (a->t != b->t) {
        if (a->t == T_INT && b->t == T_FLT) return (lua_Number)a->u.i == b->u.n && flt_to_int(b->u.n, &(lua_Integer){0}) && (lua_Integer)b->u.n == a->u.i;
        if (a->t == T_FLT && b->t == T_INT) return vm_rawequal(b, a);
        return 0;
    }
    switch (a->t) {
    case T_NIL: return 1;
    case T_BOOL: return a->u.b == b->u.b;
    case T_INT: return a->u.i == b->u.i;
    case T_FLT: return a->u.n == b->u.n;
    default: return a->u.gc == b->u.gc;
    }
}

int vm_equal(lua_State *L, const Value *a, const Value *b) {
    if (a->t != b->t || (a->t != T_TABLE && a->t != T_UDATA)) return vm_rawequal(a, b);
    if (a->u.gc == b->u.gc) return 1;
    const Value *tm = get_tm(L, a, TM_EQ);
    if (!tm) tm = get_tm(L, b, TM_EQ);
    if (!tm) return 0;
    Value r;
    call_tm(L, tm, a, b, &r);
    return !isfalse(&r);
}

static int lt_intflt(lua_Integer i, lua_Number f) { // i < f
    if (f != f) return 0;
    if (f >= 9223372036854775808.0) return 1;
    if (f > -9223372036854775808.0) return i < (lua_Integer)ceil(f) || (i == (lua_Integer)ceil(f) && 0);
    return 0;
}
static int le_intflt(lua_Integer i, lua_Number f) { // i <= f
    if (f != f) return 0;
    if (f >= 9223372036854775808.0) return 1;
    if (f >= -9223372036854775808.0) return i <= (lua_Integer)floor(f);
    return 0;
}

static int str_cmp(String *a, String *b) {
    size_t n = a->len < b->len ? a->len : b->len;
    int c = memcmp(a->s, b->s, n);
    if (c) return c;
    return a->len < b->len ? -1 : a->len > b->len;
}

static _Noreturn void order_error(lua_State *L, const Value *a, const Value *b) {
    const char *t1 = objtypename(L, a), *t2 = objtypename(L, b);
    if (strcmp(t1, t2) == 0) rt_error(L, "attempt to compare two %s values", t1);
    rt_error(L, "attempt to compare %s with %s", t1, t2);
}

static int num_lt(const Value *a, const Value *b) {
    if (a->t == T_INT) return b->t == T_INT ? a->u.i < b->u.i : lt_intflt(a->u.i, b->u.n);
    if (b->t == T_FLT) return a->u.n < b->u.n;
    // f < i  ==  not (i <= f), unless NaN
    if (a->u.n != a->u.n) return 0;
    return !le_intflt(b->u.i, a->u.n);
}

static int num_le(const Value *a, const Value *b) {
    if (a->t == T_INT) return b->t == T_INT ? a->u.i <= b->u.i : le_intflt(a->u.i, b->u.n);
    if (b->t == T_FLT) return a->u.n <= b->u.n;
    if (a->u.n != a->u.n) return 0;
    return !lt_intflt(b->u.i, a->u.n);
}

int vm_lessthan(lua_State *L, const Value *a, const Value *b) {
    if (isnum(a) && isnum(b)) return num_lt(a, b);
    if (a->t == T_STR && b->t == T_STR) return str_cmp(strv(a), strv(b)) < 0;
    const Value *tm = get_tm(L, a, TM_LT);
    if (!tm) tm = get_tm(L, b, TM_LT);
    if (!tm) order_error(L, a, b);
    Value r;
    call_tm(L, tm, a, b, &r);
    return !isfalse(&r);
}

int vm_lessequal(lua_State *L, const Value *a, const Value *b) {
    if (isnum(a) && isnum(b)) return num_le(a, b);
    if (a->t == T_STR && b->t == T_STR) return str_cmp(strv(a), strv(b)) <= 0;
    const Value *tm = get_tm(L, a, TM_LE);
    if (!tm) tm = get_tm(L, b, TM_LE);
    if (!tm) order_error(L, a, b);
    Value r;
    call_tm(L, tm, a, b, &r);
    return !isfalse(&r);
}

// --- arithmetic ------------------------------------------------------------------------------

static lua_Integer int_mod(lua_State *L, lua_Integer a, lua_Integer b) {
    if (b == 0) rt_error(L, "attempt to perform 'n%%0'");
    if (b == -1) return 0;
    lua_Integer r = a % b;
    if (r != 0 && (r ^ b) < 0) r += b;
    return r;
}

static lua_Integer int_idiv(lua_State *L, lua_Integer a, lua_Integer b) {
    if (b == 0) rt_error(L, "attempt to divide by zero");
    if (b == -1) return (lua_Integer)(0u - (lua_Unsigned)a);
    lua_Integer q = a / b;
    if ((a % b != 0) && ((a ^ b) < 0)) q--;
    return q;
}

static lua_Number flt_mod(lua_Number a, lua_Number b) {
    lua_Number m = fmod(a, b);
    if ((m > 0) ? b < 0 : (m < 0 && b != m)) m += b;
    return m;
}

static lua_Integer shift_left(lua_Integer x, lua_Integer y) {
    if (y < 0) {
        if (y <= -64) return 0;
        return (lua_Integer)((lua_Unsigned)x >> (-y));
    }
    if (y >= 64) return 0;
    return (lua_Integer)((lua_Unsigned)x << y);
}

static int op_tm(int op) {
    switch (op) {
    case OP_ADD: return TM_ADD;
    case OP_SUB: return TM_SUB;
    case OP_MUL: return TM_MUL;
    case OP_MOD: return TM_MOD;
    case OP_POW: return TM_POW;
    case OP_DIV: return TM_DIV;
    case OP_IDIV: return TM_IDIV;
    case OP_BAND: return TM_BAND;
    case OP_BOR: return TM_BOR;
    case OP_BXOR: return TM_BXOR;
    case OP_SHL: return TM_SHL;
    case OP_SHR: return TM_SHR;
    case OP_UNM: return TM_UNM;
    case OP_BNOT: return TM_BNOT;
    }
    return TM_ADD;
}

static int arith_raw(lua_State *L, int op, const Value *a, const Value *b, Value *out) {
    if ((op >= OP_BAND && op <= OP_SHR) || op == OP_BNOT) {
        lua_Integer x, y;
        if (!tointeger_v(a, &x) || !tointeger_v(b, &y)) return 0;
        if (a->t == T_STR || b->t == T_STR) return 0; // strings don't do bitwise
        switch (op) {
        case OP_BAND: setint(out, x & y); break;
        case OP_BOR: setint(out, x | y); break;
        case OP_BXOR: setint(out, x ^ y); break;
        case OP_SHL: setint(out, shift_left(x, y)); break;
        case OP_SHR: setint(out, shift_left(x, (lua_Integer)(0u - (lua_Unsigned)y))); break;
        case OP_BNOT: setint(out, ~x); break;
        }
        return 1;
    }
    Value na, nb;
    if (!tonumber_v(a, &na) || !tonumber_v(b, &nb)) return 0;
    if (na.t == T_INT && nb.t == T_INT && op != OP_DIV && op != OP_POW) {
        lua_Unsigned x = (lua_Unsigned)na.u.i, y = (lua_Unsigned)nb.u.i;
        switch (op) {
        case OP_ADD: setint(out, (lua_Integer)(x + y)); break;
        case OP_SUB: setint(out, (lua_Integer)(x - y)); break;
        case OP_MUL: setint(out, (lua_Integer)(x * y)); break;
        case OP_MOD: setint(out, int_mod(L, na.u.i, nb.u.i)); break;
        case OP_IDIV: setint(out, int_idiv(L, na.u.i, nb.u.i)); break;
        case OP_UNM: setint(out, (lua_Integer)(0u - x)); break;
        }
        return 1;
    }
    lua_Number x = tofl(&na), y = tofl(&nb);
    switch (op) {
    case OP_ADD: setflt(out, x + y); break;
    case OP_SUB: setflt(out, x - y); break;
    case OP_MUL: setflt(out, x * y); break;
    case OP_DIV: setflt(out, x / y); break;
    case OP_MOD:
        if (isinf(y) && !isinf(x) && x == x) setflt(out, (x == 0 || (x > 0) == (y > 0)) ? x : y);
        else setflt(out, flt_mod(x, y));
        break;
    case OP_POW: setflt(out, y == 2 ? x * x : pow(x, y)); break;
    case OP_IDIV: setflt(out, floor(x / y)); break;
    case OP_UNM: setflt(out, -x); break;
    }
    return 1;
}

void vm_arith(lua_State *L, int op, const Value *a0, const Value *b0, Value *out) {
    Value a = *a0, b = *b0;
    if (arith_raw(L, op, &a, &b, out)) return;
    int ev = op_tm(op);
    const Value *tm = get_tm(L, &a, ev);
    if (!tm) tm = get_tm(L, &b, ev);
    if (tm) {
        call_tm(L, tm, &a, &b, out);
        return;
    }
    int unary = op == OP_UNM || op == OP_BNOT;
    if ((op >= OP_BAND && op <= OP_SHR) || op == OP_BNOT) {
        if (isnum(&a) && isnum(&b)) rt_error(L, "number has no integer representation");
        const Value *bad = (isnum(&a) && !unary) ? &b : &a;
        typeerror_at(L, bad, "perform bitwise operation on", bad == &b);
    }
    if (a.t == T_STR || b.t == T_STR) { // the string library's arithmetic metamethods say this
        static const char *const names[] = {"add", "sub", "mul", "mod", "pow", "div", "idiv"};
        const char *nm = op == OP_UNM ? "unm" : names[op - OP_ADD];
        rt_error(L, "attempt to %s a '%s' with a '%s'", nm, objtypename(L, &a), objtypename(L, &b));
    }
    Value tmp;
    const Value *bad = (tonumber_v(&a, &tmp) && !unary) ? &b : &a;
    typeerror_at(L, bad, "perform arithmetic on", bad == &b);
}

void vm_len(lua_State *L, const Value *v0, Value *out) {
    Value v = *v0;
    if (v.t == T_STR) {
        setint(out, (lua_Integer)strv(&v)->len);
        return;
    }
    const Value *tm = get_tm(L, &v, TM_LEN);
    if (tm) {
        call_tm(L, tm, &v, &v, out);
        return;
    }
    if (v.t == T_TABLE) {
        setint(out, tab_len(tabv(&v)));
        return;
    }
    rt_typeerror(L, &v, "get length of");
}

static int tostr_inplace(lua_State *L, Value *v) {
    if (v->t == T_STR) return 1;
    if (!isnum(v)) return 0;
    setstr(v, tostring_basic(L, v));
    return 1;
}

void vm_concat(lua_State *L, int total) {
    while (total > 1) {
        int top = L->top;
        Value *a = &S(top - 2), *b = &S(top - 1);
        if (!((a->t == T_STR || isnum(a)) && tostr_inplace(L, b))) {
            Value av = *a, bv = *b;
            const Value *tm = get_tm(L, &av, TM_CONCAT);
            if (!tm) tm = get_tm(L, &bv, TM_CONCAT);
            if (!tm) {
                const Value *bad = (av.t == T_STR || isnum(&av)) ? &bv : &av;
                rt_typeerror(L, bad, "concatenate");
            }
            Value r;
            call_tm(L, tm, &av, &bv, &r);
            S(top - 2) = r;
            L->top = top - 1;
            total--;
            continue;
        }
        // as many strings as possible from the top down
        int n = 1;
        size_t len = strv(b)->len;
        while (n < total) {
            Value *x = &S(top - n - 1);
            if (!tostr_inplace(L, x)) break;
            len += strv(x)->len;
            n++;
        }
        char *buf = malloc(len + 1);
        if (!buf) lua_throw(L, ST_ERRMEM);
        size_t off = 0;
        for (int i = n; i >= 1; i--) {
            String *s = strv(&S(top - i));
            memcpy(buf + off, s->s, s->len);
            off += s->len;
        }
        String *r = str_new(L, buf, len);
        free(buf);
        setstr(&S(top - n), r);
        L->top = top - n + 1;
        total -= n - 1;
    }
}

// --- upvalues and to-be-closed variables -----------------------------------------------------

static UpVal *find_upval(lua_State *L, int idx) {
    UpVal **pp = &L->openupval, *uv;
    while ((uv = *pp) && uv->idx >= idx) {
        if (uv->idx == idx) return uv;
        pp = &uv->opennext;
    }
    UpVal *n = upval_new(L);
    n->open = 1;
    n->idx = idx;
    n->th = L;
    n->opennext = *pp;
    *pp = n;
    return n;
}

void vm_close_upvals(lua_State *L, int level) {
    UpVal *uv;
    while ((uv = L->openupval) && uv->idx >= level) {
        uv->closed = S(uv->idx);
        uv->open = 0;
        L->openupval = uv->opennext;
    }
}

static void close_tbc(lua_State *L, int level, const Value *err) {
    while (L->ntbc && L->tbc[L->ntbc - 1] >= level) {
        int slot = L->tbc[--L->ntbc];
        Value v = S(slot);
        const Value *tm = get_tm(L, &v, TM_CLOSE);
        if (!tm) continue;
        Value e;
        if (err) e = *err;
        else setnil(&e);
        call_tm(L, tm, &v, &e, NULL);
    }
}

static void add_tbc(lua_State *L, int slot) {
    Value *v = &S(slot);
    if (isfalse(v)) return;
    if (!get_tm(L, v, TM_CLOSE)) {
        // the variable's name
        CallInfo *ci = &L->ci[L->nci - 1];
        Proto *p = lclv(&S(ci->func))->p;
        const char *name = "?";
        int target = slot - ci->base, pc = ci->pc - 1, n = 0;
        for (int i = 0; i < p->nloc; i++)
            if (p->locs[i].startpc <= pc + 1 && (p->locs[i].endpc < 0 || pc < p->locs[i].endpc)) {
                if (n == target) name = p->locs[i].name->s;
                n++;
            }
        rt_error(L, "variable '%s' got a non-closable value", name);
    }
    if (L->ntbc == L->tbccap) {
        int ncap = L->tbccap ? L->tbccap * 2 : 8;
        L->tbc = lrealloc(L, L->tbc, L->tbccap * sizeof(int), ncap * sizeof(int));
        L->tbccap = ncap;
    }
    L->tbc[L->ntbc++] = slot;
}

// --- calls -----------------------------------------------------------------------------------

static void poscall(lua_State *L, int first, int n) {
    CallInfo *ci = &L->ci[L->nci - 1];
    int dest = ci->func, wanted = ci->nresults;
    if (wanted < 0) wanted = n;
    if (dest + wanted > L->stacksize) {
        int t = L->top;
        L->top = dest;
        stack_ensure(L, wanted);
        L->top = t;
    }
    for (int j = 0; j < wanted; j++) {
        if (j < n) S(dest + j) = S(first + j);
        else setnil(&S(dest + j));
    }
    L->top = dest + wanted;
    L->nci--;
}

static _Noreturn void call_error(lua_State *L, const Value *f) {
    char info[160];
    varinfo(L, 0, info, sizeof info);
    rt_error(L, "attempt to call a %s value%s", objtypename(L, f), info);
}

// Sets up a call of the function at `func` with the arguments above it. A Lua function gets a
// new frame (returns 1); a C function runs to completion here (returns 0).
static int precall(lua_State *L, int func, int nres) {
    for (int tries = 0;; tries++) {
        Value *f = &S(func);
        if (f->t == T_LFUNC) {
            Proto *p = lclv(f)->p;
            int nargs = L->top - func - 1;
            stack_ensure(L, p->maxstack + p->nparams + 8);
            int base, nvar = 0;
            if (!p->vararg) {
                for (; nargs < p->nparams; nargs++) setnil(&S(L->top++));
                base = func + 1;
            } else {
                for (; nargs < p->nparams; nargs++) setnil(&S(L->top++));
                nvar = nargs - p->nparams;
                base = L->top;
                for (int j = 0; j < p->nparams; j++) {
                    S(L->top++) = S(func + 1 + j);
                    setnil(&S(func + 1 + j));
                }
            }
            L->top = base + p->nparams;
            ci_push(L);
            CallInfo *ci = &L->ci[L->nci - 1];
            ci->func = func;
            ci->base = base;
            ci->pc = 0;
            ci->nresults = nres;
            ci->nvarargs = nvar;
            ci->flags = CI_LUA;
            return 1;
        }
        if (f->t == T_CFUNC) {
            CClosure *c = cclv(f);
            stack_ensure(L, 24);
            ci_push(L);
            CallInfo *ci = &L->ci[L->nci - 1];
            ci->func = func;
            ci->base = func + 1;
            ci->nresults = nres;
            ci->flags = 0;
            int n = c->fn(L);
            poscall(L, L->top - n, n);
            return 0;
        }
        const Value *tm = get_tm(L, f, TM_CALL);
        if (!tm || tries > 100) call_error(L, f);
        Value tmv = *tm;
        stack_ensure(L, 1);
        for (int j = L->top; j > func; j--) S(j) = S(j - 1);
        L->top++;
        S(func) = tmv;
    }
}

static int run(lua_State *L, int entry);

void vm_call(lua_State *L, int func, int nres) {
    if (++L->ncalls >= LUAI_MAXCCALLS) {
        if (L->ncalls == LUAI_MAXCCALLS) rt_error(L, "stack overflow (C stack)");
        else if (L->ncalls >= LUAI_MAXCCALLS + 20) lua_throw(L, ST_ERRERR);
    }
    if (precall(L, func, nres)) {
        L->ci[L->nci - 1].flags |= CI_FRESH;
        run(L, L->nci - 1);
    }
    L->ncalls--;
}

int vm_pcall(lua_State *L, int func, int nres) { return vm_pcallh(L, func, nres, NULL); }

// calls handler(err) where the error happened, before the frames are dropped (for tracebacks)
static void call_handler(lua_State *L, const Value *handler, Value *err) {
    Value h = *handler;
    stack_ensure(L, 2);
    int f = L->top;
    S(L->top++) = h;
    S(L->top++) = *err;
    vm_pcall(L, f, 1);
    *err = S(f);
    L->top = f;
}

int vm_pcallh(lua_State *L, int func, int nres, const Value *handler) {
    int oldnci = L->nci, oldcalls = L->ncalls, oldentries = L->nentries, oldtbc = L->ntbc;
    ErrJmp ej;
    ej.prev = L->errjmp;
    L->errjmp = &ej;
    if (setjmp(ej.b) == 0) {
        vm_call(L, func, nres);
        L->errjmp = ej.prev;
        return ST_OK;
    }
    L->errjmp = ej.prev;
    L->ncalls = oldcalls;
    L->nentries = oldentries;
    Value err = S(L->top - 1);
    int status = ej.status;
    if (handler) call_handler(L, handler, &err);
    L->nci = oldnci;
    if (L->ntbc > oldtbc) { // close them, protected
        ErrJmp ej2;
        ej2.prev = L->errjmp;
        L->errjmp = &ej2;
        if (setjmp(ej2.b) == 0) close_tbc(L, func, &err);
        else {
            err = S(L->top - 1);
            L->ntbc = oldtbc;
        }
        L->errjmp = ej2.prev;
    }
    vm_close_upvals(L, func);
    S(func) = err;
    L->top = func + 1;
    return status;
}

// pcall/xpcall: the callee returned (or failed); the pcall frame is on top
static void finish_pcall(lua_State *L) {
    CallInfo *ci = &L->ci[L->nci - 1];
    int func = ci->func;
    int n = L->top - (func + 1);
    setbool(&S(func), 1);
    poscall(L, func, n + 1);
}

// recover from an error at the protected frame pi
static void recover(lua_State *L, int pi) {
    Value err = S(L->top - 1);
    int func = L->ci[pi].func;
    int flags = L->ci[pi].flags;
    if (flags & CI_XPCALL) {
        Value h = S(func);
        call_handler(L, &h, &err);
    }
    L->nci = pi + 1;
    if (L->top < func + 2) L->top = func + 2;
    close_tbc(L, func + 1, &err);
    vm_close_upvals(L, func + 1);
    setbool(&S(func), 0);
    S(func + 1) = err;
    L->top = func + 2;
    poscall(L, func, 2);
}

// pcall, xpcall and yield called from Lua. Returns 1 if a new Lua frame is on top, 2 to yield.
static int do_special(lua_State *L, int func, int nres, int which) {
    int nargs = L->top - func - 1;
    if (which == SP_YIELD) {
        if (!L->is_coroutine) rt_error(L, "attempt to yield from outside a coroutine");
        if (L->nentries != 1) rt_error(L, "attempt to yield across a C-call boundary");
        L->yfunc = func;
        L->ynres = nres;
        return 2;
    }
    if (which == SP_PCALL) {
        if (nargs < 1) {
            L->ci[L->nci - 1].pc += 0;
            rt_error(L, "bad argument #1 to 'pcall' (value expected)");
        }
    } else {
        if (nargs < 2) rt_error(L, "bad argument #2 to 'xpcall' (value expected)");
        Value h = S(func + 2);
        S(func) = h;
        for (int j = func + 2; j < L->top - 1; j++) S(j) = S(j + 1);
        L->top--;
    }
    ci_push(L);
    CallInfo *ci = &L->ci[L->nci - 1];
    ci->func = func;
    ci->base = func + 1;
    ci->nresults = nres;
    ci->flags = CI_PCALL | (which == SP_XPCALL ? CI_XPCALL : 0);
    if (precall(L, func + 1, -1)) return 1;
    finish_pcall(L);
    return 0;
}

// --- the interpreter loop --------------------------------------------------------------------

static void binop(lua_State *L, int op) {
    Value *a = &S(L->top - 2), *b = &S(L->top - 1);
    if (a->t == T_INT && b->t == T_INT) {
        lua_Unsigned x = (lua_Unsigned)a->u.i, y = (lua_Unsigned)b->u.i;
        switch (op) {
        case OP_ADD: a->u.i = (lua_Integer)(x + y); L->top--; return;
        case OP_SUB: a->u.i = (lua_Integer)(x - y); L->top--; return;
        case OP_MUL: a->u.i = (lua_Integer)(x * y); L->top--; return;
        case OP_BAND: a->u.i = (lua_Integer)(x & y); L->top--; return;
        case OP_BOR: a->u.i = (lua_Integer)(x | y); L->top--; return;
        case OP_BXOR: a->u.i = (lua_Integer)(x ^ y); L->top--; return;
        }
    } else if (a->t == T_FLT && b->t == T_FLT) {
        switch (op) {
        case OP_ADD: a->u.n += b->u.n; L->top--; return;
        case OP_SUB: a->u.n -= b->u.n; L->top--; return;
        case OP_MUL: a->u.n *= b->u.n; L->top--; return;
        case OP_DIV: a->u.n /= b->u.n; L->top--; return;
        }
    }
    Value r;
    vm_arith(L, op, a, b, &r);
    S(L->top - 2) = r;
    L->top--;
}

static int execute(lua_State *L) {
    int cidx;
    LClosure *cl;
    Proto *p;
    const uint32_t *code;
    const Value *k;
    int base;
#define CI (&L->ci[cidx])
#define PUSH(v) (S(L->top++) = (v))
newframe:
    cidx = L->nci - 1;
    cl = lclv(&S(CI->func));
    p = cl->p;
    code = p->code;
    k = p->k;
    base = CI->base;
    for (;;) {
        uint32_t i = code[CI->pc++];
#ifdef LUA_TRACE
        fprintf(stderr, "  [%d] %-10s A=%u top=%d base=%d\n", CI->pc, opnames[OP(i)], ARG_A(i), L->top - base, base);
#endif
        switch (OP(i)) {
        case OP_NOP:
        case OP_EXTRAARG: break;
        case OP_LOADNIL:
            for (uint32_t n = ARG_A(i); n > 0; n--) setnil(&S(L->top++));
            break;
        case OP_LOADTRUE: setbool(&S(L->top), 1); L->top++; break;
        case OP_LOADFALSE: setbool(&S(L->top), 0); L->top++; break;
        case OP_LOADK: PUSH(k[ARG_A(i)]); break;
        case OP_LOADI: setint(&S(L->top), ARG_SJ(i)); L->top++; break;
        case OP_GETLOCAL: PUSH(S(base + (int)ARG_A(i))); break;
        case OP_SETLOCAL: S(base + (int)ARG_A(i)) = S(--L->top); break;
        case OP_GETUPVAL: PUSH(*upval(cl->up[ARG_A(i)])); break;
        case OP_SETUPVAL: *upval(cl->up[ARG_A(i)]) = S(--L->top); break;
        case OP_GETTABUP: {
            Value t = *upval(cl->up[ARG_A12(i)]);
            const Value *key = &k[ARG_B12(i)];
            if (t.t == T_TABLE) {
                const Value *v = tab_getstr(tabv(&t), strv(key));
                if (v->t != T_NIL || !tabv(&t)->meta) {
                    PUSH(*v);
                    break;
                }
            }
            Value r;
            vm_gettable(L, &t, key, &r);
            PUSH(r);
            break;
        }
        case OP_SETTABUP: {
            Value t = *upval(cl->up[ARG_A12(i)]);
            vm_settable(L, &t, &k[ARG_B12(i)], &S(L->top - 1));
            L->top--;
            break;
        }
        case OP_GETTABLE: {
            Value *t = &S(L->top - 2), *key = &S(L->top - 1);
            if (t->t == T_TABLE) {
                const Value *v = tab_get(tabv(t), key);
                if (v->t != T_NIL || !tabv(t)->meta) {
                    *t = *v;
                    L->top--;
                    break;
                }
            }
            Value r;
            vm_gettable(L, t, key, &r);
            S(L->top - 2) = r;
            L->top--;
            break;
        }
        case OP_GETFIELD: {
            Value *t = &S(L->top - 1);
            const Value *key = &k[ARG_A(i)];
            if (t->t == T_TABLE) {
                const Value *v = tab_getstr(tabv(t), strv(key));
                if (v->t != T_NIL || !tabv(t)->meta) {
                    *t = *v;
                    break;
                }
            }
            Value r;
            vm_gettable(L, t, key, &r);
            S(L->top - 1) = r;
            break;
        }
        case OP_SETTABLE:
            vm_settable(L, &S(L->top - 3), &S(L->top - 2), &S(L->top - 1));
            L->top -= 3;
            break;
        case OP_SETFIELD:
            vm_settable(L, &S(L->top - 2), &k[ARG_A(i)], &S(L->top - 1));
            L->top -= 2;
            break;
        case OP_SETTABLEAT: {
            int t = base + (int)ARG_A(i);
            vm_settable(L, &S(t), &S(t + 1), &S(L->top - 1));
            L->top--;
            break;
        }
        case OP_SETINDEXT: {
            Value *t = &S(base + (int)ARG_A(i)), *key = &S(L->top - 2);
            if (key->t == T_NIL) rt_error(L, "index is nil");
            if (key->t == T_FLT && key->u.n != key->u.n) rt_error(L, "index is NaN");
            tab_set(L, tabv(t), key, &S(L->top - 1));
            L->top -= 2;
            break;
        }
        case OP_NEWTABLE: {
            gc_check(L);
            Table *t = tab_new(L, (int)ARG_A12(i), (int)ARG_B12(i));
            settab(&S(L->top), t);
            L->top++;
            break;
        }
        case OP_SETLIST: {
            int t = base + (int)ARG_A12(i);
            int n = (int)ARG_B12(i);
            lua_Integer start = (lua_Integer)code[CI->pc++];
            if (n == 0) n = L->top - t - 1;
            Table *h = tabv(&S(t));
            if (start + n - 1 > (lua_Integer)h->asize) tab_resize_array(L, h, (uint32_t)(start + n - 1));
            for (int j = 0; j < n; j++) tab_setint(L, h, start + j, &S(t + 1 + j));
            L->top = t + 1;
            break;
        }
        case OP_SELF: {
            Value o = S(L->top - 1), r;
            vm_gettable(L, &o, &k[ARG_A(i)], &r);
            S(L->top - 1) = r;
            S(L->top++) = o;
            break;
        }
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_MOD: case OP_POW: case OP_DIV: case OP_IDIV:
        case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR:
            binop(L, OP(i));
            break;
        case OP_UNM: {
            Value *a = &S(L->top - 1);
            if (a->t == T_INT) a->u.i = (lua_Integer)(0u - (lua_Unsigned)a->u.i);
            else if (a->t == T_FLT) a->u.n = -a->u.n;
            else {
                Value r;
                vm_arith(L, OP_UNM, a, a, &r);
                S(L->top - 1) = r;
            }
            break;
        }
        case OP_BNOT: {
            Value r;
            vm_arith(L, OP_BNOT, &S(L->top - 1), &S(L->top - 1), &r);
            S(L->top - 1) = r;
            break;
        }
        case OP_NOT: {
            Value *a = &S(L->top - 1);
            setbool(a, isfalse(a));
            break;
        }
        case OP_LEN: {
            Value *a = &S(L->top - 1);
            if (a->t == T_STR) setint(a, (lua_Integer)strv(a)->len);
            else if (a->t == T_TABLE && !tabv(a)->meta) setint(a, tab_len(tabv(a)));
            else {
                Value r;
                vm_len(L, a, &r);
                S(L->top - 1) = r;
            }
            break;
        }
        case OP_CONCAT:
            gc_check(L);
            vm_concat(L, (int)ARG_A(i));
            break;
        case OP_EQ:
        case OP_NE: {
            int r = vm_equal(L, &S(L->top - 2), &S(L->top - 1));
            setbool(&S(L->top - 2), OP(i) == OP_EQ ? r : !r);
            L->top--;
            break;
        }
        case OP_LT:
        case OP_LE:
        case OP_GT:
        case OP_GE: {
            Value a = S(L->top - 2), b = S(L->top - 1);
            int r;
            switch (OP(i)) {
            case OP_LT: r = vm_lessthan(L, &a, &b); break;
            case OP_LE: r = vm_lessequal(L, &a, &b); break;
            case OP_GT: r = vm_lessthan(L, &b, &a); break;
            default: r = vm_lessequal(L, &b, &a); break;
            }
            setbool(&S(L->top - 2), r);
            L->top--;
            break;
        }
        case OP_JMP: CI->pc += ARG_SJ(i); break;
        case OP_JMPF:
            { Value *c_ = &S(--L->top); if (isfalse(c_)) CI->pc += ARG_SJ(i); }
            break;
        case OP_JMPT:
            { Value *c_ = &S(--L->top); if (!isfalse(c_)) CI->pc += ARG_SJ(i); }
            break;
        case OP_JMPFK:
            if (isfalse(&S(L->top - 1))) CI->pc += ARG_SJ(i);
            else L->top--;
            break;
        case OP_JMPTK:
            if (!isfalse(&S(L->top - 1))) CI->pc += ARG_SJ(i);
            else L->top--;
            break;
        case OP_CALL:
        case OP_TAILCALL: {
            int func = base + (int)ARG_A12(i);
            int nres = OP(i) == OP_CALL ? (int)ARG_B12(i) - 1 : -1;
            Value *f = &S(func);
            gc_check(L);
            if (OP(i) == OP_TAILCALL && f->t == T_LFUNC) {
                vm_close_upvals(L, base);
                int dest = CI->func, flags = CI->flags, wanted = CI->nresults;
                int n = L->top - func;
                for (int j = 0; j < n; j++) S(dest + j) = S(func + j);
                L->top = dest + n;
                L->nci--;
                precall(L, dest, wanted);
                L->ci[L->nci - 1].flags |= (flags & CI_FRESH) | CI_TAIL;
                goto newframe;
            }
            if (f->t == T_CFUNC && cclv(f)->special) {
                int r = do_special(L, func, nres, cclv(f)->special);
                if (r == 2) return ST_YIELD;
                if (r == 1) goto newframe;
                break;
            }
            if (precall(L, func, nres)) goto newframe;
            break;
        }
        case OP_RETURN: {
            int first = base + (int)ARG_A(i);
            int n = L->top - first;
            if (L->ntbc && L->tbc[L->ntbc - 1] >= base) {
                close_tbc(L, base, NULL);
                n = L->top - first; // closing leaves the results where they were
            }
            vm_close_upvals(L, base);
            int flags = CI->flags;
            poscall(L, first, n);
            if (flags & CI_FRESH) return ST_OK;
            while (L->ci[L->nci - 1].flags & CI_PCALL) finish_pcall(L);
            goto newframe;
        }
        case OP_CLOSURE: {
            gc_check(L);
            Proto *np = p->p[ARG_A(i)];
            LClosure *ncl = lclosure_new(L, np);
            for (int u = 0; u < np->nup; u++)
                ncl->up[u] = np->upv_instack[u] ? find_upval(L, base + np->upv_idx[u]) : cl->up[np->upv_idx[u]];
            setgc(&S(L->top), T_LFUNC, ncl);
            L->top++;
            break;
        }
        case OP_VARARG: {
            int n = (int)ARG_A(i) - 1, nv = CI->nvarargs;
            int from = CI->func + 1 + p->nparams;
            if (n < 0) n = nv;
            stack_ensure(L, n);
            for (int j = 0; j < n; j++) {
                if (j < nv) S(L->top) = S(from + j);
                else setnil(&S(L->top));
                L->top++;
            }
            break;
        }
        case OP_CLOSETOP: {
            int level = base + (int)ARG_A(i);
            if (L->ntbc && L->tbc[L->ntbc - 1] >= level) close_tbc(L, level, NULL);
            vm_close_upvals(L, level);
            L->top = level;
            break;
        }
        case OP_POP: L->top -= (int)ARG_A(i); break;
        case OP_TBC: add_tbc(L, base + (int)ARG_A(i)); break;
        case OP_FORPREP: {
            int a = base + (int)ARG_A(i);
            int skip = ARG_SJ(code[CI->pc++]);
            Value *init = &S(a), *lim = &S(a + 1), *step = &S(a + 2);
            if (init->t == T_INT && step->t == T_INT) {
                lua_Integer st = step->u.i, in = init->u.i, il;
                if (st == 0) rt_error(L, "'for' step is zero");
                if (lim->t == T_INT) il = lim->u.i;
                else {
                    Value lv;
                    if (lim->t != T_FLT && !(lim->t == T_STR && tonumber_v(lim, &lv)))
                        rt_error(L, "'for' limit must be a number");
                    lua_Number f = lim->t == T_FLT ? lim->u.n : tofl(&lv);
                    if (lim->t == T_STR && lv.t == T_INT) il = lv.u.i;
                    else {
                        lua_Number fl = st < 0 ? ceil(f) : floor(f);
                        if (fl != fl) {
                            CI->pc += skip;
                            L->top = a + 3;
                            break;
                        }
                        if (fl >= 9223372036854775808.0) {
                            if (st < 0) { CI->pc += skip; L->top = a + 3; break; }
                            il = INT64_MAX;
                        } else if (fl < -9223372036854775808.0) {
                            if (st > 0) { CI->pc += skip; L->top = a + 3; break; }
                            il = INT64_MIN;
                        } else il = (lua_Integer)fl;
                    }
                }
                if (st > 0 ? in > il : in < il) {
                    CI->pc += skip;
                    L->top = a + 3;
                    break;
                }
                lua_Unsigned count = st > 0 ? ((lua_Unsigned)il - (lua_Unsigned)in) / (lua_Unsigned)st
                                            : ((lua_Unsigned)in - (lua_Unsigned)il) /
                                                  ((lua_Unsigned)(-(st + 1)) + 1u);
                setint(lim, (lua_Integer)count);
                setint(&S(a + 3), in);
                L->top = a + 4;
            } else {
                Value vi, vl, vs;
                if (!(isnum(init) || (init->t == T_STR && 0)) || !tonumber_v(init, &vi))
                    rt_error(L, "'for' initial value must be a number");
                if (!tonumber_v(lim, &vl) || lim->t == T_STR) rt_error(L, "'for' limit must be a number");
                if (!tonumber_v(step, &vs) || step->t == T_STR) rt_error(L, "'for' step must be a number");
                lua_Number fi = tofl(&vi), fl = tofl(&vl), fs = tofl(&vs);
                if (fs == 0) rt_error(L, "'for' step is zero");
                if (fs > 0 ? fl < fi : fi < fl) {
                    CI->pc += skip;
                    L->top = a + 3;
                    break;
                }
                setflt(&S(a), fi);
                setflt(&S(a + 1), fl);
                setflt(&S(a + 2), fs);
                setflt(&S(a + 3), fi);
                L->top = a + 4;
            }
            break;
        }
        case OP_FORLOOP: {
            int a = base + (int)ARG_A(i);
            int back = ARG_SJ(code[CI->pc++]);
            if (S(a + 2).t == T_INT) {
                lua_Unsigned count = (lua_Unsigned)S(a + 1).u.i;
                if (count > 0) {
                    S(a + 1).u.i = (lua_Integer)(count - 1);
                    S(a).u.i = (lua_Integer)((lua_Unsigned)S(a).u.i + (lua_Unsigned)S(a + 2).u.i);
                    setint(&S(a + 3), S(a).u.i);
                    L->top = a + 4;
                    CI->pc += back;
                } else L->top = a + 3;
            } else {
                lua_Number st = S(a + 2).u.n, idx = S(a).u.n + st, lim = S(a + 1).u.n;
                if (st > 0 ? idx <= lim : lim <= idx) {
                    S(a).u.n = idx;
                    setflt(&S(a + 3), idx);
                    L->top = a + 4;
                    CI->pc += back;
                } else L->top = a + 3;
            }
            break;
        }
        case OP_TFORCALL: {
            int a = base + (int)ARG_A12(i);
            int nvars = (int)ARG_B12(i);
            stack_ensure(L, 6 + nvars);
            L->top = a + 3;
            S(a + 3) = S(a);
            S(a + 4) = S(a + 1);
            S(a + 5) = S(a + 2);
            L->top = a + 6;
            gc_check(L);
            Value *f = &S(a + 3);
            if (f->t == T_CFUNC && cclv(f)->special) {
                int r = do_special(L, a + 3, nvars, cclv(f)->special);
                if (r == 2) return ST_YIELD;
                if (r == 1) goto newframe;
                break;
            }
            if (precall(L, a + 3, nvars)) goto newframe;
            break;
        }
        case OP_TFORLOOP: {
            int a = base + (int)ARG_A(i);
            int back = ARG_SJ(code[CI->pc++]);
            if (S(a + 3).t != T_NIL) {
                S(a + 2) = S(a + 3);
                CI->pc += back;
            } else L->top = a + 3;
            break;
        }
        default: rt_error(L, "bad opcode %d", (int)OP(i));
        }
    }
#undef CI
#undef PUSH
}

// Runs the VM until the frame entered from C returns (or the coroutine yields). Errors are
// caught here when a pcall frame above `entry` can take them.
static int run(lua_State *L, int entry) {
    ErrJmp ej;
    int savedcalls = L->ncalls;
    ej.prev = L->errjmp;
    L->errjmp = &ej;
    L->nentries++;
    volatile int st = ST_OK;
    for (;;) {
        if (setjmp(ej.b) == 0) {
            st = execute(L);
            break;
        }
        L->ncalls = savedcalls;
        L->errjmp = &ej;
        int pi = -1;
        for (int j = L->nci - 1; j > entry; j--)
            if (L->ci[j].flags & CI_PCALL) {
                pi = j;
                break;
            }
        if (pi < 0) {
            L->errjmp = ej.prev;
            L->nentries--;
            lua_throw(L, ej.status);
        }
        recover(L, pi);
        // the frame that called pcall carries on (or finishes, if it was a pcall frame too)
        while (L->ci[L->nci - 1].flags & CI_PCALL) finish_pcall(L);
    }
    L->errjmp = ej.prev;
    L->nentries--;
    return st;
}

// --- coroutines ------------------------------------------------------------------------------

int vm_resume(lua_State *L, lua_State *co, int nargs) {
    Global *g = L->G;
    if (co->costatus != CO_SUSPENDED) {
        L->top -= nargs;
        lua_pushstr(L, co->costatus == CO_DEAD ? "cannot resume dead coroutine"
                                               : "cannot resume non-suspended coroutine");
        return ST_ERRRUN;
    }
    if (L->ncalls >= LUAI_MAXCCALLS - 10) {
        L->top -= nargs;
        lua_pushstr(L, "C stack overflow");
        return ST_ERRRUN;
    }
    stack_ensure(co, nargs + 1);
    for (int j = 0; j < nargs; j++) co->stack[co->top++] = S(L->top - nargs + j);
    L->top -= nargs;
    co->costatus = CO_RUNNING;
    co->resumer = L;
    if (L->is_coroutine) L->costatus = CO_NORMAL;
    lua_State *prev = g->running;
    g->running = co;
    co->ncalls = L->ncalls + 1;
    ErrJmp ej;
    ej.prev = NULL;
    co->errjmp = &ej;
    volatile int st;
    if (setjmp(ej.b) == 0) {
        if (!co->started) {
            co->started = 1;
            if (precall(co, 0, -1)) {
                co->ci[co->nci - 1].flags |= CI_FRESH;
                st = run(co, 0);
            } else st = ST_OK;
        } else {
            // the values passed in are what the yield call returns
            int n = nargs, first = co->top - n, dest = co->yfunc, wanted = co->ynres;
            if (wanted < 0) wanted = n;
            lua_State *Lc = co;
            {
                lua_State *L = Lc;
                stack_ensure(L, wanted);
                for (int j = 0; j < wanted; j++) {
                    if (j < n) S(dest + j) = S(first + j);
                    else setnil(&S(dest + j));
                }
                L->top = dest + wanted;
                // a yield from a TFORCALL leaves results in the loop's slots: same layout
            }
            st = run(co, 0);
        }
    } else {
        st = ej.status;
    }
    co->errjmp = NULL;
    g->running = prev;
    if (L->is_coroutine) L->costatus = CO_RUNNING;
    int from, n;
    if (st == ST_YIELD) {
        co->costatus = CO_SUSPENDED;
        from = co->yfunc + 1;
        n = co->top - from;
    } else if (st == ST_OK) {
        co->costatus = CO_DEAD;
        from = 0;
        n = co->top;
    } else {
        co->costatus = CO_DEAD;
        from = co->top - 1;
        n = 1;
    }
    stack_ensure(L, n);
    for (int j = 0; j < n; j++) S(L->top++) = co->stack[from + j];
    if (st == ST_YIELD) co->top = co->yfunc;
    else if (st == ST_OK) co->top = 0;
    else {
        vm_close_upvals(co, 0);
    }
    return st;
}

// --- traceback -------------------------------------------------------------------------------

void vm_traceback(lua_State *L, lua_State *L1, const char *msg, int level) {
    Buf b = {0};
    if (msg) {
        buf_addstr(&b, msg);
        buf_addc(&b, '\n');
    }
    buf_addstr(&b, "stack traceback:");
    int shown = 0;
    for (int idx = L1->nci - 1 - level; idx >= 1; idx--) {
        CallInfo *ci = &L1->ci[idx];
        char line[256];
        if (++shown > 22 && idx > 10) {
            if (shown == 23) buf_addstr(&b, "\n\t...\t(skipping some levels)");
            continue;
        }
        if (ci->flags & CI_LUA) {
            Proto *p = lclv(&L1->stack[ci->func])->p;
            char id[80];
            chunk_id(id, p->source->s, sizeof id);
            if (p->linedefined == 0)
                snprintf(line, sizeof line, "\n\t%s:%d: in main chunk", id, current_line(L1, ci));
            else
                snprintf(line, sizeof line, "\n\t%s:%d: in function <%s:%d>", id, current_line(L1, ci), id,
                         p->linedefined);
        } else {
            Value *f = &L1->stack[ci->func];
            if (ci->flags & CI_PCALL) snprintf(line, sizeof line, "\n\t[C]: in function 'pcall'");
            else if (f->t == T_CFUNC && cclv(f)->name)
                snprintf(line, sizeof line, "\n\t[C]: in function '%s'", cclv(f)->name);
            else snprintf(line, sizeof line, "\n\t[C]: in ?");
        }
        buf_addstr(&b, line);
    }
    buf_addstr(&b, "\n\t[C]: in ?");
    lua_pushlstr(L, b.s, b.n);
    buf_free(&b);
}
