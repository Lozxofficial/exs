// exs Lua: the basic library, package/require, coroutine and debug.
#include "lua.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define ARG(i) lua_arg(L, i)
#define NARGS lua_gettop(L)

static int ret_value(lua_State *L, const Value *v) {
    lua_pushvalue_v(L, v);
    return 1;
}

// --- printing and conversion -----------------------------------------------------------------

static int b_print(lua_State *L) {
    int n = NARGS;
    for (int i = 1; i <= n; i++) {
        String *s = tostring_meta(L, ARG(i));
        if (i > 1) fputc('\t', stdout);
        fwrite(s->s, 1, s->len, stdout);
    }
    fputc('\n', stdout);
    return 0;
}

int base_tostring(lua_State *L) {
    check_any(L, 1);
    String *s = tostring_meta(L, ARG(1));
    Value v;
    setstr(&v, s);
    return ret_value(L, &v);
}

static int b_type(lua_State *L) {
    check_any(L, 1);
    lua_pushstr(L, typename_of(ARG(1)->t));
    return 1;
}

static int b_tonumber(lua_State *L) {
    if (NARGS < 2 || ARG(2)->t == T_NIL) {
        check_any(L, 1);
        Value *v = ARG(1), n;
        if (v->t == T_STR || isnum(v)) {
            if (tonumber_v(v, &n)) return ret_value(L, &n);
        }
        lua_pushnil(L);
        return 1;
    }
    lua_Integer base = check_int(L, 2);
    Value *v = ARG(1);
    if (!v || v->t != T_STR) type_error(L, 1, "string");
    if (base < 2 || base > 36) arg_error(L, 2, "base out of range");
    const char *s = strv(v)->s, *e = s + strv(v)->len;
    while (s < e && strchr(" \t\n\r\f\v", *s)) s++;
    while (e > s && strchr(" \t\n\r\f\v", e[-1])) e--;
    int neg = 0;
    if (s < e && (*s == '-' || *s == '+')) neg = *s++ == '-';
    if (s == e) {
        lua_pushnil(L);
        return 1;
    }
    lua_Unsigned r = 0;
    for (; s < e; s++) {
        int c = (unsigned char)*s, d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else d = 99;
        if (d >= base) {
            lua_pushnil(L);
            return 1;
        }
        r = r * (lua_Unsigned)base + (lua_Unsigned)d;
    }
    lua_pushint(L, (lua_Integer)(neg ? 0u - r : r));
    return 1;
}

// --- tables and metatables -------------------------------------------------------------------

static int b_next(lua_State *L) {
    Table *t = check_tab(L, 1);
    lua_settop(L, 2);
    Value k = *ARG(2), v;
    if (tab_next(L, t, &k, &v)) {
        lua_pushvalue_v(L, &k);
        lua_pushvalue_v(L, &v);
        return 2;
    }
    lua_pushnil(L);
    return 1;
}

static int b_pairs(lua_State *L) {
    check_any(L, 1);
    Value obj = *ARG(1);
    Table *mt = obj.t == T_TABLE ? tabv(&obj)->meta : obj.t == T_UDATA ? udv(&obj)->meta : NULL;
    if (mt) {
        const Value *pm = tab_getstr(mt, str_newz(L, "__pairs"));
        if (pm->t != T_NIL) {
            int func = L->top;
            lua_pushvalue_v(L, pm);
            lua_pushvalue_v(L, &obj);
            vm_call(L, func, 3);
            return 3;
        }
    }
    if (obj.t != T_TABLE) type_error(L, 1, "table");
    lua_pushvalue_v(L, tab_getstr(L->G->registry, str_newz(L, "next")));
    lua_pushvalue_v(L, &obj);
    lua_pushnil(L);
    return 3;
}

static int ipairs_aux(lua_State *L) {
    lua_Integer i = check_int(L, 2) + 1;
    Value k, v;
    setint(&k, i);
    vm_gettable(L, ARG(1), &k, &v);
    if (v.t == T_NIL) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushint(L, i);
    lua_pushvalue_v(L, &v);
    return 2;
}

