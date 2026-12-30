// exs Lua: the `lua` command. Runs a script (source or precompiled), -e statements, or an
// interactive prompt.
#include "lua.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *progname = "lua";

static void report(lua_State *L, int st) {
    if (st == ST_OK) return;
    Value *v = &S(L->top - 1);
    const char *msg = v->t == T_STR ? strv(v)->s : NULL;
    char tmp[64];
    if (!msg) {
        if (isnum(v)) {
            num2str(v, tmp);
            msg = tmp;
        } else msg = "(error object is not a string)";
    }
    fflush(stdout);
    fprintf(stderr, "%s: %s\n", progname, msg);
    fflush(stderr);
    L->top--;
}

static int traceback_handler(lua_State *L) {
    Value *v = lua_arg(L, 1);
    if (!v || (v->t != T_STR && !isnum(v))) {
        if (v && get_tm(L, v, TM_TOSTRING)) {
            String *s = tostring_meta(L, v);
            vm_traceback(L, L, s->s, 1);
            return 1;
        }
        lua_pushfstr(L, "(error object is a %s value)", v ? typename_of(v->t) : "nil");
        return 1;
    }
    String *s = tostring_basic(L, v);
    vm_traceback(L, L, s->s, 1);
    return 1;
}

// calls the function at func with its arguments above it, with a traceback on error
static int docall(lua_State *L, int func, int nres) {
    // put the handler below the function: xpcall-like through vm_pcall
    stack_ensure(L, 2);
    int handler = func;
    for (int j = L->top; j > func; j--) S(j) = S(j - 1);
    L->top++;
    setgc(&S(handler), T_CFUNC, cclosure_new(L, traceback_handler, "traceback", 0));
    int st = vm_pcall(L, func + 1, nres);
    if (st != ST_OK) {
        Value err = S(func + 1);
        L->top = func + 1;
        lua_pushvalue_v(L, &S(handler));
        lua_pushvalue_v(L, &err);
        if (vm_pcall(L, func + 1, 1) != ST_OK) {}
        Value msg = S(func + 1);
        S(handler) = msg;
        L->top = handler + 1;
        return st;
    }
    // drop the handler
    for (int j = handler; j < L->top - 1; j++) S(j) = S(j + 1);
    L->top--;
    return st;
}

static int dochunk(lua_State *L, int st) {
    if (st == ST_OK) st = docall(L, L->top - 1, 0);
    report(L, st);
    return st;
}

static int dostring(lua_State *L, const char *s, const char *name) {
    return dochunk(L, load_chunk(L, s, strlen(s), name, NULL));
}

static int dolibrary(lua_State *L, const char *name) {
    const char *eq = strchr(name, '=');
    char glob[256], mod[256];
    if (eq) {
        snprintf(glob, sizeof glob, "%.*s", (int)(eq - name), name);
        snprintf(mod, sizeof mod, "%s", eq + 1);
    } else {
        snprintf(glob, sizeof glob, "%s", name);
        snprintf(mod, sizeof mod, "%s", name);
    }
    int func = L->top;
    lua_pushvalue_v(L, tab_getstr(L->G->globals, str_newz(L, "require")));
    lua_pushstr(L, mod);
    int st = docall(L, func, 1);
    if (st == ST_OK) {
        set_field(L, L->G->globals, glob, &S(L->top - 1));
        L->top--;
    } else report(L, st);
    return st;
}

static void create_arg(lua_State *L, int argc, char **argv, int script) {
    Table *t = tab_new(L, argc, 1);
    for (int i = 0; i < argc; i++) {
        Value v;
        setstr(&v, str_newz(L, argv[i]));
        Value k;
        setint(&k, i - script);
        tab_set(L, t, &k, &v);
    }
    Value tv;
    settab(&tv, t);
    set_field(L, L->G->globals, "arg", &tv);
}

static int handle_script(lua_State *L, char **argv, int script, int argc) {
    const char *fname = argv[script];
    if (strcmp(fname, "-") == 0 && strcmp(argv[script - 1], "--") != 0) fname = NULL;
    int st = load_file(L, fname, NULL);
    if (st != ST_OK) {
        report(L, st > ST_ERRERR ? ST_ERRRUN : st);
        return st;
    }
    int func = L->top - 1;
    int n = argc - script - 1;
    stack_ensure(L, n);
    for (int i = 0; i < n; i++) lua_pushstr(L, argv[script + 1 + i]);
    st = docall(L, func, -1);
    report(L, st);
    return st;
}

// --- interactive mode ------------------------------------------------------------------------

static int read_line(const char *prompt, Buf *b) {
    fputs(prompt, stdout);
    fflush(stdout);
    int c, any = 0;
    b->n = 0;
    while ((c = getchar()) != EOF) {
        any = 1;
        if (c == '\n') break;
        buf_addc(b, (char)c);
    }
    buf_addc(b, 0);
    b->n--;
    return any;
}

static int incomplete(lua_State *L, int st) {
    if (st != ST_ERRSYNTAX) return 0;
    Value *v = &S(L->top - 1);
    if (v->t != T_STR) return 0;
    const char *m = strv(v)->s;
    size_t l = strlen(m);
    return l >= 5 && strcmp(m + l - 5, "<eof>") == 0;
}

