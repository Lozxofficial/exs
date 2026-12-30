// exs Lua: the small stack API the libraries are written against, argument checking and the
// growable C string buffer.
#include "lua.h"

#include <stdlib.h>
#include <string.h>

// --- pushing ---------------------------------------------------------------------------------

static Value *slot(lua_State *L) {
    if (L->top >= L->stacksize) stack_ensure(L, 1);
    return &S(L->top++);
}

void lua_pushvalue_v(lua_State *L, const Value *v) {
    Value c = *v;
    *slot(L) = c;
}
void lua_pushnil(lua_State *L) { setnil(slot(L)); }
void lua_pushbool(lua_State *L, int b) { setbool(slot(L), b); }
void lua_pushint(lua_State *L, lua_Integer i) { setint(slot(L), i); }
void lua_pushnum(lua_State *L, lua_Number n) { setflt(slot(L), n); }

String *lua_pushlstr(lua_State *L, const char *s, size_t len) {
    String *str = str_new(L, s, len);
    setstr(slot(L), str);
    return str;
}

String *lua_pushstr(lua_State *L, const char *s) { return lua_pushlstr(L, s, strlen(s)); }

String *lua_pushfstr(lua_State *L, const char *fmt, ...) {
    char small[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if ((size_t)n < sizeof small) return lua_pushlstr(L, small, (size_t)n);
    char *big = malloc((size_t)n + 1);
    if (!big) lua_throw(L, ST_ERRMEM);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    String *s = lua_pushlstr(L, big, (size_t)n);
    free(big);
    return s;
}

void lua_pushcfn(lua_State *L, lua_CFunction fn, const char *name, int nup) {
    // the upvalues are the nup values on top
    CClosure *c = cclosure_new(L, fn, name, nup);
    for (int i = 0; i < nup; i++) c->up[i] = S(L->top - nup + i);
    L->top -= nup;
    setgc(slot(L), T_CFUNC, c);
}

// --- arguments -------------------------------------------------------------------------------

static CallInfo *cur(lua_State *L) { return &L->ci[L->nci - 1]; }

int lua_gettop(lua_State *L) { return L->top - cur(L)->base; }

void lua_settop(lua_State *L, int n) {
    int base = cur(L)->base;
    if (base + n > L->top) {
        stack_ensure(L, base + n - L->top);
        while (L->top < base + n) setnil(&S(L->top++));
    } else L->top = base + n;
}

Value *lua_arg(lua_State *L, int i) {
    int idx = cur(L)->base + i - 1;
    return idx < L->top ? &S(idx) : NULL;
}

int lua_type(lua_State *L, int i) {
    Value *v = lua_arg(L, i);
    return v ? v->t : -1;
}

Value *lua_upv(lua_State *L, int i) { return &cclv(&S(cur(L)->func))->up[i]; }

static const char *fname(lua_State *L) {
    Value *f = &S(cur(L)->func);
    if (f->t == T_CFUNC && cclv(f)->name) return cclv(f)->name;
    return "?";
}

_Noreturn void lib_error(lua_State *L, const char *fmt, ...) {
    char msg[512], where[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    push_where(L, 1, where, sizeof where);
    lua_pushfstr(L, "%s%s", where, msg);
    lua_throw(L, ST_ERRRUN);
}

_Noreturn void arg_error(lua_State *L, int arg, const char *extra) {
    lib_error(L, "bad argument #%d to '%s' (%s)", arg, fname(L), extra);
}

_Noreturn void type_error(lua_State *L, int arg, const char *tname) {
    Value *v = lua_arg(L, arg);
    char msg[160];
    snprintf(msg, sizeof msg, "%s expected, got %s", tname, v ? objtypename(L, v) : "no value");
    arg_error(L, arg, msg);
}

void check_any(lua_State *L, int arg) {
    if (!lua_arg(L, arg)) arg_error(L, arg, "value expected");
}

lua_Integer check_int(lua_State *L, int arg) {
    Value *v = lua_arg(L, arg);
    lua_Integer i;
    if (v && tointeger_v(v, &i)) return i;
    Value n;
    if (v && tonumber_v(v, &n)) arg_error(L, arg, "number has no integer representation");
    type_error(L, arg, "number");
}

lua_Integer opt_int(lua_State *L, int arg, lua_Integer def) {
    Value *v = lua_arg(L, arg);
    if (!v || v->t == T_NIL) return def;
    return check_int(L, arg);
}

lua_Number check_num(lua_State *L, int arg) {
    Value *v = lua_arg(L, arg), n;
    if (v && tonumber_v(v, &n)) return n.t == T_INT ? (lua_Number)n.u.i : n.u.n;
    type_error(L, arg, "number");
}

lua_Number opt_num(lua_State *L, int arg, lua_Number def) {
    Value *v = lua_arg(L, arg);
    if (!v || v->t == T_NIL) return def;
    return check_num(L, arg);
}

String *check_str(lua_State *L, int arg) {
    Value *v = lua_arg(L, arg);
    if (v && v->t == T_STR) return strv(v);
    if (v && isnum(v)) {
        String *s = tostring_basic(L, v);
        v = lua_arg(L, arg); // the stack may have moved
        setstr(v, s);
        return s;
    }
    type_error(L, arg, "string");
}

const char *check_lstr(lua_State *L, int arg, size_t *len) {
    String *s = check_str(L, arg);
    if (len) *len = s->len;
    return s->s;
}

const char *opt_lstr(lua_State *L, int arg, const char *def, size_t *len) {
    Value *v = lua_arg(L, arg);
    if (!v || v->t == T_NIL) {
        if (len) *len = def ? strlen(def) : 0;
        return def;
    }
    return check_lstr(L, arg, len);
}

Table *check_tab(lua_State *L, int arg) {
    Value *v = lua_arg(L, arg);
    if (v && v->t == T_TABLE) return tabv(v);
    type_error(L, arg, "table");
}

int check_option(lua_State *L, int arg, const char *def, const char *const list[]) {
    const char *name = def ? opt_lstr(L, arg, def, NULL) : check_lstr(L, arg, NULL);
    for (int i = 0; list[i]; i++)
        if (strcmp(list[i], name) == 0) return i;
    char msg[160];
    snprintf(msg, sizeof msg, "invalid option '%s'", name);
    arg_error(L, arg, msg);
}

// --- conversions with metamethods ------------------------------------------------------------

String *tostring_meta(lua_State *L, const Value *v0) {
    Value v = *v0;
    const Value *tm = get_tm(L, &v, TM_TOSTRING);
    if (tm) {
        int func = L->top;
        lua_pushvalue_v(L, tm);
        lua_pushvalue_v(L, &v);
        vm_call(L, func, 1);
        Value r = S(func);
        L->top = func;
        if (r.t != T_STR) {
            if (isnum(&r)) return tostring_basic(L, &r);
            lib_error(L, "'__tostring' must return a string");
        }
        return strv(&r);
    }
    char b[96];
    switch (v.t) {
    case T_NIL: return str_newz(L, "nil");
    case T_BOOL: return str_newz(L, v.u.b ? "true" : "false");
    case T_INT:
    case T_FLT:
    case T_STR: return tostring_basic(L, &v);
    default: {
        const char *kind = objtypename(L, &v);
        snprintf(b, sizeof b, "%s: %p", kind, (void *)v.u.gc);
        return str_newz(L, b);
    }
    }
}

// --- registration ----------------------------------------------------------------------------

void set_field(lua_State *L, Table *t, const char *k, const Value *v) {
    tab_setstr(L, t, str_newz(L, k), v);
}

void set_funcs(lua_State *L, Table *t, const struct LReg *r) {
    for (; r->name; r++) {
        Value v;
        setgc(&v, T_CFUNC, cclosure_new(L, r->fn, r->name, 0));
        set_field(L, t, r->name, &v);
    }
}

Table *new_lib(lua_State *L, const char *name, const struct LReg *r) {
    Table *t = tab_new(L, 0, 16);
    Value tv;
    settab(&tv, t);
    if (name) {
        set_field(L, L->G->globals, name, &tv);
        // package.loaded[name]
        const Value *loaded = tab_getstr(L->G->registry, str_newz(L, "_LOADED"));
        if (loaded->t == T_TABLE) set_field(L, tabv(loaded), name, &tv);
    }
    for (; r->name; r++) {
        Value v;
        char *q = malloc(strlen(name ? name : "") + strlen(r->name) + 2);
        if (name) sprintf(q, "%s.%s", name, r->name);
        else strcpy(q, r->name);
        setgc(&v, T_CFUNC, cclosure_new(L, r->fn, q, 0));
        set_field(L, t, r->name, &v);
    }
    return t;
}

void call_value(lua_State *L, int nargs, int nres) { vm_call(L, L->top - nargs - 1, nres); }

// --- buffers ---------------------------------------------------------------------------------

void buf_add(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 64;
        while (cap < b->n + n + 1) cap *= 2;
        char *ns = realloc(b->s, cap);
        if (!ns) abort();
        b->s = ns;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
}

void buf_addc(Buf *b, char c) { buf_add(b, &c, 1); }
void buf_addstr(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_free(Buf *b) {
    free(b->s);
    b->s = NULL;
    b->n = b->cap = 0;
}