static int b_ipairs(lua_State *L) {
    check_any(L, 1);
    Value obj = *ARG(1);
    lua_pushcfn(L, ipairs_aux, "ipairs_aux", 0);
    lua_pushvalue_v(L, &obj);
    lua_pushint(L, 0);
    return 3;
}

static int b_rawget(lua_State *L) {
    Table *t = check_tab(L, 1);
    check_any(L, 2);
    return ret_value(L, tab_get(t, ARG(2)));
}

static int b_rawset(lua_State *L) {
    Table *t = check_tab(L, 1);
    check_any(L, 2);
    check_any(L, 3);
    Value *k = ARG(2);
    if (k->t == T_NIL) lib_error(L, "index is nil");
    if (k->t == T_FLT && k->u.n != k->u.n) lib_error(L, "index is NaN");
    tab_set(L, t, k, ARG(3));
    return ret_value(L, ARG(1));
}

static int b_rawequal(lua_State *L) {
    check_any(L, 1);
    check_any(L, 2);
    lua_pushbool(L, vm_rawequal(ARG(1), ARG(2)));
    return 1;
}

static int b_rawlen(lua_State *L) {
    Value *v = ARG(1);
    if (v && v->t == T_TABLE) lua_pushint(L, tab_len(tabv(v)));
    else if (v && v->t == T_STR) lua_pushint(L, (lua_Integer)strv(v)->len);
    else arg_error(L, 1, "table or string expected");
    return 1;
}

static Table *metatable_of(lua_State *L, const Value *v) {
    if (v->t == T_TABLE) return tabv(v)->meta;
    if (v->t == T_UDATA) return udv(v)->meta;
    if (v->t == T_STR) return L->G->strmeta;
    return NULL;
}

static int b_getmetatable(lua_State *L) {
    check_any(L, 1);
    Table *mt = metatable_of(L, ARG(1));
    if (!mt) {
        lua_pushnil(L);
        return 1;
    }
    const Value *protected = tab_getstr(mt, str_newz(L, "__metatable"));
    if (protected->t != T_NIL) return ret_value(L, protected);
    Value v;
    settab(&v, mt);
    return ret_value(L, &v);
}

static int b_setmetatable(lua_State *L) {
    Table *t = check_tab(L, 1);
    Value *m = ARG(2);
    if (!m || (m->t != T_NIL && m->t != T_TABLE)) type_error(L, 2, "nil or table");
    if (t->meta && tab_getstr(t->meta, str_newz(L, "__metatable"))->t != T_NIL)
        lib_error(L, "cannot change a protected metatable");
    t->meta = m->t == T_TABLE ? tabv(m) : NULL;
    if (t->meta) t->meta->flags = 0;
    return ret_value(L, ARG(1));
}

// --- errors ----------------------------------------------------------------------------------

static int b_assert(lua_State *L) {
    check_any(L, 1);
    if (!isfalse(ARG(1))) return NARGS;
    if (NARGS >= 2) {
        Value m = *ARG(2);
        lua_pushvalue_v(L, &m);
        lua_throw(L, ST_ERRRUN);
    }
    lib_error(L, "assertion failed!");
}

static int b_error(lua_State *L) {
    lua_Integer level = opt_int(L, 2, 1);
    lua_settop(L, 1);
    Value v = *ARG(1);
    if (v.t == T_STR && level > 0) {
        char where[128];
        push_where(L, (int)level, where, sizeof where);
        lua_pushfstr(L, "%s%s", where, strv(&v)->s);
        if (strlen(strv(&v)->s) != strv(&v)->len) { // embedded zeros: keep them
            Buf b = {0};
            buf_addstr(&b, where);
            buf_add(&b, strv(&v)->s, strv(&v)->len);
            L->top--;
            lua_pushlstr(L, b.s, b.n);
            buf_free(&b);
        }
    } else lua_pushvalue_v(L, &v);
    lua_throw(L, ST_ERRRUN);
}