static void print_results(lua_State *L, int first) {
    int n = L->top - first;
    if (n <= 0) return;
    int func = L->top;
    lua_pushvalue_v(L, tab_getstr(L->G->globals, str_newz(L, "print")));
    for (int i = 0; i < n; i++) lua_pushvalue_v(L, &S(first + i));
    int st = docall(L, func, 0);
    if (st != ST_OK) report(L, st);
    L->top = first;
}

static void repl(lua_State *L) {
    Buf line = {0}, chunk = {0};
    printf("%s  Copyright (C) the exs authors; a from-scratch Lua for exs\n", LUA_RELEASE);
    for (;;) {
        if (!read_line("> ", &line)) break;
        chunk.n = 0;
        buf_add(&chunk, line.s, line.n);
        int base = L->top;
        // an expression first: print its values
        Buf ret = {0};
        buf_addstr(&ret, "return ");
        buf_add(&ret, chunk.s, chunk.n);
        int st = load_chunk(L, ret.s, ret.n, "=stdin", NULL);
        buf_free(&ret);
        if (st != ST_OK) {
            L->top = base;
            for (;;) {
                st = load_chunk(L, chunk.s, chunk.n, "=stdin", NULL);
                if (!incomplete(L, st)) break;
                L->top = base;
                if (!read_line(">> ", &line)) break;
                buf_addc(&chunk, '\n');
                buf_add(&chunk, line.s, line.n);
            }
        }
        if (st == ST_OK) {
            int func = L->top - 1;
            st = docall(L, func, -1);
            if (st == ST_OK) print_results(L, func);
        }
        if (st != ST_OK) report(L, st);
        L->top = base;
        fflush(stdout);
    }
    putchar('\n');
    buf_free(&line);
    buf_free(&chunk);
}

static void usage(const char *badopt) {
    if (badopt[1] == 'e' || badopt[1] == 'l')
        fprintf(stderr, "%s: '%s' needs argument\n", progname, badopt);
    else fprintf(stderr, "%s: unrecognized option '%s'\n", progname, badopt);
    fprintf(stderr,
            "usage: %s [options] [script [args]]\n"
            "Available options are:\n"
            "  -e stat   execute string 'stat'\n"
            "  -i        enter interactive mode after executing 'script'\n"
            "  -l mod    require library 'mod' into global 'mod'\n"
            "  -l g=mod  require library 'mod' into global 'g'\n"
            "  -v        show version information\n"
            "  -E        ignore environment variables\n"
            "  -W        turn warnings on\n"
            "  --        stop handling options\n"
            "  -         stop handling options and execute stdin\n",
            progname);
}

int main(int argc, char **argv) {
    if (argv[0] && argv[0][0]) progname = "lua";
    lua_State *L = state_new();
    if (!L) {
        fprintf(stderr, "lua: cannot create state: not enough memory\n");
        return 1;
    }
    // the base frame catches everything that escapes
    ErrJmp top;
    top.prev = NULL;
    L->errjmp = &top;
    if (setjmp(top.b) != 0) {
        report(L, ST_ERRRUN);
        fflush(stdout);
        return 1;
    }
    open_libs(L);
    // options
    int script = 0, has_e = 0, has_i = 0, has_v = 0, ignore_env = 0;
    int i;
    for (i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] != '-') {
            script = i;
            break;
        }
        if (strcmp(a, "--") == 0) {
            if (i + 1 < argc) script = i + 1;
            break;
        }
        if (strcmp(a, "-") == 0) {
            script = i;
            break;
        }
        switch (a[1]) {
        case 'e':
        case 'l':
            if (a[2] == 0) {
                if (i + 1 >= argc || argv[i + 1][0] == '-') {
                    usage(a);
                    return 1;
                }
                i++;
            }
            if (a[1] == 'e') has_e = 1;
            break;
        case 'i': has_i = has_v = 1; break;
        case 'v': has_v = 1; break;
        case 'E': ignore_env = 1; break;
        case 'W': break;
        default: usage(a); return 1;
        }
    }
    (void)ignore_env;
    create_arg(L, argc, argv, script ? script : 0);
    if (has_v && !has_i) printf("%s  Copyright (C) the exs authors; a from-scratch Lua for exs\n", LUA_RELEASE);
    // run -e and -l in order
    for (int j = 1; j < (script ? script : argc); j++) {
        char *a = argv[j];
        if (a[0] != '-' || strcmp(a, "--") == 0 || strcmp(a, "-") == 0) break;
        if (a[1] == 'e' || a[1] == 'l') {
            const char *v = a[2] ? a + 2 : argv[++j];
            int st = a[1] == 'e' ? dostring(L, v, "=(command line)") : dolibrary(L, v);
            if (st != ST_OK) {
                fflush(stdout);
                return 1;
            }
        }
    }
    int status = 0;
    if (script) status = handle_script(L, argv, script, argc) != ST_OK;
    if (has_i) repl(L);
    else if (!script && !has_e && !has_v) {
        if (isatty(0)) repl(L);
        else {
            char *dash[] = {"lua", "-", NULL};
            status = handle_script(L, dash, 1, 2) != ST_OK;
        }
    }
    fflush(stdout);
    fflush(stderr);
    state_free(L);
    return status;
}