// pcall and xpcall from C (from Lua the VM runs them itself)
static int b_pcall(lua_State *L) {
    check_any(L, 1);
    int func = L->ci[L->nci - 1].base;
    int st = vm_pcall(L, func, -1);
    if (st == ST_OK) {
        // results are at func..top: put true in front
        stack_ensure(L, 1);
        for (int j = L->top; j > func; j--) S(j) = S(j - 1);
        L->top++;
        setbool(&S(func), 1);
        return L->top - func;
    }
    Value err = S(func);
    lua_pushbool(L, 0);
    lua_pushvalue_v(L, &err);
    return 2;
}

static int b_xpcall(lua_State *L) {
    if (NARGS < 2) arg_error(L, 2, "value expected");
    int base = L->ci[L->nci - 1].base;
    Value f = S(base), h = S(base + 1);
    // f, h, args -> h, f, args
    S(base) = h;
    S(base + 1) = f;
    int st = vm_pcall(L, base + 1, -1);
    if (st == ST_OK) {
        setbool(&S(base), 1);
        return L->top - base;
    }
    Value err = S(base + 1);
    L->top = base + 1;
    lua_pushvalue_v(L, &S(base));
    lua_pushvalue_v(L, &err);
    vm_pcall(L, base + 1, 1);
    Value r = S(base + 1);
    L->top = base;
    lua_pushbool(L, 0);
    lua_pushvalue_v(L, &r);
    return 2;
}

static int b_select(lua_State *L) {
    int n = NARGS;
    Value *a = ARG(1);
    if (a && a->t == T_STR && strv(a)->s[0] == '#') {
        lua_pushint(L, n - 1);
        return 1;
    }
    lua_Integer i = check_int(L, 1);
    if (i < 0) i = n + i;
    else if (i > n) i = n;
    if (i < 1) arg_error(L, 1, "index out of range");
    return n - (int)i;
}

// --- loading ---------------------------------------------------------------------------------

int load_chunk(lua_State *L, const char *s, size_t len, const char *chunkname, const char *mode) {
    int bin = is_bytecode(s, len);
    if (mode && !strchr(mode, bin ? 'b' : 't')) {
        lua_pushfstr(L, "attempt to load a %s chunk (mode is '%s')", bin ? "binary" : "text", mode);
        return ST_ERRSYNTAX;
    }
    ErrJmp ej;
    ej.prev = L->errjmp;
    L->errjmp = &ej;
    int top = L->top, nci = L->nci;
    if (setjmp(ej.b) == 0) {
        Proto *p = bin ? lua_undump(L, s, len, chunkname) : lua_compile(L, s, len, chunkname);
        Value pv;
        setgc(&pv, T_PROTO, p);
        LClosure *c = lclosure_new(L, p);
        for (int i = 0; i < p->nup; i++) {
            UpVal *uv = upval_new(L);
            uv->open = 0;
            setnil(&uv->closed);
            if (i == 0) settab(&uv->closed, L->G->globals);
            c->up[i] = uv;
        }
        L->errjmp = ej.prev;
        setgc(&S(L->top), T_LFUNC, c);
        L->top++;
        return ST_OK;
    }
    L->errjmp = ej.prev;
    Value err = S(L->top - 1);
    L->nci = nci;
    L->top = top;
    lua_pushvalue_v(L, &err);
    return ej.status;
}

static int read_file(const char *path, Buf *b) {
    FILE *f = path ? fopen(path, "rb") : stdin;
    if (!f) return 0;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(b, tmp, n);
    if (path) fclose(f);
    buf_addc(b, 0);
    b->n--;
    return 1;
}

int load_file(lua_State *L, const char *path, const char *mode) {
    Buf b = {0};
    if (!read_file(path, &b)) {
        lua_pushfstr(L, "cannot open %s (%s)", path, strerror(errno));
        return ST_ERRSYNTAX + 10; // a file error
    }
    char *name = malloc(strlen(path ? path : "stdin") + 2);
    sprintf(name, "%s%s", path ? "@" : "=", path ? path : "stdin");
    int st = load_chunk(L, b.s ? b.s : "", b.n, name, mode);
    free(name);
    buf_free(&b);
    return st;
}

static void set_env(lua_State *L, Value *closure, const Value *env) {
    if (closure->t != T_LFUNC) return;
    LClosure *c = lclv(closure);
    if (c->nup > 0) {
        UpVal *uv = upval_new(L);
        uv->closed = *env;
        c->up[0] = uv;
    }
}

static int load_result(lua_State *L, int st, int envarg) {
    if (st != ST_OK) {
        Value err = S(L->top - 1);
        L->top--;
        lua_pushnil(L);
        lua_pushvalue_v(L, &err);
        return 2;
    }
    if (envarg && NARGS >= envarg + 1) { // the closure is on top, after the arguments
        Value env = *ARG(envarg);
        set_env(L, &S(L->top - 1), &env);
    }
    return 1;
}

static int b_load(lua_State *L) {
    Value *chunk = ARG(1);
    const char *mode = opt_lstr(L, 3, "bt", NULL);
    int nargs = NARGS;
    int st;
    if (chunk && chunk->t == T_STR) {
        const char *name = opt_lstr(L, 2, NULL, NULL);
        String *s = strv(chunk);
        char *cn = NULL;
        if (!name) name = s->s;
        cn = strdup(name);
        st = load_chunk(L, s->s, s->len, cn, mode);
        free(cn);
    } else {
        if (!chunk || (chunk->t != T_LFUNC && chunk->t != T_CFUNC)) type_error(L, 1, "string");
        const char *name = opt_lstr(L, 2, "=(load)", NULL);
        char *cn = strdup(name);
        Buf b = {0};
        Value fn = *chunk;
        for (;;) {
            int func = L->top;
            lua_pushvalue_v(L, &fn);
            if (vm_pcall(L, func, 1) != ST_OK) {
                Value err = S(func);
                L->top = func;
                buf_free(&b);
                free(cn);
                lua_pushnil(L);
                lua_pushvalue_v(L, &err);
                return 2;
            }
            Value r = S(func);
            L->top = func;
            if (r.t == T_NIL || (r.t == T_STR && strv(&r)->len == 0)) break;
            if (r.t != T_STR) {
                buf_free(&b);
                free(cn);
                lua_pushnil(L);
                lua_pushstr(L, "reader function must return a string");
                return 2;
            }
            buf_add(&b, strv(&r)->s, strv(&r)->len);
        }
        st = load_chunk(L, b.s ? b.s : "", b.n, cn, mode);
        buf_free(&b);
        free(cn);
    }
    (void)nargs;
    return load_result(L, st, 4);
}

static int b_loadfile(lua_State *L) {
    const char *path = opt_lstr(L, 1, NULL, NULL);
    const char *mode = opt_lstr(L, 2, "bt", NULL);
    int st = load_file(L, path, mode);
    return load_result(L, st, 3);
}

static int b_dofile(lua_State *L) {
    const char *path = opt_lstr(L, 1, NULL, NULL);
    lua_settop(L, 1);
    if (load_file(L, path, "bt") != ST_OK) lua_throw(L, ST_ERRRUN);
    int func = L->top - 1;
    vm_call(L, func, -1);
    return L->top - func;
}

static int b_collectgarbage(lua_State *L) {
    static const char *const opts[] = {"collect", "stop", "restart", "count", "step", "isrunning",
                                       "incremental", "generational", "setpause", "setstepmul", NULL};
    int o = check_option(L, 1, "collect", opts);
    Global *g = L->G;
    switch (o) {
    case 0: gc_collect(L); lua_pushint(L, 0); return 1;
    case 1: g->gcstopped = 1; lua_pushint(L, 0); return 1;
    case 2: g->gcstopped = 0; lua_pushint(L, 0); return 1;
    case 3: lua_pushnum(L, (lua_Number)g->totalbytes / 1024.0); return 1;
    case 4: gc_collect(L); lua_pushbool(L, 1); return 1;
    case 5: lua_pushbool(L, !g->gcstopped); return 1;
    case 6:
    case 7: lua_pushstr(L, "incremental"); return 1;
    default: lua_pushint(L, 100); return 1;
    }
}

// --- package ---------------------------------------------------------------------------------

static Table *registry_table(lua_State *L, const char *name) {
    const Value *v = tab_getstr(L->G->registry, str_newz(L, name));
    return v->t == T_TABLE ? tabv(v) : NULL;
}

static int b_require(lua_State *L) {
    String *name = check_str(L, 1);
    Table *loaded = registry_table(L, "_LOADED");
    const Value *have = tab_getstr(loaded, name);
    if (!isfalse(have)) return ret_value(L, have);
    Table *package = registry_table(L, "_PACKAGE");
    // preload
    const Value *pre = tab_getstr(package, str_newz(L, "preload"));
    Buf msg = {0};
    Value loader;
    setnil(&loader);
    String *where = NULL;
    if (pre->t == T_TABLE) {
        const Value *f = tab_getstr(tabv(pre), name);
        if (f->t != T_NIL) {
            loader = *f;
            where = str_newz(L, ":preload:");
        }
    }
    if (loader.t == T_NIL) {
        buf_addstr(&msg, "\n\tno field package.preload['");
        buf_addstr(&msg, name->s);
        buf_addstr(&msg, "']");
        const Value *path = tab_getstr(package, str_newz(L, "path"));
        if (path->t != T_STR) lib_error(L, "'package.path' must be a string");
        char modpath[512];
        snprintf(modpath, sizeof modpath, "%s", name->s);
        for (char *c = modpath; *c; c++)
            if (*c == '.') *c = '/';
        const char *p = strv(path)->s;
        while (*p) {
            const char *e = strchr(p, ';');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            Buf file = {0};
            for (size_t i = 0; i < n; i++) {
                if (p[i] == '?') buf_addstr(&file, modpath);
                else buf_addc(&file, p[i]);
            }
            buf_addc(&file, 0);
            FILE *f = n ? fopen(file.s, "r") : NULL;
            if (f) {
                fclose(f);
                if (load_file(L, file.s, "bt") != ST_OK) {
                    Value err = S(L->top - 1);
                    buf_free(&file);
                    buf_free(&msg);
                    lib_error(L, "error loading module '%s' from file '%s':\n\t%s", name->s, file.s,
                              err.t == T_STR ? strv(&err)->s : "?");
                }
                loader = S(L->top - 1);
                L->top--;
                where = str_newz(L, file.s);
                buf_free(&file);
                break;
            }
            if (n) {
                buf_addstr(&msg, "\n\tno file '");
                buf_addstr(&msg, file.s);
                buf_addstr(&msg, "'");
            }
            buf_free(&file);
            if (!e) break;
            p = e + 1;
        }
    }
    if (loader.t == T_NIL) {
        buf_addc(&msg, 0);
        char *m = strdup(msg.s);
        buf_free(&msg);
        lib_error(L, "module '%s' not found:%s", name->s, m);
    }
    buf_free(&msg);
    lua_settop(L, 1);
    Value wv;
    setstr(&wv, where);
    int func = L->top;
    lua_pushvalue_v(L, &loader);
    lua_pushvalue_v(L, ARG(1));
    lua_pushvalue_v(L, &wv);
    vm_call(L, func, 1);
    Value r = S(func);
    L->top = func;
    if (r.t != T_NIL) tab_setstr(L, loaded, name, &r);
    const Value *now = tab_getstr(loaded, name);
    if (now->t == T_NIL) {
        Value t;
        setbool(&t, 1);
        tab_setstr(L, loaded, name, &t);
    }
    lua_pushvalue_v(L, tab_getstr(loaded, name));
    lua_pushvalue_v(L, &wv);
    return 2;
}

void open_package(lua_State *L) {
    Global *g = L->G;
    Table *loaded = tab_new(L, 0, 16);
    Value v;
    settab(&v, loaded);
    set_field(L, g->registry, "_LOADED", &v);
    static const struct LReg funcs[] = {{NULL, NULL}};
    Table *package = new_lib(L, "package", funcs);
    settab(&v, package);
    set_field(L, g->registry, "_PACKAGE", &v);
    set_field(L, package, "loaded", &(Value){.u.gc = (GCObj *)loaded, .t = T_TABLE});
    Table *pre = tab_new(L, 0, 0);
    settab(&v, pre);
    set_field(L, package, "preload", &v);
    setstr(&v, str_newz(L, "/usr/lib/lua/?.lua;/usr/lib/lua/?/init.lua;./?.lua;./?/init.lua"));
    const char *env = getenv("LUA_PATH");
    if (env) setstr(&v, str_newz(L, env));
    set_field(L, package, "path", &v);
    setstr(&v, str_newz(L, ""));
    set_field(L, package, "cpath", &v);
    setstr(&v, str_newz(L, "/\n;\n?\n!\n-\n"));
    set_field(L, package, "config", &v);
    Value req;
    setgc(&req, T_CFUNC, cclosure_new(L, b_require, "require", 0));
    set_field(L, g->globals, "require", &req);
    settab(&v, g->globals);
    set_field(L, loaded, "_G", &v);
}

// --- coroutines ------------------------------------------------------------------------------

static lua_State *check_co(lua_State *L, int arg) {
    Value *v = ARG(arg);
    if (!v || v->t != T_THREAD) type_error(L, arg, "coroutine");
    return thv(v);
}

static int co_create(lua_State *L) {
    Value *f = ARG(1);
    if (!f || (f->t != T_LFUNC && f->t != T_CFUNC)) type_error(L, 1, "function");
    Value fv = *f;
    lua_State *co = thread_new(L);
    co->stack[co->top++] = fv;
    Value v;
    setgc(&v, T_THREAD, co);
    return ret_value(L, &v);
}

static int co_resume(lua_State *L) {
    lua_State *co = check_co(L, 1);
    int nargs = NARGS - 1;
    int before = L->top - nargs;
    int st = vm_resume(L, co, nargs);
    int n = L->top - before;
    stack_ensure(L, 1);
    for (int j = L->top; j > before; j--) S(j) = S(j - 1);
    L->top++;
    setbool(&S(before), st == ST_OK || st == ST_YIELD);
    return n + 1;
}

static int wrap_aux(lua_State *L) {
    lua_State *co = thv(lua_upv(L, 0));
    int nargs = NARGS;
    int before = L->top - nargs;
    int st = vm_resume(L, co, nargs);
    if (st != ST_OK && st != ST_YIELD) {
        Value err = S(L->top - 1);
        if (err.t == T_STR) { // add position information, like Lua's auxwrap
            char where[128];
            push_where(L, 1, where, sizeof where);
            (void)where;
        }
        lua_pushvalue_v(L, &err);
        lua_throw(L, ST_ERRRUN);
    }
    return L->top - before;
}

static int co_wrap(lua_State *L) {
    co_create(L);
    lua_pushcfn(L, wrap_aux, "wrap", 1);
    return 1;
}

static int co_yield(lua_State *L) {
    if (!L->is_coroutine) lib_error(L, "attempt to yield from outside a coroutine");
    lib_error(L, "attempt to yield across a C-call boundary");
}

static int co_status(lua_State *L) {
    lua_State *co = check_co(L, 1);
    static const char *const names[] = {"running", "suspended", "normal", "dead"};
    lua_pushstr(L, co == L ? "running" : names[co->costatus]);
    return 1;
}

static int co_running(lua_State *L) {
    Value v;
    setgc(&v, T_THREAD, L);
    lua_pushvalue_v(L, &v);
    lua_pushbool(L, !L->is_coroutine);
    return 2;
}

static int co_isyieldable(lua_State *L) {
    lua_State *co = NARGS >= 1 ? check_co(L, 1) : L;
    lua_pushbool(L, co->is_coroutine && (co != L || L->nentries <= 1));
    return 1;
}

static int co_close(lua_State *L) {
    lua_State *co = check_co(L, 1);
    if (co->costatus == CO_SUSPENDED || co->costatus == CO_DEAD) {
        vm_close_upvals(co, 0);
        co->costatus = CO_DEAD;
        co->top = 0;
        co->nci = 1;
        lua_pushbool(L, 1);
        return 1;
    }
    lib_error(L, "cannot close a %s coroutine", co->costatus == CO_RUNNING ? "running" : "normal");
}

void open_coroutine(lua_State *L) {
    static const struct LReg funcs[] = {
        {"create", co_create}, {"resume", co_resume}, {"wrap", co_wrap}, {"status", co_status},
        {"running", co_running}, {"isyieldable", co_isyieldable}, {"close", co_close}, {NULL, NULL},
    };
    Table *t = new_lib(L, "coroutine", funcs);
    CClosure *y = cclosure_new(L, co_yield, "yield", 0);
    y->special = SP_YIELD;
    Value v;
    setgc(&v, T_CFUNC, y);
    set_field(L, t, "yield", &v);
}

// --- debug -----------------------------------------------------------------------------------

static int d_traceback(lua_State *L) {
    Value *m = ARG(1);
    lua_State *L1 = L;
    int arg = 1;
    if (m && m->t == T_THREAD) {
        L1 = thv(m);
        arg = 2;
        m = ARG(2);
    }
    if (m && m->t != T_STR && m->t != T_NIL && !isnum(m)) return ret_value(L, m);
    const char *msg = m && m->t != T_NIL ? check_lstr(L, arg, NULL) : NULL;
    int level = (int)opt_int(L, arg + 1, L1 == L ? 1 : 0);
    vm_traceback(L, L1, msg, level);
    return 1;
}

static int d_getinfo(lua_State *L) {
    Value *a = ARG(1);
    Table *t = tab_new(L, 0, 8);
    Value tv;
    settab(&tv, t);
    lua_pushvalue_v(L, &tv);
    Value v;
    if (a && isnum(a)) {
        lua_Integer level = check_int(L, 1);
        int idx = L->nci - 1 - (int)level;
        if (level < 0 || idx < 1) {
            lua_pushnil(L);
            return 1;
        }
        CallInfo *ci = &L->ci[idx];
        Value *f = &S(ci->func);
        setint(&v, current_line(L, ci));
        set_field(L, t, "currentline", &v);
        set_field(L, t, "func", f);
        if (f->t == T_LFUNC) {
            Proto *p = lclv(f)->p;
            char id[80];
            chunk_id(id, p->source->s, sizeof id);
            setstr(&v, p->source);
            set_field(L, t, "source", &v);
            setstr(&v, str_newz(L, id));
            set_field(L, t, "short_src", &v);
            setint(&v, p->linedefined);
            set_field(L, t, "linedefined", &v);
            setstr(&v, str_newz(L, p->linedefined ? "Lua" : "main"));
            set_field(L, t, "what", &v);
        } else {
            setstr(&v, str_newz(L, "=[C]"));
            set_field(L, t, "source", &v);
            setstr(&v, str_newz(L, "[C]"));
            set_field(L, t, "short_src", &v);
            setstr(&v, str_newz(L, "C"));
            set_field(L, t, "what", &v);
        }
        return 1;
    }
    if (a && a->t == T_LFUNC) {
        Proto *p = lclv(a)->p;
        char id[80];
        chunk_id(id, p->source->s, sizeof id);
        setstr(&v, p->source);
        set_field(L, t, "source", &v);
        setstr(&v, str_newz(L, id));
        set_field(L, t, "short_src", &v);
        setint(&v, p->linedefined);
        set_field(L, t, "linedefined", &v);
        setint(&v, p->lastline);
        set_field(L, t, "lastlinedefined", &v);
        setint(&v, p->nparams);
        set_field(L, t, "nparams", &v);
        setbool(&v, p->vararg);
        set_field(L, t, "isvararg", &v);
        setstr(&v, str_newz(L, p->linedefined ? "Lua" : "main"));
        set_field(L, t, "what", &v);
        set_field(L, t, "func", a);
        return 1;
    }
    if (a && a->t == T_CFUNC) {
        setstr(&v, str_newz(L, "C"));
        set_field(L, t, "what", &v);
        setstr(&v, str_newz(L, "[C]"));
        set_field(L, t, "short_src", &v);
        set_field(L, t, "func", a);
        return 1;
    }
    type_error(L, 1, "function or level");
}

static int d_getmetatable(lua_State *L) {
    check_any(L, 1);
    Table *mt = metatable_of(L, ARG(1));
    if (!mt) lua_pushnil(L);
    else {
        Value v;
        settab(&v, mt);
        lua_pushvalue_v(L, &v);
    }
    return 1;
}

static int d_setmetatable(lua_State *L) {
    Value *o = ARG(1), *m = ARG(2);
    if (!m || (m->t != T_NIL && m->t != T_TABLE)) type_error(L, 2, "nil or table");
    Table *mt = m->t == T_TABLE ? tabv(m) : NULL;
    if (o->t == T_TABLE) tabv(o)->meta = mt;
    else if (o->t == T_UDATA) udv(o)->meta = mt;
    else if (o->t == T_STR) L->G->strmeta = mt;
    else lib_error(L, "cannot set the metatable of a %s here", typename_of(o->t));
    return ret_value(L, o);
}

static int d_getlocal(lua_State *L) {
    lua_pushnil(L);
    return 1;
}

static int d_sethook(lua_State *L) { return 0; }
static int d_gethook(lua_State *L) { return 0; }

void open_debug(lua_State *L) {
    static const struct LReg funcs[] = {
        {"traceback", d_traceback}, {"getinfo", d_getinfo}, {"getmetatable", d_getmetatable},
        {"setmetatable", d_setmetatable}, {"getlocal", d_getlocal}, {"sethook", d_sethook},
        {"gethook", d_gethook}, {NULL, NULL},
    };
    new_lib(L, "debug", funcs);
}

// --- base ------------------------------------------------------------------------------------

void open_base(lua_State *L) {
    static const struct LReg funcs[] = {
        {"print", b_print}, {"type", b_type}, {"tostring", base_tostring}, {"tonumber", b_tonumber},
        {"next", b_next}, {"pairs", b_pairs}, {"ipairs", b_ipairs}, {"rawget", b_rawget},
        {"rawset", b_rawset}, {"rawequal", b_rawequal}, {"rawlen", b_rawlen},
        {"getmetatable", b_getmetatable}, {"setmetatable", b_setmetatable}, {"assert", b_assert},
        {"error", b_error}, {"select", b_select}, {"load", b_load}, {"loadfile", b_loadfile},
        {"dofile", b_dofile}, {"collectgarbage", b_collectgarbage}, {NULL, NULL},
    };
    Global *g = L->G;
    set_funcs(L, g->globals, funcs);
    Value v;
    CClosure *pc = cclosure_new(L, b_pcall, "pcall", 0);
    pc->special = SP_PCALL;
    setgc(&v, T_CFUNC, pc);
    set_field(L, g->globals, "pcall", &v);
    CClosure *xpc = cclosure_new(L, b_xpcall, "xpcall", 0);
    xpc->special = SP_XPCALL;
    setgc(&v, T_CFUNC, xpc);
    set_field(L, g->globals, "xpcall", &v);
    set_field(L, g->registry, "next", tab_getstr(g->globals, str_newz(L, "next")));
    settab(&v, g->globals);
    set_field(L, g->globals, "_G", &v);
    setstr(&v, str_newz(L, LUA_VERSION));
    set_field(L, g->globals, "_VERSION", &v);
}

void open_libs(lua_State *L) {
    open_package(L);
    open_base(L);
    open_coroutine(L);
    open_string(L);
    open_table(L);
    open_math(L);
    open_io(L);
    open_os(L);
    open_utf8(L);
    open_debug(L);
}
